// SPDX-License-Identifier: Apache-2.0
// The kernels (definitions in kernels.h): the C++ references, rayomd-gui's, and their SSE2 (the
// x86-64 baseline) and AVX2 forms, which ActiveKernels picks once. The vector forms give the
// references' bytes for every input: their 16-bit lanes hold mul255's t = a * b + 128 (at most
// 65,153) and t + (t >> 8) without overflow, and they wrap where the references wrap.
#include "kernels.h"

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define RAYOMD_RASTER_SSE2 1
#endif
// AVX2 where GCC or Clang can compile it for one function: the build stays baseline x86-64 and
// the CPU is asked once.
#if RAYOMD_RASTER_SSE2 && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
#include "../common/cpu_features.h"

#include <immintrin.h>
#define RAYOMD_RASTER_AVX2 1
#define RAYOMD_AVX2 __attribute__((target("avx2")))
#endif

#include <cstring>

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

// One cell of accumulateRow: the alpha of the running cover `acc` less the cell's area.
inline uint8_t CellAlpha(int32_t acc, int32_t area, uint32_t evenOdd) {
    const int32_t v = Sub(Shl(acc, 9), area);
    const int32_t a = v >> 9;
    int32_t m = Sub(a ^ (a >> 31), a >> 31);  // |a|; a lies in [-2^22, 2^22)
    if (evenOdd) {
        m &= 511;
        if (m > 256) m = 512 - m;
    }
    return static_cast<uint8_t>(m > 255 ? 255 : m);
}

uint32_t AccumulateRow(int32_t* cells, uint8_t* alpha, size_t width, uint32_t evenOdd) {
    int32_t acc = 0;
    uint32_t any = 0;
    for (size_t i = 0; i < width; i++) {
        acc = Add(acc, cells[2 * i]);
        const uint8_t out = CellAlpha(acc, cells[2 * i + 1], evenOdd);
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

#if RAYOMD_RASTER_SSE2
// ---- SSE2 -------------------------------------------------------------------------------------
// mul255 of eight 16-bit lanes.
inline __m128i Mul255x8(__m128i a, __m128i b) {
    const __m128i t = _mm_add_epi16(_mm_mullo_epi16(a, b), _mm_set1_epi16(128));
    return _mm_srli_epi16(_mm_add_epi16(t, _mm_srli_epi16(t, 8)), 8);
}

// Two pixels as 16-bit lanes (B, G, R, A each) of dst under src at coverage `cov` (a pixel's
// coverage in its four lanes): s = mul255(src, cov), then s + mul255(dst, 255 - s's alpha), wrapped
// to a byte as BlendPixel wraps.
inline __m128i BlendTwo(__m128i dst, __m128i src, __m128i cov) {
    const __m128i s = Mul255x8(src, cov);
    const __m128i alpha = _mm_shufflehi_epi16(_mm_shufflelo_epi16(s, 0xFF), 0xFF);
    const __m128i keep = _mm_sub_epi16(_mm_set1_epi16(255), alpha);
    return _mm_and_si128(_mm_add_epi16(s, Mul255x8(dst, keep)), _mm_set1_epi16(0xFF));
}

// Four coverage bytes as two vectors of 16-bit lanes, each pixel's in its four lanes.
inline void SpreadCoverage(const uint8_t* coverage, __m128i& low, __m128i& high) {
    uint32_t four;
    std::memcpy(&four, coverage, 4);
    const __m128i words = _mm_unpacklo_epi8(_mm_cvtsi32_si128(static_cast<int>(four)), _mm_setzero_si128());
    const __m128i pairs = _mm_unpacklo_epi16(words, words);
    low = _mm_unpacklo_epi32(pairs, pairs);
    high = _mm_unpackhi_epi32(pairs, pairs);
}

inline bool NoCoverage(const uint8_t* coverage) {
    uint32_t four;
    std::memcpy(&four, coverage, 4);
    return four == 0;
}

// The last one to three pixels of a blend, two then one at a time in the low lanes: most runs of
// partial coverage, a shape's edge, are that short. `source` gives the pixels' source as 16-bit
// lanes from their index (solid: the colour twice).
template <typename Source>
inline void BlendTail(uint32_t* dst, const uint8_t* coverage, size_t i, size_t n, Source source) {
    const __m128i zero = _mm_setzero_si128();
    if (i + 2 <= n) {
        if ((coverage[i] | coverage[i + 1]) != 0) {
            const __m128i words = _mm_cvtsi32_si128(coverage[i] | coverage[i + 1] << 16);
            const __m128i pairs = _mm_unpacklo_epi16(words, words);
            const __m128i d = _mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(dst + i)), zero);
            const __m128i out = BlendTwo(d, source(i, 2), _mm_unpacklo_epi32(pairs, pairs));
            _mm_storel_epi64(reinterpret_cast<__m128i*>(dst + i), _mm_packus_epi16(out, zero));
        }
        i += 2;
    }
    if (i < n && coverage[i] != 0) {
        const __m128i d = _mm_unpacklo_epi8(_mm_cvtsi32_si128(static_cast<int>(dst[i])), zero);
        const __m128i out = BlendTwo(d, source(i, 1), _mm_set1_epi16(coverage[i]));
        dst[i] = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(out, zero)));
    }
}

void BlendSolidSse2(uint32_t* dst, const uint8_t* coverage, size_t n, uint32_t color) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i colorBytes = _mm_set1_epi32(static_cast<int>(color));
    const __m128i src = _mm_unpacklo_epi8(colorBytes, zero);
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        if (NoCoverage(coverage + i)) continue;   // BlendPixel at coverage 0 keeps dst
        __m128i covLow, covHigh;
        SpreadCoverage(coverage + i, covLow, covHigh);
        const __m128i d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i));
        const __m128i low = BlendTwo(_mm_unpacklo_epi8(d, zero), src, covLow);
        const __m128i high = BlendTwo(_mm_unpackhi_epi8(d, zero), src, covHigh);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), _mm_packus_epi16(low, high));
    }
    BlendTail(dst, coverage, i, n, [&](size_t, size_t) { return src; });
}

void BlendSpanSse2(uint32_t* dst, const uint32_t* src, const uint8_t* coverage, size_t n) {
    const __m128i zero = _mm_setzero_si128();
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        if (NoCoverage(coverage + i)) continue;
        __m128i covLow, covHigh;
        SpreadCoverage(coverage + i, covLow, covHigh);
        const __m128i d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i));
        const __m128i s = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        const __m128i low = BlendTwo(_mm_unpacklo_epi8(d, zero), _mm_unpacklo_epi8(s, zero), covLow);
        const __m128i high = BlendTwo(_mm_unpackhi_epi8(d, zero), _mm_unpackhi_epi8(s, zero), covHigh);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), _mm_packus_epi16(low, high));
    }
    BlendTail(dst, coverage, i, n, [&](size_t at, size_t count) {
        const __m128i pixels = count == 2 ? _mm_loadl_epi64(reinterpret_cast<const __m128i*>(src + at))
                                          : _mm_cvtsi32_si128(static_cast<int>(src[at]));
        return _mm_unpacklo_epi8(pixels, zero);
    });
}

void BlendMaskSse2(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h,
                   uint32_t color) {
    for (size_t r = 0; r < h; r++) BlendSolidSse2(dst + r * dstStride, mask + r * maskStride, w, color);
}

// Four cells a step: the covers' running sum in the lanes (shifted adds), carried from the last
// lane; then each lane's CellAlpha, the clamp to 255 by saturating packs of the non-negative m.
uint32_t AccumulateRowSse2(int32_t* cells, uint8_t* alpha, size_t width, uint32_t evenOdd) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i fold = evenOdd ? _mm_set1_epi32(511) : _mm_set1_epi32(-1);
    const __m128i half = _mm_set1_epi32(256);
    const __m128i full = _mm_set1_epi32(512);
    __m128i carry = zero;
    __m128i seen = zero;
    size_t i = 0;
    for (; i + 4 <= width; i += 4) {
        __m128i* const at = reinterpret_cast<__m128i*>(cells + 2 * i);
        const __m128i first = _mm_loadu_si128(at);       // c0 a0 c1 a1
        const __m128i second = _mm_loadu_si128(at + 1);  // c2 a2 c3 a3
        _mm_storeu_si128(at, zero);
        _mm_storeu_si128(at + 1, zero);
        const __m128i left = _mm_shuffle_epi32(first, _MM_SHUFFLE(3, 1, 2, 0));    // c0 c1 a0 a1
        const __m128i right = _mm_shuffle_epi32(second, _MM_SHUFFLE(3, 1, 2, 0));  // c2 c3 a2 a3
        __m128i covers = _mm_unpacklo_epi64(left, right);
        const __m128i areas = _mm_unpackhi_epi64(left, right);
        covers = _mm_add_epi32(covers, _mm_slli_si128(covers, 4));
        covers = _mm_add_epi32(covers, _mm_slli_si128(covers, 8));
        covers = _mm_add_epi32(covers, carry);
        carry = _mm_shuffle_epi32(covers, _MM_SHUFFLE(3, 3, 3, 3));
        const __m128i a = _mm_srai_epi32(_mm_sub_epi32(_mm_slli_epi32(covers, 9), areas), 9);
        const __m128i sign = _mm_srai_epi32(a, 31);
        __m128i m = _mm_sub_epi32(_mm_xor_si128(a, sign), sign);
        if (evenOdd) {
            m = _mm_and_si128(m, fold);
            const __m128i over = _mm_cmpgt_epi32(m, half);
            m = _mm_or_si128(_mm_andnot_si128(over, m), _mm_and_si128(over, _mm_sub_epi32(full, m)));
        }
        const __m128i bytes = _mm_packus_epi16(_mm_packs_epi32(m, zero), zero);
        seen = _mm_or_si128(seen, bytes);
        const uint32_t four = static_cast<uint32_t>(_mm_cvtsi128_si32(bytes));
        std::memcpy(alpha + i, &four, 4);
    }
    int32_t acc = _mm_cvtsi128_si32(carry);
    uint32_t any = static_cast<uint32_t>(_mm_cvtsi128_si32(seen));
    any = (any | any >> 8 | any >> 16 | any >> 24) & 0xFF;
    for (; i < width; i++) {
        acc = Add(acc, cells[2 * i]);
        const uint8_t out = CellAlpha(acc, cells[2 * i + 1], evenOdd);
        alpha[i] = out;
        any |= out;
        cells[2 * i] = 0;
        cells[2 * i + 1] = 0;
    }
    return any;
}
#endif

#if RAYOMD_RASTER_AVX2
// ---- AVX2: eight pixels a step, lanes laid out as unpack and pack lay them out (pixels 0, 1 and
// 4, 5 in the low halves, 2, 3 and 6, 7 in the high) -----------------------------------------------
RAYOMD_AVX2 inline __m256i Mul255x16(__m256i a, __m256i b) {
    const __m256i t = _mm256_add_epi16(_mm256_mullo_epi16(a, b), _mm256_set1_epi16(128));
    return _mm256_srli_epi16(_mm256_add_epi16(t, _mm256_srli_epi16(t, 8)), 8);
}

RAYOMD_AVX2 inline __m256i BlendFour(__m256i dst, __m256i src, __m256i cov) {
    const __m256i s = Mul255x16(src, cov);
    const __m256i alpha = _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(s, 0xFF), 0xFF);
    const __m256i keep = _mm256_sub_epi16(_mm256_set1_epi16(255), alpha);
    return _mm256_and_si256(_mm256_add_epi16(s, Mul255x16(dst, keep)), _mm256_set1_epi16(0xFF));
}

// Eight coverage bytes as the 16-bit lanes of the low and the high unpacked halves.
RAYOMD_AVX2 inline void SpreadCoverage8(const uint8_t* coverage, __m256i& low, __m256i& high) {
    uint64_t eight;
    std::memcpy(&eight, coverage, 8);
    const __m256i both = _mm256_set1_epi64x(static_cast<long long>(eight));
    const char z = static_cast<char>(0x80);
    low = _mm256_shuffle_epi8(both, _mm256_setr_epi8(0, z, 0, z, 0, z, 0, z, 1, z, 1, z, 1, z, 1, z,
                                                     4, z, 4, z, 4, z, 4, z, 5, z, 5, z, 5, z, 5, z));
    high = _mm256_shuffle_epi8(both, _mm256_setr_epi8(2, z, 2, z, 2, z, 2, z, 3, z, 3, z, 3, z, 3, z,
                                                      6, z, 6, z, 6, z, 6, z, 7, z, 7, z, 7, z, 7, z));
}

RAYOMD_AVX2 inline bool NoCoverage8(const uint8_t* coverage) {
    uint64_t eight;
    std::memcpy(&eight, coverage, 8);
    return eight == 0;
}

RAYOMD_AVX2 void BlendSolidAvx2(uint32_t* dst, const uint8_t* coverage, size_t n, uint32_t color) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i src = _mm256_unpacklo_epi8(_mm256_set1_epi32(static_cast<int>(color)), zero);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        if (NoCoverage8(coverage + i)) continue;
        __m256i covLow, covHigh;
        SpreadCoverage8(coverage + i, covLow, covHigh);
        const __m256i d = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(dst + i));
        const __m256i low = BlendFour(_mm256_unpacklo_epi8(d, zero), src, covLow);
        const __m256i high = BlendFour(_mm256_unpackhi_epi8(d, zero), src, covHigh);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_packus_epi16(low, high));
    }
    BlendSolidSse2(dst + i, coverage + i, n - i, color);
}

RAYOMD_AVX2 void BlendSpanAvx2(uint32_t* dst, const uint32_t* src, const uint8_t* coverage, size_t n) {
    const __m256i zero = _mm256_setzero_si256();
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        if (NoCoverage8(coverage + i)) continue;
        __m256i covLow, covHigh;
        SpreadCoverage8(coverage + i, covLow, covHigh);
        const __m256i d = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(dst + i));
        const __m256i s = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i));
        const __m256i low = BlendFour(_mm256_unpacklo_epi8(d, zero), _mm256_unpacklo_epi8(s, zero), covLow);
        const __m256i high = BlendFour(_mm256_unpackhi_epi8(d, zero), _mm256_unpackhi_epi8(s, zero), covHigh);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_packus_epi16(low, high));
    }
    BlendSpanSse2(dst + i, src + i, coverage + i, n - i);
}

RAYOMD_AVX2 void BlendMaskAvx2(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w,
                               size_t h, uint32_t color) {
    for (size_t r = 0; r < h; r++) BlendSolidAvx2(dst + r * dstStride, mask + r * maskStride, w, color);
}
#endif

} // namespace

const Kernels& ScalarKernels() {
    static const Kernels kernels{ AccumulateRow, BlendSolid, BlendSpan, BilinearRow, BlendMask, "scalar" };
    return kernels;
}

const Kernels& ActiveKernels() {
#if RAYOMD_RASTER_AVX2
    static const Kernels kernels =
        RayoMd::Cpu::HasAvx2()
            ? Kernels{ AccumulateRowSse2, BlendSolidAvx2, BlendSpanAvx2, BilinearRow, BlendMaskAvx2, "avx2" }
            : Kernels{ AccumulateRowSse2, BlendSolidSse2, BlendSpanSse2, BilinearRow, BlendMaskSse2, "sse2" };
    return kernels;
#elif RAYOMD_RASTER_SSE2
    static const Kernels kernels{ AccumulateRowSse2, BlendSolidSse2, BlendSpanSse2, BilinearRow, BlendMaskSse2, "sse2" };
    return kernels;
#else
    return ScalarKernels();
#endif
}

} // namespace RayoMd::Raster
