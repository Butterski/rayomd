// SPDX-License-Identifier: Apache-2.0
#pragma once

// PNG files of drawings in a palette's colours (raster/palette.h), a byte a pixel: most pages of PNG
// output (page_raster.cpp) and the pictures DOCX, PPTX and ODT keep beside their SVGs (form_raster.cpp). The rows a
// canvas drew are the DEFLATE window as they stand, so nothing is packed, filtered or copied: a row's runs
// and what it shares with the row above are read off as bits, 64 pixels a word, and what is left is
// searched for the letters drawn before. Built at -O2.

#include "../raster/palette.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace TinyPdf::Internal {

// Bytes before the first row and after the last that are the encoder's to read (and a canvas's to write
// back, raster/surface.h).
constexpr size_t kIndexedMargin = 64;

// The PNG of `height` rows at `rows`, each a zero (PNG's filter None) and `width` entries of `palette`; an RGB
// palette, with the alpha of its entries where one is not opaque. States `dpi` pixels an inch unless it is 0.
// The bytes of a row that repeats the one above are overwritten.
void EncodeIndexedPng(uint8_t* rows, size_t width, size_t height, const RayoMd::Raster::Palette& palette, int dpi, std::string& png);

} // namespace TinyPdf::Internal
