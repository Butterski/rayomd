// SPDX-License-Identifier: Apache-2.0

#include "tile_kernels.h"

#include "../common/exact_math.h"
#include "../raster/surface.h"

#include <algorithm>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define RAYOMD_TILE_SSE2 1
#endif
// For single functions, as in raster/kernels.cpp: the CPU is asked once.
#if RAYOMD_TILE_SSE2 && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
#include "../common/cpu_features.h"

#include <immintrin.h>
#define RAYOMD_TILE_AVX2 1
#define RAYOMD_AVX2 __attribute__((target("avx2")))
#endif

namespace TinyPdf::Internal {

namespace {

namespace ExactMath = RayoMd::ExactMath;

inline void PutOver(const float* from, float cover, float* to) {
    const float left = 1.0f - from[3] * cover;
    for (int part = 0; part < 4; part++) to[part] = from[part] * cover + to[part] * left;
}

uint16_t CircleStep(const GradientCircles& g, double x, double y) {
    double atX = 0, atY = 0;
    g.back.Apply(x, y, atX, atY);
    atX -= g.x0;
    atY -= g.y0;
    // Of the circles at t from the first (0) to the second (1) and beyond, those through the point: a t^2 - 2 b t + c = 0.
    const double a = g.dx * g.dx + g.dy * g.dy - g.dr * g.dr;
    const double b = atX * g.dx + atY * g.dy + g.r0 * g.dr, c = atX * atX + atY * atY - g.r0 * g.r0;
    double t = 0;
    if (a > -1e-9 && a < 1e-9) {
        if (b == 0) return kNoStep;
        t = c / (2 * b);
    } else {
        const double inside = b * b - a * c;
        if (!(inside >= 0)) return kNoStep;
        const double root = ExactMath::Sqrt(inside), one = (b + root) / a, other = (b - root) / a;
        t = std::max(one, other);
        if (g.r0 + t * g.dr < 0) t = std::min(one, other);
    }
    if (g.r0 + t * g.dr < 0) return kNoStep;
    return static_cast<uint16_t>((t > 0 ? std::min(t, 1.0) : 0.0) * kGradientSteps + 0.5);
}

void Circles(const GradientCircles& circles, int x, int y, size_t count, uint16_t* steps) {
    for (size_t index = 0; index < count; index++) steps[index] = CircleStep(circles, x + static_cast<double>(index) + 0.5, y + 0.5);
}

uint32_t Packed(const float* from) {
    const auto byte = [](float value) { return static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return RayoMd::Raster::PackArgb(byte(from[3]), byte(from[0]), byte(from[1]), byte(from[2]));
}

void Pack(const float* from, uint32_t* to, size_t count) {
    for (size_t index = 0; index < count; index++) to[index] = Packed(from + index * 4);
}

// The rows of TileKernels that put colours over pixels, `Put` for one of them.
template <void (*Put)(const float*, float, float*)>
void Solid(const float* color, const float* cover, float* to, size_t count) {
    for (size_t index = 0; index < count; index++) Put(color, cover[index], to + index * 4);
}
template <void (*Put)(const float*, float, float*)>
void Steps(const GradientTable& table, const uint16_t* steps, const float* cover, float* to, size_t count) {
    for (size_t index = 0; index < count; index++) Put(table.colors[steps[index]], cover[index], to + index * 4);
}
template <void (*Put)(const float*, float, float*)>
void Layer(const float* from, const float* cover, float* to, size_t count) {
    for (size_t index = 0; index < count; index++) Put(from + index * 4, cover[index], to + index * 4);
}

#if RAYOMD_TILE_SSE2
inline void PutOverSse2(const float* from, float cover, float* to) {
    const __m128 added = _mm_mul_ps(_mm_loadu_ps(from), _mm_set1_ps(cover));
    const __m128 left = _mm_sub_ps(_mm_set1_ps(1.0f), _mm_shuffle_ps(added, added, _MM_SHUFFLE(3, 3, 3, 3)));
    _mm_storeu_ps(to, _mm_add_ps(added, _mm_mul_ps(_mm_loadu_ps(to), left)));
}

// CircleStep for two pixels at a time.
void CirclesSse2(const GradientCircles& g, int x, int y, size_t count, uint16_t* steps) {
    const double a = g.dx * g.dx + g.dy * g.dy - g.dr * g.dr;
    if (a > -1e-9 && a < 1e-9) return Circles(g, x, y, count, steps);
    const auto all = [](double value) { return _mm_set1_pd(value); };
    const __m128d zero = _mm_setzero_pd(), one = all(1.0), by = all(a), dx = all(g.dx), dy = all(g.dy), dr = all(g.dr), r0 = all(g.r0);
    const __m128d rowX = all(g.back.c * (y + 0.5)), rowY = all(g.back.d * (y + 0.5));
    size_t index = 0;
    for (; index + 2 <= count; index += 2) {
        const double first = x + static_cast<double>(index) + 0.5;
        const __m128d at = _mm_set_pd(first + 1.0, first);
        const __m128d atX = _mm_sub_pd(_mm_add_pd(_mm_add_pd(_mm_mul_pd(all(g.back.a), at), rowX), all(g.back.e)), all(g.x0));
        const __m128d atY = _mm_sub_pd(_mm_add_pd(_mm_add_pd(_mm_mul_pd(all(g.back.b), at), rowY), all(g.back.f)), all(g.y0));
        const __m128d b = _mm_add_pd(_mm_add_pd(_mm_mul_pd(atX, dx), _mm_mul_pd(atY, dy)), all(g.r0 * g.dr));
        const __m128d c = _mm_sub_pd(_mm_add_pd(_mm_mul_pd(atX, atX), _mm_mul_pd(atY, atY)), all(g.r0 * g.r0));
        const __m128d inside = _mm_sub_pd(_mm_mul_pd(b, b), _mm_mul_pd(by, c)), root = _mm_sqrt_pd(inside);
        const __m128d plus = _mm_div_pd(_mm_add_pd(b, root), by), minus = _mm_div_pd(_mm_sub_pd(b, root), by);
        const __m128d larger = _mm_max_pd(plus, minus), smaller = _mm_min_pd(plus, minus);
        const auto negative = [&](__m128d t) { return _mm_cmplt_pd(_mm_add_pd(r0, _mm_mul_pd(t, dr)), zero); };
        const __m128d second = negative(larger);
        const __m128d t = _mm_or_pd(_mm_andnot_pd(second, larger), _mm_and_pd(second, smaller));
        const int there = _mm_movemask_pd(_mm_andnot_pd(negative(t), _mm_cmpge_pd(inside, zero)));
        const __m128d part = _mm_min_pd(_mm_max_pd(t, zero), one);
        const __m128i step = _mm_cvttpd_epi32(_mm_add_pd(_mm_mul_pd(part, all(kGradientSteps)), all(0.5)));
        steps[index] = (there & 1) != 0 ? static_cast<uint16_t>(_mm_extract_epi16(step, 0)) : kNoStep;
        steps[index + 1] = (there & 2) != 0 ? static_cast<uint16_t>(_mm_extract_epi16(step, 2)) : kNoStep;
    }
    for (; index < count; index++) steps[index] = CircleStep(g, x + static_cast<double>(index) + 0.5, y + 0.5);
}

void PackSse2(const float* from, uint32_t* to, size_t count) {
    // Bytes B, G, R, A.
    const auto one = [&](size_t index) {
        const __m128 part = _mm_min_ps(_mm_max_ps(_mm_loadu_ps(from + index * 4), _mm_setzero_ps()), _mm_set1_ps(1.0f));
        const __m128i whole = _mm_cvttps_epi32(_mm_add_ps(_mm_mul_ps(part, _mm_set1_ps(255.0f)), _mm_set1_ps(0.5f)));
        return _mm_shuffle_epi32(whole, _MM_SHUFFLE(3, 0, 1, 2));
    };
    size_t index = 0;
    for (; index + 4 <= count; index += 4) {
        const __m128i low = _mm_packs_epi32(one(index), one(index + 1)), high = _mm_packs_epi32(one(index + 2), one(index + 3));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(to + index), _mm_packus_epi16(low, high));
    }
    for (; index < count; index++) to[index] = Packed(from + index * 4);
}
#endif

#if RAYOMD_TILE_AVX2
// PutOver for two pixels.
RAYOMD_AVX2 inline void PutOverTwo(__m256 from, const float* cover, float* to) {
    const __m256 covers = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_set1_ps(cover[0])), _mm_set1_ps(cover[1]), 1);
    const __m256 added = _mm256_mul_ps(from, covers);
    const __m256 left = _mm256_sub_ps(_mm256_set1_ps(1.0f), _mm256_shuffle_ps(added, added, _MM_SHUFFLE(3, 3, 3, 3)));
    _mm256_storeu_ps(to, _mm256_add_ps(added, _mm256_mul_ps(_mm256_loadu_ps(to), left)));
}

RAYOMD_AVX2 void SolidAvx2(const float* color, const float* cover, float* to, size_t count) {
    const __m256 colors = _mm256_broadcast_ps(reinterpret_cast<const __m128*>(color));
    size_t index = 0;
    for (; index + 2 <= count; index += 2) PutOverTwo(colors, cover + index, to + index * 4);
    if (index < count) PutOverSse2(color, cover[index], to + index * 4);
}

RAYOMD_AVX2 void StepsAvx2(const GradientTable& table, const uint16_t* steps, const float* cover, float* to, size_t count) {
    size_t index = 0;
    for (; index + 2 <= count; index += 2) {
        const __m256 first = _mm256_castps128_ps256(_mm_loadu_ps(table.colors[steps[index]]));
        PutOverTwo(_mm256_insertf128_ps(first, _mm_loadu_ps(table.colors[steps[index + 1]]), 1), cover + index, to + index * 4);
    }
    if (index < count) PutOverSse2(table.colors[steps[index]], cover[index], to + index * 4);
}

RAYOMD_AVX2 void LayerAvx2(const float* from, const float* cover, float* to, size_t count) {
    size_t index = 0;
    for (; index + 2 <= count; index += 2) PutOverTwo(_mm256_loadu_ps(from + index * 4), cover + index, to + index * 4);
    if (index < count) PutOverSse2(from + index * 4, cover[index], to + index * 4);
}

RAYOMD_AVX2 inline __m256i WholeTwo(const float* from) {
    const __m256 part = _mm256_min_ps(_mm256_max_ps(_mm256_loadu_ps(from), _mm256_setzero_ps()), _mm256_set1_ps(1.0f));
    return _mm256_cvttps_epi32(_mm256_add_ps(_mm256_mul_ps(part, _mm256_set1_ps(255.0f)), _mm256_set1_ps(0.5f)));
}

RAYOMD_AVX2 void PackAvx2(const float* from, uint32_t* to, size_t count) {
    // Of each pixel's parts R, G, B, A the bytes B, G, R, A; and the packs leave pixels 0 2 4 6 in one lane, 1 3 5 7 in the other.
    const __m256i bytes = _mm256_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15, 2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
    const __m256i pixels = _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7);
    size_t index = 0;
    for (; index + 8 <= count; index += 8) {
        const float* const at = from + index * 4;
        const __m256i low = _mm256_packs_epi32(WholeTwo(at), WholeTwo(at + 8)), high = _mm256_packs_epi32(WholeTwo(at + 16), WholeTwo(at + 24));
        const __m256i packed = _mm256_shuffle_epi8(_mm256_packus_epi16(low, high), bytes);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(to + index), _mm256_permutevar8x32_epi32(packed, pixels));
    }
    PackSse2(from + index * 4, to + index, count - index);
}
#endif

} // namespace

const TileKernels& ScalarTileKernels() {
    static constexpr TileKernels kernels = { Solid<PutOver>, Steps<PutOver>, Layer<PutOver>, Circles, Pack, "scalar" };
    return kernels;
}

const TileKernels& Sse2TileKernels() {
#if RAYOMD_TILE_SSE2
    static constexpr TileKernels kernels = { Solid<PutOverSse2>, Steps<PutOverSse2>, Layer<PutOverSse2>, CirclesSse2, PackSse2, "sse2" };
    return kernels;
#else
    return ScalarTileKernels();
#endif
}

const TileKernels& ActiveTileKernels() {
#if RAYOMD_TILE_AVX2
    static constexpr TileKernels kernels = { SolidAvx2, StepsAvx2, LayerAvx2, CirclesSse2, PackAvx2, "avx2" };
    static const bool avx2 = RayoMd::Cpu::HasAvx2();
    if (avx2) return kernels;
#endif
    return Sse2TileKernels();
}

} // namespace TinyPdf::Internal
