// SPDX-License-Identifier: Apache-2.0

#include "crc32.h"

#include <cstring>

// Folding where GCC or Clang can compile PCLMULQDQ for one function: the build stays baseline
// x86-64 and the CPU is asked once.
#if (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
#include "cpu_features.h"

#include <emmintrin.h>
#include <wmmintrin.h>
#define RAYOMD_CRC_FOLD 1
#define RAYOMD_PCLMUL __attribute__((target("pclmul")))
#endif

namespace RayoMd {
namespace {

struct Crc32Tables {
    uint32_t table[8][256];

    Crc32Tables() {
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t crc = n;
            for (int bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
            table[0][n] = crc;
        }
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t crc = table[0][n];
            for (int k = 1; k < 8; k++) {
                crc = table[0][crc & 0xFF] ^ (crc >> 8);
                table[k][n] = crc;
            }
        }
    }
};

// The register (not complemented) after `size` more bytes.
uint32_t Slice8(const uint8_t* data, size_t size, uint32_t crc) {
    // Made on first use, not 8 KB of .rodata in every binary.
    static const Crc32Tables tables;
    const auto& t = tables.table;
    while (size >= 8) {
        uint32_t low;
        uint32_t high;
        std::memcpy(&low, data, 4);
        std::memcpy(&high, data + 4, 4);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        low = __builtin_bswap32(low);
        high = __builtin_bswap32(high);
#endif
        low ^= crc;
        crc = t[7][low & 0xFF] ^ t[6][(low >> 8) & 0xFF] ^ t[5][(low >> 16) & 0xFF] ^ t[4][low >> 24] ^
            t[3][high & 0xFF] ^ t[2][(high >> 8) & 0xFF] ^ t[1][(high >> 16) & 0xFF] ^ t[0][high >> 24];
        data += 8;
        size -= 8;
    }
    while (size-- > 0) crc = t[0][(crc ^ *data++) & 0xFF] ^ (crc >> 8);
    return crc;
}

#if RAYOMD_CRC_FOLD
inline __m128i Load(const uint8_t* at) {
    return _mm_loadu_si128(reinterpret_cast<const __m128i*>(at));
}

// 128 bits moved forward by the distance whose constants `k` holds, added to the next 128.
RAYOMD_PCLMUL inline __m128i FoldInto(__m128i bits, __m128i k, __m128i next) {
    return _mm_xor_si128(_mm_xor_si128(_mm_clmulepi64_si128(bits, k, 0x00), _mm_clmulepi64_si128(bits, k, 0x11)), next);
}

// The register after `size` bytes, a multiple of 16 and at least 16: from 64 on four lanes of 128 bits
// folded 64 bytes a step, then into one, then reduced to 32 bits by Barrett's method (Intel,
// "Fast CRC Computation for Generic Polynomials Using PCLMULQDQ Instruction", 2009). The
// constants are those of Linux's crc32-pclmul for this polynomial: x^n mod P for the distances
// folded, then P and the quotient for the reduction.
RAYOMD_PCLMUL uint32_t Fold(const uint8_t* data, size_t size, uint32_t crc) {
    const __m128i k1k2 = _mm_set_epi64x(0x1C6E41596, 0x154442BD4);
    const __m128i k3k4 = _mm_set_epi64x(0x0CCAA009E, 0x1751997D0);
    const __m128i k5 = _mm_set_epi64x(0, 0x163CD6124);
    const __m128i poly = _mm_set_epi64x(0x1F7011641, 0x1DB710641);
    const __m128i low32 = _mm_set_epi32(0, 0, 0, -1);
    __m128i x1 = _mm_xor_si128(Load(data), _mm_cvtsi32_si128(static_cast<int>(crc)));
    if (size >= 64) {
        __m128i x2 = Load(data + 16);
        __m128i x3 = Load(data + 32);
        __m128i x4 = Load(data + 48);
        for (data += 64, size -= 64; size >= 64; data += 64, size -= 64) {
            x1 = FoldInto(x1, k1k2, Load(data));
            x2 = FoldInto(x2, k1k2, Load(data + 16));
            x3 = FoldInto(x3, k1k2, Load(data + 32));
            x4 = FoldInto(x4, k1k2, Load(data + 48));
        }
        x1 = FoldInto(x1, k3k4, x2);
        x1 = FoldInto(x1, k3k4, x3);
        x1 = FoldInto(x1, k3k4, x4);
    } else {
        data += 16;
        size -= 16;
    }
    for (; size >= 16; data += 16, size -= 16) x1 = FoldInto(x1, k3k4, Load(data));
    // 128 bits to 96 (with the 32 zero bits a CRC appends), then to 64.
    x1 = _mm_xor_si128(_mm_srli_si128(x1, 8), _mm_clmulepi64_si128(k3k4, x1, 0x01));
    x1 = _mm_xor_si128(_mm_srli_si128(x1, 4), _mm_clmulepi64_si128(_mm_and_si128(x1, low32), k5, 0x00));
    __m128i t = _mm_clmulepi64_si128(_mm_and_si128(x1, low32), poly, 0x10);
    t = _mm_clmulepi64_si128(_mm_and_si128(t, low32), poly, 0x00);
    return static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_srli_si128(_mm_xor_si128(x1, t), 4)));
}

// The register after the few bytes the folding leaves, half a byte a step: slice-by-8's 8 KB of tables
// took a process whose parts all fold 20,000 instructions and two pages.
uint32_t Tail(const uint8_t* data, size_t size, uint32_t crc) {
    static constexpr uint32_t kHalves[16] = { 0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
        0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C };
    for (; size > 0; size--) {
        crc ^= *data++;
        crc = kHalves[crc & 15] ^ (crc >> 4);
        crc = kHalves[crc & 15] ^ (crc >> 4);
    }
    return crc;
}
#endif

// The product modulo the polynomial; the coefficient of x^0 is the top bit.
uint32_t Times(uint32_t a, uint32_t b) {
    uint32_t product = 0;
    for (; a != 0; a <<= 1) {
        product ^= b & (0u - (a >> 31));
        b = b >> 1 ^ (0xEDB88320u & (0u - (b & 1u)));
    }
    return product;
}

} // namespace

uint32_t Crc32(const uint8_t* data, size_t size, uint32_t crc) {
    crc = ~crc;
#if RAYOMD_CRC_FOLD
    static const bool fold = Cpu::HasPclmul();
    if (fold) {
        const size_t folded = size & ~size_t(15);
        if (folded != 0) crc = Fold(data, folded, crc);
        return ~Tail(data + folded, size - folded, crc);
    }
#endif
    return ~Slice8(data, size, crc);
}

uint32_t Crc32Combine(uint32_t first, uint32_t second, uint64_t secondSize) {
    // The bytes after the first piece multiply its register by x^8 each.
    for (uint32_t power = uint32_t(1) << 23; secondSize != 0; secondSize >>= 1) {   // x^8, then its squares
        if (secondSize & 1) first = Times(power, first);
        power = Times(power, power);
    }
    return first ^ second;
}

uint32_t Crc32Append(uint32_t first, uint32_t second, uint32_t shift) {
    return Times(first, shift) ^ second;
}

uint32_t Crc32Portable(const uint8_t* data, size_t size, uint32_t crc) {
    return ~Slice8(data, size, ~crc);
}

} // namespace RayoMd
