// SPDX-License-Identifier: Apache-2.0
// The colours of a drawing that has at most 256: what a Canvas draws an IndexedSurface with. A page of
// text or a diagram has a few colours, and the edges of its shapes mix each with what lies below, in
// 32 steps here for the 256 of a pixel's coverage. Such a drawing is a byte a pixel instead of four, so
// it is painted, compared and compressed in a quarter of the memory.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace RayoMd::Raster {

// The step, 0 to 31, of a pixel's coverage of 0 to 255: the kernels' arithmetic (kernels.h).
inline constexpr uint32_t CoverageStep(uint32_t coverage) { return (coverage + 4 - (coverage >> 5)) >> 3; }
constexpr uint32_t kFullStep = 31;

// Entries are premultiplied colours (surface.h). Those asked for by name (Exact) are kept as they are; a
// mixed one is the nearest entry there is where that is near enough, which the more entries there are
// the more it may differ by: 2 of 255 in any channel of the first 96 colours, 10 of the last. Which entry
// a colour gets depends on what was asked before it alone.
class Palette {
public:
    static constexpr size_t kMaxEntries = 256;

    Palette();
    // Forgets every colour but `background`, entry 0.
    void Reset(uint32_t background);

    size_t Size() const { return size_; }
    uint32_t Color(size_t entry) const { return colors_[entry]; }
    // Whether the drawing had more colours than there is room for, or was given up (Fail): its entries then
    // mean nothing.
    bool Failed() const { return failed_; }
    void Fail() { failed_ = true; }

    // The entry of `color` itself.
    uint8_t Exact(uint32_t color);
    // Whether `entry` is such a colour, not the mix of an edge.
    bool IsExact(uint8_t entry) const { return exact_[entry]; }
    // The entries of `color` drawn over `under` at each step of coverage, [0] being `under` itself. Valid
    // until the next Reset. `under` should be exact: every one takes a table.
    const uint8_t* Ramp(uint32_t color, uint8_t under);
    // The entry of `color` drawn over `under` at `step`: a ramp's where `under` is exact, and what does not
    // depend on which of the two was asked.
    uint8_t Mixed(uint32_t color, uint8_t under, uint32_t step);

private:
    struct Mix {
        uint32_t color = 0;
        uint8_t under = 0;
        uint8_t entries[32] = {};
    };
    // Where an entry stands on a ramp, so that a second shape of the ramp's colour over it stays on it.
    struct Origin {
        uint16_t ramp = 0;
        uint8_t step = 0;   // 0: on none
    };
    struct Known {
        uint32_t color = 0;
        uint16_t place = 0;   // under << 5 | step; 0 for none, as step 0 changes nothing
        uint8_t entry = 0;
    };

    static uint32_t Over(uint32_t color, uint32_t under, uint32_t step);
    uint8_t Nearest(uint32_t color);
    uint8_t Add(uint32_t color);

    alignas(16) uint32_t colors_[kMaxEntries];
    bool exact_[kMaxEntries];
    Origin origins_[kMaxEntries];
    size_t size_ = 0;
    uint8_t last_ = 0;   // the last Exact's answer
    bool failed_ = false;
    std::vector<Mix> ramps_;
    static constexpr size_t kMaxRamps = 512;
    uint16_t slots_[2 * kMaxRamps];   // the ramps by (colour, under): 1 + the index in ramps_
    Known known_[1024];               // Mixed's answers, by the low bits of their key's hash
};

} // namespace RayoMd::Raster
