// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace TinyPdf {

enum class PdfStyle : uint8_t {
    Elegant,
    Modern,
    Tech,
};

enum class MarginPreset : uint8_t {
    Compact,
    Normal,
    Wide,
    Custom,
};

struct PdfMargin {
    MarginPreset preset = MarginPreset::Normal;
    double customPoints = 72.0;

    static PdfMargin Compact() { return { MarginPreset::Compact, 0.0 }; }
    static PdfMargin Normal() { return { MarginPreset::Normal, 0.0 }; }
    static PdfMargin Wide() { return { MarginPreset::Wide, 0.0 }; }
    static PdfMargin CustomPoints(double points) { return { MarginPreset::Custom, points }; }
};

// Page width and height in points (1/72 inch). Each side is kept between 144 and 14,400
// points, and a margin too wide for the page shrinks to leave 72 points of text.
struct PdfPageSize {
    double width = 595.0;
    double height = 842.0;
    // One long page for screens (`--page-size=210mmxauto`): pages 14,400 points high, each cut
    // just below what is drawn on it, so only explicit breaks and that height start a new one.
    // `height` is not read then: what is fitted to a page (images, diagrams, title pages, a
    // theme's cover) fits width * sqrt(2), which ParsePageSize puts there.
    bool autoHeight = false;

    static PdfPageSize A4() { return { 595.0, 842.0 }; }
    static PdfPageSize A3() { return { 842.0, 1191.0 }; }
    static PdfPageSize A5() { return { 420.0, 595.0 }; }
    static PdfPageSize Letter() { return { 612.0, 792.0 }; }
    static PdfPageSize Legal() { return { 612.0, 1008.0 }; }
};

// A company look over the style. Empty or unset fields leave the style as it is. Its font and logo
// paths are local files: on Windows a UNC (\\server\share), device (\\.\, \\?\) or mapped network
// drive path is never opened, so a theme cannot make a build connect to a share; such a font
// fails the build (ThemeFontUnavailable), such a logo is a failed image.
struct PdfTheme {
    static constexpr int32_t kStyleColor = -1;

    // A TrueType or OpenType font (.ttf, .otf, or .ttc for its first face) for all text, embedded
    // as a subset; the standard fonts are then not used.
    std::string fontPath;
    // Its bold, italic and bold italic faces, each optional: bold text, headings, table header
    // rows and alert titles in the bold face, emphasis in the italic one. Without one, that style
    // is drawn from `fontPath` (bold by a second copy, italic slanted); bold italic falls back to
    // the bold face slanted, else the italic face drawn bold. They need `fontPath`.
    std::string fontBoldPath;
    std::string fontItalicPath;
    std::string fontBoldItalicPath;
    // Colours as 0xRRGGBB, or kStyleColor.
    int32_t headingColor = kStyleColor;
    int32_t linkColor = kStyleColor;
    int32_t accentColor = kStyleColor;   // rules and the bar beside block quotes
    // The Rayo palette, the theme keys --rayo-fg ... --rayo-series-8 that other Rayo tools read
    // too, as 0xRRGGBB or kStyleColor for the style's and the diagram's own colour.
    struct Palette {
        int32_t fg = kStyleColor;           // body text, list bullets, table cells; diagram labels
        int32_t muted = kStyleColor;        // header, footer, cover subject and date; axis ticks
        int32_t line = kStyleColor;         // diagram edges, arrows, axes
        int32_t surface = kStyleColor;      // code blocks, inline code, table headers; diagram nodes
        int32_t surfaceAlt = kStyleColor;   // diagram subgraphs, edge label backgrounds
        int32_t border = kStyleColor;       // table borders; node and subgraph borders
        int32_t note = kStyleColor;         // diagram notes
        int32_t accent = kStyleColor;       // diagram highlights, derived series colours
        int32_t critical = kStyleColor;     // critical gantt tasks
        int32_t series[8] = { kStyleColor, kStyleColor, kStyleColor, kStyleColor,
                              kStyleColor, kStyleColor, kStyleColor, kStyleColor };   // charts and categories
    };
    Palette palette;
    // Text in the top and bottom margin of every page, at its left, centre and right, cut short
    // with an ellipsis when it does not fit. {title}, {author}, {subject}, {date}, {page} and
    // {pages} are replaced from the front matter and the page; a field that is just {logo}
    // shows the logo. With pageNumbers and no footerCenter, the footer centre is "{page}".
    std::string headerLeft;
    std::string headerCenter;
    std::string headerRight;
    std::string footerLeft;
    std::string footerCenter;
    std::string footerRight;
    // A PNG, JPEG or SVG image for {logo} and the cover. One that cannot be read counts as a
    // failed image.
    std::string logoPath;
    // A first page with the logo, the title, the subject, the author and the date of the front
    // matter; {page} and {pages} count the pages after it.
    bool cover = false;
};

enum class BuildError : uint8_t {
    None,
    // BuildPng, BuildBookPng: no TrueType font was found to draw text with, neither RAYOMD_FONT nor a
    // system font. A PDF needs none: its text then stands in the standard fonts, and
    // BuildResult::missingCharacters counts what they could not show.
    FontUnavailable = 1,
    SourceTooLarge = 4,
    InvalidSourceUtf8 = 5,
    ReversiblePdfTooLarge = 6,
    // PdfTheme::fontPath cannot be read or is no TrueType or OpenType font.
    ThemeFontUnavailable = 7,
    // PdfOptions::pdfa or pdfua, but no TrueType or OpenType font to embed: neither RAYOMD_FONT
    // nor a system font.
    PdfaFontUnavailable = 8,
    // PdfOptions::cancel was set (or PngPages::Page returned false): the build was abandoned, and
    // nothing made.
    Cancelled = 9,
    // The output would pass 1 GiB (EPUB, DOCX, PPTX, ODT, HTML), or a page's pixels cannot be
    // allocated (PNG).
    OutputTooLarge = 10,
};

struct BuildResult {
    BuildError error = BuildError::None;
    // Characters no available font could show, drawn as their base letter or as '?'.
    uint32_t missingCharacters = 0;
    // Pages in the PDF, slides of a PPTX, page images of a PNG, pages of a site.
    uint32_t pages = 0;
    // Standalone images that could not be loaded or decoded and show their fallback text.
    uint32_t failedImages = 0;
    // PDF, PNG with EmojiStyle::Color: the text has emoji, but the system no font that has them in colour.
    bool lacksEmojiFont = false;
    // Photos shown as their files are: on their side in a DOCX or an ODT that could not turn them, or whole although
    // PdfOptions::imageDpi asks for fewer pixels, as the build had decoded as many as it may.
    uint32_t photosLeft = 0;

    constexpr bool Ok() const { return error == BuildError::None; }
    constexpr explicit operator bool() const { return Ok(); }
};

// Where a top-level block of the Markdown is laid out (PdfOptions::sourceMap), for editors that
// keep a view of the Markdown and one of its PDF together. Lines are counted from 0 and end at
// '\n' (a "\r\n" is one line end, a lone '\r' none). Pages count from 0, a theme's cover page
// included. y is in points down from the page's top edge.
struct SourceBlock {
    uint32_t firstLine = 0;  // the block's first line
    uint32_t endLine = 0;    // the line after its last
    uint32_t page = 0;       // where its top is
    uint32_t endPage = 0;    // where its bottom is
    float top = 0;           // on `page`
    float bottom = 0;        // on `endPage`; the next block starts there
};

// The Markdown a document is written in: GitHub's (CommonMark and its extensions), or Obsidian's,
// which adds callouts with titles and their types, ==highlights==, %%comments%%, [[wiki links]] and
// ![[embedded images]].
enum class MarkdownDialect : uint8_t { GitHub, Obsidian };

// How emoji are shown on PDF and PNG pages: as the text font has them, mostly not at all, or in colour.
enum class EmojiStyle : uint8_t { Text, Color };

// Where footnotes are set: after the text, as GitHub shows them, or at the foot of the page of
// their first reference, as in a book.
enum class FootnotePlacement : uint8_t { End, Page };

// Whether a document is slides, for PDF, PPTX and PNG output (docs/development/native_slides.md): a
// page or slide each, written in Marp's or in Slidev's Markdown. A PPTX is always slides: Auto and
// Off count as On there.
enum class SlideSyntax : uint8_t {
    Auto,     // when its front matter has "marp: true"
    Off,      // never
    On,       // always, in the syntax its front matter and separators show, else Marp's
    Marp,
    Slidev,
};

// PdfOptions::referenceFaults: names, each once and at most 20 a list.
struct ReferenceFaults {
    std::vector<std::string> unknown;    // asked for and given to nothing: the reference stays as typed
    std::vector<std::string> repeated;   // given more than once: references go to the first
};

struct PdfOptions {
    PdfStyle style = PdfStyle::Elegant;
    PdfMargin margin = PdfMargin::Normal();
    PdfPageSize pageSize = PdfPageSize::A4();
    std::string sourcePath;
    bool enableUrlImages = false;
    bool allowUnsafeLocalImages = false;
    bool embedSource = false;
    // A directory (UTF-8) where re-encoded PNGs with transparency are kept between runs, each
    // named by the SHA-256 of the PNG: a later export of the same image, in any process, reads it
    // instead of decoding the PNG again. The PNGs of a DOCX's, PPTX's or ODT's diagrams and SVG images, and
    // photos turned or reduced (imageDpi), are kept there too, by the SHA-256 of what makes them. The bytes are the same either way. At most
    // about 256 MB, the least recently used images removed first. Empty, the default: nothing is
    // kept.
    std::string imageCacheDirectory;
    // The page number, "N", centred in the bottom margin of every page. "N / M" takes a theme whose
    // footerCenter is "{page} / {pages}".
    bool pageNumbers = false;
    // FlateDecode page content, font program and CMaps where that makes the file smaller:
    // text-heavy PDFs two to five times smaller, at the cost of compressing them.
    bool compress = false;
    // PNGs with transparency re-encoded faster (a 1024x1024 one 1 ms sooner), their image streams
    // a few percent larger; they decode to the same pixels.
    bool fastImages = false;
    // PDF/A-3b (ISO 19005-3): every font embedded, so all text takes a TrueType or OpenType font
    // (formulas their own embedded fonts); an sRGB output intent, XMP metadata and a file identifier.
    bool pdfa = false;
    // PDF/UA-1 (ISO 14289-1), a tagged PDF for assistive technology: a structure tree of the
    // headings, paragraphs, lists, tables, figures (their alt text), links and notes in reading
    // order, decoration marked as artifacts, formulas with their words as alternate text and their
    // MathML attached, and, as with pdfa, every font embedded. The language is the front matter's
    // `lang`, else "en".
    bool pdfua = false;
    // Fenced code whose info string names a language GitHub knows (python, js, bash, ...) in
    // the colours of GitHub's light theme; false shows every code block in one colour.
    bool highlightCode = true;
    // A fenced ```mermaid block drawn as its diagram (fifteen of Mermaid's types, from flowcharts
    // to git graphs, laid out natively as vector graphics; docs/development/native_mermaid.md);
    // false, or a diagram RayoMD cannot draw, shows its source as a code block.
    bool diagrams = true;
    // A table of contents, with links and page numbers: where the document has a paragraph
    // "[TOC]" or "[[_TOC_]]" (which always gets one), else first, after the title heading.
    bool toc = false;
    // The heading levels the table lists, from its top one: 1 to 6.
    int tocDepth = 3;
    // A new page before every heading of the top level whose level is this or less (1: each
    // `#` heading, 2: `#` and `##`), unless the page has nothing on it yet; 0 for none.
    int pageBreakBeforeLevel = 0;
    // Numbers the headings, "1", "1.1", "1.1.1", this many levels from the top one (1 to 6), in
    // the text, the table of contents and the bookmarks; a document's title heading (its only
    // level-1 heading, first) has none, and `#anchor` links keep going by the heading's own text.
    // 0 for none.
    int numberHeadings = 0;
    MarkdownDialect dialect = MarkdownDialect::GitHub;
    PdfTheme theme;
    // Set to true by another thread to abandon a build no longer wanted: BuildPdf (and
    // BuildBookPdf) then return soon after with BuildError::Cancelled and no PDF. Checked between
    // blocks and in loops that can run long (image fetch and decode, big tables, code, a book's
    // files), so a build returns within a few milliseconds. nullptr: never cancelled.
    const std::atomic<bool>* cancel = nullptr;
    // When set, BuildPdf replaces its contents with the document's top-level blocks in the order
    // they are laid out; footnotes, a --toc table and the blocks inside list items and quotes have
    // no entry of their own. Meaningful only when the build succeeds. BuildBookPdf leaves it alone.
    // The PDF bytes are the same with or without it.
    std::vector<SourceBlock>* sourceMap = nullptr;
    // Footnotes after the text (End) or at the foot of the page of their first reference (Page);
    // a note too tall for a page with its line stays after the text.
    FootnotePlacement footnotes = FootnotePlacement::End;
    // Obsidian's dialect: the vault (UTF-8), the folder the notes a document embeds or links to
    // must lie in and are found in by name; also local images then. Empty: the document's folder.
    std::string vaultRoot;
    // Obsidian's dialect: "![[note]]" alone on a line stays a link to the note instead of printing
    // it (as without sourcePath).
    bool embedsAsLinks = false;
    // BuildBookPdf: each file ends with "Linked from:" and links to the files that link to it.
    bool backlinks = false;
    // For a black-and-white printer: text, links, bars and code in black, fills and diagrams in
    // light greys (the luminance of their colours). Images keep their colours.
    bool blackText = false;
    // Obsidian's dialect only: its #tags (outside code, formulas and comments) are left out, each
    // with a space next to it; a line of tags alone becomes a blank line.
    bool hideTags = false;
    // EPUB, DOCX, HTML, ODT: embed the theme's font files whole (fonts' licences often forbid it,
    // hence off).
    bool embedFonts = false;
    // PDF, PPTX, PNG: the document as slides.
    SlideSyntax slides = SlideSyntax::Auto;
    // PNG: the pixels an inch of a page takes, 36 to 600 (144: two pixels a point).
    int dpi = 144;
    // With `pdfua`: PDF/UA-2 (ISO 14289-2) and WTPDF 1.0 in a PDF 2.0 file in place of PDF/UA-1; with
    // `pdfa` too the file is PDF/A-4, or A-4f when a file is attached (a formula's MathML, the source).
    bool pdfua2 = false;
    // All but PNG: JPEG photos in the document are reduced to the pixels their place on the page needs at this many
    // an inch, 96 to 600; 0 leaves them as they are.
    int imageDpi = 0;
    // Receives the faults of the names of figures, tables and others ("{#fig:x}") and of the references to
    // them ("@fig:x"), in a document or book that names one.
    ReferenceFaults* referenceFaults = nullptr;
    // Receives the source of the first of BuildResult::failedImages that the document names, as the document has it, at most
    // 4,096 bytes. Empty for none, and where only others failed: a theme's logo, a picture in an SVG, one of a PNG's pages that is
    // found damaged when it is drawn.
    std::string* failedImage = nullptr;
    // PDF, PNG: with Color, emoji in the colours of the system's emoji font, or of the one the environment variable
    // RAYOMD_EMOJI_FONT names; without one, and in an engine built with RAYOMD_EMOJI=OFF, as Text. The other formats
    // leave them to their readers.
    EmojiStyle emoji = EmojiStyle::Text;
};

// Legacy error reporting is retained for the bool-returning compatibility
// overloads. New callers should use BuildPdf() and inspect BuildResult.
int GetLastError();

// Legacy raw-index options. New callers should use PdfOptions, PdfStyle, and
// PdfMargin so custom margins never need an integer encoding.
struct BuildOptions {
    int styleIdx = 0;
    int marginIdx = 1;
    std::string sourcePath;
    bool enableUrlImages = false;
    bool allowUnsafeLocalImages = false;
    bool embedSource = false;
};

BuildResult BuildPdf(const std::string& markdown, const PdfOptions& options, std::string& pdfBytes);

// Builds of one document as it is edited, as an editor's preview makes them on every change: each
// Build gives the bytes, result and source map that BuildPdf gives for the same text and options,
// and lays out again only the top-level blocks the edit changed and those it moved on the page; the
// layout of the others (their page content, links, headings and source map entries) is taken from
// the session's last build. Typing in a paragraph of a long document then lays out that paragraph,
// where an edit that changes its height lays out what follows until the pages fall as they did
// (often the next image, heading or code block that moves to a new page).
//
// Everything BuildPdf does besides the layout is done every time: the Markdown is parsed (from the
// last build's blocks around the edit), and the PDF is assembled whole, taking the last build's
// bytes of link annotations and outline entries that did not change. Builds with footnotes or
// PDF/UA, books, and builds with other
// options or fonts than the last are laid out whole, as BuildPdf lays them out; images and diagrams
// are always laid out again (a file may have changed). A session keeps its last build's page
// content, blocks and a few dozen bytes for each block: about twice the page content of its PDF.
//
// One session for one document: builds of another text work, but reuse nothing. Not thread-safe:
// a session builds on the calling thread, one Build at a time; give each thread its own. Destroy
// it, or call Clear, to free what it keeps.
class BuildSession {
public:
    BuildSession();
    ~BuildSession();
    BuildSession(const BuildSession&) = delete;
    BuildSession& operator=(const BuildSession&) = delete;

    // BuildPdf(markdown, options, pdfBytes), with options.sourceMap filled the same way. A cancelled
    // or failed build leaves the session as the last successful one left it. When pdfBytes is the
    // string the session's last Build wrote, of the size it left, its bytes are read as that build
    // left them: the pages before the first change then stay where they are instead of being copied.
    // A caller that changes those bytes in place must clear the string (or pass another) first.
    BuildResult Build(const std::string& markdown, const PdfOptions& options, std::string& pdfBytes);
    // Forgets the last build and frees what the session keeps.
    void Clear();

    // What the last Build reused: its top-level blocks, those laid out and those taken from the build
    // before, and those its parse made (the others are the last build's, as the text around an edit
    // is), for tests and diagnostics. All laid out and parsed after a full build.
    struct Reuse {
        uint32_t blocks = 0;
        uint32_t laidOut = 0;
        uint32_t replayed = 0;
        uint32_t parsed = 0;
    };
    Reuse LastReuse() const;

private:
    struct State;
    std::unique_ptr<State> state;
};

// A file of a book, or the title of a part of it on a page of its own (BuildBookPdf).
struct BookChapter {
    std::string markdown;   // the file's text; none for a part
    std::string path;       // the file (UTF-8), which its relative images and links to it resolve from
    // A part's title; a file's title in the book's list, put before it as a level-1 heading when
    // it does not begin with one, or none.
    std::string title;
    // The levels its bookmarks move down in the book: 0 at its top, 1 in a part or under the file
    // the list nests it in, and so on.
    int depth = 0;
    bool part = false;
};

struct Book {
    std::string title;      // on a page of its own first (not with a theme's cover), and the PDF's title
    std::string directory;  // local images must lie in it; with none, a book shows no local image
    std::vector<BookChapter> chapters;
};

// One PDF of a book's files, each from a new page. Each file is a document of its own, with
// its link definitions, footnotes and heading anchors; a link to another file of the book,
// "b.md" or "b.md#heading", goes to it. The bookmarks nest the files' headings under their
// parts, and a table of contents (options.toc, or the first "[TOC]" paragraph of any file)
// lists them all. options.sourcePath and options.embedSource do not apply: a book is not
// reversible.
BuildResult BuildBookPdf(const Book& book, const PdfOptions& options, std::string& pdfBytes);

// An EPUB 3.3 of `markdown` (docs/development/native_epub.md): the same parse, as reflowing XHTML
// chapters split at page breaks, with navigation, images, diagrams and formulas as SVG. The
// options of PDF pages (sizes, margins, page numbers, PDF/A, PDF/UA, compression) do not apply.
// BuildResult::pages holds the chapters.
BuildResult BuildEpub(const std::string& markdown, const PdfOptions& options, std::string& epubBytes);
// A book's files as one EPUB, each beginning a chapter, as BuildBookPdf reads them.
BuildResult BuildBookEpub(const Book& book, const PdfOptions& options, std::string& epubBytes);

// A DOCX of `markdown` (docs/development/native_docx.md): the same parse as WordprocessingML in
// named styles (headings, lists, quotes, code, tables, notes, links, pictures, a table of contents
// as Word's TOC field), on the options' page size and margins, with --page-numbers as a footer.
// Word lays out the pages: BuildResult::pages is 0. PDF/A, PDF/UA, compression and the embedded
// source do not apply.
BuildResult BuildDocx(const std::string& markdown, const PdfOptions& options, std::string& docxBytes);
// A book's files as one DOCX, each from a new page, as BuildBookPdf reads them.
BuildResult BuildBookDocx(const Book& book, const PdfOptions& options, std::string& docxBytes);

// A PPTX of `markdown` (docs/development/native_pptx.md): a slide each of the deck it is read as
// (SlideSyntax), laid out as BuildPdf lays the slides out, its text, lists, tables, pictures, links
// and speaker notes as PowerPoint's own. BuildResult::pages holds the slides.
BuildResult BuildPptx(const std::string& markdown, const PdfOptions& options, std::string& pptxBytes);

// An ODT of `markdown` (docs/development/native_odt.md): the same parse as OpenDocument text in
// named styles, as BuildDocx writes it, formulas as MathML. BuildResult::pages is 0.
BuildResult BuildOdt(const std::string& markdown, const PdfOptions& options, std::string& odtBytes);
// A book's files as one ODT, each from a new page, as BuildBookPdf reads them.
BuildResult BuildBookOdt(const Book& book, const PdfOptions& options, std::string& odtBytes);

// An HTML page of `markdown` (docs/development/native_html.md), complete in one file: its style
// sheet, images (as data: URIs), diagrams and formulas inside, no script. BuildResult::pages is 1.
BuildResult BuildHtml(const std::string& markdown, const PdfOptions& options, std::string& htmlBytes);
// A book's files as one such page, a section each under a table of contents.
BuildResult BuildBookHtml(const Book& book, const PdfOptions& options, std::string& htmlBytes);

// A file of an output of several: its name relative to the output's folder, UTF-8, '/' between
// folders.
struct OutputFile {
    std::string name;
    std::string bytes;
};
// A book as a folder of linked pages, index.html first, then a page a file, style.css and the
// images. BuildResult::pages holds the pages.
BuildResult BuildBookSite(const Book& book, const PdfOptions& options, std::vector<OutputFile>& files);

// Where BuildPng's pages go.
class PngPages {
public:
    virtual ~PngPages() = default;
    // Page `index` of `pages` as a PNG file: each page once, from several threads at once, in any
    // order but the first page last. `png` is the builder's and changes after the call. False stops
    // the build, which then returns BuildError::Cancelled.
    virtual bool Page(size_t index, size_t pages, const std::string& png) = 0;
};
// The pages BuildPdf makes of `markdown`, each as an image of PdfOptions::dpi pixels an inch
// (docs/development/native_png.md), drawn on this thread and the process's helper threads. PDF/A,
// PDF/UA, compression, the embedded source and the source map do not apply. BuildResult::pages holds
// the pages.
BuildResult BuildPng(const std::string& markdown, const PdfOptions& options, PngPages& pages);
// The pages BuildBookPdf makes of a book.
BuildResult BuildBookPng(const Book& book, const PdfOptions& options, PngPages& pages);

// Compatibility entry points for the pre-typed C++ API. They intentionally
// keep their established success/error behavior while all in-tree callers use
// BuildPdf().
bool BuildPdfBytes(const std::string& markdown, const BuildOptions& options, std::string& pdfBytes);
bool BuildPdfBytes(const std::string& markdown, int styleIdx, int marginIdx, std::string& pdfBytes);

} // namespace TinyPdf
