// SPDX-License-Identifier: Apache-2.0

#pragma once

// The widths of a table's columns by what their cells hold, for outputs that must fix them: a DOCX
// or ODT whose program does not lay columns out itself (LibreOffice, Google Docs). Built at -O2: it
// reads every table's text.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace TinyPdf::Internal {

class TableColumns {
public:
    // Reads the cells of `count` columns of a table from column `first` on, inline Markdown in UTF-8, the
    // first row's bold.
    TableColumns(const std::vector<std::vector<std::string>>& rows, size_t first, size_t count);

    // Where each column ends in a table `total` wide, for text of `size` and `padding` at each side of
    // it, all in one unit; the last is `total`, at least the count of columns. No column is narrower
    // than its longest word, or than a longest line of up to ten em, while they fit side by side. Tables
    // of short cells share the room left equally, others in proportion to what a cell still takes on one line.
    std::vector<int> Ends(int total, double size, double padding) const;

private:
    struct Column {
        uint32_t word = 0;   // the longest word, part of a word between hyphens and line of a cell, 1/1000 em of Helvetica
        uint32_t part = 0;
        uint32_t line = 0;
    };
    std::vector<Column> columns_;
};

} // namespace TinyPdf::Internal
