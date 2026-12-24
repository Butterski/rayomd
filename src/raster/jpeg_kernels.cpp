// SPDX-License-Identifier: Apache-2.0
#include "jpeg_kernels.h"

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define RAYOMD_JPEG_SSE2 1
#endif

namespace RayoMd::Raster {
namespace {

// The one-dimensional IDCT (jidctint.c: 13 fractional bits) as sums of its inputs, each factor the sum of
// the constants the input meets on its way: of i2 and i6, and of the odd inputs i7, i5, i3 and i1. No sum
// of eight int16 inputs passes int32.
constexpr int kConstBits = 13;
constexpr int kPass1Bits = 2;
constexpr int kEven[2][2] = { { 4433, -10704 }, { 10703, 4433 } };   // tmp2, tmp3
constexpr int kOdd[4][4] = { { -11363, 9633, -6436, 2260 },          // tmp0 to tmp3
                             { 9633, 2261, -11362, 6437 },
                             { -6436, -11362, -2259, 9633 },
                             { 2260, 6437, 9633, 11363 } };

// The eight outputs of one pass over in[0], in[step], ..., rounded and shifted by `shift`.
inline void Pass(const int16_t* in, size_t step, int shift, int32_t (&out)[8]) {
    const int32_t i0 = in[0], i4 = in[4 * step], i2 = in[2 * step], i6 = in[6 * step];
    const int32_t odd[4] = { in[7 * step], in[5 * step], in[3 * step], in[step] };
    const int32_t sum = (i0 + i4) * (1 << kConstBits), difference = (i0 - i4) * (1 << kConstBits);
    const int32_t tmp2 = i2 * kEven[0][0] + i6 * kEven[0][1], tmp3 = i2 * kEven[1][0] + i6 * kEven[1][1];
    const int32_t even[4] = { sum + tmp3, difference + tmp2, difference - tmp2, sum - tmp3 };
    const int32_t half = 1 << (shift - 1);
    for (int k = 0; k < 4; k++) {
        const int (&factors)[4] = kOdd[3 - k];
        const int32_t other = odd[0] * factors[0] + odd[1] * factors[1] + odd[2] * factors[2] + odd[3] * factors[3];
        out[k] = (even[k] + other + half) >> shift;
        out[7 - k] = (even[k] - other + half) >> shift;
    }
}

inline uint8_t Clamp(int value) {
    return static_cast<uint8_t>(value < 0 ? 0 : value > 255 ? 255 : value);
}

#if RAYOMD_JPEG_SSE2
// Pass on eight columns at once: rows[k] has the k-th input of each, and gets the k-th output, saturated.
inline void PassSse2(__m128i (&rows)[8], int shift) {
    const auto pair = [](int a, int b) { return _mm_set1_epi32(static_cast<int>(static_cast<uint32_t>(b) << 16 | (static_cast<uint32_t>(a) & 0xFFFF))); };
    const __m128i half = _mm_set1_epi32(1 << (shift - 1));
    __m128i out[2][8];   // of columns 0 to 3 and 4 to 7
    for (int side = 0; side < 2; side++) {
        const auto zip = [side](__m128i a, __m128i b) { return side == 0 ? _mm_unpacklo_epi16(a, b) : _mm_unpackhi_epi16(a, b); };
        const __m128i i04 = zip(rows[0], rows[4]), i26 = zip(rows[2], rows[6]);
        const __m128i i75 = zip(rows[7], rows[5]), i31 = zip(rows[3], rows[1]);
        const __m128i sum = _mm_madd_epi16(i04, pair(1 << kConstBits, 1 << kConstBits));
        const __m128i difference = _mm_madd_epi16(i04, pair(1 << kConstBits, -(1 << kConstBits)));
        const __m128i tmp2 = _mm_madd_epi16(i26, pair(kEven[0][0], kEven[0][1]));
        const __m128i tmp3 = _mm_madd_epi16(i26, pair(kEven[1][0], kEven[1][1]));
        const __m128i even[4] = { _mm_add_epi32(sum, tmp3), _mm_add_epi32(difference, tmp2), _mm_sub_epi32(difference, tmp2),
                                  _mm_sub_epi32(sum, tmp3) };
        for (int k = 0; k < 4; k++) {
            const int (&factors)[4] = kOdd[3 - k];
            const __m128i odd = _mm_add_epi32(_mm_madd_epi16(i75, pair(factors[0], factors[1])),
                                              _mm_madd_epi16(i31, pair(factors[2], factors[3])));
            const __m128i rounded = _mm_add_epi32(even[k], half);
            out[side][k] = _mm_srai_epi32(_mm_add_epi32(rounded, odd), shift);
            out[side][7 - k] = _mm_srai_epi32(_mm_sub_epi32(rounded, odd), shift);
        }
    }
    for (int k = 0; k < 8; k++) rows[k] = _mm_packs_epi32(out[0][k], out[1][k]);
}

inline void Transpose(__m128i (&rows)[8]) {
    __m128i a[8], b[8];
    for (int k = 0; k < 4; k++) {
        a[2 * k] = _mm_unpacklo_epi16(rows[k], rows[k + 4]);
        a[2 * k + 1] = _mm_unpackhi_epi16(rows[k], rows[k + 4]);
    }
    for (int k = 0; k < 4; k++) {
        b[2 * k] = _mm_unpacklo_epi16(a[k], a[k + 4]);
        b[2 * k + 1] = _mm_unpackhi_epi16(a[k], a[k + 4]);
    }
    for (int k = 0; k < 4; k++) {
        rows[2 * k] = _mm_unpacklo_epi16(b[k], b[k + 4]);
        rows[2 * k + 1] = _mm_unpackhi_epi16(b[k], b[k + 4]);
    }
}
#endif

} // namespace

void DequantizeReference(int16_t* levels, const uint16_t* divisors) {
    for (int i = 0; i < 64; i++) levels[i] = Saturate16(levels[i] * static_cast<int32_t>(divisors[i]));
}

void Dequantize(int16_t* levels, const uint16_t* divisors) {
#if RAYOMD_JPEG_SSE2
    for (int i = 0; i < 64; i += 8) {
        __m128i* const row = reinterpret_cast<__m128i*>(levels + i);
        const __m128i level = _mm_loadu_si128(row), divisor = _mm_loadu_si128(reinterpret_cast<const __m128i*>(divisors + i));
        const __m128i low = _mm_mullo_epi16(level, divisor);
        // A divisor of 2^15 and more is less by 2^16 as a signed number.
        const __m128i high = _mm_add_epi16(_mm_mulhi_epi16(level, divisor), _mm_and_si128(level, _mm_srai_epi16(divisor, 15)));
        _mm_storeu_si128(row, _mm_packs_epi32(_mm_unpacklo_epi16(low, high), _mm_unpackhi_epi16(low, high)));
    }
#else
    DequantizeReference(levels, divisors);
#endif
}

void IdctBlockReference(const int16_t* coefficients, uint8_t* out, size_t stride) {
    int16_t workspace[64];
    int32_t pass[8];
    for (size_t column = 0; column < 8; column++) {
        Pass(coefficients + column, 8, kConstBits - kPass1Bits, pass);
        for (size_t row = 0; row < 8; row++) {
            workspace[row * 8 + column] = static_cast<int16_t>(pass[row] < -32768 ? -32768 : pass[row] > 32767 ? 32767 : pass[row]);
        }
    }
    for (size_t row = 0; row < 8; row++) {
        Pass(workspace + row * 8, 1, kConstBits + kPass1Bits + 3, pass);
        for (size_t column = 0; column < 8; column++) out[row * stride + column] = Clamp(pass[column] + 128);
    }
}

void IdctBlock(const int16_t* coefficients, uint8_t* out, size_t stride) {
#if RAYOMD_JPEG_SSE2
    __m128i rows[8];
    for (int k = 0; k < 8; k++) rows[k] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(coefficients + 8 * k));
    PassSse2(rows, kConstBits - kPass1Bits);
    Transpose(rows);
    PassSse2(rows, kConstBits + kPass1Bits + 3);
    Transpose(rows);
    const __m128i middle = _mm_set1_epi8(static_cast<char>(0x80));
    for (size_t k = 0; k < 4; k++) {
        const __m128i two = _mm_xor_si128(_mm_packs_epi16(rows[2 * k], rows[2 * k + 1]), middle);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(out + 2 * k * stride), two);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(out + (2 * k + 1) * stride), _mm_srli_si128(two, 8));
    }
#else
    IdctBlockReference(coefficients, out, stride);
#endif
}

// The rows from `top` to `bottom`, from column `left` on.
static void TransposeRows(const uint8_t* in, size_t width, size_t height, size_t left, size_t top, size_t bottom, uint8_t* out) {
    for (size_t y = top; y < bottom; y++) {
        for (size_t x = left; x < width; x++) out[x * height + y] = in[y * width + x];
    }
}

void TransposePlaneReference(const uint8_t* in, size_t width, size_t height, uint8_t* out) {
    TransposeRows(in, width, height, 0, 0, height, out);
}

void TransposePlane(const uint8_t* in, size_t width, size_t height, uint8_t* out) {
    size_t y = 0;
#if RAYOMD_JPEG_SSE2
    for (; y + 16 <= height; y += 16) {
        size_t x = 0;
        for (; x + 16 <= width; x += 16) {
            // Row i with row i + 8, four times over, puts byte (x, y) at (y, x).
            __m128i a[16], b[16];
            for (size_t i = 0; i < 16; i++) a[i] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + (y + i) * width + x));
            for (int round = 0; round < 2; round++) {
                for (int i = 0; i < 8; i++) {
                    b[i * 2] = _mm_unpacklo_epi8(a[i], a[i + 8]);
                    b[i * 2 + 1] = _mm_unpackhi_epi8(a[i], a[i + 8]);
                }
                for (int i = 0; i < 8; i++) {
                    a[i * 2] = _mm_unpacklo_epi8(b[i], b[i + 8]);
                    a[i * 2 + 1] = _mm_unpackhi_epi8(b[i], b[i + 8]);
                }
            }
            for (size_t i = 0; i < 16; i++) _mm_storeu_si128(reinterpret_cast<__m128i*>(out + (x + i) * height + y), a[i]);
        }
        TransposeRows(in, width, height, x, y, y + 16, out);
    }
#endif
    TransposeRows(in, width, height, 0, y, height, out);
}

void YccRowReference(const uint8_t* const* planes, uint32_t* pixels, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const int y = planes[0][i], cb = planes[1][i] - 128, cr = planes[2][i] - 128;
        const uint32_t r = Clamp(y + ((91881 * cr + 32768) >> 16));
        const uint32_t g = Clamp(y + ((-22554 * cb - 46802 * cr + 32768) >> 16));
        const uint32_t b = Clamp(y + ((116130 * cb + 32768) >> 16));
        pixels[i] = 0xFF000000u | r << 16 | g << 8 | b;
    }
}

void YccRow(const uint8_t* const* planes, uint32_t* pixels, size_t n) {
    size_t i = 0;
#if RAYOMD_JPEG_SSE2
    // The factors less the multiples of 65,536 nearest to them fit 16 bits; those multiples are whole cb
    // and cr added after the shift: 91881 = 65536 + 26345, -46802 = 18734 - 65536, 116130 = 131072 - 14942.
    const __m128i zero = _mm_setzero_si128();
    const __m128i middle = _mm_set1_epi16(128);
    const __m128i one = _mm_set1_epi16(16384);   // with a factor of 2, the half added before the shift
    const auto pair = [](int a, int b) { return _mm_set1_epi32(static_cast<int>(static_cast<uint32_t>(b) << 16 | (static_cast<uint32_t>(a) & 0xFFFF))); };
    const __m128i forR = pair(26345, 2), forG = pair(-22554, 18734), forB = pair(-14942, 2);
    const __m128i half = _mm_set1_epi32(32768);
    for (; i + 8 <= n; i += 8) {
        const auto load = [&](int plane) { return _mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(planes[plane] + i)), zero); };
        const __m128i y = load(0), cb = _mm_sub_epi16(load(1), middle), cr = _mm_sub_epi16(load(2), middle);
        const auto scaled = [](__m128i low, __m128i high) { return _mm_packs_epi32(_mm_srai_epi32(low, 16), _mm_srai_epi32(high, 16)); };
        const __m128i red = scaled(_mm_madd_epi16(_mm_unpacklo_epi16(cr, one), forR), _mm_madd_epi16(_mm_unpackhi_epi16(cr, one), forR));
        const __m128i green = scaled(_mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(cb, cr), forG), half),
                                     _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(cb, cr), forG), half));
        const __m128i blue = scaled(_mm_madd_epi16(_mm_unpacklo_epi16(cb, one), forB), _mm_madd_epi16(_mm_unpackhi_epi16(cb, one), forB));
        const __m128i r = _mm_add_epi16(y, _mm_add_epi16(cr, red));
        const __m128i g = _mm_add_epi16(y, _mm_sub_epi16(green, cr));
        const __m128i b = _mm_add_epi16(y, _mm_add_epi16(_mm_add_epi16(cb, cb), blue));
        const __m128i bg = _mm_unpacklo_epi8(_mm_packus_epi16(b, zero), _mm_packus_epi16(g, zero));
        const __m128i ra = _mm_unpacklo_epi8(_mm_packus_epi16(r, zero), _mm_set1_epi8(-1));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(pixels + i), _mm_unpacklo_epi16(bg, ra));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(pixels + i + 4), _mm_unpackhi_epi16(bg, ra));
    }
#endif
    const uint8_t* const rest[3] = { planes[0] + i, planes[1] + i, planes[2] + i };
    YccRowReference(rest, pixels + i, n - i);
}

} // namespace RayoMd::Raster
