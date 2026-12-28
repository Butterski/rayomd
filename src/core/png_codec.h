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
// of a fresh export, 6.6 ms with drawing it (common/large_room.h).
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

// A PNG file taken apart. It points into the file, but for rows in more than one chunk.
struct PngParts {
    uint32_t width = 0, height = 0;
    uint8_t depth = 0, color = 0;       // bits a sample, and the colour type
    bool interlaced = false;
    std::string_view palette;           // three bytes a colour
    std::string_view transparency;
    std::string_view rows;              // a zlib stream
    std::string joined;                 // that of several chunks

    // Whether the rows are indexes of the palette, a byte each.
    bool Indexed() const { return color == 3 && depth == 8; }

    PngParts() = default;
    PngParts(const PngParts&) = delete;
    PngParts& operator=(const PngParts&) = delete;
};
// False for what is no PNG, or is cut short; whether its pixels can be read is DecodePng's to say.
bool ReadPngParts(std::string_view png, PngParts& parts);

// A PNG's pixels: 8- and 16-bit channels, grey, grey and alpha, RGB, RGBA and palettes of 1 to 8
// bits, without interlacing; false for anything else, for a side over kMaxPictureSide and for more
// than `budget` pixels, which it takes from `budget`. With `shift` the picture is reduced as it is read,
// each pixel the mean of a square of 2^shift pixels a side, so only the reduced one takes memory. `page`:
// as viewers show it in a PDF, a side to kMaxPageImageSide and an index past the palette its last colour.
// `indexes` are those of the picture (ReadPngIndexes) where they have been read: its rows are not read again.
bool DecodePng(std::string_view bytes, RayoMd::Raster::Image& image, uint64_t& budget, int shift = 0, bool page = false,
    const std::string* indexes = nullptr);

// The rows of an Indexed() picture, a byte a pixel; false where DecodePng is, and `budget` as there.
bool ReadPngIndexes(const PngParts& png, std::string& indexes, uint64_t& budget);
// How opaque each of those pixels is.
void PngOpacity(const PngParts& png, std::string_view indexes, std::string& opacity);

} // namespace TinyPdf::Internal
