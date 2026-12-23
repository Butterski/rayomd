// SPDX-License-Identifier: Apache-2.0

#include "flate_block.h"

#include <algorithm>
#include <array>

// BMI2's shifts take their count from any register and leave the flags alone: compiled for one function,
// the CPU asked once, so the build stays baseline x86-64.
#if RAYOMD_FLATE_SSE2 && (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
#include "../common/cpu_features.h"
#define RAYOMD_FLATE_BMI2 1
#endif

namespace RayoMd::Flate {
namespace {

constexpr unsigned kPrecodeSymbols = 19;
constexpr unsigned kLengthSymbols = 29;
constexpr uint16_t kLengthBase[kLengthSymbols] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67,
    83, 99, 115, 131, 163, 195, 227, 258 };
constexpr uint8_t kLengthExtra[kLengthSymbols] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5,
    5, 5, 0 };
constexpr uint8_t kPrecodeOrder[kPrecodeSymbols] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
constexpr uint8_t kPrecodeExtra[kPrecodeSymbols] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 3, 7 };

// The longest codes, and what is put between two Flushes: each sum within BitWriter's kPutBits. A pair of tokens is
// measured as it is written (EmitTokensImpl).
constexpr unsigned kMaxCode = 15, kMaxPrecode = 7;
constexpr unsigned kMaxLengthExtra = 5, kMaxDistanceExtra = 13, kMaxPrecodeExtra = 7;
constexpr unsigned kPrecodeLengthsAtOnce = 8, kItemsAtOnce = 3;
static_assert(kMaxCode + kMaxLengthExtra + kMaxCode + kMaxDistanceExtra <= kPutBits, "a match");
static_assert(2 * kMaxCode <= kPutBits, "two literals; the end of the block is one code");
static_assert(3 + 8 + kMaxLengthExtra + 5 + kMaxDistanceExtra <= kPutBits, "a fixed block's header and a match");
static_assert(3 + 5 + 5 + 4 <= kPutBits, "a dynamic block's header");
static_assert(kPrecodeLengthsAtOnce * 3 <= kPutBits, "lengths of the code of code lengths");
static_assert(kItemsAtOnce * (kMaxPrecode + kMaxPrecodeExtra) <= kPutBits, "code lengths");
static_assert(3 + 7 + 2 * 16 <= kPutBits, "a stored block's header: its kind, up to a byte's end, its size twice");

constexpr unsigned DistanceExtra(unsigned symbol) { return symbol < 4 ? 0 : symbol / 2 - 1; }

// One past the longest match of a length symbol: 258 has one of its own, so 284 ends at 257.
constexpr unsigned LengthEnd(unsigned symbol) { return symbol + 1 < kLengthSymbols ? kLengthBase[symbol + 1] : 259; }

// Each byte with its bits in reverse order: Huffman codes go out most significant bit first.
constexpr std::array<uint8_t, 256> MakeReversedBytes() {
    std::array<uint8_t, 256> reversed{};
    for (unsigned value = 0; value < 256; value++) {
        for (unsigned bit = 0; bit < 8; bit++) reversed[value] |= (uint8_t)(((value >> bit) & 1) << (7 - bit));
    }
    return reversed;
}
constexpr std::array<uint8_t, 256> kReversedByte = MakeReversedBytes();

// The entries as they are counted: a multiple of 16.
constexpr unsigned kCountedEntries = (kEntries + 15) / 16 * 16;

// The code of an alphabet's symbols that a block uses, in order: how often, and how they are written. What a block
// does not use costs nothing: most parts of a package use 60 of 286 symbols.
struct Code {
    unsigned count = 0;
    uint16_t symbols[kLitLenSymbols];
    uint32_t freq[kLitLenSymbols];
    uint8_t lengths[kLitLenSymbols];
    uint16_t bits[kLitLenSymbols];

    void Add(unsigned symbol, uint32_t often) {
        symbols[count] = (uint16_t)symbol;
        freq[count++] = often;
    }
};

// The places of those of counts[from, to) that are not 0, a multiple of 16, put at `list`; returns how many.
unsigned ListUsed(const uint32_t* counts, unsigned from, unsigned to, uint16_t* list) {
    unsigned used = 0;
#if RAYOMD_FLATE_SSE2 && (defined(__GNUC__) || defined(__clang__))
    const __m128i zero = _mm_setzero_si128();
    for (unsigned at = from; at < to; at += 16) {
        const auto unused = [&](unsigned k) {
            return _mm_cmpeq_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(counts + at + k)), zero);
        };
        const __m128i words = _mm_packs_epi16(_mm_packs_epi32(unused(0), unused(4)), _mm_packs_epi32(unused(8), unused(12)));
        for (unsigned mask = ~(unsigned)_mm_movemask_epi8(words) & 0xFFFF; mask != 0; mask &= mask - 1) {
            list[used++] = (uint16_t)(at + (unsigned)__builtin_ctz(mask));
        }
    }
#else
    for (unsigned at = from; at < to; at++) {
        if (counts[at] != 0) list[used++] = (uint16_t)at;
    }
#endif
    return used;
}

// Code lengths of at most `maxLength` bits: a complete prefix code with at least two codes, which zlib's inflate
// requires. Huffman's tree, its levels limited as libdeflate does, then the shortest codes to the
// most frequent symbols.
void BuildLengths(Code& code, unsigned maxLength) {
    const unsigned leafCount = code.count;
    if (leafCount < 2) {   // a second symbol, unused, to complete the code
        const uint16_t only = leafCount == 1 ? code.symbols[0] : (uint16_t)0;
        const uint32_t often = leafCount == 1 ? code.freq[0] : 0;
        code.count = 0;
        if (only == 0) code.Add(0, often);
        else code.Add(0, 0);
        if (only == 0) code.Add(1, 0);
        else code.Add(only, often);
        code.lengths[0] = code.lengths[1] = 1;
        return;
    }

    // The leaves by frequency, equal ones by symbol: a counting sort by the low byte of the
    // frequency and, where one takes more, by the next (a block has fewer than 2^16 symbols).
    uint32_t sorted[2][kLitLenSymbols];   // frequency << 9 | leaf
    uint32_t most = 0;
    for (unsigned leaf = 0; leaf < leafCount; leaf++) {
        sorted[0][leaf] = code.freq[leaf] << 9 | leaf;
        most |= code.freq[leaf];
    }
    unsigned from = 0;
    for (unsigned shift = 9; shift == 9 || most >> (shift - 9) != 0; shift += 8, from ^= 1) {
        uint16_t place[257] = {};
        for (unsigned leaf = 0; leaf < leafCount; leaf++) place[(sorted[from][leaf] >> shift & 0xFF) + 1]++;
        const unsigned values = std::min(255u, most >> (shift - 9));
        for (unsigned value = 1; value <= values; value++) place[value] = (uint16_t)(place[value] + place[value - 1]);
        for (unsigned leaf = 0; leaf < leafCount; leaf++) {
            const uint32_t key = sorted[from][leaf];
            sorted[from ^ 1][place[key >> shift & 0xFF]++] = key;
        }
    }
    const uint32_t* const leaves = sorted[from];

    // Two queues: the leaves in order, and the inner nodes, which are made in order of weight. Each
    // ends in weights above any sum, so the lighter head is found without asking whether one is empty.
    constexpr uint32_t kEmpty = ~0u;
    uint32_t leafWeight[kLitLenSymbols + 2];
    uint32_t innerWeight[kLitLenSymbols + 1];
    uint16_t parent[2 * kLitLenSymbols];   // the leaves', then from kLitLenSymbols the inner nodes'
    for (unsigned leaf = 0; leaf < leafCount; leaf++) leafWeight[leaf] = leaves[leaf] >> 9;
    leafWeight[leafCount] = leafWeight[leafCount + 1] = kEmpty;
    const unsigned innerCount = leafCount - 1;
    std::fill(innerWeight, innerWeight + innerCount + 1, kEmpty);
    unsigned leaf = 0, inner = 0;
    for (unsigned made = 0; made < innerCount; made++) {
        uint32_t weight = 0;
        for (int child = 0; child < 2; child++) {
            const uint32_t a = leafWeight[leaf], b = innerWeight[inner];
            const bool takeLeaf = a <= b;
            weight += takeLeaf ? a : b;
            parent[takeLeaf ? leaf : kLitLenSymbols + inner] = (uint16_t)made;
            leaf += takeLeaf;
            inner += !takeLeaf;
        }
        innerWeight[made] = weight;
    }
    // Codes per length: two leaves under the root, then each inner node, parents first, turns
    // one leaf of its level into two of the next. Inner nodes come out of the queue deepest
    // first, so one at the limit or below takes the deepest leaf left above the limit instead:
    // every step keeps the code complete.
    unsigned lengthCount[17] = {};
    lengthCount[1] = 2;
    uint16_t depth[kLitLenSymbols];
    depth[innerCount - 1] = 0;
    for (unsigned node = innerCount - 1; node-- > 0;) {
        unsigned bits = depth[parent[kLitLenSymbols + node]] + 1u;
        depth[node] = (uint16_t)bits;
        if (bits >= maxLength) {
            bits = maxLength;
            do bits--; while (lengthCount[bits] == 0);
        }
        lengthCount[bits]--;
        lengthCount[bits + 1] += 2;
    }
    const uint32_t* next = leaves;
    for (unsigned bits = maxLength; bits >= 1; bits--) {
        for (unsigned k = lengthCount[bits]; k > 0; k--) code.lengths[*next++ & 511] = (uint8_t)bits;
    }
}

// Canonical codes (RFC 1951 3.2.2), bit-reversed for the least-significant-first writer.
uint16_t Reversed(unsigned value, unsigned bits) {
    return (uint16_t)(((unsigned)kReversedByte[value & 0xFF] << 8 | kReversedByte[value >> 8]) >> (16 - bits));
}

void CanonicalCodes(Code& code) {
    unsigned lengthCount[16] = {};
    for (unsigned k = 0; k < code.count; k++) lengthCount[code.lengths[k]]++;
    unsigned next[16];
    unsigned value = 0;
    next[0] = 0;
    for (unsigned bits = 1; bits < 16; bits++) {
        next[bits] = value;
        value = (value + lengthCount[bits]) << 1;
    }
    for (unsigned k = 0; k < code.count; k++) code.bits[k] = Reversed(next[code.lengths[k]]++, code.lengths[k]);
}

// The lengths of the fixed code (RFC 1951 3.2.6).
constexpr unsigned FixedLength(unsigned symbol) { return symbol < 144 ? 8 : symbol < 256 ? 9 : symbol < 280 ? 7 : 8; }

// The length symbol, less 257, of an entry of a token's first look-up from 256 on: a match of 3 to 258 bytes.
constexpr std::array<uint8_t, 256> MakeLengthSymbols() {
    std::array<uint8_t, 256> symbols{};
    for (unsigned symbol = 0; symbol < kLengthSymbols; symbol++) {
        for (unsigned match = kLengthBase[symbol]; match < LengthEnd(symbol); match++) symbols[match - 3] = (uint8_t)symbol;
    }
    return symbols;
}
constexpr std::array<uint8_t, 256> kLengthSymbol = MakeLengthSymbols();

// What a token's symbol writes: its code and, for a match's length, that one's extra bits in the low half,
// how many bits those are from bit 32 on, and how many extra bits the token has after a distance
// symbol from bit 40 on.
inline uint64_t Entry(uint32_t bits, unsigned width, unsigned distanceExtra = 0) {
    return bits | (uint64_t)width << 32 | (uint64_t)distanceExtra << 40;
}

// A token's bits: at most 20 of a length, 15 of a distance's code and 13 extra.
inline __attribute__((always_inline)) uint64_t TokenBits(uint32_t token, const uint64_t* entries, unsigned& width) {
    const uint64_t first = entries[token & 511];
    const uint64_t second = entries[token >> 9 & 1023];
    width = (unsigned)(first >> 32);
    uint64_t bits = (uint32_t)first | (uint64_t)(uint32_t)second << width;
    width += (unsigned)(second >> 32 & 0xFF);
    bits |= (uint64_t)(token >> 19) << width;
    width += (unsigned)(second >> 40);
    return bits;
}

inline __attribute__((always_inline)) void EmitTokensImpl(BitWriter& target, const uint32_t* tokens, size_t count, const uint64_t* entries) {
    // A local copy: stores through `out` could alias the caller's writer, which would then be
    // reloaded from memory for every token.
    BitWriter writer = target;
    size_t index = 0;
    // Two tokens a store, which only the bits of both together wait for: nearly all fit.
    for (; index + 2 <= count; index += 2) {
        unsigned width, nextWidth;
        const uint64_t bits = TokenBits(tokens[index], entries, width);
        const uint64_t nextBits = TokenBits(tokens[index + 1], entries, nextWidth);
        if (width + nextWidth <= kPutBits) {
            writer.Put(bits | nextBits << width, width + nextWidth);
        } else {
            writer.Put(bits, width);
            writer.Flush();
            writer.Put(nextBits, nextWidth);
        }
        writer.Flush();
    }
    if (index < count) {
        unsigned width;
        const uint64_t bits = TokenBits(tokens[index], entries, width);
        writer.Put(bits, width);
        writer.Flush();
    }
    target = writer;
}

void EmitTokensBase(BitWriter& target, const uint32_t* tokens, size_t count, const uint64_t* entries) {
    EmitTokensImpl(target, tokens, count, entries);
}
#if RAYOMD_FLATE_BMI2
__attribute__((target("bmi2"))) void EmitTokensBmi2(BitWriter& target, const uint32_t* tokens, size_t count, const uint64_t* entries) {
    EmitTokensImpl(target, tokens, count, entries);
}
#endif

void EmitTokens(BitWriter& target, const uint32_t* tokens, size_t count, const uint64_t* entries) {
#if RAYOMD_FLATE_BMI2
    static const auto emit = RayoMd::Cpu::HasBmi2() ? EmitTokensBmi2 : EmitTokensBase;
    emit(target, tokens, count, entries);
#else
    EmitTokensBase(target, tokens, count, entries);
#endif
}

} // namespace

// Its codes come from the symbols, without a table: such blocks are short.
void EmitFixedBlock(BitWriter& writer, const uint32_t* tokens, size_t count, bool last) {
    const auto literal = [&](unsigned byte) {
        if (byte < 144) writer.Put(kReversedByte[0x30 + byte], 8);
        else writer.Put((unsigned)kReversedByte[byte] << 1 | 1, 9);
    };
    writer.Put((last ? 1 : 0) | 1 << 1, 3);
    for (size_t index = 0; index < count; index++) {
        const uint32_t token = tokens[index];
        const unsigned first = token & 511;
        const unsigned second = token >> 9 & 1023;
        if (first < 256) {
            literal(first);
        } else {
            const unsigned length = kLengthSymbol[first - 256];
            if (length < 23) writer.Put(kReversedByte[length + 1] >> 1, 7);
            else writer.Put(kReversedByte[0xC0 + length - 23], 8);
            writer.Put(first - 253 - kLengthBase[length], kLengthExtra[length]);
        }
        if (second < 256) {
            literal(second);
        } else if (second != kNoEntry) {
            writer.Put(kReversedByte[second - kDistanceEntry] >> 3, 5);
            writer.Put(token >> 19, DistanceExtra(second - kDistanceEntry));
        }
        writer.Flush();
    }
    writer.Put(0, 7);   // the end of the block
    writer.Flush();
}

void EmitBlock(BitWriter& writer, const uint8_t* data, size_t size, const uint32_t* tokens, size_t count, bool last) {
    // How often each entry is used, every other token's in a table of its own: one symbol often follows itself, and
    // an addition waits for the one before it to the same place.
    uint32_t counts[2][kCountedEntries] = {};
    size_t index = 0;
    for (; index + 2 <= count; index += 2) {
        const uint32_t token = tokens[index], next = tokens[index + 1];
        counts[0][token & 511]++;
        counts[0][token >> 9 & 1023]++;
        counts[1][next & 511]++;
        counts[1][next >> 9 & 1023]++;
    }
    if (index < count) {
        counts[0][tokens[index] & 511]++;
        counts[0][tokens[index] >> 9 & 1023]++;
    }
    for (unsigned entry = 0; entry < kCountedEntries; entry++) counts[0][entry] += counts[1][entry];
    const uint32_t* const often = counts[0];

    // The symbols used, with their extra bits, which are the same in the fixed and the dynamic code.
    uint16_t used[256];
    Code literals, distances;
    unsigned usedCount = ListUsed(often, 0, 256, used);
    for (unsigned k = 0; k < usedCount; k++) literals.Add(used[k], often[used[k]]);
    literals.Add(256, 1);   // end of block
    uint64_t extraBits = 0;
    const unsigned lengthCount = ListUsed(often, 256, 512, used);   // `used` keeps them: the matches' lengths
    for (unsigned k = 0; k < lengthCount; k++) {
        const unsigned length = kLengthSymbol[used[k] - 256];
        if (literals.symbols[literals.count - 1] != 257 + length) literals.Add(257 + length, 0);
        literals.freq[literals.count - 1] += often[used[k]];
        extraBits += (uint64_t)often[used[k]] * kLengthExtra[length];
    }
    for (unsigned symbol = 0; symbol < kDistanceSymbols; symbol++) {
        const uint32_t times = often[kDistanceEntry + symbol];
        if (times == 0) continue;
        distances.Add(symbol, times);
        extraBits += (uint64_t)times * DistanceExtra(symbol);
    }
    uint64_t fixedBits = 3 + extraBits;
    for (unsigned k = 0; k < literals.count; k++) fixedBits += (uint64_t)literals.freq[k] * FixedLength(literals.symbols[k]);
    for (unsigned k = 0; k < distances.count; k++) fixedBits += (uint64_t)distances.freq[k] * 5;

    BuildLengths(literals, kMaxCode);
    BuildLengths(distances, kMaxCode);
    const unsigned litCount = literals.symbols[literals.count - 1] + 1u;   // 257 at least: the end of the block's
    const unsigned distanceCount = distances.symbols[distances.count - 1] + 1u;

    // Both length lists as one sequence, run-length coded with symbols 16, 17 and 18: from used symbol to used
    // symbol, zeros between.
    uint16_t items[kLitLenSymbols + kDistanceSymbols];   // symbol | extra bits << 5
    unsigned itemCount = 0;
    uint32_t precodeFreq[kPrecodeSymbols] = {};
    const auto item = [&](unsigned symbol, unsigned extra) {
        items[itemCount++] = (uint16_t)(symbol | extra << 5);
        precodeFreq[symbol]++;
    };
    uint16_t place[kLitLenSymbols + kDistanceSymbols + 1];
    uint8_t lengthAt[kLitLenSymbols + kDistanceSymbols + 1];
    unsigned places = 0;
    for (unsigned k = 0; k < literals.count; k++, places++) {
        place[places] = literals.symbols[k];
        lengthAt[places] = literals.lengths[k];
    }
    for (unsigned k = 0; k < distances.count; k++, places++) {
        place[places] = (uint16_t)(litCount + distances.symbols[k]);
        lengthAt[places] = distances.lengths[k];
    }
    lengthAt[places] = 0;   // ends the last run
    for (unsigned k = 0, next = 0; k < places;) {
        for (unsigned zeros = place[k] - next; zeros > 0;) {
            const unsigned take = std::min(zeros, 138u);
            if (take >= 11) item(18, take - 11);
            else if (take >= 3) item(17, take - 3);
            else for (unsigned zero = 0; zero < take; zero++) item(0, 0);
            zeros -= take;
        }
        const unsigned length = lengthAt[k], first = place[k];
        item(length, 0);
        for (next = first + 1, k++; lengthAt[k] == length && place[k] == next; k++) next++;
        for (unsigned run = next - first - 1; run > 0;) {
            const unsigned take = run < 3 ? 1 : std::min(run, 6u);
            if (run < 3) item(length, 0);
            else item(16, take - 3);
            run -= take;
        }
    }
    Code precode;
    for (unsigned symbol = 0; symbol < kPrecodeSymbols; symbol++) {
        if (precodeFreq[symbol] != 0) precode.Add(symbol, precodeFreq[symbol]);
    }
    BuildLengths(precode, kMaxPrecode);
    CanonicalCodes(precode);
    uint8_t precodeLength[kPrecodeSymbols] = {};
    uint16_t precodeBits[kPrecodeSymbols];
    for (unsigned k = 0; k < precode.count; k++) {
        precodeLength[precode.symbols[k]] = precode.lengths[k];
        precodeBits[precode.symbols[k]] = precode.bits[k];
    }
    unsigned precodeCount = kPrecodeSymbols;
    while (precodeCount > 4 && precodeLength[kPrecodeOrder[precodeCount - 1]] == 0) precodeCount--;
    uint64_t dynamicBits = 3 + 5 + 5 + 4 + 3 * (uint64_t)precodeCount + extraBits;
    for (unsigned k = 0; k < precode.count; k++) dynamicBits += (uint64_t)precode.freq[k] * (precode.lengths[k] + kPrecodeExtra[precode.symbols[k]]);
    for (unsigned k = 0; k < literals.count; k++) dynamicBits += (uint64_t)literals.freq[k] * literals.lengths[k];
    for (unsigned k = 0; k < distances.count; k++) dynamicBits += (uint64_t)distances.freq[k] * distances.lengths[k];

    const unsigned pad = (8 - ((writer.count + 3) & 7)) & 7;
    const uint64_t storedBits = data == nullptr ? ~uint64_t(0) : 3 + pad + 32 + 8 * (uint64_t)size;
    if (storedBits <= fixedBits && storedBits <= dynamicBits) {
        writer.Put(last ? 1 : 0, 3);
        writer.Put(0, pad);
        writer.Put(size, 16);
        writer.Put(~size & 0xFFFF, 16);
        writer.Flush();
        memcpy(writer.out, data, size);
        writer.out += size;
        return;
    }
    if (fixedBits <= dynamicBits) {
        EmitFixedBlock(writer, tokens, count, last);
        return;
    }
    CanonicalCodes(literals);
    CanonicalCodes(distances);
    writer.Put((last ? 1 : 0) | 2 << 1, 3);
    writer.Put(litCount - 257, 5);
    writer.Put(distanceCount - 1, 5);
    writer.Put(precodeCount - 4, 4);
    writer.Flush();
    for (unsigned at = 0; at < precodeCount; at++) {
        writer.Put(precodeLength[kPrecodeOrder[at]], 3);
        if (at % kPrecodeLengthsAtOnce == kPrecodeLengthsAtOnce - 1) writer.Flush();
    }
    writer.Flush();
    for (unsigned at = 0; at < itemCount; at++) {
        const unsigned symbol = items[at] & 31;
        writer.Put(precodeBits[symbol] | (uint64_t)(items[at] >> 5) << precodeLength[symbol], precodeLength[symbol] + kPrecodeExtra[symbol]);
        if (at % kItemsAtOnce == kItemsAtOnce - 1) writer.Flush();
    }
    writer.Flush();

    // The entries of the symbols used; a token has no others.
    uint64_t entries[kEntries];
    unsigned k = 0;
    for (; literals.symbols[k] < 256; k++) entries[literals.symbols[k]] = Entry(literals.bits[k], literals.lengths[k]);
    const unsigned end = k;
    for (unsigned at = 0; at < lengthCount; at++) {
        const unsigned length = kLengthSymbol[used[at] - 256];
        k += literals.symbols[k] != 257 + length;
        const unsigned width = literals.lengths[k];
        entries[used[at]] = Entry(literals.bits[k] | (used[at] - 253u - kLengthBase[length]) << width, width + kLengthExtra[length]);
    }
    for (k = 0; k < distances.count; k++) {
        const unsigned symbol = distances.symbols[k];
        entries[kDistanceEntry + symbol] = Entry(distances.bits[k], distances.lengths[k], DistanceExtra(symbol));
    }
    entries[kNoEntry] = 0;
    EmitTokens(writer, tokens, count, entries);
    writer.Put(literals.bits[end], literals.lengths[end]);
    writer.Flush();
}

} // namespace RayoMd::Flate
