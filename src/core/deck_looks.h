// SPDX-License-Identifier: Apache-2.0

#pragma once

// The looks of slides: Marp's built-in themes (default, gaia, uncover) and Slidev's (default,
// seriph), their type, geometry and colours, and what the PDF's and the PPTX's slides ask of them.
// Built at -Os.

#include "deck.h"
#include "style_colors.h"

#include <cstdint>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// In points from the slide's top left corner.
struct SlideRect {
    double x = 0.0;
    double top = 0.0;
    double width = 0.0;
    double height = 0.0;
};

// A line of a slide's edge. `align` as Block::align: x is its left end (1), middle (2) or right end (3).
struct SlideText {
    std::string_view text;     // empty for none
    double x = 0.0;
    double baseline = 0.0;     // down from the slide's top
    double size = 0.0;
    double width = 0.0;        // the room it has
    uint8_t align = 1;
    uint32_t rgb = 0;
};

// Where the parts of a slide are and how large its text is, in points.
struct SlideFrame {
    std::vector<SlideRect> pictures;   // of slide.pictures, or of slide.link
    SlideRect main;                    // the content box: the whole of it, or with `columns` that of the two
    SlideRect left;
    SlideRect right;
    bool columns = false;              // Left and Right stand side by side
    bool stacked = false;              // Main above the columns, Bottom at the foot (TwoColsHeader)
    double body = 0.0;                 // the text's size
    double headings[7] = {};           // [1] .. [6]
    double headingTop = 0.0;           // the space above and below a heading
    double headingBottom = 0.0;
    bool bold = false;                 // headings are
    bool wrap = false;                 // the content is as wide as its widest line, and that is centred
    uint8_t align = 1;                 // of text without one of its own
    bool middle = false;               // centred down, else from the top
    SlideText header;
    SlideText footer;
    SlideText number;
};

struct DeckColors {
    Colors roles;
    uint32_t background = 0xFFFFFF;
    uint32_t title = 0;                // headings of level 1
    uint32_t number = 0;
};

// The theme's text size, in CSS pixels.
double DeckTextPixels(DeckTheme theme);
SlideFrame FrameOf(const Deck& deck, const Slide& slide, const DeckColors& colors);
// Where a picture of `width` by `height` CSS pixels is in its part of the slide, `area`, by its fit: in the
// middle of it, perhaps larger than it. `pixel`: Deck::pixel.
SlideRect PlacePicture(const DeckPicture& picture, const SlideRect& area, double width, double height, double pixel);
// The slide's colours, with those a company theme (options.theme) sets in the Normal look, and in the
// greys of options.blackText.
DeckColors ColorsOf(const Deck& deck, const Slide& slide, const PdfOptions& options);

// The colours the deck's diagrams are drawn in: a company theme's `palette`, unless the deck's own look
// (Deck::look) is dark, which then has colours of its own for them.
void DiagramPalette(const Deck& deck, PdfTheme::Palette& palette);

} // namespace TinyPdf::Internal
