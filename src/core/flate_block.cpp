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
constexpr unsigned kPrecodeLengthsAtOnce = 8;
static_assert(kMaxCode + kMaxLengthExtra + kMaxCode + kMaxDistanceExtra <= kPutBits, "a match");
static_assert(2 * kMaxCode <= kPutBits, "two literals; the end of the block is one code");
static_assert(3 + 8 + kMaxLengthExtra + 5 + kMaxDistanceExtra <= kPutBits, "a fixed block's header and a match");
static_assert(3 + 5 + 5 + 4 <= kPutBits, "a dynamic block's header");
static_assert(kPrecodeLengthsAtOnce * 3 <= kPutBits, "lengths of the code of code lengths");
static_assert((kMaxPrecode + kMaxPrecodeExtra) <= kPutBits, "code lengths");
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

// The symbols a block uses of an alphabet, in order, and how often.
struct Used {
    unsigned count = 0;
    uint16_t symbols[288 + 1];   // room for one past the last

    Used(const uint32_t* freq, unsigned symbolCount) {
        for (unsigned symbol = 0; symbol < symbolCount; symbol++) {
            symbols[count] = (uint16_t)symbol;
            count += freq[symbol] != 0;
        }
    }
};

// Code lengths of at most `maxLength` bits for the used symbols of `freq`, 0 for the others in
// lengths[0, symbolCount): a complete prefix code with at least two codes, which zlib's inflate
// requires. Huffman's tree, its levels limited as libdeflate does, then the shortest codes to the
// most frequent symbols.
void BuildLengths(const uint32_t* freq, Used& used, unsigned symbolCount, unsigned maxLength, uint8_t* lengths) {
    memset(lengths, 0, symbolCount);
    const unsigned leafCount = used.count;
    if (leafCount < 2) {   // a second symbol, unused, to complete the code
        const uint16_t only = leafCount == 1 ? used.symbols[0] : (uint16_t)0;
        const uint16_t other = only == 0 ? 1 : 0;
        used.symbols[0] = std::min(only, other);
        used.symbols[1] = std::max(only, other);
        used.count = 2;
        lengths[only] = lengths[other] = 1;
        return;
    }

    // The leaves by frequency, equal ones by symbol: a counting sort by the low byte of the
    // frequency and, where one takes more, by the next (a block has fewer than 2^16 symbols).
    uint32_t sorted[2][kLitLenSymbols];   // frequency << 9 | symbol
    uint32_t most = 0;
    for (unsigned leaf = 0; leaf < leafCount; leaf++) {
        const uint32_t symbol = used.symbols[leaf];
        sorted[0][leaf] = freq[symbol] << 9 | symbol;
        most |= freq[symbol];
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
        for (unsigned k = lengthCount[bits]; k > 0; k--) lengths[*next++ & 511] = (uint8_t)bits;
    }
}

// Canonical codes (RFC 1951 3.2.2) of the used symbols, bit-reversed for the least-significant-first
// writer.
void CanonicalCodes(const uint8_t* lengths, const Used& used, uint16_t* codes) {
    unsigned lengthCount[16] = {};
    for (unsigned k = 0; k < used.count; k++) lengthCount[lengths[used.symbols[k]]]++;
    unsigned next[16];
    unsigned code = 0;
    next[0] = 0;
    for (unsigned bits = 1; bits < 16; bits++) {
        next[bits] = code;
        code = (code + lengthCount[bits]) << 1;
    }
    for (unsigned k = 0; k < used.count; k++) {
        const unsigned symbol = used.symbols[k];
        const unsigned bits = lengths[symbol];
        const unsigned value = next[bits]++;
        const unsigned reversed = (unsigned)kReversedByte[value & 0xFF] << 8 | kReversedByte[value >> 8];
        codes[symbol] = (uint16_t)(reversed >> (16 - bits));
    }
}

// What a token's symbol writes: its code and, for a match's length, that one's extra bits in the low half,
// how many bits those are from bit 32 on, and how many extra bits the token has after a distance
// symbol from bit 40 on.
inline uint64_t Entry(uint32_t bits, unsigned width, unsigned distanceExtra = 0) {
    return bits | (uint64_t)width << 32 | (uint64_t)distanceExtra << 40;
}

// The entries of the used symbols (RFC 1951 3.2.5); a token has no others.
void FillEntries(const Used& literals, const uint8_t* litLength, const uint16_t* litCode, const Used& distances,
    const uint8_t* distanceLength, const uint16_t* distanceCode, uint64_t* entries) {
    unsigned k = 0;
    for (; k < literals.count && literals.symbols[k] < 256; k++) {
        const unsigned symbol = literals.symbols[k];
        entries[symbol] = Entry(litCode[symbol], litLength[symbol]);
    }
    for (; k < literals.count; k++) {
        const unsigned symbol = literals.symbols[k];
        if (symbol == 256) continue;   // the end of the block
        const unsigned length = symbol - 257;
        const unsigned width = litLength[symbol];
        for (unsigned match = kLengthBase[length]; match < LengthEnd(length); match++) {
            entries[match + 253] = Entry(litCode[symbol] | (match - kLengthBase[length]) << width, width + kLengthExtra[length]);
        }
    }
    for (k = 0; k < distances.count; k++) {
        const unsigned symbol = distances.symbols[k];
        entries[kDistanceEntry + symbol] = Entry(distanceCode[symbol], distanceLength[symbol], DistanceExtra(symbol));
    }
    entries[kNoEntry] = 0;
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

// The lengths of the fixed code (RFC 1951 3.2.6).
constexpr unsigned FixedLength(unsigned symbol) { return symbol < 144 ? 8 : symbol < 256 ? 9 : symbol < 280 ? 7 : 8; }

// The index of a match's length symbol from 257 on.
unsigned LengthSymbol(unsigned length) {
    const unsigned over = length - 3;
    if (over < 8) return over;
    if (length == kMaxMatch) return kLengthSymbols - 1;
    const unsigned high = HighestBit(over);   // four symbols for each power of two
    return 4 * (high - 1) + (over >> (high - 2) & 3);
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
            const unsigned length = LengthSymbol(first - 253);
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
    // How often each entry is used.
    uint32_t counts[kEntries] = {};
    for (size_t index = 0; index < count; index++) {
        counts[tokens[index] & 511]++;
        counts[tokens[index] >> 9 & 1023]++;
    }
    uint32_t litFreq[kLitLenSymbols];
    memcpy(litFreq, counts, 256 * sizeof(uint32_t));
    litFreq[256] = 1;   // end of block
    uint64_t extraBits = 0;   // the same for the fixed and the dynamic code
    for (unsigned length = 0; length < kLengthSymbols; length++) {
        uint32_t sum = 0;
        for (unsigned match = kLengthBase[length]; match < LengthEnd(length); match++) sum += counts[match + 253];
        litFreq[257 + length] = sum;
        extraBits += (uint64_t)sum * kLengthExtra[length];
    }
    const uint32_t* const distanceFreq = counts + kDistanceEntry;
    for (unsigned symbol = 0; symbol < kDistanceSymbols; symbol++) extraBits += (uint64_t)distanceFreq[symbol] * DistanceExtra(symbol);

    Used literals(litFreq, kLitLenSymbols);
    Used distances(distanceFreq, kDistanceSymbols);
    uint64_t fixedBits = 3 + extraBits;
    for (unsigned k = 0; k < literals.count; k++) fixedBits += (uint64_t)litFreq[literals.symbols[k]] * FixedLength(literals.symbols[k]);
    for (unsigned k = 0; k < distances.count; k++) fixedBits += (uint64_t)distanceFreq[distances.symbols[k]] * 5;

    uint8_t litLength[kLitLenSymbols];
    uint8_t distanceLength[kDistanceSymbols];
    BuildLengths(litFreq, literals, kLitLenSymbols, kMaxCode, litLength);
    BuildLengths(distanceFreq, distances, kDistanceSymbols, kMaxCode, distanceLength);
    const unsigned litCount = literals.symbols[literals.count - 1] + 1u;   // 257 at least: the end of the block's
    const unsigned distanceCount = distances.symbols[distances.count - 1] + 1u;

    // Both length lists as one sequence, run-length coded with symbols 16, 17 and 18: from used symbol to used
    // symbol, zeros between.
    uint8_t items[kLitLenSymbols + kDistanceSymbols];
    uint8_t itemExtra[kLitLenSymbols + kDistanceSymbols];
    unsigned itemCount = 0;
    uint32_t precodeFreq[kPrecodeSymbols] = {};
    const auto item = [&](unsigned symbol, unsigned extra) {
        items[itemCount] = (uint8_t)symbol;
        itemExtra[itemCount++] = (uint8_t)extra;
        precodeFreq[symbol]++;
    };
    unsigned value = 0, run = 0;   // the run of one length that goes on
    const auto endRun = [&]() {
        if (run == 0) return;
        item(value, 0);
        run--;
        while (run >= 3) {
            const unsigned take = std::min(run, 6u);
            item(16, take - 3);
            run -= take;
        }
        for (; run > 0; run--) item(value, 0);
    };
    unsigned next = 0;   // the place in the sequence after the last used symbol
    const auto used = [&](const Used& symbols, const uint8_t* lengths, unsigned offset) {
        for (unsigned k = 0; k < symbols.count; k++) {
            const unsigned at = offset + symbols.symbols[k];
            const unsigned length = lengths[symbols.symbols[k]];
            if (at != next || length != value) {
                endRun();
                for (unsigned zeros = at - next; zeros > 0;) {
                    const unsigned take = std::min(zeros, 138u);
                    if (take >= 11) item(18, take - 11);
                    else if (take >= 3) item(17, take - 3);
                    else for (unsigned zero = 0; zero < take; zero++) item(0, 0);
                    zeros -= take;
                }
                value = length;
            }
            run++;
            next = at + 1;
        }
    };
    used(literals, litLength, 0);
    used(distances, distanceLength, litCount);
    endRun();
    uint8_t precodeLength[kPrecodeSymbols];
    Used precodes(precodeFreq, kPrecodeSymbols);
    BuildLengths(precodeFreq, precodes, kPrecodeSymbols, kMaxPrecode, precodeLength);
    unsigned precodeCount = kPrecodeSymbols;
    while (precodeCount > 4 && precodeLength[kPrecodeOrder[precodeCount - 1]] == 0) precodeCount--;
    uint64_t dynamicBits = 3 + 5 + 5 + 4 + 3 * (uint64_t)precodeCount + extraBits;
    for (unsigned symbol = 0; symbol < kPrecodeSymbols; symbol++) {
        dynamicBits += (uint64_t)precodeFreq[symbol] * (precodeLength[symbol] + kPrecodeExtra[symbol]);
    }
    for (unsigned k = 0; k < literals.count; k++) dynamicBits += (uint64_t)litFreq[literals.symbols[k]] * litLength[literals.symbols[k]];
    for (unsigned k = 0; k < distances.count; k++) {
        dynamicBits += (uint64_t)distanceFreq[distances.symbols[k]] * distanceLength[distances.symbols[k]];
    }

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
    uint16_t litCode[kLitLenSymbols], distanceCode[kDistanceSymbols], precodeCode[kPrecodeSymbols];
    CanonicalCodes(litLength, literals, litCode);
    CanonicalCodes(distanceLength, distances, distanceCode);
    CanonicalCodes(precodeLength, precodes, precodeCode);
    writer.Put((last ? 1 : 0) | 2 << 1, 3);
    writer.Put(litCount - 257, 5);
    writer.Put(distanceCount - 1, 5);
    writer.Put(precodeCount - 4, 4);
    writer.Flush();
    for (unsigned index = 0; index < precodeCount; index++) {
        writer.Put(precodeLength[kPrecodeOrder[index]], 3);
        if (index % kPrecodeLengthsAtOnce == kPrecodeLengthsAtOnce - 1) writer.Flush();
    }
    writer.Flush();
    for (unsigned index = 0; index < itemCount; index++) {
        const unsigned symbol = items[index];
        writer.Put(precodeCode[symbol], precodeLength[symbol]);
        writer.Put(itemExtra[index], kPrecodeExtra[symbol]);
        writer.Flush();
    }
    uint64_t entries[kEntries];
    FillEntries(literals, litLength, litCode, distances, distanceLength, distanceCode, entries);
    EmitTokens(writer, tokens, count, entries);
    writer.Put(litCode[256], litLength[256]);
    writer.Flush();
}

} // namespace RayoMd::Flate
