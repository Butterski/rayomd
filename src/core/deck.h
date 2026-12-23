// SPDX-License-Identifier: Apache-2.0

#pragma once

// Slide decks written in Marp's or in Slidev's Markdown (contract: docs/development/native_slides.md).
// ReadDeck passes over the source once: it gives the Markdown to parse and keeps, by line, what the
// parser would drop (separators, directives, backgrounds, slots, notes); after the parse DivideDeck
// tells which blocks stand on which slide. One parse serves the whole deck, so link definitions and
// footnotes work across slides. Every search ahead is bounded or remembered: time stays linear in any
// input. Built at -Os: once per build of a deck.

#include "rayomd/tiny_pdf.h"
#include "footnotes.h"
#include "front_matter.h"
#include "markdown_parser.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace TinyPdf::Internal {

enum class DeckTheme : uint8_t { MarpDefault, MarpGaia, MarpUncover, SlidevDefault, SlidevSeriph };
// The colours of a slide: its theme's, Marp's `invert` class and Slidev's dark schema, gaia's class `gaia`.
enum class DeckLook : uint8_t { Normal, Invert, Gaia };
enum class SlideLayout : uint8_t {
    Default, Lead, Center, Cover, Intro, Section, Statement, Fact, Quote, End, None,
    TwoCols, TwoColsHeader, Image, ImageLeft, ImageRight,
};
enum class SlideSlot : uint8_t { Main, Left, Right, Bottom };

// A picture behind a slide or beside its text. Its source is shared by the slides that show it.
struct DeckPicture {
    enum class Fit : uint8_t { Cover, Contain, Size };
    std::shared_ptr<const std::string> src;
    Fit fit = Fit::Cover;
    // Size: its width and height in CSS pixels, or below 0 as a share of its area's (-0.5: half of it);
    // 0 for what the other gives, both 0 for its own size.
    float width = 0.0f;
    float height = 0.0f;
};

// Blocks of the parse, [first, last), in a part of the slide. A slot may have several, in order.
struct SlideColumn {
    SlideSlot slot = SlideSlot::Main;
    uint32_t first = 0;
    uint32_t last = 0;
};

struct Slide {
    uint32_t line = 0;               // the first line of Deck::text that is its own
    SlideLayout layout = SlideLayout::Default;
    DeckLook look = DeckLook::Normal;
    uint8_t align = 0;               // as Block::align: 0 the layout's, 1 left, 2 centred, 3 right
    uint8_t side = 0;                // the pictures': 0 the whole slide, 1 left, 2 right, with `share` of its width
    bool vertical = false;           // the pictures one below the other, not side by side
    bool shade = false;              // a dark film over the pictures
    bool light = false;              // the text white on the pictures
    bool skipped = false;            // Marp's "paginate: skip": no theme's header and footer either
    bool pictureShown = false;       // set by the layout: one of the pictures could be shown
    float share = 0.5f;
    float zoom = 1.0f;
    int32_t background = -1;         // 0xRRGGBB, or -1 for the look's
    int32_t color = -1;
    uint32_t number = 0;             // the page number shown, 0 for none
    std::vector<DeckPicture> pictures;
    std::string link;                // an embedded page's address, shown where its picture would be
    std::string header;              // plain UTF-8, as `footer` and `notes`
    std::string footer;
    std::string notes;
    std::vector<SlideColumn> columns;
};

// What a Marp comment or the front matter sets from a line on (or, `spot`, on its slide only).
struct DeckDirective {
    enum class Key : uint8_t { Paginate, Header, Footer, Class, BackgroundColor, BackgroundImage, BackgroundSize, Color };
    uint32_t line = 0;
    Key key = Key::Paginate;
    bool spot = false;
    std::string value;
    // What `value` says, read once for all the slides it holds for.
    int32_t color = -1;                              // Color, BackgroundColor: 0xRRGGBB, -1 for none
    std::shared_ptr<const std::string> url = {};     // BackgroundImage's, null for none
    DeckLook look = DeckLook::Normal;                // Class
    bool lead = false;
};

struct Deck {
    SlideSyntax syntax = SlideSyntax::Marp;   // Marp or Slidev
    DeckTheme theme = DeckTheme::MarpDefault;
    DeckLook look = DeckLook::Normal;         // what its front matter sets (class, colorSchema)
    double width = 960.0;                     // a slide's, in points
    double height = 540.0;
    double pixel = 0.75;                      // the points of a CSS pixel
    std::string text;                         // the Markdown to parse
    std::vector<uint32_t> lines;              // the source line of each line of `text`; empty: the same
    std::vector<uint32_t> fitLines;           // the lines of headings as wide as their slide, ascending
    std::string bands;                        // the headers and footers, for the choice of fonts
    DocumentMetadata meta;
    std::vector<Slide> slides;
    std::string title;                        // the front matter's title, else the first heading's text
    bool titled = false;                      // the first slide is the deck's title (HasTitleSlide)
    std::vector<std::string> names;           // "1" to "N", the slides' link targets, which a heading may have too
    std::vector<std::string> anchors;         // "slide.1" to "slide.N", which none can: the targets of links the pass writes

    // What DivideDeck reads, by line of `text`, ascending.
    struct Note {
        uint32_t line;
        std::string text;
    };
    struct Background {
        uint32_t line;
        DeckPicture picture;
        uint8_t side;
        bool vertical;
        float share;
    };
    struct SlotMark {
        uint32_t line;
        SlideSlot slot;
    };
    std::vector<DeckDirective> directives;
    std::vector<Note> notes;
    std::vector<Background> backgrounds;
    std::vector<SlotMark> slots;
    // The sizes of images, as DeckPicture's, by the number their sources end in (deck.cpp's kSizeMark).
    std::vector<std::pair<float, float>> imageSizes;
    uint8_t dividers = 0;                     // Marp's headingDivider: bit N for the headings of level N
    bool plain = false;                       // an ordinary document: one without a break is divided at its headings

    uint32_t SourceLine(uint32_t line) const {
        return lines.empty() ? line : lines[line < lines.size() ? line : lines.size() - 1];
    }
    bool IsFit(uint32_t line) const;
};

// Whether `markdown` begins with a front matter that has "marp: true".
bool HasMarpFrontMatter(std::string_view markdown);
// Whether BuildPdf makes slides of `markdown`: options.slides says so, or, Auto, its front matter does;
// never with pdfua. Inline, as every build asks: a document that begins otherwise is not read.
inline bool BuildsDeck(const std::string& markdown, const PdfOptions& options) {
    if (options.pdfua) return false;
    if (options.slides != SlideSyntax::Auto) return options.slides != SlideSyntax::Off;
    return !markdown.empty() && (markdown[0] == '-' || markdown[0] == '\xEF') && HasMarpFrontMatter(markdown);
}
// Reads the deck in the syntax options.slides names or `markdown` shows; false once options.cancel is
// set. Slidev's `src` slides are read from the folder of options.sourcePath.
bool ReadDeck(const std::string& markdown, const PdfOptions& options, Deck& deck);
// The inline Markdown of a heading's text (Block::text shows none), which DivideDeck keeps in Block::rows where it
// says more than the text.
inline std::string_view HeadingMarkdown(const Block& heading) {
    return heading.rows.empty() ? std::string_view(heading.text) : heading.rows[0][0];
}
// Which of `blocks`, the parse of deck.text with its `notes`, stand on which slide (slides, columns, names), and
// what the pass told of them: images take their sizes, and page breaks inside lists, quotes and footnotes go,
// which would end a slide's page. Under SlideTextScope headings get their plain text here. The blocks at the top level stay where they are; contents, page breaks and
// separators are in no column. May run again, on this parse or another of the same text.
void DivideDeck(Deck& deck, std::vector<Block>& blocks, Footnotes& notes);

} // namespace TinyPdf::Internal
