// SPDX-License-Identifier: Apache-2.0

#include "base64.h"

#include "cpu_features.h"

#if (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
#include <immintrin.h>
#define RAYOMD_BASE64_AVX2 1
#endif

// Base64 of the images in an HTML page. Built at -O2: it reads every byte of them.

namespace RayoMd {
namespace {

constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

#ifdef RAYOMD_BASE64_AVX2
// Encodes 24 bytes a step (W. Mula and D. Lemire, "Faster Base64 Encoding and Decoding using AVX2
// Instructions", 2018) while 28 can be read; returns the bytes taken.
__attribute__((target("avx2"))) size_t EncodeSteps(const uint8_t* data, size_t size, char* out) {
    // Of each three bytes a b c the 32 bits "b a c b", from which two multiplications shift the four
    // six-bit digits into a byte each.
    const __m256i spread = _mm256_setr_epi8(1, 0, 2, 1, 4, 3, 5, 4, 7, 6, 8, 7, 10, 9, 11, 10,
                                            1, 0, 2, 1, 4, 3, 5, 4, 7, 6, 8, 7, 10, 9, 11, 10);
    // What to add to a digit: by 0 for 26 to 51, 1 to 12 for 52 to 63, 13 for 0 to 25.
    const __m256i offsets = _mm256_setr_epi8(71, -4, -4, -4, -4, -4, -4, -4, -4, -4, -4, -19, -16, 65, 0, 0,
                                             71, -4, -4, -4, -4, -4, -4, -4, -4, -4, -4, -19, -16, 65, 0, 0);
    size_t taken = 0;
    for (; size - taken >= 28; taken += 24, out += 32) {
        const __m128i low = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + taken));
        const __m128i high = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + taken + 12));
        const __m256i bytes = _mm256_shuffle_epi8(_mm256_inserti128_si256(_mm256_castsi128_si256(low), high, 1), spread);
        const __m256i odd = _mm256_mulhi_epu16(_mm256_and_si256(bytes, _mm256_set1_epi32(0x0FC0FC00)), _mm256_set1_epi32(0x04000040));
        const __m256i even = _mm256_mullo_epi16(_mm256_and_si256(bytes, _mm256_set1_epi32(0x003F03F0)), _mm256_set1_epi32(0x01000010));
        const __m256i digits = _mm256_or_si256(odd, even);
        const __m256i capital = _mm256_and_si256(_mm256_cmpgt_epi8(_mm256_set1_epi8(26), digits), _mm256_set1_epi8(13));
        const __m256i kind = _mm256_or_si256(_mm256_subs_epu8(digits, _mm256_set1_epi8(51)), capital);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out), _mm256_add_epi8(digits, _mm256_shuffle_epi8(offsets, kind)));
    }
    return taken;
}
#endif

} // namespace

char* EncodeBase64Portable(const uint8_t* data, size_t size, char* out) {
    for (; size >= 3; data += 3, size -= 3, out += 4) {
        const uint32_t bits = static_cast<uint32_t>(data[0]) << 16 | static_cast<uint32_t>(data[1]) << 8 | data[2];
        out[0] = kDigits[bits >> 18];
        out[1] = kDigits[bits >> 12 & 63];
        out[2] = kDigits[bits >> 6 & 63];
        out[3] = kDigits[bits & 63];
    }
    if (size == 0) return out;
    const uint32_t bits = static_cast<uint32_t>(data[0]) << 16 | (size == 2 ? static_cast<uint32_t>(data[1]) << 8 : 0);
    out[0] = kDigits[bits >> 18];
    out[1] = kDigits[bits >> 12 & 63];
    out[2] = size == 2 ? kDigits[bits >> 6 & 63] : '=';
    out[3] = '=';
    return out + 4;
}

char* EncodeBase64(const uint8_t* data, size_t size, char* out) {
#ifdef RAYOMD_BASE64_AVX2
    static const bool avx2 = Cpu::HasAvx2();
    if (avx2 && size >= 28) {
        const size_t taken = EncodeSteps(data, size, out);
        data += taken;
        size -= taken;
        out += taken / 3 * 4;
    }
#endif
    return EncodeBase64Portable(data, size, out);
}

} // namespace RayoMd
