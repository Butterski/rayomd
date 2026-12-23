// SPDX-License-Identifier: Apache-2.0
// The walk along a path's flattened curves, as a template: the rasterizer and the stroker see their own
// visitors inlined into it. What it does is Flatten's contract (path.h).
#pragma once

#include "../common/exact_math.h"
#include "path.h"

namespace RayoMd::Raster {

struct Pt {
    double x;
    double y;
};

inline Pt Transform(const Matrix& m, PointF p) {
    return {m.a * p.x + m.c * p.y + m.e, m.b * p.x + m.d * p.y + m.f};
}

// Device coordinates as floats, kept finite where they can be (NaN stays NaN and is dropped later).
inline float ToFloat(double v) {
    if (v > 1e30) return 1e30f;
    if (v < -1e30) return -1e30f;
    return static_cast<float>(v);
}

inline double Square(double x, double y) { return x * x + y * y; }

// How many pieces a curve is cut into: ceil(sqrt(sqrt(square) / unit)) clamped to [1, 256], for the square of the
// length its control points bend by; NaN gives 1. The fourth powers of the counts tell the few pieces of
// nearly all curves without a root.
inline int Pieces(double square, double unit) {
    const double unit2 = unit * unit;
    if (!(square > unit2)) return 1;
    if (square <= 16 * unit2) return 2;
    if (square <= 81 * unit2) return 3;
    if (square <= 256 * unit2) return 4;
    const double q = RayoMd::ExactMath::Sqrt(RayoMd::ExactMath::Sqrt(square) / unit);
    return q >= 256 ? 256 : static_cast<int>(RayoMd::ExactMath::Ceil(q));
}

// True when the n points, mapped by cull.toDevice, all lie beyond one edge of cull's rectangle.
inline bool Outside(const FlattenCull& cull, const Pt* p, int n) {
    bool left = true, right = true, above = true, below = true;
    for (int i = 0; i < n; ++i) {
        const Pt d = {cull.toDevice.a * p[i].x + cull.toDevice.c * p[i].y + cull.toDevice.e,
                      cull.toDevice.b * p[i].x + cull.toDevice.d * p[i].y + cull.toDevice.f};
        left = left && d.x < cull.x0;
        right = right && d.x > cull.x1;
        above = above && d.y < cull.y0;
        below = below && d.y > cull.y1;
    }
    return left || right || above || below;
}

// Walks `path` under `m`, handing the visitor device points: Begin(p) starts a subpath, To(p)
// continues it, End(closed) finishes it.
template <typename Visitor>
void WalkFlattened(const Path& path, const Matrix& m, float tolerance, Visitor& visitor, const FlattenCull* cull) {
    const double tol = tolerance > 1e-6f ? tolerance : 1e-6;
    const PathView<Verb> verbs = path.Verbs();
    const PathView<PointF> points = path.Points();
    size_t pi = 0;
    bool open = false;
    Pt start = Transform(m, {0, 0});
    Pt cur = start;
    auto ensureOpen = [&]() {
        if (!open) {
            visitor.Begin(cur);
            start = cur;
            open = true;
        }
    };
    for (const Verb verb : verbs) {
        switch (verb) {
        case Verb::MoveTo:
            if (pi + 1 > points.size()) return;
            if (open) visitor.End(false);
            cur = start = Transform(m, points[pi]);
            pi += 1;
            visitor.Begin(cur);
            open = true;
            break;
        case Verb::LineTo:
            if (pi + 1 > points.size()) return;
            ensureOpen();
            cur = Transform(m, points[pi]);
            pi += 1;
            visitor.To(cur);
            break;
        case Verb::QuadTo: {
            if (pi + 2 > points.size()) return;
            ensureOpen();
            const Pt p0 = cur;
            const Pt p1 = Transform(m, points[pi]);
            const Pt p2 = Transform(m, points[pi + 1]);
            pi += 2;
            const Pt control[3] = {p0, p1, p2};
            if (cull && Outside(*cull, control, 3)) {
                cur = p2;
                visitor.To(cur);
                break;
            }
            const int n = Pieces(Square(p0.x - 2 * p1.x + p2.x, p0.y - 2 * p1.y + p2.y), 4 * tol);
            for (int i = 1; i < n; ++i) {
                const double t = static_cast<double>(i) / n;
                const double u = 1 - t;
                const double w0 = u * u, w1 = 2 * u * t, w2 = t * t;
                visitor.To({w0 * p0.x + w1 * p1.x + w2 * p2.x, w0 * p0.y + w1 * p1.y + w2 * p2.y});
            }
            cur = p2;
            visitor.To(cur);
            break;
        }
        case Verb::CubicTo: {
            if (pi + 3 > points.size()) return;
            ensureOpen();
            const Pt p0 = cur;
            const Pt p1 = Transform(m, points[pi]);
            const Pt p2 = Transform(m, points[pi + 1]);
            const Pt p3 = Transform(m, points[pi + 2]);
            pi += 3;
            const Pt control[4] = {p0, p1, p2, p3};
            if (cull && Outside(*cull, control, 4)) {
                cur = p3;
                visitor.To(cur);
                break;
            }
            const double d1 = Square(p0.x - 2 * p1.x + p2.x, p0.y - 2 * p1.y + p2.y);
            const double d2 = Square(p1.x - 2 * p2.x + p3.x, p1.y - 2 * p2.y + p3.y);
            const int n = Pieces(d1 > d2 ? d1 : d2, tol / 0.75);
            for (int i = 1; i < n; ++i) {
                const double t = static_cast<double>(i) / n;
                const double u = 1 - t;
                const double w0 = u * u * u, w1 = 3 * u * u * t, w2 = 3 * u * t * t, w3 = t * t * t;
                visitor.To({w0 * p0.x + w1 * p1.x + w2 * p2.x + w3 * p3.x,
                            w0 * p0.y + w1 * p1.y + w2 * p2.y + w3 * p3.y});
            }
            cur = p3;
            visitor.To(cur);
            break;
        }
        case Verb::Close:
            if (open) {
                visitor.End(true);
                open = false;
            }
            cur = start;
            break;
        }
    }
    if (open) visitor.End(false);
}

// Hands the segments between a walk's points to `sink`, whose Line takes them.
template <typename Sink>
struct LineVisitor {
    Sink& sink;
    PointF first{};
    PointF last{};

    void Begin(Pt p) { first = last = {ToFloat(p.x), ToFloat(p.y)}; }
    void To(Pt p) {
        const PointF q{ToFloat(p.x), ToFloat(p.y)};
        sink.Line(last, q);
        last = q;
    }
    void End(bool) {
        if (last.x != first.x || last.y != first.y) sink.Line(last, first);
    }
};

} // namespace RayoMd::Raster
