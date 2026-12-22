// SPDX-License-Identifier: Apache-2.0
#include "palette.h"

#include "surface.h"

#include <algorithm>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace RayoMd::Raster {
namespace {

inline uint32_t Hash(uint32_t color, uint32_t place) {
    const uint64_t h = (static_cast<uint64_t>(color) << 16 | place) * 0x9E3779B97F4A7C15ull;
    return static_cast<uint32_t>(h >> 40);
}

// The most a mixed colour may differ from the entry it takes, in a channel, with `size` entries made.
inline uint32_t Tolerance(size_t size) { return size < 96 ? 2 : size < 160 ? 4 : size < 208 ? 6 : 10; }

// Entries that mixed colours leave to exact ones.
constexpr size_t kKeptForExact = 16;

} // namespace

Palette::Palette() { Reset(0); }

void Palette::Reset(uint32_t background) {
    size_ = 0;
    last_ = 0;
    failed_ = false;
    ramps_.clear();
    std::fill(std::begin(slots_), std::end(slots_), uint16_t(0));
    std::fill(std::begin(known_), std::end(known_), Known());
    std::fill(std::begin(origins_), std::end(origins_), Origin());
    std::fill(std::begin(exact_), std::end(exact_), false);
    exact_[Add(background)] = true;
}

uint8_t Palette::Add(uint32_t color) {
    colors_[size_] = color;
    return static_cast<uint8_t>(size_++);
}

uint8_t Palette::Exact(uint32_t color) {
    if (colors_[last_] == color && exact_[last_]) return last_;
    for (size_t entry = 0; entry < size_; entry++) {
        if (colors_[entry] == color) {
            exact_[entry] = true;
            return last_ = static_cast<uint8_t>(entry);
        }
    }
    if (size_ == kMaxEntries) {
        failed_ = true;
        return 0;
    }
    last_ = Add(color);
    exact_[last_] = true;
    return last_;
}

// `color` at the coverage of `step` over `under`, as the kernels blend it (kernels.h).
uint32_t Palette::Over(uint32_t color, uint32_t under, uint32_t step) {
    const uint32_t coverage = (step * 255 + 15) / 31;
    const uint32_t keep = 255 - Mul255(color >> 24, coverage);
    uint32_t mixed = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        const uint32_t sum = Mul255(color >> shift & 0xFF, coverage) + Mul255(under >> shift & 0xFF, keep);
        mixed |= (sum & 0xFF) << shift;
    }
    return mixed;
}

// The entry nearest to a mixed colour, by the channel that differs most, the first of several; a new one
// where none is near enough.
uint8_t Palette::Nearest(uint32_t color) {
    uint32_t best = 0xFFFF;   // the distance << 8 | the entry
    size_t entry = 0;
#if defined(__SSE2__)
    const __m128i wanted = _mm_set1_epi32(static_cast<int>(color));
    const __m128i low = _mm_set1_epi32(0xFF);
    __m128i entries = _mm_setr_epi32(0, 1, 2, 3);
    __m128i least = _mm_set1_epi32(0xFFFF);
    for (; entry + 4 <= size_; entry += 4) {
        const __m128i have = _mm_load_si128(reinterpret_cast<const __m128i*>(colors_ + entry));
        __m128i differ = _mm_or_si128(_mm_subs_epu8(have, wanted), _mm_subs_epu8(wanted, have));
        differ = _mm_max_epu8(differ, _mm_srli_epi32(differ, 16));
        differ = _mm_max_epu8(differ, _mm_srli_epi32(differ, 8));
        const __m128i key = _mm_or_si128(_mm_slli_epi32(_mm_and_si128(differ, low), 8), entries);
        const __m128i less = _mm_cmplt_epi32(key, least);
        least = _mm_or_si128(_mm_and_si128(less, key), _mm_andnot_si128(less, least));
        entries = _mm_add_epi32(entries, _mm_set1_epi32(4));
    }
    alignas(16) uint32_t lanes[4];
    _mm_store_si128(reinterpret_cast<__m128i*>(lanes), least);
    for (const uint32_t lane : lanes) best = std::min(best, lane);
#endif
    for (; entry < size_; entry++) {
        uint32_t differ = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            const uint32_t a = colors_[entry] >> shift & 0xFF, b = color >> shift & 0xFF;
            differ = std::max(differ, a > b ? a - b : b - a);
        }
        best = std::min(best, differ << 8 | static_cast<uint32_t>(entry));
    }
    if (best >> 8 <= Tolerance(size_)) return static_cast<uint8_t>(best);
    if (size_ >= kMaxEntries - kKeptForExact) {
        failed_ = true;
        return 0;
    }
    return Add(color);
}

const uint8_t* Palette::Ramp(uint32_t color, uint8_t under) {
    size_t slot = Hash(color, under) % (2 * kMaxRamps);
    for (; slots_[slot] != 0; slot = (slot + 1) % (2 * kMaxRamps)) {
        const Mix& ramp = ramps_[slots_[slot] - 1u];
        if (ramp.color == color && ramp.under == under) return ramp.entries;
    }
    if (ramps_.empty()) ramps_.reserve(kMaxRamps);   // what Ramp returned stays where it is
    if (ramps_.size() == kMaxRamps) {
        failed_ = true;
        return ramps_.back().entries;
    }
    slots_[slot] = static_cast<uint16_t>(ramps_.size() + 1);
    ramps_.emplace_back();
    Mix& ramp = ramps_.back();
    ramp.color = color;
    ramp.under = under;
    ramp.entries[0] = under;
    // The colour itself first, so that no mix takes its entry's place.
    const bool opaque = color >> 24 == 255;
    if (opaque) ramp.entries[kFullStep] = Exact(color);
    for (uint32_t step = 1; step < kFullStep + !opaque; step++) {
        const uint8_t entry = ramp.entries[step] = Nearest(Over(color, colors_[under], step));
        if (!exact_[entry] && origins_[entry].step == 0) {
            origins_[entry] = { static_cast<uint16_t>(ramps_.size() - 1), static_cast<uint8_t>(step) };
        }
    }
    return ramp.entries;
}

uint8_t Palette::Mixed(uint32_t color, uint8_t under, uint32_t step) {
    if (step == 0) return under;
    if (exact_[under]) return Ramp(color, under)[step];
    const bool opaque = color >> 24 == 255;
    if (step == kFullStep && opaque) return Exact(color);
    // Two shapes of one colour that share a pixel, as letters set close do: more of the colour over the same.
    const Origin& origin = origins_[under];
    if (origin.step != 0 && opaque && ramps_[origin.ramp].color == color) {
        const uint32_t both = origin.step + step - (origin.step * step + 15) / 31;
        return ramps_[origin.ramp].entries[both];
    }
    const uint16_t place = static_cast<uint16_t>(static_cast<uint32_t>(under) << 5 | step);
    Known& known = known_[Hash(color, place) % 1024];
    if (known.place != place || known.color != color) {
        known.entry = Nearest(Over(color, colors_[under], step));
        known.color = color;
        known.place = place;
    }
    return known.entry;
}

} // namespace RayoMd::Raster
