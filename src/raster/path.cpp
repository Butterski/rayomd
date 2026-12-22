// SPDX-License-Identifier: Apache-2.0
// Paths and their flattening into line segments.
#include "path.h"

#include "flatten.h"

namespace RayoMd::Raster {

void Path::AddRect(float x, float y, float w, float h) {
    MoveTo(x, y);
    LineTo(x + w, y);
    LineTo(x + w, y + h);
    LineTo(x, y + h);
    Close();
}

void Path::AddRoundRect(float x, float y, float w, float h, float r) {
    const float half = (w < h ? w : h) * 0.5f;
    if (r > half) r = half;
    if (!(r > 0)) {
        AddRect(x, y, w, h);
        return;
    }
    const float k = r * (1.0f - 0.5522847498f);  // control points sit r * 0.5523 from the corner's ends
    const float x1 = x + w;
    const float y1 = y + h;
    MoveTo(x + r, y);
    LineTo(x1 - r, y);
    CubicTo(x1 - k, y, x1, y + k, x1, y + r);
    LineTo(x1, y1 - r);
    CubicTo(x1, y1 - k, x1 - k, y1, x1 - r, y1);
    LineTo(x + r, y1);
    CubicTo(x + k, y1, x, y1 - k, x, y1 - r);
    LineTo(x, y + r);
    CubicTo(x, y + k, x + k, y, x + r, y);
    Close();
}

RectF Path::Bounds() const {
    const PathView<PointF> points = Points();
    if (points.size() == 0) return {};
    float x0 = points[0].x, y0 = points[0].y, x1 = x0, y1 = y0;
    for (const PointF& p : points) {
        x0 = p.x < x0 ? p.x : x0;
        y0 = p.y < y0 ? p.y : y0;
        x1 = p.x > x1 ? p.x : x1;
        y1 = p.y > y1 ? p.y : y1;
    }
    return {x0, y0, x1 - x0, y1 - y0};
}

Path Path::Transformed(const Matrix& m) const {
    Path out;
    out.verbs_ = verbs_;
    out.curved_ = curved_;
    PointF* const points = out.points_.Add(points_.count);
    for (size_t index = 0; index < points_.count; index++) points[index] = m.Apply(points_.room[index]);
    return out;
}

namespace {

struct PolylineVisitor {
    PolylineSink& sink;
    std::vector<PointF>& points;

    void Begin(Pt p) {
        points.clear();
        points.push_back({ToFloat(p.x), ToFloat(p.y)});
    }
    void To(Pt p) { points.push_back({ToFloat(p.x), ToFloat(p.y)}); }
    void End(bool closed) { sink.Polyline(points.data(), points.size(), closed); }
};

} // namespace

void Flatten(const Path& path, const Matrix& m, float tolerance, LineSink& sink, const FlattenCull* cull) {
    LineVisitor<LineSink> visitor{sink};
    WalkFlattened(path, m, tolerance, visitor, cull);
}

void FlattenPolylines(const Path& path, const Matrix& m, float tolerance, std::vector<PointF>& scratch,
                      PolylineSink& sink, const FlattenCull* cull) {
    PolylineVisitor visitor{sink, scratch};
    WalkFlattened(path, m, tolerance, visitor, cull);
}

} // namespace RayoMd::Raster
