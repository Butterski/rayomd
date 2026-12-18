// SPDX-License-Identifier: Apache-2.0
// Stroking: a path's outline as closed polygons, to be filled NonZero.
#pragma once

#include "geometry.h"
#include "path.h"

#include <cstdint>
#include <vector>

namespace RayoMd::Raster {

enum class LineCap : uint8_t { Butt, Round, Square };
enum class LineJoin : uint8_t { Miter, Round, Bevel };

struct StrokeStyle {
    float width = 1;
    LineCap cap = LineCap::Butt;
    LineJoin join = LineJoin::Miter;
    float miterLimit = 10;
    std::vector<float> dash;   // empty or all zero: solid
    float dashPhase = 0;
};

struct WorkBudget;

// What a stroke may leave out and spend.
struct StrokeLimits {
    // The device clip: polygons wholly outside it are not emitted (each covers nothing there),
    // curves farther from it than the stroke reaches (half the width times the miter limit or
    // 1.5, under `m`) are flattened as chords, and dashes are made only along the parts of
    // segments within that reach.
    RectI clip;
    // Each flattened point and each emitted polygon point costs one unit of geometry, each dash
    // one of dashes; the stroke ends early (an incomplete outline) once the budget is stopped.
    // nullptr: unlimited.
    WorkBudget* budget = nullptr;
};

// The outline of `path` stroked with `style`, in the path's own (user) space: fill it with `m`
// and FillRule::NonZero. `m` sets the flattening tolerance (0.2 / s, s = sqrt|det m|, at least
// 1e-6), the steps of round joins and caps, and the width of a zero-width stroke (1 device
// pixel). Every segment, join and cap is its own closed polygon; a miter join stays a miter
// while 1 / sin(theta / 2) <= miterLimit, else it is bevelled. A zero-length subpath with a
// round or square cap is a dot or a square. A pattern of more than 100,000 dashes is drawn
// solid.
void StrokeOutline(const Path& path, const Matrix& m, const StrokeStyle& style, Path& outline,
                   const StrokeLimits* limits = nullptr);

// How far from its path, in device pixels, the outline StrokeOutline makes of a path under `m`
// reaches: half the width (a zero-width stroke's under `m`) through the Frobenius norm of `m`,
// times the miter limit for miter joins or 1.5 for square caps and round joins, plus 1. The
// outline lies within this of the path's points (curve control points included) under `m`.
double StrokeReach(const Matrix& m, const StrokeStyle& style);

} // namespace RayoMd::Raster
