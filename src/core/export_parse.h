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

// A part of a book, a title over the files after it: a page of its own, as in the PDF, and an entry of the table of
// contents, whose `heading` is the title's text.
struct BookPart {
    const std::string* title;
    size_t file;                        // the index in ExportParse::files of the file after it
};

// The East Asian writing a text has: Word and LibreOffice take a font of its own for its characters.
enum class AsianText : uint8_t { None, Japanese, Simplified, Traditional, Korean };
// The sans serif of Office for it, what else a system may have in its place, and its language and region.
struct AsianFont {
    char family[20];
    char others[72];
    char language[3];
    char region[3];
};
const AsianFont& FontOf(AsianText text);   // not of None

// Reads a document or a book, and keeps what the writing of it still reads: the dialect, the status
// symbols (kept as written: a reader's or Word's fonts show U+2705, U+26A0 and U+274C) and Obsidian's
// note embeds (whose images resolve from their notes' folders) hold for its thread while it lives.
class ExportParse {
public:
    // `navigation`: `nav` is asked for (an EPUB's). `pictures`: images in lines of text are InlineMath::Picture.
    explicit ExportParse(const PdfOptions& options, bool navigation = false, bool pictures = false);
    ~ExportParse();
    ExportParse(const ExportParse&) = delete;
    ExportParse& operator=(const ExportParse&) = delete;

    // SourceTooLarge past kMaxPackageSourceBytes, Cancelled once options.cancel is set. The text
    // read must live as long as the parse.
    BuildError Read(const std::string& markdown);
    BuildError Read(const Book& book);

    // The options of the build: the caller's, a book's without what books do not take.
    const PdfOptions& Options() const { return bookOptions_ ? *bookOptions_ : options_; }

    // The folder of a book's file (its index in Book::chapters) in the book's, as a URL's path; empty
    // for one right in it.
    std::string LinkFolder(size_t bookIndex) const;

    // By the front matter's language, else by the letters in the text: kana, hangul or Chinese ones alone. Reads the
    // text when it is asked.
    AsianText Asian() const;

    static constexpr uint32_t kNoFile = 0xFFFFFFFFu;

    std::vector<ParsedFile> files;          // the document, or a book's files in order (not its parts)
    std::vector<BookPart> parts;            // a book's parts with a title, in order
    std::vector<ContentsEntry> contents;    // the table of contents' entries, none without one
    std::vector<ContentsEntry> nav;         // with `navigation`: the entries of one in any case
    std::unordered_map<const char*, std::string> numbers;   // --number-headings, by heading text
    DocumentMetadata front;                 // the front matter's (a book's first file's, its title the book's)
    std::string title;                      // front.title, else the first heading, else the file's name; may be empty
    const std::string* documentText = nullptr;   // a document's; null for a book
    const Book* book = nullptr;             // a book's, for links between its files
    std::vector<std::string> bookPaths;     // its files' paths, normalized
    std::vector<uint32_t> sourceOfBookFile; // Book::chapters index -> files index, kNoFile for a part
    bool contentsPage = false;              // the table of contents has a page of its own (a book's --toc)
    bool fromRight = false;                 // its text runs from the right (text_way.h): its language, else its first letter

#ifdef RAYOMD_VIEWER
    // For a viewer's builds (docx.h's BuildDocxEntriesWithSource): whether notes are embedded in the document; its
    // blocks, given away once nothing reads them any more.
    bool EmbedsNotes() const { return embedScope_ != nullptr; }
    std::vector<Block> TakeBlocks() { return std::move(blocks_); }
#endif

private:
    void Number(const std::vector<HeadingNumber>& headingNumbers);
    void Describe(const std::string& fallbackTitle);   // once `files` and `front` are there
    bool Cancelled() const;

    const PdfOptions& options_;
    const bool navigation_;
    DialectScope dialect_;
    KeepSymbolsScope symbols_;
    KeepPicturesScope pictures_;
    EmbedSet embeds_;
    std::unique_ptr<EmbedScope> embedScope_;
    std::unique_ptr<PdfOptions> bookOptions_;
    std::vector<Block> blocks_;
    Footnotes notes_;
    std::vector<std::string> titles_;       // of a book's chapters and parts
    BookFiles bookFiles_;
};

// `path`, normalized, relative to a book's `directory`; it begins with ".." outside of it.
std::string PathInBook(const std::string& path, const std::string& directory);
// `url`, a relative one of a file in `folder`, a URL's path without dots but in front, as it is from
// where that path begins. What would then read as more than a path ("x:y", "//x") begins with "./".
std::string UrlAboveFolder(std::string_view folder, std::string_view url);
// Where a link of a DOCX or ODT to a file beside the Markdown ("notes/a.md#part", "../b.pdf") leads from the
// output, which stands where the document or the book does; `folder` is the linking file's
// (LinkFolder). Empty for what names no such file: "?query", "//host/path", which Windows opens on
// the network, and URLs with a scheme.
std::string FileLink(std::string_view folder, std::string_view url);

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
