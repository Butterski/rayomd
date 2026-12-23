// SPDX-License-Identifier: Apache-2.0
#include "packed_parts.h"

#include <cstddef>

namespace TinyPdf::Internal {
namespace {

#include "packed_parts.inc"

} // namespace

const PackedPart* FindPacked(KnownPart part) {
    const size_t index = static_cast<size_t>(part);
    return index < sizeof(kPackedParts) / sizeof(kPackedParts[0]) && kPackedParts[index].packed != 0 ? &kPackedParts[index] : nullptr;
}

std::string_view PackedBytes(const PackedPart& part) {
    return std::string_view(reinterpret_cast<const char*>(kPackedBytes) + part.at, part.packed);
}

} // namespace TinyPdf::Internal
