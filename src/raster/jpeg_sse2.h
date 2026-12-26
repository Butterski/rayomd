// SPDX-License-Identifier: Apache-2.0
// What the SSE2 forms of the decoder's and the encoder's transforms share (jpeg_kernels.cpp, jpeg_encode.cpp).
#pragma once

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#define RAYOMD_JPEG_SSE2 1

#include "../common/compiler.h"

#include <cstdint>
#include <emmintrin.h>

namespace RayoMd::Raster {

// Factors of two inputs in turn, for _mm_madd_epi16.
inline __m128i Factors(int first, int second) {
    return _mm_set1_epi32(static_cast<int>(static_cast<uint32_t>(second) << 16 | (static_cast<uint32_t>(first) & 0xFFFF)));
}

// The columns of eight rows of eight words as its rows: row i with row i + 4, three times over.
RAYOMD_HOT_INLINE void Transpose(__m128i (&rows)[8]) {
    __m128i a[8], b[8];
    const auto step = [](const __m128i* in, __m128i* out) RAYOMD_HOT_LAMBDA {
        for (int i = 0; i < 4; i++) {
            out[i * 2] = _mm_unpacklo_epi16(in[i], in[i + 4]);
            out[i * 2 + 1] = _mm_unpackhi_epi16(in[i], in[i + 4]);
        }
    };
    step(rows, a);
    step(a, b);
    step(b, rows);
}

} // namespace RayoMd::Raster
#endif
