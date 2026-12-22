// SPDX-License-Identifier: Apache-2.0
#pragma once

// PNG files of the rasterizer's pixels (raster/surface.h) and back: DOCX's pictures of SVGs
// (form_raster.h) and the pages of PNG output (page_raster.cpp). Built at -O2: per-pixel code.

#include "../raster/surface.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// The longest side of an image DecodePng reads and of a picture that is drawn; of a page's image, the
// longest a PDF takes.
constexpr double kMaxPictureSide = 16384.0;
constexpr double kMaxPageImageSide = 20000.0;

// A buffer kept for the thread, its bytes left as they were. Memory a process maps afresh faults a
// page at a time as it is first written: README.md's diagram of 0.6 megapixels took 1,900 faults
// of a fresh export, 6.6 ms with drawing it. From 1 MiB on Linux a buffer lies on 2 MB pages
// (transparent huge pages in "madvise" mode, as the image encoder's), faulted in once each.
class Region {
public:
    Region() = default;
    Region(const Region&) = delete;
    Region& operator=(const Region&) = delete;
    ~Region();

    // At least `bytes` of room; null when they cannot be allocated.
    uint8_t* Take(size_t bytes);
    // Lets it go where it is larger than `limit`; whether it did.
    bool Trim(size_t limit) {
        const bool large = capacity_ > limit;
        if (large) Release();
        return large;
    }

private:
    void Release();

    uint8_t* data_ = nullptr;
    size_t capacity_ = 0;
};

// The CPUs the process may run on, asked once.
unsigned UsableCpus();

// EncodePng's rows, kept from picture to picture: the row being filtered, the one above it and a
// line that spans two segments of the encoder.
struct PngRows {
    std::vector<uint8_t> row, up, spill;
};

// The PNG of `width` x `height` premultiplied pixels, RGB when all are opaque, else RGBA; false for
// an empty picture or when memory for it could not be had.
bool EncodePng(const uint32_t* pixels, size_t width, size_t height, PngRows& rows, std::string& png);

// Appends a PNG file's signature, its header (`colorType`, 8 bits a channel) and, unless `dpi` is 0, its
// resolution.
void StartPng(std::string& png, size_t width, size_t height, char colorType, int dpi = 0);
// Appends a chunk of a PNG file: its length, `type` (four letters), `data` and their CRC.
void AppendPngChunk(std::string& png, const char* type, std::string_view data);
// Appends `value`, the highest byte first.
void AppendBe32(std::string& out, uint32_t value);

// A PNG's pixels: 8- and 16-bit channels, grey, grey and alpha, RGB, RGBA and palettes of 1 to 8
// bits, without interlacing; false for anything else, for a side over kMaxPictureSide and for more
// than `budget` pixels, which it takes from `budget`. With `shift` the picture is reduced as it is read,
// each pixel the mean of a square of 2^shift pixels a side, so only the reduced one takes memory. `page`:
// as viewers show it in a PDF, a side to kMaxPageImageSide and an index past the palette its last colour.
bool DecodePng(std::string_view bytes, RayoMd::Raster::Image& image, uint64_t& budget, int shift = 0, bool page = false);

} // namespace TinyPdf::Internal
