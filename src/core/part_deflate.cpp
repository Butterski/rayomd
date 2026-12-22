// SPDX-License-Identifier: Apache-2.0

#include "part_deflate.h"

#include "flate_block.h"
#include "../common/string_growth.h"

#include <algorithm>
#include <cstring>

namespace RayoMd::Flate {
namespace {

constexpr uint32_t kWindow = 32768;
// A token may start only before a block's start + kBlockStart, so a block covers at most 65277 + 258 = 65535 input
// bytes (one more where a match gives way to the next byte's, whose literal is before that) and a stored
// one is a single stored block.
constexpr size_t kBlockStart = 65277;
// What a block reads past its limit: the longest match from the byte after its last position, and the
// eight bytes a hash takes.
constexpr size_t kBlockLookahead = 1 + kMaxMatch + 8;
constexpr size_t kBlockOutputBound = 65535 + 6 + 8;   // a stored block, its header and pending bits, the writer's slack
constexpr unsigned kMaxBits = 13;
// A match shorter than this is held against the next byte's.
constexpr uint32_t kLazyBelow = 16;
// After 32 positions in a row without a match, each further one takes the next (count >> kSkipShift) bytes along.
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

// The hash's bits for a part of `size` bytes, its places cleared: place 0 for none, which is no worse a
// place than any, as every match is compared.
unsigned Prepare(size_t size, PartScratch& scratch) {
    unsigned bits = 8;
    while (bits < kMaxBits && (size_t(4) << bits) < size) bits++;
    if (!scratch.places) scratch.places.reset(new uint16_t[size_t(2) << kMaxBits]);
    std::memset(scratch.places.get(), 0, sizeof(uint16_t) * (size_t(2) << bits));
    const size_t tokenRoom = kTokenLead + std::min(size, kBlockStart) / 2 + 2 + kTokenSlack;   // two bytes a token, at least
    if (scratch.tokenRoom < tokenRoom) {
        scratch.tokens.reset(new uint32_t[tokenRoom]);
        scratch.tokenRoom = tokenRoom;
    }
    return bits;
}

struct Match {
    uint32_t length = 0;
    uint32_t distance = 0;
};

// Where five bytes were last and the time before, by their hash, in the low 16 bits of the position: a
// distance from here in those is the true one within the window, and what is compared at any other is
// what the input has there.
struct Places {
    uint16_t* const table;
    const unsigned shift;
    const uint8_t* const in;
    const size_t size;

    uint16_t* BucketOf(uint64_t bytes) const { return table + 2 * (size_t)(((bytes << 24) * 0x9E3779B97F4A7C15ull) >> shift); }

    void Enter(size_t position) const {
        uint16_t* const bucket = BucketOf(Load64(in + position));
        bucket[1] = bucket[0];
        bucket[0] = (uint16_t)position;
    }

    // A longer match than `best` at `position`, which is entered; eight bytes from there are in the input.
    void Look(size_t position, Match& best) const {
        uint16_t* const bucket = BucketOf(Load64(in + position));
        const uint32_t first = (uint16_t)(position - bucket[0]);
        const uint32_t second = (uint16_t)(position - bucket[1]);
        bucket[1] = bucket[0];
        bucket[0] = (uint16_t)position;
        const uint8_t* const here = in + position;
        const uint32_t limit = (uint32_t)std::min<size_t>(kMaxMatch, size - position);
        // A place can beat `best` only if it matches the byte there too: one byte rules most of them out.
        for (const uint32_t distance : { first, second }) {
            if (distance - 1 >= kWindow || best.length >= limit || here[best.length] != *(here - distance + best.length)) continue;
            const uint32_t length = MatchLength(here - distance, here, limit);
            if (length > best.length) best = { length, distance };
        }
    }
};

// The block of in[0, size) from `at`, `size` being the part's or, for a stream, as much of it as came, at
// least kBlockStart + kBlockLookahead past `at`: the block then comes out as with the whole part. Returns
// where the next one starts.
size_t Block(const PartScratch& scratch, unsigned bits, const uint8_t* in, size_t size, size_t at, BitWriter& writer) {
    const Places places{ scratch.places.get(), 64 - bits, in, size };
    uint32_t* const tokens = scratch.tokens.get() + kTokenLead;
    uint32_t* token = tokens;
    const size_t start = at;
    const size_t limit = std::min(size, start + kBlockStart);
    size_t literals = at;   // where those since the last match start
    size_t misses = 0;      // the positions looked at since then
    while (at < limit) {
        if (at + 8 > size) {
            at = limit;
            break;
        }
        Match best;
        places.Look(at, best);
        if (best.length < kMinMatch) {
            at = std::min(limit, at + 1 + (++misses >> kSkipShift));
            continue;
        }
        size_t inside = at + 1;   // the next position to enter
        if (best.length < kLazyBelow && at + 9 <= size) {
            Match next = best;
            places.Look(at + 1, next);
            if (next.length > best.length) at++;
            best = next;
            inside++;
        }
        while (at > literals && at > best.distance && best.length < kMaxMatch && in[at - 1] == in[at - 1 - best.distance]) {
            at--;
            best.length++;
        }
        token = PutLiterals(token, in, literals, at, size);
        *token++ = MatchToken(best.length, DistanceToken(best.distance));
        const size_t end = at + best.length;
        // Its next position and its last two enter the table: what follows a match and what one starts with come again.
        const size_t last = std::min(end, size - 7);
        if (inside < last) places.Enter(inside++);
        for (inside = std::max(inside, end - 2); inside < last; inside++) places.Enter(inside);
        literals = at = end;
        misses = 0;
    }
    token = PutLiterals(token, in, literals, at, size);
    EmitBlock(writer, in + start, at - start, tokens, (size_t)(token - tokens), at >= size);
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

size_t PartStream::Take(const uint8_t* in, size_t available) {
    if (available >= at_ + kBlockStart + kBlockLookahead) {
        // More came than sets the table's size, whatever the whole is.
        if (bits_ == 0) bits_ = Prepare(available, scratch_);
        Block(in, available);
    }
    return at_ + kBlockStart + kBlockLookahead;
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
