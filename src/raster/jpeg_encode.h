// SPDX-License-Identifier: Apache-2.0
// Baseline JPEG files of a photo that was reduced (plane_scale.h) or turned: grey or YCbCr, libjpeg's
// quality tables and integer DCT (jfdctint.c), and Huffman codes made for the picture (T.81 annex K.2).
// The entropy-coded bytes are libjpeg-turbo's for the same samples ("cjpeg -dct int -optimize"), and for a
// turned file jpegtran's ("-perfect -optimize"): the tests hold them to its output. The DCT is SSE2 on
// x86-64 and C++ elsewhere, integers in both, and held to the C++ form's levels. Built at -O2.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace RayoMd::Raster {

// The most pixels of a picture that is encoded: its symbols may take four bytes each.
constexpr uint64_t kMaxEncodedPixels = uint64_t(1) << 26;

// The samples as a file in `out`: Y is `width` x `height`, Cb and Cr half as wide and high, rounded up (4:2:0);
// both null for a grey picture. `segments` are whole marker segments (an ICC profile) put after the header.
// `least`: divisors, of luminance and of chrominance in natural order, that the quality's are raised to. False past a
// JPEG's sides or kMaxEncodedPixels, and once `cancel` is set, asked every row of MCUs.
bool EncodeJpeg(const uint8_t* const planes[3], int width, int height, int quality, std::string_view segments, std::string& out,
    const std::atomic<bool>* cancel = nullptr, const uint16_t (*least)[64] = nullptr);

// Divisors, 1 to 255 in natural order, as Levels divides by them.
struct LevelDivisors {
    explicit LevelDivisors(const uint8_t* divisors);
    uint16_t whole[64], more[64], inverse[64], scale[64];
};
// The levels of 8 x 8 samples in natural order: the DCT over the divisors, rounded to the nearest. Says which are not 0, a bit each.
uint64_t Levels(const uint8_t* samples, size_t stride, const LevelDivisors& divisors, int16_t* levels);
void LevelsReference(const uint8_t* samples, size_t stride, const LevelDivisors& divisors, int16_t* levels);

// A component's quantized coefficients as its file has them: blocksW x blocksH blocks of whole MCUs, each of 64 in zigzag
// order, of which those are read that `places` has a bit for, and the DC in `dcs`; and the 64 divisors in natural order.
struct LevelPlane {
    const int16_t* levels;
    const uint64_t* places;
    const int16_t* dcs;
    const uint16_t* quant;
    int h;   // sampling factors
    int v;
    int blocksW;
    int blocksH;
};

// The file upright (`orientation` as EXIF has it, 2 to 8) without decoding it: blocks change places, their
// coefficients rows for columns, and odd frequencies along a mirrored side their sign. False where a mirrored side
// is no whole number of MCUs, whose padding would come first, for more than the ten blocks an MCU of one scan may have
// (a file of a scan for each component may), where Cb and Cr have divisors of their own, for levels or divisors a
// baseline file cannot have, and once `cancel` is set.
bool TurnLevels(const LevelPlane* planes, int components, int width, int height, int orientation, std::string_view segments,
    std::string& out, const std::atomic<bool>* cancel = nullptr);

// Whether a file's columns (`x`) and rows (`y`) run against the upright picture's; from 5 on they also change places.
constexpr bool MirrorsX(int orientation) { return orientation == 2 || orientation == 3 || orientation == 7 || orientation == 8; }
constexpr bool MirrorsY(int orientation) { return orientation == 3 || orientation == 4 || orientation == 6 || orientation == 7; }

} // namespace RayoMd::Raster
