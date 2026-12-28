// SPDX-License-Identifier: Apache-2.0

#pragma once

// The table of contents: where a document has it, and the headings it lists. The page numbers are
// known only once the pages are, so the renderers lay out the entries in the flow of the text and
// the builder adds the numbers to the table's pages afterwards. Built at -Os: once per document.

#include "markdown_parser.h"

#include <string>
#include <vector>

namespace TinyPdf::Internal {

// A heading the table lists: its level below the table's top (1 for the top), its text
// without footnote references, and the text of the heading's block, by whose address the renderers'
// heading marks find it. With `math` the block's text has marks of formulas or references
// (Block::hasMath); the formulas' are in `text` too.
struct ContentsEntry {
    int level = 1;
    std::string text;
    const char* heading = nullptr;
    bool math = false;
};

// Makes the first paragraph "[TOC]" or "[[_TOC_]]", in any case, of the document's top level its
// table of contents (BlockType::Contents), and later ones Contents blocks the renderers do not draw:
// one table, as on GitLab and Azure DevOps. With `insert` and no such paragraph, the table goes
// first, or after the title heading. Returns the table's entries, none for a document without one:
// the headings of the top level of them and `depth` - 1 levels below it (`depth` taken as 1 to 6).
// The first heading of a document whose only level-1 heading it is, is its title, which the table
// leaves out, as it does a heading of footnote references alone.
std::vector<ContentsEntry> PlaceContents(std::vector<Block>& blocks, bool insert, int depth);

// The entries PlaceContents would list for `blocks`, whether or not the document asks for a
// table, changing nothing: an EPUB's navigation document.
std::vector<ContentsEntry> ListContents(const std::vector<Block>& blocks, int depth);

// A book's file (BuildBookPdf): makes its marker paragraphs Contents blocks, which draw the book's
// table where the first of the book is reached; returns whether it has one.
bool MarkContents(std::vector<Block>& blocks);

// Whether a file's first heading on its top level is of level 1, its title (ParseBook).
bool BeginsWithTitle(const std::vector<Block>& blocks);

// --page-break-before (PdfOptions::pageBreakBeforeLevel): a PageBreak block before each heading of
// the top level whose level is `level` or less, and before the Anchor blocks right in front of it,
// which mark where the heading starts. The renderers break only a page with something on it, so
// one before the first heading draws nothing. Called before PlaceContents, which finds headings
// by their text's address.
void BreakBeforeHeadings(std::vector<Block>& blocks, int level);

// A file of a book, or a part, as its table of contents lists it (BookContents).
struct BookContentsFile {
    const std::vector<Block>* blocks = nullptr;   // the file's; null for a part
    const std::string* title = nullptr;           // the part's
    int shift = 0;                                // the levels the file's headings move down in the book
};

// The table of contents of a book: each part's title and the files' headings of their top level,
// as many levels down as the bookmarks have them; `depth` levels from the top one (taken as 1 to 6).
std::vector<ContentsEntry> BookContents(const std::vector<BookContentsFile>& files, int depth);

// --number-headings (PdfOptions::numberHeadings): a heading's number, "2" or "2.1", and the text
// of the heading's block, by whose address the renderers find it, as they find a table's entries.
struct HeadingNumber {
    const char* heading = nullptr;
    std::string number;
};

// The numbers of the headings of a document's top level, in its order: from the top level of the
// headings a table of contents lists (the title, a document's only level-1 heading when it comes
// first, headings of footnote references alone, and those named "{#sec:x .unnumbered}" have none), `depth` levels deep (taken as 1 to
// 6), each level counted within the one above; a level skipped shows 0 ("1.0.1"), as LaTeX
// numbers sections.
std::vector<HeadingNumber> NumberHeadings(const std::vector<Block>& blocks, int depth);

// The same for a book: its files' headings in order, at their levels in the book, counted across
// the files; parts have none.
std::vector<HeadingNumber> NumberBookHeadings(const std::vector<BookContentsFile>& files, int depth);

// Puts each entry's heading number, and a space, before its text.
void NumberContents(std::vector<ContentsEntry>& entries, const std::vector<HeadingNumber>& numbers);

} // namespace TinyPdf::Internal
