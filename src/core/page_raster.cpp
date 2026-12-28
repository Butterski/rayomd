// SPDX-License-Identifier: Apache-2.0
#include "page_scene.h"

#include "color_tile.h"
#include "content_painter.h"
#include "export_shared.h"
#include "helper_pool.h"
#include "indexed_png.h"
#include "page_png.h"
#include "page_text.h"
#include "png_codec.h"
#include "svg.h"
#include "../common/compiler.h"
#include "../common/exact_math.h"
#include "../common/thread_object.h"
#include "../raster/jpeg.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

// PNG pages drawn from a scene (page_scene.h). Contract: docs/development/native_png.md.

namespace TinyPdf::Internal {
namespace {

namespace R = RayoMd::Raster;
namespace ExactMath = RayoMd::ExactMath;

// A page past these is drawn smaller.
constexpr double kMaxPageSide = 32767.0;
constexpr double kMaxPagePixels = 67108864.0;            // 2^26
// Decoded images kept for later pages; the lately drawn stay.
constexpr size_t kKeptImageBytes = size_t(256) << 20;
constexpr int kMaxImageLevel = 6;
// A page's rows are drawn and encoded so many bytes at a time: they fit a second-level cache with what drawing reads.
constexpr size_t kBandBytes = size_t(128) << 10;
constexpr size_t kPixelBandBytes = size_t(256) << 10;
// What a thread keeps of a page's buffers after a build: four 1920 x 1080 pages.
constexpr size_t kKeptPageBytes = size_t(32) << 20;
// A form's work, as a DOCX picture's of the same size (form_raster.cpp), and a limit of its own on the rows its
// lines cross, which a tall page makes many. A form is drawn anew wherever it is shown: all of a build's
// together may take eight times that (FormLimits).
constexpr uint32_t kMaxFormOperators = 1u << 21;
constexpr uint64_t kMaxFormGeometry = uint64_t(1) << 22;
constexpr uint64_t kMaxFormRows = uint64_t(1) << 27;
constexpr uint64_t kMaxFormDashes = uint64_t(1) << 18;
constexpr uint64_t kFormsAtFullWork = 8;

// ---- images -------------------------------------------------------------------------------------
// How often an image is halved for a place of `width` x `height` pixels: as often as it stays at least
// that large, and until it has at most kMaxPagePixels.
int ImageLevel(const PageImage& image, double width, double height) {
    int level = 0;
    for (; level < kMaxImageLevel; level++) {
        const int64_t square = int64_t(1) << (level + 1);
        const double w = static_cast<double>((image.width + square - 1) / square);
        const double h = static_cast<double>((image.height + square - 1) / square);
        const double now = static_cast<double>(image.width) * image.height / static_cast<double>(square * square / 4);
        if ((w < width || h < height) && now <= kMaxPagePixels) break;
    }
    return level;
}

// The raster images of a build at the levels its pages draw them, each decoded by the first page that
// asks while the others wait: what a page shows does not depend on which came first.
class PageImages {
public:
    explicit PageImages(const std::vector<PageImage>& images) : images_(images), failed_(new std::atomic<bool>[images.size()]()) {}

    // Null for one that cannot be decoded.
    std::shared_ptr<const R::Image> Get(size_t index, int level) {
        const std::pair<size_t, int> key(index, level);
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            Entry& entry = entries_[key];
            entry.used = ++clock_;
            if (entry.state == kReady) return entry.image;
            if (entry.state == kNew) break;
            decoded_.wait(lock);
        }
        entries_[key].state = kDecoding;
        lock.unlock();
        std::shared_ptr<const R::Image> image = Decode(index, level);
        lock.lock();
        Entry& entry = entries_[key];
        entry.state = kReady;
        entry.image = image;
        if (image != nullptr) bytes_ += Bytes(*image);
        else failed_[index].store(true, std::memory_order_relaxed);
        Drop(key);
        decoded_.notify_all();
        return image;
    }

    // Notes that image `index` could not be drawn.
    void Fail(size_t index) { failed_[index].store(true, std::memory_order_relaxed); }
    uint32_t Failed() const {
        uint32_t count = 0;
        for (size_t index = 0; index < images_.size(); index++) count += failed_[index].load(std::memory_order_relaxed);
        return count;
    }

private:
    enum State : uint8_t { kNew, kDecoding, kReady };
    struct Entry {
        State state = kNew;
        std::shared_ptr<const R::Image> image;
        uint64_t used = 0;
    };

    static size_t Bytes(const R::Image& image) { return image.pixels.size() * sizeof(uint32_t); }

    RAYOMD_COLD std::shared_ptr<const R::Image> Decode(size_t index, int level) const {
        const std::string_view file = images_[index].file;
        auto image = std::make_shared<R::Image>();
        uint64_t budget = uint64_t(1) << 32;   // the build's registry charged its decode budget already
        if (!file.empty() && file[0] == '\x89') {
            if (!DecodePng(file, *image, budget, level, true)) return nullptr;
        } else {
            if (!R::DecodeJpeg(reinterpret_cast<const uint8_t*>(file.data()), file.size(), *image, std::min(level, 3))) return nullptr;
            if (level > 3) Reduce(*image, level - 3);   // its blocks give an eighth at least
        }
        image->grey = AllGrey(image->pixels.data(), image->pixels.size());
        return image;
    }

    // `image`, which is opaque, at 1/2^shift of its size, rounded up: each pixel the mean of a square.
    static void Reduce(R::Image& image, int shift) {
        const int side = 1 << shift;
        const int width = (image.width + side - 1) >> shift, height = (image.height + side - 1) >> shift;
        R::PixelVector pixels(static_cast<size_t>(width) * static_cast<size_t>(height));
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                uint32_t sums[3] = {}, count = 0;
                for (int row = y << shift; row < std::min((y + 1) << shift, image.height); row++) {
                    const uint32_t* const from = image.pixels.data() + static_cast<size_t>(row) * static_cast<size_t>(image.width);
                    for (int column = x << shift; column < std::min((x + 1) << shift, image.width); column++, count++) {
                        for (int channel = 0; channel < 3; channel++) sums[channel] += from[column] >> (8 * channel) & 0xFF;
                    }
                }
                uint32_t& pixel = pixels[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)] = 0xFF000000u;
                for (int channel = 0; channel < 3; channel++) pixel |= (sums[channel] + count / 2) / count << (8 * channel);
            }
        }
        image.width = width;
        image.height = height;
        image.pixels = std::move(pixels);
    }

    // Under the lock: lets the longest unused images go past kKeptImageBytes, never `kept`; pages that
    // still draw them hold them.
    void Drop(const std::pair<size_t, int>& kept) {
        while (bytes_ > kKeptImageBytes) {
            auto oldest = entries_.end();
            for (auto at = entries_.begin(); at != entries_.end(); ++at) {
                if (at->second.image == nullptr || at->first == kept) continue;
                if (oldest == entries_.end() || at->second.used < oldest->second.used) oldest = at;
            }
            if (oldest == entries_.end()) return;
            bytes_ -= Bytes(*oldest->second.image);
            entries_.erase(oldest);
        }
    }

    const std::vector<PageImage>& images_;
    const std::unique_ptr<std::atomic<bool>[]> failed_;
    std::mutex mutex_;
    std::condition_variable decoded_;
    std::map<std::pair<size_t, int>, Entry> entries_;
    size_t bytes_ = 0;
    uint64_t clock_ = 0;
};

// Calls `show` with the index of each image a page's operators show, "/Im1 Do": not where its text says so, in a string.
template <typename Show>
void ForEachImage(std::string_view layer, const Show& show) {
    for (size_t at = layer.find("/Im"); at != std::string_view::npos; at = layer.find("/Im", at)) {
        const size_t end = std::min(layer.find('\n', at), layer.size());
        // The line it is on, from its start.
        for (at = layer.rfind('\n', at) + 1; at < end; at++) {
            if (layer[at] == '(') {
                for (size_t depth = 1; depth != 0 && ++at < end;) {
                    if (layer[at] == '\\') at++;
                    else if (layer[at] == '(') depth++;
                    else if (layer[at] == ')') depth--;
                }
            } else if (layer.compare(at, 3, "/Im") == 0) {
                show(ImageNumber(layer.substr(at + 1, layer.find(' ', at) - at - 1)) - 1);
            }
        }
        at = end;
    }
}

// What drawing each form of a scene may take: as many as the pages show share a limit, so a small document
// that shows a costly one again and again takes no longer than eight of them. The same for every page, in
// whatever order they are drawn.
struct FormLimits {
    uint32_t operators = kMaxFormOperators;
    uint64_t geometry = kMaxFormGeometry, rows = kMaxFormRows, dashes = kMaxFormDashes;
    uint64_t pixels = R::WorkBudget::kUnlimited;

    explicit FormLimits(const PageScene& scene) {
        if (std::none_of(scene.images.begin(), scene.images.end(), [](const PageImage& image) { return image.form != nullptr; })) return;
        uint64_t shown = 0;
        for (const ScenePage& page : scene.pages) {
            for (const std::string_view layer : page.layers) {
                ForEachImage(layer, [&](size_t index) { shown += index < scene.images.size() && scene.images[index].form != nullptr; });
            }
        }
        if (shown <= kFormsAtFullWork) return;
        const auto share = [shown](uint64_t limit) { return std::max(limit * kFormsAtFullWork / shown, limit >> 8); };
        operators = static_cast<uint32_t>(share(kMaxFormOperators));
        geometry = share(kMaxFormGeometry);
        rows = share(kMaxFormRows);
        dashes = share(kMaxFormDashes);
        pixels = (uint64_t(1) << 32) / shown;
    }
};

// ---- a page -------------------------------------------------------------------------------------
// A page's fonts and images, for one thread.
class PageHost final : public ContentHost {
public:
    PageHost(const PageScene& scene, const PageFonts& fonts, PageImages& images, const FormLimits& limits, const std::atomic<bool>* cancel)
        : scene_(scene), images_(images), limits_(limits), cancel_(cancel), text_(fonts, cancel), emoji_(scene.emoji) {}

    int Font(std::string_view name) override {
        const int emoji = emoji_.FontNumber(name);
        return emoji != 0 ? emoji : PageFonts::Number(name);
    }
    void ShowText(ContentPainter& painter, const std::string& bytes) override {
        if (painter.State().font >= EmojiTiles::kFirstFont) emoji_.Show(painter, bytes);
        else text_.Show(painter, bytes);
    }
    void Release() { text_.Release(); }   // once a page that was recorded is drawn

    void Draw(ContentPainter& painter, std::string_view name) override {
        const size_t index = ImageNumber(name) - 1;
        if (index >= scene_.images.size()) return;
        const PageImage& image = scene_.images[index];
        if (image.form != nullptr) {
            if (!inForm_) DrawForm(painter, *image.form, index);
            return;
        }
        // The first row at the top of the unit square.
        const R::Matrix place = R::Matrix{ 1, 0, 0, -1, 0, 1 }.Multiply(painter.State().ctm);
        const auto length = [](double x, double y) { return ExactMath::Sqrt(x * x + y * y); };
        const int level = ImageLevel(image, length(place.a, place.b), length(place.c, place.d));
        const std::shared_ptr<const R::Image> pixels = images_.Get(index, level);
        if (pixels != nullptr) painter.Canvas().DrawImage(pixels, place, painter.State().fillAlpha, true);
    }

private:
    // A form over the unit square, drawn with a budget of its own: one that runs out stops there.
    RAYOMD_COLD void DrawForm(ContentPainter& painter, const SvgForm& form, size_t index) {
        if (!(form.width > 0.0) || !(form.height > 0.0)) return;
        const R::Matrix base = R::Matrix::Scale(1.0 / form.width, 1.0 / form.height).Multiply(painter.State().ctm);
        double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        base.Apply(0, 0, x0, y0);
        base.Apply(form.width, form.height, x1, y1);
        const double limit = 1e6;
        if (!(x0 > -limit && x1 < limit && y1 > -limit && y0 < limit && x0 < x1 && y1 < y0)) return;
        // Its box, with the pixels at its edges whole.
        const R::RectI box{ static_cast<int>(ExactMath::Floor(x0 + 1e-3)), static_cast<int>(ExactMath::Floor(y1 + 1e-3)),
                            static_cast<int>(ExactMath::Ceil(x1 - 1e-3)), static_cast<int>(ExactMath::Ceil(y0 - 1e-3)) };
        R::Canvas& canvas = painter.Canvas();
        const uint64_t area = static_cast<uint64_t>(x1 - x0 + 1) * static_cast<uint64_t>(y0 - y1 + 1);
        R::WorkBudget budget;
        budget.cancel = cancel_;
        budget.geometry = limits_.geometry;
        budget.pixels = std::min(64 * area + (uint64_t(1) << 24), std::max(limits_.pixels, 8 * area));
        budget.rows = limits_.rows;
        budget.dashes = limits_.dashes;
        canvas.PushClipRect(box);
        canvas.SetBudget(&budget);
        inForm_ = true;
        {
            ContentPainter drawn(*this, canvas, budget, base, form.extGStates, form.shadings);
            if (!drawn.Run(form.content, limits_.operators) && !CancelSet(cancel_)) images_.Fail(index);
        }
        inForm_ = false;
        canvas.SetBudget(&painter.Budget());
        canvas.PopClip();
    }

    const PageScene& scene_;
    PageImages& images_;
    const FormLimits& limits_;
    const std::atomic<bool>* cancel_;
    PageText text_;
    EmojiTiles emoji_;
    bool inForm_ = false;   // forms draw raster images only (SvgHost::AddImage)
};

// A background: "q r g b rg 0 0 WIDTH HEIGHT re f Q" at the start of a page (a deck's, slides.cpp) over
// all of it. Its colour, and `content` after it; false for a page that starts otherwise.
bool TakeBackground(std::string_view& content, double width, double height, uint32_t& pixel) {
    double numbers[7];
    size_t at = 0;
    const auto word = [&](std::string_view text) {
        if (content.compare(at, text.size(), text) != 0) return false;
        at += text.size();
        return true;
    };
    if (!word("q ")) return false;
    for (int k = 0; k < 7; k++) {
        double value = 0.0, unit = 1.0;
        bool fraction = false, digit = false;
        for (; at < content.size() && ((content[at] >= '0' && content[at] <= '9') || content[at] == '.'); at++) {
            if (content[at] == '.') {
                fraction = true;
                continue;
            }
            digit = true;
            value = value * 10.0 + (content[at] - '0');
            if (fraction) unit *= 10.0;
        }
        if (!digit || !word(" ")) return false;
        numbers[k] = value / unit;
        if (k == 2) {
            while (at < content.size() && content[at] == ' ') at++;
            if (!word("rg ")) return false;
        }
    }
    if (!word("re f Q\n") || numbers[3] != 0.0 || numbers[4] != 0.0) return false;
    if (numbers[5] < width - 0.01 || numbers[6] < height - 0.01) return false;
    const auto level = [](double value) { return static_cast<uint8_t>(ExactMath::LlRound(std::min(1.0, value) * 255.0)); };
    pixel = R::PackArgb(255, level(numbers[0]), level(numbers[1]), level(numbers[2]));
    content.remove_prefix(at);
    return true;
}

// What drawing pages keeps on a thread from page to page and build to build: the page drawn last too, of
// which the next one of the same size and background fills only the rows drawn on.
struct PageBuffers {
    R::Canvas canvas;
    std::unique_ptr<R::Palette> palette;   // 12 KB, which every thread of a process would take here
    R::DisplayList list;          // the page, where it is drawn in bands
    R::LetterRepeats repeats;     // and its letters
    Region entries;               // a page, or a band of it, in the palette's colours
    Region region;                // one in pixels
    int columns = 0, rows = 0;    // the whole page in `region`; 0 for none
    uint32_t background = 0;
    std::vector<R::RowSpan> drawn;   // R::Canvas::TrackRows
    std::string png;

    // `background` in every pixel of a page; null when there is no memory for it.
    uint32_t* Clear(int newColumns, int newRows, uint32_t newBackground) {
        const size_t width = static_cast<size_t>(newColumns), height = static_cast<size_t>(newRows);
        const bool same = newColumns == columns && newRows == rows && newBackground == background;
        columns = 0;
        uint32_t* const pixels = reinterpret_cast<uint32_t*>(region.Take(width * height * sizeof(uint32_t)));
        if (pixels == nullptr) return nullptr;
        if (!same) R::FillPixels(pixels, width * height, newBackground);
        for (size_t row = 0; same && row < height; row++) {
            const R::RowSpan& span = drawn[row];
            if (!span.Empty()) R::FillPixels(pixels + row * width + span.x0, static_cast<size_t>(span.x1 - span.x0), newBackground);
        }
        drawn.assign(height, R::RowSpan());
        columns = newColumns;
        rows = newRows;
        background = newBackground;
        return pixels;
    }

    // Room for `count` pixels of a band.
    uint32_t* Rows(size_t count) {
        columns = 0;
        return reinterpret_cast<uint32_t*>(region.Take(count * sizeof(uint32_t)));
    }

    void Trim() {
        canvas.SetBudget(nullptr);
        canvas.Trim(kKeptPageBytes);
        list.Trim(kKeptPageBytes);
        entries.Trim(kKeptPageBytes);
        if (region.Trim(kKeptPageBytes)) columns = 0;   // its room may be that of a larger page before it
        if (png.capacity() > kKeptPageBytes) std::string().swap(png);
    }
};

// Draws a scene's pages and hands them over: on the building thread and on the process's helper
// threads, each taking the next page until none is left.
class PageJob final : public HelperJob {
public:
    PageJob(const PageScene& scene, const PageFonts& fonts, const PdfOptions& options, PngPages& pages)
        : scene_(scene), fonts_(fonts), options_(options), pages_(pages), images_(scene.images), limits_(scene),
          dpi_(std::max(36, std::min(600, options.dpi))) {}

    BuildResult Run() {
        static std::atomic<unsigned> building{ 0 };
        const unsigned builds = ++building;
        const size_t count = scene_.pages.size();
        const unsigned cpus = UsableCpus();
        // Within this build's share of the pool, one for each CPU no other build's pages keep busy.
        const unsigned share = cpus > builds ? std::min(cpus - builds, kMaxHelpers / builds) : 0;
        const unsigned helpers = static_cast<unsigned>(std::min<size_t>(share, count - 1));
        if (helpers != 0) RequestHelpers(*this, helpers);
        Work();
        if (helpers != 0) LeaveHelpers(*this);
        building--;
        // Only once every other page was given.
        if (CancelSet(options_.cancel)) error_ = BuildError::Cancelled;
        if (count > 1 && error_.load() == BuildError::None && !pages_.Page(0, count, first_)) error_ = BuildError::Cancelled;
        BuildResult result;
        result.error = error_.load();
        result.failedImages = images_.Failed();
        return result;
    }

    void Work() override {
        RAYOMD_THREAD_OBJECT(PageBuffers, buffers);
        PageHost host(scene_, fonts_, images_, limits_, options_.cancel);
        const size_t count = scene_.pages.size();
        // The first page last: what it is named stands for the whole export (--skip-unchanged).
        for (size_t turn; (turn = next_.fetch_add(1, std::memory_order_relaxed)) < count;) {
            const size_t page = turn + 1 < count ? turn + 1 : 0;
            if (error_.load(std::memory_order_relaxed) != BuildError::None || CancelSet(options_.cancel)) break;
            BuildError error = Draw(page, host, buffers);
            if (error == BuildError::None) {
                if (page == 0 && count > 1) first_.swap(buffers.png);
                else if (!pages_.Page(page, count, buffers.png)) error = BuildError::Cancelled;
            }
            if (error != BuildError::None) error_ = error;
        }
        buffers.Trim();
    }

private:
    BuildError Draw(size_t index, PageHost& host, PageBuffers& buffers) const {
        const ScenePage& page = scene_.pages[index];
        const double width = scene_.width, height = page.top - page.bottom;
        if (!(width > 0.0) || !(height > 0.0)) return BuildError::OutputTooLarge;
        const double scale = std::min({ dpi_ / 72.0, kMaxPageSide / width, kMaxPageSide / height,
                                        ExactMath::Sqrt(kMaxPagePixels / (width * height)) });
        const int columns = static_cast<int>(std::max<long long>(1, ExactMath::LlRound(width * scale)));
        const int rows = static_cast<int>(std::max<long long>(1, ExactMath::LlRound(height * scale)));
        std::string_view content = page.layers[0];
        uint32_t background = 0xFFFFFFFFu;
        TakeBackground(content, width, height, background);
        R::Canvas& canvas = buffers.canvas;
        // The page fills its image: the sides' scales differ by what rounding them to pixels did.
        const double down = rows / height;
        const R::Matrix base{ columns / width, 0, 0, -down, 0, page.top * down };
        const auto draw = [&] {
            R::WorkBudget budget;
            budget.cancel = options_.cancel;
            canvas.SetBudget(&budget);
            for (const std::string_view layer : { content, page.layers[1], page.layers[2] }) {
                if (layer.empty()) continue;
                ContentPainter painter(host, canvas, budget, base);
                painter.SnapBoxes();
                painter.Run(layer);
            }
            canvas.SetBudget(nullptr);
            return !CancelSet(options_.cancel);
        };
        const size_t across = static_cast<size_t>(columns), rowCount = static_cast<size_t>(rows);
        const int dpi = static_cast<int>(ExactMath::LlRound(scale * 72.0));
        // A page without forms is kept, and drawn a band of rows at a time: that stays in the cache until it is encoded.
        // A form's drawing has a budget, which would pay for each band, so its page is drawn whole.
        host.Release();
        R::DisplayList& list = buffers.list;
        struct Emptied {
            R::DisplayList& list;
            ~Emptied() { list.Clear(); }   // lets its images go
        } emptied{ list };
        Shown shown = ShownOn(page);
        bool kept = !shown.forms;
        if (kept) {
            canvas.Record(list, columns, rows);
            if (!draw()) return BuildError::Cancelled;
            kept = list.Whole();
            shown.pictures = shown.pictures || list.HasPictures();      // an emoji's
        }
        // In a palette's colours where they are few enough, else in pixels.
        if (!shown.pictures) {
            const size_t stride = across + 1;   // PNG's filter byte before each row
            const size_t bandRows = kept ? std::min(rowCount, kBandBytes / stride + 1) : rowCount;
            IndexedPngEncoder encoder(across, rowCount, buffers.png);
            const size_t history = bandRows < rowCount ? encoder.History() : 0;   // rows of the bands before
            uint8_t* const room = buffers.entries.Take(stride * (history + bandRows) + 2 * kIndexedMargin);
            if (room == nullptr) return BuildError::OutputTooLarge;
            uint8_t* const before = room + kIndexedMargin;
            uint8_t* const band = before + history * stride;
            if (buffers.palette == nullptr) buffers.palette.reset(new R::Palette);
            R::Palette& palette = *buffers.palette;
            palette.Reset(background);
            if (kept) buffers.repeats.Reset(stride);
            for (size_t top = 0; top < rowCount && !palette.Failed(); top += bandRows) {
                const size_t count = std::min(bandRows, rowCount - top);
                if (top != 0) std::memmove(before, before + bandRows * stride, history * stride);
                if (CancelSet(options_.cancel)) return BuildError::Cancelled;
                std::memset(band, 0, count * stride + kIndexedMargin);
                canvas.SetTarget(R::IndexedSurface{ band + 1, columns, static_cast<int>(count), static_cast<int>(stride) }, palette, static_cast<int>(top));
                if (kept) {
                    canvas.Draw(list);
                    buffers.repeats.Read(list, static_cast<int>(top), static_cast<int>(top + count));
                } else if (!draw()) {
                    return BuildError::Cancelled;
                }
                if (!palette.Failed()) encoder.Encode(band, count, kept ? &buffers.repeats : nullptr);
            }
            if (!palette.Failed()) {
                encoder.Finish(palette, dpi);
                return BuildError::None;
            }
        }
        if (!kept) {
            uint32_t* const pixels = buffers.Clear(columns, rows, background);
            if (pixels == nullptr) return BuildError::OutputTooLarge;
            canvas.SetTarget(R::Surface{ pixels, columns, rows, columns });
            canvas.TrackRows(buffers.drawn.data());
            if (!draw()) return BuildError::Cancelled;
            EncodePagePng(pixels, across, rowCount, buffers.drawn.data(), background, dpi, buffers.png);
            return BuildError::None;
        }
        const size_t bandRows = std::min(rowCount, kPixelBandBytes / (across * sizeof(uint32_t)) + 1);
        uint32_t* const before = buffers.Rows((bandRows + 1) * across);   // the row above the band
        if (before == nullptr) return BuildError::OutputTooLarge;
        uint32_t* const band = before + across;
        PagePngEncoder encoder(across, rowCount, list.Grey() && AllGrey(&background, 1), dpi, buffers.png);
        for (size_t top = 0; top < rowCount; top += bandRows) {
            const size_t count = std::min(bandRows, rowCount - top);
            if (top != 0) std::memcpy(before, before + bandRows * across, across * sizeof(uint32_t));
            if (CancelSet(options_.cancel)) return BuildError::Cancelled;
            R::FillPixels(band, count * across, background);
            buffers.drawn.assign(count, R::RowSpan());
            canvas.SetTarget(R::Surface{ band, columns, static_cast<int>(count), columns }, static_cast<int>(top));
            canvas.TrackRows(buffers.drawn.data());
            canvas.Draw(list);
            encoder.Encode(band, count, buffers.drawn.data());
        }
        encoder.Finish();
        return BuildError::None;
    }

    // What a page shows besides text and rules.
    struct Shown {
        bool forms = false;
        bool pictures = false;   // raster images or gradients, for which a palette is too small
    };
    Shown ShownOn(const ScenePage& page) const {
        Shown shown;
        for (const std::string_view layer : page.layers) {
            ForEachImage(layer, [&](size_t index) {
                if (index >= scene_.images.size()) return;
                const SvgForm* const form = scene_.images[index].form;
                shown.forms = shown.forms || form != nullptr;
                shown.pictures = shown.pictures || form == nullptr || !form->shadings.empty() || form->content.find("/Im") != std::string::npos;
            });
        }
        return shown;
    }

    const PageScene& scene_;
    const PageFonts& fonts_;
    const PdfOptions& options_;
    PngPages& pages_;
    PageImages images_;
    const FormLimits limits_;
    const int dpi_;
    std::atomic<size_t> next_{ 0 };
    std::atomic<BuildError> error_{ BuildError::None };
    std::string first_;
};

class PngSink final : public PageSink {
public:
    PngSink(const PdfOptions& options, PngPages& pages) : options_(options), pages_(pages) {}

    BuildResult Take(const PageScene& scene) override {
        DocumentFont fallback;
        if (!PageFonts::SystemHasFaces() && scene.fallback != nullptr) {
            fallback = scene.fallback();
            // No font at all: only pages that show nothing in a standard font can be drawn.
            if (fallback.font == nullptr && NeedsStandardFont(scene)) return { BuildError::FontUnavailable };
        }
        const PageFonts fonts(scene.fonts, fallback, scene.serif);
        return PageJob(scene, fonts, options_, pages_).Run();
    }

private:
    // Whether a page or a picture on it has text in a standard font: the document's, where it has no fonts of
    // its own, else the page numbers' Helvetica.
    static bool NeedsStandardFont(const PageScene& scene) {
        const bool own = scene.fonts[0].font != nullptr;
        const auto names = [own](std::string_view content) {
            for (size_t at = content.find("/F"); at != std::string_view::npos && at + 3 < content.size(); at = content.find("/F", at + 2)) {
                const char face = content[at + 2];
                if (content[at + 3] == ' ' && (own ? face == 'N' : face >= '1' && face <= '5')) return true;
            }
            return false;
        };
        return std::any_of(scene.pages.begin(), scene.pages.end(), [&](const ScenePage& page) {
                   return std::any_of(std::begin(page.layers), std::end(page.layers), names);
               }) ||
            std::any_of(scene.images.begin(), scene.images.end(), [&](const PageImage& image) { return image.form != nullptr && names(image.form->content); });
    }

    const PdfOptions& options_;
    PngPages& pages_;
};

} // namespace
} // namespace TinyPdf::Internal

namespace TinyPdf {

BuildResult BuildPng(const std::string& markdown, const PdfOptions& options, PngPages& pages) {
    Internal::PngSink sink(options, pages);
    return Internal::DrawPages(markdown, options, sink);
}

BuildResult BuildBookPng(const Book& book, const PdfOptions& options, PngPages& pages) {
    Internal::PngSink sink(options, pages);
    return Internal::DrawBookPages(book, options, sink);
}

} // namespace TinyPdf
