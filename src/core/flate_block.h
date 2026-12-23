// SPDX-License-Identifier: Apache-2.0
#pragma once

// The half of the DEFLATE encoder after its matchers (flate.cpp): a block's symbols as tokens, the
// codes that suit them and the bits they make. What a block's bits are depends on its symbols alone.

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define RAYOMD_FLATE_SSE2 1
#endif

namespace RayoMd::Flate {

constexpr uint32_t kMinMatch = 4;
constexpr uint32_t kMaxMatch = 258;
constexpr unsigned kLitLenSymbols = 286;
constexpr unsigned kDistanceSymbols = 30;

// A token is one or two literals, or a match:
//   bits 0-8    its first symbol: a literal, or 253 + the length of a match (3 to 258)
//   bits 9-18   its second: a literal, kDistanceEntry + a distance symbol, or kNoEntry
//   bits 19-31  the extra bits of the distance
// Both kinds are written by the same two look-ups in a table of a block's codes, so that no branch
// depends on which one comes next: which a branch predictor cannot learn.
constexpr uint32_t kDistanceEntry = 512;
constexpr uint32_t kNoEntry = kDistanceEntry + kDistanceSymbols;
constexpr uint32_t kEntries = kNoEntry + 1;

inline unsigned HighestBit(uint32_t value) {
#if defined(__GNUC__) || defined(__clang__)
    return 31u - (unsigned)__builtin_clz(value);
#else
    unsigned bit = 0;
    while (value >>= 1) bit++;
    return bit;
#endif
}

// Little-endian loads and stores on every host, so hashing and output never depend on it.
inline uint64_t Load64(const uint8_t* at) {
    uint64_t value;
    memcpy(&value, at, 8);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    value = __builtin_bswap64(value);
#endif
    return value;
}

inline void Store64(uint8_t* at, uint64_t value) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    value = __builtin_bswap64(value);
#endif
    memcpy(at, &value, 8);
}

// The part of a match's token that its distance gives.
inline uint32_t DistanceToken(uint32_t distance) {
    const uint32_t less = distance - 1;
    if (less < 4) return (kDistanceEntry + less) << 9;
    // Two symbols for each power of two; the bits below the second highest are extra.
    const unsigned high = HighestBit(less);
    const uint32_t half = less >> (high - 1) & 1;
    return (kDistanceEntry + 2 * high + half) << 9 | (less & ((1u << (high - 1)) - 1)) << 19;
}

inline uint32_t MatchToken(uint32_t length, uint32_t distanceToken) {
    return (length + 253) | distanceToken;
}

inline uint32_t LiteralToken(uint8_t literal) {
    return literal | kNoEntry << 9;
}

// What PutLiterals may touch of a block's room besides the tokens it makes: one before them, read and written
// back, and those of a step after them.
constexpr size_t kTokenLead = 1;
constexpr size_t kTokenSlack = 8;

// Sixteen literals at `in`, two a token, put at `token`.
inline void StoreLiterals(uint32_t* token, const uint8_t* in) {
#if RAYOMD_FLATE_SSE2
    const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in)), zero = _mm_setzero_si128();
    const __m128i first = _mm_set1_epi32(0xFF);
    // A pair b << 8 | a becomes b << 9 | a.
    const auto spread = [&](__m128i pairs) { return _mm_add_epi32(pairs, _mm_andnot_si128(first, pairs)); };
    _mm_storeu_si128(reinterpret_cast<__m128i*>(token), spread(_mm_unpacklo_epi16(bytes, zero)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(token + 4), spread(_mm_unpackhi_epi16(bytes, zero)));
#else
    for (int k = 0; k < 8; k++) token[k] = in[2 * k] | (uint32_t)in[2 * k + 1] << 9;
#endif
}

// The tokens of the literals in[from, to), two a token, put at `token`; returns where the next goes.
// `size` is the input's, past which nothing is read. How many literals stand between two matches is as good
// as random, so up to 16 of them, and none, take the same path.
inline uint32_t* PutLiterals(uint32_t* token, const uint8_t* in, size_t from, size_t to, size_t size) {
#if RAYOMD_FLATE_SSE2
    if (from + 16 <= size) {
        do {
            StoreLiterals(token, in + from);
            from += 16;
            token += 8;
        } while (from < to && from + 16 <= size);
    }
    if (from >= to) {   // by up to 16: the tokens past the end are given up, half of the last where it is odd
        const uint32_t odd = (uint32_t)(from - to) & 1;
        token -= (from - to) / 2;
        token[-1] = (token[-1] & (odd - 1)) | (LiteralToken((uint8_t)token[-1]) & (0u - odd));
        return token;
    }
#endif
    (void)size;
    for (; from + 2 <= to; from += 2) *token++ = in[from] | (uint32_t)in[from + 1] << 9;
    if (from < to) *token++ = LiteralToken(in[from]);
    return token;
}

// Writes bits from the least significant on, as DEFLATE wants. A Flush stores eight bytes at once, so the output has
// eight bytes of slack, and leaves at most kPendingBits. Until the next one at most kPutBits may be put: with a
// whole word pending it would shift by 64, which leaves the word as it is.
constexpr unsigned kPendingBits = 7;
constexpr unsigned kPutBits = 63 - kPendingBits;
struct BitWriter {
    uint8_t* out;
    uint64_t buffer = 0;
    unsigned count = 0;

    void Put(uint64_t bits, unsigned width) {
        buffer |= bits << count;
        count += width;
    }
    void Flush() {
        Store64(out, buffer);
        out += count >> 3;
        buffer >>= count & ~7u;
        count &= 7;
    }
};

// One block of the `size` input bytes at `data`, parsed into `tokens`: stored, with the fixed or with a
// dynamic code, whichever takes the fewest bits (on a tie in that order). The output has room for the
// smallest of them and the writer's slack. Without `data` never stored. `writer` has at most kPendingBits pending,
// before and after.
void EmitBlock(BitWriter& writer, const uint8_t* data, size_t size, const uint32_t* tokens, size_t count, bool last);

// The same block in the fixed code, whatever another would take: at most 9 bits a byte of the input, and 10.
void EmitFixedBlock(BitWriter& writer, const uint32_t* tokens, size_t count, bool last);

} // namespace RayoMd::Flate
