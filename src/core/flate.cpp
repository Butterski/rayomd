// SPDX-License-Identifier: Apache-2.0

#include "flate.h"

#include "flate_block.h"
#include "../common/string_growth.h"

#include <cstring>
#include <new>
#include <thread>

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
// A token may start only before blockStart + kBlockStart, so a block covers at most
// 65277 + 258 = 65535 input bytes and a stored fallback is a single stored block.
constexpr size_t kBlockStart = 65278;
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
    const size_t tokenRoom = kTokenLead + std::min(size, kBlockStart) / 2 + 2 + kTokenSlack;   // two bytes a token, at least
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

// The blocks of in[0, size), each its matches, then EmitBlock, with the tables PrepareTables gave `base` and
// `bits`.
void CompressBlocks(const Scratch& scratch, uint32_t base, unsigned bits, const uint8_t* in, size_t size,
    BitWriter& writer) {
    uint32_t* const longTable = scratch.tables.Long();
    uint32_t* const shortTable = scratch.tables.Short();
    uint32_t* const tokens = scratch.Tokens();
    const unsigned longShift = 64 - bits;
    const unsigned shortShift = 33 - bits;
    const auto insert = [&](size_t position, uint64_t sequence) {
        uint32_t* const bucket = longTable + 2 * (size_t)((sequence * kLongMultiplier) >> longShift);
        bucket[1] = bucket[0];
        bucket[0] = base + (uint32_t)position;
        shortTable[((uint32_t)sequence * kShortMultiplier) >> shortShift] = base + (uint32_t)position;
    };

    size_t at = 0;
    do {
        const size_t blockStart = at;
        const size_t limit = std::min(size, blockStart + kBlockStart);
        uint32_t* token = tokens;
        size_t literals = at;   // where those since the last match start
        size_t misses = 0;      // the positions searched since then
        while (at < limit) {
            if (at + 8 > size) {
                at = limit;
                break;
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
                token = PutLiterals(token, in, literals, at, size);
                *token++ = MatchToken(best, DistanceToken(bestDistance));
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
                literals = at = end;
                misses = 0;
            } else {
                at = std::min(limit, at + 1 + (++misses >> kSkipShift));
            }
        }
        token = PutLiterals(token, in, literals, at, size);
        EmitBlock(writer, in + blockStart, at - blockStart, tokens, (size_t)(token - tokens), at >= size);
    } while (at < size);
}

} // namespace

size_t ZlibCompress(std::string_view input, uint8_t* out, Scratch& scratch) {
    const uint8_t* const in = reinterpret_cast<const uint8_t*>(input.data());
    const size_t size = input.size();
    out[0] = 0x78;   // deflate, 32 KB window
    out[1] = 0x5E;   // FLEVEL 1, and (0x785E % 31) == 0
    BitWriter writer{ out + 2 };

    unsigned bits = 10;
    const uint32_t base = PrepareTables(size, scratch, bits);
    CompressBlocks(scratch, base, bits, in, size, writer);

    if (writer.count > 0) {
        writer.Put(0, 8 - writer.count);
        writer.Flush();
    }
    PutAdler(writer.out, Adler32(in, size));
    return (size_t)(writer.out + 4 - out);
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
    uint32_t* const tokens = scratch.Tokens();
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
        uint32_t* token = tokens;
        size_t literals = at;   // where those since the last match start
        size_t misses = 0;      // the positions searched since then
        while (at < limit) {
            if (at + 8 > end) {
                at = limit;
                break;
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
                token = PutLiterals(token, in, literals, at, end);
                *token++ = MatchToken(best, DistanceToken(bestDistance));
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
                literals = at = matchEnd;
                misses = 0;
            } else {
                constexpr unsigned skipShift = kFast ? kFastSkipShift : kSkipShift;
                at = std::min(limit, at + 1 + (++misses >> skipShift));
            }
        }
        token = PutLiterals(token, in, literals, at, end);
        EmitBlock(writer, in + blockStart, at - blockStart, tokens, (size_t)(token - tokens), last && at >= end);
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

constexpr size_t kSparseTokens = kBlockStart / 2;   // of a block, all that PrepareTables makes room for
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

// The next stream's positions are past every one the tables hold, whether this one was finished or given up.
SparseDeflater::~SparseDeflater() { scratch_.base = base_ + (uint32_t)at_ + kWindow; }

inline void SparseDeflater::Literal(uint8_t value) { scratch_.Tokens()[count_++] = LiteralToken(value); }

inline void SparseDeflater::Match(uint32_t length, uint32_t distance) {
    scratch_.Tokens()[count_++] = MatchToken(length, DistanceToken(distance));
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
    size_t literals = at;   // where those since the last match start
    size_t misses = 0;      // the positions searched since then
    const auto putLiterals = [&](size_t to) {
        while (literals < to) {   // so that a block never has more than its room
            const size_t until = std::min(to, literals + 2 * kMaxMatch);
            if (count_ + 2 * kMaxMatch > kSparseTokens) EndBlock(false);
            count_ = (size_t)(PutLiterals(scratch_.Tokens() + count_, in, literals, until, end) - scratch_.Tokens());
            literals = until;
        }
        if (count_ + 8 > kSparseTokens) EndBlock(false);
    };
    while (at + 8 <= end) {
        const uint64_t sequence = Load64(in + at);
        if (sequence == 0) {
            putLiterals(at);
            if (at > at_) zero_ = in[at - 1] == 0;
            size_t zeros = LeadingZeros(in + at, end - at);
            if (at + zeros < end) zeros -= zeros % step;
            ZeroTokens(zeros);
            literals = at += zeros;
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
            putLiterals(at);
            Match(length, here - first);
            const size_t next = at + length;
            for (size_t inside = at + step, hashed = std::min(next, end - 7); inside < hashed; inside += step) {
                *bucketOf(Load64(in + inside)) = base_ + (uint32_t)inside;
            }
            literals = at = next;
            misses = 0;
        } else {
            // One literal of `step` bytes, and more the longer nothing matched.
            at = std::min({ end, at + step * (1 + (++misses >> kFastSkipShift)), at + kMaxMatch });
        }
    }
    putLiterals(end);
    at_ = end;
}

void SparseDeflater::EndBlock(bool last) {
    // A token takes at most 48 bits, a block's codes under 600 bytes; the writer's slack is 8.
    const size_t used = out_.size();
    ResizeForOverwrite(out_, used + count_ * 6 + 1024);
    BitWriter writer{ reinterpret_cast<uint8_t*>(&out_[used]), bits_, bitCount_ };
    // No stored block: its bytes are not at hand, and what a page's rows hold is smaller coded.
    EmitBlock(writer, nullptr, 0, scratch_.Tokens(), count_, last);
    bits_ = writer.buffer;
    bitCount_ = writer.count;
    ResizeForOverwrite(out_, (size_t)(reinterpret_cast<char*>(writer.out) - out_.data()));
    count_ = 0;
}

void SparseDeflater::Finish() {
    EndBlock(true);
    if (bitCount_ > 0) out_ += static_cast<char>(bits_ & 0xFF);
    uint8_t tail[4];
    PutAdler(tail, adler_);
    out_.append(reinterpret_cast<const char*>(tail), 4);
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
