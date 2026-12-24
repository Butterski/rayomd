// SPDX-License-Identifier: Apache-2.0
#include "page_text.h"

#include "cff.h"
#include "face_files.h"
#include "math_layout.h"
#include "right_text.h"
#include "../common/compiler.h"
#include "../common/exact_math.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <vector>

namespace TinyPdf::Internal {
namespace {

namespace R = RayoMd::Raster;
namespace ExactMath = RayoMd::ExactMath;

// Letters up to this many pixels an em are drawn as masks; larger, turned and outlined ones as paths.
constexpr double kMaxMaskSize = 256.0;
// The masks kept for the process: a page of text shows a few hundred, one of CJK text some thousands.
constexpr size_t kMaskStoreBytes = size_t(32) << 20;
// What the masks of a page that is kept to be drawn in bands may take.
constexpr size_t kMaxPageMaskBytes = size_t(16) << 20;
// Where a family has no such face: bold is drawn twice this many points apart, as the PDF's own bold is
// (PaintText), and italics lean by this much.
constexpr double kBoldShift = 0.28;
constexpr double kItalicSlant = 0.21;

R::GlyphStore& MaskStore() {
    static R::GlyphStore* const store = new R::GlyphStore(kMaskStoreBytes);   // helper threads may outlive statics
    return *store;
}

// An outline of cff.h as a path.
struct PathSink final : Cff::OutlineSink {
    PathSink(R::Path& to, const R::Matrix& matrix) : path(to), m(matrix) {}
    void Move(double x, double y) override {
        const R::PointF p = Point(x, y);
        path.MoveTo(p.x, p.y);
    }
    void Line(double x, double y) override {
        const R::PointF p = Point(x, y);
        path.LineTo(p.x, p.y);
    }
    void Curve(double x1, double y1, double x2, double y2, double x3, double y3) override {
        const R::PointF a = Point(x1, y1), b = Point(x2, y2), c = Point(x3, y3);
        path.CubicTo(a.x, a.y, b.x, b.y, c.x, c.y);
    }
    void Close() override { path.Close(); }

    R::PointF Point(double x, double y) const {
        double px = 0, py = 0;
        m.Apply(x, y, px, py);
        return { static_cast<float>(px), static_cast<float>(py) };
    }

    R::Path& path;
    const R::Matrix m;
};

// A FontMatrix entry of a CFF font (its operands and operator); false when it has none that maps onto a
// plane.
bool FontMatrix(std::string_view entry, R::Matrix& matrix) {
    Cff::DictEntry read;
    size_t count = 0;
    if (entry.empty() || !Cff::ParseDict(entry, &read, 1, count) || count != 1 || read.operandCount != 6) return false;
    const double* const v = read.operands;
    for (int k = 0; k < 6; k++) {
        if (!(v[k] > -1e6 && v[k] < 1e6)) return false;
    }
    const R::Matrix m{ v[0], v[1], v[2], v[3], v[4], v[5] };
    R::Matrix inverse;
    if (!m.Invert(inverse)) return false;
    matrix = m;
    return true;
}

// The units of a glyph's charstring to ems: the font's FontMatrix, for a CID-keyed font after that of
// the glyph's font DICT.
R::Matrix CharstringToEm(const Cff::CffFont& font, uint16_t glyph) {
    R::Matrix top{ 0.001, 0, 0, 0.001, 0, 0 };
    const bool hasTop = FontMatrix(font.fontMatrix, top);
    if (!font.cidKeyed) return top;
    R::Matrix own;
    const uint8_t dict = font.FdFor(glyph);
    if (dict >= font.fds.size() || !FontMatrix(font.fds[dict].fontMatrix, own)) return top;
    return hasTop ? own.Multiply(top) : own;
}

} // namespace

// What draws one of a page's fonts.
struct PageFonts::Face {
    uint32_t id = 0;                      // GlyphKey::face; 0: there is none
    bool wide = false;                    // two bytes a code
    const uint16_t* glyphs = nullptr;     // by code; null: a formula's font, whose glyphs are its codes
    uint16_t none = 0;                    // the glyph of a code `glyphs` has 0 for
    const uint16_t* advances = nullptr;   // by one-byte code, in 1/1000 em
    DocumentFont document;                // of two-byte codes: their advances
    // The outlines: of one of these.
    const R::FontFace* sfnt = nullptr;
    const Cff::CffFont* cff = nullptr;
    int math = -1;
    double scale = 1.0;                   // of the glyphs, for a family wider or narrower than Helvetica
    double slant = 0.0;
    bool twice = false;                   // bold of a regular face
    bool centred = false;                 // proportional letters in a monospaced font's cells
    const float* widths = nullptr;        // a centred face's own advances by code, in ems

    // The glyph of a code: 0 for one that is not drawn.
    uint16_t Glyph(uint32_t code) const {
        if (glyphs == nullptr) return static_cast<uint16_t>(code);
        const uint16_t glyph = glyphs[code];
        return glyph != 0 ? glyph : none;
    }
    double Advance(uint32_t code) const {
        if (wide) return document.width(document.font, static_cast<uint16_t>(code)) * 0.001;
        if (math >= 0) return MathGlyphAdvance(math, code) * 0.001;
        return advances[code] * 0.001;
    }
    // Where a centred glyph starts in its cell, in ems.
    double Inset(uint32_t code) const {
        return centred ? (Advance(code) - scale * widths[code]) * 0.5 : 0.0;
    }

    // `glyph`'s outline in ems, y up; empty for one without.
    void Outline(uint16_t glyph, R::Path& path) const {
        path.Clear();
        if (document.right == nullptr || glyph < document.glyphCount) {
            if (!Append(glyph, R::Matrix{ scale, 0, scale * slant, scale, 0, 0 }, path)) path.Clear();
            return;
        }
        // One built of others, each at its place.
        const RightText::Code* const code = document.right->Built(document.rightFace, glyph);
        const double unit = 1.0 / document.right->UnitsPerEm(document.rightFace);
        for (size_t part = 0; code != nullptr && part < code->glyphCount; part++) {
            const RightText::Glyph& own = document.right->GlyphsOf(*code)[part];
            Append(own.id, R::Matrix::Translate(own.x * unit, own.y * unit), path);
        }
    }
    // Adds the outline of a glyph of the font to `path`; false when it cannot be read.
    bool Append(uint16_t glyph, const R::Matrix& shape, R::Path& path) const {
        bool read = false;
        if (sfnt != nullptr) {
            const double unit = 1.0 / sfnt->UnitsPerEm();
            read = R::AddGlyphOutline(*sfnt, glyph, path, R::Matrix::Scale(unit, unit).Multiply(shape));
        } else if (cff != nullptr) {
            std::string charstring;
            PathSink sink(path, CharstringToEm(*cff, glyph).Multiply(shape));
            read = Cff::Desubroutinize(*cff, glyph, charstring) && Cff::ReadOutline(charstring, sink);
        } else if (math >= 0) {
            PathSink sink(path, R::Matrix::Scale(0.001, 0.001));
            read = MathGlyphOutline(math, glyph, sink);
        }
        return read;
    }
};

// Faces for the five standard fonts of a page, /F1 to /F5, in WinAnsiEncoding.
struct PageFonts::LatinFaces {
    enum : size_t { kRegular, kBold, kMono, kItalic, kBoldItalic, kCount };

    Face faces[kCount];
    uint16_t glyphs[kCount][256] = {};
    float widths[256] = {};   // Face::widths of the monospaced style
    std::unique_ptr<FaceFile> files[kCount];
    R::FontFace own;   // of a document's font

    // The advances by code of Helvetica's faces and Courier, or of Times'.
    static const uint16_t (&Advances(bool serif, size_t style))[256] {
        static const struct Table {
            uint16_t advances[2][kCount][256] = {};
            Table() {
                static constexpr unsigned kStyles[kCount] = { 0, 1, 0, 2, 3 };   // the bold and italic bits
                for (int family = 0; family < 2; family++) {
                    for (size_t style = 0; style < kCount; style++) {
                        const uint16_t* const widths = StandardTextWidths(family == 1, kStyles[style]);
                        for (int code = 32; code < 256; code++) {
                            const uint16_t width = widths[code - 32];
                            advances[family][style][code] = style == kMono && width != 0 ? static_cast<uint16_t>(600) : width;
                        }
                    }
                }
            }
        } table;
        return table.advances[serif][style];
    }
    bool serif = false;   // Times' advances

    // The code point of a WinAnsi code, 0 for one without a glyph.
    static uint32_t CodePoint(int code) {
        if (code < 0x20 || code == 0x7F) return 0;
        const char text = static_cast<char>(code);
        const std::string utf8 = RayoMd::Text::WinAnsiToUtf8(std::string_view(&text, 1));
        uint32_t codePoint = static_cast<unsigned char>(text);
        size_t length = 0;
        if (utf8.size() > 1 && !RayoMd::Text::DecodeUtf8(utf8, 0, codePoint, length)) return 0;
        return codePoint;
    }

    // Style `style` drawn with `sfnt` or `cff`: glyphOf(codePoint) and widthOf(codePoint, glyph) in ems. The
    // size is set so that the letters a to z take the width they take in the standard font.
    template <typename GlyphOf, typename WidthOf>
    void Set(size_t style, uint32_t id, const R::FontFace* sfnt, const Cff::CffFont* cff, const GlyphOf& glyphOf, const WidthOf& widthOf) {
        Face& face = faces[style];
        face.id = id;
        face.sfnt = sfnt;
        face.cff = cff;
        face.glyphs = glyphs[style];
        face.advances = Advances(serif, style);
        double wanted = 0.0, has = 0.0;
        for (int code = 0; code < 256; code++) {
            const uint32_t codePoint = CodePoint(code);
            glyphs[style][code] = codePoint != 0 ? glyphOf(codePoint) : static_cast<uint16_t>(0);
            if (face.centred) widths[code] = static_cast<float>(widthOf(codePoint, glyphs[style][code]));
            if (code < 'a' || code > 'z') continue;
            wanted += face.advances[code] * 0.001;
            has += widthOf(codePoint, glyphs[style][code]);
        }
        if (style == kMono && face.centred) {   // a proportional face, as large as the text around
            face.scale = faces[kRegular].scale;
            face.widths = widths;
            return;
        }
        const double ratio = has > 0.0 ? std::max(0.8, std::min(1.25, wanted / has)) : 1.0;
        face.scale = ratio > 0.99 && ratio < 1.01 ? 1.0 : ratio;
    }

    // The faces of the system's files; false when it has no sans family.
    bool Load(bool times) {
        serif = times;
        std::string paths[kFaceStyles];
        if (times) files[kRegular] = OpenSystemFamily(FontKind::Serif, paths);
        if (files[kRegular] == nullptr) files[kRegular] = OpenSystemFamily(FontKind::Sans, paths);
        if (files[kRegular] == nullptr) return false;
        files[kBold] = OpenFaceFile(paths[kBoldFace]);
        files[kItalic] = OpenFaceFile(paths[kItalicFace]);
        files[kBoldItalic] = OpenFaceFile(paths[kBoldItalicFace]);
        std::string mono[kFaceStyles];
        if (!times) files[kMono] = OpenSystemFamily(FontKind::Mono, mono);
        for (size_t style = 0; style < kCount; style++) {
            // Without a file of its own a style is drawn in the nearest there is.
            const FaceFile* file = files[style].get();
            Face& face = faces[style];
            if (file == nullptr) {
                face.slant = style == kItalic || style == kBoldItalic ? kItalicSlant : 0.0;
                face.twice = style == kBold || (style == kBoldItalic && files[kBold] == nullptr);
                face.centred = style == kMono;
                file = files[style == kBoldItalic && files[kBold] != nullptr ? kBold : kRegular].get();
            }
            const R::FontFace& sfnt = file->face;
            Set(style, static_cast<uint32_t>((times ? 11 : 1) + style), &sfnt, nullptr,
                [&](uint32_t codePoint) { return sfnt.GlyphForCodePoint(codePoint); },
                [&](uint32_t, uint16_t glyph) { return static_cast<double>(sfnt.AdvanceWidth(glyph)) / sfnt.UnitsPerEm(); });
        }
        return true;
    }

    // All five styles in one font of the document's kind; `id` the first of five.
    void Take(const DocumentFont& font, uint32_t id) {
        if (font.cff == nullptr && !own.Open(reinterpret_cast<const uint8_t*>(font.file.data()), font.file.size())) return;
        for (size_t style = 0; style < kCount; style++) {
            Face& face = faces[style];
            face.slant = style == kItalic || style == kBoldItalic ? kItalicSlant : 0.0;
            face.twice = style == kBold || style == kBoldItalic;
            face.centred = style == kMono;
            Set(style, id + static_cast<uint32_t>(style), font.cff == nullptr ? &own : nullptr, font.cff,
                [&](uint32_t codePoint) { return codePoint < 0x10000 ? font.glyphs[codePoint] : static_cast<uint16_t>(0); },
                [&](uint32_t codePoint, uint16_t) { return font.width(font.font, static_cast<uint16_t>(codePoint)) * 0.001; });
        }
    }

    // The system's faces, read once a process; null when it has none.
    static const LatinFaces* System() {
        static const LatinFaces* const system = [] {
            auto* const read = new LatinFaces;
            if (read->Load(false)) return static_cast<const LatinFaces*>(read);
            delete read;
            return static_cast<const LatinFaces*>(nullptr);
        }();
        return system;
    }
    // The same of Times', for a deck in a serif theme.
    static const LatinFaces* Times() {
        static const LatinFaces* const times = [] {
            auto* const read = new LatinFaces;
            if (read->Load(true)) return static_cast<const LatinFaces*>(read);
            delete read;
            return static_cast<const LatinFaces*>(nullptr);
        }();
        return times;
    }
};

// The faces by PageFonts::Number.
struct PageFonts::Faces {
    enum : int { kText = 0, kHelvetica = kDocumentFonts, kMath, kTimes = kMath + kMathFontCount, kCount = kTimes + 5 };

    Face owned[kCount];                  // the document's and the formulas'
    const Face* shown[kCount] = {};
    R::FontFace sfnt[kDocumentFonts];    // the document's
    std::unique_ptr<LatinFaces> latin;   // the standard fonts drawn in the document's kind of font
};

PageFonts::PageFonts(const DocumentFont (&document)[kDocumentFonts], const DocumentFont& fallback, bool serif) : faces_(new Faces) {
    Faces& f = *faces_;
    // Face numbers: 1 to 5 the system's, 6 to 10 the formulas', 11 to 15 the system's serifs, then eight for each load of a font.
    const auto idOf = [](const DocumentFont& font) { return static_cast<uint32_t>(16 + font.load * 8); };
    for (int face = 0; face < kMathFontCount; face++) {
        Face& math = f.owned[Faces::kMath + face];
        math.id = static_cast<uint32_t>(6 + face);
        math.math = face;
        f.shown[Faces::kMath + face] = &math;
    }
    const LatinFaces* latin = LatinFaces::System();
    if (latin == nullptr && fallback.font != nullptr) {
        f.latin.reset(new LatinFaces);
        f.latin->Take(fallback, idOf(fallback));
        latin = f.latin.get();
    }
    if (latin != nullptr) f.shown[Faces::kHelvetica] = &latin->faces[LatinFaces::kRegular];
    if (serif) {
        const LatinFaces* const times = LatinFaces::Times();
        for (size_t style = 0; style < LatinFaces::kCount; style++) {
            if (times != nullptr || latin != nullptr) f.shown[Faces::kTimes + style] = &(times != nullptr ? times : latin)->faces[style];
        }
    }
    if (document[0].font == nullptr) {
        for (size_t style = 0; latin != nullptr && style < LatinFaces::kCount; style++) f.shown[Faces::kText + style] = &latin->faces[style];
        return;
    }
    for (int number = 0; number < kDocumentFonts; number++) {
        const DocumentFont& font = document[number];
        if (font.font == nullptr) continue;
        if (font.cff == nullptr && !f.sfnt[number].Open(reinterpret_cast<const uint8_t*>(font.file.data()), font.file.size())) continue;
        Face& face = f.owned[Faces::kText + number];
        face.id = idOf(font) + 7;
        face.wide = true;
        face.document = font;
        face.glyphs = font.glyphs;
        face.none = font.glyphs[static_cast<unsigned char>('?')];
        face.cff = font.cff;
        face.sfnt = font.cff == nullptr ? &f.sfnt[number] : nullptr;
        f.shown[Faces::kText + number] = &face;
    }
}

PageFonts::~PageFonts() = default;

bool PageFonts::SystemHasFaces() {
    return LatinFaces::System() != nullptr;
}

int PageFonts::Number(std::string_view name) {
    if (name.size() != 2) return -1;
    if (name[0] == 'F' && name[1] >= '1' && name[1] < '1' + kDocumentFonts) return Faces::kText + (name[1] - '1');
    if (name == "FN") return Faces::kHelvetica;
    if (name[0] == 'S' && name[1] >= '1' && name[1] <= '5') return Faces::kTimes + (name[1] - '1');
    if (name[0] == 'M' && name[1] >= '1' && name[1] <= '5') return Faces::kMath + (name[1] - '1');
    return -1;
}

PageText::PageText(const PageFonts& fonts, const std::atomic<bool>* cancel) : fonts_(fonts), masks_(MaskStore(), cancel) {}

// The letters of `key`'s face, size and slant by their codes.
PageText::Strike& PageText::StrikeOf(const R::GlyphKey& key) {
    Strike* strike = nullptr;
    for (Strike& known : strikes_) {
        if (known.face != key.face || known.size64 != key.size64 || known.slant != key.slant) continue;
        if (known.generation == masks_.Generation()) return known;
        strike = &known;
    }
    if (strike == nullptr) {
        if (strikes_.size() == kMaxStrikes) strikes_.clear();
        strikes_.emplace_back();
        strike = &strikes_.back();
    }
    *strike = Strike{ key.face, key.size64, key.slant, masks_.Generation(), {} };
    return *strike;
}

void PageText::Show(ContentPainter& painter, const std::string& bytes) {
    const ContentState& s = painter.State();
    const PageFonts::Face* const face = s.font >= 0 ? fonts_.faces_->shown[s.font] : nullptr;
    if (face == nullptr || !(s.fontSize > 0.0)) return;
    // Ems to user space, and to pixels (y down).
    const R::Matrix toUser = R::Matrix::Scale(s.fontSize, s.fontSize).Multiply(painter.textMatrix);
    const R::Matrix toDevice = toUser.Multiply(s.ctm);
    const double spacing = s.spacing / s.fontSize;
    const bool fill = s.render == 0 || s.render == 2, stroke = s.render == 1 || s.render == 2;

    // Upright letters, leaning or not, are masks: as wide as high within a five-hundredth, which a form
    // scaled into its place may miss by its operands' rounding.
    R::GlyphKey key;
    bool masks = fill && !stroke && toDevice.b == 0.0 && toDevice.a > 0.0 && toDevice.a <= kMaxMaskSize &&
        toDevice.a + toDevice.d <= 0.002 * toDevice.a && toDevice.a + toDevice.d >= -0.002 * toDevice.a &&
        toDevice.e > -1e6 && toDevice.e < 1e6 && toDevice.f > -1e6 && toDevice.f < 1e6;
    if (masks) {
        const double slant = toDevice.c / toDevice.a * 100.0;
        const double whole = ExactMath::Floor(slant + 0.5);
        masks = whole >= 0.0 && whole <= 60.0 && slant - whole < 0.05 && whole - slant < 0.05;
        key.face = face->id;
        key.slant = static_cast<uint8_t>(masks ? whole : 0.0);
        key.size64 = static_cast<uint32_t>(ExactMath::LlRound(toDevice.a * 64.0));
    }
    Strike* const strike = masks && !face->wide ? &StrikeOf(key) : nullptr;
    const R::Paint paint = s.FillPaint();
    R::Canvas& canvas = painter.Canvas();
    R::MaskPlace line[64];   // masks not drawn yet
    size_t placed = 0;
    const auto draw = [&] {
        if (placed != 0) canvas.DrawMasks(line, placed, paint.color);
        placed = 0;
    };
    const int baseline = masks ? static_cast<int>(ExactMath::Floor(toDevice.f + 0.5)) : 0;
    const double boldShift = face->twice ? kBoldShift * s.ctm.a : 0.0;   // pixels
    double pen = 0.0;   // ems
    const size_t step = face->wide ? 2 : 1;
    for (size_t at = 0; at + step <= bytes.size(); at += step) {
        const auto byte = [&bytes](size_t index) { return static_cast<uint32_t>(static_cast<unsigned char>(bytes[index])); };
        const uint32_t code = step == 2 ? byte(at) << 8 | byte(at + 1) : byte(at);
        const uint16_t glyph = face->Glyph(code);
        if (glyph != 0 && (fill || stroke)) {
            const double x = pen + face->Inset(code);
            bool masked = masks;
            for (int pass = 0; pass <= (face->twice ? 1 : 0); pass++) {
                if (masked) {
                    const double left = toDevice.e + x * toDevice.a + pass * boldShift + 0.125;   // to the nearest quarter
                    if (!(left > -1e6 && left < 1e6)) break;
                    int whole = static_cast<int>(left);
                    whole -= static_cast<double>(whole) > left;
                    key.glyph = glyph;
                    key.phase = static_cast<uint8_t>(static_cast<int>((left - whole) * 4.0) & 3);
                    uint16_t* const place = strike != nullptr ? &strike->places[code * 4 + key.phase] : nullptr;
                    const R::GlyphCache::Glyph& mask = place != nullptr && *place != 0
                        ? masks_.At(*place - 1u) : masks_.Get(key, [&](R::Path& path) { face->Outline(glyph, path); });
                    if (place != nullptr && *place == 0) *place = static_cast<uint16_t>(std::min<uint32_t>(masks_.Place(mask) + 1, 0xFFFF) % 0xFFFF);
                    masked = !mask.asPath;
                    if (masked) {
                        if (mask.width == 0) break;
                        const int x0 = whole + mask.left, y0 = baseline + mask.top;
                        if (x0 != static_cast<int16_t>(x0) || y0 != static_cast<int16_t>(y0)) break;   // beyond any page
                        if (placed == std::size(line)) draw();
                        line[placed++] = { mask.alpha, mask.id, static_cast<int16_t>(x0), static_cast<int16_t>(y0), mask.width, mask.height };
                        continue;
                    }
                }
                face->Outline(glyph, outline_);
                if (outline_.Empty()) break;
                draw();
                const R::Matrix place = R::Matrix::Translate(x + pass * kBoldShift / s.fontSize, 0.0).Multiply(toUser);
                if (fill) canvas.FillPath(outline_, place.Multiply(s.ctm), R::FillRule::NonZero, paint);
                if (stroke) canvas.StrokePath(outline_.Transformed(place), s.ctm, s.style, s.StrokePaint());
            }
        }
        pen += face->Advance(code) + spacing;
    }
    draw();
    R::DisplayList* const list = canvas.Recording();
    if (list != nullptr && masks_.PageBytes() > kMaxPageMaskBytes) list->Fail();
    if (list == nullptr || !list->Whole()) masks_.Release();
    painter.textMatrix = R::Matrix::Translate(pen * s.fontSize, 0.0).Multiply(painter.textMatrix);
}

} // namespace TinyPdf::Internal
