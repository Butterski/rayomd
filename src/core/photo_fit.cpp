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
// Of a photo that cannot be turned without loss, as its edges are no whole blocks: at most, with the file's own divisors
// where they are coarser.
constexpr int kTurnedQuality = 95;
// A photo of nearly the size it needs stays: a second loss for less than a tenth of a side.
constexpr double kWorthwhile = 0.9;
constexpr size_t kMaxKeptPhotoBytes = size_t(32) << 20;
// What a build may decode past the pixels that its files' bytes stand for (kPhotoPixelsPerByte): at a file's first decoding the rest
// is charged, at each further one, for another size, all of them; together at most as many as a PDF's images (kDecodeBudgetPixels in tiny_pdf.cpp). Their own, so that no other picture is lost to them.
std::atomic<uint64_t> g_maxPixels{ uint64_t(1) << 30 };
// What a photo's coefficients may take, a progressive file's or one's that is turned, and on a helper, where there are
// several at once: the build then makes the photo itself.
constexpr size_t kCoefficientBytes = size_t(256) << 20;
constexpr size_t kHelperCoefficientBytes = size_t(96) << 20;
// The photos that are made ahead for one document, and what they may take until they are shown: past it the helpers leave.
constexpr size_t kMaxAhead = 2048;
constexpr size_t kMaxAheadBytes = size_t(48) << 20;

// The process's helper threads that nothing else keeps busy, for one photo: those a document has several of are made side by side
// first (PhotoFitter::Ahead).
class HelperCrew final : public RayoMd::Raster::PhotoCrew, public HelperJob {
public:
    void Run(void (*work)(void*), void* context) override {
        work_ = work;
        context_ = context;
        const unsigned helpers = std::min(kMaxHelpers, RayoMd::Thread::SpareCpus());
        if (helpers != 0) RequestHelpers(*this, helpers);
        work(context);
        if (helpers != 0) LeaveHelpers(*this);
    }
    void Work() override { work_(context_); }

private:
    void (*work_)(void*) = nullptr;
    void* context_ = nullptr;
};
// Smaller ones are read before a thread is awake.
constexpr uint64_t kLeastCrewPixels = uint64_t(1) << 20;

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

// The share of its pixels a side of the picture needs, 1 for all of them.
double PhotoFitter::Share(const ImageSource* source, double width, double height) const {
    if (source != nullptr && source->heightHint == kKeepsPixels) return 1.0;
    const bool covers = source != nullptr && source->heightHint == kCoversRoom;
    double w = width * 0.75, h = height * 0.75;
    PlacePicture(source != nullptr ? *source : ImageSource(), roomWidth_, roomHeight_, covers, w, h);
    return std::max(w / width, h / height) * options_.imageDpi / 72.0;
}

PhotoFitter::Facts PhotoFitter::Look(std::string_view bytes) {
    Facts facts;
    uint8_t orientation = 1;
    if (bytes.substr(0, 3) != "\xFF\xD8\xFF" || !ImagePixelSize(bytes, facts.width, facts.height, orientation)) return Facts();
    if (orientation >= 5) std::swap(facts.width, facts.height);
    facts.orientation = orientation;
    facts.bytes = bytes.size();
    return facts;
}

// The facts of a local file by its first bytes; false where it has to be read whole, a small one or one whose header comes late.
bool PhotoFitter::LookAtHead(const ResolvedImage& image, const PdfOptions& options, Facts& facts) {
    const auto file = KeepResolvedImage(image, options, [&facts](std::string_view head) {
        facts = Look(head);
        return facts.orientation != 0 || head.substr(0, 3) != "\xFF\xD8\xFF" ? HeadTells::All : HeadTells::More;
    });
    if (file == nullptr) return false;
    facts.bytes = file->identity.size;
    return true;
}

// The place of the facts of the file `key`, whose `bytes` are looked at the first time.
uint32_t PhotoFitter::Look(const std::string& key, std::string_view bytes) {
    const auto [looked, first] = known_.try_emplace(key, static_cast<uint32_t>(facts_.size()));
    if (first) facts_.push_back(Look(bytes));
    return looked->second;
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

uint64_t PhotoFitter::Cost(const Facts& facts, bool again) {
    const uint64_t pixels = static_cast<uint64_t>(facts.width) * facts.height, held = facts.bytes * kPhotoPixelsPerByte;
    return again ? pixels : pixels > held ? pixels - held : 0;
}

bool PhotoFitter::Charge(Facts& facts) {
    const uint64_t cost = Cost(facts, facts.decoded);
    if (cost > pixels_) return false;
    pixels_ -= cost;
    facts.decoded = true;
    return true;
}

// The photo of a file reduced to `width` x `height`, or with 0 upright at its size; false where it cannot be made or the
// reduced one would be no smaller than the file. Kept between processes by what decides it: a change of what
// raster/jpeg.h writes needs another "photo 3".
bool PhotoFitter::Make(std::string_view bytes, const Facts& facts, uint32_t width, uint32_t height, size_t coefficientBytes,
    std::string& out) const {
    const bool reduce = width != 0;
    const bool keep = !options_.imageCacheDirectory.empty() && static_cast<uint64_t>(facts.width) * facts.height >= kImageCacheMinPixels;
    std::string digest;
    if (keep) {
        std::string key = "photo 3 " + RayoMd::PdfSource::Sha256Hex(bytes);
        for (const uint32_t part : { width, height }) key += ' ' + std::to_string(part);
        digest = RayoMd::PdfSource::Sha256Hex(key);
        std::string kind;
        if (LoadCachedPicture(options_.imageCacheDirectory, digest, kMaxKeptPhotoBytes, out, kind)) return true;
    }
    const auto* const data = reinterpret_cast<const uint8_t*>(bytes.data());
    RayoMd::Raster::PhotoTarget target;
    target.width = static_cast<int>(reduce ? width : facts.width);
    target.height = static_cast<int>(reduce ? height : facts.height);
    target.orientation = facts.orientation;
    target.quality = reduce ? kReducedQuality : kTurnedQuality;
    target.ownDivisors = !reduce;
    target.keepProfile = true;
    target.coefficientBytes = coefficientBytes;
    target.cancel = options_.cancel;
    HelperCrew crew;
    if (static_cast<uint64_t>(facts.width) * facts.height >= kLeastCrewPixels) target.crew = &crew;
    if (reduce) {
        if (!RayoMd::Raster::ShrinkPhoto(data, bytes.size(), target, out) || out.size() >= bytes.size()) return false;
    } else if (!RayoMd::Raster::TurnPhoto(data, bytes.size(), target, out) && !RayoMd::Raster::ShrinkPhoto(data, bytes.size(), target, out)) {
        return false;
    } else if (out.size() / 2 > bytes.size()) {   // of a few coarse colours: rather on its side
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
        uint32_t width = 0;      // 0: turned at its size
        uint32_t height = 0;
        bool decoded = false;    // charged
        std::string photo;       // empty: none was made
    };

    explicit Ahead(const PhotoFitter& photoFitter) : fitter(photoFitter), known(photoFitter.has_), pixels(photoFitter.pixels_) {}

    void Work() override {
        std::unique_lock<std::mutex> hold(lock);
        while (held < kMaxAheadBytes && MakeNext(hold)) {}
        helpers--;
    }

    // Under the lock: helpers for what is to be done, as they leave where the photos made take too much.
    void Call() {
        const size_t waiting = items.size() - std::min(next, items.size());
        const unsigned wanted = static_cast<unsigned>(std::min<size_t>({ kMaxHelpers, spare, waiting }));
        if (stopped || held >= kMaxAheadBytes || helpers >= wanted) return;
        const unsigned more = wanted - helpers;
        helpers = wanted;
        RequestHelpers(*this, more);
    }

    // Makes the first photo no one has begun, without the lock; false where there is none.
    bool MakeNext(std::unique_lock<std::mutex>& hold) {
        while (next < items.size() && items[next]->state != kWaiting) next++;
        if (next == items.size() || stopped || CancelSet(fitter.options_.cancel)) return false;
        Item& item = *items[next++];
        item.state = kWorking;
        hold.unlock();
        const PdfOptions& options = fitter.options_;
        UrlFetchBudget none;
        std::string bytes;
        Facts facts;
        const auto read = [&] { return ReadResolvedImage(item.image, options, none, item.source->src, bytes); };
        if (!LookAtHead(item.image, options, facts) && read()) facts = Look(bytes);
        const bool reduce = fitter.Reduces() && fitter.Target(facts, item.source, item.width, item.height);
        bool make = reduce ? known == nullptr || !known(item.image, Sized(item.key.substr(0, item.fileKey), item.width, item.height))
                           : fitter.turns_ && facts.orientation > 1 && MayTurn(facts);
        hold.lock();
        // What the build may decode, and no more, is made ahead of it.
        bool again = false;
        for (const std::unique_ptr<Item>& other : items) {
            again = again || (other->decoded && other->fileKey == item.fileKey && other->key.compare(0, item.fileKey, item.key, 0, item.fileKey) == 0);
        }
        const uint64_t cost = Cost(facts, again);
        make = make && cost <= pixels;
        if (make) pixels -= cost;
        item.decoded = make;
        hold.unlock();
        make = make && (!bytes.empty() || (read() && facts.SameAs(Look(bytes))));
        if (!make || !fitter.Make(bytes, facts, item.width, item.height, kHelperCoefficientBytes, item.photo)) item.photo.clear();
        item.fileSize = bytes.size();
        hold.lock();
        held += item.photo.size();
        item.state = kReady;
        ready.notify_all();
        return true;
    }

    // The photo of the file `key` that `source` shows, `width` x `height`, or 0 for one that is turned, made of a file of `fileSize` bytes; false where the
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
            held -= item.photo.size();
            out = std::move(item.photo);
            Call();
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

    // Whether a helper has room for any file's coefficients of this size: else it would encode again what the build turns
    // without loss.
    static bool MayTurn(const Facts& facts) {
        constexpr uint64_t kPadding = 32, kBytesPerPixel = 6;   // to whole MCUs; three components of two bytes
        return (facts.width + kPadding) * (facts.height + kPadding) * kBytesPerPixel <= kHelperCoefficientBytes;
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
    size_t held = 0;        // bytes of photos that wait to be taken
    unsigned spare = 0;     // CPUs
    unsigned helpers = 0;   // asked for or at work
    size_t next = 0;
    bool stopped = false;
};

PhotoFitter::~PhotoFitter() {
    if (ahead_) ahead_->Finish();
}

void PhotoFitter::FitAhead(const std::vector<Block>& blocks, LocalImagePolicy& policy, bool turn, Known known) {
    if (ahead_) ahead_->Finish();   // a book's earlier file
    ahead_.reset();
    blocks_ = &blocks;
    policy_ = &policy;
    turns_ = turn;
    has_ = known;
    if (Reduces()) StartAhead();
}

void PhotoFitter::StartAhead() {
    const std::vector<Block>& blocks = *std::exchange(blocks_, nullptr);
    const unsigned spare = RayoMd::Thread::SpareCpus();
    if (spare == 0) return;
    LocalImagePolicy& policy = *policy_;
    std::unique_ptr<Ahead> ahead(new Ahead(*this));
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
    ahead_->spare = spare;
    std::lock_guard<std::mutex> hold(ahead_->lock);
    ahead_->Call();
}

PhotoFitter::Outcome PhotoFitter::Reduce(std::string& key, const ImageSource* source, File& file, std::string& bytes, FittedPhoto& photo) {
    bytes.clear();
    auto known = known_.find(key);
    if (known == known_.end()) {
        Facts facts;
        if (file.Source() == nullptr || !LookAtHead(*file.Source(), options_, facts)) {
            if (!file.Read(bytes)) return Outcome::Unread;
            facts = Look(bytes);
        }
        known = known_.emplace(key, static_cast<uint32_t>(facts_.size())).first;
        facts_.push_back(facts);
    }
    Facts& facts = facts_[known->second];
    uint32_t width = 0, height = 0;
    if (facts.whole || !Target(facts, source, width, height)) {
        facts.whole = true;
        return Outcome::Whole;
    }
    std::string sized = Ahead::Sized(key, width, height);
    // Charged once a size, whatever a cache has of it.
    const bool first = charged_.insert(sized).second;
    if (first && facts.taken >= facts.bytes) {
        facts.whole = true;   // its photos take what it does itself: it serves all places from here on
        return Outcome::Whole;
    }
    if (first && !Charge(facts)) {
        Leave(key, bytes);
        facts.whole = true;
        return Outcome::Whole;
    }
    if (size_t kept = 0; file.Has(sized, kept)) {
        if (first) facts.taken += kept;
        key = std::move(sized);
        return Outcome::Known;
    }
    if (bytes.empty() && !file.Read(bytes)) return Outcome::Unread;
    // Not one that was written over since it was looked at.
    if (!facts.SameAs(Look(bytes)) || (!(ahead_ && ahead_->Take(key, source, bytes.size(), width, height, photo.bytes)) &&
        !Make(bytes, facts, width, height, kCoefficientBytes, photo.bytes))) {
        facts.whole = true;
        return Outcome::Whole;
    }
    if (first) facts.taken += photo.bytes.size();
    photo.width = facts.width;
    photo.height = facts.height;
    key = std::move(sized);
    return Outcome::Reduced;
}

void PhotoFitter::Leave(const std::string& key, std::string_view bytes) {
    Facts& facts = facts_[Look(key, bytes)];
    if (!facts.counted) asTheyAre++;
    facts.counted = true;
}

bool PhotoFitter::Turn(const std::string& key, const ImageSource* source, std::string_view bytes, FittedPhoto& photo) {
    Facts& facts = facts_[Look(key, bytes)];
    if (facts.orientation <= 1) return false;
    if (blocks_ != nullptr && source != nullptr) StartAhead();
    if (!Charge(facts) || (!(ahead_ && ahead_->Take(key, source, bytes.size(), 0, 0, photo.bytes)) &&
            !Make(bytes, facts, 0, 0, kCoefficientBytes, photo.bytes))) {
        return false;
    }
    photo.width = facts.width;
    photo.height = facts.height;
    return true;
}

} // namespace TinyPdf::Internal
