// SPDX-License-Identifier: Apache-2.0

#pragma once

// Formulas as MathML for ODT and tagged PDFs, written from the math parser's node tree: the structure of the TeX,
// not a layout (omml.h does the same for DOCX). Beside the MathML stands the same formula in
// LibreOffice Math's own language, StarMath 5.0, as the annotation LibreOffice writes and reads:
// it lays a formula out from that text, and what it would make of the MathML alone loses accents
// and shows operators without two operands as errors. Contract: docs/development/native_odt.md
// ("Math"). Built with the math units' small-step options.

#include <cstdint>
#include <string>
#include <string_view>

namespace TinyPdf::Internal {

struct MathParseResult;

// The box LibreOffice lays a formula out in, estimated in em of the text's size: the frame around
// the formula is made of it, as LibreOffice stretches the formula to its frame.
struct MathMlBox {
    double width = 0;
    double ascent = 0;    // above the baseline
    double descent = 0;   // below it
};

// Appends `tex` (one formula's TeX, without its delimiters) as a <math> element and returns true,
// its box in `box`. Returns false and appends nothing for a formula the parser shows as its source
// (past a limit) or that holds nothing: the caller shows its TeX. `parsed` is the parse's arena and
// `star` the annotation's text, both reused from call to call. The formula has the colour `rgb`, unless
// that is 0.
bool AppendMathMl(std::string& out, std::string_view tex, bool display, MathParseResult& parsed, std::string& star,
    MathMlBox& box, uint32_t rgb = 0);

// The same for a tagged PDF, of a formula already parsed: no annotation, no colour, and a symbol that no
// reader sets in italics is not marked as upright, which one would say ("normal infinity"). `star` is
// working memory.
bool AppendPlainMathMl(std::string& out, const MathParseResult& parsed, bool display, std::string& star);

} // namespace TinyPdf::Internal
