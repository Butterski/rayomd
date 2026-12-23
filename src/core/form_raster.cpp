// SPDX-License-Identifier: Apache-2.0
#include "form_raster.h"

#include "access_policy.h"
#include "content_painter.h"
#include "export_shared.h"
#include "face_files.h"
#include "helper_pool.h"
#include "image_cache.h"
#include "indexed_png.h"
#include "math_layout.h"
#include "png_codec.h"
#include "rayomd_pdf_source.h"
#include "../raster/display_list.h"
#include "../raster/glyph_masks.h"
#include "../common/compiler.h"
#include "../common/exact_math.h"
#include "../common/text_utils.h"
#include "../common/thread_object.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal {
namespace {

namespace R = RayoMd::Raster;
namespace ExactMath = RayoMd::ExactMath;

constexpr uint64_t kMaxPicturePixels = uint64_t(1) << 24;   // 4,096 x 4,096
constexpr uint64_t kMaxBuildPixels = uint64_t(1) << 28;
constexpr uint64_t kMaxDecodedPixels = uint64_t(1) << 30;   // as the PDF's kDecodeBudgetPixels
constexpr uint32_t kMaxOperators = 1u << 21;
constexpr uint32_t kMaxGlyphs = 1u << 18;
// Letters up to so many pixels an em are drawn as masks, kept from picture to picture of a build.
constexpr double kMaxMaskSize = 128.0;
constexpr size_t kMaskBytes = size_t(2) << 20;
// What the masks of a picture may take that is kept before it is drawn.
constexpr size_t kMaxPictureMaskBytes = size_t(8) << 20;
// A picture in a palette's colours is drawn and encoded in bands of about so many bytes, as a page is
// (page_raster.cpp): in the second-level cache, and one of 0.6 megapixels touches 40 pages in place of 150.
constexpr size_t kBandBytes = size_t(128) << 10;
// A form of more operators than this is drawn whole: the calls kept of 400,000 shapes took 70 MB.
constexpr size_t kMaxKeptContent = size_t(1) << 20;

// What drawing a picture and writing its PNG keep from picture to picture on a thread: the canvas
// (its rasterizer's cells and masks), the calls that draw the picture, a band of a palette's entries or all
// its pixels, and the PNG's rows being filtered. What passes kKeptBytes is let go after the picture.
constexpr size_t kKeptBytes = size_t(8) << 20;

struct Kept {
    R::Canvas canvas;
    std::unique_ptr<R::Palette> palette;   // 12 KB, which every thread of a process would take here
    R::DisplayList list;
    Region pixels;   // or a palette's entries
    PngRows rows;

    void Trim() {
        pixels.Trim(kKeptBytes);
        canvas.Trim(kKeptBytes);
        list.Trim(kKeptBytes);
    }
};

Kept& ThreadKept() {
    RAYOMD_THREAD_OBJECT(Kept, kept);
    return kept;
}

// ---- fonts ------------------------------------------------------------------------------------
struct Fonts {
    std::unique_ptr<FaceFile> regular;
    std::unique_ptr<FaceFile> bold;

    // The theme's font, RAYOMD_FONT, then the system's sans family: a face of TrueType outlines, the
    // bold one of its pair where there is one.
    void Load(const PdfOptions& options) {
        const std::string& themeFont = options.theme.fontPath;
        bool local = true;
#ifdef _WIN32
        local = IsLocalThemeFile(themeFont) && (options.theme.fontBoldPath.empty() || IsLocalThemeFile(options.theme.fontBoldPath));
#endif
        if (local && (regular = OpenFaceFile(themeFont)) != nullptr) {
            bold = OpenFaceFile(options.theme.fontBoldPath);
            return;
        }
        if (const char* chosen = std::getenv("RAYOMD_FONT")) {
            if ((regular = OpenFaceFile(chosen)) != nullptr) return;
        }
        std::string paths[kFaceStyles];
        regular = OpenSystemFamily(FontKind::Sans, paths);
        bold = OpenFaceFile(paths[kBoldFace]);
    }

    // What tells the faces apart from build to build: their files' paths and stamps.
    void AppendIdentity(std::string& key) const {
        for (const FaceFile* face : { regular.get(), bold.get() }) {
            if (face != nullptr) {
                key += face->path;
                key.append(reinterpret_cast<const char*>(&face->stamp), sizeof face->stamp);
            }
            key += '\0';
        }
    }
};

// ---- the pictures this process drew -------------------------------------------------------------
// FormRasterizer::DrawSvg's PNGs, by the faces, the scale and the SVG's bytes: what the drawing took
// of the build's budgets with each, so a build that takes one charges them as a drawing would. At
// most kMaxKeptPictureBytes in all, the lot let go when a new one would pass it, as the PDF's
// diagram cache does.
struct KeptPicture {
    std::shared_ptr<const std::string> png;   // which the build's media file holds too: no copy
    double width = 0;      // the form's, in points
    double height = 0;
    uint64_t pixels = 0;   // of the build's kMaxBuildPixels
    uint64_t decoded = 0;  // of the build's decode budget, by its data: images
};

constexpr size_t kMaxKeptPictureBytes = size_t(32) << 20;
constexpr size_t kMaxOneKeptPictureBytes = size_t(8) << 20;

struct PictureCache {
    std::mutex mutex;
    std::unordered_map<std::string, std::shared_ptr<const KeptPicture>> pictures;
    size_t bytes = 0;
};

PictureCache& ThePictureCache() {
    static PictureCache cache;
    return cache;
}

std::atomic<uint64_t> g_drawnPictures{ 0 };

RAYOMD_COLD std::shared_ptr<const KeptPicture> FindPicture(const std::string& key) {
    PictureCache& cache = ThePictureCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    const auto found = cache.pictures.find(key);
    return found == cache.pictures.end() ? nullptr : found->second;
}

RAYOMD_COLD void KeepPicture(std::string&& key, std::shared_ptr<const KeptPicture> picture) {
    const size_t cost = key.size() + picture->png->size() + 256;
    if (cost > kMaxOneKeptPictureBytes) return;
    PictureCache& cache = ThePictureCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    if (cache.bytes + cost > kMaxKeptPictureBytes) {
        cache.pictures.clear();
        cache.bytes = 0;
    }
    if (cache.pictures.emplace(std::move(key), std::move(picture)).second) cache.bytes += cost;
}

// ---- the pictures kept between processes --------------------------------------------------------
// With PdfOptions::imageCacheDirectory a picture of kImageCacheMinPixels or more is kept there too,
// named by the SHA-256 of its key, with its facts: the form's size and what drawing it took of the
// budgets (as KeptPicture). A later process takes it, charging those, instead of drawing it again:
// a DOCX of 16 diagrams exported again took 5.8 ms in place of 60, its first export 2 ms more for
// writing them (one CPU, 2026-12-21). The PNG is the one drawing makes; the entry's generation
// (image_cache.cpp's kPictureMagic) answers for that.
constexpr size_t kPictureFactsBytes = 32;

void AppendLe64(std::string& out, uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) out += static_cast<char>(value >> shift & 0xFF);
}

uint64_t Le64At(const std::string& in, size_t at) {
    uint64_t value = 0;
    for (int k = 7; k >= 0; k--) value = value << 8 | static_cast<uint8_t>(in[at + static_cast<size_t>(k)]);
    return value;
}

// The picture of `key` kept in this process or, with a cache directory, by another (then kept for
// this one too); null for neither. `digest`: the key's SHA-256 once a directory was asked.
RAYOMD_COLD std::shared_ptr<const KeptPicture> FindKeptPicture(const PdfOptions& options, const std::string& key,
                                                               std::string& digest) {
    if (std::shared_ptr<const KeptPicture> picture = FindPicture(key)) return picture;
    if (options.imageCacheDirectory.empty()) return nullptr;
    digest = RayoMd::PdfSource::Sha256Hex(key);
    std::string png, facts;
    if (!LoadCachedPicture(options.imageCacheDirectory, digest, kMaxOneKeptPictureBytes, png, facts) ||
        facts.size() != kPictureFactsBytes) {
        return nullptr;
    }
    std::shared_ptr<KeptPicture> picture = std::make_shared<KeptPicture>();
    picture->png = std::make_shared<const std::string>(std::move(png));
    const uint64_t width = Le64At(facts, 0), height = Le64At(facts, 8);
    std::memcpy(&picture->width, &width, sizeof width);
    std::memcpy(&picture->height, &height, sizeof height);
    picture->pixels = Le64At(facts, 16);
    picture->decoded = Le64At(facts, 24);
    KeepPicture(std::string(key), picture);
    return picture;
}

// Keeps a picture drawn for `key` for this process and, with a cache directory, for later ones.
RAYOMD_COLD void KeepDrawnPicture(const PdfOptions& options, std::string&& key, std::string& digest,
                                  std::shared_ptr<const KeptPicture> picture) {
    if (!options.imageCacheDirectory.empty() && picture->pixels >= kImageCacheMinPixels) {
        if (digest.empty()) digest = RayoMd::PdfSource::Sha256Hex(key);
        std::string facts;
        uint64_t width = 0, height = 0;
        std::memcpy(&width, &picture->width, sizeof width);
        std::memcpy(&height, &picture->height, sizeof height);
        for (const uint64_t fact : { width, height, picture->pixels, picture->decoded }) AppendLe64(facts, fact);
        StoreCachedPicture(options.imageCacheDirectory, digest, kMaxOneKeptPictureBytes, *picture->png, facts);
    }
    KeepPicture(std::move(key), std::move(picture));
}

// ---- content ------------------------------------------------------------------------------------
// The next code point of `text` from `at`, U+FFFD for a byte that starts no UTF-8 character.
uint32_t NextCodePoint(std::string_view text, size_t& at) {
    const auto byte = [&](size_t index) { return static_cast<uint8_t>(text[index]); };
    const uint8_t first = byte(at++);
    if (first < 0x80) return first;
    const int length = first >= 0xF0 && first < 0xF5 ? 4 : first >= 0xE0 ? 3 : first >= 0xC2 && first < 0xE0 ? 2 : 0;
    if (length == 0 || at + static_cast<size_t>(length - 1) > text.size()) return 0xFFFD;
    uint32_t cp = first & (0xFF >> (length + 1));
    for (int k = 1; k < length; k++) {
        if ((byte(at) & 0xC0) != 0x80) return 0xFFFD;
        cp = cp << 6 | (byte(at++) & 0x3F);
    }
    if ((length == 3 && (cp < 0x800 || (cp >= 0xD800 && cp < 0xE000))) || (length == 4 && (cp < 0x10000 || cp > 0x10FFFF))) {
        return 0xFFFD;
    }
    return cp;
}

// What ConvertSvg makes a form with and ContentPainter draws it with: text in UTF-8, of Helvetica's
// widths, and the form's data: images.
class RasterHost final : public SvgHost, public ContentHost {
public:
    RasterHost(const PdfOptions& buildOptions, Fonts& buildFonts)
        : options(buildOptions), fonts(buildFonts), store_(kMaskBytes), masks_(store_, buildOptions.cancel) {}

    double TextWidth(std::string_view text, double size, bool bold) override {
        latin_.clear();
        RayoMd::Text::TranscodeToWinAnsiLossy(text, latin_);
        return StandardTextWidth(latin_, size, bold ? StandardTextFont::Bold : StandardTextFont::Regular);
    }
    void AppendText(std::string& out, std::string_view text, bool, double) override {
        static constexpr char kHex[] = "0123456789ABCDEF";
        out += '<';
        for (const char c : text) {
            out += kHex[static_cast<uint8_t>(c) >> 4];
            out += kHex[static_cast<uint8_t>(c) & 15];
        }
        out += '>';
    }
    bool HasBoldFace() const override { return fonts.bold != nullptr; }
    int AddImage(std::string_view bytes, int& width, int& height) override {
        R::Image image;
        if (!DecodePng(bytes, image, decodeBudget)) {
            refusedImages++;
            return -1;
        }
        width = image.width;
        height = image.height;
        images.push_back(std::move(image));
        return static_cast<int>(images.size() - 1);
    }
    bool Cancelled() const override { return CancelSet(options.cancel); }

    int Font(std::string_view name) override { return name == "F2" ? 1 : 0; }

    // The text's glyphs in the face of its font, stretched to the width the layout measured.
    void ShowText(ContentPainter& painter, const std::string& utf8) override {
        const ContentState& s = painter.State();
        const bool boldFont = s.font != 0;
        const FaceFile* face = boldFont && fonts.bold != nullptr ? fonts.bold.get() : fonts.regular.get();
        if (face == nullptr || utf8.empty() || !(s.fontSize > 0.0) || s.render == 3) return;
        R::Canvas& canvas = painter.Canvas();
        R::DisplayList* const list = canvas.Recording();
        if (list == nullptr) masks_.Release();
        else if (masks_.PageBytes() > kMaxPictureMaskBytes) list->Fail();
        glyphs_.clear();
        double natural = 0;
        for (size_t at = 0; at < utf8.size();) {
            const uint16_t glyph = face->face.GlyphForCodePoint(NextCodePoint(utf8, at));
            glyphs_.push_back(glyph);
            natural += face->face.AdvanceWidth(glyph);
        }
        const double unit = s.fontSize / face->face.UnitsPerEm();
        const double target = TextWidth(utf8, s.fontSize, boldFont);
        const double stretch = natural > 0.0 ? std::max(0.25, std::min(4.0, target / (natural * unit))) : 1.0;
        // Upright letters are masks, their pen at the nearest half pixel along the line and the nearest whole one across it.
        const R::Matrix toDevice = R::Matrix::Scale(s.fontSize * stretch, s.fontSize).Multiply(painter.textMatrix).Multiply(s.ctm);
        const bool upright = s.render == 0 && toDevice.b == 0.0 && toDevice.c == 0.0 && toDevice.a > 0.0 && toDevice.d < 0.0 &&
            toDevice.a <= kMaxMaskSize && -toDevice.d <= kMaxMaskSize && toDevice.e > -1e6 && toDevice.e < 1e6 && toDevice.f > -1e6 && toDevice.f < 1e6;
        R::GlyphKey key;
        if (upright) {
            key.face = boldFont && fonts.bold != nullptr ? 1 : 0;
            key.size64 = static_cast<uint32_t>(ExactMath::LlRound(-toDevice.d * 64.0));
            key.stretch = static_cast<uint32_t>(ExactMath::LlRound(toDevice.a / -toDevice.d * R::GlyphKey::kUnstretched));
        }
        const int baseline = upright ? static_cast<int>(ExactMath::Floor(toDevice.f + 0.5)) : 0;
        const uint32_t color = s.FillPaint().color;
        const double em = 1.0 / face->face.UnitsPerEm();
        R::MaskPlace line[32];   // masks not drawn yet
        size_t placed = 0;
        const auto draw = [&] {
            if (placed != 0) canvas.DrawMasks(line, placed, color);
            placed = 0;
        };
        double pen = 0;
        for (const uint16_t glyph : glyphs_) {
            if (++glyphCount > kMaxGlyphs) painter.Stop();
            if (glyphCount > kMaxGlyphs || painter.Budget().Stopped()) return;
            const double left = toDevice.e + pen / (s.fontSize * stretch) * toDevice.a + 0.25;
            if (upright && left > -1e6 && left < 1e6) {
                const double whole = ExactMath::Floor(left);
                key.glyph = glyph;
                key.phase = left - whole >= 0.5 ? 2 : 0;
                const R::GlyphCache::Glyph& mask = masks_.Get(key, [&](R::Path& path) { R::GlyphOutline(face->face, glyph, path, R::Matrix::Scale(em, em)); });
                if (!mask.asPath) {
                    const int x0 = static_cast<int>(whole) + mask.left, y0 = baseline + mask.top;
                    // Beyond 16 bits no picture has pixels.
                    if (mask.width != 0 && x0 == static_cast<int16_t>(x0) && y0 == static_cast<int16_t>(y0)) {
                        if (placed == std::size(line)) draw();
                        line[placed++] = { mask.alpha, mask.id, static_cast<int16_t>(x0), static_cast<int16_t>(y0), mask.width, mask.height };
                    }
                    pen += face->face.AdvanceWidth(glyph) * unit * stretch;
                    continue;
                }
            }
            draw();
            if (R::GlyphOutline(face->face, glyph, outline_) && !outline_.Empty()) {
                const R::Path user = outline_.Transformed(R::Matrix{ unit * stretch, 0, 0, unit, pen, 0 }.Multiply(painter.textMatrix));
                if (s.render != 1) painter.Canvas().FillPath(user, s.ctm, R::FillRule::NonZero, s.FillPaint());
                if (s.render == 1 || s.render == 2) painter.Canvas().StrokePath(user, s.ctm, s.style, s.StrokePaint());
            }
            pen += face->face.AdvanceWidth(glyph) * unit * stretch;
        }
        draw();
    }
    // Lets go of the masks a list kept until it was drawn.
    void ReleaseMasks() { masks_.Release(); }

    // The image /Im(n) on the unit square, its first row at the top.
    void Draw(ContentPainter& painter, std::string_view name) override {
        const size_t index = ImageNumber(name);
        if (index == 0 || index > images.size()) return;
        const ContentState& s = painter.State();
        painter.Canvas().DrawImage(images[index - 1], R::Matrix{ 1, 0, 0, -1, 0, 1 }.Multiply(s.ctm), s.fillAlpha, true);
    }

    const PdfOptions& options;
    Fonts& fonts;
    std::vector<R::Image> images;
    uint64_t decodeBudget = kMaxDecodedPixels;
    size_t refusedImages = 0;   // data: images that could not be decoded (the budget or their bytes)
    uint32_t glyphCount = 0;    // of the form being drawn

private:
    std::string latin_;
    std::vector<uint16_t> glyphs_;
    R::Path outline_;
    R::GlyphStore store_;
    R::GlyphCache masks_;
};


} // namespace

struct FormRasterizer::Impl {
    explicit Impl(const PdfOptions& buildOptions) : options(buildOptions), host(buildOptions, fonts) {}

    // DrawSvg's key of `svg` at `scale`: the faces' files, the scale and the SVG.
    std::string Key(std::string_view svg, double scale) const {
        std::string key;
        key.reserve(svg.size() + 128);
        fonts.AppendIdentity(key);
        key.append(reinterpret_cast<const char*>(&scale), sizeof scale);
        key.append(svg.data(), svg.size());
        return key;
    }

    // A picture drawn before (kept, or drawn ahead) charged to the budgets, where they would allow
    // its drawing; false where they would not.
    bool Charge(const KeptPicture& picture) {
        if (picture.decoded > host.decodeBudget || picture.pixels > pixels) return false;
        host.decodeBudget -= picture.decoded;
        pixels -= picture.pixels;
        return true;
    }

    // `svg` converted and drawn by `self`, this rasterizer, with what that took of its budgets; null
    // where it cannot be. `usable`: whether another build may take it, false where a data: image
    // could not be decoded (with more of the budget left a later build would draw it).
    RAYOMD_COLD std::shared_ptr<const KeptPicture> Make(FormRasterizer& self, std::string_view svg, double scale, bool& usable) {
        const uint64_t decodeLeft = host.decodeBudget;
        const uint64_t pixelsLeft = pixels;
        const size_t refused = host.refusedImages;
        SvgForm form;
        std::string drawn;
        if (!ConvertSvg(svg, self.Host(), form) || !self.Draw(form, scale, drawn)) return nullptr;
        std::shared_ptr<KeptPicture> picture = std::make_shared<KeptPicture>();
        // The encoder's room is several times a small picture: with it, the pictures kept for later builds took five
        // times what KeepPicture counts. (shrink_to_fit does nothing without exceptions.)
        picture->png = drawn.capacity() / 2 > drawn.size() ? std::make_shared<const std::string>(drawn.data(), drawn.size())
                                                           : std::make_shared<const std::string>(std::move(drawn));
        picture->width = form.width;
        picture->height = form.height;
        picture->pixels = pixelsLeft - pixels;
        picture->decoded = decodeLeft - host.decodeBudget;
        usable = host.refusedImages == refused;
        return picture;
    }

    const PdfOptions& options;
    Fonts fonts;
    bool fontsLoaded = false;
    RasterHost host;
    uint64_t pixels = kMaxBuildPixels;
    std::unique_ptr<Ahead> ahead;   // DrawAhead's pictures
};

// DrawAhead's pictures: drawn in their order on the process's helper threads, each helper with a
// rasterizer of its own (its fonts, its thread's buffers, the budgets of a build of one picture),
// and kept for the process as DrawSvg keeps its own. The build's DrawSvg takes one (Take): one no
// one has taken yet it draws itself; while a helper draws one, it draws the next waiting picture
// for later (as a helper would) or else waits. It charges the build's budgets as with a kept
// picture, so what the build writes depends on none of this.
struct FormRasterizer::Ahead final : public HelperJob {
    Ahead(const PdfOptions& options, double scale, size_t count)
        : options_(options), scale_(scale), items_(new Item[count]), count_(count) {}

    // Before RequestHelpers: picture `index`'s key (DrawSvg's), which ends with its SVG of `svgBytes`.
    void Set(size_t index, std::string key, size_t svgBytes) {
        items_[index].svgAt = key.size() - svgBytes;
        items_[index].key = std::move(key);
    }

    void Work() override {
        FormRasterizer drawer(options_);
        std::unique_lock<std::mutex> lock(lock_);
        for (size_t index = Claim(); index != count_; index = Claim()) {
            lock.unlock();
            Draw(index, drawer);
            lock.lock();
        }
    }

    // The picture of `key` drawn ahead, once it is; null where no one drew it (no one will then) or
    // it could not be drawn.
    RAYOMD_COLD std::shared_ptr<const KeptPicture> Take(std::string_view key) {
        std::unique_lock<std::mutex> lock(lock_);
        Item* const item = Find(key);
        if (item == nullptr) return nullptr;
        if (item->state == kWaiting) {
            item->state = kBuild;
            return nullptr;
        }
        while (item->state == kDrawing) {
            const size_t other = Claim();
            if (other == count_) {
                drawn_.wait(lock, [item] { return item->state != kDrawing; });
                break;
            }
            lock.unlock();
            if (caller_ == nullptr) caller_.reset(new FormRasterizer(options_));
            Draw(other, *caller_);
            lock.lock();
        }
        return std::move(item->picture);
    }

    // No helper takes another picture; returns once those drawing have left.
    void Finish() {
        {
            std::lock_guard<std::mutex> lock(lock_);
            stopped_ = true;
        }
        LeaveHelpers(*this);
    }

private:
    enum State : uint8_t { kWaiting, kDrawing, kDrawn, kBuild };
    struct Item {
        std::string key;
        size_t svgAt = 0;   // where the SVG begins in the key
        State state = kWaiting;
        std::shared_ptr<const KeptPicture> picture;
    };

    // Under lock_: the item of `key`, null for none. The build takes them in their order, so the
    // search starts after the last one found.
    Item* Find(std::string_view key) {
        for (size_t k = 0; k < count_; k++) {
            const size_t at = cursor_ + k < count_ ? cursor_ + k : cursor_ + k - count_;
            if (items_[at].key == key) {
                cursor_ = at + 1 < count_ ? at + 1 : 0;
                return &items_[at];
            }
        }
        return nullptr;
    }

    // Under lock_: the first picture no one has taken, now being drawn; count_ where none is left,
    // the job is finished or the build cancelled.
    size_t Claim() {
        while (next_ < count_ && items_[next_].state != kWaiting) next_++;
        if (next_ == count_ || stopped_ || CancelSet(options_.cancel)) return count_;
        items_[next_].state = kDrawing;
        return next_++;
    }

    // Draws picture `index` (Claim's) with `drawer`, as the first picture of a build, unless a
    // process kept it, and hands it over; one another build may not take (Impl::Make) is the build's
    // to draw.
    RAYOMD_COLD void Draw(size_t index, FormRasterizer& drawer) {
        const Item& item = items_[index];
        std::string digest;
        std::shared_ptr<const KeptPicture> picture = FindKeptPicture(options_, item.key, digest);
        if (picture == nullptr) {
            Impl& d = *drawer.impl_;
            d.pixels = kMaxBuildPixels;
            d.host.decodeBudget = kMaxDecodedPixels;
            bool usable = false;
            picture = d.Make(drawer, std::string_view(item.key).substr(item.svgAt), scale_, usable);
            if (picture != nullptr && usable) KeepDrawnPicture(options_, std::string(item.key), digest, picture);
            else picture = nullptr;
        }
        {
            std::lock_guard<std::mutex> lock(lock_);
            items_[index].picture = std::move(picture);
            items_[index].state = kDrawn;
        }
        drawn_.notify_all();
    }

    const PdfOptions& options_;
    const double scale_;
    const std::unique_ptr<Item[]> items_;   // keys set before the helpers come, then read-only
    const size_t count_;
    std::mutex lock_;
    std::condition_variable drawn_;
    size_t next_ = 0;     // Claim's first item to look at
    size_t cursor_ = 0;   // Find's
    bool stopped_ = false;
    std::unique_ptr<FormRasterizer> caller_;   // the build's thread's drawer for others' pictures
};

FormRasterizer::FormRasterizer(const PdfOptions& options) : impl_(new Impl(options)) {}

FormRasterizer::~FormRasterizer() {
    if (impl_->ahead) impl_->ahead->Finish();
}

SvgHost& FormRasterizer::Host() {
    if (!impl_->fontsLoaded) {
        impl_->fontsLoaded = true;
        impl_->fonts.Load(impl_->options);
    }
    return impl_->host;
}

bool FormRasterizer::Draw(const SvgForm& form, double scale, std::string& png) {
    Impl& i = *impl_;
    Kept& kept = ThreadKept();
    struct Release {   // the form's data: images, let go once it is drawn, and big buffers, whatever happens
        std::vector<R::Image>& images;
        Kept& kept;
        ~Release() {
            std::vector<R::Image>().swap(images);
            kept.canvas.SetBudget(nullptr);
            kept.list.Clear();
            kept.Trim();
        }
    } release{ i.host.images, kept };
    png.clear();
    if (!(form.width > 0.0) || !(form.height > 0.0) || !(scale > 0.0) || CancelSet(i.options.cancel)) return false;
    scale = std::min({ scale, kMaxPictureSide / form.width, kMaxPictureSide / form.height,
                       ExactMath::Sqrt(static_cast<double>(kMaxPicturePixels) / (form.width * form.height)) });
    const int width = static_cast<int>(std::max(1.0, ExactMath::Ceil(form.width * scale - 1e-6)));
    const int height = static_cast<int>(std::max(1.0, ExactMath::Ceil(form.height * scale - 1e-6)));
    const uint64_t count = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (count > i.pixels) return false;
    i.pixels -= count;
    g_drawnPictures.fetch_add(1, std::memory_order_relaxed);
    R::Canvas& canvas = kept.canvas;
    const size_t columns = static_cast<size_t>(width), rows = static_cast<size_t>(height);
    const auto newBudget = [&] {
        R::WorkBudget budget;
        budget.cancel = i.options.cancel;
        budget.geometry = uint64_t(1) << 22;
        budget.pixels = 64 * count + (uint64_t(1) << 24);
        budget.dashes = uint64_t(1) << 18;
        return budget;
    };
    // Whole or not at all, as ConvertSvg fails at its limits.
    const auto draw = [&](R::WorkBudget& budget) {
        canvas.SetBudget(&budget);
        i.host.glyphCount = 0;
        const bool whole = ContentPainter(i.host, canvas, budget, R::Matrix{ scale, 0, 0, -scale, 0, form.height * scale }, form.extGStates,
                                          form.shadings).Run(form.content, kMaxOperators);
        return whole && !CancelSet(i.options.cancel);
    };
    // In a palette's colours where they are few enough, as a diagram's are: its calls kept, then drawn a band of rows
    // at a time, or all rows at once. One whose colours are too many, or whose shapes would pass the budget band by band, is drawn in pixels.
    if (form.shadings.empty() && i.host.images.empty()) {
        R::WorkBudget budget = newBudget();
        const bool listed = form.content.size() <= kMaxKeptContent;
        if (listed) {
            i.host.ReleaseMasks();
            canvas.Record(kept.list, width, height);
            if (!draw(budget)) return false;
        }
        const size_t stride = columns + 1;   // PNG's filter byte before each row
        const size_t bandRows = listed ? std::min(rows, kBandBytes / stride + 1) : rows;
        IndexedPngEncoder encoder(columns, rows, png);
        const size_t history = bandRows < rows ? encoder.History() : 0;   // rows of the bands before
        uint8_t* const room = kept.pixels.Take(stride * (history + bandRows) + 2 * kIndexedMargin);
        if (!room) return false;
        uint8_t* const before = room + kIndexedMargin;
        uint8_t* const band = before + history * stride;
        if (kept.palette == nullptr) kept.palette.reset(new R::Palette);
        R::Palette& palette = *kept.palette;
        palette.Reset(0);
        const auto going = [&] { return (!listed || kept.list.Whole()) && !palette.Failed() && !budget.Stopped(); };
        for (size_t top = 0; top < rows && going(); top += bandRows) {
            const size_t bandCount = std::min(bandRows, rows - top);
            if (top != 0) std::memmove(before, before + bandRows * stride, history * stride);
            std::memset(band, 0, bandCount * stride + kIndexedMargin);
            canvas.SetTarget(R::IndexedSurface{ band + 1, width, static_cast<int>(bandCount), static_cast<int>(stride) }, palette, static_cast<int>(top));
            if (listed) canvas.Draw(kept.list);
            else if (!draw(budget) && !palette.Failed()) return false;
            if (going()) encoder.Encode(band, bandCount);   // which looks for what repeats: a picture has more than letters
        }
        if (CancelSet(i.options.cancel)) return false;
        if (going()) {
            encoder.Finish(palette, 0);
            return true;
        }
        png.clear();
    }
    uint32_t* const pixels = reinterpret_cast<uint32_t*>(kept.pixels.Take(static_cast<size_t>(count) * sizeof(uint32_t)));
    if (!pixels) return false;
    std::memset(pixels, 0, static_cast<size_t>(count) * sizeof(uint32_t));
    canvas.SetTarget(R::Surface{ pixels, width, height, width });
    R::WorkBudget budget = newBudget();
    return draw(budget) && EncodePng(pixels, columns, rows, kept.rows, png);
}

#ifdef RAYOMD_VIEWER
bool FormRasterizer::DrawPixels(const SvgForm& form, int width, int height, R::Image& image) {
    Impl& i = *impl_;
    struct Release {
        std::vector<R::Image>& images;
        ~Release() { std::vector<R::Image>().swap(images); }
    } release{ i.host.images };
    image = R::Image();
    if (!(form.width > 0.0) || !(form.height > 0.0) || width <= 0 || height <= 0 || width > kMaxPictureSide ||
        height > kMaxPictureSide || CancelSet(i.options.cancel)) {
        return false;
    }
    const uint64_t count = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (count > kMaxPicturePixels || count > i.pixels) return false;
    i.pixels -= count;
    image.width = width;
    image.height = height;
    image.pixels.assign(static_cast<size_t>(count), 0);
    Kept& kept = ThreadKept();
    R::Canvas& canvas = kept.canvas;
    canvas.SetTarget(image.AsSurface());
    R::WorkBudget budget;
    budget.cancel = i.options.cancel;
    budget.geometry = uint64_t(1) << 22;
    budget.pixels = 64 * count + (uint64_t(1) << 24);
    budget.dashes = uint64_t(1) << 18;
    canvas.SetBudget(&budget);
    const double scaleX = width / form.width, scaleY = height / form.height;
    i.host.glyphCount = 0;
    ContentPainter painter(i.host, canvas, budget, R::Matrix{ scaleX, 0, 0, -scaleY, 0, static_cast<double>(height) }, form.extGStates, form.shadings);
    const bool drawn = painter.Run(form.content, kMaxOperators) && !CancelSet(i.options.cancel);
    canvas.SetBudget(nullptr);
    kept.Trim();
    if (!drawn) {
        image = R::Image();
        return false;
    }
    uint32_t alpha = 0xFFFFFFFFu;
    for (const uint32_t pixel : image.pixels) alpha &= pixel;
    image.opaque = alpha >> 24 == 0xFF;
    return true;
}
#endif

RAYOMD_COLD bool FormRasterizer::DrawSvg(std::string_view svg, double scale, std::shared_ptr<const std::string>& png,
                                         double& width, double& height) {
    Impl& i = *impl_;
    Host();
    if (CancelSet(i.options.cancel)) return false;
    std::string key = i.Key(svg, scale);
    std::shared_ptr<const KeptPicture> picture = i.ahead ? i.ahead->Take(key) : nullptr;
    std::string digest;
    if (picture == nullptr) picture = FindKeptPicture(i.options, key, digest);
    // A picture drawn before is taken only where the drawing would have been: within both budgets,
    // which it charges.
    if (picture == nullptr || !i.Charge(*picture)) {
        bool usable = false;
        picture = i.Make(*this, svg, scale, usable);
        if (picture == nullptr) return false;
        if (usable) KeepDrawnPicture(i.options, std::move(key), digest, picture);
    }
    png = picture->png;
    width = picture->width;
    height = picture->height;
    return true;
}

bool FormRasterizer::CanDrawAhead() {
    return RayoMd::Thread::SpareCpus() != 0;
}

RAYOMD_COLD void FormRasterizer::DrawAhead(const std::vector<std::string_view>& svgs, double scale) {
    Impl& i = *impl_;
    Host();   // the faces, whose files the keys name
    if (i.ahead) i.ahead->Finish();   // a book's earlier file: drawn or the build's by now
    i.ahead.reset(new Ahead(i.options, scale, svgs.size()));
    for (size_t index = 0; index < svgs.size(); index++) i.ahead->Set(index, i.Key(svgs[index], scale), svgs[index].size());
    const size_t helpers = std::min<size_t>({ kMaxHelpers, RayoMd::Thread::SpareCpus(), svgs.size() });
    if (helpers != 0) RequestHelpers(*i.ahead, static_cast<unsigned>(helpers));
}

uint64_t FormRasterizer::DrawnPictures() {
    return g_drawnPictures.load(std::memory_order_relaxed);
}

bool EncodePngPixels(const RayoMd::Raster::Image& image, std::string& png) {
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() < static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return false;
    }
    Kept& kept = ThreadKept();
    const bool written = EncodePng(image.pixels.data(), static_cast<size_t>(image.width),
                                   static_cast<size_t>(image.height), kept.rows, png);
    kept.Trim();
    return written;
}

bool DecodePngPixels(std::string_view png, RayoMd::Raster::Image& image, uint64_t& budget) {
    return DecodePng(png, image, budget);
}

} // namespace TinyPdf::Internal
