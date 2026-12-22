// SPDX-License-Identifier: Apache-2.0
#include "large_room.h"

#include <cstdint>

#ifdef __linux__
#include <sys/mman.h>
#endif

namespace RayoMd::Memory {

void* LargeRoom(size_t bytes, size_t& got) {
#ifdef __linux__
    constexpr size_t kHugePage = size_t(2) << 20;
    if (bytes >= kHugePage / 2 && bytes <= SIZE_MAX - kHugePage) {
        const size_t rounded = (bytes + kHugePage - 1) & ~(kHugePage - 1);
        if (void* const room = std::aligned_alloc(kHugePage, rounded)) {
            madvise(room, rounded, MADV_HUGEPAGE);
            got = rounded;
            return room;
        }
    }
#endif
    void* const room = std::malloc(bytes);
    got = room != nullptr ? bytes : 0;
    return room;
}

} // namespace RayoMd::Memory
