// SPDX-License-Identifier: Apache-2.0
// Pixel buffers. A pixel is 32-bit premultiplied, bytes B, G, R, A in memory: 0xAARRGGBB as a
// little-endian word (rayomd-gui's layout, as Wayland's ARGB8888 and Windows' DIB sections).
#pragma once

#include "../common/large_room.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace RayoMd::Raster {

// A view of pixels someone else owns. `stride` counts pixels, not bytes.
struct Surface {
    uint32_t* pixels = nullptr;
    int width = 0;
    int height = 0;
    int stride = 0;

    uint32_t* Row(int y) const { return pixels + static_cast<std::ptrdiff_t>(y) * stride; }
};

// A view of a drawing in a palette's colours (palette.h), a byte a pixel: its entry. `stride` counts bytes.
// kIndexedSlack bytes after the last row's pixels are there too: drawing reads them and writes them back.
struct IndexedSurface {
    uint8_t* pixels = nullptr;
    int width = 0;
    int height = 0;
    int stride = 0;
};
constexpr int kIndexedSlack = 16;

// Owned pixels, every one written before it is read: they are not cleared first.
using PixelVector = std::vector<uint32_t, Memory::LargeRoomAllocator<uint32_t>>;

// An owned image, rows top to bottom, `width` pixels each (stride == width).
// `id` names the image for caches and display lists; `version` changes with its pixels.
struct Image {
    int width = 0;
    int height = 0;
    PixelVector pixels;
    bool opaque = true;
    bool grey = false;       // every pixel has equal red, green and blue, where someone looked
    uint64_t id = 0;
    uint32_t version = 0;

    Surface AsSurface() { return {pixels.data(), width, height, width}; }
};

inline constexpr uint32_t PackArgb(uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
    return (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(r) << 16) |
           (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

// mul255(a, b) = round(a * b / 255), exactly as the kernels compute it.
inline constexpr uint32_t Mul255(uint32_t a, uint32_t b) {
    const uint32_t t = a * b + 128;
    return (t + (t >> 8)) >> 8;
}

// A straight-alpha colour as a premultiplied pixel.
inline constexpr uint32_t Premultiply(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return PackArgb(a, static_cast<uint8_t>(Mul255(r, a)), static_cast<uint8_t>(Mul255(g, a)),
                    static_cast<uint8_t>(Mul255(b, a)));
}

} // namespace RayoMd::Raster
