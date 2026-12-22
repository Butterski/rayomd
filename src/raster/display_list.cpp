// SPDX-License-Identifier: Apache-2.0
#include "display_list.h"

#include <algorithm>

namespace RayoMd::Raster {

bool DisplayList::Touches(int y0, int y1) const {
    bool touched = false;
    ForEach(y0, y1, [&touched](const Call& call) { touched = touched || call.Draws(); });
    return touched;
}

void DisplayList::Add(const Call& call) {
    if (calls_.size() % kGroup == 0) groups_.emplace_back();
    calls_.push_back(call);
    Note(call);
}

// Counts the last call's rows in its group.
void DisplayList::Note(const Call& call) {
    Group& group = groups_.back();
    if (call.Draws()) {
        group.y0 = std::min(group.y0, call.y0);
        group.y1 = std::max(group.y1, call.y1);
    } else {
        group.clips = true;
    }
}

// The masks of a line of text, which come in pieces, are one call.
void DisplayList::AddMasks(const MaskPlace* places, size_t count, uint32_t color, const RectI& clip) {
    int y0 = clip.y1, y1 = clip.y0;
    const size_t first = masks_.size();
    for (const MaskPlace* place = places; place != places + count; place++) {
        const RectI rect = place->Rect();
        if (rect.Intersect(clip).Empty()) continue;
        y0 = std::min(y0, rect.y0);
        y1 = std::max(y1, rect.y1);
        masks_.push_back(*place);
    }
    count = masks_.size() - first;
    if (count == 0) return;
    if (!calls_.empty()) {
        Call& last = calls_.back();
        if (last.kind == Kind::Masks && last.color == color && y0 < last.y1 && y1 > last.y0) {
            last.y0 = std::min(last.y0, y0);
            last.y1 = std::max(last.y1, y1);
            last.count += count;
            Note(last);
            return;
        }
    }
    Add({ Kind::Masks, FillRule::NonZero, color, y0, y1, first, count });
}

void DisplayList::AddPath(Kind kind, const Path& path, const Matrix& m, FillRule rule, uint32_t color, int y0, int y1) {
    if (shapeCount_ == shapes_.size()) shapes_.emplace_back();
    Shape& shape = shapes_[shapeCount_];
    shape.path = path;
    shape.matrix = m;
    Add({ kind, rule, color, y0, y1, shapeCount_++, 0 });
}

void DisplayList::Trim(size_t bytes) {
    Clear();
    if (calls_.capacity() * sizeof(Call) > bytes) std::vector<Call>().swap(calls_);
    if (masks_.capacity() * sizeof(MaskPlace) > bytes) std::vector<MaskPlace>().swap(masks_);
    size_t kept = shapes_.size() * sizeof(Shape);
    for (const Shape& shape : shapes_) kept += shape.path.PointRoom() * sizeof(PointF);
    if (kept > bytes) std::vector<Shape>().swap(shapes_);
}

} // namespace RayoMd::Raster
