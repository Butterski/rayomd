// SPDX-License-Identifier: Apache-2.0

#include "table_rows.h"
#include "inline_markdown.h"
#include "markdown_parser.h"
#include "../common/string_growth.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_IX86)
#include <emmintrin.h>
#define RAYOMD_TABLE_SSE2 1
#endif

namespace TinyPdf::Internal {
namespace {

bool IsSpace(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

std::string_view Trimmed(std::string_view text) {
    while (!text.empty() && IsSpace(text.front())) text.remove_prefix(1);
    while (!text.empty() && IsSpace(text.back())) text.remove_suffix(1);
    return text;
}

// The pipes and backslashes among the up to 16 bytes of data[at, size), a bit each. The last bytes of
// 16 or more are read with those before them.
inline uint32_t Marks(const char* data, size_t at, size_t size) {
#ifdef RAYOMD_TABLE_SSE2
    if (size >= 16) {
        const size_t from = std::min(at, size - 16);
        const __m128i chunk = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + from));
        return static_cast<uint32_t>(_mm_movemask_epi8(_mm_or_si128(_mm_cmpeq_epi8(chunk, _mm_set1_epi8('|')),
            _mm_cmpeq_epi8(chunk, _mm_set1_epi8('\\'))))) >> (at - from);
    }
#endif
    uint32_t marks = 0;
    const size_t count = std::min<size_t>(16, size - at);
    for (size_t k = 0; k < count; k++) marks |= static_cast<uint32_t>(data[at + k] == '|' || data[at + k] == '\\') << k;
    return marks;
}

inline void AppendText(std::string& text, const char* data, size_t size) {
    const size_t at = text.size();
    ResizeForOverwrite(text, at + size);
    if (size != 0) std::memcpy(&text[at], data, size);
}

bool HasMathTextBytes(std::string_view text) {
    return RayoMd::Text::FindAny(text, 0, kMathTextOpen, kMathTextClose) != std::string_view::npos;
}

} // namespace

TableRows::TableRows(size_t columns, std::vector<int> aligns) : table(new Table()) {
    table->columns = columns;
    table->aligns = std::move(aligns);
}

TableRows::TableRows(std::string_view header, std::vector<int> aligns) : table(new Table()) {
    table->aligns = std::move(aligns);
    table->text.reserve(std::min<size_t>(header.size() * 8, 4096));
    table->cells.reserve(table->aligns.size() * 8);
    table->columns = Split(header, SIZE_MAX);
}

bool TableRows::operator==(const TableRows& other) const {
    if (empty() || other.empty()) return empty() == other.empty();
    if (table->columns != other.table->columns || table->cells.size() != other.table->cells.size() ||
        table->aligns != other.table->aligns) {
        return false;
    }
    const Row cells(table->text.data(), table->cells.data(), table->cells.size());
    const Row others(other.table->text.data(), other.table->cells.data(), cells.size());
    for (size_t index = 0; index < cells.size(); index++) {
        if (cells[index] != others[index]) return false;
    }
    return true;
}

void TableRows::AddCell(std::string_view text) {
    table->cells.push_back({ static_cast<uint32_t>(table->text.size()), static_cast<uint32_t>(text.size()) });
    table->text.append(text.data(), text.size());
}

bool TableRows::AddLine(std::string_view line, size_t& paddedCells) {
    const size_t bytes = table->text.size();
    if (bytes + line.size() > kMaxTextBytes) return false;
    const size_t missing = table->columns - Split(line, table->columns);
    if (missing == 0) return true;
    const size_t have = table->cells.size();
    if (missing > paddedCells) {
        table->cells.resize(have + missing - table->columns);
        table->text.resize(bytes);
        return false;
    }
    paddedCells -= missing;
    table->cells.resize(have + missing);
    return true;
}

// Adds the cells of a row, at most `maxCells`, as inline Markdown, trimmed, and returns their number:
// split at every pipe between the outer ones that no backslash escapes, also in a code span as GFM does.
size_t TableRows::Split(std::string_view line, size_t maxCells) {
    std::string_view body = Trimmed(line);
    if (!body.empty() && body.front() == '|') body.remove_prefix(1);
    if (!body.empty() && body.back() == '|') body.remove_suffix(1);
    const char* const data = body.data();
    const size_t size = body.size();
    std::vector<Cell>& cells = table->cells;
    const size_t before = cells.size();
    const size_t base = table->text.size();
    const auto add = [&](size_t begin, size_t end) {
        while (begin < end && IsSpace(data[begin])) begin++;
        while (end > begin && IsSpace(data[end - 1])) end--;
        cells.push_back({ static_cast<uint32_t>(base + begin), static_cast<uint32_t>(end - begin) });
    };
    size_t begin = 0;
    size_t escaped = SIZE_MAX;      // the byte behind the last backslash that is not escaped itself
    for (size_t at = 0; at < size; at += 16) {
        for (uint32_t marks = Marks(data, at, size); marks != 0; marks &= marks - 1) {
            const size_t bar = at + RayoMd::Text::Detail::LowestBit(marks);
            if (bar == escaped) continue;   // a backslash: an escaped pipe left this loop
            if (data[bar] != '|') {
                escaped = bar + 1;
                if (escaped < size && data[escaped] != '|') continue;
                cells.resize(before);
                return SplitEscaped(body, maxCells);
            }
            add(begin, bar);
            begin = bar + 1;
            if (cells.size() - before == maxCells) {
                AppendText(table->text, data, bar);
                return maxCells;
            }
        }
    }
    add(begin, size);
    AppendText(table->text, data, size);
    return cells.size() - before;
}

// The same for a row with an escaped pipe, or a backslash at its end: these backslashes are left out,
// every other stays for the inline parser, so "\*" and "\alpha" reach it as written.
size_t TableRows::SplitEscaped(std::string_view body, size_t maxCells) {
    std::vector<Cell>& cells = table->cells;
    const size_t before = cells.size();
    const size_t base = table->text.size();
    ResizeForOverwrite(table->text, base + body.size());
    char* const start = &table->text[0];
    char* out = start + base;
    char* cell = out;
    const auto add = [&]() {
        const std::string_view text = Trimmed(std::string_view(cell, static_cast<size_t>(out - cell)));
        cells.push_back({ static_cast<uint32_t>(text.data() - start), static_cast<uint32_t>(text.size()) });
        cell = out;
    };
    const char* const data = body.data();
    const size_t size = body.size();
    size_t from = 0;                // the bytes before it are written or left out
    const auto copy = [&](size_t end) {
        std::memcpy(out, data + from, end - from);
        out += end - from;
        from = end;
    };
    size_t escaped = SIZE_MAX;      // as in Split
    for (size_t at = 0; at < size; at += 16) {
        for (uint32_t marks = Marks(data, at, size); marks != 0; marks &= marks - 1) {
            const size_t mark = at + RayoMd::Text::Detail::LowestBit(marks);
            if (mark == escaped) continue;
            if (data[mark] == '|') {
                copy(mark);
                add();
                from++;
                if (cells.size() - before == maxCells) {
                    table->text.resize(static_cast<size_t>(out - start));
                    return maxCells;
                }
                continue;
            }
            escaped = mark + 1;
            if (escaped == size || data[escaped] == '|') {
                copy(mark);
                from++;
            }
        }
    }
    copy(size);
    add();
    table->text.resize(static_cast<size_t>(out - start));
    return cells.size() - before;
}

void TableRows::SetCell(Cell& cell, std::string_view text) {
    if (text.size() > 0xFFFFFFFFu - table->text.size()) return;
    cell = { static_cast<uint32_t>(table->text.size()), static_cast<uint32_t>(text.size()) };
    table->text.append(text.data(), text.size());
}

void TableRows::Set(size_t row, size_t column, std::string_view text) {
    SetCell(table->cells[row * table->columns + column], text);
}

// Whether one of the cells has a formula or a note's mark, not emoji alone.
static bool HasFormulas(const std::vector<TableRows::Special>& cells) {
    for (const TableRows::Special& cell : cells) {
        for (size_t at = cell.text.find(kMathTextOpen); at != std::string::npos; at = cell.text.find(kMathTextOpen, at + 1)) {
            if (cell.text[at + 1] != kEmojiMark) return true;
        }
    }
    return false;
}

void TableRows::ShowPlain(const std::vector<Special>& special) {
    if (!HasFormulas(special)) {
        table->markdown = true;
        return;
    }
    constexpr unsigned char kSyntax = RayoMd::Text::kByteInlineSyntax | RayoMd::Text::kByteSymbolLead;
    const bool marked = HasMathTextBytes(table->text);
    ScratchRuns scratch;
    std::string& shown = scratch.Runs().text;
    auto next = special.begin();
    size_t index = 0;
    for (Cell& cell : table->cells) {
        if (next != special.end() && next->row * table->columns + next->column == index++) {
            SetCell(cell, (next++)->text);
            continue;
        }
        const std::string_view text(table->text.data() + cell.begin, cell.size);
        const bool syntax = RayoMd::Text::ContainsByteClass(text, kSyntax);
        if (syntax) ParseInlineRuns(text, scratch.Runs());
        else if (marked) shown.assign(text.data(), text.size());
        else continue;
        const std::string_view plain = Trimmed(shown);
        if (!HasMathTextBytes(plain)) {
            SetCell(cell, plain);
            continue;
        }
        std::string cleaned;
        for (const char ch : plain) {
            if (ch != kMathTextOpen && ch != kMathTextClose) cleaned.push_back(ch);
        }
        SetCell(cell, cleaned);
    }
}

bool TableRows::FindEmoji() {
    table->markdown = table->text.find(kEmojiMark) != std::string::npos;
    return table->markdown;
}

} // namespace TinyPdf::Internal
