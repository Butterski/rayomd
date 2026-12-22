// SPDX-License-Identifier: Apache-2.0
#include "packed_parts.h"

#include "flate.h"

namespace TinyPdf::Internal {
namespace {

struct PackedPart {
    uint32_t size;     // of the part
    uint32_t crc;      // its CRC-32
    uint32_t adler;    // and Adler-32
    uint32_t packed;   // bytes of its DEFLATE data in kPackedBytes, after those of the parts before it
};

#include "packed_parts.inc"

} // namespace

std::string_view FindPackedPart(std::string_view data, uint32_t crc) {
    size_t at = 0;
    for (const PackedPart& part : kPackedParts) {
        if (part.size == data.size() && part.crc == crc &&
            RayoMd::Flate::Adler32(reinterpret_cast<const uint8_t*>(data.data()), data.size()) == part.adler) {
            return std::string_view(reinterpret_cast<const char*>(kPackedBytes) + at, part.packed);
        }
        at += part.packed;
    }
    return {};
}

} // namespace TinyPdf::Internal
