// SPDX-License-Identifier: Apache-2.0
// Drawing into a Surface: rectangles, paths, strokes, images and alpha masks, under a stack of
// clips. Colours are premultiplied 0xAARRGGBB (surface.h).
#pragma once

#include "display_list.h"
#include "geometry.h"
#include "palette.h"
#include "path.h"
#include "raster.h"
#include "stroke.h"
#include "surface.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace RayoMd::Raster {

struct GradientStop {
    float offset = 0;  // 0..1, ascending
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
};

// An axial gradient in the space of the path it fills (before the path's matrix): a pixel takes
// t = ((p - p0) . (p1 - p0)) / |p1 - p0|^2, p its centre mapped back through the inverse matrix.
// Below 0 or above 1, t is clamped where extendStart / extendEnd is set and the pixel is left
// unpainted where it is not. The colour is interpolated in RGB, then premultiplied with alpha.
struct LinearGradient {
    PointF p0;
    PointF p1;
    std::vector<GradientStop> stops;
    bool extendStart = true;
    bool extendEnd = true;
    uint8_t alpha = 255;
};

// A solid premultiplied colour, or a gradient when `gradient` is set.
struct Paint {
    uint32_t color = 0xFF000000u;
    std::shared_ptr<const LinearGradient> gradient;

    static Paint Solid(uint32_t premultiplied) { return Paint{premultiplied, nullptr}; }
    static Paint Gradient(std::shared_ptr<const LinearGradient> g) { return Paint{0, std::move(g)}; }
};

// An image resampled for one placement on a surface: the device rectangle the image covers
// and the premultiplied sample of every pixel in it (Canvas::SampleImage).
struct ImageSamples {
    RectI rect;
    PixelVector pixels;  // rect.Width() per row
    bool opaque = true;
};

// Pixels [x0, x1) of a row; none while x1 <= x0.
struct RowSpan {
    int x0 = 0x7FFFFFFF;
    int x1 = 0;

    bool Empty() const { return x1 <= x0; }
    void Add(int from, int to) {
        if (from < x0) x0 = from;
        if (to > x1) x1 = to;
    }
};

class Canvas {
public:
    Canvas();
    explicit Canvas(const Surface& target);
    ~Canvas();
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    // Draws into `target` from now on, the clip stack reset to the whole surface. The surface's
    // first row is device row `top`: device coordinates (clips, matrices, ClipBounds) are those of
    // a taller surface of which `target` holds rows [top, top + height), so a band of a picture
    // drawn with the same matrices gets the pixels of the same rows of the whole picture.
    void SetTarget(const Surface& target, int top = 0);
    // The same in the colours of `palette`, which is asked for the entries. What a palette cannot take, an image, a
    // gradient or one colour too many, fails it (Palette::Failed): nothing more is drawn then, and the surface
    // means nothing. Coverage takes 32 steps.
    void SetTarget(const IndexedSurface& target, Palette& palette, int top = 0);
    // Keeps in `list`, emptied first, what is drawn from now on, as on a surface of this size, instead of drawing it.
    // The masks must stay until it is drawn.
    void Record(DisplayList& list, int width, int height);
    DisplayList* Recording() const;   // null when it draws
    // Draws what `list` holds on the target: the pixels of those rows that the calls kept would have drawn.
    void Draw(const DisplayList& list);
    const Surface& Target() const;
    int TargetTop() const;

    // An opaque colour is stored; otherwise blended with full coverage.
    void FillRect(RectI rect, uint32_t color);
    void FillPath(const Path& path, const Matrix& m, FillRule rule, const Paint& paint);
    void StrokePath(const Path& path, const Matrix& m, const StrokeStyle& style, const Paint& paint);

    // The image fills the unit square mapped by `unitSquareToDevice`: the square's point (u, v)
    // is image pixel position (u * width, v * height), v = 0 at the image's first row. Each
    // covered pixel samples the image at its centre mapped back (bilinear with edge clamping when
    // `smooth`, else nearest), times `opacity`. An opaque image at an integer translation and
    // scale 1, with no clip mask, is copied row by row.
    void DrawImage(const Image& image, const Matrix& unitSquareToDevice, uint8_t opacity, bool smooth);
    // The same, which a list can keep.
    void DrawImage(const std::shared_ptr<const Image>& image, const Matrix& unitSquareToDevice, uint8_t opacity, bool smooth);
    // Where DrawImage copies `image` row by row when the clip has no mask: an opaque, complete
    // image at full opacity, scale 1 and an integer translation, its device rectangle in
    // `rect` (before clipping); false for any other drawing.
    static bool CopiedImageRect(const Image& image, const Matrix& unitSquareToDevice, uint8_t opacity, RectI& rect);
    // The samples DrawImage takes, taken once for every pixel the image's square covers in the
    // surface (whatever the clip): drawing them again with the same matrix, surface size and top
    // only blends, the sampling (most of an image's cost) done. Each row is sampled from its
    // first pixel, so the bytes may differ from DrawImage's by rounding. False (`out` empty)
    // when the image covers nothing. Costs the budget one pixel per sample.
    bool SampleImage(const Image& image, const Matrix& unitSquareToDevice, bool smooth, ImageSamples& out);
    // Draws `samples` taken by SampleImage with this matrix, under the clip, times `opacity`.
    void DrawSamples(const ImageSamples& samples, const Matrix& unitSquareToDevice, uint8_t opacity);

    // An 8-bit coverage mask (glyphs, icons) in `color`: alpha row r starts at alpha + r * stride
    // and covers dst.y0 + r; dst's size is the mask's. Bytes of a row past the mask's width are 0.
    void DrawMask(const uint8_t* alpha, int stride, RectI dst, uint32_t color);
    // The letters of a line, in one colour.
    void DrawMasks(const MaskPlace* places, size_t count, uint32_t color);

    // Clips: a rectangle intersects the current clip; a path is rasterized into an 8-bit mask
    // over its bounds within the current clip, times any mask already there. PopClip restores
    // what was before the matching push.
    void PushClipRect(RectI rect);
    void PushClipPath(const Path& path, const Matrix& m, FillRule rule);
    void PopClip();
    RectI ClipBounds() const;
    // The same intersections made in the top clip itself, which the next PopClip removes whole:
    // no new entry and, for a path, at most one new mask (none when the top clip had its own,
    // which takes the product in place). With only the surface's clip, they push.
    void IntersectClipRect(RectI rect);
    void IntersectClipPath(const Path& path, const Matrix& m, FillRule rule);
    // Clip entries pushed (the surface's own not counted), and bytes of masks in use.
    size_t ClipDepth() const;
    size_t MaskBytes() const;

    // The budget every later drawing call spends (gfx/budget.h; nullptr: unlimited): fills and
    // strokes through the rasterizer and stroker, rectangles, masks and copied images one pixel
    // per pixel written. Once it is stopped, drawing and clip calls draw nothing (a clip path
    // then clips everything away).
    void SetBudget(WorkBudget* budget);
    // Grows rows[y] to hold what is drawn from now on in row TargetTop() + y of the surface (nullptr: no
    // longer), until the next SetTarget: a caller then knows which pixels are as it filled them.
    void TrackRows(RowSpan* rows);
    // Frees scratch buffers grown beyond about `bytes`: after an unusually large page.
    void Trim(size_t bytes);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// p[0..n) = v.
void FillPixels(uint32_t* p, size_t n, uint32_t v);

} // namespace RayoMd::Raster
