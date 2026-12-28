// SPDX-License-Identifier: Apache-2.0

#pragma once

// Emoji on PNG pages: the glyphs a PDF has in Type 3 fonts (emoji_fonts.h), drawn as pictures the size they are shown in and
// placed among the page's text. The engine library has DrawColorTile without PNG output too, for a program that shows text
// of its own (rayomd-gui). Built at -Os.

#include "../raster/surface.h"
#include "color_font.h"
#if RAYOMD_FORMAT_PNG
#include "content_painter.h"
#include "emoji.h"
#endif

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal {

#if RAYOMD_EMOJI
// Room for the layers and masks of a tile, kept from one to the next. Between two of them every layer is clear.
struct TileRoom {
    static constexpr size_t kMaxKept = size_t(4) << 16;     // floats of each layer and mask, behind a larger tile

    // How much of each pixel of `box` a path covers, row by row.
    struct Mask {
        RayoMd::Raster::RectI box;
        std::vector<float> cover;

        const float* Row(int y) const { return cover.data() + static_cast<ptrdiff_t>(y - box.y0) * box.Width(); }
    };
    struct Layer {
        std::vector<float> pixels;
        RayoMd::Raster::RectI painted;
    };
    std::vector<Layer> layers;
    std::vector<Mask> masks;
    std::vector<float> area, whole;     // a mask's sums, and a row that covers all
    std::vector<uint16_t> steps;        // a gradient's row
};

// A painted glyph, `scale` pixels for a unit of its font, in a picture whose top left is (left, top) from its origin, down
// positive, in text of the colour `ink`. False for one that is not drawable.
bool DrawColorTile(const ColorFont& font, uint16_t glyph, double scale, double left, double top, TileRoom& room, RayoMd::Raster::Image& tile,
    const PaintColor& ink = { 0, 0, 0, 1 });
// How often to halve a glyph's strike to be shown `width` pixels wide: while it stays at least as large.
int StrikeLevel(const ColorFont& font, uint16_t glyph, double width);
// The strike, halved so often; false for one that cannot be read.
bool ReadStrike(const ColorFont& font, uint16_t glyph, int level, RayoMd::Raster::Image& strike);
#endif

#if RAYOMD_FORMAT_PNG
#if RAYOMD_EMOJI
// Draws the emoji of a build on one thread. Keeps the pictures it made for the next page.
class EmojiTiles {
public:
    explicit EmojiTiles(const EmojiSet* emoji) : emoji_(emoji) {}      // null for a build without

    // The number, from kFirstFont on, of the font named `name`, /E1 and on; 0 for any other.
    int FontNumber(std::string_view name) const;
    static constexpr int kFirstFont = 1000;
    // Tj in such a font.
    void Show(ContentPainter& painter, std::string_view codes);

private:
    using Picture = std::shared_ptr<const RayoMd::Raster::Image>;
    Picture Kept(uint64_t key) const;
    void Keep(uint64_t key, const Picture& picture);
    void Draw(ContentPainter& painter, uint16_t glyph, const RayoMd::Raster::Matrix& place);
    // A glyph's strike to be shown `width` pixels wide; null for one that cannot be read.
    Picture Strike(uint16_t glyph, double width);

    const EmojiSet* const emoji_;
    std::unordered_map<uint64_t, Picture> pictures_;
    size_t pixels_ = 0;                 // of all of them
    TileRoom room_;
    std::unique_ptr<RayoMd::Raster::Canvas> canvas_;    // draws strikes into their tiles
};
#else
struct EmojiTiles {
    explicit EmojiTiles(const EmojiSet*) {}
    static constexpr int FontNumber(std::string_view) { return 0; }
    static constexpr int kFirstFont = 1000;
    static void Show(ContentPainter&, std::string_view) {}
};
#endif
#endif

} // namespace TinyPdf::Internal
