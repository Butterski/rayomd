// SPDX-License-Identifier: Apache-2.0

#pragma once

// The family a font calls itself, by which Word, PowerPoint and LibreOffice find it: what a
// document names for a theme's font (DOCX, PPTX, ODT). Every read is bounds-checked, as font files
// are untrusted. Built at -Os.

#include "rayomd/tiny_pdf.h"

#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// The family (name ID 1) of the font file at `path`, of which only its table directory and name
// table are read: its Windows Unicode name in US English, else another, else the Macintosh Roman
// one's ASCII, at most 31 characters. Empty when it cannot be read or is no font.
std::string FileFontFamily(const std::string& path);
// The same of a font's bytes.
std::string BytesFontFamily(std::string_view bytes);

// --embed-fonts: a face of a theme's font, its file whole.
struct ThemeFace {
    int face;   // 0 regular, 1 bold, 2 italic, 3 bold italic
    std::string bytes;
};
// The theme's TrueType faces of `family`, the regular one's (Word and LibreOffice take a face as a
// style of its family by the name, and Word embeds no other outlines), at most kMaxFontBytes in all;
// none when the regular face cannot be read, as the family would then show another.
std::vector<ThemeFace> ReadThemeFaces(const PdfTheme& theme, const std::string& family);

} // namespace TinyPdf::Internal
