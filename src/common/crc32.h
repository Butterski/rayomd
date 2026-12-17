// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <cstdint>

namespace RayoMd {

// The CRC-32 of ZIP and PNG (polynomial 0xEDB88320, reflected, complemented before and after) of
// `size` bytes. Pass a result back as `crc` to continue over more bytes. From 64 bytes by folding
// with carry-less multiplication where the CPU has it (x86-64, asked once), else slice-by-8, whose
// tables are made on first use.
uint32_t Crc32(const uint8_t* data, size_t size, uint32_t crc = 0);

// Slice-by-8 alone: the reference the core tests hold the folding to.
uint32_t Crc32Portable(const uint8_t* data, size_t size, uint32_t crc = 0);

} // namespace RayoMd
