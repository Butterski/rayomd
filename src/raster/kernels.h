// SPDX-License-Identifier: Apache-2.0
// The pixel kernels of the rasterizer (from rayomd-gui's gfx/kernels.h): C++ references and, on
// x86-64, SSE2 and AVX2 forms (kernels.cpp) that give the references' bytes for every input.
// Every kernel's arithmetic is defined exactly.
// mul255(a, b) = (t + (t >> 8)) >> 8 with t = a * b + 128.
//
// accumulateRow: for i in [0, width): acc += cells[2i]; v = (acc << 9) - cells[2i+1] (int32,
//   wrapping); a = v >> 9 (arithmetic); m = |a| as (a ^ (a >> 31)) - (a >> 31). NonZero:
//   alpha[i] = min(m, 255). EvenOdd (evenOdd != 0): m &= 511; if (m > 256) m = 512 - m;
//   alpha[i] = min(m, 255). Sets cells[2i] = cells[2i+1] = 0. Returns 0 when every alpha byte is 0.
// coverRow: for i in [0, width): sum += sums[i] (int32, wrapping); m = |sum|. NonZero: m = min(m, 65536). EvenOdd: m &=
//   131071; if (m > 65536) m = 131072 - m. alpha[i] = (m * 255 + 32768) >> 16. Sets sums[0..width + 2) = 0. Returns 0 when
//   every alpha byte is 0.
// blendSolid: per pixel and channel c (A, R, G, B): s = mul255(color_c, cov), sa =
//   mul255(color_a, cov); dst_c = s + mul255(dst_c, 255 - sa).
// blendSpan: the same with a premultiplied src pixel per destination pixel.
// bilinearRow: for i in [0, n): x = xs[i], w0 = ws[i] & 0xFFFF, w1 = ws[i] >> 16 (w0 + w1 =
//   256), y0 = 256 - wy1 (wy1 in 0..255); per channel c, with a = rowA[x], b = rowA[x + 1],
//   p = rowB[x], q = rowB[x + 1]: v = (a_c y0 + p_c y1) w0 + (b_c y0 + q_c y1) w1, dst[i]_c =
//   (v + 32768) >> 16. Reads rowA and rowB only at xs[i] and xs[i] + 1.
// blendMask: blendSolid of each of h rows, row r of dst at dst + r * dstStride (pixels) under
//   coverage at mask + r * maskStride (bytes), w pixels each.
// rampRow (palette.h): for each group of 16 pixels from the first, the last one of n % 16: with step[i] =
//   CoverageStep(coverage[i]), dst[i] = ramp[step[i]] for every i whose step is not 0, provided that all of
//   those dst[i] are `under`; ends before the first group where one is not. Returns the pixels done.
// rampMask: rampRow of each of h rows of w pixels, a multiple of 16, for as long as whole rows can be done;
//   returns how many were. Bytes of dst within the rows are read and written back where the step is 0.
// gradientRow: for i in [0, n): t = start + step * i in double precision, NaN and what is below 0 as 0, above 1 as 1;
//   out[i] = the whole part of t * last + 0.5. `last` is below 32768.
#pragma once

#include <cstddef>
#include <cstdint>

namespace RayoMd::Raster {

struct Kernels {
    uint32_t (*accumulateRow)(int32_t* cells, uint8_t* alpha, size_t width, uint32_t evenOdd);
    uint32_t (*coverRow)(int32_t* sums, uint8_t* alpha, size_t width, uint32_t evenOdd);
    void (*blendSolid)(uint32_t* dst, const uint8_t* coverage, size_t n, uint32_t color);
    void (*blendSpan)(uint32_t* dst, const uint32_t* src, const uint8_t* coverage, size_t n);
    void (*bilinearRow)(const uint32_t* rowA, const uint32_t* rowB, uint32_t wy1, const int32_t* xs, const uint32_t* ws,
                        size_t n, uint32_t* dst);
    void (*blendMask)(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h,
                      uint32_t color);
    size_t (*rampRow)(uint8_t* dst, const uint8_t* coverage, size_t n, uint8_t under, const uint8_t* ramp);
    size_t (*rampMask)(uint8_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h, uint8_t under,
                       const uint8_t* ramp);
    void (*gradientRow)(double start, double step, double last, size_t n, uint16_t* out);
    const char* isa;  // "scalar", "sse2" or "avx2"
};

// The fastest kernels this CPU runs, chosen once: avx2 where the CPU and the system support AVX2,
// else sse2 on x86-64, else the references.
const Kernels& ActiveKernels();
// The C++ references, which the tests hold the vector kernels to.
const Kernels& ScalarKernels();
// Those of a CPU without AVX2, which the tests hold to the references on any; the references where there is no SSE2.
const Kernels& Sse2Kernels();

} // namespace RayoMd::Raster
