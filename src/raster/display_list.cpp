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
    if (calls_.size() == kMaxKept) whole_ = false;
    if (!whole_) return;
    if (calls_.size() % kGroup == 0) groups_.emplace_back();
    grey_ = grey_ && ((call.color ^ call.color << 8) & 0x00FFFF00u) == 0;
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
    if (masks_.size() + count > kMaxKept) whole_ = false;
    if (!whole_) return;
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
    if (!whole_) return;
    if (shapeCount_ == shapes_.size()) shapes_.emplace_back();
    Shape& shape = shapes_[shapeCount_];
    shape.path = path;
    shape.matrix = m;
    Add({ kind, rule, color, y0, y1, shapeCount_++, 0 });
}

void LetterRepeats::Reset(size_t stride) {
    if (stride != stride_) room_.clear();
    stride_ = stride;
    letters_.assign(std::max<size_t>(letters_.size(), 512), Letter());
    letterCount_ = 0;
    lines_.clear();
    rows_.clear();
    y0_ = 0;
}

LetterRepeats::Letter& LetterRepeats::Find(uint64_t key) {
    const auto place = [&](uint64_t of) -> Letter& {
        size_t at = static_cast<size_t>(of >> 32) & (letters_.size() - 1);
        while (letters_[at].key != 0 && letters_[at].key != of) at = (at + 1) & (letters_.size() - 1);
        return letters_[at];
    };
    Letter* letter = &place(key);
    if (letter->key == key) return *letter;
    if (2 * ++letterCount_ > letters_.size()) {
        std::vector<Letter> before(2 * letters_.size());
        before.swap(letters_);
        for (const Letter& kept : before) {
            if (kept.key != 0) place(kept.key) = kept;
        }
        letter = &place(key);
    }
    return *letter;
}

void LetterRepeats::Read(const DisplayList& list, int y0, int y1) {
    constexpr size_t kFar = 32768;   // DEFLATE's window
    // The lines that go on from the rows read before are known: read again, their letters would find themselves.
    const bool goesOn = y0 != 0 && y0 == y0_ + static_cast<int>(rows_.size());
    size_t kept = 0;
    for (size_t index = 0; goesOn && index < lines_.size(); index++) {
        if (lines_[index].y1 <= y0) continue;
        std::swap(room_[kept], room_[index]);
        lines_[kept++] = lines_[index];
    }
    lines_.resize(kept);
    y0_ = y0;
    rows_.assign(static_cast<size_t>(y1 - y0), nullptr);
    list.ForEach(y0, y1, [&](const DisplayList::Call& call) {
        if (call.kind != DisplayList::Kind::Masks || (goesOn && call.y0 < y0)) return;
        auto line = std::find_if(lines_.begin(), lines_.end(), [&](const Line& other) { return call.Touches(other.y0, other.y1); });
        if (line == lines_.end()) {
            if (lines_.size() == room_.size()) room_.emplace_back(new uint16_t[stride_]);
            uint16_t* const distances = room_[lines_.size()].get();
            std::fill(distances, distances + stride_, uint16_t(0));
            lines_.push_back({ call.y0, call.y1, distances });
            line = lines_.end() - 1;
        }
        line->y0 = std::min(line->y0, call.y0);
        line->y1 = std::max(line->y1, call.y1);
        for (const MaskPlace* place = &list.masks_[call.first]; place != &list.masks_[call.first] + call.count; place++) {
            const uint64_t key = (place->id ^ call.color) * 0x9E3779B97F4A7C15ull | 1;
            Letter& last = Find(key);
            if (last.key != 0) {
                const int64_t distance = static_cast<int64_t>(place->y - last.y) * static_cast<int64_t>(stride_) + (place->x - last.x);
                if (distance > 0 && distance <= static_cast<int64_t>(kFar)) {
                    const int to = std::min(place->x + place->width, static_cast<int>(stride_) - 1);
                    for (int x = std::max<int>(place->x, 0); x < to; x++) line->distances[x + 1] = static_cast<uint16_t>(distance);
                }
            }
            last = { key, place->x, place->y };
        }
    });
    for (const Line& line : lines_) {
        for (int y = std::max(line.y0, y0); y < std::min(line.y1, y1); y++) rows_[static_cast<size_t>(y - y0)] = line.distances;
    }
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
