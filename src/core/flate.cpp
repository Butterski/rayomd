// SPDX-License-Identifier: Apache-2.0

#include "flate.h"

#include "../common/string_growth.h"

#include <array>
#include <cstring>
#include <new>
#include <thread>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define RAYOMD_FLATE_SSE2 1
#endif
// AVX2 where GCC or Clang can compile it for one function: the build stays baseline x86-64 and
// the CPU is asked once.
#if RAYOMD_FLATE_SSE2 && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
#include "../common/cpu_features.h"

#include <immintrin.h>
#define RAYOMD_FLATE_AVX2 1
#define RAYOMD_FLATE_AVX2_FUNCTION __attribute__((target("avx2")))
#endif

namespace RayoMd::Flate {
namespace {

constexpr uint32_t kWindow = 32768;
constexpr uint32_t kMinMatch = 4;
constexpr uint32_t kMaxMatch = 258;
// A token may start only before blockStart + kBlockStart, so a block covers at most
// 65277 + 258 = 65535 input bytes and a stored fallback is a single stored block.
constexpr size_t kBlockStart = 65278;
constexpr unsigned kLitLenSymbols = 286;
constexpr unsigned kDistanceSymbols = 30;
constexpr unsigned kPrecodeSymbols = 19;
constexpr uint64_t kLongMultiplier = 0x9E3779B97F4A7C15ull;
constexpr uint32_t kShortMultiplier = 0x1E35A7BDu;
// Inputs are under 2 GB, so a call starting at a base up to here neither overflows its positions
// nor the base it leaves for the next call.
constexpr uint32_t kBaseLimit = (1u << 31) - kWindow;
// Inside a match up to kInsertAll long every position enters the tables, inside a longer one only
// the first and last kInsertEdge. On RayoMD's streams that keeps the output within 0.5 % of
// inserting every position, and is a fifth faster on pages and four times on runs of zeros.
constexpr uint32_t kInsertAll = 16;
constexpr size_t kInsertEdge = 4;
// After 32 literals in a row the data is taken to be incompressible there, as font outlines
// mostly are: each further literal takes the next (run >> kSkipShift) bytes along unsearched,
// as LZ4 does. Fonts compress 14 % faster for 1.2 % more bytes; pages rarely have such runs.
constexpr unsigned kSkipShift = 5;

constexpr uint16_t kLengthBase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67,
    83, 99, 115, 131, 163, 195, 227, 258 };
constexpr uint8_t kLengthExtra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5,
    5, 5, 0 };
constexpr uint16_t kDistanceBase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513,
    769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
constexpr uint8_t kDistanceExtra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10,
    11, 11, 12, 12, 13, 13 };
constexpr uint8_t kPrecodeOrder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
constexpr uint8_t kPrecodeExtra[19] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 3, 7 };

// The length symbol (0..28 for 257..285) of each match length 3..258; 258 is 285, never 284.
constexpr std::array<uint8_t, 259> MakeLengthSymbols() {
    std::array<uint8_t, 259> symbols{};
    for (unsigned symbol = 0; symbol < 28; symbol++) {
        for (unsigned length = kLengthBase[symbol]; length < kLengthBase[symbol + 1]; length++) symbols[length] = (uint8_t)symbol;
    }
    symbols[258] = 28;
    return symbols;
}
constexpr std::array<uint8_t, 259> kLengthSymbol = MakeLengthSymbols();

// Each byte with its bits in reverse order: Huffman codes go out most significant bit first.
constexpr std::array<uint8_t, 256> MakeReversedBytes() {
    std::array<uint8_t, 256> reversed{};
    for (unsigned value = 0; value < 256; value++) {
        for (unsigned bit = 0; bit < 8; bit++) reversed[value] |= (uint8_t)(((value >> bit) & 1) << (7 - bit));
    }
    return reversed;
}
constexpr std::array<uint8_t, 256> kReversedByte = MakeReversedBytes();

inline unsigned HighestBit(uint32_t value) {
#if defined(__GNUC__) || defined(__clang__)
    return 31u - (unsigned)__builtin_clz(value);
#else
    unsigned bit = 0;
    while (value >>= 1) bit++;
    return bit;
#endif
}

inline unsigned FirstDifferentByte(uint64_t difference) {
#if defined(__GNUC__) || defined(__clang__)
    return (unsigned)__builtin_ctzll(difference) >> 3;
#else
    unsigned bytes = 0;
    while ((difference & 0xFF) == 0) {
        difference >>= 8;
        bytes++;
    }
    return bytes;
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

// The distance symbol of a distance less one.
inline unsigned DistanceSymbol(uint32_t distanceLessOne) {
    if (distanceLessOne < 4) return distanceLessOne;
    const unsigned high = HighestBit(distanceLessOne);
    return 2 * high + ((distanceLessOne >> (high - 1)) & 1);
}

// How many leading bytes `earlier` and `here` share, at most `limit`; `here` + `limit` is
// within the input, and `earlier` lies before `here`.
inline uint32_t MatchLength(const uint8_t* earlier, const uint8_t* here, uint32_t limit) {
    uint32_t length = 0;
    while (length + 8 <= limit) {
        const uint64_t difference = Load64(earlier + length) ^ Load64(here + length);
        if (difference != 0) return length + FirstDifferentByte(difference);
        length += 8;
    }
    while (length < limit && earlier[length] == here[length]) length++;
    return length;
}

// MatchLength for an image's rows, whose matches run long (a clear row's zeros match 258 bytes):
// sixteen bytes a step where SSE2 is, 16 steps where MatchLength takes 32. Text keeps MatchLength:
// its matches are mostly shorter than a step, and the wider one cost EPUBs up to 1.6 % more
// instructions.
inline uint32_t RowMatchLength(const uint8_t* earlier, const uint8_t* here, uint32_t limit) {
    uint32_t length = 0;
#if RAYOMD_FLATE_SSE2 && (defined(__GNUC__) || defined(__clang__))
    while (length + 16 <= limit) {
        const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(earlier + length));
        const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(here + length));
        const unsigned differ = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(a, b)) ^ 0xFFFFu;
        if (differ != 0) return length + (unsigned)__builtin_ctz(differ);
        length += 16;
    }
#endif
    return length + MatchLength(earlier + length, here + length, limit - length);
}

// Writes bits from the least significant on, as DEFLATE wants. At most 55 bits are pending
// before a Flush (7 left over and a 48-bit match), which stores eight bytes at once: the output
// has eight bytes of slack.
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

// Code lengths of at most `maxLength` bits for the `count` symbols with frequencies `freq` (none
// for a frequency of 0): a complete prefix code with at least two codes, which zlib's inflate
// requires. Huffman's tree, its levels limited as libdeflate does, then the shortest codes to the
// most frequent symbols.
void BuildLengths(const uint32_t* freq, unsigned count, unsigned maxLength, uint8_t* lengths) {
    std::fill(lengths, lengths + count, uint8_t(0));
    uint64_t leaves[kLitLenSymbols];   // frequency << 9 | symbol: sorts by frequency, then symbol
    unsigned used = 0;
    for (unsigned symbol = 0; symbol < count; symbol++) {
        if (freq[symbol] != 0) leaves[used++] = (uint64_t)freq[symbol] << 9 | symbol;
    }
    if (used < 2) {
        const unsigned first = used == 1 ? (unsigned)(leaves[0] & 511) : 0;
        lengths[first] = 1;
        lengths[first == 0 ? 1 : 0] = 1;
        return;
    }
    std::sort(leaves, leaves + used);

    // Two queues: the leaves in order, and the inner nodes, which are made in order of weight.
    uint64_t weight[2 * kLitLenSymbols];
    uint16_t parent[2 * kLitLenSymbols];
    for (unsigned leaf = 0; leaf < used; leaf++) weight[leaf] = leaves[leaf] >> 9;
    unsigned nextLeaf = 0;
    unsigned nextInner = used;
    unsigned made = used;
    const auto take = [&]() {
        if (nextLeaf < used && (nextInner == made || weight[nextLeaf] <= weight[nextInner])) return nextLeaf++;
        return nextInner++;
    };
    while (made < 2 * used - 1) {
        const unsigned first = take();
        const unsigned second = take();
        weight[made] = weight[first] + weight[second];
        parent[first] = parent[second] = (uint16_t)made;
        made++;
    }
    // Codes per length: two leaves under the root, then each inner node, parents first, turns
    // one leaf of its level into two of the next. Inner nodes come out of the queue deepest
    // first, so one at the limit or below takes the deepest leaf left above the limit instead:
    // every step keeps the code complete.
    unsigned lengthCount[16] = {};
    lengthCount[1] = 2;
    uint16_t depth[2 * kLitLenSymbols];
    depth[made - 1] = 0;
    for (unsigned node = made - 1; node-- > used;) {
        unsigned bits = depth[parent[node]] + 1u;
        depth[node] = (uint16_t)bits;
        if (bits >= maxLength) {
            bits = maxLength;
            do bits--; while (lengthCount[bits] == 0);
        }
        lengthCount[bits]--;
        lengthCount[bits + 1] += 2;
    }
    unsigned leaf = 0;
    for (unsigned bits = maxLength; bits >= 1; bits--) {
        for (unsigned k = lengthCount[bits]; k > 0; k--) lengths[leaves[leaf++] & 511] = (uint8_t)bits;
    }
}

// Canonical codes (RFC 1951 3.2.2) for `lengths`, bit-reversed for the least-significant-first
// writer.
void CanonicalCodes(const uint8_t* lengths, unsigned count, uint16_t* codes) {
    unsigned lengthCount[16] = {};
    for (unsigned symbol = 0; symbol < count; symbol++) lengthCount[lengths[symbol]]++;
    lengthCount[0] = 0;
    unsigned next[16] = {};
    unsigned code = 0;
    for (unsigned bits = 1; bits < 16; bits++) {
        code = (code + lengthCount[bits - 1]) << 1;
        next[bits] = code;
    }
    for (unsigned symbol = 0; symbol < count; symbol++) {
        const unsigned bits = lengths[symbol];
        if (bits == 0) continue;
        const unsigned value = next[bits]++;
        const unsigned reversed = (unsigned)kReversedByte[value & 0xFF] << 8 | kReversedByte[value >> 8];
        codes[symbol] = (uint16_t)(reversed >> (16 - bits));
    }
}

struct Code {
    uint8_t litLength[kLitLenSymbols];
    uint16_t litCode[kLitLenSymbols];
    uint8_t distanceLength[kDistanceSymbols];
    uint16_t distanceCode[kDistanceSymbols];
};

// The fixed code of RFC 1951 3.2.6.
const Code& FixedCode() {
    static const Code code = [] {
        Code fixed{};
        for (unsigned symbol = 0; symbol < kLitLenSymbols; symbol++) {
            fixed.litLength[symbol] = symbol < 144 ? 8 : symbol < 256 ? 9 : symbol < 280 ? 7 : 8;
        }
        std::fill(fixed.distanceLength, fixed.distanceLength + kDistanceSymbols, uint8_t(5));
        // The canonical codes of the full 288-symbol alphabet: 286 and 287 only fix the numbering.
        uint8_t lengths[288];
        std::copy(fixed.litLength, fixed.litLength + kLitLenSymbols, lengths);
        lengths[286] = lengths[287] = 8;
        uint16_t codes[288];
        CanonicalCodes(lengths, 288, codes);
        std::copy(codes, codes + kLitLenSymbols, fixed.litCode);
        CanonicalCodes(fixed.distanceLength, kDistanceSymbols, fixed.distanceCode);
        return fixed;
    }();
    return code;
}

void EmitTokens(BitWriter& target, const uint32_t* tokens, size_t count, const Code& code) {
    // A local copy: stores through `out` could alias the caller's writer, which would then be
    // reloaded from memory for every token.
    BitWriter writer = target;
    size_t index = 0;
    while (index < count) {
        const uint32_t token = tokens[index++];
        if (token < 256) {
            // Up to three literals a flush: 45 bits at most with the 7 left over.
            writer.Put(code.litCode[token], code.litLength[token]);
            if (index < count && tokens[index] < 256) {
                writer.Put(code.litCode[tokens[index]], code.litLength[tokens[index]]);
                if (++index < count && tokens[index] < 256) {
                    writer.Put(code.litCode[tokens[index]], code.litLength[tokens[index]]);
                    index++;
                }
            }
        } else {
            const unsigned length = (token >> 16) & 0x1FF;
            const unsigned lengthSymbol = kLengthSymbol[length];
            writer.Put(code.litCode[257 + lengthSymbol], code.litLength[257 + lengthSymbol]);
            writer.Put(length - kLengthBase[lengthSymbol], kLengthExtra[lengthSymbol]);
            const uint32_t distanceLessOne = token & 0xFFFF;
            const unsigned distanceSymbol = token >> 25;   // the matcher's, counted in its frequencies
            writer.Put(code.distanceCode[distanceSymbol], code.distanceLength[distanceSymbol]);
            writer.Put(distanceLessOne + 1 - kDistanceBase[distanceSymbol], kDistanceExtra[distanceSymbol]);
        }
        writer.Flush();
    }
    writer.Put(code.litCode[256], code.litLength[256]);
    writer.Flush();
    target = writer;
}

// One block of `size` input bytes at `data`, parsed into `tokens`: stored, fixed or dynamic,
// whichever takes the fewest bits (on a tie in that order).
void EmitBlock(BitWriter& writer, const uint8_t* data, size_t size, const uint32_t* tokens, size_t count,
    const uint32_t* litFreq, const uint32_t* distanceFreq, bool final) {
    uint64_t extraBits = 0;   // the same for the fixed and the dynamic code
    for (unsigned symbol = 0; symbol < 29; symbol++) extraBits += (uint64_t)litFreq[257 + symbol] * kLengthExtra[symbol];
    for (unsigned symbol = 0; symbol < kDistanceSymbols; symbol++) {
        extraBits += (uint64_t)distanceFreq[symbol] * kDistanceExtra[symbol];
    }

    const Code& fixed = FixedCode();
    uint64_t fixedBits = 3 + extraBits;
    for (unsigned symbol = 0; symbol < kLitLenSymbols; symbol++) fixedBits += (uint64_t)litFreq[symbol] * fixed.litLength[symbol];
    for (unsigned symbol = 0; symbol < kDistanceSymbols; symbol++) fixedBits += (uint64_t)distanceFreq[symbol] * 5;

    Code dynamic;
    BuildLengths(litFreq, kLitLenSymbols, 15, dynamic.litLength);
    BuildLengths(distanceFreq, kDistanceSymbols, 15, dynamic.distanceLength);
    unsigned litCount = kLitLenSymbols;
    while (litCount > 257 && dynamic.litLength[litCount - 1] == 0) litCount--;
    unsigned distanceCount = kDistanceSymbols;
    while (distanceCount > 1 && dynamic.distanceLength[distanceCount - 1] == 0) distanceCount--;
    // Both length lists as one sequence, run-length coded with symbols 16, 17 and 18.
    uint8_t lengths[kLitLenSymbols + kDistanceSymbols];
    std::copy(dynamic.litLength, dynamic.litLength + litCount, lengths);
    std::copy(dynamic.distanceLength, dynamic.distanceLength + distanceCount, lengths + litCount);
    const unsigned lengthTotal = litCount + distanceCount;
    uint8_t items[kLitLenSymbols + kDistanceSymbols];
    uint8_t itemExtra[kLitLenSymbols + kDistanceSymbols];
    unsigned itemCount = 0;
    uint32_t precodeFreq[kPrecodeSymbols] = {};
    const auto item = [&](unsigned symbol, unsigned extra) {
        items[itemCount] = (uint8_t)symbol;
        itemExtra[itemCount++] = (uint8_t)extra;
        precodeFreq[symbol]++;
    };
    for (unsigned at = 0; at < lengthTotal;) {
        const uint8_t value = lengths[at];
        unsigned run = 1;
        while (at + run < lengthTotal && lengths[at + run] == value) run++;
        at += run;
        if (value == 0) {
            while (run >= 11) {
                const unsigned take = std::min(run, 138u);
                item(18, take - 11);
                run -= take;
            }
            if (run >= 3) {
                item(17, run - 3);
                run = 0;
            }
            while (run-- > 0) item(0, 0);
        } else {
            item(value, 0);
            run--;
            while (run >= 3) {
                const unsigned take = std::min(run, 6u);
                item(16, take - 3);
                run -= take;
            }
            while (run-- > 0) item(value, 0);
        }
    }
    uint8_t precodeLength[kPrecodeSymbols];
    uint16_t precodeCode[kPrecodeSymbols];
    BuildLengths(precodeFreq, kPrecodeSymbols, 7, precodeLength);
    unsigned precodeCount = kPrecodeSymbols;
    while (precodeCount > 4 && precodeLength[kPrecodeOrder[precodeCount - 1]] == 0) precodeCount--;
    uint64_t dynamicBits = 3 + 5 + 5 + 4 + 3 * (uint64_t)precodeCount + extraBits;
    for (unsigned index = 0; index < itemCount; index++) {
        dynamicBits += precodeLength[items[index]] + kPrecodeExtra[items[index]];
    }
    for (unsigned symbol = 0; symbol < kLitLenSymbols; symbol++) dynamicBits += (uint64_t)litFreq[symbol] * dynamic.litLength[symbol];
    for (unsigned symbol = 0; symbol < kDistanceSymbols; symbol++) {
        dynamicBits += (uint64_t)distanceFreq[symbol] * dynamic.distanceLength[symbol];
    }

    const unsigned pad = (8 - ((writer.count + 3) & 7)) & 7;
    const uint64_t storedBits = 3 + pad + 32 + 8 * (uint64_t)size;

    if (storedBits <= fixedBits && storedBits <= dynamicBits) {
        writer.Put(final ? 1 : 0, 3);
        writer.Put(0, pad);
        writer.Put(size, 16);
        writer.Put(~size & 0xFFFF, 16);
        writer.Flush();
        memcpy(writer.out, data, size);
        writer.out += size;
        return;
    }
    if (fixedBits <= dynamicBits) {
        writer.Put((final ? 1 : 0) | 1 << 1, 3);
        EmitTokens(writer, tokens, count, fixed);
        return;
    }
    CanonicalCodes(dynamic.litLength, kLitLenSymbols, dynamic.litCode);
    CanonicalCodes(dynamic.distanceLength, kDistanceSymbols, dynamic.distanceCode);
    CanonicalCodes(precodeLength, kPrecodeSymbols, precodeCode);
    writer.Put((final ? 1 : 0) | 2 << 1, 3);
    writer.Put(litCount - 257, 5);
    writer.Put(distanceCount - 1, 5);
    writer.Put(precodeCount - 4, 4);
    writer.Flush();
    for (unsigned index = 0; index < precodeCount; index++) {
        writer.Put(precodeLength[kPrecodeOrder[index]], 3);
        if (index % 8 == 7) writer.Flush();
    }
    writer.Flush();
    for (unsigned index = 0; index < itemCount; index++) {
        const unsigned symbol = items[index];
        writer.Put(precodeCode[symbol], precodeLength[symbol]);
        writer.Put(itemExtra[index], kPrecodeExtra[symbol]);
        writer.Flush();
    }
    EmitTokens(writer, tokens, count, dynamic);
}

#if RAYOMD_FLATE_AVX2
// The sums of the SSE2 loop in Adler32, 32 bytes a step in one register: maddubs weighs the
// bytes 32 down to 1 into 16-bit pairs (at most 16,065), madd adds the pairs. 173 steps keep
// every lane within 32 bits; the lanes are added in 64. 2.5 times as fast as SSE2 (2026-10-13).
RAYOMD_FLATE_AVX2_FUNCTION uint32_t Adler32Avx2(const uint8_t* data, size_t size, uint32_t adler) {
    uint64_t a = adler & 0xffff;
    uint64_t b = adler >> 16;
    const __m256i weights = _mm256_setr_epi8(32, 31, 30, 29, 28, 27, 26, 25, 24, 23, 22, 21, 20, 19, 18, 17, 16, 15,
        14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1);
    const __m256i ones = _mm256_set1_epi16(1);
    const __m256i zero = _mm256_setzero_si256();
    while (size >= 32) {
        const size_t steps = std::min<size_t>(size / 32, 173);
        __m256i bytes = zero;
        __m256i earlier = zero;
        __m256i weighted = zero;
        for (size_t step = 0; step < steps; step++, data += 32) {
            const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data));
            earlier = _mm256_add_epi32(earlier, bytes);
            bytes = _mm256_add_epi32(bytes, _mm256_sad_epu8(v, zero));
            weighted = _mm256_add_epi32(weighted, _mm256_madd_epi16(_mm256_maddubs_epi16(v, weights), ones));
        }
        alignas(32) uint32_t lanes[24];
        _mm256_store_si256(reinterpret_cast<__m256i*>(lanes), bytes);
        _mm256_store_si256(reinterpret_cast<__m256i*>(lanes + 8), earlier);
        _mm256_store_si256(reinterpret_cast<__m256i*>(lanes + 16), weighted);
        uint64_t sums[3] = {};
        for (unsigned lane = 0; lane < 24; lane++) sums[lane / 8] += lanes[lane];
        const size_t chunk = steps * 32;
        b = (b + chunk * a + 32 * sums[1] + sums[2]) % 65521;
        a = (a + sums[0]) % 65521;
        size -= chunk;
    }
    return (uint32_t)(b << 16 | a);
}
#endif

} // namespace

uint32_t Adler32(const uint8_t* data, size_t size, uint32_t adler) {
#if RAYOMD_FLATE_AVX2
    static const bool avx2 = RayoMd::Cpu::HasAvx2();
    if (avx2 && size >= 32) {
        adler = Adler32Avx2(data, size & ~size_t(31), adler);
        data += size & ~size_t(31);
        size &= 31;
    }
#endif
    uint32_t a = adler & 0xffff;
    uint32_t b = adler >> 16;
#ifdef RAYOMD_FLATE_SSE2
    // 32 bytes a step, as libdeflate does: a takes the byte sums, b the earlier steps' sums of a
    // times 32 plus every byte times its distance from the step's end. 4096 bytes keep the 16-bit
    // byte counters within the signed multiply and b's lanes within 32 bits.
    const __m128i zero = _mm_setzero_si128();
    const __m128i weightsA = _mm_setr_epi16(32, 31, 30, 29, 28, 27, 26, 25);
    const __m128i weightsB = _mm_setr_epi16(24, 23, 22, 21, 20, 19, 18, 17);
    const __m128i weightsC = _mm_setr_epi16(16, 15, 14, 13, 12, 11, 10, 9);
    const __m128i weightsD = _mm_setr_epi16(8, 7, 6, 5, 4, 3, 2, 1);
    while (size >= 32) {
        const size_t chunk = std::min<size_t>(size, 4096) & ~size_t(31);
        __m128i sumA = zero;
        __m128i sumB = zero;
        __m128i sumC = zero;
        __m128i sumD = zero;
        __m128i bytes = zero;
        __m128i earlier = zero;
        for (size_t at = 0; at < chunk; at += 32) {
            const __m128i low = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + at));
            const __m128i high = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + at + 16));
            earlier = _mm_add_epi32(earlier, bytes);
            bytes = _mm_add_epi32(bytes, _mm_add_epi32(_mm_sad_epu8(low, zero), _mm_sad_epu8(high, zero)));
            sumA = _mm_add_epi16(sumA, _mm_unpacklo_epi8(low, zero));
            sumB = _mm_add_epi16(sumB, _mm_unpackhi_epi8(low, zero));
            sumC = _mm_add_epi16(sumC, _mm_unpacklo_epi8(high, zero));
            sumD = _mm_add_epi16(sumD, _mm_unpackhi_epi8(high, zero));
        }
        __m128i weighted = _mm_slli_epi32(earlier, 5);
        weighted = _mm_add_epi32(weighted, _mm_madd_epi16(sumA, weightsA));
        weighted = _mm_add_epi32(weighted, _mm_madd_epi16(sumB, weightsB));
        weighted = _mm_add_epi32(weighted, _mm_madd_epi16(sumC, weightsC));
        weighted = _mm_add_epi32(weighted, _mm_madd_epi16(sumD, weightsD));
        alignas(16) uint32_t lanes[8];
        _mm_store_si128(reinterpret_cast<__m128i*>(lanes), bytes);
        _mm_store_si128(reinterpret_cast<__m128i*>(lanes + 4), weighted);
        const uint64_t byteSum = (uint64_t)lanes[0] + lanes[1] + lanes[2] + lanes[3];
        const uint64_t weightedSum = (uint64_t)lanes[4] + lanes[5] + lanes[6] + lanes[7];
        b = (uint32_t)((b + chunk * a + weightedSum) % 65521);
        a = (uint32_t)((a + byteSum) % 65521);
        data += chunk;
        size -= chunk;
    }
#endif
    while (size > 0) {
        size_t chunk = std::min<size_t>(size, 5552);   // the most bytes before b can overflow
        size -= chunk;
        for (; chunk >= 8; chunk -= 8, data += 8) {
            a += data[0]; b += a; a += data[1]; b += a; a += data[2]; b += a; a += data[3]; b += a;
            a += data[4]; b += a; a += data[5]; b += a; a += data[6]; b += a; a += data[7]; b += a;
        }
        for (; chunk > 0; chunk--) {
            a += *data++;
            b += a;
        }
        a %= 65521;
        b %= 65521;
    }
    return b << 16 | a;
}

void HashTables::Reset() {
    std::free(entries);
    // As operator new would: the new-handler while calloc fails, without one the end of the
    // process, as on the bad_alloc nothing catches.
    while ((entries = static_cast<uint32_t*>(std::calloc(kLongEntries + kShortEntries, sizeof(uint32_t)))) == nullptr) {
        const std::new_handler handler = std::get_new_handler();
        if (!handler) std::abort();
        handler();
    }
    touchedBits = 0;
}

void HashTables::Touch(unsigned bits) {
    if (bits <= touchedBits) return;
    // 2^bits buckets of two, and 2^(bits - 1) short slots.
    const size_t longFrom = touchedBits == 0 ? 0 : size_t(2) << touchedBits;
    const size_t shortFrom = touchedBits == 0 ? 0 : size_t(1) << (touchedBits - 1);
    std::memset(Long() + longFrom, 0, ((size_t(2) << bits) - longFrom) * sizeof(uint32_t));
    std::memset(Short() + shortFrom, 0, ((size_t(1) << (bits - 1)) - shortFrom) * sizeof(uint32_t));
    touchedBits = bits;
}

namespace {

// Tables sized to `size` input bytes, 2^bits buckets of two, so a small stream touches little of
// them. The tables are kept from call to call. Their positions count from scratch.base, which
// each call moves a window past the end of its input, so no entry of an earlier call is ever
// within reach: they are cleared only when the count would overflow. Returns the call's base.
uint32_t PrepareTables(size_t size, Scratch& scratch, unsigned& bits) {
    bits = 10;
    while (bits < 15 && (size_t(1) << bits) < size) bits++;
    if (scratch.tables.empty() || scratch.base > kBaseLimit) {
        scratch.tables.Reset();
        scratch.base = kWindow + 1;
    }
    scratch.tables.Touch(bits);
    const uint32_t base = scratch.base;
    scratch.base += (uint32_t)size + kWindow;
    const size_t tokenRoom = std::min(size, kBlockStart);
    if (scratch.tokenRoom < tokenRoom) {
        scratch.tokens.reset(new uint32_t[tokenRoom]);   // not cleared: a block writes the tokens it reads
        scratch.tokenRoom = tokenRoom;
    }
    return base;
}

void PutAdler(uint8_t* tail, uint32_t adler) {
    tail[0] = (uint8_t)(adler >> 24);
    tail[1] = (uint8_t)(adler >> 16);
    tail[2] = (uint8_t)(adler >> 8);
    tail[3] = (uint8_t)adler;
}

// The blocks of in[0, size) from `at` on, until one ends at or past `until`: each its matches, then
// EmitBlock, with the tables PrepareTables gave `base` and `bits`. Returns where the next block
// starts. `size` is the input's, or (DeflateStream, one block) as many of its bytes as came, at
// least kBlockStart + kBlockLookahead past `at`: the block reads nothing past them then, and every
// test against `size` (the block's end, the bytes left to match or to hash, the final block) comes
// out as against the whole input's. Inlined into each caller with the loop over blocks inside, as
// ZlibCompress had it: a block a call out of line took 1.2 % more instructions there.
RAYOMD_HOT_INLINE size_t CompressBlocks(const Scratch& scratch, uint32_t base, unsigned bits, const uint8_t* in,
    size_t size, size_t at, size_t until, BitWriter& writer) {
    uint32_t* const longTable = scratch.tables.Long();
    uint32_t* const shortTable = scratch.tables.Short();
    uint32_t* const tokens = scratch.tokens.get();
    const unsigned longShift = 64 - bits;
    const unsigned shortShift = 33 - bits;
    const auto insert = [&](size_t position, uint64_t sequence) {
        uint32_t* const bucket = longTable + 2 * (size_t)((sequence * kLongMultiplier) >> longShift);
        bucket[1] = bucket[0];
        bucket[0] = base + (uint32_t)position;
        shortTable[((uint32_t)sequence * kShortMultiplier) >> shortShift] = base + (uint32_t)position;
    };

    do {
        const size_t blockStart = at;
        const size_t limit = std::min(size, blockStart + kBlockStart);
        uint32_t litFreq[kLitLenSymbols] = {};
        uint32_t distanceFreq[kDistanceSymbols] = {};
        size_t count = 0;
        size_t literals = 0;   // since the last match
        while (at < limit) {
            if (at + 8 > size) {
                tokens[count++] = in[at];
                litFreq[in[at++]]++;
                continue;
            }
            const uint64_t sequence = Load64(in + at);
            uint32_t* const bucket = longTable + 2 * (size_t)((sequence * kLongMultiplier) >> longShift);
            uint32_t* const slot = shortTable + (((uint32_t)sequence * kShortMultiplier) >> shortShift);
            const uint32_t first = bucket[0];
            const uint32_t second = bucket[1];
            const uint32_t recent = *slot;
            const uint32_t here = base + (uint32_t)at;
            bucket[1] = first;
            bucket[0] = here;
            *slot = here;

            const uint32_t limitLength = (uint32_t)std::min<size_t>(kMaxMatch, size - at);
            uint32_t best = 0;
            uint32_t bestDistance = 0;
            if (here - first - 1 < kWindow) {
                best = MatchLength(in + (first - base), in + at, limitLength);
                bestDistance = here - first;
            }
            // A candidate can beat `best` only if it matches the byte at `best` too (zlib's
            // scan_end test): one byte rules most of them out before a comparison.
            if (here - second - 1 < kWindow && best < limitLength && in[second - base + best] == in[at + best]) {
                const uint32_t length = MatchLength(in + (second - base), in + at, limitLength);
                if (length > best) {
                    best = length;
                    bestDistance = here - second;
                }
            }
            if (best < 8 && here - recent - 1 < kWindow && in[recent - base + best] == in[at + best]) {
                const uint32_t length = MatchLength(in + (recent - base), in + at, limitLength);
                if (length > best) {
                    best = length;
                    bestDistance = here - recent;
                }
            }
            if (best >= kMinMatch) {
                const unsigned distanceSymbol = DistanceSymbol(bestDistance - 1);
                tokens[count++] = distanceSymbol << 25 | best << 16 | (bestDistance - 1);
                litFreq[257 + kLengthSymbol[best]]++;
                distanceFreq[distanceSymbol]++;
                const size_t end = at + best;
                const size_t insertEnd = std::min(end, size - 7);   // a position needs 8 bytes to hash
                if (best <= kInsertAll) {
                    for (size_t inside = at + 1; inside < insertEnd; inside++) insert(inside, Load64(in + inside));
                } else {
                    const size_t headEnd = std::min(at + 1 + kInsertEdge, insertEnd);
                    for (size_t inside = at + 1; inside < headEnd; inside++) insert(inside, Load64(in + inside));
                    for (size_t inside = std::max(headEnd, end - kInsertEdge); inside < insertEnd; inside++) {
                        insert(inside, Load64(in + inside));
                    }
                }
                at = end;
                literals = 0;
            } else {
                tokens[count++] = in[at];
                litFreq[in[at++]]++;
                for (size_t skip = ++literals >> kSkipShift; skip > 0 && at < limit; skip--) {
                    tokens[count++] = in[at];
                    litFreq[in[at++]]++;
                }
            }
        }
        litFreq[256] = 1;   // end of block
        EmitBlock(writer, in + blockStart, at - blockStart, tokens, count, litFreq, distanceFreq, at >= size);
    } while (at < until);
    return at;
}

// What a block reads past its limit: a match of kMaxMatch from the limit's last byte, and the
// eight bytes a position's hash takes.
constexpr size_t kBlockLookahead = kMaxMatch + 8;

// The most a block writes: a stored block of 65535 bytes, its header and pending bits, and the
// writer's eight bytes of slack.
constexpr size_t kBlockOutputBound = 65535 + 6 + 8;

} // namespace

size_t ZlibCompress(std::string_view input, uint8_t* out, Scratch& scratch) {
    const uint8_t* const in = reinterpret_cast<const uint8_t*>(input.data());
    const size_t size = input.size();
    out[0] = 0x78;   // deflate, 32 KB window
    out[1] = 0x5E;   // FLEVEL 1, and (0x785E % 31) == 0
    BitWriter writer{ out + 2 };

    unsigned bits = 10;
    const uint32_t base = PrepareTables(size, scratch, bits);
    CompressBlocks(scratch, base, bits, in, size, 0, size, writer);

    if (writer.count > 0) {
        writer.Put(0, 8 - writer.count);
        writer.Flush();
    }
    PutAdler(writer.out, Adler32(in, size));
    return (size_t)(writer.out + 4 - out);
}

size_t DeflateStream::Take(const uint8_t* in, size_t available) {
    if (available >= at_ + kBlockStart + kBlockLookahead) {
        // The first block: more than 2^14 bytes came, so the tables have 2^15 buckets whatever
        // the whole size.
        if (!started_) {
            base_ = PrepareTables(available, scratch_, bits_);
            prepared_ = available;
            started_ = true;
        }
        Extend(available);
        Block(in, available);
    }
    return at_ + kBlockStart + kBlockLookahead;
}

void DeflateStream::Finish(const uint8_t* in, size_t size) {
    if (!started_) {
        base_ = PrepareTables(size, scratch_, bits_);
        prepared_ = size;
        started_ = true;
    }
    Extend(size);
    do Block(in, size);
    while (at_ < size);
    uint8_t* const begin = reinterpret_cast<uint8_t*>(&out_[0]);
    BitWriter writer{ begin + outSize_, bitBuffer_, bitCount_ };
    if (writer.count > 0) {
        writer.Put(0, 8 - writer.count);
        writer.Flush();
    }
    outSize_ = (size_t)(writer.out - begin);
}

// The next input's positions start a window past every one this input puts into the tables: before
// each block, as a stream may be left before Finish (a cancelled build's).
void DeflateStream::Extend(size_t size) {
    if (size <= prepared_) return;
    scratch_.base += (uint32_t)(size - prepared_);
    prepared_ = size;
}

void DeflateStream::Block(const uint8_t* in, size_t size) {
    if (out_.size() < outSize_ + kBlockOutputBound) {
        ResizeForOverwrite(out_, std::max(2 * out_.size(), outSize_ + kBlockOutputBound));   // the blocks write it
    }
    uint8_t* const begin = reinterpret_cast<uint8_t*>(&out_[0]);
    BitWriter writer{ begin + outSize_, bitBuffer_, bitCount_ };
    at_ = CompressBlocks(scratch_, base_, bits_, in, size, at_, 0, writer);   // one block
    outSize_ = (size_t)(writer.out - begin);
    bitBuffer_ = writer.buffer;
    bitCount_ = writer.count;
}

namespace {

// --fast-images: one candidate a position, and incompressible data skipped twice as soon.
constexpr unsigned kFastSkipShift = 4;

template <bool kFast>
size_t DeflateImageSegmentImpl(const uint8_t* data, size_t history, size_t size, bool last, uint8_t* out,
    Scratch& scratch, const InputProgress* progress) {
    // Waits until another thread has written the first `needed` bytes from data; false when it gives up.
    const auto await = [&](size_t needed) {
        if (!progress) return true;
        for (;;) {
            const size_t written = progress->written->load(std::memory_order_acquire);
            if (written == InputProgress::kAbandoned) return false;
            if (written >= progress->offset + needed) return true;
            std::this_thread::yield();
        }
    };
    // Positions count from data: the history first, then the segment, which ends at `end`.
    const uint8_t* const in = data;
    const size_t end = history + size;
    BitWriter writer{ out };
    unsigned bits = 10;
    const uint32_t base = PrepareTables(end, scratch, bits);
    uint32_t* const longTable = scratch.tables.Long();
    uint32_t* const tokens = scratch.tokens.get();
    const unsigned longShift = 64 - bits;
    const auto insert = [&](size_t at, uint64_t sequence) {
        uint32_t* const bucket = longTable + 2 * (size_t)((sequence * kLongMultiplier) >> longShift);
        if constexpr (!kFast) bucket[1] = bucket[0];
        bucket[0] = base + (uint32_t)at;
    };
    if (!await(std::min(end, history + 8))) return 0;
    for (size_t at = 0; at < history && at + 8 <= end; at++) insert(at, Load64(in + at));

    size_t at = history;
    do {
        const size_t blockStart = at;
        const size_t limit = std::min(end, blockStart + kBlockStart);
        // A block reads up to a longest match past its last token, and 8 bytes to hash it.
        if (!await(std::min(end, limit + kMaxMatch + 8))) return 0;
        uint32_t litFreq[kLitLenSymbols] = {};
        uint32_t distanceFreq[kDistanceSymbols] = {};
        size_t count = 0;
        size_t literals = 0;   // since the last match
        while (at < limit) {
            if (at + 8 > end) {
                tokens[count++] = in[at];
                litFreq[in[at++]]++;
                continue;
            }
            const uint64_t sequence = Load64(in + at);
            uint32_t* const bucket = longTable + 2 * (size_t)((sequence * kLongMultiplier) >> longShift);
            const uint32_t first = bucket[0];
            // Fast mode never reads or writes bucket[1]: what it holds is from a stream a window or
            // more back (PrepareTables), which the other mode never matches.
            const uint32_t second = kFast ? 0 : bucket[1];
            const uint32_t here = base + (uint32_t)at;
            if constexpr (!kFast) bucket[1] = first;
            bucket[0] = here;

            // A match never runs past the segment, so the next one starts where this one ends.
            const uint32_t limitLength = (uint32_t)std::min<size_t>(kMaxMatch, end - at);
            uint32_t best = 0;
            uint32_t bestDistance = 0;
            if (here - first - 1 < kWindow) {
                best = RowMatchLength(in + (first - base), in + at, limitLength);
                bestDistance = here - first;
            }
            if (!kFast && here - second - 1 < kWindow) {
                const uint32_t length = RowMatchLength(in + (second - base), in + at, limitLength);
                if (length > best) {
                    best = length;
                    bestDistance = here - second;
                }
            }
            if (best >= kMinMatch) {
                const unsigned distanceSymbol = DistanceSymbol(bestDistance - 1);
                tokens[count++] = distanceSymbol << 25 | best << 16 | (bestDistance - 1);
                litFreq[257 + kLengthSymbol[best]]++;
                distanceFreq[distanceSymbol]++;
                const size_t matchEnd = at + best;
                const size_t insertEnd = std::min(matchEnd, end - 7);   // a position needs 8 bytes to hash
                if (best <= kInsertAll) {
                    for (size_t inside = at + 1; inside < insertEnd; inside++) insert(inside, Load64(in + inside));
                } else {
                    const size_t headEnd = std::min(at + 1 + kInsertEdge, insertEnd);
                    for (size_t inside = at + 1; inside < headEnd; inside++) insert(inside, Load64(in + inside));
                    for (size_t inside = std::max(headEnd, matchEnd - kInsertEdge); inside < insertEnd; inside++) {
                        insert(inside, Load64(in + inside));
                    }
                }
                at = matchEnd;
                literals = 0;
            } else {
                tokens[count++] = in[at];
                litFreq[in[at++]]++;
                constexpr unsigned skipShift = kFast ? kFastSkipShift : kSkipShift;
                for (size_t skip = ++literals >> skipShift; skip > 0 && at < limit; skip--) {
                    tokens[count++] = in[at];
                    litFreq[in[at++]]++;
                }
            }
        }
        litFreq[256] = 1;   // end of block
        EmitBlock(writer, in + blockStart, at - blockStart, tokens, count, litFreq, distanceFreq, last && at >= end);
    } while (at < end);

    if (!last) {   // an empty stored block, BFINAL 0: the segment ends on a byte
        writer.Put(0, 3);
        writer.Put(0, (8 - (writer.count & 7)) & 7);
        writer.Put(0xFFFF0000u, 32);   // LEN 0, NLEN 0xFFFF
    } else if (writer.count > 0) {
        writer.Put(0, 8 - writer.count);
    }
    writer.Flush();
    return (size_t)(writer.out - out);
}

} // namespace

size_t DeflateImageSegment(const uint8_t* data, size_t history, size_t size, bool last, uint8_t* out,
    Scratch& scratch, const InputProgress* progress, bool fast) {
    return fast ? DeflateImageSegmentImpl<true>(data, history, size, last, out, scratch, progress)
                : DeflateImageSegmentImpl<false>(data, history, size, last, out, scratch, progress);
}

size_t ZlibCompressImage(std::string_view input, uint8_t* out, Scratch& scratch, bool fast) {
    const uint8_t* const in = reinterpret_cast<const uint8_t*>(input.data());
    const size_t size = input.size();
    out[0] = 0x78;
    out[1] = 0x5E;
    uint8_t* at = out + 2;
    size_t start = 0;
    do {
        const size_t segment = ImageSegmentSize(size - start);
        const size_t history = std::min(start, kImageSegmentHistory);
        at += DeflateImageSegment(in + start - history, history, segment, start + segment == size, at, scratch, nullptr,
            fast);
        start += segment;
    } while (start < size);
    PutAdler(at, Adler32(in, size));
    return (size_t)(at + 4 - out);
}

// ---- SparseDeflater -----------------------------------------------------------------------------
namespace {

constexpr size_t kSparseTokens = kBlockStart;   // of a block
constexpr size_t kSparseWindow = kWindow + SparseDeflater::kMaxPiece + kWindow;

// How many zeros `bytes` starts with, at most `size`.
inline size_t LeadingZeros(const uint8_t* bytes, size_t size) {
    size_t at = 0;
#if RAYOMD_FLATE_SSE2 && (defined(__GNUC__) || defined(__clang__))
    for (; at + 16 <= size; at += 16) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes + at));
        const unsigned other = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(v, _mm_setzero_si128())) ^ 0xFFFFu;
        if (other != 0) return at + (unsigned)__builtin_ctz(other);
    }
#endif
    while (at < size && bytes[at] == 0) at++;
    return at;
}

} // namespace

SparseDeflater::SparseDeflater(Scratch& scratch, std::string& out, unsigned step) : scratch_(scratch), out_(out), step_(step) {
    unsigned bits = 0;
    // Positions start again only here, where nothing is in reach yet: within a stream that would lose
    // matches, and which stream it is depends on what the thread wrote before.
    if (scratch.base > kBaseLimit - kMaxBytes) scratch.base = kBaseLimit + 1;
    PrepareTables(kBlockStart, scratch, bits);
    if (!scratch.window) scratch.window.reset(new uint8_t[kSparseWindow]);
    window_ = scratch.window.get();
    base_ = scratch.base;
    out_ += '\x78';
    out_ += '\x5E';
}

inline void SparseDeflater::Literal(uint8_t value) {
    scratch_.tokens[count_++] = value;
    litFreq_[value]++;
}

inline void SparseDeflater::Match(uint32_t length, uint32_t distance) {
    const unsigned symbol = DistanceSymbol(distance - 1);
    scratch_.tokens[count_++] = symbol << 25 | length << 16 | (distance - 1);
    litFreq_[257 + kLengthSymbol[length]]++;
    distanceFreq_[symbol]++;
}

// The tokens of `count` zeros: matches of the zero before them.
void SparseDeflater::ZeroTokens(size_t count) {
    if (count == 0) return;
    if (count_ + 8 > kSparseTokens) EndBlock(false);
    if (!zero_) {
        Literal(0);
        count--;
        zero_ = true;
    }
    for (; count >= kMaxMatch + 3 || count == kMaxMatch; count -= kMaxMatch) {
        if (count_ + 8 > kSparseTokens) EndBlock(false);
        Match(kMaxMatch, 1);
    }
    if (count > kMaxMatch) {   // two whose second is no shorter than a match may be
        Match(static_cast<uint32_t>(count - 3), 1);
        count = 3;
    }
    if (count >= 3) Match(static_cast<uint32_t>(count), 1);
    else while (count-- > 0) Literal(0);
}

void SparseDeflater::Byte(uint8_t value) {
    if (count_ + 4 > kSparseTokens) EndBlock(false);
    Literal(value);
    *Room(1) = value;
    at_++;
    zero_ = value == 0;
    adler_ = Adler32(&value, 1, adler_);
}

void SparseDeflater::Zeros(size_t count) {
    ZeroTokens(count);
    const uint64_t a = adler_ & 0xFFFF;
    adler_ = (uint32_t)(((adler_ >> 16) + count % 65521 * a) % 65521) << 16 | (uint32_t)a;
    if (count < kWindow) {
        std::memset(Room(count), 0, count);
        at_ += count;
    } else {   // nothing before them is in reach any more
        base_ += (uint32_t)(at_ + count);
        at_ = 0;
    }
}

void SparseDeflater::Rows(size_t rows, uint8_t first, size_t zeros) {
    const size_t total = rows * (zeros + 1);
    if (total < kWindow || total > kBaseLimit / 2) {
        for (; rows > 0; rows--) {
            Byte(first);
            Zeros(zeros);
        }
        return;
    }
    uint64_t a = adler_ & 0xFFFF, b = adler_ >> 16;
    for (; rows > 0; rows--) {
        if (count_ + 4 > kSparseTokens) EndBlock(false);
        Literal(first);
        zero_ = first == 0;
        ZeroTokens(zeros);
        a = (a + first) % 65521;
        b = (b + (zeros % 65521 + 1) * a) % 65521;
    }
    adler_ = (uint32_t)(b << 16 | a);
    base_ += (uint32_t)(at_ + total);
    at_ = 0;
}

uint8_t* SparseDeflater::Room(size_t count) {
    if (at_ + count > kSparseWindow) {
        const size_t moved = at_ - kWindow;
        std::memmove(window_, window_ + moved, kWindow);
        at_ = kWindow;
        base_ += (uint32_t)moved;
    }
    return window_ + at_;
}

void SparseDeflater::Take(size_t count) {
    if (count == 0) return;
    adler_ = Adler32(window_ + at_, count, adler_);
    Search(at_ + count);
    zero_ = window_[at_ - 1] == 0;
}

// The tokens of the window's bytes from at_ to `end`.
void SparseDeflater::Search(size_t end) {
    uint32_t* const table = scratch_.tables.Long();
    const uint8_t* const in = window_;
    const size_t step = step_;
    const auto bucketOf = [table](uint64_t sequence) { return table + 2 * (size_t)((sequence * kLongMultiplier) >> (64 - 15)); };
    size_t at = at_;
    size_t misses = 0;   // since the last match
    while (at + 8 <= end) {
        if (count_ + 2 * kMaxMatch > kSparseTokens) EndBlock(false);
        const uint64_t sequence = Load64(in + at);
        if (sequence == 0) {
            if (at > at_) zero_ = in[at - 1] == 0;
            size_t zeros = LeadingZeros(in + at, end - at);
            if (at + zeros < end) zeros -= zeros % step;
            ZeroTokens(zeros);
            at += zeros;
            misses = 0;
            continue;
        }
        uint32_t* const bucket = bucketOf(sequence);
        const uint32_t first = *bucket;
        const uint32_t here = base_ + (uint32_t)at;
        *bucket = here;
        uint32_t length = 0;
        if (here - first - 1 < kWindow && first >= base_) {
            length = RowMatchLength(in + (first - base_), in + at, (uint32_t)std::min<size_t>(kMaxMatch, end - at));
            if (at + length < end) length -= (uint32_t)(length % step);
        }
        if (length >= kMinMatch) {
            Match(length, here - first);
            const size_t next = at + length;
            for (size_t inside = at + step, hashed = std::min(next, end - 7); inside < hashed; inside += step) {
                *bucketOf(Load64(in + inside)) = base_ + (uint32_t)inside;
            }
            at = next;
            misses = 0;
        } else {
            // One literal of `step` bytes, and more the longer nothing matched.
            const size_t next = std::min({ end, at + step * (1 + (++misses >> kFastSkipShift)), at + kMaxMatch });
            while (at < next) Literal(in[at++]);
        }
    }
    if (count_ + 8 > kSparseTokens) EndBlock(false);
    while (at < end) Literal(in[at++]);
    at_ = end;
}

void SparseDeflater::EndBlock(bool last) {
    // A token takes at most 48 bits, a block's codes under 600 bytes; the writer's slack is 8.
    const size_t used = out_.size();
    ResizeForOverwrite(out_, used + count_ * 6 + 1024);
    BitWriter writer{ reinterpret_cast<uint8_t*>(&out_[used]), bits_, bitCount_ };
    litFreq_[256] = 1;   // end of block
    // No stored block: its bytes are not at hand, and what a page's rows hold is smaller coded.
    EmitBlock(writer, nullptr, size_t(1) << 31, scratch_.tokens.get(), count_, litFreq_, distanceFreq_, last);
    bits_ = writer.buffer;
    bitCount_ = writer.count;
    ResizeForOverwrite(out_, (size_t)(reinterpret_cast<char*>(writer.out) - out_.data()));
    count_ = 0;
    std::fill(std::begin(litFreq_), std::end(litFreq_), 0u);
    std::fill(std::begin(distanceFreq_), std::end(distanceFreq_), 0u);
}

void SparseDeflater::Finish() {
    EndBlock(true);
    if (bitCount_ > 0) out_ += static_cast<char>(bits_ & 0xFF);
    uint8_t tail[4];
    PutAdler(tail, adler_);
    out_.append(reinterpret_cast<const char*>(tail), 4);
    scratch_.base = base_ + (uint32_t)at_ + kWindow;   // past every position the tables hold
}

uint32_t Adler32Combine(uint32_t first, uint32_t second, size_t secondSize) {
    constexpr uint32_t kBase = 65521;
    const uint32_t remainder = (uint32_t)(secondSize % kBase);
    uint32_t a = first & 0xFFFF;
    uint32_t b = (uint32_t)(((uint64_t)remainder * a) % kBase);
    a += (second & 0xFFFF) + kBase - 1;
    b += (first >> 16) + (second >> 16) + kBase - remainder;
    if (a >= kBase) a -= kBase;
    if (a >= kBase) a -= kBase;
    if (b >= 2 * kBase) b -= 2 * kBase;
    if (b >= kBase) b -= kBase;
    return b << 16 | a;
}

} // namespace RayoMd::Flate
