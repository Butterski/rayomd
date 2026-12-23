// SPDX-License-Identifier: Apache-2.0
#include "indexed_png.h"

#include "flate.h"
#include "flate_block.h"
#include "png_codec.h"
#include "../common/crc32.h"
#include "../common/string_growth.h"
#include "../common/thread_object.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

#if RAYOMD_FLATE_SSE2 && (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
#include "../common/cpu_features.h"

#include <immintrin.h>
#define RAYOMD_INDEXED_AVX2 1
#endif

namespace TinyPdf::Internal {
namespace {

namespace Flate = RayoMd::Flate;

constexpr size_t kWindow = 32768;
// A run of the byte before it is a match at distance 1, whose code is short; one of the row above costs its
// distance's nine or ten extra bits too, as much as a few pixels of an edge do.
constexpr size_t kMinRun = 3;
constexpr size_t kMinAbove = 5;
// Letters drawn before are looked for where at least so many pixels are neither, by their first four.
constexpr size_t kMinLiterals = 2;
constexpr size_t kMinFound = 4;
constexpr unsigned kHashBits = 13;
constexpr size_t kBlockTokens = size_t(1) << 14;
// What may stand before a file's rows: its signature, IHDR, pHYs, PLTE and tRNS of 256 entries, and IDAT's length and name.
constexpr size_t kHeadBytes = 8 + 25 + 21 + (12 + 768) + (12 + 256) + 8;

// What a row's bytes have in common with those before them, a bit a byte.
struct RowBits {
    std::vector<uint64_t> left;    // equal to the byte before it
    std::vector<uint64_t> above;   // equal to the one in the row above
    std::vector<uint64_t> start;   // the first of a run of either kind that is long enough
};

struct RowFacts {
    size_t first = 0;   // the first byte that is not zero, and one past the last; equal in a blank row
    size_t last = 0;
};

inline uint64_t ValidBits(size_t at, size_t size) { return size - at >= 64 ? ~uint64_t(0) : (uint64_t(1) << (size - at)) - 1; }

// The bits of a row of `size` bytes, 64 from `at` in each word, and its facts. `Compare` gives the
// bits of 64 bytes equal to 64 others, `Zeros` those that are zero.
template <typename Step>
inline __attribute__((always_inline)) RowFacts ReadRowWith(const uint8_t* row, const uint8_t* above, size_t size, uint64_t* left, uint64_t* same,
                                                           const Step& step) {
    RowFacts facts;
    bool found = false;
    for (size_t at = 0, word = 0; at < size; at += 64, word++) {
        const uint64_t valid = ValidBits(at, size);
        uint64_t l = 0, a = 0, zero = 0;
        step(row + at, above + at, l, a, zero);
        left[word] = l & valid;
        same[word] = a & valid;
        const uint64_t set = ~zero & valid;
        if (set != 0) {
            if (!found) facts.first = at + static_cast<size_t>(__builtin_ctzll(set));
            found = true;
            facts.last = at + 64 - static_cast<size_t>(__builtin_clzll(set));
        }
    }
    return facts;
}

#if RAYOMD_FLATE_SSE2
RowFacts ReadRowBase(const uint8_t* row, const uint8_t* above, size_t size, uint64_t* left, uint64_t* same) {
    return ReadRowWith(row, above, size, left, same, [](const uint8_t* here, const uint8_t* up, uint64_t& l, uint64_t& a, uint64_t& zero) {
        for (int k = 0; k < 4; k++) {
            const auto load = [k](const uint8_t* bytes) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes + 16 * k)); };
            const auto equal = [k](__m128i x, __m128i y) {
                return static_cast<uint64_t>(static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(x, y)))) << (16 * k);
            };
            const __m128i v = load(here);
            l |= equal(v, load(here - 1));
            a |= equal(v, load(up));
            zero |= equal(v, _mm_setzero_si128());
        }
    });
}
#else
RowFacts ReadRowBase(const uint8_t* row, const uint8_t* above, size_t size, uint64_t* left, uint64_t* same) {
    return ReadRowWith(row, above, size, left, same, [](const uint8_t* here, const uint8_t* up, uint64_t& l, uint64_t& a, uint64_t& zero) {
        for (int k = 0; k < 64; k++) {
            l |= static_cast<uint64_t>(here[k] == here[k - 1]) << k;
            a |= static_cast<uint64_t>(here[k] == up[k]) << k;
            zero |= static_cast<uint64_t>(here[k] == 0) << k;
        }
    });
}
#endif

#if RAYOMD_INDEXED_AVX2
__attribute__((target("avx2"))) inline uint64_t EqualAvx2(const __m256i (&v)[2], const uint8_t* bytes) {
    const __m256i low = _mm256_cmpeq_epi8(v[0], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(bytes)));
    const __m256i high = _mm256_cmpeq_epi8(v[1], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(bytes + 32)));
    return static_cast<uint32_t>(_mm256_movemask_epi8(low)) | static_cast<uint64_t>(static_cast<uint32_t>(_mm256_movemask_epi8(high))) << 32;
}

// ReadRowBase in AVX2, two registers a word: written out, as a lambda has no target of its own.
__attribute__((target("avx2"))) RowFacts ReadRowAvx2(const uint8_t* row, const uint8_t* above, size_t size, uint64_t* left, uint64_t* same) {
    alignas(32) static const uint8_t kZeros[64] = {};
    RowFacts facts;
    bool found = false;
    for (size_t at = 0, word = 0; at < size; at += 64, word++) {
        const uint64_t valid = ValidBits(at, size);
        const __m256i v[2] = { _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + at)),
                               _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + at + 32)) };
        const uint64_t a = EqualAvx2(v, above + at);
        left[word] = EqualAvx2(v, row + at - 1) & valid;
        same[word] = a & valid;
        const uint64_t set = ~EqualAvx2(v, kZeros) & valid;
        if (set != 0) {
            if (!found) facts.first = at + static_cast<size_t>(__builtin_ctzll(set));
            found = true;
            facts.last = at + 64 - static_cast<size_t>(__builtin_clzll(set));
        }
    }
    return facts;
}
#endif

using ReadRowFunction = RowFacts (*)(const uint8_t*, const uint8_t*, size_t, uint64_t*, uint64_t*);

ReadRowFunction ActiveReadRow() {
#if RAYOMD_INDEXED_AVX2
    static const ReadRowFunction read = RayoMd::Cpu::HasAvx2() ? ReadRowAvx2 : ReadRowBase;
    return read;
#else
    return ReadRowBase;
#endif
}

// 64 bits from bit `at` on, the last seven of which may be missing (zero).
inline uint64_t BitsFrom(const uint64_t* bits, size_t at) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    return Flate::Load64(reinterpret_cast<const uint8_t*>(bits) + (at >> 3)) >> (at & 7);
#else
    const size_t word = at >> 6, shift = at & 63;
    return shift == 0 ? bits[word] : bits[word] >> shift | bits[word + 1] << (64 - shift);
#endif
}

// How many bits from `at` on are set.
inline size_t RunLength(const uint64_t* bits, size_t at) {
    for (size_t length = 0;; length += 57) {
        const uint64_t clear = ~BitsFrom(bits, at + length) & ((uint64_t(1) << 57) - 1);
        if (clear != 0) return length + static_cast<size_t>(__builtin_ctzll(clear));
    }
}

// Where the first bit set from `at` on is; there is one.
inline size_t NextBit(const uint64_t* bits, size_t at) {
    for (;; at += 57) {
        const uint64_t set = BitsFrom(bits, at) & ((uint64_t(1) << 57) - 1);
        if (set != 0) return at + static_cast<size_t>(__builtin_ctzll(set));
    }
}

// How many bytes `here` shares with `earlier`, at most `limit`; both have kIndexedMargin bytes more.
inline size_t SharedBytes(const uint8_t* earlier, const uint8_t* here, size_t limit) {
    size_t length = 0;
#if RAYOMD_FLATE_SSE2
    for (; length < limit; length += 16) {
        const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(earlier + length));
        const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(here + length));
        const uint32_t differ = static_cast<uint32_t>(_mm_movemask_epi8(_mm_cmpeq_epi8(a, b))) ^ 0xFFFFu;
        if (differ != 0) return std::min(limit, length + static_cast<size_t>(__builtin_ctz(differ)));
    }
    return limit;
#else
    while (length < limit && earlier[length] == here[length]) length++;
    return length;
#endif
}

// Whether a row of `size` bytes is all zeros; reads up to 63 bytes more, which may be anything.
inline bool Blank(const uint8_t* row, size_t size) {
    size_t at = 0;
#if RAYOMD_FLATE_SSE2
    for (; at + 64 <= size; at += 64) {
        const auto load = [&](size_t by) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + at + by)); };
        const __m128i any = _mm_or_si128(_mm_or_si128(load(0), load(16)), _mm_or_si128(load(32), load(48)));
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(any, _mm_setzero_si128())) != 0xFFFF) return false;
    }
#endif
    for (; at < size; at++) {
        if (row[at] != 0) return false;
    }
    return true;
}

// How many of the 16 bytes at `here` those at `earlier` share before one differs.
inline size_t SharedStart(const uint8_t* earlier, const uint8_t* here) {
#if RAYOMD_FLATE_SSE2
    const __m128i equal = _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(earlier)), _mm_loadu_si128(reinterpret_cast<const __m128i*>(here)));
    return static_cast<size_t>(__builtin_ctz(~static_cast<uint32_t>(_mm_movemask_epi8(equal))));
#else
    return SharedBytes(earlier, here, 16);
#endif
}

// What a thread keeps from drawing to drawing.
struct Work {
    RowBits bits;
    std::unique_ptr<uint32_t[]> tokens;   // a block's, after kTokenLead; neither cleared
    size_t tokenRoom = 0;
    std::unique_ptr<uint32_t[]> places;   // where four pixels were last, by their hash
    std::unique_ptr<uint16_t[]> none;     // a row without a letter drawn before
    size_t noneRoom = 0;
};

Work& ThreadWork() {
    RAYOMD_THREAD_OBJECT(Work, work);
    return work;
}

// The zlib stream of the rows, appended to `out`.
class RowDeflater {
public:
    RowDeflater(size_t rowBytes, Work& work, std::string& out) : rowBytes_(rowBytes), work_(work), out_(out) {
        const size_t words = (rowBytes + 63) / 64 + 4;
        for (std::vector<uint64_t>* bits : { &work_.bits.left, &work_.bits.above, &work_.bits.start }) bits->assign(words, 0);
        blockTokens_ = std::max(kBlockTokens, RowTokens());
        if (work_.tokenRoom < blockTokens_) {
            work_.tokens.reset(new uint32_t[Flate::kTokenLead + blockTokens_]);
            work_.tokenRoom = blockTokens_;
        }
        if (work_.noneRoom < rowBytes) {
            work_.none.reset(new uint16_t[rowBytes]());
            work_.noneRoom = rowBytes;
        }
        token_ = Tokens();
        out_.append("\x78\x01", 2);
    }

    // The next `count` rows; those before them are there as far back as the window reaches.
    void Rows(uint8_t* rows, size_t count, const RayoMd::Raster::LetterRepeats* repeats) {
        if (repeats == nullptr && !searches_) {
            if (!work_.places) work_.places.reset(new uint32_t[size_t(1) << kHashBits]);
            std::memset(work_.places.get(), 0, sizeof(uint32_t) << kHashBits);
            searches_ = true;
        }
        const ReadRowFunction readRow = ActiveReadRow();
        // The row above as it was drawn: the last one that did not repeat it.
        const size_t back = (next_ - drawn_ + 1) * rowBytes_;
        const uint8_t* above = drawn_ != 0 && back <= kWindow ? rows - back : nullptr;
        for (const size_t first = next_; next_ < first + count; next_++) {
            uint8_t* const row = rows + (next_ - first) * rowBytes_;
            if (static_cast<size_t>(token_ - Tokens()) + zeros_ / Flate::kMaxMatch + RowTokens() > blockTokens_) {
                PutZeros();
                EndBlock(false);
            }
            if (Blank(row, rowBytes_)) {   // more of the zeros before it
                zeros_ += rowBytes_;
                above = row;
                drawn_ = next_ + 1;
                continue;
            }
            if (above != nullptr && static_cast<size_t>(row - above) + rowBytes_ <= kWindow && std::memcmp(row, above, rowBytes_) == 0) {
                // PNG's filter Up makes zeros of it; `above` stays within reach of the next row.
                PutZeros();
                *token_++ = Flate::LiteralToken(2);
                afterZero_ = false;
                row[0] = 2;
                std::memset(row + 1, 0, rowBytes_ - 1);
                zeros_ = rowBytes_ - 1;
                SumRepeated();
            } else {
                const RowFacts facts = readRow(row, above ? above : row, rowBytes_, work_.bits.left.data(), work_.bits.above.data());
                const size_t reach = above != nullptr && static_cast<size_t>(row - above) <= kWindow ? static_cast<size_t>(row - above) : 0;
                if (repeats == nullptr) Row<false>(row, facts, reach, nullptr);
                else Row<true>(row, facts, reach, repeats->Row(static_cast<int>(next_)));
                above = row;
                drawn_ = next_ + 1;
                Sum(row);
            }
        }
    }

    void End() {
        SumZeros(next_);
        PutZeros();
        EndBlock(true);
        if (pending_ > 0) out_ += static_cast<char>(buffer_ & 0xFF);
        AppendBe32(out_, adler_);
    }

private:
    uint32_t* Tokens() const { return work_.tokens.get() + Flate::kTokenLead; }
    // More than a row makes: two bytes a token, at least, but for a few at its ends.
    size_t RowTokens() const { return rowBytes_ / 2 + 64 + Flate::kTokenSlack; }

    // Matches of `length` bytes, 3 at least, whose distance makes `distanceToken`.
    void Repeat(size_t length, uint32_t distanceToken) {
        // The rest after a longest match is never one or two, which are no match.
        for (; length > Flate::kMaxMatch + 2 || length == Flate::kMaxMatch; length -= Flate::kMaxMatch) {
            *token_++ = Flate::MatchToken(Flate::kMaxMatch, distanceToken);
        }
        if (length > Flate::kMaxMatch) {
            *token_++ = Flate::MatchToken(static_cast<uint32_t>(length - 3), distanceToken);
            length = 3;
        }
        if (length != 0) *token_++ = Flate::MatchToken(static_cast<uint32_t>(length), distanceToken);
    }

    // The zeros put off until now: the background between rows' first and last other pixels.
    void PutZeros() {
        if (zeros_ == 0) return;
        if (!afterZero_) {
            *token_++ = Flate::LiteralToken(0);
            zeros_--;
        }
        if (zeros_ >= kMinRun) Repeat(zeros_, Flate::DistanceToken(1));
        else for (; zeros_ > 0; zeros_--) *token_++ = Flate::LiteralToken(0);
        zeros_ = 0;
        afterZero_ = true;
    }

    // Marks where a run of kMinRun bytes or kMinAbove bytes of the row above starts, and the row's end.
    void FindStarts(size_t last) {
        static_assert(kMinRun == 3 && kMinAbove == 5, "the shifts below");
        const uint64_t* const left = work_.bits.left.data();
        const uint64_t* const above = work_.bits.above.data();
        uint64_t* const start = work_.bits.start.data();
        const size_t end = last >> 6;
#if RAYOMD_FLATE_SSE2
        for (size_t word = 0; word <= end; word += 2) {   // two words after the last are there too
            const auto load = [](const uint64_t* from) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(from)); };
            const auto shifted = [&](const uint64_t* bits, int by) {
                return _mm_or_si128(_mm_srli_epi64(load(bits + word), by), _mm_slli_epi64(load(bits + word + 1), 64 - by));
            };
            const auto both = [](__m128i a, __m128i b) { return _mm_and_si128(a, b); };
            const __m128i run = both(load(left + word), both(shifted(left, 1), shifted(left, 2)));
            const __m128i up = both(both(load(above + word), shifted(above, 1)), both(both(shifted(above, 2), shifted(above, 3)), shifted(above, 4)));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(start + word), _mm_or_si128(run, up));
        }
#else
        for (size_t word = 0; word <= end; word++) {
            const auto shifted = [word](const uint64_t* bits, unsigned by) { return bits[word] >> by | bits[word + 1] << (64 - by); };
            const uint64_t run = left[word] & shifted(left, 1) & shifted(left, 2);
            const uint64_t up = above[word] & shifted(above, 1) & shifted(above, 2) & shifted(above, 3) & shifted(above, 4);
            start[word] = run | up;
        }
#endif
        start[end] |= uint64_t(1) << (last & 63);
    }

    // The tokens of a row that is not blank; `reach` is the distance of the one above, 0 where that is out of the window.
    // Which kind of token comes next is as good as random, and each branch on it is mispredicted as often. There is one:
    // whether letters met before go on for long enough. A look-up, a store of 16 literals and the longer of two runs
    // are made whatever comes of them, and arithmetic takes what counts.
    // The letters are looked for by their first four pixels, or with `kKnown` where `distances` has them.
    template <bool kKnown>
    void Row(const uint8_t* row, const RowFacts& facts, size_t reach, const uint16_t* distances) {
        if (kKnown && distances == nullptr) distances = work_.none.get();
        if (reach == 0) std::fill(work_.bits.above.begin(), work_.bits.above.end(), uint64_t(0));
        FindStarts(facts.last);
        const uint64_t* const left = work_.bits.left.data();
        const uint64_t* const above = work_.bits.above.data();
        const uint64_t* const start = work_.bits.start.data();
        uint32_t* const places = work_.places.get();
        const uint32_t runToken = Flate::DistanceToken(1);
        const uint32_t orUp = runToken ^ (reach == 0 ? runToken : Flate::DistanceToken(static_cast<uint32_t>(reach)));
        const size_t last = facts.last;
        // Places are offsets in the rows and a window more: 0, no place yet, is then out of reach.
        const size_t base = next_ * rowBytes_ + kWindow + 1;
        zeros_ += facts.first;
        PutZeros();
        uint32_t* token = token_;
        size_t at = facts.first;
        while (at < last) {
            const uint8_t* const here = row + at;
            const size_t next = NextBit(start, at), literals = next - at;
            size_t distance, reached;   // that all ones or none
            if (kKnown) {
                distance = distances[at];
                // None is 0; a letter partly above the page was drawn where there are no rows.
                reached = size_t(0) - static_cast<size_t>(distance - 1 < next_ * rowBytes_ + at);
            } else {
                uint32_t four;
                std::memcpy(&four, here, 4);
                uint32_t& place = places[(four * 0x9E3779B1u) >> (32 - kHashBits)];
                distance = base + at - place;
                place = static_cast<uint32_t>(base + at);
                reached = size_t(0) - static_cast<size_t>(distance <= kWindow);
            }
            const uint8_t* const earlier = here - (distance & reached);
            const size_t shared = std::min(SharedStart(earlier, here), last - at) & reached;
            if (std::min(shared, literals * (kMinFound / kMinLiterals)) >= kMinFound) {
                const size_t length = shared < 16 ? shared : SharedBytes(earlier, here, std::min<size_t>(last - at, Flate::kMaxMatch));
                *token++ = Flate::MatchToken(static_cast<uint32_t>(length), Flate::DistanceToken(static_cast<uint32_t>(distance)));
                at += length;
                continue;
            }
            if (literals <= 16) {
                // Two a token, the last alone where their number is odd: after an even one its place is the next token's.
                Flate::StoreLiterals(token, here);
                token[literals / 2] = Flate::LiteralToken(here[static_cast<std::ptrdiff_t>(literals) - 1]);
                token += (literals + 1) / 2;
            } else {
                token = Flate::PutLiterals(token, row, at, next, rowBytes_ + kIndexedMargin);
            }
            at = next;
            if (at == last) break;
            // One of the two is long enough, so that a run is where it is little shorter than the other.
            const size_t run = RunLength(left, at), up = RunLength(above, at);
            const size_t isUp = size_t(0) - static_cast<size_t>(run + 2 < up);
            const size_t length = run ^ ((run ^ up) & isUp);
            const uint32_t distanceToken = runToken ^ (orUp & static_cast<uint32_t>(isUp));
            at += length;
            if (length <= Flate::kMaxMatch) {
                *token++ = Flate::MatchToken(static_cast<uint32_t>(length), distanceToken);
            } else {
                token_ = token;
                Repeat(length, distanceToken);
                token = token_;
            }
        }
        token_ = token;
        // A match may have run on into the background after the last pixel.
        afterZero_ = at > last;
        zeros_ = rowBytes_ - at;
    }

    // The checksum up to the next row, `row`, which is not blank, and past it.
    void Sum(const uint8_t* row) {
        SumZeros(next_);
        adler_ = Flate::Adler32(row, rowBytes_, adler_);
        summed_ = next_ + 1;
    }

    // The same past a row that repeats the one above: a 2 and zeros.
    void SumRepeated() {
        SumZeros(next_);
        const uint64_t low = ((adler_ & 0xFFFF) + 2) % 65521;
        adler_ = static_cast<uint32_t>(((adler_ >> 16) + rowBytes_ * low) % 65521 << 16 | low);
        summed_ = next_ + 1;
    }

    // And over the blank rows before `row`: zeros add their sum so far to the second sum each.
    void SumZeros(size_t row) {
        const uint64_t low = adler_ & 0xFFFF, high = adler_ >> 16;
        const uint64_t zeros = static_cast<uint64_t>(row - summed_) * rowBytes_ % 65521;
        adler_ = static_cast<uint32_t>((high + zeros * low) % 65521 << 16 | low);
        summed_ = row;
    }

    void EndBlock(bool last) {
        const uint32_t* const tokens = Tokens();
        const size_t count = static_cast<size_t>(token_ - tokens);
        // A token takes at most 48 bits, a block's codes under 600 bytes; the writer's slack is 8.
        const size_t used = out_.size();
        ResizeForOverwrite(out_, used + count * 6 + 1024);
        Flate::BitWriter writer{ reinterpret_cast<uint8_t*>(&out_[used]), buffer_, pending_ };
        Flate::EmitBlock(writer, nullptr, 0, tokens, count, last);
        buffer_ = writer.buffer;
        pending_ = writer.count;
        ResizeForOverwrite(out_, static_cast<size_t>(reinterpret_cast<char*>(writer.out) - out_.data()));
        token_ = Tokens();
    }

    const size_t rowBytes_;
    Work& work_;
    std::string& out_;
    bool searches_ = false;      // letters are looked up: the table of them is ready
    size_t blockTokens_ = 0;     // the most of a block
    uint32_t* token_;            // the block's next
    size_t zeros_ = 0;           // bytes put off
    bool afterZero_ = false;     // the last byte put is one
    size_t next_ = 0;            // the row that comes next
    size_t drawn_ = 0;           // one past the last that did not repeat the one above it; 0 for none
    size_t summed_ = 0;          // rows in adler_
    uint32_t adler_ = 1;
    uint64_t buffer_ = 0;        // bits of the byte being written
    unsigned pending_ = 0;
};

} // namespace

struct IndexedPngEncoder::Impl {
    Impl(size_t columns, size_t rows, std::string& file)
        : width(columns), height(rows), png(file), deflater(columns + 1, ThreadWork(), (png.assign(kHeadBytes, '\0'), png)) {}
    const size_t width, height;
    std::string& png;   // the rows, behind room for what stands before them
    RowDeflater deflater;
};

IndexedPngEncoder::IndexedPngEncoder(size_t width, size_t height, std::string& png) : impl_(new Impl(width, height, png)) {}
IndexedPngEncoder::~IndexedPngEncoder() = default;

size_t IndexedPngEncoder::History() const {
    return kWindow / (impl_->width + 1) + 1;
}

void IndexedPngEncoder::Encode(uint8_t* rows, size_t count, const RayoMd::Raster::LetterRepeats* repeats) {
    impl_->deflater.Rows(rows, count, repeats);
}

void IndexedPngEncoder::Finish(const RayoMd::Raster::Palette& palette, int dpi) {
    std::string& png = impl_->png;
    impl_->deflater.End();
    std::string head;
    StartPng(head, impl_->width, impl_->height, '\x03', dpi);
    std::string colors, alphas;
    size_t clear = 0;   // entries up to the last that is not opaque
    for (size_t entry = 0; entry < palette.Size(); entry++) {
        const uint32_t color = palette.Color(entry);
        const uint32_t alpha = color >> 24;
        for (int shift = 16; shift >= 0; shift -= 8) {
            const uint32_t value = color >> shift & 0xFF;
            colors += static_cast<char>(alpha == 0 || alpha == 255 ? value : std::min<uint32_t>(255, (value * 255 + alpha / 2) / alpha));
        }
        alphas += static_cast<char>(alpha);
        if (alpha != 255) clear = entry + 1;
    }
    AppendPngChunk(head, "PLTE", colors);
    if (clear != 0) AppendPngChunk(head, "tRNS", std::string_view(alphas).substr(0, clear));
    AppendBe32(head, static_cast<uint32_t>(png.size() - kHeadBytes));
    head += "IDAT";
    std::memcpy(&png[kHeadBytes - head.size()], head.data(), head.size());
    AppendBe32(png, RayoMd::Crc32(reinterpret_cast<const uint8_t*>(png.data()) + kHeadBytes - 4, png.size() - kHeadBytes + 4));
    AppendPngChunk(png, "IEND", std::string_view());
    png.erase(0, kHeadBytes - head.size());
}

void EncodeIndexedPng(uint8_t* rows, size_t width, size_t height, const RayoMd::Raster::Palette& palette, int dpi, std::string& png) {
    IndexedPngEncoder encoder(width, height, png);
    encoder.Encode(rows, height);
    encoder.Finish(palette, dpi);
}

} // namespace TinyPdf::Internal
