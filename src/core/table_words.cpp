// SPDX-License-Identifier: Apache-2.0

#include "table_words.h"

#include "math_layout.h"

#include <algorithm>
#include <array>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define RAYOMD_WORDS_SSE2 1
#endif

namespace TinyPdf::Internal {
namespace {

constexpr size_t kLetters = 24;     // of a TableWords::kLongWord
constexpr size_t kSentences = 60;   // bytes of a cell that is noted as kProse

// A bit for each of 64 bytes that is no blank; `high` becomes true with a byte that is not ASCII's.
uint64_t Solid(const char* bytes, bool& high) {
#ifdef RAYOMD_WORDS_SSE2
    __m128i all = _mm_setzero_si128();
    const auto blanks = [&](size_t at) {
        const __m128i chunk = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes + at));
        all = _mm_or_si128(all, chunk);
        return static_cast<uint64_t>(static_cast<unsigned>(_mm_movemask_epi8(_mm_cmpeq_epi8(chunk, _mm_set1_epi8(' ')))));
    };
    uint64_t blank = blanks(0);
    blank |= blanks(16) << 16;
    blank |= blanks(32) << 32;
    blank |= blanks(48) << 48;
    high = high || _mm_movemask_epi8(all) != 0;
    return ~blank;
#else
    uint64_t bits = 0;
    for (int at = 0; at < 64; at++) {
        bits |= static_cast<uint64_t>(bytes[at] != ' ') << at;
        high = high || static_cast<signed char>(bytes[at]) < 0;
    }
    return bits;
#endif
}

// `count` bits, 1 to 64, from bit `at` on.
uint64_t Bits(const std::vector<uint64_t>& bits, size_t at, size_t count) {
    const uint64_t* const word = bits.data() + at / 64;
    return (word[0] >> at % 64 | word[1] << 1 << (63 - at % 64)) & (~uint64_t(0) >> (64 - count));
}

// The shifts that leave bit k where `n` + 1 bits are set from bit k on, for n below kLetters: each no longer than the run
// the ones before it leave bits for.
constexpr std::array<std::array<uint8_t, 5>, kLetters> kShifts = [] {
    std::array<std::array<uint8_t, 5>, kLetters> all{};
    for (size_t most = 0; most < kLetters; most++) {
        size_t step = 0;
        for (size_t length = 1; length <= most; step++) {
            const size_t more = length <= most + 1 - length ? length : most + 1 - length;
            all[most][step] = static_cast<uint8_t>(more);
            length += more;
        }
    }
    return all;
}();

// Where the first run of more than `most` solid bytes (most < kLetters) from `begin` to `end` is: its first byte, or one of
// its bytes where it reaches back out of the 64 it is found in; npos for none.
size_t FindRun(const std::vector<uint64_t>& solid, size_t begin, size_t end, size_t most) {
    const std::array<uint8_t, 5>& shifts = kShifts[most];
    for (; begin + most < end; begin += 64 - most) {
        uint64_t run = Bits(solid, begin, std::min<size_t>(end - begin, 64));
        run &= run >> shifts[0];
        run &= run >> shifts[1];
        run &= run >> shifts[2];
        run &= run >> shifts[3];
        run &= run >> shifts[4];
        if (run != 0) return begin + static_cast<size_t>(__builtin_ctzll(run));
        if (end - begin <= 64) break;
    }
    return std::string_view::npos;
}

// Where what begins at word[at] and does not show ends, a link's target or an HTML tag; `at` where nothing does.
size_t HiddenEnd(std::string_view word, size_t at) {
    const char c = word[at], next = at + 1 < word.size() ? word[at + 1] : '\0';
    if (c == ']' && next == '(') return std::min(word.find(')', at), word.size());
    if (c != '<' || !(next == '/' || static_cast<unsigned char>((next | 0x20) - 'a') < 26)) return at;
    const size_t close = word.find('>', at);
    return close == std::string_view::npos ? at : close;
}

bool Ideograph(unsigned char c) {   // the first byte of one, or of a kana: lines end between any two
    return c >= 0xE3 && c < 0xEE;
}

// Whether each of the first kLetters bytes of a word counts for LettersOf.
bool AllLetters(const char* word) {
#ifdef RAYOMD_WORDS_SSE2
    const auto odd = [word](size_t at) {
        const __m128i chunk = _mm_loadu_si128(reinterpret_cast<const __m128i*>(word + at));
        return _mm_or_si128(chunk, _mm_or_si128(_mm_cmpeq_epi8(chunk, _mm_set1_epi8(']')), _mm_cmpeq_epi8(chunk, _mm_set1_epi8('<'))));
    };
    return _mm_movemask_epi8(_mm_or_si128(odd(0), odd(kLetters - 16))) == 0;
#else
    return std::none_of(word, word + kLetters, [](char c) { return static_cast<signed char>(c) < 0 || c == ']' || c == '<'; });
#endif
}

// The letters of a word, kLetters at most: the most of them in a row that no line may end between.
size_t LettersOf(std::string_view word) {
    if (word.size() >= kLetters && AllLetters(word.data())) return kLetters;
    size_t most = 0, letters = 0;
    for (size_t at = 0; at < word.size() && most < kLetters; at++) {
        const unsigned char c = static_cast<unsigned char>(word[at]);
        const size_t end = c == ']' || c == '<' ? HiddenEnd(word, at) : at;
        if (end != at) {
            at = end;
            if (c == ']') letters = 0;
        } else if (Ideograph(c)) {
            letters = 0;
        } else if ((c & 0xC0) != 0x80) {
            most = std::max(most, ++letters);
        }
    }
    return most;
}

// The em they are wide in Helvetica, code's in a typewriter's font, and a little for wider ones; about `enough` at most.
double WidthOf(std::string_view word, bool bold, double enough) {
    const uint16_t* const advances = StandardTextWidths(false, bold ? 1 : 0);
    const unsigned stop = static_cast<unsigned>(enough * 1000.0);
    unsigned most = 0, width = 0;
    bool code = false;
    for (size_t at = 0; at < word.size() && most < stop; at++) {
        const unsigned char c = static_cast<unsigned char>(word[at]);
        if (!code && static_cast<unsigned char>((c | 0x20) - 'a') < 26) {   // most of a word
            width += advances[c - ' '];
            most = std::max(most, width);
            continue;
        }
        const size_t end = c == ']' || c == '<' ? HiddenEnd(word, at) : at;
        if (end != at) {
            at = end;
            if (c == ']') width = 0;
            continue;
        }
        if (Ideograph(c)) width = 0;
        else if (c == '`') width += 135;   // its padding
        else if (c >= 0xC0) width += 560;
        else if (c >= ' ' && c < 0x7F && (code || c != '*')) width += code ? 540 : advances[c - ' '];
        code = code != (c == '`');
        most = std::max(most, width);
    }
    return most * 0.00106 + 0.1;
}

// The longest word of text[begin, end) if it has more letters than `most`, which then has them, kLetters at most; else empty.
std::string_view LongestWord(std::string_view text, const std::vector<uint64_t>& solid, size_t begin, size_t end, size_t& most) {
    std::string_view longest;
    for (size_t at; most < kLetters && (at = FindRun(solid, begin, end, most)) != std::string_view::npos;) {
        while (at > begin && text[at - 1] != ' ') at--;
        begin = std::min(text.find(' ', at + most), end);
        const std::string_view word = text.substr(at, begin - at);
        const size_t letters = LettersOf(word);
        if (letters > most) {
            most = letters;
            longest = word;
        }
    }
    return longest;
}

} // namespace

void TableWords::Read(const TableRows& rows, const TablePage& page, double padding) {
    const size_t count = rows.Columns();
    columns_.assign(count, Column());
    notes_.assign(count * rows.size(), 0);
    for (size_t index = 0; index < count; index++) columns_[index].align = rows.Align(index);
    // The text of all cells at once, blanks past its end: most cells are shorter than a step.
    const std::string_view text = rows.Text();
    const size_t steps = text.size() / 64;
    solid_.resize(steps + 2);
    foreign_ = false;
    for (size_t step = 0; step < steps; step++) solid_[step] = Solid(text.data() + 64 * step, foreign_);
    char rest[64];
    std::memset(rest, ' ', sizeof(rest));
    std::memcpy(rest, text.data() + 64 * steps, text.size() - 64 * steps);
    solid_[steps] = Solid(rest, foreign_);
    solid_[steps + 1] = 0;

    width_ = static_cast<double>(count) * padding;
    const bool fits = static_cast<double>(count) * page.whole + width_ <= page.width;
    uint8_t* note = notes_.data();
    bool header = true;
    for (const TableRows::Row row : rows) {
        Column* next = columns_.data();
        for (const std::string_view cell : row) {
            Column& column = *next++;
            uint8_t& noted = *note++;
            const size_t size = cell.size(), begin = static_cast<size_t>(cell.data() - text.data());
            size_t most = fits ? kLetters - 1 : std::min(column.most, kLetters - 1);
            if (size > most) {   // else it holds no longer word than the cells before it
                const std::string_view word = LongestWord(text, solid_, begin, begin + size, most);
                if (!word.empty()) {
                    noted = most == kLetters ? kLongWord : 0;
                    if (most > column.most) {
                        column.most = most;
                        (header ? column.head : column.word) = word;
                    }
                }
            }
            if (size >= kSentences) {
                column.prose = true;
                noted |= kProse;
            } else if (column.align == 1 && size > 0 && size <= page.unit && Bits(solid_, begin, size) != ~uint64_t(0) >> (64 - size) &&
                std::any_of(cell.begin(), cell.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                noted |= kUnit;
                if (size > column.unit.size()) column.unit = cell;
            }
        }
        header = false;
    }
    if (fits) {
        width_ = 0.0;
        return;
    }
    for (Column& column : columns_) {
        double needed = column.prose ? page.prose : 0.0;
        if (!column.head.empty()) needed = std::max(needed, WidthOf(column.head, true, page.whole));
        if (!column.word.empty()) needed = std::max(needed, WidthOf(column.word, false, page.whole));
        if (!column.unit.empty()) needed = std::max(needed, WidthOf(column.unit, false, page.whole));
        column.width = std::min(static_cast<int>(needed * 10.0 + 0.999) / 10.0, page.whole);
        width_ += column.width;
    }
}

} // namespace TinyPdf::Internal
