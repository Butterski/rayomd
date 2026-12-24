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

// The entry of the first symbol in the lowest `bits` bits of `prefix`; one without bits is its code (LongCode), 0 where that is longer.
HuffmanTable::Entry HuffmanTable::One(uint32_t prefix, int bits, Kind kind) const {
    const uint32_t code = LongCode(prefix << (16 - bits) & 0xFFFF);
    const int length = code >> 8 & 31, symbol = static_cast<int>(code >> 16);
    if (length > bits || symbol > 255) return 0;
    const bool dc = kind == Kind::Dc;
    if (symbol == 0) return static_cast<Entry>((dc ? 0 : kEnds + 1) << 8 | length);
    const int extra = dc ? symbol : symbol & 15;
    if (extra == 0 || extra > 15 || length + extra > bits || (kind == Kind::Refining && extra != 1)) return code;
    BitReader rest;
    rest.bits = static_cast<uint64_t>(prefix) << (64 - bits + length);
    const uint32_t value = static_cast<uint32_t>(rest.TakeSigned(static_cast<uint32_t>(extra)));
    return value << 16 | static_cast<uint32_t>((dc ? 0 : (symbol >> 4) + 1) << 8 | (length + extra));
}

RAYOMD_COLD void HuffmanTable::MakeLook(Kind kind) {
    if (kind == kind_) return;
    kind_ = kind;
    const auto upper = [](int step, int value) { return static_cast<Entry>(static_cast<uint32_t>(value) << 16 | static_cast<uint32_t>(step) << 8) << 32; };
    for (uint32_t prefix = 0; prefix < (1u << kLookBits); prefix++) {
        Entry entry = One(prefix, kLookBits, kind);
        int left = kLookBits - static_cast<int>(Bits(entry));
        if (kind != Kind::Dc && kind != Kind::Refining && left != kLookBits) {
            int step = 0, value = 0;
            // What follows, and is whole there: a coefficient, and an end of block, which has no place of its own.
            const auto follow = [&](bool end) {
                const Entry next = left == 0 ? 0 : One(prefix, left, kind);
                if (Bits(next) == 0 || (Step(next) > kEnds) != end) return;
                step += end ? kEnds : Step(next);
                value += Value(next);
                left -= static_cast<int>(Bits(next));
                entry += Bits(next);
            };
            if (Step(entry) > kEnds) {
                entry -= static_cast<Entry>(kEnds) << 8;
                step = kEnds;
            } else {
                if (kind == Kind::Ac) follow(false);
                follow(true);
            }
            entry |= upper(step, value);
        }
        look_[prefix] = entry;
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
