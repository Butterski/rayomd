// SPDX-License-Identifier: Apache-2.0

#include "anchors.h"

#include "../common/string_growth.h"
#include "../common/text_utils.h"

#include <cstdint>

namespace TinyPdf::Internal {

namespace {

// The lower case JavaScript gives the capitals of Latin-1, Latin Extended-A, Greek, Cyrillic
// and Vietnamese, as GitHub's anchors have them. It has as many UTF-8 bytes as the capital.
uint32_t LowerCodePoint(uint32_t cp) {
    if ((cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) || (cp >= 0x391 && cp <= 0x3AB && cp != 0x3A2) ||
        (cp >= 0x410 && cp <= 0x42F)) {
        return cp + 32;
    }
    if (cp >= 0x400 && cp <= 0x40F) return cp + 80;
    if (cp == 0x178) return 0xFF;
    if (cp == 0x386) return 0x3AC;
    if (cp >= 0x388 && cp <= 0x38A) return cp + 37;
    if (cp == 0x38C) return 0x3CC;
    if (cp == 0x38E || cp == 0x38F) return cp + 63;
    if (cp >= 0x100 && cp <= 0x17E && cp != 0x130 && cp != 0x131 && cp != 0x138 && cp != 0x149) {
        // Capitals and small letters alternate; from Ĺ to ň and from Ź to ž the capitals are odd.
        const bool oddCapitals = (cp >= 0x139 && cp <= 0x148) || cp >= 0x179;
        return (cp & 1u) == (oddCapitals ? 1u : 0u) ? cp + 1 : cp;
    }
    if ((cp >= 0x1E00 && cp <= 0x1E95) || (cp >= 0x1EA0 && cp <= 0x1EFF)) return cp | 1u;
    return cp;
}

// Whether GitHub drops the character from an anchor: the punctuation and signs of Latin-1 (but
// ª µ º), general punctuation, currency signs, arrows, mathematical and technical signs, box
// drawing, shapes, dingbats, CJK and fullwidth punctuation, and emoji.
bool IsAnchorSign(uint32_t cp) {
    static constexpr uint32_t kRanges[][2] = {
        { 0x80, 0xA9 }, { 0xAB, 0xB4 }, { 0xB6, 0xB9 }, { 0xBB, 0xBF }, { 0xD7, 0xD7 }, { 0xF7, 0xF7 },
        { 0x2000, 0x206F }, { 0x20A0, 0x20CF }, { 0x2190, 0x245F }, { 0x2500, 0x2BFF }, { 0x3000, 0x3004 },
        { 0x3008, 0x3020 }, { 0xFF01, 0xFF0F }, { 0xFF1A, 0xFF20 }, { 0xFF3B, 0xFF40 }, { 0xFF5B, 0xFF65 },
        { 0x1F000, 0x1FAFF },
    };
    for (const auto& range : kRanges) {
        if (cp >= range[0] && cp <= range[1]) return true;
    }
    return false;
}

// What an ASCII byte becomes in an anchor: itself (a to z, digits, '_', '-'), its lower case, '-' for
// a space, or 0 where it is dropped.
struct SlugBytes {
    char of[128] = {};
    constexpr SlugBytes() {
        for (int ch = 0; ch < 128; ch++) {
            if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') of[ch] = static_cast<char>(ch);
            else if (ch >= 'A' && ch <= 'Z') of[ch] = static_cast<char>(ch + 32);
            else if (ch == ' ') of[ch] = '-';
        }
    }
};
constexpr SlugBytes kSlugBytes;

} // namespace

std::string HeadingSlug(std::string_view text) {
    // A byte gives at most one, a character as many as it has, but İ (two bytes) three.
    std::string slug;
    ResizeForOverwrite(slug, text.size() + text.size() / 2 + 2);
    char* const begin = &slug[0];
    char* out = begin;
    for (size_t at = 0; at < text.size();) {
        const unsigned char ch = (unsigned char)text[at];
        if (ch < 0x80) {
            at++;
            const char mapped = kSlugBytes.of[ch];
            *out = mapped;
            out += mapped != 0;
            continue;
        }
        uint32_t cp = 0;
        size_t length = 1;
        if (!RayoMd::Text::DecodeUtf8(text, at, cp, length)) {
            at++;
            continue;
        }
        at += length;
        if (IsAnchorSign(cp)) continue;
        if (cp == 0x130) {
            out[0] = 'i';               // İ: an i and a combining dot above
            out[1] = '\xCC';
            out[2] = '\x87';
            out += 3;
            continue;
        }
        cp = LowerCodePoint(cp);
        for (size_t index = length; index-- > 1; cp >>= 6) out[index] = (char)(0x80 | (cp & 0x3F));
        out[0] = (char)((length == 2 ? 0xC0 : length == 3 ? 0xE0 : 0xF0) | cp);
        out += length;
    }
    slug.resize(static_cast<size_t>(out - begin));
    return slug;
}

std::string LowerCase(std::string_view text) {
    std::string lower(text);
    for (size_t at = 0; at < lower.size();) {
        uint32_t cp = 0;
        size_t length = 1;
        const unsigned char ch = static_cast<unsigned char>(lower[at]);
        if (ch < 0x80) {
            if (ch >= 'A' && ch <= 'Z') lower[at] = static_cast<char>(ch + 32);
        } else if (RayoMd::Text::DecodeUtf8(lower, at, cp, length)) {
            const uint32_t small = LowerCodePoint(cp);
            if (small != cp) {
                cp = small;
                for (size_t index = length; index-- > 1; cp >>= 6) lower[at + index] = static_cast<char>(0x80 | (cp & 0x3F));
                lower[at] = static_cast<char>((length == 2 ? 0xC0 : 0xE0) | cp);
            }
        } else {
            length = 1;
        }
        at += length;
    }
    return lower;
}

std::string PercentDecoded(std::string_view text) {
    const auto digit = [](char ch) {
        return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
    };
    std::string out;
    out.reserve(text.size());
    for (size_t at = 0; at < text.size(); at++) {
        if (text[at] == '%' && at + 2 < text.size() && digit(text[at + 1]) >= 0 && digit(text[at + 2]) >= 0) {
            out += (char)(digit(text[at + 1]) * 16 + digit(text[at + 2]));
            at += 2;
        } else {
            out += text[at];
        }
    }
    return out;
}

} // namespace TinyPdf::Internal
