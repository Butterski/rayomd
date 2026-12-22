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

} // namespace

GlyphMask MakeGlyphMask(const Path& outline, const GlyphKey& key, const std::atomic<bool>* cancel) {
    GlyphMask mask;
    if (key.size64 == 0 || outline.Empty()) return mask;
    const double size = key.size64 / 64.0;
    const Matrix m{size * key.stretch / GlyphKey::kUnstretched, 0, size * key.slant / 100.0, -size, key.phase / 4.0, 0};
    double minX = 0, minY = 0, maxX = 0, maxY = 0;
    bool first = true;
    for (const PointF& point : outline.Points()) {
        double x = 0, y = 0;
        m.Apply(point.x, point.y, x, y);
        if (!(x == x && y == y)) return mask;
        minX = first ? x : std::min(minX, x);
        maxX = first ? x : std::max(maxX, x);
        minY = first ? y : std::min(minY, y);
        maxY = first ? y : std::max(maxY, y);
        first = false;
    }
    // Few letters do: a dash of three ems, a malformed one.
    const double limit = 1.5 * size + 32.0;
    if (minX < -limit || minY < -limit || maxX > limit || maxY > limit) {
        mask.asPath = true;
        return mask;
    }
    const RectI box{static_cast<int>(ExactMath::Floor(minX)), static_cast<int>(ExactMath::Floor(minY)),
                    static_cast<int>(ExactMath::Ceil(maxX)), static_cast<int>(ExactMath::Ceil(maxY))};
    if (box.Empty()) return mask;
    mask.left = box.x0;
    mask.top = box.y0;
    mask.width = box.Width();
    mask.height = box.Height();
    mask.stride = (mask.width + 15) & ~15;
    mask.alpha.assign(static_cast<size_t>(mask.stride) * static_cast<size_t>(mask.height), 0);
    RAYOMD_THREAD_OBJECT(Rasterizer, rasterizer);   // its buffers kept from glyph to glyph
    WorkBudget budget;
    budget.cancel = cancel;
    budget.geometry = uint64_t(1) << 18;
    rasterizer.SetBudget(&budget);
    rasterizer.ResetSmall(box);
    rasterizer.AddPath(outline, m);
    MaskSink sink(mask, box);
    rasterizer.Sweep(FillRule::NonZero, sink);
    rasterizer.SetBudget(nullptr);
    if (budget.Stopped()) return GlyphMask();
    return mask;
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
