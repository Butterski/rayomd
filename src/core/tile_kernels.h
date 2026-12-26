// SPDX-License-Identifier: Apache-2.0

#pragma once

// The rows of an emoji's picture (color_tile.cpp), four floats a pixel: red, green, blue and alpha, premultiplied. C++
// references and, on x86-64, SSE2 and AVX2 forms, which give the references' bytes: every operation is the same, in the same
// order. Linear gradients take RayoMd::Raster::Kernels::gradientRow. Built at -O2.

#include "../raster/geometry.h"

#include <cstddef>
#include <cstdint>

namespace TinyPdf::Internal {

// A gradient's colours: kGradientSteps + 1 from the first to the last, and behind them one that is clear.
constexpr int kGradientSteps = 256;
constexpr uint16_t kNoStep = kGradientSteps + 1;
struct GradientTable {
    float colors[kGradientSteps + 2][4];
};

// The circles from the one of radius r0 around (x0, y0) to the one whose centre is (dx, dy) from there and whose radius is
// larger by dr, seen from a picture: `back` maps its places to theirs.
struct GradientCircles {
    RayoMd::Raster::Matrix back;
    double x0, y0, r0, dx, dy, dr;
};

struct TileKernels {
    // Each puts `count` colours over the pixels at `to`, a colour times its `cover` (0 to 1).
    void (*solid)(const float* color, const float* cover, float* to, size_t count);
    void (*steps)(const GradientTable& table, const uint16_t* steps, const float* cover, float* to, size_t count);
    void (*layer)(const float* from, const float* cover, float* to, size_t count);
    // The steps of the pixels from (x, y) on, through whose centres go the largest circles; kNoStep where none does.
    void (*circles)(const GradientCircles& circles, int x, int y, size_t count, uint16_t* steps);
    // As pixels of a picture (surface.h).
    void (*pack)(const float* from, uint32_t* to, size_t count);
    const char* isa;                            // "scalar", "sse2" or "avx2"
};

const TileKernels& ActiveTileKernels();         // the fastest here, asked of the CPU once
const TileKernels& ScalarTileKernels();         // the references, which the tests hold those to
const TileKernels& Sse2TileKernels();           // for the tests where the CPU has AVX2; the references where there is no SSE2

} // namespace TinyPdf::Internal
