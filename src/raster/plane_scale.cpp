// SPDX-License-Identifier: Apache-2.0
#include "plane_scale.h"

#include "jpeg_kernels.h"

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

// What a coefficient of frequency u adds to sample x of its row: c(u) / 2 * cos((2 x + 1) u pi / 16).
struct Basis {
    double at[8][8] = {};
    constexpr Basis() {
        for (int u = 0; u < 8; u++) {
            for (int x = 0; x < 8; x++) {
                int k = (2 * x + 1) * u % 32;
                if (k > 16) k = 32 - k;
                at[u][x] = u == 0 ? kHalfCosine[4] : k > 8 ? -kHalfCosine[16 - k] : kHalfCosine[k];
            }
        }
    }
};
constexpr Basis kBasis;

// Where the weight of frequency u is that a cell has within its group of four (GroupColumns).
constexpr int GroupPlace(int cell, int u) {
    return cell / 4 * 32 + (u / 4 + u / 2 % 2 * 2) * 8 + cell % 4 * 2 + u % 2;
}

} // namespace

bool PlaneScaler::Plan(const Side& side, std::vector<Span>& spans, std::vector<int16_t>& weights, int& cells) {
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
            // The samples the cell touches, and how much of each.
            const int first = std::max(0, static_cast<int>(begin - from)), last = std::min(7, static_cast<int>(end - from));
            double shares[8];
            for (int x = first; x <= last; x++) shares[x] = std::max(0.0, std::min(end, from + x + 1) - std::max(begin, from + x));
            for (int u = 0; u < 8; u++) {
                double sum = 0.0;
                for (int x = first; x <= last; x++) sum += shares[x] * kBasis.at[u][x];
                const double weight = end > begin ? sum / (end - begin) * (1 << kWeightBits) : 0.0;
                weights.push_back(static_cast<int16_t>(weight < 0.0 ? weight - 0.5 : weight + 0.5));
            }
        }
    }
    return true;
}

// The columns' weights as the forms take them: four cells side by side, those past the last without weight, of each two
// frequencies after the other, 0 and 1, 4 and 5, 2 and 3, 6 and 7.
void PlaneScaler::GroupColumns() {
    std::vector<int16_t> grouped;
    grouped.reserve(columnWeights_.size() + columnWeights_.size() / 2);
    for (Span& span : columns_) {
        const int16_t* const from = columnWeights_.data() + span.weights;
        span.weights = grouped.size();
        const int count = span.count;
        span.count = (count + 3) / 4 * 4;
        grouped.resize(span.weights + static_cast<size_t>(span.count) * 8, 0);
        for (int i = 0; i < count * 8; i++) grouped[span.weights + static_cast<size_t>(GroupPlace(i / 8, i % 8))] = from[i];
    }
    columnWeights_.swap(grouped);
}

bool PlaneScaler::Start(const Side& x, const Side& y) {
    x_ = x;
    y_ = y;
    if (!Plan(x, columns_, columnWeights_, width) || !Plan(y, rows_, rowWeights_, height)) return false;
    GroupColumns();
    plane.assign(static_cast<size_t>(width) * static_cast<size_t>(height), 128);
    stride_ = static_cast<size_t>(x.blocks) * 8;
    shared_.clear();
    static const Form best = Best();
    form_ = best;
    return true;
}

void PlaneScaler::Part::Begin(const PlaneScaler& scaler, int from, int to, int together) {
    from_ = from;
    to_ = to;
    firstRow_ = scaler.rows_[static_cast<size_t>(from)].first;
    openRows_ = 0;
    for (int by = from; by < to; by++) {
        openRows_ = std::max(openRows_, scaler.LastRow(std::min(by + together, to) - 1) - scaler.rows_[static_cast<size_t>(by)].first);
    }
    lines_.assign(scaler.stride_ * static_cast<size_t>(openRows_) + 8, 0);   // a line is read 16 at a time
    cells_.resize(static_cast<size_t>(scaler.width) + 3);                    // and the cells without weight
}

PlaneScaler::Form PlaneScaler::Best() {
#if RAYOMD_SCALE_AVX2
    if (Cpu::HasAvx2()) return Form::Avx2;
#endif
#if RAYOMD_SCALE_SSE2
    return Form::Sse2;
#else
    return Form::Reference;
#endif
}

bool PlaneScaler::Use(Form form) {
    if (form > Best()) return false;
    form_ = form;
    return true;
}

bool PlaneScaler::SetDivisors(const uint16_t* divisors) {
    for (int i = 0; i < 64; i++) {
        if (divisors[i] > 32767) return false;
        divisors_[Place(i)] = static_cast<int16_t>(divisors[i]);
    }
    return true;
}

void PlaneScaler::DownReference(const int16_t* levels, const int16_t* weights, int count, int16_t* line) const {
    for (int j = 0; j < count; j++, weights += 8, line += stride_) {
        for (int u = 0; u < 8; u++) {
            uint32_t sum = 1u << (kFirstShift - 1);
            for (int v = 0; v < 8; v++) {
                const int at = Place(v * 8 + u);
                sum += static_cast<uint32_t>(static_cast<int16_t>(levels[at] * divisors_[at]) * weights[v]);
            }
            line[u] = static_cast<int16_t>(line[u] + Saturate16(static_cast<int32_t>(sum) >> kFirstShift));
        }
    }
}

void PlaneScaler::AlongReference(const int16_t* line, int32_t* cells) const {
    for (const Span& column : columns_) {
        const int16_t* weights = columnWeights_.data() + column.weights;
        for (int i = 0; i < column.count; i++) {
            uint32_t sum = static_cast<uint32_t>(cells[column.first + i]);
            for (int u = 0; u < 8; u++) sum += static_cast<uint32_t>(line[u] * weights[GroupPlace(i, u)]);
            cells[column.first + i] = static_cast<int32_t>(sum);
        }
        line += 8;
    }
}

#if RAYOMD_SCALE_SSE2
namespace {

inline const __m128i* Vector(const int16_t* from) { return reinterpret_cast<const __m128i*>(from); }

} // namespace

void PlaneScaler::DownSse2(const int16_t* levels, const int16_t* weights, int count, int16_t* line) const {
    // Two rows of coefficients in turn: _mm_madd_epi16 weighs both at once.
    __m128i rows[8];
    for (int i = 0; i < 8; i++) rows[i] = _mm_mullo_epi16(_mm_loadu_si128(Vector(levels + i * 8)), _mm_loadu_si128(Vector(divisors_ + i * 8)));
    for (int j = 0; j < count; j++, weights += 8, line += stride_) {
        const __m128i down = _mm_loadu_si128(Vector(weights));
        const __m128i two[4] = { _mm_shuffle_epi32(down, 0x00), _mm_shuffle_epi32(down, 0x55), _mm_shuffle_epi32(down, 0xAA), _mm_shuffle_epi32(down, 0xFF) };
        __m128i low = _mm_set1_epi32(1 << (kFirstShift - 1)), high = low;
        for (int p = 0; p < 4; p++) {
            low = _mm_add_epi32(low, _mm_madd_epi16(rows[p * 2], two[p]));
            high = _mm_add_epi32(high, _mm_madd_epi16(rows[p * 2 + 1], two[p]));
        }
        const __m128i more = _mm_packs_epi32(_mm_srai_epi32(low, kFirstShift), _mm_srai_epi32(high, kFirstShift));
        __m128i* const to = reinterpret_cast<__m128i*>(line);
        _mm_storeu_si128(to, _mm_add_epi16(_mm_loadu_si128(to), more));
    }
}

void PlaneScaler::AlongSse2(const int16_t* line, int32_t* cells) const {
    for (const Span& column : columns_) {
        const __m128i all = _mm_loadu_si128(Vector(line));
        const __m128i two[4] = { _mm_shuffle_epi32(all, 0x00), _mm_shuffle_epi32(all, 0xAA), _mm_shuffle_epi32(all, 0x55), _mm_shuffle_epi32(all, 0xFF) };
        const int16_t* weights = columnWeights_.data() + column.weights;
        for (int i = 0; i < column.count; i += 4, weights += 32) {
            __m128i* const to = reinterpret_cast<__m128i*>(cells + column.first + i);
            __m128i sum = _mm_loadu_si128(to);
            for (int p = 0; p < 4; p++) sum = _mm_add_epi32(sum, _mm_madd_epi16(two[p], _mm_loadu_si128(Vector(weights + p * 8))));
            _mm_storeu_si128(to, sum);
        }
        line += 8;
    }
}
#endif

#if RAYOMD_SCALE_AVX2
__attribute__((target("avx2"))) void PlaneScaler::DownAvx2(const int16_t* levels, const int16_t* weights, int count, int16_t* line) const {
    const auto rows = [&](int p) __attribute__((target("avx2"), always_inline)) {
        return _mm256_mullo_epi16(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(levels + p * 16)),
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(divisors_ + p * 16)));
    };
    const __m256i first = rows(0), second = rows(1), third = rows(2), fourth = rows(3);
    for (int j = 0; j < count; j++, weights += 8, line += stride_) {
        const auto weighed = [&](__m256i two, int p) __attribute__((target("avx2"), always_inline)) {
            int32_t pair = 0;
            std::memcpy(&pair, weights + p * 2, sizeof(pair));
            return _mm256_madd_epi16(two, _mm256_set1_epi32(pair));
        };
        const __m256i sum = _mm256_add_epi32(_mm256_add_epi32(weighed(first, 0), weighed(second, 1)),
            _mm256_add_epi32(_mm256_add_epi32(weighed(third, 2), weighed(fourth, 3)), _mm256_set1_epi32(1 << (kFirstShift - 1))));
        const __m256i narrow = _mm256_srai_epi32(sum, kFirstShift);
        const __m128i more = _mm256_castsi256_si128(_mm256_permute4x64_epi64(_mm256_packs_epi32(narrow, narrow), 0x08));
        __m128i* const to = reinterpret_cast<__m128i*>(line);
        _mm_storeu_si128(to, _mm_add_epi16(_mm_loadu_si128(to), more));
    }
}

__attribute__((target("avx2"))) void PlaneScaler::AlongAvx2(const int16_t* line, int32_t* cells) const {
    const int16_t* const all = columnWeights_.data();
    for (const Span& column : columns_) {
        const __m256i halves = _mm256_permute4x64_epi64(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(line)), 0x50);
        const __m256i even = _mm256_shuffle_epi32(halves, 0x00), odd = _mm256_shuffle_epi32(halves, 0x55);
        const int16_t* weights = all + column.weights;
        for (int i = 0; i < column.count; i += 4, weights += 32) {
            const __m256i pairs = _mm256_add_epi32(_mm256_madd_epi16(even, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(weights))),
                _mm256_madd_epi16(odd, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(weights + 16))));
            __m128i* const to = reinterpret_cast<__m128i*>(cells + column.first + i);
            const __m128i sum = _mm_add_epi32(_mm256_castsi256_si128(pairs), _mm256_extracti128_si256(pairs, 1));
            _mm_storeu_si128(to, _mm_add_epi32(_mm_loadu_si128(to), sum));
        }
        line += 8;
    }
}
#endif

void PlaneScaler::Block(Part& part, const int16_t* levels, int bx, int by) const {
    const Span& row = rows_[static_cast<size_t>(by)];
    const int16_t* const weights = rowWeights_.data() + row.weights;
    int16_t* const line = part.Line(row.first, stride_) + static_cast<size_t>(bx) * 8;
#if RAYOMD_SCALE_AVX2
    if (form_ == Form::Avx2) return DownAvx2(levels, weights, row.count, line);
#endif
#if RAYOMD_SCALE_SSE2
    if (form_ == Form::Sse2) return DownSse2(levels, weights, row.count, line);
#endif
    DownReference(levels, weights, row.count, line);
}

void PlaneScaler::WriteRow(int row, const int16_t* line, std::vector<int32_t>& cells) {
    std::fill(cells.begin(), cells.end(), 0);
#if RAYOMD_SCALE_AVX2
    if (form_ == Form::Avx2) AlongAvx2(line, cells.data());
    else
#endif
#if RAYOMD_SCALE_SSE2
    if (form_ == Form::Sse2) AlongSse2(line, cells.data());
    else
#endif
    AlongReference(line, cells.data());
    // Plus the middle of the samples' range, rounded; 32 bits wrap for coefficients no picture has.
    constexpr uint32_t kMiddle = (128u << kSumBits) + (1u << (kSumBits - 1));
    const int32_t* const in = cells.data();
    uint8_t* const out = plane.data() + static_cast<size_t>(y_.mirrored ? height - 1 - row : row) * static_cast<size_t>(width);
    int i = 0;
#if RAYOMD_SCALE_SSE2
    const __m128i middle = _mm_set1_epi32(static_cast<int>(kMiddle));
    const auto four = [&](int at) {
        return _mm_srai_epi32(_mm_add_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in + at)), middle), kSumBits);
    };
    for (; form_ != Form::Reference && i + 16 <= width; i += 16) {
        const __m128i sixteen = _mm_packus_epi16(_mm_packs_epi32(four(i), four(i + 4)), _mm_packs_epi32(four(i + 8), four(i + 12)));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), sixteen);
    }
#endif
    for (; i < width; i++) {
        const int32_t cell = static_cast<int32_t>(static_cast<uint32_t>(in[i]) + kMiddle) >> kSumBits;
        out[i] = static_cast<uint8_t>(std::clamp(cell, 0, 255));
    }
    if (x_.mirrored) std::reverse(out, out + width);
}

void PlaneScaler::RowsDone(Part& part, int by) {
    const int end = by >= part.to_ ? LastRow(part.to_ - 1) : rows_[static_cast<size_t>(by)].first;
    const int done = end - part.firstRow_;
    if (done <= 0) return;
    // What the parts before and after this one reach into.
    const int own = part.from_ > 0 ? LastRow(part.from_ - 1) : 0;
    const int others = part.to_ < y_.blocks ? rows_[static_cast<size_t>(part.to_)].first : height;
    // Of a file cut short there may be rows that nothing came to: they are grey.
    const int summed = std::min(done, part.openRows_);
    for (int row = part.firstRow_; row < part.firstRow_ + summed; row++) {
        const int16_t* const line = part.Line(row, stride_);
        if (row >= own && row < others) {
            WriteRow(row, line, part.cells_);
            continue;
        }
        std::lock_guard<std::mutex> hold(lock_);
        std::vector<int16_t>& sum = shared_[row];
        sum.resize(stride_ + 8);
        for (size_t i = 0; i < stride_; i++) sum[i] = static_cast<int16_t>(sum[i] + line[i]);
    }
    const auto left = part.lines_.begin() + static_cast<std::ptrdiff_t>(static_cast<size_t>(summed) * stride_);
    std::fill(std::copy(left, part.lines_.end(), part.lines_.begin()), part.lines_.end(), int16_t(0));
    part.firstRow_ = end;
}

void PlaneScaler::Finish() {
    std::vector<int32_t> cells(static_cast<size_t>(width) + 3);
    for (const auto& [row, line] : shared_) WriteRow(row, line.data(), cells);
    shared_.clear();
}

} // namespace RayoMd::Raster
