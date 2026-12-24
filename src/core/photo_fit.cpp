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
// The sizes one file is reduced to in a build: each decodes it again, and a line of Markdown asks for one.
constexpr uint32_t kMaxPhotoSizes = 16;
// A camera spends a byte on 2 to 10 pixels, one colour alone is some 100. A file of a few KB may claim 2^28, and
// takes seconds: what a build's files claim past 64 pixels a byte is at most this much together.
constexpr uint64_t kPixelsPerByte = 64;
constexpr uint64_t kMaxEmptyPixels = uint64_t(1) << 26;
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

PhotoFitter::PhotoFitter(const PdfOptions& options) : options_(options) {
    if (!Reduces()) return;
    const PdfPageSize page = ResolvePageSize(options.pageSize);
    const double margin = options.slides == SlideSyntax::On ? 0.0 : ResolveMarginPoints(options.margin, page);
    SetRoom(page.width - margin * 2.0, page.height - margin * 2.0);
}

std::string PhotoFitter::SizeKey(const ImageSource& source) const {
    std::string key = "\nat";
    for (const double part : { static_cast<double>(options_.imageDpi), roomWidth_ * 100.0, roomHeight_ * 100.0,
             source.widthHint * 1000.0, source.heightHint * 1000.0, source.widthPercent ? 1.0 : 0.0 }) {
        key += ' ';
        key += std::to_string(static_cast<long long>(std::clamp(part, -1e15, 1e15)));
    }
    return key;
}

const ImageSource* PhotoFitter::TakeSize(std::string& key, const ImageSource& source) {
    std::string sized = key + SizeKey(source);
    if (sizes_.count(sized) == 0) {   // not a size of the file yet, as another chapter's may be
        uint32_t& taken = sizes_[key];
        if (taken == kMaxPhotoSizes) {
            key += SizeKey(ImageSource());
            return nullptr;
        }
        taken++;
        sizes_.emplace(sized, 1);
    }
    key = std::move(sized);
    return &source;
}

// The share of its pixels a side of the picture needs, 1 for all of them: its size as FitPicture and the PDF's
// FitImage work it out.
double PhotoFitter::Share(const ImageSource* source, double width, double height) const {
    if (!Reduces() || (source != nullptr && source->heightHint == kKeepsPixels)) return 1.0;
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

bool PhotoFitter::Admit(uint64_t pixels, uint64_t bytes) {
    const uint64_t held = bytes * kPixelsPerByte;
    if (pixels <= held) return true;
    if (pixels - held > kMaxEmptyPixels - emptyPixels_) return false;
    emptyPixels_ += pixels - held;
    return true;
}

struct PhotoFitter::Plan {
    uint32_t width = 0;    // the file's, upright
    uint32_t height = 0;
    bool reduce = false;   // to the target's size; else only turned
    bool turn = false;     // it must come out upright, reduced or not
    RayoMd::Raster::PhotoTarget target;

    bool Same(const Plan& other) const {
        return width == other.width && height == other.height && reduce == other.reduce && turn == other.turn &&
            target.width == other.target.width && target.height == other.target.height && target.orientation == other.target.orientation;
    }
};

bool PhotoFitter::MakePlan(std::string_view bytes, const ImageSource* source, bool turn, Plan& plan) const {
    uint8_t orientation = 1;
    if (bytes.substr(0, 3) != "\xFF\xD8\xFF" || !ImagePixelSize(bytes, plan.width, plan.height, orientation)) return false;
    if (orientation >= 5) std::swap(plan.width, plan.height);
    const double share = Share(source, plan.width, plan.height);
    plan.reduce = share < kWorthwhile;
    plan.turn = turn && orientation > 1;
    // Rounded up, so that a reduced picture is no smaller than its place.
    const auto side = [&](uint32_t pixels) {
        const double needed = plan.reduce ? pixels * share : pixels;
        const int whole = static_cast<int>(needed);
        return std::clamp(whole < needed ? whole + 1 : whole, 1, static_cast<int>(pixels));
    };
    plan.target.width = side(plan.width);
    plan.target.height = side(plan.height);
    plan.target.orientation = orientation;
    plan.target.quality = plan.reduce ? kReducedQuality : kTurnedQuality;
    return plan.reduce || plan.turn;
}

// The photo of `plan`; false where it cannot be made, or would be no smaller and need not be turned.
bool PhotoFitter::Make(std::string_view bytes, const Plan& plan, std::string& out) const {
    // Kept between processes by what decides it. A change of what raster/jpeg.h writes needs another "photo 1".
    const bool keep = !options_.imageCacheDirectory.empty() && static_cast<uint64_t>(plan.width) * plan.height >= kImageCacheMinPixels;
    std::string digest;
    if (keep) {
        std::string key = "photo 1 " + RayoMd::PdfSource::Sha256Hex(bytes);
        for (const int part : { plan.target.width, plan.target.height, plan.target.quality }) key += ' ' + std::to_string(part);
        digest = RayoMd::PdfSource::Sha256Hex(key);
        std::string facts;
        if (LoadCachedPicture(options_.imageCacheDirectory, digest, kMaxKeptPhotoBytes, out, facts)) return true;
    }
    const std::string profile = ProfileSegments(bytes);
    const auto* const data = reinterpret_cast<const uint8_t*>(bytes.data());
    RayoMd::Raster::PhotoTarget target = plan.target;
    target.segments = profile;
    const bool reduced = plan.reduce && RayoMd::Raster::ShrinkPhoto(data, bytes.size(), target, out) &&
        (plan.turn || out.size() < bytes.size());
    if (!reduced) {
        if (!plan.turn) return false;
        if (!RayoMd::Raster::TurnPhoto(data, bytes.size(), target.orientation, profile, out)) {
            target.width = static_cast<int>(plan.width);
            target.height = static_cast<int>(plan.height);
            target.quality = kTurnedQuality;
            if (!RayoMd::Raster::ShrinkPhoto(data, bytes.size(), target, out)) return false;
        }
    }
    if (keep) StoreCachedPicture(options_.imageCacheDirectory, digest, kMaxKeptPhotoBytes, out, "photo");
    return true;
}

// FitAhead's photos, taken by the helpers in the document's order. The build makes a photo itself where no helper has
// begun it, and the next ones while one is being made; that an item's file was another by then shows in its plan or its
// size. What a build writes depends on none of this: the same file at the same size gives the same bytes.
struct PhotoFitter::Ahead final : public HelperJob {
    enum State : uint8_t { kWaiting, kWorking, kReady, kTaken };
    struct Item {
        std::string key;
        ResolvedImage image;
        const ImageSource* source = nullptr;
        State state = kWaiting;
        size_t fileSize = 0;
        Plan plan;
        std::string photo;   // empty: none was made
    };

    Ahead(const PhotoFitter& photoFitter, bool turned) : fitter(photoFitter), turn(turned) {}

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
        // One whose pixels its bytes do not hold is the build's to admit (Admit).
        if (!ReadResolvedImage(item.image, fitter.options_, none, item.source->src, bytes) ||
            !fitter.MakePlan(bytes, item.source, turn, item.plan) ||
            static_cast<uint64_t>(item.plan.width) * item.plan.height > bytes.size() * kPixelsPerByte ||
            !fitter.Make(bytes, item.plan, item.photo)) {
            item.photo.clear();
        }
        item.fileSize = bytes.size();
        hold.lock();
        item.state = kReady;
        ready.notify_all();
        return true;
    }

    // The photo of `key` made of a file of `fileSize` bytes as `plan` says; false where the build makes it.
    bool Take(std::string_view key, size_t fileSize, const Plan& plan, std::string& out) {
        std::unique_lock<std::mutex> hold(lock);
        for (const std::unique_ptr<Item>& known : items) {
            Item& item = *known;
            if (item.key != key) continue;
            if (item.state == kWaiting) item.state = kTaken;
            while (item.state == kWorking && MakeNext(hold)) {}
            ready.wait(hold, [&item] { return item.state != kWorking; });
            if (item.state != kReady || item.photo.empty() || item.fileSize != fileSize || !item.plan.Same(plan)) return false;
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

    const PhotoFitter& fitter;
    const bool turn;
    std::vector<std::unique_ptr<Item>> items;   // complete before the helpers come
    std::mutex lock;           // the items' states, `next` and `stopped`
    std::condition_variable ready;
    size_t next = 0;
    bool stopped = false;
};

PhotoFitter::~PhotoFitter() {
    if (ahead_) ahead_->Finish();
}

void PhotoFitter::FitAhead(const std::vector<Block>& blocks, LocalImagePolicy& policy, bool turn, Known known, const void* context) {
    if (ahead_) ahead_->Finish();   // a book's earlier file
    ahead_.reset();
    const unsigned spare = Reduces() ? RayoMd::Thread::SpareCpus() : 0;
    if (spare == 0) return;
    std::unique_ptr<Ahead> ahead(new Ahead(*this, turn));
    const auto add = [&](const ImageSource& source) {
        if (ahead->items.size() == kMaxAhead || IsHttpUrl(source.src)) return;
        std::unique_ptr<Ahead::Item> item(new Ahead::Item);
        if (!ResolveImageSource(policy, options_, source.src, EmbedImageBase(source), item->image)) return;
        item->key = item->image.key + SizeKey(source);
        for (const std::unique_ptr<Ahead::Item>& other : ahead->items) {
            if (other->key == item->key) return;
        }
        if (known != nullptr && known(context, item->key, item->image.pathUtf8)) return;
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

bool PhotoFitter::Fit(std::string_view key, std::string_view bytes, const ImageSource* source, bool turn, FittedPhoto& photo) {
    refused_ = false;
    Plan plan;
    if (!MakePlan(bytes, source, turn, plan)) return false;
    refused_ = !Admit(static_cast<uint64_t>(plan.width) * plan.height, bytes.size());
    if (refused_) return false;
    photo.width = plan.width;
    photo.height = plan.height;
    return (ahead_ && ahead_->Take(key, bytes.size(), plan, photo.bytes)) || Make(bytes, plan, photo.bytes);
}

} // namespace TinyPdf::Internal
