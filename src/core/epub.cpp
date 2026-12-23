// SPDX-License-Identifier: Apache-2.0

#include "epub.h"
#include "epub_xhtml.h"

#include <algorithm>

// An EPUB's build: the parse, the chapters, style sheet and fonts (epub_xhtml.cpp), the package
// documents, navigation and the ZIP. Contract: docs/development/native_epub.md.

namespace TinyPdf::Internal {

using namespace Epub;

namespace {

// ---- metadata -----------------------------------------------------------------------------------
struct Package {
    std::string identifier;   // urn:uuid:...
    std::string title;
    std::string language;
    std::string modified;     // YYYY-MM-DDThh:mm:ssZ
    const DocumentMetadata& front;
    const std::vector<ContentsEntry>& nav;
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
    Lit(out, "</title><link rel=\"stylesheet\" type=\"text/css\" href=\"style.css\"/></head>\n<body dir=\"auto\">\n");   // from the right in Arabic and Hebrew
}

constexpr char kXhtmlEnd[] = "</body>\n</html>\n";

// A theme's cover: its logo, the title, the subject, the author and the date.
std::string CoverBody(const PdfOptions& options, const Package& package, Builder& builder) {
    std::string body = "<section class=\"cover\" epub:type=\"cover\">\n";
    AppendCover(body, options.theme.logoPath, package.title, package.front, builder);
    Lit(body, "</section>\n");
    return body;
}

std::string NavDocument(const Package& package, const Builder& builder) {
    std::string nav;
    AppendXhtmlStart(nav, package);
    Lit(nav, "<nav epub:type=\"toc\" id=\"toc\" role=\"doc-toc\"><h1>Contents</h1>\n");
    const size_t list = nav.size();
    if (builder.AppendContentsList(nav, package.nav, true) == 0) {
        nav.resize(list);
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

std::string PackageDocument(const Package& package, const Builder& builder, bool cover, bool titlePage, bool contentsPage) {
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
    if (contentsPage) Lit(opf, "<item id=\"contents\" href=\"contents.xhtml\" media-type=\"application/xhtml+xml\"/>\n");
    std::string chapter;
    for (size_t index = 0; index < builder.chapters.size(); index++) {
        chapter.clear();
        AppendChapterName(chapter, index);
        Lit(opf, "<item id=\"");
        opf.append(chapter, 0, chapter.size() - 6);   // "c0001", the name without ".xhtml"
        Lit(opf, "\" href=\"");
        opf += chapter;
        Lit(opf, "\" media-type=\"application/xhtml+xml\"");
        if (index < builder.svgChapters.size() && builder.svgChapters[index] != 0) Lit(opf, " properties=\"svg\"");
        Lit(opf, "/>\n");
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
    if (contentsPage) Lit(opf, "<itemref idref=\"contents\"/>\n");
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
BuildResult Assemble(const ExportParse& parse, const Colors& colors, const Package& package, Builder& builder,
    std::vector<PackageEntry>& entries) {
    const PdfOptions& options = parse.Options();
    if (builder.cancelled || CancelSet(options.cancel)) return { BuildError::Cancelled };
    if (builder.tooLarge) return { BuildError::OutputTooLarge };
    const bool cover = options.theme.cover;
    std::string coverBody;
    if (cover) coverBody = CoverBody(options, package, builder);
    const bool titlePage = !cover && parse.book != nullptr && !parse.book->title.empty();
    std::string style = "@charset \"UTF-8\";\n";
    AppendStyleSheet(style, colors, EmbedFonts(options, builder), true);
    // On a night theme's black: a diagram's lines are dark.
    Lit(style, "svg.mi { max-width: 100%; } figure.diagram img { background: #fff; }\n");
    entries.clear();
    entries.reserve(8 + builder.chapters.size() + builder.media.size());
    entries.push_back({ "mimetype", "application/epub+zip", false });
    entries.push_back({ "META-INF/container.xml",
                        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                        "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
                        "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>"
                        "</rootfiles>\n</container>\n", true, true });
    entries.push_back({ "OEBPS/content.opf", PackageDocument(package, builder, cover, titlePage, parse.contentsPage), true });
    entries.push_back({ "OEBPS/nav.xhtml", NavDocument(package, builder), true });
    entries.push_back({ "OEBPS/toc.ncx", NcxDocument(package, builder), true });
    entries.push_back({ "OEBPS/style.css", std::move(style), true, true });
    const auto page = [&](std::string name, std::string text) {
        text += builder.chapterEnd;
        entries.push_back({ std::move(name), std::move(text), true });
    };
    if (cover) page("OEBPS/cover.xhtml", builder.chapterStart + coverBody);
    if (titlePage) {
        std::string text = builder.chapterStart;
        Lit(text, "<h1 class=\"title\">");
        AppendXmlText(text, parse.book->title);
        Lit(text, "</h1>\n");
        page("OEBPS/title.xhtml", std::move(text));
    }
    if (parse.contentsPage) {
        // A book's --toc: its table of contents after the title page, as the PDF has it.
        std::string text = builder.chapterStart;
        Lit(text, "<section class=\"toc\" role=\"doc-toc\"><h2>Contents</h2>\n");
        builder.AppendContentsList(text, parse.contents, false);
        Lit(text, "</section>\n");
        page("OEBPS/contents.xhtml", std::move(text));
    }
#ifdef RAYOMD_VIEWER
    size_t placed = 0;   // source blocks
#endif
    const bool packed = builder.ahead != nullptr && builder.ahead->HasHelpers() && (builder.chapters.size() > 1 ||
        std::any_of(builder.media.begin(), builder.media.end(), [](const MediaFile& file) { return file.ahead != nullptr; }));
    for (size_t index = 0; index < builder.chapters.size(); index++) {
        std::string name = "OEBPS/";
        AppendChapterName(name, index);
#ifdef RAYOMD_VIEWER
        if (builder.sourceBlocks != nullptr) {
            placed = builder.PlaceSource(placed, index, builder.chapters[index], entries.size());
        }
#endif
        entries.push_back(builder.TakeChapter(index, std::move(name)));
        // The last chapter too where others went ahead: it is packed while a helper packs those. Alone it
        // is ZipPackage's, which wakes no helper for one entry.
        if (packed && entries.back().ahead == nullptr) builder.ahead->Take(entries.back());
    }
    for (MediaFile& file : builder.media) {
        entries.push_back({ "OEBPS/" + file.name, std::move(file.data), !file.stored });
        entries.back().ahead = file.ahead;
    }
    BuildResult result;
    result.pages = static_cast<uint32_t>(builder.chapters.size());
    result.failedImages = builder.failedImages;
    return result;
}

#ifdef RAYOMD_VIEWER
// Where the EPUB built on this thread notes its blocks; null for every other build.
thread_local std::vector<EpubBlock>* tEpubBlocks = nullptr;
#endif

// The EPUB of what `parse` read of a source that `identifier`, a ContentUuid, stands for.
BuildResult Write(const ExportParse& parse, const std::string& identifier, std::vector<PackageEntry>& entries, PackAhead* ahead) {
    const PdfOptions& options = parse.Options();
    Package package{ {}, {}, {}, {}, parse.front, parse.nav };
    package.identifier = "urn:uuid:" + identifier;
    package.language = parse.front.lang.empty() ? "und" : parse.front.lang;   // well-formed (IsLanguageTag)
    package.title = HasText(parse.title) ? parse.title : "Untitled";
    package.modified = PackageDate(parse.front);
    Colors colors = MakeColors(options);
    // A blue that reads on white and on a night theme's black (4.6 to 1), where the PDF's has 2.7 on the latter.
    if (options.theme.linkColor < 0 && !options.blackText) colors.link = 0x2376D1;
    Builder builder(options, parse);
    builder.ahead = ahead;
    AppendXhtmlStart(builder.chapterStart, package);
    builder.chapterEnd = kXhtmlEnd;
#ifdef RAYOMD_VIEWER
    builder.sourceBlocks = tEpubBlocks;
#endif
    for (size_t index = 0; index < builder.files.size() && !builder.cancelled && !builder.tooLarge; index++) builder.Write(index);
    // A book of parts alone: one chapter that says so.
    if (builder.files.empty()) builder.chapters.push_back(builder.chapterStart + std::string(kEmptyDocument));
    return Assemble(parse, colors, package, builder, entries);
}

} // namespace

BuildResult BuildEpubEntries(const std::string& markdown, const PdfOptions& options, std::vector<PackageEntry>& entries,
    PackAhead* ahead) {
    entries.clear();
    ExportParse parse(options, true);
    const BuildError error = parse.Read(markdown);
    return error == BuildError::None ? Write(parse, ContentUuid(markdown), entries, ahead) : BuildResult{ error };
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

BuildResult BuildBookEpubEntries(const Book& book, const PdfOptions& options, std::vector<PackageEntry>& entries,
    PackAhead* ahead) {
    entries.clear();
    ExportParse parse(options, true);
    const BuildError error = parse.Read(book);
    if (error != BuildError::None) return { error };
    std::string identifiers;   // its files', in order
    for (const BookChapter& chapter : book.chapters) identifiers += ContentUuid(chapter.markdown);
    return Write(parse, ContentUuid(identifiers), entries, ahead);
}

} // namespace TinyPdf::Internal

namespace TinyPdf {

BuildResult BuildEpub(const std::string& markdown, const PdfOptions& options, std::string& epubBytes) {
    if (&markdown == &epubBytes) {
        const std::string source = markdown;
        return BuildEpub(source, options, epubBytes);
    }
    std::vector<Internal::PackageEntry> entries;
    Internal::PackAhead ahead(options.cancel);
    return Internal::ZipPackage(Internal::BuildEpubEntries(markdown, options, entries, &ahead), entries, epubBytes, options.cancel, &ahead);
}

BuildResult BuildBookEpub(const Book& book, const PdfOptions& options, std::string& epubBytes) {
    std::vector<Internal::PackageEntry> entries;
    Internal::PackAhead ahead(options.cancel);
    return Internal::ZipPackage(Internal::BuildBookEpubEntries(book, options, entries, &ahead), entries, epubBytes, options.cancel, &ahead);
}

} // namespace TinyPdf
