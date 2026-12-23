// SPDX-License-Identifier: Apache-2.0
// Paths of lines and Bézier curves, and their flattening into device-space line segments.
#pragma once

#include "geometry.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace RayoMd::Raster {

enum class Verb : uint8_t {
    MoveTo,   // 1 point
    LineTo,   // 1 point
    QuadTo,   // 2 points: control, end
    CubicTo,  // 3 points: control 1, control 2, end
    Close,    // 0 points
};

// The values of a path, to read.
template <typename T>
struct PathView {
    const T* first = nullptr;
    size_t count = 0;

    const T* begin() const { return first; }
    const T* end() const { return first + count; }
    size_t size() const { return count; }
    const T& operator[](size_t index) const { return first[index]; }
};

class Path {
public:
    void MoveTo(float x, float y) {
        verbs_.Add(1)[0] = Verb::MoveTo;
        points_.Add(1)[0] = {x, y};
    }
    void LineTo(float x, float y) {
        verbs_.Add(1)[0] = Verb::LineTo;
        points_.Add(1)[0] = {x, y};
    }
    void QuadTo(float cx, float cy, float x, float y) {
        verbs_.Add(1)[0] = Verb::QuadTo;
        PointF* const points = points_.Add(2);
        points[0] = {cx, cy};
        points[1] = {x, y};
        curved_ = true;
    }
    void CubicTo(float c1x, float c1y, float c2x, float c2y, float x, float y) {
        verbs_.Add(1)[0] = Verb::CubicTo;
        PointF* const points = points_.Add(3);
        points[0] = {c1x, c1y};
        points[1] = {c2x, c2y};
        points[2] = {x, y};
        curved_ = true;
    }
    void Close() { verbs_.Add(1)[0] = Verb::Close; }

    // A closed rectangle, and one with corners of radius r (cubics with 0.5522847498).
    void AddRect(float x, float y, float w, float h);
    void AddRoundRect(float x, float y, float w, float h, float r);

    void Clear() {
        verbs_.count = points_.count = 0;
        curved_ = false;
    }
    bool Empty() const { return verbs_.count == 0; }
    bool Curved() const { return curved_; }   // has a curve
    PathView<Verb> Verbs() const { return {verbs_.room.data(), verbs_.count}; }
    PathView<PointF> Points() const { return {points_.room.data(), points_.count}; }
    size_t PointRoom() const { return points_.room.size(); }

    // The bounds of every point, control points included; {0,0,0,0} for an empty path.
    RectF Bounds() const;
    Path Transformed(const Matrix& m) const;

private:
    // Values and room for more: adding one is a compare and a store wherever a path is built, which a
    // letter's sixty points and verbs are worth (a vector's emplace_back stays a call).
    template <typename T>
    struct List {
        std::vector<T> room;
        size_t count = 0;

        T* Add(size_t n) {
            if (room.size() - count < n) room.resize(2 * count + n + 14);
            count += n;
            return room.data() + (count - n);
        }
    };

    List<Verb> verbs_;
    List<PointF> points_;
    bool curved_ = false;
};

// Receives device-space line segments.
class LineSink {
public:
    virtual void Line(PointF from, PointF to) = 0;

protected:
    ~LineSink() = default;
};

// The default flattening tolerance, in device pixels.
inline constexpr float kFlattenTolerance = 0.2f;

// Where flattening may be coarse: a curve whose control points, mapped by `toDevice` from the
// space the path is flattened into, all lie on one side of the device rectangle [x0, x1] x
// [y0, y1] (beyond its left, top, right or bottom edge) is emitted as its chord. Callers make the
// rectangle the clip grown by whatever they draw around the line (a stroke's reach): the chord
// lies within the curve's control polygon, so nothing visible changes. For a fill the chord is
// exact even left of the clip, where the rasterizer keeps only each edge's vertical extent: the
// curve and its chord cross every row the same signed number of times.
struct FlattenCull {
    Matrix toDevice;
    double x0 = 0;
    double y0 = 0;
    double x1 = 0;
    double y1 = 0;
};

// Emits `path` transformed by `m` as line segments, closing every subpath (a fill's implicit
// close). A quadratic is cut into n = ceil(sqrt(|p0 - 2p1 + p2| / (4 tol))) pieces, a cubic into
// n = ceil(sqrt(0.75 * max(|p0 - 2p1 + p2|, |p1 - 2p2 + p3|) / tol)), n clamped to [1, 256], the
// control points measured after the transform; with `cull`, a curve outside it is one piece.
void Flatten(const Path& path, const Matrix& m, float tolerance, LineSink& sink, const FlattenCull* cull = nullptr);

// Receives flattened subpaths whole: `count` device-space points, `closed` when the subpath ended
// with Close. A lone MoveTo arrives as one open point.
class PolylineSink {
public:
    virtual void Polyline(const PointF* points, size_t count, bool closed) = 0;

protected:
    ~PolylineSink() = default;
};

// As Flatten, but each subpath is handed over as a polyline and open ones stay open (for
// stroking). `scratch` holds the current subpath's points; pass the same vector to reuse it.
void FlattenPolylines(const Path& path, const Matrix& m, float tolerance, std::vector<PointF>& scratch,
                      PolylineSink& sink, const FlattenCull* cull = nullptr);

} // namespace RayoMd::Raster
