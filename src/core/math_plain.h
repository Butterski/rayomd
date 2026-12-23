// SPDX-License-Identifier: Apache-2.0

#pragma once

// A formula as a line of plain Unicode text, for the places that hold no formula: the navigation of
// an EPUB, titles, tables of contents of the package formats, a slide's text where a program shows
// no Office Math. Built at -Os.

#include <string>
#include <string_view>

namespace TinyPdf::Internal {

// Appends `tex` as text: "\frac{a+b}{2}" as "(a + b)/2", "x_i^2" as "xᵢ²", "\sqrt{x}" as "√x".
// Scripts without characters of their own are written "x^(a/b)". One past the parser's limits, or
// of nothing that shows, is its source.
void AppendPlainMath(std::string& out, std::string_view tex);

// Heading or cell text (Block::hasMath) as it shows: its formulas so, its note references left out.
std::string PlainText(std::string_view text);

} // namespace TinyPdf::Internal
