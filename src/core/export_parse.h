// SPDX-License-Identifier: Apache-2.0

#pragma once

// The parse of an output without pages of RayoMD's own (EPUB, DOCX, HTML, ODT): a document, or a
// book's files, read as BuildPdf and BuildBookPdf read them, with what each writer needs of it
// besides the blocks (the table of contents, heading numbers, metadata, a book's paths). Built at
// -Os: once per build.

#include "rayomd/tiny_pdf.h"
#include "book.h"
#include "contents.h"
#include "dialect.h"
#include "embeds.h"
#include "front_matter.h"
#include "inline_markdown.h"
#include "markdown_parser.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace TinyPdf::Internal {

// The Markdown such an output is made of, as the PDF takes it (a book: its files together).
constexpr size_t kMaxPackageSourceBytes = size_t(128) << 20;

// One Markdown file of a build: the document, or a file of a book. The writers keep it with their
// targets (each its own SourceFile).
struct ParsedFile {
    const std::vector<Block>* blocks = nullptr;
    const Footnotes* notes = nullptr;
    std::string path;                   // a book's file (UTF-8), where its images resolve from; empty for a document
    size_t bookIndex = 0;               // its index in Book::chapters
    size_t sourceBytes = 0;             // its Markdown's size: room taken for what is written of it
};

// Reads a document or a book, and keeps what the writing of it still reads: the dialect, the status
// symbols (kept as written: a reader's or Word's fonts show U+2705, U+26A0 and U+274C) and Obsidian's
// note embeds (whose images resolve from their notes' folders) hold for its thread while it lives.
class ExportParse {
public:
    // `navigation`: `nav` is asked for (an EPUB's).
    explicit ExportParse(const PdfOptions& options, bool navigation = false);
    ~ExportParse();
    ExportParse(const ExportParse&) = delete;
    ExportParse& operator=(const ExportParse&) = delete;

    // SourceTooLarge past kMaxPackageSourceBytes, Cancelled once options.cancel is set. The text
    // read must live as long as the parse.
    BuildError Read(const std::string& markdown);
    BuildError Read(const Book& book);

    // The options of the build: the caller's, a book's without what books do not take.
    const PdfOptions& Options() const { return bookOptions_ ? *bookOptions_ : options_; }

    static constexpr uint32_t kNoFile = 0xFFFFFFFFu;

    std::vector<ParsedFile> files;          // the document, or a book's files in order (not its parts)
    std::vector<ContentsEntry> contents;    // the table of contents' entries, none without one
    std::vector<ContentsEntry> nav;         // with `navigation`: the entries of one in any case
    std::unordered_map<const char*, std::string> numbers;   // --number-headings, by heading text
    DocumentMetadata front;                 // the front matter's (a book's first file's, its title the book's)
    std::string title;                      // front.title, else the first heading, else the file's name; may be empty
    const Book* book = nullptr;             // a book's, for links between its files
    std::vector<std::string> bookPaths;     // its files' paths, normalized
    std::vector<uint32_t> sourceOfBookFile; // Book::chapters index -> files index, kNoFile for a part
    bool contentsPage = false;              // the table of contents has a page of its own (a book's --toc)

#ifdef RAYOMD_VIEWER
    // For a viewer's builds (docx.h's BuildDocxEntriesWithSource): the text of a document, null for a
    // book; whether notes are embedded in it; its blocks, given away once nothing reads them any more.
    const std::string* documentText = nullptr;
    bool EmbedsNotes() const { return embedScope_ != nullptr; }
    std::vector<Block> TakeBlocks() { return std::move(blocks_); }
#endif

private:
    void Number(const std::vector<HeadingNumber>& headingNumbers);
    void Describe(const std::string& fallbackTitle);
    bool Cancelled() const;

    const PdfOptions& options_;
    const bool navigation_;
    DialectScope dialect_;
    KeepSymbolsScope symbols_;
    EmbedSet embeds_;
    std::unique_ptr<EmbedScope> embedScope_;
    std::unique_ptr<PdfOptions> bookOptions_;
    std::vector<Block> blocks_;
    Footnotes notes_;
    BookFiles bookFiles_;
};

// A theme's field of a header or footer in pieces, at most `limit` bytes of text (the PDF's
// FieldBytes of a line, a page number one): {title}, {author}, {subject} and {date} the document's,
// other text and unknown placeholders as they are; {page} and {pages} each a piece, which the
// output's own field stands for.
struct BandPiece {
    enum Kind : uint8_t { Text, Page, Pages } kind;
    std::string text;
};
std::vector<BandPiece> BandPieces(std::string_view field, const ExportParse& parse, size_t limit);

} // namespace TinyPdf::Internal
