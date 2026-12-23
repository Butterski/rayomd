// SPDX-License-Identifier: Apache-2.0

#include "part_deflate.h"

#include "flate_block.h"
#include "../common/string_growth.h"

#include <algorithm>
#include <cstring>

namespace RayoMd::Flate {
namespace {

constexpr uint32_t kWindow = 32768;
// No match goes further than this past a block's start: what the block covers fits a single stored one.
constexpr size_t kBlockEnd = kPartBlock + 257;
// What a block looks at past its limit: up to its end, and there the eight bytes a hash takes from two before it.
constexpr size_t kBlockLookahead = kBlockEnd - kPartBlock + 8;
constexpr size_t kBlockOutputBound = 65535 + 6 + 8;   // a stored block, its header and pending bits, the writer's slack
constexpr unsigned kMaxBits = 12;
// The bytes compared to rate a place.
constexpr uint32_t kRated = 16;
// After 32 steps in a row without a match, each further one goes (count >> kSkipShift) bytes further.
constexpr unsigned kSkipShift = 5;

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
inline uint32_t RatedLength(const uint8_t* earlier, const uint8_t* here) {
#if RAYOMD_FLATE_SSE2 && (defined(__GNUC__) || defined(__clang__))
    const __m128i equal = _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(earlier)),
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(here)));
    return (uint32_t)__builtin_ctz(~(uint32_t)_mm_movemask_epi8(equal));
#else
    return MatchLength(earlier, here, kRated);
#endif
}

// The hash's bits for a part of `size` bytes, its places cleared: place 0 for none, which is no worse a
// place than any, as every match is compared.
unsigned Prepare(size_t size, PartScratch& scratch) {
    unsigned bits = 8;
    while (bits < kMaxBits && (size_t(4) << bits) < size) bits++;
    if (!scratch.places) scratch.places.reset(new uint32_t[size_t(1) << kMaxBits]);
    std::memset(scratch.places.get(), 0, sizeof(uint32_t) << bits);
    const size_t tokenRoom = kTokenLead + std::min(size, kPartBlock) / 2 + 2 + kTokenSlack;   // two bytes a token, at least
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

inline uint32_t Newer(size_t position, uint32_t places) { return (uint16_t)(position - places); }
inline uint32_t Older(size_t position, uint32_t places) { return (uint16_t)(position - (places >> 16)); }

// A place as one number, the best the largest: the bytes it shares from bit 17 on, whether it is one of the
// earlier of two positions, how near it is. 0 for a distance of 0 or past the window.
inline uint32_t Rating(uint32_t length, uint32_t earlier, uint32_t distance) {
    const uint32_t within = 0u - (uint32_t)(distance - 1 < kWindow);   // a mask, which GCC does not make a branch of
    return (length << 17 | earlier << 16 | (kWindow - distance)) & within;
}

// By value: std::max's references made GCC keep the ratings in memory and branch.
inline uint32_t Better(uint32_t a, uint32_t b) { return a > b ? a : b; }

// The block of in[0, size) from `at`, `size` being the part's or, for a stream, as much of it as came, at
// least kPartBlock + kBlockLookahead past `at`: the block then comes out as with the whole part. Returns
// where the next one starts. With `more`, a part follows this one: no block is the last.
//
// Two positions a step, two places each, all four rated without a branch: which is the best, and how long up to
// 16 bytes, a predictor cannot learn. Branches ask whether there is a match, and whether it goes on.
size_t Block(const PartScratch& scratch, unsigned bits, const uint8_t* in, size_t size, size_t at, BitWriter& writer, bool more = false) {
    const Places places{ scratch.places.get(), 64 - bits };
    uint32_t* const tokens = scratch.tokens.get() + kTokenLead;
    uint32_t* token = tokens;
    const size_t start = at;
    const size_t limit = std::min(size, start + kPartBlock);
    const size_t stop = std::min(size, start + kBlockEnd);
    size_t literals = at;   // where those since the last match start
    size_t misses = 0;      // the steps since then
    while (at < limit) {
        const uint8_t* const here = in + at;
        uint32_t best, step, entry, nextEntry = 0;
        if (at + 1 + kRated <= size) {
            const uint64_t bytes = Load64(here);
            entry = places.Enter(bytes, at);
            nextEntry = places.Enter(bytes >> 8, at + 1);
            const auto rate = [&](size_t offset, uint32_t distance) {
                return Rating(RatedLength(here + offset - distance, here + offset), 1 - (uint32_t)offset, distance);
            };
            best = Better(Better(rate(0, Newer(at, entry)), rate(0, Older(at, entry))),
                Better(rate(1, Newer(at + 1, nextEntry)), rate(1, Older(at + 1, nextEntry))));
            step = 2;
        } else if (at + 8 <= size) {   // the part's last bytes
            entry = places.Enter(Load64(here), at);
            const auto rate = [&](uint32_t distance) {
                return Rating(MatchLength(here - distance, here, (uint32_t)std::min<size_t>(kRated, size - at)), 1, distance);
            };
            best = Better(rate(Newer(at, entry)), rate(Older(at, entry)));
            step = 1;
        } else {
            at = limit;
            break;
        }
        if (best < kMinMatch << 17) {
            at = std::min(limit, at + step + (++misses >> kSkipShift));
            continue;
        }
        uint32_t length = best >> 17;
        uint32_t distance = kWindow - (best & 0xFFFF);
        const uint32_t later = ~best >> 16 & 1;
        at += later;
        if (length == kRated) {
            const uint8_t* const from = in + at;
            const uint32_t most = (uint32_t)(stop - at);
            length += MatchLength(from + kRated - distance, from + kRated, most - kRated);
            // The other place wins only if it matches the byte there too: one byte rules most of them out.
            if (later != 0) entry = nextEntry;
            const uint32_t newer = Newer(at, entry);
            const uint32_t other = newer == distance ? Older(at, entry) : newer;
            if (other - 1 < kWindow && length < most && from[length] == *(from - other + length)) {
                const uint32_t otherLength = MatchLength(from - other, from, most);
                if (otherLength > length) {
                    length = otherLength;
                    distance = other;
                }
            }
        }
        size_t end = at + length;
        while (at > literals && at > distance && in[at - 1] == in[at - 1 - distance]) at--;
        length = (uint32_t)(end - at);
        token = PutLiterals(token, in, literals, at, size);
        const uint32_t distanceToken = DistanceToken(distance);
        // What repeats goes on for kilobytes where a table's cells are alike.
        for (; length > kMaxMatch; length -= kMaxMatch) *token++ = MatchToken(kMaxMatch, distanceToken);
        if (length >= kMinMatch) *token++ = MatchToken(length, distanceToken);
        else end -= length;
        // A match's last two positions enter the table: what it starts with comes again, and what follows it.
        if (end + 6 <= size) {
            const uint64_t bytes = Load64(in + end - 2);
            places.Enter(bytes, end - 2);
            places.Enter(bytes >> 8, end - 1);
        }
        literals = at = end;
        misses = 0;
    }
    token = PutLiterals(token, in, literals, at, size);
    const bool last = at >= size && !more;
    if (start == 0 && size <= kFixedBytes) EmitFixedBlock(writer, tokens, (size_t)(token - tokens), last);
    else EmitBlock(writer, in + start, at - start, tokens, (size_t)(token - tokens), last);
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
    const auto* const in = reinterpret_cast<const uint8_t*>(input.data());
    const unsigned bits = Prepare(input.size(), scratch);
    BitWriter writer{ out };
    size_t at = 0;
    do at = Block(scratch, bits, in, input.size(), at, writer);
    while (at < input.size());
    return (size_t)(Close(writer) - out);
}

size_t DeflateBefore(std::string_view input, uint8_t* out, PartScratch& scratch) {
    const auto* const in = reinterpret_cast<const uint8_t*>(input.data());
    const unsigned bits = Prepare(input.size(), scratch);
    BitWriter writer{ out };
    for (size_t at = 0; at < input.size();) at = Block(scratch, bits, in, input.size(), at, writer, true);
    writer.Put(0, 3);   // a stored block, not the last
    writer.Flush();
    uint8_t* const end = Close(writer);
    std::memcpy(end, "\x00\x00\xFF\xFF", 4);
    return (size_t)(end + 4 - out);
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
    at_ = Flate::Block(scratch_, bits_, in, size, at_, writer);
    outSize_ = (size_t)(writer.out - begin);
    bitBuffer_ = writer.buffer;
    bitCount_ = writer.count;
}

} // namespace RayoMd::Flate
