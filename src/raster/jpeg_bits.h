// SPDX-License-Identifier: Apache-2.0
// The entropy-coded bits of a JPEG scan as its decoder reads them (jpeg.cpp): the bytes without their stuffing, a register of
// 64 bits over them, and Huffman tables that give a coefficient in one look. Built at -O2.
#pragma once

#include "../common/compiler.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace RayoMd::Raster {

// The place of the lowest bit of `mask`, which is not 0.
inline int LowestBit(uint64_t mask) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_ctzll(mask);
#else
    int at = 0;
    for (; (mask & 1) == 0; mask >>= 1) at++;
    return at;
#endif
}

// How many bits of `mask` are set.
inline int CountBits(uint64_t mask) {
    mask -= mask >> 1 & 0x5555555555555555u;
    mask = (mask & 0x3333333333333333u) + (mask >> 2 & 0x3333333333333333u);
    return static_cast<int>(((mask + (mask >> 4)) & 0x0F0F0F0F0F0F0F0Fu) * 0x0101010101010101u >> 56);
}

// The next bits, left-aligned. Those past `count` are the ones that follow too, as far as they were read, so that a refill
// adds the same ones again: it has no branch. A caller keeps it in a local, whose fields stay in registers.
struct BitReader {
    uint64_t bits = 0;
    const uint8_t* next = nullptr;   // the first byte not all of whose bits are counted
    int64_t count = 0;

    // At least 56 bits.
    RAYOMD_HOT_INLINE void Refill() {
        uint64_t eight = 0;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        std::memcpy(&eight, next, sizeof(eight));
        eight = __builtin_bswap64(eight);
#else
        for (int i = 0; i < 8; i++) eight = eight << 8 | next[i];
#endif
        bits |= eight >> count;
        next += (63 - count) >> 3;
        count |= 56;
    }
    RAYOMD_HOT_INLINE void Drop(uint32_t n) {
        bits <<= n;
        count -= n;
    }
    // Of 1 to 32 bits.
    RAYOMD_HOT_INLINE uint32_t Take(uint32_t n) {
        const uint32_t value = static_cast<uint32_t>(bits >> (64 - n));
        Drop(n);
        return value;
    }
    // The signed value of `n` extra bits, 1 to 15 (T.81 F.2.2.1): one that begins with a 0 is negative.
    RAYOMD_HOT_INLINE int TakeSigned(uint32_t n) {
        const int64_t negative = static_cast<int64_t>(~bits) >> 63;
        const int64_t size = static_cast<int64_t>((bits ^ static_cast<uint64_t>(negative)) >> (64 - n));
        Drop(n);
        return static_cast<int>((size ^ negative) - negative);
    }
};

// A code of T.81 annex C, read by the first kLookBits bits of what is next: one symbol with its extra bits, or two.
struct HuffmanTable {
    static constexpr int kLookBits = 10;

    // How many bits an entry takes; the value, a DC's difference or an AC coefficient, << 16; and by how many places the latter
    // moves on, the zeros before it and itself, << 8. In the upper half the value and the step of a second coefficient, 0
    // without one. 0 bits: the first code or its value is longer, or a run of blocks, and Symbol reads on.
    using Entry = uint64_t;
    static uint32_t Bits(Entry entry) { return entry & 255; }
    static int Value(Entry entry) { return static_cast<int16_t>(entry >> 16); }
    static int Step(Entry entry) { return entry >> 8 & 255; }
    static int SecondValue(Entry entry) { return static_cast<int16_t>(entry >> 48); }
    static int SecondStep(Entry entry) { return entry >> 40 & 255; }
    // What an end of block adds to the last step.
    static constexpr int kEnds = 128;

    // The code of `counts` codes of each length, 1 to 16, for `symbols`. False for one whose codes do not fit their lengths or
    // use all ones (libjpeg refuses those too).
    bool Build(const uint8_t* counts, const uint8_t* symbols, int total);
    // What the entries are made for: a DC's differences; AC coefficients, one a look, one and an end of block, or two and an end;
    // or one of a scan that refines, where other bits come between.
    enum class Kind : uint8_t { None, Dc, One, OneAndEnd, TwoAndEnd, Refining };
    void MakeLook(Kind kind);

    RAYOMD_HOT_INLINE Entry Look(const BitReader& in) const { return look_[in.bits >> (64 - kLookBits)]; }
    // The next code's symbol, for an `entry` that takes no bits; -1 for a code the table does not have.
    RAYOMD_HOT_INLINE int Symbol(BitReader& in, Entry entry) const {
        uint32_t code = static_cast<uint32_t>(entry);
        if (code == 0) code = LongCode(static_cast<uint32_t>(in.bits >> 48));
        in.Drop(code >> 8 & 31);
        return static_cast<int32_t>(code) >> 16;
    }

    bool defined = false;

private:
    // The code at the head of 16 bits: its symbol << 16 and its length << 8.
    uint32_t LongCode(uint32_t next16) const;
    void MakeSingle(Kind kind);

    int total_ = 0;
    Kind kind_ = Kind::None;        // of look_
    int32_t maxCode_[17] = {};      // the largest code of each length, -1 when there is none
    int32_t valueOffset_[17] = {};  // symbols_[code + valueOffset_[length]]
    uint8_t symbols_[256] = {};
    Entry look_[1 << kLookBits];
};

// The bytes of one scan, or one interval of it, a window at a time: up to a marker or the file's end, without the zero after each
// 0xFF, and zeros behind them (T.81 lets a decoder supply those).
class ScanBytes {
public:
    ScanBytes(const uint8_t* file, size_t size) : file_(file), size_(size) {}
    BitReader Start(size_t at);
    // Before each MCU: what the largest one may take is in the window.
    RAYOMD_HOT_INLINE void Ready(BitReader& in) {
        if (in.next > late_) in = Slide(in);
    }
    // The bits between `in` and the end, less than 0 once it read past that. More than there are where a window follows.
    int64_t Left(const BitReader& in) const { return (end_ - in.next) * 8 + in.count; }
    // The file ends here, without a marker: what fails now does so for want of data.
    bool CutShort(const BitReader& in) const { return ended_ && !marker_ && Left(in) < 16; }
    // Where the marker behind the data is, or where the file ends. Bytes that no MCU used are skipped, as libjpeg does.
    size_t Marker() const;

private:
    BitReader Slide(BitReader in);
    void Fill(uint8_t* to);

    static constexpr size_t kWindow = size_t(16) << 10;
    static constexpr size_t kMostOfAnMcu = 10 * 64 * 4 + 16;   // ten blocks of 64 codes of at most 31 bits, and what a refill reads ahead
    const uint8_t* const file_;
    const size_t size_;
    size_t at_ = 0;                  // of the file: what the window does not have yet
    bool ended_ = false;             // the window has the last bytes
    bool marker_ = false;            // a marker is what ends them, at at_
    const uint8_t* end_ = nullptr;   // of the window's bytes
    const uint8_t* late_ = nullptr;
    uint8_t window_[kWindow + kMostOfAnMcu];
};

// Copies up to `count` bytes before the first 0xFF, and says how many; up to 15 more may be written behind them.
size_t CopyPlain(const uint8_t* in, size_t count, uint8_t* out);
size_t CopyPlainReference(const uint8_t* in, size_t count, uint8_t* out);

} // namespace RayoMd::Raster
