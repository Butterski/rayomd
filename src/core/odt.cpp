// SPDX-License-Identifier: Apache-2.0

#include "odt.h"
#include "export_pieces.h"
#include "odt_body.h"

#include "font_names.h"
#include "table_columns.h"

#include <algorithm>
#include <memory>

// An ODT's build: the parse, the text (odt_body.cpp), the package's other files (styles, metadata,
// settings, the manifest) and the ZIP. Contract: docs/development/native_odt.md.

#ifndef RAYOMD_VERSION
#define RAYOMD_VERSION "0.0.0"
#endif

namespace TinyPdf::Internal {

using namespace Odt;

namespace {

constexpr char kXmlStart[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
constexpr char kMimeType[] = "application/vnd.oasis.opendocument.text";
// The namespaces of content.xml and styles.xml.
constexpr char kNamespaces[] =
    " xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\""
    " xmlns:style=\"urn:oasis:names:tc:opendocument:xmlns:style:1.0\""
    " xmlns:text=\"urn:oasis:names:tc:opendocument:xmlns:text:1.0\""
    " xmlns:table=\"urn:oasis:names:tc:opendocument:xmlns:table:1.0\""
    " xmlns:draw=\"urn:oasis:names:tc:opendocument:xmlns:drawing:1.0\""
    " xmlns:fo=\"urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0\""
    " xmlns:svg=\"urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0\""
    " xmlns:xlink=\"http://www.w3.org/1999/xlink\" office:version=\"1.3\">";
// Arial and Courier New: Helvetica's and Courier's metrics, as in a DOCX.
constexpr char kTextFont[] = "Arial";
constexpr char kCodeFont[] = "Courier New";
// The lines of text, 1.35 times the size as the PDF's: LibreOffice's line of Arial is 1.117 of it. A cell's are 1.26.
constexpr char kLineHeight[] = "121%";
constexpr char kCellLineHeight[] = "113%";
// Code is in no language: no spelling checker reads it.
constexpr char kNoLanguage[] = " fo:language=\"zxx\" fo:country=\"none\" style:language-asian=\"zxx\" style:country-asian=\"none\" "
                               "style:language-complex=\"zxx\" style:country-complex=\"none\"";
constexpr double kBandSize = 9.0;   // a header's and a footer's text

// ---- theme ----------------------------------------------------------------------------------------
// What a theme gives the package besides its colours: the family of its font (the text's), the
// faces embedded, the header and footer, the logo and the cover.
struct Theme {
    std::string family;                  // empty: Arial
    std::vector<ThemeFace> faces;        // Fonts/1.ttf, ... (--embed-fonts)
    std::string_view header[3], footer[3];   // the fields left, centred and right
    bool hasHeader = false;
    bool hasFooter = false;
    bool cover = false;
    bool pages = false;                  // a field shows the number of pages after a cover
    uint32_t logo = kNone;               // its picture
};

bool AnyField(const std::string_view (&fields)[3]) {
    return !fields[0].empty() || !fields[1].empty() || !fields[2].empty();
}

Theme MakeTheme(const PdfOptions& options, Builder& builder) {
    const PdfTheme& t = options.theme;
    Theme theme;
    if (!t.fontPath.empty()) theme.family = FileFontFamily(t.fontPath);
    if (options.embedFonts && !theme.family.empty()) theme.faces = ReadThemeFaces(t, theme.family);
    theme.header[0] = t.headerLeft;
    theme.header[1] = t.headerCenter;
    theme.header[2] = t.headerRight;
    theme.footer[0] = t.footerLeft;
    theme.footer[1] = t.footerCenter;
    theme.footer[2] = t.footerRight;
    if (options.pageNumbers && theme.footer[1].empty()) theme.footer[1] = "{page}";
    theme.hasHeader = AnyField(theme.header);
    theme.hasFooter = AnyField(theme.footer);
    theme.cover = t.cover;
    bool logo = theme.cover;
    for (const auto* fields : { &theme.header, &theme.footer }) {
        for (const std::string_view field : *fields) logo = logo || field == "{logo}";
    }
    if (logo) theme.logo = builder.pictures.Logo();
    return theme;
}

// The logo's size: `height` points high, but no wider than `width`.
void FitLogo(const Picture& logo, double width, double& height, double& fitted) {
    fitted = height * logo.width / logo.height;
    if (fitted > width) {
        height *= width / fitted;
        fitted = width;
    }
}

// ---- styles ---------------------------------------------------------------------------------------
void Attribute(std::string& s, const char* name, double points) {
    s += ' ';
    s += name;
    Lit(s, "=\"");
    AppendPoints(s, points);
    s += '"';
}
void Attribute(std::string& s, const char* name, uint32_t rgb) {
    s += ' ';
    s += name;
    Lit(s, "=\"");
    AppendColor(s, rgb);
    s += '"';
}
void Border(std::string& s, const char* side, double width, uint32_t rgb) {
    Lit(s, " fo:border");
    s += side;
    Lit(s, "=\"");
    AppendPoints(s, width);
    Lit(s, " solid ");
    AppendColor(s, rgb);
    s += '"';
}

// A named style's start: its name, how a reader shows it where that differs (`display`), its family,
// what it is based on, the style of the paragraph after it.
void StyleStart(std::string& s, const char* name, const char* display, const char* family, const char* parent,
    const char* next = nullptr) {
    Lit(s, "<style:style style:name=\"");
    s += name;
    if (display != nullptr) {
        Lit(s, "\" style:display-name=\"");
        s += display;
    }
    Lit(s, "\" style:family=\"");
    s += family;
    if (parent != nullptr) {
        Lit(s, "\" style:parent-style-name=\"");
        s += parent;
    }
    if (next != nullptr) {
        Lit(s, "\" style:next-style-name=\"");
        s += next;
    }
    Lit(s, "\">");
}
// Its properties: `Paragraph` or `Text` begins them, attributes follow, End ends them.
void Paragraph(std::string& s) { Lit(s, "<style:paragraph-properties"); }
void Text(std::string& s) { Lit(s, "<style:text-properties"); }
void End(std::string& s) { Lit(s, "/>"); }
void StyleEnd(std::string& s) { Lit(s, "</style:style>"); }

void Margins(std::string& s, double top, double bottom) {
    Attribute(s, "fo:margin-top", top);
    Attribute(s, "fo:margin-bottom", bottom);
}
void Size(std::string& s, double points) {
    for (const char* name : { "fo:font-size", "style:font-size-asian", "style:font-size-complex" }) Attribute(s, name, points);
}
void Weight(std::string& s) {
    Lit(s, " fo:font-weight=\"bold\" style:font-weight-asian=\"bold\" style:font-weight-complex=\"bold\"");
}

// A character style that is only `properties`, as written.
void CharacterStyle(std::string& s, const char* name, const char* display, const char* properties) {
    StyleStart(s, name, display, "text", nullptr);
    Text(s);
    s += properties;
    End(s);
    StyleEnd(s);
}

// The fonts of a document by the names its styles use: the text's (Arial, or the theme's with its
// `faces` embedded), that of East Asian text in Arial's place, and the code's.
void FontFaces(std::string& s, const std::string* themeFamily, size_t faces, AsianText asian) {
    Lit(s, "<office:font-face-decls><style:font-face style:name=\"Text\" svg:font-family=\"");
    if (themeFamily == nullptr) {
        s += kTextFont;
        Lit(s, "\" style:font-family-generic=\"swiss");
    } else {
        // A family is quoted, as CSS has it: names have blanks and digits.
        std::string family = "'";
        for (const char c : *themeFamily) {
            if (c != '\'') family += c;
        }
        family += '\'';
        AppendXmlText(s, family, true);
    }
    Lit(s, "\" style:font-pitch=\"variable\"");
    if (faces == 0) {
        Lit(s, "/>");
    } else {
        Lit(s, "><svg:font-face-src>");
        for (size_t index = 0; index < faces; index++) {
            Lit(s, "<svg:font-face-uri xlink:href=\"Fonts/");
            AppendUnsigned(s, index + 1);
            Lit(s, ".ttf\" xlink:type=\"simple\"><svg:font-face-format svg:string=\"truetype\"/></svg:font-face-uri>");
        }
        Lit(s, "</svg:font-face-src></style:font-face>");
    }
    if (themeFamily == nullptr && asian != AsianText::None) {
        Lit(s, "<style:font-face style:name=\"Asian\" svg:font-family=\"'");
        s += FontOf(asian).family;
        Lit(s, "', ");
        s += FontOf(asian).others;
        Lit(s, "\" style:font-family-generic=\"swiss\" style:font-pitch=\"variable\"/>");
    }
    Lit(s, "<style:font-face style:name=\"Code\" svg:font-family=\"'");
    s += kCodeFont;
    Lit(s, "'\" style:font-family-generic=\"modern\" style:font-pitch=\"fixed\"/></office:font-face-decls>");
}

// The language tag of the front matter as ODF has it, in the attributes of its scripts: Latin, Asian
// (zh, ja, ko) or complex (ar, fa, he, ur); the whole tag where language, script and region do not say
// it. Tags are read in any letter case and written in the usual one: "zh", "Hant", "TW". `text` is the text's own
// writing, whose language is said where the tag has another.
void Language(std::string& s, const std::string& tag, AsianText text) {
    const auto written = [&s, text] {
        if (text == AsianText::None) return;
        Lit(s, " style:language-asian=\"");
        s += FontOf(text).language;
        Lit(s, "\" style:country-asian=\"");
        s += FontOf(text).region;
        s += '"';
    };
    if (tag.empty()) return written();
    std::vector<std::string> parts;
    for (size_t at = 0; at <= tag.size();) {
        const size_t end = std::min(tag.find('-', at), tag.size());
        parts.push_back(tag.substr(at, end - at));
        for (char& c : parts.back()) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
        at = end + 1;
    }
    const auto letters = [](const std::string& part) {
        return std::all_of(part.begin(), part.end(), [](char c) { return c >= 'a' && c <= 'z'; });
    };
    const auto digits = [](const std::string& part) {
        return std::all_of(part.begin(), part.end(), [](char c) { return c >= '0' && c <= '9'; });
    };
    const auto upper = [](std::string& part, size_t count) {
        for (size_t k = 0; k < count; k++) part[k] = static_cast<char>(part[k] - 32);
    };
    const std::string& primary = parts[0];
    const bool asian = primary == "zh" || primary == "ja" || primary == "ko";
    const bool complex = primary == "ar" || primary == "fa" || primary == "he" || primary == "ur";
    if (!asian) written();
    std::string script, region;
    size_t next = 1;
    if (next < parts.size() && parts[next].size() == 4 && letters(parts[next])) {
        script = parts[next++];
        upper(script, 1);
    }
    if (next < parts.size() && parts[next].size() == 2 && letters(parts[next])) {
        region = parts[next++];
        upper(region, 2);
    } else if (next < parts.size() && parts[next].size() == 3 && digits(parts[next])) {
        region = parts[next++];
    }
    const bool said = primary.size() >= 2 && primary.size() <= 3 && next == parts.size();
    const char* const suffix = asian ? "-asian" : complex ? "-complex" : "";
    const auto attribute = [&](const char* name, std::string_view value) {
        Lit(s, " ");
        s += *suffix == 0 ? "fo:" : "style:";
        s += name;
        s += suffix;
        Lit(s, "=\"");
        AppendXmlText(s, value, true);
        s += '"';
    };
    attribute("language", said ? std::string_view(primary) : std::string_view("qtz"));
    attribute("country", said && !region.empty() ? std::string_view(region) : std::string_view("none"));
    if (said && !script.empty()) attribute("script", script);
    if (!said) {
        Lit(s, " style:rfc-language-tag");
        s += suffix;
        Lit(s, "=\"");
        AppendXmlText(s, tag, true);
        s += '"';
    }
}

// Ten levels of a list style, 18 points apart as the PDF's lists.
void ListStyle(std::string& s, const char* name, ListKind kind) {
    Lit(s, "<text:list-style style:name=\"");
    s += name;
    Lit(s, "\">");
    for (int level = 0; level < kListLevels; level++) AppendListLevel(s, kind, level, ListTextIndent(level), kListStep);
    Lit(s, "</text:list-style>");
}

// All that styles.xml is made of: StylesFile sees nothing else.
struct StyleInputs {
    Colors colors = kStyleColors;
    Layout layout;
    double header = 0.0;                     // how high the header's text is, 0 without one
    double footer = 0.0;
    const std::string* headerText = nullptr;   // its paragraph
    const std::string* footerText = nullptr;
    const std::string* lang = nullptr;       // null: none
    const std::string* family = nullptr;     // of a theme's font; null: Arial
    size_t faces = 0;                        // of it, embedded
    int contentsTop = 0;                     // Builder::contentsTop, 0 without a table of contents
    int footnotes = 0;                       // 1: notes at the foot of the page
    int cover = 0;                           // 1: a page layout and a master page for a theme's cover
    int asian = 0;                           // AsianText
};
static_assert(std::has_unique_object_representations_v<Colors> && sizeof(Layout) == 6 * sizeof(double) &&
    sizeof(StyleInputs) == sizeof(Colors) + sizeof(Layout) + 2 * sizeof(double) + 4 * sizeof(void*) + sizeof(size_t) + 4 * sizeof(int));   // no padding

// <office:styles>: every named style the text names, after the document's defaults, with the PDF's
// sizes, colours and spacing.
void NamedStyles(std::string& s, const StyleInputs& in) {
    const Colors& c = in.colors;
    const Layout& layout = in.layout;
    const AsianText asian = static_cast<AsianText>(in.asian);
    // A line's height is a part of its font's, and East Asian fonts have lines half as high again as Arial's: text in such a
    // script has lines at least as high as the PDF's, or their font's.
    const auto leading = [&s, asian](double size, const char* height, double factor) {
        if (asian == AsianText::None) {
            Lit(s, " fo:line-height=\"");
            s += height;
            s += '"';
        } else {
            Attribute(s, "style:line-height-at-least", size * factor);
        }
    };
    // The same of a style of another size than the text's, which has the text's height else.
    const auto resized = [&leading, asian](double size) {
        if (asian != AsianText::None) leading(size, kLineHeight, 1.35);
    };
    Lit(s, "<office:styles><style:default-style style:family=\"graphic\"><style:graphic-properties "
           "draw:stroke=\"none\" draw:fill=\"none\"/></style:default-style><style:default-style style:family=\"paragraph\">");
    Paragraph(s);
    leading(layout.bodySize, kLineHeight, 1.35);
    Lit(s, " fo:orphans=\"2\" fo:widows=\"2\" style:tab-stop-distance=\"36pt\" style:writing-mode=\"page\"");
    End(s);
    Text(s);
    Attribute(s, "fo:color", c.text);
    Lit(s, " style:font-name=\"Text\"");
    if (in.family != nullptr) Lit(s, " style:font-name-asian=\"Text\"");
    else if (asian != AsianText::None) Lit(s, " style:font-name-asian=\"Asian\"");
    Lit(s, " style:font-name-complex=\"Text\"");
    Size(s, layout.bodySize);
    Language(s, in.lang != nullptr ? *in.lang : std::string(), asian);
    Lit(s, " fo:hyphenate=\"false\"");
    End(s);
    Lit(s, "</style:default-style><style:default-style style:family=\"table\"/><style:default-style "
           "style:family=\"table-row\"/><style:style style:name=\"Standard\" style:family=\"paragraph\"/>");

    // Text: the PDF's 5 points after a paragraph.
    StyleStart(s, "Text_20_body", "Text body", "paragraph", "Standard");
    Paragraph(s);
    Margins(s, 0, 5);
    End(s);
    StyleEnd(s);
    // Headings: the PDF's sizes, 12 (8) points before and 8 (5) after the first two levels (the others).
    StyleStart(s, "Heading", nullptr, "paragraph", "Standard", "Text_20_body");
    Paragraph(s);
    Lit(s, " fo:keep-with-next=\"always\" fo:keep-together=\"always\"");
    End(s);
    Text(s);
    Attribute(s, "fo:color", c.heading);
    Weight(s);
    End(s);
    StyleEnd(s);
    for (int level = 1; level <= 6; level++) {
        const char digit = static_cast<char>('0' + level);
        Lit(s, "<style:style style:name=\"Heading_20_");
        s += digit;
        Lit(s, "\" style:display-name=\"Heading ");
        s += digit;
        Lit(s, "\" style:family=\"paragraph\" style:parent-style-name=\"Heading\" style:next-style-name=\"Text_20_body\" "
               "style:default-outline-level=\"");
        s += digit;
        Lit(s, "\">");
        Paragraph(s);
        Margins(s, level <= 2 ? 12 : 8, level <= 2 ? 8 : 5);
        resized(kHeadingSizes[level - 1]);
        End(s);
        Text(s);
        Size(s, kHeadingSizes[level - 1]);
        End(s);
        StyleEnd(s);
    }
    // In a quote the PDF's smaller ones, no part of the outline: no table of contents lists them.
    for (int level = 1; level <= 6; level++) {
        const char digit = static_cast<char>('0' + level);
        const std::string name = std::string("Quotation_20_Heading_20_") + digit, display = std::string("Quotation Heading ") + digit;
        StyleStart(s, name.c_str(), display.c_str(), "paragraph", "Heading", "Quotation_20_Text");
        Paragraph(s);
        Margins(s, 5, 5);
        resized(kQuoteHeadingSizes[level - 1]);
        End(s);
        Text(s);
        Size(s, kQuoteHeadingSizes[level - 1]);
        End(s);
        StyleEnd(s);
    }
    StyleStart(s, "Title", nullptr, "paragraph", "Heading", "Text_20_body");
    Paragraph(s);
    Margins(s, 180, 12);
    resized(26);
    Lit(s, " fo:text-align=\"center\"");
    End(s);
    Text(s);
    Size(s, 26);
    End(s);
    StyleEnd(s);
    // A book's part: a heading on a page of its own.
    Lit(s, "<style:style style:name=\"Part_20_Title\" style:display-name=\"Part Title\" style:family=\"paragraph\" "
           "style:parent-style-name=\"Heading_20_1\" style:next-style-name=\"Text_20_body\" style:default-outline-level=\"1\">");
    Paragraph(s);
    Margins(s, 180, 12);
    Lit(s, " fo:text-align=\"center\"");
    End(s);
    StyleEnd(s);
    // A quote: the PDF's bar 14 points before its text, on the quote's fill.
    StyleStart(s, "Quotations", nullptr, "paragraph", "Text_20_body");
    Paragraph(s);
    Attribute(s, "fo:margin-left", kQuoteMargin);
    Attribute(s, "fo:background-color", c.quoteFill);
    AppendQuoteBorders(s, c.quoteBar, c.quoteFill, kQuotePadding);
    End(s);
    Text(s);
    Attribute(s, "fo:color", c.quoteText);
    End(s);
    StyleEnd(s);
    // An alert's or a callout's text with the bar of its kind, its title's characters in that colour.
    for (int kind = 1; kind <= 7; kind++) {
        const std::string name = std::string("Alert_20_") + kAlertStyles[kind], display = std::string("Alert ") + kAlertStyles[kind];
        StyleStart(s, name.c_str(), display.c_str(), "paragraph", "Quotations");
        Paragraph(s);
        AppendQuoteBorders(s, c.alerts[kind], c.quoteFill, kQuotePadding);
        End(s);
        StyleEnd(s);
        std::string title = " fo:font-weight=\"bold\" style:font-weight-asian=\"bold\" style:font-weight-complex=\"bold\"";
        Attribute(title, "fo:color", c.alertTitles[kind]);
        CharacterStyle(s, (name + "_20_Title").c_str(), (display + " Title").c_str(), title.c_str());
    }
    // A quote's text in its box (one that holds more than paragraphs): the box draws the bar.
    StyleStart(s, "Quotation_20_Text", "Quotation Text", "paragraph", "Text_20_body");
    Text(s);
    Attribute(s, "fo:color", c.quoteText);
    End(s);
    StyleEnd(s);
    StyleStart(s, "List_20_Text", "List Text", "paragraph", "Text_20_body");
    StyleEnd(s);
    // Code: Courier New at the PDF's 9.5 points on the code's tile, a tab stop every four columns, counted from
    // the text's edge, which the padding and the border move. The stops are a twentieth of a point nearer to
    // each other than four characters are wide: text that ends at one goes on to the next, however a reader
    // rounds. The lines of a block join into one box, as their borders are the same.
    StyleStart(s, "Preformatted_20_Text", "Preformatted Text", "paragraph", "Standard");
    Paragraph(s);
    Margins(s, 0, 0);
    Lit(s, " fo:line-height=\"100%\" fo:padding=\"4pt\"");
    Attribute(s, "fo:background-color", c.codeTile);
    Border(s, "", 0.5, c.codeTile);
    Lit(s, "><style:tab-stops>");
    for (int stop = 1; stop <= 24; stop++) {
        Lit(s, "<style:tab-stop");
        Attribute(s, "style:position", 4.5 + stop * 22.75);
        Lit(s, "/>");
    }
    Lit(s, "</style:tab-stops></style:paragraph-properties>");
    Text(s);
    Attribute(s, "fo:color", c.plainCode);
    Lit(s, " style:font-name=\"Code\" style:font-name-complex=\"Code\"");
    s += kNoLanguage;
    Size(s, 9.5);
    End(s);
    StyleEnd(s);
    StyleStart(s, "Formula_20_Source", "Formula Source", "paragraph", "Preformatted_20_Text");
    Paragraph(s);
    Attribute(s, "fo:background-color", c.mathTile);
    Border(s, "", 0.5, c.mathTile);
    End(s);
    StyleEnd(s);
    StyleStart(s, "Horizontal_20_Line", "Horizontal Line", "paragraph", "Standard", "Text_20_body");
    Paragraph(s);
    Margins(s, 5, 11);
    resized(4);
    Lit(s, " fo:padding=\"0pt\" fo:border-top=\"none\" fo:border-left=\"none\" fo:border-right=\"none\"");
    Border(s, "-bottom", 0.75, c.rule);
    End(s);
    Text(s);
    Size(s, 4);
    End(s);
    StyleEnd(s);
    StyleStart(s, "Gap", nullptr, "paragraph", "Standard");
    Paragraph(s);
    Lit(s, " fo:line-height=\"1pt\"");
    End(s);
    Text(s);
    Size(s, 1);
    End(s);
    StyleEnd(s);
    // Pictures: centred, the PDF's 10 points below.
    StyleStart(s, "Figure", nullptr, "paragraph", "Standard", "Text_20_body");
    Paragraph(s);
    Margins(s, 5, 10);
    Lit(s, " fo:text-align=\"center\"");
    End(s);
    StyleEnd(s);
    // Table cells at the PDF's 9.6 points, in a table of many words smaller (kTableLooks); the header row bold.
    for (size_t look = 0; look < 3; look++) {
        std::string name = "Table_20_Contents", display = "Table Contents", heading = "Table_20_Heading", shown = "Table Heading";
        if (look != 0) {
            for (std::string* const id : { &name, &heading }) *id += std::string("_20_") + kTableSizes[look];
            for (std::string* const id : { &display, &shown }) *id += std::string(" ") + kTableSizes[look];
        }
        StyleStart(s, name.c_str(), display.c_str(), "paragraph", look == 0 ? "Standard" : "Table_20_Contents");
        Paragraph(s);
        leading(kTableLooks[look].size, kCellLineHeight, 1.265);
        End(s);
        Text(s);
        Size(s, kTableLooks[look].size);
        End(s);
        StyleEnd(s);
        StyleStart(s, heading.c_str(), shown.c_str(), "paragraph", name.c_str());
        Text(s);
        Weight(s);
        End(s);
        StyleEnd(s);
    }
    // Notes at 0.85 of the body size, their numbers raised.
    const char* const noteStyle = in.footnotes ? "Footnote" : "Endnote";
    StyleStart(s, noteStyle, nullptr, "paragraph", "Standard");
    Paragraph(s);
    Margins(s, 0, 3);
    resized(layout.bodySize * kNoteFactor);
    End(s);
    Text(s);
    Size(s, layout.bodySize * kNoteFactor);
    End(s);
    StyleEnd(s);
    // The table of contents: its own heading, not listed in it; its entries, indented from its top
    // level, their page numbers at the right edge once a reader adds them.
    if (in.contentsTop != 0) {
        StyleStart(s, "Contents_20_Heading", "Contents Heading", "paragraph", "Heading", "Text_20_body");
        Paragraph(s);
        Margins(s, 12, 8);
        resized(kHeadingSizes[0]);
        End(s);
        Text(s);
        Size(s, kHeadingSizes[0]);
        End(s);
        StyleEnd(s);
        for (int level = 1; level <= 9; level++) {
            std::string name = "Contents_20_", display = "Contents ";
            name += static_cast<char>('0' + level);
            display += static_cast<char>('0' + level);
            StyleStart(s, name.c_str(), display.c_str(), "paragraph", "Standard");
            Paragraph(s);
            const double indent = 11.0 * std::max(0, level - in.contentsTop);
            Attribute(s, "fo:margin-left", indent);
            Margins(s, 0, 3);
            Lit(s, "><style:tab-stops><style:tab-stop style:type=\"right\" style:leader-style=\"dotted\" "
                   "style:leader-text=\".\"");
            Attribute(s, "style:position", layout.textWidth - indent);
            Lit(s, "/></style:tab-stops></style:paragraph-properties>");
            StyleEnd(s);
        }
        CharacterStyle(s, "Index_20_Link", "Index Link", "");
    }
    // A header's and a footer's fields left, centred and right at tab stops, a theme's in the muted
    // colour; --page-numbers alone in the text's.
    for (const char* name : { "Header", "Footer" }) {
        StyleStart(s, name, nullptr, "paragraph", "Standard");
        Paragraph(s);
        resized(kBandSize);
        Lit(s, "><style:tab-stops><style:tab-stop style:type=\"center\"");
        Attribute(s, "style:position", layout.textWidth / 2);
        Lit(s, "/><style:tab-stop style:type=\"right\"");
        Attribute(s, "style:position", layout.textWidth);
        Lit(s, "/></style:tab-stops></style:paragraph-properties>");
        Text(s);
        Attribute(s, "fo:color", c.muted);
        Size(s, kBandSize);
        End(s);
        StyleEnd(s);
    }

    std::string properties;
    CharacterStyle(s, "Strong_20_Emphasis", "Strong Emphasis",
        " fo:font-weight=\"bold\" style:font-weight-asian=\"bold\" style:font-weight-complex=\"bold\"");
    CharacterStyle(s, "Emphasis", nullptr,
        " fo:font-style=\"italic\" style:font-style-asian=\"italic\" style:font-style-complex=\"italic\"");
    CharacterStyle(s, "Strikethrough", nullptr, " style:text-line-through-style=\"solid\" style:text-line-through-type=\"single\"");
    CharacterStyle(s, "Underline", nullptr,
        " style:text-underline-style=\"solid\" style:text-underline-width=\"auto\" style:text-underline-color=\"font-color\"");
    Attribute(properties, "fo:background-color", c.mark);
    CharacterStyle(s, "Highlight", nullptr, properties.c_str());
    CharacterStyle(s, "Superscript", nullptr, " style:text-position=\"super 65%\"");
    CharacterStyle(s, "Subscript", nullptr, " style:text-position=\"sub 65%\"");
    properties = std::string(" style:font-name=\"Code\" style:font-name-complex=\"Code\"") + kNoLanguage;
    Attribute(properties, "fo:background-color", c.codeFill);
    CharacterStyle(s, "Source_20_Link", "Source Link", properties.c_str());   // code in a link: the link's colour
    Attribute(properties, "fo:color", c.codeText);
    CharacterStyle(s, "Source_20_Text", "Source Text", properties.c_str());
    // Highlighted code: a style a colour of GitHub's light theme (kCodeColorOfClass).
    for (int index = 1; index <= 9; index++) {
        std::string name = "Code";
        name += static_cast<char>('0' + index);
        properties.clear();
        Attribute(properties, "fo:color", c.tokens[index]);
        CharacterStyle(s, name.c_str(), nullptr, properties.c_str());
    }
    properties = " style:text-underline-style=\"solid\" style:text-underline-width=\"auto\" style:text-underline-color=\"font-color\"";
    Attribute(properties, "fo:color", c.link);
    CharacterStyle(s, "Internet_20_link", "Internet link", properties.c_str());
    CharacterStyle(s, "Visited_20_Internet_20_Link", "Visited Internet Link", properties.c_str());
    std::string anchor = noteStyle, symbol = noteStyle, anchorShown = noteStyle, symbolShown = noteStyle;
    anchor += "_20_anchor";
    anchorShown += " anchor";
    symbol += "_20_Symbol";
    symbolShown += " Symbol";
    CharacterStyle(s, anchor.c_str(), anchorShown.c_str(), " style:text-position=\"super 65%\"");
    // The number in front of a note: "1." in the link's colour, as the PDF's.
    properties.clear();
    Attribute(properties, "fo:color", c.link);
    CharacterStyle(s, symbol.c_str(), symbolShown.c_str(), properties.c_str());

    // Frames: formulas, pictures and the cover's foot, without space around them.
    for (const char* name : { "Formula", "Graphics", "Frame" }) {
        StyleStart(s, name, nullptr, "graphic", nullptr);
        Lit(s, "<style:graphic-properties text:anchor-type=\"as-char\" svg:y=\"0pt\" fo:margin-left=\"0pt\" fo:margin-right=\"0pt\" "
               "fo:margin-top=\"0pt\" fo:margin-bottom=\"0pt\" style:vertical-pos=\"top\" style:vertical-rel=\"baseline\" "
               "fo:padding=\"0pt\" fo:border=\"none\"/>");
        StyleEnd(s);
    }
    ListStyle(s, "Bullets", ListKind::Bullets);
    ListStyle(s, "Numbers", ListKind::Numbers);
    ListStyle(s, "Tasks", ListKind::Tasks);
    // Both kinds of notes numbered 1, 2, 3.
    for (const char* kind : { "Footnote", "Endnote" }) {
        const bool foot = kind[0] == 'F';
        Lit(s, "<text:notes-configuration text:note-class=\"");
        s += foot ? "footnote" : "endnote";
        if (kind == std::string_view(noteStyle)) {
            Lit(s, "\" text:default-style-name=\"");
            s += kind;
            Lit(s, "\" text:citation-style-name=\"");
            s += symbol;
            Lit(s, "\" text:citation-body-style-name=\"");
            s += anchor;
        }
        Lit(s, "\" text:master-page-name=\"Standard\" style:num-suffix=\". \" style:num-format=\"1\" text:start-value=\"0\"");
        if (foot) Lit(s, " text:footnotes-position=\"page\" text:start-numbering-at=\"document\"");
        Lit(s, "/>");
    }
    Lit(s, "</office:styles>");
}

// How high the text of a header or footer is: a line, or the logo in it.
double BandHeight(const std::string_view (&fields)[3], const Theme& theme, const Layout& layout) {
    double height = kBandSize * 1.35;
    if (theme.logo == kNone) return height;
    for (const std::string_view field : fields) {
        if (field == "{logo}") height = std::max(height, std::min(layout.margin / 2.0, 24.0));
    }
    return height;
}

// A page layout: the PDF's page size and margins, a header and a footer half a margin from the
// edge, the text where it is without them.
void PageLayout(std::string& s, const char* name, const Layout& layout, double header, double footer) {
    Lit(s, "<style:page-layout style:name=\"");
    s += name;
    Lit(s, "\"><style:page-layout-properties");
    Attribute(s, "fo:page-width", layout.pageWidth);
    Attribute(s, "fo:page-height", layout.pageHeight);
    s += layout.pageWidth > layout.pageHeight ? " style:print-orientation=\"landscape\"" : " style:print-orientation=\"portrait\"";
    const double half = layout.margin / 2.0;
    Attribute(s, "fo:margin-top", header > 0 ? half : layout.margin);
    Attribute(s, "fo:margin-bottom", footer > 0 ? half : layout.margin);
    Attribute(s, "fo:margin-left", layout.margin);
    Attribute(s, "fo:margin-right", layout.margin);
    // The PDF's rule over the notes at the foot of a page.
    Lit(s, "><style:footnote-sep style:width=\"0.5pt\" style:distance-before-sep=\"6pt\" style:distance-after-sep=\"6pt\" "
           "style:line-style=\"solid\" style:adjustment=\"left\" style:rel-width=\"30%\" style:color=\"#808080\"/>"
           "</style:page-layout-properties>");
    if (header > 0) {
        Lit(s, "<style:header-style><style:header-footer-properties");
        Attribute(s, "fo:min-height", std::max(half, header));
        Attribute(s, "fo:margin-bottom", std::max(0.0, half - header));
        Lit(s, "/></style:header-style>");
    }
    if (footer > 0) {
        Lit(s, "<style:footer-style><style:header-footer-properties");
        Attribute(s, "fo:min-height", std::max(half, footer));
        Attribute(s, "fo:margin-top", std::max(0.0, half - footer));
        Lit(s, "/></style:footer-style>");
    }
    Lit(s, "</style:page-layout>");
}

// A header's or footer's paragraph: its left, centre and right fields at the style's tab stops, a
// field that is just {logo} the logo, as high as the PDF draws it (half the margin, at most 24
// points) and no wider than its third of the line; {pages} the count of the document's pages, after
// a cover the number of its last (Builder::MarkEnd).
void Band(std::string& s, const char* style, const std::string_view (&fields)[3], const Theme& theme, const ExportParse& parse,
    const Layout& layout, Builder& builder) {
    Lit(s, "<text:p text:style-name=\"");
    s += style;
    Lit(s, "\">");
    const size_t limit = static_cast<size_t>(layout.textWidth / 0.9) * 4 + 64;
    const int used = !fields[0].empty() + !fields[1].empty() + !fields[2].empty();
    const size_t last = !fields[2].empty() ? 2 : !fields[1].empty() ? 1 : 0;
    for (size_t index = 0; index <= last; index++) {
        if (index > 0) Lit(s, "<text:tab/>");
        if (fields[index] == "{logo}") {
            if (theme.logo == kNone) continue;
            double height = std::min(layout.margin / 2.0, 24.0), width = 0;
            FitLogo(builder.pictures.all[theme.logo], used > 1 ? layout.textWidth / 3.0 : layout.textWidth, height, width);
            builder.WritePicture(s, theme.logo, width, height, std::string_view());
            continue;
        }
        for (const BandPiece& piece : BandPieces(fields[index], parse, limit)) {
            if (piece.kind == BandPiece::Text) {
                AppendXmlText(s, piece.text);
            } else if (piece.kind == BandPiece::Page) {
                Lit(s, "<text:page-number text:select-page=\"current\">1</text:page-number>");
            } else if (theme.cover) {
                Lit(s, "<text:bookmark-ref text:reference-format=\"page\" text:ref-name=\"_end\">1</text:bookmark-ref>");
            } else {
                Lit(s, "<text:page-count>1</text:page-count>");
            }
        }
    }
    Lit(s, "</text:p>");
}

void StylesFile(std::string& s, const StyleInputs& in) {
    s.reserve(32000);
    s += kXmlStart;
    Lit(s, "<office:document-styles");
    s += kNamespaces;
    FontFaces(s, in.family, in.faces, static_cast<AsianText>(in.asian));
    NamedStyles(s, in);
    Lit(s, "<office:automatic-styles>");
    PageLayout(s, "Page", in.layout, in.header, in.footer);
    if (in.cover) PageLayout(s, "CoverPage", in.layout, 0, 0);
    // The header and footer hold pictures of the frame style content.xml has as fr2.
    Lit(s, "<style:style style:name=\"fr2\" style:family=\"graphic\" style:parent-style-name=\"Graphics\"><style:graphic-properties "
           "style:vertical-pos=\"top\" style:vertical-rel=\"baseline\"/></style:style>"
           "</office:automatic-styles><office:master-styles><style:master-page style:name=\"Standard\" "
           "style:page-layout-name=\"Page\">");
    if (in.headerText != nullptr) {
        Lit(s, "<style:header>");
        s += *in.headerText;
        Lit(s, "</style:header>");
    }
    if (in.footerText != nullptr) {
        Lit(s, "<style:footer>");
        s += *in.footerText;
        Lit(s, "</style:footer>");
    }
    Lit(s, "</style:master-page>");
    if (in.cover) {
        Lit(s, "<style:master-page style:name=\"Cover\" style:page-layout-name=\"CoverPage\" style:next-style-name=\"Standard\"/>");
    }
    Lit(s, "</office:master-styles></office:document-styles>");
}

PackageEntry StylesPart(const Colors& colors, const Layout& layout, const ExportParse& parse, Builder& builder, const Theme& theme,
    AsianText asian) {
    StyleInputs in;
    in.colors = colors;
    in.layout = layout;
    std::string header, footer;
    if (theme.hasHeader) {
        in.header = BandHeight(theme.header, theme, layout);
        Band(header, "Header", theme.header, theme, parse, layout, builder);
        in.headerText = &header;
    }
    if (theme.hasFooter) {
        in.footer = BandHeight(theme.footer, theme, layout);
        Band(footer, "Footer", theme.footer, theme, parse, layout, builder);
        in.footerText = &footer;
    }
    if (!parse.front.lang.empty()) in.lang = &parse.front.lang;
    if (!theme.family.empty()) in.family = &theme.family;
    in.faces = theme.faces.size();
    if (builder.tableOfContents) in.contentsTop = builder.contentsTop;
    in.footnotes = builder.footnotes;
    in.cover = theme.cover;
    in.asian = static_cast<int>(asian);
    StyleInputs plain;
    plain.layout = MakeLayout(PdfOptions());
    PartWriter part("styles.xml", builder.whole, true);
    if (SameInputs(in, plain)) part.KnownEnd(KnownPart::OdtStyles, [&] { StylesFile(part.Text(), in); });
    else StylesFile(part.Text(), in);
    return part.Take();
}

// ---- the cover ------------------------------------------------------------------------------------
// A theme's cover, a page of its own before the text, as the PDF draws it (ThemeCoverStream): the
// logo from a fifth of the page down, the title from 38 % down over a short rule in the accent
// colour, the subject, and the author and the date in a frame at the foot of the text area. What
// the document does not give is left out.
void WriteCover(Builder& builder, const Theme& theme, const ExportParse& parse, const Layout& layout, const Colors& c) {
    std::string& s = builder.body;
    std::string& a = builder.automatic;
    const PdfOptions& options = parse.Options();
    const PdfTheme::Palette& palette = options.theme.palette;
    const auto colorOf = [&options](int32_t themed, uint32_t grey) {
        const uint32_t rgb = themed >= 0 ? static_cast<uint32_t>(themed) : grey;
        return options.blackText ? Grey(rgb) : rgb;
    };
    bool first = true;   // the first paragraph begins the cover's master page
    // Begins a paragraph of a style of its own, `name`: `before` points over it, centred, its text
    // `size` points in `rgb`.
    const auto begin = [&](const char* name, const char* parent, double before, double size, uint32_t rgb) {
        Lit(a, "<style:style style:name=\"");
        a += name;
        Lit(a, "\" style:family=\"paragraph\" style:parent-style-name=\"");
        a += parent;
        a += '"';
        if (first) Lit(a, " style:master-page-name=\"Cover\"");
        Lit(a, ">");
        Paragraph(a);
        // The text's pages count from 1: a page before them that had an odd number too would be
        // followed by an empty one.
        if (first) Lit(a, " style:page-number=\"0\"");
        first = false;
        Margins(a, before, 0);
        Lit(a, " fo:text-align=\"center\"");
        End(a);
        Text(a);
        Attribute(a, "fo:color", rgb);
        Size(a, size);
        End(a);
        StyleEnd(a);
        Lit(s, "<text:p text:style-name=\"");
        s += name;
        Lit(s, "\">");
    };
    const bool author = HasText(parse.front.author);
    const bool date = HasText(parse.front.date);
    // The author over the date: their frame, at the first paragraph, ends 36 points over the text
    // area's bottom.
    std::string foot;
    if (author || date) {
        Lit(a, "<style:style style:name=\"CoverFoot\" style:family=\"graphic\" style:parent-style-name=\"Frame\">"
               "<style:graphic-properties style:vertical-pos=\"from-top\" style:vertical-rel=\"page\" "
               "style:horizontal-pos=\"center\" style:horizontal-rel=\"page\" style:wrap=\"run-through\" "
               "style:number-wrapped-paragraphs=\"no-limit\" fo:margin-top=\"0pt\"/></style:style>");
        const double height = (author ? 12.0 * 1.35 : 0.0) + (date ? 11.0 * 1.35 : 0.0);
        Lit(foot, "<draw:frame draw:style-name=\"CoverFoot\" draw:name=\"CoverFoot\" text:anchor-type=\"paragraph\"");
        Attribute(foot, "svg:y", layout.pageHeight - layout.margin - 30.0 - height);
        Attribute(foot, "svg:width", layout.textWidth);
        Lit(foot, " draw:z-index=\"0\"><draw:text-box");
        Attribute(foot, "fo:min-height", height);
        Lit(foot, ">");
        const auto line = [&](const char* name, const std::string& text, double size, uint32_t rgb) {
            Lit(a, "<style:style style:name=\"");
            a += name;
            Lit(a, "\" style:family=\"paragraph\" style:parent-style-name=\"Standard\">");
            Paragraph(a);
            Lit(a, " fo:text-align=\"center\"");
            End(a);
            Text(a);
            Attribute(a, "fo:color", rgb);
            Size(a, size);
            End(a);
            StyleEnd(a);
            Lit(foot, "<text:p text:style-name=\"");
            foot += name;
            Lit(foot, "\">");
            AppendXmlText(foot, text);
            Lit(foot, "</text:p>");
        };
        if (author) line("CoverAuthor", parse.front.author, 12, colorOf(palette.fg, 0x262626));
        if (date) line("CoverDate", parse.front.date, 11, colorOf(palette.muted, 0x666666));
        Lit(foot, "</draw:text-box></draw:frame>");
    }
    double y = layout.margin;   // from the page's top, where the next paragraph starts
    if (theme.logo != kNone) {
        double height = std::min(72.0, layout.pageHeight * 0.12), width = 0;
        FitLogo(builder.pictures.all[theme.logo], layout.textWidth * 0.6, height, width);
        const double before = std::max(0.0, layout.pageHeight * 0.2 - y);
        begin("CoverLogo", "Standard", before, layout.bodySize, c.text);
        s += foot;
        foot.clear();
        builder.WritePicture(s, theme.logo, width, height, std::string_view());
        Lit(s, "</text:p>");
        y += before + height + layout.bodySize * 0.4;
    }
    // The first text line's top: its baseline 38 % down, as the PDF's.
    const double top = std::max(0.0, layout.pageHeight * 0.38 - 25.0 - y);
    const bool title = HasText(parse.title);
    if (title) {
        begin("CoverTitle", "Title", top, 28, c.heading);
        s += foot;
        foot.clear();
        AppendXmlText(s, parse.title);
        Lit(s, "</text:p>");
        // The rule: 120 points (at most 30 % of the line) wide, 1.5 thick.
        const double indent = (layout.textWidth - std::min(120.0, layout.textWidth * 0.3)) / 2;
        Lit(a, "<style:style style:name=\"CoverRule\" style:family=\"paragraph\" style:parent-style-name=\"Standard\">");
        Paragraph(a);
        Margins(a, 12, 0);
        Attribute(a, "fo:margin-left", indent);
        Attribute(a, "fo:margin-right", indent);
        Lit(a, " fo:padding=\"0pt\" fo:border-bottom=\"none\" fo:border-left=\"none\" fo:border-right=\"none\"");
        Border(a, "-top", 1.5, c.rule);
        End(a);
        Text(a);
        Size(a, 2);
        End(a);
        StyleEnd(a);
        Lit(s, "<text:p text:style-name=\"CoverRule\"/>");
    }
    if (HasText(parse.front.subject)) {
        begin("CoverSubject", "Standard", title ? 18 : top, 15, colorOf(palette.muted, 0x4D4D4D));
        s += foot;
        foot.clear();
        AppendXmlText(s, parse.front.subject);
        Lit(s, "</text:p>");
    }
    if (first) {   // nothing but the foot, or nothing at all
        begin("CoverEmpty", "Standard", 0, layout.bodySize, c.text);
        s += foot;
        Lit(s, "</text:p>");
    }
    builder.BeginText();
}

// ---- the package ----------------------------------------------------------------------------------
// meta.xml: what the front matter says, as the PDF's /Info has it.
PackageEntry MetaFile(const ExportParse& parse, bool whole) {
    PartWriter part("meta.xml", whole);
    std::string& s = part.Text();
    part.Known(KnownPart::OdtMeta, [&s] {
        s += kXmlStart;
        Lit(s, "<office:document-meta xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
               "xmlns:meta=\"urn:oasis:names:tc:opendocument:xmlns:meta:1.0\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
               "office:version=\"1.3\"><office:meta><meta:generator>RayoMD/");
    });
    Lit(s, RAYOMD_VERSION "</meta:generator>");
    const auto element = [&s](const char* name, std::string_view text) {
        if (!HasText(text)) return;
        s += '<';
        s += name;
        s += '>';
        AppendXmlText(s, text);
        Lit(s, "</");
        s += name;
        s += '>';
    };
    const DocumentMetadata& front = parse.front;
    element("dc:title", parse.title);
    element("dc:subject", front.subject);
    element("meta:initial-creator", front.author);
    element("dc:creator", front.author);
    for (size_t at = 0; at < front.keywords.size();) {   // joined with ", " (FrontMatterMetadata)
        const size_t end = std::min(front.keywords.find(", ", at), front.keywords.size());
        element("meta:keyword", std::string_view(front.keywords).substr(at, end - at));
        at = end + 2;
    }
    element("dc:language", front.lang);
    const auto dates = [&](std::string_view date) {
        element("meta:creation-date", date);
        element("dc:date", date);
        Lit(s, "</office:meta></office:document-meta>");
    };
    const std::string date = PackageDate(front);
    if (date == kNoDate) part.KnownEnd(KnownPart::OdtMetaDates, [&] { dates(kNoDate); });
    else dates(date);
    return part.Take();
}

// settings.xml: what LibreOffice would else take for a document of its early versions: the space
// between paragraphs is that after the one and before the next, tabs are measured from the indent,
// endnotes follow the text, letters are as far apart as their font has them (not rounded to a printer's
// 600 dots to the inch), embedded `fonts` stay embedded.
void SettingsFile(std::string& s, bool fonts) {
    s += kXmlStart;
    Lit(s, "<office:document-settings xmlns:office=\"urn:oasis:names:tc:opendocument:xmlns:office:1.0\" "
           "xmlns:config=\"urn:oasis:names:tc:opendocument:xmlns:config:1.0\" xmlns:ooo=\"http://openoffice.org/2004/office\" "
           "office:version=\"1.3\"><office:settings><config:config-item-set config:name=\"ooo:configuration-settings\">");
    const auto item = [&s](const char* name, bool value) {
        Lit(s, "<config:config-item config:name=\"");
        s += name;
        Lit(s, "\" config:type=\"boolean\">");
        s += value ? "true" : "false";
        Lit(s, "</config:config-item>");
    };
    for (const char* name : { "AddParaTableSpacing", "AddParaTableSpacingAtStart", "AddParaSpacingToTableCells",
                              "AddParaLineSpacingToTableCells", "PropLineSpacingShrinksFirstLine", "TabsRelativeToIndent",
                              "ContinuousEndnotes", "MathBaselineAlignment" }) {
        item(name, true);
    }
    Lit(s, "<config:config-item config:name=\"PrinterIndependentLayout\" config:type=\"string\">high-resolution</config:config-item>");
    if (fonts) item("EmbedFonts", true);
    Lit(s, "</config:config-item-set></office:settings></office:document-settings>");
}

PackageEntry SettingsPart(bool fonts, bool whole) {
    PartWriter part("settings.xml", whole, true);
    if (fonts) SettingsFile(part.Text(), true);
    else part.KnownEnd(KnownPart::OdtSettings, [&part] { SettingsFile(part.Text(), false); });
    return part.Take();
}

void ManifestFile(std::string& s, const std::vector<PackageEntry>& entries, const Builder& builder, const Theme& theme) {
    s.reserve(1000 + entries.size() * 200);
    s += kXmlStart;
    Lit(s, "<manifest:manifest xmlns:manifest=\"urn:oasis:names:tc:opendocument:xmlns:manifest:1.0\" manifest:version=\"1.3\">"
           "<manifest:file-entry manifest:full-path=\"/\" manifest:version=\"1.3\" manifest:media-type=\"");
    s += kMimeType;
    Lit(s, "\"/>");
    const auto file = [&s](std::string_view path, const char* type) {
        XmlTail w(s);
        w.Lit("<manifest:file-entry manifest:full-path=\"");
        w.Bytes(path);
        w.Lit("\" manifest:media-type=\"");
        w.Bytes(type, std::char_traits<char>::length(type));
        w.Lit("\"/>");
    };
    // The entries after mimetype, in their order (Assemble): the XML files, the formulas, the fonts,
    // the pictures.
    const size_t formulas = builder.formulas.size();
    const size_t pictures = builder.pictures.all.size();
    const size_t firstFormula = entries.size() - pictures - theme.faces.size() - formulas;
    for (size_t index = 1; index < entries.size(); index++) {
        const std::string& name = entries[index].name;
        if (index < firstFormula) {
            file(name, "text/xml");
        } else if (index < firstFormula + formulas) {
            file(std::string_view(name).substr(0, name.find('/') + 1), "application/vnd.oasis.opendocument.formula");
            file(name, "text/xml");
        } else if (index < firstFormula + formulas + theme.faces.size()) {
            file(name, "application/x-font-ttf");
        } else {
            file(name, builder.pictures.all[index - (entries.size() - pictures)].type);
        }
    }
    Lit(s, "</manifest:manifest>");
}

// The files of the ODT once its text is written.
BuildResult Assemble(const ExportParse& parse, const Colors& colors, const Layout& layout, Builder& builder, Theme& theme,
    std::vector<PackageEntry>& entries) {
    const PdfOptions& options = parse.Options();
    if (builder.cancelled || CancelSet(options.cancel)) return { BuildError::Cancelled };
    if (builder.tooLarge) return { BuildError::OutputTooLarge };
    if (theme.cover) {
        for (const auto* fields : { &theme.header, &theme.footer }) {
            for (const std::string_view field : *fields) theme.pages = theme.pages || field.find("{pages}") != std::string_view::npos;
        }
        if (theme.pages) builder.MarkEnd();
    }
    // The automatic styles before the text that names them.
    const AsianText asian = parse.Asian();
    PartWriter head("content.xml", builder.whole || builder.apart || builder.stream);
    const auto start = [&head, asian](const std::string* family, size_t faces) {
        head.Text() += kXmlStart;
        Lit(head.Text(), "<office:document-content");
        head.Text() += kNamespaces;
        FontFaces(head.Text(), family, faces, asian);
        Lit(head.Text(), "<office:automatic-styles>");
    };
    if (theme.family.empty() && asian == AsianText::None) head.Known(KnownPart::OdtContent, [&] { start(nullptr, 0); });
    else start(theme.family.empty() ? nullptr : &theme.family, theme.faces.size());
    head.Text() += builder.automatic;
    Lit(head.Text(), "</office:automatic-styles><office:body><office:text>");
    std::string content = std::move(builder.body);
    Lit(content, "</office:text></office:body></office:document-content>");
    // A long text's data stand apart from the head's, also where no stream took it: the same bytes on any number of CPUs.
    if (builder.apart && !builder.stream) builder.stream = EntryStream::Here(options.cancel, builder.whole);
    if (builder.stream) {
        builder.stream->Complete(content, std::move(head.Text()));
    } else {
        content.insert(0, head.Text());
        head.Text() = std::move(content);
    }
    std::vector<Picture>& pictures = builder.pictures.all;
    entries.clear();
    entries.reserve(8 + builder.formulas.size() + pictures.size() + theme.faces.size());
    entries.push_back({ "mimetype", kMimeType, false });
    entries.push_back(head.Take());
    if (builder.stream) entries.back().known.clear();   // the stream has all of it
    entries.back().stream = std::move(builder.stream);
    entries.push_back(StylesPart(colors, layout, parse, builder, theme, asian));
    entries.push_back(MetaFile(parse, builder.whole));
    entries.push_back(SettingsPart(!theme.faces.empty(), builder.whole));
    for (size_t index = 0; index < builder.formulas.size(); index++) {
        std::string name = "Formula";
        AppendUnsigned(name, index + 1);
        Lit(name, "/content.xml");
        entries.push_back({ std::move(name), std::move(builder.formulas[index]), true });
    }
    for (size_t index = 0; index < theme.faces.size(); index++) {
        std::string name = "Fonts/";
        AppendUnsigned(name, index + 1);
        Lit(name, ".ttf");
        entries.push_back({ std::move(name), std::move(theme.faces[index].bytes), true });
    }
    for (size_t index = 0; index < pictures.size(); index++) {
        std::string name = "Pictures/";
        AppendUnsigned(name, index + 1);
        name += '.';
        name += pictures[index].extension;
        entries.push_back({ std::move(name), std::move(pictures[index].data), false });
        entries.back().held = std::move(pictures[index].held);
        entries.back().file = std::move(pictures[index].file);
    }
    // Without formulas, fonts and pictures every manifest is the same.
    const bool plain = builder.formulas.empty() && theme.faces.empty() && pictures.empty();
    PartWriter manifest("META-INF/manifest.xml", builder.whole);
    const auto write = [&] { ManifestFile(manifest.Text(), entries, builder, theme); };
    if (plain) manifest.KnownEnd(KnownPart::OdtManifest, write);
    else write();
    entries.push_back(manifest.Take());
    BuildResult result;
    result.failedImages = builder.pictures.failures.Count();
    result.photosLeft = builder.pictures.photos.asTheyAre;
    return result;
}

// The ODT of what `parse` read.
BuildResult Write(const ExportParse& parse, std::vector<PackageEntry>& entries, EntriesFor use) {
    const PdfOptions& options = parse.Options();
    const Colors colors = MakeColors(options);
    const Layout layout = MakeLayout(options);
    Builder builder(options, colors, layout, parse, use == EntriesFor::Reading);
    builder.pictures.keepFiles = use == EntriesFor::Filing;
    Theme theme = MakeTheme(options, builder);
    // A book's title on a page of its own (a cover holds it instead), then its table of contents
    // with --toc, as the PDF has them.
    if (theme.cover) WriteCover(builder, theme, parse, layout, colors);
    else if (parse.book != nullptr && !parse.book->title.empty()) builder.WriteTitlePage(parse.book->title);
    if (parse.contentsPage) builder.WriteContentsPage();
    size_t part = 0;
    for (size_t index = 0; index <= builder.files.size() && !builder.cancelled && !builder.tooLarge; index++) {
        for (; part < parse.parts.size() && parse.parts[part].file == index; part++) builder.WritePart(*parse.parts[part].title);
        if (index < builder.files.size()) builder.Write(index);
    }
    return Assemble(parse, colors, layout, builder, theme, entries);
}

template <typename Source>
BuildResult ReadAndWrite(const Source& source, const PdfOptions& options, std::vector<PackageEntry>& entries, EntriesFor use) {
    entries.clear();
    ExportParse parse(options, false, true);
    const BuildError error = parse.Read(source);
    return error == BuildError::None ? Write(parse, entries, use) : BuildResult{ error };
}

} // namespace

BuildResult BuildOdtEntries(const std::string& markdown, const PdfOptions& options, std::vector<PackageEntry>& entries) {
    return ReadAndWrite(markdown, options, entries, EntriesFor::Reading);
}

BuildResult BuildBookOdtEntries(const Book& book, const PdfOptions& options, std::vector<PackageEntry>& entries) {
    return ReadAndWrite(book, options, entries, EntriesFor::Reading);
}

} // namespace TinyPdf::Internal

namespace TinyPdf {

BuildResult BuildOdt(const std::string& markdown, const PdfOptions& options, RayoMd::File::Pieces& output) {
    std::vector<Internal::PackageEntry> entries;
    const BuildResult result = Internal::ReadAndWrite(markdown, options, entries, Internal::EntriesOf(output));
    return Internal::ZipPackage(result, entries, output, options.cancel);
}

BuildResult BuildOdt(const std::string& markdown, const PdfOptions& options, std::string& odtBytes) {
    if (&markdown == &odtBytes) {
        const std::string source = markdown;
        return BuildOdt(source, options, odtBytes);
    }
    RayoMd::File::Pieces whole(odtBytes);
    return BuildOdt(markdown, options, whole);
}

BuildResult BuildBookOdt(const Book& book, const PdfOptions& options, RayoMd::File::Pieces& output) {
    std::vector<Internal::PackageEntry> entries;
    const BuildResult result = Internal::ReadAndWrite(book, options, entries, Internal::EntriesOf(output));
    return Internal::ZipPackage(result, entries, output, options.cancel);
}

BuildResult BuildBookOdt(const Book& book, const PdfOptions& options, std::string& odtBytes) {
    RayoMd::File::Pieces whole(odtBytes);
    return BuildBookOdt(book, options, whole);
}

} // namespace TinyPdf
