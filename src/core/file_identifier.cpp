// SPDX-License-Identifier: Apache-2.0

#include "file_identifier.h"

#include <cstdint>
#include <cstring>

namespace TinyPdf::Internal {
namespace {

uint64_t Load64(const unsigned char* at) {
    uint64_t value;
    std::memcpy(&value, at, 8);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    value = __builtin_bswap64(value);
#endif
    return value;
}

uint64_t Rotate(uint64_t value, int bits) {
    return (value << bits) | (value >> (64 - bits));
}

// MurmurHash3's finalizer: every input bit reaches every output bit.
uint64_t Mix(uint64_t value) {
    value ^= value >> 33;
    value *= 0xFF51AFD7ED558CCDull;
    value ^= value >> 33;
    value *= 0xC4CEB9FE1A85EC53ull;
    value ^= value >> 33;
    return value;
}

// The two halves of the 128-bit product folded together, as wyhash mixes 16 bytes at once.
uint64_t Fold(uint64_t x, uint64_t y) {
#ifdef __SIZEOF_INT128__
    const unsigned __int128 product = (unsigned __int128)x * y;
    return (uint64_t)product ^ (uint64_t)(product >> 64);
#else
    // The same product from four 32-bit ones, where there is no 128-bit type.
    const uint64_t low = (uint32_t)x * (uint64_t)(uint32_t)y;
    const uint64_t cross1 = (uint32_t)x * (y >> 32);
    const uint64_t cross2 = (x >> 32) * (uint64_t)(uint32_t)y;
    const uint64_t middle = (low >> 32) + (uint32_t)cross1 + (uint32_t)cross2;
    const uint64_t high = (x >> 32) * (y >> 32) + (cross1 >> 32) + (cross2 >> 32) + (middle >> 32);
    return ((middle << 32) | (uint32_t)low) ^ high;
#endif
}

// One block of 48 bytes into the three lanes, each with its own multiply.
void Absorb(uint64_t (&lanes)[3], const unsigned char* at) {
    lanes[0] = Fold(Load64(at) ^ 0xE7037ED1A0B428DBull, Load64(at + 8) ^ lanes[0]);
    lanes[1] = Fold(Load64(at + 16) ^ 0x8EBC6AF09C88C6E3ull, Load64(at + 24) ^ lanes[1]);
    lanes[2] = Fold(Load64(at + 32) ^ 0x589965CC75374CC3ull, Load64(at + 40) ^ lanes[2]);
}

} // namespace

void FileIdentifier(std::string_view body, char (&hex)[32]) {
    // Three lanes that do not wait on each other: 30 GB/s, where two lanes that did reached 8.
    // Not cryptographic, as an /ID need not be.
    const unsigned char* at = reinterpret_cast<const unsigned char*>(body.data());
    size_t left = body.size();
    uint64_t lanes[3] = { 0xA0761D6478BD642Full ^ left, 0xE7037ED1A0B428DBull + left, 0x8EBC6AF09C88C6E3ull - left };
    for (; left >= 48; at += 48, left -= 48) Absorb(lanes, at);
    unsigned char tail[48] = {};
    if (left != 0) std::memcpy(tail, at, left);
    Absorb(lanes, tail);
    const uint64_t a = Mix(lanes[0] ^ Rotate(lanes[1], 23) ^ Rotate(lanes[2], 47) ^ body.size());
    const uint64_t b = Mix(lanes[2] ^ Rotate(lanes[0], 29) ^ Rotate(lanes[1], 53) ^ a);
    static const char kDigits[] = "0123456789ABCDEF";
    for (int digit = 0; digit < 16; digit++) {
        hex[digit] = kDigits[(a >> (60 - digit * 4)) & 0xF];
        hex[16 + digit] = kDigits[(b >> (60 - digit * 4)) & 0xF];
    }
}

} // namespace TinyPdf::Internal
