// SPDX-License-Identifier: Apache-2.0

#pragma once

// The style's colours as 0xRRGGBB, for the outputs that write them out (EPUB, DOCX, PPTX, ODT,
// HTML) and the slides, which draw in others (deck_looks.h). The PDF's pages have the same as
// operands (tiny_pdf.cpp's DocumentColors). Built at -Os.

#include "rayomd/tiny_pdf.h"

#include <cstdint>

namespace TinyPdf::Internal {

// The colours of a document's parts (Appendix B of the EPUB contract): the style's, those a theme
// sets, all greyed by --black-text (MakeColors).
struct Colors {
    uint32_t text, heading, link, rule, quoteBar, codeText, codeFill, codeTile, tableFill, border;
    uint32_t quoteFill, quoteText, mark, mathTile, plainCode, inserted, deleted;
    uint32_t muted;           // a DOCX's header and footer
    uint32_t alerts[8];       // [1] .. [7]: Block::alert's bars
    uint32_t alertTitles[8];  // [1] .. [7]: their titles, 4.5:1 on quoteFill
    uint32_t tokens[10];      // [1] .. [9]: kCodeColorOfClass's indices
};
Colors MakeColors(const PdfOptions& options);
// --black-text: black below half luminance, else the grey of it.
uint32_t Grey(uint32_t rgb);

} // namespace TinyPdf::Internal
