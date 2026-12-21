// SPDX-License-Identifier: Apache-2.0
#include "form_raster.h"

#include "access_policy.h"
#include "export_shared.h"
#include "helper_pool.h"
#include "image_cache.h"
#include "image_encoder.h"
#include "inflate.h"
#include "math_layout.h"
#include "png_filter.h"
#include "rayomd_pdf_source.h"
#include "../common/compiler.h"
#include "../common/crc32.h"
#include "../common/exact_math.h"
#include "../common/file_io.h"
#include "../common/text_utils.h"
#include "../common/thread_object.h"
#include "../raster/budget.h"
#include "../raster/canvas.h"
#include "../raster/sfnt.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#ifndef _WIN32
#include <sys/mman.h>
#include <unistd.h>
#endif

// What the rasterizer draws of a form is what ConvertSvg writes: q Q cm, paths (m l c h re), their
// painting (f f* S B B* n) and clips (W W*), rg RG g G, w J j M d, gs (/ca, /CA), sh (axial
// shadings of type 2 and 3 functions), Do (the host's images), and text (BT ET Tf Tm Tr Tj). Other
// operators are passed over. The content is the engine's own, but from untrusted SVG: every loop
// is bounded, and drawing has a work budget (raster/budget.h).

namespace TinyPdf::Internal {
namespace {

namespace R = RayoMd::Raster;
namespace ExactMath = RayoMd::ExactMath;

constexpr uint64_t kMaxPicturePixels = uint64_t(1) << 24;   // 4,096 x 4,096
constexpr double kMaxPictureSide = 16384.0;
constexpr uint64_t kMaxBuildPixels = uint64_t(1) << 28;
constexpr uint64_t kMaxDecodedPixels = uint64_t(1) << 30;   // as the PDF's kDecodeBudgetPixels
constexpr size_t kMaxStates = 64;
constexpr uint32_t kMaxOperators = 1u << 21;
constexpr uint32_t kMaxGlyphs = 1u << 18;
constexpr size_t kMaxDash = 64;   // as ConvertSvg's kMaxDashes

void AppendBe32(std::string& out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>(value >> shift & 0xFF);
}

uint32_t Be32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
}

void Chunk(std::string& png, const char* type, std::string_view data) {
    AppendBe32(png, static_cast<uint32_t>(data.size()));
    const size_t start = png.size();
    png.append(type, 4);
    png.append(data);
    AppendBe32(png, RayoMd::Crc32(reinterpret_cast<const uint8_t*>(png.data()) + start, png.size() - start));
}

// A buffer kept for the thread, its bytes left as they were. Memory a process maps afresh faults a
// page at a time as it is first written: README.md's diagram of 0.6 megapixels took 1,900 faults
// of a fresh export, 6.6 ms with drawing it. From 1 MiB on Linux a buffer lies on 2 MB pages
// (transparent huge pages in "madvise" mode, as the image encoder's), faulted in once each.
class Region {
public:
    Region() = default;
    Region(const Region&) = delete;
    Region& operator=(const Region&) = delete;
    ~Region() { std::free(data_); }

    // At least `bytes` of room; null when they cannot be allocated.
    uint8_t* Take(size_t bytes) {
        if (bytes <= capacity_) return data_;
        Release();
#ifdef __linux__
        constexpr size_t kHugePage = size_t(2) << 20;
        if (bytes >= kHugePage / 2 && bytes <= SIZE_MAX - kHugePage) {
            const size_t rounded = (bytes + kHugePage - 1) & ~(kHugePage - 1);
            if (void* const region = std::aligned_alloc(kHugePage, rounded)) {
                madvise(region, rounded, MADV_HUGEPAGE);
                data_ = static_cast<uint8_t*>(region);
                capacity_ = rounded;
                return data_;
            }
        }
#endif
        data_ = static_cast<uint8_t*>(std::malloc(bytes));
        if (data_) capacity_ = bytes;
        return data_;
    }

    void Trim(size_t limit) {
        if (capacity_ > limit) Release();
    }

private:
    void Release() {
        std::free(data_);
        data_ = nullptr;
        capacity_ = 0;
    }

    uint8_t* data_ = nullptr;
    size_t capacity_ = 0;
};

// What drawing a picture and writing its PNG keep from picture to picture on a thread: the canvas
// (its rasterizer's cells and masks), the pixels, and the PNG's rows being filtered. What passes
// kKeptBytes is let go after the picture: a diagram as wide as the text, 0.6 megapixels, keeps
// 2.4 MB of pixels.
constexpr size_t kKeptBytes = size_t(8) << 20;

struct Kept {
    R::Canvas canvas;
    Region pixels;
    std::vector<uint8_t> row, up, spill;

    void Trim() {
        pixels.Trim(kKeptBytes);
        canvas.Trim(kKeptBytes);
    }
};

Kept& ThreadKept() {
    RAYOMD_THREAD_OBJECT(Kept, kept);
    return kept;
}

// ceil(2^24 / a) for each alpha a: (n * it) >> 24 is n / a for every n under 2^16 (its error, at most
// n / 2^24 < 1 / 254, never reaches the next integer), so an edge pixel multiplies, not divides.
struct Reciprocals {
    uint32_t of[256] = {};
    constexpr Reciprocals() {
        for (uint32_t a = 1; a < 256; a++) of[a] = ((uint32_t(1) << 24) + a - 1) / a;
    }
};
constexpr Reciprocals kReciprocals;

constexpr bool ReciprocalsExact() {
    for (uint32_t alpha = 1; alpha < 255; alpha++) {
        for (uint32_t value = 0; value < 256; value++) {
            const uint32_t n = value * 255 + alpha / 2;
            if (((n * uint64_t(kReciprocals.of[alpha])) >> 24) != n / alpha) return false;
        }
    }
    return true;
}
static_assert(ReciprocalsExact(), "an edge pixel's reciprocal must give its quotient");

// A premultiplied pixel as PNG's R, G, B, A bytes: a clear pixel (all zero, as premultiplied) and an
// opaque one keep their bytes; a pixel of an edge takes min(255, (value * 255 + alpha / 2) / alpha).
inline void UnpremultiplyPixel(uint32_t pixel, uint8_t* out) {
    const uint32_t alpha = pixel >> 24;
    if (alpha - 1 < 254) {
        const uint64_t reciprocal = kReciprocals.of[alpha];
        for (int channel = 0; channel < 3; channel++) {
            const uint32_t value = pixel >> (16 - 8 * channel) & 0xFF;
            const uint32_t quotient = static_cast<uint32_t>(((value * 255 + alpha / 2) * reciprocal) >> 24);
            out[channel] = static_cast<uint8_t>(std::min<uint32_t>(255, quotient));
        }
    } else {
        out[0] = static_cast<uint8_t>(pixel >> 16);
        out[1] = static_cast<uint8_t>(pixel >> 8);
        out[2] = static_cast<uint8_t>(pixel);
    }
    out[3] = static_cast<uint8_t>(alpha);
}

// A row of premultiplied pixels as PNG's RGBA bytes. With SSE2, four pixels a step: where all four
// are clear or opaque, R and B trade places in each little-endian word (0xAARRGGBB, bytes B G R A,
// becomes 0xAABBGGRR, bytes R G B A); a step with an edge takes the pixels one by one. A diagram's
// row cost 18 instructions a pixel one by one.
void UnpremultiplyRow(const uint32_t* source, size_t width, uint8_t* out) {
    size_t x = 0;
#if defined(__SSE2__)
    const __m128i one = _mm_set1_epi32(1);
    const __m128i notEnds = _mm_set1_epi32(0xFE);   // alpha + 1 has no such bit for alpha 0 and 255
    const __m128i greenAlpha = _mm_set1_epi32(static_cast<int>(0xFF00FF00u));
    const __m128i low = _mm_set1_epi32(0xFF);
    for (; x + 4 <= width; x += 4) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + x));
        const __m128i ends = _mm_and_si128(_mm_add_epi32(_mm_srli_epi32(v, 24), one), notEnds);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(ends, _mm_setzero_si128())) != 0xFFFF) {
            for (size_t k = x; k < x + 4; k++) UnpremultiplyPixel(source[k], out + 4 * k);
            continue;
        }
        const __m128i red = _mm_and_si128(_mm_srli_epi32(v, 16), low);
        const __m128i blue = _mm_slli_epi32(_mm_and_si128(v, low), 16);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 4 * x),
                         _mm_or_si128(_mm_and_si128(v, greenAlpha), _mm_or_si128(red, blue)));
    }
#endif
    for (; x < width; x++) UnpremultiplyPixel(source[x], out + 4 * x);
}

// Whether a row's pixels are all clear (zero).
bool ClearRow(const uint32_t* source, size_t width) {
    size_t x = 0;
#if defined(__SSE2__)
    const __m128i zero = _mm_setzero_si128();
    for (; x + 4 <= width; x += 4) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + x));
        if (_mm_movemask_epi8(_mm_cmpeq_epi8(v, zero)) != 0xFFFF) return false;
    }
#endif
    for (; x < width; x++) {
        if (source[x] != 0) return false;
    }
    return true;
}

// The pixels [from, to) of a row outside which every byte and the bytes it is filtered against are
// zero: from the first pixel set in the row or in the row above (`above`, null above the first
// row) to the pixel after the last, whose left neighbour that is. False when there is none.
bool UnclearSpan(const uint32_t* source, const uint32_t* above, size_t width, size_t& from, size_t& to) {
    const auto set = [&](size_t x) { return (source[x] | (above ? above[x] : 0)) != 0; };
    size_t first = 0;
#if defined(__SSE2__)
    const __m128i zero = _mm_setzero_si128();
    const auto clear4 = [&](size_t x) {
        __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + x));
        if (above) v = _mm_or_si128(v, _mm_loadu_si128(reinterpret_cast<const __m128i*>(above + x)));
        return _mm_movemask_epi8(_mm_cmpeq_epi8(v, zero)) == 0xFFFF;
    };
    while (first + 4 <= width && clear4(first)) first += 4;
#endif
    while (first < width && !set(first)) first++;
    if (first == width) return false;
    size_t last = width;
#if defined(__SSE2__)
    while (last >= first + 4 && clear4(last - 4)) last -= 4;
#endif
    while (!set(last - 1)) last--;
    from = first;
    to = std::min(width, last + 1);
    return true;
}

// From this many pixels a picture's rows are deflated by helper threads while this one filters
// them, as the PDF's re-encoded PNGs are (tiny_pdf.cpp's kImageThreadPixels).
constexpr size_t kThreadPixels = size_t(1) << 18;

// The CPUs the process may run on, asked once.
unsigned UsableCpus() {
    static const unsigned cpus = RayoMd::Thread::UsableCpus();
    return cpus;
}

// The PNG of `width` x `height` premultiplied pixels: its rows unpremultiplied, each under the
// filter the encoder heuristic picks, deflated as an image's rows are (ZlibCompressImage, in its
// fast mode: what a PNG of a diagram saves otherwise is a few bytes).
// A third of a diagram's rows are clear or repeat the row above. Such a row filters to zeros, and
// the heuristic's choice is known without its sums: None for a clear row (its sum is 0, and ties
// go to the lower filter), Up for a repeat of a row that is not (Up's and Paeth's sums are 0,
// None's, Sub's and Avg's not). Of an RGBA row only the span UnclearSpan gives is scored and
// filtered: elsewhere every byte and its neighbours are zero, which adds nothing to any filter's sum
// and filters to zero, and the span starts after a pixel clear in both rows, as a row starts.
// The rows go straight into the segments of an ImagePlanesEncoder (image_encoder.h), which gives
// ZlibCompressImage's stream: from kThreadPixels the process's helper threads deflate them while
// this thread filters, one for each CPU the process may run on that no other picture being encoded
// holds, within its share of the pool (a batch whose workers keep the CPUs busy asks for none).
bool EncodePng(const uint32_t* pixels, size_t width, size_t height, Kept& kept, std::string& png) {
    if (width == 0 || height == 0) return false;
    bool opaque = true;
    for (size_t k = 0, count = width * height; k < count; k++) {
        if ((pixels[k] >> 24) != 0xFF) {
            opaque = false;
            break;
        }
    }
    const size_t bpp = opaque ? 3 : 4;
    const size_t rowBytes = width * bpp;
    const size_t lineBytes = rowBytes + 1;
    const size_t size = lineBytes * height;
    static std::atomic<unsigned> encoding{ 0 };
    const unsigned encodes = ++encoding;
    struct Leave {
        ~Leave() { encoding--; }
    } leave;
    const unsigned cpus = UsableCpus();
    const unsigned share = ImagePlanesEncoder::kMaxHelpers / encodes;
    const unsigned helpers = width * height >= kThreadPixels && cpus > encodes ? std::min(cpus - encodes, share) : 0;
    ImagePlanesEncoder encoder(&size, 1, helpers, true);
    std::vector<uint8_t>& row = kept.row;
    std::vector<uint8_t>& up = kept.up;
    row.resize(rowBytes);
    up.assign(rowBytes, 0);
    kept.spill.resize(lineBytes);
    bool upClear = true;   // the row above, as PNG bytes, is zeros
    for (size_t y = 0; y < height; y++) {
        const uint32_t* source = pixels + y * width;
        uint8_t* const reserved = encoder.Reserve(0, lineBytes);   // null where the line spans two segments
        uint8_t* const line = reserved ? reserved : kept.spill.data();
        if (y > 0 && std::memcmp(source, source - width, width * sizeof(uint32_t)) == 0) {
            line[0] = upClear ? 0 : 2;
            std::memset(line + 1, 0, rowBytes);
        } else if (!opaque && ClearRow(source, width)) {
            line[0] = 0;
            std::memset(line + 1, 0, rowBytes);
            if (!upClear) std::memset(up.data(), 0, rowBytes);
            upClear = true;
        } else {
            // The pixels [from, to) that are scored and filtered: all of an RGB row, the span
            // UnclearSpan gives of an RGBA one (which is not clear here); the rest of `row` and of the
            // line are zeros.
            size_t from = 0, to = width;
            uint8_t* out = row.data();
            if (bpp == 3) {
                for (size_t x = 0; x < width; x++, out += 3) {
                    const uint32_t pixel = source[x];
                    out[0] = static_cast<uint8_t>(pixel >> 16);
                    out[1] = static_cast<uint8_t>(pixel >> 8);
                    out[2] = static_cast<uint8_t>(pixel);
                }
            } else {
                UnclearSpan(source, y > 0 ? source - width : nullptr, width, from, to);
                std::memset(out, 0, 4 * from);
                UnpremultiplyRow(source + from, to - from, out + 4 * from);
                std::memset(out + 4 * to, 0, 4 * (width - to));
            }
            const size_t begin = bpp * from, bytes = bpp * (to - from);
            const int filter = ChoosePngFilter(row.data() + begin, up.data() + begin, bytes, bpp);
            line[0] = static_cast<uint8_t>(filter);
            std::memset(line + 1, 0, begin);
            FilterPngRow(filter, row.data() + begin, up.data() + begin, bytes, bpp, line + 1 + begin);
            std::memset(line + 1 + begin + bytes, 0, rowBytes - begin - bytes);
            row.swap(up);
            upClear = false;
        }
        if (reserved) encoder.Commit(0, lineBytes);
        else if (!encoder.Append(0, line, lineBytes)) return false;   // the encoder abandons the plane
        if (helpers == 0) encoder.EncodeReady();
    }
    std::string stream;
    if (!encoder.Finish(&stream)) return false;
    png.assign("\x89PNG\r\n\x1A\n", 8);
    std::string header;
    AppendBe32(header, static_cast<uint32_t>(width));
    AppendBe32(header, static_cast<uint32_t>(height));
    header += '\x08';
    header += opaque ? '\x02' : '\x06';
    header.append(3, '\0');
    Chunk(png, "IHDR", header);
    Chunk(png, "IDAT", stream);
    Chunk(png, "IEND", std::string_view());
    return true;
}

bool DecodePng(std::string_view bytes, R::Image& image, uint64_t& budget) {
    const auto* const data = reinterpret_cast<const uint8_t*>(bytes.data());
    if (bytes.size() < 8 || std::memcmp(data, "\x89PNG\r\n\x1A\n", 8) != 0) return false;
    uint32_t width = 0, height = 0;
    uint8_t depth = 0, color = 0, interlace = 0;
    bool header = false;
    uint8_t palette[256][4] = {};
    size_t paletteSize = 0;
    bool key = false;
    uint32_t keys[3] = {};
    std::string idat;
    for (size_t at = 8; at + 12 <= bytes.size();) {
        const uint32_t length = Be32(data + at);
        if (length > bytes.size() - at - 12) return false;
        const uint8_t* const type = data + at + 4;
        const uint8_t* const body = data + at + 8;
        if (std::memcmp(type, "IHDR", 4) == 0 && length == 13) {
            width = Be32(body);
            height = Be32(body + 4);
            depth = body[8];
            color = body[9];
            if (body[10] != 0 || body[11] != 0) return false;
            interlace = body[12];
            header = true;
        } else if (std::memcmp(type, "PLTE", 4) == 0) {
            paletteSize = std::min<size_t>(256, length / 3);
            for (size_t index = 0; index < paletteSize; index++) {
                palette[index][0] = body[index * 3];
                palette[index][1] = body[index * 3 + 1];
                palette[index][2] = body[index * 3 + 2];
                palette[index][3] = 255;
            }
        } else if (std::memcmp(type, "tRNS", 4) == 0) {
            if (color == 3) {
                for (size_t index = 0; index < length && index < 256; index++) palette[index][3] = body[index];
            } else if (color == 0 && length >= 2) {
                key = true;
                keys[0] = static_cast<uint32_t>(body[0] << 8 | body[1]);
            } else if (color == 2 && length >= 6) {
                key = true;
                for (int channel = 0; channel < 3; channel++) keys[channel] = static_cast<uint32_t>(body[2 * channel] << 8 | body[2 * channel + 1]);
            }
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            idat.append(reinterpret_cast<const char*>(body), length);
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            break;
        }
        at += 12 + static_cast<size_t>(length);
    }
    static constexpr int kChannels[7] = { 1, 0, 3, 1, 2, 0, 4 };
    if (!header || interlace != 0 || color > 6 || kChannels[color] == 0 || width == 0 || height == 0 ||
        width > kMaxPictureSide || height > kMaxPictureSide) {
        return false;
    }
    const bool lowDepth = depth == 1 || depth == 2 || depth == 4;
    if (!(depth == 8 || (depth == 16 && color != 3) || (lowDepth && (color == 0 || color == 3)))) return false;
    if (color == 3 && paletteSize == 0) return false;
    const uint64_t pixels = static_cast<uint64_t>(width) * height;
    if (pixels > budget) return false;
    budget -= pixels;
    const size_t channels = static_cast<size_t>(kChannels[color]);
    const size_t bits = channels * depth;
    const size_t rowBytes = (static_cast<size_t>(width) * bits + 7) / 8;
    const size_t bpp = std::max<size_t>(1, bits / 8);
    RayoMd::Inflate::ZlibReader reader;
    if (!reader.Start(reinterpret_cast<const uint8_t*>(idat.data()), idat.size(), (rowBytes + 1) * height, rowBytes + 1)) return false;
    image.width = static_cast<int>(width);
    image.height = static_cast<int>(height);
    image.pixels.assign(static_cast<size_t>(pixels), 0);
    image.opaque = true;
    std::vector<uint8_t> row(rowBytes), up(rowBytes, 0);
    const uint32_t maxLow = (1u << depth) - 1;
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t* const raw = reader.Take(rowBytes + 1);
        if (raw == nullptr || !UnfilterPngRow(raw[0], raw + 1, up.data(), rowBytes, bpp, row.data())) return false;
        const auto sample = [&](size_t index) -> uint32_t {
            if (depth == 8) return row[index];
            if (depth == 16) return static_cast<uint32_t>(row[2 * index] << 8 | row[2 * index + 1]);
            const size_t bit = index * depth;
            return static_cast<uint32_t>(row[bit >> 3] >> (8 - depth - (bit & 7))) & maxLow;
        };
        const auto eight = [&](uint32_t value) -> uint8_t {
            if (depth == 16) return static_cast<uint8_t>(value >> 8);
            if (depth == 8) return static_cast<uint8_t>(value);
            return static_cast<uint8_t>(value * 255 / maxLow);
        };
        uint32_t* const out = image.pixels.data() + static_cast<size_t>(y) * width;
        for (size_t x = 0; x < width; x++) {
            uint8_t r = 0, g = 0, b = 0, a = 255;
            if (color == 3) {
                const uint32_t index = sample(x);
                if (index >= paletteSize) return false;
                r = palette[index][0];
                g = palette[index][1];
                b = palette[index][2];
                a = palette[index][3];
            } else if (color == 0 || color == 4) {
                const uint32_t grey = sample(x * channels);
                r = g = b = eight(grey);
                if (color == 4) a = eight(sample(x * channels + 1));
                else if (key && grey == keys[0]) a = 0;
            } else {
                const uint32_t red = sample(x * channels), green = sample(x * channels + 1), blue = sample(x * channels + 2);
                r = eight(red);
                g = eight(green);
                b = eight(blue);
                if (color == 6) a = eight(sample(x * channels + 3));
                else if (key && red == keys[0] && green == keys[1] && blue == keys[2]) a = 0;
            }
            if (a != 255) image.opaque = false;
            out[x] = R::Premultiply(r, g, b, a);
        }
        row.swap(up);
    }
    return true;
}

// ---- fonts ------------------------------------------------------------------------------------
// A face of a font file, mapped read-only where the system maps files (as the PDF's fonts are:
// only the pages a picture's glyphs read are read), else read whole; with the file's path and its
// stamp, which tell a kept picture's face from build to build.
struct Face {
    Face() = default;
    Face(const Face&) = delete;
    Face& operator=(const Face&) = delete;
    ~Face() {
#ifndef _WIN32
        if (mapped) munmap(const_cast<uint8_t*>(data), size);
#endif
    }

    const uint8_t* data = nullptr;
    size_t size = 0;
    bool mapped = false;
    std::string owned;
    R::FontFace face;
    std::string path;
    RayoMd::File::Stamp stamp;
};

std::unique_ptr<Face> OpenFace(const std::string& path) {
    if (path.empty()) return nullptr;
    std::unique_ptr<Face> face(new Face);
#ifndef _WIN32
    uint64_t length = 0;
    const int file = RayoMd::File::OpenRegular(path, length);   // a regular file, never a FIFO's wait
    if (file < 0) return nullptr;
    if (length > 0 && length <= kMaxFontBytes) {
        void* const mapping = mmap(nullptr, static_cast<size_t>(length), PROT_READ, MAP_PRIVATE, file, 0);
        if (mapping != MAP_FAILED) {
            face->data = static_cast<const uint8_t*>(mapping);
            face->size = static_cast<size_t>(length);
            face->mapped = true;
        }
    }
    close(file);
    if (!face->mapped) return nullptr;
#else
    if (!RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(path), kMaxFontBytes, face->owned)) return nullptr;
    face->data = reinterpret_cast<const uint8_t*>(face->owned.data());
    face->size = face->owned.size();
#endif
    if (!face->face.Open(face->data, face->size)) return nullptr;
    face->path = path;
    face->stamp = RayoMd::File::StampOf(RayoMd::File::PathFromUtf8(path));
    return face;
}

struct Fonts {
    std::unique_ptr<Face> regular;
    std::unique_ptr<Face> bold;

    // The theme's font, RAYOMD_FONT, then the sans fonts the common systems install, Helvetica's
    // look first: a face of TrueType outlines, the bold one of its pair where there is one.
    void Load(const PdfOptions& options) {
        const std::string& themeFont = options.theme.fontPath;
        bool local = true;
#ifdef _WIN32
        local = IsLocalThemeFile(themeFont) && (options.theme.fontBoldPath.empty() || IsLocalThemeFile(options.theme.fontBoldPath));
#endif
        if (local && (regular = OpenFace(themeFont)) != nullptr) {
            bold = OpenFace(options.theme.fontBoldPath);
            return;
        }
        if (const char* chosen = std::getenv("RAYOMD_FONT")) {
            if ((regular = OpenFace(chosen)) != nullptr) return;
        }
#ifdef _WIN32
        const char* windows = std::getenv("WINDIR");
        const std::string folder = std::string(windows != nullptr && *windows != '\0' ? windows : "C:\\Windows") + "\\Fonts\\";
        static const char* const kPairs[][2] = { { "arial.ttf", "arialbd.ttf" }, { "segoeui.ttf", "segoeuib.ttf" },
                                                  { "tahoma.ttf", "tahomabd.ttf" } };
        for (const auto& pair : kPairs) {
            if ((regular = OpenFace(folder + pair[0])) != nullptr) {
                bold = OpenFace(folder + pair[1]);
                return;
            }
        }
#else
        static const char* const kPairs[][2] = {
            { "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf",
              "/usr/share/fonts/truetype/liberation2/LiberationSans-Bold.ttf" },
            { "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
              "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf" },
            { "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf",
              "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Bold.ttf" },
            { "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
              "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf" },
            { "/usr/share/fonts/TTF/LiberationSans-Regular.ttf", "/usr/share/fonts/TTF/LiberationSans-Bold.ttf" },
            { "/usr/share/fonts/liberation/LiberationSans-Regular.ttf", "/usr/share/fonts/liberation/LiberationSans-Bold.ttf" },
            { "/System/Library/Fonts/Supplemental/Arial.ttf", "/System/Library/Fonts/Supplemental/Arial Bold.ttf" },
            { "/Library/Fonts/Arial.ttf", "/Library/Fonts/Arial Bold.ttf" },
            { "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf" },
            { "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf" },
            { "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf" },
            { "/usr/share/fonts/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf" },
            { "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf" },
            { "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Bold.ttf" },
            { "/usr/share/fonts/truetype/freefont/FreeSans.ttf", "/usr/share/fonts/truetype/freefont/FreeSansBold.ttf" },
            { "/system/fonts/Roboto-Regular.ttf", "/system/fonts/Roboto-Bold.ttf" },
        };
        for (const auto& pair : kPairs) {
            if ((regular = OpenFace(pair[0])) != nullptr) {
                bold = OpenFace(pair[1]);
                return;
            }
        }
#endif
    }

    // What tells the faces apart from build to build: their files' paths and stamps.
    void AppendIdentity(std::string& key) const {
        for (const Face* face : { regular.get(), bold.get() }) {
            if (face != nullptr) {
                key += face->path;
                key.append(reinterpret_cast<const char*>(&face->stamp), sizeof face->stamp);
            }
            key += '\0';
        }
    }
};

// ---- the pictures this process drew -------------------------------------------------------------
// FormRasterizer::DrawSvg's PNGs, by the faces, the scale and the SVG's bytes: what the drawing took
// of the build's budgets with each, so a build that takes one charges them as a drawing would. At
// most kMaxKeptPictureBytes in all, the lot let go when a new one would pass it, as the PDF's
// diagram cache does.
struct KeptPicture {
    std::shared_ptr<const std::string> png;   // which the build's media file holds too: no copy
    double width = 0;      // the form's, in points
    double height = 0;
    uint64_t pixels = 0;   // of the build's kMaxBuildPixels
    uint64_t decoded = 0;  // of the build's decode budget, by its data: images
};

constexpr size_t kMaxKeptPictureBytes = size_t(32) << 20;
constexpr size_t kMaxOneKeptPictureBytes = size_t(8) << 20;

struct PictureCache {
    std::mutex mutex;
    std::unordered_map<std::string, std::shared_ptr<const KeptPicture>> pictures;
    size_t bytes = 0;
};

PictureCache& ThePictureCache() {
    static PictureCache cache;
    return cache;
}

std::atomic<uint64_t> g_drawnPictures{ 0 };

RAYOMD_COLD std::shared_ptr<const KeptPicture> FindPicture(const std::string& key) {
    PictureCache& cache = ThePictureCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    const auto found = cache.pictures.find(key);
    return found == cache.pictures.end() ? nullptr : found->second;
}

RAYOMD_COLD void KeepPicture(std::string&& key, std::shared_ptr<const KeptPicture> picture) {
    const size_t cost = key.size() + picture->png->size() + 256;
    if (cost > kMaxOneKeptPictureBytes) return;
    PictureCache& cache = ThePictureCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    if (cache.bytes + cost > kMaxKeptPictureBytes) {
        cache.pictures.clear();
        cache.bytes = 0;
    }
    if (cache.pictures.emplace(std::move(key), std::move(picture)).second) cache.bytes += cost;
}

// ---- the pictures kept between processes --------------------------------------------------------
// With PdfOptions::imageCacheDirectory a picture of kImageCacheMinPixels or more is kept there too,
// named by the SHA-256 of its key, with its facts: the form's size and what drawing it took of the
// budgets (as KeptPicture). A later process takes it, charging those, instead of drawing it again:
// a DOCX of 16 diagrams exported again took 5.8 ms in place of 60, its first export 2 ms more for
// writing them (one CPU, 2026-12-21). The PNG is the one drawing makes; the entry's generation
// (image_cache.cpp's kPictureMagic) answers for that.
constexpr size_t kPictureFactsBytes = 32;

void AppendLe64(std::string& out, uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) out += static_cast<char>(value >> shift & 0xFF);
}

uint64_t Le64At(const std::string& in, size_t at) {
    uint64_t value = 0;
    for (int k = 7; k >= 0; k--) value = value << 8 | static_cast<uint8_t>(in[at + static_cast<size_t>(k)]);
    return value;
}

// The picture of `key` kept in this process or, with a cache directory, by another (then kept for
// this one too); null for neither. `digest`: the key's SHA-256 once a directory was asked.
RAYOMD_COLD std::shared_ptr<const KeptPicture> FindKeptPicture(const PdfOptions& options, const std::string& key,
                                                               std::string& digest) {
    if (std::shared_ptr<const KeptPicture> picture = FindPicture(key)) return picture;
    if (options.imageCacheDirectory.empty()) return nullptr;
    digest = RayoMd::PdfSource::Sha256Hex(key);
    std::string png, facts;
    if (!LoadCachedPicture(options.imageCacheDirectory, digest, kMaxOneKeptPictureBytes, png, facts) ||
        facts.size() != kPictureFactsBytes) {
        return nullptr;
    }
    std::shared_ptr<KeptPicture> picture = std::make_shared<KeptPicture>();
    picture->png = std::make_shared<const std::string>(std::move(png));
    const uint64_t width = Le64At(facts, 0), height = Le64At(facts, 8);
    std::memcpy(&picture->width, &width, sizeof width);
    std::memcpy(&picture->height, &height, sizeof height);
    picture->pixels = Le64At(facts, 16);
    picture->decoded = Le64At(facts, 24);
    KeepPicture(std::string(key), picture);
    return picture;
}

// Keeps a picture drawn for `key` for this process and, with a cache directory, for later ones.
RAYOMD_COLD void KeepDrawnPicture(const PdfOptions& options, std::string&& key, std::string& digest,
                                  std::shared_ptr<const KeptPicture> picture) {
    if (!options.imageCacheDirectory.empty() && picture->pixels >= kImageCacheMinPixels) {
        if (digest.empty()) digest = RayoMd::PdfSource::Sha256Hex(key);
        std::string facts;
        uint64_t width = 0, height = 0;
        std::memcpy(&width, &picture->width, sizeof width);
        std::memcpy(&height, &picture->height, sizeof height);
        for (const uint64_t fact : { width, height, picture->pixels, picture->decoded }) AppendLe64(facts, fact);
        StoreCachedPicture(options.imageCacheDirectory, digest, kMaxOneKeptPictureBytes, *picture->png, facts);
    }
    KeepPicture(std::move(key), std::move(picture));
}

// ---- content ------------------------------------------------------------------------------------
bool IsWhite(char c) {
    return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\0';
}

bool IsDelimiter(char c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' ||
        c == '%';
}

int HexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The tokens of a content stream or of a resource list's dictionaries.
class Lexer {
public:
    enum class Kind : uint8_t { End, Number, Name, String, Open, Close, DictOpen, DictClose, Word };

    explicit Lexer(std::string_view text) : s_(text) {}

    Kind Next() {
        for (;;) {
            while (at_ < s_.size() && IsWhite(s_[at_])) at_++;
            if (at_ >= s_.size()) return Kind::End;
            const char c = s_[at_];
            if (c == '%') {
                while (at_ < s_.size() && s_[at_] != '\n' && s_[at_] != '\r') at_++;
                continue;
            }
            if (c == '[') {
                at_++;
                return Kind::Open;
            }
            if (c == ']') {
                at_++;
                return Kind::Close;
            }
            if (c == '<' && at_ + 1 < s_.size() && s_[at_ + 1] == '<') {
                at_ += 2;
                return Kind::DictOpen;
            }
            if (c == '>' && at_ + 1 < s_.size() && s_[at_ + 1] == '>') {
                at_ += 2;
                return Kind::DictClose;
            }
            if (c == '/') {
                const size_t start = ++at_;
                while (at_ < s_.size() && !IsWhite(s_[at_]) && !IsDelimiter(s_[at_])) at_++;
                token = s_.substr(start, at_ - start);
                return Kind::Name;
            }
            if (c == '<') {
                at_++;
                bytes.clear();
                int high = -1;
                for (; at_ < s_.size() && s_[at_] != '>'; at_++) {
                    const int value = HexValue(s_[at_]);
                    if (value < 0) continue;
                    if (high < 0) {
                        high = value;
                    } else {
                        bytes += static_cast<char>(high << 4 | value);
                        high = -1;
                    }
                }
                if (high >= 0) bytes += static_cast<char>(high << 4);
                if (at_ < s_.size()) at_++;
                return Kind::String;
            }
            if (c == '(') {
                LiteralString();
                return Kind::String;
            }
            if (c == '+' || c == '-' || c == '.' || (c >= '0' && c <= '9')) {
                Number();
                return Kind::Number;
            }
            const size_t start = at_;
            while (at_ < s_.size() && !IsWhite(s_[at_]) && !IsDelimiter(s_[at_])) at_++;
            if (at_ == start) {   // a delimiter of nothing above (')', '>', '{', '}'): passed over
                at_++;
                continue;
            }
            token = s_.substr(start, at_ - start);
            return Kind::Word;
        }
    }

    double number = 0;
    std::string_view token;
    std::string bytes;

private:
    void Number() {
        bool negative = false;
        if (s_[at_] == '+' || s_[at_] == '-') negative = s_[at_++] == '-';
        double value = 0;
        while (at_ < s_.size() && s_[at_] >= '0' && s_[at_] <= '9') value = value * 10 + (s_[at_++] - '0');
        if (at_ < s_.size() && s_[at_] == '.') {
            at_++;
            double scale = 0.1;
            while (at_ < s_.size() && s_[at_] >= '0' && s_[at_] <= '9') {
                value += (s_[at_++] - '0') * scale;
                scale *= 0.1;
            }
        }
        while (at_ < s_.size() && !IsWhite(s_[at_]) && !IsDelimiter(s_[at_])) at_++;   // "1.2.3", "1e5"
        number = negative ? -value : value;
    }

    void LiteralString() {
        bytes.clear();
        at_++;
        size_t depth = 1;
        while (at_ < s_.size()) {
            const char c = s_[at_++];
            if (c == '\\') {
                if (at_ >= s_.size()) break;
                const char e = s_[at_++];
                switch (e) {
                case 'n': bytes += '\n'; break;
                case 'r': bytes += '\r'; break;
                case 't': bytes += '\t'; break;
                case 'b': bytes += '\b'; break;
                case 'f': bytes += '\f'; break;
                default:
                    if (e >= '0' && e <= '7') {
                        int value = e - '0';
                        for (int digits = 1; digits < 3 && at_ < s_.size() && s_[at_] >= '0' && s_[at_] <= '7'; digits++) {
                            value = value * 8 + (s_[at_++] - '0');
                        }
                        bytes += static_cast<char>(value & 0xFF);
                    } else if (e != '\n' && e != '\r') {
                        bytes += e;
                    }
                }
            } else if (c == '(') {
                depth++;
                bytes += c;
            } else if (c == ')') {
                if (--depth == 0) break;
                bytes += c;
            } else {
                bytes += c;
            }
        }
    }

    std::string_view s_;
    size_t at_ = 0;
};

// The next code point of `text` from `at`, U+FFFD for a byte that starts no UTF-8 character.
uint32_t NextCodePoint(std::string_view text, size_t& at) {
    const auto byte = [&](size_t index) { return static_cast<uint8_t>(text[index]); };
    const uint8_t first = byte(at++);
    if (first < 0x80) return first;
    const int length = first >= 0xF0 && first < 0xF5 ? 4 : first >= 0xE0 ? 3 : first >= 0xC2 && first < 0xE0 ? 2 : 0;
    if (length == 0 || at + static_cast<size_t>(length - 1) > text.size()) return 0xFFFD;
    uint32_t cp = first & (0xFF >> (length + 1));
    for (int k = 1; k < length; k++) {
        if ((byte(at) & 0xC0) != 0x80) return 0xFFFD;
        cp = cp << 6 | (byte(at++) & 0x3F);
    }
    if ((length == 3 && (cp < 0x800 || (cp >= 0xD800 && cp < 0xE000))) || (length == 4 && (cp < 0x10000 || cp > 0x10FFFF))) {
        return 0xFFFD;
    }
    return cp;
}

class RasterHost final : public SvgHost {
public:
    RasterHost(const PdfOptions& buildOptions, Fonts& buildFonts) : options(buildOptions), fonts(buildFonts) {}

    double TextWidth(std::string_view text, double size, bool bold) override {
        latin_.clear();
        RayoMd::Text::TranscodeToWinAnsiLossy(text, latin_);
        return StandardTextWidth(latin_, size, bold ? StandardTextFont::Bold : StandardTextFont::Regular);
    }
    void AppendText(std::string& out, std::string_view text, bool) override {
        static constexpr char kHex[] = "0123456789ABCDEF";
        out += '<';
        for (const char c : text) {
            out += kHex[static_cast<uint8_t>(c) >> 4];
            out += kHex[static_cast<uint8_t>(c) & 15];
        }
        out += '>';
    }
    bool HasBoldFace() const override { return fonts.bold != nullptr; }
    int AddImage(std::string_view bytes, int& width, int& height) override {
        R::Image image;
        if (!DecodePng(bytes, image, decodeBudget)) {
            refusedImages++;
            return -1;
        }
        width = image.width;
        height = image.height;
        images.push_back(std::move(image));
        return static_cast<int>(images.size() - 1);
    }
    bool Cancelled() const override { return CancelSet(options.cancel); }

    const PdfOptions& options;
    Fonts& fonts;
    std::vector<R::Image> images;
    uint64_t decodeBudget = kMaxDecodedPixels;
    size_t refusedImages = 0;   // data: images that could not be decoded (the budget or their bytes)

private:
    std::string latin_;
};

struct GraphicsState {
    R::Matrix ctm;
    uint32_t fill = 0;     // 0xRRGGBB
    uint32_t stroke = 0;
    uint8_t fillAlpha = 255;
    uint8_t strokeAlpha = 255;
    R::StrokeStyle style;
    size_t clips = 0;      // clips pushed since the q that started this state
    bool boldFont = false;
    double fontSize = 0;
    int render = 0;
};

uint8_t Unit255(double value) {
    return static_cast<uint8_t>(ExactMath::LlRound(std::max(0.0, std::min(1.0, value)) * 255.0));
}

uint32_t Rgb(double r, double g, double b) {
    return static_cast<uint32_t>(Unit255(r)) << 16 | static_cast<uint32_t>(Unit255(g)) << 8 | Unit255(b);
}

R::Paint Solid(uint32_t rgb, uint8_t alpha) {
    return R::Paint::Solid(R::Premultiply(static_cast<uint8_t>(rgb >> 16), static_cast<uint8_t>(rgb >> 8 & 0xFF),
                                          static_cast<uint8_t>(rgb & 0xFF), alpha));
}

// The opacities of a form's graphics states (/ca, /CA) by name.
struct Opacity {
    double fill = 1.0;
    double stroke = 1.0;
};

std::unordered_map<std::string_view, Opacity> ReadGraphicsStates(std::string_view list) {
    std::unordered_map<std::string_view, Opacity> states;
    Lexer lex(list);
    std::string_view current, key;
    int depth = 0;
    for (Lexer::Kind kind; (kind = lex.Next()) != Lexer::Kind::End;) {
        if (kind == Lexer::Kind::DictOpen) {
            depth++;
        } else if (kind == Lexer::Kind::DictClose) {
            depth--;
        } else if (kind == Lexer::Kind::Name) {
            if (depth == 0) current = lex.token;
            else key = lex.token;
        } else if (kind == Lexer::Kind::Number && depth == 1) {
            if (key == "ca") states[current].fill = lex.number;
            else if (key == "CA") states[current].stroke = lex.number;
        }
    }
    return states;
}

// The axial shadings of a form by name: their dictionaries' text.
std::unordered_map<std::string_view, std::string_view> ReadShadings(std::string_view list) {
    std::unordered_map<std::string_view, std::string_view> shadings;
    for (size_t at = 0; at < list.size();) {
        const size_t end = std::min(list.find('\n', at), list.size());
        const std::string_view line = list.substr(at, end - at);
        const size_t space = line.find(' ');
        if (line.size() > 1 && line[0] == '/' && space != std::string_view::npos) {
            shadings.emplace(line.substr(1, space - 1), line.substr(space + 1));
        }
        at = end + 1;
    }
    return shadings;
}

// An axial shading of type 2 or 3 functions (what ConvertSvg writes: each piece's C0 and C1,
// the bounds between them) as the canvas's gradient; nullptr for anything else.
std::shared_ptr<R::LinearGradient> ReadGradient(std::string_view dict) {
    Lexer lex(dict);
    std::vector<double> coords, bounds;
    std::vector<std::vector<double>> starts, ends;
    std::vector<bool> extend;
    bool axial = false;
    std::string_view key;
    for (Lexer::Kind kind; (kind = lex.Next()) != Lexer::Kind::End;) {
        if (kind == Lexer::Kind::Name) {
            key = lex.token;
        } else if (kind == Lexer::Kind::Number && key == "ShadingType") {
            axial = lex.number == 2;
        } else if (kind == Lexer::Kind::Open) {
            std::vector<double> numbers;
            std::vector<bool> flags;
            for (size_t count = 0; (kind = lex.Next()) != Lexer::Kind::Close && kind != Lexer::Kind::End && count < 4096; count++) {
                if (kind == Lexer::Kind::Number) numbers.push_back(lex.number);
                else if (kind == Lexer::Kind::Word) flags.push_back(lex.token == "true");
            }
            if (key == "Coords") coords = numbers;
            else if (key == "Bounds") bounds = numbers;
            else if (key == "C0") starts.push_back(numbers);
            else if (key == "C1") ends.push_back(numbers);
            else if (key == "Extend") extend = flags;
            key = std::string_view();
        }
    }
    if (!axial || coords.size() != 4 || starts.empty() || starts.size() != ends.size() || bounds.size() + 1 != starts.size()) {
        return nullptr;
    }
    auto gradient = std::make_shared<R::LinearGradient>();
    gradient->p0 = { static_cast<float>(coords[0]), static_cast<float>(coords[1]) };
    gradient->p1 = { static_cast<float>(coords[2]), static_cast<float>(coords[3]) };
    gradient->extendStart = extend.size() < 1 || extend[0];
    gradient->extendEnd = extend.size() < 2 || extend[1];
    const auto stop = [](double offset, const std::vector<double>& rgb) {
        R::GradientStop s;
        s.offset = static_cast<float>(offset);
        if (rgb.size() >= 3) {
            s.r = Unit255(rgb[0]);
            s.g = Unit255(rgb[1]);
            s.b = Unit255(rgb[2]);
        }
        return s;
    };
    for (size_t piece = 0; piece < starts.size(); piece++) {
        gradient->stops.push_back(stop(piece == 0 ? 0.0 : bounds[piece - 1], starts[piece]));
        gradient->stops.push_back(stop(piece + 1 == starts.size() ? 1.0 : bounds[piece], ends[piece]));
    }
    return gradient;
}

// Draws a form's content onto `canvas`, the form's space mapped by `base`.
class Interpreter {
public:
    Interpreter(const SvgForm& form, RasterHost& host, R::Canvas& canvas, const R::Matrix& base, R::WorkBudget& budget)
        : form_(form), host_(host), canvas_(canvas), budget_(budget),
          graphicsStates_(ReadGraphicsStates(form.extGStates)), shadings_(ReadShadings(form.shadings)) {
        states_.push_back(GraphicsState());
        states_.back().ctm = base;
    }

    // Draws the form; false when a limit or a cancel stopped it: a picture is drawn whole or not at
    // all, as ConvertSvg fails at its limits.
    bool Run() {
        Lexer lex(form_.content);
        uint32_t operators = 0;
        for (Lexer::Kind kind; (kind = lex.Next()) != Lexer::Kind::End;) {
            switch (kind) {
            case Lexer::Kind::Number:
                if (count_ == kOperands) {
                    std::memmove(operands_, operands_ + 1, sizeof(double) * (kOperands - 1));
                    count_--;
                }
                operands_[count_++] = lex.number;
                break;
            case Lexer::Kind::Name: name_ = lex.token; break;
            case Lexer::Kind::String: text_ = lex.bytes; break;
            case Lexer::Kind::Open:
                dash_.clear();
                for (size_t count = 0; (kind = lex.Next()) != Lexer::Kind::Close && kind != Lexer::Kind::End && count < 4096; count++) {
                    if (kind == Lexer::Kind::Number && dash_.size() < kMaxDash) dash_.push_back(static_cast<float>(lex.number));
                }
                break;
            case Lexer::Kind::Word:
                Operator(lex.token);
                count_ = 0;
                if (++operators >= kMaxOperators || limited_ || budget_.Stopped() || ((operators & 63) == 0 && !budget_.Poll()))
                    return false;
                break;
            default: break;
            }
        }
        return !limited_ && !budget_.Stopped();
    }

private:
    static constexpr size_t kOperands = 8;

    GraphicsState& State() { return states_.back(); }
    // The operator's last `n` operands, Operand(0) the first of them; false without that many.
    bool Has(size_t n) {
        if (count_ < n) return false;
        base_ = count_ - n;
        return true;
    }
    double Operand(size_t index) const { return operands_[base_ + index]; }

    void Operator(std::string_view op) {
        GraphicsState& s = State();
        if (op == "q") {
            if (states_.size() < kMaxStates) {
                states_.push_back(s);
                states_.back().clips = 0;
            } else {
                skipped_++;
            }
        } else if (op == "Q") {
            if (skipped_ > 0) {
                skipped_--;
            } else if (states_.size() > 1) {
                for (size_t k = 0; k < s.clips; k++) canvas_.PopClip();
                states_.pop_back();
            }
        } else if (op == "cm") {
            if (Has(6)) s.ctm = R::Matrix{ Operand(0), Operand(1), Operand(2), Operand(3), Operand(4), Operand(5) }.Multiply(s.ctm);
        } else if (op == "m") {
            if (Has(2)) path_.MoveTo(static_cast<float>(Operand(0)), static_cast<float>(Operand(1)));
        } else if (op == "l") {
            if (Has(2) && !path_.Empty()) path_.LineTo(static_cast<float>(Operand(0)), static_cast<float>(Operand(1)));
        } else if (op == "c") {
            if (Has(6) && !path_.Empty()) {
                path_.CubicTo(static_cast<float>(Operand(0)), static_cast<float>(Operand(1)), static_cast<float>(Operand(2)),
                              static_cast<float>(Operand(3)), static_cast<float>(Operand(4)), static_cast<float>(Operand(5)));
            }
        } else if (op == "h") {
            if (!path_.Empty()) path_.Close();
        } else if (op == "re") {
            if (Has(4)) {
                path_.AddRect(static_cast<float>(Operand(0)), static_cast<float>(Operand(1)), static_cast<float>(Operand(2)),
                              static_cast<float>(Operand(3)));
            }
        } else if (op == "W" || op == "W*") {
            clip_ = true;
            clipRule_ = op == "W" ? R::FillRule::NonZero : R::FillRule::EvenOdd;
        } else if (op == "f" || op == "F" || op == "f*") {
            Paint(true, false, op == "f*" ? R::FillRule::EvenOdd : R::FillRule::NonZero);
        } else if (op == "S") {
            Paint(false, true, R::FillRule::NonZero);
        } else if (op == "B" || op == "B*") {
            Paint(true, true, op == "B*" ? R::FillRule::EvenOdd : R::FillRule::NonZero);
        } else if (op == "n") {
            Paint(false, false, R::FillRule::NonZero);
        } else if (op == "rg") {
            if (Has(3)) s.fill = Rgb(Operand(0), Operand(1), Operand(2));
        } else if (op == "RG") {
            if (Has(3)) s.stroke = Rgb(Operand(0), Operand(1), Operand(2));
        } else if (op == "g") {
            if (Has(1)) s.fill = Rgb(Operand(0), Operand(0), Operand(0));
        } else if (op == "G") {
            if (Has(1)) s.stroke = Rgb(Operand(0), Operand(0), Operand(0));
        } else if (op == "w") {
            if (Has(1)) s.style.width = static_cast<float>(std::max(0.0, Operand(0)));
        } else if (op == "J") {
            if (Has(1)) s.style.cap = Operand(0) == 1 ? R::LineCap::Round : Operand(0) == 2 ? R::LineCap::Square : R::LineCap::Butt;
        } else if (op == "j") {
            if (Has(1)) s.style.join = Operand(0) == 1 ? R::LineJoin::Round : Operand(0) == 2 ? R::LineJoin::Bevel : R::LineJoin::Miter;
        } else if (op == "M") {
            if (Has(1)) s.style.miterLimit = static_cast<float>(std::max(1.0, Operand(0)));
        } else if (op == "d") {
            s.style.dash = dash_;
            s.style.dashPhase = Has(1) ? static_cast<float>(Operand(0)) : 0.0f;
        } else if (op == "gs") {
            const auto found = graphicsStates_.find(name_);
            if (found != graphicsStates_.end()) {
                s.fillAlpha = Unit255(found->second.fill);
                s.strokeAlpha = Unit255(found->second.stroke);
            }
        } else if (op == "sh") {
            Shade();
        } else if (op == "Do") {
            Image();
        } else if (op == "BT") {
            textMatrix_ = R::Matrix();
        } else if (op == "Tf") {
            s.boldFont = name_ == "F2";
            if (Has(1)) s.fontSize = Operand(0);
        } else if (op == "Tm") {
            if (Has(6)) textMatrix_ = R::Matrix{ Operand(0), Operand(1), Operand(2), Operand(3), Operand(4), Operand(5) };
        } else if (op == "Tr") {
            if (Has(1)) s.render = static_cast<int>(Operand(0));
        } else if (op == "Tj") {
            ShowText(text_);
        }
    }

    void Paint(bool fill, bool stroke, R::FillRule rule) {
        const GraphicsState& s = State();
        if (fill) canvas_.FillPath(path_, s.ctm, rule, Solid(s.fill, s.fillAlpha));
        if (stroke) canvas_.StrokePath(path_, s.ctm, s.style, Solid(s.stroke, s.strokeAlpha));
        if (clip_) {
            canvas_.PushClipPath(path_, s.ctm, clipRule_);
            State().clips++;
            clip_ = false;
        }
        path_.Clear();
    }

    // sh: the shading over the whole clip, under the graphics state's fill opacity. A shading is
    // read once for each opacity it is painted with: a form may paint one a million times.
    void Shade() {
        const GraphicsState& s = State();
        std::string key(name_);
        key += static_cast<char>(s.fillAlpha);
        auto cached = gradients_.find(key);
        if (cached == gradients_.end()) {
            const auto found = shadings_.find(name_);
            std::shared_ptr<R::LinearGradient> read = found == shadings_.end() ? nullptr : ReadGradient(found->second);
            if (read != nullptr) read->alpha = s.fillAlpha;
            cached = gradients_.emplace(std::move(key), std::move(read)).first;
        }
        R::Matrix inverse;
        if (cached->second == nullptr || !s.ctm.Invert(inverse)) return;
        const R::RectI clip = canvas_.ClipBounds();
        if (clip.Empty()) return;
        R::Path area;
        const R::PointF corners[4] = { inverse.Apply(R::PointF{ static_cast<float>(clip.x0), static_cast<float>(clip.y0) }),
                                       inverse.Apply(R::PointF{ static_cast<float>(clip.x1), static_cast<float>(clip.y0) }),
                                       inverse.Apply(R::PointF{ static_cast<float>(clip.x1), static_cast<float>(clip.y1) }),
                                       inverse.Apply(R::PointF{ static_cast<float>(clip.x0), static_cast<float>(clip.y1) }) };
        area.MoveTo(corners[0].x, corners[0].y);
        for (int k = 1; k < 4; k++) area.LineTo(corners[k].x, corners[k].y);
        area.Close();
        canvas_.FillPath(area, s.ctm, R::FillRule::NonZero, R::Paint::Gradient(cached->second));
    }

    // Do: the host's image /Im(n) on the unit square, its first row at the top.
    void Image() {
        if (name_.size() < 3 || name_.compare(0, 2, "Im") != 0) return;
        size_t index = 0;
        for (size_t at = 2; at < name_.size(); at++) {
            if (name_[at] < '0' || name_[at] > '9' || index > host_.images.size()) return;
            index = index * 10 + static_cast<size_t>(name_[at] - '0');
        }
        if (index == 0 || index > host_.images.size()) return;
        const GraphicsState& s = State();
        canvas_.DrawImage(host_.images[index - 1], R::Matrix{ 1, 0, 0, -1, 0, 1 }.Multiply(s.ctm), s.fillAlpha, true);
    }

    // Tj: the text's glyphs in the face of its font, stretched to the width the layout measured.
    void ShowText(const std::string& utf8) {
        const GraphicsState& s = State();
        const Face* face = s.boldFont && host_.fonts.bold != nullptr ? host_.fonts.bold.get() : host_.fonts.regular.get();
        if (face == nullptr || utf8.empty() || !(s.fontSize > 0.0) || s.render == 3) return;
        glyphs_.clear();
        double natural = 0;
        for (size_t at = 0; at < utf8.size();) {
            const uint16_t glyph = face->face.GlyphForCodePoint(NextCodePoint(utf8, at));
            glyphs_.push_back(glyph);
            natural += face->face.AdvanceWidth(glyph);
        }
        const double unit = s.fontSize / face->face.UnitsPerEm();
        const double target = host_.TextWidth(utf8, s.fontSize, s.boldFont);
        const double stretch = natural > 0.0 ? std::max(0.25, std::min(4.0, target / (natural * unit))) : 1.0;
        double pen = 0;
        for (const uint16_t glyph : glyphs_) {
            if (++glyphCount_ > kMaxGlyphs) limited_ = true;
            if (limited_ || budget_.Stopped()) return;
            if (R::GlyphOutline(face->face, glyph, outline_) && !outline_.Empty()) {
                const R::Path user = outline_.Transformed(R::Matrix{ unit * stretch, 0, 0, unit, pen, 0 }.Multiply(textMatrix_));
                if (s.render != 1) canvas_.FillPath(user, s.ctm, R::FillRule::NonZero, Solid(s.fill, s.fillAlpha));
                if (s.render == 1 || s.render == 2) canvas_.StrokePath(user, s.ctm, s.style, Solid(s.stroke, s.strokeAlpha));
            }
            pen += face->face.AdvanceWidth(glyph) * unit * stretch;
        }
    }

    const SvgForm& form_;
    RasterHost& host_;
    R::Canvas& canvas_;
    R::WorkBudget& budget_;
    std::unordered_map<std::string_view, Opacity> graphicsStates_;
    std::unordered_map<std::string_view, std::string_view> shadings_;
    std::vector<GraphicsState> states_;
    size_t skipped_ = 0;              // q past kMaxStates, whose Q are passed over
    bool limited_ = false;            // past kMaxGlyphs
    size_t base_ = 0;                 // Has: where the operator's operands start
    // Shadings read once, by name and fill opacity.
    std::unordered_map<std::string, std::shared_ptr<const R::LinearGradient>> gradients_;
    double operands_[kOperands] = {};
    size_t count_ = 0;
    std::string_view name_;
    std::string text_;
    std::vector<float> dash_;
    R::Path path_;
    bool clip_ = false;
    R::FillRule clipRule_ = R::FillRule::NonZero;
    R::Matrix textMatrix_;
    std::vector<uint16_t> glyphs_;
    R::Path outline_;
    uint32_t glyphCount_ = 0;
};

} // namespace

struct FormRasterizer::Impl {
    explicit Impl(const PdfOptions& buildOptions) : options(buildOptions), host(buildOptions, fonts) {}

    // DrawSvg's key of `svg` at `scale`: the faces' files, the scale and the SVG.
    std::string Key(std::string_view svg, double scale) const {
        std::string key;
        key.reserve(svg.size() + 128);
        fonts.AppendIdentity(key);
        key.append(reinterpret_cast<const char*>(&scale), sizeof scale);
        key.append(svg.data(), svg.size());
        return key;
    }

    // A picture drawn before (kept, or drawn ahead) charged to the budgets, where they would allow
    // its drawing; false where they would not.
    bool Charge(const KeptPicture& picture) {
        if (picture.decoded > host.decodeBudget || picture.pixels > pixels) return false;
        host.decodeBudget -= picture.decoded;
        pixels -= picture.pixels;
        return true;
    }

    // `svg` converted and drawn by `self`, this rasterizer, with what that took of its budgets; null
    // where it cannot be. `usable`: whether another build may take it, false where a data: image
    // could not be decoded (with more of the budget left a later build would draw it).
    RAYOMD_COLD std::shared_ptr<const KeptPicture> Make(FormRasterizer& self, std::string_view svg, double scale, bool& usable) {
        const uint64_t decodeLeft = host.decodeBudget;
        const uint64_t pixelsLeft = pixels;
        const size_t refused = host.refusedImages;
        SvgForm form;
        std::string drawn;
        if (!ConvertSvg(svg, self.Host(), form) || !self.Draw(form, scale, drawn)) return nullptr;
        std::shared_ptr<KeptPicture> picture = std::make_shared<KeptPicture>();
        picture->png = std::make_shared<const std::string>(std::move(drawn));
        picture->width = form.width;
        picture->height = form.height;
        picture->pixels = pixelsLeft - pixels;
        picture->decoded = decodeLeft - host.decodeBudget;
        usable = host.refusedImages == refused;
        return picture;
    }

    const PdfOptions& options;
    Fonts fonts;
    bool fontsLoaded = false;
    RasterHost host;
    uint64_t pixels = kMaxBuildPixels;
    std::unique_ptr<Ahead> ahead;   // DrawAhead's pictures
};

// DrawAhead's pictures: drawn in their order on the process's helper threads, each helper with a
// rasterizer of its own (its fonts, its thread's buffers, the budgets of a build of one picture),
// and kept for the process as DrawSvg keeps its own. The build's DrawSvg takes one (Take): one no
// one has taken yet it draws itself; while a helper draws one, it draws the next waiting picture
// for later (as a helper would) or else waits. It charges the build's budgets as with a kept
// picture, so what the build writes depends on none of this.
struct FormRasterizer::Ahead final : public HelperJob {
    Ahead(const PdfOptions& options, double scale, size_t count)
        : options_(options), scale_(scale), items_(new Item[count]), count_(count) {}

    // Before RequestHelpers: picture `index`'s key (DrawSvg's), which ends with its SVG of `svgBytes`.
    void Set(size_t index, std::string key, size_t svgBytes) {
        items_[index].svgAt = key.size() - svgBytes;
        items_[index].key = std::move(key);
    }

    void Work() override {
        FormRasterizer drawer(options_);
        std::unique_lock<std::mutex> lock(lock_);
        for (size_t index = Claim(); index != count_; index = Claim()) {
            lock.unlock();
            Draw(index, drawer);
            lock.lock();
        }
    }

    // The picture of `key` drawn ahead, once it is; null where no one drew it (no one will then) or
    // it could not be drawn.
    RAYOMD_COLD std::shared_ptr<const KeptPicture> Take(std::string_view key) {
        std::unique_lock<std::mutex> lock(lock_);
        Item* const item = Find(key);
        if (item == nullptr) return nullptr;
        if (item->state == kWaiting) {
            item->state = kBuild;
            return nullptr;
        }
        while (item->state == kDrawing) {
            const size_t other = Claim();
            if (other == count_) {
                drawn_.wait(lock, [item] { return item->state != kDrawing; });
                break;
            }
            lock.unlock();
            if (caller_ == nullptr) caller_.reset(new FormRasterizer(options_));
            Draw(other, *caller_);
            lock.lock();
        }
        return std::move(item->picture);
    }

    // No helper takes another picture; returns once those drawing have left.
    void Finish() {
        {
            std::lock_guard<std::mutex> lock(lock_);
            stopped_ = true;
        }
        LeaveHelpers(*this);
    }

private:
    enum State : uint8_t { kWaiting, kDrawing, kDrawn, kBuild };
    struct Item {
        std::string key;
        size_t svgAt = 0;   // where the SVG begins in the key
        State state = kWaiting;
        std::shared_ptr<const KeptPicture> picture;
    };

    // Under lock_: the item of `key`, null for none. The build takes them in their order, so the
    // search starts after the last one found.
    Item* Find(std::string_view key) {
        for (size_t k = 0; k < count_; k++) {
            const size_t at = cursor_ + k < count_ ? cursor_ + k : cursor_ + k - count_;
            if (items_[at].key == key) {
                cursor_ = at + 1 < count_ ? at + 1 : 0;
                return &items_[at];
            }
        }
        return nullptr;
    }

    // Under lock_: the first picture no one has taken, now being drawn; count_ where none is left,
    // the job is finished or the build cancelled.
    size_t Claim() {
        while (next_ < count_ && items_[next_].state != kWaiting) next_++;
        if (next_ == count_ || stopped_ || CancelSet(options_.cancel)) return count_;
        items_[next_].state = kDrawing;
        return next_++;
    }

    // Draws picture `index` (Claim's) with `drawer`, as the first picture of a build, unless a
    // process kept it, and hands it over; one another build may not take (Impl::Make) is the build's
    // to draw.
    RAYOMD_COLD void Draw(size_t index, FormRasterizer& drawer) {
        const Item& item = items_[index];
        std::string digest;
        std::shared_ptr<const KeptPicture> picture = FindKeptPicture(options_, item.key, digest);
        if (picture == nullptr) {
            Impl& d = *drawer.impl_;
            d.pixels = kMaxBuildPixels;
            d.host.decodeBudget = kMaxDecodedPixels;
            bool usable = false;
            picture = d.Make(drawer, std::string_view(item.key).substr(item.svgAt), scale_, usable);
            if (picture != nullptr && usable) KeepDrawnPicture(options_, std::string(item.key), digest, picture);
            else picture = nullptr;
        }
        {
            std::lock_guard<std::mutex> lock(lock_);
            items_[index].picture = std::move(picture);
            items_[index].state = kDrawn;
        }
        drawn_.notify_all();
    }

    const PdfOptions& options_;
    const double scale_;
    const std::unique_ptr<Item[]> items_;   // keys set before the helpers come, then read-only
    const size_t count_;
    std::mutex lock_;
    std::condition_variable drawn_;
    size_t next_ = 0;     // Claim's first item to look at
    size_t cursor_ = 0;   // Find's
    bool stopped_ = false;
    std::unique_ptr<FormRasterizer> caller_;   // the build's thread's drawer for others' pictures
};

FormRasterizer::FormRasterizer(const PdfOptions& options) : impl_(new Impl(options)) {}

FormRasterizer::~FormRasterizer() {
    if (impl_->ahead) impl_->ahead->Finish();
}

SvgHost& FormRasterizer::Host() {
    if (!impl_->fontsLoaded) {
        impl_->fontsLoaded = true;
        impl_->fonts.Load(impl_->options);
    }
    return impl_->host;
}

bool FormRasterizer::Draw(const SvgForm& form, double scale, std::string& png) {
    Impl& i = *impl_;
    Kept& kept = ThreadKept();
    struct Release {   // the form's data: images, let go once it is drawn, and big buffers, whatever happens
        std::vector<R::Image>& images;
        Kept& kept;
        ~Release() {
            std::vector<R::Image>().swap(images);
            kept.canvas.SetBudget(nullptr);
            kept.Trim();
        }
    } release{ i.host.images, kept };
    png.clear();
    if (!(form.width > 0.0) || !(form.height > 0.0) || !(scale > 0.0) || CancelSet(i.options.cancel)) return false;
    scale = std::min({ scale, kMaxPictureSide / form.width, kMaxPictureSide / form.height,
                       ExactMath::Sqrt(static_cast<double>(kMaxPicturePixels) / (form.width * form.height)) });
    const int width = static_cast<int>(std::max(1.0, ExactMath::Ceil(form.width * scale - 1e-6)));
    const int height = static_cast<int>(std::max(1.0, ExactMath::Ceil(form.height * scale - 1e-6)));
    const uint64_t count = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (count > i.pixels) return false;
    i.pixels -= count;
    uint32_t* const pixels = reinterpret_cast<uint32_t*>(kept.pixels.Take(static_cast<size_t>(count) * sizeof(uint32_t)));
    if (!pixels) return false;
    std::memset(pixels, 0, static_cast<size_t>(count) * sizeof(uint32_t));
    R::Canvas& canvas = kept.canvas;
    canvas.SetTarget(R::Surface{ pixels, width, height, width });
    R::WorkBudget budget;
    budget.cancel = i.options.cancel;
    budget.geometry = uint64_t(1) << 22;
    budget.pixels = 64 * count + (uint64_t(1) << 24);
    budget.dashes = uint64_t(1) << 18;
    canvas.SetBudget(&budget);
    Interpreter interpreter(form, i.host, canvas, R::Matrix{ scale, 0, 0, -scale, 0, form.height * scale }, budget);
    g_drawnPictures.fetch_add(1, std::memory_order_relaxed);
    if (!interpreter.Run() || CancelSet(i.options.cancel)) return false;
    return EncodePng(pixels, static_cast<size_t>(width), static_cast<size_t>(height), kept, png);
}

#ifdef RAYOMD_VIEWER
bool FormRasterizer::DrawPixels(const SvgForm& form, int width, int height, R::Image& image) {
    Impl& i = *impl_;
    struct Release {
        std::vector<R::Image>& images;
        ~Release() { std::vector<R::Image>().swap(images); }
    } release{ i.host.images };
    image = R::Image();
    if (!(form.width > 0.0) || !(form.height > 0.0) || width <= 0 || height <= 0 || width > kMaxPictureSide ||
        height > kMaxPictureSide || CancelSet(i.options.cancel)) {
        return false;
    }
    const uint64_t count = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
    if (count > kMaxPicturePixels || count > i.pixels) return false;
    i.pixels -= count;
    image.width = width;
    image.height = height;
    image.pixels.assign(static_cast<size_t>(count), 0);
    Kept& kept = ThreadKept();
    R::Canvas& canvas = kept.canvas;
    canvas.SetTarget(image.AsSurface());
    R::WorkBudget budget;
    budget.cancel = i.options.cancel;
    budget.geometry = uint64_t(1) << 22;
    budget.pixels = 64 * count + (uint64_t(1) << 24);
    budget.dashes = uint64_t(1) << 18;
    canvas.SetBudget(&budget);
    const double scaleX = width / form.width, scaleY = height / form.height;
    Interpreter interpreter(form, i.host, canvas, R::Matrix{ scaleX, 0, 0, -scaleY, 0, static_cast<double>(height) }, budget);
    const bool drawn = interpreter.Run() && !CancelSet(i.options.cancel);
    canvas.SetBudget(nullptr);
    kept.Trim();
    if (!drawn) {
        image = R::Image();
        return false;
    }
    uint32_t alpha = 0xFFFFFFFFu;
    for (const uint32_t pixel : image.pixels) alpha &= pixel;
    image.opaque = alpha >> 24 == 0xFF;
    return true;
}
#endif

RAYOMD_COLD bool FormRasterizer::DrawSvg(std::string_view svg, double scale, std::shared_ptr<const std::string>& png,
                                         double& width, double& height) {
    Impl& i = *impl_;
    Host();
    if (CancelSet(i.options.cancel)) return false;
    std::string key = i.Key(svg, scale);
    std::shared_ptr<const KeptPicture> picture = i.ahead ? i.ahead->Take(key) : nullptr;
    std::string digest;
    if (picture == nullptr) picture = FindKeptPicture(i.options, key, digest);
    // A picture drawn before is taken only where the drawing would have been: within both budgets,
    // which it charges.
    if (picture == nullptr || !i.Charge(*picture)) {
        bool usable = false;
        picture = i.Make(*this, svg, scale, usable);
        if (picture == nullptr) return false;
        if (usable) KeepDrawnPicture(i.options, std::move(key), digest, picture);
    }
    png = picture->png;
    width = picture->width;
    height = picture->height;
    return true;
}

bool FormRasterizer::CanDrawAhead() {
    return UsableCpus() > 1;
}

RAYOMD_COLD void FormRasterizer::DrawAhead(const std::vector<std::string_view>& svgs, double scale) {
    Impl& i = *impl_;
    Host();   // the faces, whose files the keys name
    if (i.ahead) i.ahead->Finish();   // a book's earlier file: drawn or the build's by now
    i.ahead.reset(new Ahead(i.options, scale, svgs.size()));
    for (size_t index = 0; index < svgs.size(); index++) i.ahead->Set(index, i.Key(svgs[index], scale), svgs[index].size());
    const size_t helpers = std::min<size_t>({ kMaxHelpers, UsableCpus() - 1, svgs.size() });
    if (helpers != 0) RequestHelpers(*i.ahead, static_cast<unsigned>(helpers));
}

uint64_t FormRasterizer::DrawnPictures() {
    return g_drawnPictures.load(std::memory_order_relaxed);
}

bool EncodePngPixels(const RayoMd::Raster::Image& image, std::string& png) {
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() < static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return false;
    }
    Kept& kept = ThreadKept();
    const bool written = EncodePng(image.pixels.data(), static_cast<size_t>(image.width),
                                   static_cast<size_t>(image.height), kept, png);
    kept.Trim();
    return written;
}

bool DecodePngPixels(std::string_view png, RayoMd::Raster::Image& image, uint64_t& budget) {
    return DecodePng(png, image, budget);
}

} // namespace TinyPdf::Internal
