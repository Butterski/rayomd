// SPDX-License-Identifier: Apache-2.0

#include "crc32.h"

#include <cstring>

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

} // namespace

uint32_t Crc32(const uint8_t* data, size_t size, uint32_t crc) {
    // Made on first use, not 8 KB of .rodata in every binary.
    static const Crc32Tables tables;
    const auto& t = tables.table;
    crc = ~crc;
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
    return ~crc;
}

} // namespace RayoMd
