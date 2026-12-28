// SPDX-License-Identifier: Apache-2.0
#pragma once

// PNG pages (docs/development/native_png.md): the pages a PDF would have, drawn from the renderers'
// operators in memory; no PDF is assembled or read back. tiny_pdf.cpp lays a document out and hands its
// pages over as a scene (DrawPages); page_raster.cpp draws them, several at once, with
// ContentPainter and writes them as PNGs (BuildPng, BuildBookPng in rayomd/tiny_pdf.h).

#include "rayomd/tiny_pdf.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

struct SvgForm;   // svg.h
class EmojiSet;   // emoji.h
class RightText;  // right_text.h
namespace Cff {
struct CffFont;   // cff.h
}

// A TrueType or OpenType font of the document (tiny_pdf.cpp's TtfFont), whose codes in a page are code
// points, two bytes each.
struct DocumentFont {
    const void* font = nullptr;                // null for none
    std::string_view file;                     // the font file
    const Cff::CffFont* cff = nullptr;         // its PostScript outlines; null: it has a glyf table
    const uint16_t* glyphs = nullptr;          // by code point below 65,536; 0 for one it lacks, shown as '?'
    uint16_t (*width)(const void* font, uint16_t codePoint) = nullptr;   // in 1/1000 em
    uint64_t load = 0;                         // which load of a font in this process it is
    const RightText* right = nullptr;          // a build's own copy, for text from the right: its face there, and the
    uint8_t rightFace = 0;                     // first of the glyphs that are not in the file (RightText::Built)
    uint16_t glyphCount = 0;
};

// An image of the pages: /Im<index + 1>.
struct PageImage {
    int width = 0;                   // of a raster image, in pixels
    int height = 0;
    std::string_view file;           // its PNG or JPEG file
    const SvgForm* form = nullptr;   // or an SVG's form
};

struct ScenePage {
    std::string_view layers[3];      // operators, drawn one after another: the page's own, then its bands or number and the numbers of a table of contents
    double bottom = 0.0;             // of its box, in points; the left is 0
    double top = 0.0;
};

// The TrueType fonts a document may have: /F1 regular, /F2 bold, /F4 italic, /F5 bold italic, and of a deck
// /F3 for code and /F6 to /F8 for characters the others lack.
constexpr int kDocumentFonts = 8;

// A document's pages, views of the builder's buffers.
struct PageScene {
    double width = 0.0;              // of every page
    std::vector<ScenePage> pages;
    std::vector<PageImage> images;
    DocumentFont fonts[kDocumentFonts];   // by the number in their names less one; no first one: the standard fonts
    bool serif = false;              // pages name Times' faces, /S1, /S2, /S4 and /S5
    const EmojiSet* emoji = nullptr; // of /E1 and on, null for a document without
    DocumentFont (*fallback)() = nullptr;   // a font for the standard fonts where the system has no faces like them
};

class PageSink {
public:
    // Draws the pages before it returns: the error, or the images it could not draw.
    virtual BuildResult Take(const PageScene& scene) = 0;

protected:
    ~PageSink() = default;
};

// Lays `markdown` out as BuildPdf does, and `book` as BuildBookPdf does, and hands `sink` the pages.
// Defined in tiny_pdf.cpp.
BuildResult DrawPages(const std::string& markdown, const PdfOptions& options, PageSink& sink);
BuildResult DrawBookPages(const Book& book, const PdfOptions& options, PageSink& sink);

} // namespace TinyPdf::Internal
