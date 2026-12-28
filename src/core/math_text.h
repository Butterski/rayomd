// SPDX-License-Identifier: Apache-2.0

#pragma once

// The characters of a formula's nodes (math_parser.h) in Unicode, for the outputs that write its
// structure instead of a layout: Office Math (omml.cpp) and MathML (mathml.cpp). Built at -Os.

#include <cstddef>
#include <cstdint>
#include <string>

namespace TinyPdf::Internal {

// A MathDelimiter as text; empty for kDelimNone and anything else.
const char* DelimiterText(unsigned delimiter);
// A MathAccent as the combining character LibreOffice's imports know (hat, check, tilde, acute,
// grave, dot, two dots, breve, bar, ring, vector, three dots, wide hat, wide tilde).
const char* AccentText(unsigned accent);
// The negated form Unicode has of a relation (≰ of ≤), 0 for none.
uint32_t NegatedRelation(uint32_t cp);

// `cp` as UTF-8 into `bytes`; returns its length.
inline size_t EncodeUtf8(uint32_t cp, char* bytes) {
    if (cp < 0x80) {
        bytes[0] = static_cast<char>(cp);
        return 1;
    }
    if (cp < 0x800) {
        bytes[0] = static_cast<char>(0xC0 | (cp >> 6));
        bytes[1] = static_cast<char>(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        bytes[0] = static_cast<char>(0xE0 | (cp >> 12));
        bytes[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        bytes[2] = static_cast<char>(0x80 | (cp & 0x3F));
        return 3;
    }
    bytes[0] = static_cast<char>(0xF0 | (cp >> 18));
    bytes[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    bytes[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    bytes[3] = static_cast<char>(0x80 | (cp & 0x3F));
    return 4;
}

inline void AppendUtf8(std::string& out, uint32_t cp) {
    char bytes[4];
    out.append(bytes, EncodeUtf8(cp, bytes));
}

inline bool IsDigit(uint32_t cp) {
    return cp >= '0' && cp <= '9';
}
inline bool IsLatin(uint32_t cp) {
    return (cp | 0x20) >= 'a' && (cp | 0x20) <= 'z';
}
// A Latin or Greek letter: Office Math and MathML set a single one in italic unless told otherwise.
inline bool IsMathLetter(uint32_t cp) {
    return IsLatin(cp) || (cp >= 0x391 && cp <= 0x3A9) ||
        (cp >= 0x3B1 && cp <= 0x3C9) || cp == 0x3D1 || cp == 0x3D5 || cp == 0x3D6 || cp == 0x3F0 || cp == 0x3F1 ||
        cp == 0x3F5;
}

} // namespace TinyPdf::Internal
