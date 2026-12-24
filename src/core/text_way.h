// SPDX-License-Identifier: Apache-2.0

#pragma once

// Which way text runs: from the left, or from the right as Hebrew, Arabic, Syriac, Thaana and N'Ko do.
// Built at -O2, for one pass over a table's text.

#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

struct Block;
struct DocumentMetadata;   // front_matter.h

enum class TextWay : unsigned char { None, Left, Right };

// Whether `text` may hold a letter that runs from the right, and whether it does.
bool MayRunFromRight(std::string_view text);
bool HasLetterFromRight(std::string_view text);

// The way of a paragraph's Markdown by its first letter, as HTML's dir="auto" finds it, none counted in code,
// formulas, tags and character references; None without a letter near its start. Where the text around it runs
// from the right (`fromRight`), one that begins from the left runs from there only if more of its words do, those with
// a capital counted half: a paragraph of Arabic may begin with a name in Latin letters, and one of English hold Arabic words.
TextWay WayOf(std::string_view text, bool fromRight);
// The same of a block by an HTML dir attribute (Block::way), its text, its table's header or what it holds, and of
// `blocks`: the first of them that has a way, but among text from the right any from there; None past a few dozen.
TextWay WayOf(const Block& block, bool fromRight);
TextWay WayOf(const std::vector<Block>& blocks, bool fromRight);
// The same of the list whose items [first, end) are.
TextWay WayOfList(const Block* first, const Block* end, bool fromRight);

// Whether `language`, a BCP 47 tag, is written from the right.
bool RunsFromRight(std::string_view language);

// The way its front matter gives a document, by `dir` or else `lang`; None for what its first letter decides.
TextWay WayOf(const DocumentMetadata& metadata);

} // namespace TinyPdf::Internal
