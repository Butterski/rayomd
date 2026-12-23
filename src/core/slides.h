// SPDX-License-Identifier: Apache-2.0

#pragma once

// A deck's slides (deck.h) laid out and drawn, for the PDF's builders and PNG pages, or laid out alone for a
// PPTX (contract: docs/development/native_slides.md): each slide's columns through SlideFlow (slide_flow.h) in
// its theme's look, smaller where they hold more than fits, with its background, pictures, header, footer
// and number. One copy for both builders, which give their fonts and pictures through SlideHost. Built at
// -Os, out of tiny_pdf.cpp's inlining budget.

#include "deck.h"
#include "page_notes.h"
#include "slide_flow.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// Where a block of a slide stands, in points from the slide's top left corner: one for each image of
// a row, in order. `block` is its index in the parse, or that many blocks and the index of a footnote.
struct PlacedBlock {
    uint32_t block;
    uint8_t column;      // among the slide's, in the order SlideSlot has them
    bool picture;        // an image or a diagram, drawn; else text, also what stands for one
    bool nested;         // inside of the block before it that is not: what an item, a quote or a footnote holds besides
                         // text (FlowPlace)
    bool lead;           // the paragraph after a title, set as SlideFrame::lead
    float x;
    float top;
    float width;
    float bottom;
    float scale;         // the points of a pixel of the theme's (DeckStyle), of a block of code perhaps fewer
    float size;          // a heading's text size in points; of a block of code the points of a pixel of its edges
    uint32_t table;      // a table's number in DeckGeometry::tables
    uint32_t rgb;        // of a nested block's text
    uint32_t inside;     // how many of the nested ones after it are in it
    const Block* inner;  // a nested block, one of DeckGeometry::blocks' or notes'
    FlowHold hold;       // while its column is laid out
};

// A slide's header and footer in the lines they take (EdgeLine).
struct SlideEdges {
    std::vector<std::string> header, footer;
};

// The blocks of each slide, for a PPTX: then no PDF is made of the layout.
struct DeckGeometry {
    std::vector<std::vector<PlacedBlock>> slides;
    std::vector<SlideEdges> edges;
    std::vector<SlideTable> tables;
    // Appends a formula as plain text, which the PPTX shows where a program knows no other (AppendPlainMath): tables have
    // room for it.
    void (*plainMath)(std::string& out, std::string_view tex) = nullptr;
    // The deck's parse, which the PPTX is made of and `block` counts in.
    std::vector<Block> blocks;
    Footnotes notes;
};

} // namespace TinyPdf::Internal

namespace TinyPdf {

// What RenderDeck asks a builder for (SlideHost::call); false where it could not. Logo: the theme's.
enum class SlideCall : uint8_t { NewPage, Picture, Diagram, Vector, Logo };

// A picture by its source, a diagram's or an SVG's text.
struct SlidePicture {
    std::string_view text;                              // Diagram, Vector
    const std::string* path = nullptr;                  // Picture
    const Internal::ImageSource* source = nullptr;
    const PdfTheme::Palette* palette = nullptr;         // Diagram: its colours
    Internal::SlideImage image;
};

// The builder as RenderDeck sees it (tiny_pdf.cpp's DeckLayout fills it): what its renderer has collected so
// far, by reference, and what it does its own way.
struct SlideHost {
    void* renderer;
    std::string& content;
    std::vector<size_t>& pageStarts;
    std::vector<std::vector<LinkRect>>& pageLinks;
    std::vector<HeadingMark>& headings;
    std::vector<HeadingMark>& ids;
    NoteMarks& noteMarks;
    std::vector<SourceBlock>* sourceMap;
    const std::vector<Internal::Block>& blocks;
    const Internal::Footnotes& footnotes;
    Internal::SlideFonts& fonts;
    Internal::MathGlyphUse* glyphs;
    bool (*call)(void* renderer, SlideCall what, SlidePicture* picture);
    int dpi = 0;                           // of the PNG pages the slides become, 0 for a PDF
};

// The slides of `deck` (DivideDeck), each on a page of its own, from the renderer's first; `options` the
// caller's, for the slides' colours, page numbers and a theme's header and footer. With `geometry` only where
// their blocks are, and nothing drawn. True when a formula was drawn.
bool RenderDeck(const SlideHost& host, Internal::Deck& deck, const PdfOptions& options, Internal::DeckGeometry* geometry);

// `markdown` read as a deck into `deck` and laid out as BuildPdf lays its slides out, for `geometry`
// alone: no PDF is made and images are not decoded. Text that Arial has at Helvetica's widths is measured
// so; `pages` are the slides. Defined in tiny_pdf.cpp.
BuildResult LayOutDeck(const std::string& markdown, const PdfOptions& options, Internal::Deck& deck, Internal::DeckGeometry& geometry);

} // namespace TinyPdf
