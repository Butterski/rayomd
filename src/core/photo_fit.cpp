// SPDX-License-Identifier: Apache-2.0

#include "photo_fit.h"

#include "embeds.h"
#include "export_options.h"
#include "export_shared.h"
#include "helper_pool.h"
#include "image_cache.h"
#include "image_info.h"
#include "image_source.h"
#include "rayomd_pdf_source.h"
#include "../common/thread_object.h"
#include "../raster/jpeg.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace TinyPdf::Internal {
namespace {

constexpr int kReducedQuality = 85;
// Of a photo that cannot be turned without loss: its edges are no whole blocks.
constexpr int kTurnedQuality = 95;
// A photo of nearly the size it needs stays: a second loss for less than a tenth of a side.
constexpr double kWorthwhile = 0.9;
constexpr size_t kMaxKeptPhotoBytes = size_t(32) << 20;
// The pixels of the photos one build decodes, each time it does, as the images of a PDF have (kDecodeBudgetPixels in
// tiny_pdf.cpp): 88 photos of 12 megapixels. Their own, so that a document loses no other picture to them.
std::atomic<uint64_t> g_maxPixels{ uint64_t(1) << 30 };
// What a photo's coefficients may take, a progressive file's or one's that is turned, and on a helper, where there are
// several at once: the build then makes the photo itself.
constexpr size_t kCoefficientBytes = size_t(256) << 20;
constexpr size_t kHelperCoefficientBytes = size_t(64) << 20;
// The photos FitAhead makes for one document, which are held until they are shown.
constexpr size_t kMaxAhead = 256;

// The segments of a JPEG's ICC profile, whole and in order: iPhones write Display P3.
std::string ProfileSegments(std::string_view bytes) {
    std::string segments;
    const auto at = [&](size_t i) { return static_cast<uint8_t>(bytes[i]); };
    for (size_t i = 2; i + 4 <= bytes.size() && at(i) == 0xFF;) {
        const uint8_t marker = at(i + 1);
        if (marker == 0xFF) {
            i++;
            continue;
        }
        const size_t length = size_t(2) + (static_cast<size_t>(at(i + 2)) << 8 | at(i + 3));
        if (marker == 0xDA || marker == 0xD9 || length < 4 || length > bytes.size() - i) break;
        const std::string_view segment = bytes.substr(i, length);
        if (marker == 0xE2 && segment.substr(4, 12) == std::string_view("ICC_PROFILE\0", 12)) segments += segment;
        i += length;
    }
    return segments;
}

} // namespace

uint64_t PhotoFitter::SetMaxPixels(uint64_t pixels) {
    return g_maxPixels.exchange(pixels);
}

PhotoFitter::PhotoFitter(const PdfOptions& options) : options_(options), pixels_(g_maxPixels.load(std::memory_order_relaxed)) {
    if (!Reduces()) return;
    const PdfPageSize page = ResolvePageSize(options.pageSize);
    const double margin = options.slides == SlideSyntax::On ? 0.0 : ResolveMarginPoints(options.margin, page);
    SetRoom(page.width - margin * 2.0, page.height - margin * 2.0);
}

std::string PhotoFitter::SizeKey(const ImageSource& source) const {
    std::string key = "\nat";
    for (const double part : { source.widthHint * 1000.0, source.heightHint * 1000.0, source.widthPercent ? 1.0 : 0.0 }) {
        key += ' ';
        key += std::to_string(static_cast<long long>(std::clamp(part, -1e15, 1e15)));
    }
    return key;
}

// The share of its pixels a side of the picture needs, 1 for all of them: its size as FitPicture and the PDF's
// FitImage work it out.
double PhotoFitter::Share(const ImageSource* source, double width, double height) const {
    if (source != nullptr && source->heightHint == kKeepsPixels) return 1.0;
    double w = width * 0.75, h = height * 0.75;
    const double wantW = source == nullptr ? 0.0 : source->widthPercent ? source->widthHint * roomWidth_ : source->widthHint;
    const double wantH = source == nullptr ? 0.0 : source->heightHint;
    if (wantW > 0.0) w = wantW;
    if (wantH > 0.0) h = wantH;
    if (wantW > 0.0 && !(wantH > 0.0)) h = height * w / width;
    if (wantH > 0.0 && !(wantW > 0.0)) w = width * h / height;
    const double across = roomWidth_ / w, down = roomHeight_ / h;
    const bool covers = source != nullptr && source->heightHint == kCoversRoom;
    const double scale = std::min(1.0, covers ? std::max(across, down) : std::min(across, down));
    return std::max(w * scale / width, h * scale / height) * options_.imageDpi / 72.0;
}

PhotoFitter::Facts PhotoFitter::Look(std::string_view bytes) const {
    Facts facts;
    uint8_t orientation = 1;
    if (bytes.substr(0, 3) != "\xFF\xD8\xFF" || !ImagePixelSize(bytes, facts.width, facts.height, orientation)) return Facts();
    if (orientation >= 5) std::swap(facts.width, facts.height);
    facts.orientation = orientation;
    return facts;
}

// The size of the reduced picture; false for a file that stands whole.
bool PhotoFitter::Target(const Facts& facts, const ImageSource* source, uint32_t& width, uint32_t& height) const {
    if (facts.orientation == 0) return false;
    const double share = Share(source, facts.width, facts.height);
    if (!(share < kWorthwhile)) return false;
    // Rounded up, so that a reduced picture is no smaller than its place.
    const auto side = [share](uint32_t pixels) {
        const double needed = pixels * share;
        const uint32_t whole = static_cast<uint32_t>(needed);
        return std::clamp<uint32_t>(whole < needed ? whole + 1 : whole, 1, pixels);
    };
    width = side(facts.width);
    height = side(facts.height);
    return true;
}

bool PhotoFitter::Charge(const Facts& facts) {
    const uint64_t pixels = static_cast<uint64_t>(facts.width) * facts.height;
    if (pixels > pixels_) return false;
    pixels_ -= pixels;
    return true;
}

// The photo of a file reduced to `width` x `height`, or with 0 upright at its size; false where it cannot be made or the
// reduced one would be no smaller than the file. Kept between processes by what decides it: a change of what
// raster/jpeg.h writes needs another "photo 2".
bool PhotoFitter::Make(std::string_view bytes, const Facts& facts, uint32_t width, uint32_t height, size_t coefficientBytes,
    std::string& out) const {
    const bool reduce = width != 0;
    const bool keep = !options_.imageCacheDirectory.empty() && static_cast<uint64_t>(facts.width) * facts.height >= kImageCacheMinPixels;
    std::string digest;
    if (keep) {
        std::string key = "photo 2 " + RayoMd::PdfSource::Sha256Hex(bytes);
        for (const uint32_t part : { width, height }) key += ' ' + std::to_string(part);
        digest = RayoMd::PdfSource::Sha256Hex(key);
        std::string kind;
        if (LoadCachedPicture(options_.imageCacheDirectory, digest, kMaxKeptPhotoBytes, out, kind)) return true;
    }
    const std::string profile = ProfileSegments(bytes);
    const auto* const data = reinterpret_cast<const uint8_t*>(bytes.data());
    RayoMd::Raster::PhotoTarget target;
    target.width = static_cast<int>(reduce ? width : facts.width);
    target.height = static_cast<int>(reduce ? height : facts.height);
    target.orientation = facts.orientation;
    target.quality = reduce ? kReducedQuality : kTurnedQuality;
    target.segments = profile;
    target.coefficientBytes = coefficientBytes;
    target.cancel = options_.cancel;
    if (reduce) {
        if (!RayoMd::Raster::ShrinkPhoto(data, bytes.size(), target, out) || out.size() >= bytes.size()) return false;
    } else if (!RayoMd::Raster::TurnPhoto(data, bytes.size(), target, out) && !RayoMd::Raster::ShrinkPhoto(data, bytes.size(), target, out)) {
        return false;
    }
    if (keep) StoreCachedPicture(options_.imageCacheDirectory, digest, kMaxKeptPhotoBytes, out, "photo");
    return true;
}

// FitAhead's photos, taken by the helpers in the document's order. The build makes a photo itself where no helper has
// begun it, and the next ones while one is being made; that an item's file was another by then shows in its size and
// its target. What a build writes depends on none of this: the same file at the same size gives the same bytes.
struct PhotoFitter::Ahead final : public HelperJob {
    enum State : uint8_t { kWaiting, kWorking, kReady, kTaken };
    struct Item {
        std::string key;     // the file's, with its size after it (SizeKey)
        size_t fileKey = 0;  // how much of it is the file's
        ResolvedImage image;
        const ImageSource* source = nullptr;
        State state = kWaiting;
        size_t fileSize = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        std::string photo;   // empty: none was made
    };

    Ahead(const PhotoFitter& photoFitter, Known has) : fitter(photoFitter), known(has), pixels(photoFitter.pixels_) {}

    void Work() override {
        std::unique_lock<std::mutex> hold(lock);
        while (MakeNext(hold)) {}
    }

    // Makes the first photo no one has begun, without the lock; false where there is none.
    bool MakeNext(std::unique_lock<std::mutex>& hold) {
        while (next < items.size() && items[next]->state != kWaiting) next++;
        if (next == items.size() || stopped || CancelSet(fitter.options_.cancel)) return false;
        Item& item = *items[next++];
        item.state = kWorking;
        hold.unlock();
        UrlFetchBudget none;
        std::string bytes;
        const bool read = ReadResolvedImage(item.image, fitter.options_, none, item.source->src, bytes);
        const Facts facts = read ? fitter.Look(bytes) : Facts();
        bool make = fitter.Target(facts, item.source, item.width, item.height) &&
            (known == nullptr || !known(item.image, Sized(item.key.substr(0, item.fileKey), item.width, item.height)));
        hold.lock();
        // What the build may decode, and no more, is made ahead of it.
        const uint64_t size = static_cast<uint64_t>(facts.width) * facts.height;
        make = make && size <= pixels;
        if (make) pixels -= size;
        hold.unlock();
        if (!make || !fitter.Make(bytes, facts, item.width, item.height, kHelperCoefficientBytes, item.photo)) item.photo.clear();
        item.fileSize = bytes.size();
        hold.lock();
        item.state = kReady;
        ready.notify_all();
        return true;
    }

    // The photo of the file `key` that `source` shows, `width` x `height`, made of a file of `fileSize` bytes; false where the
    // build makes it.
    bool Take(std::string_view key, const ImageSource* source, size_t fileSize, uint32_t width, uint32_t height, std::string& out) {
        std::unique_lock<std::mutex> hold(lock);
        for (const std::unique_ptr<Item>& made : items) {
            Item& item = *made;
            if (item.source != source || std::string_view(item.key).substr(0, item.fileKey) != key) continue;
            if (item.state == kWaiting) item.state = kTaken;
            while (item.state == kWorking && MakeNext(hold)) {}
            ready.wait(hold, [&item] { return item.state != kWorking; });
            if (item.state != kReady || item.photo.empty() || item.fileSize != fileSize || item.width != width || item.height != height) return false;
            item.state = kTaken;
            out = std::move(item.photo);
            return true;
        }
        return false;
    }

    // No helper begins another; returns once those at work have left.
    void Finish() {
        {
            std::lock_guard<std::mutex> hold(lock);
            stopped = true;
        }
        LeaveHelpers(*this);
    }

    // The key of a file's photo of a size.
    static std::string Sized(std::string key, uint32_t width, uint32_t height) {
        return std::move(key) + "\nphoto " + std::to_string(width) + 'x' + std::to_string(height);
    }

    const PhotoFitter& fitter;
    const Known known;
    std::vector<std::unique_ptr<Item>> items;   // complete before the helpers come
    std::mutex lock;                            // the items' states, and all below
    std::condition_variable ready;
    uint64_t pixels;
    size_t next = 0;
    bool stopped = false;
};

PhotoFitter::~PhotoFitter() {
    if (ahead_) ahead_->Finish();
}

void PhotoFitter::FitAhead(const std::vector<Block>& blocks, LocalImagePolicy& policy, Known known) {
    if (ahead_) ahead_->Finish();   // a book's earlier file
    ahead_.reset();
    const unsigned spare = Reduces() ? RayoMd::Thread::SpareCpus() : 0;
    if (spare == 0) return;
    std::unique_ptr<Ahead> ahead(new Ahead(*this, known));
    const auto add = [&](const ImageSource& source) {
        if (ahead->items.size() == kMaxAhead || IsHttpUrl(source.src)) return;
        std::unique_ptr<Ahead::Item> item(new Ahead::Item);
        if (!ResolveImageSource(policy, options_, source.src, EmbedImageBase(source), item->image)) return;
        item->fileKey = item->image.key.size();
        item->key = item->image.key + SizeKey(source);
        for (const std::unique_ptr<Ahead::Item>& other : ahead->items) {
            if (other->key == item->key) return;
        }
        item->source = &source;
        ahead->items.push_back(std::move(item));
    };
    WalkBlocks(blocks, [&add](const Block& block) {
        if (block.type != BlockType::Image) return;
        add(*block.image);
        for (const ImageSource& other : block.image->row) add(other);
    });
    if (ahead->items.size() < 2) return;
    ahead_ = std::move(ahead);
    RequestHelpers(*ahead_, static_cast<unsigned>(std::min<size_t>({ kMaxHelpers, spare, ahead_->items.size() })));
}

PhotoFitter::Outcome PhotoFitter::Reduce(std::string& key, const ImageSource* source, File& file, std::string& bytes, FittedPhoto& photo) {
    bytes.clear();
    const auto [looked, first] = known_.try_emplace(key, static_cast<uint32_t>(facts_.size()));
    if (first) {
        if (!file.Read(bytes)) {
            known_.erase(looked);
            return Outcome::Unread;
        }
        facts_.push_back(Look(bytes));
    }
    Facts& facts = facts_[looked->second];   // `looked` ends with the next key
    uint32_t width = 0, height = 0;
    if (facts.whole || !Target(facts, source, width, height)) {
        facts.whole = true;
        return Outcome::Whole;
    }
    std::string sized = Ahead::Sized(key, width, height);
    // Charged once a size, whatever a cache has of it.
    if (known_.try_emplace(sized, 0).second && !Charge(facts)) {
        facts.whole = true;
        return Outcome::Whole;
    }
    if (file.Has(sized)) {
        key = std::move(sized);
        return Outcome::Known;
    }
    if (bytes.empty() && !file.Read(bytes)) return Outcome::Unread;
    if (!(ahead_ && ahead_->Take(key, source, bytes.size(), width, height, photo.bytes)) &&
        !Make(bytes, facts, width, height, kCoefficientBytes, photo.bytes)) {
        facts.whole = true;
        return Outcome::Whole;
    }
    photo.width = facts.width;
    photo.height = facts.height;
    key = std::move(sized);
    return Outcome::Reduced;
}

bool PhotoFitter::Turn(std::string_view bytes, FittedPhoto& photo) {
    const Facts facts = Look(bytes);
    if (facts.orientation <= 1 || !Charge(facts) || !Make(bytes, facts, 0, 0, kCoefficientBytes, photo.bytes)) return false;
    photo.width = facts.width;
    photo.height = facts.height;
    return true;
}

} // namespace TinyPdf::Internal
