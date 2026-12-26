// SPDX-License-Identifier: Apache-2.0
// A drawing kept as the calls that make it (Canvas::Record), to be drawn a band of rows at a time (Canvas::Draw):
// then a page is painted, compared and compressed in a piece of memory that stays in the cache.
#pragma once

#include "geometry.h"
#include "path.h"
#include "raster.h"
#include "surface.h"

#include <cstddef>
#include <climits>
#include <cstdint>
#include <memory>
#include <vector>

namespace RayoMd::Raster {

// A letter's mask (glyph_masks.h) where it is drawn: `height` rows of `width` bytes of coverage, each filled up
// with zeros to a multiple of 16, the first pixel at (x, y). Masks of one `id` are alike, wherever they are kept.
struct MaskPlace {
    const uint8_t* alpha;
    uint64_t id;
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
        pictures_.clear();
        shapeCount_ = 0;
        whole_ = grey_ = true;
        // A page of text at once: room that is not used costs nothing, growing into it copies.
        calls_.reserve(256);
        masks_.reserve(8192);
    }
    // Whether all that was drawn is here: solid fills, strokes, masks, clips and images it can share are kept, a gradient is
    // not, nor more than kMaxKept of masks or of calls: what a list takes stays small beside a page's pixels.
    static constexpr size_t kMaxKept = size_t(1) << 20;
    bool Whole() const { return whole_; }
    // Whether nothing here has a colour (Image::grey tells of images).
    bool Grey() const { return grey_; }
    // Whether it has a picture, which has too many colours for a palette.
    bool HasPictures() const { return !pictures_.empty(); }
    // Lets it be drawn otherwise.
    void Fail() { whole_ = false; }
    // Whether anything may be drawn on rows [y0, y1).
    bool Touches(int y0, int y1) const;
    // Forgets the drawing, and room for one of more than about `bytes`.
    void Trim(size_t bytes);

private:
    friend class Canvas;
    friend class LetterRepeats;

    enum class Kind : uint8_t { Masks, Path, Rect, Picture, ClipRect, ClipPath, PopClip };
    struct Call {
        Kind kind;
        FillRule rule;
        uint32_t color;
        int y0, y1;        // the rows of masks or a path
        size_t first;      // the index of its first mask, its shape, its picture or its rectangle
        size_t count;      // of masks

        bool Draws() const { return kind <= Kind::Picture; }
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
    struct Picture {
        std::shared_ptr<const Image> image;
        Matrix matrix;
        uint8_t opacity;
        bool smooth;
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
    std::vector<Picture> pictures_;
    std::vector<Shape> shapes_;   // shapeCount_ of them in use, the others' room kept
    size_t shapeCount_ = 0;
    bool whole_ = true;
    bool grey_ = true;
};

// Where the letters of a kept drawing were drawn before: what an encoder of its rows would search for. The rows are
// `stride` bytes, a pixel each after one of their own (PNG's filter).
class LetterRepeats {
public:
    // Of a new drawing.
    void Reset(size_t stride);
    // Reads the letters on rows [y0, y1).
    void Read(const DisplayList& list, int y0, int y1);
    // For each byte of row `y` of those read last, how many bytes before it the same byte of the same letter is, if
    // nothing else was drawn there, or 0; null where no letters are. Of a letter that reached above the drawing that
    // may be before its first row.
    const uint16_t* Row(int y) const { return rows_[static_cast<size_t>(y - y0_)]; }

private:
    // The letters of a line of text, which its pieces share.
    struct Line {
        int y0, y1;
        uint16_t* distances;
    };
    // Where a letter in a colour, which make its key, was drawn last.
    struct Letter {
        uint64_t key = 0;    // 0 for none
        int x = 0, y = 0;
    };
    Letter& Find(uint64_t key);

    size_t stride_ = 0;
    int y0_ = 0;
    std::vector<const uint16_t*> rows_;
    std::vector<Line> lines_;
    std::vector<std::unique_ptr<uint16_t[]>> room_;   // of a line's distances
    // By their keys, open addressing, at most half full: whatever letters a page has, each is known, so that what is
    // found depends on the page alone.
    std::vector<Letter> letters_;
    size_t letterCount_ = 0;
};

} // namespace RayoMd::Raster
