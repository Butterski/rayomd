// SPDX-License-Identifier: Apache-2.0
// A drawing kept as the calls that make it (Canvas::Record), to be drawn a band of rows at a time (Canvas::Draw):
// then a page is painted, compared and compressed in a piece of memory that stays in the cache.
#pragma once

#include "geometry.h"
#include "path.h"
#include "raster.h"

#include <cstddef>
#include <climits>
#include <cstdint>
#include <vector>

namespace RayoMd::Raster {

// A letter's mask (glyph_masks.h) where it is drawn: `height` rows of `width` bytes of coverage, each filled up
// with zeros to a multiple of 16, the first pixel at (x, y).
struct MaskPlace {
    const uint8_t* alpha;
    int16_t x, y;
    uint16_t width, height;

    RectI Rect() const { return {x, y, x + width, y + height}; }
    int Stride() const { return (width + 15) & ~15; }
};

class DisplayList {
public:
    void Clear() {
        calls_.clear();
        groups_.clear();
        masks_.clear();
        rects_.clear();
        shapeCount_ = 0;
        whole_ = true;
    }
    // Whether all that was drawn is here: solid fills, strokes, masks and clips are kept, an image or a gradient is not.
    bool Whole() const { return whole_; }
    // Lets it be drawn otherwise.
    void Fail() { whole_ = false; }
    // Whether anything may be drawn on rows [y0, y1).
    bool Touches(int y0, int y1) const;
    // Forgets the drawing, and room for one of more than about `bytes`.
    void Trim(size_t bytes);

private:
    friend class Canvas;

    enum class Kind : uint8_t { Masks, Path, ClipRect, ClipPath, PopClip };
    struct Call {
        Kind kind;
        FillRule rule;
        uint32_t color;
        int y0, y1;        // the rows of masks or a path
        size_t first;      // the index of its first mask, its shape or its rectangle
        size_t count;      // of masks

        bool Draws() const { return kind <= Kind::Path; }
        bool Touches(int from, int to) const { return y0 < to && y1 > from; }
    };
    // kGroup calls and the rows they draw on: most of a page's are not a band's.
    static constexpr size_t kGroup = 32;
    struct Group {
        int y0 = INT32_MAX, y1 = INT32_MIN;
        bool clips = false;
    };
    struct Shape {
        Path path;
        Matrix matrix;
    };

    void AddMasks(const MaskPlace* places, size_t count, uint32_t color, const RectI& clip);
    void AddPath(Kind kind, const Path& path, const Matrix& m, FillRule rule, uint32_t color, int y0, int y1);
    void Add(const Call& call);
    void Note(const Call& call);
    // Calls `fn` for the calls that draw on rows [y0, y1) and for every clip, in order.
    template <typename Fn>
    void ForEach(int y0, int y1, const Fn& fn) const {
        for (size_t group = 0; group < groups_.size(); group++) {
            if (!groups_[group].clips && (groups_[group].y0 >= y1 || groups_[group].y1 <= y0)) continue;
            const size_t end = group + 1 < groups_.size() ? (group + 1) * kGroup : calls_.size();
            for (size_t index = group * kGroup; index < end; index++) {
                const Call& call = calls_[index];
                if (!call.Draws() || call.Touches(y0, y1)) fn(call);
            }
        }
    }

    std::vector<Call> calls_;
    std::vector<Group> groups_;
    std::vector<MaskPlace> masks_;
    std::vector<RectI> rects_;
    std::vector<Shape> shapes_;   // shapeCount_ of them in use, the others' room kept
    size_t shapeCount_ = 0;
    bool whole_ = true;
};

} // namespace RayoMd::Raster
