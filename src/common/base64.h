// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>

namespace RayoMd {

// The bytes base64 (RFC 4648, with padding) takes for `size` bytes.
constexpr uint64_t Base64Size(uint64_t size) {
    return (size + 2) / 3 * 4;
}

// Writes Base64Size(size) bytes, the base64 of `data`, to `out`; returns their end. 24 bytes a step
// with AVX2 where the CPU has it (asked once), else three by a table.
char* EncodeBase64(const uint8_t* data, size_t size, char* out);

// The table alone: the reference the core tests hold the vector code to.
char* EncodeBase64Portable(const uint8_t* data, size_t size, char* out);

} // namespace RayoMd
