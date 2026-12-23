// SPDX-License-Identifier: Apache-2.0
#pragma once

// The text of PNG pages (page_raster.cpp): the faces that the fonts a page names stand for, and strings
// drawn in them, their letters as masks kept from page to page (raster/glyph_masks.h). The pen moves by
// the advances the PDF gives a viewer, whatever face draws the letters.

#include "content_painter.h"
#include "page_scene.h"
#include "../raster/glyph_masks.h"

#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// The faces of a build's pages.
class PageFonts {
public:
    // `document`: the regular, bold, italic and bold italic fonts of a document in TrueType fonts, the
    // regular one null for a document in the standard fonts. Those are drawn in the system's faces that
    // look like them, or in `fallback` where it has none (null: they are then not drawn). `serif`: the pages
    // name Times' faces too.
    PageFonts(const DocumentFont (&document)[4], const DocumentFont& fallback, bool serif);
    ~PageFonts();
    PageFonts(const PageFonts&) = delete;
    PageFonts& operator=(const PageFonts&) = delete;

    // Whether the system has a face for the standard fonts; one of its sans family stands in for Times.
    static bool SystemHasFaces();

    // The number of the font a page names: /F1 to /F5, /FN (Helvetica in a document of TrueType
    // fonts), a formula's /M1 to /M5, and /S1, /S2, /S4 and /S5, Times' faces (slides); -1 for any other.
    static int Number(std::string_view name);

private:
    friend class PageText;
    struct Face;
    struct LatinFaces;
    struct Faces;
    std::unique_ptr<Faces> faces_;
};

// Draws strings of a build's pages on one thread; `cancel` is the build's.
class PageText {
public:
    PageText(const PageFonts& fonts, const std::atomic<bool>* cancel);
    // Shows `bytes` in the painter's font, state and text matrix, which it moves to their end.
    void Show(ContentPainter& painter, const std::string& bytes);
    // Lets go of masks that a canvas only recorded (Canvas::Record), once they are drawn.
    void Release() { masks_.Release(); }

private:
    // Where the cache has the masks of one-byte codes, at each quarter of a pixel: their place and one, 0 for not known.
    struct Strike {
        uint32_t face, size64, slant, generation;
        uint16_t places[256 * 4];
    };
    static constexpr size_t kMaxStrikes = 16;   // 2 KB each: a page's sizes and styles
    Strike& StrikeOf(const RayoMd::Raster::GlyphKey& key);

    const PageFonts& fonts_;
    RayoMd::Raster::GlyphCache masks_;
    std::vector<Strike> strikes_;
    RayoMd::Raster::Path outline_;
};

} // namespace TinyPdf::Internal
