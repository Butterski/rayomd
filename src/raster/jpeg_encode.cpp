// SPDX-License-Identifier: Apache-2.0
#include "jpeg_encode.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <vector>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define RAYOMD_ENCODE_SSE2 1
#endif

namespace RayoMd::Raster {
namespace {

// The natural place of each zigzag place (T.81 figure 5).
constexpr uint8_t kNatural[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
// T.81 tables K.1 and K.2, which libjpeg scales by its quality.
constexpr uint8_t kLuminance[64] = {
    16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
    14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
    18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
    49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
constexpr uint8_t kChrominance[64] = {
    17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};

// ---- the DCT ------------------------------------------------------------------------------------
// jfdctint.c's two passes, rows then columns, its factors in 13 fractional bits; the result is eight times the DCT.
constexpr int kFactorBits = 13;
constexpr int kPassBits = 2;
constexpr int k0_298 = 2446, k0_390 = 3196, k0_541 = 4433, k0_765 = 6270, k0_899 = 7373, k1_175 = 9633, k1_501 = 12299,
    k1_847 = 15137, k1_961 = 16069, k2_053 = 16819, k2_562 = 20995, k3_072 = 25172;

// A quality's divisors, eight times the table's, and the inverses that divide by them.
struct Divisors {
    int32_t whole[64];
    float inverse[64];
};

#if RAYOMD_ENCODE_SSE2
inline void Transpose(__m128i (&r)[8]) {
    __m128i a[8], b[8];
    const auto step = [](const __m128i* in, __m128i* out) {
        for (int i = 0; i < 4; i++) {
            out[i * 2] = _mm_unpacklo_epi16(in[i], in[i + 4]);
            out[i * 2 + 1] = _mm_unpackhi_epi16(in[i], in[i + 4]);
        }
    };
    step(r, a);
    step(a, b);
    step(b, r);
}

// Factors of two inputs in turn, for _mm_madd_epi16.
inline __m128i Factors(int first, int second) {
    return _mm_set1_epi32(static_cast<int>(static_cast<uint32_t>(second) << 16 | (static_cast<uint32_t>(first) & 0xFFFF)));
}

// Eight sums of 32 bits, rounded, shifted by `kShift` and narrowed.
template <int kShift>
inline __m128i Descale(__m128i low, __m128i high) {
    const __m128i round = _mm_set1_epi32(1 << (kShift - 1));
    return _mm_packs_epi32(_mm_srai_epi32(_mm_add_epi32(low, round), kShift), _mm_srai_epi32(_mm_add_epi32(high, round), kShift));
}

// One pass over eight lines side by side. The products are gathered per input, as in libjpeg-turbo's SSE2 form.
template <bool kRows>
inline void DctPass(__m128i (&r)[8]) {
    constexpr int kShift = kRows ? kFactorBits - kPassBits : kFactorBits + kPassBits;
    const __m128i t0 = _mm_add_epi16(r[0], r[7]), t7 = _mm_sub_epi16(r[0], r[7]);
    const __m128i t1 = _mm_add_epi16(r[1], r[6]), t6 = _mm_sub_epi16(r[1], r[6]);
    const __m128i t2 = _mm_add_epi16(r[2], r[5]), t5 = _mm_sub_epi16(r[2], r[5]);
    const __m128i t3 = _mm_add_epi16(r[3], r[4]), t4 = _mm_sub_epi16(r[3], r[4]);
    const __m128i t10 = _mm_add_epi16(t0, t3), t13 = _mm_sub_epi16(t0, t3);
    const __m128i t11 = _mm_add_epi16(t1, t2), t12 = _mm_sub_epi16(t1, t2);
    if (kRows) {
        r[0] = _mm_slli_epi16(_mm_add_epi16(t10, t11), kPassBits);
        r[4] = _mm_slli_epi16(_mm_sub_epi16(t10, t11), kPassBits);
    } else {
        const __m128i round = _mm_set1_epi16(1 << (kPassBits - 1));
        r[0] = _mm_srai_epi16(_mm_add_epi16(_mm_add_epi16(t10, t11), round), kPassBits);
        r[4] = _mm_srai_epi16(_mm_add_epi16(_mm_sub_epi16(t10, t11), round), kPassBits);
    }
    const __m128i evenLow = _mm_unpacklo_epi16(t12, t13), evenHigh = _mm_unpackhi_epi16(t12, t13);
    const auto even = [&](__m128i factors) {
        return Descale<kShift>(_mm_madd_epi16(evenLow, factors), _mm_madd_epi16(evenHigh, factors));
    };
    r[2] = even(Factors(k0_541, k0_541 + k0_765));
    r[6] = even(Factors(k0_541 - k1_847, k0_541));

    const __m128i z3 = _mm_add_epi16(t4, t6), z4 = _mm_add_epi16(t5, t7);
    const __m128i zLow = _mm_unpacklo_epi16(z3, z4), zHigh = _mm_unpackhi_epi16(z3, z4);
    const __m128i f3 = Factors(k1_175 - k1_961, k1_175), f4 = Factors(k1_175, k1_175 - k0_390);
    const __m128i z3Low = _mm_madd_epi16(zLow, f3), z3High = _mm_madd_epi16(zHigh, f3);
    const __m128i z4Low = _mm_madd_epi16(zLow, f4), z4High = _mm_madd_epi16(zHigh, f4);
    const auto odd = [](__m128i a, __m128i b, __m128i factors, __m128i low, __m128i high) {
        return Descale<kShift>(_mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(a, b), factors), low),
            _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(a, b), factors), high));
    };
    r[7] = odd(t4, t7, Factors(k0_298 - k0_899, -k0_899), z3Low, z3High);
    r[1] = odd(t4, t7, Factors(-k0_899, k1_501 - k0_899), z4Low, z4High);
    r[5] = odd(t5, t6, Factors(k2_053 - k2_562, -k2_562), z4Low, z4High);
    r[3] = odd(t5, t6, Factors(-k2_562, k3_072 - k2_562), z3Low, z3High);
}
#else
void DctPass(int* d, int step, bool rows) {
    const int shift = rows ? kFactorBits - kPassBits : kFactorBits + kPassBits;
    const int round = 1 << (shift - 1);
    const int t0 = d[0] + d[7 * step], t7 = d[0] - d[7 * step], t1 = d[step] + d[6 * step], t6 = d[step] - d[6 * step];
    const int t2 = d[2 * step] + d[5 * step], t5 = d[2 * step] - d[5 * step];
    const int t3 = d[3 * step] + d[4 * step], t4 = d[3 * step] - d[4 * step];
    const int t10 = t0 + t3, t13 = t0 - t3, t11 = t1 + t2, t12 = t1 - t2;
    d[0] = rows ? (t10 + t11) * 4 : (t10 + t11 + 2) >> 2;
    d[4 * step] = rows ? (t10 - t11) * 4 : (t10 - t11 + 2) >> 2;
    const int z = (t12 + t13) * k0_541;
    d[2 * step] = (z + t13 * k0_765 + round) >> shift;
    d[6 * step] = (z - t12 * k1_847 + round) >> shift;
    const int z5 = (t4 + t6 + t5 + t7) * k1_175;
    const int z1 = -(t4 + t7) * k0_899, z2 = -(t5 + t6) * k2_562;
    const int z3 = -(t4 + t6) * k1_961 + z5, z4 = -(t5 + t7) * k0_390 + z5;
    d[7 * step] = (t4 * k0_298 + z1 + z3 + round) >> shift;
    d[5 * step] = (t5 * k2_053 + z2 + z4 + round) >> shift;
    d[3 * step] = (t6 * k3_072 + z2 + z3 + round) >> shift;
    d[step] = (t7 * k1_501 + z1 + z4 + round) >> shift;
}
#endif

// The levels of 8 x 8 samples in natural order: the DCT over the divisors, rounded to the nearest.
void Levels(const uint8_t* samples, size_t stride, const Divisors& divisors, int16_t* levels) {
#if RAYOMD_ENCODE_SSE2
    const __m128i zero = _mm_setzero_si128();
    const __m128i middle = _mm_set1_epi16(128);
    __m128i r[8];
    for (size_t y = 0; y < 8; y++) {
        r[y] = _mm_sub_epi16(_mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(samples + y * stride)), zero), middle);
    }
    Transpose(r);
    DctPass<true>(r);
    Transpose(r);
    DctPass<false>(r);
    // (n + d / 2) / d in whole numbers: for n below 2^16 half a unit more, times the inverse, never crosses one.
    const __m128 half = _mm_set1_ps(0.5f);
    const auto divide = [&](__m128i size, size_t at) {
        const __m128i whole = _mm_loadu_si128(reinterpret_cast<const __m128i*>(divisors.whole + at));
        const __m128 sum = _mm_cvtepi32_ps(_mm_add_epi32(size, _mm_srli_epi32(whole, 1)));
        return _mm_cvttps_epi32(_mm_mul_ps(_mm_add_ps(sum, half), _mm_loadu_ps(divisors.inverse + at)));
    };
    for (size_t y = 0; y < 8; y++) {
        const __m128i sign = _mm_srai_epi16(r[y], 15);
        const __m128i size = _mm_sub_epi16(_mm_xor_si128(r[y], sign), sign);
        const __m128i level = _mm_packs_epi32(divide(_mm_unpacklo_epi16(size, zero), y * 8), divide(_mm_unpackhi_epi16(size, zero), y * 8 + 4));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(levels + y * 8), _mm_sub_epi16(_mm_xor_si128(level, sign), sign));
    }
#else
    int d[64];
    for (size_t i = 0; i < 64; i++) d[i] = samples[i / 8 * stride + i % 8] - 128;
    for (int y = 0; y < 8; y++) DctPass(d + y * 8, 1, true);
    for (int x = 0; x < 8; x++) DctPass(d + x, 8, false);
    for (int i = 0; i < 64; i++) {
        const int size = d[i] < 0 ? -d[i] : d[i];
        const int level = (size + divisors.whole[i] / 2) / divisors.whole[i];
        levels[i] = static_cast<int16_t>(d[i] < 0 ? -level : level);
    }
#endif
}

// ---- entropy coding -----------------------------------------------------------------------------

inline bool Set(const std::atomic<bool>* cancel) { return cancel != nullptr && cancel->load(std::memory_order_relaxed); }

// Which of a block's levels are not 0, a bit each.
uint64_t NonZero(const int16_t* levels) {
    uint64_t mask = 0;
#if RAYOMD_ENCODE_SSE2
    for (int i = 0; i < 4; i++) {
        const __m128i* const p = reinterpret_cast<const __m128i*>(levels + i * 16);
        const __m128i none = _mm_cmpeq_epi8(_mm_packs_epi16(_mm_loadu_si128(p), _mm_loadu_si128(p + 1)), _mm_setzero_si128());
        mask |= static_cast<uint64_t>(~_mm_movemask_epi8(none) & 0xFFFF) << (i * 16);
    }
#else
    for (int i = 0; i < 64; i++) mask |= static_cast<uint64_t>(levels[i] != 0) << i;
#endif
    return mask;
}

// The bits a value takes, 0 for 0 (T.81's category).
int BitsOf(int value) {
    const unsigned size = static_cast<unsigned>(value < 0 ? -value : value);
#if defined(__GNUC__) || defined(__clang__)
    return size == 0 ? 0 : 32 - __builtin_clz(size);
#else
    int bits = 0;
    for (unsigned left = size; left != 0; left >>= 1) bits++;
    return bits;
#endif
}

unsigned LowestBit(uint64_t mask) {
#if defined(__GNUC__) || defined(__clang__)
    return static_cast<unsigned>(__builtin_ctzll(mask));
#else
    unsigned at = 0;
    for (; (mask & 1) == 0; mask >>= 1) at++;
    return at;
#endif
}

// The Huffman tables: DC of luminance and chrominance, then AC.
constexpr int kTables = 4;

// The extra bits a symbol of `table` announces.
constexpr int ExtraBits(int table, int symbol) { return table < 2 ? symbol : symbol & 15; }

// A block of `component` as symbols: put(table, symbol, the value of its extra bits). `dc` holds the DC of the
// component's last block. Of the levels only the DC and those in `mask` are read.
template <typename Put>
inline void CodeBlock(const int16_t* zigzag, uint64_t mask, int component, int (&dc)[3], const Put& put) {
    const int kind = component != 0;
    const auto coded = [](int value) { return value < 0 ? value - 1 : value; };
    const int difference = zigzag[0] - dc[component];
    dc[component] = zigzag[0];
    put(kind, BitsOf(difference), coded(difference));
    int last = 0;
    for (mask &= ~uint64_t(1); mask != 0; mask &= mask - 1) {
        const int at = static_cast<int>(LowestBit(mask));
        int run = at - last - 1;
        for (; run > 15; run -= 16) put(2 + kind, 0xF0, 0);
        put(2 + kind, run << 4 | BitsOf(zigzag[at]), coded(zigzag[at]));
        last = at;
    }
    if (last != 63) put(2 + kind, 0, 0);
}

// A block past the picture's edge, which fills up its MCU: flat, at the last block's DC, as libjpeg writes them.
template <typename Put>
inline void CodeFiller(int component, int (&dc)[3], const Put& put) {
    const int16_t flat[64] = { static_cast<int16_t>(dc[component]) };
    CodeBlock(flat, 1, component, dc, put);
}

struct HuffmanCode {
    uint8_t counts[17] = {};   // codes of each length
    uint8_t symbols[256] = {};
    int total = 0;
    uint16_t bits[256] = {};   // by symbol
    uint8_t length[256] = {};
};

using Counts = uint32_t[kTables][256];

// The best code of at most 16 bits for the symbols `counted`, ties broken as jpeg_gen_optimal_table does.
void MakeCode(const uint32_t (&counted)[256], HuffmanCode& code) {
    constexpr int kSymbols = 257;   // one more, so that no code is all ones
    constexpr int kLongest = 64;
    int64_t frequency[kSymbols];
    int size[kSymbols] = {};
    int next[kSymbols];
    std::copy(counted, counted + 256, frequency);
    frequency[256] = 1;
    std::fill(next, next + kSymbols, -1);
    // The rarest symbol but `except`, the last of equal ones; -1 for none.
    const auto rarest = [&](int except) {
        int found = -1;
        for (int i = 0; i < kSymbols; i++) {
            if (i != except && frequency[i] != 0 && (found < 0 || frequency[i] <= frequency[found])) found = i;
        }
        return found;
    };
    for (;;) {
        int a = rarest(-1);
        int b = rarest(a);
        if (b < 0) break;
        frequency[a] += frequency[b];
        frequency[b] = 0;
        for (size[a]++; next[a] >= 0; size[a]++) a = next[a];
        next[a] = b;
        for (size[b]++; next[b] >= 0; size[b]++) b = next[b];
    }
    int lengths[kLongest] = {};
    for (const int bits : size) lengths[std::min(bits, kLongest - 1)] += bits != 0;
    for (int length = kLongest - 1; length > 16; length--) {
        while (lengths[length] > 0) {
            int shorter = length - 2;
            while (lengths[shorter] == 0) shorter--;
            lengths[length] -= 2;
            lengths[length - 1]++;
            lengths[shorter + 1] += 2;
            lengths[shorter]--;
        }
    }
    int longest = 16;
    while (lengths[longest] == 0) longest--;
    lengths[longest]--;
    for (int length = 1; length <= 16; length++) code.counts[length] = static_cast<uint8_t>(lengths[length]);
    for (int length = 1; length < kLongest; length++) {
        for (int symbol = 0; symbol < 256; symbol++) {
            if (size[symbol] == length) code.symbols[code.total++] = static_cast<uint8_t>(symbol);
        }
    }
    unsigned bits = 0;
    for (int length = 1, at = 0; length <= 16; length++, bits <<= 1) {
        for (int i = 0; i < code.counts[length]; i++, at++) {
            code.bits[code.symbols[at]] = static_cast<uint16_t>(bits++);
            code.length[code.symbols[at]] = static_cast<uint8_t>(length);
        }
    }
}

// The entropy-coded bytes, a zero after each 0xFF, into room enough for all of them.
class BitWriter {
public:
    explicit BitWriter(char* at) : at_(at) {}
    // At most 27 bits: a code and its extra ones.
    void Put(uint32_t value, int count) {
        bits_ = bits_ << count | value;
        count_ += count;
        if (count_ < 32) return;
        count_ -= 32;
        const uint32_t word = static_cast<uint32_t>(bits_ >> count_);
        for (int shift = 24; shift >= 0; shift -= 8) Byte(static_cast<uint8_t>(word >> shift));
    }
    // What is left, filled up with ones; the byte after the last.
    char* Finish() {
        const int fill = (8 - count_ % 8) % 8;
        bits_ = bits_ << fill | ((1u << fill) - 1);
        for (count_ += fill; count_ > 0;) {
            count_ -= 8;
            Byte(static_cast<uint8_t>(bits_ >> count_));
        }
        return at_;
    }

private:
    void Byte(uint8_t byte) {
        *at_++ = static_cast<char>(byte);
        if (byte == 0xFF) *at_++ = 0;
    }
    char* at_;
    uint64_t bits_ = 0;
    int count_ = 0;
};

struct Frame {
    int width;
    int height;
    int components;
    const uint8_t* factors;           // h << 4 | v of each component
    const uint8_t (*divisors)[64];    // a table for luminance, one for chrominance, natural order
    std::string_view segments;
};

// The file of `frame`, whose symbols `counts` has: `write(put)` gives them again, in order, to put(table, symbol, value).
template <typename Write>
void WriteFile(const Frame& frame, const Counts& counts, std::string& out, const Write& write) {
    const auto segment = [&out](uint8_t marker, std::string_view body) {
        const size_t length = body.size() + 2;
        for (const size_t byte : { size_t(0xFF), size_t(marker), length >> 8, length & 0xFF }) out += static_cast<char>(byte);
        out += body;
    };
    const auto text = [](const uint8_t* bytes, size_t size) { return std::string_view(reinterpret_cast<const char*>(bytes), size); };
    const auto byte = [](int value) { return static_cast<uint8_t>(value & 0xFF); };
    out.assign("\xFF\xD8", 2);
    segment(0xE0, std::string_view("JFIF\0\1\1\0\0\1\0\1\0\0", 14));
    out += frame.segments;
    const int kinds = frame.components == 1 ? 1 : 2;
    for (int kind = 0; kind < kinds; kind++) {
        uint8_t body[65] = { byte(kind) };
        for (int i = 0; i < 64; i++) body[i + 1] = frame.divisors[kind][kNatural[i]];
        segment(0xDB, text(body, sizeof(body)));
    }
    uint8_t header[15] = { 8, byte(frame.height >> 8), byte(frame.height), byte(frame.width >> 8), byte(frame.width), byte(frame.components) };
    uint8_t scan[10] = { byte(frame.components) };
    for (int c = 0; c < frame.components; c++) {
        header[6 + c * 3] = scan[1 + c * 2] = byte(c + 1);
        header[7 + c * 3] = frame.factors[c];
        header[8 + c * 3] = byte(c != 0);
        scan[2 + c * 2] = byte(c != 0 ? 0x11 : 0);
    }
    scan[2 + frame.components * 2] = 63;   // all of the spectrum, from 0
    segment(0xC0, text(header, static_cast<size_t>(6 + frame.components * 3)));
    HuffmanCode codes[kTables];
    uint64_t bits = 0;
    for (int table = 0; table < kTables; table++) {
        if (table % 2 >= kinds) continue;
        HuffmanCode& code = codes[table];
        MakeCode(counts[table], code);
        for (int symbol = 0; symbol < 256; symbol++) {
            bits += static_cast<uint64_t>(counts[table][symbol]) * static_cast<uint64_t>(code.length[symbol] + ExtraBits(table, symbol));
        }
        uint8_t body[17 + 256] = { byte((table & 2) << 3 | (table & 1)) };
        std::copy(code.counts + 1, code.counts + 17, body + 1);
        std::copy(code.symbols, code.symbols + code.total, body + 17);
        segment(0xC4, text(body, static_cast<size_t>(17 + code.total)));
    }
    segment(0xDA, text(scan, static_cast<size_t>(4 + frame.components * 2)));
    const size_t head = out.size();
    out.resize(head + static_cast<size_t>(bits / 4) + 16);   // each byte may be 0xFF
    BitWriter writer(&out[head]);
    write([&](int table, int symbol, int value) {
        const int extra = ExtraBits(table, symbol);
        writer.Put(static_cast<uint32_t>(codes[table].bits[symbol]) << extra | (static_cast<uint32_t>(value) & ((1u << extra) - 1)),
            codes[table].length[symbol] + extra);
    });
    out.resize(static_cast<size_t>(writer.Finish() - out.data()));
    out += "\xFF\xD9";
}

} // namespace

bool EncodeJpeg(const uint8_t* const planes[3], int width, int height, int quality, std::string_view segments, std::string& out,
    const std::atomic<bool>* cancel, const uint16_t (*least)[64]) {
    constexpr int kLongestSide = 65500;   // libjpeg's
    if (width < 1 || height < 1 || width > kLongestSide || height > kLongestSide ||
        static_cast<uint64_t>(width) * static_cast<uint64_t>(height) > kMaxEncodedPixels) {
        return false;
    }
    uint8_t tables[2][64];
    Divisors divisors[2];
    quality = std::clamp(quality, 1, 100);
    const int scale = quality < 50 ? 5000 / quality : 200 - quality * 2;
    for (int kind = 0; kind < 2; kind++) {
        for (int i = 0; i < 64; i++) {
            int divisor = std::clamp(((kind != 0 ? kChrominance : kLuminance)[i] * scale + 50) / 100, 1, 255);
            if (least != nullptr) divisor = std::clamp<int>(least[kind][i], divisor, 255);
            tables[kind][i] = static_cast<uint8_t>(divisor);
            divisors[kind].whole[i] = divisor * 8;
            divisors[kind].inverse[i] = 1.0f / static_cast<float>(divisor * 8);
        }
    }
    struct Token {
        int16_t value;
        uint8_t symbol;
        uint8_t table;
    };
    std::vector<Token> tokens;
    tokens.reserve(static_cast<size_t>(width) * static_cast<size_t>(height) / 5 + 1024);
    Counts counts = {};
    int dc[3] = {};
    const auto put = [&](int table, int symbol, int value) {
        counts[table][symbol]++;
        tokens.push_back({ static_cast<int16_t>(value), static_cast<uint8_t>(symbol), static_cast<uint8_t>(table) });
    };
    // A block inside the picture; the last ones of a side repeat its edge.
    const auto block = [&](int component, int bx, int by) {
        const int w = component != 0 ? (width + 1) / 2 : width, h = component != 0 ? (height + 1) / 2 : height;
        const int left = bx * 8, top = by * 8;
        const uint8_t* const plane = planes[component];
        const uint8_t* samples = plane + static_cast<size_t>(top) * static_cast<size_t>(w) + left;
        size_t stride = static_cast<size_t>(w);
        uint8_t edge[64];
        if (left + 8 > w || top + 8 > h) {
            for (int i = 0; i < 64; i++) {
                const size_t row = static_cast<size_t>(std::min(h - 1, top + i / 8));
                edge[i] = plane[row * static_cast<size_t>(w) + static_cast<size_t>(std::min(w - 1, left + i % 8))];
            }
            samples = edge;
            stride = 8;
        }
        int16_t levels[64], zigzag[64];
        Levels(samples, stride, divisors[component != 0], levels);
        for (int i = 0; i < 64; i++) zigzag[i] = levels[kNatural[i]];
        CodeBlock(zigzag, NonZero(zigzag), component, dc, put);
    };
    const bool grey = planes[1] == nullptr;
    const int blocksW = (width + 7) / 8, blocksH = (height + 7) / 8;
    if (grey) {
        for (int y = 0; y < blocksH && !Set(cancel); y++) {
            for (int x = 0; x < blocksW; x++) block(0, x, y);
        }
    } else {
        for (int my = 0; my < (blocksH + 1) / 2 && !Set(cancel); my++) {
            for (int mx = 0; mx < (blocksW + 1) / 2; mx++) {
                for (int n = 0; n < 4; n++) {
                    const int x = mx * 2 + n % 2, y = my * 2 + n / 2;
                    if (x < blocksW && y < blocksH) block(0, x, y);
                    else CodeFiller(0, dc, put);
                }
                block(1, mx, my);
                block(2, mx, my);
            }
        }
    }
    if (Set(cancel)) return false;
    static constexpr uint8_t kGreyFactors[1] = { 0x11 }, kColourFactors[3] = { 0x22, 0x11, 0x11 };
    const Frame frame = { width, height, grey ? 1 : 3, grey ? kGreyFactors : kColourFactors, tables, segments };
    WriteFile(frame, counts, out, [&tokens](const auto& code) {
        for (const Token& token : tokens) code(token.table, token.symbol, token.value);
    });
    return true;
}

bool TurnLevels(const LevelPlane* planes, int components, int width, int height, int orientation, std::string_view segments,
    std::string& out, const std::atomic<bool>* cancel) {
    const bool turned = orientation >= 5;
    const bool mirrorX = MirrorsX(orientation), mirrorY = MirrorsY(orientation);
    if (components != 1 && components != 3) return false;
    // The one component of a grey picture is coded a block an MCU, whatever its factors say (T.81 A.2.2).
    const bool grey = components == 1;
    int h = 1, v = 1;
    int blocksPerMcu = 0;
    for (int c = 0; c < components && !grey; c++) {
        h = std::max(h, planes[c].h);
        v = std::max(v, planes[c].v);
        blocksPerMcu += planes[c].h * planes[c].v;
    }
    constexpr int kMostBlocks = 10;   // T.81 B.2.3
    if (blocksPerMcu > kMostBlocks) return false;
    const int mcusX = (width + 8 * h - 1) / (8 * h), mcusY = (height + 8 * v - 1) / (8 * v);
    if ((mirrorX && width % (8 * h) != 0) || (mirrorY && height % (8 * v) != 0)) return false;
    if (components == 3 && std::memcmp(planes[1].quant, planes[2].quant, 64 * sizeof(uint16_t)) != 0) return false;

    // For each place of the file's blocks the zigzag place its level goes to, and whether its sign changes.
    uint8_t to[64];
    int sign[64];
    for (int i = 0; i < 64; i++) {
        const int at = turned ? kNatural[i] % 8 * 8 + kNatural[i] / 8 : kNatural[i];
        to[at] = static_cast<uint8_t>(i);
        sign[at] = (mirrorX && at % 2 != 0) != (mirrorY && at / 8 % 2 != 0) ? -1 : 1;
    }
    uint8_t divisors[2][64];
    for (int kind = 0; kind < (grey ? 1 : 2); kind++) {
        for (int i = 0; i < 64; i++) {
            const uint16_t divisor = planes[kind].quant[turned ? i % 8 * 8 + i / 8 : i];
            if (divisor < 1 || divisor > 255) return false;
            divisors[kind][i] = static_cast<uint8_t>(divisor);
        }
    }
    uint8_t factors[3];
    for (int c = 0; c < components; c++) {
        factors[c] = static_cast<uint8_t>(grey ? 0x11 : turned ? planes[c].v << 4 | planes[c].h : planes[c].h << 4 | planes[c].v);
    }
    bool beyond = false;   // a level that 8-bit samples do not come to, which has no baseline code
    // Read twice, to count and to write: the levels are in memory already, and their symbols would take as much again.
    const auto blocks = [&](const auto& put) {
        int dc[3] = {};
        for (int my = 0; my < (turned ? mcusX : mcusY) && !Set(cancel); my++) {
            for (int mx = 0; mx < (turned ? mcusY : mcusX); mx++) {
                for (int c = 0; c < components; c++) {
                    const LevelPlane& plane = planes[c];
                    const int across = factors[c] >> 4, down = factors[c] & 15;
                    // The blocks of the file that hold some of the picture.
                    const int blocksW = grey ? mcusX : (width * plane.h + 8 * h - 1) / (8 * h);
                    const int blocksH = grey ? mcusY : (height * plane.v + 8 * v - 1) / (8 * v);
                    for (int n = 0; n < across * down; n++) {
                        const int x = mx * across + n % across, y = my * down + n / across;
                        int bx = turned ? y : x, by = turned ? x : y;
                        if (bx >= blocksW || by >= blocksH) {
                            CodeFiller(c, dc, put);
                            continue;
                        }
                        if (mirrorX) bx = blocksW - 1 - bx;
                        if (mirrorY) by = blocksH - 1 - by;
                        const size_t block = static_cast<size_t>(by) * static_cast<size_t>(plane.blocksW) + static_cast<size_t>(bx);
                        const int16_t* const in = plane.levels + block * 64;
                        int16_t zigzag[64];
                        zigzag[0] = in[0];
                        uint64_t mask = 0;
                        for (uint64_t left = NonZero(in); left != 0; left &= left - 1) {
                            const unsigned at = LowestBit(left);
                            const int level = in[at] * sign[at];
                            beyond = beyond || level < (at == 0 ? -1024 : -1023) || level > 1023;
                            zigzag[to[at]] = static_cast<int16_t>(level);
                            mask |= uint64_t(1) << to[at];
                        }
                        CodeBlock(zigzag, mask, c, dc, put);
                    }
                }
            }
        }
    };
    Counts counts = {};
    blocks([&counts](int table, int symbol, int) { counts[table][symbol & 0xFF]++; });   // a level beyond has no symbol
    if (beyond || Set(cancel)) return false;
    const Frame frame = { turned ? height : width, turned ? width : height, components, factors, divisors, segments };
    WriteFile(frame, counts, out, blocks);
    return !Set(cancel);   // else it may lack rows
}

} // namespace RayoMd::Raster
