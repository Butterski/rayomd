// SPDX-License-Identifier: Apache-2.0
// Glyphs as 8-bit coverage masks (from rayomd-gui's text/glyphcache.h), kept by face, glyph, size,
// horizontal phase, slant and stretch: a page's letters are few, and drawing one again is a blend of its mask.
#pragma once

#include "flatten.h"
#include "geometry.h"
#include "path.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace RayoMd::Raster {

struct GlyphKey {
    uint32_t face = 0;     // the caller's number of the face: one face of one opened font file for as
                           // long as the process runs, as a GlyphStore may outlive the font
    uint16_t glyph = 0;
    uint8_t phase = 0;     // where the pen stands within its pixel, in quarters
    uint8_t slant = 0;     // how far the glyph leans right, in hundredths of its height
    uint32_t size64 = 0;   // pixels per em, in 1/64
    uint32_t stretch = kUnstretched;   // of its width

    static constexpr uint32_t kUnstretched = 4096;

    bool operator==(const GlyphKey& o) const {
        return face == o.face && glyph == o.glyph && phase == o.phase && slant == o.slant && size64 == o.size64 && stretch == o.stretch;
    }
};

struct GlyphKeyHash {
    size_t operator()(const GlyphKey& key) const { return static_cast<size_t>(Mix(key)); }
    static uint64_t Mix(const GlyphKey& key) {
        uint64_t h = static_cast<uint64_t>(key.face) << 32 | static_cast<uint64_t>(key.glyph) << 16 |
                     static_cast<uint64_t>(key.slant) << 8 | key.phase;
        h ^= (static_cast<uint64_t>(key.stretch) << 32 | key.size64) * 0x9E3779B97F4A7C15ull;
        h = (h ^ h >> 29) * 0xBF58476D1CE4E5B9ull;
        return h ^ h >> 32;
    }
};

// A glyph's coverage: `height` rows of `width` bytes, the top one first, each filled up to `stride`, a multiple
// of 16, with zeros for the kernels' steps. Its first pixel is at (left, top)
// from the pen, which stands on the baseline, rounded down to whole pixels. An empty glyph has no width;
// `asPath` one that reaches past 1.5 em and 32 pixels of the pen, which the caller draws as its path.
struct GlyphMask {
    bool asPath = false;
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
    int stride = 0;
    std::vector<uint8_t> alpha;
};

// The mask of `outline`, in units of an em with y up, as `key` has it: its size, phase and slant. One of
// more than 2^18 lines is empty, and so may be one whose making `cancel` ended.
GlyphMask MakeGlyphMask(const Path& outline, const GlyphKey& key, const std::atomic<bool>* cancel = nullptr);

// Masks shared by threads: made once for all of them. Past `budget` bytes the oldest go first.
class GlyphStore {
public:
    explicit GlyphStore(size_t budgetBytes) : budget_(budgetBytes) {}

    // The mask of `key`; null when it has none.
    std::shared_ptr<const GlyphMask> Find(const GlyphKey& key);
    // Keeps `mask` as `key`'s and returns it, or the one another thread kept meanwhile.
    std::shared_ptr<const GlyphMask> Put(const GlyphKey& key, GlyphMask&& mask);

private:
    static size_t Cost(const GlyphMask& mask) { return mask.alpha.size() + sizeof(GlyphMask) + 128; }

    const size_t budget_;
    std::mutex mutex_;
    size_t bytes_ = 0;
    std::unordered_map<GlyphKey, std::shared_ptr<const GlyphMask>, GlyphKeyHash> masks_;
    std::deque<GlyphKey> order_;   // the oldest first
};

// The flattened outlines of the letters a thread made masks of last: the same letter a quarter pixel further, which a line
// of text needs next to surely, takes its lines from here.
class GlyphLines {
public:
    // Adds `outline`, in units of an em with y up, as `key` has it but for its phase. Null for one that MakeGlyphMask
    // has a case for: empty, large, not finite or with very many lines.
    struct Shape;
    const Shape* Add(const GlyphKey& key, const Path& outline);
    const Shape* Find(const GlyphKey& key) const;
    // The mask MakeGlyphMask makes of the shape at the phase of `key`.
    GlyphMask Mask(const Shape& shape, const GlyphKey& key) const;

    struct Shape {
        GlyphKey key;   // its phase 0
        uint32_t firstPoint = 0, firstEnd = 0, ends = 0;
        double minX = 0, minY = 0, maxX = 0, maxY = 0;
    };

private:
    static size_t Slot(const GlyphKey& key) { return GlyphKeyHash()(key) % kSlots; }
    static constexpr size_t kSlots = 256;

    std::vector<uint16_t> slots_;     // a shape's place in shapes_ and one, by its key's hash
    std::vector<Shape> shapes_;
    std::vector<Pt> points_;
    std::vector<uint32_t> ends_;      // of a shape's polygons, counted from its first point
};

// One thread's way to a store: the masks it drew at hand without the store's lock.
class GlyphCache {
public:
    // A mask where it can be drawn from: DisplayList's MaskPlace, but from the pen.
    struct Glyph {
        GlyphKey key;
        uint64_t id;                // GlyphKeyHash::Mix
        const uint8_t* alpha;
        int16_t left, top;
        uint16_t width, height;     // 0 of an empty glyph
        uint32_t page;              // the last page that drew it
        bool asPath;
    };

    // `cancel`: the build's; what it cuts short is not kept in the store.
    GlyphCache(GlyphStore& store, const std::atomic<bool>* cancel) : store_(store), cancel_(cancel), slots_(1024) {}

    // The mask of `key`, valid until the next call, its bytes until the next Release; `outline(path)` draws the glyph
    // when no one has it yet, in units of an em with y up (an empty path for a glyph without an outline).
    template <typename Outline>
    const Glyph& Get(const GlyphKey& key, const Outline& outline) {
        const uint64_t id = GlyphKeyHash::Mix(key);
        size_t slot = static_cast<size_t>(id) & (slots_.size() - 1);
        for (; slots_[slot] != 0; slot = (slot + 1) & (slots_.size() - 1)) {
            Glyph& glyph = glyphs_[slots_[slot] - 1];
            if (glyph.id != id || !(glyph.key == key)) continue;
            if (glyph.page != page_) Draw(glyph);
            return glyph;
        }
        std::shared_ptr<const GlyphMask> mask = store_.Find(key);
        if (mask == nullptr) {
            const GlyphLines::Shape* shape = lines_.Find(key);
            if (shape == nullptr) {
                path_.Clear();
                outline(path_);
                shape = lines_.Add(key, path_);
            }
            GlyphMask made = shape != nullptr ? lines_.Mask(*shape, key) : MakeGlyphMask(path_, key, cancel_);
            const bool whole = cancel_ == nullptr || !cancel_->load(std::memory_order_relaxed);
            mask = whole ? store_.Put(key, std::move(made)) : std::make_shared<const GlyphMask>();
        }
        return Keep(key, id, slot, std::move(mask));
    }
    // The same mask again by its place, `Place` of the one Get gave last, for as long as Generation() stays.
    const Glyph& At(uint32_t place) {
        Glyph& glyph = glyphs_[place];
        if (glyph.page != page_) Draw(glyph);
        return glyph;
    }
    uint32_t Place(const Glyph& glyph) const { return static_cast<uint32_t>(&glyph - glyphs_.data()); }
    uint32_t Generation() const { return generation_; }
    // Begins a page: masks drawn before may go.
    void Release();
    // What the masks drawn since the last Release take: the same whatever was drawn before it.
    size_t PageBytes() const { return pageBytes_; }

private:
    static size_t Bytes(const Glyph& glyph) { return static_cast<size_t>((glyph.width + 15) & ~15) * glyph.height; }
    void Draw(Glyph& glyph) {
        glyph.page = page_;
        pageBytes_ += Bytes(glyph);
    }
    const Glyph& Keep(const GlyphKey& key, uint64_t id, size_t slot, std::shared_ptr<const GlyphMask> mask);

    GlyphStore& store_;
    const std::atomic<bool>* const cancel_;
    std::vector<uint32_t> slots_;   // a glyph's place in glyphs_ and one, open addressing by its id, at most half full
    std::vector<Glyph> glyphs_;
    std::vector<std::shared_ptr<const GlyphMask>> masks_;   // theirs
    uint32_t page_ = 0;
    uint32_t generation_ = 1;
    size_t pageBytes_ = 0;
    size_t keptBytes_ = 0;
    GlyphLines lines_;
    Path path_;
};

} // namespace RayoMd::Raster
