// SPDX-License-Identifier: Apache-2.0
#pragma once

// Room for buffers of a megabyte and more: on Linux on 2 MB pages (transparent huge pages in "madvise" or
// "always" mode), which a fresh process faults in once where it would 512 times.

#include <cstddef>
#include <cstdlib>
#include <new>
#include <utility>

namespace RayoMd::Memory {

// At least `bytes` bytes, `got` how many, for std::free; null when they cannot be had. Not cleared.
void* LargeRoom(size_t bytes, size_t& got);

// An allocator for a vector of plain values in such room that are all written before they are read: resize
// does not fill it.
template <typename T>
struct LargeRoomAllocator {
    using value_type = T;

    LargeRoomAllocator() = default;
    template <typename U>
    LargeRoomAllocator(const LargeRoomAllocator<U>&) {}

    T* allocate(size_t count) {
        size_t got = 0;
        void* const room = count <= static_cast<size_t>(-1) / sizeof(T) ? LargeRoom(count * sizeof(T), got) : nullptr;
        // As without memory anywhere else: operator new says so and ends the process.
        if (room == nullptr) ::operator delete(::operator new(static_cast<size_t>(-1) / 2));
        return static_cast<T*>(room);
    }
    void deallocate(T* room, size_t) { std::free(room); }
    template <typename U>
    void construct(U* at) { ::new (static_cast<void*>(at)) U; }
    template <typename U, typename... Args>
    void construct(U* at, Args&&... args) { ::new (static_cast<void*>(at)) U(std::forward<Args>(args)...); }

    bool operator==(const LargeRoomAllocator&) const { return true; }
    bool operator!=(const LargeRoomAllocator&) const { return false; }
};

} // namespace RayoMd::Memory
