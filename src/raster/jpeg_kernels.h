// SPDX-License-Identifier: Apache-2.0
// The JPEG decoder's arithmetic (jpeg.h): the inverse DCT and the colour conversion, in SSE2 on x86-64
// and in C++ elsewhere. The C++ forms are the references: the tests hold the vector ones to their bytes.
// Built at -O2.
#pragma once

#include <cstddef>
#include <cstdint>

namespace RayoMd::Raster {

// The natural (row by row) place of the k-th coefficient in zigzag order (T.81 figure 5).
constexpr uint8_t kNaturalPlaces[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

constexpr int16_t Saturate16(int32_t v) {
    return static_cast<int16_t>(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
}

// The levels of a block times their divisors, row by row, saturated.
void Dequantize(int16_t* levels, const uint16_t* divisors);
void DequantizeReference(int16_t* levels, const uint16_t* divisors);

// libjpeg's islow integer IDCT of an 8 x 8 block of dequantized coefficients (row by row), each sample
// plus 128 and clamped, into eight rows of `stride` bytes at `out`.
void IdctBlock(const int16_t* coefficients, uint8_t* out, size_t stride);
void IdctBlockReference(const int16_t* coefficients, uint8_t* out, size_t stride);

// The columns of `height` rows of `width` bytes as the rows of `out`.
void TransposePlane(const uint8_t* in, size_t width, size_t height, uint8_t* out);
void TransposePlaneReference(const uint8_t* in, size_t width, size_t height, uint8_t* out);

// n pixels 0xFFRRGGBB of the samples Y, Cb and Cr at planes[0], [1] and [2], with cb and cr less 128:
// R = Y + (91881 cr + 32768 >> 16), G = Y + (-22554 cb - 46802 cr + 32768 >> 16), B = Y + (116130 cb +
// 32768 >> 16), clamped.
void YccRow(const uint8_t* const* planes, uint32_t* pixels, size_t n);
void YccRowReference(const uint8_t* const* planes, uint32_t* pixels, size_t n);

} // namespace RayoMd::Raster
