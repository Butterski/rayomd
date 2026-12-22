// SPDX-License-Identifier: Apache-2.0
// The JPEG decoder's arithmetic (jpeg.h): the inverse DCT and the colour conversion, in SSE2 on x86-64
// and in C++ elsewhere. The C++ forms are the references: the tests hold the vector ones to their bytes.
// Built at -O2.
#pragma once

#include <cstddef>
#include <cstdint>

namespace RayoMd::Raster {

// libjpeg's islow integer IDCT of an 8 x 8 block of dequantized coefficients (row by row), each sample
// plus 128 and clamped, into eight rows of `stride` bytes at `out`.
void IdctBlock(const int16_t* coefficients, uint8_t* out, size_t stride);
void IdctBlockReference(const int16_t* coefficients, uint8_t* out, size_t stride);

// n pixels 0xFFRRGGBB of the samples Y, Cb and Cr at planes[0], [1] and [2], with cb and cr less 128:
// R = Y + (91881 cr + 32768 >> 16), G = Y + (-22554 cb - 46802 cr + 32768 >> 16), B = Y + (116130 cb +
// 32768 >> 16), clamped.
void YccRow(const uint8_t* const* planes, uint32_t* pixels, size_t n);
void YccRowReference(const uint8_t* const* planes, uint32_t* pixels, size_t n);

} // namespace RayoMd::Raster
