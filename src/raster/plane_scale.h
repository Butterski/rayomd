// SPDX-License-Identifier: Apache-2.0
// One component of a JPEG reduced straight from its DCT coefficients, for photos in documents (jpeg.h,
// ShrinkPhoto). The inverse transform is linear, and so is the mean over the area of an output cell: together
// they are one small matrix for each row of blocks and one for each column, so a block goes to the few cells it
// touches without its samples ever existing. Down the picture first: what a column of blocks adds to a row of cells
// is summed as frequencies, which go along the row once all of them are there. The cells are exact area means of what
// the file decodes to, but for the clamping of single samples.
//
// Integers of 16 bits times weights of 15, in SSE2 or AVX2 on x86-64 and in C++ elsewhere: the same bytes on
// every CPU. The C++ form is the reference: the tests hold the vector ones to its bytes. Built at -O2.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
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

    // Where a block's coefficient of natural place `at` is for Block: two rows side by side, column by column, as
    // the vector forms multiply them.
    static constexpr int Place(int at) { return at / 16 * 16 + at % 8 * 2 + at / 8 % 2; }

    // The sums of some rows of blocks that follow each other, one thread's. Other threads may have other rows.
    class Part {
    public:
        // Rows `from` to `to`, those of `together` in any order.
        void Begin(const PlaneScaler& scaler, int from, int to, int together);

    private:
        friend class PlaneScaler;
        int16_t* Line(int row, size_t stride) { return lines_.data() + static_cast<size_t>(row - firstRow_) * stride; }

        int from_ = 0, to_ = 0;
        int firstRow_ = 0;             // the first row of cells that is not done yet
        int openRows_ = 0;             // how many rows lines_ has room for
        std::vector<int16_t> lines_;   // of those from firstRow_ on: eight frequencies a column of blocks
        std::vector<int32_t> cells_;   // of the row being written
    };

    // Before the first block; false for a side of nothing.
    bool Start(const Side& x, const Side& y);
    // The divisors of the component, in natural order; false for one past 32,767.
    bool SetDivisors(const uint16_t* divisors);
    // The quantized coefficients of the block at column `bx` and row `by` of `part`, each where Place says; each block once and
    // none of a row that RowsDone said was done. A product with its divisor past 16 bits, which no picture has, wraps.
    void Block(Part& part, const int16_t* levels, int bx, int by) const;
    // Every block of `part` above row `by` has come: the cells that end there are written, or where another part has some of
    // them, kept until Finish.
    void RowsDone(Part& part, int by);
    // All parts are done.
    void Finish();

    enum class Form : uint8_t { Reference, Sse2, Avx2 };
    // After Start: another form than the CPU's best, for the tests; false where it is not to be had.
    bool Use(Form form);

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
    static bool Plan(const Side& side, std::vector<Span>& spans, std::vector<int16_t>& weights, int& cells);
    static Form Best();
    void GroupColumns();
    // Block's work: a row of cells after the other from `line` on.
    void DownReference(const int16_t* levels, const int16_t* weights, int count, int16_t* line) const;
    void DownSse2(const int16_t* levels, const int16_t* weights, int count, int16_t* line) const;
    void DownAvx2(const int16_t* levels, const int16_t* weights, int count, int16_t* line) const;
    // The sums of a row of cells from its frequencies.
    void AlongReference(const int16_t* line, int32_t* cells) const;
    void AlongSse2(const int16_t* line, int32_t* cells) const;
    void AlongAvx2(const int16_t* line, int32_t* cells) const;
    void WriteRow(int row, const int16_t* line, std::vector<int32_t>& cells);
    int LastRow(int by) const { return rows_[static_cast<size_t>(by)].first + rows_[static_cast<size_t>(by)].count; }

    Side x_;
    Side y_;
    std::vector<Span> columns_;
    std::vector<Span> rows_;
    std::vector<int16_t> columnWeights_;
    std::vector<int16_t> rowWeights_;
    int16_t divisors_[64] = {};
    size_t stride_ = 0;            // of a row's frequencies
    std::mutex lock_;
    std::map<int, std::vector<int16_t>> shared_;   // the rows of which several parts have some, their sums so far
    Form form_ = Form::Reference;
};

} // namespace RayoMd::Raster
