// SPDX-License-Identifier: Apache-2.0
#pragma once

// Draws PDF content streams, the operators the engine itself writes, with the rasterizer of
// src/raster/: the forms ConvertSvg makes of SVGs, for the pictures of DOCX and PPTX (form_raster.h),
// and the pages of PNG output (page_raster.cpp). It knows q Q cm, paths (m l c h re), their painting
// (f F f* S B B* n) and clips (W W*), rg RG g G, w J j M d, gs (/ca, /CA), sh (axial shadings of type 2
// and 3 functions), text (BT Tf Td Tm Tc Tr Tj) and Do; text and Do go to a host, which has the fonts
// and images. Other operators, marked content among them, are passed over. The content is the
// engine's own, but made of untrusted documents: every loop is bounded, and drawing has a work budget
// (raster/budget.h).

#include "../raster/budget.h"
#include "../raster/canvas.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal {

// What q saves and Q restores.
struct ContentState {
    RayoMd::Raster::Matrix ctm;
    uint32_t fill = 0;     // 0xRRGGBB
    uint32_t stroke = 0;
    uint8_t fillAlpha = 255;
    uint8_t strokeAlpha = 255;
    RayoMd::Raster::StrokeStyle style;
    size_t clips = 0;      // clips pushed since the q that started this state
    int font = 0;          // ContentHost::Font of the name Tf gave
    double fontSize = 0;
    double spacing = 0;    // Tc
    int render = 0;        // Tr: 0 filled, 1 stroked, 2 both, 3 not shown

    RayoMd::Raster::Paint FillPaint() const;
    RayoMd::Raster::Paint StrokePaint() const;
};

class ContentPainter;

// The fonts and images of the content.
class ContentHost {
public:
    // The number the painter's state has for the font a Tf names.
    virtual int Font(std::string_view name) = 0;
    // Tj: the string's bytes, shown at the painter's textMatrix, which the host moves to its end.
    virtual void ShowText(ContentPainter& painter, const std::string& bytes) = 0;
    // Do: the image or form `name` on the unit square.
    virtual void Draw(ContentPainter& painter, std::string_view name) = 0;

protected:
    ~ContentHost() = default;
};

class ContentPainter {
public:
    // Draws on `canvas`, the content's space mapped to its pixels by `base`. A form's resources are the
    // entries of its /ExtGState and /Shading (SvgForm); a page has none.
    ContentPainter(ContentHost& host, RayoMd::Raster::Canvas& canvas, RayoMd::Raster::WorkBudget& budget,
                   const RayoMd::Raster::Matrix& base, std::string_view extGStates = {}, std::string_view shadings = {});
    // Takes back the clips the content left.
    ~ContentPainter();
    ContentPainter(const ContentPainter&) = delete;
    ContentPainter& operator=(const ContentPainter&) = delete;

    // Draws `content`; false when the budget, a cancel, the host (Stop) or `maxOperators` ended it before
    // its end.
    bool Run(std::string_view content, uint32_t maxOperators = UINT32_MAX);

    // For the host.
    const ContentState& State() const { return states_.back(); }
    RayoMd::Raster::Canvas& Canvas() { return canvas_; }
    RayoMd::Raster::WorkBudget& Budget() { return budget_; }
    void Stop() { stopped_ = true; }
    // Upright boxes and straight rules from now on on whole pixels, as viewers draw a page's: their edges at the nearest
    // ones, a thin one at least a pixel thick and in its full colour. Not for forms, whose shapes may be bars of a chart.
    void SnapBoxes() { snaps_ = true; }
    RayoMd::Raster::Matrix textMatrix;

private:
    // The opacities of a graphics state (/ca, /CA).
    struct Opacity {
        double fill = 1.0;
        double stroke = 1.0;
    };
    static std::unordered_map<std::string_view, Opacity> ReadGraphicsStates(std::string_view list);

    static constexpr size_t kOperands = 8;

    // The operator's last `n` operands, Operand(0) the first of them; false without that many.
    bool Has(size_t n) {
        if (count_ < n) return false;
        base_ = count_ - n;
        return true;
    }
    double Operand(size_t index) const { return operands_[base_ + index]; }
    float OperandF(size_t index) const { return static_cast<float>(operands_[base_ + index]); }
    void Operator(std::string_view name);
    void Paint(bool fill, bool stroke, RayoMd::Raster::FillRule rule);
    bool PaintSnapped(bool fill, bool stroke);
    int Snap(size_t axis, double at);
    void SnapSpan(size_t axis, double from, double to, int& first, int& end);
    void Clip();
    void Shade();

    ContentHost& host_;
    RayoMd::Raster::Canvas& canvas_;
    RayoMd::Raster::WorkBudget& budget_;
    std::unordered_map<std::string_view, Opacity> graphicsStates_;
    std::unordered_map<std::string_view, std::string_view> shadings_;   // the dictionaries' text
    std::vector<ContentState> states_;
    size_t skipped_ = 0;              // q past kMaxStates, whose Q are passed over
    bool stopped_ = false;
    size_t base_ = 0;                 // Has: where the operator's operands start
    // Shadings read once, by name and fill opacity.
    std::unordered_map<std::string, std::shared_ptr<const RayoMd::Raster::LinearGradient>> gradients_;
    double operands_[kOperands] = {};
    size_t count_ = 0;
    std::string_view name_;
    std::vector<float> dash_;
    RayoMd::Raster::Path path_;
    bool clip_ = false;
    RayoMd::Raster::FillRule clipRule_ = RayoMd::Raster::FillRule::NonZero;
    RayoMd::Raster::Matrix lineMatrix_;
    // Where edges went lately, by axis: one that two boxes share is written twice, a hundredth of a point apart, and goes
    // to one pixel.
    struct Edge {
        double at;
        int pixel;
    };
    static constexpr size_t kEdges = 32;
    Edge edges_[2][kEdges];
    size_t edgeCount_[2] = {};
    bool snaps_ = false;
};

// The number in the image name "Im<number>"; 0 for any other name.
size_t ImageNumber(std::string_view name);

} // namespace TinyPdf::Internal
