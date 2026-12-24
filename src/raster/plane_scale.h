// SPDX-License-Identifier: Apache-2.0
// One component of a JPEG reduced straight from its DCT coefficients, for photos in documents (jpeg.h,
// ShrinkPhoto). The inverse transform is linear, and so is the mean over the area of an output cell: together
// they are one small matrix for each row of blocks and one for each column, so a block goes to the few cells it
// touches without its samples ever existing. The cells are exact area means of what the file decodes to, but for
// the clamping of single samples.
//
// Integers of 16 bits times weights of 15, in SSE2 or AVX2 on x86-64 and in C++ elsewhere: the same bytes on
// every CPU. The C++ form is the reference: the tests hold the vector ones to its bytes. Built at -O2.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace RayoMd::Raster {

class PlaneScaler {
public:
    // One side of the component: `samples` in `blocks` blocks of eight, shown on `pixels` pixels of the output,
    // each `perPixel` samples. A cell is `step` pixels (2 for chrominance at half the size), the last one what is
    // left of them. `mirrored`: the cells run against the samples, and the last one is where the output ends.
    struct Side {
        int samples = 0;
        int blocks = 0;
        int pixels = 0;
        int step = 1;
        double perPixel = 1.0;
        bool mirrored = false;
    };

    // Before the first block; false for a side of nothing.
    bool Start(const Side& x, const Side& y);
    // The divisors of the component, in natural order; false for one past 32,767.
    bool SetDivisors(const uint16_t* divisors);
    // The quantized coefficients of the block at column `bx` and row `by`, each block once and none of a row
    // that RowsDone said was done. `rows`: only so many rows of them, 1 to 8, hold anything but zeros.
    void Block(const int16_t* levels, int bx, int by, int rows);
    void BlockReference(const int16_t* levels, int bx, int by, int rows);
    // After Start: Block takes the SSE2 form on a CPU with AVX2 too, for the tests.
    void AvoidAvx2() { avx2_ = false; }
    // Every block above row `by` has come: the cells that end there are written.
    void RowsDone(int by);
    void Finish() { RowsDone(y_.blocks); }

    int width = 0;
    int height = 0;
    std::vector<uint8_t> plane;   // width * height cells; grey where no block came

private:
    // The cells a row or column of blocks touches, `count` from `first` on, and where their weights are: eight a
    // cell, one for each frequency.
    struct Span {
        int first = 0;
        int count = 0;
        size_t weights = 0;
    };
    static bool Plan(const Side& side, bool groups, std::vector<Span>& spans, std::vector<int16_t>& weights, int& cells);
    void BlockAvx2(const int16_t* levels, int bx, int by, int rows);
    void BlockSse2(const int16_t* levels, int bx, int by, int rows);
    int32_t* Sums(int row, int column) { return sums_.data() + static_cast<size_t>(row - firstRow_) * stride_ + column; }

    Side x_;
    Side y_;
    std::vector<Span> columns_;
    std::vector<Span> rows_;
    std::vector<int16_t> columnWeights_;
    std::vector<int16_t> rowWeights_;
    int16_t divisors_[64] = {};
    std::vector<int32_t> sums_;   // the cells of the rows not done yet, from firstRow_ on
    size_t stride_ = 0;
    int firstRow_ = 0;
    int openRows_ = 0;            // how many rows sums_ has room for
    bool avx2_ = false;
};

} // namespace RayoMd::Raster
