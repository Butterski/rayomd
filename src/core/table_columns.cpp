// SPDX-License-Identifier: Apache-2.0

#include "table_columns.h"

#include "markdown_parser.h"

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
constexpr uint32_t kWidest = 1015;   // '@'
constexpr uint32_t kMono = 600;
constexpr uint32_t kIdeograph = 1000;
constexpr uint16_t kSpecial = 0xFFFF;

// What a byte adds to a word, or kSpecial: a blank, Markdown's syntax, or a character that is a word
// of its own (ideographs, kana, emoji). A letter of two or three bytes counts at its first.
constexpr std::array<uint16_t, 256> MakeUnits() {
    std::array<uint16_t, 256> units{};
    for (int c = 0x20; c < 0x7F; c++) units[static_cast<size_t>(c)] = kHelvetica[c - 0x20];
    for (int c = 0xC2; c < 0xE3; c++) units[static_cast<size_t>(c)] = 556;
    for (int c = 0xE3; c < 0xF5; c++) units[static_cast<size_t>(c)] = kSpecial;
    for (const char c : {' ', '\t', '\n', '*', '`', '~', '\\', '[', '!', ']', '<', kMathTextOpen}) {
        units[static_cast<unsigned char>(c)] = kSpecial;
    }
    return units;
}
constexpr std::array<uint16_t, 256> kUnits = MakeUnits();

struct Extent {
    uint32_t word = 0;
    uint32_t line = 0;
};

// The longest word and line of a cell as it shows, near enough to share a table's width by.
Extent Measure(const std::string& cell) {
    Extent longest;
    uint32_t word = 0, line = 0;
    bool code = false;
    const auto endWord = [&] {
        longest.word = std::max(longest.word, word);
        line += word;
        word = 0;
    };
    const size_t size = cell.size();
    for (size_t at = 0; at < size; at++) {
        const unsigned char c = static_cast<unsigned char>(cell[at]);
        const uint32_t units = kUnits[c];
        if (units != kSpecial) {
            word += code && units != 0 ? kMono : units;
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
        case '`':
            code = !code;
            break;
        case '*':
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
    return longest;
}

} // namespace

TableColumns::TableColumns(const std::vector<std::vector<std::string>>& rows, size_t columns) : columns_(columns) {
    for (size_t row = 0; row < rows.size(); row++) {
        const std::vector<std::string>& cells = rows[row];
        for (size_t c = 0; c < std::min(cells.size(), columns); c++) {
            Column& column = columns_[c];
            if (cells[c].size() * kWidest <= column.word) continue;   // cannot be longer than what is known
            Extent extent = Measure(cells[c]);
            if (row == 0) {   // Helvetica-Bold is about a sixteenth wider
                extent.word += extent.word / 16;
                extent.line += extent.line / 16;
            }
            column.word = std::max(column.word, extent.word);
            column.line = std::max(column.line, extent.line);
        }
    }
}

double TableColumns::WordsWidth(double most) const {
    double width = 0.0;
    for (const Column& column : columns_) width += std::min(column.word / 1000.0, most);
    return width;
}

std::vector<int> TableColumns::Ends(int total, double size, double padding) const {
    const size_t count = columns_.size();
    std::vector<double> least(count), wish(count);
    const double share = static_cast<double>(total) / static_cast<double>(count);
    const double room = 2.0 * padding + 0.1 * size;   // the last for rounding, and fonts a little wider
    double leastSum = 0.0, wishSum = 0.0;
    // Every word whole if they fit side by side; else one of more than a dozen em, a path, an address
    // or a digest, is cut.
    for (const double longest : { 0.6 * total, std::max(share, 12.0 * size) }) {
        leastSum = wishSum = 0.0;
        for (size_t c = 0; c < count; c++) {
            least[c] = std::min(columns_[c].word * size / 1000.0 + room, longest);
            wish[c] = std::max(least[c], columns_[c].line * size / 1000.0 + room);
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
