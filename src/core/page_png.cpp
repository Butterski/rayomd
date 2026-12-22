// SPDX-License-Identifier: Apache-2.0
#include "page_png.h"

#include "flate.h"
#include "png_codec.h"
#include "png_filter.h"
#include "../common/cpu_features.h"
#include "../common/crc32.h"
#include "../common/thread_object.h"

#include <algorithm>
#include <cstring>
#include <vector>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#if defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
#include <tmmintrin.h>
#define RAYOMD_PNG_SSSE3 1
#endif

namespace TinyPdf::Internal {
namespace {

// The first of the pixels [x, end) in which rows `a` and `b` differ, `end` for none.
size_t FirstDifference(const uint32_t* a, const uint32_t* b, size_t x, size_t end) {
#if defined(__SSE2__)
    for (; x + 8 <= end; x += 8) {
        const auto same = [&](size_t at) {
            return _mm_cmpeq_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a + x + at)),
                                   _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + x + at)));
        };
        if (_mm_movemask_epi8(_mm_and_si128(same(0), same(4))) != 0xFFFF) break;
    }
#endif
    while (x < end && a[x] == b[x]) x++;
    return x;
}

// One past the last of the pixels below `x` in which they differ; they do in pixel `first`.
size_t LastDifference(const uint32_t* a, const uint32_t* b, size_t first, size_t x) {
#if defined(__SSE2__)
    for (; x >= first + 8; x -= 8) {
        const auto same = [&](size_t at) {
            return _mm_cmpeq_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a + x - at)),
                                   _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + x - at)));
        };
        if (_mm_movemask_epi8(_mm_and_si128(same(4), same(8))) != 0xFFFF) break;
    }
#endif
    while (a[x - 1] == b[x - 1]) x--;
    return x;
}

#if RAYOMD_PNG_SSSE3
// The R, G and B bytes of pixels, four a step of 16 written bytes, while two more follow; the pixels done.
__attribute__((target("ssse3"))) size_t PackRgbSteps(const uint32_t* source, size_t count, uint8_t* out) {
    const __m128i order = _mm_setr_epi8(2, 1, 0, 6, 5, 4, 10, 9, 8, 14, 13, 12, -1, -1, -1, -1);
    size_t x = 0;
    for (; x + 6 <= count; x += 4) {
        const __m128i four = _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + x));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 3 * x), _mm_shuffle_epi8(four, order));
    }
    return x;
}
#endif

void PackRgb(const uint32_t* source, size_t count, uint8_t* out) {
    size_t x = 0;
#if RAYOMD_PNG_SSSE3
    static const bool ssse3 = RayoMd::Cpu::HasSsse3();
    if (ssse3) x = PackRgbSteps(source, count, out);
#endif
    for (; x < count; x++) {
        out[3 * x] = static_cast<uint8_t>(source[x] >> 16);
        out[3 * x + 1] = static_cast<uint8_t>(source[x] >> 8);
        out[3 * x + 2] = static_cast<uint8_t>(source[x]);
    }
}

void PackGrey(const uint32_t* source, size_t count, uint8_t* out) {
    size_t x = 0;
#if defined(__SSE2__)
    const __m128i low = _mm_set1_epi32(0xFF);
    for (; x + 16 <= count; x += 16) {
        const auto four = [&](size_t at) { return _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(source + x + at)), low); };
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x),
                         _mm_packus_epi16(_mm_packs_epi32(four(0), four(4)), _mm_packs_epi32(four(8), four(12))));
    }
#endif
    for (; x < count; x++) out[x] = static_cast<uint8_t>(source[x]);
}

// What a thread keeps from page to page.
struct PageRows {
    RayoMd::Flate::Scratch scratch;
    std::vector<uint32_t> residuals;   // of the row being filtered, a pixel's channels as its own
};

PageRows& ThreadRows() {
    RAYOMD_THREAD_OBJECT(PageRows, rows);
    return rows;
}

} // namespace

bool AllGrey(const uint32_t* pixels, size_t count) {
    size_t k = 0;
#if defined(__SSE2__)
    const __m128i color = _mm_set1_epi32(0x00FFFF00);   // each byte and the one below it
    for (; k + 4 <= count; k += 4) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(pixels + k));
        const __m128i differs = _mm_and_si128(_mm_xor_si128(v, _mm_slli_epi32(v, 8)), color);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(differs, _mm_setzero_si128())) != 0xFFFF) return false;
    }
#endif
    for (; k < count; k++) {
        if (((pixels[k] ^ pixels[k] << 8) & 0x00FFFF00) != 0) return false;
    }
    return true;
}

struct PagePngEncoder::Impl {
    Impl(size_t columns, size_t bytes, std::string& file)
        : width(columns), bpp(bytes), png(file), start(file.size()), kept(ThreadRows()),
          stream(kept.scratch, (png.append("\0\0\0\0IDAT", 8), png), static_cast<unsigned>(bytes)) {
        kept.residuals.resize(width);
    }

    // The pixels [from, to) of a row under `filter`, what lies outside them being zeros under it.
    void Write(const uint32_t* row, const uint32_t* up, size_t from, size_t to, int filter) {
        uint32_t* const residuals = kept.residuals.data();
        // With the pixel before them, their left neighbour, whose own residual is not written.
        const size_t left = from > 0 ? 1 : 0;
        FilterPngRow(filter, reinterpret_cast<const uint8_t*>(row + from - left), reinterpret_cast<const uint8_t*>(up + from - left),
                     (to - from + left) * 4, 4, reinterpret_cast<uint8_t*>(residuals));
        stream.Byte(static_cast<uint8_t>(filter));
        stream.Zeros(from * bpp);
        uint8_t* const room = stream.Room((to - from) * bpp);
        if (bpp == 1) PackGrey(residuals + left, to - from, room);
        else PackRgb(residuals + left, to - from, room);
        stream.Take((to - from) * bpp);
        stream.Zeros((width - to) * bpp);
    }
    void Row(const uint32_t* row, const RayoMd::Raster::RowSpan& drawn) {
        // Where the row may differ from the one above: what is drawn on either.
        RayoMd::Raster::RowSpan span = drawn;
        if (!above.Empty()) span.Add(above.x0, above.x1);
        above = drawn;
        const uint32_t* const up = row - width;
        size_t from = 0, to = 0;
        if (!span.Empty()) {
            to = static_cast<size_t>(span.x1);
            from = FirstDifference(row, up, static_cast<size_t>(span.x0), to);
        }
        if (from == to) {
            repeated++;
            return;
        }
        PutRepeated();
        // The pixel after the last has a left neighbour that differs, which Paeth sees.
        to = std::min(width, LastDifference(row, up, from, to) + 1);
        const size_t left = from > 0 ? 1 : 0;
        const int filter = ChooseUpOrPaeth(reinterpret_cast<const uint8_t*>(row + from - left), reinterpret_cast<const uint8_t*>(up + from - left),
                                           (to - from + left) * 4, 4);
        Write(row, up, from, to, filter);
    }
    void PutRepeated() {
        if (repeated > 0) stream.Rows(repeated, 2, width * bpp);
        repeated = 0;
    }

    const size_t width;
    const size_t bpp;
    std::string& png;
    const size_t start;   // of the IDAT chunk, whose length its end tells
    PageRows& kept;
    RayoMd::Flate::SparseDeflater stream;
    RayoMd::Raster::RowSpan above;   // the last row's
    bool first = true;
    size_t repeated = 0;
};

PagePngEncoder::PagePngEncoder(size_t width, size_t height, bool grey, int dpi, std::string& png) {
    png.clear();
    StartPng(png, width, height, grey ? '\0' : '\x02', dpi);
    impl_.reset(new Impl(width, grey ? 1 : 3, png));
}

PagePngEncoder::~PagePngEncoder() = default;

void PagePngEncoder::Encode(const uint32_t* rows, size_t count, const RayoMd::Raster::RowSpan* drawn) {
    Impl& i = *impl_;
    for (size_t y = 0; y < count; y++) {
        const uint32_t* const row = rows + y * i.width;
        if (!i.first) {
            i.Row(row, drawn[y]);
            continue;
        }
        i.Write(row, row, 0, i.width, 1);   // Sub: the first row has none above it
        i.above = drawn[y];
        i.first = false;
    }
}

void PagePngEncoder::Finish() {
    Impl& i = *impl_;
    std::string& png = i.png;
    i.PutRepeated();
    i.stream.Finish();
    const size_t size = png.size() - i.start - 8;
    for (size_t k = 0; k < 4; k++) png[i.start + k] = static_cast<char>(size >> (24 - 8 * k) & 0xFF);
    AppendBe32(png, RayoMd::Crc32(reinterpret_cast<const uint8_t*>(png.data()) + i.start + 4, size + 4));
    AppendPngChunk(png, "IEND", std::string_view());
}

void EncodePagePng(const uint32_t* pixels, size_t width, size_t height, const RayoMd::Raster::RowSpan* drawn, uint32_t background,
                   int dpi, std::string& png) {
    bool grey = AllGrey(&background, 1);
    for (size_t y = 0; y < height && grey; y++) {
        if (!drawn[y].Empty()) grey = AllGrey(pixels + y * width + drawn[y].x0, static_cast<size_t>(drawn[y].x1 - drawn[y].x0));
    }
    PagePngEncoder encoder(width, height, grey, dpi, png);
    encoder.Encode(pixels, height, drawn);
    encoder.Finish();
}

} // namespace TinyPdf::Internal
