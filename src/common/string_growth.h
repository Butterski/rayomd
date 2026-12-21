// SPDX-License-Identifier: Apache-2.0

#pragma once

// Growth of a std::string without filling it (C++23's resize_and_overwrite, which C++17 lacks):
// with libstdc++ the length is set through its private `_M_set_length`, named in an explicit
// instantiation, where access is not checked; the bytes between the old and the new size are the
// caller's to write. Other libraries fill them (`resize`) and leave RAYOMD_STRING_SET_LENGTH
// undefined. Each translation unit has its own copy (an unnamed namespace), as an explicit
// instantiation of a named template may appear only once a program.

#include "compiler.h"

#include <cstddef>
#include <string>

#if defined(__GLIBCXX__) && defined(_GLIBCXX_USE_CXX11_ABI) && _GLIBCXX_USE_CXX11_ABI
#define RAYOMD_STRING_SET_LENGTH 1
namespace {
void SetStringLength(std::string& text, size_t size);
template <void (std::string::*SetLength)(std::string::size_type)>
struct StringLengthAccess {
    friend void SetStringLength(std::string& text, size_t size) { (text.*SetLength)(size); }
};
template struct StringLengthAccess<&std::string::_M_set_length>;
} // namespace
#endif

// Makes `text` `size` bytes long; what lies past its old size is the caller's to write.
static RAYOMD_HOT_INLINE void ResizeForOverwrite(std::string& text, size_t size) {
#ifdef RAYOMD_STRING_SET_LENGTH
    if (size > text.capacity()) text.reserve(size);
    SetStringLength(text, size);
#else
    text.resize(size);
#endif
}
