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
constexpr std::array<uint16_t, 256> MakeUnits(bool winAnsi) {
    std::array<uint16_t, 256> units{};
    for (int c = 0x20; c < 0x7F; c++) units[static_cast<size_t>(c)] = kHelvetica[c - 0x20];
    if (winAnsi) {
        for (int c = 0x80; c < 0x100; c++) units[static_cast<size_t>(c)] = 556;
    } else {
        for (int c = 0xC2; c < 0xE3; c++) units[static_cast<size_t>(c)] = 556;
        for (int c = 0xE3; c < 0xF5; c++) units[static_cast<size_t>(c)] = kSpecial;
    }
    for (const char c : {' ', '\t', '\n', '-', '*', '`', '~', '\\', '[', '!', ']', '<', kMathTextOpen}) {
        units[static_cast<unsigned char>(c)] = kSpecial;
    }
    return units;
}
constexpr std::array<uint16_t, 256> kUtf8Units = MakeUnits(false);
constexpr std::array<uint16_t, 256> kWinAnsiUnits = MakeUnits(true);

struct Extent {
    uint32_t word = 0;
    uint32_t part = 0;
    uint32_t line = 0;
};

// Helvetica-Bold's letters are up to a ninth wider, its digits as wide.
void Embolden(Extent& extent) {
    for (uint32_t* length : { &extent.word, &extent.part, &extent.line }) *length += *length / 9;
}

// The longest word, part of one and line of a cell as it shows, near enough to share a table's width by.
Extent Measure(std::string_view cell, const uint16_t* widths) {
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
            while (at < size && (units = widths[static_cast<unsigned char>(cell[at])]) != kSpecial) {
                word += units;
                at++;
            }
            if (at == size) break;
        }
        const unsigned char c = static_cast<unsigned char>(cell[at]);
        if (widths[c] != kSpecial) {
            word += widths[c] != 0 ? kMono : 0;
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
                at = close == std::string_view::npos ? size : close;
            } else {
                word += code ? kMono : 278;
            }
            break;
        case '<': {
            const char next = at + 1 < size ? cell[at + 1] : ' ';
            const bool tag = next == '/' || static_cast<unsigned char>((next | 0x20) - 'a') < 26;
            const size_t close = code || !tag ? std::string_view::npos : cell.find('>', at + 1);
            if (close == std::string_view::npos) {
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

// Makes `longest` the longest number among the words of a cell, digits and signs without a letter, where that is
// longer. Looks at one byte in so many, as FindLonger, and from there back to a blank, behind which a word begins.
void FindLongerNumber(std::string_view cell, uint32_t& longest) {
    const auto blank = [&cell](size_t at) { return cell[at] == ' ' || cell[at] == '\t' || cell[at] == '\n'; };
    bool begins = true;   // a word does at `start`
    for (size_t start = 0, size; size = longest / kWide + 1, start + size <= cell.size();) {
        size_t at = start + size - 1;
        if (static_cast<unsigned char>((cell[at] | 0x20) - 'a') < 26) {   // most of a cell: the word here is no number
            start = at + 1;
            begins = false;
            continue;
        }
        while (at > start && !blank(at)) at--;
        if (blank(at)) {
            start = at + 1;
            begins = true;
            continue;
        }
        if (!begins) {   // still the word that has a letter
            start += size;
            continue;
        }
        uint32_t word = 0;
        bool digit = false, letter = false;
        for (; at < cell.size() && !blank(at); at++) {
            const unsigned char c = static_cast<unsigned char>(cell[at]);
            if (c == '`' || c == '*') continue;
            // Signs besides ASCII's: Latin-1's (a pound, a no-break space) and the general ones (a euro, a minus).
            letter = static_cast<unsigned char>((c | 0x20) - 'a') < 26 || (c >= 0xC3 && c != 0xE2) || c == '<' || c == kMathTextOpen;
            if (letter) break;
            digit = digit || static_cast<unsigned char>(c - '0') < 10;
            word += c == '-' ? 333 : c >= 0x20 && c < 0x7F ? kHelvetica[c - 0x20] : c >= 0xC2 ? kLetter : 0;
        }
        if (digit && !letter) longest = std::max(longest, cell.find('`') == std::string_view::npos ? word : word * 12 / 11);   // code's are wider
        start = at;
        begins = false;
    }
}

// Makes `word` and `part` those of the cell's words, where they are longer; false when one that may be has syntax
// in it. Looks at one byte in so many and from there back to the blank before it, so at a few in a cell of short
// words.
bool FindLonger(std::string_view cell, const uint16_t* widths, uint32_t& word, uint32_t& part) {
    size_t size = part / kWide + 1;
    for (size_t start = 0; start + size <= cell.size();) {
        size_t at = start + size - 1;
        while (at > start && cell[at] != ' ') at--;
        if (cell[at] != ' ') {
            uint32_t length = 0, units = 0;
            while (at < cell.size() && (units = widths[static_cast<unsigned char>(cell[at])]) != kSpecial) {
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

TableColumns::TableColumns(const TableRows& rows, size_t first, size_t count, bool winAnsi)
    : rows_(rows), first_(first), units_(winAnsi ? kWinAnsiUnits.data() : kUtf8Units.data()), columns_(count) {
    const uint16_t* const widths = units_;
    for (size_t row = 0; row < rows.size(); row++) {
        const TableRows::Row cells = rows[row];
        for (size_t c = 0; c < count && first + c < cells.size(); c++) {
            Column& column = columns_[c];
            const std::string_view cell = cells[first + c];
            // Most cells are shorter than what is known and have no longer word. Of a sentence the count of its
            // bytes is near enough, but for a link's target and the like, which do not show.
            const bool sentence = cell.size() >= kSentence;
            if (sentence && cell.size() * kLetter > column.line &&
                RayoMd::Text::FindAny(cell, 0, ']', '<', kMathTextOpen) == std::string_view::npos) {
                column.line = static_cast<uint32_t>(std::min<size_t>(cell.size(), 1u << 20)) * kLetter;
            }
            if (cell.size() * (sentence ? kLetter : kWide) <= column.line && FindLonger(cell, widths, column.word, column.part)) continue;
            Extent extent = Measure(cell, widths);
            if (row == 0) Embolden(extent);
            column.word = std::max(column.word, extent.word);
            column.part = std::max(column.part, extent.part);
            column.line = std::max(column.line, extent.line);
        }
    }
}

// What the columns take in `setting`: their `lines`, where all of a column's are short ("1,480 KB"), and their words, or
// only the `parts` of words between hyphens; a word past `longest`, a path, an address or a digest, no more than
// others may have, but a column's `numbers`. False when that is more than `total`.
bool TableColumns::Takes(double total, const Setting& setting, bool lines, bool parts, double longest, const std::vector<uint32_t>& numbers,
    Widths& widths) const {
    const double room = 2.0 * setting.padding + 0.1 * setting.size;   // the last for rounding, and fonts a little wider
    const double cut = std::min(longest, std::max(total / static_cast<double>(columns_.size()), 12.0 * setting.size));
    widths.leastSum = widths.wishSum = 0.0;
    for (size_t c = 0; c < columns_.size(); c++) {
        const Column& column = columns_[c];
        const uint32_t whole = lines && column.line <= kShortLine ? column.line : parts ? column.part : column.word;
        double least = whole * setting.size / 1000.0 + room;
        // A longer text than twice the table's width asks for no more: it would leave none for a sentence. No
        // more than words may have do those that are too long for that, and are cut.
        double most = 2.0 * total;
        if (least > longest) {
            least = std::max(cut, std::min(least, numbers[c] * setting.size / 1000.0 + room));
            most = 0.6 * total;
        }
        widths.least[c] = least;
        widths.wish[c] = std::max(least, std::min(column.line * setting.size / 1000.0 + room, most));
        widths.leastSum += least;
        widths.wishSum += widths.wish[c];
    }
    return widths.leastSum <= total;
}

// The longest number of each column, 0 where none is longer than `least`.
std::vector<uint32_t> TableColumns::Numbers(uint32_t least) const {
    std::vector<uint32_t> numbers(columns_.size(), least);
    for (size_t row = 0; row < rows_.size(); row++) {
        const TableRows::Row cells = rows_[row];
        for (size_t c = 0; c < numbers.size() && first_ + c < cells.size(); c++) {
            if (columns_[c].word > least) FindLongerNumber(cells[first_ + c], numbers[c]);
        }
    }
    for (uint32_t& number : numbers) number = number > least ? number : 0;
    return numbers;
}

size_t TableColumns::Share(int total, const Setting* settings, size_t count, std::vector<int>& ends) const {
    const size_t columns = columns_.size();
    Widths widths;
    widths.least.resize(columns);
    widths.wish.resize(columns);
    std::vector<uint32_t> numbers;
    size_t used = 0;
    // Whole lines of columns that have only short ones and every word, if they fit side by side; else those lines and
    // words cut at their hyphens; else words, whole or so. In smaller text before a word is cut anywhere; then those
    // longer than most of the table are, then those of more than a dozen em.
    bool fits = false;
    for (int step = 0; step < 3 && !fits; step++) {
        // What is cut keeps a dozen em, or six tenths of the table: shorter numbers are whole in any case.
        if (step == 1) numbers = Numbers(static_cast<uint32_t>(std::min(12.0, 0.6 * total / settings[0].size) * 1000.0));
        for (size_t at = 0; at < count && !fits; at++) {
            used = at;
            const double longest = step == 0 ? 1e30 : step == 1 ? 0.6 * total : std::max(double(total) / double(columns), 12.0 * settings[at].size);
            for (int attempt = step == 2 ? 3 : 0; attempt < 4 && !fits; attempt++) {
                fits = Takes(total, settings[at], attempt < 2, attempt % 2 == 1, longest, numbers, widths);
            }
        }
    }
    std::vector<double>& least = widths.least;
    if (widths.wishSum <= total) {
        const double more = (total - widths.wishSum) / static_cast<double>(columns);
        for (size_t c = 0; c < columns; c++) least[c] = widths.wish[c] + more;
    } else if (fits) {
        const double part = (total - widths.leastSum) / (widths.wishSum - widths.leastSum);
        for (size_t c = 0; c < columns; c++) least[c] += (widths.wish[c] - least[c]) * part;
    } else {
        // Too many words side by side: narrow columns keep theirs and the others share what is left, but numbers stay
        // whole, if they all can: the wide ones, then those that these leave no room.
        const Setting& setting = settings[used];
        const double room = 2.0 * setting.padding + 0.1 * setting.size;
        std::vector<double> whole(columns);
        const auto shared = [&](size_t c, double most) { return std::max(whole[c], std::min(least[c], most)); };
        const auto share = [&] {
            double low = 0.0, high = total;
            for (int halving = 0; halving < 24; halving++) {
                const double most = (low + high) / 2;
                double sum = 0.0;
                for (size_t c = 0; c < columns; c++) sum += shared(c, most);
                (sum <= total ? low : high) = most;
            }
            return low;
        };
        double most = share();
        for (double known = most * 0.8;; known = most * 0.8) {
            numbers = Numbers(static_cast<uint32_t>(std::max(0.0, known - room) / setting.size * 1000.0));
            double sum = 0.0;
            for (size_t c = 0; c < columns; c++) {
                whole[c] = numbers[c] == 0 ? 0.0 : numbers[c] * setting.size / 1000.0 + room;
                sum += whole[c];
            }
            if (sum > total) std::fill(whole.begin(), whole.end(), 0.0);
            most = share();
            if (most >= known) break;
        }
        for (size_t c = 0; c < columns; c++) least[c] = shared(c, most);
    }
    ends.resize(columns);
    double at = 0.0;
    for (size_t c = 0; c < columns; c++) {
        at += least[c];
        const int before = c == 0 ? 0 : ends[c - 1];
        ends[c] = std::min(std::max(static_cast<int>(at + 0.5), before + 1), total - static_cast<int>(columns - 1 - c));
    }
    if (columns != 0) ends[columns - 1] = total;
    return used;
}

TableColumns::Fitted TableColumns::Fit(int total) const {
    constexpr size_t kLooks = sizeof(kTableLooks) / sizeof(kTableLooks[0]);
    Setting settings[kLooks];
    for (size_t k = 0; k < kLooks; k++) settings[k] = { kTableLooks[k].size * 20.0, kTableLooks[k].padding * 20.0 + 5.0 };   // and half a border
    Fitted fitted;
    fitted.look = Share(total, settings, kLooks, fitted.ends);
    return fitted;
}

std::vector<int> TableColumns::Ends(int total, double size, double padding) const {
    const Setting setting{ size, padding };
    std::vector<int> ends;
    Share(total, &setting, 1, ends);
    return ends;
}

} // namespace TinyPdf::Internal
