// SPDX-License-Identifier: Apache-2.0
// The kernels (definitions in kernels.h): the C++ references, rayomd-gui's, and their SSE2 (the
// x86-64 baseline) and AVX2 forms, which ActiveKernels picks once. The vector forms give the
// references' bytes for every input: their 16-bit lanes hold mul255's t = a * b + 128 (at most
// 65,153) and t + (t >> 8) without overflow, and they wrap where the references wrap.
#include "kernels.h"

#include "palette.h"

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
#define RAYOMD_SSSE3 __attribute__((target("ssse3")))
#endif

#include <algorithm>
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

inline uint32_t SummedAlpha(int32_t sum, uint32_t evenOdd) {
    uint32_t m = sum < 0 ? 0u - static_cast<uint32_t>(sum) : static_cast<uint32_t>(sum);
    if (evenOdd) {
        m &= 131071;
        if (m > 65536) m = 131072 - m;
    }
    return (std::min<uint32_t>(m, 65536) * 255 + 32768) >> 16;
}

// From pixel `i` on, after the sum of those before it.
uint32_t CoverRowFrom(int32_t* sums, uint8_t* alpha, size_t i, size_t width, uint32_t evenOdd, int32_t sum) {
    uint32_t any = 0;
    for (; i < width; i++) {
        sum = Add(sum, sums[i]);
        alpha[i] = static_cast<uint8_t>(SummedAlpha(sum, evenOdd));
        any |= alpha[i];
        sums[i] = 0;
    }
    sums[width] = sums[width + 1] = 0;
    return any;
}

uint32_t CoverRow(int32_t* sums, uint8_t* alpha, size_t width, uint32_t evenOdd) {
    return CoverRowFrom(sums, alpha, 0, width, evenOdd, 0);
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

inline uint16_t GradientStep(double t, double last) {
    return static_cast<uint16_t>((t > 0 ? std::min(t, 1.0) : 0.0) * last + 0.5);
}

void GradientRow(double start, double step, double last, size_t n, uint16_t* out) {
    for (size_t i = 0; i < n; i++) out[i] = GradientStep(start + step * static_cast<double>(i), last);
}

// Whether every pixel of a group that `coverage` covers is `under`.
inline bool OverOne(const uint8_t* dst, const uint8_t* coverage, size_t n, uint8_t under) {
    for (size_t i = 0; i < n; i++) {
        if (dst[i] != under && CoverageStep(coverage[i]) != 0) return false;
    }
    return true;
}

inline void RampGroup(uint8_t* dst, const uint8_t* coverage, size_t n, const uint8_t* ramp) {
    for (size_t i = 0; i < n; i++) {
        if (const uint32_t step = CoverageStep(coverage[i])) dst[i] = ramp[step];
    }
}

size_t RampRow(uint8_t* dst, const uint8_t* coverage, size_t n, uint8_t under, const uint8_t* ramp) {
    for (size_t i = 0; i < n; i += 16) {
        const size_t count = std::min<size_t>(16, n - i);
        if (!OverOne(dst + i, coverage + i, count, under)) return i;
        RampGroup(dst + i, coverage + i, count, ramp);
    }
    return n;
}

size_t RampMask(uint8_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h, uint8_t under,
                const uint8_t* ramp) {
    for (size_t r = 0; r < h; r++, dst += dstStride, mask += maskStride) {
        if (!OverOne(dst, mask, w, under)) return r;
        RampGroup(dst, mask, w, ramp);
    }
    return h;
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

// BilinearRow's channels are 16-bit: a column's vertical blend a y0 + p y1 is at most 255 * 256 = 65,280,
// exact in a 16-bit lane. Biased by -32,768 it is a signed word, so pmaddwd with the pair (w0, w1) gives
// v - 32,768 * 256 exactly; kBilinearBias adds that back with the rounding 32,768, and the sum stays
// within [32,768, 16,744,448] before the shift.
constexpr int kBilinearBias = 32768 * 256 + 32768;

inline __m128i LoadPair(const uint32_t* p) {
    return _mm_loadl_epi64(reinterpret_cast<const __m128i*>(p));
}

// Two pixels' interleaved columns, (a, b) of rowA and (p, q) of rowB at x0 in the low half and at x1 in
// the high half: the four channels of each, rounded, as 32-bit lanes.
inline void BilinearTwo(__m128i top, __m128i bottom, __m128i y0, __m128i y1, __m128i w0, __m128i w1, __m128i& r0, __m128i& r1) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i sign = _mm_set1_epi16(-32768);
    const __m128i bias = _mm_set1_epi32(kBilinearBias);
    __m128i v0 = _mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(top, zero), y0), _mm_mullo_epi16(_mm_unpacklo_epi8(bottom, zero), y1));
    __m128i v1 = _mm_add_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(top, zero), y0), _mm_mullo_epi16(_mm_unpackhi_epi8(bottom, zero), y1));
    v0 = _mm_xor_si128(v0, sign);
    v1 = _mm_xor_si128(v1, sign);
    v0 = _mm_unpacklo_epi16(v0, _mm_srli_si128(v0, 8));
    v1 = _mm_unpacklo_epi16(v1, _mm_srli_si128(v1, 8));
    r0 = _mm_srli_epi32(_mm_add_epi32(_mm_madd_epi16(v0, w0), bias), 16);
    r1 = _mm_srli_epi32(_mm_add_epi32(_mm_madd_epi16(v1, w1), bias), 16);
}

void BilinearRowSse2(const uint32_t* rowA, const uint32_t* rowB, uint32_t wy1, const int32_t* xs, const uint32_t* ws, size_t n,
                     uint32_t* dst) {
    const __m128i y1 = _mm_set1_epi16(static_cast<short>(wy1));
    const __m128i y0 = _mm_set1_epi16(static_cast<short>(256 - wy1));
    const auto pairs = [xs](const uint32_t* row, size_t i) { return _mm_unpacklo_epi64(LoadPair(row + xs[i]), LoadPair(row + xs[i + 1])); };
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i w = _mm_loadu_si128(reinterpret_cast<const __m128i*>(ws + i));
        __m128i r0, r1, r2, r3;
        BilinearTwo(pairs(rowA, i), pairs(rowB, i), y0, y1, _mm_shuffle_epi32(w, 0x00), _mm_shuffle_epi32(w, 0x55), r0, r1);
        BilinearTwo(pairs(rowA, i + 2), pairs(rowB, i + 2), y0, y1, _mm_shuffle_epi32(w, 0xAA), _mm_shuffle_epi32(w, 0xFF), r2, r3);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), _mm_packus_epi16(_mm_packs_epi32(r0, r1), _mm_packs_epi32(r2, r3)));
    }
    BilinearRow(rowA, rowB, wy1, xs + i, ws + i, n - i, dst + i);
}

// Two pixels a vector, four a step. `at` counts them in whole numbers, so t is what the reference gets.
void GradientRowSse2(double start, double step, double last, size_t n, uint16_t* out) {
    const __m128d first = _mm_set1_pd(start), each = _mm_set1_pd(step), scale = _mm_set1_pd(last), half = _mm_set1_pd(0.5);
    const __m128d zero = _mm_setzero_pd(), one = _mm_set1_pd(1.0), two = _mm_set1_pd(2.0);
    const auto steps = [&](__m128d at) {
        // The second operand is what max gives for NaN.
        const __m128d t = _mm_min_pd(_mm_max_pd(_mm_add_pd(first, _mm_mul_pd(each, at)), zero), one);
        return _mm_cvttpd_epi32(_mm_add_pd(_mm_mul_pd(t, scale), half));
    };
    __m128d at = _mm_set_pd(1.0, 0.0);
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i low = steps(at);
        at = _mm_add_pd(at, two);
        const __m128i four = _mm_unpacklo_epi64(low, steps(at));
        at = _mm_add_pd(at, two);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(out + i), _mm_packs_epi32(four, four));
    }
    for (; i < n; i++) out[i] = GradientStep(start + step * static_cast<double>(i), last);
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
// Four pixels a step, the sums' running sum as AccumulateRowSse2's.
uint32_t CoverRowSse2(int32_t* sums, uint8_t* alpha, size_t width, uint32_t evenOdd) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i one = _mm_set1_epi32(65536);
    const auto least = [](__m128i a, __m128i b) {   // of what is not negative
        const __m128i more = _mm_cmpgt_epi32(a, b);
        return _mm_or_si128(_mm_andnot_si128(more, a), _mm_and_si128(more, b));
    };
    __m128i carry = zero, seen = zero;
    size_t i = 0;
    for (; i + 4 <= width; i += 4) {
        __m128i* const at = reinterpret_cast<__m128i*>(sums + i);
        __m128i sum = _mm_loadu_si128(at);
        _mm_storeu_si128(at, zero);
        sum = _mm_add_epi32(sum, _mm_slli_si128(sum, 4));
        sum = _mm_add_epi32(sum, _mm_slli_si128(sum, 8));
        sum = _mm_add_epi32(sum, carry);
        carry = _mm_shuffle_epi32(sum, _MM_SHUFFLE(3, 3, 3, 3));
        const __m128i sign = _mm_srai_epi32(sum, 31);
        __m128i m = _mm_sub_epi32(_mm_xor_si128(sum, sign), sign);
        if (evenOdd) {
            m = _mm_and_si128(m, _mm_set1_epi32(131071));
            m = least(m, _mm_sub_epi32(_mm_set1_epi32(131072), m));
        }
        m = _mm_and_si128(least(m, one), _mm_set1_epi32(0x1FFFF));   // -2^31, whose magnitude it is itself, takes 0
        const __m128i scaled = _mm_srli_epi32(_mm_add_epi32(_mm_sub_epi32(_mm_slli_epi32(m, 8), m), _mm_set1_epi32(32768)), 16);
        const __m128i bytes = _mm_packus_epi16(_mm_packs_epi32(scaled, zero), zero);
        seen = _mm_or_si128(seen, bytes);
        const uint32_t four = static_cast<uint32_t>(_mm_cvtsi128_si32(bytes));
        std::memcpy(alpha + i, &four, 4);
    }
    return static_cast<uint32_t>(_mm_cvtsi128_si32(seen)) | CoverRowFrom(sums, alpha, i, width, evenOdd, _mm_cvtsi128_si32(carry));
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

// AccumulateRowSse2's steps on eight cells.
RAYOMD_AVX2 uint32_t AccumulateRowAvx2(int32_t* cells, uint8_t* alpha, size_t width, uint32_t evenOdd) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i last = _mm256_set1_epi32(7);
    __m256i carry = zero;
    __m128i seen = _mm_setzero_si128();
    size_t i = 0;
    for (; i + 8 <= width; i += 8) {
        __m256i* const at = reinterpret_cast<__m256i*>(cells + 2 * i);
        const __m256 first = _mm256_castsi256_ps(_mm256_loadu_si256(at));       // c0 a0 c1 a1, c2 a2 c3 a3
        const __m256 second = _mm256_castsi256_ps(_mm256_loadu_si256(at + 1));  // c4 a4 c5 a5, c6 a6 c7 a7
        _mm256_storeu_si256(at, zero);
        _mm256_storeu_si256(at + 1, zero);
        __m256i covers = _mm256_permute4x64_epi64(_mm256_castps_si256(_mm256_shuffle_ps(first, second, 0x88)), 0xD8);
        const __m256i areas = _mm256_permute4x64_epi64(_mm256_castps_si256(_mm256_shuffle_ps(first, second, 0xDD)), 0xD8);
        covers = _mm256_add_epi32(covers, _mm256_slli_si256(covers, 4));
        covers = _mm256_add_epi32(covers, _mm256_slli_si256(covers, 8));
        covers = _mm256_add_epi32(covers, _mm256_shuffle_epi32(_mm256_permute2x128_si256(covers, covers, 0x08), 0xFF));
        covers = _mm256_add_epi32(covers, carry);
        carry = _mm256_permutevar8x32_epi32(covers, last);
        __m256i m = _mm256_abs_epi32(_mm256_srai_epi32(_mm256_sub_epi32(_mm256_slli_epi32(covers, 9), areas), 9));
        if (evenOdd) {
            m = _mm256_and_si256(m, _mm256_set1_epi32(511));
            m = _mm256_min_epi32(m, _mm256_sub_epi32(_mm256_set1_epi32(512), m));
        }
        const __m256i words = _mm256_packus_epi16(_mm256_packs_epi32(m, zero), zero);
        const __m128i bytes = _mm_unpacklo_epi32(_mm256_castsi256_si128(words), _mm256_extracti128_si256(words, 1));
        seen = _mm_or_si128(seen, bytes);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(alpha + i), bytes);
    }
    const uint32_t any = _mm_movemask_epi8(_mm_cmpeq_epi8(seen, _mm_setzero_si128())) == 0xFFFF ? 0 : 1;
    if (i == width) return any;
    cells[2 * i] = Add(cells[2 * i], _mm_cvtsi128_si32(_mm256_castsi256_si128(carry)));
    return any | AccumulateRowSse2(cells + 2 * i, alpha + i, width - i, evenOdd);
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

RAYOMD_AVX2 inline __m256i LoadFourPairs(const uint32_t* row, const int32_t* xs) {
    const __m128i low = _mm_unpacklo_epi64(LoadPair(row + xs[0]), LoadPair(row + xs[1]));
    const __m128i high = _mm_unpacklo_epi64(LoadPair(row + xs[2]), LoadPair(row + xs[3]));
    return _mm256_inserti128_si256(_mm256_castsi128_si256(low), high, 1);
}

// Four pixels of BilinearRow as 16-bit lanes: pixels 0 and 1 in the low half, 2 and 3 in the high.
RAYOMD_AVX2 inline __m256i BilinearFour(const uint32_t* rowA, const uint32_t* rowB, const int32_t* xs, const uint32_t* ws, __m256i y0,
                                        __m256i y1) {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i sign = _mm256_set1_epi16(-32768);
    const __m256i bias = _mm256_set1_epi32(kBilinearBias);
    const __m256i top = LoadFourPairs(rowA, xs);
    const __m256i bottom = LoadFourPairs(rowB, xs);
    // Pixels 0 and 2 (the low halves of the lanes), and 1 and 3.
    __m256i v02 = _mm256_add_epi16(_mm256_mullo_epi16(_mm256_unpacklo_epi8(top, zero), y0),
                                   _mm256_mullo_epi16(_mm256_unpacklo_epi8(bottom, zero), y1));
    __m256i v13 = _mm256_add_epi16(_mm256_mullo_epi16(_mm256_unpackhi_epi8(top, zero), y0),
                                   _mm256_mullo_epi16(_mm256_unpackhi_epi8(bottom, zero), y1));
    v02 = _mm256_xor_si256(v02, sign);
    v13 = _mm256_xor_si256(v13, sign);
    v02 = _mm256_unpacklo_epi16(v02, _mm256_srli_si256(v02, 8));
    v13 = _mm256_unpacklo_epi16(v13, _mm256_srli_si256(v13, 8));
    const __m256i w = _mm256_castsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(ws)));
    const __m256i w02 = _mm256_permutevar8x32_epi32(w, _mm256_setr_epi32(0, 0, 0, 0, 2, 2, 2, 2));
    const __m256i w13 = _mm256_permutevar8x32_epi32(w, _mm256_setr_epi32(1, 1, 1, 1, 3, 3, 3, 3));
    const __m256i r02 = _mm256_srli_epi32(_mm256_add_epi32(_mm256_madd_epi16(v02, w02), bias), 16);
    const __m256i r13 = _mm256_srli_epi32(_mm256_add_epi32(_mm256_madd_epi16(v13, w13), bias), 16);
    return _mm256_packs_epi32(r02, r13);
}

RAYOMD_AVX2 void BilinearRowAvx2(const uint32_t* rowA, const uint32_t* rowB, uint32_t wy1, const int32_t* xs, const uint32_t* ws,
                                 size_t n, uint32_t* dst) {
    const __m256i y1 = _mm256_set1_epi16(static_cast<short>(wy1));
    const __m256i y0 = _mm256_set1_epi16(static_cast<short>(256 - wy1));
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        const __m256i low = BilinearFour(rowA, rowB, xs + i, ws + i, y0, y1);
        const __m256i high = BilinearFour(rowA, rowB, xs + i + 4, ws + i + 4, y0, y1);
        // Packed, pixels 0 1 4 5 and 2 3 6 7: put in order by 64-bit quarters.
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i), _mm256_permute4x64_epi64(_mm256_packus_epi16(low, high), 0xD8));
    }
    BilinearRow(rowA, rowB, wy1, xs + i, ws + i, n - i, dst + i);
}

// ---- SSSE3, for the palette's kernels, whose byte shuffles look a ramp up: 16 pixels a step --------
struct RampTables {
    __m128i under, low, high;
};

RAYOMD_SSSE3 inline RampTables LoadRamp(uint8_t under, const uint8_t* ramp) {
    return { _mm_set1_epi8(static_cast<char>(under)), _mm_loadu_si128(reinterpret_cast<const __m128i*>(ramp)),
             _mm_loadu_si128(reinterpret_cast<const __m128i*>(ramp + 16)) };
}

// CoverageStep of 16 bytes: shifts of 16-bit lanes, what crosses a byte masked off.
RAYOMD_SSSE3 inline __m128i Steps(const uint8_t* coverage) {
    const __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i*>(coverage));
    const __m128i less = _mm_and_si128(_mm_srli_epi16(c, 5), _mm_set1_epi8(7));
    const __m128i sum = _mm_sub_epi8(_mm_add_epi8(c, _mm_set1_epi8(4)), less);
    return _mm_and_si128(_mm_srli_epi16(sum, 3), _mm_set1_epi8(31));
}

// coverage + 4 passes 255 before the subtraction takes it back: bytes wrap both ways.
static_assert(CoverageStep(255) == 31 && CoverageStep(252) == 31 && CoverageStep(0) == 0);

// The pixels of a group of 16 over `under` at `steps`; `whole`: whether every covered one is `under`.
RAYOMD_SSSE3 inline __m128i RampSixteen(const RampTables& t, __m128i steps, __m128i dst, bool& whole) {
    const __m128i none = _mm_cmpeq_epi8(steps, _mm_setzero_si128());
    whole = _mm_movemask_epi8(_mm_or_si128(none, _mm_cmpeq_epi8(dst, t.under))) == 0xFFFF;
    // A step's low four bits look both halves of the ramp up, the fifth picks one.
    const __m128i upper = _mm_cmpgt_epi8(steps, _mm_set1_epi8(15));
    const __m128i mixed = _mm_or_si128(_mm_andnot_si128(upper, _mm_shuffle_epi8(t.low, steps)),
                                       _mm_and_si128(upper, _mm_shuffle_epi8(t.high, steps)));
    return _mm_or_si128(_mm_and_si128(none, dst), _mm_andnot_si128(none, mixed));
}

RAYOMD_SSSE3 size_t RampRowSsse3(uint8_t* dst, const uint8_t* coverage, size_t n, uint8_t under, const uint8_t* ramp) {
    const RampTables t = LoadRamp(under, ramp);
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        bool whole = false;
        const __m128i out = RampSixteen(t, Steps(coverage + i), _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i)), whole);
        if (!whole) return i;
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), out);
    }
    return i + RampRow(dst + i, coverage + i, n - i, under, ramp);
}

RAYOMD_SSSE3 size_t RampMaskSsse3(uint8_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h,
                                  uint8_t under, const uint8_t* ramp) {
    const RampTables t = LoadRamp(under, ramp);
    if (w == 16) {   // letters of a text's size
        for (size_t r = 0; r < h; r++, dst += dstStride, mask += maskStride) {
            bool whole = false;
            const __m128i out = RampSixteen(t, Steps(mask), _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst)), whole);
            if (!whole) return r;
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), out);
        }
        return h;
    }
    for (size_t r = 0; r < h; r++, dst += dstStride, mask += maskStride) {
        // The row's groups are looked at before one is written: a row is done whole or not at all.
        bool whole = true;
        for (size_t i = 0; i < w && whole; i += 16) {
            RampSixteen(t, Steps(mask + i), _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i)), whole);
        }
        if (!whole) return r;
        for (size_t i = 0; i < w; i += 16) {
            const __m128i out = RampSixteen(t, Steps(mask + i), _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i)), whole);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), out);
        }
    }
    return h;
}

// RampMaskSsse3 with two rows a step where they are 16 wide, as letters of a text's size are.
RAYOMD_AVX2 size_t RampMaskAvx2(uint8_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w, size_t h, uint8_t under,
                                const uint8_t* ramp) {
    size_t r = 0;
    if (w == 16 && maskStride == 16) {
        const __m256i below = _mm256_set1_epi8(static_cast<char>(under));
        const __m256i low = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(ramp)));
        const __m256i high = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(ramp + 16)));
        for (; r + 2 <= h; r += 2) {
            __m128i* const one = reinterpret_cast<__m128i*>(dst + r * dstStride);
            __m128i* const two = reinterpret_cast<__m128i*>(dst + (r + 1) * dstStride);
            const __m256i c = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(mask + 16 * r));
            const __m256i less = _mm256_and_si256(_mm256_srli_epi16(c, 5), _mm256_set1_epi8(7));
            const __m256i sum = _mm256_sub_epi8(_mm256_add_epi8(c, _mm256_set1_epi8(4)), less);
            const __m256i steps = _mm256_and_si256(_mm256_srli_epi16(sum, 3), _mm256_set1_epi8(31));
            const __m256i d = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_loadu_si128(one)), _mm_loadu_si128(two), 1);
            const __m256i none = _mm256_cmpeq_epi8(steps, _mm256_setzero_si256());
            if (_mm256_movemask_epi8(_mm256_or_si256(none, _mm256_cmpeq_epi8(d, below))) != -1) break;   // the rows one by one
            const __m256i mixed = _mm256_blendv_epi8(_mm256_shuffle_epi8(low, steps), _mm256_shuffle_epi8(high, steps), _mm256_slli_epi16(steps, 3));
            const __m256i out = _mm256_blendv_epi8(mixed, d, none);
            _mm_storeu_si128(one, _mm256_castsi256_si128(out));
            _mm_storeu_si128(two, _mm256_extracti128_si256(out, 1));
        }
        if (r == h) return h;
    }
    return r + RampMaskSsse3(dst + r * dstStride, dstStride, mask + r * maskStride, maskStride, w, h - r, under, ramp);
}

RAYOMD_AVX2 void BlendMaskAvx2(uint32_t* dst, size_t dstStride, const uint8_t* mask, size_t maskStride, size_t w,
                               size_t h, uint32_t color) {
    for (size_t r = 0; r < h; r++) BlendSolidAvx2(dst + r * dstStride, mask + r * maskStride, w, color);
}
#endif

} // namespace

const Kernels& ScalarKernels() {
    static const Kernels kernels{ AccumulateRow, CoverRow, BlendSolid, BlendSpan, BilinearRow, BlendMask, RampRow, RampMask, GradientRow, "scalar" };
    return kernels;
}

const Kernels& Sse2Kernels() {
#if RAYOMD_RASTER_SSE2
    static const Kernels kernels{ AccumulateRowSse2, CoverRowSse2, BlendSolidSse2, BlendSpanSse2, BilinearRowSse2, BlendMaskSse2,
#if RAYOMD_RASTER_AVX2
                                  RayoMd::Cpu::HasSsse3() ? RampRowSsse3 : RampRow, RayoMd::Cpu::HasSsse3() ? RampMaskSsse3 : RampMask,
#else
                                  RampRow, RampMask,
#endif
                                  GradientRowSse2, "sse2" };
    return kernels;
#else
    return ScalarKernels();
#endif
}

const Kernels& ActiveKernels() {
#if RAYOMD_RASTER_AVX2
    static constexpr Kernels kernels{ AccumulateRowAvx2, CoverRowSse2, BlendSolidAvx2, BlendSpanAvx2, BilinearRowAvx2, BlendMaskAvx2, RampRowSsse3, RampMaskAvx2,
                                      GradientRowSse2, "avx2" };
    static const bool avx2 = RayoMd::Cpu::HasAvx2();
    if (avx2) return kernels;
#endif
    return Sse2Kernels();
}

} // namespace RayoMd::Raster
