// SPDX-License-Identifier: Apache-2.0

#pragma once

// The shapes of a PPTX's slides: what pptx.cpp (the build and the package's parts) and pptx_shapes.cpp
// share. Not part of any interface beyond those two units. Contract: docs/development/native_pptx.md.

#include "rayomd/tiny_pdf.h"
#include "deck.h"
#include "deck_looks.h"
#include "markdown_parser.h"
#include "opc.h"
#include "picture_store.h"
#include "slides.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace TinyPdf::Internal::Pptx {

// The hundredths of a point of a text size, as DrawingML has them.
int TextSize(double points);
void AppendEmu(std::string& out, double points);

// The start of a slide's part, up to its shapes, in `xml`: with a background of its own when that is not its
// master's (pptx.cpp). Returns how many bytes of it are KnownPart::PptxSlide: all, or none with a background.
size_t BeginSlide(std::string& xml, const DeckColors& colors, uint32_t masterBackground);

// A slide as the package has it.
struct SlidePart {
    std::string xml;              // the part, up to its last shape
    Relationships relationships;  // rId1, ...: links, slides, media; its layout's is the package's
    uint32_t masterBackground = 0xFFFFFF;   // given
    size_t start = 0;             // BeginSlide's
    bool content = false;         // it has a title or a text placeholder: the layout "Title and Content"
};

// What the cells of a table have in common, a table style of the package (ppt/tableStyles.xml).
constexpr uint32_t kNoFill = 0xFFFFFFFFu;
struct TableStyle {
    long long line = 0;           // the borders' width in EMU, and that of the one below the first row
    long long headLine = 0;
    uint32_t border = 0;
    uint32_t header = kNoFill;    // the first row's fill, or kNoFill
    uint32_t stripe = kNoFill;    // that of every second row below it: the first, or with `stripes` 2 the second
    uint8_t stripes = 0;
    bool grid = true;             // borders around every cell, else below rows, with `lastLine` the last too
    bool lastLine = true;

    bool operator==(const TableStyle& other) const {
        return line == other.line && headLine == other.headLine && border == other.border && header == other.header && stripe == other.stripe &&
            stripes == other.stripes && grid == other.grid && lastLine == other.lastLine;
    }
};
// The id of table style `style`, a GUID: decimal digits are hexadecimal ones too.
void AppendTableStyleId(std::string& out, size_t style);

// Writes the slides of a build from the deck's geometry and a parse of its text.
class SlideWriter {
public:
    SlideWriter(const PdfOptions& options, Deck& deck, const std::vector<Block>& blocks,
        const Footnotes& notes, const DeckGeometry& geometry);
    ~SlideWriter();
    SlideWriter(const SlideWriter&) = delete;
    SlideWriter& operator=(const SlideWriter&) = delete;

    void Write(size_t slide, SlidePart& part);
    // Whether writing stopped: cancelled, or past kMaxOutputBytes.
    bool Cancelled() const;
    bool TooLarge() const;

    PictureStore pictures;        // ppt/media/imageN.ext
    std::vector<TableStyle> tableStyles;   // those of the slides written so far

private:
    class Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace TinyPdf::Internal::Pptx
