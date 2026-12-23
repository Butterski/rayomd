// SPDX-License-Identifier: Apache-2.0

#pragma once

// Which way text runs: from the left, or from the right as Hebrew, Arabic, Syriac, Thaana and N'Ko do.
// Built at -Os.

#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

struct Block;

enum class TextWay : unsigned char { None, Left, Right };

// Whether `text` may hold a letter that runs from the right: false for nearly every document, after one pass.
bool MayRunFromRight(std::string_view text);

// The way of a paragraph's Markdown by its first letter, as HTML's dir="auto" finds it, none counted in code,
// formulas, tags and character references; None without a letter near its start. Where the text around it runs
// from the right (`fromRight`) any letter that does decides: a paragraph of Arabic may begin with a name in
// Latin ones.
TextWay WayOf(std::string_view text, bool fromRight);
// The same of a block by its text, its table's header or what it holds, and of the first of `blocks` that has a way;
// None past a few dozen of them.
TextWay WayOf(const Block& block, bool fromRight);
TextWay WayOf(const std::vector<Block>& blocks, bool fromRight);

// Whether `language`, a BCP 47 tag, is written from the right.
bool RunsFromRight(std::string_view language);

} // namespace TinyPdf::Internal
