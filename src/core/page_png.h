// SPDX-License-Identifier: Apache-2.0
#pragma once

// PNG files of drawn pages (page_raster.cpp). Most rows of a page repeat the row above or differ from it
// in a part: only those parts are filtered and searched for matches, the rest costs its tokens
// (Flate::SparseDeflater). Built at -O2.

#include "../raster/canvas.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace TinyPdf::Internal {

// The PNG of `width` x `height` opaque pixels: grey when none has a colour, else RGB, stating `dpi` pixels
// an inch. Outside `drawn`, a span a row (Canvas::TrackRows), every pixel is `background`.
void EncodePagePng(const uint32_t* pixels, size_t width, size_t height, const RayoMd::Raster::RowSpan* drawn, uint32_t background,
                   int dpi, std::string& png);

} // namespace TinyPdf::Internal
