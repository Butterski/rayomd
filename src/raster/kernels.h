// SPDX-License-Identifier: Apache-2.0
// The pixel kernels of the rasterizer (from rayomd-gui's gfx/kernels.h): C++ references and, on
// x86-64, SSE2 and AVX2 forms (kernels.cpp) that give the references' bytes for every input.
// Every kernel's arithmetic is defined exactly.
// mul255(a, b) = (t + (t >> 8)) >> 8 with t = a * b + 128.
//
// accumulateRow: for i in [0, width): acc += cells[2i]; v = (acc << 9) - cells[2i+1] (int32,
//   wrapping); a = v >> 9 (arithmetic); m = |a| as (a ^ (a >> 31)) - (a >> 31). NonZero:
//   alpha[i] = min(m, 255). EvenOdd (evenOdd != 0): m &= 511; if (m > 256) m = 512 - m;
//   alpha[i] = min(m, 255). Sets cells[2i] = cells[2i+1] = 0. Returns the OR of all alpha bytes.
// blendSolid: per pixel and channel c (A, R, G, B): s = mul255(color_c, cov), sa =
//   mul255(color_a, cov); dst_c = s + mul255(dst_c, 255 - sa).
// blendSpan: the same with a premultiplied src pixel per destination pixel.
// bilinearRow: for i in [0, n): x = xs[i], w0 = ws[i] & 0xFFFF, w1 = ws[i] >> 16 (w0 + w1 =
//   256), y0 = 256 - wy1 (wy1 in 0..255); per channel c, with a = rowA[x], b = rowA[x + 1],
//   p = rowB[x], q = rowB[x + 1]: v = (a_c y0 + p_c y1) w0 + (b_c y0 + q_c y1) w1, dst[i]_c =
//   (v + 32768) >> 16. Reads rowA and rowB only at xs[i] and xs[i] + 1.
// blendMask: blendSolid of each of h rows, row r of dst at dst + r * dstStride (pixels) under
//   coverage at mask + r * maskStride (bytes), w pixels each.
#pragma once

#include <cstddef>
#include <cstdint>

namespace RayoMd::Raster {

struct Kernels {
    uint32_t (*accumulateRow)(int32_t* cells, uint8_t* alpha, size_t width, uint32_t evenOdd);
    void (*blendSolid)(uint32_t* dst, const uint8_t* coverage, size_t n, uint32_t color);
    void (*blendSpan)(uint32_t* dst, const uint32_t* src, const uint8_t* coverage, size_t n);
    void (*bilinearRow)(const uint32_t* rowA, const uint32_t* rowB, uint32_t wy1, const int32_t* xs, const uint32_t* ws,
                        size_t n, uint32_t* dst);
    void (*blendMask)(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h,
                      uint32_t color);
    const char* isa;  // "scalar", "sse2" or "avx2"
};

// The fastest kernels this CPU runs, chosen once: avx2 where the CPU and the system support AVX2,
// else sse2 on x86-64, else the references.
const Kernels& ActiveKernels();
// The C++ references, which the tests hold the vector kernels to.
const Kernels& ScalarKernels();

} // namespace RayoMd::Raster
