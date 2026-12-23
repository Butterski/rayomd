// SPDX-License-Identifier: Apache-2.0
#include "glyph_masks.h"

#include "budget.h"
#include "raster.h"
#include "../common/exact_math.h"
#include "../common/thread_object.h"

#include <algorithm>
#include <cstring>

namespace RayoMd::Raster {
namespace {

class MaskSink final : public SpanSink {
public:
    MaskSink(GlyphMask& mask, RectI box) : mask_(mask), box_(box) {}
    void Span(int y, int x0, int width, const uint8_t* alpha) override {
        std::memcpy(&mask_.alpha[static_cast<size_t>(y - box_.y0) * static_cast<size_t>(mask_.stride) +
                                 static_cast<size_t>(x0 - box_.x0)],
                    alpha, static_cast<size_t>(width));
    }

private:
    GlyphMask& mask_;
    RectI box_;
};

// What a thread keeps of masks between pages, and of flattened outlines.
constexpr size_t kMaxKeptBytes = size_t(8) << 20;
constexpr size_t kMaxKeptGlyphs = 16384;
constexpr size_t kMaxShapePoints = 4096;
// How far a letter's line may stray from its curve, in pixels: as FreeType's. A fifth, as other shapes have it, takes
// 0.6 % of the ink of text and up to 50 of 255 from a pixel.
constexpr float kLetterTolerance = 0.0625f;

Matrix GlyphMatrix(const GlyphKey& key) {
    const double size = key.size64 / 64.0;
    return {size * key.stretch / GlyphKey::kUnstretched, 0, size * key.slant / 100.0, -size, key.phase / 4.0, 0};
}

// How far a mask may reach from the pen.
double ReachLimit(const GlyphKey& key) { return 1.5 * (key.size64 / 64.0) + 32.0; }

// The bounds of the outline's points, control points too; false when one is not a number.
bool Bounds(const Path& outline, const Matrix& m, double& minX, double& minY, double& maxX, double& maxY) {
    minX = minY = 1e300;
    maxX = maxY = -1e300;
    for (const PointF& point : outline.Points()) {
        double x = 0, y = 0;
        m.Apply(point.x, point.y, x, y);
        if (!(x == x && y == y)) return false;
        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
        minY = std::min(minY, y);
        maxY = std::max(maxY, y);
    }
    return true;
}

// The pixels of these bounds as `mask`'s, all clear; false when there are none.
bool SetBox(GlyphMask& mask, double minX, double minY, double maxX, double maxY) {
    const RectI box{static_cast<int>(ExactMath::Floor(minX)), static_cast<int>(ExactMath::Floor(minY)),
                    static_cast<int>(ExactMath::Ceil(maxX)), static_cast<int>(ExactMath::Ceil(maxY))};
    if (box.Empty()) return false;
    mask.left = box.x0;
    mask.top = box.y0;
    mask.width = box.Width();
    mask.height = box.Height();
    mask.stride = (mask.width + 15) & ~15;
    mask.alpha.assign(static_cast<size_t>(mask.stride) * static_cast<size_t>(mask.height), 0);
    return true;
}

Rasterizer& ThreadRasterizer() {
    RAYOMD_THREAD_OBJECT(Rasterizer, rasterizer);   // its buffers kept from glyph to glyph
    return rasterizer;
}

} // namespace

GlyphMask MakeGlyphMask(const Path& outline, const GlyphKey& key, const std::atomic<bool>* cancel) {
    GlyphMask mask;
    if (key.size64 == 0 || outline.Empty()) return mask;
    const Matrix m = GlyphMatrix(key);
    double minX = 0, minY = 0, maxX = 0, maxY = 0;
    if (!Bounds(outline, m, minX, minY, maxX, maxY)) return mask;
    // Few letters do: a dash of three ems, a malformed one.
    const double limit = ReachLimit(key);
    if (minX < -limit || minY < -limit || maxX > limit || maxY > limit) {
        mask.asPath = true;
        return mask;
    }
    if (!SetBox(mask, minX, minY, maxX, maxY)) return mask;
    const RectI box{mask.left, mask.top, mask.left + mask.width, mask.top + mask.height};
    Rasterizer& rasterizer = ThreadRasterizer();
    WorkBudget budget;
    budget.cancel = cancel;
    budget.geometry = uint64_t(1) << 18;
    rasterizer.SetBudget(&budget);
    rasterizer.ResetSmall(box);
    rasterizer.AddPath(outline, m, kLetterTolerance);
    MaskSink sink(mask, box);
    rasterizer.Sweep(FillRule::NonZero, sink);
    rasterizer.SetBudget(nullptr);
    if (budget.Stopped()) return GlyphMask();
    return mask;
}

const GlyphLines::Shape* GlyphLines::Find(const GlyphKey& key) const {
    if (slots_.empty()) return nullptr;
    GlyphKey base = key;
    base.phase = 0;
    const uint16_t place = slots_[Slot(base)];
    return place != 0 && shapes_[place - 1u].key == base ? &shapes_[place - 1u] : nullptr;
}

const GlyphLines::Shape* GlyphLines::Add(const GlyphKey& key, const Path& outline) {
    if (key.size64 == 0 || outline.Empty()) return nullptr;
    if (slots_.empty() || shapes_.size() == kSlots || points_.size() > kMaxShapePoints) {
        slots_.assign(kSlots, 0);
        shapes_.clear();
        points_.clear();
        ends_.clear();
    }
    Shape shape;
    shape.key = key;
    shape.key.phase = 0;
    const Matrix m = GlyphMatrix(shape.key);
    if (!Bounds(outline, m, shape.minX, shape.minY, shape.maxX, shape.maxY)) return nullptr;
    const double limit = ReachLimit(key), width = shape.maxX - shape.minX + 3.0, height = shape.maxY - shape.minY + 2.0;
    if (shape.minX < -limit || shape.minY < -limit || shape.maxX > limit - 1.0 || shape.maxY > limit || width * height > 16384.0) return nullptr;
    shape.firstPoint = static_cast<uint32_t>(points_.size());
    shape.firstEnd = static_cast<uint32_t>(ends_.size());
    struct Visitor {
        std::vector<Pt>& points;
        std::vector<uint32_t>& ends;
        const size_t first;
        void Begin(Pt p) { points.push_back(p); }
        void To(Pt p) { points.push_back(p); }
        void End(bool) { ends.push_back(static_cast<uint32_t>(points.size() - first)); }
    } visitor{points_, ends_, points_.size()};
    WalkFlattened(outline, m, kLetterTolerance, visitor, nullptr);
    shape.ends = static_cast<uint32_t>(ends_.size()) - shape.firstEnd;
    if (points_.size() - shape.firstPoint > kMaxShapePoints) return nullptr;   // the next Add lets them go
    shapes_.push_back(shape);
    slots_[Slot(shape.key)] = static_cast<uint16_t>(shapes_.size());
    return &shapes_.back();
}

GlyphMask GlyphLines::Mask(const Shape& shape, const GlyphKey& key) const {
    const double phase = key.phase / 4.0;
    GlyphMask mask;
    if (!SetBox(mask, shape.minX + phase, shape.minY, shape.maxX + phase, shape.maxY)) return mask;
    ThreadRasterizer().CoverPolygons(points_.data() + shape.firstPoint, ends_.data() + shape.firstEnd, shape.ends, phase - mask.left, -mask.top,
                                     mask.width, mask.height, mask.alpha.data(), static_cast<size_t>(mask.stride));
    return mask;
}

const GlyphCache::Glyph& GlyphCache::Keep(const GlyphKey& key, uint64_t id, size_t slot, std::shared_ptr<const GlyphMask> mask) {
    glyphs_.push_back({key, id, mask->alpha.data(), static_cast<int16_t>(mask->left), static_cast<int16_t>(mask->top), static_cast<uint16_t>(mask->width),
                       static_cast<uint16_t>(mask->height), page_, mask->asPath});
    masks_.push_back(std::move(mask));
    slots_[slot] = static_cast<uint32_t>(glyphs_.size());
    keptBytes_ += Bytes(glyphs_.back());
    pageBytes_ += Bytes(glyphs_.back());
    if (2 * glyphs_.size() > slots_.size()) {
        slots_.assign(2 * slots_.size(), 0);
        for (size_t index = 0; index < glyphs_.size(); index++) {
            size_t at = static_cast<size_t>(glyphs_[index].id) & (slots_.size() - 1);
            while (slots_[at] != 0) at = (at + 1) & (slots_.size() - 1);
            slots_[at] = static_cast<uint32_t>(index + 1);
        }
    }
    return glyphs_.back();
}

void GlyphCache::Release() {
    page_++;
    pageBytes_ = 0;
    if (keptBytes_ <= kMaxKeptBytes && glyphs_.size() <= kMaxKeptGlyphs) return;
    keptBytes_ = 0;
    generation_++;
    glyphs_.clear();
    masks_.clear();
    std::fill(slots_.begin(), slots_.end(), 0u);
}

std::shared_ptr<const GlyphMask> GlyphStore::Find(const GlyphKey& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = masks_.find(key);
    return found == masks_.end() ? nullptr : found->second;
}

std::shared_ptr<const GlyphMask> GlyphStore::Put(const GlyphKey& key, GlyphMask&& mask) {
    auto kept = std::make_shared<const GlyphMask>(std::move(mask));
    std::lock_guard<std::mutex> lock(mutex_);
    const auto [at, added] = masks_.emplace(key, kept);
    if (!added) return at->second;
    order_.push_back(key);
    bytes_ += Cost(*kept);
    while (bytes_ > budget_ && order_.size() > 1) {
        const auto oldest = masks_.find(order_.front());
        bytes_ -= Cost(*oldest->second);
        masks_.erase(oldest);
        order_.pop_front();
    }
    return kept;
}

} // namespace RayoMd::Raster
