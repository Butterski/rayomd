// SPDX-License-Identifier: Apache-2.0

#include "epub.h"
#include "epub_xhtml.h"

#include "access_policy.h"
#include "book.h"
#include "contents.h"
#include "dialect.h"
#include "embeds.h"
#include "front_matter.h"
#include "helper_pool.h"
#include "rayomd_pdf_source.h"
#include "zip_writer.h"
#include "../common/exact_math.h"
#include "../common/file_io.h"
#include "../common/path.h"
#include "../common/thread_object.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdlib>
#include <cstring>

// An EPUB's build: the parse, the chapters (epub_xhtml.cpp), the package documents, navigation,
// style sheet and fonts, and the ZIP. Contract: docs/development/native_epub.md.

namespace TinyPdf::Internal {
namespace Epub {

uint32_t Grey(uint32_t rgb) {
    const double r = ((rgb >> 16) & 255) / 255.0;
    const double g = ((rgb >> 8) & 255) / 255.0;
    const double b = (rgb & 255) / 255.0;
    const long long luminance = RayoMd::ExactMath::LlRound((0.299 * r + 0.587 * g + 0.114 * b) * 1000.0);
    if (luminance < 500) return 0;
    const uint32_t level = static_cast<uint32_t>(RayoMd::ExactMath::LlRound(static_cast<double>(luminance) / 1000.0 * 255.0));
    return std::min<uint32_t>(level, 255) * 0x010101u;
}

void AppendColor(std::string& out, uint32_t rgb) {
    static constexpr char kHex[] = "0123456789abcdef";
    out += '#';
    for (int shift = 20; shift >= 0; shift -= 4) out += kHex[(rgb >> shift) & 15];
}

Colors MakeColors(const PdfOptions& options) {
    const PdfTheme& theme = options.theme;
    const auto pick = [](int32_t themed, uint32_t style) { return themed >= 0 ? static_cast<uint32_t>(themed) : style; };
    Colors c{};
    c.text = pick(theme.palette.fg, 0x141414);
    c.heading = pick(theme.headingColor, 0x050505);
    c.link = pick(theme.linkColor, 0x0D4DAD);
    c.rule = pick(theme.accentColor, 0xADADAD);
    c.quoteBar = pick(theme.accentColor, 0x739EB8);
    c.codeText = pick(theme.palette.fg, 0x2E2E2B);
    c.codeFill = pick(theme.palette.surface, 0xF0F0EB);
    c.codeTile = pick(theme.palette.surface, 0xF2F2ED);
    c.tableFill = pick(theme.palette.surface, 0xE8EDF2);
    c.border = pick(theme.palette.border, 0xB8B8B8);
    c.quoteFill = 0xF0F2F5;
    c.quoteText = 0x2E383F;
    c.mark = 0xFFF8C5;
    c.mathTile = pick(theme.palette.surface, 0xF7F7F2);
    c.plainCode = 0x1F1F1F;
    c.inserted = 0xDAFBE1;
    c.deleted = 0xFFEBE9;
    const uint32_t alerts[8] = { 0x739EB8, 0x0A69D9, 0x1A8038, 0x824FDE, 0x996600, 0xD1242E, 0x00949E, 0x808080 };
    // The titles: the bars' colours, darkened where they had less than WCAG's 4.5:1 on quoteFill.
    const uint32_t titles[8] = { 0x739EB8, 0x0A69D9, 0x197D37, 0x824FDE, 0x946300, 0xD1242E, 0x007982, 0x6D6D6D };
    const uint32_t tokens[10] = { 0x1F1F1F, 0x59636E, 0x0A3069, 0x0550AE, 0xCF222E, 0x6639BA, 0x953800, 0x116329,
                                  0x82071E, 0x8250DF };
    std::memcpy(c.alerts, alerts, sizeof(alerts));
    std::memcpy(c.alertTitles, titles, sizeof(titles));
    std::memcpy(c.tokens, tokens, sizeof(tokens));
    if (options.blackText) {
        for (uint32_t* color : { &c.text, &c.heading, &c.link, &c.rule, &c.quoteBar, &c.codeText, &c.codeFill, &c.codeTile,
                                 &c.tableFill, &c.border, &c.quoteFill, &c.quoteText, &c.mark, &c.mathTile, &c.plainCode,
                                 &c.inserted, &c.deleted }) {
            *color = Grey(*color);
        }
        for (uint32_t& color : c.alerts) color = Grey(color);
        for (uint32_t& color : c.alertTitles) color = Grey(color);
        for (uint32_t& color : c.tokens) color = Grey(color);
    }
    return c;
}

} // namespace Epub

using namespace Epub;

namespace {

constexpr size_t kMaxSourceBytes = size_t(128) << 20;
constexpr size_t kMaxFontBytes = size_t(32) << 20;

bool Cancelled(const PdfOptions& options) {
    return CancelSet(options.cancel);
}

// ---- metadata -----------------------------------------------------------------------------------
struct Package {
    std::string identifier;   // urn:uuid:...
    std::string title;
    std::string language;
    std::string modified;     // YYYY-MM-DDThh:mm:ssZ
    DocumentMetadata front;
    std::vector<ContentsEntry> nav;
    std::string bookTitle;    // a book's title page; empty without
};

// A version-5-style UUID of the source's SHA-256: the same source, the same identifier.
std::string Identifier(std::string_view source) {
    std::string hex = RayoMd::PdfSource::Sha256Hex(source);
    hex[12] = '5';
    const char variant = hex[16];
    const int value = variant <= '9' ? variant - '0' : variant - 'a' + 10;
    hex[16] = "89ab"[value & 3];
    std::string id = "urn:uuid:";
    id.append(hex, 0, 8);
    id += '-';
    id.append(hex, 8, 4);
    id += '-';
    id.append(hex, 12, 4);
    id += '-';
    id.append(hex, 16, 4);
    id += '-';
    id.append(hex, 20, 12);
    return id;
}

bool Digits(std::string_view text, size_t at, size_t count, int& value) {
    if (at + count > text.size()) return false;
    value = 0;
    for (size_t k = at; k < at + count; k++) {
        if (text[k] < '0' || text[k] > '9') return false;
        value = value * 10 + (text[k] - '0');
    }
    return true;
}

int DaysInMonth(int year, int month) {
    static constexpr int kDays[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return month == 2 && leap ? 29 : kDays[month - 1];
}

void AppendDateTime(std::string& out, int year, int month, int day, int hour, int minute, int second) {
    AppendUnsigned(out, static_cast<uint64_t>(year), 4);
    out += '-';
    AppendUnsigned(out, static_cast<uint64_t>(month), 2);
    out += '-';
    AppendUnsigned(out, static_cast<uint64_t>(day), 2);
    out += 'T';
    AppendUnsigned(out, static_cast<uint64_t>(hour), 2);
    out += ':';
    AppendUnsigned(out, static_cast<uint64_t>(minute), 2);
    out += ':';
    AppendUnsigned(out, static_cast<uint64_t>(second), 2);
    out += 'Z';
}

// The front matter's date when it reads as YYYY-MM-DD[THH:MM[:SS]][Z].
bool FrontMatterDate(std::string_view date, std::string& out) {
    int year, month, day, hour = 0, minute = 0, second = 0;
    if (!Digits(date, 0, 4, year) || date.size() < 10 || date[4] != '-' || !Digits(date, 5, 2, month) ||
        date[7] != '-' || !Digits(date, 8, 2, day)) {
        return false;
    }
    size_t at = 10;
    if (at < date.size() && date[at] == 'T') {
        if (!Digits(date, at + 1, 2, hour) || at + 3 >= date.size() || date[at + 3] != ':' ||
            !Digits(date, at + 4, 2, minute)) {
            return false;
        }
        at += 6;
        if (at < date.size() && date[at] == ':') {
            if (!Digits(date, at + 1, 2, second)) return false;
            at += 3;
        }
    }
    if (at < date.size() && date[at] == 'Z') at++;
    if (at != date.size() || year < 1 || month < 1 || month > 12 || day < 1 || day > DaysInMonth(year, month) ||
        hour > 23 || minute > 59 || second > 59) {
        return false;
    }
    AppendDateTime(out, year, month, day, hour, minute, second);
    return true;
}

// SOURCE_DATE_EPOCH, seconds from 1970 to the end of year 9999.
bool SourceDateEpoch(std::string& out) {
    const char* value = std::getenv("SOURCE_DATE_EPOCH");
    if (value == nullptr || *value == '\0') return false;
    uint64_t seconds = 0;
    for (const char* at = value; *at != '\0'; at++) {
        if (*at < '0' || *at > '9' || seconds > 253402300799ull) return false;
        seconds = seconds * 10 + static_cast<uint64_t>(*at - '0');
    }
    if (seconds > 253402300799ull) return false;
    // Howard Hinnant's civil_from_days.
    const long long days = static_cast<long long>(seconds / 86400);
    const long long rest = static_cast<long long>(seconds % 86400);
    const long long z = days + 719468;
    const long long era = z / 146097;
    const long long dayOfEra = z - era * 146097;
    const long long yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
    const long long dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
    const long long monthPart = (5 * dayOfYear + 2) / 153;
    const int day = static_cast<int>(dayOfYear - (153 * monthPart + 2) / 5 + 1);
    const int month = static_cast<int>(monthPart < 10 ? monthPart + 3 : monthPart - 9);
    const int year = static_cast<int>(yearOfEra + era * 400 + (month <= 2 ? 1 : 0));
    AppendDateTime(out, year, month, day, static_cast<int>(rest / 3600), static_cast<int>(rest / 60 % 60),
                   static_cast<int>(rest % 60));
    return true;
}

std::string Modified(const DocumentMetadata& front) {
    std::string modified;
    if (FrontMatterDate(front.date, modified) || SourceDateEpoch(modified)) return modified;
    return "2000-01-01T00:00:00Z";
}

// The text of the first heading at any depth (HeadingText).
bool FirstHeading(const std::vector<Block>& blocks, std::string& out) {
    for (const Block& block : blocks) {
        if (block.type == BlockType::Heading && !block.text.empty()) {
            out = HeadingText(block);
            if (!out.empty()) return true;
        }
        if (FirstHeading(block.children, out)) return true;
    }
    return false;
}

// Whether `text` keeps a character other than white space once written as XML (AppendXmlText
// drops controls): a title, creator or subject may not be empty.
bool HasText(std::string_view text) {
    std::string written;
    AppendXmlText(written, text);
    return written.find_first_not_of(" \t\r\n") != std::string::npos;
}

// Splits `text` at `separator`, each piece trimmed, empty ones (HasText) left out.
std::vector<std::string> Split(const std::string& text, std::string_view separator) {
    std::vector<std::string> pieces;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find(separator, start);
        if (end == std::string::npos) end = text.size();
        size_t first = start, last = end;
        while (first < last && (text[first] == ' ' || text[first] == '\t')) first++;
        while (last > first && (text[last - 1] == ' ' || text[last - 1] == '\t')) last--;
        if (HasText(std::string_view(text).substr(first, last - first))) pieces.push_back(text.substr(first, last - first));
        start = end + separator.size();
    }
    return pieces;
}

// ---- package documents --------------------------------------------------------------------------
void AppendXhtmlStart(std::string& out, const Package& package) {
    out += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE html>\n"
           "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"http://www.idpf.org/2007/ops\" xml:lang=\"";
    AppendXmlText(out, package.language, true);
    Lit(out, "\" lang=\"");
    AppendXmlText(out, package.language, true);
    Lit(out, "\">\n<head><meta charset=\"UTF-8\"/><title>");
    AppendXmlText(out, package.title);
    Lit(out, "</title><link rel=\"stylesheet\" type=\"text/css\" href=\"style.css\"/></head>\n<body>\n");
}

constexpr char kXhtmlEnd[] = "</body>\n</html>\n";

std::string StyleSheet(const Colors& c, const std::string& fontFaces) {
    std::string css = "@charset \"UTF-8\";\n";
    css += fontFaces;
    const auto color = [&css](const char* before, uint32_t rgb, const char* after) {
        css += before;
        AppendColor(css, rgb);
        css += after;
    };
    // A word wider than the line is cut, as the PDF cuts it; in table cells anywhere, so a table
    // of many columns fits the screen instead of running off it.
    Lit(css, "body { font-family: ");
    if (!fontFaces.empty()) Lit(css, "\"RayoTheme\", ");
    color("sans-serif; color: ", c.text, "; line-height: 1.35; overflow-wrap: break-word; }\n");
    color("h1, h2, h3, h4, h5, h6 { color: ", c.heading,
          "; font-weight: bold; line-height: 1.2; margin: 1em 0 0.45em; page-break-after: avoid; break-after: avoid; }\n");
    css += "h1 { font-size: 2.26em; } h2 { font-size: 1.91em; } h3 { font-size: 1.57em; } h4 { font-size: 1.3em; } "
           "h5 { font-size: 1.13em; } h6 { font-size: 1.04em; }\n"
           "p { margin: 0 0 0.45em; }\n"
           ".c { text-align: center; } .r { text-align: right; }\n";
    // Links are underlined in text, where colour alone would not tell them (WCAG 1.4.1); the
    // navigation and tables of contents are lists of links only.
    color("a { color: ", c.link, "; }\nsection.toc a, nav a { text-decoration: none; }\n");
    // "monospace, monospace": a lone "monospace" makes web engines size code from 13 px, not the
    // text's 16 (code a fifth smaller than the PDF draws it).
    color("code { font-family: monospace, monospace; color: ", c.codeText, "; ");
    color("background: ", c.codeFill, "; padding: 0 0.15em; }\n");
    color("pre.code, pre.math-source { font-family: monospace, monospace; background: ", c.codeTile,
          "; padding: 0.5em 0.7em; white-space: pre-wrap; overflow-wrap: break-word; tab-size: 4; font-size: 0.83em; "
          "line-height: 1.35; }\n");
    color("pre.math-source { background: ", c.mathTile, "; }\n");
    color("pre code { background: none; padding: 0; color: ", c.plainCode, "; }\n");
    for (int index = 1; index <= 9; index++) {
        Lit(css, ".t");
        css += static_cast<char>('0' + index);
        color(" { color: ", c.tokens[index], "; }\n");
    }
    Lit(css, ".li, .ld { display: block; }");
    color(" .li { background: ", c.inserted, "; }");
    color(" .ld { background: ", c.deleted, "; }\n");
    color("blockquote, .alert { margin: 0.5em 0; padding: 0.3em 0.8em; border-left: 0.26em solid ", c.quoteBar, "; ");
    color("background: ", c.quoteFill, "; ");
    color("color: ", c.quoteText, "; }\n");
    Lit(css, ".alert-title { font-weight: bold; margin: 0 0 0.3em; }\n");
    for (int index = 1; index <= 7; index++) {
        const char digit = static_cast<char>('0' + index);
        Lit(css, ".a");
        css += digit;
        color(" { border-left-color: ", c.alerts[index], "; }");
        Lit(css, " .a");
        css += digit;
        color(" .alert-title { color: ", c.alertTitles[index], "; }\n");
    }
    Lit(css, "table { border-collapse: collapse; margin: 0.5em 0; font-size: 0.83em; }\n");
    color("th, td { border: 0.04em solid ", c.border,
          "; padding: 0.25em 0.45em; vertical-align: top; overflow-wrap: anywhere; }\n");
    color("th { background: ", c.tableFill, "; font-weight: bold; }\n");
    color("hr { border: none; border-top: 0.07em solid ", c.rule, "; margin: 0.45em 0 1.1em; }\n");
    Lit(css, "ul.task { list-style: none; padding-left: 1.2em; }\n");
    color("mark { background: ", c.mark, "; color: inherit; }\n");
    css += "img { max-width: 100%; }\n"
           ".img { text-align: center; margin: 0.9em 0; } .img.l { text-align: left; } .img.r { text-align: right; }\n"
           ".img img { margin: 0 0.25em; vertical-align: bottom; }\n"
           "figure.diagram { margin: 0.9em 0; text-align: center; }\n"
           "p.math { text-align: center; margin: 0.45em 0 0.8em; }\n"
           "span.md { display: block; text-align: center; margin: 0.3em 0; }\n"
           ".num { font-weight: bold; }\n";
    color("section.footnotes { font-size: 0.85em; border-top: 0.04em solid ", c.rule,
          "; margin-top: 1.5em; padding-top: 0.5em; }\n");
    css += "section.toc ol, nav ol { list-style: none; padding-left: 0; } "
           "section.toc ol ol, nav ol ol { padding-left: 1.5em; }\n"
           ".cover, h1.title { text-align: center; } .cover { margin-top: 30%; }\n";
    return css;
}

// --embed-fonts: the theme's font files whole, at most 32 MiB in all, as @font-face rules; none
// when the regular face cannot be embedded, as the family would then set all text in another.
std::string EmbedFonts(const PdfOptions& options, Builder& builder) {
    std::string faces;
    if (!options.embedFonts || options.theme.fontPath.empty()) return faces;
    struct Face {
        const std::string* path;
        const char* weight;
        const char* style;
    };
    const Face list[] = { { &options.theme.fontPath, "normal", "normal" },
                          { &options.theme.fontBoldPath, "bold", "normal" },
                          { &options.theme.fontItalicPath, "normal", "italic" },
                          { &options.theme.fontBoldItalicPath, "bold", "italic" } };
    size_t total = 0;
    int count = 0;
    for (const Face& face : list) {
        if (face.path->empty()) continue;
        std::string bytes;
        const char* extension = nullptr;
        const char* type = nullptr;
        bool local = true;
#ifdef _WIN32
        local = IsLocalThemeFile(*face.path);
#endif
        if (local && RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(*face.path), kMaxFontBytes - total, bytes) &&
            bytes.size() >= 4) {
            if (std::memcmp(bytes.data(), "\0\1\0\0", 4) == 0 || std::memcmp(bytes.data(), "true", 4) == 0) {
                extension = ".ttf";
                type = "font/ttf";
            } else if (std::memcmp(bytes.data(), "OTTO", 4) == 0) {
                extension = ".otf";
                type = "font/otf";
            }
        }
        if (type == nullptr) {
            if (face.path == list[0].path) return faces;
            continue;
        }
        std::string name = "fonts/f" + std::to_string(count) + extension;
        const size_t size = bytes.size();
        if (!builder.AddMedia({ name, std::move(bytes), type, true })) break;
        total += size;
        count++;
        Lit(faces, "@font-face { font-family: \"RayoTheme\"; font-weight: ");
        faces += face.weight;
        Lit(faces, "; font-style: ");
        faces += face.style;
        Lit(faces, "; src: url(\"");
        faces += name;
        Lit(faces, "\"); }\n");
    }
    return faces;
}

// A theme's cover: its logo, the title, the subject, the author and the date.
std::string CoverBody(const PdfOptions& options, const Package& package, Builder& builder) {
    std::string body = "<section class=\"cover\" epub:type=\"cover\">\n";
    const std::string& logo = options.theme.logoPath;
    std::string bytes;
    std::string name;
    bool local = !logo.empty();
#ifdef _WIN32
    local = local && IsLocalThemeFile(logo);
#endif
    if (local && RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(logo), kMaxImageBytes, bytes) &&
        builder.AddImage("logo:" + logo, std::move(bytes), name)) {
        Lit(body, "<p><img src=\"");
        body += name;
        Lit(body, "\" alt=\"\"/></p>\n");
        builder.visual = true;
    } else if (!logo.empty()) {
        builder.failedImages++;   // as the PDF counts a logo it cannot show
    }
    Lit(body, "<h1>");
    AppendXmlText(body, package.title);
    Lit(body, "</h1>\n");
    for (const std::string* line : { &package.front.subject, &package.front.author, &package.front.date }) {
        if (line->empty()) continue;
        Lit(body, "<p>");
        AppendXmlText(body, *line);
        Lit(body, "</p>\n");
    }
    Lit(body, "</section>\n");
    return body;
}

std::string NavDocument(const Package& package, const Builder& builder) {
    std::string nav;
    AppendXhtmlStart(nav, package);
    Lit(nav, "<nav epub:type=\"toc\" id=\"toc\" role=\"doc-toc\"><h1>Contents</h1>\n");
    std::string list;
    if (builder.AppendContentsList(list, package.nav, true) != 0) {
        builder.AppendResolved(nav, list);
    } else {
        Lit(nav, "<ol>\n<li><a href=\"");
        AppendChapterName(nav, 0);
        Lit(nav, "\">");
        AppendXmlText(nav, package.title);
        Lit(nav, "</a></li>\n</ol>\n");
    }
    Lit(nav, "</nav>\n");
    nav += kXhtmlEnd;
    return nav;
}

std::string NcxDocument(const Package& package, const Builder& builder) {
    const std::vector<Builder::NavItem> items = builder.NavItems(package.nav, true);
    int depth = 1;
    for (const Builder::NavItem& item : items) depth = std::max(depth, item.level);
    std::string ncx = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                      "<ncx xmlns=\"http://www.daisy.org/z3986/2005/ncx/\" version=\"2005-1\" xml:lang=\"";
    AppendXmlText(ncx, package.language, true);
    Lit(ncx, "\">\n<head><meta name=\"dtb:uid\" content=\"");
    AppendXmlText(ncx, package.identifier, true);
    Lit(ncx, "\"/><meta name=\"dtb:depth\" content=\"");
    AppendUnsigned(ncx, static_cast<uint64_t>(depth));
    ncx += "\"/><meta name=\"dtb:totalPageCount\" content=\"0\"/><meta name=\"dtb:maxPageNumber\" content=\"0\"/></head>\n"
           "<docTitle><text>";
    AppendXmlText(ncx, package.title);
    Lit(ncx, "</text></docTitle>\n<navMap>\n");
    const auto point = [&ncx](size_t order, const std::string& text) {
        Lit(ncx, "<navPoint id=\"p");
        AppendUnsigned(ncx, order);
        Lit(ncx, "\" playOrder=\"");
        AppendUnsigned(ncx, order);
        Lit(ncx, "\"><navLabel><text>");
        const size_t before = ncx.size();
        AppendXmlText(ncx, text);
        if (ncx.size() == before) Lit(ncx, "Untitled");
        Lit(ncx, "</text></navLabel><content src=\"");
    };
    if (items.empty()) {
        point(1, package.title);
        AppendChapterName(ncx, 0);
        Lit(ncx, "\"/></navPoint>\n");
    }
    int open = 0;
    for (size_t index = 0; index < items.size(); index++) {
        const Builder::NavItem& item = items[index];
        for (; open >= item.level; open--) Lit(ncx, "</navPoint>\n");
        point(index + 1, *item.text);
        if (item.target != kNone) {
            builder.AppendTargetHref(ncx, item.target);
        } else {
            // A part: the chapter of the first entry under it (NavItems keeps a part only with one).
            size_t next = index + 1;
            while (next < items.size() && items[next].target == kNone) next++;
            if (next < items.size()) builder.AppendTargetHref(ncx, items[next].target, false);
            else AppendChapterName(ncx, 0);
        }
        Lit(ncx, "\"/>\n");
        open = item.level;
    }
    for (; open > 0; open--) Lit(ncx, "</navPoint>\n");
    Lit(ncx, "</navMap>\n</ncx>\n");
    return ncx;
}

std::string PackageDocument(const Package& package, const Builder& builder, bool cover, bool titlePage) {
    std::string opf = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                      "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"uid\" xml:lang=\"";
    AppendXmlText(opf, package.language, true);
    Lit(opf, "\">\n<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n<dc:identifier id=\"uid\">");
    opf += package.identifier;
    Lit(opf, "</dc:identifier>\n<dc:title>");
    AppendXmlText(opf, package.title);
    Lit(opf, "</dc:title>\n<dc:language>");
    AppendXmlText(opf, package.language);
    Lit(opf, "</dc:language>\n");
    for (const std::string& author : Split(package.front.author, "; ")) {
        Lit(opf, "<dc:creator>");
        AppendXmlText(opf, author);
        Lit(opf, "</dc:creator>\n");
    }
    if (HasText(package.front.subject)) {
        Lit(opf, "<dc:description>");
        AppendXmlText(opf, package.front.subject);
        Lit(opf, "</dc:description>\n");
    }
    for (const std::string& keyword : Split(package.front.keywords, ", ")) {
        Lit(opf, "<dc:subject>");
        AppendXmlText(opf, keyword);
        Lit(opf, "</dc:subject>\n");
    }
    Lit(opf, "<meta property=\"dcterms:modified\">");
    opf += package.modified;
    Lit(opf, "</meta>\n<meta property=\"schema:accessMode\">textual</meta>\n");
    if (builder.visual) Lit(opf, "<meta property=\"schema:accessMode\">visual</meta>\n");
    opf += "<meta property=\"schema:accessModeSufficient\">textual</meta>\n"
           "<meta property=\"schema:accessibilityFeature\">structuralNavigation</meta>\n"
           "<meta property=\"schema:accessibilityFeature\">tableOfContents</meta>\n"
           "<meta property=\"schema:accessibilityFeature\">readingOrder</meta>\n";
    if (builder.visual) Lit(opf, "<meta property=\"schema:accessibilityFeature\">alternativeText</meta>\n");
    opf += "<meta property=\"schema:accessibilityHazard\">none</meta>\n"
           "<meta property=\"schema:accessibilitySummary\">Converted from Markdown by RayoMD. Images, diagrams and "
           "formulas carry text alternatives.</meta>\n"
           "</metadata>\n<manifest>\n"
           "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>\n"
           "<item id=\"ncx\" href=\"toc.ncx\" media-type=\"application/x-dtbncx+xml\"/>\n"
           "<item id=\"css\" href=\"style.css\" media-type=\"text/css\"/>\n";
    if (cover) Lit(opf, "<item id=\"cover\" href=\"cover.xhtml\" media-type=\"application/xhtml+xml\"/>\n");
    if (titlePage) Lit(opf, "<item id=\"title\" href=\"title.xhtml\" media-type=\"application/xhtml+xml\"/>\n");
    if (builder.contentsPage) Lit(opf, "<item id=\"contents\" href=\"contents.xhtml\" media-type=\"application/xhtml+xml\"/>\n");
    std::string chapter;
    for (size_t index = 0; index < builder.chapters.size(); index++) {
        chapter.clear();
        AppendChapterName(chapter, index);
        Lit(opf, "<item id=\"");
        opf.append(chapter, 0, chapter.size() - 6);   // "c0001", the name without ".xhtml"
        Lit(opf, "\" href=\"");
        opf += chapter;
        Lit(opf, "\" media-type=\"application/xhtml+xml\"/>\n");
    }
    for (size_t index = 0; index < builder.media.size(); index++) {
        const MediaFile& file = builder.media[index];
        Lit(opf, "<item id=\"r");
        AppendUnsigned(opf, index);
        Lit(opf, "\" href=\"");
        opf += file.name;
        Lit(opf, "\" media-type=\"");
        opf += file.type;
        Lit(opf, "\"/>\n");
    }
    Lit(opf, "</manifest>\n<spine toc=\"ncx\">\n");
    if (cover) Lit(opf, "<itemref idref=\"cover\"/>\n");
    if (titlePage) Lit(opf, "<itemref idref=\"title\"/>\n");
    if (builder.contentsPage) Lit(opf, "<itemref idref=\"contents\"/>\n");
    for (size_t index = 0; index < builder.chapters.size(); index++) {
        chapter.clear();
        AppendChapterName(chapter, index);
        Lit(opf, "<itemref idref=\"");
        opf.append(chapter, 0, chapter.size() - 6);
        Lit(opf, "\"/>\n");
    }
    Lit(opf, "</spine>\n</package>\n");
    return opf;
}

// The entries of the EPUB once its chapters are written in `colors`.
BuildResult Assemble(const PdfOptions& options, const Colors& colors, Package& package, Builder& builder,
    std::vector<EpubEntry>& entries) {
    if (builder.cancelled || Cancelled(options)) return { BuildError::Cancelled };
    if (builder.tooLarge) return { BuildError::OutputTooLarge };
    const bool cover = options.theme.cover;
    std::string coverBody;
    if (cover) coverBody = CoverBody(options, package, builder);
    const bool titlePage = !cover && !package.bookTitle.empty();
    const std::string fontFaces = EmbedFonts(options, builder);
    entries.clear();
    entries.reserve(8 + builder.chapters.size() + builder.media.size());
    entries.push_back({ "mimetype", "application/epub+zip", false });
    entries.push_back({ "META-INF/container.xml",
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                        "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
                        "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>"
                        "</rootfiles>\n</container>\n", true, true });
    entries.push_back({ "OEBPS/content.opf", PackageDocument(package, builder, cover, titlePage), true });
    entries.push_back({ "OEBPS/nav.xhtml", NavDocument(package, builder), true });
    entries.push_back({ "OEBPS/toc.ncx", NcxDocument(package, builder), true });
    entries.push_back({ "OEBPS/style.css", StyleSheet(colors, fontFaces), true, true });
    std::string start;
    AppendXhtmlStart(start, package);
    const auto page = [&](std::string name, std::string body) {
        builder.Resolve(body, start, kXhtmlEnd);
        entries.push_back({ std::move(name), std::move(body), true });
    };
    if (cover) page("OEBPS/cover.xhtml", std::move(coverBody));
    if (titlePage) {
        std::string body = "<h1 class=\"title\">";
        AppendXmlText(body, package.bookTitle);
        Lit(body, "</h1>\n");
        page("OEBPS/title.xhtml", std::move(body));
    }
    if (builder.contentsPage) {
        // A book's --toc: its table of contents after the title page, as the PDF has it.
        std::string body = "<section class=\"toc\" role=\"doc-toc\"><h2>Contents</h2>\n";
        builder.AppendContentsList(body, *builder.contents, false);
        Lit(body, "</section>\n");
        page("OEBPS/contents.xhtml", std::move(body));
    }
    for (size_t index = 0; index < builder.chapters.size(); index++) {
        std::string name = "OEBPS/";
        AppendChapterName(name, index);
        page(std::move(name), std::move(builder.chapters[index]));
    }
    for (MediaFile& file : builder.media) entries.push_back({ "OEBPS/" + file.name, std::move(file.data), !file.stored });
    BuildResult result;
    result.pages = static_cast<uint32_t>(builder.chapters.size());
    result.failedImages = builder.failedImages;
    return result;
}

// The language and title of a package, its identifier and date.
void Describe(Package& package, const std::string& identifierSource, const std::string& fallbackTitle) {
    package.identifier = Identifier(identifierSource);
    package.language = package.front.lang.empty() ? "und" : package.front.lang;   // well-formed (IsLanguageTag)
    package.title = HasText(package.front.title) ? package.front.title
                  : HasText(fallbackTitle)       ? fallbackTitle
                                                 : "Untitled";
    package.modified = Modified(package.front);
}

} // namespace

BuildResult BuildEpubEntries(const std::string& markdown, const PdfOptions& options, std::vector<EpubEntry>& entries) {
    entries.clear();
    if (markdown.size() > kMaxSourceBytes) return { BuildError::SourceTooLarge };
    if (Cancelled(options)) return { BuildError::Cancelled };
    const DialectScope dialect(options.dialect, options.hideTags);
    const KeepSymbolsScope symbols(true);   // the reader's fonts show U+2705, U+26A0 and U+274C
    // Obsidian's note embeds, which the parse splices in and whose images resolve from their notes'
    // folders while the chapters are written.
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
    Package package;
    package.nav = ListContents(blocks, options.tocDepth);
    const Colors colors = MakeColors(options);
    Builder builder(options, colors);
    if (options.numberHeadings > 0) {
        const std::vector<HeadingNumber> numbers = NumberHeadings(blocks, options.numberHeadings);
        NumberContents(contents, numbers);
        NumberContents(package.nav, numbers);
        for (const HeadingNumber& number : numbers) builder.numbers.emplace(number.heading, number.number);
    }
    if (Cancelled(options)) return { BuildError::Cancelled };
    builder.contents = &contents;
    SourceFile file;
    file.blocks = &blocks;
    file.notes = &notes;
    file.sourceBytes = markdown.size();
    builder.Write(builder.AddFile(std::move(file)));
    package.front = FrontMatterMetadata(markdown);
    std::string fallbackTitle;
    if (!FirstHeading(blocks, fallbackTitle)) fallbackTitle = std::string(RayoMd::File::StemOf(options.sourcePath));
    Describe(package, markdown, fallbackTitle);
    return Assemble(options, colors, package, builder, entries);
}

BuildResult BuildBookEpubEntries(const Book& book, const PdfOptions& options, std::vector<EpubEntry>& entries) {
    entries.clear();
    size_t total = 0;
    for (const BookChapter& chapter : book.chapters) total += chapter.markdown.size();
    if (total > kMaxSourceBytes) return { BuildError::SourceTooLarge };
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
    std::string identifierSource;
    for (const BookChapter& chapter : book.chapters) {
        texts.push_back(chapter.markdown);
        titles.push_back(chapter.title);
        identifierSource += chapter.markdown;
        identifierSource += '\0';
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
    Package package;
    package.nav = !contents.empty() ? contents : BookContents(listed, options.tocDepth);
    const Colors colors = MakeColors(bookOptions);
    Builder builder(bookOptions, colors);
    if (options.numberHeadings > 0) {
        const std::vector<HeadingNumber> numbers = NumberBookHeadings(listed, options.numberHeadings);
        NumberContents(contents, numbers);
        NumberContents(package.nav, numbers);
        for (const HeadingNumber& number : numbers) builder.numbers.emplace(number.heading, number.number);
    }
    builder.contents = &contents;
    builder.contentsPage = options.toc && !contents.empty();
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
    for (size_t index = 0; index < builder.files.size() && !builder.cancelled && !builder.tooLarge; index++) builder.Write(index);
    if (builder.files.empty()) {
        // A book of parts alone: one chapter that says so.
        builder.chapters.emplace_back(kEmptyDocument);
    }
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
    package.bookTitle = book.title;
    Describe(package, identifierSource, fallbackTitle);
    return Assemble(bookOptions, colors, package, builder, entries);
}

namespace {

// The entries the same in every EPUB of the same options (EpubEntry::shared), kept packed for the
// thread while their bytes stay the same: a batch or --serve deflates them once.
struct SharedEntry {
    std::string name;
    std::string data;
    ZipPacked packed;
    bool valid = false;
};

bool AddShared(ZipWriter& zip, const EpubEntry& entry) {
    RAYOMD_THREAD_OBJECT(std::vector<SharedEntry>, kept);
    auto slot = std::find_if(kept.begin(), kept.end(), [&](const SharedEntry& e) { return e.name == entry.name; });
    if (slot == kept.end()) slot = kept.insert(kept.end(), SharedEntry{ entry.name, {}, {}, false });
    if (!slot->valid || slot->data != entry.data) {
        slot->valid = ZipWriter::Pack(entry.data, slot->packed);
        if (!slot->valid) return false;
        slot->data = entry.data;
    }
    return zip.AddPacked(entry.name, slot->packed);
}

// Entries deflated ahead of the ZIP, largest first, each on its own, by the building thread and
// the process's helpers (helper_pool.h), until the build is cancelled. ZipWriter::AddPacked then
// writes what AddDeflated would, in the entries' order: the EPUB is the same with any number of
// helpers.
class PackJob final : public HelperJob {
public:
    PackJob(const std::vector<EpubEntry>& entries, std::vector<size_t>&& order, const std::atomic<bool>* cancel)
        : entries_(entries), order_(std::move(order)), cancel_(cancel), packed_(entries.size()), valid_(entries.size()) {}

    void Work() override {
        for (size_t at; !CancelSet(cancel_) && (at = next_.fetch_add(1, std::memory_order_relaxed)) < order_.size();) {
            const size_t index = order_[at];
            valid_[index] = ZipWriter::Pack(entries_[index].data, packed_[index]);
        }
    }
    // Entry `index` packed (once Work returned on the building thread and the helpers left).
    const ZipPacked* Packed(size_t index) const { return valid_[index] ? &packed_[index] : nullptr; }
    void Release(size_t index) { ZipPacked().bytes.swap(packed_[index].bytes); }

private:
    const std::vector<EpubEntry>& entries_;
    const std::vector<size_t> order_;
    const std::atomic<bool>* const cancel_;
    std::vector<ZipPacked> packed_;
    std::vector<char> valid_;   // not vector<bool>: threads write neighbouring entries
    std::atomic<size_t> next_{ 0 };
};

// Below this much deflate input besides the largest entry, waking helpers costs more than they
// take over (a wake about 5 µs, a new helper's thread and tables some tens; 16 KiB about 90 µs to
// deflate).
constexpr size_t kSharedPackBytes = size_t(16) << 10;

// The helpers to ask for an EPUB's entries: as many as the input besides the largest entry, which
// one thread deflates alone, keeps as busy as that one (README.md: one, beside its chapter; a
// document of formulas: all), one for each CPU the process may run on that no other EPUB being
// zipped holds, within its share of the pool.
unsigned PackHelpers(size_t entries, size_t sharedBytes, size_t largest, unsigned zips) {
    static const unsigned cpus = RayoMd::Thread::UsableCpus();
    if (entries < 2 || sharedBytes < kSharedPackBytes || cpus <= zips) return 0;
    const size_t balanced = (sharedBytes + largest - 1) / largest;
    return (unsigned)std::min<size_t>({ cpus - zips, kMaxHelpers / zips, entries - 1, balanced });
}

// The entries zipped: mimetype first and stored, compressed images and fonts stored, the rest
// deflated where that is smaller, until `cancel` is set. The ZIP's room is taken once, and each
// entry is let go once it is in. With helpers, the deflated entries are packed first (PackJob)
// and held packed until they are written.
BuildResult Zip(BuildResult result, std::vector<EpubEntry>& entries, std::string& epubBytes,
    const std::atomic<bool>* cancel) {
    epubBytes.clear();
    if (!result.Ok()) return result;
    size_t total = 0;
    size_t room = ZipWriter::kEndBytes;
    std::vector<size_t> order;
    size_t packBytes = 0, largest = 0;
    for (size_t index = 0; index < entries.size(); index++) {
        const EpubEntry& entry = entries[index];
        total += entry.data.size() + entry.name.size() + 76;
        room += ZipWriter::Bound(entry.name.size(), entry.data.size(), entry.deflate);
        if (entry.deflate && !entry.shared && !entry.data.empty()) {
            order.push_back(index);
            packBytes += entry.data.size();
            largest = std::max(largest, entry.data.size());
        }
    }
    if (total > kMaxOutputBytes) return { BuildError::OutputTooLarge };
    static std::atomic<unsigned> zipping{ 0 };
    const unsigned zips = ++zipping;
    struct Leave {
        ~Leave() { zipping--; }
    } leave;
    std::unique_ptr<PackJob> job;
    if (const unsigned helpers = PackHelpers(order.size(), packBytes - largest, largest, zips)) {
        std::stable_sort(order.begin(), order.end(),
            [&](size_t a, size_t b) { return entries[a].data.size() > entries[b].data.size(); });
        job.reset(new PackJob(entries, std::move(order), cancel));
        RequestHelpers(*job, helpers);
        job->Work();
        LeaveHelpers(*job);
    }
    epubBytes.reserve(room);
    ZipWriter zip(epubBytes);
    const auto stopped = [&]() {
        if (!CancelSet(cancel)) return false;
        epubBytes.clear();
        return true;
    };
    for (size_t index = 0; index < entries.size(); index++) {
        if (stopped()) return { BuildError::Cancelled };
        EpubEntry& entry = entries[index];
        const ZipPacked* packed = job ? job->Packed(index) : nullptr;
        const bool added = packed         ? zip.AddPacked(entry.name, *packed)
                           : entry.shared  ? AddShared(zip, entry)
                           : entry.deflate ? zip.AddDeflated(entry.name, entry.data)
                                           : zip.AddStored(entry.name, entry.data);
        if (!added) {
            epubBytes.clear();
            return { BuildError::OutputTooLarge };
        }
        if (packed) job->Release(index);
        std::string().swap(entry.data);
    }
    if (stopped()) return { BuildError::Cancelled };   // the last entry, often the chapter, may run long
    zip.Finish();
    if (epubBytes.size() > kMaxOutputBytes) {
        epubBytes.clear();
        return { BuildError::OutputTooLarge };
    }
    return result;
}

} // namespace

} // namespace TinyPdf::Internal

namespace TinyPdf {

BuildResult BuildEpub(const std::string& markdown, const PdfOptions& options, std::string& epubBytes) {
    std::vector<Internal::EpubEntry> entries;
    if (&markdown == &epubBytes) {
        const std::string source = markdown;
        return Internal::Zip(Internal::BuildEpubEntries(source, options, entries), entries, epubBytes, options.cancel);
    }
    return Internal::Zip(Internal::BuildEpubEntries(markdown, options, entries), entries, epubBytes, options.cancel);
}

BuildResult BuildBookEpub(const Book& book, const PdfOptions& options, std::string& epubBytes) {
    std::vector<Internal::EpubEntry> entries;
    return Internal::Zip(Internal::BuildBookEpubEntries(book, options, entries), entries, epubBytes, options.cancel);
}

} // namespace TinyPdf
