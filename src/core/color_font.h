// SPDX-License-Identifier: Apache-2.0

#pragma once

// A font whose glyphs have colours, as emoji fonts do: the layers and paint graphs of COLR with the palette of CPAL, and the
// PNG pictures of CBDT. A paint graph is walked once for whatever draws it: operators of a PDF (emoji_fonts.cpp) or pixels
// (color_tile.h). Fonts are untrusted: every read is checked and what a glyph takes is measured before it is drawn (Look).
// Built at -Os.

#include "../raster/geometry.h"
#include "../raster/path.h"
#include "face_files.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal {

struct PaintColor {
    float red, green, blue, alpha;      // 0 to 1, not premultiplied
};

struct PaintStop {
    float offset;
    PaintColor color;
};

// What fills a shape, in the space of the matrix that comes with it.
struct Brush {
    enum class Kind : uint8_t { Solid, Linear, Radial };
    Kind kind = Kind::Solid;
    PaintColor color{};                 // Solid
    // From the point x0, y0 to x1, y1, or from the circle of radius r0 around the one to that of r1 around the other; the
    // first and the last colour go on beyond them.
    double x0 = 0, y0 = 0, r0 = 0, x1 = 0, y1 = 0, r1 = 0;
    std::vector<PaintStop> stops;       // at least one, ascending
};

enum class PaintBlend : uint8_t { Over, In, SoftLight };

// Where a glyph is drawn. Shapes and brushes come in units of their own, `m` maps them to the glyph's: the font's, y up.
class PaintSink {
public:
    // Until PopClip only what is inside of `path`, and of the clips around it, is painted.
    virtual void PushClip(const RayoMd::Raster::Path& path, const RayoMd::Raster::Matrix& m) = 0;
    virtual void PopClip() = 0;
    virtual void Fill(const Brush& brush, const RayoMd::Raster::Matrix& m) = 0;
    // Two pictures blended into one: what is painted from Begin to Source is below, what then comes to End above.
    virtual void BeginBlend() = 0;
    virtual void BlendSource() = 0;
    virtual void EndBlend(PaintBlend blend) = 0;

protected:
    ~PaintSink() = default;
};

struct EmojiObjects;     // emoji_fonts.cpp

class ColorFont {
public:
    // A glyph as it can be drawn.
    struct Glyph {
        bool drawable = false;          // it has a picture, and one within the limits
        bool inked = false;             // some of it has the colour of the text around it
        float left = 0, bottom = 0, right = 0, top = 0;     // around it, in the font's units
        uint32_t work = 0;              // what measuring it took, and drawing it takes again: about its points and pixels
        std::string_view png;           // of a strike, which fills that box; empty for a painted glyph
        // What emoji_fonts.cpp makes of it once a PDF shows it, under a lock of its own.
        mutable std::shared_ptr<const EmojiObjects> objects;
        std::shared_ptr<const std::string> indexes;         // for Indexes, under the font's lock
    };

    // The font at `path` (UTF-8); null for one that cannot be read, has no colours or may not be embedded (fsType).
    static std::unique_ptr<const ColorFont> Open(const std::string& path);

    uint16_t GlyphOf(uint32_t codePoint) const;     // 0 for a character it lacks
    uint16_t Advance(uint16_t glyph) const;
    int UnitsPerEm() const { return unitsPerEm_; }
    uint16_t GlyphCount() const { return glyphCount_; }
    std::string_view Table(const char* tag) const;

    // Kept for the process, as the font is.
    const Glyph& Look(uint16_t glyph) const;
    // The indexes of a strike that Look has seen (ReadPngIndexes), of the font's first kMaxIndexes; null for others, for a strike
    // of another kind, and once the font was told to let them go (`last`), as a PDF needs a strike once and a page each time.
    std::shared_ptr<const std::string> Indexes(uint16_t glyph, bool last) const;
    // Paints a drawable glyph that has no strike, in text of the colour `ink`.
    void Paint(uint16_t glyph, PaintSink& sink, const PaintColor& ink = { 0, 0, 0, 1 }) const;

private:
    struct Walk;
    ColorFont() = default;
    bool Read(const std::string& path);
    bool PaintGlyph(uint16_t glyph, Walk& walk) const;
    bool PushOutline(unsigned glyph, const RayoMd::Raster::Matrix& m, Walk& walk) const;
    bool PaintAt(size_t at, const RayoMd::Raster::Matrix& m, int depth, Walk& walk) const;
    size_t BasePaint(uint16_t glyph) const;
    PaintColor ColorOf(unsigned entry, double alpha, Walk& walk) const;
    bool ReadStops(size_t line, bool varies, Brush& brush, Walk& walk) const;
    bool FindStrike(uint16_t glyph, Glyph& found) const;

    std::unique_ptr<FaceFile> file_;
    std::string_view colr_, cpal_, cmap_, hmtx_, cblc_, cbdt_;
    size_t strike_ = 0;                 // CBLC's record of the largest pictures; 0 for none
    int unitsPerEm_ = 0;
    uint16_t glyphCount_ = 0;
    uint16_t advances_ = 0;
    static constexpr size_t kMaxIndexes = 256;
    mutable std::mutex mutex_;
    mutable std::unordered_map<uint16_t, Glyph> looked_;
};

} // namespace TinyPdf::Internal
