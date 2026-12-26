// SPDX-License-Identifier: Apache-2.0

#include "html_export.h"
#include "epub_xhtml.h"
#include "export_pieces.h"

#include "../common/base64.h"
#include "../common/path.h"
#include "../common/string_growth.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

#ifndef RAYOMD_VERSION
#define RAYOMD_VERSION "0.0.0"
#endif

// HTML builds: the documents around the text (epub_xhtml.cpp writes it), the tokens in it replaced
// in one pass, and a site's pages and their names. Contract: docs/development/native_html.md.

namespace TinyPdf::Internal {

using namespace Epub;

namespace {

// What a page has beside the EPUB's style sheet: a column of text at most 42 em wide, code, tables and
// formulas that scroll on their own instead of the page, wide tables and diagrams that use the window, and for
// print pages that break and fit.
constexpr char kPageRules[] =
    "html { background: #fff; color-scheme: light; -webkit-text-size-adjust: 100%; text-size-adjust: 100%; }\n"
    "body { max-width: 42em; margin: 0 auto; padding: 2em 1.25em 4em; line-height: 1.5; "
    "-webkit-print-color-adjust: exact; print-color-adjust: exact; }\n"
    "main > :first-child, main > section.file:first-child > :first-child { margin-top: 0; }\n"
    "a:hover, nav a:hover, section.toc a:hover { text-decoration: underline; text-decoration-thickness: 0.12em; }\n"
    "pre.code, pre.math-source { white-space: pre; overflow-wrap: normal; overflow-x: auto; }\n"
    "pre > code { display: inline-block; min-width: 100%; }\n"
    "table { display: block; width: max-content; max-width: 100%; overflow-x: auto; } .p { min-width: 10em; }\n"
    "img:not([style]) { max-height: 80vh; }\n"
    "p.math, span.md { overflow-x: auto; overflow-y: hidden; } p.math svg.mi, span.md svg.mi { max-width: none; }\n"
    "figure.diagram { overflow-x: auto; } figure.diagram svg { max-width: 100%; height: auto; }\n"
    "main > .wide, section.file > .wide, main > figure:has(> .wide), section.file > figure:has(> .wide) { "
    "margin-inline: min(0px, 50% - min(50vw - 2em, 36em)); } .wide > table { margin-inline: auto; }\n"
    "sup a { padding: 0.4em 0.3em; margin: -0.4em -0.3em; } aside:target { background: #fff8c5; --tile: #fff8c5; }\n"
    "header.cover { margin: 18vh 0; } header.cover img { max-height: 10em; }\n"
    "h1.title { margin-bottom: 1.5em; }\n"
    "nav.toc { margin: 1em 0 2em; } nav.toc li, section.toc li { margin: 0.2em 0; }\n"
    "nav.pages { display: flex; justify-content: space-between; gap: 1em; margin: 0 0 2em; font-size: 0.9em; }\n"
    "main + nav.pages { margin: 3em 0 0; } nav.pages span { flex: 1; min-width: 0; overflow-wrap: anywhere; } "
    "nav.pages span + span { text-align: center; }\n"
    "nav.pages span + span + span { text-align: end; }\n"
    "section.file + section.file { margin-top: 4em; }\n";

constexpr char kPrintRules[] =
    "@page { margin: 19mm; }\n"
    "@media print {\n"
    "body { max-width: none; padding: 0; } nav.pages { display: none; }\n"
    ".page-break, section.file { page-break-before: always; break-before: page; }\n"
    "section.file + section.file { margin-top: 0; } section.file:first-child { page-break-before: auto; break-before: auto; }\n"
    "nav.toc + main > section.file:first-child, header.cover + main { page-break-before: always; break-before: page; }\n"
    "header.cover + nav.toc { page-break-before: always; break-before: page; }\n"
    "pre.code, pre.math-source { white-space: pre-wrap; overflow-wrap: anywhere; overflow: visible; } pre > code { display: inline; }\n"
    "pre.code, pre.math-source, table, p.math, span.md, figure.diagram { background-image: none; }\n"
    "p.math svg.mi, span.md svg.mi, svg.mi.w { max-width: 100%; }\n"
    "main > .wide, section.file > .wide, main > figure:has(> .wide), section.file > figure:has(> .wide) { margin-inline: 0; }\n"
    "tr, img, figure, p.math, blockquote, .alert { page-break-inside: avoid; break-inside: avoid; }\n"
    "img:not([style]), figure.diagram svg { max-height: 95vh; } figure.diagram svg { min-width: 0 !important; }\n"
    // A table that is wider than the paper would have the browser shrink the whole document. 40 rem are the least of
    // A4 and Letter between these margins.
    "table { display: table; width: auto; } .wide { --page: 40rem; }\n";

// Where code, a table or a formula goes on past the edge, a shadow says so: it stays, and what covers it scrolls away.
constexpr char kShadows[] =
    " { background: linear-gradient(to right, var(--tile) 40%, transparent) 0 0 / 2em 100% local, "
    "linear-gradient(to left, var(--tile) 40%, transparent) 100% 0 / 2em 100% local, "
    "radial-gradient(farthest-side at 0 50%, #0004, transparent) 0 0 / 1em 100%, "
    "radial-gradient(farthest-side at 100% 50%, #0004, transparent) 100% 0 / 1em 100%, "
    "var(--tile); background-repeat: no-repeat; }\n";

constexpr char kDocumentEnd[] = "</body>\n</html>\n";

// A page's text with its tokens found and the hrefs they stand for made: its size once they are in
// place, then its bytes. Those of an image that is read when the page is written (MediaFile::file) become a piece
// of the output.
class PageText {
public:
    // `text` (which must outlive this) on page `page` of a site (Builder::AppendPageHref).
    PageText(const Builder& builder, std::string_view text, uint32_t page = kNone)
        : builder_(builder), text_(text), size_(text.size()), own_(text.size()) {
        size_t target = text.find(kTargetToken), media = text.find(kMediaToken);
        for (;;) {
            const size_t at = std::min(target, media);
            behind_ = std::max(behind_, static_cast<int64_t>(text.size()) - static_cast<int64_t>(own_));
            if (at == std::string_view::npos || at + kTokenBytes > text.size() || size_ > kMaxOutputBytes) return;
            Token token{ at, kNone, 0 };
            if (at == target) {
                builder.AppendPageHref(hrefs_, TokenIndex(text, at), page);
            } else {
                token.media = TokenIndex(text, at);
            }
            token.hrefEnd = hrefs_.size();
            tokens_.push_back(token);
            const size_t size = TokenSize(tokens_.size() - 1);
            own_ += size - kTokenBytes;
            size_ += size - kTokenBytes;
            if (token.media < builder.media.size() && builder.media[token.media].file) {
                size_ += RayoMd::Base64Size(builder.media[token.media].Size());
            }
            // The index of either token may hold the other's first byte.
            const size_t next = at + kTokenBytes;
            if (target < next) target = text.find(kTargetToken, next);
            if (media < next) media = text.find(kMediaToken, next);
        }
    }

    uint64_t Size() const { return size_; }
    // Of which this in the output's own bytes.
    uint64_t OwnSize() const { return own_; }

    // Writes these to `to`, a place in the own bytes of `output`.
    char* Write(char* to, RayoMd::File::Pieces& output) const {
        size_t from = 0;
        for (size_t index = 0; index < tokens_.size(); index++) {
            to = Copy(to, text_.data() + from, tokens_[index].at - from);
            to = WriteToken(index, to, output);
            from = tokens_[index].at + kTokenBytes;
        }
        return Copy(to, text_.data() + from, text_.size() - from);
    }

    // Makes `text`, the string this was made from, `start`, itself with its tokens replaced, then `end`,
    // where it lies, and it the own bytes of `output`. False, with nothing changed, where it has no room for that or
    // a piece would land on text that has yet to move: from its end back, each may only move right.
    bool WriteInPlace(std::string& text, const PageText& start, std::string_view end, RayoMd::File::Pieces& output) const {
        const uint64_t total = start.own_ + own_ + end.size();
        if (total > text.capacity() || start.own_ < static_cast<uint64_t>(behind_)) return false;
        size_t from = text.size();   // the text before it has yet to move
        ResizeForOverwrite(text, static_cast<size_t>(total));
        output.bytes = std::move(text);
        char* const first = &output.bytes[0];
        char* to = first + total - end.size();
        Copy(to, end.data(), end.size());
        const auto move = [&](size_t begin) {
            to -= from - begin;
            std::memmove(to, first + begin, from - begin);
        };
        for (size_t index = tokens_.size(); index-- > 0;) {
            move(tokens_[index].at + kTokenBytes);
            to -= TokenSize(index);
            WriteToken(index, to, output);
            from = tokens_[index].at;
        }
        move(0);
        start.Write(first, output);
        std::reverse(output.pieces.begin(), output.pieces.end());   // from the end back; the start has none
        return true;
    }

private:
    struct Token {
        size_t at;
        uint32_t media;   // kNone: a link, its href in hrefs_ up to hrefEnd
        size_t hrefEnd;
    };

    // What stands for the token, its href or its image's data.
    size_t TokenSize(size_t index) const {
        const Token& token = tokens_[index];
        if (token.media == kNone) return token.hrefEnd - (index == 0 ? 0 : tokens_[index - 1].hrefEnd);
        if (token.media >= builder_.media.size()) return 0;
        const MediaFile& file = builder_.media[token.media];
        return 13 + std::strlen(file.type) + static_cast<size_t>(RayoMd::Base64Size(file.data.size()));   // "data:", ";base64,"
    }
    char* WriteToken(size_t index, char* to, RayoMd::File::Pieces& output) const {
        const Token& token = tokens_[index];
        if (token.media == kNone) {
            const size_t size = TokenSize(index);
            return Copy(to, hrefs_.data() + token.hrefEnd - size, size);
        }
        if (token.media >= builder_.media.size()) return to;
        const MediaFile& file = builder_.media[token.media];
        to = Copy(to, "data:", 5);
        to = Copy(to, file.type, std::strlen(file.type));
        to = Copy(to, ";base64,", 8);
        if (file.file) {
            RayoMd::File::Pieces::Piece piece;
            piece.at = static_cast<size_t>(to - output.bytes.data());
            piece.file = file.file;
            piece.encode = RayoMd::EncodeBase64;
            output.Add(std::move(piece));
            return to;
        }
        return RayoMd::EncodeBase64(reinterpret_cast<const uint8_t*>(file.data.data()), file.data.size(), to);
    }

    static char* Copy(char* to, const char* bytes, size_t size) {
        std::memcpy(to, bytes, size);
        return to + size;
    }

    const Builder& builder_;
    std::string_view text_;
    uint64_t size_;   // with its tokens replaced
    uint64_t own_;    // the same but for images that become pieces of the output
    int64_t behind_ = 0;   // the most a piece of the text comes to lie before where it was
    std::vector<Token> tokens_;
    std::string hrefs_;
};

// `pieces` one after the other as `out`, whose room is taken once. False, with nothing taken, when
// they and the `written` bytes of the output's other files pass kMaxOutputBytes.
bool Join(const PageText* pieces, size_t count, uint64_t& written, RayoMd::File::Pieces& out) {
    uint64_t size = 0, own = 0;
    for (size_t index = 0; index < count; index++) {
        size += pieces[index].Size();
        own += pieces[index].OwnSize();
        if (written + size > kMaxOutputBytes) return false;
    }
    written += size;
    ResizeForOverwrite(out.bytes, static_cast<size_t>(own));
    char* to = &out.bytes[0];
    for (size_t index = 0; index < count; index++) to = pieces[index].Write(to, out);
    return true;
}

// Up to "<body>": `style` the page's own style sheet, or the site's style.css when empty.
void AppendDocumentStart(std::string& out, const ExportParse& parse, std::string_view title, std::string_view style) {
    Lit(out, "<!DOCTYPE html>\n<html");
    if (parse.fromRight) Lit(out, " dir=\"rtl\"");
    if (!parse.front.lang.empty()) {
        Lit(out, " lang=\"");
        AppendXmlText(out, parse.front.lang, true);
        out += '"';
    }
    Lit(out, ">\n<head>\n<meta charset=\"utf-8\"/>\n"
             "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\"/>\n<title>");
    AppendXmlText(out, title);
    Lit(out, "</title>\n");
    const auto meta = [&out](const char* name, const std::string& content) {
        if (!HasText(content)) return;
        Lit(out, "<meta name=\"");
        out += name;
        Lit(out, "\" content=\"");
        AppendXmlText(out, content, true);
        Lit(out, "\"/>\n");
    };
    meta("author", parse.front.author);
    meta("description", parse.front.subject);
    Lit(out, "<meta name=\"generator\" content=\"RayoMD " RAYOMD_VERSION "\"/>\n");
    if (style.empty()) {
        Lit(out, "<link rel=\"stylesheet\" href=\"style.css\"/>\n");
    } else {
        Lit(out, "<style>\n");
        out += style;
        Lit(out, "</style>\n");
    }
    Lit(out, "</head>\n<body>\n");
}

// The outlines the formulas of a page take their glyphs from; none without a formula.
void AppendGlyphs(std::string& out, const MathGlyphUse& use) {
    std::string paths;
    AppendMathGlyphDefs(paths, use);
    if (paths.empty()) return;
    Lit(out, "<svg width=\"0\" height=\"0\" style=\"position:absolute\" aria-hidden=\"true\"><defs>");
    out += paths;
    Lit(out, "</defs></svg>\n");
}

// The table of contents of a book: every page of a site needs one entry to be found by.
void AppendContents(std::string& out, const Builder& builder, const std::vector<ContentsEntry>& entries) {
    std::string list;
    if (builder.AppendContentsList(list, entries, true) == 0) return;
    Lit(out, "<nav class=\"toc\" role=\"doc-toc\">\n<h2>Contents</h2>\n");
    out += list;
    Lit(out, "</nav>\n");
}

// A theme's cover, or where the page is `titled` its title.
void AppendCoverOrTitle(std::string& out, const ExportParse& parse, const std::string& title, bool titled, Builder& builder) {
    if (parse.Options().theme.cover) {
        Lit(out, "<header class=\"cover\">\n");
        AppendCover(out, parse.Options().theme.logoPath, title, parse.front, builder);
        Lit(out, "</header>\n");
    } else if (titled) {
        Lit(out, "<h1 class=\"title\">");
        AppendXmlText(out, title);
        Lit(out, "</h1>\n");
    }
}

std::string PageStyle(const ExportParse& parse, const Colors& colors, Builder& builder) {
    std::string style;
    AppendStyleSheet(style, colors, EmbedFonts(parse.Options(), builder), false, builder.turned);
    style += kPageRules;
    Lit(style, "pre.code, pre.math-source, table, p.math, span.md, figure.diagram");
    style += kShadows;
    if (builder.wideFormula) {
        Lit(style, ":has(> svg.w), p:has(> .k > svg.w)");
        style += kShadows;
        Lit(style, ":has(> svg.w), p:has(> .k > svg.w) { overflow-x: auto; overflow-y: hidden; } svg.mi.w { max-width: none; }\n");
    }
    Lit(style, "body { --tile: #fff; } pre.code { --tile: ");
    AppendColor(style, colors.codeTile);
    Lit(style, "; } pre.math-source { --tile: ");
    AppendColor(style, colors.mathTile);
    Lit(style, "; } blockquote, .alert { --tile: ");
    AppendColor(style, colors.quoteFill);
    Lit(style, "; }\n");
    style += kPrintRules;
    AppendWideTables(style);
    Lit(style, "}\n");
    return style;
}

BuildError WriteText(const ExportParse& parse, Builder& builder) {
    for (size_t index = 0; index < builder.files.size() && !builder.cancelled && !builder.tooLarge; index++) builder.Write(index);
    if (builder.cancelled || CancelSet(parse.Options().cancel)) return BuildError::Cancelled;
    return builder.tooLarge ? BuildError::OutputTooLarge : BuildError::None;
}

BuildResult Made(const Builder& builder, size_t pages) {
    BuildResult result;
    result.pages = static_cast<uint32_t>(pages);
    result.failedImages = builder.failures.Count();
    result.photosLeft = builder.photosLeft;
    return result;
}

// One page of all that `parse` read.
BuildResult WritePage(const ExportParse& parse, RayoMd::File::Pieces& output) {
    const Colors colors = MakeColors(parse.Options());
    Builder builder(parse.Options(), parse, Flavour::Html);
    builder.keepFiles = output.files;
    const BuildError error = WriteText(parse, builder);
    if (error != BuildError::None) return { error };
    const std::string title = HasText(parse.title) ? parse.title : "Untitled";
    const size_t count = builder.chapters.size();
    MathGlyphUse glyphs;
    for (const MathGlyphUse& use : builder.glyphs) {
        for (int face = 0; face < kMathFontCount; face++) {
            for (int word = 0; word < 4; word++) glyphs.bits[face][word] |= use.bits[face][word];
        }
    }
    std::string start;
    AppendDocumentStart(start, parse, title, PageStyle(parse, colors, builder));
    AppendGlyphs(start, glyphs);
    AppendCoverOrTitle(start, parse, title, parse.book != nullptr && HasText(parse.book->title), builder);
    if (parse.book != nullptr) AppendContents(start, builder, parse.nav);
    Lit(start, "<main>\n");
    if (count == 0) start += kEmptyDocument;   // a book of parts alone
    const std::string end = std::string("</main>\n") + kDocumentEnd;
    if (parse.book == nullptr && count == 1) {
        std::string& body = builder.chapters[0];
        const PageText head(builder, start), text(builder, body);
        if (head.Size() + text.Size() <= kMaxOutputBytes && text.WriteInPlace(body, head, end, output)) {
            return Made(builder, 1);
        }
    }
    std::vector<std::string> sections;   // the tag before each file of a book
    if (parse.book != nullptr) {
        sections.reserve(count);
        for (size_t index = 0; index < count; index++) {
            sections.push_back("<section class=\"file\" id=\"file." + std::to_string(index + 1) + "\">\n");
        }
    }
    std::vector<PageText> pieces;
    pieces.reserve(3 * count + 2);
    pieces.emplace_back(builder, start);
    for (size_t index = 0; index < count; index++) {
        if (CancelSet(parse.Options().cancel)) return { BuildError::Cancelled };
        if (!sections.empty()) pieces.emplace_back(builder, sections[index]);
        pieces.emplace_back(builder, builder.chapters[index]);
        if (!sections.empty()) pieces.emplace_back(builder, "</section>\n");
    }
    pieces.emplace_back(builder, end);
    uint64_t written = 0;
    if (!Join(pieces.data(), pieces.size(), written, output)) return { BuildError::OutputTooLarge };
    return Made(builder, 1);
}

// ---- a site ---------------------------------------------------------------------------------------
// A file's title: the book's for it, else its first heading, else its name.
std::string FileTitle(const ExportParse& parse, const ParsedFile& file) {
    const BookChapter& chapter = parse.book->chapters[file.bookIndex];
    if (HasText(chapter.title)) return chapter.title;
    std::string title;
    if (FirstHeading(*file.blocks, title)) return title;
    return std::string(RayoMd::File::StemOf(std::string_view(file.path)));
}

// The entries of the site's index: those of the book's table of contents, and where a file has none
// (no heading, or none the table's depth reaches) its title, so that every page is listed.
std::vector<ContentsEntry> IndexEntries(const ExportParse& parse, const Builder& builder, const std::vector<std::string>& titles) {
    const std::vector<BookChapter>& chapters = parse.book->chapters;
    std::unordered_map<const char*, size_t> fileOf;   // by heading
    for (size_t index = 0; index < parse.files.size(); index++) {
        for (const Block& block : *parse.files[index].blocks) {
            if (block.type == BlockType::Heading) fileOf.emplace(block.text.data(), index);
        }
    }
    std::vector<ContentsEntry> entries;
    std::vector<bool> listed(parse.files.size(), false);
    size_t next = 0;   // the files before it are listed
    const auto listBefore = [&](size_t bookIndex) {
        for (; next < parse.files.size() && parse.files[next].bookIndex < bookIndex; next++) {
            if (listed[next]) continue;
            const int level = std::max(0, chapters[parse.files[next].bookIndex].depth) + 1;
            entries.push_back({ level, titles[next], PageKey(builder.files[next]) });
        }
    };
    size_t part = 0;   // an entry of no heading is the next part with a title
    for (const ContentsEntry& entry : parse.nav) {
        const auto file = fileOf.find(entry.heading);
        if (file != fileOf.end()) {
            listBefore(parse.files[file->second].bookIndex);
            listed[file->second] = true;
            entries.push_back(entry);
            continue;
        }
        while (part < chapters.size() && !(chapters[part].part && !chapters[part].title.empty())) part++;
        listBefore(part);
        part++;
        entries.push_back({ entry.level, entry.text, nullptr });
    }
    listBefore(chapters.size());
    return entries;
}

// The title of a site: the book's, else its folder's name, as what its first file has for one is that page's; but a
// folder's README tells of the whole.
std::string SiteTitle(const ExportParse& parse) {
    const std::string own = HasText(parse.title) ? parse.title : "Untitled";
    if (HasText(parse.book->title) || parse.files.empty()) return own;
    std::string stem(RayoMd::File::StemOf(std::string_view(parse.files[0].path)));
    for (char& c : stem) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    const std::string& directory = parse.book->directory;
    RayoMd::File::Path folder;
    if (stem == "readme" || stem == "index" ||
        !RayoMd::File::Absolute(RayoMd::File::PathFromUtf8(directory.empty() ? std::string(".") : directory), folder)) {
        return own;
    }
    std::string path = RayoMd::File::PathToUtf8(folder);
    RayoMd::File::Normalize(path);
    const std::string name(RayoMd::File::FileNameOf(std::string_view(path)));
    return HasText(name) ? name : own;
}

// The links to the page before `index`, the site's index and the page after.
std::string PageLinks(const ExportParse& parse, const Builder& builder, const std::vector<std::string>& titles, size_t index) {
    std::string links = "<nav class=\"pages\" aria-label=\"Pages\"><span>";
    const auto link = [&](size_t page, const char* relation, const char* before, const char* after) {
        Lit(links, "<a rel=\"");
        links += relation;
        Lit(links, "\" href=\"");
        builder.AppendTarget(links, builder.files[page].top);
        Lit(links, "\">");
        links += before;
        const size_t mark = links.size();
        AppendXmlText(links, titles[page]);
        if (links.size() == mark) Lit(links, "Untitled");
        links += after;
        Lit(links, "</a>");
    };
    // The arrow stays with the word next to it: U+00A0.
    const bool right = parse.fromRight;
    if (index > 0) link(index - 1, "prev", right ? "\xE2\x86\x92\xC2\xA0" : "\xE2\x86\x90\xC2\xA0", "");
    Lit(links, "</span><span><a href=\"index.html\">Index</a></span><span>");
    if (index + 1 < builder.files.size()) link(index + 1, "next", "", right ? "\xC2\xA0\xE2\x86\x90" : "\xC2\xA0\xE2\x86\x92");
    Lit(links, "</span></nav>\n");
    return links;
}

BuildResult WriteSite(const ExportParse& parse, std::vector<SiteFile>& files, bool keepFiles) {
    const Colors colors = MakeColors(parse.Options());
    Builder builder(parse.Options(), parse, Flavour::Site);
    builder.keepFiles = keepFiles;
    builder.pageNames = SitePageNames(parse.files, parse.bookPaths, parse.book->directory);
    const BuildError error = WriteText(parse, builder);
    if (error != BuildError::None) return { error };
    const std::string title = SiteTitle(parse);
    std::vector<std::string> titles;
    titles.reserve(parse.files.size());
    for (const ParsedFile& file : parse.files) titles.push_back(FileTitle(parse, file));

    std::string style = "@charset \"UTF-8\";\n" + PageStyle(parse, colors, builder);
    std::string start;
    AppendDocumentStart(start, parse, title, {});
    AppendCoverOrTitle(start, parse, title, true, builder);
    const size_t before = start.size();
    AppendContents(start, builder, IndexEntries(parse, builder, titles));
    if (start.size() == before) start += kEmptyDocument;   // a book of parts alone
    start += kDocumentEnd;

    uint64_t written = style.size();
    for (const MediaFile& file : builder.media) written += file.Size();
    files.reserve(2 + builder.chapters.size() + builder.media.size());
    const auto addPage = [&files, &written](const std::string& name, const PageText* pieces, size_t count) {
        files.push_back({ { name, {} }, nullptr });
        RayoMd::File::Pieces whole(files.back().bytes);
        return Join(pieces, count, written, whole);
    };
    const PageText index(builder, start);
    bool fits = addPage("index.html", &index, 1);
    for (size_t at = 0; at < builder.chapters.size() && fits; at++) {
        if (CancelSet(parse.Options().cancel)) return { BuildError::Cancelled };
        const uint32_t page = static_cast<uint32_t>(at);
        const std::string links = PageLinks(parse, builder, titles, at);
        start.clear();
        const std::string whole = HasText(parse.book->title) && titles[at] != title ? titles[at] + " - " + title : titles[at];
        AppendDocumentStart(start, parse, HasText(whole) ? whole : title, {});
        AppendGlyphs(start, builder.glyphs[at]);
        start += links;
        Lit(start, "<main>\n");
        const std::string end = "</main>\n" + links + kDocumentEnd;
        const PageText pieces[] = { PageText(builder, start, page), PageText(builder, builder.chapters[at], page), PageText(builder, end, page) };
        fits = addPage(builder.pageNames[at], pieces, 3);
        std::string().swap(builder.chapters[at]);
    }
    if (!fits) return { BuildError::OutputTooLarge };
    files.push_back({ { "style.css", std::move(style) }, nullptr });
    for (MediaFile& file : builder.media) files.push_back({ { std::move(file.name), std::move(file.data) }, std::move(file.file) });
    return Made(builder, 1 + builder.chapters.size());
}

} // namespace

std::vector<std::string> SitePageNames(const std::vector<ParsedFile>& files, const std::vector<std::string>& paths,
    const std::string& directory) {
    constexpr size_t kMaxNameBytes = 200;   // with a number and ".html" within the 255 file systems take
    std::unordered_set<std::string> taken{ "index" };
    std::unordered_map<std::string, uint32_t> repeats;
    std::vector<std::string> names;
    names.reserve(files.size());
    for (const ParsedFile& file : files) {
        const std::string& path = paths[file.bookIndex];
        std::string name = PathInBook(path, directory);
        if (name.empty() || name[0] == '.' ) name = std::string(RayoMd::File::FileNameOf(std::string_view(path)));
        RayoMd::File::ReplaceExtension(name, std::string_view());
        for (char& c : name) {
            const bool refused = static_cast<unsigned char>(c) < 0x20 || c == 0x7F || std::strchr("/\\<>:\"|?*", c) != nullptr;
            if (refused) c = '-';
        }
        if (name.size() > kMaxNameBytes) {
            size_t cut = kMaxNameBytes;
            while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80) cut--;
            name.resize(cut);
        }
        if (name.empty()) name = "page";
        const std::string key = LowerCase(name);
        if (!taken.insert(key).second) {
            uint32_t& repeat = repeats[key];
            std::string number;
            do {
                number = '-' + std::to_string(++repeat);
            } while (!taken.insert(key + number).second);
            name += number;
        }
        names.push_back(name + ".html");
    }
    return names;
}

} // namespace TinyPdf::Internal

namespace TinyPdf {

BuildResult BuildHtml(const std::string& markdown, const PdfOptions& options, RayoMd::File::Pieces& output) {
    Internal::ExportParse parse(options, false, true);
    const BuildError error = parse.Read(markdown);
    return error == BuildError::None ? Internal::WritePage(parse, output) : BuildResult{ error };
}

BuildResult BuildHtml(const std::string& markdown, const PdfOptions& options, std::string& htmlBytes) {
    if (&markdown == &htmlBytes) {
        const std::string source = markdown;
        return BuildHtml(source, options, htmlBytes);
    }
    RayoMd::File::Pieces whole(htmlBytes);
    return BuildHtml(markdown, options, whole);
}

BuildResult BuildBookHtml(const Book& book, const PdfOptions& options, RayoMd::File::Pieces& output) {
    Internal::ExportParse parse(options, true, true);
    const BuildError error = parse.Read(book);
    return error == BuildError::None ? Internal::WritePage(parse, output) : BuildResult{ error };
}

BuildResult BuildBookHtml(const Book& book, const PdfOptions& options, std::string& htmlBytes) {
    RayoMd::File::Pieces whole(htmlBytes);
    return BuildBookHtml(book, options, whole);
}

BuildResult BuildBookSite(const Book& book, const PdfOptions& options, std::vector<SiteFile>& files, bool keepFiles) {
    files.clear();
    Internal::ExportParse parse(options, true, true);
    const BuildError error = parse.Read(book);
    const BuildResult result = error == BuildError::None ? Internal::WriteSite(parse, files, keepFiles) : BuildResult{ error };
    if (!result) files.clear();
    return result;
}

BuildResult BuildBookSite(const Book& book, const PdfOptions& options, std::vector<OutputFile>& files) {
    std::vector<SiteFile> made;
    const BuildResult result = BuildBookSite(book, options, made, false);
    files.clear();
    files.reserve(made.size());
    for (SiteFile& file : made) files.push_back(std::move(file));
    return result;
}

} // namespace TinyPdf
