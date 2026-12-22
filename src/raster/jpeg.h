// SPDX-License-Identifier: Apache-2.0
// JPEG images (from rayomd-gui's pdf/jpeg.h) for PNG pages: baseline and extended sequential (SOF0,
// SOF1) and progressive (SOF2) Huffman-coded files with 8-bit samples and 1, 3 or 4 components, sampling
// factors 1 to 4 per axis that divide the largest, restart intervals. A file that ends early shows what
// it has, as viewers do. Arithmetic coding, 12-bit samples, lossless and hierarchical frames and DNL are
// refused.
//
// The output matches libjpeg's `djpeg -dct int -nosmooth`: the islow integer IDCT (IdctBlock), chroma
// upsampled by replication, the libjpeg YCbCr constants (YccRow). Dequantized coefficients are saturated
// to int16 before the IDCT.
//
// Colour models, chosen as libjpeg does from the Adobe APP14 marker's transform byte:
// - 1 component: grey.
// - 3 components: YCbCr, unless APP14 says transform 0, then RGB.
// - 4 components: YCCK when APP14 says transform 2, otherwise CMYK. With an APP14 marker the
//   samples are Adobe-inverted (Adobe stores 255 - ink), so R = c * k / 255; without one they are
//   plain ink amounts, so R = (255 - c) * (255 - k) / 255 (G from m, B from y the same way), each
//   product rounded (Mul255). YCCK is first turned into Adobe CMYK as libjpeg does.
//
// Every read is bounds-checked; buffers are sized from checked headers (no dimension 0, at most 2^28
// pixels and 512 MiB of planes, no more blocks than the data could code). Work is bounded apart from
// the data's size, which progressive scans do not bound (an end-of-band run codes 32,767 blocks in a
// few bits): at most 1,000 scans, which together visit each coefficient of the frame at most 32 times.
// Built at -O2.
#pragma once

#include "surface.h"

#include <cstddef>
#include <cstdint>

namespace RayoMd::Raster {

// Decodes to opaque pixels; false, with `out` as it was, for a file it cannot. With `shift` 1 to 3 the
// image is decoded at 1/2^shift of its size, rounded up: each sample is the rounded mean of a square of
// the full-size block, the colour model applied after, so the planes take 4^shift times less memory.
bool DecodeJpeg(const uint8_t* data, size_t size, Image& out, int shift = 0);

} // namespace RayoMd::Raster
