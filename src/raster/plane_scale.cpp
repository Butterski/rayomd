// SPDX-License-Identifier: Apache-2.0
#include "plane_scale.h"

#include <algorithm>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define RAYOMD_SCALE_SSE2 1
#endif
// AVX2 compiled for one function, the CPU asked once a component: the build stays baseline x86-64.
#if RAYOMD_SCALE_SSE2 && (defined(__GNUC__) || defined(__clang__))
#include "../common/cpu_features.h"

#include <immintrin.h>
#define RAYOMD_SCALE_AVX2 1
#endif

namespace RayoMd::Raster {
namespace {

// Down a block the sums keep three fractional bits, which 16 bits have room for; along it they are 32 bits wide.
constexpr int kWeightBits = 15;
constexpr int kKeptBits = 3;
constexpr int kFirstShift = kWeightBits - kKeptBits;
constexpr int kSumBits = kWeightBits + kKeptBits;

// cos(k pi / 16) / 2 for k = 0 to 8.
constexpr double kHalfCosine[9] = {0.5, 0.49039264020161522, 0.46193976625564337, 0.41573480615127262, 0.35355339059327379,
    0.27778511650980114, 0.19134171618254492, 0.097545161008064124, 0.0};

// What a coefficient of frequency `u` adds to sample `x` of its row: c(u) / 2 * cos((2 x + 1) u pi / 16).
double Basis(int u, int x) {
    if (u == 0) return kHalfCosine[4];
    int k = (2 * x + 1) * u % 32;
    if (k > 16) k = 32 - k;
    return k > 8 ? -kHalfCosine[16 - k] : kHalfCosine[k];
}

int16_t Saturate(int32_t v) {
    return static_cast<int16_t>(v < -32768 ? -32768 : (v > 32767 ? 32767 : v));
}

} // namespace

bool PlaneScaler::Plan(const Side& side, bool groups, std::vector<Span>& spans, std::vector<int16_t>& weights, int& cells) {
    if (side.pixels < 1 || side.step < 1 || side.samples < 1 || !(side.perPixel > 0.0)) return false;
    cells = (side.pixels + side.step - 1) / side.step;
    // Where cell i begins, in samples along the file: the cut cell is its first where the output runs against it.
    const auto edge = [&](int i) {
        const int pixel = side.mirrored ? side.pixels - std::min(side.pixels, (cells - i) * side.step)
                                        : std::min(side.pixels, i * side.step);
        return std::min(static_cast<double>(side.samples), pixel * side.perPixel);
    };
    spans.assign(static_cast<size_t>(side.blocks), Span());
    weights.clear();
    int cell = 0;
    for (int block = 0; block < side.blocks; block++) {
        Span& span = spans[static_cast<size_t>(block)];
        const double from = block * 8.0, to = from + 8.0;
        while (cell < cells && edge(cell + 1) <= from) cell++;
        span.first = cell;
        span.weights = weights.size();
        for (int c = cell; c < cells && edge(c) < to; c++, span.count++) {
            const double begin = edge(c), end = edge(c + 1);
            for (int u = 0; u < 8; u++) {
                double sum = 0.0;
                for (int x = 0; x < 8; x++) {
                    const double share = std::min(end, from + x + 1) - std::max(begin, from + x);
                    if (share > 0.0) sum += share * Basis(u, x);
                }
                const double weight = end > begin ? sum / (end - begin) * (1 << kWeightBits) : 0.0;
                weights.push_back(static_cast<int16_t>(weight < 0.0 ? weight - 0.5 : weight + 0.5));
            }
        }
        // The vector forms take four cells a step: those past the last have no weight.
        while (groups && span.count % 4 != 0) {
            weights.insert(weights.end(), 8, 0);
            span.count++;
        }
    }
    return true;
}

bool PlaneScaler::Start(const Side& x, const Side& y) {
    x_ = x;
    y_ = y;
    if (!Plan(x, true, columns_, columnWeights_, width) || !Plan(y, false, rows_, rowWeights_, height)) return false;
    plane.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 128);
    stride_ = static_cast<size_t>(width) + 3;   // the cells without weight
    // An MCU has at most four rows of blocks: no more rows of cells are open than those touch.
    constexpr int kMcuRows = 4;
    openRows_ = 0;
    for (int by = 0; by < y.blocks; by++) {
        const Span& last = rows_[static_cast<size_t>(std::min(by + kMcuRows, y.blocks) - 1)];
        openRows_ = std::max(openRows_, last.first + last.count - rows_[static_cast<size_t>(by)].first);
    }
    sums_.assign(stride_ * static_cast<size_t>(openRows_), 0);
    firstRow_ = 0;
#if RAYOMD_SCALE_AVX2
    avx2_ = Cpu::HasAvx2();
#endif
    return true;
}

bool PlaneScaler::SetDivisors(const uint16_t* divisors) {
    for (int i = 0; i < 64; i++) {
        if (divisors[i] > 32767) return false;
        divisors_[i] = static_cast<int16_t>(divisors[i]);
    }
    return true;
}

void PlaneScaler::BlockReference(const int16_t* levels, int bx, int by, int rows) {
    const Span& column = columns_[static_cast<size_t>(bx)];
    const Span& row = rows_[static_cast<size_t>(by)];
    for (int j = 0; j < row.count; j++) {
        const int16_t* const down = rowWeights_.data() + row.weights + static_cast<size_t>(j) * 8;
        int16_t line[8];
        for (int u = 0; u < 8; u++) {
            uint32_t sum = 1u << (kFirstShift - 1);
            for (int v = 0; v < rows; v++) {
                const int at = v * 8 + u;
                sum += static_cast<uint32_t>(Saturate(levels[at] * divisors_[at]) * down[v]);
            }
            line[u] = Saturate(static_cast<int32_t>(sum) >> kFirstShift);
        }
        int32_t* const out = Sums(row.first + j, column.first);
        for (int i = 0; i < column.count; i++) {
            const int16_t* const along = columnWeights_.data() + column.weights + static_cast<size_t>(i) * 8;
            uint32_t sum = static_cast<uint32_t>(out[i]);
            for (int u = 0; u < 8; u++) sum += static_cast<uint32_t>(line[u] * along[u]);
            out[i] = static_cast<int32_t>(sum);
        }
    }
}

#if RAYOMD_SCALE_SSE2
void PlaneScaler::BlockSse2(const int16_t* levels, int bx, int by, int rows) {
    const Span& column = columns_[static_cast<size_t>(bx)];
    const Span& row = rows_[static_cast<size_t>(by)];
    // Two rows of coefficients interleaved: _mm_madd_epi16 weighs both at once.
    const auto coefficients = [&](int v) {
        const __m128i level = _mm_loadu_si128(reinterpret_cast<const __m128i*>(levels + v * 8));
        const __m128i divisor = _mm_loadu_si128(reinterpret_cast<const __m128i*>(divisors_ + v * 8));
        const __m128i low = _mm_mullo_epi16(level, divisor), high = _mm_mulhi_epi16(level, divisor);
        return _mm_packs_epi32(_mm_unpacklo_epi16(low, high), _mm_unpackhi_epi16(low, high));
    };
    const int pairs = (rows + 1) / 2;
    __m128i lows[4], highs[4];
    for (int p = 0; p < pairs; p++) {
        const __m128i a = coefficients(p * 2), b = coefficients(p * 2 + 1);
        lows[p] = _mm_unpacklo_epi16(a, b);
        highs[p] = _mm_unpackhi_epi16(a, b);
    }
    const int16_t* down = rowWeights_.data() + row.weights;
    for (int j = 0; j < row.count; j++, down += 8) {
        __m128i low = _mm_set1_epi32(1 << (kFirstShift - 1));
        __m128i high = low;
        for (int p = 0; p < pairs; p++) {
            int32_t two = 0;
            std::memcpy(&two, down + p * 2, sizeof(two));
            const __m128i weights = _mm_set1_epi32(two);
            low = _mm_add_epi32(low, _mm_madd_epi16(lows[p], weights));
            high = _mm_add_epi32(high, _mm_madd_epi16(highs[p], weights));
        }
        const __m128i line = _mm_packs_epi32(_mm_srai_epi32(low, kFirstShift), _mm_srai_epi32(high, kFirstShift));
        const int16_t* along = columnWeights_.data() + column.weights;
        int32_t* const out = Sums(row.first + j, column.first);
        for (int i = 0; i < column.count; i += 4, along += 32) {
            __m128i cell[4];
            for (int k = 0; k < 4; k++) cell[k] = _mm_madd_epi16(line, _mm_loadu_si128(reinterpret_cast<const __m128i*>(along + k * 8)));
            const __m128i ab = _mm_add_epi32(_mm_unpacklo_epi32(cell[0], cell[1]), _mm_unpackhi_epi32(cell[0], cell[1]));
            const __m128i cd = _mm_add_epi32(_mm_unpacklo_epi32(cell[2], cell[3]), _mm_unpackhi_epi32(cell[2], cell[3]));
            const __m128i sums = _mm_add_epi32(_mm_unpacklo_epi64(ab, cd), _mm_unpackhi_epi64(ab, cd));
            __m128i* const to = reinterpret_cast<__m128i*>(out + i);
            _mm_storeu_si128(to, _mm_add_epi32(_mm_loadu_si128(to), sums));
        }
    }
}
#endif

#if RAYOMD_SCALE_AVX2
// As BlockSse2, a pair of rows and two cells in each register.
__attribute__((target("avx2"))) void PlaneScaler::BlockAvx2(const int16_t* levels, int bx, int by, int rows) {
    const Span& column = columns_[static_cast<size_t>(bx)];
    const Span& row = rows_[static_cast<size_t>(by)];
    const int pairs = (rows + 1) / 2;
    __m256i both[4];
    for (int p = 0; p < pairs; p++) {
        const __m256i level = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(levels + p * 16));
        const __m256i divisor = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(divisors_ + p * 16));
        const __m256i low = _mm256_mullo_epi16(level, divisor), high = _mm256_mulhi_epi16(level, divisor);
        const __m256i coefficients = _mm256_packs_epi32(_mm256_unpacklo_epi16(low, high), _mm256_unpackhi_epi16(low, high));
        const __m256i halves = _mm256_permute4x64_epi64(coefficients, 0xD8);   // first the low halves of both rows
        both[p] = _mm256_unpacklo_epi16(halves, _mm256_shuffle_epi32(halves, 0xEE));
    }
    const int16_t* down = rowWeights_.data() + row.weights;
    for (int j = 0; j < row.count; j++, down += 8) {
        __m256i sum = _mm256_set1_epi32(1 << (kFirstShift - 1));
        for (int p = 0; p < pairs; p++) {
            int32_t two = 0;
            std::memcpy(&two, down + p * 2, sizeof(two));
            sum = _mm256_add_epi32(sum, _mm256_madd_epi16(both[p], _mm256_set1_epi32(two)));
        }
        sum = _mm256_srai_epi32(sum, kFirstShift);
        const __m256i line = _mm256_permute4x64_epi64(_mm256_packs_epi32(sum, sum), 0x88);   // twice
        const int16_t* along = columnWeights_.data() + column.weights;
        int32_t* const out = Sums(row.first + j, column.first);
        for (int i = 0; i < column.count; i += 4, along += 32) {
            const __m256i ab = _mm256_madd_epi16(line, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(along)));
            const __m256i cd = _mm256_madd_epi16(line, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(along + 16)));
            const __m256i halves = _mm256_hadd_epi32(ab, cd);   // a a c c, b b d d
            const __m128i sums = _mm_shuffle_epi32(_mm_hadd_epi32(_mm256_castsi256_si128(halves), _mm256_extracti128_si256(halves, 1)), 0xD8);
            __m128i* const to = reinterpret_cast<__m128i*>(out + i);
            _mm_storeu_si128(to, _mm_add_epi32(_mm_loadu_si128(to), sums));
        }
    }
}
#endif

void PlaneScaler::Block(const int16_t* levels, int bx, int by, int rows) {
#if RAYOMD_SCALE_AVX2
    if (avx2_) return BlockAvx2(levels, bx, by, rows);
#endif
#if RAYOMD_SCALE_SSE2
    BlockSse2(levels, bx, by, rows);
#else
    BlockReference(levels, bx, by, rows);
#endif
}

void PlaneScaler::RowsDone(int by) {
    const int end = by >= y_.blocks ? height : std::min(height, rows_[static_cast<size_t>(by)].first);
    const int done = end - firstRow_;
    if (done <= 0) return;
    // Plus the middle of the samples' range, rounded; 32 bits wrap for coefficients no picture has.
    constexpr uint32_t kMiddle = (128u << kSumBits) + (1u << (kSumBits - 1));
    for (int row = firstRow_; row < std::min(end, firstRow_ + openRows_); row++) {
        const int32_t* const in = Sums(row, 0);
        uint8_t* const out = plane.data() + static_cast<size_t>(y_.mirrored ? height - 1 - row : row) * static_cast<size_t>(width);
        int i = 0;
#if RAYOMD_SCALE_SSE2
        const __m128i middle = _mm_set1_epi32(static_cast<int>(kMiddle));
        const auto four = [&](int at) {
            return _mm_srai_epi32(_mm_add_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in + at)), middle), kSumBits);
        };
        for (; i + 16 <= width; i += 16) {
            const __m128i cells = _mm_packus_epi16(_mm_packs_epi32(four(i), four(i + 4)), _mm_packs_epi32(four(i + 8), four(i + 12)));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), cells);
        }
#endif
        for (; i < width; i++) {
            const int32_t cell = static_cast<int32_t>(static_cast<uint32_t>(in[i]) + kMiddle) >> kSumBits;
            out[i] = static_cast<uint8_t>(std::clamp(cell, 0, 255));
        }
        if (x_.mirrored) std::reverse(out, out + width);
    }
    const size_t kept = static_cast<size_t>(std::max(0, openRows_ - done)) * stride_;
    std::copy(sums_.end() - static_cast<std::ptrdiff_t>(kept), sums_.end(), sums_.begin());
    std::fill(sums_.begin() + static_cast<std::ptrdiff_t>(kept), sums_.end(), 0);
    firstRow_ = end;
}

} // namespace RayoMd::Raster
