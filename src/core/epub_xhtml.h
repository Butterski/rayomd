// SPDX-License-Identifier: Apache-2.0

#pragma once

// What epub.cpp and html_export.cpp (the build and the documents around the text) and epub_xhtml.cpp
// (the text's XHTML) share: link targets, media files, the style sheet and the writer of a build; what
// DOCX shares too is in export_shared.h. Not part of any interface beyond those units.

#include "rayomd/tiny_pdf.h"
#include "contents.h"
#ifdef RAYOMD_VIEWER
#include "epub.h"
#endif
#include "export_parse.h"
#include "export_shared.h"
#include "markdown_parser.h"
#include "math_layout.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal::Epub {

// What the Builder writes: an EPUB's chapters, one HTML page with everything in it (a document, or a
// book's files after each other), or the pages of a site, one a file of the book. An HTML page has the
// anchors GitHub gives as its ids, diagrams and formulas as <svg> elements, and page breaks as an
// element that breaks the printed page.
enum class Flavour : uint8_t { Epub, Html, Site };

// What a file without blocks shows, as a chapter must have a body (a book of parts alone, too).
constexpr std::string_view kEmptyDocument = "<p>Empty document</p>\n";

// "c0001.xhtml": chapter `index` (from 0).
void AppendChapterName(std::string& out, size_t index);

// ---- targets --------------------------------------------------------------------------------
// The place a link goes to: an element id in the chapter that holds it, or with no id the top of
// the first chapter of a file. Links are written as kTargetToken and the target's index (4 bytes,
// little-endian) while the chapters are made, and replaced by "cNNNN.xhtml#id" once every element
// has its chapter (AppendResolved; AppendPageHref in HTML). The images of one HTML page are
// kMediaToken and the index of their media file, replaced by their data: URI.
constexpr char kTargetToken = '\x01';
constexpr char kMediaToken = '\x02';
constexpr size_t kTokenBytes = 5;
constexpr uint32_t kNone = 0xFFFFFFFFu;

// The index in the token at `token`.
inline uint32_t TokenIndex(std::string_view text, size_t token) {
    uint32_t index = 0;
    for (int k = 0; k < 4; k++) index |= static_cast<uint32_t>(static_cast<unsigned char>(text[token + 1 + k])) << (8 * k);
    return index;
}

struct Target {
    std::string id;
    uint32_t chapter = kNone;   // where the element was written; kNone: not (yet)
    uint32_t file = 0;          // the source file it belongs to
};

// A file of the output besides the documents and chapters.
struct MediaFile {
    std::string name;            // relative to OEBPS or the site's folder: "img/i0.png", "math/m0.svg"
    std::string data;
    const char* type = "";       // its media type
    bool stored = false;         // already compressed: stored in the ZIP
};

// A Markdown file of a build with the targets links to it may name.
struct SourceFile : ParsedFile {
    explicit SourceFile(const ParsedFile& file) : ParsedFile(file) {}
    uint32_t top = kNone;               // target: the top of its first chapter
    uint32_t firstChapter = kNone;
    std::unordered_map<std::string, uint32_t> anchors;   // heading slugs and HTML ids
    std::vector<uint32_t> noteTargets;  // note N at [N - 1]
    std::vector<uint32_t> referenceTargets;
};
// What a ContentsEntry has as its heading to link to the top of `file`.
const char* PageKey(const SourceFile& file);
// `path`, normalized, relative to the book's `directory`; it begins with ".." outside of it.
std::string PathInBook(const std::string& path, const std::string& directory);

// Writes the chapters of a build. Its files' headings, HTML ids and notes become targets first,
// then each file is written in order (Write), beginning a chapter.
class Builder {
public:
    Builder(const PdfOptions& options, const Colors& colors, const ExportParse& parse, Flavour flavour = Flavour::Epub);
    ~Builder();
    Builder(const Builder&) = delete;
    Builder& operator=(const Builder&) = delete;

    void Write(size_t file);
    // Appends `text` with each target token replaced by the chapter and id it names.
    void AppendResolved(std::string& out, std::string_view text) const;
    // `text` made `start`, itself with each target token replaced, then `end`, in place: a chapter
    // becomes its XHTML file without a second buffer of its size.
    void Resolve(std::string& text, std::string_view start, std::string_view end) const;
#ifdef RAYOMD_VIEWER
    // Where the build notes its blocks, null when nobody asks: `entry` a chapter's index and the
    // places in its body, until PlaceSource.
    std::vector<EpubBlock>* sourceBlocks = nullptr;
    // From source block `first` on: those of chapter `index` get their places in what Resolve makes
    // of `body`, its body, with `start` bytes in front, and `entry`, the entry that becomes. Returns
    // the first block of the next chapter.
    size_t PlaceSource(size_t first, size_t index, std::string_view body, size_t start, size_t entry) const;
#endif
    // "cNNNN.xhtml#id" of `target` once the chapters are written; without `fragment` its chapter.
    void AppendTargetHref(std::string& out, uint32_t target, bool fragment = true) const;
    // The href of `target` on page `page` of a site (kNone: its index), or in the one page of the
    // others: "#id", "#" for the page's top, "name.html#id" for another page (pageNames).
    void AppendPageHref(std::string& out, uint32_t target, uint32_t page) const;
    // Writes `target` as a token (kTargetToken and its index), replaced by its href once the chapters
    // are written.
    void AppendTarget(std::string& out, uint32_t target) const;
    // The entries of a table of contents as lists nest them: each at most one level below the
    // one before; a part (no heading target) in the navigation document (`nav`) only when entries
    // follow below it, as a nav <span> must hold a list.
    struct NavItem {
        int level = 1;
        uint32_t target = kNone;
        const std::string* text = nullptr;
    };
    std::vector<NavItem> NavItems(const std::vector<ContentsEntry>& entries, bool nav) const;
    // A nested <ol> of `entries`, each a link to its heading (a part: a <span>), as the table of
    // contents and the navigation document list them. Returns the entries listed.
    size_t AppendContentsList(std::string& out, const std::vector<ContentsEntry>& entries, bool nav) const;
    // Adds an image file, by `key` once; its name (MediaReference). Counts toward the build's image bytes.
    bool AddImage(const std::string& key, std::string&& bytes, std::string& name);
    // Adds a media file while fewer than kMaxMediaFiles are there (the ZIP holds 65,000 entries);
    // false, adding nothing, past it. Its bytes count toward the output (`writtenBytes`).
    bool AddMedia(MediaFile file);
    // How the text names media file `index`: by its name, in one HTML page by its token.
    std::string MediaReference(size_t index) const;

    const Flavour flavour;
    std::vector<std::string> pageNames;      // a site's: the file name of each file's page, set by the caller

    // What the build made.
    std::vector<std::string> chapters;       // their bodies
    std::vector<MediaFile> media;
    std::vector<SourceFile> files;
    uint32_t failedImages = 0;
    bool visual = false;                     // an image, diagram or formula was shown
    bool cancelled = false;
    bool tooLarge = false;                   // writing stopped past kMaxOutputBytes
    size_t writtenBytes = 0;                 // media and finished chapters
    std::vector<MathGlyphUse> glyphs;        // an HTML page's: the glyphs the formulas of each chapter take

private:
    // The target of a heading by the address of its text, kNone for none.
    uint32_t HeadingTarget(const char* text) const;

    std::vector<Target> targets;   // every id an element may get, by the index tokens carry
    class Impl;
    std::unique_ptr<Impl> impl;
};

// The style sheet of a build in `colors`, appended to `css`: `fontFaces` (EmbedFonts) first.
void AppendStyleSheet(std::string& css, const Colors& colors, const std::string& fontFaces);
// --embed-fonts: the theme's font files whole, at most 32 MiB in all, as @font-face rules; none
// when the regular face cannot be embedded, as the family would then set all text in another.
std::string EmbedFonts(const PdfOptions& options, Builder& builder);
// What a theme's cover shows: the logo, the title, the subject, the author and the date.
void AppendCover(std::string& body, const std::string& logo, const std::string& title, const DocumentMetadata& front,
    Builder& builder);

} // namespace TinyPdf::Internal::Epub
