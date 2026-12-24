// SPDX-License-Identifier: Apache-2.0

#pragma once

// The cells of a table block (Block::rows): the text of all of them in one string and each cell a
// range of it, so a table takes three allocations and the readers get views. A string a cell and a
// vector a row were a third of what parsing a page of tables took.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

class TableRows {
    struct Cell {
        uint32_t begin = 0;     // Table::text[begin, begin + size)
        uint32_t size = 0;
    };
    struct Table {
        std::string text;
        std::vector<Cell> cells;    // row by row, `columns` a row
        std::vector<int> aligns;
        size_t columns = 0;
        bool markdown = false;      // HoldsMarkdown
    };

public:
    // The cells of one row, valid until the table changes.
    class Row {
    public:
        class Iterator {
        public:
            std::string_view operator*() const { return { text + cell->begin, cell->size }; }
            Iterator& operator++() { cell++; return *this; }
            bool operator!=(const Iterator& other) const { return cell != other.cell; }

        private:
            friend class Row;
            Iterator(const char* textOf, const Cell* at) : text(textOf), cell(at) {}
            const char* text;
            const Cell* cell;
        };
        size_t size() const { return count; }
        std::string_view operator[](size_t column) const { return { text + first[column].begin, first[column].size }; }
        Iterator begin() const { return Iterator(text, first); }
        Iterator end() const { return Iterator(text, first + count); }

    private:
        friend class TableRows;
        Row(const char* textOf, const Cell* cells, size_t columns) : text(textOf), first(cells), count(columns) {}
        const char* text;
        const Cell* first;
        size_t count;
    };
    class Iterator {
    public:
        Row operator*() const { return rows[row]; }
        Iterator& operator++() { row++; return *this; }
        bool operator!=(const Iterator& other) const { return row != other.row; }

    private:
        friend class TableRows;
        Iterator(const TableRows& of, size_t at) : rows(of), row(at) {}
        const TableRows& rows;
        size_t row;
    };

    // A cell of a table with formulas or note references that has one: its text as the block keeps
    // it (Block::hasMath), set by ShowPlain.
    struct Special {
        size_t row = 0;
        size_t column = 0;
        std::string text;
    };

    // The longest text of a table's rows; a line that would pass it starts no table and ends one.
    static constexpr size_t kMaxTextBytes = size_t(1) << 30;

    TableRows() = default;      // no table: no rows
    // A table of `columns` columns whose cells AddCell gives.
    TableRows(size_t columns, std::vector<int> aligns);
    // A pipe table with the header line `header`, whose cells are its columns.
    TableRows(std::string_view header, std::vector<int> aligns);

    bool empty() const { return table == nullptr || table->cells.empty(); }
    size_t size() const { return empty() ? 0 : table->cells.size() / table->columns; }
    size_t Columns() const { return table != nullptr ? table->columns : 0; }
    // The text of all cells, in any order.
    std::string_view Text() const { return table != nullptr ? std::string_view(table->text) : std::string_view(); }
    Row operator[](size_t row) const {
        return Row(table->text.data(), table->cells.data() + row * table->columns, table->columns);
    }
    Iterator begin() const { return Iterator(*this, 0); }
    Iterator end() const { return Iterator(*this, size()); }
    // A column's alignment: 0 centred, 1 right, -1 left or none given.
    int Align(size_t column) const {
        return table != nullptr && column < table->aligns.size() ? table->aligns[column] : -1;
    }

    bool operator==(const TableRows& other) const;
    bool operator!=(const TableRows& other) const { return !(*this == other); }

    // The next cell, row by row.
    void AddCell(std::string_view text);
    // The line of a pipe table's row: its cells up to the header's count, the missing ones empty and
    // taken from `paddedCells`. False, adding nothing, when it needs more than those or the table
    // would grow past kMaxTextBytes.
    bool AddLine(std::string_view line, size_t& paddedCells);
    // Another text for a cell. `text` must not view this table's.
    void Set(size_t row, size_t column, std::string_view text);
    // The cells of a table with formulas or note references: those in `special`, in reading order,
    // take its text, the inline Markdown of all others is made plain and loses the bytes that mark
    // a formula, so that the only ones left are those `special` has. But where these
    // have emoji alone (kEmojiMark) all cells keep their inline Markdown.
    void ShowPlain(const std::vector<Special>& special);
    // Of a table with Block::hasMath: whether it is one with emoji alone, whose cells are inline Markdown.
    bool HoldsMarkdown() const { return table->markdown; }
    // The same of a table made of inline Markdown (HTML's): whether it has emoji, and so is one with Block::hasMath.
    bool FindEmoji();

private:
    size_t Split(std::string_view line, size_t maxCells);
    size_t SplitEscaped(std::string_view body, size_t maxCells);
    void SetCell(Cell& cell, std::string_view text);
    std::unique_ptr<Table> table;
};

} // namespace TinyPdf::Internal
