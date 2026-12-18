// SPDX-License-Identifier: Apache-2.0
// The C++ kernels (definitions in kernels.h), rayomd-gui's references.
#include "kernels.h"

namespace RayoMd::Raster {
namespace {

inline uint32_t Mul255(uint32_t a, uint32_t b) {
    const uint32_t t = a * b + 128;
    return (t + (t >> 8)) >> 8;
}

inline uint32_t BlendPixel(uint32_t dst, uint32_t src, uint32_t cov) {
    const uint32_t sa = Mul255(src >> 24, cov);
    const uint32_t keep = 255 - sa;
    uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        const uint32_t s = Mul255((src >> shift) & 0xFF, cov);
        const uint32_t d = Mul255((dst >> shift) & 0xFF, keep);
        out |= ((s + d) & 0xFF) << shift;
    }
    return out;
}

// int32 arithmetic that wraps, as the vector code's does.
inline int32_t Add(int32_t a, int32_t b) {
    return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b));
}
inline int32_t Sub(int32_t a, int32_t b) {
    return static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b));
}
inline int32_t Shl(int32_t a, int n) {
    return static_cast<int32_t>(static_cast<uint32_t>(a) << n);
}

uint32_t AccumulateRow(int32_t* cells, uint8_t* alpha, size_t width, uint32_t evenOdd) {
    int32_t acc = 0;
    uint32_t any = 0;
    for (size_t i = 0; i < width; i++) {
        acc = Add(acc, cells[2 * i]);
        const int32_t v = Sub(Shl(acc, 9), cells[2 * i + 1]);
        const int32_t a = v >> 9;
        int32_t m = Sub(a ^ (a >> 31), a >> 31);  // |a|; a lies in [-2^22, 2^22)
        if (evenOdd) {
            m &= 511;
            if (m > 256) m = 512 - m;
        }
        const uint8_t out = static_cast<uint8_t>(m > 255 ? 255 : m);
        alpha[i] = out;
        any |= out;
        cells[2 * i] = 0;
        cells[2 * i + 1] = 0;
    }
    return any;
}

void BlendSolid(uint32_t* dst, const uint8_t* coverage, size_t n, uint32_t color) {
    for (size_t i = 0; i < n; i++) dst[i] = BlendPixel(dst[i], color, coverage[i]);
}

void BlendSpan(uint32_t* dst, const uint32_t* src, const uint8_t* coverage, size_t n) {
    for (size_t i = 0; i < n; i++) dst[i] = BlendPixel(dst[i], src[i], coverage[i]);
}

void BilinearRow(const uint32_t* rowA, const uint32_t* rowB, uint32_t wy1, const int32_t* xs, const uint32_t* ws, size_t n,
                 uint32_t* dst) {
    const uint32_t wy0 = 256 - wy1;
    for (size_t i = 0; i < n; i++) {
        const uint32_t* a = rowA + xs[i];
        const uint32_t* p = rowB + xs[i];
        const uint32_t w0 = ws[i] & 0xFFFF, w1 = ws[i] >> 16;
        uint32_t out = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            const uint32_t left = ((a[0] >> shift) & 0xFF) * wy0 + ((p[0] >> shift) & 0xFF) * wy1;
            const uint32_t right = ((a[1] >> shift) & 0xFF) * wy0 + ((p[1] >> shift) & 0xFF) * wy1;
            out |= ((left * w0 + right * w1 + 32768) >> 16) << shift;
        }
        dst[i] = out;
    }
}

void BlendMask(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h, uint32_t color) {
    for (size_t r = 0; r < h; r++) BlendSolid(dst + r * dstStride, mask + r * maskStride, w, color);
}

} // namespace

const Kernels& ActiveKernels() {
    static const Kernels kernels{ AccumulateRow, BlendSolid, BlendSpan, BilinearRow, BlendMask, "scalar" };
    return kernels;
}

} // namespace RayoMd::Raster
