// SPDX-License-Identifier: Apache-2.0

#pragma once

// The looks of slides: Marp's built-in themes (default, gaia, uncover) and Slidev's (default,
// seriph): how each sets its text, lists, quotes, code and tables (DeckStyle, read off the tools' own
// style sheets), the geometry of a slide and its colours, and what the PDF's and the PPTX's slides ask
// of them. Built at -Os.

#include "deck.h"
#include "style_colors.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// What a theme has a space above and below for.
enum BlockKind : uint8_t { kHeadingKind, kTextKind, kListKind, kCodeKind, kTableKind, kQuoteKind, kFormulaKind, kPictureKind, kRuleKind, kBlockKinds };
BlockKind KindOf(const Block& block);

// A theme's type and spaces in CSS pixels of its slide, 1280 of them wide for Marp and 980 for Slidev;
// where it says "share", of the text's size.
struct DeckStyle {
    enum class Quote : uint8_t { Bar, Marks, Box };   // a bar beside it, marks at both ends, a tile
    enum class Grid : uint8_t { All, Rows };          // a table's lines: around each cell, or below rows

    float text, line, itemLine;                       // the text's size, the height of its lines and of a list's
    float letters;                                    // the space the theme adds to each letter
    float headings[6], headingLines[6], headingLetters[6];
    float headingAbove[6], headingBelow[6];
    float above[kBlockKinds], below[kBlockKinds];     // headings have their own
    bool bold;                                        // headings are
    bool outerSpace;                                  // the first block's space above and the last's below count

    float indent;                                     // of a list's text, a level; 0: a list without markers
    float markerGap;                                  // more room between the marker and the text
    float itemGap, nestedGap;                         // between items, and above a list in an item
    bool squares;                                     // bullets are squares, else a disc, a ring, then squares

    float codeSize, codePadX, codePadY, codeMargin, codeRadius;   // code in text: shares of its size; the radius in pixels
    bool codeWhole;                                               // it is not broken at its blanks
    float headingCode;                                            // its size in a heading, likewise a share
    float block, blockLine, blockPadX, blockPadY, blockRadius, blockBorder;   // blocks of code

    Quote quote;
    float quoteSize, quoteLine, quotePadX, quotePadY; // the size a share
    float quoteBar, quoteMark;                        // the bar's width, the marks' size

    Grid grid;
    float cellPadX, cellPadY, gridLine, headLine;     // the lines' width, that below the head
    uint8_t stripes;                                  // 0 none, 1 the first, third, ... row below the head, 2 the second, ...
    bool boldHead, middleHead, middleCells;           // the head bold; its text, the other cells' in the middle unless aligned
    bool wideTables;                                  // as wide as the column, else as their cells; then in the middle where text is
    bool lastLine;                                    // a line below the last row too

    float rule;                                       // a rule's height
    bool dashedLinks;                                 // links are lines of dashes under the text, not a colour
    bool serif;
};
// Formulas to the text around them: their letters are as high as Helvetica's then.
constexpr double kSlideMathSize = 1.16;
// Footnotes at the foot of a slide, and the numbers that refer to them, <sup> and <sub>: shares of the text.
constexpr double kSlideNoteSize = 0.85;
constexpr double kSlideScriptSize = 0.7;
constexpr double kSlideScriptRise = 0.36;
constexpr double kSlideScriptDrop = 0.18;

// The baseline of text of `size` in a line `line` high, below the line's top: as browsers place Arial.
constexpr double LineBaseline(double line, double size) {
    return line * 0.5 + 0.3465 * size;
}

// The space between `block` and the one before it in the same column, item or quote, in pixels.
double SpaceBetween(const DeckStyle& style, const Block& before, const Block& block);
// Below the last block of an item, before the next item's own space.
double SpaceBelow(const DeckStyle& style, const Block& block);
double SpaceAbove(const DeckStyle& style, const Block& block);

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
    double letters = 0.0;      // the space added to each letter
    uint8_t align = 1;
    uint32_t rgb = 0;
    double pitch = 0.0;        // how far below one another its lines stand, where it may have two (the first line's
                               // `baseline`), as the header and footer of Marp's default and uncover do
};
constexpr int kEdgeLines = 2;
// Line `line` of the `lines` that the header or footer `text` takes; a footer's go up from its place.
SlideText EdgeLine(const SlideText& text, const std::vector<std::string>& lines, size_t line, bool footer);

// The paragraph after a title of Slidev's, which its themes set apart.
struct SlideLead {
    bool shown = false;
    bool bold = false;
    float size = 0.0f, line = 0.0f, above = 0.0f;   // pixels
};

// Where the parts of a slide are and how large its text is, in points; the style's lengths times
// `pixel` are points.
struct SlideFrame {
    const DeckStyle* style = nullptr;
    double pixel = 1.0;
    std::vector<SlideRect> pictures;   // of slide.pictures, or of slide.link
    double most = 0.0;                 // the height that text of the theme's size may take, more than main's perhaps
    SlideRect main;                    // the content box: the whole of it, or with `columns` that of the two
    SlideRect left;
    SlideRect right;
    bool columns = false;              // Left and Right stand side by side
    bool stacked = false;              // Main above the columns, Bottom at the foot (TwoColsHeader)
    float title = 0.0f;                // a level 1 heading's size and line, in pixels: a layout's or the style's
    float titleLine = 0.0f;
    bool boldTitle = false;            // level 1 headings are bold; others as the style says
    SlideLead lead;
    bool wrap = false;                 // the content is as wide as its widest line, and that is centred
    uint8_t align = 1;                 // of text without one of its own
    bool middle = false;               // centred down, else from the top
    double corner = 0.0;               // the side of the triangle in the bottom right corner, behind the number
    SlideText header;
    SlideText footer;
    SlideText number;

    double HeadingSize(int level) const { return level <= 1 ? title : style->headings[level < 6 ? level - 1 : 5]; }
    double HeadingLine(int level) const { return level <= 1 ? titleLine : style->headingLines[level < 6 ? level - 1 : 5]; }
    bool HeadingBold(int level) const { return level <= 1 ? boldTitle : style->bold; }
};

struct DeckColors {
    Colors roles;
    uint32_t background = 0xFFFFFF;
    uint32_t gradient[2] = {};         // gaia's ground: towards the first colour halfway, then from `background` to the second
    bool hasGradient = false;
    uint32_t title = 0;                // headings of level 1
    uint32_t small = 0;                // and of level 6
    uint32_t number = 0;
    uint32_t lead = 0;                 // SlideLead's
    uint32_t corner = 0;
    uint32_t head = 0;                 // a table's first row, its text, its striped rows and lines
    uint32_t headText = 0;
    uint32_t stripe = 0;
    uint32_t grid = 0;
    uint32_t blockBorder = 0;
    bool plainLinks = false;           // links have the colour of the text around them
    bool dark = false;                 // the ground is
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

// The colours a diagram is drawn in on a slide of `colors`: a company theme's `palette`, unless the
// slide's ground is dark, which then has colours of its own for them.
void DiagramPalette(const DeckColors& colors, PdfTheme::Palette& palette);

// Whether the deck begins with a slide that is its title, for which it needs no cover: of a title's
// layout, or a level 1 heading with no more than two paragraphs or pictures. After DivideDeck.
bool HasTitleSlide(const Deck& deck, const std::vector<Block>& blocks);

// A company theme's header and footer (PdfTheme) on slide `index`, where the deck sets none of its own: at
// most three lines of each edge. None on the title slide and where `paginate` is skipped. `text` holds the lines'
// text; a line that is "{logo}" is the theme's logo.
void ThemeEdges(const Deck& deck, size_t index, const PdfOptions& options, const SlideFrame& frame, const DeckColors& colors,
    std::vector<std::string>& text, std::vector<SlideText>& lines);
constexpr std::string_view kThemeLogo = "{logo}";
constexpr double kThemeLogoHeight = 20.0;

// The film over a cover's pictures: black, this opaque at its top and foot.
constexpr double kShadeTop = 0.333;
constexpr double kShadeFoot = 0.533;

// A quote mark (DeckStyle::Quote::Marks) as a path of SVG's commands M, L, C and Z, a point for each that
// ends in one and three for a C, in a box `width` by `height`, y down. The one that ends a quote is it
// turned upside down.
struct QuoteMark {
    const char* commands;
    const float (*points)[2];
    float width, height;
};
const QuoteMark& QuoteMarkOf(DeckTheme theme);
// The mark's place at the start of a quote: from its left and top, and its width, in pixels.
SlideRect QuoteMarkPlace(DeckTheme theme);

} // namespace TinyPdf::Internal
