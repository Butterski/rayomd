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
#include <vector>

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
    // 4,096 x 4,096 pixels) onto a transparent background, as a PNG into `png`: in a palette (indexed_png.h),
    // or, with an image, a gradient or more colours, RGB when every pixel is opaque, else RGBA. Text is set in the first of the theme's font (TrueType outlines),
    // RAYOMD_FONT and the sans fonts the common systems install that opens, stretched to the width
    // the layout gave it; without one the text is left out. False when the build's pixels (2^28)
    // are spent or the build was cancelled. The data: images the form drew are let go after it.
    bool Draw(const SvgForm& form, double scale, std::string& png);
    // The PNG of an SVG (ConvertSvg with Host(), then Draw) and its form's size in points. Kept for
    // the process by the faces' files, the scale and the SVG's bytes, with what the drawing took of
    // the build's pixels and decode budget: a later build (an export of the same document again,
    // --serve, a batch's shared diagrams) takes it where its budgets would allow the drawing and
    // charges them the same, so its document is the one an uncached build writes. The bytes are
    // shared, not copied, with the package that stores them. At most 32 MiB in all; not one whose
    // data: image could not be decoded. False as ConvertSvg or Draw are.
    bool DrawSvg(std::string_view svg, double scale, std::shared_ptr<const std::string>& png, double& width,
                 double& height);
    // Draws `form`, made with Host(), as Draw does, stretched over `width` by `height` pixels and into
    // `image`: for a viewer (rayomd-gui), which draws a picture again at the size it is shown at.
    // Only the engine library has it.
    bool DrawPixels(const SvgForm& form, int width, int height, RayoMd::Raster::Image& image);
    // Whether the process has a CPU to spare for DrawAhead.
    static bool CanDrawAhead();
    // Draws `svgs` as DrawSvg would on the process's helper threads (each with its own fonts, buffers
    // and the budgets of a build of one picture) while the build goes on, keeping them as DrawSvg
    // does, and returns at once. This rasterizer's DrawSvg of one of them then waits for the helper
    // drawing it, or draws it itself where no helper has yet; it charges the build's budgets as with
    // a kept picture, so the build's output is the same either way. A later call, and the
    // rasterizer's end, let no helper take more of the earlier SVGs. The views are read before it
    // returns.
    void DrawAhead(const std::vector<std::string_view>& svgs, double scale);
    // For the tests: the pictures the process has drawn (Draw calls that got as far as drawing).
    static uint64_t DrawnPictures();

private:
    struct Impl;
    struct Ahead;   // DrawAhead's pictures and helpers
    std::unique_ptr<Impl> impl_;
};

// For the tests: the PNG of an image (premultiplied, raster/surface.h), and a PNG's pixels as such
// an image, as a data: image of a form is decoded: 8- and 16-bit channels, grey, grey and alpha,
// RGB, RGBA and palettes of 1 to 8 bits, without interlacing; false for anything else and for more
// than `budget` pixels, which it takes from `budget`.
bool EncodePngPixels(const RayoMd::Raster::Image& image, std::string& png);
bool DecodePngPixels(std::string_view png, RayoMd::Raster::Image& image, uint64_t& budget);

} // namespace TinyPdf::Internal
