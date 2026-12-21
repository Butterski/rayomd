// SPDX-License-Identifier: Apache-2.0

#include "epub.h"
#include "epub_xhtml.h"

#include "access_policy.h"
#include "book.h"
#include "contents.h"
#include "dialect.h"
#include "embeds.h"
#include "front_matter.h"
#include "../common/file_io.h"
#include "../common/path.h"

#include <algorithm>
#include <atomic>
#include <cstring>

// An EPUB's build: the parse, the chapters (epub_xhtml.cpp), the package documents, navigation,
// style sheet and fonts, and the ZIP. Contract: docs/development/native_epub.md.

namespace TinyPdf::Internal {

using namespace Epub;

namespace {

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
    std::vector<PackageEntry>& entries) {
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
#ifdef RAYOMD_VIEWER
    size_t placed = 0;   // source blocks
#endif
    for (size_t index = 0; index < builder.chapters.size(); index++) {
        std::string name = "OEBPS/";
        AppendChapterName(name, index);
#ifdef RAYOMD_VIEWER
        if (builder.sourceBlocks != nullptr) {
            placed = builder.PlaceSource(placed, index, builder.chapters[index], start.size(), entries.size());
        }
#endif
        page(std::move(name), std::move(builder.chapters[index]));
    }
    for (MediaFile& file : builder.media) entries.push_back({ "OEBPS/" + file.name, std::move(file.data), !file.stored });
    BuildResult result;
    result.pages = static_cast<uint32_t>(builder.chapters.size());
    result.failedImages = builder.failedImages;
    return result;
}

// The language and title of a package, its identifier and date. A cancel set while the identifier's
// digest is made leaves it empty: Assemble returns first.
void Describe(Package& package, const std::string& identifierSource, const std::string& fallbackTitle,
    const std::atomic<bool>* cancel) {
    package.identifier = "urn:uuid:" + NameBasedUuid(identifierSource, cancel);
    package.language = package.front.lang.empty() ? "und" : package.front.lang;   // well-formed (IsLanguageTag)
    package.title = HasText(package.front.title) ? package.front.title
                  : HasText(fallbackTitle)       ? fallbackTitle
                                                 : "Untitled";
    package.modified = PackageDate(package.front);
}

#ifdef RAYOMD_VIEWER
// Where the EPUB built on this thread notes its blocks; null for every other build.
thread_local std::vector<EpubBlock>* tEpubBlocks = nullptr;
#endif

} // namespace

BuildResult BuildEpubEntries(const std::string& markdown, const PdfOptions& options, std::vector<PackageEntry>& entries) {
    entries.clear();
    if (markdown.size() > kMaxPackageSourceBytes) return { BuildError::SourceTooLarge };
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
#ifdef RAYOMD_VIEWER
    builder.sourceBlocks = tEpubBlocks;
#endif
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
    Describe(package, markdown, fallbackTitle, options.cancel);
    return Assemble(options, colors, package, builder, entries);
}

#ifdef RAYOMD_VIEWER
BuildResult BuildEpubEntriesWithSource(const std::string& markdown, const PdfOptions& options,
    std::vector<PackageEntry>& entries, std::vector<EpubBlock>& blocks) {
    blocks.clear();
    std::vector<EpubBlock>* const outer = tEpubBlocks;
    tEpubBlocks = &blocks;
    const BuildResult result = BuildEpubEntries(markdown, options, entries);
    tEpubBlocks = outer;
    return result;
}
#endif

BuildResult BuildBookEpubEntries(const Book& book, const PdfOptions& options, std::vector<PackageEntry>& entries) {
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
    Describe(package, identifierSource, fallbackTitle, options.cancel);
    return Assemble(bookOptions, colors, package, builder, entries);
}

} // namespace TinyPdf::Internal

namespace TinyPdf {

BuildResult BuildEpub(const std::string& markdown, const PdfOptions& options, std::string& epubBytes) {
    std::vector<Internal::PackageEntry> entries;
    if (&markdown == &epubBytes) {
        const std::string source = markdown;
        return Internal::ZipPackage(Internal::BuildEpubEntries(source, options, entries), entries, epubBytes, options.cancel);
    }
    return Internal::ZipPackage(Internal::BuildEpubEntries(markdown, options, entries), entries, epubBytes, options.cancel);
}

BuildResult BuildBookEpub(const Book& book, const PdfOptions& options, std::string& epubBytes) {
    std::vector<Internal::PackageEntry> entries;
    return Internal::ZipPackage(Internal::BuildBookEpubEntries(book, options, entries), entries, epubBytes, options.cancel);
}

} // namespace TinyPdf
