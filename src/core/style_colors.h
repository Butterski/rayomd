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
// Those without a theme.
constexpr Colors kStyleColors = {
    0x141414, 0x050505, 0x0D4DAD, 0xADADAD, 0x739EB8, 0x2E2E2B, 0xF0F0EB, 0xF2F2ED, 0xE8EDF2, 0xB8B8B8,   // text to border
    0xF0F2F5, 0x2E383F, 0xFFF8C5, 0xF7F7F2, 0x1F1F1F, 0xDAFBE1, 0xFFEBE9,                                 // quoteFill to deleted
    0x737373,   // the PDF's bands: 0.45 grey
    { 0x739EB8, 0x0A69D9, 0x1A8038, 0x824FDE, 0x996600, 0xD1242E, 0x00949E, 0x808080 },
    // The titles: the bars' colours, darkened where they had less than WCAG's 4.5:1 on quoteFill.
    { 0x739EB8, 0x0A69D9, 0x197D37, 0x824FDE, 0x946300, 0xD1242E, 0x007982, 0x6D6D6D },
    { 0x1F1F1F, 0x59636E, 0x0A3069, 0x0550AE, 0xCF222E, 0x6639BA, 0x953800, 0x116329, 0x82071E, 0x8250DF },
};
Colors MakeColors(const PdfOptions& options);
// --black-text: black below half luminance, else the grey of it.
uint32_t Grey(uint32_t rgb);

} // namespace TinyPdf::Internal
