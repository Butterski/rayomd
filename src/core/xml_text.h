// SPDX-License-Identifier: Apache-2.0

#pragma once

// The text of the XML documents the package formats write (EPUB's chapters and package documents,
// DOCX's parts): literals, character data and attribute values escaped, and decimal numbers.
// Built at -Os.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace TinyPdf::Internal {

// `literal` appended with its length known when compiled: at -Os `out += "..."` calls strlen,
// 3 % of an EPUB build of text.
template <size_t N>
inline void Lit(std::string& out, const char (&literal)[N]) {
    out.append(literal, N - 1);
}

// `text` as XML character data, or in an attribute value with `attribute`: & < > (and ")
// escaped, a byte that is not UTF-8 as U+FFFD, and what XML and HTML forbid or discourage left
// out (C0 controls but tab, LF and CR, so the parser's \x01 to \x03 too; DEL, C1 controls,
// U+FFFE, U+FFFF). Printable ASCII is copied 16 bytes a step (SSE2).
void AppendXmlText(std::string& out, std::string_view text, bool attribute = false);

// `value` in decimal, with leading zeros to `width` digits.
void AppendUnsigned(std::string& out, uint64_t value, int width = 0);

} // namespace TinyPdf::Internal
