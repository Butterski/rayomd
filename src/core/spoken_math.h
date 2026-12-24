// SPDX-License-Identifier: Apache-2.0

#pragma once

// A formula as English words, for the /Alt of a tagged PDF's Formula: what a reader hears where its
// program does not read the MathML beside it. Built at -Os.

#include <cstddef>
#include <string>

namespace TinyPdf::Internal {

struct MathParseResult;

// Whether a formula has a command the parser does not know, which the page shows as a word (\ce{H2O} as "ceH2O"): what it
// means is in its source alone, not in its words or its MathML.
bool HasUnknownCommand(const MathParseResult& parsed);

// Appends a parsed formula (ParseMath) in words: "\frac{a+b}{2}" as "the fraction a plus b, over 2, end fraction", "x_i^2" as
// "x sub i squared". A symbol without a word here stays the character, which a reader names itself.
// False, and nothing appended, for a formula past the parser's limits or of nothing that shows. `number` gets where in `out`
// the number of an equation begins (", tagged 1"), the end of `out` for one without.
bool AppendSpokenMath(std::string& out, const MathParseResult& parsed, size_t& number);

} // namespace TinyPdf::Internal
