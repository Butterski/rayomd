// SPDX-License-Identifier: Apache-2.0

#include "color_tile.h"

#include "../common/exact_math.h"
#include "../raster/kernels.h"
#include "png_codec.h"
#include "tile_kernels.h"

#include <algorithm>
#include <cstring>

namespace TinyPdf::Internal {

using RayoMd::Raster::Image;
using RayoMd::Raster::LineSink;
using RayoMd::Raster::Matrix;
using RayoMd::Raster::Path;
using RayoMd::Raster::PointF;
using RayoMd::Raster::RectI;
namespace ExactMath = RayoMd::ExactMath;

namespace {

int Pixel(double value, int limit) { return value > 0 ? static_cast<int>(std::min<double>(value, limit)) : 0; }

using Mask = TileRoom::Mask;

// Adds up the signed area to the right of each line in the pixels it goes through; the sums along a row are then the
// winding number, a fraction of it where an edge is.
class Coverage final : public LineSink {
public:
    // `area` is room for its sums.
    Coverage(const RectI& box, std::vector<float>& area) : box_(box), stride_(static_cast<size_t>(box.Width()) + 2), area_(area) {
        area_.assign(stride_ * static_cast<size_t>(box.Height()), 0.0f);
    }

    void Line(PointF from, PointF to) override {
        const float width = static_cast<float>(box_.Width());
        PointF p{ std::clamp(from.x - static_cast<float>(box_.x0), 0.0f, width), from.y - static_cast<float>(box_.y0) };
        PointF q{ std::clamp(to.x - static_cast<float>(box_.x0), 0.0f, width), to.y - static_cast<float>(box_.y0) };
        if (p.y == q.y) return;
        const float way = p.y < q.y ? 1.0f : -1.0f;
        if (way < 0) std::swap(p, q);
        const int height = box_.Height();
        if (!(q.y > 0) || !(p.y < static_cast<float>(height))) return;
        const float slope = (q.x - p.x) / (q.y - p.y);
        float x = p.y < 0 ? p.x - p.y * slope : p.x;
        for (int y = static_cast<int>(std::max(p.y, 0.0f)); y < height && static_cast<float>(y) < q.y; y++) {
            const float high = std::min(static_cast<float>(y + 1), q.y) - std::max(static_cast<float>(y), p.y);
            const float next = std::clamp(x + slope * high, 0.0f, width);
            AddRow(area_.data() + stride_ * static_cast<size_t>(y), std::min(x, next), std::max(x, next), high * way);
            x = next;
        }
    }

    void Finish(Mask& mask) const {
        mask.box = box_;
        const size_t width = stride_ - 2;
        mask.cover.resize(width * static_cast<size_t>(box_.Height()));
        float* out = mask.cover.data();
        for (size_t at = 0; at < area_.size(); at += stride_) {
            float sum = 0;
            for (size_t x = 0; x < width; x++) {
                sum += area_[at + x];
                *out++ = std::min(sum < 0 ? -sum : sum, 1.0f);
            }
        }
    }

private:
    // A piece of a line from `left` to `right` that is `area` high in this row.
    static void AddRow(float* row, float left, float right, float area) {
        const int first = static_cast<int>(left), last = static_cast<int>(right);
        if (last == first) {
            const float after = area * ((left + right) * 0.5f - static_cast<float>(first));
            row[first] += area - after;
            row[first + 1] += after;
            return;
        }
        // In each pixel the part of the height the line has there, and of it what lies right of the line in the pixel.
        const float each = area / (right - left);
        float before = left;
        for (int x = first; x <= last; x++) {
            const float end = std::min(right, static_cast<float>(x + 1)), part = (end - before) * each;
            const float after = part * ((before + end) * 0.5f - static_cast<float>(x));
            row[x] += part - after;
            row[x + 1] += after;
            before = end;
        }
    }

    const RectI box_;
    const size_t stride_;
    std::vector<float>& area_;
};

// Paints a glyph into layers of premultiplied colours, four floats a pixel. A layer is clear but for the box that was painted.
class LayerSink final : public PaintSink {
public:
    LayerSink(int width, int height, const Matrix& device, TileRoom& room) : width_(width), height_(height), device_(device), room_(room) {
        room_.whole.assign(static_cast<size_t>(width), 1.0f);
        room_.steps.resize(static_cast<size_t>(width));
        AddLayer();
    }

    void PushClip(const Path& path, const Matrix& m) override {
        const Matrix to = m.Multiply(device_);
        float left = 1e9f, top = 1e9f, right = -1e9f, bottom = -1e9f;
        for (const PointF& point : path.Points()) {
            const PointF at = to.Apply(point);
            left = std::min(left, at.x);
            right = std::max(right, at.x);
            top = std::min(top, at.y);
            bottom = std::max(bottom, at.y);
        }
        RectI box{ Pixel(left, width_), Pixel(top, height_), Pixel(right + 1.0, width_), Pixel(bottom + 1.0, height_) };
        if (room_.masks.size() == clips_) room_.masks.emplace_back();       // before `outer`, which that may move
        const Mask* const outer = Clip();
        if (outer != nullptr) box = box.Intersect(outer->box);
        if (box.Empty()) box = {};
        Mask& mask = room_.masks[clips_++];
        Coverage coverage(box, room_.area);
        if (!box.Empty()) RayoMd::Raster::Flatten(path, to, 0.1f, coverage);
        coverage.Finish(mask);
        float* row = mask.cover.data();
        for (int y = box.y0; outer != nullptr && y < box.y1; y++, row += box.Width()) {
            const float* const around = outer->Row(y) + (box.x0 - outer->box.x0);
            for (int x = 0; x < box.Width(); x++) row[x] *= around[x];
        }
    }
    void PopClip() override { clips_--; }

    void Fill(const Brush& brush, const Matrix& m) override {
        const RectI all{ 0, 0, width_, height_ };
        if (brush.kind == Brush::Kind::Solid) {
            float color[4];
            Premultiply(brush.color, color);
            Paint(all, [&](int, int, const float* cover, float* to, size_t count) { kernels_.solid(color, cover, to, count); });
            return;
        }
        Matrix back;
        if (!m.Multiply(device_).Invert(back)) return;
        GradientTable table;
        MakeTable(brush, table);
        const double dx = brush.x1 - brush.x0, dy = brush.y1 - brush.y0;
        uint16_t* const steps = room_.steps.data();
        if (brush.kind == Brush::Kind::Radial) {
            const GradientCircles circles{ back, brush.x0, brush.y0, brush.r0, dx, dy, brush.r1 - brush.r0 };
            Paint(all, [&](int x, int y, const float* cover, float* to, size_t count) {
                kernels_.circles(circles, x, y, count, steps);
                kernels_.steps(table, steps, cover, to, count);
            });
            return;
        }
        // The place along the line from the first point (0) to the second (1), all of it 1 where they are one.
        const double length = dx * dx + dy * dy, along = length > 0 ? (back.a * dx + back.b * dy) / length : 0.0;
        const RayoMd::Raster::Kernels& kernels = RayoMd::Raster::ActiveKernels();
        Paint(all, [&](int x, int y, const float* cover, float* to, size_t count) {
            double atX = 0, atY = 0;
            back.Apply(x + 0.5, y + 0.5, atX, atY);
            kernels.gradientRow(length > 0 ? ((atX - brush.x0) * dx + (atY - brush.y0) * dy) / length : 1.0, along, kGradientSteps, count, steps);
            kernels_.steps(table, steps, cover, to, count);
        });
    }

    void BeginBlend() override {
        outer_.push_back(first_);
        first_ = clips_;
        AddLayer();
    }
    void BlendSource() override { AddLayer(); }
    void EndBlend(PaintBlend blend) override {
        TileRoom::Layer& above = room_.layers[layers_ - 1];
        TileRoom::Layer& both = room_.layers[layers_ - 2];
        const RectI box = blend == PaintBlend::In ? both.painted : both.painted.Union(above.painted);
        for (int y = box.y0; y < box.y1; y++) {
            const float* const from = At(above, box.x0, y);
            float* const to = At(both, box.x0, y);
            const size_t count = static_cast<size_t>(box.Width());
            if (blend == PaintBlend::Over) {
                kernels_.layer(from, room_.whole.data(), to, count);
                continue;
            }
            for (size_t at = 0; at < count * 4; at += 4) (blend == PaintBlend::In ? PutIn : SoftLight)(from + at, to + at);
        }
        both.painted = box;
        layers_ -= 2;
        first_ = outer_.back();
        outer_.pop_back();
        Paint(box, [&](int x, int y, const float* cover, float* to, size_t count) { kernels_.layer(At(both, x, y), cover, to, count); });
        Clear(above);
        Clear(both);
    }

    // Takes what was painted as pixels, and leaves the room as it was.
    void Finish(uint32_t* pixels) {
        TileRoom::Layer& layer = room_.layers.front();
        kernels_.pack(layer.pixels.data(), pixels, static_cast<size_t>(width_) * static_cast<size_t>(height_));
        Clear(layer);
        const auto trim = [](std::vector<float>& kept) {
            if (kept.capacity() > TileRoom::kMaxKept) std::vector<float>().swap(kept);
        };
        for (TileRoom::Layer& kept : room_.layers) trim(kept.pixels);
        for (Mask& kept : room_.masks) trim(kept.cover);
        trim(room_.area);
    }

private:
    void AddLayer() {
        if (room_.layers.size() == layers_) room_.layers.emplace_back();
        std::vector<float>& pixels = room_.layers[layers_++].pixels;
        const size_t size = static_cast<size_t>(width_) * static_cast<size_t>(height_) * 4;
        if (pixels.size() >= size) return;
        pixels.clear();
        pixels.resize(size);
    }
    float* At(TileRoom::Layer& layer, int x, int y) const {
        return layer.pixels.data() + (static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x)) * 4;
    }
    void Clear(TileRoom::Layer& layer) const {
        const RectI& box = layer.painted;
        for (int y = box.y0; y < box.y1; y++) std::fill_n(At(layer, box.x0, y), static_cast<size_t>(box.Width()) * 4, 0.0f);
        layer.painted = {};
    }
    // The clip of the side of the blend being painted, those around it in it; null for none.
    const Mask* Clip() const { return clips_ > first_ ? &room_.masks[clips_ - 1] : nullptr; }

    static void Premultiply(const PaintColor& color, float (&out)[4]) {
        out[0] = color.red * color.alpha;
        out[1] = color.green * color.alpha;
        out[2] = color.blue * color.alpha;
        out[3] = color.alpha;
    }

    static void MakeTable(const Brush& brush, GradientTable& table) {
        size_t next = 0;
        for (int step = 0; step <= kGradientSteps; step++) {
            const float t = static_cast<float>(step) / kGradientSteps;
            while (next < brush.stops.size() && brush.stops[next].offset <= t) next++;
            const PaintStop& after = brush.stops[std::min(next, brush.stops.size() - 1)];
            const PaintStop& before = brush.stops[next == 0 ? 0 : next - 1];
            const float apart = after.offset - before.offset, part = apart > 0 ? (t - before.offset) / apart : 0.0f;
            float from[4], to[4];
            Premultiply(before.color, from);
            Premultiply(after.color, to);
            for (int index = 0; index < 4; index++) table.colors[step][index] = from[index] + (to[index] - from[index]) * part;
        }
        std::fill_n(table.colors[kNoStep], 4, 0.0f);
    }

    // `above` where `both` is, in its place.
    static void PutIn(const float* above, float* both) {
        const float below = both[3];
        for (int part = 0; part < 4; part++) both[part] = above[part] * below;
    }
    // `above` over `both`, their colours mixed where both are: W3C Compositing and Blending, 'soft-light'.
    static void SoftLight(const float* above, float* both) {
        const float cover = above[3], below = both[3];
        for (int part = 0; part < 3; part++) {
            if (cover == 0 || below == 0) {
                both[part] = above[part] + both[part] * (1 - cover);
                continue;
            }
            const float plain = above[part] * (1 - below) + both[part] * (1 - cover);
            const float source = above[part] / cover, backdrop = both[part] / below;
            const float lit = backdrop <= 0.25f ? ((16 * backdrop - 12) * backdrop + 4) * backdrop : static_cast<float>(ExactMath::Sqrt(backdrop));
            const float mixed = source <= 0.5f ? backdrop - (1 - 2 * source) * backdrop * (1 - backdrop) : backdrop + (2 * source - 1) * (lit - backdrop);
            both[part] = plain + cover * below * mixed;
        }
        both[3] = cover + below * (1 - cover);
    }

    // Paints the rows of `box` that the clip shows: row(x, y, cover, to, count) those pixels from (x, y) on.
    template <typename Row>
    void Paint(RectI box, const Row& row) {
        const Mask* const clip = Clip();
        if (clip != nullptr) box = box.Intersect(clip->box);
        if (box.Empty()) return;
        TileRoom::Layer& layer = room_.layers[layers_ - 1];
        for (int y = box.y0; y < box.y1; y++) {
            const float* const cover = clip != nullptr ? clip->Row(y) + (box.x0 - clip->box.x0) : room_.whole.data();
            int from = 0, to = box.Width();
            while (from < to && cover[from] <= 0) from++;
            while (from < to && cover[to - 1] <= 0) to--;
            if (from < to) row(box.x0 + from, y, cover + from, At(layer, box.x0 + from, y), static_cast<size_t>(to - from));
        }
        layer.painted = layer.painted.Union(box);
    }

    const TileKernels& kernels_ = ActiveTileKernels();
    const int width_, height_;
    const Matrix device_;
    TileRoom& room_;
    size_t layers_ = 0, clips_ = 0;     // of the room's, those in use
    size_t first_ = 0;                  // of the clips, those of the side being painted
    std::vector<size_t> outer_;
};

} // namespace

bool DrawColorTile(const ColorFont& font, uint16_t glyph, double scale, double left, double top, TileRoom& room, Image& tile, const PaintColor& ink) {
    const ColorFont::Glyph& look = font.Look(glyph);
    if (!look.drawable || !look.png.empty() || tile.width <= 0 || tile.height <= 0) return false;
    LayerSink sink(tile.width, tile.height, Matrix{ scale, 0, 0, -scale, -left, -top }, room);
    font.Paint(glyph, sink, ink);
    tile.opaque = false;
    tile.pixels.resize(static_cast<size_t>(tile.width) * static_cast<size_t>(tile.height));
    sink.Finish(tile.pixels.data());
    return true;
}

int StrikeLevel(const ColorFont& font, uint16_t glyph, double width) {
    PngParts parts;
    ReadPngParts(font.Look(glyph).png, parts);
    int level = 0;
    while (level < 3 && parts.width >> (level + 1) >= width) level++;
    return level;
}

bool ReadStrike(const ColorFont& font, uint16_t glyph, int level, Image& strike) {
    uint64_t budget = UINT64_MAX;       // Look has seen how large it is
    return DecodePng(font.Look(glyph).png, strike, budget, level, false, font.Indexes(glyph, false).get());
}

// ---- On pages ---------------------------------------------------------------------------------------------------------------

#if RAYOMD_FORMAT_PNG
// Pictures larger than this are drawn at this size and enlarged.
static constexpr double kMaxTileSide = 768.0;
// What a thread keeps from page to page.
static constexpr size_t kMaxKeptPixels = size_t(4) << 20;

int EmojiTiles::FontNumber(std::string_view name) const {
    if (emoji_ == nullptr || name.size() < 2 || name.size() > 5 || name[0] != 'E') return 0;
    int number = 0;
    for (const char digit : name.substr(1)) {
        if (digit < '0' || digit > '9') return 0;
        number = number * 10 + (digit - '0');
    }
    return number > 0 ? kFirstFont + number - 1 : 0;
}

void EmojiTiles::Show(ContentPainter& painter, std::string_view codes) {
    const ContentState& state = painter.State();
    const double units = emoji_->Font().UnitsPerEm();
    for (const char code : codes) {
        const size_t index = static_cast<size_t>(state.font - kFirstFont) * EmojiSet::kCodes + static_cast<unsigned char>(code);
        if (index >= emoji_->Shown().size()) return;
        const uint16_t glyph = emoji_->Glyphs()[emoji_->Shown()[index]].glyph;
        const Matrix place = Matrix::Scale(state.fontSize / units, state.fontSize / units).Multiply(painter.textMatrix).Multiply(state.ctm);
        // Text on a page is upright.
        if (!(place.a > 1e-6 && place.a < 1e3) || place.b != 0 || place.c != 0) return;
        Draw(painter, glyph, place);
        painter.textMatrix = Matrix::Translate(emoji_->Font().Advance(glyph) * state.fontSize / units, 0).Multiply(painter.textMatrix);
    }
}

EmojiTiles::Picture EmojiTiles::Kept(uint64_t key) const {
    const auto found = pictures_.find(key);
    return found != pictures_.end() ? found->second : nullptr;
}

void EmojiTiles::Keep(uint64_t key, const Picture& picture) {
    if (pixels_ + picture->pixels.size() > kMaxKeptPixels) {
        pictures_.clear();
        pixels_ = 0;
    }
    pixels_ += picture->pixels.size();
    pictures_.emplace(key, picture);
}

EmojiTiles::Picture EmojiTiles::Strike(uint16_t glyph, double width) {
    const int level = StrikeLevel(emoji_->Font(), glyph, width);
    const uint64_t key = static_cast<uint64_t>(glyph) << 2 | static_cast<uint64_t>(level);
    if (const Picture kept = Kept(key)) return kept;
    const auto read = std::make_shared<Image>();
    if (!ReadStrike(emoji_->Font(), glyph, level, *read)) return nullptr;
    Keep(key, read);
    return read;
}

void EmojiTiles::Draw(ContentPainter& painter, uint16_t glyph, const Matrix& place) {
    const ColorFont::Glyph& look = emoji_->Font().Look(glyph);
    // The glyph stands on quarters of a pixel, its tile on whole ones around it.
    const double x = ExactMath::Floor(place.e * 4 + 0.5) / 4, y = ExactMath::Floor(place.f * 4 + 0.5) / 4;
    if (!(x > -1e6 && x < 1e6 && y > -1e6 && y < 1e6)) return;
    const double left = ExactMath::Floor(x + look.left * place.a), top = ExactMath::Floor(y - look.top * place.a);
    const double width = ExactMath::Ceil(x + look.right * place.a) - left, height = ExactMath::Ceil(y - look.bottom * place.a) - top;
    if (width < 1 || height < 1) return;
    const double shrink = std::min(1.0, kMaxTileSide / std::max(width, height));
    // Glyph, phase, and scale to 2^-20.
    const uint64_t phase = static_cast<uint64_t>((x - ExactMath::Floor(x)) * 4) << 2 | static_cast<uint64_t>((y - ExactMath::Floor(y)) * 4);
    const uint64_t key = uint64_t(1) << 63 | static_cast<uint64_t>(place.a * 1048576.0) << 20 | static_cast<uint64_t>(glyph) << 4 | phase;
    Picture picture = Kept(key);
    if (picture == nullptr) {
        const auto drawn = std::make_shared<Image>();
        drawn->width = static_cast<int>(ExactMath::Ceil(width * shrink));
        drawn->height = static_cast<int>(ExactMath::Ceil(height * shrink));
        const double scale = place.a * shrink;
        if (look.png.empty()) {
            if (!DrawColorTile(emoji_->Font(), glyph, scale, (left - x) * shrink, (top - y) * shrink, room_, *drawn)) return;
        } else {
            const Picture strike = Strike(glyph, (look.right - look.left) * scale);
            if (strike == nullptr) return;
            drawn->opaque = false;
            drawn->pixels.assign(static_cast<size_t>(drawn->width) * static_cast<size_t>(drawn->height), 0u);
            if (canvas_ == nullptr) canvas_ = std::make_unique<RayoMd::Raster::Canvas>();
            canvas_->SetTarget(drawn->AsSurface());
            canvas_->DrawImage(*strike, { (look.right - look.left) * scale, 0, 0, (look.top - look.bottom) * scale,
                                            (x - left) * shrink + look.left * scale, (y - top) * shrink - look.top * scale }, 255, true);
        }
        picture = drawn;
        Keep(key, picture);
    }
    painter.Canvas().DrawImage(picture, { picture->width / shrink, 0, 0, picture->height / shrink, left, top }, painter.State().fillAlpha, shrink < 1.0);
}
#endif

} // namespace TinyPdf::Internal
