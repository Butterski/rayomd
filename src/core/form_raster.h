// SPDX-License-Identifier: Apache-2.0
#pragma once

// The PNG a DOCX keeps beside each SVG picture (a Mermaid diagram, an SVG image or logo): the PDF
// form ConvertSvg makes of the SVG (svg.h), drawn by the rasterizer of src/raster/ (rayomd-gui's),
// its text in a TrueType face of the theme or the system, written as a PNG with RayoMD's own
// DEFLATE encoder. Word 2019 and later, Microsoft 365 and LibreOffice 24.2 and later draw the SVG;
// Word 2016, earlier LibreOffice and Google Docs the PNG. Contract: docs/development/native_docx.md.

#include "rayomd/tiny_pdf.h"
#include "svg.h"
#include "../raster/surface.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace TinyPdf::Internal {

// A build's PNGs of forms. Its limits hold for all the pictures of the build.
class FormRasterizer {
public:
    explicit FormRasterizer(const PdfOptions& options);
    ~FormRasterizer();
    FormRasterizer(const FormRasterizer&) = delete;
    FormRasterizer& operator=(const FormRasterizer&) = delete;

    // The host ConvertSvg makes a form to draw with: text measured as an SVG's layout measures it
    // (Helvetica's widths, as the DOCX's diagrams are laid out), written as UTF-8 for the
    // rasterizer, the PNGs among data: images decoded and charged to the build's decode budget.
    SvgHost& Host();
    // Draws `form`, made with Host(), at `scale` pixels a point (less where the picture would pass
    // 4,096 x 4,096 pixels) onto a transparent background, as a PNG into `png`: RGB when every
    // pixel is opaque, else RGBA. Text is set in the first of the theme's font (TrueType outlines),
    // RAYOMD_FONT and the sans fonts the common systems install that opens, stretched to the width
    // the layout gave it; without one the text is left out. False when the build's pixels (2^28)
    // are spent or the build was cancelled. The data: images the form drew are let go after it.
    bool Draw(const SvgForm& form, double scale, std::string& png);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// For the tests: the PNG of an image (premultiplied, raster/surface.h), and a PNG's pixels as such
// an image, as a data: image of a form is decoded: 8- and 16-bit channels, grey, grey and alpha,
// RGB, RGBA and palettes of 1 to 8 bits, without interlacing; false for anything else and for more
// than `budget` pixels, which it takes from `budget`.
bool EncodePngPixels(const RayoMd::Raster::Image& image, std::string& png);
bool DecodePngPixels(std::string_view png, RayoMd::Raster::Image& image, uint64_t& budget);

} // namespace TinyPdf::Internal
