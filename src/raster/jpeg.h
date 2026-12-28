// SPDX-License-Identifier: Apache-2.0
// JPEG images (from rayomd-gui's pdf/jpeg.h) for PNG pages, and photos made smaller or upright for documents: baseline and extended sequential (SOF0,
// SOF1) and progressive (SOF2) Huffman-coded files with 8-bit samples and 1, 3 or 4 components, sampling
// factors 1 to 4 per axis that divide the largest, restart intervals. A file that ends early shows what
// it has, as viewers do. Arithmetic coding, 12-bit samples, lossless and hierarchical frames and DNL are
// refused.
//
// The output matches libjpeg's `djpeg -dct int -nosmooth`: the islow integer IDCT (IdctBlock), chroma
// upsampled by replication, the libjpeg YCbCr constants (YccRow). Dequantized coefficients are saturated
// to int16 before the IDCT.
//
// Colour models, chosen as libjpeg does from the Adobe APP14 marker's transform byte:
// - 1 component: grey.
// - 3 components: YCbCr, unless APP14 says transform 0, then RGB.
// - 4 components: YCCK when APP14 says transform 2, otherwise CMYK. With an APP14 marker the
//   samples are Adobe-inverted (Adobe stores 255 - ink), so R = c * k / 255; without one they are
//   plain ink amounts, so R = (255 - c) * (255 - k) / 255 (G from m, B from y the same way), each
//   product rounded (Mul255). YCCK is first turned into Adobe CMYK as libjpeg does.
//
// Every read is bounds-checked; buffers are sized from checked headers (no dimension 0, at most 2^28
// pixels and 512 MiB of planes, no more blocks than the data could code). Work is bounded apart from
// the data's size, which progressive scans do not bound (an end-of-band run codes 32,767 blocks in a
// few bits): at most 1,000 scans, which together visit each coefficient of the frame at most 32 times.
// Built at -O2.
#pragma once

#include "surface.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace RayoMd::Raster {

// Decodes to opaque pixels; false, with `out` as it was, for a file it cannot. With `shift` 1 to 3 the
// image is decoded at 1/2^shift of its size, rounded up: each sample is the rounded mean of a square of
// the full-size block, the colour model applied after, so the planes take 4^shift times less memory.
bool DecodeJpeg(const uint8_t* data, size_t size, Image& out, int shift = 0);

// Threads that take part in one photo: Run has work(context) called on this one, and on others that are free, and returns once
// each has come back.
class PhotoCrew {
public:
    virtual void Run(void (*work)(void* context), void* context) = 0;

protected:
    ~PhotoCrew() = default;
};

// What ShrinkPhoto makes of a file.
struct PhotoTarget {
    int width = 0;                                // upright; no side longer than the file's
    int height = 0;
    int orientation = 1;                          // the file's, 1 to 8 as EXIF has it
    int quality = 85;                             // libjpeg's
    bool ownDivisors = false;                     // nor finer than the file's divisors, for a picture of all its pixels
    bool keepProfile = false;                     // the file's ICC profile
    size_t coefficientBytes = size_t(1) << 28;    // the most a progressive or a turned file's coefficients may take
    PhotoCrew* crew = nullptr;                    // for a file whose restart markers say where its rows begin, as phones write them
    const std::atomic<bool>* cancel = nullptr;    // asked once a row of MCUs: set, there is no photo
};
// A photo reduced to `target` and upright, as a new JPEG file in `out`: each pixel the mean of the area it covers,
// chrominance at half the size (4:2:0). Its full-size pixels never exist (plane_scale.h): a sequential file takes
// the memory of the reduced picture, a progressive one that of its coefficients. False for what DecodeJpeg
// refuses, four components, RGB samples that only their components' names tell (libjpeg's rule), a sequential file
// that codes a component twice, a progressive one that visits its coefficients more than 8 times (libjpeg's script:
// about 4), and what EncodeJpeg refuses.
bool ShrinkPhoto(const uint8_t* data, size_t size, const PhotoTarget& target, std::string& out);
// The file upright without loss (TurnLevels in jpeg_encode.h), with `target`'s keepProfile alone of its metadata; its size
// and quality are not read. False for what ShrinkPhoto refuses, a file cut short, RGB samples, and what TurnLevels
// refuses.
bool TurnPhoto(const uint8_t* data, size_t size, const PhotoTarget& target, std::string& out);

} // namespace RayoMd::Raster
