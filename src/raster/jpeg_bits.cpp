// SPDX-License-Identifier: Apache-2.0
#include "jpeg_bits.h"

#include <algorithm>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define RAYOMD_BITS_SSE2 1
#endif

namespace RayoMd::Raster {

bool HuffmanTable::Build(const uint8_t* counts, const uint8_t* symbols, int total) {
    defined = false;
    kind_ = Kind::None;
    int32_t code = 0;
    int k = 0;
    for (int length = 1; length <= 16; length++) {
        const int n = counts[length - 1];
        valueOffset_[length] = k - code;
        maxCode_[length] = n != 0 ? code + n - 1 : -1;
        code += n;
        k += n;
        if (code >= (1 << length)) return false;
        code <<= 1;
    }
    std::copy(symbols, symbols + total, symbols_);
    total_ = total;
    defined = true;
    return true;
}

uint32_t HuffmanTable::LongCode(uint32_t next16) const {
    for (int length = 1; length <= 16; length++) {
        const int32_t code = static_cast<int32_t>(next16 >> (16 - length));
        if (code > maxCode_[length]) continue;
        const int32_t index = code + valueOffset_[length];
        if (index < 0 || index >= total_) break;
        return static_cast<uint32_t>(symbols_[index]) << 16 | static_cast<uint32_t>(length) << 8;
    }
    return 0xFFFF0000u;
}

// The entries of one symbol each. The codes come in the order of the bits they begin with, so each fills those behind the last's.
void HuffmanTable::MakeSingle(Kind kind) {
    Entry* at = look_;
    const auto fill = [&at](uint32_t entry, int bits) {
        for (Entry* const end = at + (size_t(1) << bits); at != end; at++) *at = entry;
    };
    const bool dc = kind == Kind::Dc;
    for (int length = 1, k = 0; length <= kLookBits; length++) {
        const int rest = kLookBits - length;
        for (int32_t code = k - valueOffset_[length]; code <= maxCode_[length]; code++, k++) {
            const uint32_t symbol = symbols_[k];
            const int extra = static_cast<int>(dc ? symbol : symbol & 15), step = dc ? 0 : static_cast<int>(symbol >> 4) + 1;
            if (symbol == 0) {
                fill(static_cast<uint32_t>((dc ? 0 : kEnds + 1) << 8 | length), rest);
            } else if (extra == 0 || extra > rest || (kind == Kind::Refining && extra != 1)) {
                fill(symbol << 16 | static_cast<uint32_t>(length) << 8, rest);
            } else {
                for (int more = 0; more < 1 << extra; more++) {
                    const int value = more >> (extra - 1) != 0 ? more : more + 1 - (1 << extra);
                    fill(static_cast<uint32_t>(value) << 16 | static_cast<uint32_t>(step << 8 | (length + extra)), rest - extra);
                }
            }
        }
    }
    std::fill(at, look_ + (size_t(1) << kLookBits), Entry(0));   // longer codes, or none
}

void HuffmanTable::MakeLook(Kind kind) {
    if (kind == kind_) return;
    kind_ = kind;
    MakeSingle(kind);
    if (kind != Kind::OneAndEnd && kind != Kind::TwoAndEnd) return;
    // What an entry gets from the bits behind its first symbol, if they have it whole: a coefficient, and an end of block, which
    // has no place of its own. That is the same behind each symbol, so it is made once: of n bits `bits` at 1 << n | bits.
    Entry behind[1 << (kLookBits - 1)] = {};
    for (int n = 1; n < kLookBits - 1; n++) {
        for (uint32_t bits = 0; bits < 1u << n; bits++) {
            const Entry next = look_[bits << (kLookBits - n)];
            const int left = n - static_cast<int>(Bits(next));
            if (left == n || left < 0) continue;
            Entry& entry = behind[1u << n | bits];
            if (Step(next) > kEnds) {
                entry = Entry(kEnds) << 40 | Bits(next);
            } else if (kind == Kind::TwoAndEnd) {
                entry = (next & ~Entry(255)) << 32 | Bits(next);
                const Entry end = look_[(bits << (kLookBits - left)) & ((1u << kLookBits) - 1)];
                if (Step(end) > kEnds && static_cast<int>(Bits(end)) <= left) entry += Entry(kEnds) << 40 | Bits(end);
            }
        }
    }
    for (uint32_t prefix = 0; prefix < 1u << kLookBits;) {
        const Entry first = look_[prefix];
        const uint32_t count = Bits(first) == 0 || Step(first) > kEnds ? 1 : 1u << (kLookBits - Bits(first));
        for (uint32_t bits = 0; count != 1 && bits < count; bits++) look_[prefix + bits] = first + behind[count | bits];
        prefix += count;
    }
}

size_t CopyPlainReference(const uint8_t* in, size_t count, uint8_t* out) {
    size_t i = 0;
    for (; i < count && in[i] != 0xFF; i++) out[i] = in[i];
    return i;
}

size_t CopyPlain(const uint8_t* in, size_t count, uint8_t* out) {
    size_t i = 0;
#if RAYOMD_BITS_SSE2
    const __m128i ones = _mm_set1_epi8(-1);
    for (; i + 16 <= count; i += 16) {
        const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), bytes);
        const int found = _mm_movemask_epi8(_mm_cmpeq_epi8(bytes, ones));
        if (found != 0) return i + static_cast<size_t>(LowestBit(static_cast<uint64_t>(found)));
    }
#endif
    return i + CopyPlainReference(in + i, count - i, out + i);
}

BitReader ScanBytes::Start(size_t at) {
    at_ = at;
    ended_ = marker_ = false;
    Fill(window_);
    BitReader in;
    in.next = window_;
    return in;
}

BitReader ScanBytes::Slide(BitReader in) {
    const size_t rest = static_cast<size_t>(end_ - in.next);
    std::memmove(window_, in.next, rest);
    in.next = window_;
    Fill(window_ + rest);
    return in;
}

// Bytes of the file from `to` on, to the window's end or theirs.
void ScanBytes::Fill(uint8_t* to) {
    uint8_t* const full = window_ + kWindow;
    while (to < full) {
        const size_t plain = CopyPlain(file_ + at_, std::min(static_cast<size_t>(full - to), size_ - at_), to);
        to += plain;
        at_ += plain;
        if (at_ == size_) {
            ended_ = true;
            break;
        }
        if (to == full || file_[at_] != 0xFF) continue;
        size_t after = at_ + 1;
        while (after < size_ && file_[after] == 0xFF) after++;
        if (after == size_ || file_[after] != 0) {
            ended_ = true;
            marker_ = after < size_;
            at_ = marker_ ? after - 1 : size_;
            break;
        }
        *to++ = 0xFF;
        at_ = after + 1;
    }
    end_ = to;
    late_ = window_ + sizeof(window_);
    if (ended_) std::memset(to, 0, kMostOfAnMcu);
    else late_ = to - kMostOfAnMcu;
}

size_t ScanBytes::Marker() const {
    size_t at = at_;
    if (marker_) return at;
    while (at + 1 < size_ && !(file_[at] == 0xFF && file_[at + 1] != 0 && file_[at + 1] != 0xFF)) at++;
    return at;
}

} // namespace RayoMd::Raster
