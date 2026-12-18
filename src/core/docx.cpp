// SPDX-License-Identifier: Apache-2.0

#include "docx.h"
#include "docx_body.h"

#include "book.h"
#include "contents.h"
#include "dialect.h"
#include "embeds.h"
#include "front_matter.h"
#include "inline_markdown.h"
#include "../common/path.h"

#include <algorithm>
#include <atomic>
#include <memory>

#ifndef RAYOMD_VERSION
#define RAYOMD_VERSION "0.0.0"
#endif

// A DOCX's build: the parse, the body and notes (docx_body.cpp), the package's other parts
// (content types, relationships, styles, settings, numbering, footer, properties) and the ZIP.
// Contract: docs/development/native_docx.md.

namespace TinyPdf::Internal {

using namespace Docx;

namespace {

constexpr char kXmlHead[] = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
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
constexpr char kRelationshipTypes[] = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/";
// Courier New and Arial: Courier's and Helvetica's metrics, which the PDF's standard fonts have,
// on every system Word runs on (LibreOffice takes Liberation Mono and Sans for them).
constexpr char kTextFont[] = "Arial";
constexpr char kCodeFont[] = "Courier New";

bool Cancelled(const PdfOptions& options) {
    return CancelSet(options.cancel);
}

struct Package {
    DocumentMetadata front;
    std::string title;
    std::string date;         // YYYY-MM-DDThh:mm:ssZ
};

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

void Fonts(std::string& s, const char* font) {
    Lit(s, "<w:rFonts w:ascii=\"");
    s += font;
    Lit(s, "\" w:hAnsi=\"");
    s += font;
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
// ko) or complex (ar, fa, he, ur), each with its attribute of w:lang.
void Language(std::string& s, const std::string& tag) {
    if (tag.empty()) return;
    const std::string primary = tag.substr(0, tag.find('-'));
    const char* attribute = primary == "zh" || primary == "ja" || primary == "ko"                       ? "w:eastAsia"
                          : primary == "ar" || primary == "fa" || primary == "he" || primary == "ur" ? "w:bidi"
                                                                                                    : "w:val";
    Lit(s, "<w:lang ");
    s += attribute;
    Lit(s, "=\"");
    AppendXmlText(s, tag, true);
    Lit(s, "\"/>");
}

// styles.xml: every style the body names, after the document's defaults (Arial at the style's
// body size, the PDF's 1.35 line height), with the PDF's sizes, colours and spacing.
std::string Styles(const Colors& c, const Layout& layout, const Package& package, const Builder& builder) {
    std::string s = kXmlHead;
    s.reserve(12000);
    Lit(s, "<w:styles");
    s += kWordNamespace;
    Lit(s, "><w:docDefaults><w:rPrDefault><w:rPr>");
    Fonts(s, kTextFont);
    Size(s, layout.bodySize);
    Language(s, package.front.lang);
    // 1.35 times the size, as the PDF's lines: Arial's single line is 1.15 of it.
    Lit(s, "</w:rPr></w:rPrDefault><w:pPrDefault><w:pPr><w:spacing w:after=\"0\" w:line=\"282\" w:lineRule=\"auto\"/>"
           "</w:pPr></w:pPrDefault></w:docDefaults>");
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
    // Headings: the PDF's sizes, 12 (8) points before and 8 (5) after the first two levels (the others).
    static constexpr int kHeadingSizes[] = { 52, 44, 36, 30, 26, 24 };
    for (int level = 1; level <= 6; level++) {
        const char digit = static_cast<char>('0' + level);
        const std::string id = std::string("Heading") + digit;
        const std::string name = std::string("heading ") + digit;
        StyleStart(s, "paragraph", id.c_str(), name.c_str(), "Normal", "BodyText", true);
        Lit(s, "<w:pPr><w:keepNext/><w:keepLines/><w:spacing ");
        s += level <= 2 ? "w:before=\"240\" w:after=\"160\"" : "w:before=\"160\" w:after=\"100\"";
        Lit(s, "/><w:outlineLvl w:val=\"");
        s += static_cast<char>(digit - 1);
        Lit(s, "\"/></w:pPr><w:rPr><w:b/><w:bCs/>");
        Color(s, c.heading);
        Size(s, kHeadingSizes[level - 1]);
        Lit(s, "</w:rPr></w:style>");
    }
    StyleStart(s, "paragraph", "Title", "Title", "Normal", "BodyText", true);
    Lit(s, "<w:pPr><w:spacing w:before=\"3600\" w:after=\"240\"/><w:jc w:val=\"center\"/></w:pPr><w:rPr><w:b/><w:bCs/>");
    Color(s, c.heading);
    Size(s, 52);
    Lit(s, "</w:rPr></w:style>");
    // A quote: the PDF's bar 14 points before its text, on the quote's fill.
    StyleStart(s, "paragraph", "Quote", "Quote", "BodyText", "BodyText", true);
    Lit(s, "<w:pPr><w:pBdr><w:left w:val=\"single\" w:sz=\"18\" w:space=\"8\" w:color=\"");
    AppendHexColor(s, c.quoteBar);
    Lit(s, "\"/></w:pBdr>");
    Shading(s, c.quoteFill);
    Lit(s, "<w:ind w:left=\"280\"/></w:pPr><w:rPr>");
    Color(s, c.quoteText);
    Lit(s, "</w:rPr></w:style>");
    // A quote's text in its box (one that holds more than paragraphs): the box draws the bar.
    StyleStart(s, "paragraph", "QuoteText", "Quote Text", "BodyText", "QuoteText", false);
    Lit(s, "<w:rPr>");
    Color(s, c.quoteText);
    Lit(s, "</w:rPr></w:style>");
    StyleStart(s, "paragraph", "ListParagraph", "List Paragraph", "BodyText", nullptr, true);
    Lit(s, "</w:style>");
    // Code: Courier New at the PDF's 9.5 points on the code's tile, a tab stop every four columns.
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
    Lit(s, "\"/></w:pBdr><w:spacing w:before=\"100\" w:after=\"220\"/></w:pPr><w:rPr>");
    Size(s, 8);
    Lit(s, "</w:rPr></w:style>");
    // Pictures: centred, the PDF's 10 points below.
    StyleStart(s, "paragraph", "Figure", "Figure", "Normal", "BodyText", false);
    Lit(s, "<w:pPr><w:spacing w:before=\"100\" w:after=\"200\"/><w:jc w:val=\"center\"/></w:pPr></w:style>");
    // Table cells at the PDF's 9.6 points; the header row bold.
    StyleStart(s, "paragraph", "TableText", "Table Text", "Normal", nullptr, false);
    Lit(s, "<w:pPr><w:spacing w:after=\"0\" w:line=\"264\" w:lineRule=\"auto\"/></w:pPr><w:rPr>");
    Size(s, 19);
    Lit(s, "</w:rPr></w:style>");
    StyleStart(s, "paragraph", "TableHeading", "Table Heading", "TableText", nullptr, false);
    Lit(s, "<w:rPr><w:b/><w:bCs/></w:rPr></w:style>");
    // Notes at 0.85 of the body size, their numbers raised.
    if (builder.footnotes) {
        StyleStart(s, "paragraph", "FootnoteText", "footnote text", "Normal", nullptr, false);
    } else {
        StyleStart(s, "paragraph", "EndnoteText", "endnote text", "Normal", nullptr, false);
    }
    Lit(s, "<w:pPr><w:spacing w:after=\"60\"/></w:pPr><w:rPr>");
    Size(s, static_cast<int>((layout.bodySize * 17 + 10) / 20));
    Lit(s, "</w:rPr></w:style>");
    if (builder.footnotes) {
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
    StyleStart(s, "table", "Table", "Table", "TableNormal", nullptr, false);
    Lit(s, "<w:tblPr><w:tblBorders>");
    for (const char* side : { "top", "left", "bottom", "right", "insideH", "insideV" }) {
        Lit(s, "<w:");
        s += side;
        Lit(s, " w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"");
        AppendHexColor(s, c.border);
        Lit(s, "\"/>");
    }
    Lit(s, "</w:tblBorders><w:tblCellMar><w:top w:w=\"60\" w:type=\"dxa\"/><w:left w:w=\"100\" w:type=\"dxa\"/>"
           "<w:bottom w:w=\"60\" w:type=\"dxa\"/><w:right w:w=\"100\" w:type=\"dxa\"/></w:tblCellMar></w:tblPr></w:style>");
    if (builder.tableOfContents) {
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
            if (level > builder.contentsTop) {
                Lit(s, "<w:ind w:left=\"");
                AppendInt(s, 220 * (level - builder.contentsTop));
                Lit(s, "\"/>");
            }
            Lit(s, "</w:pPr></w:style>");
        }
    }
    StyleStart(s, "paragraph", "Footer", "footer", "Normal", nullptr, false);
    Lit(s, "<w:pPr><w:jc w:val=\"center\"/></w:pPr><w:rPr>");
    Size(s, 18);
    Lit(s, "</w:rPr></w:style></w:styles>");
    return s;
}

// settings.xml: Word 2013's compatibility mode (ISO/IEC 29500:2016's features), the separators of
// the notes, endnotes numbered 1, 2, 3 (Word's default is i, ii, iii).
std::string Settings(const Builder& builder) {
    std::string s = kXmlHead;
    Lit(s, "<w:settings");
    s += kWordNamespace;
    Lit(s, " xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\"><w:defaultTabStop w:val=\"720\"/>"
           "<w:characterSpacingControl w:val=\"doNotCompress\"/>");
    if (builder.noteCount != 0) {
        if (builder.footnotes) {
            Lit(s, "<w:footnotePr><w:footnote w:id=\"-1\"/><w:footnote w:id=\"0\"/></w:footnotePr>");
        } else {
            Lit(s, "<w:endnotePr><w:numFmt w:val=\"decimal\"/><w:endnote w:id=\"-1\"/><w:endnote w:id=\"0\"/></w:endnotePr>");
        }
    }
    Lit(s, "<w:compat><w:compatSetting w:name=\"compatibilityMode\" w:uri=\"http://schemas.microsoft.com/office/word\" "
           "w:val=\"15\"/></w:compat>");
    if (builder.math) Lit(s, "<m:mathPr><m:mathFont m:val=\"Cambria Math\"/></m:mathPr>");
    Lit(s, "</w:settings>");
    return s;
}

// numbering.xml: bullets (•, ◦, ▪ by level, in the text's font) and numbers ("1.", each level its
// own), 18 points a level as the PDF's lists, and an instance a list, which starts at the list's
// first number.
std::string Numbering(const Builder& builder) {
    std::string s = kXmlHead;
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
            AppendInt(s, 360 * (level + 2));
            Lit(s, "\" w:hanging=\"360\"/></w:pPr></w:lvl>");
        }
        Lit(s, "</w:abstractNum>");
    }
    for (size_t index = 0; index < builder.lists.size(); index++) {
        const ListInstance& list = builder.lists[index];
        Lit(s, "<w:num w:numId=\"");
        AppendUnsigned(s, index + 1);
        Lit(s, "\"><w:abstractNumId w:val=\"");
        s += list.ordered ? '1' : '0';
        Lit(s, "\"/>");
        if (list.ordered) {
            // Instances of one definition count on from each other unless they start over.
            Lit(s, "<w:lvlOverride w:ilvl=\"");
            AppendInt(s, list.level);
            Lit(s, "\"><w:startOverride w:val=\"");
            AppendInt(s, list.start);
            Lit(s, "\"/></w:lvlOverride>");
        }
        Lit(s, "</w:num>");
    }
    Lit(s, "</w:numbering>");
    return s;
}

// The notes part: the separators Word draws above the notes (-1 and 0, as Word writes them and
// settings.xml lists them), then the notes.
std::string Notes(const Builder& builder) {
    const char* element = builder.footnotes ? "footnote" : "endnote";
    std::string s = kXmlHead;
    s.reserve(s.size() + builder.notes.size() + 1200);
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
    s += builder.notes;
    Lit(s, "</w:");
    s += element;
    Lit(s, "s>");
    return s;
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

// The document's section: the PDF's page and margins, its footer.
void AppendSection(std::string& s, const Layout& layout, const Builder& builder, bool footer) {
    Lit(s, "<w:sectPr>");
    if (footer) Lit(s, "<w:footerReference w:type=\"default\" r:id=\"rIdFooter\"/>");
    if (builder.noteCount != 0 && !builder.footnotes) Lit(s, "<w:endnotePr><w:numFmt w:val=\"decimal\"/></w:endnotePr>");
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
    Lit(s, "\" w:gutter=\"0\"/></w:sectPr>");
}

void Relationship(std::string& s, const char* id, const char* type, const char* target) {
    Lit(s, "<Relationship Id=\"");
    s += id;
    Lit(s, "\" Type=\"");
    s += kRelationshipTypes;
    s += type;
    Lit(s, "\" Target=\"");
    s += target;
    Lit(s, "\"/>");
}

constexpr char kRelationshipsStart[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";

std::string DocumentRelationships(const Builder& builder, bool numbering, bool footer) {
    std::string s = kRelationshipsStart;
    s.reserve(s.size() + builder.bodyRelationships.xml.size() + 800);
    Relationship(s, "rIdStyles", "styles", "styles.xml");
    Relationship(s, "rIdSettings", "settings", "settings.xml");
    if (numbering) Relationship(s, "rIdNumbering", "numbering", "numbering.xml");
    if (builder.noteCount != 0) {
        if (builder.footnotes) Relationship(s, "rIdNotes", "footnotes", "footnotes.xml");
        else Relationship(s, "rIdNotes", "endnotes", "endnotes.xml");
    }
    if (footer) Relationship(s, "rIdFooter", "footer", "footer1.xml");
    s += builder.bodyRelationships.xml;
    Lit(s, "</Relationships>");
    return s;
}

// [Content_Types].xml: XML and relationship parts by extension, each picture type used, and each
// part of WordprocessingML by name.
std::string ContentTypes(const Builder& builder, bool numbering, bool footer) {
    std::string s = kXmlHead;
    Lit(s, "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
           "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
           "<Default Extension=\"xml\" ContentType=\"application/xml\"/>");
    for (const char* extension : { "png", "jpg", "gif" }) {
        for (const MediaFile& file : builder.media) {
            if (std::string_view(file.extension) != extension) continue;
            Lit(s, "<Default Extension=\"");
            s += extension;
            Lit(s, "\" ContentType=\"");
            s += file.type;
            Lit(s, "\"/>");
            break;
        }
    }
    const auto part = [&s](const char* name, const char* type) {
        Lit(s, "<Override PartName=\"");
        s += name;
        Lit(s, "\" ContentType=\"");
        s += type;
        Lit(s, "\"/>");
    };
    part("/word/document.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml");
    part("/word/styles.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml");
    part("/word/settings.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml");
    if (numbering) part("/word/numbering.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml");
    if (builder.noteCount != 0) {
        if (builder.footnotes) {
            part("/word/footnotes.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.footnotes+xml");
        } else {
            part("/word/endnotes.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.endnotes+xml");
        }
    }
    if (footer) part("/word/footer1.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml");
    part("/docProps/core.xml", "application/vnd.openxmlformats-package.core-properties+xml");
    part("/docProps/app.xml", "application/vnd.openxmlformats-officedocument.extended-properties+xml");
    Lit(s, "</Types>");
    return s;
}

// docProps/core.xml: what the front matter says, as the PDF's /Info has it; its dates the
// package's (PackageDate).
std::string CoreProperties(const Package& package) {
    std::string s = kXmlHead;
    Lit(s, "<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
           "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:dcterms=\"http://purl.org/dc/terms/\" "
           "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">");
    const auto element = [&s](const char* open, const std::string& text, const char* close) {
        if (!HasText(text)) return;
        s += open;
        AppendXmlText(s, text);
        s += close;
    };
    element("<dc:title>", package.title, "</dc:title>");
    element("<dc:subject>", package.front.subject, "</dc:subject>");
    element("<dc:creator>", package.front.author, "</dc:creator>");
    element("<cp:keywords>", package.front.keywords, "</cp:keywords>");
    element("<dc:language>", package.front.lang, "</dc:language>");
    Lit(s, "<dcterms:created xsi:type=\"dcterms:W3CDTF\">");
    s += package.date;
    Lit(s, "</dcterms:created><dcterms:modified xsi:type=\"dcterms:W3CDTF\">");
    s += package.date;
    Lit(s, "</dcterms:modified></cp:coreProperties>");
    return s;
}

std::string PackageRelationships() {
    std::string s = kRelationshipsStart;
    Lit(s, "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/"
           "officeDocument\" Target=\"word/document.xml\"/><Relationship Id=\"rId2\" "
           "Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" "
           "Target=\"docProps/core.xml\"/><Relationship Id=\"rId3\" "
           "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/extended-properties\" "
           "Target=\"docProps/app.xml\"/></Relationships>");
    return s;
}

// The document's head, which the body follows in the same string.
void DocumentStart(std::string& body) {
    body = kXmlHead;
    Lit(body, "<w:document");
    body += kNamespaces;
    Lit(body, "><w:body>");
}

// The parts of the DOCX once its body and notes are written.
BuildResult Assemble(const PdfOptions& options, const Colors& colors, const Layout& layout, Package& package,
    Builder& builder, std::vector<PackageEntry>& entries) {
    if (builder.cancelled || Cancelled(options)) return { BuildError::Cancelled };
    if (builder.tooLarge) return { BuildError::OutputTooLarge };
    // The body ends with a paragraph, as Word requires (an empty body, a table last).
    const std::string& body = builder.body;
    if (body.compare(body.size() - 6, 6, "</w:p>") != 0 && body.compare(body.size() - 6, 6, "<w:p/>") != 0) {
        Lit(builder.body, "<w:p/>");
    }
    const bool numbering = !builder.lists.empty();
    const bool footer = options.pageNumbers;
    AppendSection(builder.body, layout, builder, footer);
    Lit(builder.body, "</w:body></w:document>");
    package.date = PackageDate(package.front);
    entries.clear();
    entries.reserve(12 + builder.media.size());
    entries.push_back({ "[Content_Types].xml", ContentTypes(builder, numbering, footer), true });
    entries.push_back({ "_rels/.rels", PackageRelationships(), true, true });
    entries.push_back({ "word/document.xml", std::move(builder.body), true });
    entries.push_back({ "word/_rels/document.xml.rels", DocumentRelationships(builder, numbering, footer), true });
    entries.push_back({ "word/styles.xml", Styles(colors, layout, package, builder), true, true });
    entries.push_back({ "word/settings.xml", Settings(builder), true, true });
    if (numbering) entries.push_back({ "word/numbering.xml", Numbering(builder), true });
    if (builder.noteCount != 0) {
        const std::string name = builder.footnotes ? "footnotes.xml" : "endnotes.xml";
        entries.push_back({ "word/" + name, Notes(builder), true });
        if (!builder.noteRelationships.xml.empty()) {
            std::string rels = kRelationshipsStart;
            rels += builder.noteRelationships.xml;
            Lit(rels, "</Relationships>");
            entries.push_back({ "word/_rels/" + name + ".rels", std::move(rels), true });
        }
    }
    if (footer) entries.push_back({ "word/footer1.xml", Footer(), true, true });
    entries.push_back({ "docProps/core.xml", CoreProperties(package), true });
    std::string app = kXmlHead;
    Lit(app, "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\">"
             "<Application>RayoMD " RAYOMD_VERSION "</Application></Properties>");
    entries.push_back({ "docProps/app.xml", std::move(app), true, true });
    for (MediaFile& file : builder.media) entries.push_back({ "word/" + file.name, std::move(file.data), false });
    BuildResult result;
    result.failedImages = builder.failedImages;
    return result;
}

// The title of the package: the front matter's, else the first heading's, else the file's name.
void Describe(Package& package, const std::string& fallbackTitle) {
    package.title = HasText(package.front.title) ? package.front.title : fallbackTitle;
}

} // namespace

BuildResult BuildDocxEntries(const std::string& markdown, const PdfOptions& options, std::vector<PackageEntry>& entries) {
    entries.clear();
    if (markdown.size() > kMaxPackageSourceBytes) return { BuildError::SourceTooLarge };
    if (Cancelled(options)) return { BuildError::Cancelled };
    const DialectScope dialect(options.dialect, options.hideTags);
    const KeepSymbolsScope symbols(true);   // Word's fonts show U+2705, U+26A0 and U+274C
    // Obsidian's note embeds, which the parse splices in and whose images resolve from their notes'
    // folders while the body is written.
    EmbedSet embeds;
    std::unique_ptr<EmbedScope> embedScope;
    if (options.dialect == MarkdownDialect::Obsidian && MayEmbedNotes(markdown, options) &&
        ResolveEmbeds(markdown, options, embeds)) {
        embedScope.reset(new EmbedScope(embeds));
    }
    Footnotes notes;
    std::vector<Block> blocks = ParseMarkdown(markdown, &notes);
    if (options.pageBreakBeforeLevel > 0) BreakBeforeHeadings(blocks, options.pageBreakBeforeLevel);
    std::vector<ContentsEntry> contents = PlaceContents(blocks, options.toc, options.tocDepth);
    const Colors colors = MakeColors(options);
    const Layout layout = MakeLayout(options);
    Builder builder(options, colors, layout);
    if (options.numberHeadings > 0) {
        const std::vector<HeadingNumber> numbers = NumberHeadings(blocks, options.numberHeadings);
        NumberContents(contents, numbers);
        for (const HeadingNumber& number : numbers) builder.numbers.emplace(number.heading, number.number);
    }
    if (Cancelled(options)) return { BuildError::Cancelled };
    builder.contents = &contents;
    builder.footnotes = options.footnotes == FootnotePlacement::Page;
    SourceFile file;
    file.blocks = &blocks;
    file.notes = &notes;
    file.sourceBytes = markdown.size();
    const size_t index = builder.AddFile(std::move(file));
    DocumentStart(builder.body);
    builder.Write(index);
    Package package;
    package.front = FrontMatterMetadata(markdown);
    std::string fallbackTitle;
    if (!FirstHeading(blocks, fallbackTitle)) fallbackTitle = std::string(RayoMd::File::StemOf(options.sourcePath));
    Describe(package, fallbackTitle);
    return Assemble(options, colors, layout, package, builder, entries);
}

BuildResult BuildBookDocxEntries(const Book& book, const PdfOptions& options, std::vector<PackageEntry>& entries) {
    entries.clear();
    size_t total = 0;
    for (const BookChapter& chapter : book.chapters) total += chapter.markdown.size();
    if (total > kMaxPackageSourceBytes) return { BuildError::SourceTooLarge };
    if (Cancelled(options)) return { BuildError::Cancelled };
    const DialectScope dialect(options.dialect, options.hideTags);
    const KeepSymbolsScope symbols(true);
    PdfOptions bookOptions = options;
    bookOptions.sourceMap = nullptr;
    bookOptions.embedSource = false;
    bookOptions.sourcePath = book.directory.empty() ? std::string() : book.directory + '/';
    bookOptions.vaultRoot.clear();
    std::vector<std::string> texts;
    std::vector<std::string> titles;
    texts.reserve(book.chapters.size());
    titles.reserve(book.chapters.size());
    for (const BookChapter& chapter : book.chapters) {
        texts.push_back(chapter.markdown);
        titles.push_back(chapter.title);
    }
    if (options.backlinks) AddBacklinks(book, texts);
    BookFiles files;
    ParseBookFiles(book.chapters, texts, titles, bookOptions, files);
    if (Cancelled(options)) return { BuildError::Cancelled };
    std::vector<BookContentsFile> listed(book.chapters.size());
    for (size_t index = 0; index < book.chapters.size(); index++) {
        listed[index] = { book.chapters[index].part ? nullptr : &files.blocks[index], &titles[index],
                          std::max(0, book.chapters[index].depth) };
    }
    std::vector<ContentsEntry> contents = files.contents;
    const Colors colors = MakeColors(bookOptions);
    const Layout layout = MakeLayout(bookOptions);
    Builder builder(bookOptions, colors, layout);
    if (options.numberHeadings > 0) {
        const std::vector<HeadingNumber> numbers = NumberBookHeadings(listed, options.numberHeadings);
        NumberContents(contents, numbers);
        for (const HeadingNumber& number : numbers) builder.numbers.emplace(number.heading, number.number);
    }
    builder.contents = &contents;
    builder.contentsPage = options.toc && !contents.empty();
    builder.footnotes = options.footnotes == FootnotePlacement::Page;
    builder.book = &book;
    builder.bookPaths.resize(book.chapters.size());
    builder.sourceOfBookFile.assign(book.chapters.size(), kNone);
    for (size_t index = 0; index < book.chapters.size(); index++) {
        const BookChapter& chapter = book.chapters[index];
        if (chapter.part) continue;
        std::string normal = chapter.path;
        RayoMd::File::Normalize(normal);
        builder.bookPaths[index] = std::move(normal);
        SourceFile file;
        file.blocks = &files.blocks[index];
        file.notes = &files.footnotes[index];
        file.path = chapter.path;
        file.bookIndex = index;
        file.sourceBytes = chapter.markdown.size();
        builder.sourceOfBookFile[index] = static_cast<uint32_t>(builder.AddFile(std::move(file)));
    }
    DocumentStart(builder.body);
    // A book's title on a page of its own, then its table of contents with --toc, as the PDF has them.
    if (!book.title.empty()) builder.WriteTitlePage(book.title);
    if (builder.contentsPage) builder.WriteContentsPage();
    for (size_t index = 0; index < builder.files.size() && !builder.cancelled && !builder.tooLarge; index++) builder.Write(index);
    Package package;
    for (const BookChapter& chapter : book.chapters) {
        if (chapter.part) continue;
        package.front = FrontMatterMetadata(chapter.markdown);
        break;
    }
    if (!book.title.empty()) package.front.title = book.title;
    std::string fallbackTitle;
    for (const std::vector<Block>& blocks : files.blocks) {
        if (FirstHeading(blocks, fallbackTitle)) break;
    }
    Describe(package, fallbackTitle);
    return Assemble(bookOptions, colors, layout, package, builder, entries);
}

} // namespace TinyPdf::Internal

namespace TinyPdf {

BuildResult BuildDocx(const std::string& markdown, const PdfOptions& options, std::string& docxBytes) {
    std::vector<Internal::PackageEntry> entries;
    if (&markdown == &docxBytes) {
        const std::string source = markdown;
        return Internal::ZipPackage(Internal::BuildDocxEntries(source, options, entries), entries, docxBytes, options.cancel);
    }
    return Internal::ZipPackage(Internal::BuildDocxEntries(markdown, options, entries), entries, docxBytes, options.cancel);
}

BuildResult BuildBookDocx(const Book& book, const PdfOptions& options, std::string& docxBytes) {
    std::vector<Internal::PackageEntry> entries;
    return Internal::ZipPackage(Internal::BuildBookDocxEntries(book, options, entries), entries, docxBytes, options.cancel);
}

} // namespace TinyPdf
