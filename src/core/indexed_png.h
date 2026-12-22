// SPDX-License-Identifier: Apache-2.0
#pragma once

// PNG files of drawings in a palette's colours (raster/palette.h), a byte a pixel: most pages of PNG
// output (page_raster.cpp) and the pictures DOCX, PPTX and ODT keep beside their SVGs (form_raster.cpp). The rows a
// canvas drew are the DEFLATE window as they stand, so nothing is packed, filtered or copied: a row's runs
// and what it shares with the row above are read off as bits, 64 pixels a word, and what is left is
// searched for the letters drawn before. Built at -O2.

#include "../raster/display_list.h"
#include "../raster/palette.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace TinyPdf::Internal {

// Bytes before the first row and after the last that are the encoder's to read (and a canvas's to write
// back, raster/surface.h).
constexpr size_t kIndexedMargin = 64;

// The PNG of a drawing given a band of rows after the other, as they are drawn. Its bytes do not depend on
// where one band ends and the next begins.
class IndexedPngEncoder {
public:
    // Of `height` rows, each a zero (PNG's filter None) and `width` entries of a palette. The file comes to be in `png`.
    IndexedPngEncoder(size_t width, size_t height, std::string& png);
    ~IndexedPngEncoder();
    IndexedPngEncoder(const IndexedPngEncoder&) = delete;
    IndexedPngEncoder& operator=(const IndexedPngEncoder&) = delete;

    // The rows before a band that must still stand before it, as the encoder left them.
    size_t History() const;
    // Encodes the next `count` rows. The bytes of a row that repeats the one above are overwritten. `repeats`, which
    // has read those rows, tells where their letters were drawn before; without it that is searched for.
    void Encode(uint8_t* rows, size_t count, const RayoMd::Raster::LetterRepeats* repeats = nullptr);
    // Ends the file: with an RGB palette, the alpha of its entries where one is not opaque, and `dpi` pixels an inch
    // unless that is 0.
    void Finish(const RayoMd::Raster::Palette& palette, int dpi);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The same for all rows of a drawing at once.
void EncodeIndexedPng(uint8_t* rows, size_t width, size_t height, const RayoMd::Raster::Palette& palette, int dpi, std::string& png);

} // namespace TinyPdf::Internal
