// SPDX-License-Identifier: Apache-2.0

#pragma once

// The names of figures, tables, equations, listings and sections in pandoc-crossref's syntax: what "{#fig:x}" and
// "@fig:x" look like, and nothing of what is made of them (crossref.h). The parser, Obsidian's dialect, the embedded
// notes and the decks ask here. Built at -Os: only text that may hold a name comes here.

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

struct Block;

// "{#fig:x width=50%}": the name anywhere among the attributes, behind a blank or first, and not in quotes.
struct Label {
    enum Kind : uint8_t { Figure, Table, Equation, Listing, Section, None };

    Kind kind = None;               // None: there is no label
    std::string_view name;          // "fig:x"
    std::string_view attributes;    // all between the braces
    size_t begin = 0, end = 0;      // of the braces with what is between them

    // The value of key=value or key="value"; empty without one.
    std::string_view Value(std::string_view key) const;
    // The first attribute that begins with `start`, a class with "."; empty without one.
    std::string_view Starting(std::string_view start) const;
};

// What a search for a figure's or a listing's label may look for first.
constexpr std::string_view kFigureSign = "#fig:", kListingSign = "#lst:";

// The kind whose "fig:" stands at text[at]. With `capital`, which it sets, "Fig:" counts too.
Label::Kind KindAt(std::string_view text, size_t at, bool* capital = nullptr);
// The label whose brace stands at text[open]: it ends at the next '}' outside quotes, before any other '{' and within 4,096
// bytes, so that a million open braces are read once each.
Label LabelAt(std::string_view text, size_t open);
// The label a text ends with, but for blanks.
Label LabelEnds(std::string_view text);

// Whether "@fig:x" or, with `capital`, "@Fig:x" stands at text[at], an '@'. `utf8`: the text is UTF-8, not WinAnsi bytes.
bool ReferenceAt(std::string_view text, size_t at, bool utf8, bool* capital);
// Where a name that begins at `at` ends, as Pandoc reads a citation's key: letters, digits and '_' of any script, and
// single punctuation between them.
size_t NameEnd(std::string_view text, size_t at, bool utf8);
// Whether a word ends before `at`, past the underscores that may begin an emphasis there: "me@fig:x" is no reference.
bool WordBefore(std::string_view text, size_t at, bool utf8);

struct Span {
    size_t begin, end;
};
// The code spans of a text in their order, as the inline parser reads them.
std::vector<Span> CodeSpans(std::string_view text);
// Where the label "{#sec:x}" that ends a heading's Markdown begins, or npos; not one in code or with an escape.
size_t SectionLabel(std::string_view markdown);

// What the parser says of names, on the ParseBudget: a document without any must not pay for a look at its blocks. Names
// do not count in footnotes, nor in text that is parsed for something else (ParseBudget::countLabels).

// Of a paragraph's or item's Markdown: whether it has a label is looked at only where it ends with '}', as a figure or
// caption does, or begins with '$', as a formula may with text behind its label.
void NoteLabels(std::string_view text);
inline void NoteText(std::string_view text) {
    if (!text.empty() && (text.back() == '}' || text.front() == '$')) NoteLabels(text);
}
// Of a heading whose Markdown ends with '}': Block::task, as its plain text no longer tells a label from code.
void NoteHeading(Block& heading, std::string_view markdown);
// Block::task of a heading whose label leaves it out of the count, "{#sec:x .unnumbered}" or "{#sec:x -}".
constexpr uint8_t kUnnumbered = 2;
// Of a display formula over several lines, whose last ends with a label ("$$ {#eq:x}"): the label goes behind the TeX,
// with Block::task.
void NoteFormula(Block& formula, std::string_view lastLine);
// Of the code block at the end of `blocks`, whose info string ends with '}', ```{#lst:x .python caption="..."}: its
// language, and before it an Anchor with Block::task, the name, a blank and the caption, if it has one.
void NoteListing(std::vector<Block>& blocks, std::string_view info);

} // namespace TinyPdf::Internal
