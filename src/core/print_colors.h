// SPDX-License-Identifier: Apache-2.0

#pragma once

// --black-text (PdfOptions::blackText): the colours of finished page content turned into greys
// for a black-and-white printer, in place. Every "r g b rg" or "r g b RG" becomes DeviceGray of
// its luminance Y = 0.299 r + 0.587 g + 0.114 b, every "v g" or "v G" stays grey: below 0.5 as
// black ("0 g"), else at Y, so text, links, bars and code turn black and fills stay light. The
// replacement is written over the operator and its operands and padded with spaces, so offsets
// and stream lengths do not move. The tokenizer reads the content RayoMD writes: literal strings
// with escapes, hex strings, "<< >>" property lists, names, numbers; other operands pass through.
// Built on its own, out of tiny_pdf.cpp's inlining budget: only this mode runs it.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// The colour operators of the content in [begin, end) as greys: in AVX2 where the CPU has it,
// else in SSE2 where the target has it, with the operators met before taken from a memo.
void PrintColors(char* begin, char* end);

// The same, byte by byte and without the memo: the reference the others must match byte for byte
// (the tests compare them, and the SSE2 scan too).
void PrintColorsScalar(char* begin, char* end);
#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
void PrintColorsSse2(char* begin, char* end);
#endif

inline void PrintColors(std::string& stream) {
    if (!stream.empty()) PrintColors(&stream[0], &stream[0] + stream.size());
}

// A build's content: its pages, rendered into `pdf` from `starts[0]` to its end, and the streams
// laid over them (a theme's bands, its cover, the table of contents' numbers).
void PrintColors(std::string& pdf, const std::vector<size_t>& starts, std::vector<std::string>& bands,
    std::string& cover, std::vector<std::string>& overlays);

// Slides (slides.h) draw with the renderers, in the style's colours, and are then given their own.
// One of the style's: its operands as the renderers write them, and what they become where they fill
// (rg) and where they stroke (RG), as 0xRRGGBB.
struct OperandColor {
    std::string_view from;
    uint32_t fill;
    uint32_t stroke;
};
// The "r g b rg" and "r g b RG" of the content in [begin, end) whose operands are an entry's as that
// entry has them, over the same bytes: with three decimals where they go there, else fewer.
void RecolorContent(char* begin, char* end, const OperandColor* colors, size_t count);

// `rgb` as the operands of a colour operator, "1 .5 .25", with at most `decimals` (0 to 3) decimals each,
// at `out`, which has kColorOperandBytes; the bytes written.
constexpr size_t kColorOperandBytes = 14;
size_t WriteColorOperands(char* out, uint32_t rgb, unsigned decimals = 3);

} // namespace TinyPdf::Internal
