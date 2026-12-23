// SPDX-License-Identifier: Apache-2.0

#pragma once

// How wide the words of a table are, for the outputs whose reader lays it out (HTML, EPUB): whether they fit its page
// side by side. Cells are inline Markdown. It reads few of a cell's bytes, as nearly all hold no longer word than the
// column has: table_columns.h reads every one, for outputs that fix the widths. Built at -O2.

#include "table_rows.h"
#include "../common/compiler.h"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// What a page asks of a table, widths in em of the table's text.
struct TablePage {
    double width;          // the page's
    double whole;          // the most a column's longest word counts as
    double prose;          // the least a column with a cell of sentences should have
    size_t unit;           // the most bytes of a number with its unit
};

class TableWords {
public:
    // What is noted of a cell: a word of 24 letters or more, those of a link's target and of tags not counted, which may
    // be broken anywhere; 60 bytes or more, sentences; in a right-aligned column a number with its unit, "1 480 KB":
    // short, with a digit and a blank.
    static constexpr uint8_t kLongWord = 1, kProse = 2, kUnit = 4;

    // Reads the cells of `rows` for `page`, `padding` beside each column's words.
    void Read(const TableRows& rows, const TablePage& page, double padding);

    // The width the table needs to show its words whole, and what a column needs of it, to a tenth. 0 where so few
    // columns fit in any case: then no column has one.
    double Width() const { return width_; }
    double Width(size_t column) const { return columns_[column].width; }
    // Whether the table's text has other characters than ASCII's.
    bool Foreign() const { return foreign_; }
    // Of each cell of a row.
    const uint8_t* Notes(size_t row) const { return notes_.data() + row * columns_.size(); }
    // TableRows::Align.
    RAYOMD_HOT_INLINE int Align(size_t column) const { return columns_[column].align; }

private:
    struct Column {
        std::string_view head, word, unit;   // the longest word of the header and of the other cells, and the longest number
        size_t most = 0;                     // the letters of the longer of the two words
        double width = 0.0;
        int align = -1;
        bool prose = false;
    };
    std::vector<Column> columns_;
    std::vector<uint8_t> notes_;
    std::vector<uint64_t> solid_;   // a bit a byte of the table's text: no blank
    bool foreign_ = false;
    double width_ = 0.0;
};

} // namespace TinyPdf::Internal
