// SPDX-License-Identifier: Apache-2.0

#pragma once

// What epub.cpp (the build and the package documents) and epub_xhtml.cpp (the chapters' XHTML)
// share: the colours, XML text, link targets, media files and the writer of a build. Not part of
// any interface beyond those two units.

#include "rayomd/tiny_pdf.h"
#include "contents.h"
#include "image_source.h"
#include "inline_markdown.h"
#include "markdown_parser.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal::Epub {

// What an EPUB may hold: its entries' bytes before the ZIP (BuildError::OutputTooLarge past it),
// and its media files (images, diagrams, formulas, fonts; past it a formula shows its source, a
// diagram its code and an image its alt text): with at most 10,000 chapters and the package's own
// files, within the ZIP's 65,000 entries.
constexpr size_t kMaxOutputBytes = size_t(1) << 30;
constexpr size_t kMaxMediaFiles = 50000;

// What a file without blocks shows, as a chapter must have a body (a book of parts alone, too).
constexpr std::string_view kEmptyDocument = "<p>Empty document</p>\n";

// Whether a build's cancel flag (PdfOptions::cancel) is set.
inline bool CancelSet(const std::atomic<bool>* cancel) {
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

// ---- colours --------------------------------------------------------------------------------
// The style sheet's colours as 0xRRGGBB (Appendix B of the contract): the style's, those a theme
// sets, all greyed by --black-text.
struct Colors {
    uint32_t text, heading, link, rule, quoteBar, codeText, codeFill, codeTile, tableFill, border;
    uint32_t quoteFill, quoteText, mark, mathTile, plainCode, inserted, deleted;
    uint32_t alerts[8];       // [1] .. [7]: Block::alert's bars
    uint32_t alertTitles[8];  // [1] .. [7]: their titles, 4.5:1 on quoteFill
    uint32_t tokens[10];      // [1] .. [9]: kCodeColorOfClass's indices
};
Colors MakeColors(const PdfOptions& options);
// --black-text: black below half luminance, else the grey of it.
uint32_t Grey(uint32_t rgb);
// "#rrggbb".
void AppendColor(std::string& out, uint32_t rgb);

// ---- text -----------------------------------------------------------------------------------
// `literal` appended with its length known when compiled: at -Os `out += "..."` calls strlen,
// 3 % of a build of text.
template <size_t N>
inline void Lit(std::string& out, const char (&literal)[N]) {
    out.append(literal, N - 1);
}
// `text` as XML character data, or in an attribute value with `attribute`: & < > (and ")
// escaped, a byte that is not UTF-8 as U+FFFD, and what XML and HTML forbid or discourage left
// out (C0 controls but tab, LF and CR, so the parser's \x01 to \x03 too; DEL, C1 controls,
// U+FFFE, U+FFFF).
void AppendXmlText(std::string& out, std::string_view text, bool attribute = false);
// `value` in decimal, with leading zeros to `width` digits.
void AppendUnsigned(std::string& out, uint64_t value, int width = 0);
// "c0001.xhtml": chapter `index` (from 0).
void AppendChapterName(std::string& out, size_t index);
// A heading's text without footnote marks and formula delimiters: what its slug and an EPUB's
// fallback title are made of.
std::string HeadingText(const Block& block);

// ---- targets --------------------------------------------------------------------------------
// The place a link goes to: an element id in the chapter that holds it, or with no id the top of
// the first chapter of a file. Links are written as kTargetToken and the target's index (4 bytes,
// little-endian) while the chapters are made, and replaced by "cNNNN.xhtml#id" once every element
// has its chapter (AppendResolved).
constexpr char kTargetToken = '\x01';
constexpr uint32_t kNone = 0xFFFFFFFFu;

struct Target {
    std::string id;
    uint32_t chapter = kNone;   // where the element was written; kNone: not (yet)
    uint32_t file = 0;          // the source file it belongs to
};

// A file of the EPUB besides the package documents and chapters.
struct MediaFile {
    std::string name;            // relative to OEBPS: "img/i0.png", "math/m0.svg"
    std::string data;
    const char* type = "";       // its media type
    bool stored = false;         // already compressed: stored in the ZIP
};

// One Markdown file of a build: the document, or a file of a book.
struct SourceFile {
    const std::vector<Block>* blocks = nullptr;
    const Footnotes* notes = nullptr;
    std::string path;                   // a book's file (UTF-8), where its images resolve from; empty for a document
    size_t bookIndex = 0;               // its index in Book::chapters
    size_t sourceBytes = 0;             // its Markdown's size: room taken for its first chapter
    uint32_t top = kNone;               // target: the top of its first chapter
    uint32_t firstChapter = kNone;
    std::unordered_map<std::string, uint32_t> anchors;   // heading slugs and HTML ids
    std::vector<uint32_t> noteTargets;  // note N at [N - 1]
    std::vector<uint32_t> referenceTargets;
};

// Writes the chapters of a build. Files are indexed first (Index: their headings, HTML ids and
// notes become targets), then written in order (Write), each beginning a chapter.
class Builder {
public:
    Builder(const PdfOptions& options, const Colors& colors);
    ~Builder();
    Builder(const Builder&) = delete;
    Builder& operator=(const Builder&) = delete;

    size_t AddFile(SourceFile file);
    void Write(size_t file);
    // Appends `text` with each target token replaced by the chapter and id it names.
    void AppendResolved(std::string& out, std::string_view text) const;
    // `text` made `start`, itself with each target token replaced, then `end`, in place: a chapter
    // becomes its XHTML file without a second buffer of its size.
    void Resolve(std::string& text, std::string_view start, std::string_view end) const;
    // "cNNNN.xhtml#id" of `target` once the chapters are written; without `fragment` its chapter.
    void AppendTargetHref(std::string& out, uint32_t target, bool fragment = true) const;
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
    // Adds an image file, by `key` once; its name. Counts toward the build's image bytes.
    bool AddImage(const std::string& key, std::string&& bytes, std::string& name);
    // Adds a media file while fewer than kMaxMediaFiles are there (the ZIP holds 65,000 entries);
    // false, adding nothing, past it. Its bytes count toward the output (`writtenBytes`).
    bool AddMedia(MediaFile file);

    // What the build made.
    std::vector<std::string> chapters;       // their bodies
    std::vector<MediaFile> media;
    std::vector<SourceFile> files;
    uint32_t failedImages = 0;
    bool visual = false;                     // an image, diagram or formula was shown
    bool cancelled = false;
    bool tooLarge = false;                   // writing stopped past kMaxOutputBytes
    size_t writtenBytes = 0;                 // media and finished chapters

    // Set by the build before Write.
    std::unordered_map<const char*, std::string> numbers;      // --number-headings, by heading text
    const std::vector<ContentsEntry>* contents = nullptr;      // the table of contents' entries
    const Book* book = nullptr;                                // a book's, for links between its files
    std::vector<std::string> bookPaths;                        // its files' paths, normalized
    std::vector<uint32_t> sourceOfBookFile;                    // Book::chapters index -> files index, kNone for a part
    bool contentsPage = false;   // the table of contents has a page of its own (a book's --toc)

private:
    // The target of a heading by the address of its text, kNone for none.
    uint32_t HeadingTarget(const char* text) const;
    // Writes `target` as a token (kTargetToken and its index) that Resolve and AppendResolved
    // replace by its href once the chapters are written.
    void AppendTarget(std::string& out, uint32_t target) const;

    std::vector<Target> targets;   // every id an element may get, by the index tokens carry
    class Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace TinyPdf::Internal::Epub
