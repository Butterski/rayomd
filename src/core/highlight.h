// SPDX-License-Identifier: Apache-2.0

#pragma once

// Syntax highlighting of fenced code blocks. The first word of a fence's info string names the
// language as GitHub reads it (Linguist's names and aliases); one forward pass of a small lexer
// for that language's family then gives each byte of the block a token class, which the
// renderers paint in the colours of GitHub's light theme. Linear in the length of the block for
// any input: no rule reads a byte more than a bounded number of times. Kept out of tiny_pdf.cpp,
// which sits at GCC's inlining limit.

#include <cstdint>
#include <string_view>

namespace TinyPdf::Internal {

enum CodeClass : uint8_t {
    kCodePlain,      // names, operators, punctuation, white space
    kCodeComment,
    kCodeString,
    kCodeNumber,
    kCodeKeyword,    // reserved words and built-in types
    kCodeConstant,   // true, null and the like, built-ins, JSON keys, CSS properties
    kCodeEntity,     // names of functions and types where they are defined or called
    kCodeTag,        // HTML and XML tag names, YAML keys
    kCodeVariable,   // $name and the like
    kCodeInserted,   // diff lines
    kCodeDeleted,
    kCodeRange,
    kCodeClassCount
};

// The language that the info string of a fenced code block names, or 0 for none that is
// highlighted: the block stays one colour.
uint8_t CodeLanguage(std::string_view info);

// Block::codeLanguage of a ```mermaid fence: drawn as its diagram where it can be, else as a code
// block in one colour.
constexpr uint8_t kMermaidCode = 0xFF;

// Block::codeLanguage of a listing with a name, ```{#lst:x .python}, until CrossReference reads its language.
constexpr uint8_t kNamedCode = 0xFE;

// Block::codeLanguage for a fence's info string: CodeLanguage's, else kMermaidCode for "mermaid",
// else 0. Here and not in the parser, whose inlining it would change.
uint8_t FenceLanguage(std::string_view info);

// Writes the class of each byte of `code` to `classes`, which has room for code.size().
void ClassifyCode(uint8_t language, std::string_view code, uint8_t* classes);

// The colour of each class: classes of one colour share an index, so that the renderers paint
// a stretch of them as one run. CodeColor gives the fill colour of an index as "r g b" operands,
// a view of a null-terminated string. Sixteen entries, the classes' and 0s, for SplitColorRuns's
// one-load lookup (word_bounds.h).
constexpr uint8_t kCodeColorOfClass[16] = { 0, 1, 2, 3, 4, 3, 5, 3, 6, 7, 8, 9 };
static_assert(kCodeClassCount <= 16, "SplitColorRuns looks the colours of 16 classes up");
std::string_view CodeColor(uint8_t colorIndex);
// Where the run of one colour that begins with the byte text[at] ends, at `end` at most: the bytes of a character
// stay together. `classes` are the classes of all of `text`.
size_t CodeRunEnd(std::string_view text, const uint8_t* classes, size_t at, size_t end);

// The tile behind a line whose first byte has class `codeClass`: a diff's added and removed lines
// are tinted; empty for the others, which keep the tile of the code block.
std::string_view CodeLineTile(uint8_t codeClass);

} // namespace TinyPdf::Internal
