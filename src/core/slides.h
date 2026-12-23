// SPDX-License-Identifier: Apache-2.0

#pragma once

// A deck's slides (deck.h) drawn by the PDF's renderers (contract: docs/development/native_slides.md).
// A renderer lays out each column in its own units, text of 11.5 points on a page as large as the column
// divided by the slide's scale, under one `cm` that scales it and puts it in its place; its colour
// operands then become the slide's (deck_looks.h, print_colors.h). A slide with more than fits is laid
// out again, smaller. One copy of these steps serves both renderers, which SlideHost shows them as
// NoteHost does the page footnotes' (page_notes.h). Built at -Os, out of tiny_pdf.cpp's inlining budget.

#include "deck.h"
#include "page_notes.h"
#include "theme.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace TinyPdf::Internal {

// Where a block of a slide was drawn, in points from the slide's top left corner: one for each image of
// a row, in order. `block` is its index in the parse, or that many blocks and the index of a footnote.
struct PlacedBlock {
    uint32_t block;
    uint8_t column;      // among the slide's, in the order SlideSlot has them
    bool picture;        // an image or a diagram, drawn; else text, also what stands for one
    bool nested;         // a picture inside of the block before it: a list item's, a quote's, a footnote's
    float x;
    float top;
    float width;
    float bottom;
    float scale;         // the points of the renderers' unit: text is 11.5 of them
    float size;          // a heading's text size in points, 0 for others
};

// The blocks of each slide, for a PPTX: then no PDF is made of the layout.
struct DeckGeometry {
    std::vector<std::vector<PlacedBlock>> slides;
    // The deck's parse, its text as written, which the PPTX is made of and `block` counts in. The layout
    // draws a copy of it in its fonts' encoding: a parse of the transcoded text may differ (U+2212 is '-'
    // there, a list's).
    std::vector<Block> blocks;
    Footnotes notes;
};

} // namespace TinyPdf::Internal

namespace TinyPdf {

// An image among the document's, /Im(index + 1), and its size in pixels.
struct SlideImage {
    int index = -1;
    int width = 0;
    int height = 0;
};

// What RenderDeck asks a renderer to do (SlideHost::call), each with its `data`; false where it could
// not: Block and ImageText (`index` its alignment) take a block, Note the index of a footnote. Measure moves
// `y` as Block does (AlignedParagraph with an alignment in `index`) and draws nothing. Save and Restore take
// back the images, failures and glyph counts of a layout thrown away; between them the columns only get wider.
enum class SlideCall : uint8_t { NewPage, Block, Measure, AlignedParagraph, MathHeading, ImageText, Note, Picture, Diagram, Vector, Save, Restore };

struct SlideParagraph {
    const std::string& text;
    uint8_t align;
};
// A heading with formulas or footnote references.
struct SlideHeading {
    const Internal::Block& block;
    double size;
    std::string_view color;
    bool bold;
    uint8_t align;
};
// An image by its source, in UTF-8.
struct SlidePicture {
    const std::string& path;
    const Internal::ImageSource& source;
    SlideImage image;
    const std::string* name = nullptr;   // a path of the blocks that is to be this image too
};
// A diagram's or an SVG's text (Diagram: as the blocks have it; Vector).
struct SlideDrawing {
    std::string_view text;
    SlideImage image;
};

// The renderer as RenderDeck sees it: the fields both renderers have, by reference, and what each does
// its own way, through `call` (tiny_pdf.cpp's DeckLayout fills it).
struct SlideHost {
    void* renderer;
    double& y;
    double& margin;
    double& textBottom;
    double& bodySize;
    double& lineHeight;
    double& pageW;
    double& pageH;
    double& fitH;
    double& fullH;
    std::string& content;
    std::vector<size_t>& pageStarts;
    std::vector<std::vector<LinkRect>>& pageLinks;
    std::vector<HeadingMark>& headings;
    std::vector<HeadingMark>& ids;
    NoteMarks& noteMarks;
    std::vector<SourceBlock>*& sourceMap;
    std::vector<Internal::Block>& blocks;  // images inside of them get their size on a slide
    Internal::Footnotes& footnotes;
    const Internal::ThemeTextFont& font;   // text of the slide's own, UTF-8
    bool winAnsi;                          // the blocks' text is WinAnsi
    bool trueType;                         // code is as wide as its font's characters, not Courier's
    bool (*call)(void* renderer, SlideCall what, size_t index, void* data);
};

// The slides of `deck` (DivideDeck), each on a page of its own, from the renderer's first; `options` the
// caller's, for the slides' colours and page numbers. With `geometry`, where their blocks are.
void RenderDeck(const SlideHost& host, Internal::Deck& deck, const PdfOptions& options, Internal::DeckGeometry* geometry);

// The parse of a deck that is laid out for its geometry as the layout draws it: with `latin` in WinAnsi, a
// character without a code there as its base letter, a lookalike or '?'.
void CopyDeck(const Internal::DeckGeometry& parsed, bool latin, std::vector<Internal::Block>& blocks, Internal::Footnotes& notes);

// `markdown` read as a deck into `deck` and laid out as BuildPdf lays its slides out, for `geometry`
// alone: no PDF is made and images are not decoded. Text that Arial has at Helvetica's widths is measured
// so; `pages` are the slides. Defined in tiny_pdf.cpp.
BuildResult LayOutDeck(const std::string& markdown, const PdfOptions& options, Internal::Deck& deck, Internal::DeckGeometry& geometry);

} // namespace TinyPdf
