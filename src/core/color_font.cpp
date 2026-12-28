// SPDX-License-Identifier: Apache-2.0

#include "color_font.h"

#include "png_codec.h"

#include <algorithm>
#include <cstring>

namespace TinyPdf::Internal {

using RayoMd::Raster::Matrix;
using RayoMd::Raster::Path;
using RayoMd::Raster::PointF;
using RayoMd::Raster::RectF;

namespace {

// What a glyph may take. The largest of Noto Color Emoji have 6,665 paints ten deep, 77,000 points, 56 squares of an em to fill
// and three blends within each other.
constexpr int kMaxDepth = 24;
// What one glyph may take, charged as it is read, before what was read is drawn: a point of an outline is 1.
constexpr int64_t kMaxWork = 600000;
constexpr int64_t kPaintWork = 15, kClipWork = 8, kStopWork = 16;
constexpr uint32_t kPixelsOfWork = 16;
constexpr double kMaxArea = 200.0;      // in squares of an em, each shape by its box
constexpr int kMaxBlendDepth = 4;
constexpr unsigned kMaxStops = 256;
constexpr double kMaxReach = 4.0;       // how far from its origin it may go, in em
constexpr uint32_t kMaxStrikeSide = 1024;

// Big-endian values of a table, 0 past its end.
unsigned U8(std::string_view table, size_t at) { return at < table.size() ? static_cast<unsigned char>(table[at]) : 0u; }
unsigned U16(std::string_view table, size_t at) { return U8(table, at) << 8 | U8(table, at + 1); }
int S16(std::string_view table, size_t at) { return static_cast<int16_t>(U16(table, at)); }
uint32_t U24(std::string_view table, size_t at) { return U8(table, at) << 16 | U16(table, at + 1); }
uint32_t U32(std::string_view table, size_t at) { return U16(table, at) << 16 | U16(table, at + 2); }
double Fraction(std::string_view table, size_t at) { return S16(table, at) / 16384.0; }      // F2DOT14

// How many of `count` records of `size` bytes from `at` on the table has.
uint32_t Records(std::string_view table, size_t at, uint32_t count, size_t size) {
    return at < table.size() ? static_cast<uint32_t>(std::min<size_t>(count, (table.size() - at) / size)) : 0;
}

// The record, of those that begin with a glyph's number and ascend by it, for `glyph`; 0 for none.
size_t FindGlyph(std::string_view table, size_t at, uint32_t count, size_t size, unsigned glyph) {
    uint32_t low = 0, high = Records(table, at, count, size);
    while (low < high) {
        const uint32_t middle = low + (high - low) / 2;
        const unsigned found = U16(table, at + middle * size);
        if (found == glyph) return at + middle * size;
        if (found < glyph) low = middle + 1;
        else high = middle;
    }
    return 0;
}

// Measures a glyph in place of drawing it.
class Meter final : public PaintSink {
public:
    explicit Meter(int unitsPerEm) : em_(unitsPerEm) {}

    void PushClip(const Path& path, const Matrix& m) override {
        Box box = whole_;
        const RectF bounds = path.Bounds();
        for (int corner = 0; corner < 4; corner++) {
            double x = 0, y = 0;
            m.Apply((corner & 1) != 0 ? bounds.Right() : bounds.x, (corner & 2) != 0 ? bounds.Bottom() : bounds.y, x, y);
            // Written so that what is no number is out of reach too.
            if (!(x > -kMaxReach * em_ && x < kMaxReach * em_ && y > -kMaxReach * em_ && y < kMaxReach * em_)) reaches_ = false;
            box = { std::min(box.left, x), std::min(box.bottom, y), std::max(box.right, x), std::max(box.top, y) };
        }
        clips_.push_back(box);
    }
    void PopClip() override { clips_.pop_back(); }
    void Fill(const Brush&, const Matrix&) override {
        if (clips_.empty()) {
            // All there is: a side of a blend, whose other side says where it shows.
            if (blends_ == 0) reaches_ = false;
            area_ += 4.0 * em_ * em_;
            return;
        }
        const Box& box = clips_.back();
        area_ += (box.right - box.left) * (box.top - box.bottom);
        drawn_ = { std::min(drawn_.left, box.left), std::min(drawn_.bottom, box.bottom), std::max(drawn_.right, box.right), std::max(drawn_.top, box.top) };
    }
    void BeginBlend() override {
        area_ += 8.0 * em_ * em_;
        deepest_ = std::max(deepest_, ++blends_);
    }
    void BlendSource() override {}
    void EndBlend(PaintBlend) override { blends_--; }

    bool Fits() const {
        return reaches_ && area_ <= kMaxArea * em_ * em_ && deepest_ <= kMaxBlendDepth && drawn_.left < drawn_.right &&
            drawn_.bottom < drawn_.top;
    }
    void TakeBox(ColorFont::Glyph& glyph) const {
        glyph.left = static_cast<float>(drawn_.left);
        glyph.bottom = static_cast<float>(drawn_.bottom);
        glyph.right = static_cast<float>(drawn_.right);
        glyph.top = static_cast<float>(drawn_.top);
    }

private:
    struct Box {
        double left, bottom, right, top;
    };
    static constexpr Box whole_ = { 1e30, 1e30, -1e30, -1e30 };
    const double em_;
    std::vector<Box> clips_;
    Box drawn_ = whole_;
    double area_ = 0;
    int blends_ = 0, deepest_ = 0;
    bool reaches_ = true;
};

} // namespace

struct ColorFont::Walk {
    PaintSink& sink;
    PaintColor ink{ 0, 0, 0, 1 };       // the text's colour
    bool inked = false;                 // it was asked for
    int64_t work = kMaxWork;            // left
    Path path{};                        // PushOutline's, whose room serves the next one
    bool Charge(int64_t taken) { return (work -= taken) >= 0; }
};

std::string_view ColorFont::Table(const char* tag) const {
    const std::string_view file(reinterpret_cast<const char*>(file_->data), file_->size);
    const unsigned count = U16(file, 4);
    for (unsigned index = 0; index < count; index++) {
        const size_t at = 12 + index * 16u;
        if (at + 16 > file.size()) break;
        if (std::memcmp(file.data() + at, tag, 4) != 0) continue;
        const size_t begin = U32(file, at + 8), size = U32(file, at + 12);
        return begin <= file.size() && size <= file.size() - begin ? file.substr(begin, size) : std::string_view();
    }
    return {};
}

std::unique_ptr<const ColorFont> ColorFont::Open(const std::string& path) {
    std::unique_ptr<ColorFont> font(new ColorFont());
    if (!font->Read(path)) return nullptr;
    return font;
}

bool ColorFont::Read(const std::string& path) {
    file_ = OpenFontFile(path);
    if (file_ == nullptr) return false;
    // OS/2's fsType: whether its glyphs may stand in a document, and its outlines or only its pictures.
    const unsigned rights = U16(Table("OS/2"), 8);
    if ((rights & 0xF) == 2) return false;
    unitsPerEm_ = static_cast<int>(U16(Table("head"), 18));
    glyphCount_ = static_cast<uint16_t>(U16(Table("maxp"), 4));
    hmtx_ = Table("hmtx");
    advances_ = static_cast<uint16_t>(Records(hmtx_, 0, U16(Table("hhea"), 34), 4));
    if (unitsPerEm_ < 16 || unitsPerEm_ > 16384 || advances_ == 0) return false;

    const std::string_view maps = Table("cmap");
    const unsigned tables = U16(maps, 2);
    for (unsigned index = 0; index < tables && cmap_.empty(); index++) {
        const size_t at = U32(maps, 8 + index * 8u);
        if (at < maps.size() && U16(maps, at) == 12) cmap_ = maps.substr(at);
    }
    if (cmap_.empty()) return false;

    if ((rights & 0x200) == 0 && file_->face.Open(file_->data, file_->size)) {
        colr_ = Table("COLR");
        cpal_ = Table("CPAL");
    }
    cblc_ = Table("CBLC");
    cbdt_ = Table("CBDT");
    const uint32_t strikes = Records(cblc_, 8, std::min<uint32_t>(U32(cblc_, 4), 64), 48);
    for (uint32_t index = 0; index < strikes; index++) {
        const size_t at = 8 + index * 48u;
        if (U8(cblc_, at + 45) != 0 && (strike_ == 0 || U8(cblc_, at + 45) > U8(cblc_, strike_ + 45))) strike_ = at;     // ppemY
    }
    return !colr_.empty() || strike_ != 0;
}

uint16_t ColorFont::GlyphOf(uint32_t codePoint) const {
    uint32_t low = 0, high = Records(cmap_, 16, U32(cmap_, 12), 12);
    while (low < high) {
        const uint32_t middle = low + (high - low) / 2;
        const size_t at = 16 + size_t(middle) * 12;
        if (codePoint < U32(cmap_, at)) {
            high = middle;
        } else if (codePoint > U32(cmap_, at + 4)) {
            low = middle + 1;
        } else {
            const uint32_t glyph = U32(cmap_, at + 8) + (codePoint - U32(cmap_, at));
            return glyph < glyphCount_ ? static_cast<uint16_t>(glyph) : uint16_t(0);
        }
    }
    return 0;
}

uint16_t ColorFont::Advance(uint16_t glyph) const {
    return static_cast<uint16_t>(U16(hmtx_, size_t(std::min<unsigned>(glyph, advances_ - 1u)) * 4));
}

const ColorFont::Glyph& ColorFont::Look(uint16_t glyph) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto [entry, added] = looked_.try_emplace(glyph);
    Glyph& found = entry->second;
    if (!added) return found;
    const unsigned advance = Advance(glyph);
    if (glyph >= glyphCount_ || advance == 0 || advance > static_cast<unsigned>(unitsPerEm_) * 4u) return found;
    if (FindStrike(glyph, found)) {
        found.drawable = true;
        return found;
    }
    const uint32_t strike = found.work;
    found = Glyph();
    Meter meter(unitsPerEm_);
    Walk walk{ meter };
    if (PaintGlyph(glyph, walk) && meter.Fits()) {
        found.drawable = true;
        found.inked = walk.inked;
        meter.TakeBox(found);
    }
    found.work = strike + static_cast<uint32_t>(kMaxWork - std::max<int64_t>(walk.work, 0));
    return found;
}

std::shared_ptr<const std::string> ColorFont::Indexes(uint16_t glyph, bool last) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto looked = looked_.find(glyph);
    if (looked == looked_.end()) return nullptr;
    std::shared_ptr<const std::string>& kept = looked->second.indexes;
    return last ? std::move(kept) : kept;
}

// ---- COLR ---------------------------------------------------------------------------------------------------------------

PaintColor ColorFont::ColorOf(unsigned entry, double alpha, Walk& walk) const {
    const float share = static_cast<float>(std::clamp(alpha, 0.0, 1.0));
    if (entry == 0xFFFF) {                                                   // the text's colour
        walk.inked = true;
        return { walk.ink.red, walk.ink.green, walk.ink.blue, share * walk.ink.alpha };
    }
    const size_t at = U32(cpal_, 8) + (size_t(U16(cpal_, 12)) + entry) * 4;  // of the first palette: blue, green, red, alpha
    const auto part = [&](size_t index) { return static_cast<float>(U8(cpal_, at + index)) / 255.0f; };
    return { part(2), part(1), part(0), share * part(3) };
}

bool ColorFont::ReadStops(size_t line, bool varies, Brush& brush, Walk& walk) const {
    const unsigned extend = U8(colr_, line), count = U16(colr_, line + 1);
    if (extend != 0 || count == 0 || count > kMaxStops) return false;        // colours that repeat are not drawn
    brush.stops.reserve(count);
    // In the order of their offsets, which nearly all are in; those of one offset as they come.
    for (unsigned index = 0; index < count; index++) {
        const size_t at = line + 3 + size_t(index) * (varies ? 10 : 6);
        brush.stops.push_back({ static_cast<float>(Fraction(colr_, at)), ColorOf(U16(colr_, at + 2), Fraction(colr_, at + 4), walk) });
        for (size_t place = index; place > 0 && brush.stops[place].offset < brush.stops[place - 1].offset; place--) std::swap(brush.stops[place], brush.stops[place - 1]);
    }
    return true;
}

// The paint of a glyph in COLR's BaseGlyphList, 0 for none.
size_t ColorFont::BasePaint(uint16_t glyph) const {
    if (U16(colr_, 0) == 0) return 0;
    const size_t list = U32(colr_, 14);
    const size_t record = list != 0 ? FindGlyph(colr_, list + 4, U32(colr_, list), 6, glyph) : 0;
    return record != 0 ? list + U32(colr_, record + 2) : 0;
}

// Paints what the table at `at` describes. A variable font's formats are drawn as its default instance: they are the others
// with the place of their deltas behind.
bool ColorFont::PaintAt(size_t at, const Matrix& m, int depth, Walk& walk) const {
    if (depth > kMaxDepth || !walk.Charge(kPaintWork) || at >= colr_.size()) return false;
    const auto word = [&](size_t offset) { return static_cast<double>(S16(colr_, at + offset)); };
    const auto fraction = [&](size_t offset) { return Fraction(colr_, at + offset); };
    // What the table paints, moved, scaled or slanted first.
    const auto through = [&](const Matrix& change) { return PaintAt(at + U24(colr_, at + 1), change.Multiply(m), depth + 1, walk); };
    const auto scaled = [&](double x, double y, double centerX, double centerY) {
        return through({ x, 0, 0, y, centerX - x * centerX, centerY - y * centerY });
    };
    const unsigned format = U8(colr_, at);
    switch (format) {
    case 1: {                       // ColrLayers
        const size_t list = U32(colr_, 18);
        const uint32_t first = U32(colr_, at + 2), layers = Records(colr_, list + 4, U32(colr_, list), 4), count = U8(colr_, at + 1);
        if (list == 0 || first > layers || count > layers - first) return false;
        for (uint32_t index = 0; index < count; index++) {
            if (!PaintAt(list + U32(colr_, list + 4 + size_t(first + index) * 4), m, depth + 1, walk)) return false;
        }
        return true;
    }
    case 2: case 3: {               // Solid
        Brush brush;
        brush.color = ColorOf(U16(colr_, at + 1), fraction(3), walk);
        walk.sink.Fill(brush, m);
        return true;
    }
    case 4: case 5: {               // LinearGradient
        Brush brush;
        brush.kind = Brush::Kind::Linear;
        if (!ReadStops(at + U24(colr_, at + 1), format == 5, brush, walk) || !walk.Charge(static_cast<int64_t>(brush.stops.size()) * kStopWork)) return false;
        brush.x0 = word(4);
        brush.y0 = word(6);
        // Its colours change across the line from the first point to the third: the second one's place on the normal of that.
        const double x = word(8) - brush.x0, y = word(10) - brush.y0;
        const double normalX = word(14) - brush.y0, normalY = brush.x0 - word(12), square = normalX * normalX + normalY * normalY;
        const double along = square > 0 ? (x * normalX + y * normalY) / square : 0;
        brush.x1 = brush.x0 + (square > 0 ? along * normalX : x);
        brush.y1 = brush.y0 + (square > 0 ? along * normalY : y);
        walk.sink.Fill(brush, m);
        return true;
    }
    case 6: case 7: {               // RadialGradient
        Brush brush;
        brush.kind = Brush::Kind::Radial;
        if (!ReadStops(at + U24(colr_, at + 1), format == 7, brush, walk) || !walk.Charge(static_cast<int64_t>(brush.stops.size()) * kStopWork)) return false;
        brush.x0 = word(4);
        brush.y0 = word(6);
        brush.r0 = U16(colr_, at + 8);
        brush.x1 = word(10);
        brush.y1 = word(12);
        brush.r1 = U16(colr_, at + 14);
        walk.sink.Fill(brush, m);
        return true;
    }
    case 10: {                      // Glyph
        if (!PushOutline(U16(colr_, at + 4), m, walk)) return false;
        const bool painted = PaintAt(at + U24(colr_, at + 1), m, depth + 1, walk);
        walk.sink.PopClip();
        return painted;
    }
    case 11: {                      // ColrGlyph
        const size_t paint = BasePaint(static_cast<uint16_t>(U16(colr_, at + 1)));
        return paint != 0 && PaintAt(paint, m, depth + 1, walk);
    }
    case 12: case 13: {             // Transform
        const size_t change = at + U24(colr_, at + 4);
        const auto fixed = [&](size_t index) { return static_cast<int32_t>(U32(colr_, change + index * 4)) / 65536.0; };
        return through({ fixed(0), fixed(1), fixed(2), fixed(3), fixed(4), fixed(5) });
    }
    case 14: case 15: return through(Matrix::Translate(word(4), word(6)));
    case 16: case 17: return scaled(fraction(4), fraction(6), 0, 0);
    case 18: case 19: return scaled(fraction(4), fraction(6), word(8), word(10));
    case 20: case 21: return scaled(fraction(4), fraction(4), 0, 0);
    case 22: case 23: return scaled(fraction(4), fraction(4), word(6), word(8));
    case 32: {                      // Composite
        const unsigned mode = U8(colr_, at + 4);
        const PaintBlend blend = mode == 5 ? PaintBlend::In : mode == 20 ? PaintBlend::SoftLight : PaintBlend::Over;
        if (blend == PaintBlend::Over && mode != 3) return false;
        walk.sink.BeginBlend();
        bool painted = PaintAt(at + U24(colr_, at + 5), m, depth + 1, walk);
        walk.sink.BlendSource();
        painted = painted && PaintAt(at + U24(colr_, at + 1), m, depth + 1, walk);
        walk.sink.EndBlend(blend);
        return painted;
    }
    default: return false;          // sweeps, turns and slants
    }
}

// Clips to an outline of the font; false for none, and past the glyph's work.
bool ColorFont::PushOutline(unsigned glyph, const Matrix& m, Walk& walk) const {
    if (!RayoMd::Raster::GlyphOutline(file_->face, static_cast<uint16_t>(glyph), walk.path) ||
        !walk.Charge(static_cast<int64_t>(walk.path.Points().size()) + kClipWork)) {
        return false;
    }
    walk.sink.PushClip(walk.path, m);
    return true;
}

void ColorFont::Paint(uint16_t glyph, PaintSink& sink, const PaintColor& ink) const {
    Walk walk{ sink, ink };
    PaintGlyph(glyph, walk);
}

bool ColorFont::PaintGlyph(uint16_t glyph, Walk& walk) const {
    if (const size_t paint = BasePaint(glyph)) return PaintAt(paint, Matrix(), 0, walk);
    // Layers of one colour each, the lowest first.
    const size_t base = FindGlyph(colr_, U32(colr_, 4), U16(colr_, 2), 6, glyph);
    if (base == 0) return false;
    const unsigned count = U16(colr_, base + 4);
    for (unsigned index = 0; index < count; index++) {
        const size_t layer = U32(colr_, 8) + (size_t(U16(colr_, base + 2)) + index) * 4;
        if (!walk.Charge(kPaintWork) || !PushOutline(U16(colr_, layer), Matrix(), walk)) return false;
        Brush brush;
        brush.color = ColorOf(U16(colr_, layer + 2), 1, walk);
        walk.sink.Fill(brush, Matrix());
        walk.sink.PopClip();
    }
    return count != 0;
}

// ---- CBDT ---------------------------------------------------------------------------------------------------------------

bool ColorFont::FindStrike(uint16_t glyph, Glyph& found) const {
    if (strike_ == 0) return false;
    const size_t array = U32(cblc_, strike_);
    const uint32_t count = Records(cblc_, array, std::min<uint32_t>(U32(cblc_, strike_ + 8), 4096), 8);
    for (uint32_t index = 0; index < count; index++) {
        const size_t entry = array + size_t(index) * 8;
        const unsigned first = U16(cblc_, entry);
        if (glyph < first || glyph > U16(cblc_, entry + 2)) continue;
        // Where the glyph's data is: offsets of four bytes or of two.
        const size_t table = array + U32(cblc_, entry + 4);
        const unsigned format = U16(cblc_, table), data = U16(cblc_, table + 2);
        const size_t place = table + 8 + size_t(glyph - first) * (format == 1 ? 4 : 2);
        const size_t begin = format == 1 ? U32(cblc_, place) : U16(cblc_, place), end = format == 1 ? U32(cblc_, place + 4) : U16(cblc_, place + 2);
        if ((format != 1 && format != 3) || (data != 17 && data != 18) || end <= begin) return false;
        // Its height, width and bearings, then a PNG.
        const size_t at = U32(cblc_, table + 4) + begin, png = at + (data == 17 ? 9 : 12);
        const uint32_t size = U32(cbdt_, png - 4);
        if (png > cbdt_.size() || size > cbdt_.size() - png || size < 33) return false;
        found.png = cbdt_.substr(png, size);
        if (U32(found.png, 16) - 1 >= kMaxStrikeSide || U32(found.png, 20) - 1 >= kMaxStrikeSide) return false;
        found.work = U32(found.png, 16) * U32(found.png, 20) / kPixelsOfWork;
        const float unit = static_cast<float>(unitsPerEm_) / static_cast<float>(U8(cblc_, strike_ + 45));
        const int height = static_cast<int>(U8(cbdt_, at)), width = static_cast<int>(U8(cbdt_, at + 1));
        const int left = static_cast<int8_t>(U8(cbdt_, at + 2)), top = static_cast<int8_t>(U8(cbdt_, at + 3));
        found.left = static_cast<float>(left) * unit;
        found.right = static_cast<float>(left + width) * unit;
        found.top = static_cast<float>(top) * unit;
        found.bottom = static_cast<float>(top - height) * unit;
        PngParts parts;
        if (!ReadPngParts(found.png, parts)) return false;
        uint64_t budget = uint64_t(kMaxStrikeSide) * kMaxStrikeSide;
        if (parts.Indexed()) {
            const auto indexes = std::make_shared<std::string>();
            if (!ReadPngIndexes(parts, *indexes, budget)) return false;
            if (looked_.size() <= kMaxIndexes) found.indexes = indexes;
        } else {
            RayoMd::Raster::Image image;
            if (!DecodePng(found.png, image, budget)) return false;
        }
        const float reach = static_cast<float>(kMaxReach) * static_cast<float>(unitsPerEm_);
        return width != 0 && height != 0 && found.right < reach && found.top < reach && found.left > -reach && found.bottom > -reach;
    }
    return false;
}

} // namespace TinyPdf::Internal
