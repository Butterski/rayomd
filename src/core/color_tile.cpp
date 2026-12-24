// SPDX-License-Identifier: Apache-2.0

#include "color_tile.h"

#include "../common/exact_math.h"
#include "png_codec.h"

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

// Pictures larger than this are drawn at this size and enlarged.
constexpr double kMaxTileSide = 768.0;
// What a thread keeps from page to page.
constexpr size_t kMaxKeptPixels = size_t(4) << 20;

int Pixel(double value, int limit) { return value > 0 ? static_cast<int>(std::min<double>(value, limit)) : 0; }

// How much of each pixel of `box` a path covers, row by row.
struct Mask {
    RectI box;
    std::vector<float> cover;

    const float* Row(int y) const { return cover.data() + static_cast<size_t>(y - box.y0) * static_cast<size_t>(box.Width()); }
};

// Adds up the signed area to the right of each line in the pixels it goes through; the sums along a row are then the
// winding number, a fraction of it where an edge is.
class Coverage final : public LineSink {
public:
    explicit Coverage(const RectI& box) : box_(box), stride_(static_cast<size_t>(box.Width()) + 2), area_(stride_ * static_cast<size_t>(box.Height())) {}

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
    std::vector<float> area_;
};

// Paints a glyph into layers of premultiplied colours, four floats a pixel.
class LayerSink final : public PaintSink {
public:
    LayerSink(int width, int height, const Matrix& device) : width_(width), height_(height), device_(device) { AddLayer(); }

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
        const Mask* const outer = Clip();
        if (outer != nullptr) box = box.Intersect(outer->box);
        if (box.Empty()) box = {};
        Mask mask;
        Coverage coverage(box);
        if (!box.Empty()) RayoMd::Raster::Flatten(path, to, 0.1f, coverage);
        coverage.Finish(mask);
        for (int y = box.y0; outer != nullptr && y < box.y1; y++) {
            const float* const around = outer->Row(y) + (box.x0 - outer->box.x0);
            float* const row = mask.cover.data() + (mask.Row(y) - mask.cover.data());
            for (int x = 0; x < box.Width(); x++) row[x] *= around[x];
        }
        clips_.push_back(std::move(mask));
    }
    void PopClip() override { clips_.pop_back(); }

    void Fill(const Brush& brush, const Matrix& m) override {
        if (brush.kind == Brush::Kind::Solid) {
            float color[4];
            Premultiply(brush.color, color);
            Paint([&](int, int) { return color; });
            return;
        }
        Matrix back;
        if (!m.Multiply(device_).Invert(back)) return;
        float table[kSteps + 1][4];
        MakeTable(brush, table);
        const double dx = brush.x1 - brush.x0, dy = brush.y1 - brush.y0, dr = brush.r1 - brush.r0;
        const double length = dx * dx + dy * dy, a = length - dr * dr;
        const auto colorAt = [&](double t) -> const float* { return table[t > 0 ? static_cast<int>(std::min(t, 1.0) * kSteps + 0.5) : 0]; };
        if (brush.kind == Brush::Kind::Linear) {
            Paint([&](int x, int y) {
                double atX = 0, atY = 0;
                back.Apply(x + 0.5, y + 0.5, atX, atY);
                return colorAt(length > 0 ? ((atX - brush.x0) * dx + (atY - brush.y0) * dy) / length : 1.0);
            });
            return;
        }
        // The larger t whose circle, from the first (0) to the second (1) and beyond, goes through the point.
        Paint([&](int x, int y) -> const float* {
            double atX = 0, atY = 0;
            back.Apply(x + 0.5, y + 0.5, atX, atY);
            atX -= brush.x0;
            atY -= brush.y0;
            const double b = atX * dx + atY * dy + brush.r0 * dr, c = atX * atX + atY * atY - brush.r0 * brush.r0;
            double t = 0;
            if (a > -1e-9 && a < 1e-9) {
                if (b == 0) return nullptr;
                t = c / (2 * b);
            } else {
                const double inside = b * b - a * c;
                if (!(inside >= 0)) return nullptr;
                const double root = ExactMath::Sqrt(inside);
                t = std::max((b + root) / a, (b - root) / a);
                if (brush.r0 + t * dr < 0) t = std::min((b + root) / a, (b - root) / a);
            }
            return brush.r0 + t * dr < 0 ? nullptr : colorAt(t);
        });
    }

    void BeginBlend() override {
        outer_.push_back(first_);
        first_ = clips_.size();
        AddLayer();
    }
    void BlendSource() override { AddLayer(); }
    void EndBlend(PaintBlend blend) override {
        const std::vector<float> above = std::move(layers_.back());
        layers_.pop_back();
        std::vector<float> both = std::move(layers_.back());
        layers_.pop_back();
        first_ = outer_.back();
        outer_.pop_back();
        for (size_t at = 0; at < both.size(); at += 4) Blend(blend, &above[at], &both[at]);
        Paint([&](int x, int y) -> const float* { return &both[(static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(x)) * 4]; });
    }

    const std::vector<float>& Pixels() const { return layers_.front(); }

private:
    static constexpr int kSteps = 256;  // of a gradient

    void AddLayer() { layers_.emplace_back(static_cast<size_t>(width_) * static_cast<size_t>(height_) * 4); }
    // The clip of the side of the blend being painted, those around it in it; null for none.
    const Mask* Clip() const { return clips_.size() > first_ ? &clips_.back() : nullptr; }

    static void Premultiply(const PaintColor& color, float (&out)[4]) {
        out[0] = color.red * color.alpha;
        out[1] = color.green * color.alpha;
        out[2] = color.blue * color.alpha;
        out[3] = color.alpha;
    }

    static void MakeTable(const Brush& brush, float (&table)[kSteps + 1][4]) {
        size_t next = 0;
        for (int step = 0; step <= kSteps; step++) {
            const float t = static_cast<float>(step) / kSteps;
            while (next < brush.stops.size() && brush.stops[next].offset <= t) next++;
            const PaintStop& after = brush.stops[std::min(next, brush.stops.size() - 1)];
            const PaintStop& before = brush.stops[next == 0 ? 0 : next - 1];
            const float apart = after.offset - before.offset, part = apart > 0 ? (t - before.offset) / apart : 0.0f;
            float from[4], to[4];
            Premultiply(before.color, from);
            Premultiply(after.color, to);
            for (int index = 0; index < 4; index++) table[step][index] = from[index] + (to[index] - from[index]) * part;
        }
    }

    // `above` on `both`, which becomes the blend of the two.
    static void Blend(PaintBlend blend, const float* above, float* both) {
        const float cover = above[3], below = both[3];
        if (blend == PaintBlend::In) {
            for (int part = 0; part < 4; part++) both[part] = above[part] * below;
            return;
        }
        for (int part = 0; part < 3; part++) {
            const float plain = above[part] * (1 - below) + both[part] * (1 - cover);
            if (blend == PaintBlend::Over || cover == 0 || below == 0) {
                both[part] = above[part] + both[part] * (1 - cover);
                continue;
            }
            // W3C Compositing and Blending, 'soft-light'.
            const float source = above[part] / cover, backdrop = both[part] / below;
            const float lit = backdrop <= 0.25f ? ((16 * backdrop - 12) * backdrop + 4) * backdrop : static_cast<float>(ExactMath::Sqrt(backdrop));
            const float mixed = source <= 0.5f ? backdrop - (1 - 2 * source) * backdrop * (1 - backdrop) : backdrop + (2 * source - 1) * (lit - backdrop);
            both[part] = plain + cover * below * mixed;
        }
        both[3] = cover + below * (1 - cover);
    }

    // Puts `color`(x, y), null for none, over the layer where the clip lets it.
    template <typename Color>
    void Paint(Color color) {
        const Mask* const clip = Clip();
        const RectI box = clip != nullptr ? clip->box : RectI{ 0, 0, width_, height_ };
        for (int y = box.y0; y < box.y1; y++) {
            const float* const cover = clip != nullptr ? clip->Row(y) : nullptr;
            float* to = &layers_.back()[(static_cast<size_t>(y) * static_cast<size_t>(width_) + static_cast<size_t>(box.x0)) * 4];
            for (int x = box.x0; x < box.x1; x++, to += 4) {
                const float covered = cover != nullptr ? cover[x - box.x0] : 1.0f;
                if (covered <= 0) continue;
                const float* const from = color(x, y);
                if (from == nullptr) continue;
                const float left = 1 - from[3] * covered;
                for (int part = 0; part < 4; part++) to[part] = from[part] * covered + to[part] * left;
            }
        }
    }

    const int width_, height_;
    const Matrix device_;
    std::vector<std::vector<float>> layers_;
    std::vector<Mask> clips_;
    size_t first_ = 0;                  // of the clips, those of the side being painted
    std::vector<size_t> outer_;
};

} // namespace

bool DrawColorTile(const ColorFont& font, uint16_t glyph, double scale, double left, double top, Image& tile) {
    const ColorFont::Glyph& look = font.Look(glyph);
    if (!look.drawable || !look.png.empty() || tile.width <= 0 || tile.height <= 0) return false;
    LayerSink sink(tile.width, tile.height, Matrix{ scale, 0, 0, -scale, -left, -top });
    font.Paint(glyph, sink);
    const std::vector<float>& pixels = sink.Pixels();
    tile.opaque = false;
    tile.pixels.resize(pixels.size() / 4);
    const auto byte = [](float value) { return static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f); };
    for (size_t at = 0; at < tile.pixels.size(); at++) {
        const float* const from = &pixels[at * 4];
        tile.pixels[at] = RayoMd::Raster::PackArgb(byte(from[3]), byte(from[0]), byte(from[1]), byte(from[2]));
    }
    return true;
}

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
        if (emoji_->Font().Look(glyph).png.empty()) DrawPainted(painter, glyph, place);
        else DrawStrike(painter, glyph, place);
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

void EmojiTiles::DrawStrike(ContentPainter& painter, uint16_t glyph, const Matrix& place) {
    const ColorFont::Glyph& look = emoji_->Font().Look(glyph);
    const double width = (look.right - look.left) * place.a, height = (look.top - look.bottom) * place.a;
    // Halved as often as it stays at least as large as it is shown.
    const int columns = static_cast<unsigned char>(look.png[18]) << 8 | static_cast<unsigned char>(look.png[19]);
    int level = 0;
    while (level < 3 && columns >> (level + 1) >= width) level++;
    const uint64_t key = static_cast<uint64_t>(glyph) << 2 | static_cast<uint64_t>(level);
    Picture picture = Kept(key);
    if (picture == nullptr) {
        const auto read = std::make_shared<Image>();
        uint64_t budget = uint64_t(1) << 24;
        if (!DecodePng(look.png, *read, budget, level)) return;
        picture = read;
        Keep(key, picture);
    }
    painter.Canvas().DrawImage(picture, { width, 0, 0, height, place.e + look.left * place.a, place.f - look.top * place.a }, painter.State().fillAlpha, true);
}

void EmojiTiles::DrawPainted(ContentPainter& painter, uint16_t glyph, const Matrix& place) {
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
        if (!DrawColorTile(emoji_->Font(), glyph, place.a * shrink, (left - x) * shrink, (top - y) * shrink, *drawn)) return;
        picture = drawn;
        Keep(key, picture);
    }
    painter.Canvas().DrawImage(picture, { picture->width / shrink, 0, 0, picture->height / shrink, left, top }, painter.State().fillAlpha, shrink < 1.0);
}

} // namespace TinyPdf::Internal
