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
// master's (pptx.cpp).
void BeginSlide(std::string& xml, uint32_t background, uint32_t masterBackground);

// A slide as the package has it.
struct SlidePart {
    std::string xml;              // the part, up to its last shape
    Relationships relationships;  // rId1, ...: links, slides, media; its layout's is the package's
    uint32_t masterBackground = 0xFFFFFF;   // given
    bool content = false;         // it has a title or a text placeholder: the layout "Title and Content"
};

// What the cells of a table have in common, a table style of the package (ppt/tableStyles.xml).
constexpr uint32_t kNoFill = 0xFFFFFFFFu;
struct TableStyle {
    long long line;               // the borders' width in EMU
    uint32_t border;
    uint32_t header;              // the first row's fill, or kNoFill
};
// The id of table style `style`, a GUID: decimal digits are hexadecimal ones too.
void AppendTableStyleId(std::string& out, size_t style);

// Writes the slides of a build from the deck's geometry and a parse of its text.
class SlideWriter {
public:
    // `pictureOptions`: what images and diagrams are made with.
    SlideWriter(const PdfOptions& options, const PdfOptions& pictureOptions, Deck& deck, const std::vector<Block>& blocks,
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
