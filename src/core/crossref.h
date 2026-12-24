// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "markdown_parser.h"
#include "rayomd/tiny_pdf.h"

#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// Numbered figures, tables, equations, listings and sections and the references to them, in the
// syntax of pandoc-crossref: "{#fig:x}" after an image, a caption's or a display formula's end names it,
// "@fig:x" or "[@fig:x; @tbl:y]" refers to it.

// Block::number of the anchors CrossReference puts before what is named: what follows begins on the anchor's
// page, and a picture, table or listing stays with its caption. Other anchors have 0.
constexpr int kCaptionedAnchor = 1, kNamedAnchor = 2;

// Whether `blocks`, the parse of `markdown`, name one: without, a document has nothing to number and
// nothing changes. Looks at the ends of texts only, not through the source.
bool NamesCrossReferences(const std::vector<Block>& blocks, std::string_view markdown);

// Where the name "{#sec:x}" that ends a heading's Markdown begins, or npos; not one in code or with an escape.
size_t SectionName(std::string_view markdown);
inline bool NamesSection(std::string_view markdown) { return SectionName(markdown) != std::string_view::npos; }
// Block::task that the pass gives a heading whose name leaves it out of the count ("{#sec:x .unnumbered}", or "-"), for
// NumberHeadings.
constexpr uint8_t kUnnumbered = 2;

// Numbers what `blocks` (ParseMarkdown's) name, puts captions and anchors there and writes the
// references, in the notes too, as links. `markdown` is what was parsed (front matter, info strings);
// `utf8`: the blocks hold UTF-8, not WinAnsi bytes. After BreakBeforeHeadings, before PlaceContents.
void CrossReference(std::vector<Block>& blocks, Footnotes& notes, std::string_view markdown, bool utf8, const PdfOptions& options);

// The same of a deck's slides, before DivideDeck: `text` was parsed, `markdown` has the front matter.
void CrossReferenceSlides(std::vector<Block>& blocks, Footnotes& notes, std::string_view text, std::string_view markdown,
    const PdfOptions& options);

// The same of a book's files as one document: numbered through, with links from file to file. `texts`
// and `titles` as ParseBookFiles has them.
void CrossReferenceBook(const std::vector<BookChapter>& chapters, const std::vector<std::string>* texts,
    const std::vector<std::string>& titles, std::vector<std::vector<Block>>& blocks, std::vector<Footnotes>& notes, bool utf8,
    const PdfOptions& options);

} // namespace TinyPdf::Internal
