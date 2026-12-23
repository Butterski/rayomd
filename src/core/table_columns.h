// SPDX-License-Identifier: Apache-2.0

#pragma once

// The widths of a table's columns by what their cells hold, for outputs that must fix them: a PDF's pages, a
// DOCX or ODT whose program does not lay columns out itself (LibreOffice, Google Docs). Built at -O2: it
// reads every table's text.

#include "table_rows.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace TinyPdf::Internal {

// How a table's cells are set, in points: the text's size, the padding at its sides, and that above and below it.
struct TableLook {
    double size;
    double padding;
    double above;
};
// The usual one, and those of a table whose words do not fit side by side in it: named styles in both formats.
constexpr TableLook kTableLooks[] = { { 9.6, 5.0, 3.0 }, { 8.5, 3.0, 2.0 }, { 7.0, 2.0, 1.5 } };
constexpr char kTableSizes[][9] = { "", "Small", "Smallest" };   // what their styles' names end with

class TableColumns {
public:
    // Reads the cells of `count` columns of a table from column `first` on, inline Markdown in UTF-8 or, with
    // `winAnsi`, in WinAnsiEncoding, the first row's bold. `rows` must outlive it.
    TableColumns(const TableRows& rows, size_t first, size_t count, bool winAnsi = false);

    struct Fitted {
        std::vector<int> ends;   // where each column ends; the last is `total`
        size_t look;             // of kTableLooks
    };
    // The columns of a table `total` twips wide, at least their count, in the first look in which every word is whole.
    // Where none has the room, words are cut, those longer than most of the table before others, and numbers only when no
    // word is left to cut.
    Fitted Fit(int total) const;

    // Where each column ends in a table `total` wide, for text of `size` and `padding` at each side of it, all in one unit.
    // No column is narrower than its longest word, or than a longest line of up to ten em, while they fit side by side.
    // Tables of short cells share the room left equally, others in proportion to what a cell still takes on one line.
    std::vector<int> Ends(int total, double size, double padding) const;

private:
    struct Column {
        uint32_t word = 0;   // the longest word, part of a word between hyphens and line of a cell, 1/1000 em of Helvetica
        uint32_t part = 0;
        uint32_t line = 0;
    };
    struct Setting {         // a size and a padding in the unit of the table's width
        double size;
        double padding;
    };
    struct Widths {          // of each column: the least it takes, what it would like
        std::vector<double> least, wish;
        double leastSum = 0.0, wishSum = 0.0;
    };
    size_t Share(int total, const Setting* settings, size_t count, std::vector<int>& ends) const;
    bool Takes(double total, const Setting& setting, bool lines, bool parts, double longest, const std::vector<uint32_t>& numbers, Widths& widths) const;
    std::vector<uint32_t> Numbers(uint32_t least) const;

    const TableRows& rows_;
    const size_t first_;
    const uint16_t* const units_;   // what a byte adds to a word
    std::vector<Column> columns_;
};

} // namespace TinyPdf::Internal
