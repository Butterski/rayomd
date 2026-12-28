// SPDX-License-Identifier: Apache-2.0

#pragma once

// A formula as a line of plain Unicode text, for the places that hold no formula: the navigation of
// an EPUB, titles, tables of contents of the package formats, a slide's text where a program shows
// no Office Math. Built at -Os.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

struct MathParseResult;

// Appends `tex` as text: "\frac{a+b}{2}" as "(a + b)/2", "x_i^2" as "xᵢ²", "\sqrt{x}" as "√x".
// Scripts without characters of their own are written "x^(a/b)". One past the parser's limits, or
// of nothing that shows, is its source.
void AppendPlainMath(std::string& out, std::string_view tex);
// The same of a formula already parsed. `number` gets where in `out` the number of an equation (\tag) begins, with the blank
// before it; the end of `out` for one without.
void AppendPlainMath(std::string& out, std::string_view tex, const MathParseResult& parsed, size_t& number);

// A piece of a formula as text: raised or lowered, or a letter that is a variable, in italics.
struct MathRun {
    std::string text;
    int8_t script = 0;      // 1 raised, 2 lowered
    bool italic = false;
};
// `tex` as AppendPlainMath says it, but for its scripts, which are runs of their own: for text that has raised and
// lowered runs. A script of a script is written as there.
void AppendMathRuns(std::vector<MathRun>& out, std::string_view tex);

// Heading or cell text (Block::hasMath) as it shows: its formulas so, its note references left out.
std::string PlainText(std::string_view text);

// `text` (UTF-8), of which the document shows an emoji or more as marks (emoji.h), with the emoji that were typed: for every use of it
// but the one that shows it, as a bookmark, a title or an anchor. Its formulas stay as they are.
std::string TypedText(std::string_view text);
// Text made plain, in which a mark is without dollar signs, with `open` and `close` around each: with these a formula of heading
// text (kMathTextOpen), or of inline Markdown.
std::string WithMarksIn(std::string_view text, char open, char close);

} // namespace TinyPdf::Internal
