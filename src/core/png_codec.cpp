// SPDX-License-Identifier: Apache-2.0
#include "png_codec.h"

#include "image_encoder.h"
#include "inflate.h"
#include "png_filter.h"
#include "../common/crc32.h"
#include "../common/large_room.h"
#include "../common/string_growth.h"
#include "../common/thread_object.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace TinyPdf::Internal {
namespace {

namespace R = RayoMd::Raster;

uint32_t Be32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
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

// A row of straight-alpha R, G, B, A bytes as premultiplied pixels (Premultiply's arithmetic, four pixels a
// step with SSE2); whether all are opaque.
bool PremultiplyRow(const uint8_t* rgba, size_t width, uint32_t* out) {
    size_t x = 0;
    uint8_t alphas = 255;
#if defined(__SSE2__)
    const __m128i zero = _mm_setzero_si128();
    const __m128i alphaLanes = _mm_set1_epi64x(static_cast<long long>(uint64_t(255) << 48));
    const __m128i half = _mm_set1_epi16(128);
    __m128i all = _mm_set1_epi8(-1);
    for (; x + 4 <= width; x += 4) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rgba + 4 * x));
        all = _mm_and_si128(all, v);
        __m128i pixels = v;
        const __m128i alpha = _mm_srli_epi32(v, 24);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(alpha, _mm_set1_epi32(255))) != 0xFFFF) {
            // Each channel times its pixel's alpha, the alpha itself times 255.
            const auto scaled = [&](__m128i two) {
                const __m128i by = _mm_or_si128(_mm_shufflehi_epi16(_mm_shufflelo_epi16(two, 0xFF), 0xFF), alphaLanes);
                const __m128i t = _mm_add_epi16(_mm_mullo_epi16(two, by), half);
                return _mm_srli_epi16(_mm_add_epi16(t, _mm_srli_epi16(t, 8)), 8);
            };
            pixels = _mm_packus_epi16(scaled(_mm_unpacklo_epi8(v, zero)), scaled(_mm_unpackhi_epi8(v, zero)));
        }
        const __m128i greenAlpha = _mm_and_si128(pixels, _mm_set1_epi32(static_cast<int>(0xFF00FF00u)));
        const __m128i red = _mm_slli_epi32(_mm_and_si128(pixels, _mm_set1_epi32(0xFF)), 16);
        const __m128i blue = _mm_and_si128(_mm_srli_epi32(pixels, 16), _mm_set1_epi32(0xFF));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x), _mm_or_si128(greenAlpha, _mm_or_si128(red, blue)));
    }
    if ((_mm_movemask_epi8(_mm_cmpeq_epi8(all, _mm_set1_epi8(-1))) & 0x8888) != 0x8888) alphas = 0;
#endif
    for (; x < width; x++) {
        const uint8_t* const p = rgba + 4 * x;
        out[x] = R::Premultiply(p[0], p[1], p[2], p[3]);
        alphas &= p[3];
    }
    return alphas == 255;
}

// Adds the channels of a row's pixels to those of the squares, 2^shift pixels wide, they lie in.
void AddToSquares(const uint32_t* pixels, size_t width, int shift, uint32_t* sums) {
#if defined(__SSE2__)
    const __m128i zero = _mm_setzero_si128();
    size_t x = 0;
    // Four pixels a step, where they are of one square.
    for (; shift >= 2 && x + 4 <= width; x += 4) {
        const __m128i four = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pixels + x));
        const __m128i two = _mm_add_epi16(_mm_unpacklo_epi8(four, zero), _mm_unpackhi_epi8(four, zero));
        const __m128i channels = _mm_add_epi32(_mm_unpacklo_epi16(two, zero), _mm_unpackhi_epi16(two, zero));
        __m128i* const sum = reinterpret_cast<__m128i*>(sums + (x >> shift) * 4);
        _mm_storeu_si128(sum, _mm_add_epi32(_mm_loadu_si128(sum), channels));
    }
    for (; x < width; x++) {
        __m128i* const sum = reinterpret_cast<__m128i*>(sums + (x >> shift) * 4);
        const __m128i channels = _mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(static_cast<int>(pixels[x])), zero), zero);
        _mm_storeu_si128(sum, _mm_add_epi32(_mm_loadu_si128(sum), channels));
    }
#else
    for (size_t x = 0; x < width; x++) {
        for (int channel = 0; channel < 4; channel++) sums[(x >> shift) * 4 + channel] += pixels[x] >> (8 * channel) & 0xFF;
    }
#endif
}

// From this many pixels a picture's rows are deflated by helper threads while this one filters
// them, as the PDF's re-encoded PNGs are (tiny_pdf.cpp's kImageThreadPixels).
constexpr size_t kThreadPixels = size_t(1) << 18;

} // namespace

void AppendBe32(std::string& out, uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>(value >> shift & 0xFF);
}

void AppendPngChunk(std::string& png, const char* type, std::string_view data) {
    AppendBe32(png, static_cast<uint32_t>(data.size()));
    const size_t start = png.size();
    png.append(type, 4);
    png.append(data);
    AppendBe32(png, RayoMd::Crc32(reinterpret_cast<const uint8_t*>(png.data()) + start, png.size() - start));
}

void StartPng(std::string& png, size_t width, size_t height, char colorType, int dpi) {
    png.append("\x89PNG\r\n\x1A\n", 8);
    std::string chunk;
    AppendBe32(chunk, static_cast<uint32_t>(width));
    AppendBe32(chunk, static_cast<uint32_t>(height));
    chunk += '\x08';
    chunk += colorType;
    chunk.append(3, '\0');
    AppendPngChunk(png, "IHDR", chunk);
    if (dpi == 0) return;
    chunk.clear();
    const uint32_t perMetre = static_cast<uint32_t>((static_cast<uint64_t>(dpi) * 10000 + 127) / 254);
    AppendBe32(chunk, perMetre);
    AppendBe32(chunk, perMetre);
    chunk += '\x01';
    AppendPngChunk(png, "pHYs", chunk);
}

Region::~Region() {
    std::free(data_);
}

uint8_t* Region::Take(size_t bytes) {
    if (bytes <= capacity_) return data_;
    Release();
    data_ = static_cast<uint8_t*>(RayoMd::Memory::LargeRoom(bytes, capacity_));
    return data_;
}

void Region::Release() {
    std::free(data_);
    data_ = nullptr;
    capacity_ = 0;
}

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
bool EncodePng(const uint32_t* pixels, size_t width, size_t height, PngRows& rows, std::string& png) {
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
    std::vector<uint8_t>& row = rows.row;
    std::vector<uint8_t>& up = rows.up;
    row.resize(rowBytes);
    up.assign(rowBytes, 0);
    rows.spill.resize(lineBytes);
    bool upClear = true;   // the row above, as PNG bytes, is zeros
    for (size_t y = 0; y < height; y++) {
        const uint32_t* source = pixels + y * width;
        uint8_t* const reserved = encoder.Reserve(0, lineBytes);   // null where the line spans two segments
        uint8_t* const line = reserved ? reserved : rows.spill.data();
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
    png.clear();
    StartPng(png, width, height, opaque ? '\x02' : '\x06');
    AppendPngChunk(png, "IDAT", stream);
    AppendPngChunk(png, "IEND", std::string_view());
    return true;
}

bool ReadPngParts(std::string_view png, PngParts& parts) {
    const auto* const data = reinterpret_cast<const uint8_t*>(png.data());
    if (png.size() < 8 || std::memcmp(data, "\x89PNG\r\n\x1A\n", 8) != 0) return false;
    bool header = false;
    size_t pieces = 0;
    for (size_t at = 8; at + 12 <= png.size();) {
        const uint32_t length = Be32(data + at);
        if (length > png.size() - at - 12) return false;
        const std::string_view type = png.substr(at + 4, 4), body = png.substr(at + 8, length);
        if (type == "IHDR" && length == 13) {
            const uint8_t* const fields = data + at + 8;
            parts.width = Be32(fields);
            parts.height = Be32(fields + 4);
            parts.depth = fields[8];
            parts.color = fields[9];
            if (fields[10] != 0 || fields[11] != 0) return false;
            parts.interlaced = fields[12] != 0;
            header = true;
        } else if (type == "PLTE") {
            parts.palette = body;
        } else if (type == "tRNS") {
            parts.transparency = body;
        } else if (type == "IDAT") {
            if (pieces == 1) parts.joined = parts.rows;
            if (pieces++ != 0) parts.joined += body;
            parts.rows = pieces == 1 ? body : std::string_view(parts.joined);
        } else if (type == "IEND") {
            break;
        }
        at += 12 + static_cast<size_t>(length);
    }
    return header;
}

namespace {

constexpr size_t kChannels[7] = { 1, 0, 3, 1, 2, 0, 4 };     // of a colour type, 0 for none

size_t PaletteSize(const PngParts& parts) { return std::min<size_t>(256, parts.palette.size() / 3); }

// Whether the picture is of a kind that is read, its sides at most `side`; its pixels are taken from `budget`.
bool TakesPixels(const PngParts& parts, double side, uint64_t& budget) {
    if (parts.interlaced || parts.color > 6 || kChannels[parts.color] == 0 || parts.width == 0 || parts.height == 0 ||
        parts.width > side || parts.height > side) {
        return false;
    }
    const int depth = parts.depth, color = parts.color;
    const bool lowDepth = depth == 1 || depth == 2 || depth == 4;
    if (!(depth == 8 || (depth == 16 && color != 3) || (lowDepth && (color == 0 || color == 3)))) return false;
    if (color == 3 && PaletteSize(parts) == 0) return false;
    const uint64_t pixels = static_cast<uint64_t>(parts.width) * parts.height;
    if (pixels > budget) return false;
    budget -= pixels;
    return true;
}

} // namespace

bool ReadPngIndexes(const PngParts& png, std::string& indexes, uint64_t& budget) {
    if (!TakesPixels(png, kMaxPictureSide, budget)) return false;
    const size_t width = png.width, height = png.height;
    RayoMd::Inflate::ZlibReader reader;
    if (!reader.Start(reinterpret_cast<const uint8_t*>(png.rows.data()), png.rows.size(), (width + 1) * height, width + 1)) return false;
    ResizeForOverwrite(indexes, width * height);
    uint8_t* const pixels = reinterpret_cast<uint8_t*>(&indexes[0]);
    const std::vector<uint8_t> none(width, 0);
    for (size_t y = 0; y < height; y++) {
        const uint8_t* const raw = reader.Take(width + 1);
        uint8_t* const row = pixels + y * width;
        if (raw == nullptr || !UnfilterPngRow(raw[0], raw + 1, y == 0 ? none.data() : row - width, width, 1, row)) return false;
    }
    unsigned most = 0;
    size_t at = 0;
#if defined(__SSE2__)
    __m128i all = _mm_setzero_si128();
    for (; at + 16 <= indexes.size(); at += 16) all = _mm_max_epu8(all, _mm_loadu_si128(reinterpret_cast<const __m128i*>(pixels + at)));
    alignas(16) uint8_t lanes[16];
    _mm_store_si128(reinterpret_cast<__m128i*>(lanes), all);
    for (const uint8_t lane : lanes) most = std::max<unsigned>(most, lane);
#endif
    for (; at < indexes.size(); at++) most = std::max<unsigned>(most, pixels[at]);
    return most < PaletteSize(png);
}

void PngOpacity(const PngParts& png, std::string_view indexes, std::string& opacity) {
    uint8_t of[256];
    std::memset(of, 255, sizeof(of));
    png.transparency.copy(reinterpret_cast<char*>(of), sizeof(of));
    ResizeForOverwrite(opacity, indexes.size());
    const uint8_t* const from = reinterpret_cast<const uint8_t*>(indexes.data());
    uint8_t* const to = reinterpret_cast<uint8_t*>(&opacity[0]);
    size_t at = 0;
#if defined(__SSE2__)
    // Sixteen a step: a third of an emoji is of one clear colour.
    const uint8_t* const none = static_cast<const uint8_t*>(std::memchr(of, 0, sizeof(of)));
    const __m128i clear = _mm_set1_epi8(static_cast<char>(none != nullptr ? none - of : 0));
    for (; at + 16 <= indexes.size(); at += 16) {
        const __m128i sixteen = _mm_loadu_si128(reinterpret_cast<const __m128i*>(from + at));
        if (none != nullptr && _mm_movemask_epi8(_mm_cmpeq_epi8(sixteen, clear)) == 0xFFFF) {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(to + at), _mm_setzero_si128());
            continue;
        }
        for (size_t next = at; next < at + 16; next += 4) {
            to[next] = of[from[next]];
            to[next + 1] = of[from[next + 1]];
            to[next + 2] = of[from[next + 2]];
            to[next + 3] = of[from[next + 3]];
        }
    }
#endif
    for (; at < indexes.size(); at++) to[at] = of[from[at]];
}

bool DecodePng(std::string_view bytes, R::Image& image, uint64_t& budget, int shift, bool page, const std::string* indexes) {
    PngParts parts;
    if (!ReadPngParts(bytes, parts) || !TakesPixels(parts, page ? kMaxPageImageSide : kMaxPictureSide, budget)) return false;
    const uint32_t width = parts.width, height = parts.height;
    const int depth = parts.depth, color = parts.color;
    const auto part = [](std::string_view of, size_t at) { return static_cast<uint8_t>(of[at]); };
    // The colour that stands for a clear pixel, where there is one.
    const size_t samples = color == 0 ? 1 : 3;
    const bool key = (color == 0 || color == 2) && parts.transparency.size() >= 2 * samples;
    uint32_t keys[3] = {};
    for (size_t index = 0; key && index < samples; index++) {
        keys[index] = static_cast<uint32_t>(part(parts.transparency, 2 * index) << 8 | part(parts.transparency, 2 * index + 1));
    }
    // A palette's colours as pixels; an index past them is the last one's.
    const size_t paletteSize = PaletteSize(parts);
    uint32_t colors[256];
    for (size_t index = 0; color == 3 && index < 256; index++) {
        const size_t at = std::min(index, paletteSize - 1);
        const uint8_t alpha = at < parts.transparency.size() ? part(parts.transparency, at) : uint8_t(255);
        colors[index] = R::Premultiply(part(parts.palette, at * 3), part(parts.palette, at * 3 + 1), part(parts.palette, at * 3 + 2), alpha);
    }
    const size_t channels = kChannels[color];
    const size_t bits = channels * static_cast<size_t>(depth);
    const size_t rowBytes = (static_cast<size_t>(width) * bits + 7) / 8;
    const size_t bpp = std::max<size_t>(1, bits / 8);
    RayoMd::Inflate::ZlibReader reader;
    if (indexes == nullptr &&
        !reader.Start(reinterpret_cast<const uint8_t*>(parts.rows.data()), parts.rows.size(), (rowBytes + 1) * height, rowBytes + 1)) {
        return false;
    }
    const uint32_t square = 1u << shift;   // pixels a side of a reduced one
    image.width = static_cast<int>((width + square - 1) >> shift);
    image.height = static_cast<int>((height + square - 1) >> shift);
    image.pixels.resize(static_cast<size_t>(image.width) * static_cast<size_t>(image.height));
    image.opaque = true;
    std::vector<uint8_t> row(indexes == nullptr ? rowBytes : 0), up(row.size(), 0);
    // The row being reduced, and the sums of its squares' channels.
    std::vector<uint32_t> full(shift > 0 ? width : 0), sums(shift > 0 ? static_cast<size_t>(image.width) * 4 : 0);
    const uint32_t maxLow = (1u << depth) - 1;
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t* bytesOfRow = row.data();
        if (indexes != nullptr) {
            bytesOfRow = reinterpret_cast<const uint8_t*>(indexes->data()) + static_cast<size_t>(y) * width;
        } else {
            const uint8_t* const raw = reader.Take(rowBytes + 1);
            if (raw == nullptr || !UnfilterPngRow(raw[0], raw + 1, up.data(), rowBytes, bpp, row.data())) return false;
        }
        const auto sample = [&](size_t index) -> uint32_t {
            if (depth == 8) return row[index];
            if (depth == 16) return static_cast<uint32_t>(row[2 * index] << 8 | row[2 * index + 1]);
            const size_t bit = index * static_cast<size_t>(depth);
            return static_cast<uint32_t>(row[bit >> 3] >> (8 - depth - static_cast<int>(bit & 7))) & maxLow;
        };
        const auto eight = [&](uint32_t value) -> uint8_t {
            if (depth == 16) return static_cast<uint8_t>(value >> 8);
            if (depth == 8) return static_cast<uint8_t>(value);
            return static_cast<uint8_t>(value * 255 / maxLow);
        };
        uint32_t* const out = shift > 0 ? full.data() : image.pixels.data() + static_cast<size_t>(y) * width;
        const bool plain = color == 3 || (depth == 8 && (color == 6 || (color == 2 && !key)));
        if (color == 3) {
            uint32_t most = 0, all = 0xFFFFFFFFu;
            for (size_t x = 0; x < width; x++) {
                const uint32_t index = depth == 8 ? bytesOfRow[x] : sample(x);
                most = std::max(most, index);
                all &= out[x] = colors[index];
            }
            if (most >= paletteSize && !page) return false;
            image.opaque &= all >> 24 == 255;
        } else if (plain && color == 6) {
            image.opaque &= PremultiplyRow(row.data(), width, out);
        } else if (plain) {
            for (size_t x = 0; x < width; x++) out[x] = R::PackArgb(255, row[3 * x], row[3 * x + 1], row[3 * x + 2]);
        }
        for (size_t x = 0; !plain && x < width; x++) {
            uint8_t r = 0, g = 0, b = 0, a = 255;
            if (color == 0 || color == 4) {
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
        if (shift == 0) continue;
        AddToSquares(full.data(), width, shift, sums.data());
        const uint32_t line = y >> shift;
        if (y + 1 != height && (y + 1) >> shift == line) continue;
        const uint32_t rows = y + 1 - (line << shift);
        uint32_t* const means = image.pixels.data() + static_cast<size_t>(line) * static_cast<size_t>(image.width);
        uint32_t x = 0;
#if defined(__SSE2__)
        // A whole square has a power of two of pixels, so its mean is a shift.
        const __m128i half = _mm_set1_epi32(1 << (2 * shift - 1)), by = _mm_cvtsi32_si128(2 * shift);
        for (; rows == square && x < width >> shift; x++) {
            const __m128i sum = _mm_loadu_si128(reinterpret_cast<const __m128i*>(&sums[x * 4]));
            const __m128i mean = _mm_srl_epi32(_mm_add_epi32(sum, half), by), words = _mm_packs_epi32(mean, mean);
            means[x] = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(words, words)));
        }
#endif
        for (; x < static_cast<uint32_t>(image.width); x++) {
            const uint32_t count = rows * std::min(square, width - (x << shift));
            uint32_t pixel = 0;
            for (int channel = 0; channel < 4; channel++) pixel |= (sums[x * 4 + channel] + count / 2) / count << (8 * channel);
            means[x] = pixel;
        }
        std::fill(sums.begin(), sums.end(), 0u);
    }
    return true;
}

} // namespace TinyPdf::Internal
