// SPDX-License-Identifier: Apache-2.0

#include "part_deflate.h"

#include "flate_block.h"
#include "../common/string_growth.h"

#include <algorithm>
#include <cstring>

// AVX2 and BMI2 compiled for one function, the CPU asked once: the build stays baseline x86-64.
#if RAYOMD_FLATE_SSE2 && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
#include "../common/cpu_features.h"

#include <immintrin.h>
#define RAYOMD_PART_AVX2 1
#define RAYOMD_PART_AVX2_FUNCTION __attribute__((target("avx2,bmi,bmi2")))
#endif

namespace RayoMd::Flate {
namespace {

constexpr uint32_t kWindow = 32768;
// No match goes further than this past a block's start: what the block covers fits a single stored one.
constexpr size_t kBlockEnd = kPartBlock + 257;
// What a block looks at past its limit: up to its end, and that there is a byte more, or it would be the last.
constexpr size_t kBlockLookahead = kBlockEnd - kPartBlock + 1;
constexpr size_t kBlockOutputBound = 65535 + 6 + 8;   // a stored block, its header and pending bits, the writer's slack
constexpr unsigned kMaxBits = 12;
// The bytes compared to rate a place.
constexpr uint32_t kRated = 32;
// The positions a step enters into the table. It looks for matches at the first three.
constexpr unsigned kPositions = 4;
// What a step reads of the part from its first position on, at most.
constexpr size_t kStepReads = kPositions - 1 + kRated;
// After 64 literals in a row a step goes a byte further, after 128 two.
constexpr unsigned kSkipShift = 6;

inline unsigned SharedBytes(uint64_t difference) {
#if defined(__GNUC__) || defined(__clang__)
    return (unsigned)__builtin_ctzll(difference) >> 3;
#else
    unsigned bytes = 0;
    for (; (difference & 0xFF) == 0; difference >>= 8) bytes++;
    return bytes;
#endif
}

// How many leading bytes `earlier` and `here` share, at most `limit`; `here` + `limit` is within the input,
// and `earlier` lies before `here`.
inline uint32_t MatchLength(const uint8_t* earlier, const uint8_t* here, uint32_t limit) {
    uint32_t length = 0;
    while (length + 8 <= limit) {
        const uint64_t difference = Load64(earlier + length) ^ Load64(here + length);
        if (difference != 0) return length + SharedBytes(difference);
        length += 8;
    }
    while (length < limit && earlier[length] == here[length]) length++;
    return length;
}

// MatchLength of kRated bytes, all within the input, without a branch.
struct PlainCompare {
    static uint32_t Shared(const uint8_t* earlier, const uint8_t* here) {
#if RAYOMD_FLATE_SSE2 && (defined(__GNUC__) || defined(__clang__))
        const auto equal = [&](size_t at) {
            return (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(earlier + at)),
                _mm_loadu_si128(reinterpret_cast<const __m128i*>(here + at))));
        };
        return (uint32_t)__builtin_ctzll(~(uint64_t)(equal(0) | equal(16) << 16));
#else
        return MatchLength(earlier, here, kRated);
#endif
    }
};
#if RAYOMD_PART_AVX2
struct Avx2Compare {
    RAYOMD_PART_AVX2_FUNCTION static uint32_t Shared(const uint8_t* earlier, const uint8_t* here) {
        const __m256i equal = _mm256_cmpeq_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(earlier)),
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(here)));
        return _tzcnt_u32(~(uint32_t)_mm256_movemask_epi8(equal));
    }
};
#endif

// The hash's bits for a part of `size` bytes, its places cleared: place 0 for none, which is no worse a
// place than any, as every match is compared.
unsigned Prepare(size_t size, PartScratch& scratch) {
    unsigned bits = 8;
    while (bits < kMaxBits && (size_t(4) << bits) < size) bits++;
    if (!scratch.places) scratch.places.reset(new uint32_t[size_t(1) << kMaxBits]);
    std::memset(scratch.places.get(), 0, sizeof(uint32_t) << bits);
    const size_t tokenRoom = std::min(size, kPartBlock) / 2 + 2 + kTokenSlack;   // two bytes a token, at least
    if (scratch.tokenRoom < tokenRoom) {
        scratch.tokens.reset(new uint32_t[tokenRoom]);
        scratch.tokenRoom = tokenRoom;
    }
    return bits;
}

// Where five bytes were last (the low half) and the time before, by their hash, in the low 16 bits of the
// position: a distance from here in those is the true one within the window, and what is compared at any other is
// what the input has there.
struct Places {
    uint32_t* const table;
    const unsigned shift;

    // The places of the five bytes at `position`, the low ones of `bytes`; it becomes the last.
    uint32_t Enter(uint64_t bytes, size_t position) const {
        uint32_t& bucket = table[((bytes << 24) * 0x9E3779B97F4A7C15ull) >> shift];
        const uint32_t before = bucket;
        bucket = before << 16 | (uint16_t)position;
        return before;
    }
};

// By value: std::max's references made GCC keep the ratings in memory and branch.
inline uint32_t Better(uint32_t a, uint32_t b) { return a > b ? a : b; }

// A step's places. Each has a rank, 7 the highest: bit 0 says whether it is the newer of its position's two, the bits
// above how many of the step's positions come after that one. Of equally long matches the one of the highest rank is best.
struct Step {
    const uint8_t* const here;
    const size_t at;
    const uint32_t entries[kPositions];

    static uint32_t Later(uint32_t rank) { return kPositions - 1 - (rank >> 1 & 3); }
    // How far the place is before its position: 0 or more than kWindow where it is none.
    uint32_t Distance(uint32_t rank) const {
        const uint32_t later = Later(rank);
        return (uint16_t)(at + later - (entries[later] >> ((~rank & 1) << 4)));
    }
    // The rank and, from bit 3 on, how many bytes match there, at most kRated.
    template <class Compare> uint32_t Rate(uint32_t rank) const {
        const uint8_t* const from = here + Later(rank);
        return Compare::Shared(from - Distance(rank), from) << 3 | rank;
    }
};

// The best of a step's places that are within the window; 0 for none.
template <class Compare> uint32_t BestWithin(const Step& step) {
    uint32_t best = 0;
    for (const uint32_t rank : { 7, 6, 5, 3 }) {
        if (step.Distance(rank) - 1 < kWindow) best = Better(best, step.Rate<Compare>(rank));
    }
    return best;
}

// What a block has so far: where it goes on, where the literals since its last match start, its next token.
struct Parse {
    size_t at;
    size_t literals;
    uint32_t* token;
};

// The steps of a block from parse.at to `end`, up to which in[0, size) has kStepReads bytes more. No step starts past
// `limit` and no match ends past `stop`.
//
// A step enters four positions and looks at four places: both of the first position, the newer of the next two. They
// are rated without a branch: which is the best, and how long up to kRated bytes, a predictor cannot learn. Branches
// ask whether there is a match, and whether it goes on.
template <class Compare> inline __attribute__((always_inline)) Parse StepsWith(const Places places, const uint8_t* in, size_t size, Parse parse,
    size_t end, size_t limit, size_t stop) {
    auto [at, literals, token] = parse;
    while (at < end) {
        const uint8_t* here = in + at;
        const uint64_t bytes = Load64(here);
        const Step step{ here, at, { places.Enter(bytes, at), places.Enter(bytes >> 8, at + 1),
            places.Enter(bytes >> 16, at + 2), places.Enter(bytes >> 24, at + 3) } };
        uint32_t best = Better(Better(step.Rate<Compare>(7), step.Rate<Compare>(6)), Better(step.Rate<Compare>(5), step.Rate<Compare>(3)));
        // A place out of the window is seldom the best: only then the others are asked again.
        if (best >= kMinMatch << 3 && step.Distance(best) - 1 >= kWindow) best = BestWithin<Compare>(step);
        if (best < kMinMatch << 3) {
            at = std::min(limit, at + kPositions + ((at - literals) >> kSkipShift));
            continue;
        }
        const uint32_t later = Step::Later(best);
        uint32_t distance = step.Distance(best);
        uint32_t length = best >> 3;
        here += later;
        at += later;
        if (length == kRated) {
            const uint32_t most = (uint32_t)(stop - at);
            length += MatchLength(here + kRated - distance, here + kRated, most - kRated);
            // The position's other place wins only if it matches the byte there too: one byte rules most of them out.
            const uint32_t other = step.Distance(best ^ 1);
            if (other - 1 < kWindow && length < most && here[length] == *(here - other + length)) {
                const uint32_t otherLength = MatchLength(here - other, here, most);
                if (otherLength > length) {
                    length = otherLength;
                    distance = other;
                }
            }
        }
        size_t next = at + length;
        // The byte before may match too, one of the literals so far. The next step does not wait for it.
        const uint32_t inside = at > distance;
        const uint32_t back = (uint32_t)(at > literals) & inside & (uint32_t)(here[-1] == *(here - distance - inside));
        token = PutLiterals(token, in, literals, at - back, size);
        length += back;
        const uint32_t distanceToken = DistanceToken(distance);
        // What repeats goes on for kilobytes where a table's cells are alike.
        for (; length > kMaxMatch; length -= kMaxMatch) *token++ = MatchToken(kMaxMatch, distanceToken);
        if (length >= kMinMatch) *token++ = MatchToken(length, distanceToken);
        else next -= length;
        literals = at = next;
        // A match's last position enters the table: what follows it comes again.
        if (at < end) places.Enter(Load64(in + at - 1), at - 1);
    }
    return { at, literals, token };
}

using StepsFunction = Parse (*)(const Places, const uint8_t*, size_t, Parse, size_t, size_t, size_t);

Parse StepsPlain(const Places places, const uint8_t* in, size_t size, Parse parse, size_t end, size_t limit, size_t stop) {
    return StepsWith<PlainCompare>(places, in, size, parse, end, limit, stop);
}
#if RAYOMD_PART_AVX2
// `flatten`: GCC leaves Shared a call here, as the template between the two has no target of its own.
RAYOMD_PART_AVX2_FUNCTION __attribute__((flatten)) Parse StepsAvx2(const Places places, const uint8_t* in, size_t size, Parse parse, size_t end,
    size_t limit, size_t stop) {
    return StepsWith<Avx2Compare>(places, in, size, parse, end, limit, stop);
}
#endif

// The same tokens from both.
StepsFunction ChosenSteps(bool plain) {
#if RAYOMD_PART_AVX2
    static const StepsFunction steps = RayoMd::Cpu::HasAvx2(true) && RayoMd::Cpu::HasBmi2() ? StepsAvx2 : StepsPlain;
    if (!plain) return steps;
#endif
    (void)plain;
    return StepsPlain;
}

// The block of in[0, size) from `at`, `size` being the part's or, for a stream, as much of it as came, at
// least kPartBlock + kBlockLookahead past `at`: the block then comes out as with the whole part. Returns
// where the next one starts. With `more`, a part follows this one: no block is the last. `fixed`: all there is, in the
// fixed code.
size_t Block(const PartScratch& scratch, unsigned bits, const uint8_t* in, size_t size, size_t at, BitWriter& writer, bool more, bool fixed) {
    const Places places{ scratch.places.get(), 64 - bits };
    uint32_t* const tokens = scratch.tokens.get();
    const size_t start = at;
    const size_t limit = std::min(size, start + kPartBlock);
    const size_t stop = std::min(size, start + kBlockEnd);
    const size_t steps = std::min(limit, size - std::min(size, kStepReads));   // where they end
    Parse parse = ChosenSteps(scratch.plain)(places, in, size, { at, at, tokens }, steps, limit, stop);
    // The part's last bytes, a position a step.
    at = parse.at;
    while (at < limit && at + 8 <= size) {
        const uint8_t* const here = in + at;
        const uint32_t entry = places.Enter(Load64(here), at);
        uint32_t length = 0, distance = 0;
        for (const uint32_t place : { entry, entry >> 16 }) {
            const uint32_t before = (uint16_t)(at - place);
            if (before - 1 >= kWindow) continue;
            const uint32_t shared = MatchLength(here - before, here, (uint32_t)(size - at));
            if (shared > length) {
                length = shared;
                distance = before;
            }
        }
        if (length < kMinMatch) {
            at++;
            continue;
        }
        parse.token = PutLiterals(parse.token, in, parse.literals, at, size);
        *parse.token++ = MatchToken(length, DistanceToken(distance));
        parse.literals = at += length;
    }
    at = std::max(at, limit);
    parse.token = PutLiterals(parse.token, in, parse.literals, at, size);
    const bool last = at >= size && !more;
    if (fixed) EmitFixedBlock(writer, tokens, (size_t)(parse.token - tokens), last);
    else EmitBlock(writer, in + start, at - start, tokens, (size_t)(parse.token - tokens), last);
    return at;
}

// The last byte's bits; returns where the output ends.
uint8_t* Close(BitWriter& writer) {
    if (writer.count > 0) {
        writer.Put(0, 8 - writer.count);
        writer.Flush();
    }
    return writer.out;
}

} // namespace

size_t DeflatePart(std::string_view input, uint8_t* out, PartScratch& scratch) {
    return DeflateAfter(input, 0, false, out, scratch);
}

size_t DeflateBefore(std::string_view input, uint8_t* out, PartScratch& scratch) {
    return DeflateAfter(input, 0, true, out, scratch);
}

size_t DeflateAfter(std::string_view input, size_t start, bool more, uint8_t* out, PartScratch& scratch) {
    const auto* const in = reinterpret_cast<const uint8_t*>(input.data());
    const size_t size = input.size();
    const unsigned bits = Prepare(size, scratch);
    // Every other position: a step looks for matches at three in a row.
    const Places places{ scratch.places.get(), 64 - bits };
    for (size_t at = 0; at < start && at + 8 <= size; at += 2) places.Enter(Load64(in + at), at);
    BitWriter writer{ out };
    size_t at = start;
    do at = Block(scratch, bits, in, size, at, writer, more, size - start <= kFixedBytes);
    while (at < size);
    if (more) {
        writer.Put(0, 3);   // a stored block, not the last
        writer.Flush();
    }
    uint8_t* end = Close(writer);
    if (more) {
        std::memcpy(end, "\x00\x00\xFF\xFF", 4);
        end += 4;
    }
    return (size_t)(end - out);
}

size_t PartStream::Drop() {
    // The table has the low 16 bits of the positions, which steps of 64 KiB leave as they are; as many bytes stay
    // behind the next block, as a place may read as any distance of 16 bits before it is found too far.
    const size_t dropped = at_ < 0x10000 ? 0 : (at_ - 0x10000) & ~size_t(0xFFFF);
    at_ -= dropped;
    return dropped;
}

size_t PartStream::Take(const uint8_t* in, size_t available) {
    if (available >= at_ + kPartBlock + kBlockLookahead) {
        // More came than sets the table's size, whatever the whole is.
        if (bits_ == 0) bits_ = Prepare(available, scratch_);
        Block(in, available);
    }
    return at_ + kPartBlock + kBlockLookahead;
}

void PartStream::Finish(const uint8_t* in, size_t size) {
    if (bits_ == 0) bits_ = Prepare(size, scratch_);
    do Block(in, size);
    while (at_ < size);
    auto* const begin = reinterpret_cast<uint8_t*>(&out_[0]);
    BitWriter writer{ begin + outSize_, bitBuffer_, bitCount_ };
    outSize_ = (size_t)(Close(writer) - begin);
}

void PartStream::Block(const uint8_t* in, size_t size) {
    if (out_.size() < outSize_ + kBlockOutputBound) {
        ResizeForOverwrite(out_, std::max(2 * out_.size(), outSize_ + kBlockOutputBound));   // the blocks write it
    }
    auto* const begin = reinterpret_cast<uint8_t*>(&out_[0]);
    BitWriter writer{ begin + outSize_, bitBuffer_, bitCount_ };
    at_ = Flate::Block(scratch_, bits_, in, size, at_, writer, false, at_ == 0 && size <= kFixedBytes);
    outSize_ = (size_t)(writer.out - begin);
    bitBuffer_ = writer.buffer;
    bitCount_ = writer.count;
}

} // namespace RayoMd::Flate
