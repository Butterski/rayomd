// SPDX-License-Identifier: Apache-2.0
// TrueType fonts (sfnt with glyf outlines), alone or the faces of a collection (ttcf): the table
// directory and the tables drawing text needs (from rayomd-gui's text/sfnt.h, without its CFF
// outlines and name tables). Every offset is checked against its table: font files are untrusted.
#pragma once

#include "geometry.h"
#include "path.h"

#include <cstddef>
#include <cstdint>

namespace RayoMd::Raster {

// At most this many faces of a collection are read.
inline constexpr uint32_t kMaxCollectionFaces = 64;

struct TableSpan {
    uint32_t offset = 0;
    uint32_t length = 0;
};

class FontFace {
public:
    // Reads face `faceIndex` of the sfnt or collection in `data`; the bytes must stay alive and
    // unchanged while the face is used, copies of it included. Needs head, maxp, glyf and loca;
    // hhea/hmtx and cmap are optional. False for a face with PostScript outlines.
    bool Open(const uint8_t* data, size_t size, uint32_t faceIndex = 0);
    bool IsOpen() const { return data_ != nullptr; }

    uint16_t UnitsPerEm() const { return unitsPerEm_; }
    uint16_t GlyphCount() const { return glyphCount_; }

    // The glyph cmap maps `codePoint` to, or 0. The subtable is the first of (3,10), (0,4),
    // (0,6), (3,1), (0,3) that is format 4 or 12.
    uint16_t GlyphForCodePoint(uint32_t codePoint) const;
    // hmtx's advance width (the last long metric for glyphs past numberOfHMetrics), 0 without.
    uint16_t AdvanceWidth(uint16_t glyph) const;

    const uint8_t* Data() const { return data_; }
    size_t Size() const { return size_; }
    TableSpan Glyf() const { return glyf_; }
    TableSpan Loca() const { return loca_; }
    bool LongLoca() const { return longLoca_; }

private:
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    uint16_t unitsPerEm_ = 0;
    uint16_t glyphCount_ = 0;
    bool longLoca_ = false;
    uint16_t hMetrics_ = 0;
    TableSpan hmtx_;
    TableSpan glyf_;
    TableSpan loca_;
    uint16_t cmapFormat_ = 0;     // 4, 12, or 0 when there is no usable subtable
    uint32_t cmapOffset_ = 0;     // of the subtable, in data_
    uint32_t cmapEnd_ = 0;        // the end of what the subtable may read
    uint32_t cmapCount_ = 0;      // format 4: segCount; format 12: numGroups
};

// The glyph's outline in font units, y up, into `out` (cleared first): contours of quadratics
// with the implicit on-curve midpoints; composites with offsets, scales and 2x2 transforms,
// nested at most 8 deep (point-matched components are skipped). An empty glyph is an empty path
// and true; a malformed one false, with `out` empty. With `m` the points it maps font units to.
bool GlyphOutline(const FontFace& face, uint16_t glyph, Path& out, const Matrix& m = Matrix());
// The same behind what `out` has; on false perhaps with a part of it.
bool AddGlyphOutline(const FontFace& face, uint16_t glyph, Path& out, const Matrix& m);

} // namespace RayoMd::Raster
