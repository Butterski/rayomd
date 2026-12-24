// SPDX-License-Identifier: Apache-2.0

#include "text_way.h"

#include "front_matter.h"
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

// Whether the character whose bytes begin at `at` runs from the right.
inline bool IsFromRight(std::string_view text, size_t at) {
    const auto byte = [&text](size_t index) { return index < text.size() ? static_cast<unsigned char>(text[index]) : 0u; };
    const unsigned c = byte(at), next = byte(at + 1);
    return (c == kFirstLead && next >= 0x91) || (c > kFirstLead && c <= kLastLead) ||
        (c == 0xE0 && next >= 0xA0 && next <= 0xA3) ||                                                        // to U+08FF
        (c == 0xEF && (next == 0xAC ? byte(at + 2) >= 0x9D : next >= 0xAD && next <= 0xBB)) ||                // U+FB1D to U+FEFF
        (c == 0xF0 && next == 0x9E);
}

TextWay WayOfBlock(const Block& block, bool fromRight, int& left);

// The way of several texts, by those of each in turn, `next`, until it is certain: that of the first with one, but among text
// from the right that of any from there.
struct Ways {
    TextWay way = TextWay::None;
    bool Certain(TextWay next, bool fromRight) {
        if (way == TextWay::None || next == TextWay::Right) way = next;
        return way == TextWay::Right || (way == TextWay::Left && !fromRight);
    }
};

TextWay WayOfBlocks(const std::vector<Block>& blocks, bool fromRight, int& left) {
    Ways ways;
    for (size_t index = 0; index < blocks.size() && left-- > 0; index++) {
        if (ways.Certain(WayOfBlock(blocks[index], fromRight, left), fromRight)) break;
    }
    return ways.way;
}

TextWay WayOfLetters(const Block& block, bool fromRight, int& left) {
    if (block.type == BlockType::Code || block.type == BlockType::MathBlock || block.type == BlockType::Image) return TextWay::None;
    if (block.type == BlockType::Quote) {
        // A callout's title tells only where nothing in it does: it may be the name of its kind.
        const TextWay way = WayOfBlocks(block.children, fromRight, left);
        return way != TextWay::None ? way : WayOf(std::string_view(block.text), fromRight);
    }
    if (block.type != BlockType::Table) {
        const TextWay way = WayOf(std::string_view(block.text), fromRight);
        return way != TextWay::None ? way : WayOfBlocks(block.children, fromRight, left);
    }
    Ways ways;
    for (size_t column = 0; !block.rows.empty() && column < block.rows[0].size() && left-- > 0; column++) {
        if (ways.Certain(WayOf(block.rows[0][column], fromRight), fromRight)) break;
    }
    return ways.way;
}

TextWay WayOfBlock(const Block& block, bool fromRight, int& left) {
    if (block.way == 0) return WayOfLetters(block, fromRight, left);
    // An HTML dir attribute: the block's own, or of what is around it.
    const TextWay declared = (block.way & 1) != 0 ? TextWay::Left : TextWay::Right;
    const TextWay way = block.way > 2 ? declared : WayOfLetters(block, declared == TextWay::Right, left);
    return way != TextWay::None ? way : declared;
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

bool HasLetterFromRight(std::string_view text) {
    for (size_t at = 0; at < text.size(); at++) {
        if (static_cast<unsigned char>(text[at]) >= kFirstLead && IsFromRight(text, at)) return true;
    }
    return false;
}

TextWay WayOf(std::string_view text, bool fromRight) {
    text = text.substr(0, kWayBytes);
    const auto byte = [&text](size_t at) { return at < text.size() ? static_cast<unsigned char>(text[at]) : 0u; };
    int left = 0, right = 0;    // the words of either way, in halves
    int word = 0;               // what the one being read counts among those from the left, or kOwn
    constexpr int kOwn = -1;
    for (size_t at = 0; at < text.size(); at++) {
        const unsigned c = byte(at), next = byte(at + 1);
        if (c < 0x80 && ((c | 0x20) < 'a' || (c | 0x20) > 'z')) {
            const char close = c == '`' || c == '$' ? static_cast<char>(c) : c == '<' ? '>' : c == '&' ? ';' : '\0';
            const size_t end = close != '\0' ? text.find(close, at + 1) : std::string_view::npos;
            if (end != std::string_view::npos) at = end;
            if (c <= ' ') word = 0;
            continue;
        }
        // The rest of a character, signs and punctuation, and pictures.
        if (c >= 0x80 && (c < 0xC3 || c == 0xE2 || (c == 0xF0 && next == 0x9F) || (c == 0xEF && next == 0xB8))) continue;
        const bool own = IsFromRight(text, at);
        if (left + right == 0 && own) return TextWay::Right;
        if (!fromRight) return TextWay::Left;
        // One with a letter from the right is one from there, as a Latin word with a Persian ending is.
        if (word == kOwn || (word != 0 && !own)) continue;
        if (own) {
            left -= word;
            right += 2;
            word = kOwn;
        } else {
            word = c < 'a' ? 1 : 2;
            left += word;
        }
    }
    return right != 0 && right >= left ? TextWay::Right : left != 0 ? TextWay::Left : TextWay::None;
}

TextWay WayOf(const Block& block, bool fromRight) {
    int left = kWayBlocks;
    return WayOfBlock(block, fromRight, left);
}

TextWay WayOf(const std::vector<Block>& blocks, bool fromRight) {
    int left = kWayBlocks;
    return WayOfBlocks(blocks, fromRight, left);
}

TextWay WayOfList(const Block* first, const Block* end, bool fromRight) {
    int left = kWayBlocks;
    if (first->way == 1 || first->way == 2) fromRight = first->way == 2;    // an HTML element around the list
    Ways ways;
    for (const Block* item = first; item != end && left-- > 0; item++) {
        if (ways.Certain(WayOfBlock(*item, fromRight, left), fromRight)) break;
    }
    return ways.way;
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

TextWay WayOf(const DocumentMetadata& metadata) {
    if (!metadata.dir.empty()) return metadata.dir == "rtl" ? TextWay::Right : TextWay::Left;
    return RunsFromRight(metadata.lang) ? TextWay::Right : TextWay::None;
}

} // namespace TinyPdf::Internal
