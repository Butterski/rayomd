// SPDX-License-Identifier: Apache-2.0

#pragma once

// The text strings of a tagged PDF's structure tree (ISO 32000-1, 7.9.2.2): what a figure, a formula or a link says.
// Built at -Os.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace TinyPdf::Internal {

// The UTF-16 code units of a link's text kept for its /Contents, and of an /Alt.
inline constexpr size_t kMaxTextUnits = 1000;

// `codePoint` as UTF-16, unless `text` has `most` units; U+FEFF and U+FFFE, which a text string must not
// begin with or hold as text, and controls are left out.
void AppendUnit(std::u16string& text, uint32_t codePoint, size_t most = kMaxTextUnits);
std::u16string Utf16(std::string_view utf8, size_t most = kMaxTextUnits);

// The first `units` of `text`, without half of a character.
std::u16string_view First(std::u16string_view text, size_t units);

// Printable ASCII, which PDFDocEncoding shares, as a literal string, one byte a character; else UTF-16BE with its
// byte order mark, as hex.
void AppendTextString(std::string& out, std::u16string_view text);

} // namespace TinyPdf::Internal
