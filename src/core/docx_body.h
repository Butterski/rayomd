// SPDX-License-Identifier: Apache-2.0

#pragma once

// What docx.cpp (the build and the package's parts) and docx_body.cpp (the document's body and
// notes) share: the page's measures and the writer of a build. Not part of any interface beyond
// those two units. Contract: docs/development/native_docx.md.

#include "rayomd/tiny_pdf.h"
#include "contents.h"
#include "export_parse.h"
#include "export_shared.h"
#include "markdown_parser.h"
#include "opc.h"
#include "picture_store.h"
#ifdef RAYOMD_VIEWER
#include "docx.h"
#endif

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal::Docx {

#ifdef RAYOMD_VIEWER
class SourceText;
#endif

constexpr uint32_t kNone = kNoPicture;

// The page and the sizes of a build, as the PDF has them: twentieths of a point (twips) for the
// page, half-points for type.
struct Layout {
    int pageWidth = 0;     // twips
    int pageHeight = 0;
    int margin = 0;
    int textWidth = 0;     // the page less both margins
    double fitWidth = 0;   // points: what an image is fitted to (the PDF's maxW and maxH)
    double fitHeight = 0;
    int bodySize = 23;     // half-points: 11.5 pt, Tech 10.5 pt
};
Layout MakeLayout(const PdfOptions& options);

// The borders of a quote's paragraphs: its bar, and at the other sides, in the colour of its fill, what
// makes the fill reach past the text. Paragraphs in a row that have the same are one box.
void AppendQuoteBorders(XmlTail& w, uint32_t bar, uint32_t fill);

// The w:num of every list of bullets: they look alike, as Word's own lists of bullets share theirs.
constexpr uint32_t kBulletList = 1;

constexpr int kListStep = 360;   // twips a list level moves right (18 points)
// The left edge of the text of a list item of level `level`, its marker `kListStep` before it.
constexpr int ListTextIndent(int level) {
    return kListStep * (level + 2);
}

// A numbered list's w:num in numbering.xml, starting at `start` on level `level`; its text at `edge`, its numbers
// `hanging` before it, further than kListStep where they are wide.
struct ListInstance {
    int level = 0;
    int start = 1;
    int edge = 0;
    int hanging = 0;
};

// The space over a heading, the PDF's, and under most text, in twips. Word takes the larger of the space under a
// paragraph and that over the next, where the PDF has both: a heading's style has their sum.
constexpr int HeadingBefore(int level) {
    return level <= 2 ? 240 : 160;
}
constexpr int kQuoteHeadingBefore = 100;
constexpr int kTextAfter = 100;

#ifdef RAYOMD_VIEWER
// A top-level block, or the list it begins, as a build wrote it: its markup, what that names by numbers
// counted over the document, and what it depends on besides the block.
struct WrittenBlock {
    uint32_t block = 0;            // the blocks [block, block + blocks) of the parse
    uint32_t blocks = 0;
    uint32_t source = 0;           // of DocxSource::body, those with its lines
    uint32_t sources = 0;
    uint32_t link = 0;             // DocxSession::Kept::links, those it opened
    uint32_t links = 0;
    uint32_t list = 0;             // the numbering instances it made
    uint32_t lists = 0;
    uint32_t bookmark = 0;         // the w:id of its first bookmark
    uint32_t bookmarks = 0;
    uint32_t heading = 0;          // the document's headings before it, which number its bookmarks' names
    size_t begin = 0;              // its markup in the document part
    size_t end = 0;
    size_t omml = 0;               // bytes of it that are formulas
    bool pageBreak = false;        // began on a new page
    bool breakLeft = false;        // and left that to the next one
    uint8_t behind = 0;            // what it stood below, which sets it off (Builder::Impl::Behind)
    uint8_t left = 0;              // and what the next one stands below
    int spaceBehind = 0;           // and the space under them (Builder::Impl::spaceAfter)
    int spaceLeft = 0;
    bool math = false;
    bool bullets = false;          // has a list of bullets
    bool own = false;              // depends on more: a note, a picture, a table of contents
};
#endif

// A Markdown file of a build with the bookmarks links to it may name.
struct SourceFile : ParsedFile {
    explicit SourceFile(const ParsedFile& file) : ParsedFile(file) {}
    uint32_t top = kNone;               // target: the top of the file
    std::unordered_map<std::string, uint32_t> anchors;   // heading slugs and HTML ids
    std::vector<uint32_t> noteTargets;  // note N at [N - 1]
    std::vector<uint32_t> referenceTargets;
};

// Writes the body and the notes of a build. Its files' headings, HTML ids and notes become
// bookmarks first, then each file is written in order (Write), after a page break.
class Builder {
public:
    // `keepWhole`: the body's bytes are read, not just packed (EntryStream::Whole).
    Builder(const PdfOptions& options, const Colors& colors, const Layout& layout, const ExportParse& parse, bool keepWhole);
    ~Builder();
    Builder(const Builder&) = delete;
    Builder& operator=(const Builder&) = delete;

    void Write(size_t file);
    // A book's title page, the next block on a new page.
    void WriteTitlePage(std::string_view title);
    // A part of a book: its title on a page of its own, the next block on a new page.
    void WritePart(const std::string& title);
    // A book's --toc: the table of contents, the next block on a new page.
    void WriteContentsPage();
    // An inline picture `width` by `height` points into `out`, a part whose relationships are `rels`
    // (a header's, the body's).
    void WritePicture(std::string& out, Relationships& rels, uint32_t picture, double width, double height);
    // The bookmark "_end" where the text ends: its page is the number of the text's pages after a cover.
    void MarkEnd();

    // What the build made.
    std::string body;                 // the document: the build puts its head first, the body follows
    std::string notes;                // the notes' <w:endnote> (<w:footnote>) elements
    Relationships bodyRelationships, noteRelationships;
    PictureStore pictures;            // word/media/imageN.ext
    std::vector<ListInstance> lists;  // w:num kBulletList + 1, + 2, ... in order
    bool bullets = false;             // a list of bullets was written
    std::vector<SourceFile> files;
    uint32_t noteCount = 0;           // the notes Word numbers (<w:endnote w:id="1"> ...)
    bool math = false;                // a formula was written as OMML (settings.xml's m:mathPr)
    size_t ommlBytes = 0;             // of the formulas written as OMML, at most kMaxOmmlBytes
    bool cancelled = false;
    bool tooLarge = false;            // writing stopped past kMaxOutputBytes
    size_t streamedBytes = 0;         // of the body, handed to its stream
    // A TOC field was written, its top the level of the headings it lists first, which Word's TOC
    // field and the "toc N" styles start from (a document's title heading, which the table leaves
    // out, makes it 2).
    bool tableOfContents = false;
    int contentsTop = 1;
    bool footnotes = false;           // --footnotes=page: notes at the foot of the page, else endnotes
    const bool whole;
    std::unique_ptr<EntryStream> stream;   // `body` deflated as it is written, or none
#ifdef RAYOMD_VIEWER
    // Where the text comes from in the Markdown, for BuildDocxEntriesWithSource's build; null else.
    SourceText* source = nullptr;
    DocxSource sourceBlocks;                // the notes' counted from the start of `notes`
    const DocxSession::Kept* last = nullptr;   // the session's last build, or none to take blocks from
    DocxSession::Kept* next = nullptr;         // what this build leaves it, or null without a session
    std::string_view markdown;                 // the document's
#endif

private:
    class Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace TinyPdf::Internal::Docx

#ifdef RAYOMD_VIEWER
namespace TinyPdf::Internal {

struct DocxSession::Kept {
    struct Link {
        std::string target;       // as the document has it
        std::string bookmark;     // one within the document: the bookmark it led to, empty for none
        uint32_t id = 0;          // one out of it: its relationship
    };
    PdfOptions options;
    std::string markdown;
    std::vector<Block> blocks;
    std::shared_ptr<const std::string> body;   // word/document.xml
    std::vector<DocxBlock> sources;
    std::vector<Docx::ListInstance> lists;
    std::vector<Link> links;
    std::vector<Docx::WrittenBlock> written;
};

} // namespace TinyPdf::Internal
#endif
