// SPDX-License-Identifier: Apache-2.0

#include "docx.h"
#include "docx_body.h"

#include "export_pieces.h"
#include "font_names.h"
#include "table_columns.h"
#include "../common/exact_math.h"
#ifdef RAYOMD_VIEWER
#include "build_session.h"
#include "docx_source.h"
#endif

#include <algorithm>
#include <memory>

// A DOCX's build: the parse, the body and notes (docx_body.cpp), the package's other parts
// (content types, relationships, styles, settings, numbering, footer, properties) and the ZIP.
// Contract: docs/development/native_docx.md.

namespace TinyPdf::Internal {

using namespace Docx;

namespace {

// The namespaces of the document and its notes: WordprocessingML, relationships, DrawingML's
// inline pictures and Office Math.
constexpr char kNamespaces[] =
    " xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\""
    " xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\""
    " xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\""
    " xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\""
    " xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\""
    " xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\"";
constexpr char kWordNamespace[] = " xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"";
// Courier New and Arial: Courier's and Helvetica's metrics, which the PDF's standard fonts have,
// on every system Word runs on (LibreOffice takes Liberation Mono and Sans for them).
constexpr char kTextFont[] = "Arial";
constexpr char kCodeFont[] = "Courier New";

// ---- styles ---------------------------------------------------------------------------------------
void AppendInt(std::string& out, long long value) {
    if (value < 0) {
        out += '-';
        value = -value;
    }
    AppendUnsigned(out, static_cast<uint64_t>(value));
}

// A style's start: its type, id, Word's name for it (by which Word takes a built-in style), what it
// is based on, the style of the paragraph after it, whether Word's gallery shows it.
void StyleStart(std::string& s, const char* type, const char* id, const char* name, const char* basedOn,
    const char* next, bool gallery) {
    Lit(s, "<w:style w:type=\"");
    s += type;
    Lit(s, "\" w:styleId=\"");
    s += id;
    Lit(s, "\"><w:name w:val=\"");
    s += name;
    Lit(s, "\"/>");
    if (basedOn != nullptr) {
        Lit(s, "<w:basedOn w:val=\"");
        s += basedOn;
        Lit(s, "\"/>");
    }
    if (next != nullptr) {
        Lit(s, "<w:next w:val=\"");
        s += next;
        Lit(s, "\"/>");
    }
    if (gallery) Lit(s, "<w:qFormat/>");
}

void Color(std::string& s, uint32_t rgb) {
    Lit(s, "<w:color w:val=\"");
    AppendHexColor(s, rgb);
    Lit(s, "\"/>");
}

void Size(std::string& s, int halfPoints) {
    Lit(s, "<w:sz w:val=\"");
    AppendInt(s, halfPoints);
    Lit(s, "\"/><w:szCs w:val=\"");
    AppendInt(s, halfPoints);
    Lit(s, "\"/>");
}

void Shading(std::string& s, uint32_t rgb) {
    Lit(s, "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"");
    AppendHexColor(s, rgb);
    Lit(s, "\"/>");
}

// `eastAsia`: the font of East Asian characters, null for the one that is the text's by default.
void Fonts(std::string& s, const char* font, const char* eastAsia = nullptr) {
    Lit(s, "<w:rFonts w:ascii=\"");
    s += font;
    Lit(s, "\" w:hAnsi=\"");
    s += font;
    if (eastAsia != nullptr) {
        Lit(s, "\" w:eastAsia=\"");
        s += eastAsia;
    }
    Lit(s, "\" w:cs=\"");
    s += font;
    Lit(s, "\"/>");
}

// A box around a code block, of its fill's colour: the fill reaches past the text by `space` points.
void Box(std::string& s, uint32_t rgb) {
    Lit(s, "<w:pBdr>");
    for (const char* side : { "top", "left", "bottom", "right" }) {
        Lit(s, "<w:");
        s += side;
        Lit(s, " w:val=\"single\" w:sz=\"4\" w:space=\"4\" w:color=\"");
        AppendHexColor(s, rgb);
        Lit(s, "\"/>");
    }
    Lit(s, "</w:pBdr>");
    Shading(s, rgb);
}

// What the language tag of the front matter says of the text's scripts: Latin, East Asian (zh, ja,
// ko) or complex (ar, fa, he, ur), each with its attribute of w:lang; `asian` what the text itself says.
void Language(std::string& s, const std::string& tag, AsianText asian) {
    const std::string primary = tag.substr(0, tag.find('-'));
    const bool eastAsia = primary == "zh" || primary == "ja" || primary == "ko";
    const char* const attribute = eastAsia                                                                    ? "eastAsia"
                                : primary == "ar" || primary == "fa" || primary == "he" || primary == "ur" ? "bidi"
                                                                                                          : "val";
    if (tag.empty() && asian == AsianText::None) return;
    Lit(s, "<w:lang");
    if (!tag.empty()) {
        Lit(s, " w:");
        s += attribute;
        Lit(s, "=\"");
        AppendXmlText(s, tag, true);
        s += '"';
    }
    if (asian != AsianText::None && !eastAsia) {
        Lit(s, " w:eastAsia=\"");
        s += FontOf(asian).language;
        s += '-';
        s += FontOf(asian).region;
        s += '"';
    }
    Lit(s, "/>");
}

// ---- theme ----------------------------------------------------------------------------------------
// --embed-fonts: a face of the theme's font in word/fonts, obfuscated (Obfuscate).
struct EmbeddedFont {
    const char* element;   // "embedRegular", "embedBold", "embedItalic", "embedBoldItalic"
    std::string key;       // its GUID, "{XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}"
    std::string data;
};

// What a theme gives the package besides its colours: the family of its font (the text's), the
// faces embedded, the header and footer, the logo and the cover.
struct Theme {
    std::string family;                  // empty: Arial
    std::vector<EmbeddedFont> fonts;
    bool bands = false;                  // header or footer fields (else a footer is --page-numbers')
    bool header = false;
    bool footer = false;                 // footer fields or --page-numbers
    bool cover = false;
    uint32_t logo = kNone;               // its media index
};

// ECMA-376's obfuscation of an embedded font (part 1, 17.8.1), as Word and LibreOffice undo it: its
// first 32 bytes XOR the 16 bytes of its GUID `key` ("{...}"), taken pair by pair from the last.
void Obfuscate(std::string& font, std::string_view key) {
    static constexpr uint8_t kPairs[16] = { 35, 33, 31, 29, 27, 25, 22, 20, 17, 15, 12, 10, 7, 5, 3, 1 };
    const auto hex = [](char ch) { return static_cast<uint8_t>(ch <= '9' ? ch - '0' : (ch | 0x20) - 'a' + 10); };
    for (size_t index = 0; index < 16; index++) {
        const uint8_t value = static_cast<uint8_t>(hex(key[kPairs[index]]) << 4 | hex(key[kPairs[index] + 1]));
        font[index] = static_cast<char>(font[index] ^ value);
        font[index + 16] = static_cast<char>(font[index + 16] ^ value);
    }
}

// --embed-fonts: the theme's faces (ReadThemeFaces), each keyed by a GUID of its bytes.
void EmbedFonts(const PdfOptions& options, Theme& theme) {
    static constexpr const char* kElements[] = { "embedRegular", "embedBold", "embedItalic", "embedBoldItalic" };
    for (ThemeFace& face : ReadThemeFaces(options.theme, theme.family)) {
        std::string key = NameBasedUuid(face.bytes);
        for (char& ch : key) {
            if (ch >= 'a' && ch <= 'f') ch = static_cast<char>(ch - 'a' + 'A');
        }
        key = '{' + key + '}';
        Obfuscate(face.bytes, key);
        theme.fonts.push_back({ kElements[face.face], std::move(key), std::move(face.bytes) });
    }
}

Theme MakeTheme(const PdfOptions& options, Builder& builder) {
    const PdfTheme& t = options.theme;
    Theme theme;
    if (!t.fontPath.empty()) theme.family = FileFontFamily(t.fontPath);
    if (options.embedFonts && !theme.family.empty()) EmbedFonts(options, theme);
    const bool footerFields = !t.footerLeft.empty() || !t.footerCenter.empty() || !t.footerRight.empty();
    theme.header = !t.headerLeft.empty() || !t.headerCenter.empty() || !t.headerRight.empty();
    theme.bands = theme.header || footerFields;
    theme.footer = footerFields || options.pageNumbers;
    theme.cover = t.cover;
    bool logoField = false;
    for (const std::string* field : { &t.headerLeft, &t.headerCenter, &t.headerRight, &t.footerLeft, &t.footerCenter,
                                      &t.footerRight }) {
        logoField = logoField || *field == "{logo}";
    }
    if (theme.cover || logoField) theme.logo = builder.pictures.Logo();
    return theme;
}

// A theme's family for all scripts: the PDF sets all text in it.
void FamilyFonts(std::string& s, const std::string& family) {
    for (const char* attribute : { "<w:rFonts w:ascii=\"", "\" w:hAnsi=\"", "\" w:eastAsia=\"", "\" w:cs=\"" }) {
        s += attribute;
        AppendXmlText(s, family, true);
    }
    Lit(s, "\"/>");
}

int Twips(double points) {
    return static_cast<int>(RayoMd::ExactMath::LlRound(points * 20.0));
}

// All that styles.xml is made of: Styles sees nothing else.
struct StyleInputs {
    Colors colors = kStyleColors;
    int bodySize = Layout().bodySize;
    int bandWidth = 0;                       // the text's width under a theme's header or footer, 0 without them
    int contentsTop = 0;                     // Builder::contentsTop, 0 without a table of contents
    int footnotes = 0;                       // 1: notes at the foot of the page
    int asian = 0;                           // AsianText
    int unused = 0;
    const std::string* lang = nullptr;       // null: none
    const std::string* family = nullptr;     // of a theme's font; null: Arial
};
static_assert(std::has_unique_object_representations_v<StyleInputs>);   // no padding (SameInputs)

// styles.xml: every style the body names, after the document's defaults (Arial at the style's
// body size, the PDF's 1.35 line height), with the PDF's sizes, colours and spacing.
void Styles(std::string& s, const StyleInputs& in) {
    const Colors& c = in.colors;
    const AsianText asian = static_cast<AsianText>(in.asian);
    // A line's height is a multiple of the font's, and East Asian fonts have lines half as high again as Arial's: text in
    // such a script has lines at least as high as the PDF's, 1.35 times the size.
    const auto leading = [&s, asian](int halfPoints) {
        if (asian == AsianText::None) return;
        Lit(s, " w:line=\"");
        AppendInt(s, (halfPoints * 27 + 1) / 2);
        Lit(s, "\" w:lineRule=\"atLeast\"");
    };
    s.reserve(14000);
    s += kXmlHead;
    Lit(s, "<w:styles");
    s += kWordNamespace;
    Lit(s, "><w:docDefaults><w:rPrDefault><w:rPr>");
    if (in.family == nullptr) Fonts(s, kTextFont, asian != AsianText::None ? FontOf(asian).family : nullptr);
    else FamilyFonts(s, *in.family);
    Size(s, in.bodySize);
    Language(s, in.lang != nullptr ? *in.lang : std::string(), asian);
    // 1.35 times the size, as the PDF's lines: Arial's single line is 1.15 of it.
    Lit(s, "</w:rPr></w:rPrDefault><w:pPrDefault><w:pPr><w:spacing w:after=\"0\"");
    if (asian == AsianText::None) Lit(s, " w:line=\"282\" w:lineRule=\"auto\"");
    leading(in.bodySize);
    Lit(s, "/></w:pPr></w:pPrDefault></w:docDefaults>");
    // The defaults Word's documents have.
    Lit(s, "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/><w:qFormat/><w:rPr>");
    Color(s, c.text);
    Lit(s, "</w:rPr></w:style><w:style w:type=\"character\" w:default=\"1\" w:styleId=\"DefaultParagraphFont\">"
           "<w:name w:val=\"Default Paragraph Font\"/><w:uiPriority w:val=\"1\"/><w:semiHidden/><w:unhideWhenUsed/></w:style>"
           "<w:style w:type=\"table\" w:default=\"1\" w:styleId=\"TableNormal\"><w:name w:val=\"Normal Table\"/>"
           "<w:uiPriority w:val=\"99\"/><w:semiHidden/><w:unhideWhenUsed/><w:tblPr><w:tblInd w:w=\"0\" w:type=\"dxa\"/>"
           "<w:tblCellMar><w:top w:w=\"0\" w:type=\"dxa\"/><w:left w:w=\"108\" w:type=\"dxa\"/><w:bottom w:w=\"0\" "
           "w:type=\"dxa\"/><w:right w:w=\"108\" w:type=\"dxa\"/></w:tblCellMar></w:tblPr></w:style>"
           "<w:style w:type=\"numbering\" w:default=\"1\" w:styleId=\"NoList\"><w:name w:val=\"No List\"/>"
           "<w:uiPriority w:val=\"99\"/><w:semiHidden/><w:unhideWhenUsed/></w:style>");
    // Text: the PDF's 5 points after a paragraph.
    StyleStart(s, "paragraph", "BodyText", "Body Text", "Normal", "BodyText", true);
    Lit(s, "<w:pPr><w:spacing w:after=\"100\"/></w:pPr></w:style>");
    // A paragraph a point high, which keeps two tables, quotes or code blocks in a row apart.
    StyleStart(s, "paragraph", "Gap", "Gap", "Normal", nullptr, false);
    Lit(s, "<w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"20\" w:lineRule=\"exact\"/></w:pPr><w:rPr>");
    Size(s, 2);
    Lit(s, "</w:rPr></w:style>");
    // Headings: the PDF's sizes, 12 (8) points before and 8 (5) after the first two levels (the others). Of the space
    // after a paragraph and that before the next Word takes the larger: the 5 points of most text are in it (kTextAfter).
    static constexpr int kHeadingSizes[] = { 52, 44, 36, 30, 26, 24 };
    for (int level = 1; level <= 6; level++) {
        const char digit = static_cast<char>('0' + level);
        const std::string id = std::string("Heading") + digit;
        const std::string name = std::string("heading ") + digit;
        StyleStart(s, "paragraph", id.c_str(), name.c_str(), "Normal", "BodyText", true);
        Lit(s, "<w:pPr><w:keepNext/><w:keepLines/><w:spacing w:before=\"");
        AppendInt(s, HeadingBefore(level) + kTextAfter);
        s += level <= 2 ? "\" w:after=\"160\"" : "\" w:after=\"100\"";
        leading(kHeadingSizes[level - 1]);
        Lit(s, "/><w:outlineLvl w:val=\"");
        s += static_cast<char>(digit - 1);
        Lit(s, "\"/></w:pPr><w:rPr><w:b/><w:bCs/>");
        Color(s, c.heading);
        Size(s, kHeadingSizes[level - 1]);
        Lit(s, "</w:rPr></w:style>");
    }
    // In a quote's box the PDF's smaller ones, no part of the outline: no table of contents lists them.
    static constexpr int kQuoteHeadingSizes[] = { 36, 32, 28, 26, 24, 23 };
    for (int level = 1; level <= 6; level++) {
        const char digit = static_cast<char>('0' + level);
        const std::string id = std::string("QuoteHeading") + digit, name = std::string("Quote Heading ") + digit;
        const std::string base = std::string("Heading") + digit;
        StyleStart(s, "paragraph", id.c_str(), name.c_str(), base.c_str(), "QuoteText", false);
        Lit(s, "<w:pPr><w:spacing w:before=\"");
        AppendInt(s, kQuoteHeadingBefore + kTextAfter);
        Lit(s, "\" w:after=\"100\"");
        leading(kQuoteHeadingSizes[level - 1]);
        Lit(s, "/><w:outlineLvl w:val=\"9\"/></w:pPr><w:rPr>");
        Size(s, kQuoteHeadingSizes[level - 1]);
        Lit(s, "</w:rPr></w:style>");
    }
    StyleStart(s, "paragraph", "Title", "Title", "Normal", "BodyText", true);
    Lit(s, "<w:pPr><w:spacing w:before=\"3600\" w:after=\"240\"");
    leading(52);
    Lit(s, "/><w:jc w:val=\"center\"/></w:pPr><w:rPr><w:b/><w:bCs/>");
    Color(s, c.heading);
    Size(s, 52);
    Lit(s, "</w:rPr></w:style>");
    // A book's part: a heading on a page of its own.
    StyleStart(s, "paragraph", "PartTitle", "Part Title", "Heading1", "BodyText", true);
    Lit(s, "<w:pPr><w:spacing w:before=\"3600\" w:after=\"240\"/><w:jc w:val=\"center\"/></w:pPr></w:style>");
    // A quote: the PDF's bar 14 points before its text, on the quote's fill.
    StyleStart(s, "paragraph", "Quote", "Quote", "BodyText", "BodyText", true);
    Lit(s, "<w:pPr>");
    {
        XmlTail w(s);
        AppendQuoteBorders(w, c.quoteBar, c.quoteFill);
    }
    Shading(s, c.quoteFill);
    Lit(s, "<w:ind w:left=\"280\" w:right=\"170\"/></w:pPr><w:rPr>");
    Color(s, c.quoteText);
    Lit(s, "</w:rPr></w:style>");
    // An alert's or a callout's text in the bar of its kind, its title's characters in that colour.
    for (int kind = 1; kind <= 7; kind++) {
        const std::string id = std::string("Alert") + kAlertStyles[kind], name = std::string("Alert ") + kAlertStyles[kind];
        StyleStart(s, "paragraph", id.c_str(), name.c_str(), "Quote", nullptr, false);
        Lit(s, "<w:pPr>");
        {
            XmlTail w(s);
            AppendQuoteBorders(w, c.alerts[kind], c.quoteFill);
        }
        Lit(s, "</w:pPr></w:style>");
        StyleStart(s, "character", (id + "Title").c_str(), (name + " Title").c_str(), "DefaultParagraphFont", nullptr, false);
        Lit(s, "<w:rPr><w:b/><w:bCs/>");
        Color(s, c.alertTitles[kind]);
        Lit(s, "</w:rPr></w:style>");
    }
    // A quote's text in its box (one that holds more than paragraphs): the box draws the bar.
    StyleStart(s, "paragraph", "QuoteText", "Quote Text", "BodyText", "QuoteText", false);
    Lit(s, "<w:rPr>");
    Color(s, c.quoteText);
    Lit(s, "</w:rPr></w:style>");
    StyleStart(s, "paragraph", "ListParagraph", "List Paragraph", "BodyText", nullptr, true);
    Lit(s, "</w:style>");
    // Code: Courier New at the PDF's 9.5 points on the code's tile, a tab stop every four columns, no word of it
    // to the spelling checker.
    StyleStart(s, "paragraph", "SourceCode", "Source Code", "Normal", nullptr, false);
    Lit(s, "<w:pPr>");
    Box(s, c.codeTile);
    Lit(s, "<w:tabs>");
    for (int stop = 1; stop <= 24; stop++) {
        Lit(s, "<w:tab w:val=\"left\" w:pos=\"");
        AppendInt(s, 100 + stop * 456);
        Lit(s, "\"/>");
    }
    Lit(s, "</w:tabs><w:spacing w:after=\"0\" w:line=\"240\" w:lineRule=\"auto\"/><w:ind w:left=\"100\" w:right=\"100\"/>"
           "</w:pPr><w:rPr>");
    Fonts(s, kCodeFont);
    Lit(s, "<w:noProof/>");
    Color(s, c.plainCode);
    Size(s, 19);
    Lit(s, "</w:rPr></w:style>");
    StyleStart(s, "paragraph", "MathSource", "Math Source", "SourceCode", nullptr, false);
    Lit(s, "<w:pPr>");
    Box(s, c.mathTile);
    Lit(s, "</w:pPr></w:style>");
    StyleStart(s, "paragraph", "HorizontalRule", "Horizontal Rule", "Normal", "BodyText", false);
    Lit(s, "<w:pPr><w:pBdr><w:bottom w:val=\"single\" w:sz=\"6\" w:space=\"1\" w:color=\"");
    AppendHexColor(s, c.rule);
    Lit(s, "\"/></w:pBdr><w:spacing w:before=\"100\" w:after=\"220\"");
    leading(8);
    Lit(s, "/></w:pPr><w:rPr>");
    Size(s, 8);
    Lit(s, "</w:rPr></w:style>");
    // Pictures: centred, the PDF's 10 points below.
    StyleStart(s, "paragraph", "Figure", "Figure", "Normal", "BodyText", false);
    Lit(s, "<w:pPr><w:spacing w:before=\"100\" w:after=\"200\"/><w:jc w:val=\"center\"/></w:pPr></w:style>");
    // Table cells at the PDF's 9.6 points, in a table of many words smaller (kTableLooks); the header row bold.
    for (size_t look = 0; look < 3; look++) {
        const int size = static_cast<int>(kTableLooks[look].size * 2.0);
        const std::string id = std::string("TableText") + kTableSizes[look], heading = std::string("TableHeading") + kTableSizes[look];
        const std::string shown = look == 0 ? std::string() : std::string(" ") + kTableSizes[look];
        StyleStart(s, "paragraph", id.c_str(), ("Table Text" + shown).c_str(), look == 0 ? "Normal" : "TableText", nullptr, false);
        Lit(s, "<w:pPr><w:spacing w:after=\"0\"");
        if (asian == AsianText::None) Lit(s, " w:line=\"264\" w:lineRule=\"auto\"");
        leading(size);
        Lit(s, "/></w:pPr><w:rPr>");
        Size(s, size);
        Lit(s, "</w:rPr></w:style>");
        StyleStart(s, "paragraph", heading.c_str(), ("Table Heading" + shown).c_str(), id.c_str(), nullptr, false);
        Lit(s, "<w:rPr><w:b/><w:bCs/></w:rPr></w:style>");
    }
    // Notes at 0.85 of the body size, their numbers raised.
    if (in.footnotes) {
        StyleStart(s, "paragraph", "FootnoteText", "footnote text", "Normal", nullptr, false);
    } else {
        StyleStart(s, "paragraph", "EndnoteText", "endnote text", "Normal", nullptr, false);
    }
    Lit(s, "<w:pPr><w:spacing w:after=\"60\"");
    leading((in.bodySize * 17 + 10) / 20);
    Lit(s, "/></w:pPr><w:rPr>");
    Size(s, static_cast<int>((in.bodySize * 17 + 10) / 20));
    Lit(s, "</w:rPr></w:style>");
    if (in.footnotes) {
        StyleStart(s, "character", "FootnoteReference", "footnote reference", "DefaultParagraphFont", nullptr, false);
    } else {
        StyleStart(s, "character", "EndnoteReference", "endnote reference", "DefaultParagraphFont", nullptr, false);
    }
    Lit(s, "<w:rPr><w:vertAlign w:val=\"superscript\"/></w:rPr></w:style>");
    StyleStart(s, "character", "Hyperlink", "Hyperlink", "DefaultParagraphFont", nullptr, false);
    Lit(s, "<w:rPr>");
    Color(s, c.link);
    Lit(s, "<w:u w:val=\"single\"/></w:rPr></w:style>");
    StyleStart(s, "character", "VerbatimChar", "Verbatim Char", "DefaultParagraphFont", nullptr, false);
    Lit(s, "<w:rPr>");
    Fonts(s, kCodeFont);
    Lit(s, "<w:noProof/>");
    Color(s, c.codeText);
    Shading(s, c.codeFill);
    Lit(s, "</w:rPr></w:style>");
    // Highlighted code: a style a colour of GitHub's light theme (kCodeColorOfClass).
    for (int index = 1; index <= 9; index++) {
        const char digit = static_cast<char>('0' + index);
        const std::string id = std::string("CodeToken") + digit;
        const std::string name = std::string("Code Token ") + digit;
        StyleStart(s, "character", id.c_str(), name.c_str(), "DefaultParagraphFont", nullptr, false);
        Lit(s, "<w:rPr>");
        Color(s, c.tokens[index]);
        Lit(s, "</w:rPr></w:style>");
    }
    const auto cellMargins = [&s](int top, int left, int bottom, int right) {
        const std::pair<const char*, int> sides[] = { { "top", top }, { "left", left }, { "bottom", bottom }, { "right", right } };
        Lit(s, "<w:tblCellMar>");
        for (const auto& side : sides) {
            Lit(s, "<w:");
            s += side.first;
            Lit(s, " w:w=\"");
            AppendInt(s, side.second);
            Lit(s, "\" w:type=\"dxa\"/>");
        }
        Lit(s, "</w:tblCellMar>");
    };
    // Tables: their borders, the fill of the header row, the cells' margins in each look.
    for (size_t look = 0; look < 3; look++) {
        const std::string id = std::string("Table") + kTableSizes[look];
        StyleStart(s, "table", id.c_str(), look == 0 ? "Table" : (std::string("Table ") + kTableSizes[look]).c_str(),
            look == 0 ? "TableNormal" : "Table", nullptr, false);
        Lit(s, "<w:tblPr>");
        if (look == 0) {
            Lit(s, "<w:tblBorders>");
            for (const char* side : { "top", "left", "bottom", "right", "insideH", "insideV" }) {
                Lit(s, "<w:");
                s += side;
                Lit(s, " w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"");
                AppendHexColor(s, c.border);
                Lit(s, "\"/>");
            }
            Lit(s, "</w:tblBorders>");
        }
        const int above = Twips(kTableLooks[look].above), padding = Twips(kTableLooks[look].padding);
        cellMargins(above, padding, above, padding);
        Lit(s, "</w:tblPr>");
        if (look == 0) {
            Lit(s, "<w:tblStylePr w:type=\"firstRow\"><w:tcPr>");
            Shading(s, c.tableFill);
            Lit(s, "</w:tcPr></w:tblStylePr>");
        }
        Lit(s, "</w:style>");
    }
    // The box of a quote that holds more than paragraphs, and those of alerts: the bar is the left border. No margin at
    // the bottom: the 5 points after the last paragraph stand in the cell.
    for (int kind = 0; kind <= 7; kind++) {
        const std::string base = kind == 0 ? std::string("Quote") : std::string("Alert ") + kAlertStyles[kind];
        const std::string id = (kind == 0 ? base : std::string("Alert") + kAlertStyles[kind]) + "Box";
        StyleStart(s, "table", id.c_str(), (base + " Box").c_str(), kind == 0 ? "TableNormal" : "QuoteBox", nullptr, false);
        Lit(s, "<w:tblPr><w:tblBorders><w:left w:val=\"single\" w:sz=\"18\" w:space=\"0\" w:color=\"");
        AppendHexColor(s, kind == 0 ? c.quoteBar : c.alerts[kind]);
        Lit(s, "\"/></w:tblBorders>");
        if (kind == 0) cellMargins(90, 183, 0, 170);
        Lit(s, "</w:tblPr>");
        if (kind == 0) {
            Lit(s, "<w:tcPr>");
            Shading(s, c.quoteFill);
            Lit(s, "</w:tcPr>");
        }
        Lit(s, "</w:style>");
    }
    if (in.contentsTop != 0) {
        // The table's own heading, not listed in it (outline level 9, body text); its entries "toc
        // N", indented from its top level.
        StyleStart(s, "paragraph", "TOCHeading", "TOC Heading", "Heading1", "Normal", true);
        Lit(s, "<w:pPr><w:outlineLvl w:val=\"9\"/></w:pPr></w:style>");
        for (int level = 1; level <= 9; level++) {
            const char digit = static_cast<char>('0' + level);
            const std::string id = std::string("TOC") + digit;
            const std::string name = std::string("toc ") + digit;
            StyleStart(s, "paragraph", id.c_str(), name.c_str(), "Normal", "Normal", false);
            Lit(s, "<w:pPr><w:spacing w:after=\"60\"/>");
            if (level > in.contentsTop) {
                Lit(s, "<w:ind w:left=\"");
                AppendInt(s, 220 * (level - in.contentsTop));
                Lit(s, "\"/>");
            }
            Lit(s, "</w:pPr></w:style>");
        }
    }
    // A theme's header and footer: its fields left, centred and right at tab stops, in the muted
    // colour; else --page-numbers' footer, centred.
    if (in.bandWidth != 0) {
        for (int band = 0; band < 2; band++) {
            StyleStart(s, "paragraph", band == 0 ? "Header" : "Footer", band == 0 ? "header" : "footer", "Normal", nullptr, false);
            Lit(s, "<w:pPr><w:tabs><w:tab w:val=\"center\" w:pos=\"");
            AppendInt(s, in.bandWidth / 2);
            Lit(s, "\"/><w:tab w:val=\"right\" w:pos=\"");
            AppendInt(s, in.bandWidth);
            Lit(s, "\"/></w:tabs></w:pPr><w:rPr>");
            Color(s, c.muted);
            Size(s, 18);
            Lit(s, "</w:rPr></w:style>");
        }
    } else {
        StyleStart(s, "paragraph", "Footer", "footer", "Normal", nullptr, false);
        Lit(s, "<w:pPr><w:jc w:val=\"center\"/></w:pPr><w:rPr>");
        Size(s, 18);
        Lit(s, "</w:rPr></w:style>");
    }
    Lit(s, "</w:styles>");
}

PackageEntry StylesPart(const Colors& colors, const Layout& layout, const ExportParse& parse, const Builder& builder, const Theme& theme,
    bool whole) {
    const std::string& lang = parse.front.lang;
    StyleInputs in;
    in.colors = colors;
    in.bodySize = layout.bodySize;
    if (theme.bands) in.bandWidth = layout.textWidth;
    if (builder.tableOfContents) in.contentsTop = builder.contentsTop;
    in.footnotes = builder.footnotes;
    in.asian = static_cast<int>(parse.Asian());
    if (!lang.empty()) in.lang = &lang;
    if (!theme.family.empty()) in.family = &theme.family;
    PartWriter part("word/styles.xml", whole, true);
    if (SameInputs(in, StyleInputs())) part.KnownEnd(KnownPart::DocxStyles, [&] { Styles(part.Text(), in); });
    else Styles(part.Text(), in);
    return part.Take();
}

// settings.xml: Word 2013's compatibility mode (ISO/IEC 29500:2016's features), the separators of
// the notes (`notes`, by their element, null for none), endnotes numbered 1, 2, 3 (Word's default is i, ii, iii); embedded
// `fonts`; formulas (`math`).
void Settings(std::string& s, const char* notes, bool fonts, bool math) {
    s += kXmlHead;
    Lit(s, "<w:settings");
    s += kWordNamespace;
    Lit(s, " xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\">");
    if (fonts) Lit(s, "<w:embedTrueTypeFonts/>");
    Lit(s, "<w:defaultTabStop w:val=\"720\"/><w:characterSpacingControl w:val=\"doNotCompress\"/>");
    if (notes != nullptr) {
        if (notes[0] == 'f') {
            Lit(s, "<w:footnotePr><w:footnote w:id=\"-1\"/><w:footnote w:id=\"0\"/></w:footnotePr>");
        } else {
            Lit(s, "<w:endnotePr><w:numFmt w:val=\"decimal\"/><w:endnote w:id=\"-1\"/><w:endnote w:id=\"0\"/></w:endnotePr>");
        }
    }
    Lit(s, "<w:compat><w:compatSetting w:name=\"compatibilityMode\" w:uri=\"http://schemas.microsoft.com/office/word\" "
           "w:val=\"15\"/></w:compat>");
    if (math) Lit(s, "<m:mathPr><m:mathFont m:val=\"Cambria Math\"/></m:mathPr>");
    Lit(s, "</w:settings>");
}

// The element of the document's notes, null without any.
const char* NotesOf(const Builder& builder) {
    return builder.noteCount == 0 ? nullptr : builder.footnotes ? "footnote" : "endnote";
}

// `first`, or the piece `index` after it.
KnownPart Nth(KnownPart first, int index) {
    return static_cast<KnownPart>(static_cast<int>(first) + index);
}

PackageEntry SettingsPart(const Builder& builder, const Theme& theme, bool whole) {
    const char* const notes = NotesOf(builder);
    const bool fonts = !theme.fonts.empty();
    const bool math = builder.math;
    PartWriter part("word/settings.xml", whole, true);
    const auto write = [&part, notes, fonts, math] { Settings(part.Text(), notes, fonts, math); };
    if (fonts || (notes != nullptr && notes[0] == 'f')) write();
    else part.KnownEnd(Nth(KnownPart::DocxSettings, (notes != nullptr) + 2 * math), write);
    return part.Take();
}

// numbering.xml: bullets (•, ◦, ▪ by level, in the text's font) and numbers ("1.", each level its
// own), 18 points a level as the PDF's lists; an instance for all lists of bullets and one for each
// of numbers, which starts at its first: the latter alone differ in documents.
void NumberingStart(std::string& s) {
    s += kXmlHead;
    Lit(s, "<w:numbering");
    s += kWordNamespace;
    s += '>';
    static constexpr const char* kBullets[] = { "\xE2\x80\xA2", "\xE2\x97\xA6", "\xE2\x96\xAA" };
    for (int abstract = 0; abstract < 2; abstract++) {
        Lit(s, "<w:abstractNum w:abstractNumId=\"");
        AppendInt(s, abstract);
        Lit(s, "\"><w:multiLevelType w:val=\"multilevel\"/>");
        for (int level = 0; level < 9; level++) {
            Lit(s, "<w:lvl w:ilvl=\"");
            AppendInt(s, level);
            Lit(s, "\"><w:start w:val=\"1\"/>");
            if (abstract == 0) {
                Lit(s, "<w:numFmt w:val=\"bullet\"/><w:lvlText w:val=\"");
                s += kBullets[level % 3];
            } else {
                Lit(s, "<w:numFmt w:val=\"decimal\"/><w:lvlText w:val=\"%");
                AppendInt(s, level + 1);
                s += '.';
            }
            Lit(s, "\"/><w:lvlJc w:val=\"left\"/><w:pPr><w:ind w:left=\"");
            AppendInt(s, ListTextIndent(level));
            Lit(s, "\" w:hanging=\"360\"/></w:pPr></w:lvl>");
        }
        Lit(s, "</w:abstractNum>");
    }
    Lit(s, "<w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>");
}

PackageEntry Numbering(const Builder& builder, bool whole) {
    PartWriter part("word/numbering.xml", whole);
    std::string& s = part.Text();
    part.Known(KnownPart::DocxNumbering, [&s] { NumberingStart(s); });
    uint32_t id = kBulletList;
    for (const ListInstance& list : builder.lists) {
        // Instances of one definition count on from each other unless they start over.
        XmlTail w(s);
        w.Lit("<w:num w:numId=\"");
        w.Unsigned(++id);
        w.Lit("\"><w:abstractNumId w:val=\"1\"/><w:lvlOverride w:ilvl=\"");
        w.Int(list.level);
        w.Lit("\"><w:startOverride w:val=\"");
        w.Int(list.start);
        w.Lit("\"/>");
        // A list whose numbers are wider than the levels are apart.
        if (list.hanging != kListStep || list.edge != ListTextIndent(list.level)) {
            w.Lit("<w:lvl w:ilvl=\"");
            w.Int(list.level);
            w.Lit("\"><w:start w:val=\"");
            w.Int(list.start);
            w.Lit("\"/><w:numFmt w:val=\"decimal\"/><w:lvlText w:val=\"%");
            w.Int(list.level + 1);
            w.Lit(".\"/><w:lvlJc w:val=\"left\"/><w:pPr><w:ind w:left=\"");
            w.Int(list.edge);
            w.Lit("\" w:hanging=\"");
            w.Int(list.hanging);
            w.Lit("\"/></w:pPr></w:lvl>");
        }
        w.Lit("</w:lvlOverride></w:num>");
    }
    Lit(s, "</w:numbering>");
    return part.Take();
}

// The notes part: the separators Word draws above the notes (-1 and 0, as Word writes them and
// settings.xml lists them), then the notes.
void NotesStart(std::string& s, const char* element) {
    s += kXmlHead;
    Lit(s, "<w:");
    s += element;
    s += 's';
    s += kNamespaces;
    s += '>';
    for (const char* kind : { "separator", "continuationSeparator" }) {
        Lit(s, "<w:");
        s += element;
        Lit(s, " w:type=\"");
        s += kind;
        s += kind[0] == 's' ? "\" w:id=\"-1\">" : "\" w:id=\"0\">";
        Lit(s, "<w:p><w:pPr><w:spacing w:after=\"0\" w:line=\"240\" w:lineRule=\"auto\"/></w:pPr><w:r><w:");
        s += kind;
        Lit(s, "/></w:r></w:p></w:");
        s += element;
        s += '>';
    }
}

PackageEntry Notes(const Builder& builder, bool whole) {
    const char* const element = NotesOf(builder);
    PartWriter part(builder.footnotes ? "word/footnotes.xml" : "word/endnotes.xml", whole);
    std::string& s = part.Text();
    s.reserve(builder.notes.size() + 1200);
    if (builder.footnotes) NotesStart(s, element);
    else part.Known(KnownPart::DocxEndnotes, [&s] { NotesStart(s, "endnote"); });
    s += builder.notes;
    Lit(s, "</w:");
    s += element;
    Lit(s, "s>");
    return part.Take();
}

// --page-numbers: "N" centred at the foot of every page, Word's PAGE field.
std::string Footer() {
    std::string s = kXmlHead;
    Lit(s, "<w:ftr");
    s += kWordNamespace;
    Lit(s, "><w:p><w:pPr><w:pStyle w:val=\"Footer\"/></w:pPr><w:r><w:fldChar w:fldCharType=\"begin\"/></w:r><w:r>"
           "<w:instrText xml:space=\"preserve\"> PAGE </w:instrText></w:r><w:r><w:fldChar w:fldCharType=\"separate\"/>"
           "</w:r><w:r><w:t>1</w:t></w:r><w:r><w:fldChar w:fldCharType=\"end\"/></w:r></w:p></w:ftr>");
    return s;
}

// A theme's field of a header or footer (BandPieces): {page} Word's PAGE field, {pages} NUMPAGES, or
// SECTIONPAGES after a cover, which the PDF's count leaves out. LibreOffice does not compute that one and
// shows its result, which here is another field, the number of the page where the text ends
// (Builder::MarkEnd); Word puts its own in place of it.
void AppendBandField(std::string& s, std::string_view field, const ExportParse& parse, bool cover, size_t limit) {
    constexpr std::string_view kResult = "<w:r><w:t>1</w:t></w:r></w:fldSimple>";
    for (const BandPiece& piece : BandPieces(field, parse, limit)) {
        if (piece.kind == BandPiece::Text) {
            Lit(s, "<w:r><w:t xml:space=\"preserve\">");
            AppendXmlText(s, piece.text);
            Lit(s, "</w:t></w:r>");
        } else if (piece.kind == BandPiece::Pages && cover) {
            Lit(s, "<w:fldSimple w:instr=\" SECTIONPAGES \"><w:fldSimple w:instr=\" PAGEREF _end \">");
            s += kResult;
            Lit(s, "</w:fldSimple>");
        } else {
            s += piece.kind == BandPiece::Page ? "<w:fldSimple w:instr=\" PAGE \">" : "<w:fldSimple w:instr=\" NUMPAGES \">";
            s += kResult;
        }
    }
}

// A theme's header or footer (`element` "hdr" or "ftr" in style `style`): its left, centre and
// right fields at the style's tab stops, a field that is just {logo} the logo, as high as the PDF
// draws it (half the margin, at most 24 points) and no wider than its third of the line.
std::string Band(const char* element, const char* style, const std::string_view (&fields)[3], const Theme& theme,
    const ExportParse& parse, const Layout& layout, Builder& builder, Relationships& rels) {
    std::string s = kXmlHead;
    Lit(s, "<w:");
    s += element;
    s += kNamespaces;
    Lit(s, "><w:p><w:pPr><w:pStyle w:val=\"");
    s += style;
    Lit(s, "\"/></w:pPr>");
    const double content = layout.textWidth / 20.0;
    const size_t limit = static_cast<size_t>(content / 0.9) * 4 + 64;
    const int used = !fields[0].empty() + !fields[1].empty() + !fields[2].empty();
    size_t last = 0;
    for (size_t index = 0; index < 3; index++) {
        if (!fields[index].empty()) last = index;
    }
    for (size_t index = 0; index <= last; index++) {
        if (index > 0) Lit(s, "<w:r><w:tab/></w:r>");
        if (fields[index] != "{logo}") {
            AppendBandField(s, fields[index], parse, theme.cover, limit);
            continue;
        }
        if (theme.logo == kNone) continue;
        const Picture& logo = builder.pictures.all[theme.logo];
        const double slot = used > 1 ? content / 3.0 : content;
        double height = std::min(layout.margin / 40.0, 24.0);
        double width = height * logo.width / logo.height;
        if (width > slot) {
            height *= slot / width;
            width = slot;
        }
        builder.WritePicture(s, rels, theme.logo, width, height);
    }
    Lit(s, "</w:p></w:");
    s += element;
    s += '>';
    return s;
}

// A section's page: the PDF's page size and margins, the header and footer half a margin from the
// edge.
void AppendPage(std::string& s, const Layout& layout) {
    Lit(s, "<w:pgSz w:w=\"");
    AppendInt(s, layout.pageWidth);
    Lit(s, "\" w:h=\"");
    AppendInt(s, layout.pageHeight);
    s += layout.pageWidth > layout.pageHeight ? "\" w:orient=\"landscape\"/>" : "\"/>";
    Lit(s, "<w:pgMar w:top=\"");
    AppendInt(s, layout.margin);
    Lit(s, "\" w:right=\"");
    AppendInt(s, layout.margin);
    Lit(s, "\" w:bottom=\"");
    AppendInt(s, layout.margin);
    Lit(s, "\" w:left=\"");
    AppendInt(s, layout.margin);
    Lit(s, "\" w:header=\"");
    AppendInt(s, layout.margin / 2);
    Lit(s, "\" w:footer=\"");
    AppendInt(s, layout.margin / 2);
    Lit(s, "\" w:gutter=\"0\"/>");
}

// The text's section: its header and footer, the endnotes' numbers, the page; pages numbered from 1
// after a cover, as the PDF's.
void AppendSection(std::string& s, const Layout& layout, const Builder& builder, const Theme& theme) {
    Lit(s, "<w:sectPr>");
    if (theme.header) Lit(s, "<w:headerReference w:type=\"default\" r:id=\"rIdHeader\"/>");
    if (theme.footer) Lit(s, "<w:footerReference w:type=\"default\" r:id=\"rIdFooter\"/>");
    if (builder.noteCount != 0 && !builder.footnotes) Lit(s, "<w:endnotePr><w:numFmt w:val=\"decimal\"/></w:endnotePr>");
    AppendPage(s, layout);
    if (theme.cover) Lit(s, "<w:pgNumType w:start=\"1\"/>");
    Lit(s, "</w:sectPr>");
}

// A theme's cover, a section of its own before the text, as the PDF draws it (ThemeCoverStream):
// the logo from a fifth of the page down, the title from 38 % down over a short rule in the accent
// colour, the subject, and the author and the date at the foot of the page, a frame at the bottom
// of the text area. What the document does not give is left out.
void WriteCover(Builder& builder, const Theme& theme, const ExportParse& parse, const Layout& layout, const Colors& c) {
    std::string& s = builder.body;
    const PdfOptions& options = parse.Options();
    const PdfTheme::Palette& palette = options.theme.palette;
    const auto colorOf = [&options](int32_t themed, uint32_t grey) {
        const uint32_t rgb = themed >= 0 ? static_cast<uint32_t>(themed) : grey;
        return options.blackText ? Grey(rgb) : rgb;
    };
    const double pageH = layout.pageHeight / 20.0;
    const double content = layout.textWidth / 20.0;
    double y = layout.margin / 20.0;   // points from the page's top where the next paragraph starts
    if (theme.logo != kNone) {
        const Picture& logo = builder.pictures.all[theme.logo];
        double height = std::min(72.0, pageH * 0.12);
        double width = height * logo.width / logo.height;
        if (width > content * 0.6) {
            height *= content * 0.6 / width;
            width = content * 0.6;
        }
        const double before = std::max(0.0, pageH * 0.2 - y);
        Lit(s, "<w:p><w:pPr><w:spacing w:before=\"");
        AppendInt(s, Twips(before));
        Lit(s, "\" w:line=\"240\" w:lineRule=\"auto\"/><w:jc w:val=\"center\"/></w:pPr>");
        builder.WritePicture(s, builder.bodyRelationships, theme.logo, width, height);
        Lit(s, "</w:p>");
        y += before + height;
    }
    // A centred paragraph of `text`, `size` half-points in `rgb`, `before` twips below the last.
    const auto line = [&s](const std::string& text, int size, uint32_t rgb, int before) {
        Lit(s, "<w:p><w:pPr><w:spacing w:before=\"");
        AppendInt(s, before);
        Lit(s, "\"/><w:jc w:val=\"center\"/></w:pPr><w:r><w:rPr>");
        Color(s, rgb);
        Size(s, size);
        Lit(s, "</w:rPr><w:t xml:space=\"preserve\">");
        AppendXmlText(s, text);
        Lit(s, "</w:t></w:r></w:p>");
    };
    // The first text line's top: its baseline 38 % down, as the PDF's.
    const int top = Twips(std::max(0.0, pageH * 0.38 - 25.0 - y));
    if (HasText(parse.title)) {
        Lit(s, "<w:p><w:pPr><w:pStyle w:val=\"Title\"/><w:spacing w:before=\"");
        AppendInt(s, top);
        Lit(s, "\" w:after=\"0\"/></w:pPr><w:r><w:rPr><w:sz w:val=\"56\"/><w:szCs w:val=\"56\"/></w:rPr>"
               "<w:t xml:space=\"preserve\">");
        AppendXmlText(s, parse.title);
        Lit(s, "</w:t></w:r></w:p>");
        // The rule: 120 points (at most 30 % of the line) wide, 1.5 thick.
        const int indent = (layout.textWidth - std::min(2400, layout.textWidth * 3 / 10)) / 2;
        Lit(s, "<w:p><w:pPr><w:pBdr><w:top w:val=\"single\" w:sz=\"12\" w:space=\"0\" w:color=\"");
        AppendHexColor(s, c.rule);
        Lit(s, "\"/></w:pBdr><w:spacing w:before=\"240\" w:line=\"240\" w:lineRule=\"auto\"/><w:ind w:left=\"");
        AppendInt(s, indent);
        Lit(s, "\" w:right=\"");
        AppendInt(s, indent);
        Lit(s, "\"/><w:rPr><w:sz w:val=\"2\"/><w:szCs w:val=\"2\"/></w:rPr></w:pPr></w:p>");
    }
    if (HasText(parse.front.subject)) {
        line(parse.front.subject, 30, colorOf(palette.muted, 0x4D4D4D), HasText(parse.title) ? 360 : top);
    }
    // The author over the date, at the foot: their frame ends 36 points over the text area's bottom.
    const bool author = HasText(parse.front.author);
    const bool date = HasText(parse.front.date);
    const auto foot = [&](const std::string& text, int size, uint32_t rgb, bool last) {
        Lit(s, "<w:p><w:pPr><w:framePr w:w=\"");
        AppendInt(s, layout.textWidth);
        Lit(s, "\" w:wrap=\"around\" w:vAnchor=\"margin\" w:hAnchor=\"margin\" w:xAlign=\"center\" w:yAlign=\"bottom\"/>");
        if (last) Lit(s, "<w:spacing w:after=\"600\"/>");
        Lit(s, "<w:jc w:val=\"center\"/></w:pPr><w:r><w:rPr>");
        Color(s, rgb);
        Size(s, size);
        Lit(s, "</w:rPr><w:t xml:space=\"preserve\">");
        AppendXmlText(s, text);
        Lit(s, "</w:t></w:r></w:p>");
    };
    if (author) foot(parse.front.author, 24, colorOf(palette.fg, 0x262626), !date);
    if (date) foot(parse.front.date, 22, colorOf(palette.muted, 0x666666), true);
    // The cover's section: the text's page, no header or footer.
    Lit(s, "<w:p><w:pPr><w:sectPr>");
    AppendPage(s, layout);
    Lit(s, "</w:sectPr></w:pPr></w:p>");
}

// Which parts besides those every document has: 1 numbering.xml, 2 endnotes.xml, 3 both; 0 none, or others.
int UsualParts(const Builder& builder, bool numbering, const Theme& theme) {
    const bool others = theme.header || theme.footer || !theme.fonts.empty() || (builder.noteCount != 0 && builder.footnotes);
    return others ? 0 : numbering + 2 * (builder.noteCount != 0);
}

PackageEntry DocumentRelationships(const Builder& builder, bool numbering, const Theme& theme, bool whole) {
    PartWriter part("word/_rels/document.xml.rels", whole);
    std::string& s = part.Text();
    part.Known(KnownPart::DocxLinks, [&s] {
        s += kRelationshipsStart;
        AppendRelationship(s, "rIdStyles", "styles", "styles.xml");
        AppendRelationship(s, "rIdSettings", "settings", "settings.xml");
    });
    const auto rest = [&] {
        if (numbering) AppendRelationship(s, "rIdNumbering", "numbering", "numbering.xml");
        if (builder.noteCount != 0) {
            if (builder.footnotes) AppendRelationship(s, "rIdNotes", "footnotes", "footnotes.xml");
            else AppendRelationship(s, "rIdNotes", "endnotes", "endnotes.xml");
        }
        if (theme.header) AppendRelationship(s, "rIdHeader", "header", "header1.xml");
        if (theme.footer) AppendRelationship(s, "rIdFooter", "footer", "footer1.xml");
        if (!theme.fonts.empty()) AppendRelationship(s, "rIdFontTable", "fontTable", "fontTable.xml");
        s += builder.bodyRelationships.xml;
        Lit(s, "</Relationships>");
    };
    const int usual = builder.bodyRelationships.count == 0 ? UsualParts(builder, numbering, theme) : 0;
    if (usual != 0) part.KnownEnd(Nth(KnownPart::DocxLinks, usual), rest);
    else rest();
    return part.Take();
}

// fontTable.xml with --embed-fonts: the theme's family and its faces, each with its key.
std::string FontTable(const Theme& theme) {
    std::string s = kXmlHead;
    Lit(s, "<w:fonts");
    s += kWordNamespace;
    Lit(s, " xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"><w:font w:name=\"");
    AppendXmlText(s, theme.family, true);
    Lit(s, "\">");
    for (size_t index = 0; index < theme.fonts.size(); index++) {
        Lit(s, "<w:");
        s += theme.fonts[index].element;
        Lit(s, " r:id=\"rIdFont");
        AppendUnsigned(s, index + 1);
        Lit(s, "\" w:fontKey=\"");
        s += theme.fonts[index].key;
        Lit(s, "\"/>");
    }
    Lit(s, "</w:font></w:fonts>");
    return s;
}

std::string FontRelationships(const Theme& theme) {
    std::string s = kRelationshipsStart;
    for (size_t index = 0; index < theme.fonts.size(); index++) {
        Lit(s, "<Relationship Id=\"rIdFont");
        AppendUnsigned(s, index + 1);
        Lit(s, "\" Type=\"");
        s += kRelationshipTypes;
        Lit(s, "font\" Target=\"fonts/font");
        AppendUnsigned(s, index + 1);
        Lit(s, ".odttf\"/>");
    }
    Lit(s, "</Relationships>");
    return s;
}

// [Content_Types].xml: XML and relationship parts by extension, each picture type used, and each
// part of WordprocessingML by name: first those every document has.
PackageEntry ContentTypes(const Builder& builder, bool numbering, const Theme& theme, bool whole) {
    PartWriter types("[Content_Types].xml", whole);
    std::string& s = types.Text();
    const auto part = [&s](const char* name, const char* type) {
        Lit(s, "<Override PartName=\"");
        s += name;
        Lit(s, "\" ContentType=\"");
        s += type;
        Lit(s, "\"/>");
    };
    types.Known(KnownPart::DocxTypes, [&] {
        s += kXmlHead;
        Lit(s, "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
               "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
               "<Default Extension=\"xml\" ContentType=\"application/xml\"/>");
        part("/word/document.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml");
        part("/word/styles.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml");
        part("/word/settings.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml");
        part("/docProps/core.xml", "application/vnd.openxmlformats-package.core-properties+xml");
        part("/docProps/app.xml", "application/vnd.openxmlformats-officedocument.extended-properties+xml");
    });
    for (const char* extension : { "png", "jpg", "gif", "svg" }) {
        for (const Picture& file : builder.pictures.all) {
            if (std::string_view(file.extension) != extension) continue;
            Lit(s, "<Default Extension=\"");
            s += extension;
            Lit(s, "\" ContentType=\"");
            s += file.type;
            Lit(s, "\"/>");
            break;
        }
    }
    if (!theme.fonts.empty()) {
        Lit(s, "<Default Extension=\"odttf\" ContentType=\"application/vnd.openxmlformats-officedocument.obfuscatedFont\"/>");
    }
    const auto rest = [&] {
        if (numbering) part("/word/numbering.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml");
        if (builder.noteCount != 0) {
            if (builder.footnotes) {
                part("/word/footnotes.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.footnotes+xml");
            } else {
                part("/word/endnotes.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.endnotes+xml");
            }
        }
        if (theme.header) part("/word/header1.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml");
        if (theme.footer) part("/word/footer1.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml");
        if (!theme.fonts.empty()) {
            part("/word/fontTable.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.fontTable+xml");
        }
        Lit(s, "</Types>");
    };
    const int usual = UsualParts(builder, numbering, theme);
    if (usual != 0) types.KnownEnd(Nth(KnownPart::DocxTypes, usual), rest);
    else rest();
    return types.Take();
}

// The document's head, which the body follows in the same string.
std::string DocumentStart() {
    std::string body = kXmlHead;
    Lit(body, "<w:document");
    body += kNamespaces;
    Lit(body, "><w:body>");
    return body;
}

// The parts of the DOCX once its body and notes are written.
BuildResult Assemble(const ExportParse& parse, const Colors& colors, const Layout& layout, Builder& builder, Theme& theme,
    std::vector<PackageEntry>& entries, bool whole) {
    const PdfOptions& options = parse.Options();
    if (builder.cancelled || CancelSet(options.cancel)) return { BuildError::Cancelled };
    if (builder.tooLarge) return { BuildError::OutputTooLarge };
    // The body ends with a paragraph, as Word requires (an empty body, a table last).
    const std::string& body = builder.body;
    if (body.compare(body.size() - 6, 6, "</w:p>") != 0 && body.compare(body.size() - 6, 6, "<w:p/>") != 0) {
        Lit(builder.body, "<w:p/>");
    }
    const PdfTheme& t = options.theme;
    bool pages = false;
    for (const std::string* field : { &t.headerLeft, &t.headerCenter, &t.headerRight, &t.footerLeft, &t.footerCenter, &t.footerRight }) {
        pages = pages || field->find("{pages}") != std::string::npos;
    }
    if (theme.cover && pages) builder.MarkEnd();   // what AppendBandField's field counts to
    const bool numbering = builder.bullets || !builder.lists.empty();
    AppendSection(builder.body, layout, builder, theme);
    Lit(builder.body, "</w:body></w:document>");
    if (builder.stream) builder.stream->Complete(builder.body);   // its helper packs the rest meanwhile
    // The header and footer, before the pictures move into the package.
    Relationships headerRelationships, footerRelationships;
    std::string header, footer;
    if (theme.header) {
        const std::string_view fields[3] = { t.headerLeft, t.headerCenter, t.headerRight };
        header = Band("hdr", "Header", fields, theme, parse, layout, builder, headerRelationships);
    }
    if (theme.footer && theme.bands) {
        const std::string_view fields[3] = { t.footerLeft,
            t.footerCenter.empty() && options.pageNumbers ? std::string_view("{page}") : std::string_view(t.footerCenter),
            t.footerRight };
        footer = Band("ftr", "Footer", fields, theme, parse, layout, builder, footerRelationships);
    } else if (theme.footer) {
        footer = Footer();
    }
    std::vector<Picture>& pictures = builder.pictures.all;
    entries.clear();
    entries.reserve(16 + pictures.size() + theme.fonts.size());
    entries.push_back(ContentTypes(builder, numbering, theme, whole));
    entries.push_back(PackageRelationships(KnownPart::DocxPackage, "word/document.xml", whole));
    if (builder.stream) {
        entries.push_back({ "word/document.xml", std::string(), true });   // the stream holds its bytes
        entries.back().stream = std::move(builder.stream);
    } else {
        entries.push_back({ "word/document.xml", std::move(builder.body), true });
        entries.back().StartsWith(KnownPart::DocxDocument, DocumentStart().size());
    }
    entries.push_back(DocumentRelationships(builder, numbering, theme, whole));
    entries.push_back(StylesPart(colors, layout, parse, builder, theme, whole));
    entries.push_back(SettingsPart(builder, theme, whole));
    if (numbering) entries.push_back(Numbering(builder, whole));
    if (builder.noteCount != 0) {
        entries.push_back(Notes(builder, whole));
        if (builder.noteRelationships.count != 0) {
            entries.push_back({ builder.footnotes ? "word/_rels/footnotes.xml.rels" : "word/_rels/endnotes.xml.rels",
                RelationshipsPart(builder.noteRelationships.xml), true });
        }
    }
    if (theme.header) {
        entries.push_back({ "word/header1.xml", std::move(header), true });
        if (headerRelationships.count != 0) {
            entries.push_back({ "word/_rels/header1.xml.rels", RelationshipsPart(headerRelationships.xml), true });
        }
    }
    if (theme.footer) {
        entries.push_back({ "word/footer1.xml", std::move(footer), true, !theme.bands });
        if (footerRelationships.count != 0) {
            entries.push_back({ "word/_rels/footer1.xml.rels", RelationshipsPart(footerRelationships.xml), true });
        }
    }
    if (!theme.fonts.empty()) {
        entries.push_back({ "word/fontTable.xml", FontTable(theme), true });
        entries.push_back({ "word/_rels/fontTable.xml.rels", FontRelationships(theme), true });
        for (size_t index = 0; index < theme.fonts.size(); index++) {
            entries.push_back({ "word/fonts/font" + std::to_string(index + 1) + ".odttf", std::move(theme.fonts[index].data), true });
        }
    }
    entries.push_back(CoreProperties(parse.front, parse.title, PackageDate(parse.front), whole));
    entries.push_back(AppProperties(whole));
    for (size_t index = 0; index < pictures.size(); index++) {
        std::string name = "word/media/";
        AppendMediaName(name, static_cast<uint32_t>(index), pictures[index].extension);
        entries.push_back({ std::move(name), std::move(pictures[index].data), false });
        entries.back().held = std::move(pictures[index].held);
        entries.back().file = std::move(pictures[index].file);
    }
    BuildResult result;
    result.failedImages = builder.pictures.failures.Count();
    result.photosLeft = builder.pictures.photos.asTheyAre;
    return result;
}

#ifdef RAYOMD_VIEWER
// Where the DOCX built on this thread notes what its text comes from; null for every other build.
thread_local DocxSource* tDocxSource = nullptr;
// The session it belongs to, or null.
thread_local DocxSession* tDocxSession = nullptr;

// The blocks and notes a build noted, the notes' markup counted from the start of their part, which
// has the separators before it.
void TakeSource(Builder& builder, const std::vector<PackageEntry>& entries, DocxSource& source) {
    source = std::move(builder.sourceBlocks);
    for (const PackageEntry& entry : entries) {
        if (entry.name != "word/endnotes.xml" && entry.name != "word/footnotes.xml") continue;
        const size_t close = entry.name.size() - 9 + 5;   // "</w:endnotes>": the part's name without word/ and .xml
        const size_t before = entry.data.size() - close - builder.notes.size();
        for (DocxBlock& note : source.notes) {
            note.begin += before;
            note.end += before;
        }
    }
}

// What a viewer's build of a document (BuildDocxEntriesWithSource) has beside any other: where the
// body's writer finds its text in the Markdown, and in a session the last build and what this one
// leaves the next. Does nothing in every other build.
class ViewerBuild {
public:
    ViewerBuild(Builder& builder, ExportParse& parse) : builder_(builder), parse_(parse) {
        if (tDocxSource == nullptr || parse.documentText == nullptr) return;
        source_.reset(new SourceText(*parse.documentText, *parse.files[0].notes));
        builder.source = source_.get();
        // Embedded notes are no lines of the document.
        if (tDocxSession == nullptr || parse.EmbedsNotes()) return;
        next_.reset(new DocxSession::Kept);
        builder.next = next_.get();
        builder.markdown = *parse.documentText;
        const std::unique_ptr<DocxSession::Kept>& last = tDocxSession->kept;
        if (last == nullptr) return;
        if (SameOptions(last->options, parse.Options())) builder.last = last.get();
        // Room for this body at once, about as long as the last: grown by doubling, one of 30 MB took 15 of an edit's 71 ms.
        builder.body.reserve(last->body->size() + (size_t(64) << 10));
    }

    // Once the package is made: to the caller where its text comes from, to the session the build.
    void Keep(std::vector<PackageEntry>& entries) {
        if (source_ == nullptr) return;
        TakeSource(builder_, entries, *tDocxSource);
        if (next_ == nullptr) return;
        next_->options = parse_.Options();
        next_->options.cancel = nullptr;
        next_->options.sourceMap = nullptr;
        next_->options.referenceFaults = nullptr;
        next_->options.failedImage = nullptr;
        next_->markdown = *parse_.documentText;
        next_->blocks = parse_.TakeBlocks();
        next_->sources = tDocxSource->body;
        next_->lists = std::move(builder_.lists);
        for (PackageEntry& entry : entries) {
            if (entry.name != "word/document.xml") continue;
            entry.held = std::make_shared<const std::string>(std::move(entry.data));
            entry.data = std::string();
            next_->body = entry.held;
        }
        tDocxSession->kept = std::move(next_);
    }

private:
    Builder& builder_;
    ExportParse& parse_;
    std::unique_ptr<SourceText> source_;
    std::unique_ptr<DocxSession::Kept> next_;
};
#endif

// The DOCX of what `parse` read.
BuildResult Write(ExportParse& parse, std::vector<PackageEntry>& entries, EntriesFor use) {
    const bool whole = use == EntriesFor::Reading;   // the entries' text is read, not just packed
    const PdfOptions& options = parse.Options();
    const Colors colors = MakeColors(options);
    const Layout layout = MakeLayout(options);
    Builder builder(options, colors, layout, parse, use == EntriesFor::Reading);
    builder.pictures.keepFiles = use == EntriesFor::Filing;
    Theme theme = MakeTheme(options, builder);
    builder.body = DocumentStart();
    // A book's title on a page of its own (a cover holds it instead), then its table of contents
    // with --toc, as the PDF has them.
    if (theme.cover) WriteCover(builder, theme, parse, layout, colors);
    else if (parse.book != nullptr && !parse.book->title.empty()) builder.WriteTitlePage(parse.book->title);
    if (parse.contentsPage) builder.WriteContentsPage();
#ifdef RAYOMD_VIEWER
    ViewerBuild viewer(builder, parse);
#endif
    size_t part = 0;
    for (size_t index = 0; index <= builder.files.size() && !builder.cancelled && !builder.tooLarge; index++) {
        for (; part < parse.parts.size() && parse.parts[part].file == index; part++) builder.WritePart(*parse.parts[part].title);
        if (index < builder.files.size()) builder.Write(index);
    }
    const BuildResult result = Assemble(parse, colors, layout, builder, theme, entries, whole);
#ifdef RAYOMD_VIEWER
    if (result.Ok()) viewer.Keep(entries);
#endif
    return result;
}

template <typename Source>
BuildResult ReadAndWrite(const Source& source, const PdfOptions& options, std::vector<PackageEntry>& entries, EntriesFor use) {
    entries.clear();
    ExportParse parse(options, false, true);
    const BuildError error = parse.Read(source);
    return error == BuildError::None ? Write(parse, entries, use) : BuildResult{ error };
}

} // namespace

BuildResult BuildDocxEntries(const std::string& markdown, const PdfOptions& options, std::vector<PackageEntry>& entries) {
    return ReadAndWrite(markdown, options, entries, EntriesFor::Reading);
}

#ifdef RAYOMD_VIEWER
BuildResult BuildDocxEntriesWithSource(const std::string& markdown, const PdfOptions& options,
    std::vector<PackageEntry>& entries, DocxSource& source, DocxSession* session) {
    source = DocxSource();
    const std::shared_ptr<ReferenceTrace> references = std::make_shared<ReferenceTrace>();
    const ReferenceTrace::Scope tracing(*references);
    DocxSource* const outer = tDocxSource;
    DocxSession* const outerSession = tDocxSession;
    tDocxSource = &source;
    tDocxSession = session;
    const BuildResult result = BuildDocxEntries(markdown, options, entries);
    tDocxSource = outer;
    tDocxSession = outerSession;
    if (references->Named()) source.references = references;
    return result;
}

DocxSession::DocxSession() = default;
DocxSession::~DocxSession() = default;
#endif

BuildResult BuildBookDocxEntries(const Book& book, const PdfOptions& options, std::vector<PackageEntry>& entries) {
    return ReadAndWrite(book, options, entries, EntriesFor::Reading);
}

} // namespace TinyPdf::Internal

namespace TinyPdf {

BuildResult BuildDocx(const std::string& markdown, const PdfOptions& options, RayoMd::File::Pieces& output) {
    std::vector<Internal::PackageEntry> entries;
    const BuildResult result = Internal::ReadAndWrite(markdown, options, entries, Internal::EntriesOf(output));
    return Internal::ZipPackage(result, entries, output, options.cancel);
}

BuildResult BuildDocx(const std::string& markdown, const PdfOptions& options, std::string& docxBytes) {
    if (&markdown == &docxBytes) {
        const std::string source = markdown;
        return BuildDocx(source, options, docxBytes);
    }
    RayoMd::File::Pieces whole(docxBytes);
    return BuildDocx(markdown, options, whole);
}

BuildResult BuildBookDocx(const Book& book, const PdfOptions& options, RayoMd::File::Pieces& output) {
    std::vector<Internal::PackageEntry> entries;
    const BuildResult result = Internal::ReadAndWrite(book, options, entries, Internal::EntriesOf(output));
    return Internal::ZipPackage(result, entries, output, options.cancel);
}

BuildResult BuildBookDocx(const Book& book, const PdfOptions& options, std::string& docxBytes) {
    RayoMd::File::Pieces whole(docxBytes);
    return BuildBookDocx(book, options, whole);
}

} // namespace TinyPdf
