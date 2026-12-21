// SPDX-License-Identifier: Apache-2.0

#pragma once

// What docx.cpp (the build and the package's parts) and docx_body.cpp (the document's body and
// notes) share: the page's measures, the relationships of a part, media files and the writer of a
// build. Not part of any interface beyond those two units. Contract: docs/development/native_docx.md.

#include "rayomd/tiny_pdf.h"
#include "contents.h"
#include "export_shared.h"
#include "markdown_parser.h"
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

constexpr uint32_t kNone = 0xFFFFFFFFu;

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

// The relationships of a part (the document's, or its notes'): ids "rId1", "rId2", ... in the
// order they were asked for, a link target or a media file once each.
struct Relationships {
    std::string xml;   // the <Relationship/> elements
    std::unordered_map<std::string, uint32_t> links;
    std::unordered_map<uint32_t, uint32_t> media;   // media index -> id
    uint32_t count = 0;
};

// A picture of the package (word/media/imageN.ext): its bytes in `data`, or in `held` where the
// process keeps them too (a PNG of an SVG, FormRasterizer::DrawSvg).
struct MediaFile {
    std::string name;        // "media/image1.png", relative to word/
    std::string data;
    std::shared_ptr<const std::string> held;
    const char* extension = "";
    const char* type = "";   // its content type
    uint32_t width = 0;      // pixels
    uint32_t height = 0;
    uint32_t svg = kNone;    // a PNG of an SVG: the SVG's media index, whose blip names it, if stored
    double pointWidth = 0;   // a PNG of an SVG: the SVG's size in points, which sizes the picture
    double pointHeight = 0;
};

// A numbering instance of numbering.xml: a list's w:num, of the bullets' or the numbers' abstract
// definition, starting at `start` on level `level`.
struct ListInstance {
    bool ordered = false;
    int level = 0;
    int start = 1;
};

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
    bool afterTable = false;       // stood below a table
    bool math = false;
    bool own = false;              // depends on more: a note, a picture, a table of contents
};
#endif

// One Markdown file of a build: the document, or a file of a book.
struct SourceFile {
    const std::vector<Block>* blocks = nullptr;
    const Footnotes* notes = nullptr;
    std::string path;                   // a book's file (UTF-8), where its images resolve from; empty for a document
    size_t bookIndex = 0;               // its index in Book::chapters
    size_t sourceBytes = 0;             // its Markdown's size: room taken for the body
    uint32_t top = kNone;               // target: the top of the file
    std::unordered_map<std::string, uint32_t> anchors;   // heading slugs and HTML ids
    std::vector<uint32_t> noteTargets;  // note N at [N - 1]
    std::vector<uint32_t> referenceTargets;
    std::vector<uint32_t> noteLabels;   // the number note N shows, Word's for the notes the text refers to
};

// Writes the body and the notes of a build. Files are indexed first (Index: their headings, HTML
// ids and notes become bookmarks), then written in order (Write), each after a page break.
class Builder {
public:
    Builder(const PdfOptions& options, const Colors& colors, const Layout& layout);
    ~Builder();
    Builder(const Builder&) = delete;
    Builder& operator=(const Builder&) = delete;

    size_t AddFile(SourceFile file);
    void Write(size_t file);
    // A book's title page, the next block on a new page.
    void WriteTitlePage(std::string_view title);
    // A book's --toc: the table of contents, the next block on a new page.
    void WriteContentsPage();
    // The theme's logo (PdfTheme::logoPath) as a media file, read once a build: a PNG, JPEG or GIF;
    // kNone without one, or when it cannot be shown (then counted in failedImages).
    uint32_t Logo();
    // An inline picture of media file `picture`, `width` by `height` points, into `out`, a part whose
    // relationships are `rels` (a header's, the body's).
    void WritePicture(std::string& out, Relationships& rels, uint32_t picture, double width, double height);

    // What the build made.
    std::string body;                 // the document: the build puts its head first, the body follows
    std::string notes;                // the notes' <w:endnote> (<w:footnote>) elements
    Relationships bodyRelationships, noteRelationships;
    std::vector<MediaFile> media;
    std::vector<ListInstance> lists;  // w:num 1, 2, ... in order
    std::vector<SourceFile> files;
    uint32_t failedImages = 0;
    uint32_t noteCount = 0;           // the notes Word numbers (<w:endnote w:id="1"> ...)
    bool math = false;                // a formula was written as OMML (settings.xml's m:mathPr)
    size_t ommlBytes = 0;             // of the formulas written as OMML, at most kMaxOmmlBytes
    bool cancelled = false;
    bool tooLarge = false;            // writing stopped past kMaxOutputBytes
    size_t writtenBytes = 0;          // media, and the body handed to its stream
    // A TOC field was written, its top the level of the headings it lists first, which Word's TOC
    // field and the "toc N" styles start from (a document's title heading, which the table leaves
    // out, makes it 2).
    bool tableOfContents = false;
    int contentsTop = 1;

    // Set by the build before Write.
    bool footnotes = false;           // --footnotes=page: notes at the foot of the page, else endnotes
    std::unordered_map<const char*, std::string> numbers;   // --number-headings, by heading text
    const std::vector<ContentsEntry>* contents = nullptr;   // the table of contents' entries
    const Book* book = nullptr;                             // a book's, for links between its files
    std::vector<std::string> bookPaths;                     // its files' paths, normalized
    std::vector<uint32_t> sourceOfBookFile;                 // Book::chapters index -> files index, kNone for a part
    bool contentsPage = false;        // the table of contents has a page of its own (a book's --toc)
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
