// SPDX-License-Identifier: Apache-2.0
// Glyphs as 8-bit coverage masks (from rayomd-gui's text/glyphcache.h), kept by face, glyph, size,
// horizontal phase, slant and stretch: a page's letters are few, and drawing one again is a blend of its mask.
#pragma once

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

// One thread's way to a store: the masks it drew last at hand without the store's lock, by the low bits
// of their key's hash.
class GlyphCache {
public:
    // `cancel`: the build's; what it cuts short is not kept in the store. `slots`: a power of two.
    GlyphCache(GlyphStore& store, const std::atomic<bool>* cancel, size_t slots) : store_(store), cancel_(cancel), slots_(slots) {}

    // The mask of `key`, valid until the next Release; `outline(path)` draws the glyph when no one has it
    // yet, in units of an em with y up (an empty path for a glyph without an outline).
    template <typename Outline>
    const GlyphMask& Get(const GlyphKey& key, const Outline& outline) {
        Slot& slot = slots_[GlyphKeyHash()(key) & (slots_.size() - 1)];
        if (slot.mask == nullptr || !(slot.key == key)) {
            if (slot.mask != nullptr) {
                replacedBytes_ += slot.mask->alpha.size();
                replaced_.push_back(std::move(slot.mask));
            }
            slot.key = key;
            slot.mask = store_.Find(key);
            if (slot.mask == nullptr) {
                path_.Clear();
                outline(path_);
                GlyphMask made = MakeGlyphMask(path_, key, cancel_);
                const bool whole = cancel_ == nullptr || !cancel_->load(std::memory_order_relaxed);
                slot.mask = whole ? store_.Put(key, std::move(made)) : std::make_shared<const GlyphMask>();
            }
        }
        return *slot.mask;
    }
    // Lets go of the masks whose places others took since the last call, and what they take until then.
    void Release() {
        replaced_.clear();
        replacedBytes_ = 0;
    }
    size_t ReplacedBytes() const { return replacedBytes_; }

private:
    struct Slot {
        GlyphKey key;
        std::shared_ptr<const GlyphMask> mask;
    };

    GlyphStore& store_;
    const std::atomic<bool>* const cancel_;
    std::vector<Slot> slots_;
    std::vector<std::shared_ptr<const GlyphMask>> replaced_;
    size_t replacedBytes_ = 0;
    Path path_;
};

} // namespace RayoMd::Raster
