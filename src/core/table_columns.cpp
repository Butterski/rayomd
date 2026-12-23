// SPDX-License-Identifier: Apache-2.0

#include "table_columns.h"

#include "markdown_parser.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <array>

namespace TinyPdf::Internal {
namespace {

// Helvetica's advances of ' ' to '~' (the Adobe AFM file's), as wide as Arial's and Liberation Sans'.
constexpr uint16_t kHelvetica[95] = {
    278, 278, 355, 556, 556, 889, 667, 191, 333, 333, 389, 584, 278, 333, 278, 278, 556, 556, 556, 556, 556, 556, 556, 556,
    556, 556, 278, 278, 584, 584, 584, 556, 1015, 667, 667, 722, 722, 667, 611, 778, 722, 278, 500, 667, 556, 833, 722, 778,
    667, 778, 722, 667, 611, 722, 667, 944, 667, 667, 611, 278, 278, 278, 469, 556, 333, 556, 556, 500, 556, 556, 278, 556,
    556, 222, 222, 500, 222, 833, 556, 556, 556, 556, 333, 500, 278, 556, 500, 722, 500, 500, 500, 334, 260, 334, 584};
constexpr uint32_t kWide = 722;   // no text is wider a byte, but one of W, M and @ alone
constexpr uint32_t kLetter = 556;   // most letters and the digits; sentences take less a byte
constexpr size_t kSentence = 32;
constexpr uint32_t kMono = 600;
constexpr uint32_t kIdeograph = 1000;
constexpr uint16_t kSpecial = 0xFFFF;
constexpr uint32_t kShortLine = 10000;   // ten em: a number and its unit, a date, a name

// What a byte adds to a word, or kSpecial: a blank, a hyphen, Markdown's syntax, or a character that is a
// word of its own (ideographs, kana, emoji). A letter of two or three bytes counts at its first.
constexpr std::array<uint16_t, 256> MakeUnits() {
    std::array<uint16_t, 256> units{};
    for (int c = 0x20; c < 0x7F; c++) units[static_cast<size_t>(c)] = kHelvetica[c - 0x20];
    for (int c = 0xC2; c < 0xE3; c++) units[static_cast<size_t>(c)] = 556;
    for (int c = 0xE3; c < 0xF5; c++) units[static_cast<size_t>(c)] = kSpecial;
    for (const char c : {' ', '\t', '\n', '-', '*', '`', '~', '\\', '[', '!', ']', '<', kMathTextOpen}) {
        units[static_cast<unsigned char>(c)] = kSpecial;
    }
    return units;
}
constexpr std::array<uint16_t, 256> kUnits = MakeUnits();

struct Extent {
    uint32_t word = 0;
    uint32_t part = 0;
    uint32_t line = 0;
};

// Helvetica-Bold is about a sixteenth wider.
void Embolden(Extent& extent) {
    for (uint32_t* length : { &extent.word, &extent.part, &extent.line }) *length += *length / 16;
}

// The longest word, part of one and line of a cell as it shows, near enough to share a table's width by.
Extent Measure(const std::string& cell) {
    Extent longest;
    uint32_t word = 0, line = 0, part = 0;   // `part`: where the word's last one began
    bool code = false, bold = false;
    const auto endWord = [&] {
        longest.word = std::max(longest.word, word);
        longest.part = std::max(longest.part, word - part);
        line += word;
        word = part = 0;
    };
    const size_t size = cell.size();
    for (size_t at = 0; at < size; at++) {
        if (!code) {   // most of a cell
            uint32_t units = 0;
            while (at < size && (units = kUnits[static_cast<unsigned char>(cell[at])]) != kSpecial) {
                word += units;
                at++;
            }
            if (at == size) break;
        }
        const unsigned char c = static_cast<unsigned char>(cell[at]);
        if (kUnits[c] != kSpecial) {
            word += kUnits[c] != 0 ? kMono : 0;
            continue;
        }
        switch (c) {
        case ' ':
        case '\t':
            endWord();
            line += 278;
            break;
        case '\n':
            endWord();
            longest.line = std::max(longest.line, line);
            line = 0;
            break;
        case '-':
            word += code ? kMono : 333;
            // A line may end behind it, but not between it and a digit or in front of a word.
            if (word > kMono && at + 1 < size && static_cast<unsigned char>((cell[at + 1] | 0x20) - 'a') < 26) {
                longest.part = std::max(longest.part, word - part);
                part = word;
            }
            break;
        case '`':
            code = !code;
            break;
        case '*':
            bold = bold || (!code && at + 1 < size && cell[at + 1] == '*');
            if (code) word += kMono;
            break;
        case '~':
        case '\\':
        case '[':
            if (code) word += kMono;
            break;
        case '!':
            if (code || at + 1 >= size || cell[at + 1] != '[') word += code ? kMono : 278;
            break;
        case ']':
            if (!code && at + 1 < size && cell[at + 1] == '(') {
                const size_t close = cell.find(')', at + 2);   // a link's target does not show
                at = close == std::string::npos ? size : close;
            } else {
                word += code ? kMono : 278;
            }
            break;
        case '<': {
            const char next = at + 1 < size ? cell[at + 1] : ' ';
            const bool tag = next == '/' || static_cast<unsigned char>((next | 0x20) - 'a') < 26;
            const size_t close = code || !tag ? std::string::npos : cell.find('>', at + 1);
            if (close == std::string::npos) {
                word += code ? kMono : 584;
                break;
            }
            if ((next | 0x20) == 'b' && at + 2 < size && (cell[at + 2] | 0x20) == 'r') {   // <br>
                endWord();
                longest.line = std::max(longest.line, line);
                line = 0;
            }
            at = close;
            break;
        }
        case static_cast<unsigned char>(kMathTextOpen): {
            const size_t close = std::min(cell.find(kMathTextClose, at), size);   // TeX is about twice what it shows
            word += static_cast<uint32_t>(std::min<size_t>(close - at, 4096)) * 278;
            at = close;
            break;
        }
        default:   // an ideograph: a line may break on both sides of it
            endWord();
            word = kIdeograph;
            endWord();
            break;
        }
    }
    endWord();
    longest.line = std::max(longest.line, line);
    if (bold) Embolden(longest);
    return longest;
}

// Makes `word` and `part` those of the cell's words, where they are longer; false when one that may be has syntax
// in it. Looks at one byte in so many and from there back to the blank before it, so at a few in a cell of short
// words.
bool FindLonger(const std::string& cell, uint32_t& word, uint32_t& part) {
    size_t size = part / kWide + 1;
    for (size_t start = 0; start + size <= cell.size();) {
        size_t at = start + size - 1;
        while (at > start && cell[at] != ' ') at--;
        if (cell[at] != ' ') {
            uint32_t length = 0, units = 0;
            while (at < cell.size() && (units = kUnits[static_cast<unsigned char>(cell[at])]) != kSpecial) {
                length += units;
                at++;
            }
            if (at < cell.size() && cell[at] != ' ') return false;
            if (length > part) {
                part = length;
                word = std::max(word, length);
                size = part / kWide + 1;
            }
        }
        start = at + 1;
    }
    return true;
}

} // namespace

TableColumns::TableColumns(const std::vector<std::vector<std::string>>& rows, size_t first, size_t count) : columns_(count) {
    for (size_t row = 0; row < rows.size(); row++) {
        const std::vector<std::string>& cells = rows[row];
        for (size_t c = 0; c < count && first + c < cells.size(); c++) {
            Column& column = columns_[c];
            const std::string& cell = cells[first + c];
            // Most cells are shorter than what is known and have no longer word. Of a sentence the count of its
            // bytes is near enough, but for a link's target and the like, which do not show.
            const bool sentence = cell.size() >= kSentence;
            if (sentence && cell.size() * kLetter > column.line &&
                RayoMd::Text::FindAny(cell, 0, ']', '<', kMathTextOpen) == std::string::npos) {
                column.line = static_cast<uint32_t>(std::min<size_t>(cell.size(), 1u << 20)) * kLetter;
            }
            if (cell.size() * (sentence ? kLetter : kWide) <= column.line && FindLonger(cell, column.word, column.part)) continue;
            Extent extent = Measure(cell);
            if (row == 0) Embolden(extent);
            column.word = std::max(column.word, extent.word);
            column.part = std::max(column.part, extent.part);
            column.line = std::max(column.line, extent.line);
        }
    }
}

std::vector<int> TableColumns::Ends(int total, double size, double padding) const {
    const size_t count = columns_.size();
    std::vector<double> least(count), wish(count);
    const double share = static_cast<double>(total) / static_cast<double>(count);
    const double room = 2.0 * padding + 0.1 * size;   // the last for rounding, and fonts a little wider
    double leastSum = 0.0, wishSum = 0.0;
    // Whole lines of columns that have only short ones ("1,480 KB") and every word, if they fit side by side; else
    // those lines and words cut at their hyphens; else words, whole or so; else one of more than a dozen em, a
    // path, an address or a digest, is cut anywhere.
    for (int attempt = 0; attempt < 5; attempt++) {
        const bool lines = attempt < 2, parts = attempt % 2 == 1 || attempt == 4;
        // One that is cut in any case needs no more than others may.
        const double cut = std::max(share, 12.0 * size), longest = attempt < 4 ? 0.6 * total : cut;
        leastSum = wishSum = 0.0;
        for (size_t c = 0; c < count; c++) {
            const Column& column = columns_[c];
            const uint32_t whole = lines && column.line <= kShortLine ? column.line : parts ? column.part : column.word;
            least[c] = whole * size / 1000.0 + room;
            // A longer text than twice the table's width asks for no more: it would leave none for a sentence. No
            // more than words may have do those that are too long for that, and are cut.
            double most = 2.0 * total;
            if (least[c] > longest) {
                least[c] = std::min(cut, longest);
                most = 0.6 * total;
            }
            wish[c] = std::max(least[c], std::min(column.line * size / 1000.0 + room, most));
            leastSum += least[c];
            wishSum += wish[c];
        }
        if (leastSum <= total) break;
    }
    if (wishSum <= total) {
        const double more = (total - wishSum) / static_cast<double>(count);
        for (double& width : wish) width += more;
        least = wish;
    } else if (leastSum <= total) {
        const double part = (total - leastSum) / (wishSum - leastSum);
        for (size_t c = 0; c < count; c++) least[c] += (wish[c] - least[c]) * part;
    } else {
        // Too many words side by side: narrow columns keep theirs, the others share what is left.
        std::vector<double> sorted(least);
        std::sort(sorted.begin(), sorted.end());
        double left = total, most = share;
        for (size_t c = 0; c < count; c++) {
            most = left / static_cast<double>(count - c);
            if (sorted[c] > most) break;
            left -= sorted[c];
        }
        for (double& width : least) width = std::min(width, most);
    }
    std::vector<int> ends(count);
    double at = 0.0;
    for (size_t c = 0; c < count; c++) {
        at += least[c];
        const int before = c == 0 ? 0 : ends[c - 1];
        ends[c] = std::min(std::max(static_cast<int>(at + 0.5), before + 1), total - static_cast<int>(count - 1 - c));
    }
    if (count != 0) ends[count - 1] = total;
    return ends;
}

} // namespace TinyPdf::Internal
