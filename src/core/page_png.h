// SPDX-License-Identifier: Apache-2.0
#pragma once

// PNG files of drawn pages (page_raster.cpp). Most rows of a page repeat the row above or differ from it
// in a part: only those parts are filtered and searched for matches, the rest costs its tokens
// (Flate::SparseDeflater). Built at -O2.

#include "../raster/canvas.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace TinyPdf::Internal {

// The PNG of opaque pixels given a band of rows after the other, as they are drawn. Its bytes do not depend on where one
// band ends and the next begins. All calls on one thread.
class PagePngEncoder {
public:
    // Begins the file, of `width` x `height` pixels, in `png`: `grey` ones when none has a colour, else RGB, stating
    // `dpi` pixels an inch.
    PagePngEncoder(size_t width, size_t height, bool grey, int dpi, std::string& png);
    ~PagePngEncoder();
    PagePngEncoder(const PagePngEncoder&) = delete;
    PagePngEncoder& operator=(const PagePngEncoder&) = delete;

    // The next `count` rows, the one before them still in front of them. Outside `drawn`, a span a row
    // (Canvas::TrackRows), every pixel is the page's background.
    void Encode(const uint32_t* rows, size_t count, const RayoMd::Raster::RowSpan* drawn);
    // The end of the file, once every row is in.
    void Finish();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Whether every pixel has equal red, green and blue.
bool AllGrey(const uint32_t* pixels, size_t count);

// The same for all rows of a page at once, grey when no pixel, nor `background`, has a colour.
void EncodePagePng(const uint32_t* pixels, size_t width, size_t height, const RayoMd::Raster::RowSpan* drawn, uint32_t background,
                   int dpi, std::string& png);

} // namespace TinyPdf::Internal
