// SPDX-License-Identifier: Apache-2.0

#include "docx.h"
#include "docx_body.h"

#include "access_policy.h"
#include "book.h"
#include "contents.h"
#include "dialect.h"
#include "embeds.h"
#include "front_matter.h"
#include "inline_markdown.h"
#include "../common/exact_math.h"
#include "../common/file_io.h"
#include "../common/path.h"
#ifdef RAYOMD_VIEWER
#include "build_session.h"
#include "docx_source.h"
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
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

uint32_t Be16(std::string_view s, size_t at) {
    return static_cast<uint32_t>(static_cast<uint8_t>(s[at]) << 8 | static_cast<uint8_t>(s[at + 1]));
}

uint32_t Be32(std::string_view s, size_t at) {
    return Be16(s, at) << 16 | Be16(s, at + 2);
}

void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
        return;
    }
    if (cp < 0x800) {
        out += static_cast<char>(0xC0 | cp >> 6);
    } else {
        if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | cp >> 12);
        } else {
            out += static_cast<char>(0xF0 | cp >> 18);
            out += static_cast<char>(0x80 | (cp >> 12 & 0x3F));
        }
        out += static_cast<char>(0x80 | (cp >> 6 & 0x3F));
    }
    out += static_cast<char>(0x80 | (cp & 0x3F));
}

// The 'name' table of a TrueType or OpenType font (a collection's first face), at most 256 KiB of
// it, through `read(offset, count, out)`, which fails past the font's end; false for no font.
template <typename Read>
bool NameTable(const Read& read, std::string& table) {
    std::string head;
    uint64_t start = 0;
    if (!read(0, 12, head)) return false;
    if (head.compare(0, 4, "ttcf") == 0) {
        if (!read(12, 4, head)) return false;
        start = Be32(head, 0);
        if (!read(start, 12, head)) return false;
    }
    if (head.compare(0, 4, std::string_view("\0\1\0\0", 4)) != 0 && head.compare(0, 4, "true") != 0 &&
        head.compare(0, 4, "OTTO") != 0) {
        return false;
    }
    std::string directory;
    if (!read(start + 12, Be16(head, 4) * size_t(16), directory)) return false;
    for (size_t at = 0; at + 16 <= directory.size(); at += 16) {
        if (directory.compare(at, 4, "name") == 0) {
            return read(Be32(directory, at + 8), std::min<size_t>(Be32(directory, at + 12), size_t(256) << 10), table);
        }
    }
    return false;
}

// The family (name ID 1) of a font's name table, by which Word and LibreOffice find the font: the
// Windows Unicode record in US English, else another Windows Unicode one, else the Macintosh Roman
// one's ASCII; without control characters and the spaces around it, at most 31 characters, as
// Word's font names. Empty when there is none.
std::string FamilyName(std::string_view table) {
    std::string family;
    if (table.size() < 6) return family;
    const size_t count = Be16(table, 2);
    const size_t storage = Be16(table, 4);
    size_t record = 0;
    int rank = 0;   // 3: Windows, US English; 2: Windows; 1: Macintosh Roman
    for (size_t index = 0; index < count && 6 + index * 12 + 12 <= table.size(); index++) {
        const size_t at = 6 + index * 12;
        if (Be16(table, at + 6) != 1) continue;
        const uint32_t platform = Be16(table, at);
        const uint32_t encoding = Be16(table, at + 2);
        const int recordRank = platform == 3 && (encoding == 1 || encoding == 10) ? (Be16(table, at + 4) == 0x409 ? 3 : 2)
                             : platform == 1 && encoding == 0                     ? 1
                                                                                  : 0;
        if (recordRank > rank) {
            rank = recordRank;
            record = at;
        }
    }
    if (rank == 0) return family;
    const size_t length = Be16(table, record + 8);
    const size_t start = storage + Be16(table, record + 10);
    if (start > table.size() || length > table.size() - start) return family;
    const std::string_view text = table.substr(start, length);
    size_t characters = 0;
    for (size_t at = 0; at < text.size() && characters < 31;) {
        uint32_t cp = 0;
        if (rank == 1) {
            cp = static_cast<uint8_t>(text[at++]);
            if (cp >= 0x80) continue;
        } else {
            if (at + 1 >= text.size()) break;
            cp = Be16(text, at);
            at += 2;
            if (cp >= 0xD800 && cp < 0xDC00 && at + 1 < text.size() && Be16(text, at) >= 0xDC00 && Be16(text, at) < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (Be16(text, at) - 0xDC00);
                at += 2;
            }
            if (cp >= 0xD800 && cp < 0xE000) continue;
        }
        if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || cp == 0xFFFE || cp == 0xFFFF) continue;
        if (cp == ' ' && family.empty()) continue;
        AppendUtf8(family, cp);
        characters++;
    }
    while (!family.empty() && family.back() == ' ') family.pop_back();
    return family;
}

// The family of the font file at `path`, reading its table directory and name table only; empty
// when it cannot be read or is no font.
std::string FileFontFamily(const std::string& path) {
    std::string family;
#ifdef _WIN32
    if (!IsLocalThemeFile(path)) return family;
#endif
    std::FILE* file = RayoMd::File::Open(RayoMd::File::PathFromUtf8(path), "rb");
    if (file == nullptr) return family;
    const auto read = [file](uint64_t offset, size_t count, std::string& out) {
        out.resize(count);
        return RayoMd::File::SeekTo(file, static_cast<long long>(offset)) && std::fread(&out[0], 1, count, file) == count;
    };
    std::string table;
    if (NameTable(read, table)) family = FamilyName(table);
    std::fclose(file);
    return family;
}

std::string BytesFontFamily(std::string_view bytes) {
    const auto read = [bytes](uint64_t offset, size_t count, std::string& out) {
        if (offset > bytes.size() || count > bytes.size() - offset) return false;
        out.assign(bytes.data() + offset, count);
        return true;
    };
    std::string table;
    return NameTable(read, table) ? FamilyName(table) : std::string();
}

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

// --embed-fonts: the theme's TrueType faces of its family, whole (Word embeds no other outlines, and
// takes a face as a style of the family by its name), at most kMaxFontBytes in all, each keyed by a
// GUID of its bytes; none when the regular face cannot be, as the family would then show another.
void EmbedFonts(const PdfOptions& options, Theme& theme) {
    struct Face {
        const std::string* path;
        const char* element;
    };
    const Face faces[] = { { &options.theme.fontPath, "embedRegular" }, { &options.theme.fontBoldPath, "embedBold" },
                           { &options.theme.fontItalicPath, "embedItalic" },
                           { &options.theme.fontBoldItalicPath, "embedBoldItalic" } };
    size_t total = 0;
    for (const Face& face : faces) {
        if (face.path->empty()) continue;
        std::string bytes;
        bool local = true;
#ifdef _WIN32
        local = IsLocalThemeFile(*face.path);
#endif
        if (!local || !RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(*face.path), kMaxFontBytes - total, bytes) ||
            bytes.size() < 32 || (bytes.compare(0, 4, std::string_view("\0\1\0\0", 4)) != 0 && bytes.compare(0, 4, "true") != 0) ||
            BytesFontFamily(bytes) != theme.family) {
            if (face.path == faces[0].path) return;
            continue;
        }
        std::string key = NameBasedUuid(bytes);
        for (char& ch : key) {
            if (ch >= 'a' && ch <= 'f') ch = static_cast<char>(ch - 'a' + 'A');
        }
        key = '{' + key + '}';
        total += bytes.size();
        Obfuscate(bytes, key);
        theme.fonts.push_back({ face.element, std::move(key), std::move(bytes) });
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
    if (theme.cover || logoField) theme.logo = builder.Logo();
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

// styles.xml: every style the body names, after the document's defaults (Arial at the style's
// body size, the PDF's 1.35 line height), with the PDF's sizes, colours and spacing.
std::string Styles(const Colors& c, const Layout& layout, const Package& package, const Builder& builder, const Theme& theme) {
    std::string s = kXmlHead;
    s.reserve(12000);
    Lit(s, "<w:styles");
    s += kWordNamespace;
    Lit(s, "><w:docDefaults><w:rPrDefault><w:rPr>");
    if (theme.family.empty()) Fonts(s, kTextFont);
    else FamilyFonts(s, theme.family);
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
    // A theme's header and footer: its fields left, centred and right at tab stops, in the muted
    // colour; else --page-numbers' footer, centred.
    if (theme.bands) {
        for (int band = 0; band < 2; band++) {
            StyleStart(s, "paragraph", band == 0 ? "Header" : "Footer", band == 0 ? "header" : "footer", "Normal", nullptr, false);
            Lit(s, "<w:pPr><w:tabs><w:tab w:val=\"center\" w:pos=\"");
            AppendInt(s, layout.textWidth / 2);
            Lit(s, "\"/><w:tab w:val=\"right\" w:pos=\"");
            AppendInt(s, layout.textWidth);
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
    return s;
}

// settings.xml: Word 2013's compatibility mode (ISO/IEC 29500:2016's features), the separators of
// the notes, endnotes numbered 1, 2, 3 (Word's default is i, ii, iii); embedded fonts.
std::string Settings(const Builder& builder, const Theme& theme) {
    std::string s = kXmlHead;
    Lit(s, "<w:settings");
    s += kWordNamespace;
    Lit(s, " xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\">");
    if (!theme.fonts.empty()) Lit(s, "<w:embedTrueTypeFonts/>");
    Lit(s, "<w:defaultTabStop w:val=\"720\"/><w:characterSpacingControl w:val=\"doNotCompress\"/>");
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

// A theme's field of a header or footer, at most `limit` bytes of text (the PDF's FieldBytes of a
// line, a field one): {title}, {author}, {subject} and {date} the document's, {page} Word's PAGE
// field, {pages} NUMPAGES, or SECTIONPAGES after a cover, which the PDF's count leaves out (a field
// LibreOffice does not compute); other text as it is.
void AppendBandField(std::string& s, std::string_view field, const Package& package, bool cover, size_t limit) {
    size_t shown = 0;
    std::string text;
    const auto flush = [&]() {
        if (text.empty()) return;
        Lit(s, "<w:r><w:t xml:space=\"preserve\">");
        AppendXmlText(s, text);
        Lit(s, "</w:t></w:r>");
        text.clear();
    };
    // Appends what fits of `piece`, cut before a character; false when it was cut.
    const auto append = [&](std::string_view piece) {
        size_t take = std::min(piece.size(), limit - std::min(shown, limit));
        if (take < piece.size()) {
            while (take > 0 && (static_cast<unsigned char>(piece[take]) & 0xC0) == 0x80) take--;
        }
        text.append(piece.data(), take);
        shown += take;
        return take == piece.size();
    };
    for (size_t at = 0; at < field.size();) {
        const size_t open = field.find('{', at);
        const size_t close = open == std::string_view::npos ? open : field.find('}', open);
        if (close == std::string_view::npos) {
            append(field.substr(at));
            break;
        }
        if (!append(field.substr(at, open - at))) break;
        const std::string_view name = field.substr(open + 1, close - open - 1);
        bool whole = true;
        if (name == "title") whole = append(package.title);
        else if (name == "author") whole = append(package.front.author);
        else if (name == "subject") whole = append(package.front.subject);
        else if (name == "date") whole = append(package.front.date);
        else if (name == "page" || name == "pages") {
            flush();
            Lit(s, "<w:fldSimple w:instr=\" ");
            s += name == "page" ? "PAGE" : cover ? "SECTIONPAGES" : "NUMPAGES";
            Lit(s, " \"><w:r><w:t>1</w:t></w:r></w:fldSimple>");
            shown++;
        } else {
            whole = append(field.substr(open, close + 1 - open));
        }
        if (!whole || shown >= limit) break;
        at = close + 1;
    }
    flush();
}

// A theme's header or footer (`element` "hdr" or "ftr" in style `style`): its left, centre and
// right fields at the style's tab stops, a field that is just {logo} the logo, as high as the PDF
// draws it (half the margin, at most 24 points) and no wider than its third of the line.
std::string Band(const char* element, const char* style, const std::string_view (&fields)[3], const Theme& theme,
    const Package& package, const Layout& layout, Builder& builder, Relationships& rels) {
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
            AppendBandField(s, fields[index], package, theme.cover, limit);
            continue;
        }
        if (theme.logo == kNone) continue;
        const MediaFile& logo = builder.media[theme.logo];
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
void WriteCover(Builder& builder, const Theme& theme, const Package& package, const Layout& layout, const Colors& c,
    const PdfOptions& options) {
    std::string& s = builder.body;
    const PdfTheme::Palette& palette = options.theme.palette;
    const auto colorOf = [&options](int32_t themed, uint32_t grey) {
        const uint32_t rgb = themed >= 0 ? static_cast<uint32_t>(themed) : grey;
        return options.blackText ? Grey(rgb) : rgb;
    };
    const double pageH = layout.pageHeight / 20.0;
    const double content = layout.textWidth / 20.0;
    double y = layout.margin / 20.0;   // points from the page's top where the next paragraph starts
    if (theme.logo != kNone) {
        const MediaFile& logo = builder.media[theme.logo];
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
    if (HasText(package.title)) {
        Lit(s, "<w:p><w:pPr><w:pStyle w:val=\"Title\"/><w:spacing w:before=\"");
        AppendInt(s, top);
        Lit(s, "\" w:after=\"0\"/></w:pPr><w:r><w:rPr><w:sz w:val=\"56\"/><w:szCs w:val=\"56\"/></w:rPr>"
               "<w:t xml:space=\"preserve\">");
        AppendXmlText(s, package.title);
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
    if (HasText(package.front.subject)) {
        line(package.front.subject, 30, colorOf(palette.muted, 0x4D4D4D), HasText(package.title) ? 360 : top);
    }
    // The author over the date, at the foot: their frame ends 36 points over the text area's bottom.
    const bool author = HasText(package.front.author);
    const bool date = HasText(package.front.date);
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
    if (author) foot(package.front.author, 24, colorOf(palette.fg, 0x262626), !date);
    if (date) foot(package.front.date, 22, colorOf(palette.muted, 0x666666), true);
    // The cover's section: the text's page, no header or footer.
    Lit(s, "<w:p><w:pPr><w:sectPr>");
    AppendPage(s, layout);
    Lit(s, "</w:sectPr></w:pPr></w:p>");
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

std::string DocumentRelationships(const Builder& builder, bool numbering, const Theme& theme) {
    std::string s = kRelationshipsStart;
    s.reserve(s.size() + builder.bodyRelationships.xml.size() + 800);
    Relationship(s, "rIdStyles", "styles", "styles.xml");
    Relationship(s, "rIdSettings", "settings", "settings.xml");
    if (numbering) Relationship(s, "rIdNumbering", "numbering", "numbering.xml");
    if (builder.noteCount != 0) {
        if (builder.footnotes) Relationship(s, "rIdNotes", "footnotes", "footnotes.xml");
        else Relationship(s, "rIdNotes", "endnotes", "endnotes.xml");
    }
    if (theme.header) Relationship(s, "rIdHeader", "header", "header1.xml");
    if (theme.footer) Relationship(s, "rIdFooter", "footer", "footer1.xml");
    if (!theme.fonts.empty()) Relationship(s, "rIdFontTable", "fontTable", "fontTable.xml");
    s += builder.bodyRelationships.xml;
    Lit(s, "</Relationships>");
    return s;
}

// A part's relationships file of its <Relationship/> elements.
std::string PartRelationships(const std::string& xml) {
    std::string s = kRelationshipsStart;
    s += xml;
    Lit(s, "</Relationships>");
    return s;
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
// part of WordprocessingML by name.
std::string ContentTypes(const Builder& builder, bool numbering, const Theme& theme) {
    std::string s = kXmlHead;
    Lit(s, "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
           "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
           "<Default Extension=\"xml\" ContentType=\"application/xml\"/>");
    for (const char* extension : { "png", "jpg", "gif", "svg" }) {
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
    if (!theme.fonts.empty()) {
        Lit(s, "<Default Extension=\"odttf\" ContentType=\"application/vnd.openxmlformats-officedocument.obfuscatedFont\"/>");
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
    if (theme.header) part("/word/header1.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml");
    if (theme.footer) part("/word/footer1.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml");
    if (!theme.fonts.empty()) {
        part("/word/fontTable.xml", "application/vnd.openxmlformats-officedocument.wordprocessingml.fontTable+xml");
    }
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
    Builder& builder, Theme& theme, std::vector<PackageEntry>& entries) {
    if (builder.cancelled || Cancelled(options)) return { BuildError::Cancelled };
    if (builder.tooLarge) return { BuildError::OutputTooLarge };
    // The body ends with a paragraph, as Word requires (an empty body, a table last).
    const std::string& body = builder.body;
    if (body.compare(body.size() - 6, 6, "</w:p>") != 0 && body.compare(body.size() - 6, 6, "<w:p/>") != 0) {
        Lit(builder.body, "<w:p/>");
    }
    const bool numbering = !builder.lists.empty();
    AppendSection(builder.body, layout, builder, theme);
    Lit(builder.body, "</w:body></w:document>");
    if (builder.stream) builder.stream->Complete(builder.body);   // its helper packs the rest meanwhile
    package.date = PackageDate(package.front);
    // The header and footer, before the media files move into the package.
    const PdfTheme& t = options.theme;
    Relationships headerRelationships, footerRelationships;
    std::string header, footer;
    if (theme.header) {
        const std::string_view fields[3] = { t.headerLeft, t.headerCenter, t.headerRight };
        header = Band("hdr", "Header", fields, theme, package, layout, builder, headerRelationships);
    }
    if (theme.footer && theme.bands) {
        const std::string_view fields[3] = { t.footerLeft,
            t.footerCenter.empty() && options.pageNumbers ? std::string_view("{page}") : std::string_view(t.footerCenter),
            t.footerRight };
        footer = Band("ftr", "Footer", fields, theme, package, layout, builder, footerRelationships);
    } else if (theme.footer) {
        footer = Footer();
    }
    entries.clear();
    entries.reserve(16 + builder.media.size() + theme.fonts.size());
    entries.push_back({ "[Content_Types].xml", ContentTypes(builder, numbering, theme), true });
    entries.push_back({ "_rels/.rels", PackageRelationships(), true, true });
    if (builder.stream) {
        entries.push_back({ "word/document.xml", std::string(), true });   // the stream holds its bytes
        entries.back().stream = std::move(builder.stream);
    } else {
        entries.push_back({ "word/document.xml", std::move(builder.body), true });
    }
    entries.push_back({ "word/_rels/document.xml.rels", DocumentRelationships(builder, numbering, theme), true });
    entries.push_back({ "word/styles.xml", Styles(colors, layout, package, builder, theme), true, true });
    entries.push_back({ "word/settings.xml", Settings(builder, theme), true, true });
    if (numbering) entries.push_back({ "word/numbering.xml", Numbering(builder), true });
    if (builder.noteCount != 0) {
        const std::string name = builder.footnotes ? "footnotes.xml" : "endnotes.xml";
        entries.push_back({ "word/" + name, Notes(builder), true });
        if (!builder.noteRelationships.xml.empty()) {
            entries.push_back({ "word/_rels/" + name + ".rels", PartRelationships(builder.noteRelationships.xml), true });
        }
    }
    if (theme.header) {
        entries.push_back({ "word/header1.xml", std::move(header), true });
        if (headerRelationships.count != 0) {
            entries.push_back({ "word/_rels/header1.xml.rels", PartRelationships(headerRelationships.xml), true });
        }
    }
    if (theme.footer) {
        entries.push_back({ "word/footer1.xml", std::move(footer), true, !theme.bands });
        if (footerRelationships.count != 0) {
            entries.push_back({ "word/_rels/footer1.xml.rels", PartRelationships(footerRelationships.xml), true });
        }
    }
    if (!theme.fonts.empty()) {
        entries.push_back({ "word/fontTable.xml", FontTable(theme), true });
        entries.push_back({ "word/_rels/fontTable.xml.rels", FontRelationships(theme), true });
        for (size_t index = 0; index < theme.fonts.size(); index++) {
            entries.push_back({ "word/fonts/font" + std::to_string(index + 1) + ".odttf", std::move(theme.fonts[index].data), true });
        }
    }
    entries.push_back({ "docProps/core.xml", CoreProperties(package), true });
    std::string app = kXmlHead;
    Lit(app, "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\">"
             "<Application>RayoMD " RAYOMD_VERSION "</Application></Properties>");
    entries.push_back({ "docProps/app.xml", std::move(app), true, true });
    for (MediaFile& file : builder.media) {
        entries.push_back({ "word/" + file.name, std::move(file.data), false });
        entries.back().held = std::move(file.held);
    }
    BuildResult result;
    result.failedImages = builder.failedImages;
    return result;
}

// The title of the package: the front matter's, else the first heading's, else the file's name.
void Describe(Package& package, const std::string& fallbackTitle) {
    package.title = HasText(package.front.title) ? package.front.title : fallbackTitle;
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
#endif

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
    Package package;
    package.front = FrontMatterMetadata(markdown);
    std::string fallbackTitle;
    if (!FirstHeading(blocks, fallbackTitle)) fallbackTitle = std::string(RayoMd::File::StemOf(options.sourcePath));
    Describe(package, fallbackTitle);
    Theme theme = MakeTheme(options, builder);
    DocumentStart(builder.body);
    if (theme.cover) WriteCover(builder, theme, package, layout, colors, options);
#ifdef RAYOMD_VIEWER
    std::unique_ptr<SourceText> source;
    if (tDocxSource != nullptr) source.reset(new SourceText(markdown, notes));
    builder.source = source.get();
    // Embedded notes are no lines of the document.
    DocxSession* const session = tDocxSource != nullptr && !embedScope ? tDocxSession : nullptr;
    std::unique_ptr<DocxSession::Kept> next;
    if (session != nullptr) {
        next.reset(new DocxSession::Kept);
        builder.next = next.get();
        builder.markdown = markdown;
        if (session->kept && SameOptions(session->kept->options, options)) builder.last = session->kept.get();
    }
    builder.Write(index);
    const BuildResult result = Assemble(options, colors, layout, package, builder, theme, entries);
    if (tDocxSource != nullptr && result.Ok()) TakeSource(builder, entries, *tDocxSource);
    if (session != nullptr && result.Ok()) {
        next->options = options;
        next->options.cancel = nullptr;
        next->options.sourceMap = nullptr;
        next->markdown = markdown;
        next->blocks = std::move(blocks);
        next->sources = tDocxSource->body;
        next->lists = std::move(builder.lists);
        for (PackageEntry& entry : entries) {
            if (entry.name != "word/document.xml") continue;
            entry.held = std::make_shared<const std::string>(std::move(entry.data));
            entry.data = std::string();
            next->body = entry.held;
        }
        session->kept = std::move(next);
    }
    return result;
#else
    builder.Write(index);
    return Assemble(options, colors, layout, package, builder, theme, entries);
#endif
}

#ifdef RAYOMD_VIEWER
BuildResult BuildDocxEntriesWithSource(const std::string& markdown, const PdfOptions& options,
    std::vector<PackageEntry>& entries, DocxSource& source, DocxSession* session) {
    source = DocxSource();
    DocxSource* const outer = tDocxSource;
    DocxSession* const outerSession = tDocxSession;
    tDocxSource = &source;
    tDocxSession = session;
    const BuildResult result = BuildDocxEntries(markdown, options, entries);
    tDocxSource = outer;
    tDocxSession = outerSession;
    return result;
}

DocxSession::DocxSession() = default;
DocxSession::~DocxSession() = default;
#endif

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
    Theme theme = MakeTheme(bookOptions, builder);
    DocumentStart(builder.body);
    // A book's title on a page of its own (a cover holds it instead), then its table of contents
    // with --toc, as the PDF has them.
    if (theme.cover) WriteCover(builder, theme, package, layout, colors, bookOptions);
    else if (!book.title.empty()) builder.WriteTitlePage(book.title);
    if (builder.contentsPage) builder.WriteContentsPage();
    for (size_t index = 0; index < builder.files.size() && !builder.cancelled && !builder.tooLarge; index++) builder.Write(index);
    return Assemble(bookOptions, colors, layout, package, builder, theme, entries);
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
