// SPDX-License-Identifier: Apache-2.0

#include "text_way.h"

#include "markdown_parser.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define RAYOMD_WAY_SSE2 1
#endif

namespace TinyPdf::Internal {
namespace {

constexpr size_t kWayBytes = 256;   // of a paragraph that are looked at, and
constexpr int kWayBlocks = 32;      // the blocks for one answer: those inside others are asked for each

// The first bytes of U+0580 to U+07FF: the end of Armenian, then Hebrew, Arabic, Syriac, Thaana and N'Ko.
constexpr unsigned char kFirstLead = 0xD6, kLastLead = 0xDF;

TextWay WayOfBlocks(const std::vector<Block>& blocks, bool fromRight, int& left);

TextWay WayOfBlock(const Block& block, bool fromRight, int& left) {
    if (block.type == BlockType::Code || block.type == BlockType::MathBlock || block.type == BlockType::Image) return TextWay::None;
    if (block.type != BlockType::Table) {
        const TextWay way = WayOf(std::string_view(block.text), fromRight);
        return way != TextWay::None ? way : WayOfBlocks(block.children, fromRight, left);
    }
    TextWay way = TextWay::None;
    for (size_t column = 0; !block.rows.empty() && column < block.rows[0].size() && way == TextWay::None && left-- > 0; column++) {
        way = WayOf(block.rows[0][column], fromRight);
    }
    return way;
}

TextWay WayOfBlocks(const std::vector<Block>& blocks, bool fromRight, int& left) {
    TextWay way = TextWay::None;
    for (size_t index = 0; index < blocks.size() && way == TextWay::None && left-- > 0; index++) {
        way = WayOfBlock(blocks[index], fromRight, left);
    }
    return way;
}

} // namespace

bool MayRunFromRight(std::string_view text) {
    size_t at = 0;
#ifdef RAYOMD_WAY_SSE2
    // Less the first lead, the leads are the least bytes: the least of 64 tell of all.
    const __m128i first = _mm_set1_epi8(static_cast<char>(kFirstLead));
    const __m128i span = _mm_set1_epi8(static_cast<char>(kLastLead - kFirstLead));
    const auto less = [&](size_t offset) {
        return _mm_sub_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(text.data() + at + offset)), first);
    };
    for (; at + 64 <= text.size(); at += 64) {
        const __m128i least = _mm_min_epu8(_mm_min_epu8(less(0), less(16)), _mm_min_epu8(less(32), less(48)));
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_min_epu8(least, span), least)) != 0) return true;
    }
    for (; at + 16 <= text.size(); at += 16) {
        const __m128i least = less(0);
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_min_epu8(least, span), least)) != 0) return true;
    }
#endif
    for (; at < text.size(); at++) {
        const unsigned char c = static_cast<unsigned char>(text[at]);
        if (c >= kFirstLead && c <= kLastLead) return true;
    }
    return false;
}

TextWay WayOf(std::string_view text, bool fromRight) {
    text = text.substr(0, kWayBytes);
    const auto byte = [&text](size_t at) { return at < text.size() ? static_cast<unsigned char>(text[at]) : 0u; };
    TextWay way = TextWay::None;
    for (size_t at = 0; at < text.size(); at++) {
        const unsigned c = byte(at), next = byte(at + 1);
        if (c < 0x80 && ((c | 0x20) < 'a' || (c | 0x20) > 'z')) {
            const char close = c == '`' || c == '$' ? static_cast<char>(c) : c == '<' ? '>' : c == '&' ? ';' : '\0';
            const size_t end = close != '\0' ? text.find(close, at + 1) : std::string_view::npos;
            if (end != std::string_view::npos) at = end;
            continue;
        }
        // The rest of a character, signs and punctuation, and pictures.
        if (c >= 0x80 && (c < 0xC3 || c == 0xE2 || (c == 0xF0 && next == 0x9F) || (c == 0xEF && next == 0xB8))) continue;
        const bool right = (c == kFirstLead && next >= 0x91) || (c > kFirstLead && c <= kLastLead) ||
            (c == 0xE0 && next >= 0xA0 && next <= 0xA3) ||                                                        // to U+08FF
            (c == 0xEF && (next == 0xAC ? byte(at + 2) >= 0x9D : next >= 0xAD && next <= 0xBB)) ||                // U+FB1D to U+FEFF
            (c == 0xF0 && next == 0x9E);
        if (right) return TextWay::Right;
        if (!fromRight) return TextWay::Left;
        way = TextWay::Left;
    }
    return way;
}

TextWay WayOf(const Block& block, bool fromRight) {
    int left = kWayBlocks;
    return WayOfBlock(block, fromRight, left);
}

TextWay WayOf(const std::vector<Block>& blocks, bool fromRight) {
    int left = kWayBlocks;
    return WayOfBlocks(blocks, fromRight, left);
}

bool RunsFromRight(std::string_view language) {
    static constexpr const char* kLanguages[] = { "ar", "arc", "ckb", "dv", "fa", "he", "iw", "nqo", "ps", "sd", "syr", "ug", "ur", "yi" };
    const std::string_view primary = language.substr(0, language.find('-'));
    return std::any_of(std::begin(kLanguages), std::end(kLanguages), [primary](const char* tag) {
        return primary.size() == std::strlen(tag) && std::equal(primary.begin(), primary.end(), tag, [](char a, char b) {
            return (a >= 'A' && a <= 'Z' ? static_cast<char>(a + 32) : a) == b;
        });
    });
}

} // namespace TinyPdf::Internal
