// SPDX-License-Identifier: Apache-2.0

#include "text_string.h"

#include "../common/text_utils.h"

#include <algorithm>
#include <cstring>

#if defined(RAYOMD_TEXT_SSE2)
#include <emmintrin.h>
#endif

namespace TinyPdf::Internal {

void AppendUnit(std::u16string& text, uint32_t codePoint, size_t most) {
    if (text.size() + 2 > most || codePoint < 0x20 || codePoint == 0xFEFF || codePoint == 0xFFFE) return;
    if (codePoint < 0x10000) {
        text += static_cast<char16_t>(codePoint);
    } else {
        codePoint -= 0x10000;
        text += static_cast<char16_t>(0xD800 + (codePoint >> 10));
        text += static_cast<char16_t>(0xDC00 + (codePoint & 0x3FF));
    }
}

std::u16string Utf16(std::string_view utf8, size_t most) {
    std::u16string text;
    text.reserve(std::min(utf8.size(), most));
    for (size_t at = 0; at < utf8.size();) {
        uint32_t codePoint = static_cast<unsigned char>(utf8[at]);
        size_t length = 1;
        if (codePoint >= 0x80 && !RayoMd::Text::DecodeUtf8(utf8, at, codePoint, length)) codePoint = 0xFFFD;
        AppendUnit(text, codePoint, most);
        at += length;
    }
    return text;
}

std::u16string_view First(std::u16string_view text, size_t units) {
    if (units >= text.size()) return text;
    if (units > 0 && text[units - 1] >= 0xD800 && text[units - 1] < 0xDC00) units--;
    return text.substr(0, units);
}

void AppendTextString(std::string& out, std::u16string_view text) {
    static const char kHex[] = "0123456789ABCDEF";
    const size_t start = out.size();
    const bool ascii = std::all_of(text.begin(), text.end(), [](char16_t unit) { return unit >= 0x20 && unit < 0x7F; });
    if (ascii) {
        out.resize(start + 2 + text.size() * 2);
        char* at = &out[start];
        *at++ = '(';
        for (const char16_t unit : text) {
            if (unit == '(' || unit == ')' || unit == '\\') *at++ = '\\';
            *at++ = static_cast<char>(unit);
        }
        *at++ = ')';
        out.resize(static_cast<size_t>(at - out.data()));
        return;
    }
    out.resize(start + 6 + text.size() * 4);
    char* at = &out[start];
    memcpy(at, "<FEFF", 5);
    at += 5;
    size_t done = 0;
#if defined(RAYOMD_TEXT_SSE2)
    // Eight units a step: each byte's halves side by side, the high unit's byte first, then 0 to 15 as digits.
    const __m128i low = _mm_set1_epi8(0x0F);
    const auto digits = [](__m128i halves) {
        const __m128i letters = _mm_and_si128(_mm_cmpgt_epi8(halves, _mm_set1_epi8(9)), _mm_set1_epi8('A' - '0' - 10));
        return _mm_add_epi8(_mm_add_epi8(halves, _mm_set1_epi8('0')), letters);
    };
    for (; text.size() - done >= 8; done += 8, at += 32) {
        const __m128i units = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text.data() + done));
        const __m128i bytes = _mm_or_si128(_mm_slli_epi16(units, 8), _mm_srli_epi16(units, 8));
        const __m128i high = _mm_and_si128(_mm_srli_epi16(bytes, 4), low);
        const __m128i rest = _mm_and_si128(bytes, low);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(at), digits(_mm_unpacklo_epi8(high, rest)));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(at + 16), digits(_mm_unpackhi_epi8(high, rest)));
    }
#endif
    for (const char16_t unit : text.substr(done)) {
        for (int shift = 12; shift >= 0; shift -= 4) *at++ = kHex[(unit >> shift) & 0xF];
    }
    *at = '>';
}

} // namespace TinyPdf::Internal
