// SPDX-License-Identifier: Apache-2.0

#pragma once

// Formulas as Office Math (OMML) for DOCX and PPTX, written from the math parser's node tree: the structure
// of the TeX (fractions, scripts, n-ary operators, delimiters, matrices, accents), not a layout.
// Only what LibreOffice's import reads too, never an empty argument (U+200B fills one), never an
// m:oMath inside another. Contract: docs/development/native_docx.md ("Math"). Built at -Os.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace TinyPdf::Internal {

struct MathParseResult;

// Appends `tex` (one formula's TeX, without its delimiters) as an m:oMath, inside an m:oMathPara
// centred when `display`, and returns true. Returns false and appends nothing for a formula the
// parser shows as its source (past a limit) or that holds nothing: the caller shows its TeX.
// `parsed` is the parse's arena, reused from call to call. With `drawing` it is a slide's, inside DrawingML's
// a14:m: its runs have DrawingML's properties, in which Word's have no place, and the properties of
// matrices that PowerPoint does not take (MS-ODRAWXML 2.1.1) are left out. In a DOCX its runs have the
// colour `rgb`, unless that is 0.
struct OmmlText {
    int size = 1800;      // hundredths of a point
    uint32_t rgb = 0;
};
bool AppendOmml(std::string& out, std::string_view tex, bool display, MathParseResult& parsed, const OmmlText* drawing = nullptr,
    uint32_t rgb = 0);

} // namespace TinyPdf::Internal
