// SPDX-License-Identifier: Apache-2.0

#include "rayomd/tiny_pdf.h"
#include "access_policy.h"
#include "flate.h"
#include "export_options.h"
#include "front_matter.h"
#include "anchors.h"
#include "image_source.h"
#include "export_pieces.h"
#include "rayomd_pdf_source.h"
#include "inline_markdown.h"
#include "../common/file_io.h"
#include "../common/profiling.h"
#include "../common/exact_math.h"
#include "../common/text_utils.h"
#include "../common/compiler.h"
#include "../common/thread_object.h"
#include "../common/string_growth.h"
#include "book.h"
#include "build_session.h"
#include "cff.h"
#include "image_cache.h"
#include "photo_fit.h"
#include "image_encoder.h"
#include "image_info.h"
#include "inflate.h"
#include "contents.h"
#include "crossref.h"
#include "dialect.h"
#include "embeds.h"
#include "emoji.h"
#include "emoji_fonts.h"
#include "diagram_cache.h"
#include "mermaid.h"
#include "markdown_parser.h"
#include "highlight.h"
#include "long_page.h"
#include "math_layout.h"
#include "math_plain.h"
#include "page_notes.h"
#include "page_numbers.h"
#include "page_scene.h"
#include "file_identifier.h"
#include "pdf_page.h"
#include "pdf_page_row.h"
#include "pdfa.h"
#include "png_filter.h"
#include "print_colors.h"
#include "right_text.h"
#include "font_families.h"
#include "slides.h"
#include "shared_url.h"
#include "svg.h"
#include "table_columns.h"
#include "tagged.h"
#include "text_way.h"
#include "theme.h"
#include "vault.h"
#include "word_bounds.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <wincodec.h>
#include <sys/stat.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <array>
#include <charconv>
#include <chrono>
#include <climits>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <new>
#include <mutex>
#include <thread>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef RAYOMD_USE_CURL
#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif
#include <curl/curl.h>
#endif

#ifndef RAYOMD_VERSION
#define RAYOMD_VERSION "0.0.0"
#endif

// Every PDF's Producer names the version that made it (#42), as Ghostscript's and pdfcpu's do.
// Builds without a version, the core tests among them, say 0.0.0: their golden digests hold from
// release to release.
constexpr const char* kStandardProducer = "RayoMD Native Standard PDF " RAYOMD_VERSION;
constexpr const char* kUnicodeProducer = "RayoMD Native Tiny PDF " RAYOMD_VERSION;

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_IX86)
#include <emmintrin.h>
#define FAST_MD_SSE2 1
#endif

namespace TinyPdf {

// ForEachCodepoint sits on the per-glyph path of every Unicode document (text widths).
// Keep it inlined into its callers whatever else comes to call them.
// This file reaches GCC's inline-unit-growth limit at -O3, so which calls get inlined
// shifts with any change to it; hot helpers and lambdas say so explicitly.
// Rare paths (words wider than a line, table rows taller than a page, font discovery) are
// out of line and optimised for size, so they stay away from the hot text path.
// RAYOMD_SHARED keeps one copy of a sizeable helper that several block types call, instead
// of one inlined into each or a clone for the constant arguments of one caller.

using CidList = std::vector<uint16_t>;

static bool IsAllAscii(std::string_view str) {
    const char* at = str.data();
    size_t left = str.size();
    for (; left >= 8; at += 8, left -= 8) {
        uint64_t chunk;
        memcpy(&chunk, at, 8);
        if (chunk & 0x8080808080808080ull) return false;
    }
    for (; left > 0; at++, left--) {
        if ((unsigned char)*at >= 128) return false;
    }
    return true;
}

#if FAST_MD_SSE2
// Widens 16 ASCII bytes to code units at `to`.
static RAYOMD_HOT_INLINE void WidenAscii16(wchar_t* to, __m128i chunk) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i low = _mm_unpacklo_epi8(chunk, zero);
    const __m128i high = _mm_unpackhi_epi8(chunk, zero);
    __m128i* const units = reinterpret_cast<__m128i*>(to);
    if constexpr (sizeof(wchar_t) == 4) {
        _mm_storeu_si128(units, _mm_unpacklo_epi16(low, zero));
        _mm_storeu_si128(units + 1, _mm_unpackhi_epi16(low, zero));
        _mm_storeu_si128(units + 2, _mm_unpacklo_epi16(high, zero));
        _mm_storeu_si128(units + 3, _mm_unpackhi_epi16(high, zero));
    } else {
        _mm_storeu_si128(units, low);
        _mm_storeu_si128(units + 1, high);
    }
}
#endif

#ifndef _WIN32
// Writes the UTF-16 code units of `str` at `out`, which has room for one per byte, and returns
// the end. A sequence that is not UTF-8 becomes U+FFFD, as MultiByteToWideChar makes it on
// Windows; std::wstring_convert threw, which ended the process. ASCII runs go 16 bytes a step
// in SSE2, two-byte sequences are decoded in place, the rest by DecodeUtf8.
static RAYOMD_NOINLINE wchar_t* WriteUtf8Units(wchar_t* out, std::string_view str) {
    const unsigned char* const bytes = reinterpret_cast<const unsigned char*>(str.data());
    const size_t n = str.size();
    size_t at = 0;
    while (at < n) {
#if FAST_MD_SSE2
        // All 16 bytes are widened, `out` moves past the ASCII ones only: one unit a byte at
        // most went before, so `out` has the room `at` has.
        while (at + 16 <= n) {
            const __m128i chunk = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes + at));
            const unsigned mask = (unsigned)_mm_movemask_epi8(chunk);
            WidenAscii16(out, chunk);
            const unsigned ascii = mask == 0 ? 16u : (unsigned)__builtin_ctz(mask);
            out += ascii;
            at += ascii;
            if (mask != 0) break;
        }
#endif
        while (at < n && bytes[at] < 0x80) *out++ = (wchar_t)bytes[at++];
        while (at < n && bytes[at] >= 0x80) {
            const unsigned lead = bytes[at];
            if (lead >= 0xC2 && lead <= 0xDF && at + 1 < n && (bytes[at + 1] & 0xC0) == 0x80) {
                *out++ = (wchar_t)(((lead & 0x1Fu) << 6) | (bytes[at + 1] & 0x3Fu));
                at += 2;
                continue;
            }
            uint32_t codePoint = 0;
            size_t length = 0;
            if (!RayoMd::Text::DecodeUtf8(str, at, codePoint, length)) {
                *out++ = (wchar_t)0xFFFD;
                at++;
                continue;
            }
            at += length;
            if (codePoint >= 0x10000) {
                codePoint -= 0x10000;
                *out++ = (wchar_t)(0xD800 + (codePoint >> 10));
                *out++ = (wchar_t)(0xDC00 + (codePoint & 0x3FF));
            } else {
                *out++ = (wchar_t)codePoint;
            }
        }
    }
    return out;
}
#endif

static std::wstring Utf8ToWideFallback(std::string_view str) {
    if (str.empty()) return L"";
    // UTF-16 never needs more code units than UTF-8 needs bytes.
    std::wstring wstr(str.size(), 0);
#ifdef _WIN32
    int len = MultiByteToWideChar(CP_UTF8, 0, str.data(), (int)str.size(), &wstr[0], (int)wstr.size());
    if (len <= 0) return L"";
    wstr.resize((size_t)len);
#else
    wstr.resize((size_t)(WriteUtf8Units(&wstr[0], str) - wstr.data()));
#endif
    return wstr;
}

static std::wstring Utf8ToWide(std::string_view str) {
    if (str.empty()) return L"";
    // ASCII, the usual case for a span or a table cell, needs no decoder.
    if (IsAllAscii(str)) return std::wstring(str.begin(), str.end());
    return Utf8ToWideFallback(str);
}

// Writes Utf8ToWide(str) at `out`, which has room for one code unit per byte, and returns the end.
// ASCII, the usual case for a span or a table cell, needs no decoder: its bytes are tested and
// widened in one pass, 16 a step in SSE2 (the last step widens the text's last 16 bytes again).
// Text with a byte from 0x80 is decoded from the first 16-byte step that holds one; on Windows
// from its start. Out of line: one copy for its callers.
static RAYOMD_NOINLINE wchar_t* WriteUtf8Wide(wchar_t* out, std::string_view str) {
    const char* const bytes = str.data();
    const size_t n = str.size();
#if FAST_MD_SSE2
    if (n >= 16) {
        size_t at = 0;
        bool ascii = true;
        for (; at + 16 <= n; at += 16) {
            const __m128i chunk = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes + at));
            if (_mm_movemask_epi8(chunk) != 0) {
                ascii = false;
                break;
            }
            WidenAscii16(out + at, chunk);
        }
        if (ascii && at < n) {
            const __m128i chunk = _mm_loadu_si128(reinterpret_cast<const __m128i*>(bytes + n - 16));
            ascii = _mm_movemask_epi8(chunk) == 0;
            if (ascii) WidenAscii16(out + n - 16, chunk);
            else at = n - 16;
        }
        if (ascii) return out + n;
#if !defined(_WIN32)
        // Everything before `at` is ASCII and widened already.
        return WriteUtf8Units(out + at, str.substr(at));
#endif
    } else if (IsAllAscii(str)) {
        for (size_t at = 0; at < n; at++) out[at] = (wchar_t)(unsigned char)bytes[at];
        return out + n;
    }
#else
    if (IsAllAscii(str)) {
        for (const char ch : str) *out++ = (wchar_t)(unsigned char)ch;
        return out;
    }
#endif
#if defined(_WIN32)
    const int len = MultiByteToWideChar(CP_UTF8, 0, str.data(), (int)str.size(), out, (int)str.size());
    return out + (len > 0 ? len : 0);
#else
    return WriteUtf8Units(out, str);
#endif
}

// Makes `out` Utf8ToWide(str) without clearing it first: resizing fills only what it grows by.
static void AssignUtf8ToWide(std::wstring& out, std::string_view str) {
    out.resize(str.size());
    out.resize((size_t)(WriteUtf8Wide(&out[0], str) - out.data()));
}

static thread_local int g_lastError = 0;

int GetLastError() {
    return g_lastError;
}

// PdfOptions::cancel of the build running on this thread, while BuildPdf or BuildBookPdf runs
// (CancelScope): the loops that can run long read it where they have no options at hand.
static thread_local const std::atomic<bool>* g_cancel = nullptr;

// Whether the caller abandoned the build running on this thread: a load and a test while nothing
// can cancel it. Relaxed: no data travels with the flag, and the build only stops sooner or later.
// Out of line: inlined at its two dozen call sites, it moved GCC's inlining of hot calls
// (NeedsInlineParse, DrawStrokeRect; +0.54 % instructions on README.md, +0.41 % on notes.md).
RAYOMD_NOINLINE static bool BuildCancelled() {
    const std::atomic<bool>* const cancel = g_cancel;
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

// A build that stops because it was cancelled: false, with the error set.
RAYOMD_COLD static bool CancelBuild() {
    g_lastError = static_cast<int>(BuildError::Cancelled);
    return false;
}

// Sets g_cancel for a build (BuildPdf, BuildBookPdf) and puts back the one before it.
class CancelScope {
public:
    explicit CancelScope(const std::atomic<bool>* cancel) : saved(g_cancel) { g_cancel = cancel; }
    ~CancelScope() { g_cancel = saved; }
    CancelScope(const CancelScope&) = delete;
    CancelScope& operator=(const CancelScope&) = delete;

private:
    const std::atomic<bool>* saved;
};

using Internal::ResolveMarginPoints;
using Internal::ResolvePageSize;
using Internal::Block;
using Internal::BlockType;
using Internal::NormalizeSymbols;
using Internal::ParseMarkdown;
using Internal::SplitLines;
using Internal::StripInlineMarkdown;

static bool IsSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Big-endian reads that give 0 past the end, from a byte vector or the FileBytes of a font.
template <class Bytes>
static uint16_t ReadU16(const Bytes& data, size_t off) {
    if (off + 2 > data.size()) return 0;
    return (uint16_t)((data[off] << 8) | data[off + 1]);
}

template <class Bytes>
static int16_t ReadS16(const Bytes& data, size_t off) {
    return (int16_t)ReadU16(data, off);
}

template <class Bytes>
static RAYOMD_HOT_INLINE uint32_t ReadU32(const Bytes& data, size_t off) {
    if (off + 4 > data.size()) return 0;
    return ((uint32_t)data[off] << 24) | ((uint32_t)data[off + 1] << 16) |
        ((uint32_t)data[off + 2] << 8) | data[off + 3];
}

#ifdef _WIN32
static bool ReadFromHandle(HANDLE file, uint8_t* out, size_t size) {
    size_t offset = 0;
    while (offset < size) {
        DWORD chunk = (DWORD)std::min<size_t>(size - offset, 1024 * 1024);
        DWORD read = 0;
        if (!ReadFile(file, out + offset, chunk, &read, nullptr) || read == 0) return false;
        offset += read;
    }
    return true;
}

// The regular file `path` opened for reading (RayoMd::File::OpenRegular: no pipe or device) with
// its size, or INVALID_HANDLE_VALUE when it cannot be read or is empty or past 64 MB.
static HANDLE OpenWholeFile(const std::wstring& path, size_t& size) {
    uint64_t length = 0;
    HANDLE file = (HANDLE)RayoMd::File::OpenRegular(path, length);
    if (file == INVALID_HANDLE_VALUE) return file;
    if (length == 0 || length > 64u * 1024u * 1024u) {
        CloseHandle(file);
        return INVALID_HANDLE_VALUE;
    }
    size = (size_t)length;
    return file;
}
#endif

// The bytes of a font file, read-only, at most 64 MB. Mapped where the system can (only the
// tables and glyphs a document uses are then read from disk, as FreeType does on Unix), else
// read into a buffer that is not zeroed first.
class FileBytes {
public:
    FileBytes() = default;
    FileBytes(const FileBytes&) = delete;
    FileBytes& operator=(const FileBytes&) = delete;
    ~FileBytes() { clear(); }

    const uint8_t* data() const { return data_; }
    size_t size() const { return size_; }
    uint8_t operator[](size_t index) const { return data_[index]; }

    void clear() {
#ifndef _WIN32
        if (mapped_) munmap(const_cast<uint8_t*>(data_), size_);
#endif
        owned_.reset();
        data_ = nullptr;
        size_ = 0;
        mapped_ = false;
    }

    // Those of `of`, which outlives this.
    RAYOMD_COLD void View(const FileBytes& of) {
        clear();
        data_ = of.data_;
        size_ = of.size_;
    }

#ifdef _WIN32
    bool Load(const std::wstring& path) {
        clear();
        size_t size = 0;
        HANDLE file = OpenWholeFile(path, size);
        if (file == INVALID_HANDLE_VALUE) return false;
        std::unique_ptr<uint8_t[]> buffer(new (std::nothrow) uint8_t[size]);
        bool read = buffer && ReadFromHandle(file, buffer.get(), size);
        CloseHandle(file);
        if (!read) return false;
        Own(std::move(buffer), size);
        return true;
    }
#else
    bool Load(const std::string& path) {
        clear();
        // A regular file only, opened without waiting on a FIFO (RayoMd::File::OpenRegular).
        uint64_t length = 0;
        int file = RayoMd::File::OpenRegular(path, length);
        if (file < 0) return false;
        if (length == 0 || length > 64u * 1024u * 1024u) {
            close(file);
            return false;
        }
        size_t size = (size_t)length;
        void* mapped = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, file, 0);
        if (mapped != MAP_FAILED) {
            close(file);
            data_ = static_cast<const uint8_t*>(mapped);
            size_ = size;
            mapped_ = true;
            return true;
        }
        std::unique_ptr<uint8_t[]> buffer(new (std::nothrow) uint8_t[size]);
        size_t offset = 0;
        while (buffer && offset < size) {
            ssize_t read = ::read(file, buffer.get() + offset, size - offset);
            if (read < 0 && errno == EINTR) continue;
            if (read <= 0) break;
            offset += (size_t)read;
        }
        close(file);
        if (!buffer || offset != size) return false;
        Own(std::move(buffer), size);
        return true;
    }
#endif

private:
    void Own(std::unique_ptr<uint8_t[]> buffer, size_t size) {
        owned_ = std::move(buffer);
        data_ = owned_.get();
        size_ = size;
    }

    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    bool mapped_ = false;
    std::unique_ptr<uint8_t[]> owned_;
};

// Zeroed memory for the classes that free with std::free: calloc's, as operator new would give
// it (the new-handler is called while calloc fails; without one the process ends, as it would
// on the bad_alloc nothing catches). Never memory of ::operator new, which std::free must not see.
RAYOMD_COLD static void* AllocateZeroed(size_t size) {
    for (;;) {
        if (void* zeroed = std::calloc(1, size)) return zeroed;
        const std::new_handler handler = std::get_new_handler();
        if (!handler) std::abort();
        handler();
    }
}

struct TtfFont {
    // A font lives on the heap, allocated zeroed by calloc (fresh pages come zeroed from the
    // system, untouched until used), or in static storage, which starts zeroed: the 128 KB width
    // cache is not cleared again. A value-initialized TtfFont() zeroed all of it, for each of
    // the up to 11 fallback candidates a document without glyphs probes.
    TtfFont() {}
    static void* operator new(size_t size) { return AllocateZeroed(size); }
    static void operator delete(void* memory) noexcept { std::free(memory); }

    struct Table {
        uint32_t offset = 0;
        uint32_t length = 0;
    };

    // The scalars first and the two 128 KB arrays last, so a load's writes to the scalars do not
    // touch pages behind the arrays.
    FileBytes bytes;
    std::map<std::string, Table> tables;
    uint32_t hmtxOffset = 0;
    uint32_t locaOffset = 0;
    uint32_t glyfOffset = 0;      // of glyf, once loca is checked
    uint32_t glyfLength = 0;      // of glyf, once loca is checked: no Loca value is larger
    uint64_t loadId = 0;          // which load of the process this is (TryLoad), never 0 once loaded
    uint32_t locaEntries = 0;     // glyphCount + 1 once loca is checked, else 0
    uint16_t metricGlyphs = 0;    // glyphCount once hmtx is checked, else 0: the glyphs with an advance
    uint16_t advanceCount = 0;    // the advances hmtx lists; later glyphs take the last one
    uint16_t unitsPerEm = 1000;
    uint16_t glyphCount = 0;
    uint16_t metricCount = 0;
    int16_t indexToLocFormat = 1;
    int16_t ascent = 900;
    int16_t descent = -220;
    int16_t xMin = 0;
    int16_t yMin = -220;
    int16_t xMax = 1000;
    int16_t yMax = 900;
    uint32_t sfntVersion = 0x00010000;  // of the font's table directory; a collection starts "ttcf"
    char postScriptName[64];   // name ID 6, [A-Za-z0-9._-] only, else "RayoMDFont" (ParseName)
    // An OpenType font with PostScript outlines: its 'CFF ' table, read when it is loaded. Such a
    // font has no loca and glyf, and is embedded as a CID-keyed CFF subset (FontFile3).
    std::unique_ptr<Internal::Cff::CffFont> cff;
    bool loaded = false;
    bool glyphTableWritten = false;   // by a ParseCmap since the table was last cleared
    // A copy that one build of right-to-left text writes its codes into (TakeFrom), and which of its faces it is.
    uint8_t rightFace = 0;
    const Internal::RightText* right = nullptr;
    // Glyph index by BMP code point, 0 = no glyph. Zero to begin with, as the width cache is, so
    // a load writes only the code points the font maps and touches only their pages: assigning
    // 64K entries zeroed 128 KB, a twentieth of a short Unicode export (2026-10-13).
    std::array<uint16_t, 65536> glyphForBmp;
    // Zero to begin with: see above. One entry more than code points, which MeasureWideWords reads.
    mutable std::array<std::atomic<uint16_t>, 65537> widthCache;

    // hmtx and loca are read in place from the font file, checked once when it is loaded.
    uint16_t Advance(uint16_t glyph) const {
        const uint8_t* const metric = bytes.data() + hmtxOffset + (size_t)std::min<uint16_t>(glyph, advanceCount - 1) * 4;
        return (uint16_t)(metric[0] << 8 | metric[1]);
    }

    // The offset of `index`'s glyph in glyf, for an index below locaEntries. At most glyf's length,
    // which ParseLoca checked every entry against: a mapped file changed in place since then may
    // hold others, and reads of a glyph from start to end must stay in glyf.
    uint32_t Loca(size_t index) const {
        const uint8_t* const entries = bytes.data() + locaOffset;
        const uint32_t offset = indexToLocFormat == 0 ? (uint32_t)(entries[index * 2] << 8 | entries[index * 2 + 1]) * 2u
            : (uint32_t)entries[index * 4] << 24 | (uint32_t)entries[index * 4 + 1] << 16 |
                (uint32_t)entries[index * 4 + 2] << 8 | entries[index * 4 + 3];
        return std::min(offset, glyfLength);
    }

    // Whether `glyph` is a composite glyph: one whose glyf entry has a negative contour count.
    bool IsComposite(uint16_t glyph) const {
        if ((size_t)glyph + 1 >= locaEntries) return false;
        const uint32_t start = Loca(glyph);
        const uint32_t end = Loca((size_t)glyph + 1);
        return end >= start + 10 && (int8_t)bytes.data()[(size_t)glyfOffset + start] < 0;
    }

    // The advance a glyph is drawn with: that of the first component flagged USE_MY_METRICS
    // (0x0200) of a composite glyph, which a rasterizer takes over the composite's own hmtx
    // entry (wqy-microhei's Hangul syllables list a quarter em there), else its own.
    RAYOMD_COLD uint16_t MetricAdvance(uint16_t glyph, int depth = 0) const {
        if (depth >= 8 || !IsComposite(glyph)) return Advance(glyph);
        const uint8_t* const data = bytes.data();
        const size_t end = (size_t)glyfOffset + Loca((size_t)glyph + 1);
        for (size_t at = (size_t)glyfOffset + Loca(glyph) + 10; at + 4 <= end;) {
            const uint16_t flags = (uint16_t)(data[at] << 8 | data[at + 1]);
            const uint16_t component = (uint16_t)(data[at + 2] << 8 | data[at + 3]);
            if (flags & 0x0200) return MetricAdvance(component, depth + 1);
            at += 4 + ((flags & 0x0001) ? 4 : 2);
            if (flags & 0x0008) at += 2;
            else if (flags & 0x0040) at += 4;
            else if (flags & 0x0080) at += 8;
            if (!(flags & 0x0020)) break;
        }
        return Advance(glyph);
    }

    // RAYOMD_FONT first, then the sans fonts where the common systems install them, then,
    // on systems other than Windows, any regular sans TrueType font under the usual font
    // directories.
    bool Load() {
#ifdef _WIN32
        if (const wchar_t* explicitFont = _wgetenv(L"RAYOMD_FONT")) {
            if (*explicitFont && TryLoad(std::wstring(explicitFont))) return true;
        }
        wchar_t winDir[MAX_PATH] = {};
        if (!GetWindowsDirectoryW(winDir, MAX_PATH)) return false;
        const std::wstring fontsDir = std::wstring(winDir) + L"\\Fonts\\";
        for (const wchar_t* name : { L"segoeui.ttf", L"arial.ttf", L"tahoma.ttf", L"verdana.ttf" }) {
            if (TryLoad(fontsDir + name)) return true;
        }
        return false;
#else
        if (const char* explicitFont = std::getenv("RAYOMD_FONT")) {
            if (*explicitFont && TryLoad(std::string(explicitFont))) return true;
        }
        static const char* const kKnownFonts[] = {
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",              // Debian, Ubuntu
            "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",            // Fedora, RHEL
            "/usr/share/fonts/TTF/DejaVuSans.ttf",                          // Arch
            "/usr/share/fonts/dejavu/DejaVuSans.ttf",                       // Alpine, older Fedora
            "/usr/share/fonts/truetype/DejaVuSans.ttf",                     // openSUSE
            "/usr/local/share/fonts/dejavu/DejaVuSans.ttf",                 // FreeBSD
            "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
            "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
            "/usr/share/fonts/noto/NotoSans-Regular.ttf",
            "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
            "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf",
            "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
            "/usr/share/fonts/gnu-free/FreeSans.ttf",
            "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",         // macOS
            "/Library/Fonts/Arial Unicode.ttf",
            "/System/Library/Fonts/Supplemental/Arial.ttf",
            "/Library/Fonts/Arial.ttf",
            "/system/fonts/Roboto-Regular.ttf",                             // Android, Termux
        };
        for (const char* path : kKnownFonts) {
            if (TryLoad(std::string(path))) return true;
        }
        return LoadFromFontDirectories();
#endif
    }

    // `script`: also a font without Latin letters, of another script.
    template <typename Path>
    bool TryLoad(const Path& path, bool script = false) {
        cff.reset();
        bytes.clear();
        tables.clear();
        if (glyphTableWritten) {
            glyphForBmp.fill(0);
            glyphTableWritten = false;
        }
        metricGlyphs = 0;
        locaEntries = 0;
        // Widths are cached only from a loaded font.
        if (loaded) {
            for (auto& width : widthCache) width.store(0, std::memory_order_relaxed);
        }
        loaded = bytes.Load(path) && Parse() && (script || (GlyphFor('A') != 0 && GlyphFor(' ') != 0));
        // Unique to this load in the process: the font objects' caches (MakeCidKey) know a font by
        // it, never by its address, which a theme font loaded again may take over.
        if (loaded) loadId = NextLoad();
        return loaded;
    }
    static uint64_t NextLoad() {
        static std::atomic<uint64_t> loads{ 0 };
        return ++loads;
    }

    // As `of`, which outlives this, but with a glyph table of its own: for codes of `text` (right_text.h), whose face
    // `face` this is.
    RAYOMD_COLD void TakeFrom(const TtfFont& of, Internal::RightText& text, uint8_t face) {
        bytes.View(of.bytes);
        tables = of.tables;
        hmtxOffset = of.hmtxOffset;
        locaOffset = of.locaOffset;
        glyfOffset = of.glyfOffset;
        glyfLength = of.glyfLength;
        loadId = of.loadId;
        locaEntries = of.locaEntries;
        metricGlyphs = of.metricGlyphs;
        advanceCount = of.advanceCount;
        unitsPerEm = of.unitsPerEm;
        glyphCount = of.glyphCount;
        metricCount = of.metricCount;
        indexToLocFormat = of.indexToLocFormat;
        ascent = of.ascent;
        descent = of.descent;
        xMin = of.xMin;
        yMin = of.yMin;
        xMax = of.xMax;
        yMax = of.yMax;
        sfntVersion = of.sfntVersion;
        memcpy(postScriptName, of.postScriptName, sizeof(postScriptName));
        if (of.cff != nullptr) cff = std::make_unique<Internal::Cff::CffFont>(*of.cff);
        loaded = glyphTableWritten = true;
        glyphForBmp = of.glyphForBmp;
        right = &text;
        rightFace = face;
        const auto table = [&](const char* tag) {
            const auto found = tables.find(tag);
            return found == tables.end() ? std::string_view()
                : std::string_view(reinterpret_cast<const char*>(bytes.data()) + found->second.offset, found->second.length);
        };
        Internal::RightText::Face shown;
        shown.shape.gsub = table("GSUB");
        shown.shape.gpos = table("GPOS");
        shown.shape.gdef = table("GDEF");
        shown.shape.glyphCount = glyphCount;
        shown.shape.font = &of;    // whose table keeps the characters that codes take the place of
        shown.shape.glyph = [](const void* font, uint32_t codePoint) {
            const TtfFont& self = *static_cast<const TtfFont*>(font);
            return codePoint < 0x10000 ? self.glyphForBmp[codePoint] : static_cast<uint16_t>(0);
        };
        shown.shape.advance = [](const void* font, uint16_t glyph) {
            const TtfFont& self = *static_cast<const TtfFont*>(font);
            return glyph < self.metricGlyphs ? self.MetricAdvance(glyph) : static_cast<uint16_t>(0);
        };
        shown.shape.box = [](const void* font, uint16_t glyph, int16_t (&box)[4]) {
            const TtfFont& self = *static_cast<const TtfFont*>(font);
            if ((size_t)glyph + 1 >= self.locaEntries) return false;
            const size_t start = self.Loca(glyph);
            if (self.Loca((size_t)glyph + 1) < start + 10) return false;
            for (size_t side = 0; side < 4; side++) box[side] = ReadS16(self.bytes, self.glyfOffset + start + 2 + side * 2);
            return true;
        };
        shown.unitsPerEm = shown.shape.unitsPerEm = unitsPerEm;
        shown.glyphs = glyphForBmp.data();
        text.SetFace(face, shown);
    }

#ifndef _WIN32
    // The last resort: a walk of the usual font directories (at most 20,000 entries) for
    // TrueType and OpenType files, trying the most promising names first: sans before serif,
    // regular before bold, italic, light, condensed, monospaced, emoji or symbol faces, and
    // TrueType outlines (.ttf) before PostScript ones (.otf) among equals.
    RAYOMD_COLD bool LoadFromFontDirectories() {
        Internal::FontFolders fonts({ "sans" });
        const std::string* path = nullptr;
        for (int attempt = 0; attempt < 32 && (path = fonts.Next()) != nullptr; attempt++) {
            if (TryLoad(*path)) return true;
        }
        return false;
    }
#endif

    bool Parse() {
        if (bytes.size() < 12) return false;
        // A TrueType collection (.ttc) holds several fonts: the first one is used. Its table
        // offsets count from the start of the file, as those of a single font do.
        size_t directory = 0;
        if (memcmp(bytes.data(), "ttcf", 4) == 0) {
            if (ReadU32(bytes, 8) == 0) return false;
            directory = ReadU32(bytes, 12);
        }
        sfntVersion = ReadU32(bytes, directory);
        uint16_t numTables = ReadU16(bytes, directory + 4);
        if (directory + 12 + (size_t)numTables * 16 > bytes.size()) return false;

        for (uint16_t i = 0; i < numTables; i++) {
            size_t off = directory + 12 + (size_t)i * 16;
            std::string tag((const char*)bytes.data() + off, 4);
            Table t{ ReadU32(bytes, off + 8), ReadU32(bytes, off + 12) };
            if ((size_t)t.offset + t.length <= bytes.size()) tables[tag] = t;
        }

        // TrueType outlines (loca and glyf), else PostScript ones (an OpenType 'CFF ' table).
        const bool trueTypeOutlines = tables.count("loca") && tables.count("glyf");
        if (!tables.count("head") || !tables.count("hhea") || !tables.count("maxp") ||
            !tables.count("hmtx") || !tables.count("cmap") || (!trueTypeOutlines && !tables.count("CFF "))) {
            return false;
        }

        Table head = tables["head"];
        unitsPerEm = ReadU16(bytes, head.offset + 18);
        xMin = ReadS16(bytes, head.offset + 36);
        yMin = ReadS16(bytes, head.offset + 38);
        xMax = ReadS16(bytes, head.offset + 40);
        yMax = ReadS16(bytes, head.offset + 42);
        indexToLocFormat = ReadS16(bytes, head.offset + 50);
        if (unitsPerEm == 0) unitsPerEm = 1000;

        Table hhea = tables["hhea"];
        ascent = ReadS16(bytes, hhea.offset + 4);
        descent = ReadS16(bytes, hhea.offset + 6);
        metricCount = ReadU16(bytes, hhea.offset + 34);

        Table maxp = tables["maxp"];
        glyphCount = ReadU16(bytes, maxp.offset + 4);
        if (glyphCount == 0 || metricCount == 0) return false;

        // Read straight from the file after one bounds test: the last metric is the furthest, so
        // when it fits, all do (a metric past the file failed the load one read at a time too).
        Table hmtx = tables["hmtx"];
        const size_t metrics = std::min<size_t>(metricCount, glyphCount);
        if ((size_t)hmtx.offset + (metrics - 1) * 4 + 2 > bytes.size()) return false;
        hmtxOffset = hmtx.offset;
        advanceCount = (uint16_t)metrics;
        metricGlyphs = glyphCount;

        if (!ParseCmap()) return false;
        if (trueTypeOutlines ? !ParseLoca() : !ParseCffTable()) return false;
        ParseName();
        return true;
    }

    RAYOMD_COLD bool ParseCffTable() {
        const Table table = tables["CFF "];
        auto parsed = std::make_unique<Internal::Cff::CffFont>();
        if (!Internal::Cff::ParseCff(bytes.data() + table.offset, table.length, glyphCount, *parsed)) return false;
        cff = std::move(parsed);
        return true;
    }

    // The PostScript name (name ID 6) that the PDF's font objects carry: from the Windows
    // Unicode record (UTF-16BE), else the Macintosh Roman one, its printable ASCII only, and of
    // that the characters a PDF name and a subset tag allow.
    RAYOMD_COLD void ParseName() {
        size_t length = 0;
        auto found = tables.find("name");
        if (found != tables.end() && found->second.length >= 6) {
            const uint8_t* const table = bytes.data() + found->second.offset;
            const size_t tableLength = found->second.length;
            const uint16_t count = (uint16_t)(table[2] << 8 | table[3]);
            const size_t storage = (size_t)(table[4] << 8 | table[5]);
            size_t windows = 0, mac = 0;     // record offset + 1 of each kind
            for (size_t index = 0; index < count && 6 + index * 12 + 12 <= tableLength; index++) {
                const uint8_t* const record = table + 6 + index * 12;
                const uint16_t platform = (uint16_t)(record[0] << 8 | record[1]);
                const uint16_t encoding = (uint16_t)(record[2] << 8 | record[3]);
                const uint16_t nameId = (uint16_t)(record[6] << 8 | record[7]);
                if (nameId != 6) continue;
                if (platform == 3 && encoding == 1 && windows == 0) windows = 6 + index * 12 + 1;
                if (platform == 1 && encoding == 0 && mac == 0) mac = 6 + index * 12 + 1;
            }
            const size_t chosen = windows != 0 ? windows : mac;
            if (chosen != 0) {
                const uint8_t* const record = table + chosen - 1;
                const size_t size = (size_t)(record[8] << 8 | record[9]);
                const size_t at = storage + (size_t)(record[10] << 8 | record[11]);
                if (at + size <= tableLength) {
                    const size_t step = windows != 0 ? 2 : 1;
                    for (size_t i = 0; i + step <= size && length < sizeof(postScriptName) - 1; i += step) {
                        const unsigned unit = step == 2 ? (unsigned)(table[at + i] << 8 | table[at + i + 1]) : table[at + i];
                        if (unit > 0x7E) continue;
                        const char ch = (char)unit;
                        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                            ch == '.' || ch == '_' || ch == '-') {
                            postScriptName[length++] = ch;
                        }
                    }
                }
            }
        }
        if (length == 0) {
            memcpy(postScriptName, "RayoMDFont", 10);
            length = 10;
        }
        postScriptName[length] = '\0';
    }

    bool ParseCmap() {
        glyphTableWritten = true;
        Table cmap = tables["cmap"];
        if (cmap.offset + 4 > bytes.size()) return false;
        uint16_t count = ReadU16(bytes, cmap.offset + 2);
        size_t chosen = 0;
        bool windowsFormat4 = false;
        size_t format12 = 0;
        for (uint16_t i = 0; i < count; i++) {
            size_t rec = cmap.offset + 4 + (size_t)i * 8;
            if (rec + 8 > bytes.size()) {
                if (!windowsFormat4) return false;
                break;
            }
            uint16_t platform = ReadU16(bytes, rec);
            uint16_t encoding = ReadU16(bytes, rec + 2);
            uint32_t subOffset = ReadU32(bytes, rec + 4);
            size_t sub = cmap.offset + subOffset;
            if (sub + 2 > bytes.size()) continue;
            uint16_t format = ReadU16(bytes, sub);
            if (format == 12 && platform == 3 && encoding == 10 && format12 == 0) format12 = sub;
            if (format == 4 && platform == 3 && (encoding == 1 || encoding == 10) && !windowsFormat4) {
                chosen = sub;
                windowsFormat4 = true;
            }
            if (format == 4 && chosen == 0) chosen = sub;
        }
        // Format 12 maps the BMP as format 4 does, also where a format 4 table would pass its
        // 64 KB (CJK fonts).
        if (format12 != 0 && ParseCmap12(format12)) return true;

        if (chosen == 0) return false;
        uint16_t length = ReadU16(bytes, chosen + 2);
        uint16_t segCount = ReadU16(bytes, chosen + 6) / 2;
        if (segCount == 0 || chosen + length > bytes.size()) return false;

        size_t endCode = chosen + 14;
        size_t startCode = endCode + (size_t)segCount * 2 + 2;
        size_t idDelta = startCode + (size_t)segCount * 2;
        size_t idRangeOffset = idDelta + (size_t)segCount * 2;
        if (idRangeOffset + (size_t)segCount * 2 > chosen + length) return false;

        for (uint16_t i = 0; i < segCount; i++) {
            uint16_t start = ReadU16(bytes, startCode + (size_t)i * 2);
            uint16_t end = ReadU16(bytes, endCode + (size_t)i * 2);
            int16_t delta = ReadS16(bytes, idDelta + (size_t)i * 2);
            uint16_t range = ReadU16(bytes, idRangeOffset + (size_t)i * 2);
            if (start > end) continue;

            for (uint32_t cp = start; cp <= end && cp < 65536; cp++) {
                uint16_t glyph = 0;
                if (range == 0) {
                    glyph = (uint16_t)((cp + delta) & 0xffff);
                } else {
                    size_t glyphOff = idRangeOffset + (size_t)i * 2 + range + (size_t)(cp - start) * 2;
                    if (glyphOff + 2 <= chosen + length) {
                        glyph = ReadU16(bytes, glyphOff);
                        if (glyph != 0) glyph = (uint16_t)((glyph + delta) & 0xffff);
                    }
                }
                if (glyph != 0) glyphForBmp[(uint16_t)cp] = glyph;
                if (cp == 0xffff) break;
            }
        }

        return true;
    }

    // A format 12 subtable: groups of consecutive code points and glyphs, of which the BMP's are
    // read. Groups ascend in a valid font; a code point a group before covered is not read again.
    RAYOMD_COLD bool ParseCmap12(size_t sub) {
        if (sub + 16 > bytes.size()) return false;
        const uint32_t length = ReadU32(bytes, sub + 4);
        const uint32_t groups = ReadU32(bytes, sub + 12);
        if (length < 16 || length > bytes.size() - sub || groups > (length - 16) / 12) return false;
        uint32_t lowest = 0;
        for (uint32_t group = 0; group < groups && lowest <= 0xffff; group++) {
            const size_t at = sub + 16 + (size_t)group * 12;
            const uint32_t start = ReadU32(bytes, at);
            const uint32_t end = ReadU32(bytes, at + 4);
            const uint32_t glyph = ReadU32(bytes, at + 8);
            if (end < start || end < lowest) continue;
            for (uint32_t cp = std::max(start, lowest); cp <= end && cp <= 0xffff; cp++) {
                const uint32_t id = glyph + (cp - start);
                if (id != 0 && id <= 0xffff) glyphForBmp[cp] = (uint16_t)id;
            }
            lowest = end >= 0xffff ? 0x10000 : end + 1;
        }
        return true;
    }

    // Gives the characters beyond the BMP `wanted`, ascending, the codes from `first` on, in place of what the font has
    // there; how many of them it has.
    RAYOMD_COLD size_t MapPrivate(const std::vector<uint32_t>& wanted, uint16_t first) {
        for (size_t at = 0; at < wanted.size(); at++) glyphForBmp[first + at] = 0;
        size_t found = 0;
        const Table cmap = tables["cmap"];
        const uint16_t count = ReadU16(bytes, cmap.offset + 2);
        for (uint16_t i = 0; i < count && found == 0; i++) {
            const size_t record = cmap.offset + 4 + (size_t)i * 8;
            if (record + 8 > bytes.size()) break;
            const size_t sub = cmap.offset + (size_t)ReadU32(bytes, record + 4);
            if (sub + 16 > bytes.size() || ReadU16(bytes, sub) != 12) continue;
            const uint32_t length = ReadU32(bytes, sub + 4);
            const uint32_t groups = ReadU32(bytes, sub + 12);
            if (length < 16 || length > bytes.size() - sub || groups > (length - 16) / 12) continue;
            for (uint32_t group = 0; group < groups; group++) {
                const size_t at = sub + 16 + (size_t)group * 12;
                const uint32_t start = ReadU32(bytes, at);
                const uint32_t end = ReadU32(bytes, at + 4);
                const uint32_t glyph = ReadU32(bytes, at + 8);
                for (auto cp = std::lower_bound(wanted.begin(), wanted.end(), start); cp != wanted.end() && *cp <= end; ++cp) {
                    const uint32_t id = glyph + (*cp - start);
                    uint16_t& code = glyphForBmp[first + (size_t)(cp - wanted.begin())];
                    if (id == 0 || id >= glyphCount || code != 0) continue;
                    code = (uint16_t)id;
                    found++;
                }
            }
        }
        return found;
    }

    // Checks every loca entry once: none may point past glyf.
    bool ParseLoca() {
        Table table = tables["loca"];
        const uint8_t* const entries = bytes.data() + table.offset;
        uint32_t furthest = 0;
        if (indexToLocFormat == 0) {
            if ((size_t)table.offset + (size_t)(glyphCount + 1) * 2 > bytes.size()) return false;
            for (size_t i = 0; i <= glyphCount; i++) {
                furthest = std::max(furthest, (uint32_t)(entries[i * 2] << 8 | entries[i * 2 + 1]) * 2u);
            }
        } else {
            if ((size_t)table.offset + (size_t)(glyphCount + 1) * 4 > bytes.size()) return false;
            for (size_t i = 0; i <= glyphCount; i++) {
                furthest = std::max(furthest, (uint32_t)entries[i * 4] << 24 | (uint32_t)entries[i * 4 + 1] << 16 |
                    (uint32_t)entries[i * 4 + 2] << 8 | entries[i * 4 + 3]);
            }
        }
        if (furthest > tables["glyf"].length) return false;
        locaOffset = table.offset;
        glyfOffset = tables["glyf"].offset;
        glyfLength = tables["glyf"].length;
        locaEntries = (uint32_t)glyphCount + 1;
        return true;
    }

    uint16_t GlyphFor(uint32_t cp) const {
        if (cp < glyphForBmp.size()) {
            uint16_t glyph = glyphForBmp[cp];
            if (glyph != 0) return glyph;
        }
        if (cp != '?') return GlyphFor('?');
        return 0;
    }

    // Whether the font has a glyph of its own for `cp` (GlyphFor falls back to '?').
    bool HasGlyph(uint32_t cp) const {
        return cp < glyphForBmp.size() && glyphForBmp[cp] != 0;
    }

    // The cache holds, by code point, the width of the glyph the code point is shown with: its
    // own, or '?' for one the font lacks (CidForCodepoint). For a CID, which is either, that is
    // the width of the CID's glyph, so both lookups share it.
    uint16_t WidthForCid(uint16_t cid) const {
        uint16_t cached = widthCache[cid].load(std::memory_order_relaxed);
        if (cached != 0) return cached;
        if (right != nullptr) {
            // Codes of other faces are measured in this one too; marks have no width, which the cache does not hold.
            if (const Internal::RightText::Code* const code = right->Find(cid)) {
                widthCache[cid].store(code->width, std::memory_order_relaxed);
                return code->width;
            }
        }
        uint16_t glyph = GlyphFor(cid);
        uint16_t width = (uint16_t)500;
        if (glyph < metricGlyphs) {
            const uint16_t advance = IsComposite(glyph) ? MetricAdvance(glyph) : Advance(glyph);
            width = (uint16_t)((advance * 1000u + unitsPerEm / 2u) / unitsPerEm);
        }
        widthCache[cid].store(width, std::memory_order_relaxed);
        return width;
    }

    // The width, in 1/1000 em, of the glyph `cp` is shown with: one cache lookup on the
    // per-character path of every Unicode document.
    RAYOMD_HOT_INLINE uint16_t CodepointWidth(uint32_t cp) const {
        const uint32_t key = cp <= 0xffff ? cp : '?';
        const uint16_t cached = widthCache[key].load(std::memory_order_relaxed);
        return cached != 0 ? cached : CacheCodepointWidth(key);
    }

    RAYOMD_COLD uint16_t CacheCodepointWidth(uint32_t key) const {
        if (right != nullptr && right->Find((uint16_t)key) != nullptr) return WidthForCid((uint16_t)key);
        const uint16_t width = WidthForCid(GlyphFor(key) != 0 ? (uint16_t)key : (uint16_t)'?');
        widthCache[key].store(width, std::memory_order_relaxed);
        return width;
    }

    int Metric(int value) const {
        return (int)((value * 1000.0) / unitsPerEm);
    }
};

template<typename Fn>
static RAYOMD_HOT_INLINE void ForEachCodepoint(std::wstring_view text, Fn fn) {
    for (size_t i = 0; i < text.size(); i++) {
        uint32_t cp = (uint16_t)text[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < text.size()) {
            uint32_t lo = (uint16_t)text[i + 1];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i++;
            }
        }
        fn(cp);
    }
}

// CIDs are code points of the BMP; a character beyond it is shown as '?'.
static uint16_t CidForCodepoint(const TtfFont& font, uint32_t cp) {
    return (cp <= 0xffff && font.GlyphFor(cp) != 0) ? (uint16_t)cp : (uint16_t)'?';
}

static double CodepointWidth(const TtfFont& font, uint32_t cp, double scale) {
    return font.CodepointWidth(cp) * scale;
}

static double TextWidth(const TtfFont& font, std::wstring_view text, double size) {
    double w = 0.0;
    const double scale = size * 0.001;
    ForEachCodepoint(text, [&](uint32_t cp) {
        w += CodepointWidth(font, cp, scale);
    });
    return w;
}

static bool IsWideSpace(wchar_t ch) {
    return ch == L' ' || ch == L'\t' || ch == L'\n' || ch == L'\r';
}

// Equality of two views of text; views of the same bytes are equal without reading them.
static RAYOMD_HOT_INLINE bool SameText(std::string_view a, std::string_view b) {
    return (a.data() == b.data() && a.size() == b.size()) || a == b;
}

// Appends the words of `text`, which starts and ends with a word, one space apart.
static void AppendSingleSpaced(std::wstring& out, std::wstring_view text) {
    for (size_t i = 0; i < text.size();) {
        size_t end = i;
        while (end < text.size() && !IsWideSpace(text[end])) end++;
        if (i != 0) out.push_back(L' ');
        out.append(text.data() + i, end - i);
        i = end;
        while (i < text.size() && IsWideSpace(text[i])) i++;
    }
}

// The end of the word that starts at text[start]: its first white space, or `end`. Its width at
// `scale` comes in `width`, the sum TextWidth makes of it, in the same order, from the same pass.
static RAYOMD_HOT_INLINE size_t ScanWideWord(const TtfFont& font, const wchar_t* text, size_t start, size_t end,
    double scale, double& width) {
    double sum = 0.0;
    size_t at = start;
    while (at < end && !IsWideSpace(text[at])) {
        uint32_t cp = (uint16_t)text[at++];
        if (cp >= 0xD800 && cp <= 0xDBFF && at < end) {
            const uint32_t lo = (uint16_t)text[at];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                at++;
            }
        }
        sum += font.CodepointWidth(cp) * scale;
    }
    width = sum;
    return at;
}

static std::vector<std::wstring> WrapCodeLine(const TtfFont& font, std::wstring_view line, double maxWidth, double size) {
    std::vector<std::wstring> lines;
    std::wstring part;
    part.reserve(std::min<size_t>(line.size(), 256));
    double partWidth = 0.0;
    const double scale = size * 0.001;
    for (wchar_t ch : line) {
        if (ch == L'\t') ch = L' ';
        double chWidth = CodepointWidth(font, (uint16_t)ch, scale);
        if (!part.empty() && partWidth + chWidth > maxWidth) {
            lines.push_back(part);
            part.clear();
            partWidth = 0.0;
        }
        part.push_back(ch);
        partWidth += chWidth;
    }
    lines.push_back(part);
    return lines;
}

static void AppendF(std::string& out, double v) {
    RayoMd::Text::AppendFixed2(out, v);
}

static void AppendInt(std::string& out, int value) {
    char buf[24];
    auto result = std::to_chars(buf, buf + sizeof(buf), value);
    if (result.ec == std::errc()) out.append(buf, (size_t)(result.ptr - buf));
}

static void AppendSize(std::string& out, size_t value) {
    char buf[32];
    auto result = std::to_chars(buf, buf + sizeof(buf), value);
    if (result.ec == std::errc()) out.append(buf, (size_t)(result.ptr - buf));
}

// Appends a string literal, its length known when compiled: `out += "..."` reached
// basic_string::append(const char*) out of line, with a strlen for every piece.
template <size_t N>
static RAYOMD_HOT_INLINE void AppendLit(std::string& out, const char (&text)[N]) {
    out.append(text, N - 1);
}

// Buffers each thread keeps from one export to the next (batch workers, --serve, --bench), so that
// a short document does not grow its containers from nothing every time: an owner swaps the kept
// one in when it starts, with its capacity and what it last held, and swaps it back when it ends.
// One that a large document grew past kKeptBufferBytes goes back to the allocator, so a long batch
// holds at most that much in each. An owner that starts while another holds the buffer gets an
// empty one; `Tag` tells apart buffers of one type that are held at the same time.
constexpr size_t kKeptBufferBytes = 1u << 20;

template <typename Container>
static size_t KeptBytes(const Container& container) {
    return container.capacity() * sizeof(typename Container::value_type);
}

static size_t KeptBytes(const Internal::InlineRuns& runs) {
    return KeptBytes(runs.text) + KeptBytes(runs.urls) + KeptBytes(runs.runs);
}

template <typename T, int Tag = 0>
class KeptBuffer {
public:
    static void Take(T& into) {
        using std::swap;
        swap(into, Slot());
    }
    static void Give(T& from, size_t bytes) {
        if (bytes > kKeptBufferBytes) return;
        using std::swap;
        swap(from, Slot());
    }
    // What the slot holds while its owner has the buffer: the owner's start value, which page
    // footnotes use as the spare they trade the owner's for (SwapFootBuffers). When the owner's own
    // are too large to give back, the slot keeps those spares until the thread's next owner ends.
    static T& Held() { return Slot(); }

private:
    static T& Slot() {
        RAYOMD_THREAD_OBJECT(T, slot);
        return slot;
    }
};

// A buffer kept by the thread (KeptBuffer) for the scope of one owner, emptied when it starts.
template <typename T, int Tag>
class KeptLocal {
public:
    KeptLocal() {
        KeptBuffer<T, Tag>::Take(value);
        value.clear();
    }
    ~KeptLocal() { KeptBuffer<T, Tag>::Give(value, KeptBytes(value)); }
    KeptLocal(const KeptLocal&) = delete;
    KeptLocal& operator=(const KeptLocal&) = delete;

    T value;
};

// Texts under this many bytes are wrapped without MeasureWords (WrapMeasure).
constexpr size_t kShortAsciiText = 16;

// The words of a text and the AFM units of its bytes (word_bounds.h) for the wrapping below, so
// a word's width is prefix[end] - prefix[begin]: one buffer, kept from text to text, that only
// grows.
struct WrapMeasure {
    std::vector<uint32_t> buffer;
    struct View {
        uint32_t* prefix;   // prefix[i]: the units of the bytes before i, modulo 2^32
        uint32_t* bounds;   // each word's first byte and one past its last (MeasureWords)
    };
    // Room for a text of n bytes.
    RAYOMD_HOT_INLINE View Size(size_t n) {
        if (buffer.size() < n * 2 + 2 + Internal::kWordBoundsSlack) Grow(n);
        return { buffer.data(), buffer.data() + n + 1 };
    }
    RAYOMD_NOINLINE void Grow(size_t n) { buffer.resize(n * 2 + 2 + Internal::kWordBoundsSlack); }
    size_t Bytes() const { return KeptBytes(buffer) + KeptBytes(breaks); }

    // The lines BreakAsciiWords made: text[start, end), `units` wide.
    struct Break {
        uint32_t start;
        uint32_t end;
        uint64_t units;
        bool singleSpaced;      // its words exactly one space apart
    };
    std::vector<Break> breaks;

    // MeasureWords (word_bounds.h) of text[0, n) in `advances`; a short text's bytes from `summed`
    // on are summed too (the caller's sums overwrite them). A text under kShortAsciiText bytes, a
    // table cell or a short list item, is read here a byte at a time: the vector pass costs more
    // than it saves there. A byte ends a word where its advance is 0, which every table gives
    // exactly the white space MeasureWords looks for.
    static RAYOMD_NOINLINE size_t Words(const char* text, size_t n, size_t summed, const uint16_t* advances,
        View view) {
        if (n >= kShortAsciiText) return Internal::MeasureWords(text, n, summed, advances, view.prefix, view.bounds);
        uint32_t sum = 0;
        size_t k = 0;
        bool inWord = false;
        view.prefix[0] = 0;
        for (size_t i = 0; i < n; i++) {
            const unsigned units = advances[static_cast<unsigned char>(text[i])];
            view.prefix[i + 1] = sum += units;
            if ((units != 0) != inWord) {
                view.bounds[k++] = static_cast<uint32_t>(i);
                inWord = !inWord;
            }
        }
        if (inWord) view.bounds[k++] = static_cast<uint32_t>(n);
        return k / 2;
    }
};

// The WrapMeasure every ASCII wrap of the thread works in: no renderer holds one, as a member made
// the standard renderer's constructor too large to inline. Page footnotes, laid out while a
// paragraph's lines are drawn, trade it for a spare (SwapFootBuffers); a renderer that ends gives
// one grown past kKeptBufferBytes back to the allocator (ReleaseWrapScratch).
static WrapMeasure& WrapScratch() {
    RAYOMD_THREAD_OBJECT(WrapMeasure, scratch);
    return scratch;
}

RAYOMD_COLD static void ReleaseWrapScratch() {
    WrapMeasure& scratch = WrapScratch();
    if (scratch.Bytes() <= kKeptBufferBytes) return;
    std::vector<uint32_t>().swap(scratch.buffer);
    std::vector<WrapMeasure::Break>().swap(scratch.breaks);
}

// The Unicode renderer lays text out on double sums: a character is its AFM units times the scale,
// a word the sum of its characters in text order, a line its words and spaces. Every term is
// positive and each sum takes at most 3n + 4 roundings of 2^-53 for text of n code units, so the
// sums the double path compares lie within `slack` (relative, with room to spare) of their units
// times the scale. Its wrapping is done in integer units instead, each comparison with a limit
// decided by Above when the units are farther from the limit than that, which is the double
// path's decision then; when they are closer (equal widths, or nearly), the text is laid out again
// in doubles. The units have no chain of dependent floating-point additions. Every comparison of
// a text is with one limit, the line's width, so the units certainly below it (`below`) and
// certainly above it (`above`) are worked out once, two units farther out than the rounding of
// that division can reach, and only the units between take the comparison in doubles.
struct WrapUnits {
    double scale;
    double slack;
    double limit;
    uint64_t below = 0;             // units under it are not above the limit
    uint64_t above = UINT64_MAX;    // units from it on are
    WrapUnits(double size, size_t units, double limitWidth)
        : scale(size * 0.001), slack(static_cast<double>(units * 4 + 16) * 0x1p-52), limit(limitWidth) {
        // Only for a positive scale and a limit of fewer than 2^40 units, where a unit is far
        // wider than the rounding of the products below (a NaN limit fails the test too).
        if (!(scale > 0.0) || !(limit >= 0.0) || !(limit < scale * 0x1p40)) return;
        const double low = limit / (scale * (1.0 + slack));
        const double high = limit / (scale * (1.0 - slack));
        below = low >= 2.0 ? static_cast<uint64_t>(low) - 2 : 0;
        above = static_cast<uint64_t>(high) + 3;
    }
    // 1 when the double path's sum of `units` is above the limit, 0 when it is not, -1 when the
    // units are too close to the limit to tell.
    RAYOMD_HOT_INLINE int Above(uint64_t units) const {
        if (units < below) return 0;
        if (units >= above) return 1;
        const double value = static_cast<double>(units) * scale;
        const double margin = value * slack;
        if (value - margin > limit) return 1;
        if (value + margin <= limit) return 0;
        return -1;
    }
};

// ScanWideWord in integer units: the end of the word that starts at text[start], its units in
// `units`.
static RAYOMD_HOT_INLINE size_t ScanWideUnits(const TtfFont& font, const wchar_t* text, size_t start, size_t end,
    uint64_t& units) {
    uint64_t sum = 0;
    size_t at = start;
    while (at < end && !IsWideSpace(text[at])) {
        uint32_t cp = (uint16_t)text[at++];
        if (cp >= 0xD800 && cp <= 0xDBFF && at < end) {
            const uint32_t lo = (uint16_t)text[at];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                at++;
            }
        }
        sum += font.CodepointWidth(cp);
    }
    units = sum;
    return at;
}

// Wide texts under this many code units are measured a word at a time, not by MeasureWideWords.
constexpr size_t kShortWideText = 16;

static uint32_t FontCodepointWidth(const void* font, uint32_t codepoint) {
    return static_cast<const TtfFont*>(font)->CodepointWidth(codepoint);
}

// MeasureWideWords (word_bounds.h) of `text` in `font`, into the thread's wrap scratch: the words'
// bounds and the prefix sums of their units, as ScanWideUnits sums them.
static RAYOMD_NOINLINE size_t MeasureWideText(const TtfFont& font, std::wstring_view text, WrapMeasure::View& view) {
    static_assert(sizeof(std::atomic<uint16_t>) == sizeof(uint16_t), "the width cache is read as uint16_t");
    view = WrapScratch().Size(text.size());
    return Internal::MeasureWideWords(text.data(), text.size(), reinterpret_cast<const uint16_t*>(font.widthCache.data()),
        FontCodepointWidth, &font, view.prefix, view.bounds);
}

// Where a part of a word wider than a line ends, which has room for text[from, to) and has text[to] after it:
// behind a '/' or a '-' in the word in its last third, else where the room does.
template <typename Char>
static size_t WordPartEnd(const Char* text, size_t from, size_t to) {
    const auto letter = [](Char ch) {
        return (ch >= '0' && ch <= '9') || ((ch | 0x20) >= 'a' && (ch | 0x20) <= 'z') || ch >= 0x80 || ch < 0;
    };
    const size_t least = from + (to - from) * 2 / 3;
    for (size_t end = to; end > least; end--) {
        const Char before = text[end - 1];
        if (before != '/' && before != '-') continue;
        if (before == '/' ? text[end] != '/' : text[end] != '-' && end - 1 > from && letter(text[end - 2])) return end;
    }
    return to;
}

// The same for a row of code too long for its block: at a blank there, if there is one.
template <typename Char>
static size_t CodeRowEnd(const Char* text, size_t from, size_t to) {
    const size_t least = from + (to - from) * 2 / 3;
    for (size_t end = to; end > least; end--) {
        if (text[end] == ' ') return end;
    }
    return WordPartEnd(text, from, to);
}

// The lines WrapWideWords shows, into breaks: a line is the piece of `raw` from its first to its
// last word, and singleSpaced when they are exactly one space apart; a word wider than the line
// is cut into pieces by character, the last staying open. Always at least one line, an empty one
// for text without a word. In integer units (WrapUnits) unless Exact; false when a comparison
// was too close to tell there.
template <bool Exact>
static bool BreakWideWordsIn(const TtfFont& font, std::wstring_view raw, double maxWidth, double size,
    std::vector<WrapMeasure::Break>& breaks) {
    using Width = std::conditional_t<Exact, double, uint64_t>;
    breaks.clear();
    const double scale = size * 0.001;
    const WrapUnits units(size, raw.size(), maxWidth);
    // `width` > `limit` and `width` <= `limit` as the double path decides them (also for a NaN
    // limit, where neither holds); -1 when the units are too close to tell.
    const auto above = [&](Width width, double limit) RAYOMD_HOT_LAMBDA -> int {
        if constexpr (Exact) return width > limit;
        else return units.Above(width);
    };
    const auto atMost = [&](Width width, double limit) RAYOMD_HOT_LAMBDA -> int {
        if constexpr (Exact) {
            return width <= limit;
        } else {
            const int over = units.Above(width);
            return over < 0 ? -1 : 1 - over;
        }
    };
    Width spaceWidth;
    if constexpr (Exact) spaceWidth = TextWidth(font, L" ", size);
    else spaceWidth = font.CodepointWidth(' ');
    size_t lineStart = 0;
    size_t lineEnd = 0;         // the line is raw[lineStart, lineEnd); empty when they are equal
    bool singleSpaced = true;
    Width lineWidth = 0;
    const auto startLine = [&](size_t start, size_t end, Width width) RAYOMD_HOT_LAMBDA {
        lineStart = start;
        lineEnd = end;
        lineWidth = width;
        singleSpaced = true;
    };

    // In units, the words of text of kShortWideText units or more come from MeasureWideWords.
    const bool measured = !Exact && raw.size() >= kShortWideText;
    WrapMeasure::View view{};
    size_t words = 0;
    if (measured) words = MeasureWideText(font, raw, view);
    size_t word = 0;
    size_t i = 0;
    for (;;) {
        size_t start;
        Width wordWidth;
        if (measured) {
            if (word == words) break;
            start = view.bounds[word * 2];
            i = view.bounds[word * 2 + 1];
            word++;
            if constexpr (!Exact) {
                if (i - start < 0x10000) wordWidth = static_cast<uint32_t>(view.prefix[i] - view.prefix[start]);
                else ScanWideUnits(font, raw.data(), start, raw.size(), wordWidth);
            }
        } else {
            if (i >= raw.size()) break;
            while (i < raw.size() && IsWideSpace(raw[i])) i++;
            start = i;
            if constexpr (Exact) i = ScanWideWord(font, raw.data(), start, raw.size(), scale, wordWidth);
            else i = ScanWideUnits(font, raw.data(), start, raw.size(), wordWidth);
            if (i == start) continue;
        }
        const bool lineEmpty = lineEnd == lineStart;
        // Whether the word joins the line, then whether it fits a line of its own.
        const int joins = lineEmpty ? 0 : atMost(lineWidth + spaceWidth + wordWidth, maxWidth);
        if (joins < 0) return false;
        if (joins != 0) {
            if (start - lineEnd != 1 || raw[lineEnd] != L' ') singleSpaced = false;
            lineEnd = i;
            lineWidth += spaceWidth + wordWidth;
            continue;
        }
        const int fits = atMost(wordWidth, maxWidth);
        if (fits < 0) return false;
        if (!lineEmpty) {
            breaks.push_back({ static_cast<uint32_t>(lineStart), static_cast<uint32_t>(lineEnd), 0, singleSpaced });
            lineStart = lineEnd = 0;
            lineWidth = 0;
        }
        if (fits != 0) {
            startLine(start, i, wordWidth);
            continue;
        }

        // A word wider than the line is cut into pieces; the last piece stays open.
        size_t partStart = start;
        Width partWidth = 0;
        for (size_t at = start; at < i; at++) {
            Width chWidth;
            if constexpr (Exact) chWidth = CodepointWidth(font, (uint16_t)raw[at], scale);
            else chWidth = font.CodepointWidth((uint16_t)raw[at]);
            if (at > partStart) {
                const int full = above(partWidth + chWidth, maxWidth);
                if (full < 0) return false;
                if (full != 0) {
                    // The next part begins with raw[at], or behind a '/' or '-' before it.
                    at = WordPartEnd(raw.data(), partStart, at);
                    breaks.push_back({ static_cast<uint32_t>(partStart), static_cast<uint32_t>(at), 0, true });
                    partStart = at--;
                    partWidth = 0;
                    continue;
                }
            }
            partWidth += chWidth;
        }
        startLine(partStart, i, partWidth);
    }
    if (lineEnd != lineStart || breaks.empty()) {
        breaks.push_back({ static_cast<uint32_t>(lineStart), static_cast<uint32_t>(lineEnd), 0, singleSpaced });
    }
    return true;
}

// The rare case below, out of its way.
RAYOMD_COLD static void BreakWideWordsInDoubles(const TtfFont& font, std::wstring_view raw, double maxWidth, double size,
    std::vector<WrapMeasure::Break>& breaks) {
    BreakWideWordsIn<true>(font, raw, maxWidth, size, breaks);
}

// BreakWideWordsIn into the thread's wrap scratch, in units and, when they could not tell, in
// doubles. Out of line: one copy for every WrapWideWords. Whole: which of its three push_backs GCC
// inlined turned on unrelated code of this file (0.35 % of a document of tables).
RAYOMD_FLATTEN static RAYOMD_NOINLINE void BreakWideWords(const TtfFont& font, std::wstring_view raw, double maxWidth, double size) {
    std::vector<WrapMeasure::Break>& breaks = WrapScratch().breaks;
    if (!BreakWideWordsIn<false>(font, raw, maxWidth, size, breaks)) BreakWideWordsInDoubles(font, raw, maxWidth, size, breaks);
}

// Greedy word wrap of text without inline styles (BreakWideWords): emit(line) receives every line.
// Only when two of a line's words are not exactly one space apart is it rebuilt in a scratch
// string. The view passed to emit is valid until emit returns; emit lays out no other text.
template <typename Emit>
static void WrapWideWords(const TtfFont& font, std::wstring_view raw, double maxWidth, double size, Emit emit) {
    BreakWideWords(font, raw, maxWidth, size);
    const std::vector<WrapMeasure::Break>& breaks = WrapScratch().breaks;
    std::wstring respaced;
    for (const WrapMeasure::Break& line : breaks) {
        std::wstring_view shown = raw.substr(line.start, line.end - line.start);
        if (!line.singleSpaced) {
            respaced.clear();
            AppendSingleSpaced(respaced, shown);
            shown = respaced;
        }
        emit(shown);
    }
}

static std::vector<std::wstring> WrapText(const TtfFont& font, std::wstring_view raw, double maxWidth, double size) {
    std::vector<std::wstring> lines;
    lines.reserve(std::max<size_t>(1, raw.size() / 72));
    WrapWideWords(font, raw, maxWidth, size, [&](std::wstring_view line) {
        lines.emplace_back(line.data(), line.size());
    });
    return lines;
}

// Lets one drawing operation write its operators through a raw pointer straight into the end of
// a content stream: room for `maxBytes` is made once (no fill, see ResizeForOverwrite), and the
// destructor sets the string's size to where the writing ended. The per-span paint functions used
// a dozen small appends each; this is one capacity test and no copy. Until it ends, nothing else
// may change the string. Constructor and destructor are always inlined: left to GCC, the
// destructor went out of line and `Text` out of `PaintAsciiRuns`.
class TailWriter {
public:
    RAYOMD_HOT_INLINE TailWriter(std::string& target, size_t maxBytes) : out(target) {
        const size_t base = target.size();
#ifdef RAYOMD_STRING_SET_LENGTH
        if (target.capacity() - base < maxBytes) target.reserve(base + maxBytes);
#else
        target.resize(base + maxBytes);
#endif
        cursor = &target[0] + base;
    }
    RAYOMD_HOT_INLINE ~TailWriter() {
#ifdef RAYOMD_STRING_SET_LENGTH
        SetStringLength(out, (size_t)(cursor - out.data()));
#else
        out.resize((size_t)(cursor - out.data()));
#endif
    }
    TailWriter(const TailWriter&) = delete;
    TailWriter& operator=(const TailWriter&) = delete;

    // Always inlined: a copy of a known size and a pointer step. Left to GCC, the paint
    // functions called Lit<2> out of line, and growth elsewhere in this file moves more.
    template <size_t N>
    RAYOMD_HOT_INLINE void Lit(const char (&text)[N]) {
        memcpy(cursor, text, N - 1);
        cursor += N - 1;
    }
    RAYOMD_HOT_INLINE void Bytes(const char* text, size_t size) {
        memcpy(cursor, text, size);
        cursor += size;
    }
    RAYOMD_HOT_INLINE void Bytes(std::string_view text) { Bytes(text.data(), text.size()); }
    // A colour's operands ("0.08 0.08 0.08"), 8 to 16 bytes: two overlapping moves of 8, where
    // Bytes calls memcpy through the PLT; other lengths take memcpy.
    RAYOMD_HOT_INLINE void Short(std::string_view text) {
        const char* const from = text.data();
        const size_t size = text.size();
        if (size - 8 <= 8) {
            memcpy(cursor, from, 8);
            memcpy(cursor + size - 8, from + size - 8, 8);
        } else {
            memcpy(cursor, from, size);
        }
        cursor += size;
    }
    void Fixed(double value) { cursor = RayoMd::Text::WriteFixed2(cursor, value); }
    RAYOMD_HOT_INLINE void Fixed(const RayoMd::Text::Fixed2Text& text) {
        memcpy(cursor, text.bytes, RayoMd::Text::kFixed2MaxChars);
        cursor += text.size;
    }
    void Number(size_t value) { cursor = std::to_chars(cursor, cursor + 20, value).ptr; }
    char* cursor = nullptr;

private:
    std::string& out;
};

// Room for one operand written by TailWriter::Fixed, with its separator.
constexpr size_t kOperandBytes = RayoMd::Text::kFixed2MaxChars + 1;

// The text of the font size a renderer wrote last, which the runs of a block repeat: formatted
// again only when the size changes, compared by its bits (-0 is written "-0").
class SizeMemo {
public:
    SizeMemo() {
        text.bytes[0] = '0';
        text.size = 1;
    }
    RAYOMD_HOT_INLINE const RayoMd::Text::Fixed2Text& Get(double size) {
        uint64_t sizeBits;
        memcpy(&sizeBits, &size, sizeof(sizeBits));
        if (__builtin_expect(sizeBits != bits, 0)) {
            bits = sizeBits;
            text = RayoMd::Text::Fixed2Text(size);
        }
        return text;
    }

private:
    uint64_t bits = 0;
    RayoMd::Text::Fixed2Text text;
};

// The operands every line of a code block repeats, formatted once a block: its tiles' left edge,
// width and heights (CodeTile: a page's first line's tile reaches 3 points higher, `pad`) and its
// text's left edge. A line then formats only where its tile and its text stand.
struct CodeBlockText {
    CodeBlockText(double tileLeft, double tileWidth, double lh, double textLeft)
        : left(tileLeft), width(tileWidth), height(lh + 2.0 + 0.0), firstHeight(lh + 2.0 + 3.0), x(textLeft),
          xValue(textLeft) {}
    RayoMd::Text::Fixed2Text left, width, height, firstHeight, x;
    double xValue;
};

// The operators a table cell's border starts with, 0.45 wide in the style's grey: 32 bytes, so
// AppendCellBorder copies them in one move of a known size, as it did the literal.
constexpr char kCellStroke[32] = "q 0.72 0.72 0.72 RG 0.45 w ";

// A column of a table: its left edge and width, that of its cells' text, and the operands its borders
// repeat, formatted once a table.
struct TableColumn {
    TableColumn(double leftEdge, double columnWidth, double textWidth)
        : x(leftEdge), width(columnWidth), text(textWidth), leftText(leftEdge), widthText(columnWidth) {}
    double x, width, text;
    RayoMd::Text::Fixed2Text leftText, widthText;
};

// The operands the cell borders of a table row repeat, formatted once a row: their bottom and height, and
// the stroke that starts each (kCellStroke, or the theme's: 32 bytes readable).
struct CellBorderText {
    RAYOMD_HOT_INLINE CellBorderText(double top, double h, std::string_view strokeText) : bottom(top - h), height(h), stroke(strokeText) {}
    RayoMd::Text::Fixed2Text bottom, height;
    std::string_view stroke;
};

// The border of a table cell in its row, as both renderers stroke it.
static void AppendCellBorder(std::string& content, const TableColumn& column, const CellBorderText& row) {
    TailWriter out(content, 40 + kOperandBytes * 4);
    memcpy(out.cursor, row.stroke.data(), sizeof(kCellStroke));
    out.cursor += row.stroke.size();
    out.Fixed(column.leftText);
    out.Lit(" ");
    out.Fixed(row.bottom);
    out.Lit(" ");
    out.Fixed(column.widthText);
    out.Lit(" ");
    out.Fixed(row.height);
    out.Lit(" re S Q\n");
}

// The checkbox of a task list item, a square `side` points wide standing on (x, bottom), with
// a check mark when the task is done. Paths, not a glyph, so every font shows it.
static void AppendCheckbox(std::string& content, double x, double bottom, double side, bool done) {
    TailWriter out(content, 96 + kOperandBytes * 10);
    out.Lit("q 0.42 0.47 0.53 RG 0.7 w ");
    out.Fixed(x);
    out.Lit(" ");
    out.Fixed(bottom);
    out.Lit(" ");
    out.Fixed(side);
    out.Lit(" ");
    out.Fixed(side);
    out.Lit(" re S");
    if (done) {
        out.Lit(" 0.10 0.10 0.10 RG 1.2 w 1 J 1 j ");
        out.Fixed(x + side * 0.2);
        out.Lit(" ");
        out.Fixed(bottom + side * 0.52);
        out.Lit(" m ");
        out.Fixed(x + side * 0.42);
        out.Lit(" ");
        out.Fixed(bottom + side * 0.25);
        out.Lit(" l ");
        out.Fixed(x + side * 0.82);
        out.Lit(" ");
        out.Fixed(bottom + side * 0.8);
        out.Lit(" l S");
    }
    out.Lit(" Q\n");
}

// The path of a bullet list item's marker at one nesting depth, for text of `size`, relative to
// the item's origin: made once per thread, depth and size (notes are smaller), then placed with
// `cm`, which saves writing its 14 coordinates for every item and remaking it for every document.
struct BulletMarker {
    double size = 0.0;
    std::string path;
};

// A filled disc, then a circle, then a filled square, as browsers draw them; paths, not a
// glyph, so every font shows them. The item sets the colour (AppendBulletMarker).
RAYOMD_COLD static void MakeBulletMarker(BulletMarker& marker, double size, int depth) {
    marker.size = size;
    marker.path.clear();
    const double r = size * 0.14;
    const double cx = size * 0.22;
    const double cy = size * 0.33;
    TailWriter out(marker.path, 64 + kOperandBytes * 16);
    if (depth >= 2) {
        const double half = size * 0.13;
        out.Fixed(cx - half);
        out.Lit(" ");
        out.Fixed(cy - half);
        out.Lit(" ");
        out.Fixed(half * 2.0);
        out.Lit(" ");
        out.Fixed(half * 2.0);
        out.Lit(" re f");
        return;
    }
    if (depth == 1) {
        out.Fixed(size * 0.07);
        out.Lit(" w ");
    }
    // Four Bezier quarters from the right, counterclockwise.
    const double k = r * 0.5523;
    const double points[4][6] = {
        { cx + r, cy + k, cx + k, cy + r, cx, cy + r },
        { cx - k, cy + r, cx - r, cy + k, cx - r, cy },
        { cx - r, cy - k, cx - k, cy - r, cx, cy - r },
        { cx + k, cy - r, cx + r, cy - k, cx + r, cy },
    };
    out.Fixed(cx + r);
    out.Lit(" ");
    out.Fixed(cy);
    out.Lit(" m");
    for (const auto& curve : points) {
        for (double value : curve) {
            out.Lit(" ");
            out.Fixed(value);
        }
        out.Lit(" c");
    }
    if (depth == 0) out.Lit(" h f");
    else out.Lit(" h S");
}

// The marker of a bullet list item at nesting `depth`, beside text of `size` on `baseline` from x,
// near-black or in `rgb`, the theme's text colour.
static void AppendBulletMarker(std::string& content, double x, double baseline, double size, int depth, std::string_view rgb) {
    RAYOMD_THREAD_OBJECT(BulletMarker[3], markers);
    if (depth > 2) depth = 2;
    BulletMarker& marker = markers[depth];
    if (marker.size != size) MakeBulletMarker(marker, size, depth);
    TailWriter out(content, 32 + kOperandBytes * 2 + rgb.size() + marker.path.size());
    out.Lit("q 1 0 0 1 ");
    out.Fixed(x);
    out.Lit(" ");
    out.Fixed(baseline);
    out.Lit(" cm ");
    if (rgb.empty()) {
        out.Lit(depth == 1 ? "0.08 G " : "0.08 g ");
    } else {
        out.Bytes(rgb.data(), rgb.size());
        out.Lit(depth == 1 ? " RG " : " rg ");
    }
    out.Bytes(marker.path.data(), marker.path.size());
    out.Lit(" Q\n");
}

// "00" to "FF": the four hex digits of a CID are two copies.
static constexpr std::array<char, 512> MakeHexPairs() {
    std::array<char, 512> pairs{};
    constexpr char digits[] = "0123456789ABCDEF";
    for (unsigned value = 0; value < 256; value++) {
        pairs[2 * value] = digits[value >> 4];
        pairs[2 * value + 1] = digits[value & 15];
    }
    return pairs;
}
static constexpr std::array<char, 512> kHexPairs = MakeHexPairs();

static RAYOMD_HOT_INLINE char* WriteHex4(char* out, uint16_t value) {
    memcpy(out, kHexPairs.data() + 2 * (value >> 8), 2);
    memcpy(out + 2, kHexPairs.data() + 2 * (value & 0xff), 2);
    return out + 4;
}

static void AppendHex4(std::string& out, uint16_t value) {
    char hex[4];
    WriteHex4(hex, value);
    out.append(hex, 4);
}

// '(' 0x28, ')' 0x29, '\\' 0x5C and CR 0x0D: the bytes a literal string escapes, as 1 in a table.
static constexpr std::array<uint8_t, 256> MakeLiteralEscapes() {
    std::array<uint8_t, 256> escapes{};
    escapes[0x28] = escapes[0x29] = escapes[0x5C] = escapes[0x0D] = 1;
    return escapes;
}
static constexpr std::array<uint8_t, 256> kLiteralEscapes = MakeLiteralEscapes();
static RAYOMD_HOT_INLINE bool NeedsLiteralEscape(uint8_t byte) {
    return kLiteralEscapes[byte] != 0;
}

class UsedCidSet {
public:
    // Lives on the heap only (KeptCidSet), allocated zeroed by calloc: the bit arrays are not
    // cleared again, and their pages stay untouched where no CID falls.
    UsedCidSet() {}
    static void* operator new(size_t size) { return AllocateZeroed(size); }
    static void operator delete(void* memory) noexcept { std::free(memory); }

    void Add(uint16_t cid) {
        uint64_t mask = 1ull << (cid & 63);
        uint64_t& word = bits[cid >> 6];
        if ((word & mask) != 0) return;
        word |= mask;
        values.push_back(cid);
        sorted = false;
    }

    // Whether WriteCidText copies code unit `unit` as its CID without a lookup: the font has a
    // glyph of its own for it, it is recorded, it is no high surrogate and neither byte needs
    // escaping. A CID shown for a character the font lacks is the code point too, but drawn as '?'
    // and counted as missing, so it is never plain.
    RAYOMD_HOT_INLINE bool IsPlain(uint16_t unit) const {
        return ((plain[unit >> 6] >> (unit & 63)) & 1) != 0;
    }
    void MarkPlain(uint16_t unit) { plain[unit >> 6] |= 1ull << (unit & 63); }

    // The recorded CIDs in ascending order. From kSortFromBits of them on, they are read off the
    // bits in order (1,024 words, a few instructions each, and one store a CID) instead of sorted:
    // a page of CJK text has thousands, which std::sort took 1.4 M instructions for.
    const CidList& Values() const {
        if (!sorted) {
            if (values.size() < kSortFromBits) std::sort(values.begin(), values.end());
            else ValuesFromBits();
            sorted = true;
        }
        return values;
    }
    // BuildSession (build_session.h): whether `cid` is recorded, and the CIDs in the order they were,
    // as they stay until Values() sorts them for the font.
    bool Has(uint16_t cid) const { return ((bits[cid >> 6] >> (cid & 63)) & 1) != 0; }
    const CidList& Recorded() const { return values; }

    // Empty again: the words of the CIDs it recorded, which hold every bit set, are cleared.
    void Clear() {
        for (uint16_t cid : values) {
            bits[cid >> 6] = 0;
            plain[cid >> 6] = 0;
        }
        values.clear();
        sorted = true;
        missing = 0;
        missingBmp = 0;
        fromRight = 0;
    }

    // Characters shown without a glyph of their own, as '?': those the font lacks and those
    // beyond the BMP.
    uint32_t missing = 0;
    // Those of them in the BMP, which a fallback font may have.
    uint32_t missingBmp = 0;
    // Whether one that runs from the right was met: the document is then laid out by RightLayout.
    uint32_t fromRight = 0;

private:
    static constexpr size_t kSortFromBits = 256;

    // `values` rewritten in ascending order from `bits`, which hold exactly its CIDs.
    RAYOMD_NOINLINE void ValuesFromBits() const {
        uint16_t* out = values.data();
        for (uint32_t word = 0; word < bits.size(); word++) {
            for (uint64_t set = bits[word]; set != 0; set &= set - 1) {
                *out++ = (uint16_t)(word * 64 + RayoMd::Text::Detail::LowestBit64(set));
            }
        }
    }

    std::array<uint64_t, 1024> bits;
    std::array<uint64_t, 1024> plain;
    mutable CidList values;
    mutable bool sorted = true;
};

// What a build has to show text that runs from the right (docs/development/native_rtl.md): the codes for it, for each of the
// document's faces a copy of its font that has them, by RightText's numbers, and which way what is being laid out goes. A
// document without such text has none.
struct RightLayout {
    RAYOMD_COLD explicit RightLayout(std::string_view source) : text(source) {}
    RAYOMD_COLD ~RightLayout() {}
    RightLayout(const RightLayout&) = delete;
    RightLayout& operator=(const RightLayout&) = delete;

    Internal::RightText text;
    std::unique_ptr<TtfFont> fonts[4];
    // Fonts for the letters that those lack, the first of them for all from the right that it has: /F6 and /F7.
    struct Script {
        std::shared_ptr<const TtfFont> original;
        std::unique_ptr<TtfFont> font;
        std::unique_ptr<UsedCidSet> cids;
    };
    static constexpr size_t kScripts = 2;
    static constexpr uint8_t kScriptFaces[kScripts] = { Internal::RightText::kScriptFace, Internal::RightText::kOtherFace };
    Script scripts[kScripts];
    const Script& ScriptOf(uint8_t face) const { return scripts[face != kScriptFaces[0]]; }
    static bool IsScript(uint8_t face) { return face >= kScriptFaces[0]; }
    Internal::TextWay declared = Internal::TextWay::None;    // the document's by its front matter, and by that or its first letter
    bool fromRight = false;

    // The blocks being drawn: those of the document, a quote or a list item.
    struct Ways {
        bool around = false;       // what holds them runs from the right, and so do those of them without a letter
        bool list = false;         // the block before was an item of kind `kind`, in a list that stands on the right with `listRight`
        bool listRight = false;
        Internal::BlockType kind = Internal::BlockType::Bullet;
        bool mirrored = false;     // where they began: the side, and the way of the block that holds them
        bool textRight = false;
    };
    Ways ways;
    std::vector<Ways> outer;
    bool textRight = false;        // the text of the block being drawn runs from the right
    bool childrenRight = false;    // what holds the blocks in it does: for an item its list
    bool cells = false;            // texts are cells of a table, each of which goes its own way
    // What the letters of a table's row take over a line's usual place, above its text and below (NoteRightCell).
    struct Row {
        double above = 0.0, below = 0.0;
    };
    Row row;
    std::vector<uint8_t> codeWays; // of a line being painted, tagged (RightText::WaysOf)
    std::wstring shown;            // words of it in one of `scripts`
    // Tagged, the pieces of a line are painted as they are read: of those next to each other on the page (StyledRun, StyledSpan)
    // where each stands, by its first code; and the way of the one being painted, 2 where a text goes both.
    struct Read {
        uint32_t first;
        uint32_t index;
        double x;
    };
    uint8_t paintWay = 2;
    struct {
        Ways ways;
        bool textRight = false, cells = false, mirrored = false;
    } foot;                        // the same for the notes at the foot of the page, or of the text while they are set
};

// The names of the fonts in a page's text by the numbers of RightText's faces.
constexpr char kFaceFonts[][5] = { "/F1 ", "/F2 ", "/F4 ", "/F5 ", "/F6 ", "", "/F7 " };

// The Unicode renderer's CID set, kept by each thread (see KeptBuffer): clearing the words of the
// CIDs a document used costs less than the 16 KB of zeros of a new set. A renderer made while
// another holds it gets a set of its own.
class KeptCidSet {
public:
    KeptCidSet() {
        Slot& slot = ThreadSlot();
        if (!slot.busy) {
            if (!slot.set) slot.set.reset(new UsedCidSet());
            slot.busy = true;
            set = slot.set.get();
        } else {
            own.reset(new UsedCidSet());
            set = own.get();
        }
    }
    ~KeptCidSet() {
        if (own) return;
        set->Clear();
        ThreadSlot().busy = false;
    }
    KeptCidSet(const KeptCidSet&) = delete;
    KeptCidSet& operator=(const KeptCidSet&) = delete;
    UsedCidSet& Get() const { return *set; }

private:
    struct Slot {
        std::unique_ptr<UsedCidSet> set;
        bool busy = false;
    };
    static Slot& ThreadSlot() {
        RAYOMD_THREAD_OBJECT(Slot, slot);
        return slot;
    }
    UsedCidSet* set = nullptr;
    std::unique_ptr<UsedCidSet> own;
};

// Writes the literal string "(..)" of `text`, two bytes a CID, high byte first, and records the
// CIDs. A parenthesis or a backslash takes a backslash before it and a CR is written as "\r", as a
// reader takes a CR in a literal string for LF; every other byte, NUL and LF too, stands for
// itself. Half the bytes of a hex string, and no digits to make. `out` must have room for
// CidTextBytes(text) characters, four a code unit at worst; returns the end.
static size_t CidTextBytes(std::wstring_view text) {
    return 2 + text.size() * 4;
}

// A CID's two bytes, high first, with a backslash before a parenthesis or a backslash and CR as
// "\r": the parentheses and backslashes of the text itself, and the characters whose high or low
// byte is one of those or CR (U+0D00..U+0DFF, U+2800..U+29FF, U+5C00..U+5CFF, U+xx28 and the like).
static char* WriteEscapedCid(char* out, uint16_t cid) {
    for (int shift = 8; shift >= 0; shift -= 8) {
        uint8_t byte = (uint8_t)(cid >> shift);
        if (NeedsLiteralEscape(byte)) {
            *out++ = '\\';
            if (byte == 0x0D) byte = 'r';
        }
        *out++ = (char)byte;
    }
    return out;
}

struct CidWritten {
    char* out;
    const wchar_t* at;
};

// WriteCidText for a code unit that is not plain: the code point at `at` (two units for a pair of
// surrogates), shown as CidForCodepoint shows it, counted when the font lacks it, recorded, and
// written with backslashes where its bytes need them. Marks the unit plain when it may be copied
// from now on. Out of line: a document comes here once a character, and for parentheses.
static RAYOMD_SHARED CidWritten WriteNewCid(char* out, const wchar_t* at, const wchar_t* end, const TtfFont& font,
    UsedCidSet& usedCids) {
    uint32_t cp = (uint16_t)*at++;
    const bool high = cp >= 0xD800 && cp <= 0xDBFF;
    if (high && at != end) {
        const uint32_t lo = (uint16_t)*at;
        if (lo >= 0xDC00 && lo <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            at++;
        }
    }
    const bool own = cp <= 0xffff && font.HasGlyph(cp);
    uint16_t cid = (uint16_t)cp;
    if (!own) {
        cid = CidForCodepoint(font, cp);
        usedCids.missing += cp >= 0x20;
        usedCids.missingBmp += cp >= 0x20 && cp <= 0xffff;
    }
    if (cp >= 0x0590 && (cp <= 0x08FF || cp >= 0xFB1D)) {
        // Hebrew to Arabic Extended-A, and the presentation forms.
        if (cp <= 0xFDFF || (cp >= 0xFE70 && cp <= 0xFEFC)) usedCids.fromRight = 1;
    }
    usedCids.Add(cid);
    if (own && !high && !NeedsLiteralEscape((uint8_t)(cid >> 8)) && !NeedsLiteralEscape((uint8_t)cid)) {
        usedCids.MarkPlain(cid);
    }
    return {WriteEscapedCid(out, cid), at};
}

static char* WriteCidText(char* out, const TtfFont& font, std::wstring_view text, UsedCidSet& usedCids) {
    *out++ = '(';
    const wchar_t* at = text.data();
    const wchar_t* const end = at + text.size();
    while (at != end) {
        const uint16_t unit = (uint16_t)*at;
        if (usedCids.IsPlain(unit)) {
            // High byte first, as one store.
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
            const uint16_t bytes = __builtin_bswap16(unit);
#else
            const uint16_t bytes = unit;
#endif
            memcpy(out, &bytes, 2);
            out += 2;
            at++;
        } else {
            const CidWritten next = WriteNewCid(out, at, end, font, usedCids);
            out = next.out;
            at = next.at;
        }
    }
    *out++ = ')';
    return out;
}

static std::string CidText(const TtfFont& font, const std::wstring& text, UsedCidSet& usedCids) {
    std::string out(CidTextBytes(text), '\0');
    out.resize((size_t)(WriteCidText(&out[0], font, text, usedCids) - out.data()));
    return out;
}

// Codes of a line of `right` as the operand of Tj, in a text object in `font` with the CIDs `cids`, face `face`; what other
// faces show after the name of their font at `size`.
RAYOMD_COLD static void AppendRightCodes(std::string& out, std::wstring_view line, const RightLayout& right, uint8_t face, const TtfFont& font,
    UsedCidSet& cids, double size) {
    // A face that a bold one takes a letter from is no other here: it has none of the CIDs' sets at hand.
    const auto faceOf = [&](size_t index) {
        const uint8_t shown = right.text.FaceOf(line[index], face);
        return RightLayout::IsScript(shown) ? shown : face;
    };
    uint8_t named = face;
    size_t at = 0;
    do {
        const uint8_t shown = at < line.size() ? faceOf(at) : face;
        size_t end = at;
        while (end < line.size() && faceOf(end) == shown) end++;
        if (at != 0) out += " Tj ";
        if (shown != named) {
            out += kFaceFonts[shown];
            AppendF(out, size);
            out += " Tf ";
            named = shown;
        }
        const bool script = RightLayout::IsScript(shown);
        out += CidText(script ? *right.ScriptOf(shown).font : font, std::wstring(line.substr(at, end - at)), script ? *right.ScriptOf(shown).cids : cids);
        at = end;
    } while (at < line.size());
}

// The TrueType fonts of a deck of slides (BuildDeck), /F1 to /F8 by their number: a family's faces and a
// monospaced one, each loaded when text first asks for it, and up to three fonts for the characters those
// lack, chosen when the first is met (Internal::kDocumentFonts). A style without a face of its own is drawn
// from the nearest. A character beyond the BMP has a code of the private use area, as codes have two bytes.
// With text from the right (SetRight) they are copies of those, which have its codes, and /F6 is the font for the
// letters that the regular one lacks, where there is one.
class DeckFonts {
public:
    enum : uint8_t { kRegular, kBold, kMono, kItalic, kBoldItalic, kSpare, kCount = Internal::kDocumentFonts };
    static constexpr uint8_t kAstral = kCount - 1;
    struct Choice {
        uint8_t font;
        bool twice;      // bold, drawn a little apart
        bool slanted;
    };

    // `text`: all that the deck shows; it outlives this.
    explicit DeckFonts(const std::string& text) : text_(text) {}

    void SetPath(uint8_t number, const std::string& path) { fonts_[number].path = path; }
    void SetFont(uint8_t number, std::shared_ptr<const TtfFont> font) { fonts_[number].font = std::move(font); }
    // The regular face and its glyphs are the renderer's.
    void Attach(const TtfFont& font, UsedCidSet& cids) {
        fonts_[kRegular].font = std::shared_ptr<const TtfFont>(std::shared_ptr<const TtfFont>(), &font);
        regularCids_ = &cids;
    }

    const TtfFont* Font(uint8_t number) const { return fonts_[number].font.get(); }
    UsedCidSet& Cids(uint8_t number) const { return number == kRegular ? *regularCids_ : *fonts_[number].cids; }
    // Whether font `number` has shown text.
    bool Used(uint8_t number) const { return Font(number) != nullptr && fonts_[number].cids != nullptr && !fonts_[number].cids->Values().empty(); }
    uint32_t Missing() const {
        uint32_t missing = regularCids_->missing;
        for (const Slot& slot : fonts_) missing += slot.cids != nullptr ? slot.cids->missing : 0;
        return missing + (right_ != nullptr ? right_->missing : 0);
    }
    // Whether a layout without SetRight has shown a letter from the right.
    RAYOMD_COLD bool NeedsRight() const {
        return right_ == nullptr && (regularCids_->fromRight != 0 || std::any_of(std::begin(fonts_), std::end(fonts_),
            [](const Slot& slot) { return slot.cids != nullptr && slot.cids->fromRight != 0; }));
    }
    // The deck is laid out again with `layout`, whose script font becomes one of these.
    RAYOMD_COLD void SetRight(RightLayout& layout);
    bool Right() const { return right_ != nullptr; }
    // Whether font `number` may show text.
    bool Loaded(uint8_t number) const { return fonts_[number].cids != nullptr; }
    // The number RightText has for the font of a style.
    RAYOMD_COLD uint8_t RightFace(unsigned face) { return RightFaceOf(Choose(face).font); }
    // A line of `text` alone in the codes that show it, in the order it is seen in.
    RAYOMD_COLD std::wstring Shown(std::string_view text, unsigned face) {
        std::wstring wide = Utf8ToWide(text);
        return right_ != nullptr ? right_->Line(wide, RightFace(face), Internal::Bidi::kAuto) : wide;
    }
    const std::string& Text() const { return text_; }
    // The font of a style (kFaceBold, kFaceItalic, kFaceCode of slide_flow.h), loaded.
    RAYOMD_COLD Choice Choose(unsigned face) {
        if ((face & 4) != 0) return { Load(kMono) ? kMono : kRegular, false, false };
        static constexpr uint8_t kStyles[4] = { kRegular, kBold, kItalic, kBoldItalic };
        const uint8_t wanted = kStyles[face & 3];
        if (wanted == kRegular || Load(wanted)) return { wanted, false, false };
        if (wanted == kBoldItalic) {
            if (Load(kBold)) return { kBold, false, true };
            if (Load(kItalic)) return { kItalic, true, false };
        }
        return { kRegular, (face & 1) != 0, (face & 2) != 0 };
    }
    // fn(choice, codes) for the parts of `text` that one font shows, in order. What no font has stays with the
    // style's own, which shows '?'; marks that only choose a character's form are left out then.
    template <typename Fn>
    RAYOMD_COLD void ForEachPart(std::wstring_view text, unsigned face, const Fn& fn) {
        const Choice own = Choose(face);
        const TtfFont& font = *Font(own.font);
        if (right_ == nullptr && std::all_of(text.begin(), text.end(), [&font](wchar_t unit) { return font.HasGlyph((uint16_t)unit); })) {
            if (!text.empty()) fn(own, text);
            return;
        }
        std::wstring part;
        Choice shown = own;
        ForEachCodepoint(text, [&](uint32_t cp) {
            Choice choice = own;
            const Internal::RightText::Code* const made = right_ != nullptr && cp <= 0xffff ? right_->Find((uint16_t)cp) : nullptr;
            if (made != nullptr) {
                const uint8_t number = FontOf(made->face);
                if (number != own.font) choice = { number, (face & 5) == 1, (face & 6) == 2 };
            } else if (cp > 0xffff || !font.HasGlyph(cp)) {
                choice = Other(own, face, cp);
                if (choice.font == own.font && ((cp >= 0x200B && cp <= 0x200F) || (cp >= 0xFE00 && cp <= 0xFE0F))) return;
            }
            if (choice.font != shown.font && !part.empty()) {
                fn(shown, std::wstring_view(part));
                part.clear();
            }
            shown = choice;
            if (cp <= 0xffff) {
                part += (wchar_t)cp;
            } else {
                part += (wchar_t)(0xD800 + ((cp - 0x10000) >> 10));
                part += (wchar_t)(0xDC00 + ((cp - 0x10000) & 0x3ff));
            }
        });
        if (!part.empty()) fn(shown, std::wstring_view(part));
    }
    RAYOMD_COLD double Width(std::wstring_view text, unsigned face) {
        double width = 0.0;
        ForEachPart(text, face, [&](const Choice& choice, std::wstring_view codes) { width += TextWidth(*Font(choice.font), codes, 1.0); });
        return width;
    }
    // Whether the regular and the bold font have all of `text`, and it is shown as it is.
    RAYOMD_COLD bool Covers(std::string_view text) {
        const std::wstring wide = Utf8ToWide(text);
        if (right_ != nullptr && !right_->Plain(wide)) return false;
        return std::all_of(wide.begin(), wide.end(), [this](wchar_t unit) {
            const uint16_t code = (uint16_t)unit;
            return code < 0x20 || (Font(kRegular)->HasGlyph(code) && (Font(kBold) == nullptr || Font(kBold)->HasGlyph(code)));
        });
    }
    // The characters beyond the BMP that the codes from kPrivate on of font kAstral stand for, ascending.
    const std::vector<uint32_t>& Astral() const { return astral_; }
    static constexpr uint16_t kPrivate = 0xE000;

private:
    struct Slot {
        std::string path;
        bool tried = false;
        std::shared_ptr<const TtfFont> font;
        std::unique_ptr<UsedCidSet> cids;
        std::shared_ptr<const TtfFont> original;    // what `font` is a copy of, with SetRight
    };
    bool Load(uint8_t number);
    void Copy(uint8_t number);
    // RightText's number for font `number`, and the other way round: a font of characters that others lack has one that no
    // document has, but for the script font.
    uint8_t RightFaceOf(uint8_t number) const {
        static constexpr uint8_t kFaces[kCount] = { 0, 1, Internal::RightText::kMonoFace, 2, 3, 7, 6, 0 };
        return number == kSpare && script_ ? Internal::RightText::kScriptFace : kFaces[number];
    }
    static uint8_t FontOf(uint8_t face) {
        static constexpr uint8_t kNumbers[Internal::RightText::kFaces] = { kRegular, kBold, kItalic, kBoldItalic, kSpare, kMono, kSpare + 1, kSpare };
        return kNumbers[face];
    }
    void Prepare();
    // The font for `cp`, which that of `own` lacks; for one beyond the BMP `cp` becomes its code. `own` when none has it.
    Choice Other(const Choice& own, unsigned face, uint32_t& cp);

    const std::string& text_;
    Slot fonts_[kCount];
    UsedCidSet* regularCids_ = nullptr;
    bool prepared_ = false;
    std::vector<uint32_t> astral_;
    Internal::RightText* right_ = nullptr;
    bool script_ = false;     // kSpare is the script font
};

static void AppendU16(std::string& out, uint16_t v) {
    out.push_back((char)((v >> 8) & 0xff));
    out.push_back((char)(v & 0xff));
}

static void AppendU32(std::string& out, uint32_t v) {
    out.push_back((char)((v >> 24) & 0xff));
    out.push_back((char)((v >> 16) & 0xff));
    out.push_back((char)((v >> 8) & 0xff));
    out.push_back((char)(v & 0xff));
}

static void SetU16(std::string& out, size_t off, uint16_t v) {
    if (off + 2 > out.size()) return;
    out[off] = (char)((v >> 8) & 0xff);
    out[off + 1] = (char)(v & 0xff);
}

static void SetU32(std::string& out, size_t off, uint32_t v) {
    if (off + 4 > out.size()) return;
    out[off] = (char)((v >> 24) & 0xff);
    out[off + 1] = (char)((v >> 16) & 0xff);
    out[off + 2] = (char)((v >> 8) & 0xff);
    out[off + 3] = (char)(v & 0xff);
}

// The TrueType checksum: the sum of the big-endian words of `data`, the last one padded with
// zeros. Whole words are one load each, swapped on a little-endian machine.
static uint32_t ChecksumBytes(const char* data, size_t size) {
    uint32_t sum = 0;
    size_t i = 0;
    for (; i + 4 <= size; i += 4) {
        uint32_t word;
        memcpy(&word, data + i, 4);
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        word = __builtin_bswap32(word);
#endif
        sum += word;
    }
    if (i < size) {
        uint32_t word = 0;
        for (int shift = 24; i < size; i++, shift -= 8) word |= (uint32_t)(unsigned char)data[i] << shift;
        sum += word;
    }
    return sum;
}

// The key of the font objects of a document: the font, then the CIDs it shows, high byte first.
static std::string MakeCidKey(const TtfFont& font, const CidList& used) {
    if (font.right != nullptr) return {};    // its codes are this build's own: nothing of it is kept
    const uint64_t identity = font.loadId;
    std::string key(sizeof(identity) + used.size() * 2, '\0');
    memcpy(&key[0], &identity, sizeof(identity));
    char* out = &key[sizeof(identity)];
    for (uint16_t cid : used) {
        *out++ = (char)((cid >> 8) & 0xff);
        *out++ = (char)(cid & 0xff);
    }
    return key;
}

// `name` with a subset tag in front, "ABCDEF+": six letters from the SHA-256 of the name and
// `used`, the glyphs the subset holds, so different subsets of a font get different names.
RAYOMD_COLD static std::string TaggedFontName(std::string_view name, std::string_view used) {
    std::string input;
    input.reserve(name.size() + used.size());
    input.append(name.data(), name.size());
    input.append(used.data(), used.size());
    const std::string digest = RayoMd::PdfSource::Sha256Hex(input);
    auto nibble = [](char hex) { return hex <= '9' ? hex - '0' : hex - 'a' + 10; };
    std::string tagged(7, '+');
    for (size_t index = 0; index < 6; index++) {
        tagged[index] = (char)('A' + (nibble(digest[index * 2]) * 16 + nibble(digest[index * 2 + 1])) % 26);
    }
    tagged.append(name.data(), name.size());
    return tagged;
}

// What the codes among `used` stand for in this build, as they are others' in another.
RAYOMD_COLD static void AppendCodeMeanings(const Internal::RightText& text, const CidList& used, std::string& out) {
    const auto add = [&out](uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) out += (char)(value >> shift);
    };
    for (const uint16_t cid : used) {
        const Internal::RightText::Code* const code = text.Find(cid);
        if (code == nullptr) continue;
        add(code->character);
        add((uint32_t)code->width << 16 | code->glyphCount);
        const Internal::RightText::Glyph* const glyphs = text.GlyphsOf(*code);
        for (size_t part = 0; part < code->glyphCount; part++) {
            add(glyphs[part].id);
            add((uint32_t)(uint16_t)glyphs[part].x << 16 | (uint16_t)glyphs[part].y);
        }
    }
}

// The name of a TrueType or OpenType font's subset: its PostScript name, tagged for the CIDs it
// shows, each high byte first.
RAYOMD_COLD static std::string SubsetFontName(const TtfFont& font, const CidList& used) {
    std::string cids(used.size() * 2, '\0');
    for (size_t index = 0; index < used.size(); index++) {
        cids[index * 2] = (char)(used[index] >> 8);
        cids[index * 2 + 1] = (char)used[index];
    }
    if (font.right != nullptr) AppendCodeMeanings(*font.right, used, cids);
    return TaggedFontName(font.postScriptName, cids);
}

static size_t DecimalDigits(size_t value) {
    size_t digits = 1;
    while (value >= 10) {
        value /= 10;
        digits++;
    }
    return digits;
}

// Writes `value`'s decimal digits so that they end at `end`, two a copy.
static RAYOMD_HOT_INLINE void WriteDigitsBackward(char* end, size_t value) {
    while (value >= 100) {
        end -= 2;
        memcpy(end, RayoMd::Text::Detail::kDigitPairs + 2 * (value % 100), 2);
        value /= 100;
    }
    if (value >= 10) {
        memcpy(end - 2, RayoMd::Text::Detail::kDigitPairs + 2 * value, 2);
    } else {
        end[-1] = (char)('0' + value);
    }
}

// A payload that BuildInto writes straight into the file, instead of copying it from a buffer.
class PdfPayloadWriter {
public:
    virtual void Write(char* out) const = 0;

protected:
    ~PdfPayloadWriter() = default;
};

// The bytes left before each page's content as it is rendered (StartPageContent): the gaps the
// thread's last build had BuildInto fill (the header and the objects before the first page, between
// pages the objects of the page before and the next stream's head). Whenever these come out as long
// again, as on every build of a preview being edited or of --bench, the content stays where it was
// rendered; otherwise BuildInto moves it, as it moved every page's before. Off for --black-text and
// --compress, which read the pages' streams as one run (PdfObjects::LeaveGaps).
static thread_local const std::vector<size_t>* g_pageGaps = nullptr;

// Where the PDF this thread builds may leave large image streams instead of copying them into the file (BuildPdf
// into RayoMd::File::Pieces); null for one string, and for a PDF whose /ID is made of its bytes.
static thread_local RayoMd::File::Pieces* g_output = nullptr;

// The gap left before page `page`'s content: its start less the end of the page before.
static size_t PageGapBefore(size_t page) {
    constexpr size_t kMaxPageGap = 64u * 1024u * 1024u;   // a guess, not a reason to hold that much
    const std::vector<size_t>* const gaps = g_pageGaps;
    return gaps != nullptr && page < gaps->size() && (*gaps)[page] <= kMaxPageGap ? (*gaps)[page] : 0;
}

// A new page's content starts after its gap (NewPage). The gap's last byte is the one a page's
// content would follow without a gap, the last of the page before, or a line feed before the first
// page (whose content would start the empty buffer): PDF/UA's marked content starts a line after
// a byte other than a line feed (StructTree::NewLine), and must see what it sees without gaps.
static RAYOMD_HOT_INLINE void StartPageContent(std::string& content, std::vector<size_t>& pageStarts) {
    const size_t gap = PageGapBefore(pageStarts.size());
    if (gap != 0) {
        const size_t before = content.size();
        ResizeForOverwrite(content, before + gap);
        content[before + gap - 1] = before != 0 ? content[before - 1] : '\n';
    }
    pageStarts.push_back(content.size());
}

class PdfObjects {
public:
    // The object table is kept from export to export (KeptBuffer), emptied, and so are the gaps.
    PdfObjects() {
        KeptBuffer<std::vector<Object>>::Take(objects);
        KeptBuffer<std::vector<size_t>, 2>::Take(gaps);
        objects.clear();
    }
    ~PdfObjects() {
        objects.clear();
        KeptBuffer<std::vector<Object>>::Give(objects, KeptBytes(objects));
        if (g_pageGaps == &gaps) g_pageGaps = nullptr;
        KeptBuffer<std::vector<size_t>, 2>::Give(gaps, KeptBytes(gaps));
    }
    PdfObjects(const PdfObjects&) = delete;
    PdfObjects& operator=(const PdfObjects&) = delete;

    // The pages rendered from now on on this thread leave the gaps the thread's last build that did
    // this had before their content, and BuildInto keeps this build's for the next.
    void LeaveGaps() { g_pageGaps = &gaps; }

    int Reserve() {
        objects.emplace_back();
        return (int)objects.size();
    }

    int Add(const std::string& body) {
        objects.emplace_back();
        objects.back().head = body;
        return (int)objects.size();
    }

    int Add(std::string&& body) {
        objects.emplace_back();
        objects.back().head = std::move(body);
        return (int)objects.size();
    }

    void Set(int id, std::string&& body) {
        if (Object* object = At(id)) {
            *object = Object();
            object->head = std::move(body);
        }
    }

    // The View forms below reference their payload instead of copying it. The caller keeps
    // that memory alive and unchanged until BuildInto has run: image data and the font file
    // are then written exactly once, straight into the final buffer.

    int Count() const { return (int)objects.size(); }

    // The whole object body is `body`.
    void SetView(int id, std::string_view body) {
        if (Object* object = At(id)) {
            *object = Object();
            object->view = body;
        }
    }

    // A new object whose whole body is `body`.
    int AddView(std::string_view body) {
        objects.emplace_back();
        objects.back().view = body;
        return (int)objects.size();
    }

    // A stream object whose dictionary text, up to and including "stream\n", is `head`.
    void SetStreamView(int id, std::string&& head, std::string_view data) {
        if (Object* object = At(id)) {
            *object = Object();
            object->head = std::move(head);
            object->view = data;
            object->stream = true;
        }
    }

    int AddStreamView(const std::string& dict, std::string_view data) {
        objects.emplace_back();
        Object& object = objects.back();
        object.head = StreamHead(dict, data.size());
        object.view = data;
        object.stream = true;
        return (int)objects.size();
    }

    // Fills in a reserved object, for the copies of PDF pages: `head` and the data after it, a stream's or none.
    RAYOMD_COLD void Fill(int id, std::string&& head, std::string_view data, bool stream) {
        Object& object = objects[(size_t)id - 1];
        object.head.swap(head);
        object.view = data;
        object.stream = stream;
    }
    // Makes the large streams among the objects behind the first `before` pieces of `output`, as AddStreamApart does.
    // `keeper` keeps the bytes of all.
    RAYOMD_COLD void MoveApart(size_t before, RayoMd::File::Pieces& output, const std::shared_ptr<const void>& keeper) {
        for (size_t i = before; i < objects.size(); i++) {
            std::string_view& data = objects[i].view;
            if (!objects[i].stream || data.size() < RayoMd::File::Pieces::kLeastApart) continue;
            apart = &output;
            RayoMd::File::Pieces::Piece piece;
            piece.at = i + 1;
            piece.held = data;
            piece.keeper = keeper;
            output.Add(std::move(piece));
            data = {};
        }
    }

    // A stream object whose payload becomes a piece of `output`, the buffer BuildInto is given the bytes of. Added
    // in the order of the objects.
    RAYOMD_COLD int AddStreamApart(const std::string& dict, RayoMd::File::Pieces& output, RayoMd::File::Pieces::Piece&& payload) {
        apart = &output;
        objects.emplace_back();
        objects.back().head = StreamHead(dict, (size_t)payload.Size());
        objects.back().stream = true;
        payload.at = objects.size();   // the object, until BuildInto (PlaceApart)
        output.Add(std::move(payload));
        return (int)objects.size();
    }

    // A stream object whose payload already lies in the buffer BuildInto assembles the file
    // in, at [offset, offset + length). Page content is rendered straight into that buffer.
    // The payloads are added in the order they lie in the buffer.
    int AddStreamInPlace(const std::string& dict, size_t offset, size_t length) {
        objects.emplace_back();
        Object& object = objects.back();
        object.head = StreamHead(dict, length);
        object.inPlaceOffset = offset;
        object.inPlaceBytes = length;
        object.inPlace = true;
        object.stream = true;
        return (int)objects.size();
    }

    // A stream object whose payload of `length` bytes `writer` writes in BuildInto, where it
    // lies in the file. The writer outlives BuildInto.
    void SetStreamWriter(int id, std::string&& head, size_t length, const PdfPayloadWriter& writer) {
        if (Object* object = At(id)) {
            *object = Object();
            object->head = std::move(head);
            object->writer = &writer;
            object->inPlaceBytes = length;
            object->stream = true;
        }
    }

    // Copies `data`; for small payloads that do not outlive the call.
    int AddStream(const std::string& dict, const std::string& data) {
        std::string body = StreamHead(dict, data.size());
        body.reserve(body.size() + data.size() + 10);
        body += data;
        body += "\nendstream";
        return Add(std::move(body));
    }

    // Assembles the file in `pdf`, which holds the in-place payloads and nothing else but the
    // gaps left before them (LeaveGaps).
    //
    // The in-place payloads lie in the order of their objects and so do their places in the file.
    // Those that go towards the front are moved first, from the first to the last; then the file
    // is written from its last object to its first, each in-place payload that goes towards the
    // end moved before the text in front of it: none overwrites a payload that has not been moved
    // yet. A payload whose gap was what the file puts before it does not move. A buffer the caller
    // reuses for the next export is assembled without any allocation.
    // With `fileId` the trailer gets an /ID of the file's body, which PDF/A requires. After
    // LeaveGaps, `gaps` gets the bytes the file puts before each in-place payload after the one
    // before it (before the first: from the file's start), which would have left it in place.
    void BuildInto(int rootId, int infoId, std::string& pdf, bool pdf20 = false, bool fileId = false) const {
        constexpr size_t kHeaderBytes = 15;
        constexpr size_t kObjectOpenBytes = 7;      // " 0 obj\n"
        constexpr size_t kStreamCloseBytes = 10;    // "\nendstream"
        constexpr size_t kObjectCloseBytes = 8;     // "\nendobj\n"
        const size_t count = objects.size();

        std::vector<size_t> offsets;    // kept from export to export (KeptBuffer)
        KeptBuffer<std::vector<size_t>, 1>::Take(offsets);
        offsets.assign(count + 1, 0);
        std::vector<size_t>* const next = g_pageGaps == &gaps ? &gaps : nullptr;
        if (next != nullptr) next->clear();
        size_t position = kHeaderBytes;
        size_t unmoved = 0;         // end of the in-place payloads of the objects seen so far
        size_t placed = 0;          // and the end of their places in the file
        bool movable = true;
        bool towardFront = false;   // an in-place payload goes to an earlier place
        for (size_t i = 0; i < count; i++) {
            const Object& object = objects[i];
            offsets[i + 1] = position;
            const size_t payloadAt = position + DecimalDigits(i + 1) + kObjectOpenBytes + object.head.size();
            if (object.inPlace) {
                const size_t payloadEnd = object.inPlaceOffset + object.inPlaceBytes;
                if (object.inPlaceOffset < unmoved || payloadEnd > pdf.size()) movable = false;
                unmoved = payloadEnd;
                towardFront = towardFront || payloadAt < object.inPlaceOffset;
                if (next != nullptr) next->push_back(payloadAt - placed);
                placed = payloadAt + object.inPlaceBytes;
            }
            position = payloadAt + PayloadBytes(object) + (object.stream ? kStreamCloseBytes : 0) + kObjectCloseBytes;
        }
        const size_t xref = position;
        // The same in the file, where payloads that are pieces of the output lie between.
        const std::vector<size_t>* listed = &offsets;
        size_t listedXref = xref;
        std::vector<size_t> shifted;
        if (apart != nullptr) {
            shifted = offsets;
            listedXref += PlaceApart(shifted, kObjectOpenBytes);
            listed = &shifted;
        }
        char id[32];
        memset(id, '0', sizeof(id));
        const size_t total = xref + WriteTail(nullptr, *listed, listedXref, rootId, infoId, fileId ? id : nullptr);

        // A buffer far larger than this file needs is given back, and payloads that do not
        // lie in rendering order cannot be moved in place: both cases assemble the file in
        // a new buffer and read the payloads from the old one.
        constexpr size_t kRetentionFloor = 4u * 1024u * 1024u;
        const size_t wanted = total + 64 * 1024;
        std::string rendered;
        const bool relocate = !movable || (pdf.capacity() > kRetentionFloor && wanted < pdf.capacity() / 4);
        if (relocate) {
            rendered.swap(pdf);
            pdf.reserve(wanted);
            ResizeForOverwrite(pdf, total);     // every byte of it is written below
        } else if (total > pdf.size()) {
            ResizeForOverwrite(pdf, total);     // likewise; gaps larger than needed leave it longer
        }
        char* const base = &pdf[0];
        // Payloads that move towards the front, from the first.
        if (towardFront && !relocate) {
            for (size_t i = 0; i < count; i++) {
                const Object& object = objects[i];
                if (!object.inPlace) continue;
                char* const payload = base + offsets[i + 1] + DecimalDigits(i + 1) + kObjectOpenBytes + object.head.size();
                if (payload < base + object.inPlaceOffset) memmove(payload, base + object.inPlaceOffset, object.inPlaceBytes);
            }
        }

        WriteTail(base + xref, *listed, listedXref, rootId, infoId, fileId ? id : nullptr);
        for (size_t i = count; i-- > 0;) {
            const Object& object = objects[i];
            char* const at = base + offsets[i + 1];
            const size_t idDigits = DecimalDigits(i + 1);
            char* const payload = at + idDigits + kObjectOpenBytes + object.head.size();
            const size_t payloadBytes = PayloadBytes(object);
            if (object.inPlace) {
                if (relocate) {
                    if (object.inPlaceOffset + payloadBytes <= rendered.size()) {
                        memcpy(payload, rendered.data() + object.inPlaceOffset, payloadBytes);
                    } else {
                        memset(payload, ' ', payloadBytes);
                    }
                } else if (payload > base + object.inPlaceOffset) {
                    // Towards the end; its old place may overlap the object's opening text.
                    memmove(payload, base + object.inPlaceOffset, payloadBytes);
                }
            } else if (object.writer) {
                object.writer->Write(payload);
            } else if (payloadBytes != 0) {
                memcpy(payload, object.view.data(), payloadBytes);
            }
            WriteDigitsBackward(at + idDigits, i + 1);
            memcpy(at + idDigits, " 0 obj\n", kObjectOpenBytes);
            memcpy(at + idDigits + kObjectOpenBytes, object.head.data(), object.head.size());
            char* cursor = payload + payloadBytes;
            if (object.stream) {
                memcpy(cursor, "\nendstream", kStreamCloseBytes);
                cursor += kStreamCloseBytes;
            }
            memcpy(cursor, "\nendobj\n", kObjectCloseBytes);
        }
        memcpy(base, pdf20 ? "%PDF-2.0\n%\xE2\xE3\xCF\xD3\n" : "%PDF-1.7\n%\xE2\xE3\xCF\xD3\n", kHeaderBytes);
        if (pdf.size() != total) ResizeForOverwrite(pdf, total);
        if (fileId) {
            // The identifier is that of everything before the cross-reference table.
            Internal::FileIdentifier(std::string_view(base, xref), id);
            WriteTail(base + xref, offsets, xref, rootId, infoId, id);
        }
        KeptBuffer<std::vector<size_t>, 1>::Give(offsets, KeptBytes(offsets));
    }

private:
    struct Object {
        std::string head;           // owned text of the object, or the stream dictionary
        std::string_view view;      // referenced payload written after `head`
        size_t inPlaceOffset = 0;   // in-place payload: where it lies in the output buffer
        size_t inPlaceBytes = 0;    // the size of an in-place or a written payload
        const PdfPayloadWriter* writer = nullptr;   // writes the payload in BuildInto
        bool inPlace = false;
        bool stream = false;        // "\nendstream" follows the payload
    };

    // Gives the output's pieces, which name their objects, their places in its own bytes, and `offsets`, those of the
    // objects there, what they are in the file. Returns the bytes of the pieces.
    RAYOMD_COLD size_t PlaceApart(std::vector<size_t>& offsets, size_t openBytes) const {
        size_t before = 0;
        auto piece = apart->pieces.begin();
        for (size_t id = 1; id < offsets.size(); id++) {
            if (piece != apart->pieces.end() && piece->at == id) {
                piece->at = offsets[id] + DecimalDigits(id) + openBytes + objects[id - 1].head.size();
                offsets[id] += before;
                before += (size_t)piece->Size();
                ++piece;
            } else {
                offsets[id] += before;
            }
        }
        return before;
    }

    Object* At(int id) {
        return id > 0 && id <= (int)objects.size() ? &objects[(size_t)id - 1] : nullptr;
    }

    static size_t PayloadBytes(const Object& object) {
        return object.inPlace || object.writer ? object.inPlaceBytes : object.view.size();
    }

    static std::string StreamHead(const std::string& dict, size_t length) {
        std::string head;
        head.reserve(dict.size() + 48);
        AppendLit(head, "<< ");
        head += dict;
        AppendLit(head, " /Length ");
        AppendSize(head, length);
        AppendLit(head, " >>\nstream\n");
        return head;
    }

    // The cross-reference table and the trailer. Returns their size; with `out` null
    // nothing is written, so one function both measures and writes them.
    size_t WriteTail(char* out, const std::vector<size_t>& offsets, size_t xref, int rootId, int infoId,
        const char* fileId = nullptr) const {
        size_t size = 0;
        // Always inlined: left to GCC, how many of its calls it inlined moved with unrelated code.
        auto text = [&](std::string_view value) RAYOMD_HOT_LAMBDA {
            if (out) memcpy(out + size, value.data(), value.size());
            size += value.size();
        };
        auto number = [&](size_t value) {
            const size_t digits = DecimalDigits(value);
            if (out) std::to_chars(out + size, out + size + digits, value);
            size += digits;
        };
        const size_t count = objects.size();
        text("xref\n0 ");
        number(count + 1);
        text("\n0000000000 65535 f \n");
        // One fixed-width entry per object: ten digits of the offset, then " 00000 n \n".
        if (out) {
            char* entry = out + size;
            for (size_t i = 1; i <= count; i++, entry += 20) {
                size_t offset = offsets[i];
                for (int pair = 4; pair >= 0; pair--) {
                    memcpy(entry + 2 * pair, RayoMd::Text::Detail::kDigitPairs + 2 * (offset % 100), 2);
                    offset /= 100;
                }
                memcpy(entry + 10, " 00000 n \n", 10);
            }
        }
        size += count * 20;
        text("trailer\n<< /Size ");
        number(count + 1);
        text(" /Root ");
        number((size_t)rootId);
        if (infoId != 0) {
            text(" 0 R /Info ");
            number((size_t)infoId);
        }
        text(" 0 R");
        if (fileId) {
            text(" /ID [<");
            text(std::string_view(fileId, 32));
            text("> <");
            text(std::string_view(fileId, 32));
            text(">]");
        }
        text(" >>\nstartxref\n");
        number(xref);
        text("\n%%EOF\n");
        return size;
    }

    std::vector<Object> objects;
    RayoMd::File::Pieces* apart = nullptr;   // where payloads lie that AddStreamApart took
    mutable std::vector<size_t> gaps;   // LeaveGaps: the last build's, then this one's
};

// --compress: a thread's encoder tables and output buffer, kept from export to export so a
// batch worker allocates them once.
struct FlateWork {
    RayoMd::Flate::Scratch scratch;
    std::string out;
};

RAYOMD_COLD static FlateWork& ThreadFlateWork() {
    RAYOMD_THREAD_OBJECT(FlateWork, work);
    return work;
}

// `data` FlateDecode-compressed into work.out. Returns its size, or 0 when the stream would not
// be smaller with its dictionary's "/Filter /FlateDecode " added; `data` then stays as it is.
RAYOMD_COLD static size_t Deflate(std::string_view data, FlateWork& work) {
    constexpr size_t kFilterBytes = 21;
    if (data.size() > RayoMd::Flate::kMaxInput) return 0;
    const size_t bound = RayoMd::Flate::ZlibBound(data.size());
    if (work.out.size() < bound) work.out.resize(bound);
    const size_t size = RayoMd::Flate::ZlibCompress(data, reinterpret_cast<uint8_t*>(&work.out[0]), work.scratch);
    return size + kFilterBytes < data.size() ? size : 0;
}

// A thread does not keep the output buffer of a large stream.
RAYOMD_COLD static void TrimFlateWork(FlateWork& work) {
    constexpr size_t kRetainedBytes = 4u * 1024u * 1024u;
    if (work.out.capacity() > kRetainedBytes) std::string().swap(work.out);
}

// --compress: every page's content stream FlateDecode-compressed where that makes it smaller.
// `pdfBytes` holds the streams and nothing else, page k's from starts[k]. They are moved together
// at the front, none longer than before, so none overwrites one not yet read; `starts` and
// `flate` then say where each lies and whether it is compressed.
RAYOMD_COLD static void CompressPageContents(std::string& pdfBytes, std::vector<size_t>& starts, std::vector<bool>& flate) {
    if (starts.empty()) return;
    FlateWork& work = ThreadFlateWork();
    flate.assign(starts.size(), false);
    size_t write = starts[0];
    bool cancelled = false;   // the pages after a cancel are kept as they are: the PDF is dropped
    for (size_t page = 0; page < starts.size(); page++) {
        const size_t start = starts[page];
        const size_t end = page + 1 < starts.size() ? starts[page + 1] : pdfBytes.size();
        cancelled = cancelled || BuildCancelled();
        const size_t packed = cancelled ? 0 : Deflate(std::string_view(pdfBytes.data() + start, end - start), work);
        starts[page] = write;
        if (packed != 0) {
            memcpy(&pdfBytes[write], work.out.data(), packed);
            write += packed;
            flate[page] = true;
        } else {
            memmove(&pdfBytes[write], pdfBytes.data() + start, end - start);
            write += end - start;
        }
    }
    pdfBytes.resize(write);
    TrimFlateWork(work);
}

// --compress: `data` FlateDecode-compressed into `storage` when that makes it smaller.
RAYOMD_COLD static bool CompressPayload(std::string_view data, std::string& storage) {
    FlateWork& work = ThreadFlateWork();
    const size_t packed = Deflate(data, work);
    if (packed != 0) storage.assign(work.out.data(), packed);
    TrimFlateWork(work);
    return packed != 0;
}

// The stream object `id` with the payload `data`, referenced, not copied. With `compress` the
// payload is compressed into `storage`, which then has to outlive BuildInto, where that makes
// it smaller.
static void SetPayloadStream(PdfObjects& pdf, int id, std::string_view data, bool compress, std::string& storage) {
    std::string head;
    head.reserve(48);
    if (compress && CompressPayload(data, storage)) {
        data = storage;
        AppendLit(head, "<< /Filter /FlateDecode /Length ");
    } else {
        AppendLit(head, "<< /Length ");
    }
    AppendSize(head, data.size());
    AppendLit(head, " >>\nstream\n");
    pdf.SetStreamView(id, std::move(head), data);
}

using Internal::kMaxImageBytes;   // image_source.h
constexpr size_t kMaxDecodedImageBytes = 96u * 1024u * 1024u;
// From this many pixels a re-encoded PNG's rows are compressed by helper threads as it is decoded.
constexpr size_t kImageThreadPixels = size_t(1) << 18;

// The pixels the images of one build may decode in all (DecodeBudget): 2^30, 42 images of the
// largest size one decode takes (kMaxDecodedImageBytes, 25 Mpx), or 200 transparent full-screen
// screenshots of a 5-Mpx display. Past it an image is not decoded and shows its alt text; without
// it a 16 MiB SVG of 110 data: PNGs of 100 KB, each 25 Mpx of one colour, took 7.5 s and 2.8
// Gpx of inflating and re-encoding, again for every build of a preview (2026-10-15).
constexpr uint64_t kDecodeBudgetPixels = uint64_t(1) << 30;

// What the images of one build (an ImageRegistry) may still decode: a PNG that is re-encoded
// (BuildDecodedPngImage, also when the persistent cache has its streams) or an image WIC decodes is
// charged its pixels before its pixels are read, and an image taken from the process's caches the
// pixels its decode was charged (PdfImage::decodedPixels), so a document shows the same images
// whichever of them a cache holds.
class DecodeBudget {
public:
    // Takes `pixels`, or nothing and false when fewer are left; `refused` then says so until the
    // next decode starts (DecodeImageBytes).
    bool Take(uint64_t pixels) {
        if (pixels > left) {
            refused = true;
            return false;
        }
        left -= pixels;
        return true;
    }

    bool refused = false;

private:
    uint64_t left = kDecodeBudgetPixels;
};

// With `metadata` false the caller writes the XMP metadata, with the reversible profile's
// properties: a PDF/A file has one packet for both.
static void AddReversibleSource(PdfObjects& pdf, std::string& catalog, const std::string& markdown, bool metadata = true,
    bool described = false) {
    std::string sourceDictionary = "/Type /EmbeddedFile /Subtype /text#2Fmarkdown /Params << /Size ";
    AppendSize(sourceDictionary, markdown.size());
    sourceDictionary += " >>";
    int sourceId = pdf.AddStreamView(sourceDictionary, markdown);

    std::string fileSpec;
    fileSpec.reserve(144);
    fileSpec += "<< /Type /Filespec /F (source.md) /UF (source.md) /EF << /F ";
    AppendInt(fileSpec, sourceId);
    fileSpec += " 0 R /UF ";
    AppendInt(fileSpec, sourceId);
    fileSpec += described ? " 0 R >> /Desc (Markdown source) /AFRelationship /Source >>" : " 0 R >> /AFRelationship /Source >>";
    int fileSpecId = pdf.Add(std::move(fileSpec));

    if (metadata) {
        const std::string xmp = RayoMd::PdfSource::BuildXmpMetadata(markdown, RAYOMD_VERSION);
        catalog += " /Metadata ";
        AppendInt(catalog, pdf.AddStream("/Type /Metadata /Subtype /XML", xmp));
        catalog += " 0 R";
    }
    catalog += " /Names << /EmbeddedFiles << /Names [(source.md) ";
    AppendInt(catalog, fileSpecId);
    catalog += " 0 R] >> >> /AF [";
    AppendInt(catalog, fileSpecId);
    catalog += " 0 R]";
}


struct PdfImage {
    std::string stream;
    std::string maskStream;
    std::string colorSpace = "/DeviceRGB";
    std::string filter;
    std::string decodeParms;
    std::string maskFilter;
    std::string maskDecodeParms;
    int width = 0;
    int height = 0;
    int bitsPerComponent = 8;
    // A JPEG that is to be turned (EXIF's orientation, 2 to 8) or was reduced (PhotoFitter) is drawn by a form
    // (ImageRegistry::AsShown) of this size in pixels; 0 for every other image.
    int shownWidth = 0;
    int shownHeight = 0;
    uint8_t orientation = 1;
    // The pixels decoding this image took from the build's DecodeBudget: 0 for one whose bytes go
    // into the PDF as they are (a JPEG, a PNG without transparency) or an SVG form.
    uint32_t decodedPixels = 0;
    // An SVG drawn as a form XObject (svg.h) instead of pixels; its size above in pixels at 96 dpi.
    std::shared_ptr<const Internal::SvgForm> svg;
    // A JPEG that is read when the PDF is written, instead of `stream` (ImageRegistry::LeaveUnread).
    std::shared_ptr<const RayoMd::File::KeptFile> file;
};

using SharedPdfImage = std::shared_ptr<const PdfImage>;

using Internal::SharedUrl;

// Adds the rectangle of link text that starts at x on `baseline` and is `width` wide. A piece
// of the same link that goes on where the last one ended (link text in several styles)
// extends it, so a link is one annotation per line.
static void AddLinkRect(std::vector<LinkRect>& links, double x, double baseline, double width, double size,
    const SharedUrl& url) {
    const double y1 = baseline - 1.0;
    const double y2 = baseline + size * 1.05;
    if (!links.empty()) {
        LinkRect& last = links.back();
        if (last.x2 == x && last.y1 == y1 && last.y2 == y2 && last.url == url) {
            last.x2 = x + width;
            return;
        }
    }
    links.push_back({ x, y1, x + width, y2, url });
}

// The parse a paragraph's runs (StyledRuns, AsciiRuns) come from: a number no other parse of the
// process has, so that a view of a link target in it and the parse name one target (RunLinkUrls).
static uint64_t NextRunsParse() {
    static std::atomic<uint64_t> parses{ 0 };
    return parses.fetch_add(1, std::memory_order_relaxed) + 1;
}

// Page footnotes: one paragraph's parse traded for another's (the renderers' SwapFootBuffers).
RAYOMD_COLD static void SwapInlineRuns(Internal::InlineRuns& a, Internal::InlineRuns& b) {
    a.text.swap(b.text);
    a.urls.swap(b.urls);
    a.runs.swap(b.runs);
    std::swap(a.scripts, b.scripts);
}

// The targets of the links the runs of a paragraph draw, each copied once into a SharedUrl that
// all its rectangles share: a run's target is a view into its paragraph's parse, and a link over
// many lines draws one rectangle a line. Copied for each, a long target over long link text took
// gigabytes for a few megabytes of Markdown.
class RunLinkUrls {
public:
    const SharedUrl& Get(std::string_view url, uint64_t parse) {
        if (url.data() != data || url.size() != last.size() || parse != lastParse) Copy(url, parse);
        return last;
    }

private:
    RAYOMD_NOINLINE void Copy(std::string_view url, uint64_t parse) {
        last = SharedUrl(url);
        data = url.data();
        lastParse = parse;
    }

    SharedUrl last;
    const char* data = nullptr;
    uint64_t lastParse = 0;
};

// Where a document's images come from and their bytes: image_source.cpp, which every output format
// shares.
using Internal::IsHttpUrl;
using Internal::LocalImagePolicy;
using Internal::ReadLocalImageFile;
using Internal::TryCanonicalForPolicy;
using Internal::UrlFetchBudget;
using Internal::FetchUrlBytes;
#ifdef _WIN32
using Internal::DirectLocalImageResult;
using Internal::ReadLocalImageHandle;
using Internal::WinLocalImageFile;
#endif

static char* WriteEscapedLiteral(char* out, std::string_view text);

// Paths of UTF-8 names and back without exceptions (file_io.h): the standard library's filesystem::u8path and
// path::u8string threw on Windows for invalid UTF-8 in a document's image path or link and for an
// unpaired surrogate in a file name, which ended the process.
using RayoMd::File::PathFromUtf8;
using RayoMd::File::PathToUtf8;

static void AppendHexByte(std::string& out, uint8_t value) {
    static const char* h = "0123456789ABCDEF";
    out.push_back(h[(value >> 4) & 0xf]);
    out.push_back(h[value & 0xf]);
}

static std::string HexBytes(const std::string& bytes) {
    std::string out;
    out.reserve(bytes.size() * 2 + 2);
    out.push_back('<');
    for (unsigned char c : bytes) AppendHexByte(out, c);
    out.push_back('>');
    return out;
}

// The size of an image file (ImagePixelSize); and for `image` the orientation a JPEG's EXIF says, with the size of the upright
// picture where it is another than the file's.
static bool ReadPixelSize(std::string_view bytes, uint32_t& width, uint32_t& height, PdfImage& image) {
    if (!Internal::ImagePixelSize(bytes, width, height, image.orientation)) return false;
    if (image.orientation == 1) return true;
    image.shownWidth = (int)(image.orientation >= 5 ? height : width);
    image.shownHeight = (int)(image.orientation >= 5 ? width : height);
    return true;
}
static void ReadOrientation(std::string_view bytes, PdfImage& image) {
    uint32_t width = 0;
    uint32_t height = 0;
    ReadPixelSize(bytes, width, height, image);
}

// What the header of a JPEG that goes into a PDF as it is tells of it.
static bool ReadJpegHeader(std::string_view text, PdfImage& image) {
    const auto* const bytes = reinterpret_cast<const uint8_t*>(text.data());
    const size_t size = text.size();
    if (size < 4 || bytes[0] != 0xff || bytes[1] != 0xd8) return false;

    size_t i = 2;
    bool told = false;   // an APP1 segment, where EXIF has the orientation
    while (i + 3 < size) {
        while (i < size && bytes[i] != 0xff) i++;
        while (i < size && bytes[i] == 0xff) i++;
        if (i >= size) break;

        uint8_t marker = bytes[i++];
        if (marker == 0xd9 || marker == 0xda) break;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (i + 2 > size) return false;

        uint16_t length = (uint16_t)((bytes[i] << 8) | bytes[i + 1]);
        if (length < 2 || i + length > size) return false;

        bool sof = (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc);
        if (sof) {
            if (length < 8) return false;
            int precision = bytes[i + 2];
            int height = (bytes[i + 3] << 8) | bytes[i + 4];
            int width = (bytes[i + 5] << 8) | bytes[i + 6];
            int components = bytes[i + 7];
            if (precision != 8 || width <= 0 || height <= 0) return false;
            if (components == 1) image.colorSpace = "/DeviceGray";
            else if (components == 3) image.colorSpace = "/DeviceRGB";
            else return false;

            image.width = width;
            image.height = height;
            image.bitsPerComponent = 8;
            image.filter = "/DCTDecode";
            if (told) ReadOrientation(text, image);
            return true;
        }

        told = told || marker == 0xe1;
        i += length;
    }

    return false;
}

static bool ParseJpegImage(const std::vector<uint8_t>& bytes, PdfImage& image) {
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!ReadJpegHeader(text, image)) return false;
    image.stream.assign(text);
    return true;
}

struct PngInfo {
    uint32_t width = 0;
    uint32_t height = 0;
    int bitDepth = 0;
    int colorType = 0;
    int compression = 0;
    int filter = 0;
    int interlace = 0;
    size_t idatBytes = 0;       // the IDAT chunks' payload, which JoinIdat puts together
    std::string idat;           // that payload, for decoding (BuildDecodedPngImage)
    std::string palette;
    std::vector<uint8_t> transparency;
};

static bool ParsePngChunks(const std::vector<uint8_t>& bytes, PngInfo& png) {
    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    if (bytes.size() < 33 || memcmp(bytes.data(), sig, sizeof(sig)) != 0) return false;

    size_t pos = 8;
    bool seenIhdr = false;
    while (pos + 12 <= bytes.size()) {
        uint32_t length = ReadU32(bytes, pos);
        if (length > kMaxImageBytes || pos + 12 + (size_t)length > bytes.size()) return false;
        const char* type = (const char*)bytes.data() + pos + 4;
        size_t data = pos + 8;

        if (memcmp(type, "IHDR", 4) == 0) {
            if (length != 13) return false;
            png.width = ReadU32(bytes, data);
            png.height = ReadU32(bytes, data + 4);
            png.bitDepth = bytes[data + 8];
            png.colorType = bytes[data + 9];
            png.compression = bytes[data + 10];
            png.filter = bytes[data + 11];
            png.interlace = bytes[data + 12];
            seenIhdr = png.width > 0 && png.height > 0;
        } else if (memcmp(type, "PLTE", 4) == 0) {
            png.palette.assign((const char*)bytes.data() + data, length);
        } else if (memcmp(type, "tRNS", 4) == 0) {
            png.transparency.assign(bytes.begin() + data, bytes.begin() + data + length);
        } else if (memcmp(type, "IDAT", 4) == 0) {
            if (png.idatBytes + length > kMaxImageBytes) return false;
            png.idatBytes += length;
        } else if (memcmp(type, "IEND", 4) == 0) {
            break;
        }

        pos += 12 + (size_t)length;
    }

    return seenIhdr && png.idatBytes != 0 && png.compression == 0 && png.filter == 0 && png.width <= 20000 && png.height <= 20000;
}

// The IDAT chunks' payload of a PNG ParsePngChunks accepted, `idatBytes` long, into `out`.
static void JoinIdat(const std::vector<uint8_t>& bytes, size_t idatBytes, std::string& out) {
    out.clear();
    out.reserve(idatBytes);
    size_t pos = 8;
    while (pos + 12 <= bytes.size()) {
        const uint32_t length = ReadU32(bytes, pos);
        if (length > kMaxImageBytes || pos + 12 + (size_t)length > bytes.size()) return;
        const char* type = (const char*)bytes.data() + pos + 4;
        if (memcmp(type, "IDAT", 4) == 0) {
            out.append((const char*)bytes.data() + pos + 8, length);
        } else if (memcmp(type, "IEND", 4) == 0) {
            return;
        }
        pos += 12 + (size_t)length;
    }
}

static bool BuildFastPngImage(const PngInfo& png, const std::vector<uint8_t>& bytes, PdfImage& image) {
    if (png.interlace != 0 || !png.transparency.empty()) return false;

    int colors = 0;
    std::string colorSpace;
    if (png.colorType == 0) {
        colors = 1;
        colorSpace = "/DeviceGray";
    } else if (png.colorType == 2 && png.bitDepth == 8) {
        colors = 3;
        colorSpace = "/DeviceRGB";
    } else if (png.colorType == 3 && !png.palette.empty() &&
        (png.bitDepth == 1 || png.bitDepth == 2 || png.bitDepth == 4 || png.bitDepth == 8)) {
        int entries = (int)(png.palette.size() / 3);
        if (entries <= 0 || entries > 256) return false;
        colors = 1;
        colorSpace.reserve(png.palette.size() * 2 + 48);
        colorSpace += "[/Indexed /DeviceRGB ";
        AppendInt(colorSpace, entries - 1);
        colorSpace += " ";
        colorSpace += HexBytes(png.palette);
        colorSpace += "]";
    } else {
        return false;
    }

    image.width = (int)png.width;
    image.height = (int)png.height;
    image.bitsPerComponent = png.bitDepth;
    image.colorSpace = std::move(colorSpace);
    image.filter = "/FlateDecode";
    image.decodeParms.reserve(96);
    image.decodeParms += "<< /Predictor 15 /Colors ";
    AppendInt(image.decodeParms, colors);
    image.decodeParms += " /BitsPerComponent ";
    AppendInt(image.decodeParms, png.bitDepth);
    image.decodeParms += " /Columns ";
    AppendInt(image.decodeParms, (int)png.width);
    image.decodeParms += " >>";
    JoinIdat(bytes, png.idatBytes, image.stream);
    return true;
}

// An RGBA row split into colour and alpha, sixteen pixels a step in SSE2: the alpha bytes packed
// from the high byte of each pixel, the colour of each pair of pixels moved together in its 64-bit
// lane and stored as eight bytes, of which the next store overwrites two. Each step stops short of
// the row's last pixel, so nothing is written past the row. 3.6 times as fast as a byte at a time,
// as fast as SSSE3 or AVX2 shuffles (2026-10-13). Intrinsic stores, not memcpy: _FORTIFY_SOURCE
// sees the buffer's size and turns an 8-byte memcpy into a call of __memcpy_chk.
static void SplitRgbaRow(const uint8_t* s, size_t width, uint8_t* c, uint8_t* al, unsigned& opaque) {
    size_t i = 0;
    unsigned all = opaque;
#if FAST_MD_SSE2
    const __m128i low = _mm_set1_epi64x(0xFFFFFF);
    const __m128i high = _mm_set1_epi64x(0xFFFFFF000000);
    __m128i alphas = _mm_set1_epi8(-1);
    for (; i + 16 < width; i += 16, s += 64, c += 48) {
        __m128i p[4];
        for (int k = 0; k < 4; k++) p[k] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s + 16 * k));
        const __m128i a = _mm_packus_epi16(_mm_packs_epi32(_mm_srli_epi32(p[0], 24), _mm_srli_epi32(p[1], 24)),
            _mm_packs_epi32(_mm_srli_epi32(p[2], 24), _mm_srli_epi32(p[3], 24)));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(al + i), a);
        alphas = _mm_and_si128(alphas, a);
        for (int k = 0; k < 4; k++) {
            const __m128i pairs = _mm_or_si128(_mm_and_si128(p[k], low), _mm_and_si128(_mm_srli_epi64(p[k], 8), high));
            _mm_storel_epi64(reinterpret_cast<__m128i*>(c + 12 * k), pairs);
            _mm_storel_epi64(reinterpret_cast<__m128i*>(c + 12 * k + 6), _mm_unpackhi_epi64(pairs, pairs));
        }
    }
    if (_mm_movemask_epi8(_mm_cmpeq_epi8(alphas, _mm_set1_epi8(-1))) != 0xFFFF) all = 0;
#endif
    for (; i < width; i++, s += 4, c += 3) {
        c[0] = s[0];
        c[1] = s[1];
        c[2] = s[2];
        al[i] = s[3];
        all &= s[3];
    }
    opaque = all;
}

// Splits a decoded row of `width` pixels into colour (RGB or grey) and alpha; `opaque` stays 255
// only while every alpha value is. False for a palette index past the palette.
static bool SplitPngRow(const PngInfo& png, const uint8_t* s, size_t width, uint8_t* c, uint8_t* al,
    unsigned& opaque) {
    unsigned all = opaque;
    if (png.colorType == 6) {
        SplitRgbaRow(s, width, c, al, opaque);
        return true;
    } else if (png.colorType == 4) {
        for (size_t i = 0; i < width; i++, s += 2) {
            c[i] = s[0];
            al[i] = s[1];
            all &= s[1];
        }
    } else if (png.colorType == 3) {
        const size_t entries = png.palette.size() / 3;
        const uint8_t* palette = reinterpret_cast<const uint8_t*>(png.palette.data());
        const uint8_t* transparency = reinterpret_cast<const uint8_t*>(png.transparency.data());
        const size_t transparent = png.transparency.size();
        for (size_t i = 0; i < width; i++, c += 3) {
            const size_t index = s[i];
            if (index >= entries) return false;
            c[0] = palette[index * 3 + 0];
            c[1] = palette[index * 3 + 1];
            c[2] = palette[index * 3 + 2];
            const uint8_t a = index < transparent ? transparency[index] : 255;
            al[i] = a;
            all &= a;
        }
    } else if (png.colorType == 2) {
        const uint16_t tr = (uint16_t)((png.transparency[0] << 8) | png.transparency[1]);
        const uint16_t tg = (uint16_t)((png.transparency[2] << 8) | png.transparency[3]);
        const uint16_t tb = (uint16_t)((png.transparency[4] << 8) | png.transparency[5]);
        for (size_t i = 0; i < width; i++, s += 3, c += 3) {
            c[0] = s[0];
            c[1] = s[1];
            c[2] = s[2];
            const uint8_t a = (s[0] == tr && s[1] == tg && s[2] == tb) ? 0 : 255;
            al[i] = a;
            all &= a;
        }
    } else {
        const uint16_t transparent = (uint16_t)((png.transparency[0] << 8) | png.transparency[1]);
        for (size_t i = 0; i < width; i++) {
            c[i] = s[i];
            const uint8_t a = s[i] == transparent ? 0 : 255;
            al[i] = a;
            all &= a;
        }
    }
    opaque = all;
    return true;
}

static std::string BuildPngPredictorDecodeParms(size_t columns, size_t components) {
    std::string parms;
    parms.reserve(80);
    parms += "<< /Predictor 15 /Colors ";
    AppendSize(parms, components);
    parms += " /BitsPerComponent 8 /Columns ";
    AppendSize(parms, columns);
    parms += " >>";
    return parms;
}

// The bytes of a decoded row and of a pixel of a PNG that BuildDecodedPngImage re-encodes: a
// non-interlaced 8-bit one with alpha, or with a palette or tRNS, within kMaxDecodedImageBytes.
// False for any other.
static bool DecodedPngRows(const PngInfo& png, size_t& rowBytes, size_t& bpp) {
    if (png.interlace != 0 || png.bitDepth != 8 || png.width == 0 || png.height == 0) return false;
    if (png.colorType == 6) {
        bpp = 4;
    } else if (png.colorType == 4) {
        bpp = 2;
    } else if (png.colorType == 3 && !png.palette.empty()) {
        bpp = 1;
    } else if (png.colorType == 2 && png.transparency.size() >= 6) {
        bpp = 3;
    } else if (png.colorType == 0 && png.transparency.size() >= 2) {
        bpp = 1;
    } else {
        return false;
    }
    rowBytes = (size_t)png.width * bpp;
    const size_t pixels = (size_t)png.width * png.height;
    return (rowBytes + 1) * png.height <= kMaxDecodedImageBytes && pixels * 4 <= kMaxDecodedImageBytes;
}

static bool PngHasRgbColor(const PngInfo& png) {
    return png.colorType == 6 || png.colorType == 3 || png.colorType == 2;
}

// The dictionary entries of a re-encoded PNG whose streams are set: /Predictor 15 rows of its
// colour and, when it has a soft mask, of its alpha.
static void DescribeReencodedPng(const PngInfo& png, PdfImage& image) {
    const size_t components = PngHasRgbColor(png) ? 3 : 1;
    image.colorSpace = components == 3 ? "/DeviceRGB" : "/DeviceGray";
    image.width = (int)png.width;
    image.height = (int)png.height;
    image.bitsPerComponent = 8;
    image.filter = "/FlateDecode";
    image.decodeParms = BuildPngPredictorDecodeParms(png.width, components);
    if (!image.maskStream.empty()) {
        image.maskFilter = "/FlateDecode";
        image.maskDecodeParms = BuildPngPredictorDecodeParms(png.width, 1);
    }
}

// A PNG that DecodedPngRows accepts, decoded and re-encoded as /Predictor 15 streams of colour
// and alpha, a row at a time: inflated (inflate.h, through a window of the last 32 KB and a
// chunk), unfiltered, split, and each plane's row filtered again straight into the encoder's
// segment buffers (image_encoder.h), so no plane is held whole. While every pixel so far is
// opaque the alpha rows wait: they are all 255, so they are filtered from a row of 255s once a
// translucent pixel shows, and an opaque image filters none and writes no alpha stream. Nothing
// is zeroed but a row of zeros for the first row's neighbours and that row of 255s.
//
// The segments are compressed as their rows are written: from kImageThreadPixels, by helper
// threads while this one decodes, one for each CPU the process may run on that no other decode of
// this process holds, within its share of the pool (so a batch whose workers already keep the
// CPUs busy asks for none), else by this one between rows.
static bool BuildDecodedPngImage(const PngInfo& png, PdfImage& image, bool fast) {
    size_t rowBytes = 0;
    size_t bpp = 0;
    if (!DecodedPngRows(png, rowBytes, bpp)) return false;

    const size_t width = png.width;
    const size_t height = png.height;
    const bool rgb = PngHasRgbColor(png);
    const size_t colorComponents = rgb ? 3 : 1;
    const size_t colorRow = width * colorComponents;
    RayoMd::Inflate::ZlibReader reader;
    if (!reader.Start(reinterpret_cast<const uint8_t*>(png.idat.data()), png.idat.size(), (rowBytes + 1) * height,
            2 * (rowBytes + 1))) {
        return false;
    }
    // The previous decoded row and the two being decoded (two Paeth rows unfilter together,
    // png_filter.h), this and the previous colour row and alpha row, and a filtered row that spans
    // two segments.
    const size_t spillBytes = std::max(colorRow, width) + 1;
    std::unique_ptr<uint8_t[]> rows(new (std::nothrow) uint8_t[3 * rowBytes + 2 * colorRow + 2 * width + spillBytes]);
    if (!rows) return false;
    uint8_t* const decoded = rows.get();
    uint8_t* const colors = decoded + 3 * rowBytes;
    uint8_t* const alphas = colors + 2 * colorRow;
    uint8_t* const spill = alphas + 2 * width;
    const std::vector<uint8_t> zeros(std::max(rowBytes, colorRow), 0);
    const std::vector<uint8_t> opaqueRow(width, 255);

    static const unsigned cpus = RayoMd::Thread::UsableCpus();
    static std::atomic<unsigned> decoding{ 0 };
    const unsigned decodes = ++decoding;
    struct Leave {
        ~Leave() { decoding--; }
    } leave;
    const size_t sizes[2] = { (colorRow + 1) * height, (width + 1) * height };
    // The pool's helpers are shared among the decodes in progress: a batch of six workers on twelve
    // CPUs asked for three each, and kept six segment buffers apiece for helpers it did not get.
    const unsigned share = Internal::ImagePlanesEncoder::kMaxHelpers / decodes;
    const unsigned helpers = width * height >= kImageThreadPixels && cpus > decodes ? std::min(cpus - decodes, share) : 0;
    Internal::ImagePlanesEncoder encoder(sizes, 2, helpers, fast);
    const auto writeRow = [&](size_t plane, const uint8_t* row, const uint8_t* up, size_t bytes, size_t components) {
        uint8_t* const reserved = encoder.Reserve(plane, bytes + 1);
        uint8_t* const filtered = reserved ? reserved : spill;
        const int filter = Internal::ChoosePngFilter(row, up, bytes, components);
        filtered[0] = (uint8_t)filter;
        Internal::FilterPngRow(filter, row, up, bytes, components, filtered + 1);
        if (!reserved) return encoder.Append(plane, spill, bytes + 1);
        encoder.Commit(plane, bytes + 1);
        return true;
    };

    unsigned opaque = 255;
    for (size_t y = 0; y < height;) {
        if (BuildCancelled()) return false;   // the encoder abandons both planes
        // Only two Paeth rows gain from going together: after a Paeth row the next one is taken
        // too, and given back when it is not one (it may be the next Paeth row's partner).
        size_t count = 1;
        const uint8_t* lines = reader.Take(rowBytes + 1);
        if (lines && lines[0] == 4 && height - y >= 2) {
            reader.Unread(rowBytes + 1);
            lines = reader.Take(2 * (rowBytes + 1));
            count = 2;
            if (lines && lines[rowBytes + 1] != 4) {
                reader.Unread(rowBytes + 1);
                count = 1;
            }
        }
        if (!lines) return false;
        uint8_t* const first = decoded + (y % 3) * rowBytes;
        const uint8_t* const firstUp = y ? decoded + ((y + 2) % 3) * rowBytes : zeros.data();
        const bool unfiltered = count == 2
            ? Internal::UnfilterPngRows(lines[0], lines + 1, lines[rowBytes + 1], lines + rowBytes + 2, firstUp, rowBytes,
                  bpp, first, decoded + ((y + 1) % 3) * rowBytes)
            : Internal::UnfilterPngRow(lines[0], lines + 1, firstUp, rowBytes, bpp, first);
        if (!unfiltered) return false;   // the encoder abandons both planes
        for (const size_t end = y + count; y < end; y++) {
            const uint8_t* const row = decoded + (y % 3) * rowBytes;
            uint8_t* const color = colors + (y & 1) * colorRow;
            const uint8_t* const colorUp = y ? colors + ((y - 1) & 1) * colorRow : zeros.data();
            uint8_t* const alpha = alphas + (y & 1) * width;
            const bool wasOpaque = opaque == 255;
            if (!SplitPngRow(png, row, width, color, alpha, opaque) ||
                !writeRow(0, color, colorUp, colorRow, colorComponents)) {
                return false;
            }
            if (opaque != 255) {
                if (wasOpaque) {
                    for (size_t earlier = 0; earlier < y; earlier++) {
                        if (!writeRow(1, opaqueRow.data(), earlier ? opaqueRow.data() : zeros.data(), width, 1)) return false;
                    }
                }
                if (!writeRow(1, alpha, y ? alphas + ((y - 1) & 1) * width : zeros.data(), width, 1)) return false;
            }
            if (helpers == 0) encoder.EncodeReady();
        }
    }
    if (!reader.Finish()) return false;
    if (opaque == 255) encoder.Abandon(1);
    PdfImage result;
    std::string streams[2];
    if (!encoder.Finish(streams)) return false;
    result.stream = std::move(streams[0]);
    result.maskStream = std::move(streams[1]);
    DescribeReencodedPng(png, result);
    image = std::move(result);
    return true;
}

static bool ParsePngImage(const std::vector<uint8_t>& bytes, PdfImage& image, const std::string& cacheDirectory = {},
    bool fast = false, DecodeBudget* budget = nullptr);

#ifdef _WIN32
template<typename T>
static void ReleaseCom(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

static bool EncodeWicPngBytes(IWICImagingFactory* factory, UINT width, UINT height,
    const WICPixelFormatGUID& format, UINT stride, const std::vector<uint8_t>& pixels,
    std::vector<uint8_t>& pngBytes) {
    if (!factory || width == 0 || height == 0 || pixels.empty()) return false;
    if (pixels.size() > UINT32_MAX) return false;

    IWICBitmap* bitmap = nullptr;
    IStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    HGLOBAL global = nullptr;

    HRESULT hr = factory->CreateBitmapFromMemory(width, height, format, stride,
        (UINT)pixels.size(), (BYTE*)pixels.data(), &bitmap);
    if (SUCCEEDED(hr)) {
        hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
    }
    if (SUCCEEDED(hr)) {
        hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    }
    if (SUCCEEDED(hr)) {
        hr = encoder->Initialize(stream, WICBitmapEncoderNoCache);
    }
    if (SUCCEEDED(hr)) {
        hr = encoder->CreateNewFrame(&frame, nullptr);
    }
    if (SUCCEEDED(hr)) {
        hr = frame->Initialize(nullptr);
    }
    if (SUCCEEDED(hr)) {
        hr = frame->SetSize(width, height);
    }
    WICPixelFormatGUID frameFormat = format;
    if (SUCCEEDED(hr)) {
        hr = frame->SetPixelFormat(&frameFormat);
    }
    if (SUCCEEDED(hr)) {
        hr = frame->WriteSource(bitmap, nullptr);
    }
    if (SUCCEEDED(hr)) {
        hr = frame->Commit();
    }
    if (SUCCEEDED(hr)) {
        hr = encoder->Commit();
    }
    if (SUCCEEDED(hr)) {
        hr = GetHGlobalFromStream(stream, &global);
    }

    bool ok = false;
    if (SUCCEEDED(hr) && global) {
        SIZE_T size = GlobalSize(global);
        void* data = GlobalLock(global);
        if (data && size > 0 && size <= kMaxImageBytes) {
            pngBytes.assign((uint8_t*)data, (uint8_t*)data + size);
            ok = true;
        }
        if (data) GlobalUnlock(global);
    }

    ReleaseCom(frame);
    ReleaseCom(encoder);
    ReleaseCom(stream);
    ReleaseCom(bitmap);
    return ok;
}

static bool TryCompressWicDecodedImage(IWICImagingFactory* factory, UINT width, UINT height,
    const std::string& rgb, const std::string& alpha, bool hasAlpha, PdfImage& image) {
    if (!factory || width == 0 || height == 0 || rgb.empty()) return false;
    if (rgb.size() > UINT32_MAX || alpha.size() > UINT32_MAX) return false;

    std::vector<uint8_t> rgbBytes(rgb.begin(), rgb.end());
    std::vector<uint8_t> rgbPng;
    PdfImage compressedColor;
    if (!EncodeWicPngBytes(factory, width, height, GUID_WICPixelFormat24bppRGB,
        width * 3, rgbBytes, rgbPng)) {
        return false;
    }
    if (!ParsePngImage(rgbPng, compressedColor) || compressedColor.maskStream.size() != 0) return false;

    image.width = (int)width;
    image.height = (int)height;
    image.bitsPerComponent = compressedColor.bitsPerComponent;
    image.colorSpace = compressedColor.colorSpace;
    image.filter = compressedColor.filter;
    image.decodeParms = compressedColor.decodeParms;
    image.stream = std::move(compressedColor.stream);

    if (hasAlpha) {
        std::vector<uint8_t> alphaBytes(alpha.begin(), alpha.end());
        std::vector<uint8_t> alphaPng;
        PdfImage compressedMask;
        if (!EncodeWicPngBytes(factory, width, height, GUID_WICPixelFormat8bppGray,
            width, alphaBytes, alphaPng)) {
            return false;
        }
        if (!ParsePngImage(alphaPng, compressedMask) || compressedMask.maskStream.size() != 0) return false;
        image.maskStream = std::move(compressedMask.stream);
        image.maskFilter = compressedMask.filter;
        image.maskDecodeParms = compressedMask.decodeParms;
    }

    return true;
}

// The container of a PNG or JPEG file by its first bytes; null for anything else, which WIC
// never sees: its other codecs (RAW, HEIF, WebP, third-party ones) are no input RayoMD accepts.
static const GUID* WicContainerOf(const std::vector<uint8_t>& bytes) {
    static const uint8_t png[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    if (bytes.size() >= sizeof(png) && memcmp(bytes.data(), png, sizeof(png)) == 0) return &GUID_ContainerFormatPng;
    if (bytes.size() >= 3 && bytes[0] == 0xff && bytes[1] == 0xd8 && bytes[2] == 0xff) return &GUID_ContainerFormatJpeg;
    return nullptr;
}

// Microsoft's own decoder for `container`, reading `stream` with metadata parsed only on request
// (never, here).
static HRESULT CreateMicrosoftDecoder(IWICImagingFactory* factory, const GUID& container, IWICStream* stream,
    IWICBitmapDecoder*& decoder) {
    HRESULT hr = factory->CreateDecoder(container, &GUID_VendorMicrosoft, &decoder);
    IWICBitmapDecoderInfo* info = nullptr;
    if (SUCCEEDED(hr)) hr = decoder->GetDecoderInfo(&info);
    GUID vendor{};
    if (SUCCEEDED(hr)) hr = info->GetVendorGUID(&vendor);
    if (SUCCEEDED(hr) && !IsEqualGUID(vendor, GUID_VendorMicrosoft)) hr = E_FAIL;
    ReleaseCom(info);
    if (SUCCEEDED(hr)) hr = decoder->Initialize(stream, WICDecodeMetadataCacheOnDemand);
    return hr;
}

// A PNG or JPEG file RayoMD's own readers do not take (CMYK or 12-bit JPEG, for one), decoded by
// Windows' built-in decoder for its format; any other bytes are refused.
static bool BuildDecodedImageWithWic(const std::vector<uint8_t>& bytes, PdfImage& image, DecodeBudget* budget) {
    if (bytes.empty() || bytes.size() > kMaxImageBytes) return false;
    const GUID* container = WicContainerOf(bytes);
    if (!container) return false;

    HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool uninitialize = SUCCEEDED(co);
    if (FAILED(co) && co != RPC_E_CHANGED_MODE) return false;

    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;

    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr)) {
        hr = factory->CreateStream(&stream);
    }
    if (SUCCEEDED(hr)) {
        hr = stream->InitializeFromMemory((BYTE*)bytes.data(), (DWORD)bytes.size());
    }
    if (SUCCEEDED(hr)) {
        hr = CreateMicrosoftDecoder(factory, *container, stream, decoder);
    }
    if (SUCCEEDED(hr)) {
        hr = decoder->GetFrame(0, &frame);
    }
    if (SUCCEEDED(hr)) {
        hr = factory->CreateFormatConverter(&converter);
    }
    if (SUCCEEDED(hr)) {
        hr = converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
            nullptr, 0.0, WICBitmapPaletteTypeCustom);
    }

    UINT width = 0, height = 0;
    if (SUCCEEDED(hr)) hr = converter->GetSize(&width, &height);

    std::vector<uint8_t> rgba;
    if (SUCCEEDED(hr) && width > 0 && height > 0) {
        size_t stride = (size_t)width * 4;
        size_t total = stride * (size_t)height;
        if (total > kMaxDecodedImageBytes || (budget != nullptr && !budget->Take((uint64_t)width * height))) {
            hr = E_FAIL;
        } else {
            rgba.assign(total, 0);
            hr = converter->CopyPixels(nullptr, (UINT)stride, (UINT)rgba.size(), rgba.data());
        }
    }

    bool ok = false;
    if (SUCCEEDED(hr) && !rgba.empty()) {
        size_t pixels = (size_t)width * (size_t)height;
        std::string rgb;
        std::string alpha;
        rgb.reserve(pixels * 3);
        alpha.reserve(pixels);
        bool hasAlpha = false;
        for (size_t i = 0; i < pixels; i++) {
            uint8_t r = rgba[i * 4 + 0];
            uint8_t g = rgba[i * 4 + 1];
            uint8_t b = rgba[i * 4 + 2];
            uint8_t a = rgba[i * 4 + 3];
            rgb.push_back((char)r);
            rgb.push_back((char)g);
            rgb.push_back((char)b);
            alpha.push_back((char)a);
            hasAlpha = hasAlpha || a != 255;
        }

        if (!TryCompressWicDecodedImage(factory, width, height, rgb, alpha, hasAlpha, image)) {
            image.width = (int)width;
            image.height = (int)height;
            image.bitsPerComponent = 8;
            image.colorSpace = "/DeviceRGB";
            image.stream = std::move(rgb);
            if (hasAlpha) image.maskStream = std::move(alpha);
        }
        image.decodedPixels = (uint32_t)pixels;
        ok = true;
    }

    ReleaseCom(converter);
    ReleaseCom(frame);
    ReleaseCom(decoder);
    ReleaseCom(stream);
    ReleaseCom(factory);
    if (uninitialize) CoUninitialize();
    return ok;
}
#else
static bool BuildDecodedImageWithWic(const std::vector<uint8_t>&, PdfImage&, DecodeBudget*) {
    return false;
}
#endif

// With `cacheDirectory`, a PNG that is re-encoded is first looked for there, and kept there after
// (image_cache.h). `fast` re-encodes it in DeflateImageSegment's fast mode (--fast-images). A PNG
// to re-encode is charged to `budget`, if any, before either.
static bool ParsePngImage(const std::vector<uint8_t>& bytes, PdfImage& image, const std::string& cacheDirectory,
    bool fast, DecodeBudget* budget) {
    PngInfo png;
    if (!ParsePngChunks(bytes, png)) return false;
    if (BuildFastPngImage(png, bytes, image)) return true;
    size_t rowBytes = 0;
    size_t bpp = 0;
    if (!DecodedPngRows(png, rowBytes, bpp)) return false;   // as BuildDecodedPngImage would
    const uint32_t pixels = (uint32_t)((size_t)png.width * png.height);   // within kMaxDecodedImageBytes / 4
    if (budget != nullptr && !budget->Take(pixels)) return false;
    const bool cached = !cacheDirectory.empty() && pixels >= Internal::kImageCacheMinPixels;
    const uint32_t components = PngHasRgbColor(png) ? 3 : 1;
    std::string digest;
    if (cached) {
        digest = RayoMd::PdfSource::Sha256Hex(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        PdfImage kept;
        if (Internal::LoadCachedImage(cacheDirectory, digest, png.width, png.height, components, kMaxImageBytes,
            kept.stream, kept.maskStream, fast)) {
            DescribeReencodedPng(png, kept);
            kept.decodedPixels = pixels;
            image = std::move(kept);
            return true;
        }
    }
    JoinIdat(bytes, png.idatBytes, png.idat);
    if (BuildDecodedPngImage(png, image, fast)) {
        image.decodedPixels = pixels;
        if (cached) {
            Internal::StoreCachedImage(cacheDirectory, digest, png.width, png.height, components, kMaxImageBytes,
                image.stream, image.maskStream, fast);
        }
        return true;
    }
    return false;
}

// `budget`, if any, is charged what the decode takes; its `refused` says afterwards whether the
// image failed for want of it.
static bool DecodeImageBytes(const std::vector<uint8_t>& bytes, PdfImage& image, const std::string& cacheDirectory = {},
    bool fast = false, DecodeBudget* budget = nullptr) {
    if (budget != nullptr) budget->refused = false;
    PdfImage parsed;
    if (ParseJpegImage(bytes, parsed) || ParsePngImage(bytes, parsed, cacheDirectory, fast, budget) ||
        (!BuildCancelled() && (budget == nullptr || !budget->refused) && BuildDecodedImageWithWic(bytes, parsed, budget))) {
        image = std::move(parsed);
#ifdef _WIN32
        if (image.decodedPixels != 0) ReadOrientation({ (const char*)bytes.data(), bytes.size() }, image);   // a JPEG that WIC decoded
#endif
        return image.width > 0 && image.height > 0 && !image.stream.empty();
    }
    return false;
}

// Whether PNG pages show a PNG or JPEG file, or GIF: those a PDF shows. On Windows, whose WIC reads more for a
// PDF, those page_raster.cpp's readers take.
RAYOMD_COLD static bool IsDrawable(std::string_view bytes) {
#ifdef _WIN32
    return bytes[0] == '\xFF' || (bytes[0] == '\x89' && bytes.size() > 28 && bytes[28] == 0);   // not interlaced
#else
    PdfImage parsed;
    if (ReadJpegHeader(bytes, parsed)) return true;
    const std::vector<uint8_t> file(bytes.begin(), bytes.end());
    PngInfo png;
    size_t rowBytes = 0;
    size_t bpp = 0;
    return ParsePngChunks(file, png) && (BuildFastPngImage(png, file, parsed) || DecodedPngRows(png, rowBytes, bpp));
#endif
}

// How many data: images of SVGs the process has decoded (ImageRegistry::AddDecoded).
static std::atomic<uint64_t> g_svgImageDecodes{ 0 };

uint64_t Internal::SvgImageDecodes() {
    return g_svgImageDecodes.load(std::memory_order_relaxed);
}

// The registry's key for the sources of a note's images (ImageSource::base `base`), which resolve
// from that note's folder: apart from the document's "source:" keys.
RAYOMD_COLD static void EmbeddedSourceKey(std::string& key, uint32_t base) {
    key = "embed:" + std::to_string(base) + ':';
}

// What a build makes of its raster images: streams of a PDF (Decoded), or for a layout that no PDF is made of
// (PdfImage::filter "raw") the size alone of any image whose header tells it (Sized: a PPTX, whose writer stores
// the files), or the files' bytes of one that page_raster.cpp draws (Drawable: IsDrawable).
enum class ImageBytes : uint8_t { Decoded, Sized, Drawable };

class ImageRegistry {
public:
    explicit ImageRegistry(const PdfOptions& opts, ImageBytes imageBytes = ImageBytes::Decoded)
        : options(opts), localPolicy(opts), embedImages(Internal::EmbedsActive()), bytesOf(imageBytes) {
        if (opts.imageDpi > 0 && imageBytes == ImageBytes::Decoded) photos = std::make_unique<Internal::PhotoFitter>(opts);
    }

    // The book's file whose images follow (BuildBookPdf). A path resolves from its folder, so the
    // same `src` in a file of another folder is another image.
    RAYOMD_COLD void SetChapter(const std::string& pathUtf8) {
        localPolicy.SetChapter(pathUtf8);
        chapterFolder = RayoMd::File::ParentOf(pathUtf8);
        chapterFolder += '\0';
    }

    // The document's TrueType font and the glyphs it shows, which show the text of its SVG images
    // (svg.h), and a theme's bold face for their bold text, if any; without, that text takes the
    // standard fonts.
    void SetFont(const TtfFont* textFont, UsedCidSet* cids, const TtfFont* boldFont = nullptr, UsedCidSet* boldCids = nullptr) {
        svgFont = textFont;
        svgCids = cids;
        svgBoldFont = boldFont;
        svgBoldCids = boldCids;
    }
    // A deck's fonts, which show what those of SetFont lack.
    void SetDeckFonts(DeckFonts* fonts) { deckFonts = fonts; }
    // The document has text from the right, as its SVG images may: their text in codes of `layout`.
    void SetRight(RightLayout* layout) { right = layout; }

    // A raster image of an SVG (a data: URI): its index among this build's images, with its size in
    // pixels; -1 when it cannot be decoded, or, one more failed image, when the build's decode
    // budget is spent. Decoded once a process: kept by the SHA-256 of its bytes in the process's
    // cache of decoded images (and, by the same key, as a failure), since a preview builds the same
    // SVG again on every edit. The digest is the whole key: this decode takes no option, neither
    // --fast-images nor the persistent cache.
    RAYOMD_COLD int AddDecoded(std::string_view bytes, int& width, int& height) {
        if (bytes.size() > kMaxImageBytes) return -1;
        std::string key = "svg-image:" + RayoMd::PdfSource::Sha256Hex(bytes);
        if (bytesOf != ImageBytes::Decoded) key = RawKey(key);
        const RayoMd::File::Stamp none;
        SharedPdfImage shared = LoadDecodedImageFromCache(key, none);
        if (shared) {
            if (!budget.Take(shared->decodedPixels)) {
                failures.Add();
                return -1;
            }
        } else {
            if (IsKnownFailure(key, none)) return -1;
            PdfImage image;
            const bool decoded = bytesOf != ImageBytes::Decoded ? KeepBytes(bytes, image)
                : DecodeImageBytes(std::vector<uint8_t>(bytes.begin(), bytes.end()), image, {}, false, &budget);
            if (!budget.refused) g_svgImageDecodes.fetch_add(1, std::memory_order_relaxed);
            if (!decoded) {
                if (budget.refused) failures.Add();
                else if (!BuildCancelled()) StoreFailure(key, none);
                return -1;
            }
            shared = StoreDecodedImageInCache(key, none, std::move(image));
        }
        width = shared->width;
        height = shared->height;
        images.push_back(std::move(shared));
        return (int)images.size() - 1;
    }

    // An image the document shows, by its source: false, and one more failed image, when the
    // policy rejects it or it cannot be loaded or decoded; RenderImage then shows its alt text.
    // `image` is the image's source: of the document, or of a note it embeds (EmbedImageBase).
    bool Resolve(const std::string& src, const std::string& alt, int& index, const Internal::ImageSource& image) {
        const bool resolved = ResolveSource(src, alt, index, embedImages ? Internal::EmbedImageBase(image) : 0, image);
        if (!resolved) failures.Add(src);
        return resolved;
    }
    uint32_t FailedImages() const { return failures.Count(); }
    uint32_t PhotosLeft() const { return photos ? photos->asTheyAre : 0; }
    // Whether an image can be shown, for a row of PDF pages (Internal::PageRowHost).
    // `pages`, if any, gets the number of pages of the file it is one of.
    RAYOMD_COLD bool CanShow(const std::string& src, const Internal::ImageSource& image, uint32_t* pages) {
        int index = -1;
        if (BuildCancelled() || ++rowPages > Internal::kMaxPdfPagesInRows || !Resolve(src, image.alt, index, image)) return false;
        const Internal::SvgForm* const form = images[(size_t)index]->svg.get();
        if (pages != nullptr && form != nullptr && form->pdfPage) {
            *pages = static_cast<uint32_t>(static_cast<const Internal::PdfPageForm*>(form)->file->PageCount());
        }
        return true;
    }
    // Images looked at ahead of their place, which are counted there.
    void ForgetFailures(uint32_t count) { failures.Forget(count); }
    // What a layout that is thrown away (the measuring of page footnotes, SetNotesAside) changed:
    // its images, failures and decode budget go back to a snapshot, so the layout that is kept
    // finds them as if the other had not run.
    struct Snapshot {
        size_t images = 0;
        uint32_t failed = 0;
        DecodeBudget budget;
    };
    Snapshot Save() const { return { images.size(), failures.Count(), budget }; }
    RAYOMD_COLD void Restore(const Snapshot& snapshot) {
        if (images.size() != snapshot.images) {
            for (auto it = indexByKey.begin(); it != indexByKey.end();) {
                it = (size_t)it->second >= snapshot.images ? indexByKey.erase(it) : std::next(it);
            }
            images.resize(snapshot.images);
        }
        failures.Forget(snapshot.failed);
        budget = snapshot.budget;
    }
    // --image-dpi: the photos of `blocks` reduced on the helper threads, while they are laid out.
    void FitPhotosAhead(const std::vector<Block>& blocks) {
        if (photos) StartPhotosAhead(blocks);
    }
    // Whether the document had an SVG image (ConvertSvgImage), whose text takes its font.
    bool SvgAttempted() const { return svgAttempted; }
    // A ```mermaid block's diagram (Internal::Mermaid::ToSvg) as an SVG form among the document's
    // images, its text in the document's font; false when diagrams are off or its type, syntax or
    // a limit is not supported, and the block shows its source. In `colors` instead of the theme's, where
    // given (a slide's). Defined after the hosts.
    RAYOMD_COLD bool AddDiagram(std::string_view source, int& index, const PdfTheme::Palette* colors = nullptr);

    // The same for a block of a document, once for each source: a heading before it asks for its height
    // (PictureHeight) before it is drawn.
    RAYOMD_COLD bool DocumentDiagram(const std::string& source, int& index) {
        std::string key = "diagram:";
        key += source;
        const auto known = indexByKey.find(key);
        if (known != indexByKey.end()) {
            index = known->second;
            return index >= 0;
        }
        if (!AddDiagram(source, index)) index = -1;
        indexByKey.emplace(std::move(key), index);
        return index >= 0;
    }

    // An SVG of the build's own (slides.h) as a form among the document's images, once for each text.
    RAYOMD_COLD bool AddVector(std::string_view svg, int& index) {
        std::string key = "vector:";
        key += svg;
        const auto known = indexByKey.find(key);
        if (known != indexByKey.end()) {
            index = known->second;
            return true;
        }
        PdfImage image;
        if (!ConvertSvgImage(svg, image)) return false;
        index = (int)images.size();
        images.push_back(std::make_shared<PdfImage>(std::move(image)));
        indexByKey.emplace(std::move(key), index);
        return true;
    }

    // The theme's logo, once.
    RAYOMD_COLD bool ResolveThemeLogo(int& index) {
        if (options.theme.logoPath.empty()) return false;
        if (themeLogo == kNoLogo && !ResolveThemeFile(options.theme.logoPath, themeLogo)) themeLogo = -1;
        index = themeLogo;
        return index >= 0;
    }
    // An image a theme names, such as its logo: the caller's own configuration, as a font is, so
    // outside the policy for images in documents. False, and one more failed image, when it cannot
    // be read or decoded.
    RAYOMD_COLD bool ResolveThemeFile(const std::string& pathUtf8, int& index) {
        RayoMd::File::Path normalized;
        RayoMd::File::Stamp stamp;
#ifdef _WIN32
        // Theme assets are local files: a UNC, device or network-drive path is refused before
        // anything opens it, so a theme cannot make the build connect to a share.
        if (!Internal::IsLocalThemeFile(pathUtf8)) {
            failures.Add();
            return false;
        }
        if (!TryCanonicalForPolicy(PathFromUtf8(pathUtf8), normalized)) {
            failures.Add();
            return false;
        }
        stamp = RayoMd::File::StampOf(normalized);
#else
        // Resolved with one stat while it is the file resolved before (Internal::KeptImagePath, no root).
        RayoMd::File::Path absolute;
        if (!RayoMd::File::Absolute(PathFromUtf8(pathUtf8), absolute)) {
            failures.Add();
            return false;
        }
        normalized = Internal::KeptImagePath(absolute, {}, stamp);
        if (normalized.empty()) {
            if (!TryCanonicalForPolicy(absolute, normalized)) {
                failures.Add();
                return false;
            }
            stamp = RayoMd::File::StampOf(normalized);
            Internal::KeepImagePath(absolute, {}, normalized, stamp);
        }
#endif
        const std::string key = "file:" + PathToUtf8(normalized);
        auto known = indexByKey.find(key);
        if (known != indexByKey.end()) {
            index = known->second;
            return true;
        }
        std::string keyStorage;
        SharedPdfImage sharedImage = LoadDecodedImageFromCache(CacheKey(key, keyStorage), stamp);
        if (sharedImage && !budget.Take(sharedImage->decodedPixels)) {
            failures.Add();
            return false;
        }
        if (!sharedImage) {
            std::vector<uint8_t> bytes;
            budget.refused = false;
            if (IsKnownFailure(FailureKey(key), stamp) || (!TakeConvertedSvg(key, stamp, sharedImage) &&
                (!ReadLocalImageFile(PathToUtf8(normalized), bytes) || bytes.size() > kMaxImageBytes ||
                !Decode(key, stamp, bytes, sharedImage)))) {
                if (!BuildCancelled() && !budget.refused) StoreFailure(FailureKey(key), stamp);
                failures.Add();
                return false;
            }
        }
        if (sharedImage->shownWidth != 0) sharedImage = AsShown(std::move(sharedImage));
        index = (int)images.size();
        indexByKey[key] = index;
        images.push_back(std::move(sharedImage));
        return true;
    }

private:
    // "annex.pdf#page=3": its file, resolved as any image's is, while `pdfPage` tells which page of it is asked for.
    // "#pages=" names no one image (ShowPdfPages). False for a source that names no page; else `shown` tells the rest.
    RAYOMD_COLD bool ResolvePdfPage(const std::string& src, const std::string& alt, int& index, uint32_t base,
        const Internal::ImageSource& image, bool& shown) {
        Internal::PdfPageRange range;
        if (!Internal::ReadPdfPageRange(src, range)) return false;
        pdfPage = range.first;
        shown = !range.several && ResolveSource(src.substr(0, range.pathLength), alt, index, base, image);
        pdfPage = 0;
        return true;
    }

    RAYOMD_COLD void AppendPdfPage(std::string& key) const {
        key += "#page=";
        AppendSize(key, pdfPage);
    }

    bool ResolveSource(const std::string& src, const std::string& alt, int& index, uint32_t base, const Internal::ImageSource& image) {
        bool shown = false;
        // One fragment: a name may have a '#' of its own, and a million of them would nest as deep.
        if (pdfPage == 0 && memchr(src.data(), '#', src.size()) != nullptr && ResolvePdfPage(src, alt, index, base, image, shown)) {
            return shown;
        }
        RayoMd::Profiling::ScopedPhase profile(RayoMd::Profiling::Phase::Image);
        // Reuse raw sources only after this registry has accepted them through
        // its immutable policy; cross-build caches stay canonical-keyed. A source that failed
        // earlier in this build is there with index -1 (FailSource).
        std::string sourceKey = "source:";
        if (base != 0) EmbeddedSourceKey(sourceKey, base);
        if (!chapterFolder.empty() && !IsHttpUrl(src)) sourceKey += chapterFolder;
        sourceKey += src;
        if (pdfPage != 0) AppendPdfPage(sourceKey);
        else if (photos) sourceKey += photos->SizeKey(image);
        auto source = indexByKey.find(sourceKey);
        if (source != indexByKey.end()) {
            index = source->second;
            return index >= 0;
        }

        std::string key;
        std::string localPathUtf8;
        // A local file is taken from the process's caches only while it is the file they read.
        RayoMd::File::Stamp stamp;
#ifdef _WIN32
        WinLocalImageFile localFile;
        bool directLocal = false;
#endif
        bool isUrl = IsHttpUrl(src);
        if (isUrl) {
            if (!options.enableUrlImages) return false;
            key = "url:" + src;
        } else {
#ifdef _WIN32
            DirectLocalImageResult direct = localPolicy.TryOpenDirect(src, key, localFile, base);
            if (direct == DirectLocalImageResult::Rejected) return FailSource(std::move(sourceKey));
            directLocal = direct == DirectLocalImageResult::Opened;
            if (directLocal) stamp = localFile.stamp;
            else if (!localPolicy.Resolve(src, key, localPathUtf8, base, stamp)) return FailSource(std::move(sourceKey));
#else
            if (!localPolicy.Resolve(src, key, localPathUtf8, base, stamp)) return FailSource(std::move(sourceKey));
#endif
        }

        SharedPdfImage sharedImage;
        std::string photoBytes;   // the file, where it was read to tell whether it is a photo to reduce
        bool unread = false;      // it could not be
        if (pdfPage != 0) {
            AppendPdfPage(key);
        } else if (photos) {
            Internal::ResolvedImage file;
            file.url = isUrl;
            file.pathUtf8 = localPathUtf8;
#ifdef _WIN32
            WinLocalImageFile* const opened = directLocal ? &localFile : nullptr;
#else
            void* const opened = nullptr;
#endif
            if (!ReducePhoto(src, image, file, opened, stamp, key, photoBytes, unread, sharedImage)) return false;
        }
        auto local = indexByKey.find(key);
        if (local != indexByKey.end()) {
            index = local->second;
            indexByKey.emplace(std::move(sourceKey), index);
            return true;
        }

        std::string keyStorage;
        if (!sharedImage) sharedImage = LoadDecodedImageFromCache(CacheKey(key, keyStorage), stamp);
        if (sharedImage && !budget.Take(sharedImage->decodedPixels)) return false;
        if (!sharedImage && IsKnownFailure(FailureKey(key), stamp)) return FailSource(std::move(sourceKey));
        if (pdfFiles.HasAny() && ShowPdfPage(key, nullptr, sharedImage) && !sharedImage) return FailSource(std::move(sourceKey));
        if (!sharedImage && !TakeConvertedSvg(key, stamp, sharedImage) &&
            !(bytesOf != ImageBytes::Drawable && LeaveUnread(key, stamp, isUrl, localPathUtf8, sharedImage))) {
            std::vector<uint8_t> bytes;
            budget.refused = false;
            bool loaded = false;
            if (!photoBytes.empty()) {
                KeepPhoto(key, stamp, photoBytes, bytes, sharedImage);
                loaded = true;
            } else if (unread) {
                loaded = false;
            } else if (isUrl) {
                loaded = FetchUrlBytes(src, options, urlBudget, bytes);
            }
#ifdef _WIN32
            else if (directLocal) {
                loaded = ReadLocalImageHandle(localFile, bytes);
            }
#endif
            else {
                loaded = ReadLocalImageFile(localPathUtf8, bytes, !options.allowUnsafeLocalImages) &&
                    bytes.size() <= kMaxImageBytes;
            }
            if (!loaded || (!sharedImage && !Decode(key, stamp, bytes, sharedImage))) {
                // A cancelled read or decode tells nothing, nor one the budget refused. The fetch
                // reads the caller's flag, which a page note's measuring replaces in BuildCancelled.
                if (BuildCancelled() || (options.cancel != nullptr && options.cancel->load(std::memory_order_relaxed)) ||
                    budget.refused)
                    return false;
                StoreFailure(FailureKey(key), stamp);
                return FailSource(std::move(sourceKey));
            }
        }

        if (sharedImage->shownWidth != 0) sharedImage = AsShown(std::move(sharedImage));
        index = (int)images.size();
        indexByKey[key] = index;
        indexByKey.emplace(std::move(sourceKey), index);
        images.push_back(std::move(sharedImage));
        (void)alt;
        return true;
    }

    RAYOMD_COLD void StartPhotosAhead(const std::vector<Block>& blocks) {
        // A build before this one may have left a photo in the process's cache.
        const auto kept = [](const Internal::ResolvedImage& image, const std::string& key) {
#ifdef _WIN32
            if (image.opened) return LoadDecodedImageFromCache(key, image.direct.stamp) != nullptr;
#endif
            return LoadDecodedImageFromCache(key, RayoMd::File::StampOf(PathFromUtf8(image.pathUtf8))) != nullptr;
        };
        photos->FitAhead(blocks, localPolicy, false, kept);
    }

    // The file of a picture in a document for PhotoFitter.
    class PhotoFile final : public Internal::ResolvedPhotoFile {
    public:
        PhotoFile(ImageRegistry& owner, const std::string& src, Internal::ResolvedImage& file, void* openedFile, const RayoMd::File::Stamp& fileStamp)
            : ResolvedPhotoFile(owner.options, owner.urlBudget, file, src), registry(owner), opened(openedFile), stamp(fileStamp) {}
#ifdef _WIN32
        bool Read(std::string& bytes) override {
            if (opened == nullptr) return ResolvedPhotoFile::Read(bytes);
            std::vector<uint8_t> read;
            if (!ReadLocalImageHandle(*static_cast<WinLocalImageFile*>(opened), read)) return false;
            bytes.assign(read.begin(), read.end());
            return true;
        }
#endif
        bool Has(const std::string& key, size_t& keptBytes) override {
            if (registry.indexByKey.count(key) != 0) return true;
            kept = LoadDecodedImageFromCache(key, stamp);
            if (kept != nullptr) keptBytes = kept->stream.size();
            return kept != nullptr;
        }
        SharedPdfImage kept;   // the process's, of the key Has was asked for

    private:
        ImageRegistry& registry;
        [[maybe_unused]] void* const opened;   // Windows: the policy's WinLocalImageFile
        const RayoMd::File::Stamp& stamp;
    };
    // The file `text` that is not reduced: a JPEG as `shared`, which takes its bytes; any other in `bytes`, for Decode.
    RAYOMD_COLD void KeepPhoto(const std::string& key, const RayoMd::File::Stamp& stamp, std::string& text, std::vector<uint8_t>& bytes,
        SharedPdfImage& shared) {
        PdfImage image;
        if (!ReadJpegHeader(text, image)) {
            bytes.assign(text.begin(), text.end());
            return;
        }
        image.stream = std::move(text);
        std::string keyStorage;
        shared = StoreDecodedImageInCache(CacheKey(key, keyStorage), stamp, std::move(image));
    }

    // --image-dpi: `reduced` and its key for a photo that is reduced, unless the build has it already; else the key stays,
    // and `bytes` has the file if it was read. A URL is fetched once, so its photo has one size, the room's. False for a
    // build that was cancelled meanwhile.
    RAYOMD_COLD bool ReducePhoto(const std::string& src, const Internal::ImageSource& image, Internal::ResolvedImage& resolved, void* opened,
        const RayoMd::File::Stamp& stamp, std::string& key, std::string& bytes, bool& unread, SharedPdfImage& reduced) {
        PhotoFile file(*this, src, resolved, opened, stamp);
        Internal::FittedPhoto photo;
        const Internal::PhotoFitter::Outcome outcome = photos->Reduce(key, resolved.url ? nullptr : &image, file, bytes, photo);
        if (options.cancel != nullptr && options.cancel->load(std::memory_order_relaxed)) return false;
        unread = outcome == Internal::PhotoFitter::Outcome::Unread;
        if (outcome == Internal::PhotoFitter::Outcome::Known) {
            reduced = std::move(file.kept);
        } else if (outcome == Internal::PhotoFitter::Outcome::Reduced) {
            PdfImage made;
            if (!ReadJpegHeader(photo.bytes, made)) return false;
            made.stream = std::move(photo.bytes);
            made.shownWidth = (int)photo.width;
            made.shownHeight = (int)photo.height;
            reduced = StoreDecodedImageInCache(key, stamp, std::move(made));
        }
        return true;
    }
    // A photo its camera did not turn, or a reduced one at the size it had, as the image a page shows: a form (svg.h)
    // that draws the JPEG, an image of its own before it, turned by its matrix. The file's bytes stay as they are, and no
    // renderer knows.
    RAYOMD_COLD SharedPdfImage AsShown(SharedPdfImage&& photo) {
        // The unit square turned as each orientation, 1 to 8, says.
        static constexpr const char* kTurns[9] = { "", "1 0 0 1 0 0", "-1 0 0 1 1 0", "-1 0 0 -1 1 1", "1 0 0 -1 0 1",
            "0 -1 -1 0 1 1", "0 -1 1 0 0 1", "0 1 1 0 0 0", "0 1 -1 0 1 0" };
        PdfImage image;
        image.width = photo->shownWidth;
        image.height = photo->shownHeight;
        auto form = std::make_shared<Internal::SvgForm>();
        form->width = image.width * 0.75;
        form->height = image.height * 0.75;
        form->content = "q ";
        AppendF(form->content, form->width);
        form->content += " 0 0 ";
        AppendF(form->content, form->height);
        form->content += " 0 0 cm ";
        form->content += kTurns[photo->orientation];
        form->content += " cm /Im";
        AppendSize(form->content, images.size() + 1);
        form->content += " Do Q";
        form->images.push_back((int)images.size());
        image.svg = std::move(form);
        images.push_back(std::move(photo));
        return std::make_shared<const PdfImage>(std::move(image));
    }

    // A source that failed, which every later image of it in this build fails at once (as one that
    // resolved takes its index): a document showing a missing file 700 times resolved its path
    // (realpath: a readlink a component) 700 times a build. Not one the decode budget refused or
    // that a cancel ended. Restore may drop them with the images: the source then fails once more.
    RAYOMD_COLD bool FailSource(std::string&& sourceKey) {
        indexByKey.emplace(std::move(sourceKey), -1);
        return false;
    }

public:
    const PdfImage& Get(int index) const {
        return *images[(size_t)index];
    }

    const std::vector<SharedPdfImage>& Images() const { return images; }

private:
    // `bytes` as an image: an SVG converted for this document, as its forms name the document's
    // fonts and images (ConvertSvgFile), else a PNG or JPEG decoded and kept for later documents,
    // and a re-encoded PNG in options.imageCacheDirectory for later processes too.
    bool Decode(const std::string& key, const RayoMd::File::Stamp& stamp, std::vector<uint8_t>& bytes, SharedPdfImage& shared) {
        PdfImage image;
        const std::string_view view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (pdfPage == 0 && Internal::LooksLikeSvg(view)) return ConvertSvgFile(key, stamp, view, shared);
        if (pdfPage != 0 || Internal::LooksLikePdf(view)) return ShowPdfPage(key, &bytes, shared) && shared;
        if (bytesOf != ImageBytes::Decoded ? !KeepBytes(view, image)
                                           : !DecodeImageBytes(bytes, image, options.imageCacheDirectory, options.fastImages, &budget)) {
            return false;
        }
        std::string keyStorage;
        shared = StoreDecodedImageInCache(CacheKey(key, keyStorage), stamp, std::move(image));
        return true;
    }

    // Page `pdfPage`, else the first, of the PDF file that `key` names, as an image of the size it has, copied into the document
    // when that is written (AddPdfPages); null when it cannot be shown. A file is read and opened once a build, however many of
    // its pages the document shows, and not kept between builds. False when it is not open and `bytes`, which the open file
    // takes, are not given or no PDF.
    RAYOMD_COLD bool ShowPdfPage(const std::string& key, std::vector<uint8_t>* bytes, SharedPdfImage& shared) {
        // Before what AppendPdfPage put after it.
        const std::string file = key.substr(0, pdfPage != 0 ? key.rfind('#') : key.size());
        if (!pdfFiles.Has(file)) {
            if (bytes == nullptr || bytesOf != ImageBytes::Decoded ||
                !Internal::LooksLikePdf(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()))) {
                return false;
            }
            pdfFiles.Open(file, std::move(*bytes));
        }
        const std::shared_ptr<const Internal::PdfPageForm> form = pdfFiles.Show(file, pdfPage != 0 ? static_cast<int>(pdfPage) - 1 : 0);
        if (form == nullptr) {
            // By this document's rules or what its other files left: another document may show it (StoreFailure).
            budget.refused = true;
            return true;
        }
        const auto image = std::make_shared<PdfImage>();
        image->width = std::max(1, static_cast<int>(form->width * 96.0 / 72.0 + 0.5));
        image->height = std::max(1, static_cast<int>(form->height * 96.0 / 72.0 + 0.5));
        image->svg = form;
        shared = image;
        return true;
    }

    // The process cache's key of an image: --fast-images' streams under keys of their own, made in
    // `storage`; others under `key` itself.
    const std::string& CacheKey(const std::string& key, std::string& storage) const {
        if (bytesOf != ImageBytes::Decoded) return storage = RawKey(key);
        if (!options.fastImages) return key;
        storage = "fast:" + key;
        return storage;
    }
    // Images kept as their files' bytes, their failures and the forms of SVGs that name them, under keys
    // of their own.
    RAYOMD_COLD std::string RawKey(const std::string& key) const {
        return (bytesOf == ImageBytes::Sized ? "sized:" : "drawable:") + key;
    }
    std::string FailureKey(const std::string& key) const { return bytesOf == ImageBytes::Decoded ? key : RawKey(key); }
    // An image of a layout without a PDF (ImageBytes): its bytes and its size. For PNG pages, which decode it, its pixels are
    // charged to the build's budget, of a JPEG those its bytes do not stand for: an album of any length is shown.
    RAYOMD_COLD bool KeepBytes(std::string_view bytes, PdfImage& image) {
        uint32_t width = 0;
        uint32_t height = 0;
        if (!ReadPixelSize(bytes, width, height, image) || (bytesOf == ImageBytes::Drawable && !IsDrawable(bytes)) ||
            !KeepSize(width, height, bytes.substr(0, 2) == "\xFF\xD8" ? bytes.size() : 0, image)) {
            return false;
        }
        if (bytesOf == ImageBytes::Drawable) image.stream.assign(bytes);
        return true;
    }
    RAYOMD_COLD bool KeepSize(uint32_t width, uint32_t height, uint64_t photoBytes, PdfImage& image) {
        if (width > INT_MAX || height > INT_MAX) return false;
        const uint64_t all = static_cast<uint64_t>(width) * height, held = photoBytes * Internal::kPhotoPixelsPerByte;
        const uint64_t pixels = bytesOf == ImageBytes::Sized || all <= held ? 0 : all - held;
        budget.refused = false;
        if (all > UINT32_MAX || !budget.Take(pixels)) return false;
        image.width = static_cast<int>(width);
        image.height = static_cast<int>(height);
        image.filter = "raw";
        image.decodedPixels = static_cast<uint32_t>(pixels);
        return true;
    }
    // A local image file of which the header tells all that the build needs, the rest of it unread: for a layout
    // without a PDF any, whose size alone counts, as the writer stores the file; for a PDF that is written in pieces a
    // JPEG, which goes into it as it is. That one is not kept for later builds, which may want its bytes. False when
    // the header does not tell, or as Decode, which then says why.
    RAYOMD_COLD bool LeaveUnread(const std::string& key, const RayoMd::File::Stamp& stamp, bool isUrl,
        const std::string& pathUtf8, SharedPdfImage& shared) {
        const bool sized = bytesOf == ImageBytes::Sized;
        if (pdfPage != 0 || (!sized && (g_output == nullptr || !g_output->files))) return false;
        Internal::ResolvedImage source;
        source.url = isUrl;
        source.pathUtf8 = pathUtf8;
        uint32_t width = 0;
        uint32_t height = 0;
        PdfImage image;
        std::shared_ptr<const RayoMd::File::KeptFile> file = Internal::KeepResolvedImage(source, options, [&](std::string_view head) {
            using Internal::HeadTells;
            if (Internal::LooksLikePdf(head)) return HeadTells::Nothing;
            return (sized ? ReadPixelSize(head, width, height, image) : ReadJpegHeader(head, image)) ? HeadTells::All : HeadTells::More;
        });
        if (file == nullptr) return false;
        if (sized) {
            if (!KeepSize(width, height, 0, image)) return false;
            shared = StoreDecodedImageInCache(RawKey(key), stamp, std::move(image));
            return true;
        }
        image.file = std::move(file);
        shared = std::make_shared<const PdfImage>(std::move(image));
        return true;
    }

    // An SVG as a form XObject (svg.h), its text in the document's font; defined after the hosts.
    // With `runs`, the Unicode renderer's text runs are noted there in order.
    RAYOMD_COLD bool ConvertSvgImage(std::string_view svg, PdfImage& image, std::vector<Internal::SvgTextRun>* runs = nullptr);
    // The SVG file or URL `key`, read with `stamp`, converted (ConvertSvgImage) and kept for the
    // process (Internal::KeepConvertedSvg) with the data: images it registered, unless the build's
    // decode budget refused one, which a later build need not, or the build was cancelled.
    RAYOMD_COLD bool ConvertSvgFile(const std::string& key, const RayoMd::File::Stamp& stamp, std::string_view svg,
        SharedPdfImage& shared);
    // The form ConvertSvgFile kept for `key` with `stamp` this renderer made with its data: images
    // where they would go now: those images registered again, charged to the decode budget as
    // AddDecoded charges a kept image, and its text's glyphs added to the sets. False, and nothing
    // changed, when there is none or the budget refuses an image: the file is then read and
    // converted, which does what it does without a cache.
    RAYOMD_COLD bool TakeConvertedSvg(const std::string& key, const RayoMd::File::Stamp& stamp, SharedPdfImage& shared);
    // What decides the forms of this registry's SVG files besides their bytes; it views `key`, or the one
    // made in `storage` (RawKey).
    Internal::SvgFileKey SvgKey(const std::string& key, std::string& storage) const {
        if (bytesOf != ImageBytes::Decoded) storage = RawKey(key);
        if (deckFonts != nullptr) storage.insert(0, "deck:").append(bytesOf != ImageBytes::Decoded ? std::string() : key);
        return { svgFont != nullptr, svgFont != nullptr ? svgFont->loadId : 0, svgBoldFont != nullptr ? svgBoldFont->loadId : 0,
            bytesOf != ImageBytes::Decoded || deckFonts != nullptr ? storage : key };
    }
    // The glyphs of a kept form's text (AddDiagram, TakeConvertedSvg) added to the document's sets,
    // as converting it added them.
    RAYOMD_COLD void ReplaySvgText(const std::vector<Internal::SvgTextRun>& runs);

    const PdfOptions& options;
    std::unique_ptr<Internal::PhotoFitter> photos;   // --image-dpi: what reduces the photos of a PDF
    LocalImagePolicy localPolicy;
    const bool embedImages;   // the build embeds notes (Internal::EmbedsActive), whose images resolve from their folders
    const ImageBytes bytesOf;
    uint32_t pdfPage = 0;   // the page of a PDF file asked for, from 1; 0 for none (ResolvePdfPage)
    // Those whose pages the document shows, by the key of an image.
    Internal::PdfFiles pdfFiles{ options.pdfua ? Internal::PdfPageRule::ArchiveTagged
        : options.pdfa ? Internal::PdfPageRule::Archive : Internal::PdfPageRule::Any, BuildCancelled };
    uint32_t rowPages = 0;  // asked for by images that name several (CanShow)
    std::vector<SharedPdfImage> images;
    std::unordered_map<std::string, int> indexByKey;
    std::string chapterFolder;   // a book's file's folder and a NUL, before its sources' keys (SetChapter)
    Internal::ImageFailures failures{ options };
    const TtfFont* svgFont = nullptr;   // the document's TrueType font (SetFont), or none
    UsedCidSet* svgCids = nullptr;
    const TtfFont* svgBoldFont = nullptr;   // a theme's bold face (SetFont), /F2 of the forms, or none
    UsedCidSet* svgBoldCids = nullptr;
    DeckFonts* deckFonts = nullptr;         // a deck's (SetDeckFonts), or none
    RightLayout* right = nullptr;           // SetRight
    bool borrowed = false;                  // the last SVG's text took characters from other fonts than those, or codes of this build
    // Whether a layout without a RightLayout met text from the right: what it drew is not for other builds.
    RAYOMD_COLD bool MetRight() const {
        return right == nullptr && ((svgCids != nullptr && svgCids->fromRight != 0) || (svgBoldCids != nullptr && svgBoldCids->fromRight != 0));
    }
    static constexpr int kNoLogo = -2;
    int themeLogo = kNoLogo;            // ResolveThemeLogo's, -1 for one that cannot be shown
    bool svgAttempted = false;          // ConvertSvgImage ran: an SVG's text may be in the document's font
    UrlFetchBudget urlBudget;           // the time this build's URL images have left
    DecodeBudget budget;                // the pixels this build's images may still decode
    // Decoded images and failed sources for later documents of the process, each with the stamp of
    // its file when it was read (none for a URL): a lookup with another stamp misses, and storing
    // replaces the entry, so a file changed on disk is read again.
    struct CachedImage {
        RayoMd::File::Stamp stamp;
        SharedPdfImage image;
        size_t cost = 0;
    };

    static std::unordered_map<std::string, CachedImage>& Cache() {
        static std::unordered_map<std::string, CachedImage> cache;
        return cache;
    }

    static std::mutex& CacheMutex() {
        static std::mutex mutex;
        return mutex;
    }

    static size_t& CacheBytes() {
        static size_t bytes = 0;
        return bytes;
    }

    static std::unordered_map<std::string, RayoMd::File::Stamp>& FailureCache() {
        static std::unordered_map<std::string, RayoMd::File::Stamp> failures;
        return failures;
    }

    static size_t ImageCacheCost(const PdfImage& image) {
        return image.stream.size() + image.maskStream.size() + image.colorSpace.size() +
            image.filter.size() + image.decodeParms.size() + 128;
    }

    static SharedPdfImage LoadDecodedImageFromCache(const std::string& key, const RayoMd::File::Stamp& stamp) {
        std::lock_guard<std::mutex> lock(CacheMutex());
        auto& cache = Cache();
        auto it = cache.find(key);
        return it == cache.end() || it->second.stamp != stamp ? SharedPdfImage{} : it->second.image;
    }

    // Drops the cached image of `key`, under the lock.
    static void ForgetCachedImage(const std::string& key) {
        auto& cache = Cache();
        auto it = cache.find(key);
        if (it == cache.end()) return;
        CacheBytes() -= it->second.cost;
        cache.erase(it);
    }

    static SharedPdfImage StoreDecodedImageInCache(const std::string& key, const RayoMd::File::Stamp& stamp, PdfImage image) {
        size_t cost = ImageCacheCost(image);
        SharedPdfImage candidate = std::make_shared<PdfImage>(std::move(image));
        if (cost > kMaxImageBytes) return candidate;

        std::lock_guard<std::mutex> lock(CacheMutex());
        auto& cache = Cache();
        auto known = cache.find(key);
        if (known != cache.end() && known->second.stamp == stamp) return candidate;
        ForgetCachedImage(key);
        size_t& cacheBytes = CacheBytes();
        if (cacheBytes + cost > 64u * 1024u * 1024u) {
            cache.clear();
            cacheBytes = 0;
        }
        cacheBytes += cost;
        cache.emplace(key, CachedImage{ stamp, candidate, cost });
        return candidate;
    }

    static bool IsKnownFailure(const std::string& key, const RayoMd::File::Stamp& stamp) {
        if (key.empty()) return false;
        std::lock_guard<std::mutex> lock(CacheMutex());
        auto& failures = FailureCache();
        auto it = failures.find(key);
        return it != failures.end() && it->second == stamp;
    }

    static void StoreFailure(const std::string& key, const RayoMd::File::Stamp& stamp) {
        if (key.empty() || key.size() > 4096) return;
        std::lock_guard<std::mutex> lock(CacheMutex());
        ForgetCachedImage(key);   // a file that no longer decodes, or is gone
        auto& failures = FailureCache();
        if (failures.size() >= 256) failures.clear();
        failures[key] = stamp;
    }
};

// The text of an SVG in the standard fonts (BuildStandardPdfBytes): Helvetica, and Helvetica-Bold
// for bold, in WinAnsiEncoding; a character without a code shows as its base letter or '?'.
class StandardSvgHost : public Internal::SvgHost {
public:
    explicit StandardSvgHost(ImageRegistry& registry) : images(registry) {}

    double TextWidth(std::string_view text, double size, bool bold) override {
        std::string latin;
        RayoMd::Text::TranscodeToWinAnsiLossy(text, latin);
        return Internal::StandardTextWidth(latin, size, bold ? Internal::StandardTextFont::Bold : Internal::StandardTextFont::Regular);
    }

    void AppendText(std::string& out, std::string_view text, bool, double) override {
        std::string latin;
        RayoMd::Text::TranscodeToWinAnsiLossy(text, latin);
        const size_t start = out.size();
        out.resize(start + latin.size() * 4 + 2);
        char* end = &out[start];
        *end++ = '(';
        end = WriteEscapedLiteral(end, latin);
        *end++ = ')';
        out.resize((size_t)(end - out.data()));
    }

    bool HasBoldFace() const override { return true; }
    bool Cancelled() const override { return BuildCancelled(); }
    int AddImage(std::string_view bytes, int& width, int& height) override { return images.AddDecoded(bytes, width, height); }

private:
    ImageRegistry& images;
};

// The text of an SVG in the document's TrueType font (BuildUnicodePdfBytes), whose subset then has
// its glyphs; bold text in a theme's bold face, /F2, when it has one, else the form draws bold.
class UnicodeSvgHost : public Internal::SvgHost {
public:
    UnicodeSvgHost(const TtfFont& textFont, UsedCidSet& usedCids, ImageRegistry& registry, const TtfFont* boldFont,
        UsedCidSet* boldCids, bool& took, RightLayout* rightLayout, std::vector<Internal::SvgTextRun>* textRuns = nullptr)
        : borrowed(took), font(textFont), cids(usedCids), images(registry), bold(boldFont), boldSet(boldCids), runs(textRuns), right(rightLayout) {}

    double TextWidth(std::string_view text, double size, bool isBold) override {
        const bool face = isBold && bold != nullptr;
        std::wstring wide = Utf8ToWide(text);
        if (right != nullptr) wide = right->text.Line(wide, face ? 1 : 0, Internal::Bidi::kAuto);
        return TinyPdf::TextWidth(face ? *bold : font, wide, size);
    }

    void AppendText(std::string& out, std::string_view text, bool isBold, double size) override {
        const std::wstring wide = Utf8ToWide(text);
        const size_t start = out.size();
        const bool face = isBold && bold != nullptr;
        if (right != nullptr && !right->text.Plain(wide)) {
            borrowed = true;
            const std::wstring line = right->text.Line(wide, face ? 1 : 0, Internal::Bidi::kAuto);
            AppendRightCodes(out, line, *right, face ? 1 : 0, face ? *bold : font, face ? *boldSet : cids, size);
            return;
        }
        out.resize(start + CidTextBytes(wide));
        out.resize((size_t)(WriteCidText(&out[start], face ? *bold : font, wide, face ? *boldSet : cids) - out.data()));
        if (runs != nullptr) Internal::NoteSvgTextRun(*runs, face, wide);
    }

    bool HasBoldFace() const override { return bold != nullptr; }
    bool Cancelled() const override { return BuildCancelled(); }
    int AddImage(std::string_view bytes, int& width, int& height) override { return images.AddDecoded(bytes, width, height); }

protected:
    bool& borrowed;     // whether text took more than the document's fonts have in any build

private:
    const TtfFont& font;
    UsedCidSet& cids;
    ImageRegistry& images;
    const TtfFont* bold;
    UsedCidSet* boldSet;
    std::vector<Internal::SvgTextRun>* runs;   // AppendText's runs, when noted (ImageRegistry::AddDiagram)
    RightLayout* right;
};

// The same in a deck's fonts: what the regular or bold one lacks comes from others (DeckFonts::ForEachPart), after
// which the form's font is named again.
class DeckSvgHost final : public UnicodeSvgHost {
public:
    DeckSvgHost(const TtfFont& textFont, UsedCidSet& usedCids, ImageRegistry& registry, const TtfFont* boldFont, UsedCidSet* boldCids,
        std::vector<Internal::SvgTextRun>* textRuns, DeckFonts& deckFonts, bool& took)
        : UnicodeSvgHost(textFont, usedCids, registry, boldFont, boldCids, took, nullptr, textRuns), fonts(deckFonts) {}

    double TextWidth(std::string_view text, double size, bool isBold) override {
        return fonts.Covers(text) ? UnicodeSvgHost::TextWidth(text, size, isBold) : fonts.Width(fonts.Shown(text, isBold ? 1 : 0), isBold ? 1 : 0) * size;
    }
    void AppendText(std::string& out, std::string_view text, bool isBold, double size) override {
        if (fonts.Covers(text)) {
            UnicodeSvgHost::AppendText(out, text, isBold, size);
            return;
        }
        borrowed = true;
        uint8_t current = isBold ? DeckFonts::kBold : DeckFonts::kRegular;
        bool first = true;
        const auto choose = [&](uint8_t number) {
            if (!first) out += " Tj\n";
            first = false;
            if (number == current) return;
            current = number;
            out += "/F";
            out += (char)('1' + number);
            out += ' ';
            AppendF(out, size);
            out += " Tf\n";
        };
        fonts.ForEachPart(fonts.Shown(text, isBold ? 1 : 0), isBold ? 1 : 0, [&](const DeckFonts::Choice& choice, std::wstring_view codes) {
            choose(choice.font);
            out += CidText(*fonts.Font(choice.font), std::wstring(codes), fonts.Cids(choice.font));
        });
        if (first) out += "()";
    }

private:
    DeckFonts& fonts;
};

bool ImageRegistry::ConvertSvgImage(std::string_view svg, PdfImage& image, std::vector<Internal::SvgTextRun>* runs) {
    svgAttempted = true;
    auto form = std::make_shared<Internal::SvgForm>();
    const size_t rasters = images.size();   // its data: images go after them (AddDecoded)
    bool converted = false;
    borrowed = false;
    if (deckFonts != nullptr) {
        DeckSvgHost host(*svgFont, *svgCids, *this, svgBoldFont, svgBoldCids, runs, *deckFonts, borrowed);
        converted = Internal::ConvertSvg(svg, host, *form);
    } else if (svgFont != nullptr) {
        UnicodeSvgHost host(*svgFont, *svgCids, *this, svgBoldFont, svgBoldCids, borrowed, right, runs);
        converted = Internal::ConvertSvg(svg, host, *form);
    } else {
        StandardSvgHost host(*this);
        converted = Internal::ConvertSvg(svg, host, *form);
    }
    if (!converted || !(form->width > 0.0) || !(form->height > 0.0)) {
        images.resize(rasters);   // a form not drawn keeps none of its images in the file
        return false;
    }
    // Its size in pixels at 96 dpi, as RenderImage sizes raster images.
    const auto pixels = [](double points) { return (int)RayoMd::ExactMath::LRound(std::clamp(points * 96.0 / 72.0, 1.0, 100000.0)); };
    image.width = pixels(form->width);
    image.height = pixels(form->height);
    image.svg = std::move(form);
    return true;
}

void ImageRegistry::ReplaySvgText(const std::vector<Internal::SvgTextRun>& runs) {
    for (const Internal::SvgTextRun& run : runs) {
        CidText(run.bold ? *svgBoldFont : *svgFont, run.text, run.bold ? *svgBoldCids : *svgCids);
    }
}

bool ImageRegistry::ConvertSvgFile(const std::string& key, const RayoMd::File::Stamp& stamp, std::string_view svg,
    SharedPdfImage& shared) {
    const size_t base = images.size();
    const uint32_t refused = failures.Count();   // AddDecoded counts an image the budget refused
    const std::shared_ptr<Internal::ConvertedSvg> kept = Internal::NewConvertedSvg();
    Internal::CountSvgFileConversion();
    PdfImage image;
    if (!ConvertSvgImage(svg, image, svgFont != nullptr ? &kept->runs : nullptr)) return false;
    shared = std::make_shared<PdfImage>(std::move(image));
    if (failures.Count() != refused || BuildCancelled()) return true;
    const Internal::SvgForm& form = *shared->svg;
    size_t bytes = form.content.size() + form.extGStates.size() + form.shadings.size();
    for (size_t index = base; index < images.size(); index++) {
        kept->images.push_back(images[index]);
        bytes += ImageCacheCost(*images[index]);
    }
    if (borrowed || MetRight()) return true;   // its fonts are this deck's, its codes this build's
    kept->image = shared;
    kept->base = base;
    kept->stamp = stamp;
    std::string storage;
    Internal::KeepConvertedSvg(SvgKey(key, storage), kept, bytes);
    return true;
}

bool ImageRegistry::TakeConvertedSvg(const std::string& key, const RayoMd::File::Stamp& stamp, SharedPdfImage& shared) {
    std::string storage;
    const std::shared_ptr<const Internal::ConvertedSvg> kept = Internal::FindConvertedSvg(SvgKey(key, storage), stamp, images.size());
    if (!kept) return false;
    const DecodeBudget before = budget;
    for (const std::shared_ptr<const void>& raster : kept->images) {
        SharedPdfImage image = std::static_pointer_cast<const PdfImage>(raster);
        if (!budget.Take(image->decodedPixels)) {
            budget = before;
            images.resize(kept->base);
            return false;
        }
        images.push_back(std::move(image));
    }
    // What ConvertSvgImage left behind besides: the flag, and the glyphs in the sets.
    svgAttempted = true;
    ReplaySvgText(kept->runs);
    shared = std::static_pointer_cast<const PdfImage>(kept->image);
    return true;
}

bool ImageRegistry::AddDiagram(std::string_view source, int& index, const PdfTheme::Palette* colors) {
    if (!options.diagrams) return false;
    PdfTheme theme;
    if (colors != nullptr) {
        theme.accentColor = options.theme.accentColor;
        theme.palette = *colors;
    }
    const Internal::Mermaid::Palette palette = Internal::Mermaid::PaletteFor(colors != nullptr ? theme : options.theme, options.blackText);
    const Internal::DiagramKey key{ svgFont != nullptr, svgFont != nullptr ? svgFont->loadId : 0,
        svgBoldFont != nullptr ? svgBoldFont->loadId : 0, &palette, source };
    // Perhaps in other fonts of this deck, or in codes of this build.
    const bool borrows = (deckFonts != nullptr || right != nullptr) && (source.find_first_of("&#") != std::string_view::npos ||
        (deckFonts != nullptr ? !deckFonts->Covers(source) : !right->text.Plain(Utf8ToWide(source))));
    if (const std::shared_ptr<const Internal::DrawnDiagram> cached = borrows ? nullptr : Internal::FindDrawnDiagram(key)) {
        // What ConvertSvgImage left behind for the first build: the flag, and the glyphs in the sets.
        svgAttempted = true;
        ReplaySvgText(cached->runs);
        index = (int)images.size();
        images.push_back(std::static_pointer_cast<const PdfImage>(cached->image));
        return true;
    }
    std::string svg;
    bool made = false;
    if (deckFonts != nullptr) {
        DeckSvgHost host(*svgFont, *svgCids, *this, svgBoldFont, svgBoldCids, nullptr, *deckFonts, borrowed);
        made = Internal::Mermaid::ToSvg(source, host, palette, svg);
    } else if (svgFont != nullptr) {
        UnicodeSvgHost host(*svgFont, *svgCids, *this, svgBoldFont, svgBoldCids, borrowed, right);
        made = Internal::Mermaid::ToSvg(source, host, palette, svg);
    } else {
        StandardSvgHost host(*this);
        made = Internal::Mermaid::ToSvg(source, host, palette, svg);
    }
    PdfImage image;
    const std::shared_ptr<Internal::DrawnDiagram> drawn = Internal::NewDrawnDiagram();
    if (!made || !ConvertSvgImage(svg, image, svgFont != nullptr ? &drawn->runs : nullptr)) return false;
    // Colours a diagram's `style` and `classDef` give as greys too; the form is this call's own.
    if (options.blackText) Internal::PrintColors(const_cast<Internal::SvgForm&>(*image.svg).content);
    Internal::CountDiagramLayout();
    SharedPdfImage shared = std::make_shared<PdfImage>(std::move(image));
    const Internal::SvgForm& form = *shared->svg;
    drawn->image = shared;
    index = (int)images.size();
    images.push_back(std::move(shared));
    // A form of the document's own images stays its own.
    if (form.images.empty() && !BuildCancelled() && !borrows && !MetRight()) {
        Internal::KeepDrawnDiagram(key, drawn, form.content.size() + form.extGStates.size() + form.shadings.size());
    }
    return true;
}

static std::string BuildImageStreamDict(const PdfImage& image, int smaskId) {
    std::string dict;
    dict.reserve(256 + image.colorSpace.size() + image.filter.size() + image.decodeParms.size());
    dict += "/Type /XObject /Subtype /Image /Width ";
    AppendInt(dict, image.width);
    dict += " /Height ";
    AppendInt(dict, image.height);
    dict += " /ColorSpace ";
    dict += image.colorSpace;
    dict += " /BitsPerComponent ";
    AppendInt(dict, image.bitsPerComponent);
    if (!image.filter.empty()) {
        dict += " /Filter ";
        dict += image.filter;
    }
    if (!image.decodeParms.empty()) {
        dict += " /DecodeParms ";
        dict += image.decodeParms;
    }
    if (smaskId > 0) {
        dict += " /SMask ";
        AppendInt(dict, smaskId);
        dict += " 0 R";
    }
    return dict;
}

static std::string BuildMaskStreamDict(const PdfImage& image) {
    std::string dict;
    dict.reserve(128);
    dict += "/Type /XObject /Subtype /Image /Width ";
    AppendInt(dict, image.width);
    dict += " /Height ";
    AppendInt(dict, image.height);
    dict += " /ColorSpace /DeviceGray /BitsPerComponent 8";
    if (!image.maskFilter.empty()) {
        dict += " /Filter ";
        dict += image.maskFilter;
    }
    if (!image.maskDecodeParms.empty()) {
        dict += " /DecodeParms ";
        dict += image.maskDecodeParms;
    }
    return dict;
}

// `value`, 0 or more, with eight decimals: the scale of a form's /Matrix, as small as 1/1000.
RAYOMD_COLD static void AppendFraction8(std::string& out, double value) {
    const uint64_t scaled = (uint64_t)RayoMd::ExactMath::LlRound(std::min(value, 1e9) * 1e8);
    AppendSize(out, (size_t)(scaled / 100000000u));
    char fraction[9];
    uint64_t rest = scaled % 100000000u;
    for (int digit = 7; digit >= 0; digit--) {
        fraction[digit] = (char)('0' + rest % 10u);
        rest /= 10u;
    }
    out += '.';
    out.append(fraction, 8);
}

// The form XObjects of the PDF pages the document shows. Their large streams stay where their files have them, as those of
// images do (AddImageApart).
RAYOMD_COLD static void AddPdfPages(PdfObjects& pdf, const std::vector<SharedPdfImage>& images, bool compress, std::vector<int>& ids) {
    struct Objects final : Internal::PdfObjectSink {
        explicit Objects(PdfObjects& target) : pdf(target) {}
        int Reserve() override { return pdf.Reserve(); }
        void Object(int id, std::string&& text) override { pdf.Fill(id, std::move(text), {}, false); }
        void Stream(int id, std::string&& head, std::string_view data) override { pdf.Fill(id, std::move(head), data, true); }
        PdfObjects& pdf;
    } objects(pdf);
    const size_t before = (size_t)pdf.Count();
    Internal::PdfPageCopies copies(objects, compress);
    const auto files = std::make_shared<std::vector<std::shared_ptr<const Internal::PdfFile>>>();
    for (size_t index = 0; index < images.size(); index++) {
        const Internal::SvgForm* const form = images[index]->svg.get();
        if (form == nullptr || !form->pdfPage) continue;
        const Internal::PdfPageForm& page = *static_cast<const Internal::PdfPageForm*>(form);
        ids[index] = copies.Add(page);
        if (files->empty() || files->back() != page.file) files->push_back(page.file);
    }
    if (g_output != nullptr) pdf.MoveApart(before, *g_output, files);
}

// The form XObjects of SVG images (AddImageObjects), each over the unit square as an image is, so
// that pages draw both alike. A form's text names the document's fonts, /F1 `regularFont` and /F2
// `boldFont` (0 for none), a deck's also `otherFonts` (" /F6 12 0 R"), and its images those of the document by their ids.
RAYOMD_COLD static void AddSvgForms(PdfObjects& pdf, const std::vector<SharedPdfImage>& images, int regularFont,
    int boldFont, bool compress, const std::string& otherFonts, std::vector<int>& ids) {
    for (size_t index = 0; index < images.size(); index++) {
        const Internal::SvgForm* form = images[index]->svg.get();
        if (form == nullptr || form->pdfPage) continue;
        std::string dict = "/Type /XObject /Subtype /Form /BBox [0 0 ";
        AppendF(dict, form->width);
        dict += " ";
        AppendF(dict, form->height);
        dict += "] /Matrix [";
        AppendFraction8(dict, 1.0 / form->width);
        dict += " 0 0 ";
        AppendFraction8(dict, 1.0 / form->height);
        dict += " 0 0] /Resources <<";
        if (form->text) {
            dict += " /Font << /F1 ";
            AppendInt(dict, regularFont);
            dict += " 0 R";
            if (boldFont != 0) {
                dict += " /F2 ";
                AppendInt(dict, boldFont);
                dict += " 0 R";
            }
            dict += otherFonts;
            dict += " >>";
        }
        if (!form->extGStates.empty()) {
            dict += " /ExtGState << ";
            dict += form->extGStates;
            dict += " >>";
        }
        if (!form->shadings.empty()) {
            dict += " /Shading << ";
            dict += form->shadings;
            dict += " >>";
        }
        if (!form->images.empty()) {
            dict += " /XObject <<";
            for (const int image : form->images) {
                dict += " /Im";
                AppendInt(dict, image + 1);
                dict += " ";
                AppendInt(dict, ids[(size_t)image]);
                dict += " 0 R";
            }
            dict += " >>";
        }
        dict += " >>";
        std::string packed;
        if (compress && CompressPayload(form->content, packed)) {
            dict += " /Filter /FlateDecode";
            ids[index] = pdf.AddStream(dict, packed);
        } else {
            ids[index] = pdf.AddStreamView(dict, form->content);
        }
    }
}

// A large stream of an image of the build is a piece of the output where that takes any. 0 for another.
RAYOMD_COLD static int AddImageApart(PdfObjects& pdf, const SharedPdfImage& image, const std::string& stream, const std::string& dict) {
    const bool unread = image->file != nullptr && &stream == &image->stream;
    if (!unread && stream.size() < RayoMd::File::Pieces::kLeastApart) return 0;
    RayoMd::File::Pieces::Piece piece;
    if (unread) piece.file = image->file;
    else piece.held = stream, piece.keeper = image;
    return pdf.AddStreamApart(dict, *g_output, std::move(piece));
}

// The images' XObjects, by their index in the registry: raster images, then the forms of SVG
// images, which draw rasters of their own (AddSvgForms).
static std::vector<int> AddImageObjects(PdfObjects& pdf, const std::vector<SharedPdfImage>& images, int regularFont,
    int boldFont, bool compress, const std::string& otherFonts = std::string()) {
    std::vector<int> ids(images.size(), 0);
    bool forms = false;
    const auto add = [&pdf](const SharedPdfImage& image, const std::string& stream, const std::string& dict) {
        const int id = g_output != nullptr ? AddImageApart(pdf, image, stream, dict) : 0;
        return id != 0 ? id : pdf.AddStreamView(dict, stream);
    };
    for (size_t index = 0; index < images.size(); index++) {
        const PdfImage& image = *images[index];
        if (image.svg) {
            forms = true;
            continue;
        }
        int smaskId = 0;
        if (!image.maskStream.empty()) {
            smaskId = add(images[index], image.maskStream, BuildMaskStreamDict(image));
        }
        ids[index] = add(images[index], image.stream, BuildImageStreamDict(image, smaskId));
    }
    if (forms) {
        AddPdfPages(pdf, images, compress, ids);
        AddSvgForms(pdf, images, regularFont, boldFont, compress, otherFonts, ids);
    }
    return ids;
}

static void AppendXObjectResources(std::string& page, const std::vector<int>& imageObjectIds) {
    if (imageObjectIds.empty()) return;
    page += " /XObject << ";
    for (size_t i = 0; i < imageObjectIds.size(); i++) {
        page += "/Im";
        AppendSize(page, i + 1);
        page += " ";
        AppendInt(page, imageObjectIds[i]);
        page += " 0 R ";
    }
    page += ">>";
}

// A link target as the body of a PDF literal string. /URI takes 7-bit ASCII, so the target's
// UTF-8 bytes from 0x80 are percent-encoded (an IRI as a URI, RFC 3987); `winAnsi` targets
// come from transcoded text and turn back into UTF-8 first. Written through a pointer, at most
// three bytes a byte: one push_back a byte cost a library call where GCC did not inline it.
static void AppendUriLiteral(std::string& out, std::string_view url, bool winAnsi) {
    std::string utf8;
    if (winAnsi && !IsAllAscii(url)) {
        utf8 = RayoMd::Text::WinAnsiToUtf8(url);
        url = utf8;
    }
    static const char kHex[] = "0123456789ABCDEF";
    const size_t at = out.size();
    ResizeForOverwrite(out, at + url.size() * 3);
    char* cursor = &out[at];
    for (const char ch : url) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (byte >= 0x80) {
            cursor[0] = '%';
            cursor[1] = kHex[byte >> 4];
            cursor[2] = kHex[byte & 0x0F];
            cursor += 3;
            continue;
        }
        if (byte < 32 || byte == 127) continue;
        if (ch == '(' || ch == ')' || ch == '\\') *cursor++ = '\\';
        *cursor++ = ch;
    }
    ResizeForOverwrite(out, (size_t)(cursor - out.data()));
}

// ---- Headings: the outline (bookmarks) and the targets of internal links -----------------

// A heading's text after its number and a space (--number-headings, Internal::NumberHeadings).
RAYOMD_COLD static std::string NumberedText(std::string_view number, std::string_view text) {
    std::string numbered;
    numbered.reserve(number.size() + 1 + text.size());
    numbered.append(number);
    numbered += ' ';
    numbered += text;
    return numbered;
}

// Heading text without its footnote references (kMathTextOpen, kNoteMark ... kMathTextClose).
RAYOMD_COLD static std::string WithoutFootnotes(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (size_t at = 0; at < text.size();) {
        if (text[at] == Internal::kMathTextOpen && at + 1 < text.size() && text[at + 1] == Internal::kNoteMark) {
            const size_t close = text.find(Internal::kMathTextClose, at);
            if (close != std::string_view::npos) {
                at = close + 1;
                continue;
            }
        }
        out += text[at++];
    }
    return out;
}

// The headings of a document with footnotes, without their references, for anchors, bookmarks
// and titles; `titles` holds the text of those that had one.
RAYOMD_COLD static const std::vector<HeadingMark>& TitledHeadings(const std::vector<HeadingMark>& headings,
    std::vector<HeadingMark>& out, std::vector<std::string>& titles) {
    titles.reserve(headings.size());     // no growth: the marks see into it
    out = headings;
    for (HeadingMark& heading : out) {
        if (heading.text.find(Internal::kNoteMark) == std::string_view::npos) continue;
        titles.push_back(WithoutFootnotes(heading.text));
        heading.text = titles.back();
    }
    return out;
}

// The emoji of the build on this thread (BuildWithEmoji), or null.
static thread_local Internal::EmojiSet* t_emoji = nullptr;

// Whether heading text has formulas.
static bool HasFormulas(std::string_view text) {
    return memchr(text.data(), Internal::kMathTextOpen, text.size()) != nullptr;
}
// Whether a bookmark or a title says heading text in other words (PlainHeading): one with formulas, which a deck (`deck`)
// shows as their TeX, or, in a build that has emoji, maybe with marks for them.
static inline bool NeedsPlainHeading(std::string_view text, bool deck) {
    return (!deck && HasFormulas(text)) || t_emoji != nullptr;
}
// Its formulas as plain text, "x^2" as "x\u00B2", and its emoji as typed. In UTF-8, whatever the text is in.
RAYOMD_COLD static std::string PlainHeading(std::string_view text, bool winAnsi, bool deck) {
    const std::string utf8 = winAnsi && !IsAllAscii(text) ? RayoMd::Text::WinAnsiToUtf8(text) : std::string(text);
    return deck ? Internal::TypedText(utf8) : Internal::PlainText(utf8);
}

// Writes `text`, a heading as the parser left it, as a PDF text string: ASCII as a literal,
// other text as UTF-16BE with its byte order mark. Control bytes, the formula markers among
// them, are dropped. Needs room for text.size() * 4 + 6 bytes.
static char* WriteTextString(char* out, std::string_view text, bool winAnsi) {
    if (IsAllAscii(text)) {
        *out++ = '(';
        out = WriteEscapedLiteral(out, text);
        *out++ = ')';
        return out;
    }
    std::string utf8;
    if (winAnsi) utf8 = RayoMd::Text::WinAnsiToUtf8(text);
    memcpy(out, "<FEFF", 5);
    out += 5;
    for (const wchar_t unit : Utf8ToWide(winAnsi ? std::string_view(utf8) : text)) {
        if ((uint32_t)unit >= 0x20) out = WriteHex4(out, (uint16_t)unit);
    }
    *out++ = '>';
    return out;
}

#ifdef RAYOMD_BUILD_SESSION
// What a session's build reads and writes of the assembly (build_session.h's AssemblyTape): this
// build's tape, and the last build's when it was made for targets and titles in the same encoding
// and with the same annotation flags (else null: nothing is taken).
struct SessionAssembly {
    Internal::LayoutSession* session = nullptr;
    Internal::AssemblyTape* next = nullptr;
    const Internal::AssemblyTape* last = nullptr;

    RAYOMD_COLD SessionAssembly(Internal::LayoutSession* layout, bool winAnsi, bool print) {
        if (layout == nullptr || (next = layout->NextAssembly()) == nullptr) return;
        session = layout;
        next->winAnsi = winAnsi;
        next->print = print;
        last = layout->LastAssembly();
        if (last != nullptr && (last->winAnsi != winAnsi || last->print != print)) last = nullptr;
    }
};

// AddOutline in a session's build: entry `index`, which `key` and `title` make, is the last build's
// bytes again when its entry `index` had the same title, objects and top (an entry of headings the
// edit left alone, where it added no object before the outline); appended to `storage`, the tape's.
RAYOMD_COLD static bool TakeOutlineEntry(SessionAssembly& assembly, size_t index, const Internal::AssemblyTape::Entry& key,
    std::string_view title, std::string& storage) {
    const Internal::AssemblyTape* const last = assembly.last;
    if (last == nullptr || index >= last->entries.size()) return false;
    const Internal::AssemblyTape::Entry& old = last->entries[index];
    const size_t titleBegin = index == 0 ? 0 : last->entries[index - 1].titleEnd;
    if (old.top != key.top || memcmp(old.ids, key.ids, sizeof key.ids) != 0 || old.count != key.count ||
        std::string_view(last->titles).substr(titleBegin, old.titleEnd - titleBegin) != title) {
        return false;
    }
    const size_t begin = index == 0 ? last->entriesStart : last->entries[index - 1].end;
    storage.append(last->outline, begin, old.end - begin);
    return true;
}

// The entry AddOutline just wrote or took, for the next build.
RAYOMD_COLD static void NoteOutlineEntry(SessionAssembly& assembly, Internal::AssemblyTape::Entry key, std::string_view title,
    size_t end) {
    Internal::AssemblyTape& next = *assembly.next;
    next.titles.append(title.data(), title.size());
    key.titleEnd = next.titles.size();
    key.end = end;
    next.entries.push_back(key);
}
#endif

// PDF/UA-2: the action that goes to `top` of `page`, and to the structure element `element` there, which
// it asks every destination in the document to name (ISO 14289-2, 8.8); at most kStructureGoToBytes.
constexpr size_t kStructureGoToBytes = 96 + 2 * RayoMd::Text::kFixed2MaxChars;
RAYOMD_COLD static char* WriteStructureGoTo(char* out, int page, double top, int element) {
    const auto lit = [&out](std::string_view text) {
        memcpy(out, text.data(), text.size());
        out += text.size();
    };
    const auto destination = [&](std::string_view key, int object) {
        lit(key);
        // As size_t, like AddOutline's: one more to_chars of int, and GCC no longer inlines AppendInt's (+0.6 % on small documents).
        out = std::to_chars(out, out + 20, static_cast<size_t>(object)).ptr;
        lit(" 0 R /XYZ null ");
        out = RayoMd::Text::WriteFixed2(out, top);
        lit(" null]");
    };
    lit("<< /S /GoTo");
    destination(" /D [", page);
    destination(" /SD [", element);
    lit(" >>");
    return out;
}

// Adds the outline of `headings`, nested by level with every entry open, and its entry to
// `catalog`. The entries are written one after another into `storage`, which must outlive
// BuildInto, with one growth instead of a string each.
// `structure`: PDF/UA-2's tree, whose elements the entries go to.
// In a session's build (`assembly`), `storage` is its tape's (AssemblyTape::outline).
RAYOMD_COLD static void AddOutline(PdfObjects& pdf, std::string& catalog, const std::vector<HeadingMark>& headings,
    const std::vector<int>& pageIds, bool winAnsi, bool deck, const Internal::StructTree* structure, std::string& storage
#ifdef RAYOMD_BUILD_SESSION
    , SessionAssembly* assembly = nullptr
#endif
    ) {
    if (headings.empty() || pageIds.empty()) return;
    constexpr size_t kNone = std::string::npos;
    constexpr size_t kRootBytes = 128;      // the root's text
    // An entry's text but its title: five object numbers of up to ten digits, a count and the top, or an action.
    constexpr size_t kEntryBytes = 192 + kStructureGoToBytes;
    struct Entry {
        size_t parent = kNone, first = kNone, last = kNone, previous = kNone, next = kNone;
        size_t descendants = 0;
        size_t end = 0;                     // of its text in `storage`
    };
    const size_t count = headings.size();
    KeptLocal<std::vector<Entry>, 0> keptEntries;     // kept from export to export, as the scratch
    std::vector<Entry>& entries = keptEntries.value;
    entries.assign(count, Entry());
    Entry root;
    // The entries that enclose the next one, by rising level: levels 1 to 6 nest six deep.
    size_t open[6];
    size_t depth = 0;
    size_t bytes = kRootBytes;              // about what the outline takes with ASCII titles
    for (size_t index = 0; index < count; index++) {
        while (depth > 0 && headings[open[depth - 1]].level >= headings[index].level) depth--;
        Entry& entry = entries[index];
        Entry& parent = depth > 0 ? entries[open[depth - 1]] : root;
        entry.parent = depth > 0 ? open[depth - 1] : kNone;
        if (parent.last != kNone) {
            entries[parent.last].next = index;
            entry.previous = parent.last;
        } else {
            parent.first = index;
        }
        parent.last = index;
        for (size_t at = 0; at < depth; at++) entries[open[at]].descendants++;
        open[depth++] = index;
        bytes += headings[index].text.size() + 128;
    }

    // The root's object, then the entries' in order: entry `index` is object rootId + 1 + index.
    // Each is written in a scratch buffer, which stays in the cache and grows only for a longer
    // title, and then appended, so that `storage` gets only the bytes it keeps.
    const int rootId = pdf.Reserve();
    const auto id = [rootId](size_t index) { return (size_t)rootId + 1 + index; };
    const auto lit = [](char* out, std::string_view text) {
        memcpy(out, text.data(), text.size());
        return out + text.size();
    };
    const auto number = [](char* out, size_t value) { return std::to_chars(out, out + 20, value).ptr; };
    storage.reserve(storage.size() + bytes);
    const size_t rootStart = storage.size();
    KeptLocal<std::string, 2> keptScratch;
    std::string& scratch = keptScratch.value;
    scratch.resize(kRootBytes);
    char* out = lit(&scratch[0], "<< /Type /Outlines /First ");
    out = number(out, id(root.first));
    out = lit(out, " 0 R /Last ");
    out = number(out, id(root.last));
    out = lit(out, " 0 R /Count ");
    out = number(out, count);
    out = lit(out, " >>");
    storage.append(scratch.data(), (size_t)(out - scratch.data()));
    root.end = storage.size();
#ifdef RAYOMD_BUILD_SESSION
    if (assembly != nullptr) assembly->next->entriesStart = storage.size();
#endif
    for (size_t index = 0; index < count; index++) {
        const HeadingMark& heading = headings[index];
        Entry& entry = entries[index];
#ifdef RAYOMD_BUILD_SESSION
        // What the entry's bytes are made of besides its title.
        Internal::AssemblyTape::Entry key{};
        if (assembly != nullptr) {
            memcpy(&key.top, &heading.top, sizeof key.top);
            key.ids[0] = static_cast<int>(entry.parent == kNone ? (size_t)rootId : id(entry.parent));
            key.ids[1] = entry.previous == kNone ? 0 : static_cast<int>(id(entry.previous));
            key.ids[2] = entry.next == kNone ? 0 : static_cast<int>(id(entry.next));
            key.ids[3] = entry.first == kNone ? 0 : static_cast<int>(id(entry.first));
            key.ids[4] = entry.first == kNone ? 0 : static_cast<int>(id(entry.last));
            key.ids[5] = pageIds[std::min(heading.page, pageIds.size() - 1)];
            key.count = entry.first == kNone ? 0 : entry.descendants;
            if (TakeOutlineEntry(*assembly, index, key, heading.text, storage)) {
                entry.end = storage.size();
                NoteOutlineEntry(*assembly, key, heading.text, entry.end);
                continue;
            }
        }
#endif
        std::string plain;
        const bool reworded = NeedsPlainHeading(heading.text, deck);
        if (reworded) plain = PlainHeading(heading.text, winAnsi, deck);
        const std::string_view title = reworded ? std::string_view(plain) : heading.text;
        const size_t room = title.size() * 4 + 6 + kEntryBytes;
        if (scratch.size() < room) scratch.resize(room);
        out = lit(&scratch[0], "<< /Title ");
        out = WriteTextString(out, title, winAnsi && !reworded);
        out = lit(out, " /Parent ");
        out = number(out, entry.parent == kNone ? (size_t)rootId : id(entry.parent));
        out = lit(out, " 0 R");
        if (entry.previous != kNone) {
            out = lit(out, " /Prev ");
            out = number(out, id(entry.previous));
            out = lit(out, " 0 R");
        }
        if (entry.next != kNone) {
            out = lit(out, " /Next ");
            out = number(out, id(entry.next));
            out = lit(out, " 0 R");
        }
        if (entry.first != kNone) {
            out = lit(out, " /First ");
            out = number(out, id(entry.first));
            out = lit(out, " 0 R /Last ");
            out = number(out, id(entry.last));
            out = lit(out, " 0 R /Count ");
            out = number(out, entry.descendants);
        }
        const int page = pageIds[std::min(heading.page, pageIds.size() - 1)];
        if (structure != nullptr) {
            out = lit(out, " /A ");
            out = WriteStructureGoTo(out, page, heading.top + 4.0,
                structure->ObjectOf(structure->ElementOf({ Internal::StructTarget::Heading, 0, index }, heading.page)));
            out = lit(out, " >>");
        } else {
            out = lit(out, " /Dest [");
            out = number(out, (size_t)page);
            out = lit(out, " 0 R /XYZ null ");
            out = RayoMd::Text::WriteFixed2(out, heading.top + 4.0);
            out = lit(out, " null] >>");
        }
        storage.append(scratch.data(), (size_t)(out - scratch.data()));
        entry.end = storage.size();
#ifdef RAYOMD_BUILD_SESSION
        if (assembly != nullptr) NoteOutlineEntry(*assembly, key, heading.text, entry.end);
#endif
    }

    // The text is complete and no longer moves.
    const std::string_view text(storage);
    pdf.SetView(rootId, text.substr(rootStart, root.end - rootStart));
    size_t start = root.end;
    for (const Entry& entry : entries) {
        pdf.AddView(text.substr(start, entry.end - start));
        start = entry.end;
    }
    AppendLit(catalog, " /Outlines ");
    AppendInt(catalog, rootId);
    AppendLit(catalog, " 0 R");
}

// ---- Document metadata from the YAML front matter (front_matter.cpp) --------------------------

using Internal::DocumentMetadata;
using Internal::FrontMatterMetadata;

// The document information dictionary: its producer and what the front matter gives. The title
// is the front matter's, else the text of the first heading; a document with neither has none,
// and viewers show the file name instead. Heading text is WinAnsi with `winAnsi`.
RAYOMD_COLD static std::string InfoDictionary(const char* producer, const DocumentMetadata& metadata,
    const std::vector<HeadingMark>& headings, bool winAnsi, bool deck) {
    // Room for every field at once: each takes at most its key, four bytes a byte and six more.
    const size_t title = !metadata.title.empty() ? metadata.title.size()
        : !headings.empty() ? headings.front().text.size() : 0;
    std::string info;
    info.reserve(192 + (title + metadata.author.size() + metadata.subject.size() + metadata.keywords.size()) * 4);
    AppendLit(info, "<< /Producer (");
    info += producer;
    AppendLit(info, ") /Creator (RayoMD)");
    const auto field = [&info](std::string_view key, std::string_view value, bool valueWinAnsi) {
        if (value.empty()) return;
        const size_t at = info.size();
        ResizeForOverwrite(info, at + key.size() + value.size() * 4 + 6);
        memcpy(&info[at], key.data(), key.size());
        const char* const end = WriteTextString(&info[at + key.size()], value, valueWinAnsi);
        ResizeForOverwrite(info, (size_t)(end - info.data()));
    };
    if (!metadata.title.empty()) {
        field(" /Title ", metadata.title, false);
    } else if (!headings.empty()) {
        if (NeedsPlainHeading(headings.front().text, deck)) field(" /Title ", PlainHeading(headings.front().text, winAnsi, deck), false);
        else field(" /Title ", headings.front().text, winAnsi);
    }
    field(" /Author ", metadata.author, false);
    field(" /Subject ", metadata.subject, false);
    field(" /Keywords ", metadata.keywords, false);
    AppendLit(info, " >>");
    return info;
}

// The front matter's language as the catalog's /Lang, which screen readers and text extraction
// use. A language tag needs no escaping.
static void AppendLanguage(std::string& catalog, const DocumentMetadata& metadata) {
    if (metadata.lang.empty()) return;
    AppendLit(catalog, " /Lang (");
    catalog += metadata.lang;
    AppendLit(catalog, ")");
}

// PDF/A-3b and PDF/UA-1: the XMP metadata, which holds the reversible profile's properties when
// a source is embedded, and for PDF/A the sRGB output intent. `source` views the embedded
// Markdown, a std::string, so never a null pointer even when empty (an empty source is embedded
// too), and is a null view when none is. The Info dictionary has to tell what the packet does:
// `metadata` takes the title, else the first heading's text, and every value as both hold it,
// and the Info dictionary is then made from it without the headings. PDF/UA adds what makes a
// document tagged: the structure tree `structTreeRoot`, the language readers speak it in
// (`metadata.lang`) and its title in the viewer's title bar. `ua2`: PDF/UA-2, and PDF/A-4 for A-3b,
// A-4f where a file is `attached`, as the source always is.
RAYOMD_COLD static void AddArchivalCatalogEntries(PdfObjects& pdf, std::string& catalog, DocumentMetadata& metadata,
    const std::vector<HeadingMark>& headings, const char* producer, std::string_view source, bool pdfa,
    int structTreeRoot, bool deck, bool ua2 = false, bool attached = false) {
    metadata.title = Internal::PdfaText(!metadata.title.empty() || headings.empty() ? metadata.title
        : PlainHeading(headings.front().text, false, deck));
    metadata.author = Internal::PdfaText(metadata.author);
    metadata.subject = Internal::PdfaText(metadata.subject);
    metadata.keywords = Internal::PdfaText(metadata.keywords);
    if (pdfa) {
        catalog += " /OutputIntents [<< /Type /OutputIntent /S /GTS_PDFA1 /OutputConditionIdentifier (sRGB IEC61966-2.1)"
            " /RegistryName (http://www.color.org) /Info (sRGB IEC61966-2.1) /DestOutputProfile ";
        AppendInt(catalog, pdf.AddStreamView("/N 3", Internal::SrgbIccProfile()));
        catalog += " 0 R >>]";
    }
    if (structTreeRoot != 0) {
        catalog += " /MarkInfo << /Marked true >> /StructTreeRoot ";
        AppendInt(catalog, structTreeRoot);
        catalog += " 0 R /ViewerPreferences << /DisplayDocTitle true >>";
    }
    catalog += " /Metadata ";
    Internal::PdfaMetadata xmp{ producer, metadata.title, metadata.author, metadata.subject, metadata.keywords,
        source, RAYOMD_VERSION };
    xmp.pdfa = pdfa;
    xmp.pdfua = structTreeRoot != 0;
    xmp.embedded = source.data() != nullptr;
    xmp.ua2 = ua2;
    xmp.attached = attached || xmp.embedded;
    AppendInt(catalog, pdf.AddStream("/Type /Metadata /Subtype /XML", Internal::PdfaXmpMetadata(xmp)));
    catalog += " 0 R";
}

// A link to a heading of this document. AddLinkAnnotationObjects reserves its annotation in
// its page's place; AddInternalLinks writes it once the pages exist, to point straight at the
// heading.
struct InternalLink {
    int id = 0;
    const LinkRect* link = nullptr;
    size_t page = 0;
    double top = 0.0;           // of the view
    Internal::StructTarget target{};   // what is there, for a structure destination
};

// GitHub's heading anchors (HeadingSlug) and the decoding of a link's fragment (PercentDecoded):
// anchors.cpp, which every output format shares.
using Internal::HeadingSlug;
using Internal::PercentDecoded;

// A footnote reference is its number at 0.7 times the size of the text around it, raised by
// 0.36 of that size; the notes after the text are kNoteTextFactor (page_notes.h) times the body
// size, a note's blocks after its first paragraph indented by 16 points.
constexpr double kNoteSizeFactor = 0.7;
constexpr double kNoteRiseFactor = 0.36;
constexpr double kNoteIndent = 16.0;
// HTML's <sup> is set as a footnote number is; <sub> at the same size, lowered by 0.18 of the
// size of the text around it.
constexpr double kScriptDropFactor = 0.18;
// The fill behind HTML's <mark>: the yellow browsers draw.
constexpr std::string_view kMarkFill = "1 0.973 0.773";

// The number of the footnote a span stands for: an InlineMath::Note span, whose text is the
// label, or in heading and cell text a formula that is kNoteMark and the number. 0 for any
// other span and for a note the document does not have.
RAYOMD_COLD static int FootnoteNumber(const Internal::Footnotes* footnotes, const Internal::InlineSpan& span) {
    if (footnotes == nullptr) return 0;
    if (span.math == Internal::InlineMath::Note) {
        const auto found = footnotes->numbers.find(Internal::NormalizeReferenceLabel(span.text));
        return found == footnotes->numbers.end() ? 0 : found->second;
    }
    if (span.text.size() < 2 || span.text.size() > 10 || span.text[0] != Internal::kNoteMark) return 0;
    size_t number = 0;
    for (size_t at = 1; at < span.text.size(); at++) {
        if (span.text[at] < '0' || span.text[at] > '9') return 0;
        number = number * 10 + (size_t)(span.text[at] - '0');
    }
    return number >= 1 && number <= footnotes->notes.size() ? (int)number : 0;
}

// The short rule above the footnotes, from (x, y) `length` to the right.
RAYOMD_COLD static void AppendFootnoteRule(std::string& c, std::string_view color, double x, double y, double length) {
    AppendLit(c, "q ");
    c += color;
    AppendLit(c, " RG 0.5 w ");
    AppendF(c, x);
    AppendLit(c, " ");
    AppendF(c, y);
    AppendLit(c, " m ");
    AppendF(c, x + length);
    AppendLit(c, " ");
    AppendF(c, y);
    AppendLit(c, " l S Q\n");
}

// Where a link goes (AddLinkAnnotationObjects): outside the document, as a URI, or to a place in
// it, whose annotation is then reserved, or nowhere, when the place it names does not exist.
enum class LinkTarget : uint8_t { External, Reserved, Dropped };

// The headings that links to "#anchor" name, and the ids of HTML elements (Block::Anchor), each
// exactly as written. The anchors are made at the first such link, so a document without one
// (links to footnotes and table entries do not count) does no work for them.
class HeadingTargets {
public:
    HeadingTargets(const std::vector<HeadingMark>& headingMarks, bool winAnsiText, double pageHeight,
        const NoteMarks& noteMarks, const std::vector<HeadingMark>* idMarks = nullptr)
        : headings(headingMarks), winAnsi(winAnsiText), pageTop(pageHeight), notes(noteMarks), ids(idMarks) {}

    // The heading of each entry of the table of contents, an index into the headings, or npos.
    void SetContents(const std::vector<size_t>* entryHeadings) { contents = entryHeadings; }
    // In a book: the file these are of, and how many headings and ids lie before its own.
    void SetFile(size_t index, size_t headingsBefore, size_t idsBefore) {
        file = static_cast<uint32_t>(index);
        firstHeading = headingsBefore;
        firstId = idsBefore;
    }

    // Reserves the annotation of `link`, to "#fragment", in `out`; false when no heading has that
    // anchor. The fragment may be percent-encoded and differ from the anchor in case and
    // punctuation. An empty fragment and "top" go to the top of the first page, as in a browser,
    // in a document with footnotes "^N" to note N and "^rN" to its first reference, and in one
    // with a table of contents "\x01N" to the heading of its entry N.
    RAYOMD_COLD bool Reserve(PdfObjects& pdf, const LinkRect& link, std::vector<InternalLink>& out) {
        return ReserveFragment(pdf, link, link.url.View().substr(1), 0, out);
    }

    // A link of a book's file (Target): links to the place `written` names, a fragment as in
    // Reserve, an empty one and "top" to the top of page `topPage`.
    RAYOMD_COLD bool ReserveFragment(PdfObjects& pdf, const LinkRect& link, std::string_view written, size_t topPage,
        std::vector<InternalLink>& out) {
        std::string fragment(written);
        if (winAnsi && !IsAllAscii(fragment)) fragment = RayoMd::Text::WinAnsiToUtf8(fragment);
        fragment = PercentDecoded(fragment);
        if (!notes.notes.empty() && !fragment.empty() && fragment[0] == '^') return ReserveNote(pdf, link, fragment, out);
        if (contents != nullptr && !fragment.empty() && fragment[0] == '\x01') {
            const size_t entry = (size_t)std::strtoull(fragment.c_str() + 1, nullptr, 10);
            if (entry >= contents->size() || (*contents)[entry] >= headings.size()) return false;
            const HeadingMark& heading = headings[(*contents)[entry]];
            out.push_back({ pdf.Reserve(), &link, heading.page, heading.top + 4.0,
                { Internal::StructTarget::Heading, 0, (*contents)[entry] } });
            return true;
        }
        if (!indexed) Index();
        const bool emoji = t_emoji != nullptr;
        if (emoji) DropSymbols(fragment, false);
        auto found = anchors.find(fragment);
        if (found == anchors.end()) found = anchors.find(HeadingSlug(fragment));
        if (found == anchors.end() && emoji) {
            DropSymbols(fragment, true);
            found = anchors.find(HeadingSlug(fragment));
        }
        if (found != anchors.end()) {
            const size_t index = found->second.heading;
            const HeadingMark& heading = Mark(index);
            Internal::StructTarget target{ Internal::StructTarget::Heading, 0, firstHeading + index };
            if (index >= headings.size()) target = { Internal::StructTarget::Id, 0, firstId + index - headings.size() };
            out.push_back({ pdf.Reserve(), &link, heading.page, heading.top + 4.0, target });
            return true;
        }
        const bool top = fragment.empty() || (fragment.size() == 3 && (fragment[0] | 0x20) == 't' &&
            (fragment[1] | 0x20) == 'o' && (fragment[2] | 0x20) == 'p');
        if (top) out.push_back({ pdf.Reserve(), &link, topPage, pageTop });
        return top;
    }

    // Whether `link` goes outside the document or into it ("#fragment", Reserve).
    LinkTarget Target(PdfObjects& pdf, const LinkRect& link, size_t, std::vector<InternalLink>& out) {
        if (link.url.View()[0] != '#') return LinkTarget::External;
        return Reserve(pdf, link, out) ? LinkTarget::Reserved : LinkTarget::Dropped;
    }

private:
    struct Anchor {
        size_t heading = 0;
        int repeats = 0;        // of the anchor in later headings
    };

    // The anchor of a heading with emoji keeps their U+FE0F, which few who write a link see, and which WinAnsi text has lost. So
    // in a build with emoji all go without. An address in WinAnsi text also has "[OK]", "[!]" and "[X]" for three of them, which an
    // anchor, made of what was typed, has not (`words`).
    RAYOMD_COLD static void DropSymbols(std::string& text, bool words) {
        for (const std::string_view symbol : { "\xEF\xB8\x8F", "[OK]", "[!]", "[X]" }) {
            for (size_t at; (at = text.find(symbol)) != std::string::npos;) text.erase(at, symbol.size());
            if (!words) return;
        }
    }

    // Every heading's anchor, a repeated one numbered "-1", "-2", ... as on GitHub, skipping a
    // number that is already another heading's anchor; then every HTML id that is no heading's.
    RAYOMD_COLD void Index() {
        indexed = true;
        std::string utf8;
        for (size_t index = 0; index < headings.size(); index++) {
            std::string_view text = headings[index].text;
            if (winAnsi && !IsAllAscii(text)) text = utf8 = RayoMd::Text::WinAnsiToUtf8(text);
            const bool emoji = t_emoji != nullptr;
            if (emoji) text = utf8 = Internal::TypedText(text);
            std::string anchor = HeadingSlug(text);
            if (emoji) DropSymbols(anchor, false);
            const auto found = anchors.find(anchor);
            if (found != anchors.end()) {
                int& repeats = found->second.repeats;
                const std::string base = std::move(anchor);
                do {
                    anchor = base + '-' + std::to_string(++repeats);
                } while (anchors.count(anchor) != 0);
            }
            anchors.emplace(std::move(anchor), Anchor{ index, 0 });
        }
        for (size_t index = 0; ids != nullptr && index < ids->size(); index++) {
            std::string id((*ids)[index].text);
            if (winAnsi && !IsAllAscii(id)) id = RayoMd::Text::WinAnsiToUtf8(id);
            if (t_emoji != nullptr) DropSymbols(id, false);
            anchors.emplace(std::move(id), Anchor{ headings.size() + index, 0 });
        }
    }

    // Heading `index`, or after the headings, HTML id `index - headings.size()`.
    const HeadingMark& Mark(size_t index) const {
        return index < headings.size() ? headings[index] : (*ids)[index - headings.size()];
    }

    // A link to a footnote or back to its first reference; false when it names neither.
    RAYOMD_COLD bool ReserveNote(PdfObjects& pdf, const LinkRect& link, std::string_view fragment,
        std::vector<InternalLink>& out) {
        const bool back = fragment.size() > 1 && fragment[1] == 'r';
        const std::string_view digits = fragment.substr(back ? 2 : 1);
        size_t number = 0;
        for (const char ch : digits) {
            if (ch < '0' || ch > '9' || number > 1000000) return false;
            number = number * 10 + (size_t)(ch - '0');
        }
        const std::vector<NoteMarks::Point>& points = back ? notes.references : notes.notes;
        if (digits.empty() || number == 0 || number > points.size() || points[number - 1].top == NoteMarks::kUnplaced) {
            return false;
        }
        out.push_back({ pdf.Reserve(), &link, points[number - 1].page, points[number - 1].top + 4.0,
            { back ? Internal::StructTarget::Reference : Internal::StructTarget::Note, file, number - 1 } });
        return true;
    }

    const std::vector<HeadingMark>& headings;
    bool winAnsi = false;
    double pageTop = 0.0;   // the top of a page, where "#top" goes
    bool indexed = false;
    std::unordered_map<std::string, Anchor> anchors;
    const NoteMarks& notes;
    const std::vector<size_t>* contents = nullptr;
    const std::vector<HeadingMark>* ids = nullptr;     // where the HTML ids are, in their text
    uint32_t file = 0;      // SetFile
    size_t firstHeading = 0;
    size_t firstId = 0;
};

// "<< /Type /Annot /Subtype /Link /Rect [...] /Border [0 0 0]": the start of a link annotation;
// `print` adds /F 4, the Print flag PDF/A requires of every annotation.
static void AppendLinkAnnotationStart(std::string& annot, const LinkRect& link, bool print) {
    // One growth and pointer writes, not a call per piece where GCC leaves the appends out of line.
    TailWriter w(annot, 72 + kOperandBytes * 4);
    w.Lit("<< /Type /Annot /Subtype /Link");
    if (print) w.Lit(" /F 4");
    w.Lit(" /Rect [");
    w.Fixed(link.x1);
    w.Lit(" ");
    w.Fixed(link.y1);
    w.Lit(" ");
    w.Fixed(link.x2);
    w.Lit(" ");
    w.Fixed(link.y2);
    w.Lit("] /Border [0 0 0]");
}

// PDF/UA: the Link element of link rectangle `index` of `page`, -1 for none.
RAYOMD_COLD static int TaggedLinkElement(const Internal::StructTree& tags, size_t page, size_t index) {
    const std::vector<std::vector<int>>& rects = tags.LinkRects();
    return page < rects.size() && index < rects[page].size() ? rects[page][index] : -1;
}

// PDF/UA: a link annotation, object `id`, of the Link `element`: its /StructParent and /Contents.
RAYOMD_COLD static std::string TaggedAnnotationEntries(Internal::StructTree& tags, int element, int id) {
    tags.AddAnnotation(element, id);
    return tags.AnnotationEntries(id);
}

// From this many bytes a link's target is written once, as a URI action object that every
// annotation of the link (one a line) names: written into each, a long target over long link text
// made a PDF of gigabytes from a few megabytes of Markdown. Shorter ones stay inside their
// annotations, as before; a real document's longest are a few hundred bytes.
constexpr size_t kSharedActionUrlBytes = 1024;

// The URI action of the last long target written (AppendSharedUriAction), by its SharedUrl's text.
struct SharedUriActions {
    const char* url = nullptr;
    int id = 0;
};

// Appends " /A n 0 R" to `annot`: n the object of the URI action of `url`, one of
// kSharedActionUrlBytes or more, made when the link is not the one before (the rectangles of a link
// come one after the other and share its SharedUrl).
RAYOMD_COLD static void AppendSharedUriAction(std::string& annot, PdfObjects& pdf, const SharedUrl& url, bool winAnsi,
    SharedUriActions& last) {
    if (url.View().data() != last.url) {
        std::string action;
        AppendLit(action, "<< /S /URI /URI (");
        AppendUriLiteral(action, url, winAnsi);
        AppendLit(action, ") >>");
        last.id = pdf.Add(std::move(action));
        last.url = url.View().data();
    }
    AppendLit(annot, " /A ");
    AppendInt(annot, last.id);
    AppendLit(annot, " 0 R");
}

#ifdef RAYOMD_BUILD_SESSION
// AddLinkAnnotationObjects in a session's build: the external links (of fewer than
// kSharedActionUrlBytes) are written one after another into the tape (AssemblyTape::annotations),
// and a link is the last build's bytes again where it is the link the last build had at its index on
// the page this page's content was replayed from (LayoutSession::PageOrigin): the same rectangle
// and the same target, whose text a replay shares with the last build's. Each gets its object now
// and its view of the tape once the tape no longer grows (FinishAnnotations).
struct SessionAnnotations {
    SessionAssembly& assembly;
    size_t cursor = 0;   // the last build's annotations of the page's origin still to compare
    size_t stop = 0;

    RAYOMD_COLD void BeginPage(size_t page) {
        Internal::AssemblyTape& next = *assembly.next;
        next.pageAnnotations.push_back(next.annotationList.size());
        cursor = stop = 0;
        const Internal::AssemblyTape* const last = assembly.last;
        if (last == nullptr) return;
        const uint32_t origin = assembly.session->PageOrigin(page);
        if (origin == Internal::LayoutSession::kNoPage || (size_t)origin + 1 >= last->pageAnnotations.size()) return;
        cursor = last->pageAnnotations[origin];
        stop = last->pageAnnotations[origin + 1];
    }
    // Link `index` of the page, an external one.
    RAYOMD_COLD int Add(PdfObjects& pdf, const LinkRect& link, size_t index, bool winAnsi, bool print) {
        Internal::AssemblyTape& next = *assembly.next;
        const Internal::AssemblyTape* const last = assembly.last;
        const size_t begin = next.annotations.size();
        while (cursor < stop && last->annotationList[cursor].index < index) cursor++;
        const Internal::AssemblyTape::Annotation* const old = cursor < stop ? &last->annotationList[cursor] : nullptr;
        if (old != nullptr && old->index == index && old->link.url.View().data() == link.url.View().data() &&
            memcmp(&old->link, &link, 4 * sizeof(double)) == 0) {
            const size_t from = cursor == 0 ? 0 : last->annotationList[cursor - 1].end;
            next.annotations.append(last->annotations, from, old->end - from);
            cursor++;
        } else {
            AppendLinkAnnotationStart(next.annotations, link, print);
            AppendLit(next.annotations, " /A << /S /URI /URI (");
            AppendUriLiteral(next.annotations, link.url, winAnsi);
            AppendLit(next.annotations, ") >> >>");
        }
        next.annotationList.push_back({ link, index, next.annotations.size() });
        const int id = pdf.Reserve();
        next.pending.push_back({ id, begin, next.annotations.size() });
        return id;
    }
    RAYOMD_COLD void FinishAnnotations(PdfObjects& pdf) {
        Internal::AssemblyTape& next = *assembly.next;
        next.pageAnnotations.push_back(next.annotationList.size());
        const std::string_view bytes(next.annotations);
        for (const Internal::AssemblyTape::Pending& object : next.pending) {
            pdf.SetView(object.id, bytes.substr(object.begin, object.end - object.begin));
        }
        next.pending.clear();
    }
};
#endif

// The link annotations of every page. Those of links into the document are left to `targets`
// (HeadingTargets, a book's BookTargets), which drops a link to a place the document does not
// have instead of leading nowhere. `Tagged` (PDF/UA): each annotation belongs to the Link its
// rectangle was drawn in (`tags`), with its /StructParent and /Contents; a rectangle drawn in
// no Link, in an artifact, gets none.
template <typename Targets, bool Tagged = false>
static std::vector<std::vector<int>> AddLinkAnnotationObjects(PdfObjects& pdf,
    const std::vector<std::vector<LinkRect>>& linksByPage, bool winAnsiTargets, Targets& targets,
    std::vector<InternalLink>& internalLinks, bool print, Internal::StructTree* tags = nullptr
#ifdef RAYOMD_BUILD_SESSION
    , SessionAnnotations* session = nullptr
#endif
    ) {
    std::vector<std::vector<int>> idsByPage;
    idsByPage.reserve(linksByPage.size());
    SharedUriActions actions;
    for (size_t page = 0; page < linksByPage.size(); page++) {
#ifdef RAYOMD_BUILD_SESSION
        if (session != nullptr) session->BeginPage(page);
#endif
        const std::vector<LinkRect>& pageLinks = linksByPage[page];
        std::vector<int> ids;
        ids.reserve(pageLinks.size());
        for (size_t index = 0; index < pageLinks.size(); index++) {
            const LinkRect& link = pageLinks[index];
            if (link.url.empty() || link.x2 <= link.x1 || link.y2 <= link.y1) continue;
            [[maybe_unused]] int element = -1;
            if constexpr (Tagged) {
                if ((element = TaggedLinkElement(*tags, page, index)) < 0) continue;
            }
            const LinkTarget target = targets.Target(pdf, link, page, internalLinks);
            if (target != LinkTarget::External) {
                if (target == LinkTarget::Reserved) {
                    ids.push_back(internalLinks.back().id);
                    if constexpr (Tagged) tags->AddAnnotation(element, ids.back());
                }
                continue;
            }
            std::string annot;
            const bool sharedAction = link.url.size() >= kSharedActionUrlBytes;
#ifdef RAYOMD_BUILD_SESSION
            if (!Tagged && session != nullptr && !sharedAction) {
                ids.push_back(session->Add(pdf, link, index, winAnsiTargets, print));
                continue;
            }
#endif
            annot.reserve((sharedAction ? 0 : link.url.size()) + 192);
            AppendLinkAnnotationStart(annot, link, print);
            if (sharedAction) {
                AppendSharedUriAction(annot, pdf, link.url, winAnsiTargets, actions);
            } else {
                AppendLit(annot, " /A << /S /URI /URI (");
                AppendUriLiteral(annot, link.url, winAnsiTargets);
            }
            // The action's dictionary closes with the annotation's, in one append, as it did
            // before shared actions; a shared one is a reference.
            if constexpr (Tagged) {
                const int id = pdf.Reserve();
                if (!sharedAction) AppendLit(annot, ") >>");
                annot += TaggedAnnotationEntries(*tags, element, id);
                AppendLit(annot, " >>");
                pdf.Set(id, std::move(annot));
                ids.push_back(id);
            } else {
                if (sharedAction) AppendLit(annot, " >>");
                else AppendLit(annot, ") >> >>");
                ids.push_back(pdf.Add(std::move(annot)));
            }
        }
        idsByPage.push_back(std::move(ids));
    }
#ifdef RAYOMD_BUILD_SESSION
    if (session != nullptr) session->FinishAnnotations(pdf);
#endif
    return idsByPage;
}

// Writes the annotations of the links to headings, now that the pages they go to exist; tagged,
// with their place in the structure tree (`tags`, PDF/UA). `pageTop`: the top of a page.
RAYOMD_COLD static void AddInternalLinks(PdfObjects& pdf, const std::vector<InternalLink>& links,
    const std::vector<int>& pageIds, bool print, double pageTop = 0.0, const Internal::StructTree* tags = nullptr) {
    for (const InternalLink& internal : links) {
        std::string annot;
        annot.reserve(176);
        AppendLinkAnnotationStart(annot, *internal.link, print);
        const int page = pageIds[std::min(internal.page, pageIds.size() - 1)];
        if (tags != nullptr && tags->Part2()) {
            // An HTML id at the foot of a page whose block begins on the next one goes there.
            const int element = tags->ElementOf(internal.target, internal.page);
            const int begins = tags->PageOf(element);
            const bool later = internal.target.kind == Internal::StructTarget::Id && element != 0 && begins > static_cast<int>(internal.page);
            AppendLit(annot, " /A ");
            char action[kStructureGoToBytes];
            const char* const end = WriteStructureGoTo(action, later ? pageIds[static_cast<size_t>(begins)] : page,
                later ? pageTop : internal.top, tags->ObjectOf(element));
            annot.append(action, static_cast<size_t>(end - action));
        } else {
            AppendLit(annot, " /Dest [");
            AppendInt(annot, page);
            AppendLit(annot, " 0 R /XYZ null ");
            AppendF(annot, internal.top);
            AppendLit(annot, " null]");
        }
        if (tags != nullptr) annot += tags->AnnotationEntries(internal.id);
        AppendLit(annot, " >>");
        pdf.Set(internal.id, std::move(annot));
    }
}

static void AppendPageAnnotations(std::string& page, const std::vector<int>& annotationIds) {
    if (annotationIds.empty()) return;
    AppendLit(page, " /Annots [");
    for (int id : annotationIds) {
        AppendInt(page, id);
        AppendLit(page, " 0 R ");
    }
    AppendLit(page, "]");
}

// ---- Native math integration (shared by both renderers) ----------------------

// Code that runs only for documents with formulas: optimise it for size and keep it
// away from the hot text path.
#define RAYOMD_MATH_COLD RAYOMD_COLD


using Internal::MathFallbackFont;
using Internal::MathFormula;

// Formula-bearing text builds its span, word and line lists with this helper only. It must
// not share vector code (appending a whole element, reserve) or the small span helpers
// with the plain text path: every extra call site there stops the compiler from inlining
// them into the hot wrap functions, which costs a few percent on documents without math.
template <typename T>
RAYOMD_MATH_COLD static T& MathAppend(std::vector<T>& values) {
    values.emplace_back();
    return values.back();
}

constexpr double kMathSizeFactor = 1.08;      // Times at the text size looks small next to Helvetica / Segoe UI
constexpr double kMathLineTolerance = 0.10;   // a line grows only when a formula leaves its box by more than this (x text size)
constexpr double kMathFallbackAscent = 0.74;  // ink extents of fallback text, in em of the text size
constexpr double kMathFallbackDescent = 0.21;
constexpr double kDisplayMathAbove = 5.0;    // block display math: space above the formula
constexpr double kDisplayMathBelow = 9.0;    // and below it
constexpr double kDisplayMathLinePad = 3.0;  // $$...$$ inside a paragraph: extra room above and below

// Extra room a line needs beyond today's fixed line box. Zero for every line
// without a formula and for formulas that fit the normal line box.
struct MathLineExtent {
    double above = 0.0;
    double below = 0.0;
};

// Lays out one formula at the text size `size` so that it fits maxWidth x maxHeight; the
// module shrinks it (re-layout to 75 %, then a uniform scale, never below 50 % overall).
// False: the formula is empty, hit a hard limit, or does not fit even then, and the caller
// shows the complete TeX source instead.
RAYOMD_MATH_COLD static bool LayoutMathToFit(std::string_view tex, double size, bool display, bool bold,
    double maxWidth, double maxHeight, const MathFallbackFont* fallback, MathFormula& formula) {
    // The mark of an emoji; as a display formula it is one between dollar signs of its own, "$😀$", which is a formula's text.
    if (!tex.empty() && tex[0] == Internal::kEmojiMark) return !display && formula.TakePicture(tex, size) && formula.Width() <= maxWidth;
    formula = MathFormula::Layout(tex, size * kMathSizeFactor, display, fallback, maxWidth, bold, maxHeight);
    return !formula.Empty() && !formula.SourceFallback() && formula.Width() <= maxWidth &&
        formula.Ascent() + formula.Descent() <= maxHeight;
}

// The formulas of the paragraph, heading, or table row that is being laid out.
// Wrapped lines refer to them by index, so copying a line never copies a formula.
class MathPool {
public:
    bool Empty() const { return items.empty(); }
    // True when the text being laid out contains a formula or the source of one that did
    // not fit: such text takes the math wrap and paint functions.
    bool Active() const { return !items.empty() || sourceShown; }
    void Clear() { items.clear(); sourceShown = false; }
    bool Used() const { return used; }
    void MarkSourceShown() { sourceShown = true; }
    // The codes of the math faces the formulas painted, which the embedded math fonts hold.
    Internal::MathGlyphUse* GlyphUse() { return &glyphUse; }
    const Internal::MathGlyphUse& Glyphs() const { return glyphUse; }

    int Add(std::string_view tex, double size, bool display, bool bold, double maxWidth, double maxHeight,
        const MathFallbackFont* fallback) {
        Item item;
        item.display = display;
        laidOut = laidOut || tex.empty() || tex[0] != Internal::kEmojiMark;     // an emoji is text
        if (!LayoutMathToFit(tex, size, display, bold, maxWidth, maxHeight, fallback, item.formula)) return -1;
        items.push_back(std::move(item));
        return (int)items.size() - 1;
    }
    // Whether a formula was laid out since the pool was made (Add, MarkLaidOut): its text the
    // math fonts lack is measured in the document's font. Clear keeps it.
    bool LaidOut() const { return laidOut; }
    void MarkLaidOut() { laidOut = true; }

    // A footnote reference, note `note` in text of `size`: a box `width` wide that the renderer
    // paints (PaintNote) and no formula.
    int AddNote(int note, double width, double size) {
        Item item;
        item.note = note;
        item.noteWidth = width;
        item.noteSize = size;
        items.push_back(std::move(item));
        return (int)items.size() - 1;
    }
    int Note(int index) const { return items[(size_t)index].note; }
    double NoteSize(int index) const { return items[(size_t)index].noteSize; }

    // HTML's <sup> or <sub> (`sub`) in text of `size`: `text`, `width` wide at the size of a note's
    // number, which the renderer paints (PaintScript); no formula.
    int AddScript(std::string text, double width, double size, bool sub) {
        Item item;
        item.script = sub ? 2 : 1;
        item.scriptText = std::move(text);
        item.noteWidth = width;
        item.noteSize = size;
        items.push_back(std::move(item));
        return (int)items.size() - 1;
    }
    // 1 for a <sup>, 2 for a <sub>, 0 for anything else.
    int Script(int index) const { return items[(size_t)index].script; }
    const std::string& ScriptText(int index) const { return items[(size_t)index].scriptText; }
    // What one counts as where the text around it is put in order (RightText::AddBox): a note's number as a digit, a script
    // as its first letter or digit, a formula as an object.
    RAYOMD_COLD uint32_t CharacterOf(int index) const {
        const Item& item = items[(size_t)index];
        if (item.note != 0) return '1';
        for (size_t at = 0; at < item.scriptText.size();) {
            uint32_t c = 0;
            size_t length = 1;
            if (!RayoMd::Text::DecodeUtf8(item.scriptText, at, c, length)) c = 0;
            at += std::max<size_t>(length, 1);
            switch (Internal::BidiClassOf(c)) {
            case Internal::BidiClass::L:
            case Internal::BidiClass::R:
            case Internal::BidiClass::AL:
            case Internal::BidiClass::EN:
            case Internal::BidiClass::AN: return c;
            default: break;
            }
        }
        return 0xFFFC;
    }

    double Width(int index) const {
        const Item& item = items[(size_t)index];
        return item.note != 0 || item.script != 0 ? item.noteWidth : item.formula.Width();
    }
    double Ascent(int index) const {
        const Item& item = items[(size_t)index];
        if (item.script == 2) return item.noteSize * (kNoteSizeFactor * 0.75 - kScriptDropFactor);
        return item.note != 0 || item.script != 0 ? item.noteSize * (kNoteRiseFactor + kNoteSizeFactor * 0.75)
            : item.formula.Ascent();
    }
    double Descent(int index) const {
        const Item& item = items[(size_t)index];
        if (item.script == 2) return item.noteSize * kScriptDropFactor;
        return item.note != 0 || item.script != 0 ? 0.0 : item.formula.Descent();
    }
    bool IsDisplay(int index) const { return items[(size_t)index].display; }

    // The number of the emoji it is (EmojiSet::Glyphs), -1 for a formula.
    int PictureOf(int index) const { return items[(size_t)index].formula.PictureNumber(); }
    double Emit(int index, std::string& content, double x, double baseline, std::string_view rgb) {
        used = true;
        items[(size_t)index].formula.Emit(content, x, baseline, rgb, &glyphUse);
        return items[(size_t)index].formula.Width();
    }

    void MarkUsed() { used = true; }
    // Page footnotes (SwapFootBuffers): the boxes of the text being laid out set aside while notes
    // are laid out at the foot of the page, and back; the glyphs used and the flags stay.
    struct Spare;
    void SwapItems(Spare& other);

private:
    struct Item {
        MathFormula formula;
        bool display = false;
        int note = 0;               // a footnote reference's number; 0 for a formula
        int script = 0;             // 1 for a <sup>, 2 for a <sub>; 0 for a formula
        double noteWidth = 0.0;
        double noteSize = 0.0;      // the size of the text around the reference or script
        std::string scriptText;
    };
    std::vector<Item> items;
    Internal::MathGlyphUse glyphUse;
    bool used = false;
    bool sourceShown = false;
    bool laidOut = false;

public:
    struct Spare {
        std::vector<Item> items;
        bool sourceShown = false;

        Spare() = default;
        Spare(const Spare&) = delete;
        Spare& operator=(const Spare&) = delete;
        RAYOMD_COLD ~Spare() {}   // one copy for both renderers' spares
    };
};

RAYOMD_COLD void MathPool::SwapItems(Spare& other) {
    items.swap(other.items);
    std::swap(sourceShown, other.sourceShown);
}

template <typename SpanType>
static MathLineExtent MeasureMathLine(const MathPool& math, const std::vector<SpanType>& line,
    double size, double lineHeight) {
    MathLineExtent extent;
    for (const SpanType& span : line) {
        if (span.math < 0) continue;
        const double over = math.Ascent(span.math) - size;
        const double under = math.Descent(span.math) - (lineHeight - size);
        if (math.IsDisplay(span.math)) {
            extent.above = std::max(extent.above, over + kDisplayMathLinePad);
            extent.below = std::max(extent.below, under + kDisplayMathLinePad);
            continue;
        }
        // An inline formula that leaves the line box only slightly does not move the lines.
        const double tolerance = kMathLineTolerance * size;
        if (over > tolerance) extent.above = std::max(extent.above, over);
        if (under > tolerance) extent.below = std::max(extent.below, under);
    }
    return extent;
}

// A cell of a table with formulas (RenderMathTable), kept per column from row to row.
template <typename Span, typename Plain>
struct MathTableCell {
    std::vector<std::vector<Span>> formulaLines;   // when the cell has a formula
    Plain plain;                                   // otherwise
    bool formula = false;
    bool markdown = false;                         // of a table with emoji alone: its text is inline Markdown
    bool fromRight = false;                        // its text runs from the right
    MathLineExtent letters;                        // what its letters then take over the usual pitch
    size_t Count() const { return formula ? formulaLines.size() : plain.Count(); }
};

// The Unicode renderer's plain cell lines: line i is text[i ? ends[i-1] : 0, ends[i]).
struct WideLines {
    std::wstring wide, text;
    std::vector<uint32_t> ends;
    size_t Count() const { return ends.size(); }
    std::wstring_view Line(size_t i) const {
        const size_t begin = i ? ends[i - 1] : 0;
        return std::wstring_view(text.data() + begin, ends[i] - begin);
    }
};

// True when the line is a single $$...$$ formula inside paragraph text.
template <typename SpanType>
static bool IsDisplayMathLine(const MathPool& math, const std::vector<SpanType>& line) {
    return line.size() == 1 && line[0].math >= 0 && math.IsDisplay(line[0].math);
}

// The emoji that ends `line` is of the link `url`, and so is the space before it where the text before that is.
template <typename SpanType>
RAYOMD_COLD static void LinkBox(std::vector<SpanType>& line, const Internal::SharedUrl& url) {
    line.back().url = url;
    if (url.empty() || line.size() < 3) return;
    SpanType& space = line[line.size() - 2];
    if (space.math < 0 && space.text.size() == 1 && space.text[0] == ' ' && line[line.size() - 3].url == url) space.url = url;
}

// A span's or word's `math` that is no formula of the pool: text, and in a build that shows emoji a <br>.
constexpr int kNoFormula = -1;
constexpr int kLineBreak = -2;

// Source whitespace decides whether two words touch: "($x$)", "$n$-th", "[link](u)." and
// "**a**b" stay tight, "a $x$ b" keeps its spaces. joins[i] != 0 means: no space and no
// line break between word i and word i - 1, because word i starts a span (or is a formula)
// right where the text before it ends inside a word.
template <typename SpanType>
RAYOMD_MATH_COLD static std::vector<unsigned char> MarkWordJoins(const std::vector<SpanType>& spans, size_t wordCount) {
    std::vector<unsigned char> joins(wordCount, 0);
    size_t wordIndex = 0;
    bool gap = true;
    for (const SpanType& span : spans) {
        if (span.math != kNoFormula) {
            if (wordIndex < wordCount) joins[wordIndex] = !gap && wordIndex > 0;
            gap = false;
            if (span.math == kLineBreak) {
                if (wordIndex < wordCount) joins[wordIndex] = 0;
                gap = true;
            }
            wordIndex++;
            continue;
        }
        bool inWord = false;
        for (auto ch : span.text) {
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
                gap = true;
                inWord = false;
                continue;
            }
            if (inWord) continue;
            if (!gap && wordIndex > 0 && wordIndex < wordCount) joins[wordIndex] = 1;
            inWord = true;
            gap = false;
            wordIndex++;
        }
    }
    return joins;
}

RAYOMD_MATH_COLD static std::string MathSourceText(const Internal::InlineSpan& span) {
    const char* delimiter = span.math == Internal::InlineMath::Display ? "$$" : "$";
    return delimiter + span.text + delimiter;
}

// One embedded math face's objects that do not depend on object numbers.
struct MathFaceObjects {
    std::string name;        // TaggedFontName(kMathFonts[face].fontName, codes)
    std::string fileDict;    // "/Filter /FlateDecode /Subtype /Type1C" or "/Subtype /Type1C"
    std::string file;        // the CFF program, compressed when CompressPayload made it smaller
    std::string mapDict;     // "/Filter /FlateDecode" or ""
    std::string toUnicode;
    std::string widths;      // MathFaceFont::widths
    std::string descriptor;  // MathFaceFont::descriptor
};

// The objects of face `face` for the codes `use` marks, kept between exports: they depend on
// nothing else, and a batch's formulas mostly paint the same glyphs. Null when the face has none.
RAYOMD_MATH_COLD static std::shared_ptr<const MathFaceObjects> CachedMathFace(int face, const Internal::MathGlyphUse& use,
                                                                            bool compress) {
    struct Entry {
        int face;
        uint64_t bits[4];
        bool compress;
        std::shared_ptr<const MathFaceObjects> objects;
    };
    static std::mutex mutex;
    static std::vector<Entry> entries;
    const uint64_t* const bits = use.bits[face];
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (const Entry& entry : entries) {
            if (entry.face == face && entry.compress == compress && memcmp(entry.bits, bits, sizeof(entry.bits)) == 0) {
                return entry.objects;
            }
        }
    }
    std::shared_ptr<MathFaceObjects> objects;
    Internal::MathFaceFont font;
    if (Internal::BuildMathFaceFont(face, use, font)) {
        objects = std::make_shared<MathFaceObjects>();
        objects->name = TaggedFontName(Internal::kMathFonts[face].fontName, font.codes);
        const bool flate = compress && CompressPayload(font.program, objects->file);
        objects->fileDict = flate ? "/Filter /FlateDecode /Subtype /Type1C" : "/Subtype /Type1C";
        if (!flate) objects->file = std::move(font.program);
        const bool flateMap = compress && CompressPayload(font.toUnicode, objects->toUnicode);
        if (flateMap) objects->mapDict = "/Filter /FlateDecode";
        else objects->toUnicode = std::move(font.toUnicode);
        objects->widths = std::move(font.widths);
        objects->descriptor = std::move(font.descriptor);
    }
    std::lock_guard<std::mutex> lock(mutex);
    if (entries.size() >= 32) entries.clear();
    entries.push_back({face, {bits[0], bits[1], bits[2], bits[3]}, compress, objects});
    return objects;
}

// The embedded math faces whose codes `use` marks: for each, its font program (FontFile3 /Type1C),
// FontDescriptor, ToUnicode CMap and font dictionary. Returns the font of each face, 0 for a face
// no formula painted. The streams are views of the cached objects, which `keep` holds until
// BuildInto has run.
RAYOMD_MATH_COLD static std::vector<int> AddMathFontObjects(PdfObjects& pdf, const Internal::MathGlyphUse& use, bool compress,
                                                            std::vector<std::shared_ptr<const MathFaceObjects>>& keep) {
    std::vector<int> ids(Internal::kMathFontCount, 0);
    for (int index = 0; index < Internal::kMathFontCount; index++) {
        const uint64_t* const bits = use.bits[index];
        if ((bits[0] | bits[1] | bits[2] | bits[3]) == 0) continue;
        std::shared_ptr<const MathFaceObjects> face = CachedMathFace(index, use, compress);
        if (!face) continue;
        const int fileId = pdf.AddStreamView(face->fileDict, face->file);
        const int toUnicodeId = pdf.AddStreamView(face->mapDict, face->toUnicode);
        std::string descriptor = "<< /Type /FontDescriptor /FontName /" + face->name + face->descriptor + " /FontFile3 ";
        AppendInt(descriptor, fileId);
        descriptor += " 0 R >>";
        const int descriptorId = pdf.Add(std::move(descriptor));
        std::string font = "<< /Type /Font /Subtype /Type1 /BaseFont /" + face->name + face->widths + " /FontDescriptor ";
        AppendInt(font, descriptorId);
        font += " 0 R /ToUnicode ";
        AppendInt(font, toUnicodeId);
        font += " 0 R >>";
        ids[(size_t)index] = pdf.Add(std::move(font));
        keep.push_back(std::move(face));
    }
    return ids;
}

RAYOMD_MATH_COLD static void AppendMathFontResources(std::string& page, const std::vector<int>& mathFontIds) {
    for (size_t i = 0; i < mathFontIds.size(); i++) {
        if (mathFontIds[i] == 0) continue;
        page += " /";
        page += Internal::kMathFonts[i].resourceName;
        page += " ";
        AppendInt(page, mathFontIds[i]);
        page += " 0 R";
    }
}

// The Type 3 fonts of the emoji the pages show, /E1 and on, among `resources`.
RAYOMD_COLD static void AddEmojiFonts(PdfObjects& pdf, const Internal::EmojiSet& emoji, std::string& resources) {
    if (emoji.Shown().empty()) return;
    const int first = pdf.Reserve();
    Internal::EmojiFonts made = Internal::MakeEmojiFonts(emoji, first);
    for (size_t index = 1; index < made.objects.size(); index++) pdf.Reserve();
    for (size_t index = 0; index < made.objects.size(); index++) pdf.Set(first + (int)index, std::move(made.objects[index]));
    for (size_t index = 0; index < made.fonts.size(); index++) {
        resources += " /E";
        AppendSize(resources, index + 1);
        resources += " ";
        AppendInt(resources, made.fonts[index]);
        resources += " 0 R";
    }
}

// Footnotes at the foot of the page (FootnotePlacement::Page), defined after the block loop.
template <typename RendererType>
struct PageNoteLayout;

// The room blocks need where they begin (HeadingKeep), and a quote drawn; defined with the colours.
template <typename RendererType>
struct LeadRoom;
template <typename RendererType>
static void RenderQuote(RendererType& renderer, const Block& block);

// Text in tables: its size, the pitch of its lines and the room at each side of it.
constexpr double kCellSize = 9.6;
constexpr double kCellLine = kCellSize * 1.32;
constexpr double kCellPad = 5.0;

// The columns of a table. Equal ones where every cell has one line in them, by the count of its bytes; else
// by what they hold (TableColumns), a hundredth of a point the unit, for text as wide as the renderer's font.
template <typename RendererType>
RAYOMD_SHARED static std::vector<TableColumn> MeasureTableColumns(RendererType& renderer, const Internal::TableRows& rows) {
    const size_t count = rows.Columns();
    const double equal = renderer.textW / static_cast<double>(count);
    size_t longest = 0;
    for (const Internal::TableRows::Row row : rows) {
        for (const std::string_view cell : row) longest = std::max(longest, cell.size());
    }
    std::vector<TableColumn> columns;
    columns.reserve(count);
    const double size = kCellSize * renderer.TextScale();
    // Two thirds of an em a byte are more than most text takes.
    if (count < 2 || static_cast<double>(longest) * size * 0.667 <= equal - kCellPad * 2.0) {
        for (size_t c = 0; c < count; c++) {
            columns.emplace_back(renderer.margin + static_cast<double>(c) * equal, equal, std::max(16.0, equal - kCellPad * 2.0));
        }
        return columns;
    }
    const int total = static_cast<int>(renderer.textW * 100.0 + 0.5);
    int left = 0;
    for (const int end : Internal::TableColumns(rows, 0, count, renderer.kByteText).Ends(total, size * 100.0, kCellPad * 100.0)) {
        const double width = (end - left) * 0.01;
        columns.emplace_back(renderer.margin + left * 0.01, width, std::max(16.0, width - kCellPad * 2.0));
        left = end;
    }
    return columns;
}

// The height of a row of a table with formulas (RenderMathTable).
template <typename RendererType>
RAYOMD_COLD static double MathTableRowHeight(RendererType& renderer, const Internal::TableRows& rows, size_t row,
    const std::vector<TableColumn>& columns) {
    renderer.math.Clear();
    double tallest = kCellLine;
    decltype(renderer.mathTableCells) cells(1);
    cells[0].markdown = rows.HoldsMarkdown();
    for (size_t c = 0; c < columns.size(); c++) {
        renderer.WrapMathCell(rows[row][c], columns[c].text, kCellSize, row == 0, cells[0]);
        double height = static_cast<double>(cells[0].Count()) * kCellLine;
        for (size_t line = 0; (cells[0].formula || renderer.HasRight()) && line < cells[0].Count(); line++) {
            const MathLineExtent extent = renderer.MathCellExtent(cells[0], line);
            height += extent.above + extent.below;
        }
        tallest = std::max(tallest, height);
    }
    renderer.math.Clear();
    return tallest + kCellPad * 2.0;
}

// A table that contains formulas. Rows are as tall as their tallest cell; cells
// without a formula wrap exactly as they do in RenderTable. Not cold: its loops run for every
// cell.
template <typename RendererType>
RAYOMD_SHARED static void RenderMathTable(RendererType& renderer, const Block& block) {
    const Internal::TableRows& rows = block.rows;
    if (rows.empty()) return;
    const size_t columns = rows.Columns();
    const std::vector<TableColumn> layout = renderer.TakeTableColumns(block);
    double tableWidth = renderer.textW;
    constexpr double size = kCellSize, lh = kCellLine, pad = kCellPad;
    // Grows to the widest table; each row wraps its cells into these again.
    auto& cells = renderer.mathTableCells;
    if (cells.size() < columns) cells.resize(columns);
    for (auto& cell : cells) cell.markdown = block.rows.HoldsMarkdown();

    // A plain line keeps the line box; a formula line, or letters from the right, may grow it.
    const bool right = renderer.HasRight();
    auto extentOf = [&](const auto& cell, size_t li) RAYOMD_HOT_LAMBDA {
        return cell.formula || right ? renderer.MathCellExtent(cell, li) : MathLineExtent{};
    };
    // The text colours of header and other cells, as the renderer gives them.
    const std::string_view headerColor = renderer.TableTextColor(true);
    const std::string_view cellColor = renderer.TableTextColor(false);
    // Paints lines [from, to) of one cell into the cell box whose top is `top`.
    auto paintLines = [&](const auto& cell, size_t from, size_t to, const TableColumn& column, double top, int align, bool header) RAYOMD_HOT_LAMBDA {
        double lineTop = top - pad;
        for (size_t li = from; li < to; li++) {
            MathLineExtent extent = extentOf(cell, li);
            // A left-aligned line, the usual one, is placed without its width.
            double tx = column.x + pad;
            if (align == 0) tx = column.x + (column.width - renderer.MathCellLineWidth(cell, li, size, header)) * 0.5;
            else if (align == 1) tx = column.x + column.width - pad - renderer.MathCellLineWidth(cell, li, size, header);
            renderer.PaintMathCellLine(cell, li, tx, lineTop - extent.above - size, size, header ? headerColor : cellColor,
                header);
            lineTop -= lh + extent.above + extent.below;
        }
    };

    renderer.Ensure(LeadRoom<RendererType>::Table(renderer, block, layout));
    renderer.y -= 3.0;
    renderer.TagTableBegin(rows.size());
    // A table that goes on to a new page repeats its header row there, unless it and the row
    // that moved do not fit a page together: the loop draws row 0 again, then that row.
    double headerHeight = 0.0;  // the header row's height; 0 when it was cut into slices
    size_t resumeRow = 0;       // the row to draw after a repeated header row, or 0
    size_t repeatedFor = 0;     // the last row the header was repeated for: once, or no page would hold both
    for (size_t r = 0; r < rows.size(); r++) {
        if (BuildCancelled()) break;
        renderer.math.Clear();
        double contentHeight = lh;
        for (size_t c = 0; c < columns; c++) {
            renderer.WrapMathCell(rows[r][c], layout[c].text, size, r == 0, cells[c]);
            double height = 0.0;
            for (size_t li = 0; li < cells[c].Count(); li++) {
                MathLineExtent extent = extentOf(cells[c], li);
                height += lh + extent.above + extent.below;
            }
            contentHeight = std::max(contentHeight, height);
        }

        double rowHeight = contentHeight + pad * 2.0;
        if (rowHeight + 5.0 > renderer.pageRoom) {
            // Taller than a page: every page gets as many lines of each cell as fit, inside
            // cell borders of its own. A fresh page takes at least one line of every cell. Page
            // footnotes go to the foot of the page the row starts on.
            if (renderer.pageNotes != nullptr) PageNoteLayout<RendererType>::ReserveRow(renderer, cells, columns, lh + pad * 2.0 + 5.0);
            std::vector<size_t> next(columns, 0);
            std::vector<size_t> end(columns, 0);
            bool freshPage = false;
            renderer.TagTableRowStart(r, columns, false);
            for (;;) {
                const double room = renderer.y - renderer.textBottom - 5.0 - pad * 2.0;
                double sliceHeight = 0.0;
                bool any = false;
                for (size_t c = 0; c < columns; c++) {
                    double height = 0.0;
                    size_t last = next[c];
                    while (last < cells[c].Count()) {
                        MathLineExtent extent = extentOf(cells[c], last);
                        const double lineHeight = lh + extent.above + extent.below;
                        if (height + lineHeight > room && !(freshPage && last == next[c])) break;
                        height += lineHeight;
                        last++;
                    }
                    end[c] = last;
                    sliceHeight = std::max(sliceHeight, height);
                    any = any || last > next[c];
                }
                if (!any) {
                    renderer.NewPage();
                    freshPage = true;
                    continue;
                }
                const double top = renderer.y;
                const double boxHeight = sliceHeight + pad * 2.0;
                if (r == 0) renderer.TableFill(renderer.margin, top, tableWidth, boxHeight);
                const CellBorderText border(top, boxHeight, renderer.documentColors.cellStroke);
                bool remaining = false;
                for (size_t c = 0; c < columns; c++) {
                    renderer.TableStroke(layout[c], border);
                    int align = rows.Align(c);
                    if (right && align < 0 && cells[c].fromRight) align = 1;
                    renderer.TagCell(c, true);
                    paintLines(cells[c], next[c], end[c], layout[c], top, align, r == 0);
                    renderer.TagCell(c, false);
                    next[c] = end[c];
                    remaining = remaining || next[c] < cells[c].Count();
                }
                renderer.y -= boxHeight;
                if (!remaining) break;
                renderer.NewPage();
                freshPage = true;
            }
            renderer.TagTableRowEnd();
            continue;
        }
        if (r == 0) {
            // The header row keeps a line of the next row with it.
            headerHeight = rowHeight;
            const double keep = rowHeight + 5.0 + (rows.size() > 1 ? lh + pad * 2.0 : 0.0);
            if (renderer.pageNotes != nullptr) PageNoteLayout<RendererType>::ReserveRow(renderer, cells, columns, keep);
            else renderer.Ensure(keep);
        } else {
            // Page footnotes: the room the row's notes not placed yet take below it.
            const double rowNotes = renderer.pageNotes != nullptr
                ? PageNoteLayout<RendererType>::RowNeed(renderer, cells, columns, rowHeight + 5.0) : 0.0;
            if (renderer.y - rowHeight - 5.0 - rowNotes < renderer.textBottom) {
                renderer.NewPage();
                const double notes = rowNotes > 0.0 ? renderer.pageNotes->Need() : 0.0;
                if (headerHeight > 0.0 && repeatedFor != r && headerHeight + rowHeight + 5.0 + notes <= renderer.pageRoom) {
                    resumeRow = repeatedFor = r;
                    r = static_cast<size_t>(-1);
                    continue;
                }
            }
            if (rowNotes > 0.0) PageNoteLayout<RendererType>::PlaceRow(renderer, rowHeight + 5.0);
        }
        renderer.TagTableRowStart(r, columns, r == 0 && resumeRow != 0);
        double top = renderer.y;
        if (r == 0) renderer.TableFill(renderer.margin, top, tableWidth, rowHeight);
        const CellBorderText border(top, rowHeight, renderer.documentColors.cellStroke);
        for (size_t c = 0; c < columns; c++) {
            renderer.TableStroke(layout[c], border);
            int align = rows.Align(c);
            if (right && align < 0 && cells[c].fromRight) align = 1;
            renderer.TagCell(c, true);
            paintLines(cells[c], 0, cells[c].Count(), layout[c], top, align, r == 0);
            renderer.TagCell(c, false);
        }
        renderer.TagTableRowEnd();
        renderer.y -= rowHeight;
        if (resumeRow != 0) {
            r = resumeRow - 1;
            resumeRow = 0;
        }
    }
    renderer.TagTableEnd();
    renderer.y -= 9.0;
}

// The point sizes of the heading levels 1 to 6.
constexpr double kHeadingSizes[] = { 0, 26, 22, 18, 15, 13, 12 };
// Those of a heading in a quote, which is no section of the document, and its colour.
constexpr double kQuoteHeadingSizes[] = { 0, 18, 16, 14, 13, 12, 11.5 };
constexpr std::string_view kQuoteHeadingColor = "0.10 0.15 0.18";

// How far in a list item's text stands, less 0.75 em: an item of the outermost lists, and one in an item.
constexpr double kItemIndent = 16.0;
constexpr double kNestedItemIndent = 9.0;

// The room a heading keeps under its first line, so that it never ends a page: the space after
// it, the headings right after it (each with its space before and after and its first line)
// and the start of what follows them, unless nothing or a page break does: two lines, or what
// cannot be parted (LeadRoom: an image, a table's first two rows). Anchors draw nothing.
// The sum stops once it passes `fullH`, the height a page lays out on: then the heading breaks the
// page (Ensure: y never starts more than fullH - margin * 2 above the bottom limit, margin > 0)
// however much more follows, so the result decides the same, and a run of n headings no longer
// costs n * n steps (200,000 of them took over a minute).
template <typename RendererType>
static double HeadingKeep(RendererType& renderer, const Block& heading, const Block* next, const Block* end) {
    const double fullH = renderer.fullH;
    const int own = std::max(1, std::min(6, heading.level));
    double keep = own <= 2 ? 8.0 : 5.0;
    for (; next != end && keep <= fullH && (next->type == BlockType::Heading ||
        (next->type == BlockType::Anchor && next->number != Internal::kCaptionedAnchor)); next++) {
        if (next->type == BlockType::Anchor) continue;
        const int level = std::max(1, std::min(6, next->level));
        keep += (level <= 2 ? 20.0 : 13.0) + kHeadingSizes[level] * 1.35;
    }
    if (next == end || next->type == BlockType::PageBreak || keep > fullH) return keep;
    if (next->type == BlockType::Paragraph || next->type == BlockType::Bullet || next->type == BlockType::Numbered) {
        return keep + renderer.lineHeight * 2.0;
    }
    return keep + LeadRoom<RendererType>::After(renderer, next, end, kHeadingSizes[own] * 1.35 + keep);
}

// How far an HTML element's alignment (Block::align: 2 centred, 3 right) moves a line `used`
// wide in a column `width` wide: nothing for a line that fills it, or with no such alignment.
static double AlignShift(double width, double used, uint8_t align) {
    const double room = width - used;
    return room <= 0.0 ? 0.0 : align == 2 ? room * 0.5 : align == 3 ? room : 0.0;
}

// An item that begins with a named figure or formula, which is its first child: its marker, on a line of its own, stands on
// the page of that.
template <typename RendererType>
RAYOMD_COLD static void ReserveItem(RendererType& renderer, const Block& item, double edge) {
    const std::vector<Block>& children = item.children;
    if (children.size() < 2 || children[0].type != BlockType::Anchor || children[0].number == 0) return;
    const auto column = renderer.Indent(edge);
    const double room = renderer.lineHeight + 7.0 + LeadRoom<RendererType>::Of(renderer, children.data(), children.data() + children.size());
    renderer.RestoreColumn(column);
    renderer.Ensure(std::min(room, renderer.pageRoom - 1.0));
}

// An image fitted to the column and to `maxH`, `w` by `h` points and the registry's `index`; false when
// it cannot be shown.
template <typename RendererType>
static bool FitImage(RendererType& renderer, const Internal::ImageSource& source, const std::string& alt, double maxH, int& index,
    double& w, double& h) {
    std::string utf8;
    if (renderer.images == nullptr || !renderer.images->Resolve(renderer.ImagePath(source.src, utf8), alt, index, source)) return false;
    const PdfImage& image = renderer.images->Get(index);
    w = (double)image.width * 72.0 / 96.0;
    h = (double)image.height * 72.0 / 96.0;
    if (w <= 0.0 || h <= 0.0) return false;
    Internal::PlacePicture(source, renderer.textW, maxH, false, w, h);
    return true;
}

// Shows an image that names several pages of a PDF file, "annex.pdf#pages=2-9", as a row of them (ShowPagesAsRow). Called once
// the block could not be shown as it is, which the registry counted; false, all as it was, when it cannot be shown so either.
template <typename RendererType>
RAYOMD_COLD static bool ShowPdfPages(RendererType& renderer, const Block& block) {
    ImageRegistry* const images = renderer.images;
    if (images == nullptr) return false;
    const ImageRegistry::Snapshot before = images->Save();
    struct Shows {
        RendererType& renderer;
        const Block& block;
    } shows{ renderer, block };
    const Internal::PageRowHost host{ &shows, renderer.HasWinAnsiText(),
        [](void* self, const std::string& src, const Internal::ImageSource& image, uint32_t* pages) {
            return static_cast<Shows*>(self)->renderer.images->CanShow(src, image, pages);
        },
        [](void* self, const Block& row) {
            RendererType& r = static_cast<Shows*>(self)->renderer;
            r.images->ForgetFailures(r.images->FailedImages() - 1);
            // As high as the block was made for the heading before it (LeadRoom::After).
            if (r.fitted == &static_cast<Shows*>(self)->block) r.fitted = &row;
            r.RenderImageRow(row);
            if (r.fitted == &row) r.fitted = nullptr;
        } };
    if (Internal::ShowPagesAsRow(block, host)) return true;
    images->Restore(before);    // without the pages that are there
    return false;
}

// Where an image `w` wide stands in a text width `maxW` wide from `margin`: centred, as images
// always are without an HTML alignment, at the margin for align 1, or against the right edge.
static double ImageLeft(uint8_t align, double margin, double maxW, double w) {
    return align == 1 ? margin : align == 3 ? margin + maxW - w : margin + (maxW - w) * 0.5;
}

// A row of images that cannot all be shown, as inline Markdown: each image's alt text (else its
// source), a link where the image is one, apart by middle dots.
RAYOMD_COLD static std::string ImageRowText(const Block& block) {
    std::string text;
    const auto append = [&text](const Internal::ImageSource& image, const std::string& alt) {
        if (!text.empty()) text += " &middot; ";
        const std::string_view shown = !alt.empty() ? std::string_view(alt) : !image.src.empty()
            ? std::string_view(image.src) : std::string_view("image");
        const bool linked = !image.link.empty();
        if (linked) text.push_back('[');
        for (const char ch : shown) {
            switch (ch) {
            case '\\': case '`': case '*': case '_': case '[': case ']': case '!':
                text.push_back('\\');
                text.push_back(ch);
                break;
            case '<': text += "&lt;"; break;
            case '&': text += "&amp;"; break;
            case '~': text += "&#126;"; break;
            case '$': text += "&#36;"; break;
            case '\n': text.push_back(' '); break;
            default: text.push_back(ch); break;
            }
        }
        if (!linked) return;
        text += "](<";
        for (const char ch : image.link) {
            if (ch == '>') text += "%3E";
            else if (ch == '\n' || ch == '\r') text.push_back(' ');
            else text.push_back(ch);
        }
        text += ">)";
    };
    append(*block.image, block.text);
    for (const Internal::ImageSource& image : block.image->row) append(image, image.alt);
    return text;
}

// The text of a code block as it is drawn: without the line feed that ends its last line, after which
// nothing follows, so that the tile has as much room below the code as above it.
static std::string_view CodeLines(std::string_view text) {
    if (!text.empty() && text.back() == '\n') text.remove_suffix(1);
    return text;
}

// Code with tabs as it is drawn: each tab goes to the next stop of four characters, as in DOCX and
// ODT. Every byte is a character with `bytes` (WinAnsi text), else those that begin one in UTF-8.
RAYOMD_SHARED static std::string ExpandCodeTabs(std::string_view text, bool bytes) {
    constexpr size_t kTabStop = 4;
    std::string out;
    out.reserve(text.size() + text.size() / 4 + kTabStop);
    size_t column = 0;
    for (size_t from = 0;;) {
        const size_t tab = std::min(text.find('\t', from), text.size());
        const std::string_view run = text.substr(from, tab - from);
        out.append(run.data(), run.size());
        if (tab == text.size()) return out;
        const size_t line = run.rfind('\n');
        if (line != std::string_view::npos) column = 0;
        for (size_t at = line == std::string_view::npos ? 0 : line + 1; at < run.size(); at++) {
            column += bytes || ((unsigned char)run[at] & 0xC0) != 0x80;
        }
        const size_t blanks = kTabStop - column % kTabStop;
        out.append("    ", blanks);
        column += blanks;
        from = tab + 1;
    }
}

// A run of a line of highlighted code: where it ends, and the colour index of its characters
// (Internal::kCodeColorOfClass).
using CodeRun = Internal::ColorRun;

// Splits a line of highlighted code into runs of one colour (SplitColorRuns, word_bounds.h), into
// the first entries of `runs`, which keeps its room from line to line; returns how many. Spaces
// take the colour of the run they are in, leading ones that of the first run, so they never start
// one.
template <typename Char>
static size_t SplitCodeRuns(const Char* text, size_t length, const uint8_t* classes, std::vector<CodeRun>& runs) {
    if (runs.size() < length + 1) runs.resize(length + 1);
    return Internal::SplitColorRuns(text, length, classes, Internal::kCodeColorOfClass, runs.data());
}

// A line of code wider than its block, in rows (CodeRowEnd): those after the first begin where the
// line's text does, unless that is past half of the block. `classes` is null for code in one colour.
template <typename RendererType, typename Char>
RAYOMD_SHARED static void RenderLongCodeLine(RendererType& renderer, std::basic_string_view<Char> line, const uint8_t* classes,
    std::string_view tile, bool& first, const CodeBlockText& block, double size, double lh, double width) {
    const double blank = renderer.CodeAdvance(Char(' '), size);
    size_t indent = 0;
    while (indent < line.size() && line[indent] == ' ') indent++;
    if (static_cast<double>(indent) * blank > width * 0.5) indent = 0;
    std::basic_string<Char> row;
    std::vector<uint8_t> rowClasses;
    std::vector<CodeRun>& runs = renderer.codeRuns;
    if (runs.empty()) runs.resize(1);
    for (size_t from = 0; from < line.size() && !BuildCancelled();) {
        const size_t before = from == 0 ? 0 : indent;
        double used = static_cast<double>(before) * blank;
        size_t to = from;
        for (; to < line.size(); to++) {
            const double advance = renderer.CodeAdvance(line[to], size);
            if (to > from && used + advance > width) break;
            used += advance;
        }
        if constexpr (sizeof(Char) > 1) {
            if (to < line.size() && (line[to] & 0xFC00) == 0xDC00 && to > from + 1) to--;   // not inside a surrogate pair
        }
        const size_t end = to < line.size() ? CodeRowEnd(line.data(), from, to) : to;
        row.assign(before, Char(' '));
        row.append(line.data() + from, end - from);
        size_t count = 1;
        runs[0] = { static_cast<uint32_t>(row.size()), 0 };
        if (classes != nullptr) {
            rowClasses.assign(before, classes[from]);
            rowClasses.insert(rowClasses.end(), classes + from, classes + end);
            count = SplitCodeRuns(row.data(), row.size(), rowClasses.data(), runs);
        }
        renderer.CodeTile(lh, first, tile, block);
        renderer.PaintCodeLine(block, renderer.y - size, size, row, runs.data(), count);
        renderer.y -= lh;
        for (from = end; from < line.size() && line[from] == ' ';) from++;
    }
}

// Where a block's layout started: the page it began on, y there, and the content length.
struct SourceStart {
    size_t page;
    double y;
    size_t content;
};

// Notes a top-level block's place in PdfOptions::sourceMap. A block that drew nothing on the
// page it started on (its first line or a kept heading went to the next page) starts at the
// top of the next; with page footnotes (`notes`), a page's text ends before its notes. PDF/UA
// writes bytes at a page break before the next page starts, so there such a block keeps the old
// page's bottom as its start.
RAYOMD_COLD static void NoteSourceBlock(std::vector<SourceBlock>& map, const Block& block, SourceStart start,
    const std::vector<size_t>& pageStarts, double endY, double pageH, double margin, const Internal::PageNotes* notes) {
    SourceBlock entry;
    entry.firstLine = block.sourceLine;
    entry.endLine = block.sourceLine + block.sourceLines;
    if (start.page + 1 < pageStarts.size()) {
        size_t textEnd = pageStarts[start.page + 1] - PageGapBefore(start.page + 1);
        if (notes != nullptr && notes->TextEnd(start.page) != Internal::PageNotes::kNoTextEnd) textEnd = notes->TextEnd(start.page);
        if (textEnd == start.content) {
            start.page++;
            start.y = pageH - margin;
        }
    }
    entry.page = static_cast<uint32_t>(start.page);
    entry.top = static_cast<float>(pageH - start.y);
    entry.endPage = static_cast<uint32_t>(pageStarts.size() - 1);
    entry.bottom = static_cast<float>(pageH - endY);
    map.push_back(entry);
}

// BuildSession's access to a renderer's state (RenderInSession).
template <typename RendererType>
struct SessionAccess;

// Blocks [first, last) of those that end at `end`, which the headings' keep looks ahead to; a
// PageBreak block leaves `pageBreakPending` for the next. Also one block at a time (BuildSession).
template <typename RendererType>
static void RenderBlockRange(RendererType& renderer, const Block* first, const Block* last, const Block* end,
    bool& pageBreakPending) {
    for (const Block* at = first; at != last; at++) {
        const Block& block = *at;
        if (renderer.StopRender() || BuildCancelled()) break;
        if (block.type == BlockType::PageBreak) { pageBreakPending = true; continue; }
        if (pageBreakPending) { renderer.RenderPageBreak(); pageBreakPending = false; }
        renderer.TagBlock(block, end);
        const bool mapped = renderer.sourceMap != nullptr && block.sourceLine != Internal::kNoSourceLine;
        SourceStart start{};
        if (mapped) start = { renderer.pageStarts.size() - 1, renderer.y, renderer.content.size() };
        switch (block.type) {
        case BlockType::Heading: {
            const double keep = HeadingKeep(renderer, block, &block + 1, end);
            if (block.align >= 2 || renderer.numbers != nullptr || renderer.panel != nullptr || renderer.FromRight()) renderer.RenderAlignedHeading(block, keep, renderer.NumberOf(block));
            else renderer.RenderHeading(block, keep);
            break;
        }
        case BlockType::Paragraph:
            if (const uint8_t align = renderer.AlignOf(block.align); align >= 2) renderer.RenderAlignedParagraph(block.text, align);
            else renderer.RenderParagraph(block.text);
            break;
        case BlockType::Bullet:
        case BlockType::Numbered: renderer.RenderItem(block); break;
        case BlockType::Quote: RenderQuote(renderer, block); break;
        case BlockType::Code: renderer.RenderCode(block); break;
        case BlockType::MathBlock: renderer.RenderMath(block.text); break;
        case BlockType::Table:
            if (block.hasMath) RenderMathTable(renderer, block);
            else renderer.RenderTable(block);
            break;
        case BlockType::Rule: renderer.RenderRule(); break;
        case BlockType::PageBreak: break;
        case BlockType::Image: renderer.RenderImage(block); break;
        case BlockType::Contents: renderer.RenderContents(); break;
        case BlockType::Anchor:
            if (block.number != 0) LeadRoom<RendererType>::ReserveNamed(renderer, at, end);
            renderer.MarkAnchor(block.text);
            break;
        }
        if (mapped) {
            NoteSourceBlock(*renderer.sourceMap, block, start, renderer.pageStarts, renderer.y, renderer.pageH, renderer.margin,
                renderer.pageNotes);
        }
    }
}

template <typename RendererType>
static void RenderBlocks(RendererType& renderer, const std::vector<Block>& blocks) {
    if (blocks.empty()) {
        renderer.RenderParagraph("Empty document");
        return;
    }
    bool pageBreakPending = false;
    renderer.TagEnterBlocks();
    const Block* const end = blocks.data() + blocks.size();
    RenderBlockRange(renderer, blocks.data(), end, end, pageBreakPending);
    renderer.TagLeaveBlocks();
}

// The footnotes after the text, as GitHub shows them: a short rule, then each note at
// kNoteTextFactor of the body size, its number in front and its other blocks indented
// (Footnotes). Notes where each starts. With page footnotes, only those `only` sets at the end.
template <typename RendererType>
RAYOMD_COLD static void RenderFootnoteSection(RendererType& renderer, const Internal::Footnotes& footnotes,
    const Internal::PageNotes* only = nullptr) {
    renderer.Ensure(renderer.lineHeight * 2.0 + 18.0);
    renderer.y -= 8.0;
    renderer.TagArtifact();
    renderer.TurnForNotes();
    AppendFootnoteRule(renderer.content, renderer.ruleColor, renderer.PlaceOf(renderer.margin, renderer.textW / 3.0), renderer.y,
        renderer.textW / 3.0);
    renderer.y -= 10.0;
    const double bodySize = renderer.bodySize;
    const double lineHeight = renderer.lineHeight;
    renderer.bodySize = bodySize * kNoteTextFactor;
    renderer.lineHeight = renderer.bodySize * 1.35;
    if (only == nullptr) renderer.noteMarks.notes.assign(footnotes.notes.size(), NoteMarks::Point{});
    for (size_t index = 0; index < footnotes.notes.size(); index++) {
        if (only != nullptr && !only->AtEnd(static_cast<int>(index) + 1)) continue;
        renderer.Ensure(renderer.lineHeight);
        renderer.noteMarks.notes[index] = { renderer.pageStarts.size() - 1, renderer.y };
        const Block& note = footnotes.notes[index];
        const int tagged = renderer.TagBeginNote(index);
        renderer.TurnForNote(note);
        renderer.RenderParagraph(note.text);
        if (!note.children.empty()) {
            const auto column = renderer.Indent(kNoteIndent);
            RenderBlocks(renderer, note.children);
            renderer.RestoreColumn(column);
        }
        renderer.TagEnd(tagged);
    }
    renderer.TurnBack();
    renderer.bodySize = bodySize;
    renderer.lineHeight = lineHeight;
}

// What the Unicode renderer sets aside while notes are measured (its BeginMeasure): the notes'
// measuring layout is untagged, counts no missing glyph and starts no fallback probe.
struct NoteMeasure {
    Internal::StructTree* tags;   // a tagged build: notes are laid out again, not replayed
    bool probing;
    uint32_t missing[4];
    uint32_t missingBmp;
};

// Page footnotes (SwapFootBuffers): the buffers the renderers' paint paths share, which they trade
// for their own while notes are laid out at the foot of a page, so that the paragraph, table row
// or code block the page broke goes on; each renderer uses those of its types. A formula table's
// cells, of a type each renderer has its own, are the renderer's (`mathTableCells`).
struct FootBuffers {
    MathPool::Spare math;
    std::string codeText;              // the Unicode renderer's codeText, the standard one's codeLine
    std::wstring codeWide;
    std::vector<uint8_t> codeClasses;
    std::vector<uint8_t> codeLineClasses;
    std::vector<CodeRun> codeRuns;
    RunLinkUrls runLinkUrls;
    WrapMeasure wrap;                  // the standard renderer's WrapScratch
    void* mathTableCells = nullptr;    // the renderer's std::vector<MathCell>
};

// What each renderer gives its page footnotes beside the NoteHost: its images and table of
// contents' lines, which the measuring layout takes back (SetNotesAside), its formula table's
// cells, the spare buffers' that differ by renderer, and its NewPage hook.
struct NoteParts {
    ImageRegistry* const& images;
    std::vector<ContentsLine>& contentsLines;
    void* mathTableCells;
    bool (*pageEnds)(void* renderer);
};

// A document's page footnotes as the renderers hold them (page_notes.h, PageNoteCore): with the
// spare buffers and what the notes' measuring layout sets aside (SetNotesAside).
struct PageNoteState : PageNoteBase {
    PageNoteState(const NoteHost& renderer, const Internal::Footnotes& footnotes, const NoteParts& own)
        : PageNoteBase(renderer, footnotes.notes.size(), footnotes.referenced), parts(own) {
        spare.mathTableCells = own.mathTableCells;
        pageEnds = own.pageEnds;
    }
    FootBuffers spare;
    const NoteParts& parts;
    ImageRegistry::Snapshot savedImages{};
    size_t savedContents = 0;
    NoteMeasure measured{};
};

// NoteHost::measure: what the notes' measuring layout changes goes back afterwards, its images,
// the table of contents' lines and (NoteCall::Measure) its tags, glyph counts and fallback probe.
RAYOMD_COLD static bool SetNotesAside(PageNoteBase& base, bool begin) {
    PageNoteState& notes = static_cast<PageNoteState&>(base);
    const NoteParts& parts = notes.parts;
    const NoteHost& host = notes.host;
    if (begin) {
        notes.savedContents = parts.contentsLines.size();
        if (parts.images != nullptr) notes.savedImages = parts.images->Save();
        if (host.tagged) host.call(host.renderer, NoteCall::Measure, 1, &notes.measured);
        return notes.measured.tags != nullptr;
    }
    if (host.tagged) host.call(host.renderer, NoteCall::Measure, 0, &notes.measured);
    if (parts.images != nullptr) parts.images->Restore(notes.savedImages);
    parts.contentsLines.erase(parts.contentsLines.begin() + static_cast<std::ptrdiff_t>(notes.savedContents),
        parts.contentsLines.end());
    return false;
}

// NoteHost::imageMark: a note whose layout added an image or a failure is laid out again.
RAYOMD_COLD static uint64_t NoteImageMark(PageNoteBase& base) {
    const ImageRegistry* const images = static_cast<PageNoteState&>(base).parts.images;
    return images == nullptr ? 0 : (static_cast<uint64_t>(images->Images().size()) << 32) + images->FailedImages();
}

// The blocks with their notes at the foot of the pages, those too tall for a page after them; the
// renderer's `slot` (its pageNotes) points at them meanwhile. One copy for both renderers.
RAYOMD_COLD static void RenderPageNotes(const NoteHost& host, const std::vector<Block>& blocks,
    const Internal::Footnotes& footnotes, const NoteParts& parts, PageNoteState*& slot) {
    KeptLocal<std::string, 4> kept;   // the notes' measured layouts, kept from export to export
    PageNoteState state(host, footnotes, parts);
    state.content.swap(kept.value);
    slot = &state;
    PageNoteCore::Begin(state);
    host.call(host.renderer, NoteCall::Render, 0, &blocks);
    PageNoteCore::End(state);
    slot = nullptr;
    state.content.swap(kept.value);
}

// Footnotes at the foot of the page (FootnotePlacement::Page): what page_notes.cpp's PageNoteCore,
// one copy for both renderers, asks of each renderer, and the calls from its paint paths. Nothing
// here runs without page footnotes: the renderers test `pageNotes` first.
template <typename RendererType>
struct PageNoteLayout {
    // What PageNoteCore asks of the renderer (NoteCall). A note is laid out as the end section sets
    // it, without its page test or mark: its first paragraph, its other blocks indented; a Note of
    // the Document under PDF/UA.
    RAYOMD_COLD static void Call(void* renderer, NoteCall what, size_t index, const void* data) {
        RendererType& r = *static_cast<RendererType*>(renderer);
        switch (what) {
        case NoteCall::Note: {
            const Block& note = r.footnotes->notes[index];
            const int tagged = r.TagBeginFootNote(index);
            r.TurnForNote(note);
            r.RenderParagraph(note.text);
            if (!note.children.empty()) {
                const auto column = r.Indent(kNoteIndent);
                RenderBlocks(r, note.children);
                r.RestoreColumn(column);
            }
            r.TurnBack();
            r.TagEndFootNote(tagged);
            break;
        }
        case NoteCall::Swap: r.SwapFootBuffers(r.pageNotes->spare); break;
        case NoteCall::NewPage: r.NewPage(); break;
        case NoteCall::Artifact:
            if constexpr (RendererType::kTagged) r.TagArtifact();
            break;
        case NoteCall::Measure:
            if constexpr (RendererType::kTagged) {
                NoteMeasure& state = *static_cast<NoteMeasure*>(const_cast<void*>(data));
                if (index != 0) r.BeginMeasure(state);
                else r.EndMeasure(state);
            }
            break;
        case NoteCall::EndSection: RenderFootnoteSection(r, *r.footnotes, static_cast<const Internal::PageNotes*>(data)); break;
        case NoteCall::Render: r.Render(*static_cast<const std::vector<Block>*>(data)); break;
        }
    }

    // NewPage, through PageNotes::pageEnds. Called through a pointer: a direct call made NewPage
    // part of a cycle with the paint paths the notes take, and GCC then inlined MarkHeading and a
    // line lambda of RenderParagraph differently (+0.14 % instructions on notes.md without page
    // footnotes).
    RAYOMD_COLD static bool Break(void* renderer) {
        return PageNoteCore::Break(*static_cast<RendererType*>(renderer)->pageNotes);
    }

    // The notes a line of the cold paths refers to that wait to be placed, into the line's.
    template <typename Line>
    RAYOMD_HOT_INLINE static void AddLine(RendererType& r, const Line& line) {
        Internal::PageNotes& notes = *r.pageNotes;
        for (const auto& span : line) {
            if (span.math >= 0 && notes.Waiting(r.math.Note(span.math))) notes.AddLine(r.math.Note(span.math));
        }
    }

    // Ensure for a line of the cold paths (`needed` high): room below it for the notes its
    // references bring, which then wait at the foot of the page it lands on.
    template <typename Line>
    RAYOMD_COLD static void Reserve(RendererType& r, const Line& line, double needed) {
        if (!r.pageNotes->footMode) AddLine(r, line);
        PageNoteCore::Reserve(*r.pageNotes, needed);
    }

    // RenderMathTable: the room the notes of a row's references take below it (`needed` high), 0
    // when none waits; PlaceRow then puts them at the foot of the page the row is drawn on.
    template <typename Cells>
    RAYOMD_COLD static double RowNeed(RendererType& r, const Cells& cells, size_t columns, double needed) {
        if (r.pageNotes->footMode) return 0.0;
        for (size_t c = 0; c < columns; c++) {
            if (!cells[c].formula) continue;
            for (const auto& line : cells[c].formulaLines) AddLine(r, line);
        }
        return PageNoteCore::RowNeed(*r.pageNotes, needed);
    }
    RAYOMD_COLD static void PlaceRow(RendererType& r, double needed) { PageNoteCore::PlaceRow(*r.pageNotes, needed); }
    template <typename Cells>
    RAYOMD_COLD static void ReserveRow(RendererType& r, const Cells& cells, size_t columns, double needed) {
        PageNoteCore::ReserveRow(*r.pageNotes, needed, RowNeed(r, cells, columns, needed));
    }

    // The blocks with their notes at the foot of the pages, those too tall for a page after them.
    RAYOMD_COLD static void Render(RendererType& r, const std::vector<Block>& blocks, const Internal::Footnotes& footnotes) {
        const NoteHost host{ &r, r.y, r.margin, r.textW, r.textBottom, r.bodySize, r.lineHeight, r.pageW, r.pageH, r.fullH, r.listDepth,
            r.ruleColor, r.sourceMap, r.content, r.pageLinks, r.headings, r.ids, r.noteMarks,
            r.pageStarts, r.pageBottoms, RendererType::kTagged, &Call, &SetNotesAside, &NoteImageMark, &AppendFootnoteRule,
            g_cancel, r.footnotes->notes, r.PageFromRight() };
        decltype(r.mathTableCells) mathTableCells;
        RenderPageNotes(host, blocks, footnotes, { r.images, r.contentsLines, &mathTableCells, &Break }, r.pageNotes);
    }
};

// The blocks, then their footnotes, with the inline parser reading references to them: after
// the text, or with `atFoot` at the foot of the pages (PageNoteLayout).
template <typename RendererType>
RAYOMD_COLD static void RenderWithFootnotes(RendererType& renderer, const std::vector<Block>& blocks,
    const Internal::Footnotes& footnotes, bool atFoot) {
    const Internal::FootnoteLabels labels(footnotes.numbers);
    renderer.SetFootnotes(&footnotes);
    if (atFoot) {
        PageNoteLayout<RendererType>::Render(renderer, blocks, footnotes);
        return;
    }
    renderer.Render(blocks);
    renderer.RenderFootnotes();
}

// What a build has besides its text and options; each member acts only where it is set.
struct BuildExtras {
    // A deck (BuildDeck): its slides, a page each, of its parse.
    Internal::Deck* deck = nullptr;
    const std::vector<Block>* blocks = nullptr;
    const Internal::Footnotes* notes = nullptr;
    const std::string* source = nullptr;             // the document as given, which a reversible PDF embeds
    const PdfOptions* options = nullptr;             // the caller's: the slides' colours, page numbers, header and footer
    Internal::DeckGeometry* geometry = nullptr;      // where the slides' blocks are, instead of a PDF
    Internal::PageSink* pages = nullptr;             // what gets the pages, instead of a PDF
    DeckFonts* fonts = nullptr;                      // a deck's in TrueType fonts
};

// Slides: what RenderDeck, one copy for both builders (slides.h), asks of each.
template <typename RendererType>
struct DeckLayout {
    RAYOMD_COLD static bool Call(void* renderer, SlideCall what, SlidePicture* picture) {
        RendererType& r = *static_cast<RendererType*>(renderer);
        bool shown = false;
        switch (what) {
        case SlideCall::NewPage: r.NewPage(); return true;
        case SlideCall::Picture: shown = r.images->Resolve(*picture->path, std::string(), picture->image.index, *picture->source); break;
        case SlideCall::Diagram: shown = r.images->AddDiagram(picture->text, picture->image.index, picture->palette); break;
        case SlideCall::Vector: shown = r.images->AddVector(picture->text, picture->image.index); break;
        case SlideCall::Logo: shown = r.images->ResolveThemeLogo(picture->image.index); break;
        }
        if (!shown) return false;
        const PdfImage& found = r.images->Get(picture->image.index);
        picture->image.width = found.width;
        picture->image.height = found.height;
        return true;
    }

    // The slides of extras.deck in `fonts`.
    RAYOMD_COLD static void Render(RendererType& r, const BuildExtras& extras, Internal::SlideFonts& fonts) {
        std::unique_ptr<const Internal::FootnoteLabels> labels;
        if (!extras.notes->notes.empty()) {
            labels = std::make_unique<const Internal::FootnoteLabels>(extras.notes->numbers);
            r.noteMarks.notes.assign(extras.notes->notes.size(), NoteMarks::Point{});
        }
        const SlideHost host{ &r, r.content, r.pageStarts, r.pageLinks, r.headings, r.ids, r.noteMarks, r.sourceMap, *extras.blocks, *extras.notes,
            fonts, r.math.GlyphUse(), &Call, extras.pages != nullptr ? extras.options->dpi : 0 };
        if (RenderDeck(host, *extras.deck, *extras.options, extras.geometry)) r.math.MarkUsed();
        r.math.MarkLaidOut();
    }
    // The same in the standard fonts; the faces of Times it used, a bit each, for a theme in a serif.
    RAYOMD_COLD static unsigned RenderStandard(RendererType& r, const BuildExtras& extras) {
        const bool serif = extras.deck->theme == Internal::DeckTheme::SlidevSeriph;
        Internal::StandardSlideFonts fonts(serif);
        Render(r, extras, fonts);
        if (!serif) r.facesUsed = static_cast<uint8_t>(r.facesUsed | (fonts.used & 15u));
        return serif ? fonts.used & 15u : 0u;
    }
};

// A book for the builders (BuildBookPdf): its files' Markdown and the titles as the renderer
// reads them, transcoded to WinAnsi when the standard fonts show the book.
struct BookSource {
    const Book* book = nullptr;
    std::vector<std::string> texts;    // each file's, empty for a part
    std::vector<std::string> titles;   // each file's or part's
    std::string title;                 // the book's
};

// A book's files parsed (ParseBook), and where the renderer put them (RenderBook).
struct BookParse {
    Internal::BookFiles files;
    bool contentsFirst = false;                   // --toc: the table of contents follows the title page
    std::vector<size_t> firstPages;               // the page each file or part begins on
    std::vector<NoteMarks> noteMarks;             // each file's notes and their first references
};

// A book: its title page and with --toc its table of contents, then each part's title page and
// each file from a new page, the bookmarks of its headings as many levels down as its depth.
// With `notesAtFoot`, each file's footnotes at the foot of its pages, flushed at its end.
template <typename RendererType>
RAYOMD_COLD static void RenderBook(RendererType& renderer, ImageRegistry& images, const BookSource& source,
    BookParse& parse, bool titlePage, bool notesAtFoot) {
    const std::vector<BookChapter>& chapters = source.book->chapters;
    if (titlePage) renderer.RenderTitlePage(source.title, false);
    if (parse.contentsFirst) {
        renderer.RenderPageBreak();
        renderer.RenderContents();
    }
    std::vector<HeadingMark>& marks = renderer.headings;
    for (size_t index = 0; index < chapters.size(); index++) {
        if (BuildCancelled()) break;
        const BookChapter& chapter = chapters[index];
        renderer.RenderPageBreak();
        renderer.TagFile(index);
        parse.firstPages.push_back(renderer.pageStarts.size() - 1);
        if (chapter.part) {
            renderer.RenderTitlePage(source.titles[index], true);
            continue;
        }
        const size_t before = marks.size();
        images.SetChapter(chapter.path);
        images.FitPhotosAhead(parse.files.blocks[index]);
        const Internal::Footnotes& footnotes = parse.files.footnotes[index];
        if (footnotes.notes.empty()) {
            renderer.Render(parse.files.blocks[index]);
        } else {
            RenderWithFootnotes(renderer, parse.files.blocks[index], footnotes, notesAtFoot);
            renderer.SetFootnotes(nullptr);
        }
        const int depth = std::max(0, chapter.depth);
        for (size_t at = before; at < marks.size(); at++) marks[at].level = std::min(6, marks[at].level + depth);
        parse.noteMarks[index] = std::exchange(renderer.noteMarks, NoteMarks{});
    }
}

// Where the links of a book go (BuildBookPdf): "#fragment" into the file whose page the link is
// on, as in a document of its own (HeadingTargets); "b.md" and "b.md#fragment" to another file of
// the book, relative to the linking file, a fragment the file does not have to its top; and those
// of the table of contents to their headings.
class BookTargets {
public:
    RAYOMD_COLD BookTargets(const std::vector<HeadingMark>& headings, const std::vector<HeadingMark>& ids, const Book& book,
        const BookParse& bookParse, bool winAnsiText, double pageHeight, const std::vector<size_t>* contentsHeadings)
        : marks(headings), chapters(book.chapters), parse(bookParse), winAnsi(winAnsiText), pageTop(pageHeight),
          contents(contentsHeadings), files(book.chapters.size()), paths(book.chapters.size()) {
        size_t mark = 0;
        size_t id = 0;
        for (size_t index = 0; index < files.size(); index++) {
            File& file = files[index];
            // The marks of the pages from the file's first to the next one's; none of those before.
            const size_t end = index + 1 < files.size() ? parse.firstPages[index + 1] : std::string::npos;
            while (mark < marks.size() && marks[mark].page < parse.firstPages[index]) mark++;
            const size_t firstMark = mark;
            while (mark < marks.size() && marks[mark].page < end) file.marks.push_back(marks[mark++]);
            while (id < ids.size() && ids[id].page < parse.firstPages[index]) id++;
            const size_t firstId = id;
            while (id < ids.size() && ids[id].page < end) file.ids.push_back(ids[id++]);
            file.targets = std::make_unique<HeadingTargets>(file.marks, winAnsi, pageTop, parse.noteMarks[index], &file.ids);
            file.targets->SetFile(index, firstMark, firstId);
            if (!chapters[index].part) {
                RayoMd::File::Path normal = PathFromUtf8(chapters[index].path);
                RayoMd::File::Normalize(normal);
                paths[index] = PathToUtf8(normal);
            }
        }
    }

    // AddLinkAnnotationObjects: `link` is on page `page`.
    RAYOMD_COLD LinkTarget Target(PdfObjects& pdf, const LinkRect& link, size_t page, std::vector<InternalLink>& out) {
        const std::string_view url = link.url;
        if (url.size() > 1 && url[0] == '#' && url[1] == '\x01') return ReserveContents(pdf, link, out);
        const size_t file = FileOfPage(page);
        if (url[0] == '#') {
            if (file == kNone) return LinkTarget::Dropped;
            return files[file].targets->ReserveFragment(pdf, link, url.substr(1), parse.firstPages[file], out)
                ? LinkTarget::Reserved : LinkTarget::Dropped;
        }
        if (file == kNone) return LinkTarget::External;
        const size_t hash = url.find('#');
        const size_t target = FileOfLink(file, url.substr(0, hash));
        if (target == kNone) return LinkTarget::External;
        const std::string_view fragment = hash == std::string_view::npos ? std::string_view() : url.substr(hash + 1);
        if (!files[target].targets->ReserveFragment(pdf, link, fragment, parse.firstPages[target], out)) {
            out.push_back({ pdf.Reserve(), &link, parse.firstPages[target], pageTop });
        }
        return LinkTarget::Reserved;
    }

private:
    static constexpr size_t kNone = std::string::npos;

    // A file's headings and HTML ids, and the targets of its links (HeadingTargets keeps references
    // to the headings and ids).
    struct File {
        std::vector<HeadingMark> marks;
        std::vector<HeadingMark> ids;
        std::unique_ptr<HeadingTargets> targets;
    };

    // "#\x01N", entry N of the table of contents.
    LinkTarget ReserveContents(PdfObjects& pdf, const LinkRect& link, std::vector<InternalLink>& out) const {
        const size_t entry = (size_t)std::strtoull(link.url.View().data() + 2, nullptr, 10);   // a NUL-ended string
        if (contents == nullptr || entry >= contents->size() || (*contents)[entry] >= marks.size()) return LinkTarget::Dropped;
        const HeadingMark& heading = marks[(*contents)[entry]];
        out.push_back({ pdf.Reserve(), &link, heading.page, heading.top + 4.0,
            { Internal::StructTarget::Heading, 0, (*contents)[entry] } });
        return LinkTarget::Reserved;
    }

    // The file or part a page belongs to, kNone for the title page and a table of contents first.
    size_t FileOfPage(size_t page) const {
        const auto after = std::upper_bound(parse.firstPages.begin(), parse.firstPages.end(), page);
        return after == parse.firstPages.begin() ? kNone : (size_t)(after - parse.firstPages.begin()) - 1;
    }

    // The file of the book a link of file `from` names, kNone for one outside it (BookFileOfLink).
    RAYOMD_COLD size_t FileOfLink(size_t from, std::string_view written) const {
        if (!winAnsi || IsAllAscii(written)) return Internal::BookFileOfLink(chapters, paths, from, written);
        return Internal::BookFileOfLink(chapters, paths, from, RayoMd::Text::WinAnsiToUtf8(std::string(written)));
    }

    const std::vector<HeadingMark>& marks;
    const std::vector<BookChapter>& chapters;
    const BookParse& parse;
    bool winAnsi = false;
    double pageTop = 0.0;
    const std::vector<size_t>* contents = nullptr;   // the heading of each entry of the table of contents
    std::vector<File> files;                         // each file's; sized once, as HeadingTargets refers to it
    std::vector<std::string> paths;                  // each file's path, normalized; none for a part
};

// The bar beside quoted text, by Block::alert: a plain quote's, then those of the GitHub alerts
// in GitHub's colours, whose titles follow, and the two more colours of Obsidian's callouts (tip,
// quote). Arrays, not pointers: no relocations.
constexpr char kQuoteBars[][15] = { "0.45 0.62 0.72", "0.04 0.41 0.85", "0.10 0.50 0.22", "0.51 0.31 0.87",
    "0.60 0.40 0.00", "0.82 0.14 0.18", "0.00 0.58 0.62", "0.50 0.50 0.50" };
using Internal::kAlertTitles;
using Internal::CalloutHasBody;

static std::string_view QuoteBar(int alert) {
    return std::string_view(kQuoteBars[alert], sizeof(kQuoteBars[0]) - 1);
}

// A code block's language that the highlighter colours (Block::codeLanguage): not none, not Mermaid.
static bool Highlighted(uint8_t language) {
    return language != 0 && language != Internal::kMermaidCode;
}

// Colors of text runs: plain text, code and the background of code.
struct RunColors { std::string_view text; std::string_view code; std::string_view codeFill; };

// The colours of the document's own parts, as PDF colour operands: the style's
// (kStyleDocumentColors), or those the theme's Rayo palette (PdfTheme::palette) sets.
struct DocumentColors {
    RunColors body;                // paragraphs, list items, the standard renderer's table cells
    RunColors headerCell;          // the Unicode renderer's table header cells
    RunColors cell;                // the Unicode renderer's other table cells
    std::string_view codeTile;     // code blocks
    std::string_view sourceTile;   // formulas shown as their source
    std::string_view tableFill;    // a table's header row
    std::string_view leaders;      // the dots of the table of contents
    std::string_view cellStroke;   // what starts a cell's border, with 32 bytes readable (kCellStroke)
    std::string_view bullet;       // list bullets; empty for the style's (AppendBulletMarker)
};

constexpr DocumentColors kStyleDocumentColors = {
    { "0.08 0.08 0.08", "0.18 0.18 0.17", "0.94 0.94 0.92" },
    { "0.04 0.04 0.04", "0.18 0.18 0.17", "0.94 0.94 0.92" },
    { "0.10 0.10 0.10", "0.18 0.18 0.17", "0.94 0.94 0.92" },
    "0.95 0.95 0.93", "0.97 0.97 0.95", "0.91 0.93 0.95", "0.45 0.45 0.45",
    std::string_view(kCellStroke, sizeof("q 0.72 0.72 0.72 RG 0.45 w ") - 1), {} };

// The colours of the text in a quote.
constexpr RunColors kQuoteRunColors{ "0.18 0.22 0.25", "0.16 0.16 0.15", "0.88 0.89 0.88" };

// A quote being drawn (RenderQuote): behind its blocks lies one tinted panel a page with a bar at its
// left, drawn before them, whose bottom and height are filled in once they are known. A quote in it
// has a bar of its own on the same tint.
struct QuotePanel {
    QuotePanel* outer = nullptr;
    void (*newPage)(void* renderer) = nullptr;   // NewPageInQuote, which the renderers' NewPage takes
    double left = 0.0;       // on the page, as that of its bar
    double width = 0.0;
    double barLeft = 0.0;
    std::string_view bar;
    double textTop = 0.0;    // where its text begins on this page
    double top = 0.0;        // of the panel, and where its operators lie in the content
    size_t begin = 0;
    size_t end = 0;
    size_t operands[4] = {}; // from `begin`: the bottoms and heights
    size_t operandCount = 0;
};

// A coordinate of a page, from -4500.00 to 14400.00, in as many bytes for any.
constexpr size_t kPanelOperand = 8;

RAYOMD_COLD static void BeginQuotePanel(std::string& content, QuotePanel& panel, double top) {
    panel.top = top;
    panel.begin = content.size();
    panel.operandCount = 0;
    const auto rectangle = [&](std::string_view color, double left, double width) {
        content += color;
        content += " rg ";
        AppendF(content, left);
        content += ' ';
        panel.operands[panel.operandCount++] = content.size() - panel.begin;
        content.append(kPanelOperand + 1, ' ');
        AppendF(content, width);
        content += ' ';
        panel.operands[panel.operandCount++] = content.size() - panel.begin;
        content.append(kPanelOperand, ' ');
        content += " re f ";
    };
    content += "q ";
    if (panel.outer == nullptr) rectangle("0.94 0.95 0.96", panel.left, panel.width);
    rectangle(panel.bar, panel.barLeft, 3.0);
    content += "Q\n";
    panel.end = content.size();
}

RAYOMD_COLD static void EndQuotePanel(std::string& content, const QuotePanel& panel, double bottom) {
    for (size_t index = 0; index < panel.operandCount; index++) {
        char operand[RayoMd::Text::kFixed2MaxChars];
        const char* const end = RayoMd::Text::WriteFixed2(operand, index % 2 == 0 ? bottom : panel.top - bottom);
        memcpy(&content[panel.begin + panel.operands[index]], operand, std::min<size_t>(kPanelOperand, end - operand));
    }
}

// The panels of a quote and those it is in, the outermost first, at the top of a page.
template <typename RendererType>
RAYOMD_COLD static void ContinueQuotePanels(RendererType& renderer, QuotePanel& panel) {
    if (panel.outer != nullptr) ContinueQuotePanels(renderer, *panel.outer);
    renderer.TagArtifact();
    BeginQuotePanel(renderer.content, panel, renderer.y + 4.0);
    panel.textTop = renderer.y;
}

// The page ends inside a quote: its panels, one in the other, end with it and go on at the top of the
// next. One with nothing in it yet goes: out of the content, or, where it is tagged and marks lie
// around it, to blanks. What NewPage draws, the page's footnotes, is not quoted.
template <typename RendererType>
RAYOMD_COLD static void NewPageInQuote(void* self) {
    RendererType& renderer = *static_cast<RendererType*>(self);
    std::string& content = renderer.content;
    QuotePanel* const panel = std::exchange(renderer.panel, nullptr);
    const RunColors* const colors = std::exchange(renderer.textColors, &renderer.documentColors.body);
    // Where page footnotes are measured no page ends.
    if (renderer.pageNotes == nullptr || !renderer.pageNotes->footMode) {
        const double bottom = std::max(renderer.textBottom - 2.0, renderer.y - 4.0);
        size_t end = content.size();
        for (const QuotePanel* open = panel; open != nullptr; open = open->outer) {
            if (open->end != end) {
                EndQuotePanel(content, *open, bottom);
                continue;
            }
            end = open->begin;
            if (renderer.Tagged()) std::fill(&content[open->begin], &content[open->end - 1], ' ');
            else content.resize(open->begin);
        }
    }
    const size_t pages = renderer.pageStarts.size();
    renderer.NewPage();
    renderer.panel = panel;
    renderer.textColors = colors;
    if (renderer.pageStarts.size() != pages) ContinueQuotePanels(renderer, *panel);
}

// How far above the end of a block, where the next begins, a panel ends that has it last: 5 to 6 points
// below what the block draws, less below text, whose line has room of its own.
RAYOMD_COLD static double PanelRest(const std::vector<Block>& blocks) {
    const Block* last = nullptr;
    for (const Block& block : blocks) {
        if (block.type != BlockType::Anchor && block.type != BlockType::PageBreak && block.type != BlockType::Contents) last = &block;
    }
    if (last == nullptr) return -1.0;
    switch (last->type) {
    case BlockType::Bullet:
    case BlockType::Numbered: return last->children.empty() ? 6.0 : PanelRest(last->children);
    case BlockType::Heading: return last->level <= 2 ? 7.0 : 4.0;
    case BlockType::Code: return 1.0;
    case BlockType::Quote:
    case BlockType::Table: return 3.0;
    case BlockType::MathBlock: return 5.0;
    case BlockType::Rule: return 6.0;
    default: return 4.0;
    }
}

// How much lower than a line of text a panel's first block begins: one with a tile or an image, which has no
// room of its own above it.
static double PanelInset(const Block& block) {
    return block.type == BlockType::Code ? 6.0 : block.type == BlockType::Image ? 3.0 : 0.0;
}

// The room a quote's first blocks need, which begin on its page (LeadRoom).
template <typename RendererType>
RAYOMD_COLD static double QuoteLead(RendererType& renderer, const Block& block) {
    const std::vector<Block>& children = block.children;
    double room = (block.alert != 0 ? renderer.lineHeight : 0.0) + 2.0;
    if (children.empty()) return block.alert != 0 ? room : room + renderer.lineHeight;
    const auto column = renderer.Indent(14.0, renderer.panel == nullptr ? 8.0 : 0.0);
    const double lead = LeadRoom<RendererType>::Of(renderer, children.data(), children.data() + children.size());
    renderer.RestoreColumn(column);
    room += block.alert == 0 ? PanelInset(children[0]) : 0.0;
    return room + lead;
}

// A block quote: its blocks as anywhere else, in the quote's colours, on its panel (QuotePanel). A quote is a
// BlockQuote; an alert (a quote whose bar takes the alert's colour, under the alert's bold title in that
// colour), whose title tells what it is, a Div, as on GitHub. A quote in an alert has a plain quote's bar.
template <typename RendererType>
RAYOMD_COLD static void RenderQuote(RendererType& renderer, const Block& block) {
    const bool alert = block.alert != 0;
    const std::vector<Block>& children = block.children;
    renderer.Ensure(std::min(QuoteLead(renderer, block), renderer.pageRoom - 1.0));
    const int tagged = renderer.TagBegin(alert ? Internal::StructType::Div : Internal::StructType::BlockQuote);
    QuotePanel panel;
    panel.outer = renderer.panel;
    panel.newPage = &NewPageInQuote<RendererType>;
    panel.left = renderer.PlaceOf(renderer.margin, renderer.textW);
    panel.width = renderer.textW;
    panel.barLeft = renderer.PlaceOf(renderer.margin, 3.0);
    panel.bar = alert ? QuoteBar(block.alert) : renderer.quoteBar;
    renderer.TagArtifact();
    BeginQuotePanel(renderer.content, panel, renderer.y + 2.0);
    const auto column = renderer.Indent(14.0, panel.outer == nullptr ? 8.0 : 0.0);
    const RunColors* const colors = std::exchange(renderer.textColors, &kQuoteRunColors);
    renderer.panel = &panel;
    if (!alert && !children.empty()) renderer.y -= PanelInset(children[0]);
    panel.textTop = renderer.y;
    double rest = -1.0;
    if (alert) renderer.RenderAlertTitle(block);
    if (!alert && children.empty()) {
        renderer.RenderParagraph(block.text);
        rest = 4.0;
    } else if (!children.empty() && (block.text.empty() || CalloutHasBody(block))) {
        if (alert) renderer.y -= PanelInset(children[0]);
        RenderBlocks(renderer, children);
        rest = PanelRest(children);
    }
    const double bottom = renderer.y + rest;
    EndQuotePanel(renderer.content, panel, bottom);
    renderer.panel = panel.outer;
    renderer.textColors = colors;
    renderer.RestoreColumn(column);
    renderer.y = bottom - 6.0;
    renderer.TagEnd(tagged);
}

// What a block needs where it begins: what may not be parted from a heading before it, or from the start of
// a quote it stands in.
template <typename RendererType>
struct LeadRoom {
    // Of the first of blocks [at, end) that draws something. Laid out for it are only what decides it and only
    // where the page may be too short: a diagram or image, which the registry keeps, a formula and two rows.
    RAYOMD_COLD static double Of(RendererType& r, const Block* at, const Block* end) {
        while (at != end && at->type == BlockType::Anchor) {
            if (at->number == Internal::kCaptionedAnchor) return Captioned(r, at, end, 0.0);
            at++;
        }
        if (at == end) return 0.0;
        const Block& block = *at;
        const double text = r.lineHeight * 2.0;
        switch (block.type) {
        case BlockType::PageBreak: return 0.0;
        case BlockType::Rule: return 18.0;
        case BlockType::Heading: return kHeadingSizes[std::max(1, std::min(6, block.level))] * 1.35 + HeadingKeep(r, block, at + 1, end);
        case BlockType::Contents: return 12.0 + kHeadingSizes[1] * 1.35 + text;
        case BlockType::Quote: return QuoteLead(r, block);
        case BlockType::Table: {
            if (block.rows.empty()) return 0.0;
            r.measuredColumns = MeasureTableColumns(r, block.rows);
            r.measuredTable = &block;
            return Table(r, block, r.measuredColumns);
        }
        case BlockType::Image:
        case BlockType::Code: {
            const double height = r.PictureHeight(block);
            return height > 0.0 ? height + 10.0 : text;
        }
        case BlockType::MathBlock:
            return r.y - r.textBottom > r.fitH * 0.6 ? text : std::max(text, r.FormulaHeight(block.text) + kDisplayMathAbove + 2.0);
        default: return text;
        }
    }

    // The same for blocks after a heading that takes `used` points of the page with what lies between them. What
    // does not fit one page with it is left to the next, but for an image, which is made up to a half smaller.
    RAYOMD_COLD static double After(RendererType& r, const Block* at, const Block* end, double used) {
        if (at->type == BlockType::Anchor && at->number == Internal::kCaptionedAnchor) return Captioned(r, at, end, used);
        const double most = r.pageRoom - used - 1.0;
        const double needed = Of(r, at, end);
        if (needed <= most) return needed;
        if ((at->type == BlockType::Image || at->type == BlockType::Code) && most - 10.0 > (needed - 10.0) * 0.5) {
            r.fitted = at;
            r.fittedHeight = most - 10.0;
            return most;
        }
        return r.lineHeight * 2.0;
    }

    // Before an anchor of CrossReference's: what it names begins on its page.
    RAYOMD_COLD static void ReserveNamed(RendererType& r, const Block* anchor, const Block* end) {
        const double room = anchor->number == Internal::kCaptionedAnchor ? Captioned(r, anchor, end, 0.0)
            : anchor + 1 == end ? 0.0 : Of(r, anchor + 1, end) + 12.0;   // the space above a heading
        r.Ensure(std::min(room, r.pageRoom - 1.0));
        if (anchor->number == Internal::kCaptionedAnchor) r.TagCaptioned();
    }

    // An anchor of CrossReference's with the picture, table or code and the caption after it,
    // which stay together, after `used` points as After has them.
    RAYOMD_COLD static double Captioned(RendererType& r, const Block* anchor, const Block* end, double used) {
        const Block* const next = anchor + 1;
        if (next == end || next + 1 == end) return 0.0;
        const bool above = next->type == BlockType::Paragraph;
        // No more lines than its bytes can fill.
        const double filled = static_cast<double>(next[above ? 0 : 1].text.size()) * r.bodySize * 0.6 / r.textW;
        const double room = (1.0 + static_cast<double>(static_cast<int>(filled))) * r.lineHeight + 6.0;
        return room + After(r, above ? next + 1 : next, end, used + room);
    }

    // A table's head and first row, as high as they are drawn: wrapped only where the page has no room for as many
    // lines as the bytes of their cells can fill at most, and else as high as that.
    RAYOMD_COLD static double Table(RendererType& r, const Block& block, const std::vector<TableColumn>& columns) {
        const Internal::TableRows& rows = block.rows;
        const size_t count = std::min<size_t>(rows.size(), 2);
        double most = 3.0 + 5.0;
        const double line = r.MostCellLine();
        bool wraps = block.hasMath || line != kCellLine;
        for (size_t row = 0; row < count; row++) {
            // No byte is wider than an em, most are much less, and lines are more than half full.
            double filled = 0.0;
            for (size_t c = 0; c < columns.size(); c++) {
                filled = std::max(filled, static_cast<double>(rows[row][c].size()) * kCellSize / columns[c].text);
            }
            most += line + kCellPad * 2.0;
            if (filled <= 1.0) continue;
            wraps = true;
            most += filled * 1.4 * line;
        }
        if (!wraps || (!block.hasMath && r.y - r.textBottom > most + 80.0)) return most;
        double height = 3.0 + 5.0;
        for (size_t row = 0; row < count; row++) height += r.TableRowHeight(block, row, columns);
        return std::min(height, r.pageRoom - 1.0);
    }
};

// The document colours a theme's palette sets, with the operands they view.
struct ThemedDocumentColors {
    DocumentColors colors;
    char surface[24];
    char border[24];
    char stroke[sizeof(kCellStroke)];
};

// The colours a theme can change, as PDF colour operands: the style's own where the theme sets
// none. Built for one export, which the renderer holding its strings must not outlive.
class ThemePalette {
public:
    explicit ThemePalette(const PdfTheme& theme)
        : heading(Pick(theme.headingColor, "0.02 0.02 0.02", storage[0])),
          link(Pick(theme.linkColor, "0.05 0.30 0.68", storage[1])),
          rule(Pick(theme.accentColor, "0.68 0.68 0.68", storage[2])),
          quoteBar(Pick(theme.accentColor, QuoteBar(0), storage[3])),
          text(Pick(theme.palette.fg, {}, storage[4])),
          muted(Pick(theme.palette.muted, {}, storage[5])),
          document(text.empty() && muted.empty() && theme.palette.surface < 0 && theme.palette.border < 0
                       ? kStyleDocumentColors : Themed(theme.palette)) {}
    ThemePalette(const ThemePalette&) = delete;
    ThemePalette& operator=(const ThemePalette&) = delete;

private:
    char storage[6][24] = {};   // first: the pointers below are made from it

    static std::string_view Pick(int32_t rgb, std::string_view styleColor, char* buffer) {
        if (rgb < 0) return styleColor;
        char* out = buffer;
        for (int shift = 16; shift >= 0; shift -= 8) {
            if (out != buffer) *out++ = ' ';
            out = RayoMd::Text::WriteFixed2(out, ((rgb >> shift) & 0xFF) / 255.0);
        }
        *out = '\0';
        return std::string_view(buffer, (size_t)(out - buffer));
    }
    static std::string_view Or(std::string_view own, std::string_view styleColor) { return own.empty() ? styleColor : own; }

    // The document's colours where the palette sets some: made once an export, on the heap.
    RAYOMD_COLD const DocumentColors& Themed(const PdfTheme::Palette& palette) {
        themed.reset(new ThemedDocumentColors());
        ThemedDocumentColors& own = *themed;
        const std::string_view surface = Pick(palette.surface, {}, own.surface);
        const std::string_view code = Or(text, "0.18 0.18 0.17");
        const std::string_view codeFill = Or(surface, "0.94 0.94 0.92");
        DocumentColors& colors = own.colors;
        colors = kStyleDocumentColors;
        colors.body = { Or(text, "0.08 0.08 0.08"), code, codeFill };
        colors.headerCell = { Or(text, "0.04 0.04 0.04"), code, codeFill };
        colors.cell = { Or(text, "0.10 0.10 0.10"), code, codeFill };
        colors.codeTile = Or(surface, "0.95 0.95 0.93");
        colors.sourceTile = Or(surface, "0.97 0.97 0.95");
        colors.tableFill = Or(surface, "0.91 0.93 0.95");
        colors.leaders = Or(muted, "0.45 0.45 0.45");
        colors.bullet = text;
        const std::string_view border = Pick(palette.border, {}, own.border);
        if (!border.empty()) {
            // "q R G B RG 0.45 w ": at most 27 bytes, in 32 that start zeroed.
            char* out = own.stroke;
            memcpy(out, "q ", 2);
            memcpy(out + 2, border.data(), border.size());
            memcpy(out + 2 + border.size(), " RG 0.45 w ", 11);
            colors.cellStroke = std::string_view(own.stroke, 2 + border.size() + 11);
        }
        return colors;
    }

public:
    const std::string_view heading;
    const std::string_view link;
    const std::string_view rule;       // rules, in the accent colour
    const std::string_view quoteBar;   // the bar beside a plain quote, in the accent colour
    // The palette's text and secondary text colours, empty where the theme sets none: a theme's
    // header, footer and cover (theme.cpp) keep their own greys then.
    const std::string_view text;
    const std::string_view muted;

private:
    std::unique_ptr<ThemedDocumentColors> themed;   // before `document`, which Themed makes it for

public:
    const DocumentColors& document;
};

// Defined with the builders.
RAYOMD_COLD static const TtfFont* GuessFallbackFont(const TtfFont& primary, std::string_view markdown);

class Renderer {
public:
    // The content streams of all pages are appended to `output`, one after another.
    Renderer(std::string& output, const TtfFont& f, int fontObject, PdfStyle styleValue, const PdfMargin& marginValue,
        const PdfPageSize& pageSize, ImageRegistry* imageRegistry, const ThemePalette& palette)
        : font(f), fontId(fontObject), images(imageRegistry), style(styleValue), content(output),
          headingColor(palette.heading), linkColor(palette.link), ruleColor(palette.rule), quoteBar(palette.quoteBar),
          documentColors(palette.document) {
        const PdfPageSize page = ResolvePageSize(pageSize);
        pageW = page.width;
        pageH = page.height;
        fitH = page.height;
        fullH = page.height;
        margin = ResolveMarginPoints(marginValue, page);
        textBottom = margin;
        textW = pageW - margin * 2.0;
        pageMargin = margin;
        pageTop = pageH - margin;
        pageRoom = fullH - margin * 2.0;
        bodySize = style == PdfStyle::Tech ? 10.5 : 11.5;
        lineHeight = bodySize * 1.35;
        mathFallback = { this, &Renderer::MeasureMathFallback, &Renderer::EmitMathFallback,
            kMathFallbackAscent / kMathSizeFactor, kMathFallbackDescent / kMathSizeFactor };
        KeptBuffer<std::vector<size_t>>::Take(pageStarts);
        KeptBuffer<std::vector<std::vector<LinkRect>>>::Take(pageLinks);
        KeptBuffer<std::vector<HeadingMark>>::Take(headings);
        pageStarts.clear();
        pageLinks.clear();
        headings.clear();
        // These are reused from paragraph to paragraph as they are, so also from the last export.
        KeptBuffer<StyledRuns>::Take(paragraphRuns);
        KeptBuffer<std::vector<StyledRuns>>::Take(tableCells);
        KeptBuffer<std::wstring>::Take(headingText);
        NewPage();
        if (pageSize.autoHeight) StartLongPages();
    }
    ~Renderer() {
        KeptBuffer<std::vector<size_t>>::Give(pageStarts, KeptBytes(pageStarts));
        KeptBuffer<std::vector<std::vector<LinkRect>>>::Give(pageLinks, KeptBytes(pageLinks));
        KeptBuffer<std::vector<HeadingMark>>::Give(headings, KeptBytes(headings));
        KeptBuffer<StyledRuns>::Give(paragraphRuns, paragraphRuns.Bytes());
        size_t cellBytes = KeptBytes(tableCells);
        for (const StyledRuns& cell : tableCells) cellBytes += cell.Bytes();
        KeptBuffer<std::vector<StyledRuns>>::Give(tableCells, cellBytes);
        KeptBuffer<std::wstring>::Give(headingText, KeptBytes(headingText));
    }
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    void Render(const std::vector<Block>& blocks) { RenderBlocks(*this, blocks); }
    // The footnotes the text refers to (ParseMarkdown), which RenderFootnotes draws after it.
    void SetFootnotes(const Internal::Footnotes* notes) { footnotes = notes; }
    void RenderFootnotes() {
        if (footnotes != nullptr && !footnotes->notes.empty()) RenderFootnoteSection(*this, *footnotes);
    }
    // The entries of the table of contents (contents.h), which RenderContents draws.
    void SetContents(const std::vector<Internal::ContentsEntry>* entries) { contents = entries; }
    // --number-headings: the numbers of the headings of the top level (contents.h), in order.
    void SetNumbers(const std::vector<Internal::HeadingNumber>* list) { numbers = list; }
    // PdfOptions::sourceMap: where RenderBlocks notes each top-level block; none without it.
    void SetSourceMap(std::vector<SourceBlock>* map) { sourceMap = map; }
    // PDF/UA: the structure tree the pages' marked content goes into (tagged.h); none untagged.
    void SetTags(Internal::StructTree* tree) {
        tags = tree;
        special = (uint8_t)(tree != nullptr ? special | kTaggedBit : special & ~kTaggedBit);
    }
    // Text runs from the right somewhere in the document: `layout` has its codes and fonts, `font` and the faces among them.
    RAYOMD_COLD void SetRight(RightLayout& layout) {
        rtl = &layout;
        special |= kRightBit;
        layout.textRight = layout.childrenRight = layout.ways.around = layout.fromRight;
    }
    // A theme's own bold, italic and bold italic faces, each of them optional; with any, every
    // styled text takes the face ChooseFace gives its style. Set before rendering.
    RAYOMD_COLD void SetFaces(const TtfFont* bold, const TtfFont* italic, const TtfFont* boldItalic) {
        faces[0] = &font;
        faces[1] = bold;
        faces[2] = italic;
        faces[3] = boldItalic;
        multiFace = bold != nullptr || italic != nullptr || boldItalic != nullptr;
        for (int face = 1; face < 4; face++) {
            if (faces[face] != nullptr && !faceCids[face - 1]) faceCids[face - 1].reset(new UsedCidSet());
        }
    }
    // The CIDs face `face` (1 .. 3) showed, which its subset holds; null for a face it lacks.
    UsedCidSet* FaceCidSet(int face) { return faces[face] != nullptr ? faceCids[face - 1].get() : nullptr; }

    // The page numbers of the table's entries, right-aligned on the last line of each and after a
    // row of dots below the top level: one stream for each page, for the builder to add to the
    // table's. `pages[i]` is the page of entry i's heading, npos for one not drawn. The digits and
    // the dot join the font subset.
    RAYOMD_COLD void ContentsNumbers(const std::vector<size_t>& pages, std::vector<std::string>& overlays) {
        overlays.resize(pageStarts.size());
        const double em = bodySize;
        const double dotWidth = TextWidth(font, L".", bodySize);
        const double pitch = em * 0.5 + dotWidth;
        for (const ContentsLine& line : contentsLines) {
            if (pages[line.entry] == std::string::npos) continue;
            char digits[24];
            char* const digitsEnd = std::to_chars(digits, digits + sizeof(digits), pages[line.entry] + 1).ptr;
            const std::wstring number(digits + 0, digitsEnd);
            const bool top = (*contents)[line.entry].level == 1;
            const double numberLeft = pageW - margin - TextWidth(SpanFont(top, false), number, bodySize);
            std::string& out = overlays[line.page];
            // Laid out as the entries: on a document's page from the right all of it is mirrored.
            const bool mirrored = rtl != nullptr && rtl->fromRight;
            const auto place = [&](double x, double width) { return mirrored ? pageW - x - width : x; };
            // The dots stand on a grid from the left margin, so that those of all entries line up.
            const double first = margin + RayoMd::ExactMath::Ceil((line.end + em * 0.3 - margin) / pitch) * pitch;
            const double limit = numberLeft - em * 0.3 - dotWidth;
            if (!top && first <= limit) {
                const std::wstring dots((size_t)((limit - first) / pitch) + 1, L'.');
                AppendOverlayText(out, place(first, (double)(dots.size() - 1) * pitch + dotWidth), line.baseline, dots, documentColors.leaders, false, pitch - dotWidth);
            }
            AppendOverlayText(out, place(numberLeft, pageW - margin - numberLeft), line.baseline, number, documentColors.body.text, top, 0.0);
        }
    }

    // Offset in the output buffer at which the content stream of each page starts; with
    // --compress, CompressPageContents moves the streams and these with them.
    std::vector<size_t>& PageStarts() { return pageStarts; }
    const std::vector<std::vector<LinkRect>>& PageLinks() const { return pageLinks; }
    const CidList& UsedCids() const { return usedCids.Values(); }
    const MathFallbackFont& MathFallback() const { return mathFallback; }
    // For text drawn outside the pages' streams, such as a theme's header, whose glyphs the font
    // subset needs too.
    UsedCidSet& Cids() { return usedCids; }
    uint32_t MissingCharacters() const {
        uint32_t missing = usedCids.missing;
        for (const std::unique_ptr<UsedCidSet>& set : faceCids) missing += set ? set->missing : 0;
        if (rtl != nullptr) {
            missing += rtl->text.missing;
            for (const RightLayout::Script& script : rtl->scripts) missing += script.cids ? script.cids->missing : 0;
        }
        return missing;
    }
    // A layout in the primary font of a document that may be drawn in a guessed fallback font
    // (FallbackCheck::stopEarly): at the first block that drew a character of the BMP the font
    // lacks, GuessFallbackFont looks at the source; when it picks a font, the block loop stops
    // there, the build is not finished and Guess() has the font. Else the layout goes on.
    void ProbeFallback(std::string_view source) {
        probeSource = source;
        probing = true;
    }
    bool StopRender() { return (usedCids.missingBmp | usedCids.fromRight) != 0 && StopForFonts(); }
    RAYOMD_COLD bool StopForFonts() { return NeedsRight() || (probing && usedCids.missingBmp != 0 && ProbeGuess()); }
    // Text from the right was met in a layout that knows of none: the document is laid out again with a RightLayout.
    bool NeedsRight() const { return (usedCids.fromRight != 0 || multiFace) && MetRight(); }
    RAYOMD_COLD bool MetRight() const {
        return rtl == nullptr && (usedCids.fromRight != 0 || std::any_of(std::begin(faceCids), std::end(faceCids),
            [](const std::unique_ptr<UsedCidSet>& set) { return set != nullptr && set->fromRight != 0; }));
    }
    const TtfFont* Guess() const { return guess; }
    RAYOMD_COLD bool ProbeGuess() {
        if (guess == nullptr) guess = GuessFallbackFont(font, probeSource);
        probing = guess != nullptr;
        return probing;
    }
    bool MathUsed() const { return math.Used(); }
    bool FormulasLaidOut() const { return math.LaidOut(); }
    const Internal::MathGlyphUse& MathGlyphs() const { return math.Glyphs(); }
    // PdfOptions::highlightCode off: every code block in one colour.
    void DisableHighlighting() { highlightCode = false; }
    const std::vector<HeadingMark>& Headings() const { return headings; }
    const std::vector<HeadingMark>& Ids() const { return ids; }
    const NoteMarks& Notes() const { return noteMarks; }
    double Margin() const { return margin; }
    double PageWidth() const { return pageW; }
    double PageHeight() const { return pageH; }
    // What content is fitted to a page by: pageH, or a long page's nominal height.
    double FitHeight() const { return fitH; }
    // Long pages: the bottom of each page's box, the last one's where the layout ends now;
    // nullptr on pages of a fixed size.
    const double* PageBottoms() { return pageBottoms != nullptr ? EndLongPages() : nullptr; }

private:
    template <typename RendererType>
    friend void RenderBlocks(RendererType&, const std::vector<Block>&);
    template <typename RendererType>
    friend void RenderBlockRange(RendererType&, const Block*, const Block*, const Block*, bool&);
    template <typename RendererType>
    friend struct SessionAccess;
    template <typename RendererType>
    friend void RenderMathTable(RendererType&, const Block&);
    template <typename RendererType>
    friend void RenderQuote(RendererType&, const Block&);
    template <typename RendererType>
    friend void ContinueQuotePanels(RendererType&, QuotePanel&);
    template <typename RendererType>
    friend double QuoteLead(RendererType&, const Block&);
    template <typename RendererType>
    friend double HeadingKeep(RendererType&, const Block&, const Block*, const Block*);
    template <typename RendererType>
    friend bool FitImage(RendererType&, const Internal::ImageSource&, const std::string&, double, int&, double&, double&);
    template <typename RendererType>
    friend bool ShowPdfPages(RendererType&, const Block&);
    template <typename RendererType>
    friend void ReserveItem(RendererType&, const Block&, double);
    template <typename RendererType>
    friend void NewPageInQuote(void*);
    template <typename RendererType>
    friend struct LeadRoom;
    template <typename RendererType>
    friend double MathTableRowHeight(RendererType&, const Internal::TableRows&, size_t, const std::vector<TableColumn>&);
    template <typename RendererType>
    friend std::vector<TableColumn> MeasureTableColumns(RendererType&, const Internal::TableRows&);
    template <typename RendererType, typename Char>
    friend void RenderLongCodeLine(RendererType&, std::basic_string_view<Char>, const uint8_t*, std::string_view, bool&,
        const CodeBlockText&, double, double, double);
    template <typename RendererType>
    friend void RenderFootnoteSection(RendererType&, const Internal::Footnotes&, const Internal::PageNotes*);
    template <typename RendererType>
    friend void RenderBook(RendererType&, ImageRegistry&, const BookSource&, BookParse&, bool, bool);
    template <typename RendererType>
    friend struct PageNoteLayout;
    template <typename RendererType>
    friend struct DeckLayout;
    friend class UnicodeSlideFonts;

    const TtfFont& font;
    int fontId = 0;
    ImageRegistry* images = nullptr;
    PdfStyle style = PdfStyle::Elegant;
    double margin = 62.0;       // the left edge of the text, nested blocks' further in, and its width
    double textW = 471.0;
    double bodySize = 11.5;
    double lineHeight = 15.5;
    double y = 0.0;
    double pageW = 595.0;
    double pageH = 842.0;
    double pageMargin = 0.0;    // the page's own margin, the top of its text and the height that has
    double pageTop = 0.0;
    double pageRoom = 0.0;
    int listDepth = 0;   // the list items the blocks being drawn are nested in
    // The page being rendered is the tail of `content`, so painting is a plain append.
    std::string& content;
    SizeMemo sizeMemo;              // the font size the text written last had
    std::vector<size_t> pageStarts;
    std::vector<std::vector<LinkRect>> pageLinks;
    RunLinkUrls runLinkUrls;        // the target of the last link a run drew (AddRunLink)
    std::vector<HeadingMark> headings;
    std::vector<SourceBlock>* sourceMap = nullptr;   // PdfOptions::sourceMap (SetSourceMap)
    std::vector<HeadingMark> ids;   // where the HTML ids (Block::Anchor) are, for "#id" links
    // The theme's colours, `quoteBar` that of the bar beside a plain quote.
    const std::string_view headingColor;
    const std::string_view linkColor;
    const std::string_view ruleColor;
    const std::string_view quoteBar;
    const DocumentColors& documentColors;   // the theme palette's, or the style's own
    const RunColors* textColors = &documentColors.body;   // of paragraphs: the document's, or a quote's
    QuotePanel* panel = nullptr;            // of the innermost quote being drawn (RenderQuote)

    // Notes where a heading's first line is drawn, for its outline entry and the links to it.
    // A line `firstLine` high that does not fit moves to the next page first, as drawing it
    // would; 0 notes the current place.
    void MarkHeading(int level, const std::string& text, double firstLine) {
        if (text.empty()) return;
        if (firstLine > 0.0) Ensure(firstLine);
        headings.push_back({ level, text, pageStarts.size() - 1, y });
        if (tags != nullptr) tags->MarkHeading();
    }
    // An HTML id: "#id" links go where the next block starts.
    RAYOMD_COLD void MarkAnchor(const std::string& id) {
        if (id.empty()) return;
        ids.push_back({ 0, id, pageStarts.size() - 1, y });
        if (tags != nullptr) tags->MarkId();
    }
    KeptCidSet keptCids;
    UsedCidSet& usedCids = keptCids.Get();
    MathPool math;
    const Internal::Footnotes* footnotes = nullptr;
    NoteMarks noteMarks;
    MathFallbackFont mathFallback{};
    // Highlighted code: whether to highlight it, the widest advance of an ASCII unit in `font` (0
    // until a block needs it), a block's text as the lexer reads it, the classes of that text, and
    // the runs of one colour of a line, kept from block to block.
    bool highlightCode = true;
    uint16_t codeWidest = 0;
    std::string codeText;
    std::wstring codeWide;           // the block's text as drawn
    std::vector<uint8_t> codeClasses;
    std::vector<CodeRun> codeRuns;
    // A heading's text as wide text (RenderHeading), kept from heading to heading.
    std::wstring headingText;
    // The table of contents' entries, and where each ended (RenderContents).
    const std::vector<Internal::ContentsEntry>* contents = nullptr;
    // The headings' numbers (SetNumbers), and the next of them to draw.
    const std::vector<Internal::HeadingNumber>* numbers = nullptr;
    size_t nextNumber = 0;
    std::vector<ContentsLine> contentsLines;
    // PDF/UA's structure tree, or none.
    Internal::StructTree* tags = nullptr;
    // What the paint calls and blocks test before anything else, 0 in most documents: a structure tree (`tags`), text that
    // runs from the right (`rtl`), and blocks laid out on the right side of the page (Turn).
    enum : uint8_t { kTaggedBit = 1, kRightBit = 2, kMirroredBit = 4 };
    uint8_t special = 0;
    RightLayout* rtl = nullptr;

    // A theme's faces by index bold | italic << 1 (SetFaces); [0] is `font`. With `multiFace`
    // false there are none: every style is drawn from `font`, bold twice and italic slanted, by
    // the code paths that do not look at faces.
    struct FaceChoice {
        uint8_t face;     // 0 .. 3, the font resources /F1, /F2, /F4 and /F5; 4, /F6, letters from the right that those lack
        bool fauxBold;    // drawn twice, a little apart
        bool skew;        // slanted
    };
    const TtfFont* faces[4] = {};
    bool multiFace = false;
    bool probing = false;          // ProbeFallback
    std::string_view probeSource;
    const TtfFont* guess = nullptr;
    bool wrapBold = false;        // WrapStyledInline measures every run bold: a table's header row
    std::unique_ptr<UsedCidSet> faceCids[3];

    // The face of a style: its own, else for bold italic the bold face slanted or the italic one
    // drawn bold, else `font` drawn bold or slanted as without faces.
    FaceChoice ChooseFace(bool bold, bool italic) const {
        const uint8_t wanted = (uint8_t)((bold ? 1 : 0) | (italic ? 2 : 0));
        if (wanted != 0 && faces[wanted] != nullptr) return { wanted, false, false };
        if (bold && italic) {
            if (faces[1] != nullptr) return { 1, false, true };
            if (faces[2] != nullptr) return { 2, true, false };
        }
        return { 0, bold, italic };
    }
    const TtfFont& FaceFont(uint8_t face) const {
        return face == 0 ? font : RightLayout::IsScript(face) ? *rtl->ScriptOf(face).font : *faces[face];
    }
    // The font text in a style is measured with: `font` without faces.
    const TtfFont& SpanFont(bool bold, bool italic) const { return multiFace ? FaceFont(ChooseFace(bold, italic).face) : font; }
    UsedCidSet& FaceCids(uint8_t face) {
        return face == 0 ? usedCids : RightLayout::IsScript(face) ? *rtl->ScriptOf(face).cids : *faceCids[face - 1];
    }
    // The number of the face a style is measured with, as RightText has it.
    uint8_t StyleFace(bool bold, bool italic) const { return multiFace ? ChooseFace(bold, italic).face : (uint8_t)0; }

    // ---- Text that runs from the right. Nothing of this runs in a document without any (`rtl` null).

    bool Mirrored() const { return (special & kMirroredBit) != 0; }
    // Whether blocks go to RenderAlignedHeading and the like, which put lines in their order.
    bool FromRight() const { return rtl != nullptr; }
    bool PageFromRight() const { return rtl != nullptr && rtl->fromRight; }
    // Blocks from here on stand on the right side with `mirrored`: they are laid out as on the left, in the column as the
    // page's mirror image has it, and what paints them mirrors its place. Letters and pictures stay as they are.
    RAYOMD_COLD void Turn(bool mirrored) {
        if (mirrored == Mirrored()) return;
        special ^= kMirroredBit;
        margin = pageW - margin - textW;
    }
    // Where on the page something `width` wide stands that was laid out at `x`.
    double PlaceOf(double x, double width) const { return Mirrored() ? pageW - x - width : x; }
    // An HTML alignment, which means a side of the page, where the block is laid out.
    uint8_t AlignOf(uint8_t align) const { return Mirrored() && (align & 1) != 0 ? (uint8_t)(4 - align) : align; }

    // The way of `text` where what is around it goes `around`.
    static bool RunsFromRight(std::string_view text, bool around) {
        const Internal::TextWay way = Internal::WayOf(text, around);
        return way == Internal::TextWay::None ? around : way == Internal::TextWay::Right;
    }
    // Text that is no block of its own goes its own way, on its side.
    RAYOMD_COLD void TurnFor(std::string_view text) {
        rtl->cells = false;
        rtl->textRight = RunsFromRight(text, rtl->ways.around);
        Turn(rtl->textRight);
    }
    // A block goes the way of its text, and stands on that side; the items of a list all on the list's. Code, tables,
    // pictures, formulas and rules are laid out where the page has them. `end` ends the blocks it is one of.
    RAYOMD_COLD void ChooseWay(const Block& block, const Block* end) {
        RightLayout::Ways& ways = rtl->ways;
        const Internal::TextWay way = Internal::WayOf(block, ways.around);
        const bool own = way == Internal::TextWay::None ? ways.around : way == Internal::TextWay::Right;
        const bool item = block.type == BlockType::Bullet || block.type == BlockType::Numbered;
        bool side = own;
        if (item) {
            if (!ways.list || ways.kind != block.type) {
                const Block* last = &block + 1;
                while (last != end && last->type == block.type) last++;
                const Internal::TextWay list = Internal::WayOfList(&block, last, ways.around);
                ways.listRight = list == Internal::TextWay::None ? ways.around : list == Internal::TextWay::Right;
            }
            ways.kind = block.type;
            side = ways.listRight;
        }
        ways.list = item;
        rtl->textRight = own;
        rtl->childrenRight = side;
        if (tags != nullptr) tags->SetWay(own == rtl->fromRight ? 0 : own ? 2 : 1);
        rtl->cells = block.type == BlockType::Table;
        switch (block.type) {
        case BlockType::Contents:
            side = rtl->textRight = rtl->fromRight;
            break;
        case BlockType::Code:
        case BlockType::MathBlock:
        case BlockType::Table:
        case BlockType::Image:
        case BlockType::Rule:
        case BlockType::PageBreak:
        case BlockType::Anchor:
            side = false;
            break;
        default:
            break;
        }
        Turn(side);
    }
    // The footnotes stand on the side of the document, each going its own way.
    void TurnForNotes() {
        if (rtl != nullptr) Turn(rtl->fromRight);
    }
    void TurnForNote(const Block& note) {
        if (rtl == nullptr) return;
        rtl->ways = RightLayout::Ways{ rtl->fromRight };
        ChooseWay(note, &note + 1);
    }
    void TurnBack() {
        if (rtl != nullptr) Turn(false);
    }
    // Page footnotes, set while a paragraph or a table goes on: the way of either set aside for the other's.
    RAYOMD_COLD void SwapWays() {
        const bool mirrored = std::exchange(rtl->foot.mirrored, Mirrored());
        special = (uint8_t)(mirrored ? special | kMirroredBit : special & ~kMirroredBit);
        rtl->foot.textRight = std::exchange(rtl->textRight, rtl->foot.textRight);
        std::swap(rtl->foot.cells, rtl->cells);
        std::swap(rtl->foot.ways, rtl->ways);
    }
    // Around the blocks of a quote, an item, a note or the document.
    RAYOMD_COLD void EnterBlocks() {
        if (tags != nullptr) tags->EnterBlocks();
        if (rtl == nullptr) return;
        rtl->ways.mirrored = Mirrored();
        rtl->ways.textRight = rtl->textRight;
        rtl->outer.push_back(rtl->ways);
        rtl->ways = RightLayout::Ways{ rtl->childrenRight };
    }
    RAYOMD_COLD void LeaveBlocks() {
        if (tags != nullptr) tags->LeaveBlocks();
        if (rtl == nullptr) return;
        rtl->ways = rtl->outer.back();
        rtl->outer.pop_back();
        rtl->textRight = rtl->ways.textRight;
        rtl->cells = false;
        Turn(rtl->ways.mirrored);
    }

    // Text the standard math fonts cannot show (\text{...} in another script) is
    // measured and painted with the embedded document font, at the text size the
    // formula stands in (the module works at kMathSizeFactor times that size).
    static double MeasureMathFallback(void* context, std::string_view utf8, double size) {
        const Renderer* self = static_cast<const Renderer*>(context);
        return TextWidth(self->font, self->ShownText(utf8), size / kMathSizeFactor);
    }

    static void EmitMathFallback(void* context, std::string& content, std::string_view utf8, double x,
        double baseline, double size, std::string_view rgb) {
        Renderer* self = static_cast<Renderer*>(context);
        content += "q ";
        content += rgb;
        content += " rg BT /F1 ";
        AppendF(content, size / kMathSizeFactor);
        content += " Tf 1 0 0 1 ";
        AppendF(content, x);
        content += " ";
        AppendF(content, baseline);
        content += " Tm ";
        const std::wstring shown = self->ShownText(utf8);
        if (self->rtl == nullptr) content += CidText(self->font, shown, self->usedCids);
        else AppendRightCodes(content, shown, *self->rtl, 0, self->font, self->usedCids, size / kMathSizeFactor);
        content += " Tj ET Q\n";
    }

    double MaxMathHeight() const {
        return (fitH - pageMargin * 2.0) * 0.5;
    }

    // A list item: its text, and under it its other blocks, from one edge; its bullet, number or
    // checkbox before that, drawn with the text's first line (DrawItemMarker).
    void RenderItem(const Block& block) {
        double edge = (listDepth == 0 ? kItemIndent : kNestedItemIndent) + block.level * 18.0 + bodySize * 0.75;
        // Numbers end at the edge, longer ones further left, but not far out of the column.
        if (block.type == BlockType::Numbered && block.number > 99) edge = std::max(edge, ItemNumberWidth(block) - 8.0);
        if (block.text.empty()) ReserveItem(*this, block, edge);
        RenderParagraph(block.text, margin + edge, textW - edge, &block);
        y -= 2.0;
        if (!block.children.empty()) RenderIndentedBlocks(block.children, edge);
    }

    // What stands before an item's first line, whose text starts at x and whose top is y: a task's
    // checkbox, a bullet by nesting depth, or its number.
    void DrawItemMarker(const Block& item, double x) {
        if (item.task == 0 && item.type == BlockType::Bullet) {
            const int depth = listDepth + item.level;
            double left = x - bodySize * 0.75;
            if (special != 0) left = SpecialBullet(left, depth);
            AppendBulletMarker(content, left, y - bodySize, bodySize, depth, documentColors.bullet);
        } else {
            DrawNumberOrCheckbox(item, x);
        }
    }
    // The label of a bullet at `left`, and where its shape begins: its middle is 0.22 em further (MakeBulletMarker).
    RAYOMD_COLD double SpecialBullet(double left, int depth) {
        if (tags != nullptr) tags->LabelContent(depth == 0 ? u"\u2022" : depth == 1 ? u"\u25E6" : u"\u25AA");
        return PlaceOf(left, bodySize * 0.44);
    }
    RAYOMD_COLD void DrawNumberOrCheckbox(const Block& item, double x) {
        if (item.task != 0) {
            const double side = bodySize * 0.7;
            if (tags != nullptr) tags->LabelContent(item.task == 2 ? u"\u2611" : u"\u2610");
            AppendCheckbox(content, PlaceOf(x - side - 5.0, side), y - bodySize - 0.4, side, item.task == 2);
            return;
        }
        std::wstring number = ItemNumber(item);
        if (Mirrored()) {
            // " .1", which begins where the item's text ends: with the blank a reader of the PDF finds the text apart.
            number.pop_back();
            number = std::wstring(L" .") + number;
            if (tags != nullptr) tags->Label(number.size());
            PaintText(x - TextWidth(font, number, bodySize), y - bodySize, bodySize, number, textColors->text);
            return;
        }
        if (tags != nullptr) tags->Label(number.size());
        PaintText(x - TextWidth(font, number + L' ', bodySize), y - bodySize, bodySize, number, textColors->text);
    }
    static std::wstring ItemNumber(const Block& item) {
        const std::string number = std::to_string(item.number) + '.';
        return std::wstring(number.begin(), number.end());
    }
    RAYOMD_COLD double ItemNumberWidth(const Block& item) const { return TextWidth(font, ItemNumber(item) + L' ', bodySize); }

    // Nested blocks stand further in: by `left`, a quote's also by `right` at the other side.
    // Indent returns where the text was, for RestoreColumn.
    struct TextColumn {
        double left;
        double width;
    };
    TextColumn Indent(double left, double right = 0.0) {
        const TextColumn column{ margin, textW };
        margin += left;
        textW -= left + right;
        return column;
    }
    void RestoreColumn(const TextColumn& column) {
        margin = column.left;
        textW = column.width;
    }

    // Blocks nested in a list item: one list level deeper.
    void RenderIndentedBlocks(const std::vector<Block>& blocks, double inset) {
        const TextColumn column = Indent(inset);
        listDepth++;
        RenderBlocks(*this, blocks);
        listDepth--;
        RestoreColumn(column);
    }

    struct StyledSpan {
        std::wstring text;
        SharedUrl url;
        bool bold = false;
        bool italic = false;
        bool strike = false;
        bool code = false;
        uint8_t decor = 0;  // Internal::kDecor* bits: HTML's underline and mark
        bool fromRight = false;   // RightText::Part's, as `first`
        int math = -1;   // index into `math` when the span is a formula; text is empty then
        uint32_t first = 0;
    };

    // A word of formula-bearing text: a view into the text of its span, which outlives it, and
    // the span for its style and link; a formula has none.
    struct StyledWord {
        std::wstring_view text;
        const StyledSpan* span = nullptr;
        int math = -1;
    };

    // Shapes the pieces of `spans` (RightText), formulas and the like as boxes; `bold` text is all in the bold face.
    RAYOMD_COLD void ShapeSpans(std::vector<StyledSpan>& spans, bool fromRight, bool bold) {
        Internal::RightText& text = rtl->text;
        text.Begin(fromRight);
        const SharedUrl* link = nullptr;
        for (const StyledSpan& span : spans) {
            if (span.math >= 0) {
                text.AddBox(math.CharacterOf(span.math));
                link = nullptr;
                continue;
            }
            uint8_t kind = span.code ? (uint8_t)Internal::RightText::kCode : (uint8_t)0;
            if (!span.url.empty()) kind = (uint8_t)(kind | (link != nullptr && *link == span.url ? (uint8_t)Internal::RightText::kGoesOn : (uint8_t)Internal::RightText::kLink));
            link = span.url.empty() ? nullptr : &span.url;
            text.Add(span.text, StyleFace(bold || span.bold, span.italic), kind);
        }
        text.Resolve();
        for (size_t index = 0; index < spans.size(); index++) {
            if (spans[index].math < 0) spans[index].text = text.Codes(index);
        }
    }
    // The lines that ShapeSpans' spans were broken into, in the order they are painted.
    RAYOMD_COLD void OrderSpans(std::vector<std::vector<StyledSpan>>& lines) {
        Internal::RightText& text = rtl->text;
        std::vector<StyledSpan> ordered;
        for (std::vector<StyledSpan>& line : lines) {
            for (size_t index = 0; index < line.size(); index++) {
                const StyledSpan& span = line[index];
                if (span.math >= 0) text.PutBox((uint32_t)index);
                else text.Put(span.text, (uint32_t)index, span.code || !span.url.empty() || span.decor != 0);
            }
            ordered.clear();
            for (const Internal::RightText::Part& part : text.EndLine(Mirrored(), tags != nullptr)) {
                const StyledSpan& span = line[part.tag];
                ordered.emplace_back();
                StyledSpan& piece = ordered.back();
                piece.math = span.math;
                piece.fromRight = part.fromRight;
                piece.first = part.first;
                piece.bold = span.bold;
                piece.italic = span.italic;
                if (span.math >= 0) continue;
                piece.text = text.Shown(part);
                if (part.blank) continue;
                piece.url = span.url;
                piece.strike = span.strike;
                piece.code = span.code;
                piece.decor = span.decor;
            }
            line.swap(ordered);
        }
    }
    // WrapText of text in one style, each line as it is seen from the left.
    RAYOMD_COLD std::vector<std::wstring> WrapRightLines(std::wstring_view plain, double width, double size, bool bold, bool fromRight) {
        Internal::RightText& text = rtl->text;
        text.Begin(fromRight);
        text.Add(plain, StyleFace(bold, false));
        text.Resolve();
        std::vector<std::wstring> lines = WrapText(SpanFont(bold, false), text.Codes(0), width, size);
        for (std::wstring& line : lines) {
            text.Put(line, 0);
            line.clear();
            for (const Internal::RightText::Part& part : text.EndLine(false)) line += text.Shown(part);
        }
        return lines;
    }
    // WrapText in the document's font, or its bold face; each line as it is seen.
    std::vector<std::wstring> WrapLines(std::wstring_view text, double width, double size, bool bold) {
        if (rtl != nullptr) return WrapRightLines(text, width, size, bold, rtl->textRight);
        return WrapText(SpanFont(bold, false), text, width, size);
    }
    // The pitch of lines of `size` that are `pitch` apart: more where the letters of the paragraph shaped last, as with
    // vowel signs, or in Nastaliq, are higher than that and a tenth of an em.
    double RightPitch(double pitch, double size) const {
        return std::max(pitch, std::min(rtl->text.Height() * 0.001 + 0.1, 4.0) * size);
    }
    // How far these letters rise over the first line's place, whose baseline is `size` under its top.
    double RightRise(double size) const { return std::clamp(rtl->text.Top() * 0.001 - 1.2, 0.0, 2.0) * size; }
    // RightPitch, with the first line moved down by that.
    double RightLines(double pitch, double size) {
        y -= RightRise(size);
        return RightPitch(pitch, size);
    }
    // What a line of a table's row takes over its usual pitch: the most of the cells laid out since the last call.
    RAYOMD_COLD MathLineExtent TakeRightRow() {
        const RightLayout::Row row = std::exchange(rtl->row, {});
        return { row.above, row.below };
    }
    RAYOMD_COLD void NoteRightCell() {
        const double above = RightRise(kCellSize);
        rtl->row.above = std::max(rtl->row.above, above);
        rtl->row.below = std::max(rtl->row.below, RightPitch(kCellLine, kCellSize) - kCellLine - above);
    }
    // A short text on a line of its own, as it is seen: `utf8` in the document's font.
    std::wstring ShownText(std::string_view utf8) const {
        std::wstring wide = Utf8ToWide(utf8);
        return rtl != nullptr ? rtl->text.Line(wide, 0, Internal::Bidi::kAuto) : wide;
    }

    void PushSpan(std::vector<StyledSpan>& spans, std::string_view text, bool bold, bool italic, bool strike,
        SharedUrl&& url, bool code, uint8_t decor = 0) {
        if (text.empty()) return;
        std::wstring wide = Utf8ToWide(text);
        if (!spans.empty() && spans.back().bold == bold && spans.back().italic == italic &&
            spans.back().strike == strike && spans.back().url == url && spans.back().code == code &&
            spans.back().decor == decor && spans.back().math == kNoFormula) {
            spans.back().text += wide;
        } else {
            spans.emplace_back();
            StyledSpan& span = spans.back();
            span.text = std::move(wide);
            span.url = std::move(url);
            span.bold = bold;
            span.italic = italic;
            span.strike = strike;
            span.code = code;
            span.decor = decor;
        }
    }

    // A formula becomes one span that refers to the pool. A formula that is empty
    // or cannot fit the line is shown as its TeX source in code style instead.
    RAYOMD_MATH_COLD void PushMathSpan(std::vector<StyledSpan>& spans, const Internal::InlineSpan& span, double size,
        double width, bool bold) {
        if (Internal::IsScript(span.math)) {
            PushScriptSpan(spans, span, size);
            return;
        }
        const int note = FootnoteNumber(footnotes, span);
        if (note != 0 || span.math == Internal::InlineMath::Note) {
            PushNoteSpan(spans, note, span.text, size);
            return;
        }
        int index = math.Add(span.text, size, span.math == Internal::InlineMath::Display, bold, width,
            MaxMathHeight(), &mathFallback);
        // The mark of an emoji is no formula: nothing was parsed.
        if (tags != nullptr && (span.text.empty() || span.text[0] != Internal::kEmojiMark)) {
            tags->KeepFormula(index, span.text, span.math == Internal::InlineMath::Display, MathFormula::LastParse());
        }
        StyledSpan& added = MathAppend(spans);
        if (index < 0) {
            added.text = Utf8ToWide(MathSourceText(span));
            added.code = true;
            math.MarkSourceShown();
            return;
        }
        added.math = index;
        if (t_emoji != nullptr) added.url = span.url;       // that of a link around an emoji
    }

    // A footnote reference as one box in the pool; one to a note the document lost, as written.
    RAYOMD_MATH_COLD void PushNoteSpan(std::vector<StyledSpan>& spans, int note, const std::string& label, double size) {
        if (note == 0) {
            MathAppend(spans).text = Utf8ToWide("[^" + label + "]");
            return;
        }
        const std::string number = std::to_string(note);
        const double width = TextWidth(font, std::wstring(number.begin(), number.end()), size * kNoteSizeFactor);
        MathAppend(spans).math = math.AddNote(note, width, size);
    }

    // <sup> or <sub>: its text as one box in the pool, at the size of a note's number.
    RAYOMD_MATH_COLD void PushScriptSpan(std::vector<StyledSpan>& spans, const Internal::InlineSpan& span, double size) {
        const double width = TextWidth(font, ShownText(span.text), size * kNoteSizeFactor);
        MathAppend(spans).math = math.AddScript(span.text, width, size, span.math == Internal::InlineMath::Sub);
    }

    // A script: its text in the body colour, raised as a note's number or lowered, no link.
    RAYOMD_MATH_COLD double PaintScript(int index, double x, double baseline, std::string_view color) {
        const double size = math.NoteSize(index);
        const double shift = math.Script(index) == 2 ? -size * kScriptDropFactor : size * kNoteRiseFactor;
        if (tags != nullptr) tags->LinkRun({});
        PaintText(x, baseline + shift, size * kNoteSizeFactor, ShownText(math.ScriptText(index)), color);
        return math.Width(index);
    }

    // A footnote reference: its number raised, in the link colour, linking to the note ("#^N").
    // The first reference of a note is where the note's number links back to ("#^rN").
    RAYOMD_MATH_COLD double PaintNote(int index, double x, double baseline) {
        const int note = math.Note(index);
        const double size = math.NoteSize(index);
        const double raised = baseline + size * kNoteRiseFactor;
        const double width = math.Width(index);
        const std::string number = std::to_string(note);
        int reference = -1;
        if (tags != nullptr && !tags->Artifacts()) {   // not in a table's header drawn again
            tags->LinkRun({});
            reference = tags->Begin(Internal::StructType::Reference);
            tags->Begin(Internal::StructType::Link);
        }
        PaintText(x, raised, size * kNoteSizeFactor, std::wstring(number.begin(), number.end()), linkColor);
        AddLink(x, raised, width, size * kNoteSizeFactor, SharedUrl("#^" + number));
        if (pageNotes == nullptr) noteMarks.MarkReference(note, pageStarts.size() - 1, baseline + size);
        else NoteReferenced(*pageNotes, noteMarks, note, pageStarts.size() - 1, baseline + size);
        if (reference >= 0) {
            tags->End(reference);
            const std::vector<NoteMarks::Point>& marked = noteMarks.references;
            tags->MarkReference(reference, note, marked.size() >= (size_t)note && marked[(size_t)note - 1].top != NoteMarks::kUnplaced);
        }
        return width;
    }

    std::vector<StyledSpan> ParseInlineStyled(const std::string& input, double size, double width) {
        std::vector<StyledSpan> spans;
        std::vector<Internal::InlineSpan> inlineSpans = Internal::ParseInlineSpans(input);
        spans.reserve(inlineSpans.size());
        for (Internal::InlineSpan& span : inlineSpans) {
            if (span.math != Internal::InlineMath::None) {
                PushMathSpan(spans, span, size, width, false);
                continue;
            }
            if (span.lineBreak && t_emoji != nullptr) {
                MathAppend(spans).math = kLineBreak;
                continue;
            }
            PushSpan(spans, span.text, span.bold, span.italic, span.strike, std::move(span.url), span.code, span.decor);
        }
        return spans;
    }

    // Heading and table-cell text (Block::hasMath): plain text with formulas between
    // kMathTextOpen and kMathTextClose. No Markdown is interpreted here.
    RAYOMD_MATH_COLD std::vector<StyledSpan> MathTextSpans(const std::string& text, double size, double width, bool bold) {
        std::vector<StyledSpan> spans;
        Internal::ForEachMathTextSegment(text, [&](std::string_view segment, bool isMath) {
            if (!isMath) {
                if (!segment.empty()) {
                    StyledSpan& added = MathAppend(spans);
                    added.text = Utf8ToWide(segment);
                    added.bold = bold && multiFace;   // measured and painted in the theme's bold face
                }
                return;
            }
            Internal::InlineSpan span;
            span.text.assign(segment.data(), segment.size());
            span.math = Internal::InlineMath::Inline;
            PushMathSpan(spans, span, size, width, bold);
        });
        return spans;
    }

    // Word list of formula-bearing text: the words WrapStyled walks, plus one word
    // per formula.
    RAYOMD_MATH_COLD std::vector<StyledWord> SplitMathWords(const std::vector<StyledSpan>& spans) {
        std::vector<StyledWord> words;
        for (const StyledSpan& span : spans) {
            if (span.math != kNoFormula) {
                StyledWord& box = MathAppend(words);
                box.math = span.math;
                box.span = &span;
                continue;
            }
            const std::wstring_view text = span.text;
            const size_t length = text.size();
            for (size_t start = 0; start < length;) {
                while (start < length && IsWideSpace(text[start])) start++;
                size_t end = start;
                while (end < length && !IsWideSpace(text[end])) end++;
                if (end > start) {
                    StyledWord& word = MathAppend(words);
                    word.text = text.substr(start, end - start);
                    word.span = &span;
                }
                start = end;
            }
        }
        return words;
    }

    // Appends one word to the line being filled, with a leading space when `spaced`. It is
    // merged into the previous span when the style is the same.
    void AppendStyledWord(std::vector<StyledSpan>& line, std::wstring_view word, bool spaced, bool bold, bool italic,
        bool strike, const SharedUrl& url, bool code, uint8_t decor = 0) {
        if (!line.empty()) {
            StyledSpan& last = line.back();
            if (last.bold == bold && last.italic == italic && last.strike == strike && last.url == url &&
                last.code == code && last.decor == decor) {
                if (spaced) last.text.push_back(L' ');
                last.text.append(word.data(), word.size());
                return;
            }
        }
        line.emplace_back();
        StyledSpan& span = line.back();
        span.text.reserve(word.size() + 1);
        if (spaced) span.text.push_back(L' ');
        span.text.append(word.data(), word.size());
        span.url = url;
        span.bold = bold;
        span.italic = italic;
        span.strike = strike;
        span.code = code;
        span.decor = decor;
    }

    // Whether the words from `first` on that touch have Chinese, Japanese or Korean text: with emoji in it that fills its lines
    // as it does without, where it is one word.
    RAYOMD_COLD static bool HasIdeographs(const std::vector<StyledWord>& words, const std::vector<unsigned char>& joins, size_t first) {
        for (size_t next = first; next < words.size() && (next == first || joins[next] != 0); next++) {
            for (const wchar_t ch : words[next].text) {
                if (ch >= 0x2E80 && (ch <= 0x9FFF || (ch >= 0xAC00 && ch <= 0xFAFF))) return true;
            }
        }
        return false;
    }

    // Line filling for text that contains at least one formula. Same greedy rule as
    // WrapStyledRuns: words that touch in the source (joins) stay together without a space,
    // a formula is one unbreakable word, and a $$...$$ formula gets a line of its own.
    RAYOMD_MATH_COLD std::vector<std::vector<StyledSpan>> WrapMathWords(const std::vector<StyledWord>& words,
        const std::vector<unsigned char>& joins, double width, double size) {
        std::vector<std::vector<StyledSpan>> lines;
        std::vector<StyledSpan> line;
        double lineWidth = 0.0;
        double spaceWidth = TextWidth(font, L" ", size);
        std::vector<double> widths(words.size());
        for (size_t index = 0; index < words.size(); index++) {
            const StyledWord& word = words[index];
            widths[index] = word.math >= 0 ? math.Width(word.math) : TextWidth(SpanFont(word.span->bold, word.span->italic), word.text, size);
        }
        const SharedUrl noUrl;
        // Appends text to the line, after a space when `spaced`: merged into the previous span
        // when the style is the same (never into a formula), as AppendStyledWord does for plain
        // text. Unstyled text (a space before a formula or a struck word) has no link or style.
        auto appendText = [&](std::wstring_view text, bool spaced, const StyledWord& word, bool styled) {
            const SharedUrl& url = styled ? word.span->url : noUrl;
            const bool bold = styled && word.span->bold;
            const bool italic = styled && word.span->italic;
            const bool strike = styled && word.span->strike;
            const bool code = styled && word.span->code;
            const uint8_t decor = styled ? word.span->decor : 0;
            if (!line.empty()) {
                StyledSpan& last = line.back();
                if (last.math < 0 && last.bold == bold && last.italic == italic && last.strike == strike &&
                    last.code == code && last.decor == decor && last.url == url) {
                    if (spaced) last.text.push_back(L' ');
                    last.text.append(text.data(), text.size());
                    return;
                }
            }
            StyledSpan& added = MathAppend(line);
            added.text.reserve(text.size() + (spaced ? 1 : 0));
            if (spaced) added.text.push_back(L' ');
            added.text.append(text.data(), text.size());
            added.url = url;
            added.bold = bold;
            added.italic = italic;
            added.strike = strike;
            added.code = code;
            added.decor = decor;
        };
        auto flush = [&]() {
            if (!line.empty()) MathAppend(lines).swap(line);
            line.clear();
            lineWidth = 0.0;
        };

        enum : int { kFits, kOverflows, kFills } group = kFits;     // the words that touch, and a line (HasIdeographs)
        for (size_t index = 0; index < words.size(); index++) {
            const StyledWord& word = words[index];
            // The space before a word joins its span, in its face; a formula's or struck word's is unstyled.
            const double wordSpace = multiFace && word.math < 0 && !word.span->strike
                ? TextWidth(SpanFont(word.span->bold, word.span->italic), L" ", size) : spaceWidth;
            if (word.math != kNoFormula) {
                if (word.math == kLineBreak) {
                    // The line ends here, and one more after it leaves an empty line.
                    if (!line.empty()) flush();
                    else if (!lines.empty() && words[index - 1].math == kLineBreak) MathAppend(lines);
                    continue;
                }
                if (math.IsDisplay(word.math)) {
                    flush();
                    MathAppend(MathAppend(lines)).math = word.math;
                    continue;
                }
            }
            const bool joined = joins[index] != 0;
            bool needsSpace = !line.empty() && !joined;
            if (!joined) {
                double groupWidth = widths[index];
                for (size_t next = index + 1; next < words.size() && joins[next] != 0 &&
                    !(words[next].math >= 0 && math.IsDisplay(words[next].math)); next++) {
                    groupWidth += widths[next];
                }
                if (!line.empty() && lineWidth + groupWidth + (needsSpace ? wordSpace : 0.0) > width) {
                    flush();
                    needsSpace = false;
                }
                group = !(lineWidth + groupWidth + (needsSpace ? wordSpace : 0.0) > width) ? kFits
                    : groupWidth > width && t_emoji != nullptr && HasIdeographs(words, joins, index) ? kFills : kOverflows;
            } else if (group != kFits && !line.empty() && lineWidth + widths[index] > width && !(group == kFills && word.math < 0)) {
                // Words that touch but are wider than a line together break where they touch.
                flush();
            }
            if (word.math >= 0) {
                if (needsSpace) {
                    appendText(L" ", false, word, false);
                    lineWidth += spaceWidth;
                }
                MathAppend(line).math = word.math;
                if (t_emoji != nullptr) LinkBox(line, word.span->url);
                lineWidth += widths[index];
                continue;
            }
            if (widths[index] > width || (group == kFills && lineWidth + widths[index] > width)) {
                // A word wider than the line is split by character, as PushWrappedWord does.
                if (group != kFills) flush();
                std::wstring part;
                double partWidth = lineWidth;
                const double scale = size * 0.001;
                for (wchar_t ch : word.text) {
                    double chWidth = CodepointWidth(SpanFont(word.span->bold, word.span->italic), (uint16_t)ch, scale);
                    if (partWidth > 0.0 && partWidth + chWidth > width) {
                        if (!part.empty()) appendText(part, false, word, true);
                        flush();
                        part.clear();
                        partWidth = 0.0;
                    }
                    part.push_back(ch);
                    partWidth += chWidth;
                }
                appendText(part, false, word, true);
                lineWidth = partWidth;
                continue;
            }
            double wordWidth = widths[index];
            bool spaced = false;
            if (needsSpace) {
                if (word.span->strike) {
                    appendText(L" ", false, word, false);
                    lineWidth += spaceWidth;
                } else {
                    spaced = true;
                    wordWidth += wordSpace;
                }
            }
            appendText(word.text, spaced, word, true);
            lineWidth += wordWidth;
        }

        flush();
        if (lines.empty()) MathAppend(lines);
        return lines;
    }

    // Wraps heading or table-cell text that carries formulas (Block::hasMath).
    // With `markdown` it is inline Markdown.
    RAYOMD_MATH_COLD std::vector<std::vector<StyledSpan>> WrapMathText(const std::string& text, double width, double size, bool bold,
        bool markdown = false) {
        std::vector<StyledSpan> spans = markdown ? ParseInlineStyled(text, size, width) : MathTextSpans(text, size, width, bold);
        if (markdown && bold && multiFace) {
            for (StyledSpan& span : spans) span.bold = true;
        }
        if (rtl != nullptr) ShapeSpans(spans, rtl->textRight, false);
        std::vector<StyledWord> words = SplitMathWords(spans);
        std::vector<std::vector<StyledSpan>> lines = WrapMathWords(words, MarkWordJoins(spans, words.size()), width, size);
        if (rtl != nullptr) OrderSpans(lines);
        return lines;
    }

    using MathCell = MathTableCell<StyledSpan, WideLines>;
    std::vector<MathCell> mathTableCells;   // RenderMathTable's cells, by column

    // A table cell inside a table with formulas. A cell without a formula wraps
    // exactly as RenderTable wraps it. Not cold: it runs for every cell of such a table.
    RAYOMD_SHARED void WrapMathCell(std::string_view cell, double width, double size, bool bold, MathCell& out) {
        out.formula = memchr(cell.data(), Internal::kMathTextOpen, cell.size()) != nullptr || out.markdown;
        if (rtl != nullptr) {
            WrapRightCell(cell, width, size, bold, out);
            return;
        }
        if (out.formula) {
            out.formulaLines = WrapMathText(std::string(cell), width, size, bold, out.markdown);
            return;
        }
        WideLines& plain = out.plain;
        plain.wide.resize(cell.size());
        plain.wide.resize((size_t)(WriteUtf8Wide(&plain.wide[0], cell) - plain.wide.data()));
        plain.text.clear();
        plain.ends.clear();
        WrapWideWords(SpanFont(bold, false), plain.wide, width, size, [&](std::wstring_view line) {
            plain.text.append(line.data(), line.size());
            MathAppend(plain.ends) = static_cast<uint32_t>(plain.text.size());
        });
    }

    // The same in a document with text from the right, where a cell goes its own way.
    RAYOMD_COLD void WrapRightCell(std::string_view cell, double width, double size, bool bold, MathCell& out) {
        const bool table = rtl->textRight;
        out.fromRight = RunsFromRight(cell, table);
        if (out.formula) {
            rtl->textRight = out.fromRight;
            out.formulaLines = WrapMathText(std::string(cell), width, size, bold, out.markdown);
            rtl->textRight = table;
            NoteRightCell();
            out.letters = TakeRightRow();
            return;
        }
        out.plain.text.clear();
        out.plain.ends.clear();
        for (const std::wstring& line : WrapRightLines(Utf8ToWide(cell), width, size, bold, out.fromRight)) {
            out.plain.text += line;
            out.plain.ends.push_back(static_cast<uint32_t>(out.plain.text.size()));
        }
        NoteRightCell();
        out.letters = TakeRightRow();
    }

    bool HasRight() const { return rtl != nullptr; }
    // What a cell's line takes over the usual pitch: for a formula, and for letters from the right that need it.
    RAYOMD_NOINLINE MathLineExtent MathCellExtent(const MathCell& cell, size_t i) const {
        MathLineExtent extent = cell.formula ? MeasureMathLine(math, cell.formulaLines[i], kCellSize, kCellLine) : MathLineExtent{};
        if (rtl == nullptr) return extent;
        return { std::max(extent.above, cell.letters.above), std::max(extent.below, cell.letters.below) };
    }

    double MathCellLineWidth(const MathCell& cell, size_t i, double size, bool bold) const {
        if (cell.formula) return MathLineWidth(cell.formulaLines[i], size, bold);
        return TextWidth(SpanFont(bold, false), cell.plain.Line(i), size);
    }

    RAYOMD_MATH_COLD void PaintMathCellLine(const MathCell& cell, size_t i, double x, double baseline, double size,
        std::string_view color, bool bold) {
        if (cell.formula) PaintBoxedCellLine(cell, i, x, baseline, size, color, bold);
        else PaintSpanText(x, baseline, size, cell.plain.Line(i), color, bold, false, false);
    }
    RAYOMD_COLD void PaintBoxedCellLine(const MathCell& cell, size_t i, double x, double baseline, double size, std::string_view color, bool bold) {
        if (cell.markdown) PaintMarkdownLine(cell.formulaLines[i], x, baseline + size, baseline, size, kCellLine, color, bold);
        else PaintMathTextLine(cell.formulaLines[i], x, baseline, size, color, bold);
    }

    double MathLineWidth(const std::vector<StyledSpan>& line, double size, bool bold) const {
        double width = 0.0;
        for (const StyledSpan& span : line) {
            width += span.math >= 0 ? math.Width(span.math) : TextWidth(SpanFont(bold || span.bold, span.italic), span.text, size);
        }
        return width;
    }

    // Paints a line of inline Markdown with formulas or emoji, of a paragraph or a cell, from x: its text of `size` in
    // `textColor` or what its style has, all of it `bold` in a header cell. Its box begins at `top` and is `lh` high.
    RAYOMD_MATH_COLD void PaintMarkdownLine(const std::vector<StyledSpan>& line, double x, double top, double baseline, double size, double lh,
        std::string_view textColor, bool bold) {
        for (const StyledSpan& span : line) {
            if (span.math >= 0) {
                x += math.Script(span.math) != 0 ? PaintScript(span.math, x, baseline, textColor)
                    : math.Note(span.math) != 0 ? PaintNote(span.math, x, baseline)
                    : EmitFormula(span, x, baseline, size, textColor);
                continue;
            }
            TagLinkRun(span.url);
            const double width = TextWidth(SpanFont(bold || span.bold, span.italic), span.text, size);
            if (span.code) CodeBackground(x, top, width, lh, span.text, size, textColors->codeFill);
            const std::string_view color = span.url.empty() ? (span.code ? textColors->code : textColor) : linkColor;
            if (span.decor & Internal::kDecorMark) PaintDecor(x, baseline, width, size, span.text, true, color);
            PaintSpanText(x, baseline, size, span.text, color, bold || span.bold, span.italic, span.strike);
            if (span.decor & Internal::kDecorUnderline) PaintDecor(x, baseline, width, size, span.text, false, color);
            AddLink(x, baseline, width, size, span.url);
            x += width;
        }
    }

    // An emoji, which is text: a link may be around it, and a tagged PDF has it in the element of its paragraph.
    RAYOMD_COLD double PaintEmoji(const StyledSpan& span, double x, double baseline, double size) {
        const double width = math.Width(span.math);
        if (span.url.empty() && tags != nullptr) tags->EndLinkRun();
        else TagLinkRun(span.url);
        if (tags != nullptr) tags->Content(Utf8ToWide(t_emoji->Glyphs()[(size_t)math.PictureOf(span.math)].text));
        AddLink(x, baseline, width, size, span.url);
        return math.Emit(span.math, content, PlaceOf(x, width), baseline, {});
    }

    // A formula of a line of text of `size`, laid out at `x`; tagged, a Formula with its words and its MathML. Or an emoji.
    RAYOMD_MATH_COLD double EmitFormula(const StyledSpan& span, double x, double baseline, double size, std::string_view color) {
        if (math.PictureOf(span.math) >= 0) return PaintEmoji(span, x, baseline, size);
        int tagged = -1;
        if (tags != nullptr) {
            tagged = tags->BeginFormula(span.math);
            tags->Content();
        }
        const double width = math.Emit(span.math, content, PlaceOf(x, math.Width(span.math)), baseline, color);
        TagEnd(tagged);
        return width;
    }

    // Paints a line of plain text and formulas in one colour (headings, table cells).
    RAYOMD_MATH_COLD void PaintMathTextLine(const std::vector<StyledSpan>& line, double x, double baseline, double size,
        std::string_view color, bool bold) {
        double cursor = x;
        for (const StyledSpan& span : line) {
            if (span.math >= 0) {
                cursor += math.Note(span.math) != 0 ? PaintNote(span.math, cursor, baseline)
                    : EmitFormula(span, cursor, baseline, size, color);
                continue;
            }
            PaintSpanText(cursor, baseline, size, span.text, color, bold || span.bold, span.italic, false);
            cursor += TextWidth(SpanFont(bold || span.bold, span.italic), span.text, size);
        }
    }

    void TableFill(double x, double top, double w, double h) { DrawRect(x, top, w, h, documentColors.tableFill); }
    // A table cell's border, an artifact when tagged.
    RAYOMD_HOT_INLINE void TableStroke(const TableColumn& column, const CellBorderText& row) {
        if (tags != nullptr) tags->Artifact();
        AppendCellBorder(content, column, row);
    }
    std::string_view TableTextColor(bool header) const { return header ? documentColors.headerCell.text : documentColors.cell.text; }

    // One piece of a wrapped line: text[begin, end) of the paragraph's run buffer in one style.
    struct StyledRun {
        uint32_t begin = 0;
        uint32_t end = 0;
        std::string_view url;       // link target, in StyledRuns::parsed
        bool bold = false;
        bool italic = false;
        bool strike = false;
        bool code = false;
        uint8_t decor = 0;          // Internal::kDecor* bits: HTML's underline and mark
        bool fromRight = false;     // RightText::Part's, as `first`
        uint32_t first = 0;
    };

    // The wrapped lines of one paragraph, kept flat: the text of every run lies in one
    // buffer and a line is a range of runs. One object serves all paragraphs, so wrapping
    // builds no string and no vector per line.
    struct StyledRuns {
        Internal::InlineRuns parsed;        // the paragraph as parsed; holds the link targets
        uint64_t parse = 0;                 // NextRunsParse of `parsed`, for RunLinkUrls
        std::wstring wide;                  // the parsed text, or the whole plain paragraph, as wide text
        std::vector<uint32_t> wideEnds;     // where each parsed run ends in `wide`
        std::wstring text;
        std::vector<StyledRun> runs;
        std::vector<uint32_t> lineEnds;     // one past the last run of each line
        int align = -1;                     // of a table's cell, as TableRows::Align

        std::wstring_view Text(const StyledRun& run) const {
            return std::wstring_view(text.data() + run.begin, run.end - run.begin);
        }
        size_t Bytes() const {
            return KeptBytes(parsed) + KeptBytes(wide) + KeptBytes(wideEnds) + KeptBytes(text) + KeptBytes(runs) +
                KeptBytes(lineEnds);
        }
        // Page footnotes (SwapFootBuffers), member by member: std::swap of the whole struct got a
        // second caller and went out of line in the destructor's KeptBuffer::Give.
        RAYOMD_COLD void Swap(StyledRuns& other) {
            SwapInlineRuns(parsed, other.parsed);
            std::swap(parse, other.parse);
            wide.swap(other.wide);
            wideEnds.swap(other.wideEnds);
            text.swap(other.text);
            runs.swap(other.runs);
            lineEnds.swap(other.lineEnds);
            std::swap(align, other.align);
        }
    };
    StyledRuns paragraphRuns;
    std::vector<StyledRuns> tableCells;     // the wrapped cells of a table row, by column

    // The background of code `text`, which starts at x and is `width` wide, from its first
    // glyph on: the space shown before a code word stays clear, and so does the word before.
    void CodeBackground(double x, double top, double width, double lh, std::wstring_view text, double size,
        std::string_view fill) {
        size_t spaces = 0;
        while (spaces < text.size() && text[spaces] == L' ') spaces++;
        const double skip = spaces != 0 ? TextWidth(font, text.substr(0, spaces), size) : 0.0;
        DrawRect(x + skip - 1.5, top + 1.0, width - skip + 3.0, lh, fill);
    }

    // HTML's <mark> behind a run of text (`mark`, painted before the text) or <u> under it (after
    // it, in the text's colour), from its first glyph: a space the run begins with stays clear.
    RAYOMD_COLD void PaintDecor(double x, double baseline, double width, double size, std::wstring_view text, bool mark,
        std::string_view color) {
        size_t spaces = 0;
        while (spaces < text.size() && text[spaces] == L' ') spaces++;
        const double skip = spaces != 0 ? TextWidth(font, text.substr(0, spaces), size) : 0.0;
        if (width <= skip) return;
        if (mark) DrawRect(x + skip, baseline + size * 0.88, width - skip, size * 1.10, kMarkFill);
        else if (rtl != nullptr && rtl->text.ShowsFromRight(text)) DrawRect(x, baseline - size * (std::max(rtl->text.Depth(text), 80) * 0.001 + 0.05), width, size * 0.055, color);   // below all of its letters
        else DrawRect(x + skip, baseline - size * 0.0825, width - skip, size * 0.055, color);
    }

    // Paints runs [begin, end) of `runs` as one line from x: code backgrounds `lh` high from
    // `top`, the text on `baseline` (all of it bold when `bold`) and link rectangles. The last
    // run is measured only when its width is drawn.
    RAYOMD_SHARED void PaintStyledRuns(const StyledRuns& runs, size_t begin, size_t end, double x, double top,
        double baseline, double size, double lh, const RunColors& colors, bool bold = false) {
        if (tags != nullptr || multiFace) {
            if (rtl != nullptr && tags != nullptr) PaintReadRuns(runs, begin, end, x, top, baseline, size, lh, colors, bold);
            else if (multiFace) PaintFaceRuns(runs, begin, end, x, top, baseline, size, lh, colors, bold);
            else PaintTaggedRuns(runs, begin, end, x, top, baseline, size, lh, colors, bold);
            return;
        }
        PaintRuns<false>(runs, begin, end, x, top, baseline, size, lh, colors, bold);
    }

    // PDF/UA with text from the right: the runs of a line one by one as they are read, each where it stands.
    RAYOMD_COLD void PaintReadRuns(const StyledRuns& runs, size_t begin, size_t end, double x, double top, double baseline, double size,
        double lh, const RunColors& colors, bool bold) {
        std::vector<RightLayout::Read> read;
        for (size_t index = begin; index < end; index++) {
            const StyledRun& run = runs.runs[index];
            read.push_back({ run.first, static_cast<uint32_t>(index), x });
            x += TextWidth(SpanFont(run.bold || bold, run.italic), runs.Text(run), size);
        }
        SortRead(read);
        for (const RightLayout::Read& at : read) {
            rtl->paintWay = runs.runs[at.index].fromRight;
            if (multiFace) PaintFaceRuns(runs, at.index, at.index + 1, at.x, top, baseline, size, lh, colors, bold);
            else PaintRuns<true>(runs, at.index, at.index + 1, at.x, top, baseline, size, lh, colors, bold);
        }
        rtl->paintWay = 2;
    }
    static void SortRead(std::vector<RightLayout::Read>& read) {
        std::sort(read.begin(), read.end(), [](const RightLayout::Read& a, const RightLayout::Read& b) { return a.first < b.first; });
    }
    // The same for the spans of a line of the general path.
    RAYOMD_COLD void PaintReadSpans(const std::vector<StyledSpan>& line, double x, double baseline) {
        std::vector<RightLayout::Read> read;
        for (size_t index = 0; index < line.size(); index++) {
            read.push_back({ line[index].first, static_cast<uint32_t>(index), x });
            x += SpanWidth(line[index]);
        }
        SortRead(read);
        for (const RightLayout::Read& at : read) {
            rtl->paintWay = line[at.index].fromRight;
            PaintSpan(line[at.index], at.x, baseline);
        }
        rtl->paintWay = 2;
    }
    double SpanWidth(const StyledSpan& span) const {
        return span.math >= 0 ? math.Width(span.math) : TextWidth(SpanFont(span.bold, span.italic), span.text, bodySize);
    }
    // A span of a paragraph, what the loops of RenderMathLines and RenderParagraph paint of it.
    RAYOMD_COLD void PaintSpan(const StyledSpan& span, double x, double baseline) {
        if (span.math >= 0) {
            if (math.Script(span.math) != 0) PaintScript(span.math, x, baseline, textColors->text);
            else if (math.Note(span.math) != 0) PaintNote(span.math, x, baseline);
            else EmitFormula(span, x, baseline, bodySize, textColors->text);
            return;
        }
        TagLinkRun(span.url);
        const double width = SpanWidth(span);
        if (span.code) CodeBackground(x, baseline + bodySize, width, lineHeight, span.text, bodySize, textColors->codeFill);
        const std::string_view color = span.url.empty() ? (span.code ? textColors->code : textColors->text) : linkColor;
        if (span.decor & Internal::kDecorMark) PaintDecor(x, baseline, width, bodySize, span.text, true, color);
        PaintSpanText(x, baseline, bodySize, span.text, color, span.bold, span.italic, span.strike);
        if (span.decor & Internal::kDecorUnderline) PaintDecor(x, baseline, width, bodySize, span.text, false, color);
        AddLink(x, baseline, width, bodySize, span.url);
    }

    // PDF/UA: the same, with each link run in a Link element.
    RAYOMD_COLD void PaintTaggedRuns(const StyledRuns& runs, size_t begin, size_t end, double x, double top,
        double baseline, double size, double lh, const RunColors& colors, bool bold) {
        PaintRuns<true>(runs, begin, end, x, top, baseline, size, lh, colors, bold);
    }

    template <bool Tagged>
    RAYOMD_HOT_INLINE void PaintRuns(const StyledRuns& runs, size_t begin, size_t end, double x, double top,
        double baseline, double size, double lh, const RunColors& colors, bool bold) {
        for (size_t index = begin; index < end; index++) {
            const StyledRun& run = runs.runs[index];
            const std::wstring_view runText = runs.Text(run);
            if constexpr (Tagged) tags->LinkRun(run.url);
            const bool measured = index + 1 < end || run.code || !run.url.empty() || run.decor != 0;
            const double spanWidth = measured ? TextWidth(font, runText, size) : 0.0;
            if (run.code) CodeBackground(x, top, spanWidth, lh, runText, size, colors.codeFill);
            const std::string_view color = run.url.empty() ? (run.code ? colors.code : colors.text) : linkColor;
            if (run.decor & Internal::kDecorMark) PaintDecor(x, baseline, spanWidth, size, runText, true, color);
            PaintText(x, baseline, size, runText, color, run.bold || bold, run.italic, run.strike);
            if (run.decor & Internal::kDecorUnderline) PaintDecor(x, baseline, spanWidth, size, runText, false, color);
            AddRunLink(x, baseline, spanWidth, size, run.url, runs);
            x += spanWidth;
        }
    }

    // Appends `text` to the line whose first run is `lineStart`, after a space when `spaced`.
    // The text joins the last run of the line when the style is the same.
    static RAYOMD_HOT_INLINE void AppendStyledRunText(StyledRuns& out, size_t lineStart, std::wstring_view text,
        bool spaced, bool bold, bool italic, bool strike, std::string_view url, bool code, uint8_t decor = 0) {
        StyledRun* run = out.runs.size() != lineStart ? &out.runs.back() : nullptr;
        if (!run || run->bold != bold || run->italic != italic || run->strike != strike || run->code != code ||
            run->decor != decor || !SameText(run->url, url)) {
            out.runs.emplace_back();
            run = &out.runs.back();
            run->begin = static_cast<uint32_t>(out.text.size());
            run->url = url;
            run->bold = bold;
            run->italic = italic;
            run->strike = strike;
            run->code = code;
            run->decor = decor;
        }
        if (spaced) out.text.push_back(L' ');
        out.text.append(text.data(), text.size());
        run->end = static_cast<uint32_t>(out.text.size());
    }

    // Appends wide text [begin, end), which lies inside parsed run `index`, in that run's style.
    static RAYOMD_HOT_INLINE void AppendStyledPiece(StyledRuns& out, size_t lineStart, size_t index, size_t begin,
        size_t end, bool spaced) {
        const Internal::InlineRun& span = out.parsed.runs[index];
        AppendStyledRunText(out, lineStart, std::wstring_view(out.wide.data() + begin, end - begin), spaced, span.bold,
            span.italic, span.strike, out.parsed.Url(span), span.code, span.decor);
    }

    // Wide text of a paragraph that comes next in out.text but is not copied yet:
    // out.wide[from, from + length).
    struct PendingWide {
        size_t from = 0;
        size_t length = 0;
    };

    // Puts out.wide[from, from + length), after a space when `spaced`, at the end of out.text, late:
    // text that goes on where the pending text ends in out.wide (a word one space after the one
    // before, a word across runs) joins it, so a line takes a copy or two instead of one a word.
    // FlushPendingWide copies the rest.
    static RAYOMD_HOT_INLINE void QueueWide(StyledRuns& out, PendingWide& pending, size_t from, size_t length,
        bool spaced) {
        const size_t gap = spaced ? 1 : 0;
        if (pending.from + pending.length == from - gap && (!spaced || out.wide[from - 1] == L' ')) {
            pending.length += gap + length;
            return;
        }
        out.text.append(out.wide.data() + pending.from, pending.length);
        if (spaced) out.text.push_back(L' ');
        pending.from = from;
        pending.length = length;
    }

    static RAYOMD_HOT_INLINE void FlushPendingWide(StyledRuns& out, PendingWide& pending) {
        out.text.append(out.wide.data() + pending.from, pending.length);
        pending.length = 0;
    }

    // AppendStyledRunText for out.wide[from, from + length) through QueueWide: run offsets count
    // the pending text.
    static RAYOMD_HOT_INLINE void AppendStyledWide(StyledRuns& out, PendingWide& pending, size_t lineStart, size_t from,
        size_t length, bool spaced, bool bold, bool italic, bool strike, std::string_view url, bool code, uint8_t decor) {
        StyledRun* run = out.runs.size() != lineStart ? &out.runs.back() : nullptr;
        if (!run || run->bold != bold || run->italic != italic || run->strike != strike || run->code != code ||
            run->decor != decor || !SameText(run->url, url)) {
            out.runs.emplace_back();
            run = &out.runs.back();
            run->begin = static_cast<uint32_t>(out.text.size() + pending.length);
            run->url = url;
            run->bold = bold;
            run->italic = italic;
            run->strike = strike;
            run->code = code;
            run->decor = decor;
        }
        QueueWide(out, pending, from, length, spaced);
        run->end = static_cast<uint32_t>(out.text.size() + pending.length);
    }

    // A word wider than a whole line, cut by character where the line is full; the last part
    // stays open for the words after it. The line is empty when this is called.
    RAYOMD_COLD void PlaceWideStyledWord(StyledRuns& out, size_t& lineStart, double& lineWidth, size_t firstRun,
        size_t wordStart, size_t wordEnd, double width, double size) const {
        const std::wstring_view source = out.wide;
        const double scale = size * 0.001;
        size_t piece = firstRun;
        size_t partStart = wordStart;
        double partWidth = 0.0;
        for (size_t ch = wordStart; ch < wordEnd; ch++) {
            if (ch >= out.wideEnds[piece]) {
                if (ch > partStart) AppendStyledPiece(out, lineStart, piece, partStart, ch, false);
                while (ch >= out.wideEnds[piece]) piece++;
                lineWidth += partWidth;
                partStart = ch;
                partWidth = 0.0;
            }
            const TtfFont& pieceFont = multiFace ? SpanFont(out.parsed.runs[piece].bold || wrapBold, out.parsed.runs[piece].italic) : font;
            const double chWidth = CodepointWidth(pieceFont, (uint16_t)source[ch], scale);
            if (lineWidth + partWidth + chWidth > width && (ch > partStart || out.runs.size() != lineStart)) {
                // The next line begins with source[ch], or behind a '/' or '-' of this piece before it.
                const size_t end = ch > partStart ? WordPartEnd(source.data(), partStart, ch) : ch;
                if (end > partStart) AppendStyledPiece(out, lineStart, piece, partStart, end, false);
                out.lineEnds.push_back(static_cast<uint32_t>(out.runs.size()));
                lineStart = out.runs.size();
                lineWidth = 0.0;
                partStart = end;
                partWidth = 0.0;
                ch = end - 1;
                continue;
            }
            partWidth += chWidth;
        }
        if (wordEnd > partStart) AppendStyledPiece(out, lineStart, piece, partStart, wordEnd, false);
        lineWidth += partWidth;
    }

    // Wraps `text` into `out` with the line breaks and span boundaries of WrapStyled. A word is
    // everything between two white spaces of the source, so it may cross style and link
    // boundaries ("**a**b", "[link](u)."): it gets no space and no line break inside, and is cut
    // by character only when it is wider than a whole line. Returns false for text with
    // explicit line breaks, possible formulas or HTML scripts (<sup>, <sub>), and with a theme's
    // faces, which take the general path.
    bool WrapStyledRuns(const std::string& text, double width, double size, StyledRuns& out) {
        if (multiFace) return false;
        const unsigned test = Internal::ParagraphRunsTest(text, footnotes != nullptr);
        if (test == Internal::kParagraphGeneral) return false;
        return WrapStyledInline(text, width, size, out, false, test == Internal::kParagraphSymbol) && !out.parsed.scripts;
    }

    // WrapStyledRuns for one line of inline Markdown without formulas, such as a table cell.
    // Text too long for the run offsets gives one empty line and false. `recognizeMath` false
    // (text without '$' and "\(") spares the parser its own search for them, `maySymbols` false
    // (text without 0xE2) the search for status symbols.
    RAYOMD_SHARED bool WrapStyledInline(std::string_view text, double width, double size, StyledRuns& out,
        bool recognizeMath = true, bool maySymbols = true) {
        out.text.clear();
        out.runs.clear();
        out.lineEnds.clear();
        if (text.size() >= 0x40000000u) {
            out.lineEnds.push_back(0);
            return false;
        }
        if (rtl != nullptr) return WrapRightInline(text, width, size, out, recognizeMath, maySymbols);
        unsigned char seen = 0;
        if (!Internal::NeedsInlineParse(text, 0, &seen)) {
            // No inline syntax: every line is one unstyled run, also when it is empty.
            // The wide buffer keeps its size from paragraph to paragraph, so that resizing it
            // fills only what it grows by. NeedsInlineParse saw every byte, also any 0xE2.
            out.parsed.scripts = false;
            if ((seen & RayoMd::Text::kByteSymbolLead) == 0) AssignUtf8ToWide(out.wide, text);
            else AssignUtf8ToWide(out.wide, NormalizeSymbols(std::string(text)));
            WrapWideWords(wrapBold ? SpanFont(true, false) : font, std::wstring_view(out.wide), width, size, [&](std::wstring_view line) {
                out.runs.emplace_back();
                StyledRun& run = out.runs.back();
                run.begin = static_cast<uint32_t>(out.text.size());
                out.text.append(line.data(), line.size());
                run.end = static_cast<uint32_t>(out.text.size());
                out.lineEnds.push_back(static_cast<uint32_t>(out.runs.size()));
            });
            return true;
        }

        Internal::ParseInlineRuns(text, out.parsed, recognizeMath, Internal::kDefaultLookaheadBudget, maySymbols);
        out.parse = NextRunsParse();
        const std::vector<Internal::InlineRun>& parsed = out.parsed.runs;
        size_t bytes = 0;
        for (const Internal::InlineRun& span : parsed) bytes += span.end - span.begin;
        out.wide.resize(bytes);     // room for one code unit a byte
        wchar_t* const wideBegin = &out.wide[0];
        wchar_t* wideEnd = wideBegin;
        // Sized to the runs, written by index: only grows from paragraph to paragraph.
        if (out.wideEnds.size() < parsed.size()) out.wideEnds.resize(parsed.size());
        uint32_t* const wideEnds = out.wideEnds.data();
        for (size_t index = 0; index < parsed.size(); index++) {
            wideEnd = WriteUtf8Wide(wideEnd, out.parsed.Text(parsed[index]));
            wideEnds[index] = static_cast<uint32_t>(wideEnd - wideBegin);
        }
        out.wide.resize(static_cast<size_t>(wideEnd - wideBegin));
        if (multiFace || !PlaceStyledWords<false>(out, width, size)) {
            out.text.clear();
            out.runs.clear();
            out.lineEnds.clear();
            PlaceStyledWords<true>(out, width, size);
        }
        return true;
    }

    // WrapStyledInline in a document with text from the right: the runs of its lines in the order they are painted.
    RAYOMD_COLD bool WrapRightInline(std::string_view source, double width, double size, StyledRuns& out, bool recognizeMath,
        bool maySymbols) {
        Internal::ParseInlineRuns(source, out.parsed, recognizeMath, Internal::kDefaultLookaheadBudget, maySymbols);
        out.parse = NextRunsParse();
        const std::vector<Internal::InlineRun>& parsed = out.parsed.runs;
        bool fromRight = rtl->textRight;
        if (rtl->cells) {
            fromRight = RunsFromRight(source, fromRight);
            if (fromRight && out.align < 0) out.align = 1;
        }
        Internal::RightText& text = rtl->text;
        text.Begin(fromRight);
        std::string_view link;
        for (const Internal::InlineRun& run : parsed) {
            const std::string_view url = out.parsed.Url(run);
            uint8_t kind = run.code ? (uint8_t)Internal::RightText::kCode : (uint8_t)0;
            if (!url.empty()) kind = (uint8_t)(kind | (url.data() == link.data() && url.size() == link.size() ? (uint8_t)Internal::RightText::kGoesOn : (uint8_t)Internal::RightText::kLink));
            link = url;
            text.Add(Utf8ToWide(out.parsed.Text(run)), StyleFace(run.bold || wrapBold, run.italic), kind);
        }
        text.Resolve();
        if (rtl->cells) NoteRightCell();
        out.wide.clear();
        if (out.wideEnds.size() < parsed.size()) out.wideEnds.resize(parsed.size());
        for (size_t index = 0; index < parsed.size(); index++) {
            out.wide += text.Codes(index);
            out.wideEnds[index] = static_cast<uint32_t>(out.wide.size());
        }
        if (multiFace || !PlaceStyledWords<false>(out, width, size)) {
            out.text.clear();
            out.runs.clear();
            out.lineEnds.clear();
            PlaceStyledWords<true>(out, width, size);
        }
        // Each line's runs again, as pieces that stand next to each other.
        std::vector<StyledRun> runs;
        runs.swap(out.runs);
        std::wstring codes;
        codes.swap(out.text);
        uint32_t first = 0;
        for (uint32_t& lineEnd : out.lineEnds) {
            for (uint32_t index = first; index < lineEnd; index++) {
                const StyledRun& run = runs[index];
                text.Put(std::wstring_view(codes).substr(run.begin, run.end - run.begin), index, run.code || !run.url.empty() || run.decor != 0);
            }
            for (const Internal::RightText::Part& part : text.EndLine(Mirrored(), tags != nullptr)) {
                StyledRun run = runs[part.tag];
                if (part.blank) {
                    run.url = {};
                    run.code = run.strike = false;
                    run.decor = 0;
                }
                run.fromRight = part.fromRight;
                run.first = part.first;
                run.begin = static_cast<uint32_t>(out.text.size());
                out.text += text.Shown(part);
                run.end = static_cast<uint32_t>(out.text.size());
                out.runs.push_back(run);
            }
            first = lineEnd;
            lineEnd = static_cast<uint32_t>(out.runs.size());
        }
        return true;
    }

    // WrapStyledInline's words, from out.wide and out.wideEnds, into out.text, out.runs and
    // out.lineEnds, which are empty. In integer units (WrapUnits) unless Exact, and then without a
    // theme's faces; false when a comparison was too close to tell there, or a word was wider than
    // a line (cut by PlaceWideStyledWord in doubles).
    template <bool Exact>
    bool PlaceStyledWords(StyledRuns& out, double width, double size) {
        using Width = std::conditional_t<Exact, double, uint64_t>;
        const std::vector<Internal::InlineRun>& parsed = out.parsed.runs;
        const std::wstring_view source = out.wide;
        PendingWide pending;        // text of out.wide that comes next in out.text, not copied yet
        size_t lineStart = 0;       // index of the first run of the line being filled
        Width lineWidth = 0;
        Width spaceWidth;
        if constexpr (Exact) spaceWidth = TextWidth(font, L" ", size);
        else spaceWidth = font.CodepointWidth(' ');
        const double scale = size * 0.001;
        const WrapUnits units(size, source.size(), width);
        // In units, the words of text of kShortWideText units or more come from MeasureWideWords.
        const bool measured = !Exact && source.size() >= kShortWideText;
        WrapMeasure::View view{};
        size_t words = 0;
        if (measured) words = MeasureWideText(font, source, view);
        size_t word = 0;

        const size_t runCount = parsed.size();
        const size_t total = source.size();
        size_t at = 0;
        for (size_t index = 0; index < runCount; index++) {
            const Internal::InlineRun& span = parsed[index];
            const size_t runEnd = out.wideEnds[index];
            if (span.lineBreak) {
                // <br>: the line ends here, and one more after it leaves an empty line.
                if (out.runs.size() != lineStart || !out.lineEnds.empty()) {
                    out.lineEnds.push_back(static_cast<uint32_t>(out.runs.size()));
                    lineStart = out.runs.size();
                    lineWidth = 0;
                }
                at = runEnd;
                continue;
            }
            const std::string_view url = out.parsed.Url(span);
            // Set while the last run of the line holds the previous word of this parsed run, so
            // it has this style and the next word goes into it without comparing styles.
            bool joinLast = false;
            while (at < runEnd) {
                size_t wordStart;
                Width wordWidth;
                Width spanSpace = spaceWidth;
                if (measured) {
                    // The next word, if it starts in this run.
                    if (word == words || view.bounds[word * 2] >= runEnd) {
                        at = runEnd;
                        break;
                    }
                    wordStart = view.bounds[word * 2];
                    at = view.bounds[word * 2 + 1];
                    word++;
                    if constexpr (!Exact) {
                        if (at - wordStart < 0x10000) wordWidth = static_cast<uint32_t>(view.prefix[at] - view.prefix[wordStart]);
                        else ScanWideUnits(font, source.data(), wordStart, total, wordWidth);
                    }
                } else {
                    if (IsWideSpace(source[at])) {
                        at++;
                        continue;
                    }
                    wordStart = at;
                    if constexpr (Exact) {
                        at = ScanWideWord(font, source.data(), wordStart, total, scale, wordWidth);
                        // With a theme's faces, each piece of the word in the face of its run, and
                        // the space before it in that of the run it joins.
                        if (multiFace) {
                            wordWidth = FaceWordWidth(out, index, wordStart, at, size);
                            spanSpace = FaceSpaceWidth(span, size);
                        }
                    } else {
                        at = ScanWideUnits(font, source.data(), wordStart, total, wordWidth);
                    }
                }
                const size_t wordEnd = at;
                // A word that reaches the end of its run goes on in the runs after it unless
                // white space follows: "**a**b" and "[link](u)." are one word each. It ends in
                // the first run that ends at or after it.
                size_t lastRun = index;
                while (out.wideEnds[lastRun] < wordEnd) lastRun++;

                const bool lineEmpty = out.runs.size() == lineStart;
                bool needsSpace = !lineEmpty;
                const Width addWidth = wordWidth + (needsSpace ? spanSpace : 0);

                if (!lineEmpty) {
                    int full;
                    if constexpr (Exact) full = lineWidth + addWidth > width;
                    else full = units.Above(lineWidth + addWidth);
                    if (full < 0) return false;
                    if (full != 0) {
                        out.lineEnds.push_back(static_cast<uint32_t>(out.runs.size()));
                        lineStart = out.runs.size();
                        lineWidth = 0;
                        needsSpace = false;
                        joinLast = false;
                    }
                }
                int wide;
                if constexpr (Exact) wide = wordWidth > width;
                else wide = units.Above(wordWidth);
                if (wide != 0) {
                    if constexpr (Exact) {
                        FlushPendingWide(out, pending);
                        PlaceWideStyledWord(out, lineStart, lineWidth, index, wordStart, wordEnd, width, size);
                        joinLast = false;
                    } else {
                        return false;
                    }
                } else {
                    bool spaced = false;
                    if (needsSpace) {
                        if (span.strike) {
                            FlushPendingWide(out, pending);
                            AppendStyledRunText(out, lineStart, std::wstring_view(L" ", 1), false, false, false, false,
                                std::string_view(), false);
                            lineWidth += spanSpace;
                        } else {
                            spaced = true;
                            wordWidth += spanSpace;
                        }
                    }
                    lineWidth += wordWidth;
                    if (lastRun != index) {
                        // In one piece per parsed run the word touches.
                        for (size_t piece = index, begin = wordStart; begin < wordEnd; piece++) {
                            const size_t end = std::min<size_t>(wordEnd, out.wideEnds[piece]);
                            if (end == begin) continue;
                            const Internal::InlineRun& part = parsed[piece];
                            AppendStyledWide(out, pending, lineStart, begin, end - begin, spaced, part.bold, part.italic,
                                part.strike, out.parsed.Url(part), part.code, part.decor);
                            spaced = false;
                            begin = end;
                        }
                    } else if (joinLast) {
                        QueueWide(out, pending, wordStart, wordEnd - wordStart, spaced);
                        out.runs.back().end = static_cast<uint32_t>(out.text.size() + pending.length);
                    } else {
                        AppendStyledWide(out, pending, lineStart, wordStart, wordEnd - wordStart, spaced, span.bold,
                            span.italic, span.strike, url, span.code, span.decor);
                        // A struck word gets an unstyled space run before it, so it never joins.
                        joinLast = !span.strike;
                    }
                    if constexpr (!Exact) {
                        // The words after it in its run one space apart join its run and the pending
                        // text, which ends where it does, as long as they certainly fit the line: what
                        // the steps above do for each, without them.
                        if (measured && joinLast && lastRun == index) {
                            size_t joinedEnd = wordEnd;
                            Width joinedWidth = lineWidth;
                            while (word < words) {
                                const size_t nextStart = view.bounds[word * 2];
                                const size_t nextEnd = view.bounds[word * 2 + 1];
                                if (nextStart != joinedEnd + 1 || nextEnd > runEnd || source[joinedEnd] != L' ' ||
                                    nextEnd - nextStart >= 0x10000) {
                                    break;
                                }
                                const Width next = spanSpace + static_cast<uint32_t>(view.prefix[nextEnd] - view.prefix[nextStart]);
                                if (units.Above(joinedWidth + next) != 0) break;
                                joinedWidth += next;
                                joinedEnd = nextEnd;
                                word++;
                            }
                            if (joinedEnd != wordEnd) {
                                pending.length += joinedEnd - wordEnd;
                                out.runs.back().end = static_cast<uint32_t>(out.text.size() + pending.length);
                                lineWidth = joinedWidth;
                                at = joinedEnd;
                            }
                        }
                    }
                }
                if (lastRun != index) {
                    index = lastRun - 1;    // go on in the run that holds the end of the word
                    break;
                }
            }
        }

        FlushPendingWide(out, pending);
        if (out.runs.size() != lineStart) out.lineEnds.push_back(static_cast<uint32_t>(out.runs.size()));
        if (out.lineEnds.empty()) out.lineEnds.push_back(0);
        return true;
    }

    std::vector<std::vector<StyledSpan>> WrapStyled(const std::string& text, double width, double size) {
        if (text.find('\n') != std::string::npos) {
            std::vector<std::vector<StyledSpan>> explicitLines;
            size_t start = 0;
            while (start <= text.size()) {
                size_t end = text.find('\n', start);
                std::string segment = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
                std::vector<std::vector<StyledSpan>> wrapped = WrapStyled(segment, width, size);
                explicitLines.insert(explicitLines.end(), std::make_move_iterator(wrapped.begin()),
                    std::make_move_iterator(wrapped.end()));
                if (end == std::string::npos) break;
                start = end + 1;
            }
            return explicitLines;
        }
        if (rtl == nullptr && !Internal::NeedsInlineParse(text)) {
            std::vector<std::vector<StyledSpan>> lines;
            std::wstring wide = Utf8ToWide(NormalizeSymbols(text));
            std::vector<std::wstring> wrapped = WrapText(font, std::wstring_view(wide), width, size);
            lines.reserve(wrapped.size());
            for (std::wstring& line : wrapped) {
                lines.emplace_back();
                lines.back().emplace_back();
                lines.back().back().text = std::move(line);
            }
            if (lines.empty()) lines.push_back({});
            return lines;
        }

        std::vector<StyledSpan> spans = ParseInlineStyled(text, size, width);
        if (rtl != nullptr) ShapeSpans(spans, rtl->textRight, false);
        std::vector<std::vector<StyledSpan>> lines;
        if (math.Active()) {
            std::vector<StyledWord> mathWords = SplitMathWords(spans);
            lines = WrapMathWords(mathWords, MarkWordJoins(spans, mathWords.size()), width, size);
            if (rtl != nullptr) OrderSpans(lines);
            return lines;
        }
        lines.reserve(std::max<size_t>(1, text.size() / 72));
        std::vector<StyledSpan> line;
        line.reserve(16);
        double lineWidth = 0.0;
        double spaceWidth = TextWidth(font, L" ", size);
        const SharedUrl noUrl;
        auto newLine = [&]() {
            lines.push_back(std::move(line));
            line.clear();
            line.reserve(16);
            lineWidth = 0.0;
        };
        // Width of what continues the word that ends span `index` without a space: the first
        // word of each following span, for as long as the span before it ends inside a word.
        auto gluedWidth = [&](size_t index) {
            double glued = 0.0;
            for (size_t next = index + 1; next < spans.size(); next++) {
                const std::wstring& following = spans[next].text;
                size_t end = 0;
                while (end < following.size() && !IsWideSpace(following[end])) end++;
                glued += TextWidth(SpanFont(spans[next].bold, spans[next].italic), std::wstring_view(following.data(), end), size);
                if (end < following.size()) break;
            }
            return glued;
        };

        // The words are views into the spans: nothing is copied until a word lands in a line.
        // A word that starts a span where the span before ends inside a word continues that
        // word ("**a**b", "[link](u)."): no space and no line break between them.
        bool endsInWord = false;
        bool groupOverflows = false;
        for (size_t index = 0; index < spans.size(); index++) {
            const StyledSpan& span = spans[index];
            const std::wstring& source = span.text;
            // The span's face, and that of the space before its words (a struck word's is unstyled).
            const TtfFont& spanFont = SpanFont(span.bold, span.italic);
            const double spanSpace = multiFace && !span.strike ? TextWidth(spanFont, L" ", size) : spaceWidth;
            for (size_t at = 0; at < source.size();) {
                const bool glued = at == 0 && endsInWord && !IsWideSpace(source[0]);
                while (at < source.size() && IsWideSpace(source[at])) at++;
                size_t end = at;
                while (end < source.size() && !IsWideSpace(source[end])) end++;
                if (end == at) break;
                std::wstring_view word(source.data() + at, end - at);
                at = end;

                double wordWidth = TextWidth(spanFont, word, size);
                bool needsSpace = false;
                if (glued) {
                    // Only words glued into something wider than a line break where they touch.
                    if (groupOverflows && !line.empty() && lineWidth + wordWidth > width) newLine();
                } else {
                    const double groupWidth = end == source.size() ? wordWidth + gluedWidth(index) : wordWidth;
                    needsSpace = !line.empty();
                    double addWidth = groupWidth + (needsSpace ? spanSpace : 0.0);
                    if (!line.empty() && lineWidth + addWidth > width) {
                        newLine();
                        needsSpace = false;
                    }
                    groupOverflows = lineWidth + groupWidth + (needsSpace ? spanSpace : 0.0) > width;
                }

                if (wordWidth > width) {
                    // Wider than a whole line: cut by character; the last part stays open.
                    const double scale = size * 0.001;
                    size_t partStart = 0;
                    double partWidth = 0.0;
                    for (size_t ch = 0; ch < word.size(); ch++) {
                        const double chWidth = CodepointWidth(spanFont, (uint16_t)word[ch], scale);
                        if (lineWidth + partWidth + chWidth > width && (ch > partStart || !line.empty())) {
                            if (ch > partStart) {
                                AppendStyledWord(line, word.substr(partStart, ch - partStart), false, span.bold,
                                    span.italic, span.strike, span.url, span.code, span.decor);
                            }
                            newLine();
                            partStart = ch;
                            partWidth = 0.0;
                        }
                        partWidth += chWidth;
                    }
                    AppendStyledWord(line, word.substr(partStart), false, span.bold, span.italic, span.strike,
                        span.url, span.code, span.decor);
                    lineWidth += partWidth;
                    continue;
                }

                bool spaced = false;
                if (needsSpace) {
                    if (span.strike) {
                        AppendStyledWord(line, std::wstring_view(L" ", 1), false, false, false, false, noUrl, false);
                        lineWidth += spaceWidth;
                    } else {
                        spaced = true;
                        wordWidth += spanSpace;
                    }
                }
                AppendStyledWord(line, word, spaced, span.bold, span.italic, span.strike, span.url, span.code, span.decor);
                lineWidth += wordWidth;
            }
            if (!source.empty()) endsInWord = !IsWideSpace(source.back());
        }

        if (!line.empty()) lines.push_back(std::move(line));
        if (lines.empty()) lines.push_back({});
        if (rtl != nullptr) OrderSpans(lines);
        return lines;
    }

    void NewPage() {
        if (panel != nullptr) {
            panel->newPage(this);
            return;
        }
        // Page footnotes: the page's notes go at its foot first; none ends inside their own layout.
        if (pageNotes != nullptr && pageNotes->pageEnds(this)) return;
        if (pageBottoms != nullptr) EndLongPage();
        if (tags != nullptr) tags->PageBreak();
        StartPageContent(content, pageStarts);
        pageLinks.push_back({});
        y = pageTop;
    }

    void RenderPageBreak() {
        if (!pageStarts.empty() && content.size() > pageStarts.back()) NewPage();
    }

    void Ensure(double needed) {
        if (y - needed < textBottom) NewPage();
    }

    // Ensure for a line of the cold paths, whose footnote references keep room below it for their
    // notes with page footnotes (PageNoteLayout::Reserve).
    template <typename Line>
    void EnsureNotes(const Line& line, double needed) {
        if (pageNotes != nullptr) PageNoteLayout<Renderer>::Reserve(*this, line, needed);
        else Ensure(needed);
    }

    void PaintText(double x, double baseline, double size, std::wstring_view line, std::string_view color,
        bool fauxBold = false, bool italic = false, bool strike = false) {
        if (special != 0) {
            PaintSpecialText(x, baseline, size, line, color, fauxBold, italic, strike);
            return;
        }
        const size_t textBytes = CidTextBytes(line);
        TailWriter w(content, 96 + color.size() * 2 + kOperandBytes * 9 + textBytes * 2);
        w.Lit("q ");
        w.Short(color);
        w.Lit(" rg BT /F1 ");
        w.Fixed(sizeMemo.Get(size));
        w.Lit(" Tf 1 0 ");
        if (italic) w.Lit("0.18 ");
        else w.Lit("0 ");
        w.Lit("1 ");
        w.Fixed(x);
        w.Lit(" ");
        w.Fixed(baseline);
        w.Lit(" Tm ");
        const char* shown = w.cursor;
        w.cursor = WriteCidText(w.cursor, font, line, usedCids);
        const size_t shownSize = (size_t)(w.cursor - shown);
        w.Lit(" Tj");
        if (fauxBold) {
            w.Lit(" 1 0 ");
            if (italic) w.Lit("0.18 ");
            else w.Lit("0 ");
            w.Lit("1 ");
            w.Fixed(x + 0.28);
            w.Lit(" ");
            w.Fixed(baseline);
            w.Lit(" Tm ");
            w.Bytes(shown, shownSize);
            w.Lit(" Tj");
        }
        w.Lit(" ET");
        if (strike && !line.empty()) {
            double width = TextWidth(font, line, size);
            w.Lit(" ");
            w.Bytes(color);
            w.Lit(" RG 0.55 w ");
            w.Fixed(x);
            w.Lit(" ");
            w.Fixed(baseline + size * 0.34);
            w.Lit(" m ");
            w.Fixed(x + width);
            w.Lit(" ");
            w.Fixed(baseline + size * 0.34);
            w.Lit(" l S");
        }
        w.Lit(" Q\n");
    }

    // A line of text at x, `bold` (a theme's bold face draws headings) in the face for it.
    void DrawTextLine(double x, double size, std::wstring_view line, std::string_view color = "0.08 0.08 0.08", bool bold = false) {
        double lh = size * 1.35;
        Ensure(lh);
        if (bold) PaintSpanText(x, y - size, size, line, color, true, false, false);
        else PaintText(x, y - size, size, line, color);
        y -= lh;
    }

    void DrawRect(double x, double top, double w, double h, std::string_view color) {
        if (special != 0) x = SpecialRect(x, w);
        TailWriter out(content, 24 + color.size() + kOperandBytes * 4);
        out.Lit("q ");
        out.Short(color);
        out.Lit(" rg ");
        out.Fixed(x);
        out.Lit(" ");
        out.Fixed(top - h);
        out.Lit(" ");
        out.Fixed(w);
        out.Lit(" ");
        out.Fixed(h);
        out.Lit(" re f Q\n");
    }

    void AddLink(double x, double baseline, double width, double size, const SharedUrl& url) {
        if (url.empty() || width <= 0.0 || pageLinks.empty()) return;
        if (special != 0) {
            AddSpecialLink(x, baseline, width, size, url);
            return;
        }
        AddLinkRect(pageLinks.back(), x, baseline, width, size, url);
    }

    // AddLink for a run of `runs`, whose target is a view into their parse: one copy of it for all
    // the link's rectangles (RunLinkUrls).
    template <typename Runs>
    RAYOMD_HOT_INLINE void AddRunLink(double x, double baseline, double width, double size, std::string_view url,
        const Runs& runs) {
        if (url.empty() || width <= 0.0 || pageLinks.empty()) return;
        AddLink(x, baseline, width, size, runLinkUrls.Get(url, runs.parse));
    }

    // The same where blocks are mirrored, and for PDF/UA, which notes the Link of a new rectangle; one that extends the
    // last is its.
    RAYOMD_COLD void AddSpecialLink(double x, double baseline, double width, double size, const SharedUrl& url) {
        const size_t before = pageLinks.back().size();
        AddLinkRect(pageLinks.back(), PlaceOf(x, width), baseline, width, size, url);
        if (tags != nullptr && pageLinks.back().size() != before) tags->LinkRect();
    }
    // Where a rectangle goes, an artifact when tagged.
    RAYOMD_COLD double SpecialRect(double x, double width) {
        if (tags != nullptr) tags->Artifact();
        return PlaceOf(x, width);
    }

    // PaintText in a tagged document, and in one with text from the right.
    RAYOMD_COLD void PaintSpecialText(double x, double baseline, double size, std::wstring_view line, std::string_view color,
        bool fauxBold, bool italic, bool strike) {
        if (rtl != nullptr) PaintRightText({ 0, fauxBold, italic }, x, baseline, size, line, color, strike);
        else PaintTaggedText(x, baseline, size, line, color, fauxBold, italic, strike);
    }

    // Codes of right-to-left text (RightText), or any others, in face `choice` and at their place in the page: what other
    // faces show in text objects of their own. Tagged, a list item's label is its label's content, bold is drawn once
    // (PaintTaggedText), and the stretches of a line that run one way follow each other as they are read; one from the right,
    // whose codes are written from the left, is in ReversedChars.
    RAYOMD_COLD void PaintRightText(FaceChoice choice, double x, double baseline, double size, std::wstring_view line,
        std::string_view color, bool strike) {
        if (line.empty()) return;
        const TtfFont& measured = FaceFont(choice.face);
        const bool tagged = tags != nullptr;
        const double width = tagged || Mirrored() ? TextWidth(measured, line, size) : 0.0;
        x = PlaceOf(x, width);
        if (!tagged && !multiFace && rtl->scripts[0].font == nullptr) {
            WriteFaceText(choice, x, baseline, size, line, color, strike, false);
            return;
        }
        const bool label = tagged && tags->TakeLabel() != 0;
        if (tagged) {
            if (rtl->paintWay == 2) rtl->text.WaysOf(line, rtl->codeWays);
            else rtl->codeWays.assign(line.size(), rtl->paintWay);
        }
        const bool bold = (choice.face & 1) != 0 || choice.fauxBold;
        const bool italic = (choice.face & 2) != 0 || choice.skew;
        const bool backwards = tagged && (rtl->paintWay == 2 ? rtl->textRight : rtl->paintWay != 0);
        if (backwards) x += width;
        for (size_t done = 0; done < line.size();) {
            // The next stretch of one face, and tagged of one way: from the left, or from the right.
            const auto at = [&](size_t index) { return backwards ? line.size() - 1 - index : index; };
            const uint8_t face = rtl->text.FaceOf(line[at(done)], choice.face);
            size_t end = done + 1;
            const auto goesOn = [&](size_t index) { return !tagged || rtl->codeWays[at(index)] == rtl->codeWays[at(done)]; };
            const auto alike = [&](size_t index) { return rtl->text.FaceOf(line[at(index)], choice.face) == face && goesOn(index); };
            while (end < line.size() && alike(end)) end++;
            // Another face's words with the blanks between them, as wide as this one's.
            wchar_t blank = L' ';
            while (face != choice.face) {
                size_t next = end;
                while (next < line.size() && line[at(next)] == L' ' && goesOn(next)) next++;
                if (next == end || next == line.size() || !alike(next)) break;
                if (blank == L' ') blank = rtl->text.Blank(face, choice.face);
                if (blank == L' ') break;
                for (end = next + 1; end < line.size() && alike(end);) end++;
            }
            const std::wstring_view part = line.substr(backwards ? line.size() - end : done, end - done);
            const double partWidth = TextWidth(measured, part, size);
            if (backwards) x -= partWidth;
            const bool reversed = tagged && !label && rtl->codeWays[at(done)] != 0 && part.size() > 1;
            if (reversed) tags->BeginReversed();
            if (label) tags->LabelContent();
            else if (tagged) tags->Content(rtl->text.Read(part));
            std::wstring_view shown = part;
            if (blank != L' ') {
                rtl->shown = part;
                std::replace(rtl->shown.begin(), rtl->shown.end(), L' ', blank);
                shown = rtl->shown;
            }
            WriteFaceText(face == choice.face ? choice : FaceChoice{ face, bold, italic }, x, baseline, size, shown, color, strike, tagged);
            if (reversed) tags->EndReversed();
            if (!backwards) x += partWidth;
            done = end;
        }
    }

    // PDF/UA: `line` as content of the open element, painted by PaintText with the tree set aside
    // (taken by value, so that the untagged path keeps its operands in registers). A list item's
    // label at its start is painted first, as the label's content. Bold text is painted once
    // (PaintStrokedBold): drawn twice, as PaintText draws it, a screen reader would read it twice.
    RAYOMD_COLD void PaintTaggedText(double x, double baseline, double size, std::wstring_view line, std::string_view color,
        bool fauxBold, bool italic, bool strike) {
        Internal::StructTree* const tree = tags;
        const size_t label = std::min(tree->TakeLabel(), line.size());
        for (int part = label != 0 ? 0 : 1; part < 2 && !line.empty(); part++) {
            const std::wstring_view text = part == 0 ? line.substr(0, label) : line;
            if (part == 0) tree->LabelContent();
            else tree->Content(text);
            if (fauxBold) {
                PaintStrokedBold(x, baseline, size, text, color, italic, strike);
            } else {
                SetTags(nullptr);
                PaintText(x, baseline, size, text, color, false, italic, strike);
                SetTags(tree);
            }
            if (part == 0) {
                x += TextWidth(font, text, size);
                line.remove_prefix(label);
            }
        }
    }

    // Bold text as PaintText draws it, but once: filled and outlined in its colour (2 Tr), as
    // thick as PaintText's second copy, 0.28 points to the right, makes it.
    RAYOMD_COLD void PaintStrokedBold(double x, double baseline, double size, std::wstring_view line, std::string_view color,
        bool italic, bool strike) {
        TailWriter w(content, 112 + color.size() * 2 + kOperandBytes * 8 + CidTextBytes(line));
        w.Lit("q ");
        w.Bytes(color);
        w.Lit(" rg ");
        w.Bytes(color);
        w.Lit(" RG 0.28 w 1 j BT /F1 ");
        w.Fixed(size);
        w.Lit(" Tf 2 Tr 1 0 ");
        if (italic) w.Lit("0.18 ");
        else w.Lit("0 ");
        w.Lit("1 ");
        w.Fixed(x + 0.14);
        w.Lit(" ");
        w.Fixed(baseline);
        w.Lit(" Tm ");
        w.cursor = WriteCidText(w.cursor, font, line, usedCids);
        w.Lit(" Tj ET");
        if (strike && !line.empty()) {
            const double width = TextWidth(font, line, size);
            w.Lit(" 0.55 w ");
            w.Fixed(x);
            w.Lit(" ");
            w.Fixed(baseline + size * 0.34);
            w.Lit(" m ");
            w.Fixed(x + width);
            w.Lit(" ");
            w.Fixed(baseline + size * 0.34);
            w.Lit(" l S");
        }
        w.Lit(" Q\n");
    }

    // PaintText for text in a style: in the theme's face for it, when it has faces.
    void PaintSpanText(double x, double baseline, double size, std::wstring_view line, std::string_view color, bool bold,
        bool italic, bool strike) {
        if (multiFace) PaintFaceText(ChooseFace(bold, italic), x, baseline, size, line, color, strike);
        else PaintText(x, baseline, size, line, color, bold, italic, strike);
    }

    // `line` in face `choice`: PaintText for `font`, else in the theme's face, its CIDs that face's.
    // Tagged as PaintTaggedText tags it: a list item's label first, bold drawn once.
    RAYOMD_COLD void PaintFaceText(FaceChoice choice, double x, double baseline, double size, std::wstring_view line,
        std::string_view color, bool strike) {
        if (choice.face == 0) {
            PaintText(x, baseline, size, line, color, choice.fauxBold, choice.skew, strike);
            return;
        }
        if (rtl != nullptr) {
            PaintRightText(choice, x, baseline, size, line, color, strike);
            return;
        }
        if (tags == nullptr) {
            WriteFaceText(choice, x, baseline, size, line, color, strike, false);
            return;
        }
        const size_t label = std::min(tags->TakeLabel(), line.size());
        for (int part = label != 0 ? 0 : 1; part < 2 && !line.empty(); part++) {
            const std::wstring_view text = part == 0 ? line.substr(0, label) : line;
            if (part == 0) tags->LabelContent();
            else tags->Content(text);
            WriteFaceText(choice, x, baseline, size, text, color, strike, true);
            if (part == 0) {
                x += TextWidth(FaceFont(choice.face), text, size);
                line.remove_prefix(label);
            }
        }
    }

    // The text object of PaintFaceText: in the face's font, slanted with `skew`, bold drawn twice
    // (or `once`, filled and outlined, as PaintStrokedBold draws it) with `fauxBold`.
    RAYOMD_COLD void WriteFaceText(FaceChoice choice, double x, double baseline, double size, std::wstring_view line,
        std::string_view color, bool strike, bool once) {
        const TtfFont& faceFont = FaceFont(choice.face);
        TailWriter w(content, 160 + color.size() * 3 + kOperandBytes * 10 + CidTextBytes(line) * 2);
        const bool stroked = choice.fauxBold && once;
        w.Lit("q ");
        w.Bytes(color);
        w.Lit(" rg ");
        if (stroked) {
            w.Bytes(color);
            w.Lit(" RG 0.28 w 1 j ");
        }
        w.Lit("BT ");
        w.Bytes(kFaceFonts[choice.face], 4);
        w.Fixed(size);
        if (stroked) w.Lit(" Tf 2 Tr 1 0 ");
        else w.Lit(" Tf 1 0 ");
        if (choice.skew) w.Lit("0.18 ");
        else w.Lit("0 ");
        w.Lit("1 ");
        w.Fixed(stroked ? x + 0.14 : x);
        w.Lit(" ");
        w.Fixed(baseline);
        w.Lit(" Tm ");
        const char* shown = w.cursor;
        w.cursor = WriteCidText(w.cursor, faceFont, line, FaceCids(choice.face));
        const size_t shownSize = (size_t)(w.cursor - shown);
        w.Lit(" Tj");
        if (choice.fauxBold && !once) {
            w.Lit(" 1 0 ");
            if (choice.skew) w.Lit("0.18 ");
            else w.Lit("0 ");
            w.Lit("1 ");
            w.Fixed(x + 0.28);
            w.Lit(" ");
            w.Fixed(baseline);
            w.Lit(" Tm ");
            w.Bytes(shown, shownSize);
            w.Lit(" Tj");
        }
        w.Lit(" ET");
        if (strike && !line.empty()) {
            const double width = TextWidth(faceFont, line, size);
            w.Lit(" ");
            w.Bytes(color);
            w.Lit(" RG 0.55 w ");
            w.Fixed(x);
            w.Lit(" ");
            w.Fixed(baseline + size * 0.34);
            w.Lit(" m ");
            w.Fixed(x + width);
            w.Lit(" ");
            w.Fixed(baseline + size * 0.34);
            w.Lit(" l S");
        }
        w.Lit(" Q\n");
    }

    // PaintRuns with faces: each run measured and painted in the face of its style.
    RAYOMD_COLD void PaintFaceRuns(const StyledRuns& runs, size_t begin, size_t end, double x, double top,
        double baseline, double size, double lh, const RunColors& colors, bool bold) {
        for (size_t index = begin; index < end; index++) {
            const StyledRun& run = runs.runs[index];
            const std::wstring_view runText = runs.Text(run);
            if (tags != nullptr) tags->LinkRun(run.url);
            const FaceChoice choice = ChooseFace(run.bold || bold, run.italic);
            const double spanWidth = TextWidth(FaceFont(choice.face), runText, size);
            if (run.code) CodeBackground(x, top, spanWidth, lh, runText, size, colors.codeFill);
            const std::string_view color = run.url.empty() ? (run.code ? colors.code : colors.text) : linkColor;
            if (run.decor & Internal::kDecorMark) PaintDecor(x, baseline, spanWidth, size, runText, true, color);
            PaintFaceText(choice, x, baseline, size, runText, color, run.strike);
            if (run.decor & Internal::kDecorUnderline) PaintDecor(x, baseline, spanWidth, size, runText, false, color);
            AddRunLink(x, baseline, spanWidth, size, run.url, runs);
            x += spanWidth;
        }
    }

    // The width of the space before a word of parsed run `span`, in the face of the run it joins:
    // the word's, or an unstyled one before a struck word.
    RAYOMD_COLD double FaceSpaceWidth(const Internal::InlineRun& span, double size) const {
        return TextWidth(SpanFont((span.bold && !span.strike) || wrapBold, span.italic && !span.strike), L" ", size);
    }

    // The width of out.wide[wordStart, wordEnd), which starts in parsed run `index`, each piece in
    // the face of its run's style (WrapStyledInline with faces).
    RAYOMD_COLD double FaceWordWidth(const StyledRuns& out, size_t index, size_t wordStart, size_t wordEnd, double size) const {
        double width = 0.0;
        for (size_t piece = index, begin = wordStart; begin < wordEnd && piece < out.parsed.runs.size(); piece++) {
            const size_t end = std::min<size_t>(wordEnd, out.wideEnds[piece]);
            if (end <= begin) continue;
            const Internal::InlineRun& part = out.parsed.runs[piece];
            width += TextWidth(SpanFont(part.bold || wrapBold, part.italic), std::wstring_view(out.wide).substr(begin, end - begin), size);
            begin = end;
        }
        return width;
    }

    // Hooks of the block loops the renderers share (RenderBlocks, RenderFootnoteSection), for PDF/UA and for text
    // from the right: other documents pay one comparison each.
    void TagEnterBlocks() {
        if (special != 0) EnterBlocks();
    }
    void TagLeaveBlocks() {
        if (special != 0) LeaveBlocks();
    }
    void TagBlock(const Block& block, const Block* end) {
        if (special != 0) BeginBlock(block, end);
    }
    RAYOMD_COLD void BeginBlock(const Block& block, const Block* end) {
        if (rtl != nullptr) ChooseWay(block, end);
        if (tags == nullptr || block.type == BlockType::Anchor) return;
        const bool item = block.type == BlockType::Bullet || block.type == BlockType::Numbered;
        tags->Captioned(block.type == BlockType::Paragraph);
        tags->Block(item, block.task != 0 ? Internal::ListKind::Task
            : block.type == BlockType::Numbered ? Internal::ListKind::Ordered : Internal::ListKind::Bullet, block.level,
            listDepth + block.level);
    }
    // The next two blocks are a caption and what it captions.
    void TagCaptioned() {
        if (tags != nullptr) tags->BeginCaptioned();
    }
    void TagArtifact() {
        if (tags != nullptr) tags->Artifact();
    }
    bool Tagged() const { return tags != nullptr; }
    int TagBegin(Internal::StructType type) {
        return tags != nullptr ? tags->Begin(type) : -1;
    }
    void TagFile(size_t index) {
        if (tags != nullptr) tags->BeginFile(index);
    }
    int TagBeginNote(size_t index) {
        return tags != nullptr ? tags->BeginNote(static_cast<int>(index) + 1) : -1;
    }
    void TagEnd(int element) {
        if (tags != nullptr) tags->End(element);
    }
    // The end of a paragraph that BeginParagraph opened, or not: a link at its end ends with it.
    void TagEndParagraph(int element) {
        if (tags == nullptr) return;
        tags->LinkRun({});
        tags->End(element);
    }
    // A link run: a Link element around it while its URL lasts.
    void TagLinkRun(std::string_view url) {
        if (tags != nullptr) tags->LinkRun(url);
    }

    // PDF/UA tables (RenderTable, RenderMathTable; tagged.h).
    void TagTableBegin(size_t rows) {
        if (tags != nullptr) tags->TableBegin(rows);
    }
    void TagTableRowStart(size_t r, size_t columns, bool repeated) {
        if (tags != nullptr) tags->TableRow(r, columns, repeated);
    }
    void TagCell(size_t c, bool open) {
        if (tags != nullptr) tags->TableCell(c, open);
    }
    void TagTableRowEnd() {
        if (tags != nullptr) tags->TableRowEnd();
    }
    void TagTableEnd() {
        if (tags != nullptr) tags->TableEnd();
    }

    // PDF/UA: an image drawn at [left, right] x [bottom, top], a Figure with its alt text, in a
    // Link when it links; one without alt text is decoration, an artifact. Returns the element
    // to end after it.
    RAYOMD_COLD int TagFigure(const std::string& alt, const std::string& link, double left, double bottom,
        double right, double top) {
        int outer = -1;
        if (!link.empty()) {
            tags->LinkRun({});
            outer = tags->Begin(Internal::StructType::Link);
            tags->SetText(outer, alt.empty() ? std::string_view(link) : std::string_view(alt));
        }
        if (alt.empty()) {
            tags->SetArtifacts(true);
            return outer;
        }
        const int figure = tags->Begin(Internal::StructType::Figure);
        tags->SetAlt(figure, alt);
        tags->SetBox(figure, left, bottom, right, top);
        return outer >= 0 ? outer : figure;
    }

    void DrawImage(int imageIndex, double x, double top, double w, double h) {
        if (tags != nullptr) tags->Content();
        std::string& c = content;
        c += "q ";
        AppendF(c, w);
        c += " 0 0 ";
        AppendF(c, h);
        c += " ";
        AppendF(c, x);
        c += " ";
        AppendF(c, top - h);
        c += " cm /";
        c += "Im";
        AppendSize(c, (size_t)imageIndex + 1);
        c += " Do Q\n";
    }

    // An image that cannot be shown: its alt text, or else its source, as a paragraph. The
    // text of a linked image is a link.
    void RenderImageFallback(const Block& block) {
        if (ShowPdfPages(*this, block)) return;
        const Internal::ImageSource& image = *block.image;
        std::string fallback = block.text.empty() ? image.src : block.text;
        if (fallback.empty()) fallback = "image";
        if (rtl != nullptr) TurnFor(fallback);
        const uint8_t align = AlignOf(block.align);
        if (image.link.empty()) {
            if (align >= 2) RenderAlignedParagraph(fallback, align);
            else RenderParagraph(fallback);
            return;
        }
        const double lh = bodySize * 1.35;
        const int tagged = TagBegin(Internal::StructType::P);
        TagLinkRun(image.link);
        const SharedUrl link(image.link);
        for (const std::wstring& line : WrapLines(Utf8ToWide(fallback), textW, bodySize, false)) {
            Ensure(lh);
            PaintText(margin, y - bodySize, bodySize, line, linkColor);
            AddLink(margin, y - bodySize, TextWidth(font, line, bodySize), bodySize, link);
            y -= lh;
        }
        y -= 5.0;
        TagEnd(tagged);
    }

    static const std::string& ImagePath(const std::string& source, std::string&) { return source; }
    static bool HasWinAnsiText() { return false; }
    RAYOMD_COLD double FormulaHeight(const std::string& tex) {
        MathFormula formula;
        if (!LayoutMathToFit(tex, bodySize, true, false, textW, fitH - pageMargin * 2.0 - kDisplayMathAbove - 3.0,
                &mathFallback, formula)) return 0.0;
        return formula.Ascent() + formula.Descent();
    }
    // The height of a table's row as RenderTable or RenderMathTable draws it.
    RAYOMD_COLD double TableRowHeight(const Block& block, size_t row, const std::vector<TableColumn>& layout) {
        const size_t columns = layout.size();
        if (block.hasMath) return MathTableRowHeight(*this, block.rows, row, layout);
        if (tableCells.size() < columns) tableCells = std::vector<StyledRuns>(columns);
        size_t lines = 1;
        wrapBold = multiFace && row == 0;
        for (size_t c = 0; c < columns; c++) {
            WrapStyledInline(block.rows[row][c], layout[c].text, kCellSize, tableCells[c]);
            lines = std::max(lines, tableCells[c].lineEnds.size());
        }
        wrapBold = false;
        const MathLineExtent more = rtl != nullptr ? TakeRightRow() : MathLineExtent{};
        return static_cast<double>(lines) * (kCellLine + more.above + more.below) + kCellPad * 2.0;
    }
    // The height a page has for a picture and the 10 points after it, in a quote less what its panel takes; less
    // for one after a heading that would else have a page to itself (LeadRoom::After).
    double MaxImageHeight(const Block& block) const {
        return &block == fitted ? fittedHeight : fitH - pageMargin * 2.0 - 10.01 - (panel != nullptr ? 6.0 : 0.0);
    }
    const Block* fitted = nullptr;
    double fittedHeight = 0.0;

    // The height a block of an image, a row of them (the highest) or a diagram is drawn at; 0 for one shown as
    // text and for other code. What cannot be shown is counted when it is drawn.
    RAYOMD_COLD double PictureHeight(const Block& block) {
        int index = -1;
        double w = 0.0, h = 0.0;
        if (block.type == BlockType::Code) return block.codeLanguage == Internal::kMermaidCode && FitDiagram(block, index, w, h) ? h : 0.0;
        if (images == nullptr) return 0.0;
        const uint32_t failed = images->FailedImages();
        const double maxH = MaxImageHeight(block);
        Internal::ImageSource page;   // the first of several of a PDF file
        const bool pages = Internal::FirstOfPages(*block.image, page);
        bool shown = FitImage(*this, pages ? page : *block.image, block.text, maxH, index, w, h);
        if (pages) Internal::ForgetImageBase(page);
        double height = h;
        for (size_t item = 0; shown && item < block.image->row.size(); item++) {
            shown = FitImage(*this, block.image->row[item], block.image->row[item].alt, maxH, index, w, h);
            height = std::max(height, h);
        }
        images->ForgetFailures(failed);
        return shown ? height : 0.0;
    }

    void RenderImage(const Block& block) {
        if (!block.image->row.empty()) {
            RenderImageRow(block);
            return;
        }
        int index = -1;
        double w = 0.0, h = 0.0;
        if (!FitImage(*this, *block.image, block.text, MaxImageHeight(block), index, w, h)) {
            RenderImageFallback(block);
            return;
        }

        Ensure(h + 10.0);
        double x = ImageLeft(block.align, margin, textW, w);
        const std::string& link = block.image->link;
        const int tagged = tags != nullptr ? TagFigure(block.text, link, x, y - h, x + w, y) : -1;
        DrawImage(index, x, y, w, h);
        if (!link.empty() && !pageLinks.empty()) {
            pageLinks.back().push_back({ x, y - h, x + w, y, SharedUrl(link) });
            if (tags != nullptr) tags->LinkRect();
        }
        if (tags != nullptr) {
            tags->End(tagged);
            tags->SetArtifacts(false);
        }
        y -= h + 10.0;
    }

    // A paragraph of only images (ImageSource::row): left to right 6 points apart, on as many
    // lines as the text width needs, each line placed as the block's alignment says (at the
    // margin without one), each image with its link and, when tagged, its figure; from the right where
    // the text around it runs from there. When one of
    // them cannot be shown, the row is a paragraph of their alt texts.
    RAYOMD_COLD void RenderImageRow(const Block& block) {
        struct Placed {
            int index;
            double w;
            double h;
            const Internal::ImageSource* source;
            const std::string* alt;
        };
        const double maxW = textW;
        const double maxH = MaxImageHeight(block);
        std::vector<Placed> placed;
        const auto add = [&](const Internal::ImageSource& source, const std::string& alt) {
            int index = -1;
            double w = 0.0, h = 0.0;
            if (!FitImage(*this, source, alt, maxH, index, w, h)) return false;
            placed.push_back({ index, w, h, &source, &alt });
            return true;
        };
        bool shown = add(*block.image, block.text);
        for (size_t item = 0; shown && item < block.image->row.size(); item++) {
            shown = add(block.image->row[item], block.image->row[item].alt);
        }
        if (!shown) {
            if (ShowPdfPages(*this, block)) return;
            const std::string text = ImageRowText(block);
            if (rtl != nullptr) TurnFor(text);
            const uint8_t align = AlignOf(block.align);
            if (align >= 2) RenderAlignedParagraph(text, align);
            else RenderParagraph(text);
            return;
        }
        for (size_t first = 0; first < placed.size();) {
            double used = placed[first].w;
            double tall = placed[first].h;
            size_t last = first + 1;
            for (; last < placed.size() && used + 6.0 + placed[last].w <= maxW; last++) {
                used += 6.0 + placed[last].w;
                tall = std::max(tall, placed[last].h);
            }
            Ensure(tall + 10.0);
            const bool fromRight = rtl != nullptr && rtl->textRight;
            double x = margin + AlignShift(maxW, used, fromRight && block.align == 0 ? 3 : block.align);
            if (fromRight) x += used - placed[first].w;
            for (size_t item = first; item < last; item++) {
                const Placed& image = placed[item];
                const double top = y - (tall - image.h);    // the images of a line stand on one bottom
                const std::string& link = image.source->link;
                const int tagged = tags != nullptr ? TagFigure(*image.alt, link, x, top - image.h, x + image.w, top) : -1;
                DrawImage(image.index, x, top, image.w, image.h);
                if (!link.empty() && !pageLinks.empty()) {
                    pageLinks.back().push_back({ x, top - image.h, x + image.w, top, SharedUrl(link) });
                    if (tags != nullptr) tags->LinkRect();
                }
                if (tags != nullptr) {
                    tags->End(tagged);
                    tags->SetArtifacts(false);
                }
                if (!fromRight) x += image.w + 6.0;
                else if (item + 1 < last) x -= placed[item + 1].w + 6.0;
            }
            y -= tall + (last < placed.size() ? 6.0 : 10.0);
            first = last;
        }
    }

    // `keep` is the room under its first line that the heading needs on its page (HeadingKeep).
    void RenderHeading(const Block& block, double keep) {
        int level = std::max(1, std::min(6, block.level));
        double size = kHeadingSizes[level];
        if (y < pageTop - 4.0) y -= level <= 2 ? 12.0 : 8.0;
        Ensure(size * 1.35 + keep);
        const int tagged = tags != nullptr ? tags->BeginHeading(level) : -1;
        if (block.hasMath) {
            RenderMathTextLines(block.text, level, margin, textW, size, headingColor, multiFace);
            y -= level <= 2 ? 8.0 : 5.0;
            TagEnd(tagged);
            return;
        }
        MarkHeading(level, block.text, size * 1.35);
        AssignUtf8ToWide(headingText, block.text);
        // In a theme's bold face when it has one; regular as without.
        for (const auto& line : WrapText(SpanFont(multiFace, false), headingText, textW, size)) {
            DrawTextLine(margin, size, line, headingColor, multiFace);
        }
        y -= level <= 2 ? 8.0 : 5.0;
        TagEnd(tagged);
    }

    // A heading an HTML element centres or sets right (Block::align 2 or 3): as RenderHeading
    // draws it, each line moved by what it leaves of the text width; one with formulas as
    // RenderHeading draws it (a call of RenderHeading here took it out of RenderBlocks). Also a
    // heading with a `number` (--number-headings), drawn before its text; its mark keeps the text
    // alone, so its #anchor stays the heading's own. And one in a quote, smaller and in its colour.
    RAYOMD_COLD void RenderAlignedHeading(const Block& block, double keep, std::string_view number = {}) {
        const int level = std::max(1, std::min(6, block.level));
        const double size = HeadingSizes()[level];
        const double width = textW;
        const std::string_view color = panel != nullptr ? kQuoteHeadingColor : headingColor;
        if (y < (panel != nullptr ? panel->textTop : pageTop) - 4.0) y -= level <= 2 ? 12.0 : 8.0;
        Ensure(size * 1.35 + keep);
        const bool bold = multiFace || panel != nullptr;
        const int tagged = tags != nullptr ? tags->BeginHeading(level) : -1;
        if (block.hasMath) {
            if (number.empty()) RenderMathTextLines(block.text, level, margin, width, size, color, bold);
            else RenderMathTextLines(NumberedText(number, block.text), level, margin, width, size, color, bold, &block.text);
        } else {
            MarkHeading(level, block.text, size * 1.35);
            if (number.empty()) AssignUtf8ToWide(headingText, block.text);
            else AssignUtf8ToWide(headingText, NumberedText(number, block.text));
            const TtfFont& face = SpanFont(bold, false);
            const std::vector<std::wstring> lines = WrapLines(headingText, width, size, bold);
            const double more = rtl != nullptr ? RightLines(size * 1.35, size) - size * 1.35 : 0.0;
            for (const auto& line : lines) {
                DrawTextLine(margin + AlignShift(width, TextWidth(face, line, size), AlignOf(block.align)), size, line, color, bold);
                y -= more;
            }
        }
        y -= level <= 2 ? 8.0 : 5.0;
        TagEnd(tagged);
    }

    const double* HeadingSizes() const { return panel != nullptr ? kQuoteHeadingSizes : kHeadingSizes; }

    // The number of a heading of the top level (SetNumbers, in the headings' order); none for
    // others, which the list does not hold.
    RAYOMD_COLD std::string_view NumberOf(const Block& block) {
        if (numbers == nullptr || nextNumber >= numbers->size() || (*numbers)[nextNumber].heading != block.text.data()) return {};
        return (*numbers)[nextNumber++].number;
    }

    // Heading lines that contain formulas: plain text and formulas in one colour,
    // each line as tall as its tallest formula needs. The
    // heading, at `level`, is noted once its first line has found its page, as `markText` when
    // that is given (the text without its number).
    RAYOMD_MATH_COLD void RenderMathTextLines(const std::string& text, int level, double x, double width, double size,
        std::string_view color, bool bold, const std::string* markText = nullptr) {
        math.Clear();
        const double lh = size * 1.35;
        bool marked = false;
        const std::vector<std::vector<StyledSpan>> lines = WrapMathText(text, width, size, bold);
        const double more = rtl != nullptr ? RightLines(lh, size) - lh : 0.0;
        for (const auto& line : lines) {
            MathLineExtent extent = MeasureMathLine(math, line, size, lh);
            extent.below += more;
            double extra = extent.above + extent.below;
            EnsureNotes(line, lh + extra);
            if (!marked) {
                MarkHeading(level, markText != nullptr ? *markText : text, 0.0);
                marked = true;
            }
            y -= extent.above;
            PaintMathTextLine(line, x, y - size, size, color, bold);
            y -= lh + extent.below;
        }
    }

    // Paragraph lines of a text that contains formulas, a list item's with its marker. A line grows by
    // exactly what its tallest formula needs beyond the normal line box; the text
    // baseline, code backgrounds and link rectangles keep their usual offsets.
    RAYOMD_MATH_COLD void RenderMathLines(const std::vector<std::vector<StyledSpan>>& lines, double x, double width, uint8_t align = 0,
        const Block* item = nullptr) {
        const std::string_view textColor = textColors->text;
        const double more = rtl != nullptr ? RightLines(lineHeight, bodySize) - lineHeight : 0.0;   // between lines
        for (const auto& line : lines) {
            MathLineExtent extent = MeasureMathLine(math, line, bodySize, lineHeight);
            extent.below += more;
            double extra = extent.above + extent.below;
            EnsureNotes(line, lineHeight + extra);
            y -= extent.above;
            if (item != nullptr) DrawItemMarker(*std::exchange(item, nullptr), x);
            double cursor = x;
            if (IsDisplayMathLine(math, line)) {
                cursor = x + std::max(0.0, (width - math.Width(line[0].math)) * 0.5);
            } else if (align >= 2) {
                cursor = x + AlignShift(width, MathLineWidth(line, bodySize, false), align);
            }
            double baseline = y - bodySize;
            if (rtl != nullptr && tags != nullptr) {
                PaintReadSpans(line, cursor, baseline);
                y -= lineHeight + extent.below;
                continue;
            }
            PaintMarkdownLine(line, cursor, y, baseline, bodySize, lineHeight, textColor, false);
            y -= lineHeight + extent.below;
        }
    }

    void RenderParagraph(const std::string& text) {
        RenderParagraph(text, margin, textW);
    }

    // `item`: the list item whose text this is, which has its marker before the first line.
    void RenderParagraph(const std::string& text, double x, double width, const Block* item = nullptr) {
        double lh = bodySize * 1.35;
        if (math.Active()) math.Clear();
        const int tagged = tags != nullptr ? tags->BeginParagraph() : -1;
        if (WrapStyledRuns(text, width, bodySize, paragraphRuns)) {
            if (rtl != nullptr) lh = RightLines(lh, bodySize);
            if (item != nullptr) {
                Ensure(lh);
                DrawItemMarker(*item, x);
            }
            size_t index = 0;
            for (const uint32_t lineEnd : paragraphRuns.lineEnds) {
                Ensure(lh);
                PaintStyledRuns(paragraphRuns, index, lineEnd, x, y, y - bodySize, bodySize, lineHeight, *textColors);
                index = lineEnd;
                y -= lh;
            }
            y -= 5.0;
            TagEndParagraph(tagged);
            return;
        }
        const std::vector<std::vector<StyledSpan>> lines = WrapStyled(text, width, bodySize);
        if (math.Active()) {
            RenderMathLines(lines, x, width, 0, item);
            y -= 5.0;
            TagEndParagraph(tagged);
            return;
        }
        if (rtl != nullptr) lh = RightLines(lh, bodySize);
        if (item != nullptr) {
            Ensure(lh);
            DrawItemMarker(*item, x);
        }
        for (const auto& line : lines) {
            Ensure(lh);
            double cursor = x;
            double baseline = y - bodySize;
            if (rtl != nullptr && tags != nullptr) {
                PaintReadSpans(line, cursor, baseline);
                y -= lh;
                continue;
            }
            for (const auto& span : line) {
                TagLinkRun(span.url);
                double spanWidth = TextWidth(SpanFont(span.bold, span.italic), span.text, bodySize);
                if (span.code) CodeBackground(cursor, y, spanWidth, lineHeight, span.text, bodySize, textColors->codeFill);
                const std::string_view color =
                    span.url.empty() ? (span.code ? textColors->code : textColors->text) : linkColor;
                if (span.decor & Internal::kDecorMark) PaintDecor(cursor, baseline, spanWidth, bodySize, span.text, true, color);
                PaintSpanText(cursor, baseline, bodySize, span.text, color, span.bold, span.italic, span.strike);
                if (span.decor & Internal::kDecorUnderline) {
                    PaintDecor(cursor, baseline, spanWidth, bodySize, span.text, false, color);
                }
                AddLink(cursor, baseline, spanWidth, bodySize, span.url);
                cursor += spanWidth;
            }
            y -= lh;
        }
        y -= 5.0;
        TagEndParagraph(tagged);
    }

    // A paragraph an HTML element centres or sets right (Block::align 2 or 3): wrapped as
    // RenderParagraph wraps it, each line moved by what it leaves of the text width.
    RAYOMD_COLD void RenderAlignedParagraph(const std::string& text, uint8_t align) {
        const double x = margin;
        const double width = textW;
        double lh = bodySize * 1.35;
        if (math.Active()) math.Clear();
        const int tagged = tags != nullptr ? tags->BeginParagraph() : -1;
        if (WrapStyledRuns(text, width, bodySize, paragraphRuns)) {
            if (rtl != nullptr) lh = RightLines(lh, bodySize);
            size_t index = 0;
            for (const uint32_t lineEnd : paragraphRuns.lineEnds) {
                double used = 0.0;
                for (size_t run = index; run < lineEnd; run++) {
                    const StyledRun& piece = paragraphRuns.runs[run];
                    used += TextWidth(SpanFont(piece.bold, piece.italic), paragraphRuns.Text(piece), bodySize);
                }
                Ensure(lh);
                PaintStyledRuns(paragraphRuns, index, lineEnd, x + AlignShift(width, used, align), y, y - bodySize, bodySize,
                    lineHeight, *textColors);
                index = lineEnd;
                y -= lh;
            }
            y -= 5.0;
            TagEndParagraph(tagged);
            return;
        }
        const std::vector<std::vector<StyledSpan>> lines = WrapStyled(text, width, bodySize);
        if (math.Active()) {
            RenderMathLines(lines, x, width, align);
        } else {
            if (rtl != nullptr) lh = RightLines(lh, bodySize);
            for (const auto& line : lines) {
                Ensure(lh);
                double cursor = x + AlignShift(width, MathLineWidth(line, bodySize, false), align);
                const double baseline = y - bodySize;
                if (rtl != nullptr && tags != nullptr) {
                    PaintReadSpans(line, cursor, baseline);
                    y -= lh;
                    continue;
                }
                for (const StyledSpan& span : line) {
                    TagLinkRun(span.url);
                    const double spanWidth = TextWidth(SpanFont(span.bold, span.italic), span.text, bodySize);
                    if (span.code) CodeBackground(cursor, y, spanWidth, lineHeight, span.text, bodySize, textColors->codeFill);
                    const std::string_view color =
                        span.url.empty() ? (span.code ? textColors->code : textColors->text) : linkColor;
                    if (span.decor & Internal::kDecorMark) PaintDecor(cursor, baseline, spanWidth, bodySize, span.text, true, color);
                    PaintSpanText(cursor, baseline, bodySize, span.text, color, span.bold, span.italic, span.strike);
                    if (span.decor & Internal::kDecorUnderline) {
                        PaintDecor(cursor, baseline, spanWidth, bodySize, span.text, false, color);
                    }
                    AddLink(cursor, baseline, spanWidth, bodySize, span.url);
                    cursor += spanWidth;
                }
                y -= lh;
            }
        }
        y -= 5.0;
        TagEndParagraph(tagged);
    }

    // An alert's title, bold in the colour of its bar: its kind, or an Obsidian callout's own title, wrapped.
    RAYOMD_COLD void RenderAlertTitle(const Block& block) {
        const std::string_view title = kAlertTitles[block.alert];
        const int tagged = TagBegin(Internal::StructType::P);
        double pitch = lineHeight;
        if (rtl != nullptr) rtl->textRight = RunsFromRight(block.text, rtl->textRight);     // on the panel's side in any case
        if (t_emoji != nullptr && block.text.find(Internal::kEmojiMark) != std::string::npos) {
            RenderMarkedTitle(block.text);
            TagEnd(tagged);
            return;
        }
        const std::vector<std::wstring> lines =
            WrapLines(block.text.empty() ? std::wstring(title.begin(), title.end()) : Utf8ToWide(block.text), textW, bodySize, true);
        if (rtl != nullptr) pitch = RightLines(lineHeight, bodySize);
        for (const std::wstring& line : lines) {
            Ensure(pitch);
            PaintSpanText(margin, y - bodySize, bodySize, line, panel->bar, true, false, false);
            y -= pitch;
        }
        TagEnd(tagged);
    }

    // The title of an Obsidian callout that has emoji.
    RAYOMD_COLD void RenderMarkedTitle(const std::string& title) {
        math.Clear();
        const auto lines = WrapMathText(Internal::WithMarksIn(title, Internal::kMathTextOpen, Internal::kMathTextClose), textW, bodySize, true);
        const double pitch = rtl != nullptr ? RightLines(lineHeight, bodySize) : lineHeight;
        for (const std::vector<StyledSpan>& line : lines) {
            Ensure(pitch);
            PaintMathTextLine(line, margin, y - bodySize, bodySize, panel->bar, true);
            y -= pitch;
        }
        math.Clear();
    }

    // A ```mermaid fence as its diagram (ImageRegistry::AddDiagram), centred, as large as it was
    // laid out unless the page is smaller; a figure under PDF/UA whose alt text is its source.
    // False when it cannot be drawn: RenderCode shows the source.
    RAYOMD_COLD bool FitDiagram(const Block& block, int& index, double& w, double& h) {
        std::string utf8;
        if (images == nullptr || !images->DocumentDiagram(ImagePath(block.text, utf8), index)) return false;
        const PdfImage& image = images->Get(index);
        const double scale = std::min(1.0, std::min(textW / (image.width * 0.75), MaxImageHeight(block) / (image.height * 0.75)));
        w = image.width * 0.75 * scale;
        h = image.height * 0.75 * scale;
        return true;
    }
    RAYOMD_COLD bool RenderDiagram(const Block& block) {
        int index = -1;
        double w = 0.0, h = 0.0;
        if (!FitDiagram(block, index, w, h)) return false;
        Ensure(h + 10.0);
        const double x = margin + (textW - w) / 2.0;
        const int tagged = tags != nullptr ? TagFigure(block.text, std::string(), x, y - h, x + w, y) : -1;
        DrawImage(index, x, y, w, h);
        if (tags != nullptr) {
            tags->End(tagged);
            tags->SetArtifacts(false);
        }
        y -= h + 10.0;
        return true;
    }

    void RenderCode(const Block& block) {
        if (block.codeLanguage == Internal::kMermaidCode && RenderDiagram(block)) return;
        const int tagged = TagBegin(Internal::StructType::Code);
        if (tagged >= 0) tags->SetBlockPlacement(tagged);
        const std::string_view text = CodeLines(block.text);
        if (memchr(text.data(), '\t', text.size()) != nullptr) RenderTabbedCode(text, block.codeLanguage);
        else RenderCodeText(text, block.codeLanguage);
        TagEnd(tagged);
    }
    RAYOMD_COLD void RenderTabbedCode(std::string_view text, uint8_t language) {
        RenderCodeText(ExpandCodeTabs(text, false), language);
    }
    double CodeAdvance(wchar_t ch, double size) const { return CodepointWidth(font, (uint16_t)ch, size * 0.001); }
    // Code without tabs (ExpandCodeTabs) or the last line's end (CodeLines).
    void RenderCodeText(std::string_view text, uint8_t language) {
        if (rtl != nullptr && RenderRightCode(text, language)) return;
        if (Highlighted(language) && highlightCode) {
            RenderHighlightedCode(text, language);
            return;
        }
        // SplitLines' lines, read where they are, as in RenderHighlightedCode: the block decoded once.
        std::string_view body(text);
        if (body.size() >= 3 && memcmp(body.data(), "\xEF\xBB\xBF", 3) == 0) body.remove_prefix(3);
        std::wstring wide = Utf8ToWide(body);
        double size = 9.5;
        double lh = size * 1.35;
        double x = margin + 8.0;
        double width = textW - 16.0;
        const double scale = size * 0.001;
        const CodeBlockText blockText(margin, textW, lh, x);
        bool first = true;
        for (size_t start = 0;;) {
            size_t end = wide.find(L'\n', start);
            const bool last = end == std::wstring::npos;
            if (last) end = wide.size();
            const size_t lineEnd = end > start && wide[end - 1] == L'\r' ? end - 1 : end;
            const auto draw = [&](size_t from, size_t to) {
                CodeTile(lh, first, documentColors.codeTile, blockText);
                // DrawTextLine's line in the colour of plain code, one run.
                Ensure(lh);
                const CodeRun plain{ static_cast<uint32_t>(to - from), 0 };
                PaintCodeLine(blockText, y - size, size, std::wstring_view(wide.data() + from, to - from), &plain, 1);
                y -= lh;
            };
            double lineWidth = 0.0;
            size_t at = start;
            for (; at < lineEnd; at++) {
                lineWidth += CodepointWidth(font, (uint16_t)wide[at], scale);
                if (lineWidth > width && at > start) break;
            }
            if (at == lineEnd) {
                draw(start, lineEnd);
            } else {
                RenderLongCodeLine(*this, std::wstring_view(wide).substr(start, lineEnd - start), nullptr, documentColors.codeTile,
                    first, blockText, size, lh, width);
            }
            if (last || BuildCancelled()) break;
            start = end + 1;
        }
        y -= 8.0;
    }

    // Code with text from the right in it, else false: the lines, rows and colours that RenderCodeText and
    // RenderHighlightedCode give it, each row put in order, from the left.
    RAYOMD_COLD bool RenderRightCode(std::string_view source, uint8_t language) {
        if (source.size() >= 3 && memcmp(source.data(), "\xEF\xBB\xBF", 3) == 0) source.remove_prefix(3);
        const std::wstring wide = Utf8ToWide(source);
        Internal::RightText& text = rtl->text;
        if (text.Plain(wide)) return false;
        std::vector<uint8_t> classes(wide.size(), (uint8_t)Internal::kCodePlain);
        const bool coloured = Highlighted(language) && highlightCode;
        if (coloured) {
            std::string narrow(wide.size(), '\x80');
            for (size_t at = 0; at < wide.size(); at++) {
                if (wide[at] < 0x80) narrow[at] = (char)wide[at];
            }
            Internal::ClassifyCode(language, narrow, classes.data());
        }
        const double size = 9.5;
        const double lh = size * 1.35;
        const double width = textW - 16.0;
        const double blank = CodeAdvance(L' ', size);
        const CodeBlockText blockText(margin, textW, lh, margin + 8.0);
        bool first = true;
        std::wstring line;
        std::vector<uint8_t> lineClasses;
        for (size_t start = 0;;) {
            size_t end = wide.find(L'\n', start);
            const bool last = end == std::wstring::npos;
            if (last) end = wide.size();
            const size_t lineEnd = end > start && wide[end - 1] == L'\r' ? end - 1 : end;
            const std::string_view tile = Internal::CodeLineTile(lineEnd > start ? classes[start] : (uint8_t)Internal::kCodePlain);
            // Each token a piece, whose codes keep its class, and on its own: tokens follow each other from the left, whatever
            // letters they have (rule HL4 of the algorithm), but the words of a comment or a string as in any text. Where
            // no token is known the whole line is such text.
            text.Begin(false);
            std::vector<uint8_t> pieces;
            const auto letter = [](wchar_t ch) { return ch >= 0x80 || ch == L'_' || (ch >= L'0' && ch <= L'9') || (((ch | 0x20) >= L'a') && ((ch | 0x20) <= L'z')); };
            for (size_t at = start; at < lineEnd;) {
                const uint8_t kind = classes[at];
                const bool words = !coloured || kind == Internal::kCodeComment || kind == Internal::kCodeString;
                size_t to = at + 1;
                while (to < lineEnd && classes[to] == kind && (words || letter(wide[to]) == letter(wide[at]))) to++;
                text.Add(std::wstring_view(wide).substr(at, to - at), 0, coloured ? (uint8_t)Internal::RightText::kCode : (uint8_t)0);
                pieces.push_back(kind);
                at = to;
            }
            text.Resolve();
            line.clear();
            lineClasses.clear();
            for (size_t piece = 0; piece < pieces.size(); piece++) {
                line += text.Codes(piece);
                lineClasses.resize(line.size(), pieces[piece]);
            }
            size_t indent = 0;
            while (indent < line.size() && line[indent] == L' ') indent++;
            if ((double)indent * blank > width * 0.5) indent = 0;
            for (size_t from = 0; from < line.size() || from == 0;) {
                const size_t before = from == 0 ? 0 : indent;
                double used = (double)before * blank;
                size_t to = from;
                for (; to < line.size(); to++) {
                    const double advance = CodeAdvance(line[to], size);
                    if (to > from && used + advance > width) break;
                    used += advance;
                }
                if (to < line.size()) to = CodeRowEnd(line.data(), from, to);
                text.PutBlanks(before, line.empty() ? (uint8_t)0 : lineClasses[from]);
                for (size_t at = from; at < to;) {
                    size_t next = at + 1;
                    while (next < to && lineClasses[next] == lineClasses[at]) next++;
                    text.Put(std::wstring_view(line).substr(at, next - at), lineClasses[at]);
                    at = next;
                }
                CodeTile(lh, first, !tile.empty() ? tile : documentColors.codeTile, blockText);
                Ensure(lh);
                double x = blockText.xValue;
                for (const Internal::RightText::Part& part : text.EndLine(false)) {
                    const std::wstring_view shown = text.Shown(part);
                    PaintText(x, y - size, size, shown, Internal::CodeColor(Internal::kCodeColorOfClass[part.tag]));
                    x += TextWidth(font, shown, size);
                }
                y -= lh;
                for (from = to; from < line.size() && line[from] == L' ';) from++;
                if (line.empty() || BuildCancelled()) break;
            }
            if (last || BuildCancelled()) break;
            start = end + 1;
        }
        y -= 8.0;
        return true;
    }

    // Makes room for a line of code `lh` high and draws its tile. The first line of a block on a
    // page has one that reaches 3 points above it, the others one that starts at their top, below
    // the descenders of the line before: drawn over them, it hid underscores. Each tile reaches 2
    // points into the next, so that the block is one tint. Out of line: written into RenderCode,
    // it moved GCC's inlining of hot calls elsewhere (+0.3 % on baseline.md).
    RAYOMD_SHARED void CodeTile(double lh, bool& first, std::string_view color, const CodeBlockText& block) {
        const size_t pages = pageStarts.size();
        Ensure(lh + 4.0);
        if (pageStarts.size() != pages) first = true;
        const double pad = first ? 3.0 : 0.0;
        // DrawRect(margin, y + pad, textW, lh + 2.0 + pad, color), with all but the
        // bottom formatted once a block.
        if (tags != nullptr) tags->Artifact();
        TailWriter out(content, 24 + color.size() + kOperandBytes * 4);
        out.Lit("q ");
        out.Short(color);
        out.Lit(" rg ");
        out.Fixed(block.left);
        out.Lit(" ");
        out.Fixed((y + pad) - (lh + 2.0 + pad));
        out.Lit(" ");
        out.Fixed(block.width);
        out.Lit(" ");
        out.Fixed(first ? block.firstHeight : block.height);
        out.Lit(" re f Q\n");
        first = false;
    }

    // A fenced block in a language the lexer knows (Block::codeLanguage): RenderCode's lines and
    // tiles, each run of characters in the colour of its token class; a diff's added and removed
    // lines on tinted tiles. RenderCode decodes each line; here the lexer reads the whole block at
    // once, with each UTF-16 unit above ASCII as one byte from 0x80, which it takes for a letter,
    // so that the classes are those of the units drawn. Out of line, but not cold: it runs for
    // every character of the code, and a cold function is optimized for size.
    RAYOMD_SHARED void RenderHighlightedCode(std::string_view text, uint8_t language) {
        std::string_view body(text);
        if (body.size() >= 3 && memcmp(body.data(), "\xEF\xBB\xBF", 3) == 0) body.remove_prefix(3);   // as SplitLines
        std::wstring& wide = codeWide;
        // The bytes the lexer reads, a unit of `wide` each: its line feeds are found there, in a
        // quarter of the bytes.
        std::string_view narrow = body;
        // The widest advance a unit of an ASCII block can have: a line no longer than the width
        // over it is drawn whole without summing its units (0 for other blocks: always summed).
        uint64_t widest = 0;
        if (IsAllAscii(body)) {
            // The lexer reads the block as it is; the units drawn are its bytes.
            wide.resize(body.size());
            for (size_t at = 0; at < body.size(); at++) wide[at] = (wchar_t)(unsigned char)body[at];
            codeClasses.resize(body.size());
            Internal::ClassifyCode(language, body, codeClasses.data());
            if (codeWidest == 0) {
                for (uint32_t unit = 0; unit < 0x80; unit++) codeWidest = std::max(codeWidest, font.CodepointWidth(unit));
            }
            widest = codeWidest;
        } else {
            wide.resize(body.size());
            wide.resize((size_t)(WriteUtf8Wide(&wide[0], body) - wide.data()));
            codeText.resize(wide.size());
            for (size_t at = 0; at < wide.size(); at++) {
                codeText[at] = wide[at] < 0x80 ? (char)wide[at] : '\x80';
            }
            codeClasses.resize(wide.size());
            Internal::ClassifyCode(language, codeText, codeClasses.data());
            narrow = codeText;
        }
        const double size = 9.5;
        const double lh = size * 1.35;
        const double x = margin + 8.0;
        const double width = textW - 16.0;
        const double scale = size * 0.001;
        const CodeBlockText blockText(margin, textW, lh, x);
        bool first = true;
        // A line narrower than `width` is drawn whole, any other in rows (RenderLongCodeLine, whose sums
        // are at most a line's exact width times 1 + 1e-9). Summing stops past limitUnits, where no
        // line that fits can end.
        const uint64_t limitUnits = width > 0.0 ? (uint64_t)(width / scale) + 1 : 0;
        for (size_t start = 0;;) {
            size_t end = narrow.find('\n', start);
            const bool last = end == std::string_view::npos;
            if (last) end = wide.size();
            const size_t lineEnd = end > start && wide[end - 1] == L'\r' ? end - 1 : end;   // as SplitLines
            const std::string_view tile = Internal::CodeLineTile(lineEnd > start ? codeClasses[start] : (uint8_t)Internal::kCodePlain);
            auto draw = [&](size_t from, size_t to) {
                CodeTile(lh, first, !tile.empty() ? tile : documentColors.codeTile, blockText);
                const std::wstring_view shown(wide.data() + from, to - from);
                const size_t runCount = SplitCodeRuns(shown.data(), shown.size(), codeClasses.data() + from, codeRuns);
                PaintCodeLine(blockText, y - size, size, shown, codeRuns.data(), runCount);
                y -= lh;
            };
            bool whole = false;
            const size_t count = lineEnd - start;
            if (count < 1000000) {
                // A line of at most `count` units of `widest` is not wider: units <= count * widest.
                if (widest != 0 && (double)(count * widest) * scale * (1.0 + 1e-9) < width) {
                    whole = true;
                } else {
                    uint64_t units = 0;
                    size_t at = start;
                    for (; at < lineEnd && units <= limitUnits; at++) units += font.CodepointWidth((uint16_t)wide[at]);
                    whole = at == lineEnd && (double)units * scale * (1.0 + 1e-9) < width;
                }
            }
            if (whole) {
                draw(start, lineEnd);
            } else {
                RenderLongCodeLine(*this, std::wstring_view(wide).substr(start, count), codeClasses.data() + start,
                    !tile.empty() ? tile : documentColors.codeTile, first, blockText, size, lh, width);
            }
            if (last || BuildCancelled()) break;
            start = end + 1;
        }
        y -= 8.0;
    }

    // A line of code from the block's left edge (CodeBlockText): one text object with each of its
    // `runCount` runs after its colour, which for one run is the text object PaintText writes.
    // Tagged, a line of one colour is PaintText's, which marks it as content.
    RAYOMD_SHARED void PaintCodeLine(const CodeBlockText& block, double baseline, double size, std::wstring_view text,
        const CodeRun* runs, size_t runCount) {
        if (tags != nullptr) {
            if (runCount == 1) {
                PaintText(block.xValue, baseline, size, text, Internal::CodeColor(runs[0].color));
                return;
            }
            tags->Content();
        }
        TailWriter w(content, 64 + kOperandBytes * 3 + text.size() * 4 + runCount * 32);
        size_t begin = 0;
        for (size_t index = 0; index < runCount; index++) {
            const CodeRun& run = runs[index];
            const std::string_view color = Internal::CodeColor(run.color);
            if (index == 0) {
                w.Lit("q ");
                w.Short(color);
                w.Lit(" rg BT /F1 ");
                w.Fixed(sizeMemo.Get(size));
                w.Lit(" Tf 1 0 0 1 ");
                w.Fixed(block.x);
                w.Lit(" ");
                w.Fixed(baseline);
                w.Lit(" Tm ");
            } else {
                w.Short(color);
                w.Lit(" rg ");
            }
            w.cursor = WriteCidText(w.cursor, font, text.substr(begin, run.end - begin), usedCids);
            w.Lit(" Tj ");
            begin = run.end;
        }
        w.Lit("ET Q\n");
    }

    // A book's title, or a part's, alone on a page and centred a little above its middle, as a
    // level-1 heading is drawn; with `mark` its bookmark (RenderBook).
    RAYOMD_COLD void RenderTitlePage(const std::string& text, bool mark) {
        RenderPageBreak();
        const double size = kHeadingSizes[1];
        const TtfFont& titleFont = SpanFont(multiFace, false);
        if (rtl != nullptr) rtl->textRight = RunsFromRight(text, rtl->fromRight);
        const std::vector<std::wstring> lines = WrapLines(Utf8ToWide(text), textW, size, multiFace);
        // A long page puts the nominal page at its top and keeps it whole; `top` is 0 on others.
        const double top = pageH - fitH;
        y = top + std::min(fitH - margin, fitH * 0.6 + (double)lines.size() * size * 1.35 * 0.5);
        const int tagged = tags != nullptr ? tags->BeginHeading(1) : -1;
        if (mark) MarkHeading(1, text, 0.0);
        for (const std::wstring& line : lines) {
            DrawTextLine((pageW - TextWidth(titleFont, line, size)) * 0.5, size, line, headingColor, multiFace);
        }
        TagEnd(tagged);
        if (pageBottoms != nullptr) y = std::min(y, top + margin);
    }

    // An entry of the table of contents with formulas, typeset as in its heading; `last` is where it ends.
    RAYOMD_MATH_COLD void RenderContentsFormulas(const std::string& text, double x, double width, bool bold, const SharedUrl& link,
        ContentsLine& last) {
        const double lh = bodySize * 1.35;
        math.Clear();
        for (const auto& line : WrapMathText(text, width, bodySize, bold)) {
            const MathLineExtent extent = MeasureMathLine(math, line, bodySize, lh);
            Ensure(lh + extent.above + extent.below);
            y -= extent.above;
            const double baseline = y - bodySize;
            const double used = MathLineWidth(line, bodySize, bold);
            PaintMathTextLine(line, x, baseline, bodySize, documentColors.body.text, bold);
            AddLink(x, baseline, used, bodySize, link);
            last = { last.entry, pageStarts.size() - 1, baseline, x + used };
            y -= lh + extent.below;
        }
        math.Clear();
    }

    // The table of contents (contents.h), once: a title, then each entry indented by its level and
    // linked to its heading, the top level in bold with room above it. The page numbers come later
    // (ContentsNumbers), so the entries' text ends 2.55 em before the right margin.
    RAYOMD_COLD void RenderContents() {
        if (contents == nullptr || contents->empty() || !contentsLines.empty()) return;
        const double titleSize = kHeadingSizes[1];
        if (y < pageTop - 4.0) y -= 12.0;
        Ensure(titleSize * 1.35 + lineHeight * 2.0);
        // Tagged, a TOC whose Caption is the title, and an entry a TOCI with a Reference to its
        // heading's Link; the dots and page numbers, drawn later in streams of their own, are
        // artifacts.
        const int tagged = TagBegin(Internal::StructType::TOC);
        const int caption = TagBegin(Internal::StructType::Caption);
        DrawTextLine(margin, titleSize, std::wstring(L"Contents"), headingColor, multiFace);
        TagEnd(caption);
        y -= 8.0;
        const double em = bodySize;
        const double lh = bodySize * 1.35;
        contentsLines.resize(contents->size());
        for (size_t index = 0; index < contents->size(); index++) {
            const Internal::ContentsEntry& entry = (*contents)[index];
            const bool top = entry.level == 1;
            if (top && index > 0) y -= em * 0.5;
            const double x = margin + (entry.level - 1) * 1.5 * em;
            char url[24] = "#\x01";
            const SharedUrl link(std::string_view(url, (size_t)(std::to_chars(url + 2, url + sizeof(url), index).ptr - url)));
            ContentsLine& last = contentsLines[index];
            last = { index, pageStarts.size() - 1, y - bodySize, x };
            const int item = TagBegin(Internal::StructType::TOCI);
            TagBegin(Internal::StructType::Reference);
            TagBegin(Internal::StructType::Link);
            const double width = margin + textW - x - 2.55 * em;
            if (rtl != nullptr) rtl->textRight = RunsFromRight(entry.text, rtl->fromRight);   // on the document's side
            if (HasFormulas(entry.text)) {
                RenderContentsFormulas(entry.text, x, width, top, link, last);
                TagEnd(item);
                continue;
            }
            const TtfFont& entryFont = SpanFont(top, false);
            const std::vector<std::wstring> lines = WrapLines(Utf8ToWide(entry.text), width, bodySize, top);
            if (rtl != nullptr && index == 0) y -= RightRise(bodySize);
            for (const std::wstring& line : lines) {
                Ensure(lh);
                const double baseline = y - bodySize;
                const double used = TextWidth(entryFont, line, bodySize);
                PaintSpanText(x, baseline, bodySize, line, documentColors.body.text, top, false, false);
                AddLink(x, baseline, used, bodySize, link);
                last = { index, pageStarts.size() - 1, baseline, x + used };
                y -= rtl != nullptr ? RightPitch(lh, bodySize) : lh;
            }
            TagEnd(item);
        }
        y -= 5.0;
        TagEnd(tagged);
    }

    // Text at (x, baseline) in the body size, appended to `out`, a stream of its own; `spacing` is
    // added after each character (Tc), and `bold` is the bold face, or draws it twice, a little
    // apart, as PaintText does.
    RAYOMD_COLD void AppendOverlayText(std::string& out, double x, double baseline, std::wstring_view text,
        std::string_view color, bool bold, double spacing) {
        const FaceChoice choice = multiFace ? ChooseFace(bold, false) : FaceChoice{ 0, bold, false };
        TailWriter w(out, 128 + color.size() + kOperandBytes * 6 + CidTextBytes(text) * 2);
        w.Lit("q ");
        w.Bytes(color);
        w.Lit(" rg BT ");
        w.Bytes(kFaceFonts[choice.face], 4);
        w.Fixed(bodySize);
        w.Lit(" Tf ");
        if (spacing > 0.0) {
            w.Fixed(spacing);
            w.Lit(" Tc ");
        }
        w.Lit("1 0 0 1 ");
        w.Fixed(x);
        w.Lit(" ");
        w.Fixed(baseline);
        w.Lit(" Tm ");
        const char* shown = w.cursor;
        w.cursor = WriteCidText(w.cursor, FaceFont(choice.face), text, FaceCids(choice.face));
        const size_t shownSize = (size_t)(w.cursor - shown);
        w.Lit(" Tj");
        if (choice.fauxBold) {
            w.Lit(" 1 0 0 1 ");
            w.Fixed(x + 0.28);
            w.Lit(" ");
            w.Fixed(baseline);
            w.Lit(" Tm ");
            w.Bytes(shown, shownSize);
            w.Lit(" Tj");
        }
        w.Lit(" ET Q\n");
    }

    void RenderMath(const std::string& text) {
        RenderDisplayMath(text);
    }

    // Display math: one unbreakable formula, centred in the available width.
    // A formula that is empty or does not fit the page even at half size is shown as its source.
    RAYOMD_MATH_COLD void RenderDisplayMath(const std::string& tex) {
        const double maxHeight = fitH - pageMargin * 2.0 - kDisplayMathAbove - 3.0;
        MathFormula formula;
        math.MarkLaidOut();
        const bool fits = LayoutMathToFit(tex, bodySize, true, false, textW, maxHeight, &mathFallback, formula);
        // The mark of an emoji was not parsed, so this is another formula's parse; the build is given up, as no box takes the mark.
        const int tagged = tags != nullptr ? tags->BeginFormula(tex, true, MathFormula::LastParse()) : -1;
        if (!fits) {
            RenderMathSource(tex);
            TagEnd(tagged);
            return;
        }
        const double total = kDisplayMathAbove + formula.Ascent() + formula.Descent();
        Ensure(total + 2.0);
        if (tags != nullptr) tags->Content();
        formula.Emit(content, margin + (textW - formula.Width()) * 0.5, y - kDisplayMathAbove - formula.Ascent(),
            textColors->text, math.GlyphUse());
        math.MarkUsed();
        y -= total;
        y -= kDisplayMathBelow;
        TagEnd(tagged);
    }

    // The pre-math rendering of a formula block: its source in a tinted box.
    RAYOMD_MATH_COLD void RenderMathSource(const std::string& text) {
        std::vector<std::string> raw = SplitLines(text);
        double size = 10.5;
        double pitch = size * 1.35;   // what DrawTextLine advances by
        double x = margin + 12.0;
        double width = textW - 24.0;
        bool first = true;
        for (const auto& rawLine : raw) {
            std::wstring wide = Utf8ToWide(rawLine);
            for (const auto& line : WrapCodeLine(font, wide, width, size)) {
                size_t pageCount = pageStarts.size();
                Ensure(pitch + 8.0);
                if (pageStarts.size() != pageCount) first = true;
                // One tile per line, flush with its neighbours, so the tint never covers text.
                double pad = first ? 4.0 : 0.0;
                DrawRect(margin, y + pad, textW, pitch + pad, documentColors.sourceTile);
                DrawTextLine(x, size, rtl != nullptr ? rtl->text.Line(line, 0, 0) : line, "0.10 0.10 0.10");
                first = false;
            }
        }
        DrawRect(margin, y, textW, 4.0, documentColors.sourceTile);
        y -= 12.0;
    }

    // How wide text is beside Helvetica, which TableColumns measures with: by the letters and digits.
    static constexpr bool kByteText = false;
    // The most a line of a cell takes.
    double MostCellLine() const { return rtl != nullptr ? kCellSize * 4.0 : kCellLine; }
    double textScale = 0.0;
    double TextScale() { return textScale != 0.0 ? textScale : MeasureTextScale(); }
    RAYOMD_COLD double MeasureTextScale() {
        constexpr std::string_view kSample = "abcdefghijklmnopqrstuvwxyz0123456789";
        const double regular = TextWidth(font, std::wstring(kSample.begin(), kSample.end()), 1.0) /
            Internal::StandardTextWidth(kSample, 1.0, Internal::StandardTextFont::Regular);
        const double bold = TextWidth(SpanFont(true, false), std::wstring(kSample.begin(), kSample.end()), 1.0) /
            Internal::StandardTextWidth(kSample, 1.0, Internal::StandardTextFont::Bold);
        return textScale = std::max({ regular, bold, 0.5 });
    }
    // The columns of a table, which a heading right before it may have measured already (LeadRoom).
    std::vector<TableColumn> measuredColumns;
    const Block* measuredTable = nullptr;
    std::vector<TableColumn> TakeTableColumns(const Block& block) {
        if (rtl != nullptr) return RightTableColumns(block);
        if (measuredTable != &block) return MeasureTableColumns(*this, block.rows);
        measuredTable = nullptr;
        return std::move(measuredColumns);
    }
    // The first column of a table that runs from the right stands there.
    RAYOMD_COLD std::vector<TableColumn> RightTableColumns(const Block& block) {
        measuredTable = nullptr;
        std::vector<TableColumn> columns = MeasureTableColumns(*this, block.rows);
        for (TableColumn& column : columns) {
            if (rtl->textRight) column = TableColumn(margin * 2.0 + textW - column.x - column.width, column.width, column.text);
        }
        return columns;
    }

    void RenderTable(const Block& block) {
        const Internal::TableRows& rows = block.rows;
        if (rows.empty()) return;

        const size_t columns = rows.Columns();

        const std::vector<TableColumn> layout = TakeTableColumns(block);
        double tableWidth = textW;
        constexpr double size = kCellSize, pad = kCellPad;
        double lh = kCellLine, above = 0.0;     // more in a row from the right whose letters need it
        // Grows rarely (to the widest table); a new vector keeps resize code out of the binary.
        if (tableCells.size() < columns) tableCells = std::vector<StyledRuns>(columns);

        Ensure(LeadRoom<Renderer>::Table(*this, block, layout));
        y -= 3.0;
        TagTableBegin(rows.size());
        // A table that goes on to a new page repeats its header row there, unless it and the row
        // that moved do not fit a page together: the loop draws row 0 again, then that row.
        double headerHeight = 0.0;  // the header row's height; 0 when it was cut into slices
        size_t resumeRow = 0;       // the row to draw after a repeated header row, or 0
        for (size_t r = 0; r < rows.size(); r++) {
            if (BuildCancelled()) break;
            size_t maxLines = 1;
            wrapBold = multiFace && r == 0;     // a theme's bold face draws the header row
            for (size_t c = 0; c < columns; c++) {
                tableCells[c].align = rows.Align(c);
                WrapStyledInline(rows[r][c], layout[c].text, size, tableCells[c]);
                maxLines = std::max(maxLines, tableCells[c].lineEnds.size());
            }
            wrapBold = false;
            if (rtl != nullptr) {
                const MathLineExtent more = TakeRightRow();
                above = more.above;
                lh = kCellLine + above + more.below;
            }

            // A row taller than a page is drawn in slices, each with cell borders of its own.
            size_t first = 0;
            size_t count = maxLines;
            double rowHeight = maxLines * lh + pad * 2.0;
            if (rowHeight + 5.0 > pageRoom) {
                count = TallTableRowSlice(first, maxLines, lh, pad);
            } else if (r == 0) {
                // The header row keeps a line of the next row with it.
                headerHeight = rowHeight;
                Ensure(rowHeight + 5.0 + (rows.size() > 1 ? lh + pad * 2.0 : 0.0));
            } else if (y - rowHeight - 5.0 < textBottom) {
                NewPage();
                if (headerHeight > 0.0 && headerHeight + rowHeight + 5.0 <= pageRoom) {
                    resumeRow = r;
                    r = static_cast<size_t>(-1);
                    continue;
                }
            }
            TagTableRowStart(r, columns, r == 0 && resumeRow != 0);
            for (;;) {
                rowHeight = count * lh + pad * 2.0;
                double top = y;
                if (r == 0) DrawRect(margin, top, tableWidth, rowHeight, documentColors.tableFill);
                const CellBorderText border(top, rowHeight, documentColors.cellStroke);
                for (size_t c = 0; c < columns; c++) {
                    const TableColumn& column = layout[c];
                    TableStroke(column, border);

                    TagCell(c, true);
                    const StyledRuns& cellRuns = tableCells[c];
                    const int align = cellRuns.align;
                    const size_t end = std::min(cellRuns.lineEnds.size(), first + count);
                    for (size_t lineIdx = first; lineIdx < end; lineIdx++) {
                        const size_t runBegin = lineIdx == 0 ? 0 : cellRuns.lineEnds[lineIdx - 1];
                        const size_t runEnd = cellRuns.lineEnds[lineIdx];
                        double tx = column.x + pad;
                        if (align == 0 || align == 1) {
                            double lineWidth = 0.0;
                            for (size_t run = runBegin; run < runEnd; run++) {
                                const StyledRun& piece = cellRuns.runs[run];
                                lineWidth += TextWidth(SpanFont(piece.bold || r == 0, piece.italic), cellRuns.Text(piece), size);
                            }
                            if (align == 0) tx = column.x + (column.width - lineWidth) * 0.5;
                            else tx = column.x + column.width - pad - lineWidth;
                        }

                        double baseline = top - above - pad - size - (lineIdx - first) * lh;
                        PaintStyledRuns(cellRuns, runBegin, runEnd, tx, top - above - pad - (lineIdx - first) * lh, baseline, size,
                            kCellLine, r == 0 ? documentColors.headerCell : documentColors.cell, r == 0);
                    }
                    TagCell(c, false);
                }

                y -= rowHeight;
                first += count;
                if (first == maxLines) break;
                count = TallTableRowSlice(first, maxLines, lh, pad);
            }
            TagTableRowEnd();
            if (resumeRow != 0) {
                r = resumeRow - 1;
                resumeRow = 0;
            }
        }
        TagTableEnd();
        y -= 9.0;
    }

    // How many lines of a table row taller than a page go on this page from line `first` on:
    // as many as fit, at least one. The rest of a row, or a row with no room left here, goes
    // on a new page. Drawing stays in RenderTable, so this rare path adds no caller to the
    // helpers the table loop inlines.
    RAYOMD_COLD size_t TallTableRowSlice(size_t first, size_t lineCount, double lh, double pad) {
        auto fitting = [&]() {
            const double room = y - textBottom - 5.0 - pad * 2.0;
            return room >= lh ? static_cast<size_t>(room / lh) : size_t(0);
        };
        if (first > 0) NewPage();
        size_t fit = fitting();
        if (fit == 0) {
            NewPage();
            fit = std::max<size_t>(1, fitting());
        }
        return std::min(fit, lineCount - first);
    }

    void RenderRule() {
        Ensure(18.0);
        y -= 5.0;
        TagArtifact();
        std::string& c = content;
        c += "q ";
        c += ruleColor;
        c += " RG 0.8 w ";
        AppendF(c, margin);
        c += " ";
        AppendF(c, y);
        c += " m ";
        AppendF(c, margin + textW);
        c += " ";
        AppendF(c, y);
        c += " l S Q\n";
        y -= 13.0;
    }

    // PdfPageSize::autoHeight (StartLongPages, after the first page began): pages kMaxPageSide
    // high, fullH, from their top, pageH, at kLongPageTop to below 0 (long_page.h), so that the
    // bottom limit is a margin above kLongPageTop - kMaxPageSide; their content fitted to the
    // nominal height, fitH, which ResolvePageSize gave as the height; and the bottom of each
    // finished page's box noted (EndLongPage, from NewPage). For fixed sizes fullH and fitH are
    // pageH, and pageBottoms is null. Set by the constructor alone: a default value is one store
    // more there, which took StandardRenderer's out of BuildStandardPdfBytes (+3.3 KB).
    double fitH;
    double fullH;
    std::vector<double>* pageBottoms = nullptr;
    RAYOMD_COLD void StartLongPages() {
        fullH = Internal::kMaxPageSide;
        pageH = Internal::kLongPageTop;
        textBottom = margin + (pageH - fullH);
        pageTop = pageH - margin;
        pageRoom = fullH - margin * 2.0;
        y = pageTop;
        pageBottoms = Internal::LongPageBottoms();
    }
    RAYOMD_COLD void EndLongPage() { Internal::EndLongPage(*pageBottoms, y, margin); }
    RAYOMD_COLD const double* EndLongPages() {
        if (pageBottoms->size() < pageStarts.size()) EndLongPage();
        return pageBottoms->data();
    }
    // Page footnotes (PageNoteLayout): the buffers the paint paths share traded for the notes' own
    // (FootBuffers), so that the paragraph, table row or code block the page broke goes on. The
    // paragraph's and the table's runs trade places with the thread's kept ones (KeptBuffer), which
    // hold what the renderer brought when it started until it ends: no second destructor for them.
    RAYOMD_COLD void SwapFootBuffers(FootBuffers& spare) {
        paragraphRuns.Swap(KeptBuffer<StyledRuns>::Held());
        tableCells.swap(KeptBuffer<std::vector<StyledRuns>>::Held());
        mathTableCells.swap(*static_cast<std::vector<MathCell>*>(spare.mathTableCells));
        math.SwapItems(spare.math);
        codeText.swap(spare.codeText);
        codeWide.swap(spare.codeWide);
        codeClasses.swap(spare.codeClasses);
        codeRuns.swap(spare.codeRuns);
        std::swap(runLinkUrls, spare.runLinkUrls);
        if (rtl != nullptr) SwapWays();
    }
    // The notes' measuring layout (PageNoteCore::Measure) is untagged, counts no missing glyph
    // and starts no fallback probe: what it changes there goes back.
    static constexpr bool kTagged = true;
    RAYOMD_COLD void BeginMeasure(NoteMeasure& state) {
        state = { tags, probing, { usedCids.missing, 0, 0, 0 }, usedCids.missingBmp };
        for (int face = 1; face < 4; face++) state.missing[face] = faceCids[face - 1] ? faceCids[face - 1]->missing : 0;
        SetTags(nullptr);
        probing = false;
    }
    RAYOMD_COLD void EndMeasure(const NoteMeasure& state) {
        SetTags(state.tags);
        probing = state.probing;
        usedCids.missing = state.missing[0];
        usedCids.missingBmp = state.missingBmp;
        for (int face = 1; face < 4; face++) {
            if (faceCids[face - 1]) faceCids[face - 1]->missing = state.missing[face];
        }
    }
    // PDF/UA: a note at the foot of the page, a Note of the Document over the elements open.
    RAYOMD_COLD int TagBeginFootNote(size_t index) {
        if (tags == nullptr) return -1;
        const int note = tags->BeginUnder(0, Internal::StructType::Note);
        tags->MarkNote(note, static_cast<int>(index) + 1);
        return note;
    }
    RAYOMD_COLD void TagEndFootNote(int note) {
        if (tags != nullptr) tags->EndUnder(note);
    }
    PageNoteState* pageNotes = nullptr;   // while a document's notes go at the foot of its pages
    // The lowest y text may reach, which the bottom tests (Ensure, the tables') compare with: the
    // margin (on a long page a margin above its bottom, StartLongPages), nested blocks' as theirs
    // (Indent), and with page footnotes the room kept at the foot
    // of the page for its notes above it. A member of its own, not margin + a reserve: Ensure
    // inlines at about 60 sites and keeps its size.
    double textBottom = 0.0;
};

// Composite glyphs nested deeper than this fail (FreeType's limit): a font may chain each of its
// 65,535 glyphs to the next, which recursion would follow until the stack ran out.
constexpr int kMaxCompositeDepth = 16;

// Marks `glyph` and the components of a composite one in `include`, and lists each glyph it
// marks in `marked`; `depth` composites hold it.
static bool AddGlyphClosure(const TtfFont& font, uint16_t glyph, std::vector<uint8_t>& include,
    std::vector<uint16_t>& marked, int depth = 0) {
    if (glyph >= include.size() || depth > kMaxCompositeDepth) return false;
    if (include[glyph]) return true;
    include[glyph] = 1;
    marked.push_back(glyph);

    if ((size_t)glyph + 1 >= font.locaEntries) return true;
    uint32_t start = font.Loca(glyph);
    uint32_t end = font.Loca((size_t)glyph + 1);
    if (end <= start) return true;

    auto it = font.tables.find("glyf");
    if (it == font.tables.end()) return false;
    const TtfFont::Table& glyf = it->second;
    size_t glyphStart = (size_t)glyf.offset + start;
    size_t glyphEnd = (size_t)glyf.offset + end;
    if (glyphEnd > font.bytes.size() || glyphStart + 10 > glyphEnd) return false;

    int16_t contours = ReadS16(font.bytes, glyphStart);
    if (contours >= 0) return true;

    size_t off = glyphStart + 10;
    bool more = true;
    while (more) {
        if (off + 4 > glyphEnd) return false;
        uint16_t flags = ReadU16(font.bytes, off);
        uint16_t componentGlyph = ReadU16(font.bytes, off + 2);
        off += 4;
        if (!AddGlyphClosure(font, componentGlyph, include, marked, depth + 1)) return false;
        off += (flags & 0x0001) ? 4 : 2;
        if (flags & 0x0008) off += 2;
        else if (flags & 0x0040) off += 4;
        else if (flags & 0x0080) off += 8;
        more = (flags & 0x0020) != 0;
    }
    return off <= glyphEnd;
}

// Whether the glyph data and the tables a subset rewrites can be read: then a subset of the
// font is built, else the whole font is embedded with its own glyph ids.
static bool CanSubset(const TtfFont& font) {
    auto sized = [&](const char* tag, uint32_t size) {
        auto it = font.tables.find(tag);
        return it != font.tables.end() && it->second.length >= size;
    };
    return font.glyphCount != 0 && font.locaEntries >= (size_t)font.glyphCount + 1 && font.metricGlyphs >= font.glyphCount &&
        sized("glyf", 0) && sized("hmtx", 0) && sized("head", 54) && sized("hhea", 36) && sized("maxp", 6);
}

// The code of right-to-left text whose glyph `glyph` is, one the font does not have (RightText::Built); null for its own.
static const Internal::RightText::Code* BuiltGlyph(const TtfFont& font, uint16_t glyph) {
    return glyph < font.glyphCount || font.right == nullptr ? nullptr : font.right->Built(font.rightFace, glyph);
}

// Those of `used`, with the glyphs that draw them.
RAYOMD_COLD static void AddBuiltGlyphs(const TtfFont& font, const CidList& used, std::vector<uint8_t>& include, std::vector<uint16_t>& glyphs) {
    for (const uint16_t cid : used) {
        const uint16_t glyph = font.glyphForBmp[cid];
        const Internal::RightText::Code* const code = BuiltGlyph(font, glyph);
        if (code == nullptr) continue;
        glyphs.push_back(glyph);
        for (size_t part = 0; part < code->glyphCount; part++) AddGlyphClosure(font, font.right->GlyphsOf(*code)[part].id, include, glyphs);
    }
}

// The glyphs of the subset for `used`, by their ids in the font, which is also the order of
// their ids in the subset: .notdef, '?', the space, the glyph of every used CID and the
// components of composite glyphs. Listed as they are marked and then sorted: a document shows
// a few dozen of the font's thousands of glyphs.
static std::vector<uint16_t> SubsetGlyphs(const TtfFont& font, const CidList& used) {
    std::vector<uint8_t> include((size_t)font.glyphCount, 0);
    std::vector<uint16_t> glyphs;
    glyphs.reserve(used.size() + 8);
    AddGlyphClosure(font, 0, include, glyphs);
    AddGlyphClosure(font, font.GlyphFor('?'), include, glyphs);
    AddGlyphClosure(font, font.GlyphFor(' '), include, glyphs);
    for (uint16_t cid : used) AddGlyphClosure(font, font.GlyphFor(cid), include, glyphs);
    if (font.right != nullptr) AddBuiltGlyphs(font, used, include, glyphs);
    std::sort(glyphs.begin(), glyphs.end());
    return glyphs;
}

// The id in the subset of `glyphs` of the font's glyph `glyph`; .notdef when it is not in it.
static uint16_t SubsetGlyphId(const std::vector<uint16_t>& glyphs, uint16_t glyph) {
    auto it = std::lower_bound(glyphs.begin(), glyphs.end(), glyph);
    return it != glyphs.end() && *it == glyph ? (uint16_t)(it - glyphs.begin()) : 0;
}

// A subset font (SubsetGlyphs) before it is written: its tables, sorted by tag, and its size.
// The tables it keeps as they are point into the font; those it makes or changes are its own.
struct SubsetFontPlan {
    struct Table {
        char tag[4];
        std::string owned;            // the bytes of a table the subset makes or changes
        const char* data = nullptr;   // or those of a table it keeps, in the font
        size_t size = 0;
        bool isOwned = true;

        const char* Data() const { return isOwned ? owned.data() : data; }
        size_t Size() const { return isOwned ? owned.size() : size; }
    };
    std::vector<Table> tables;
    uint32_t sfntVersion = 0;
    size_t size = 0;
};

// What the composite glyphs built for right-to-left text need of maxp.
struct CompositeNeeds {
    uint32_t points = 0, contours = 0, parts = 0, depth = 0;
};

// A built glyph (BuiltGlyph) of a subset: a composite of the font's glyphs, or an empty one, with the width of its code.
RAYOMD_COLD static void AppendBuiltGlyph(const TtfFont& font, const Internal::RightText::Code& code, const std::vector<uint16_t>& glyphs,
    std::string& glyfData, std::string& hmtxData, CompositeNeeds& needs) {
    const size_t at = glyfData.size();
    const size_t glyf = font.glyfOffset;
    int box[4] = { INT16_MAX, INT16_MAX, INT16_MIN, INT16_MIN };
    uint32_t points = 0, contours = 0, parts = 0;
    size_t flags = 0;    // where those of the last part are
    for (size_t index = 0; index < code.glyphCount; index++) {
        const Internal::RightText::Glyph& part = font.right->GlyphsOf(code)[index];
        const size_t start = glyf + font.Loca(part.id), end = glyf + font.Loca((size_t)part.id + 1);
        if (end < start + 12) continue;    // nothing to draw
        if (parts == 0) glyfData.append(10, '\0');
        else glyfData[flags + 1] |= 0x20;    // more follow
        flags = glyfData.size();
        AppendU16(glyfData, 0x0003);         // offsets, as words
        AppendU16(glyfData, SubsetGlyphId(glyphs, part.id));
        AppendU16(glyfData, (uint16_t)part.x);
        AppendU16(glyfData, (uint16_t)part.y);
        parts++;
        for (int side = 0; side < 4; side++) {
            const int edge = ReadS16(font.bytes, start + 2 + (size_t)side * 2) + (side % 2 == 0 ? part.x : part.y);
            box[side] = side < 2 ? std::min(box[side], edge) : std::max(box[side], edge);
        }
        const int16_t own = ReadS16(font.bytes, start);
        if (own < 0) {
            needs.depth = 2;
            points = contours = 0xFFFF;    // of a composite: what the font's own take at most is not less
        } else if (own > 0) {
            contours += (uint32_t)own;
            points += (uint32_t)ReadU16(font.bytes, start + 10 + ((size_t)own - 1) * 2) + 1;
        }
    }
    AppendU16(hmtxData, (uint16_t)((code.width * (uint32_t)font.unitsPerEm + 500) / 1000));
    AppendU16(hmtxData, parts != 0 ? (uint16_t)std::clamp(box[0], (int)INT16_MIN, (int)INT16_MAX) : (uint16_t)0);
    if (parts == 0) return;
    SetU16(glyfData, at, 0xFFFF);
    for (size_t side = 0; side < 4; side++) SetU16(glyfData, at + 2 + side * 2, (uint16_t)std::clamp(box[side], (int)INT16_MIN, (int)INT16_MAX));
    needs.points = std::max(needs.points, points);
    needs.contours = std::max(needs.contours, contours);
    needs.parts = std::max(needs.parts, parts);
    needs.depth = std::max(needs.depth, 1u);
}

// maxp with room for them.
RAYOMD_COLD static void RaiseCompositeLimits(std::string& maxp, const CompositeNeeds& needs) {
    if (needs.parts == 0 || maxp.size() < 32) return;
    const auto raise = [&](size_t at, uint32_t least) {
        const uint32_t has = (uint32_t)(uint8_t)maxp[at] << 8 | (uint8_t)maxp[at + 1];
        SetU16(maxp, at, (uint16_t)std::min<uint32_t>(std::max(has, least), 0xFFFF));
    };
    raise(10, needs.points);
    raise(12, needs.contours);
    raise(28, needs.parts);
    const uint32_t depth = (uint32_t)(uint8_t)maxp[30] << 8 | (uint8_t)maxp[31];
    SetU16(maxp, 30, (uint16_t)std::min<uint32_t>(needs.depth > 1 ? depth + 1 : std::max(depth, 1u), 0xFFFF));
}

// A TrueType font of `glyphs` (SubsetGlyphs) only, numbered from 0 in that order: loca and
// hmtx hold those glyphs, a composite glyph points at the new ids of its components, post
// keeps no glyph names, and the cmap maps nothing, since the PDF's CIDToGIDMap does. The
// font must pass CanSubset. WriteSubsetFont writes it.
static bool PlanSubsetFont(const TtfFont& font, const std::vector<uint16_t>& glyphs, SubsetFontPlan& plan) {
    const TtfFont::Table& oldGlyf = font.tables.at("glyf");
    const TtfFont::Table& oldHmtx = font.tables.at("hmtx");
    size_t glyfBytes = 0;
    size_t fontGlyphs = glyphs.size();    // built ones (BuiltGlyph) come after the font's
    while (fontGlyphs > 0 && glyphs[fontGlyphs - 1] >= font.glyphCount) fontGlyphs--;
    for (size_t index = 0; index < fontGlyphs; index++) {
        const uint16_t glyph = glyphs[index];
        const uint32_t start = font.Loca(glyph);
        const uint32_t end = font.Loca((size_t)glyph + 1);
        if (end > start) glyfBytes += ((size_t)(end - start) + 3) & ~(size_t)3;
    }
    // A font's loca may let every glyph span most of glyf: copied once per glyph, a 1 MiB font made
    // a subset of 32 GiB (a std::bad_alloc). Glyphs of a sound font share no bytes, or few; a
    // subset larger than twice glyf embeds the whole font instead, which has at most 64 MiB.
    if (glyfBytes > (size_t)oldGlyf.length * 2 + glyphs.size() * 4) return false;
    std::string glyfData;
    std::string locaData;
    std::string hmtxData;
    glyfData.reserve(glyfBytes);
    locaData.reserve((glyphs.size() + 1) * 4);
    hmtxData.reserve(glyphs.size() * 4);
    for (size_t index = 0; index < fontGlyphs; index++) {
        const uint16_t glyph = glyphs[index];
        AppendU32(locaData, (uint32_t)glyfData.size());
        // Every glyph gets a full metric; past numberOfHMetrics the font lists only bearings.
        const size_t bearing = glyph < font.metricCount ? (size_t)glyph * 4 + 2
            : (size_t)font.metricCount * 4 + (size_t)(glyph - font.metricCount) * 2;
        AppendU16(hmtxData, font.MetricAdvance(glyph));
        AppendU16(hmtxData, bearing + 2 <= oldHmtx.length ? ReadU16(font.bytes, oldHmtx.offset + bearing) : 0);

        const uint32_t start = font.Loca(glyph);
        const uint32_t end = font.Loca((size_t)glyph + 1);
        if (end <= start) continue;
        const size_t at = glyfData.size();
        glyfData.append((const char*)font.bytes.data() + oldGlyf.offset + start, end - start);
        if (end - start >= 10 && ReadS16(font.bytes, (size_t)oldGlyf.offset + start) < 0) {
            // Composite: each component names a glyph, rewritten to its id in the subset.
            for (size_t component = at + 10; component + 4 <= glyfData.size();) {
                const uint16_t flags = (uint16_t)(((uint8_t)glyfData[component] << 8) | (uint8_t)glyfData[component + 1]);
                const uint16_t old = (uint16_t)(((uint8_t)glyfData[component + 2] << 8) | (uint8_t)glyfData[component + 3]);
                SetU16(glyfData, component + 2, SubsetGlyphId(glyphs, old));
                component += 4 + ((flags & 0x0001) ? 4 : 2);
                if (flags & 0x0008) component += 2;
                else if (flags & 0x0040) component += 4;
                else if (flags & 0x0080) component += 8;
                if (!(flags & 0x0020)) break;
            }
        }
        while (glyfData.size() & 3) glyfData.push_back('\0');
    }
    CompositeNeeds needs;
    for (size_t index = fontGlyphs; index < glyphs.size(); index++) {
        AppendU32(locaData, (uint32_t)glyfData.size());
        AppendBuiltGlyph(font, *BuiltGlyph(font, glyphs[index]), glyphs, glyfData, hmtxData, needs);
        while (glyfData.size() & 3) glyfData.push_back('\0');
    }
    AppendU32(locaData, (uint32_t)glyfData.size());

    // In the order of their tags, as the table directory lists them.
    static const char* const wanted[] = {
        "OS/2", "cmap", "cvt ", "fpgm", "gasp", "glyf", "head", "hhea",
        "hmtx", "loca", "maxp", "name", "post", "prep"
    };
    plan.tables.clear();
    plan.tables.reserve(sizeof(wanted) / sizeof(wanted[0]));
    for (const char* tag : wanted) {
        SubsetFontPlan::Table table;
        memcpy(table.tag, tag, 4);
        const std::string tagString(tag, 4);
        if (tagString == "glyf") {
            table.owned = std::move(glyfData);
        } else if (tagString == "loca") {
            table.owned = std::move(locaData);
        } else if (tagString == "hmtx") {
            table.owned = std::move(hmtxData);
        } else if (tagString == "cmap") {
            // Version 0, one Windows Unicode subtable of format 4 with the closing segment only.
            for (int value : {0, 1, 3, 1, 0, 12, 4, 24, 0, 2, 2, 0, 0, 0xFFFF, 0, 0xFFFF, 1, 0}) AppendU16(table.owned, (uint16_t)value);
        } else {
            auto it = font.tables.find(tagString);
            if (it == font.tables.end() || (size_t)it->second.offset + it->second.length > font.bytes.size()) continue;
            const char* const original = (const char*)font.bytes.data() + it->second.offset;
            if (tagString == "head" || tagString == "hhea" || tagString == "maxp" || tagString == "post") {
                // post keeps only its 32-byte header: no glyph names.
                table.owned.assign(original, tagString == "post" ? std::min<size_t>(it->second.length, 32) : it->second.length);
                if (tagString == "head") {
                    SetU32(table.owned, 8, 0);
                    SetU16(table.owned, 50, 1);
                } else if (tagString == "hhea") {
                    SetU16(table.owned, 34, (uint16_t)glyphs.size());
                } else if (tagString == "maxp") {
                    SetU16(table.owned, 4, (uint16_t)glyphs.size());
                    RaiseCompositeLimits(table.owned, needs);
                } else {
                    if (table.owned.size() < 32) continue;
                    table.owned.resize(32);
                    SetU32(table.owned, 0, 0x00030000);
                }
            } else {
                table.isOwned = false;
                table.data = original;
                table.size = it->second.length;
            }
        }
        plan.tables.push_back(std::move(table));
    }
    bool hasHead = false;
    plan.size = 12 + plan.tables.size() * 16;
    for (const SubsetFontPlan::Table& table : plan.tables) {
        plan.size += (table.Size() + 3) & ~(size_t)3;
        hasHead = hasHead || memcmp(table.tag, "head", 4) == 0;
    }
    plan.sfntVersion = font.sfntVersion;
    return hasHead;
}

static void PutU16(char* out, uint16_t v) {
    out[0] = (char)(v >> 8);
    out[1] = (char)v;
}

static void PutU32(char* out, uint32_t v) {
    out[0] = (char)(v >> 24);
    out[1] = (char)(v >> 16);
    out[2] = (char)(v >> 8);
    out[3] = (char)v;
}

// The font of `plan` at `out`, plan.size bytes: the table directory, each table padded to four
// bytes with zeros, and head's checkSumAdjustment, which makes the font's sum 0xB1B0AFBA.
static void WriteSubsetFont(const SubsetFontPlan& plan, char* out) {
    const uint16_t numTables = (uint16_t)plan.tables.size();
    uint16_t maxPower = 1;
    uint16_t entrySelector = 0;
    while ((uint16_t)(maxPower * 2) <= numTables) {
        maxPower *= 2;
        entrySelector++;
    }
    const uint16_t searchRange = maxPower * 16;
    PutU32(out, plan.sfntVersion);
    PutU16(out + 4, numTables);
    PutU16(out + 6, searchRange);
    PutU16(out + 8, entrySelector);
    PutU16(out + 10, (uint16_t)(numTables * 16 - searchRange));
    const size_t directoryBytes = 12 + (size_t)numTables * 16;
    size_t offset = directoryBytes;
    size_t headAdjustment = 0;
    // The font's sum is the directory's plus each table's: tables start on four-byte bounds and
    // their padding is zeros, which a table's checksum pads its last word with too.
    uint32_t tableSums = 0;
    for (size_t i = 0; i < plan.tables.size(); i++) {
        const SubsetFontPlan::Table& table = plan.tables[i];
        const char* const data = table.Data();
        const size_t size = table.Size();
        char* const record = out + 12 + i * 16;
        const uint32_t checksum = ChecksumBytes(data, size);
        tableSums += checksum;
        memcpy(record, table.tag, 4);
        PutU32(record + 4, checksum);
        PutU32(record + 8, (uint32_t)offset);
        PutU32(record + 12, (uint32_t)size);
        if (size != 0) memcpy(out + offset, data, size);
        const size_t padded = (size + 3) & ~(size_t)3;
        memset(out + offset + size, 0, padded - size);
        if (memcmp(table.tag, "head", 4) == 0) headAdjustment = offset + 8;
        offset += padded;
    }
    PutU32(out + headAdjustment, 0xB1B0AFBAu - (ChecksumBytes(out, directoryBytes) + tableSums));
}

// The start of a font program's stream object, uncompressed, before its `size` bytes.
static std::string FontFileHeader(size_t size) {
    std::string body;
    body += "<< /Length ";
    AppendSize(body, size);
    body += " /Length1 ";
    AppendSize(body, size);
    body += " >>\nstream\n";
    return body;
}

static std::string BuildFontFileObject(std::string_view fontBytes) {
    std::string body = FontFileHeader(fontBytes.size());
    body.reserve(body.size() + fontBytes.size() + 16);
    body.append(fontBytes.data(), fontBytes.size());
    body += "\nendstream";
    return body;
}

// The font program FlateDecode-compressed, or as BuildFontFileObject has it when that would not
// be smaller. /Length1 stays the size of the font itself.
RAYOMD_COLD static std::string BuildFlateFontFileObject(const std::string& fontBytes) {
    FlateWork& work = ThreadFlateWork();
    const size_t packed = Deflate(fontBytes, work);
    if (packed == 0) return BuildFontFileObject(fontBytes);
    std::string body;
    body.reserve(packed + 128);
    body += "<< /Filter /FlateDecode /Length ";
    AppendSize(body, packed);
    body += " /Length1 ";
    AppendSize(body, fontBytes.size());
    body += " >>\nstream\n";
    body.append(work.out.data(), packed);
    body += "\nendstream";
    TrimFlateWork(work);
    return body;
}

class BoundedStringCache {
public:
    BoundedStringCache(size_t maxEntriesValue, size_t maxBytesValue)
        : maxEntries(maxEntriesValue), maxBytes(maxBytesValue) {}

    std::shared_ptr<const std::string> Get(const std::string& key) {
        std::lock_guard<std::mutex> lock(mutex);
        auto it = values.find(key);
        return it == values.end() ? nullptr : it->second;
    }

    // Not kept with an empty key.
    std::shared_ptr<const std::string> Insert(const std::string& key, std::string value) {
        auto candidate = std::make_shared<const std::string>(std::move(value));
        if (candidate->size() > maxBytes || key.empty()) return candidate;
        std::lock_guard<std::mutex> lock(mutex);
        auto existing = values.find(key);
        if (existing != values.end()) return existing->second;
        if (values.size() >= maxEntries || bytes + candidate->size() > maxBytes) {
            values.clear();
            bytes = 0;
        }
        bytes += candidate->size();
        values.emplace(key, candidate);
        return candidate;
    }

    // Whether `key` was asked about before. The last 64 keys asked about are remembered, as hashes.
    bool SeenBefore(const std::string& key) {
        if (key.empty()) return false;
        const size_t hash = std::hash<std::string>()(key);
        std::lock_guard<std::mutex> lock(mutex);
        if (std::find(seen.begin(), seen.end(), hash) != seen.end()) return true;
        if (seen.size() >= 64) seen.erase(seen.begin());
        seen.push_back(hash);
        return false;
    }

private:
    const size_t maxEntries;
    const size_t maxBytes;
    size_t bytes = 0;
    std::mutex mutex;
    std::unordered_map<std::string, std::shared_ptr<const std::string>> values;
    std::vector<size_t> seen;
};

// The glyphs of the subset for a document's CIDs (SubsetGlyphs), made once for both the font
// program and the CIDToGIDMap, and only when one of their caches misses.
class SubsetGlyphList {
public:
    SubsetGlyphList(const TtfFont& fontValue, const CidList& usedValue) : font(fontValue), used(usedValue) {}
    const std::vector<uint16_t>& Get() {
        if (!ready) {
            glyphs = SubsetGlyphs(font, used);
            ready = true;
        }
        return glyphs;
    }

private:
    const TtfFont& font;
    const CidList& used;
    std::vector<uint16_t> glyphs;
    bool ready = false;
};

// The font program of a document: the subset of the glyphs it shows, or the whole font when
// it cannot be subset (CanSubset). With `compress` FlateDecode-compressed, in a cache of its own.
// Uncompressed, a subset is kept only when its key comes again (a batch or a warm process):
// the first time, null is returned and BuildInto writes the subset of `plan` straight into the
// file, without a copy in a buffer of its own.
static std::shared_ptr<const std::string> CachedFontFileObject(
    const TtfFont& font, SubsetGlyphList& glyphs, const std::string& key, bool compress, SubsetFontPlan& plan) {
    static BoundedStringCache plainCache(8, 32u * 1024u * 1024u);
    static BoundedStringCache flateCache(8, 32u * 1024u * 1024u);
    BoundedStringCache& cache = compress ? flateCache : plainCache;
    if (auto cached = cache.Get(key)) return cached;

    const bool subset = CanSubset(font) && PlanSubsetFont(font, glyphs.Get(), plan);
    const std::string_view whole((const char*)font.bytes.data(), font.bytes.size());
    if (compress) {
        std::string bytes;
        if (subset) {
            bytes.resize(plan.size);
            WriteSubsetFont(plan, &bytes[0]);
        } else {
            bytes.assign(whole.data(), whole.size());
        }
        return cache.Insert(key, BuildFlateFontFileObject(bytes));
    }
    if (!subset) return cache.Insert(key, BuildFontFileObject(whole));
    if (!cache.SeenBefore(key)) return nullptr;
    std::string body = FontFileHeader(plan.size);
    const size_t at = body.size();
    body.resize(at + plan.size + 10);
    WriteSubsetFont(plan, &body[at]);
    memcpy(&body[at + plan.size], "\nendstream", 10);
    return cache.Insert(key, std::move(body));
}

// The font program of a document in an OpenType font with PostScript outlines: a CID-keyed CFF
// of the CIDs it shows (Cff::WriteCidKeyedSubset), each CID the code point the page content
// and /W have, so the PDF needs no CIDToGIDMap. With `compress` FlateDecode-compressed where
// that makes it smaller; each in a cache of its own.
RAYOMD_COLD static std::shared_ptr<const std::string> CachedCffFontFileObject(
    const TtfFont& font, const CidList& used, const std::string& key, bool compress) {
    static BoundedStringCache plainCache(8, 32u * 1024u * 1024u);
    static BoundedStringCache flateCache(8, 32u * 1024u * 1024u);
    BoundedStringCache& cache = compress ? flateCache : plainCache;
    if (auto cached = cache.Get(key)) return cached;

    std::vector<Internal::Cff::CidGlyph> glyphs;
    glyphs.reserve(used.size());
    std::vector<Internal::Cff::GlyphPart> parts;    // of built glyphs, one after another
    if (font.right != nullptr) {
        size_t count = 0;
        for (const uint16_t cid : used) {
            const Internal::RightText::Code* const code = BuiltGlyph(font, font.GlyphFor(cid));
            count += code != nullptr ? code->glyphCount : 0;
        }
        parts.reserve(count);
    }
    for (uint16_t cid : used) {
        if (cid == 0) continue;
        glyphs.push_back({ cid, font.GlyphFor(cid) });
        const Internal::RightText::Code* const code = BuiltGlyph(font, glyphs.back().glyph);
        if (code == nullptr) continue;
        Internal::Cff::CidGlyph& built = glyphs.back();
        built.joined = true;
        built.width = code->width * (double)font.unitsPerEm / 1000.0;
        built.partCount = code->glyphCount;
        built.parts = parts.data() + parts.size();
        for (size_t part = 0; part < code->glyphCount; part++) {
            const Internal::RightText::Glyph& glyph = font.right->GlyphsOf(*code)[part];
            parts.push_back({ glyph.id, glyph.x, glyph.y });
        }
    }
    std::string program;
    Internal::Cff::WriteCidKeyedSubset(*font.cff, font.postScriptName, glyphs, program);
    FlateWork& work = ThreadFlateWork();
    const size_t packed = compress ? Deflate(program, work) : 0;
    std::string body;
    body.reserve((packed != 0 ? packed : program.size()) + 96);
    body += packed != 0 ? "<< /Filter /FlateDecode /Length " : "<< /Length ";
    AppendSize(body, packed != 0 ? packed : program.size());
    body += " /Subtype /CIDFontType0C >>\nstream\n";
    if (packed != 0) body.append(work.out.data(), packed);
    else body += program;
    body += "\nendstream";
    if (compress) TrimFlateWork(work);
    return cache.Insert(key, std::move(body));
}

// Writes the subset font of a plan in BuildInto (CachedFontFileObject).
class SubsetFontWriter final : public PdfPayloadWriter {
public:
    explicit SubsetFontWriter(const SubsetFontPlan& planValue) : plan(planValue) {}
    void Write(char* out) const override { WriteSubsetFont(plan, out); }

private:
    const SubsetFontPlan& plan;
};

// The glyph id of every used CID in the font program of CachedFontFileObject.
static std::shared_ptr<const std::string> MakeCidToGidMap(
    const TtfFont& font, const CidList& used, SubsetGlyphList& glyphs, const std::string& key) {
    static BoundedStringCache cache(64, 8u * 1024u * 1024u);
    if (auto cached = cache.Get(key)) return cached;
    uint16_t maxCid = 255;
    for (uint16_t cid : used) maxCid = std::max(maxCid, cid);
    std::string map((size_t)(maxCid + 1) * 2, char(0));
    const bool subset = CanSubset(font);
    for (uint16_t cid : used) {
        uint16_t glyph = subset ? SubsetGlyphId(glyphs.Get(), font.GlyphFor(cid)) : font.GlyphFor(cid);
        if (!subset && glyph >= font.glyphCount) glyph = font.GlyphFor(' ');    // no glyph can be built into the whole font
        map[(size_t)cid * 2] = (char)((glyph >> 8) & 0xff);
        map[(size_t)cid * 2 + 1] = (char)(glyph & 0xff);
    }
    return cache.Insert(key, std::move(map));
}

static std::shared_ptr<const std::string> MakeToUnicodeCMap(
    const TtfFont& font, const CidList& used, const std::string& key) {
    static BoundedStringCache cache(64, 8u * 1024u * 1024u);
    if (auto cached = cache.Get(key)) return cached;
    std::string out;
    out.reserve(512 + used.size() * 20);
    out += R"PDF(/CIDInit /ProcSet findresource begin
12 dict begin
begincmap
/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def
/CMapName /RayoMDUnicode def
/CMapType 2 def
1 begincodespacerange
<0000> <FFFF>
endcodespacerange
)PDF";
    int count = 0;
    for (auto it = used.begin(); it != used.end();) {
        int chunk = std::min<int>(100, (int)used.size() - count);
        AppendInt(out, chunk);
        out += " beginbfchar";
        out.push_back(char(10));
        for (int i = 0; i < chunk; i++, ++it) {
            out.push_back('<');
            AppendHex4(out, *it);
            out += "> <";
            const Internal::RightText::Code* const code = font.right != nullptr ? font.right->Find(*it) : nullptr;
            if (code == nullptr) {
                AppendHex4(out, *it);
            } else if (code->character < 0x10000) {
                AppendHex4(out, (uint16_t)code->character);
            } else {
                AppendHex4(out, (uint16_t)(0xD800 + ((code->character - 0x10000) >> 10)));
                AppendHex4(out, (uint16_t)(0xDC00 + (code->character & 0x3ff)));
            }
            out += ">";
            out.push_back(char(10));
            count++;
        }
        out += "endbfchar";
        out.push_back(char(10));
    }
    if (count == 0) {
        out += R"PDF(1 beginbfchar
<0020> <0020>
endbfchar
)PDF";
    }
    out += R"PDF(endcmap
CMapName currentdict /CMap defineresource pop
end
end
)PDF";
    return cache.Insert(key, std::move(out));
}

static std::shared_ptr<const std::string> MakeWidths(
    const TtfFont& font, const CidList& used, const std::string& key) {
    static BoundedStringCache cache(64, 8u * 1024u * 1024u);
    if (auto cached = cache.Get(key)) return cached;
    std::string out;
    out.reserve(16 + used.size() * 14);
    out += "[ ";
    if (used.empty()) {
        out += "32 [ ";
        AppendInt(out, font.WidthForCid(32));
        out += " ] ";
    } else {
        for (uint16_t cid : used) {
            AppendInt(out, cid);
            out += " [ ";
            AppendInt(out, font.WidthForCid(cid));
            out += " ] ";
        }
    }
    out += "]";
    return cache.Insert(key, std::move(out));
}

// `text` as the bytes of a PDF literal string, ( ) and the backslash escaped and control bytes
// dropped, written straight into a buffer with room for two bytes per input byte.
// Returns the end of what was written.
static char* WriteEscapedLiteral(char* out, std::string_view text) {
    // Most lines hold no parenthesis, backslash or control byte and are copied in one piece.
    // Bytes from 0x80 are WinAnsi codes: the standard renderer gets ASCII or transcoded text.
    if (!RayoMd::Text::ContainsByteClass(text, RayoMd::Text::kByteLiteralSpecial)) {
        if (!text.empty()) memcpy(out, text.data(), text.size());
        return out + text.size();
    }
    for (char c : text) {
        if ((unsigned char)c < 32 || (unsigned char)c == 127) continue;
        if (c == '(' || c == ')' || c == '\\') *out++ = '\\';
        *out++ = c;
    }
    return out;
}

// WriteEscapedLiteral for text known to need no escape (HasLiteralSpecial was false): a copy.
static char* WriteLiteral(char* out, std::string_view text, bool plain) {
    if (!plain) return WriteEscapedLiteral(out, text);
    if (!text.empty()) memcpy(out, text.data(), text.size());
    return out + text.size();
}

// True for text without a byte >= 0x80, which the standard renderer takes as it is. Other
// text reaches it transcoded to WinAnsiEncoding, or takes the Unicode renderer.
static bool IsPlainAsciiDocument(const std::string& s) {
#ifdef FAST_MD_SSE2
    const char* ptr = s.data();
    const char* end = ptr + s.size();
    while (ptr + 16 <= end) {
        __m128i chunk = _mm_loadu_si128((const __m128i*)ptr);
        if (_mm_movemask_epi8(chunk) != 0) return false;
        ptr += 16;
    }
    while (ptr < end) {
        if ((unsigned char)*ptr >= 128) return false;
        ptr++;
    }
    return true;
#else
    return IsAllAscii(s);
#endif
}

using Internal::StandardTextFont;
using Internal::StandardWordAdvances;

// The standard renderer measures text with the AFM advances of the font that shows it
// (math_layout.h), in units of 1/1000 em, so a line is exactly as wide as the viewer draws it.
static const StandardWordAdvances& WordAdvances(StandardTextFont font) {
    return Internal::kStandardWordAdvances[static_cast<size_t>(font)];
}

static double UnitsToPoints(uint64_t units, double size) {
    return static_cast<double>(units) * size / 1000.0;
}

// The most AFM units a line `points` wide holds at `size`. Units are whole numbers, so "more
// units than this" is exactly "wider than the line".
static uint64_t MaxUnits(double points, double size) {
    const double units = points * 1000.0 / size;
    return units > 0.0 ? static_cast<uint64_t>(units) : 0;
}

// Width of one byte of a word; white space has no width here.
static double AsciiCharWidth(char c, double size, StandardTextFont font) {
    return UnitsToPoints(WordAdvances(font).byte[static_cast<unsigned char>(c)], size);
}

// Width of `text`, spaces included.
static double AsciiTextWidth(std::string_view text, double size, StandardTextFont font) {
    const StandardWordAdvances& advances = WordAdvances(font);
    uint64_t units = 0;
    for (unsigned char c : text) units += c == ' ' ? advances.space : advances.byte[c];
    return UnitsToPoints(units, size);
}

// AFM units of text[begin, end) in `advances`, for a word too long for the prefix sums.
RAYOMD_COLD static uint64_t LongWordUnits(const char* text, size_t begin, size_t end, const uint16_t* advances) {
    uint64_t units = 0;
    for (size_t at = begin; at < end; at++) units += advances[static_cast<unsigned char>(text[at])];
    return units;
}

// Wrapped lines of plain text, kept in one buffer that is reused from cell to cell.
struct AsciiLines {
    struct Line { uint32_t end; double width; };
    std::string text;                // the lines one after another
    std::vector<Line> lines;         // line i is text[i ? lines[i-1].end : 0, lines[i].end)
    Internal::InlineRuns parsed;     // scratch for the stripped text
    size_t Count() const { return lines.size(); }
    std::string_view Text(size_t i) const {
        const size_t begin = i ? lines[i - 1].end : 0;
        return std::string_view(text.data() + begin, lines[i].end - begin);
    }
    double Width(size_t i) const { return lines[i].width; }
    size_t Bytes() const { return KeptBytes(text) + KeptBytes(lines) + KeptBytes(parsed); }
};

// Appends the words of `text`, which starts and ends with a word, one space apart.
static void AppendSingleSpaced(std::string& out, std::string_view text) {
    for (size_t i = 0; i < text.size();) {
        size_t end = i;
        while (end < text.size() && !IsSpace(text[end])) end++;
        if (i != 0) out.push_back(' ');
        out.append(text.data() + i, end - i);
        i = end;
        while (i < text.size() && IsSpace(text[i])) i++;
    }
}

// Greedy word wrap of text without inline syntax in `advances`, into measure.breaks: a line is the
// piece of `text` from its first to its last word, with the units of its words and one space
// between each two, and whether they are exactly one space apart; a word wider than the line is cut
// by character. Always at least one line, an empty one for text without a word. A text of
// kShortAsciiText bytes or more is measured first (MeasureWords); a shorter one, a table cell or a
// list item, is read a byte at a time: the measuring pass costs more than it saves there. One copy
// for every WrapAsciiWords.
static RAYOMD_NOINLINE void BreakAsciiWords(std::string_view text, uint64_t maxUnits, const StandardWordAdvances& advances) {
    WrapMeasure& measure = WrapScratch();
    const uint64_t spaceUnits = advances.space;
    std::vector<WrapMeasure::Break>& breaks = measure.breaks;
    breaks.clear();
    size_t lineStart = 0;
    size_t lineEnd = 0;         // the line is text[lineStart, lineEnd); empty when they are equal
    bool singleSpaced = true;
    uint64_t lineUnits = 0;
    const auto startLine = [&](size_t start, size_t end, uint64_t units) RAYOMD_HOT_LAMBDA {
        lineStart = start;
        lineEnd = end;
        lineUnits = units;
        singleSpaced = true;
    };

    const char* const bytes = text.data();
    const size_t n = text.size();
    const bool small = n < kShortAsciiText;
    const uint32_t* prefix = nullptr;
    const uint32_t* bounds = nullptr;
    size_t words = 0;
    if (!small) {
        const WrapMeasure::View measured = measure.Size(n);
        prefix = measured.prefix;
        bounds = measured.bounds;
        words = Internal::MeasureWords(bytes, n, n, advances.byte, measured.prefix, measured.bounds);
    }
    size_t next = 0;            // a short text's bytes read so far
    for (size_t word = 0;; word++) {
        size_t start;
        size_t i;               // one past the word's last byte
        uint64_t wordUnits;
        if (small) {
            while (next < n && advances.byte[static_cast<unsigned char>(bytes[next])] == 0) next++;
            if (next == n) break;
            start = next;
            wordUnits = 0;
            for (; next < n; next++) {
                const unsigned charUnits = advances.byte[static_cast<unsigned char>(bytes[next])];
                if (charUnits == 0) break;
                wordUnits += charUnits;
            }
            i = next;
        } else {
            if (word == words) break;
            start = bounds[word * 2];
            i = bounds[word * 2 + 1];
            wordUnits = i - start < Internal::kPrefixWordBytes ? static_cast<uint32_t>(prefix[i] - prefix[start])
                : LongWordUnits(bytes, start, i, advances.byte);
        }
        const bool lineEmpty = lineEnd == lineStart;

        if (!lineEmpty && lineUnits + spaceUnits + wordUnits <= maxUnits) {
            if (start - lineEnd != 1 || bytes[lineEnd] != ' ') singleSpaced = false;
            lineEnd = i;
            lineUnits += spaceUnits + wordUnits;
            continue;
        }
        if (lineEmpty && wordUnits <= maxUnits) {
            startLine(start, i, wordUnits);
            continue;
        }
        if (!lineEmpty) {
            breaks.push_back({ static_cast<uint32_t>(lineStart), static_cast<uint32_t>(lineEnd), lineUnits, singleSpaced });
            lineStart = lineEnd = 0;
            lineUnits = 0;
        }
        if (wordUnits <= maxUnits) {
            startLine(start, i, wordUnits);
            continue;
        }

        // A word wider than the line is cut into pieces; the last piece stays open.
        size_t partStart = start;
        uint64_t partUnits = 0;
        for (size_t at = start; at < i; at++) {
            const unsigned charUnits = advances.byte[static_cast<unsigned char>(bytes[at])];
            if (at > partStart && partUnits + charUnits > maxUnits) {
                // The next part begins with bytes[at], or behind a '/' or '-' before it.
                const size_t end = WordPartEnd(bytes, partStart, at);
                partUnits -= LongWordUnits(bytes, end, at, advances.byte);
                breaks.push_back({ static_cast<uint32_t>(partStart), static_cast<uint32_t>(end), partUnits, true });
                partStart = end;
                partUnits = 0;
                at = end - 1;
                continue;
            }
            partUnits += charUnits;
        }
        startLine(partStart, i, partUnits);
    }
    if (lineEnd != lineStart || breaks.empty()) {
        breaks.push_back({ static_cast<uint32_t>(lineStart), static_cast<uint32_t>(lineEnd), lineUnits, singleSpaced });
    }
}

// Greedy word wrap of text without inline syntax, shown in `font` (BreakAsciiWords): emit(line,
// width) receives every line. Only when two of a line's words are not exactly one space apart is
// it rebuilt in a scratch string. The view passed to emit is valid until emit returns. emit may
// lay out other text only with the wrap scratch traded (WrapScratch).
template <typename Emit>
static void WrapAsciiWords(std::string_view text, double maxWidth, double size, StandardTextFont font, Emit emit) {
    BreakAsciiWords(text, MaxUnits(maxWidth, size), WordAdvances(font));
    const WrapMeasure& measure = WrapScratch();
    std::string respaced;
    const WrapMeasure::Break* const lines = measure.breaks.data();
    const size_t count = measure.breaks.size();
    for (size_t index = 0; index < count; index++) {
        const WrapMeasure::Break& line = lines[index];
        std::string_view shown = text.substr(line.start, line.end - line.start);
        if (!line.singleSpaced) {
            respaced.clear();
            AppendSingleSpaced(respaced, shown);
            shown = respaced;
        }
        emit(shown, UnitsToPoints(line.units, size));
    }
}

// Wraps text the parser already stripped. It is read a second time, with math delimiters
// literal; text without inline syntax, the usual case, is wrapped in place.
template <typename Emit>
static void ForEachWrappedAsciiLine(const std::string& raw, double maxWidth, double size, StandardTextFont font,
    Emit emit) {
    if (!RayoMd::Text::ContainsByteClass(raw, RayoMd::Text::kByteInlineSyntax | RayoMd::Text::kByteSymbolLead)) {
        WrapAsciiWords(raw, maxWidth, size, font, emit);
        return;
    }
    const std::string text = StripInlineMarkdown(raw, false);
    WrapAsciiWords(text, maxWidth, size, font, emit);
}

// The lines ForEachWrappedAsciiLine gives, into `out`.
static void WrapAsciiText(std::string_view raw, double maxWidth, double size, StandardTextFont font, AsciiLines& out) {
    out.text.clear();
    out.lines.clear();
    const std::string_view source =
        RayoMd::Text::ContainsByteClass(raw, RayoMd::Text::kByteInlineSyntax | RayoMd::Text::kByteSymbolLead)
            ? Internal::StripInlineMarkdownView(raw, out.parsed, false) : raw;
    WrapAsciiWords(source, maxWidth, size, font, [&](std::string_view line, double width) {
        out.text.append(line.data(), line.size());
        out.lines.push_back({static_cast<uint32_t>(out.text.size()), width});
    });
}

// WrapAsciiText for the rare callers, which so add no caller to the table loop's helpers.
RAYOMD_COLD static void WrapAsciiTextCold(std::string_view raw, double maxWidth, double size, StandardTextFont font,
                                          AsciiLines& out) {
    WrapAsciiText(raw, maxWidth, size, font, out);
}

// Lines of code and of formula source, shown in Courier: every printable byte is 600 units
// wide and a line breaks at the first byte that no longer fits.
static std::vector<std::string> WrapAsciiLiteral(std::string_view raw, double maxWidth, double size) {
    const uint64_t charUnits = WordAdvances(StandardTextFont::Mono).space;
    const uint64_t maxUnits = MaxUnits(maxWidth, size);
    std::vector<std::string> lines;
    std::string line;
    line.reserve(std::min<size_t>(raw.size(), 256));
    uint64_t lineUnits = 0;

    for (char ch : raw) {
        if (ch == '\t') ch = ' ';
        if ((unsigned char)ch < 32 || (unsigned char)ch >= 127) continue;
        if (!line.empty() && lineUnits + charUnits > maxUnits) {
            lines.push_back(line);
            line.clear();
            lineUnits = 0;
        }
        line.push_back(ch);
        lineUnits += charUnits;
    }

    lines.push_back(line);
    return lines;
}

class StandardRenderer {
public:
    // The content streams of all pages are appended to `output`, one after another. With
    // `winAnsi`, the text is a document transcoded to WinAnsiEncoding (Latin text).
    StandardRenderer(std::string& output, PdfStyle styleValue, const PdfMargin& marginValue, const PdfPageSize& pageSize,
        ImageRegistry* imageRegistry, bool winAnsi, const ThemePalette& palette)
        : images(imageRegistry), style(styleValue), winAnsiText(winAnsi), content(output), headingColor(palette.heading),
          linkColor(palette.link), ruleColor(palette.rule), quoteBar(palette.quoteBar),
          documentColors(palette.document) {
        const PdfPageSize page = ResolvePageSize(pageSize);
        pageW = page.width;
        pageH = page.height;
        fitH = page.height;
        fullH = page.height;
        margin = ResolveMarginPoints(marginValue, page);
        textBottom = margin;
        textW = pageW - margin * 2.0;
        pageMargin = margin;
        pageTop = pageH - margin;
        pageRoom = fullH - margin * 2.0;
        bodySize = style == PdfStyle::Tech ? 10.5 : 11.5;
        lineHeight = bodySize * 1.35;
        latinMathFallback = { this, &StandardRenderer::MeasureLatinMathFallback,
            &StandardRenderer::EmitLatinMathFallback, 0.718, 0.207 };
        KeptBuffer<std::vector<size_t>>::Take(pageStarts);
        KeptBuffer<std::vector<std::vector<LinkRect>>>::Take(pageLinks);
        KeptBuffer<std::vector<HeadingMark>>::Take(headings);
        pageStarts.clear();
        pageLinks.clear();
        headings.clear();
        // These are reused from paragraph to paragraph as they are, so also from the last export.
        KeptBuffer<AsciiRuns>::Take(paragraphRuns);
        KeptBuffer<std::vector<AsciiRuns>>::Take(tableCells);
        KeptBuffer<std::vector<AsciiLines>>::Take(tableLines);
        NewPage();
        if (pageSize.autoHeight) StartLongPages();
    }
    ~StandardRenderer() {
        KeptBuffer<std::vector<size_t>>::Give(pageStarts, KeptBytes(pageStarts));
        KeptBuffer<std::vector<std::vector<LinkRect>>>::Give(pageLinks, KeptBytes(pageLinks));
        KeptBuffer<std::vector<HeadingMark>>::Give(headings, KeptBytes(headings));
        KeptBuffer<AsciiRuns>::Give(paragraphRuns, paragraphRuns.Bytes());
        size_t cellBytes = KeptBytes(tableCells);
        for (const AsciiRuns& cell : tableCells) cellBytes += cell.Bytes();
        KeptBuffer<std::vector<AsciiRuns>>::Give(tableCells, cellBytes);
        size_t lineBytes = KeptBytes(tableLines);
        for (const AsciiLines& cell : tableLines) lineBytes += cell.Bytes();
        KeptBuffer<std::vector<AsciiLines>>::Give(tableLines, lineBytes);
        ReleaseWrapScratch();
    }
    StandardRenderer(const StandardRenderer&) = delete;
    StandardRenderer& operator=(const StandardRenderer&) = delete;

    void Render(const std::vector<Block>& blocks) { RenderBlocks(*this, blocks); }
    // The footnotes the text refers to (ParseMarkdown), which RenderFootnotes draws after it.
    void SetFootnotes(const Internal::Footnotes* notes) { footnotes = notes; }
    void RenderFootnotes() {
        if (footnotes != nullptr && !footnotes->notes.empty()) RenderFootnoteSection(*this, *footnotes);
    }
    // The entries of the table of contents (contents.h), which RenderContents draws.
    void SetContents(const std::vector<Internal::ContentsEntry>* entries) { contents = entries; }
    // --number-headings: the numbers of the headings of the top level (contents.h), in order.
    void SetNumbers(const std::vector<Internal::HeadingNumber>* list) { numbers = list; }
    // PdfOptions::sourceMap: where RenderBlocks notes each top-level block; none without it.
    void SetSourceMap(std::vector<SourceBlock>* map) { sourceMap = map; }

    // The page numbers of the table's entries, right-aligned on the last line of each and after a
    // row of dots below the top level: one stream for each page, for the builder to add to the
    // table's. `pages[i]` is the page of entry i's heading, npos for one not drawn.
    RAYOMD_COLD void ContentsNumbers(const std::vector<size_t>& pages, std::vector<std::string>& overlays) const {
        overlays.resize(pageStarts.size());
        const double em = bodySize;
        const double dotWidth = Internal::StandardTextWidth(".", bodySize, StandardTextFont::Regular);
        const double pitch = em * 0.5 + dotWidth;
        for (const ContentsLine& line : contentsLines) {
            if (pages[line.entry] == std::string::npos) continue;
            char digits[24];
            const std::string_view number(digits,
                (size_t)(std::to_chars(digits, digits + sizeof(digits), pages[line.entry] + 1).ptr - digits));
            const bool top = (*contents)[line.entry].level == 1;
            const double numberLeft = pageW - margin -
                Internal::StandardTextWidth(number, bodySize, top ? StandardTextFont::Bold : StandardTextFont::Regular);
            std::string& out = overlays[line.page];
            // The dots stand on a grid from the left margin, so that those of all entries line up.
            const double first = margin + RayoMd::ExactMath::Ceil((line.end + em * 0.3 - margin) / pitch) * pitch;
            const double limit = numberLeft - em * 0.3 - dotWidth;
            if (!top && first <= limit) {
                const std::string dots((size_t)((limit - first) / pitch) + 1, '.');
                AppendOverlayText(out, first, line.baseline, dots, "F1", documentColors.leaders, pitch - dotWidth);
            }
            AppendOverlayText(out, numberLeft, line.baseline, number, top ? "F2" : "F1", documentColors.body.text, 0.0);
        }
    }

    // Offset in the output buffer at which the content stream of each page starts; with
    // --compress, CompressPageContents moves the streams and these with them.
    std::vector<size_t>& PageStarts() { return pageStarts; }
    const std::vector<std::vector<LinkRect>>& PageLinks() const { return pageLinks; }
    bool MathUsed() const { return math.Used(); }
    const Internal::MathGlyphUse& MathGlyphs() const { return math.Glyphs(); }
    const std::vector<HeadingMark>& Headings() const { return headings; }
    const std::vector<HeadingMark>& Ids() const { return ids; }
    const NoteMarks& Notes() const { return noteMarks; }
    double Margin() const { return margin; }
    double PageWidth() const { return pageW; }
    double PageHeight() const { return pageH; }
    // What content is fitted to a page by: pageH, or a long page's nominal height.
    double FitHeight() const { return fitH; }
    // Long pages: the bottom of each page's box, the last one's where the layout ends now;
    // nullptr on pages of a fixed size.
    const double* PageBottoms() { return pageBottoms != nullptr ? EndLongPages() : nullptr; }
    // Whether text was shown in /F4 Helvetica-Oblique or /F5 Helvetica-BoldOblique.
    bool ObliqueUsed() const { return (facesUsed & (1u << kStyleItalic)) != 0; }
    bool BoldObliqueUsed() const { return (facesUsed & (1u << (kStyleBold | kStyleItalic))) != 0; }
    // PdfOptions::highlightCode off: every code block in one colour.
    void DisableHighlighting() { highlightCode = false; }

private:
    template <typename RendererType>
    friend void RenderBlocks(RendererType&, const std::vector<Block>&);
    template <typename RendererType>
    friend void RenderBlockRange(RendererType&, const Block*, const Block*, const Block*, bool&);
    template <typename RendererType>
    friend struct SessionAccess;
    template <typename RendererType>
    friend void RenderMathTable(RendererType&, const Block&);
    template <typename RendererType>
    friend void RenderQuote(RendererType&, const Block&);
    template <typename RendererType>
    friend void ContinueQuotePanels(RendererType&, QuotePanel&);
    template <typename RendererType>
    friend double QuoteLead(RendererType&, const Block&);
    template <typename RendererType>
    friend double HeadingKeep(RendererType&, const Block&, const Block*, const Block*);
    template <typename RendererType>
    friend bool FitImage(RendererType&, const Internal::ImageSource&, const std::string&, double, int&, double&, double&);
    template <typename RendererType>
    friend bool ShowPdfPages(RendererType&, const Block&);
    template <typename RendererType>
    friend void ReserveItem(RendererType&, const Block&, double);
    template <typename RendererType>
    friend void NewPageInQuote(void*);
    template <typename RendererType>
    friend struct LeadRoom;
    template <typename RendererType>
    friend double MathTableRowHeight(RendererType&, const Internal::TableRows&, size_t, const std::vector<TableColumn>&);
    template <typename RendererType>
    friend std::vector<TableColumn> MeasureTableColumns(RendererType&, const Internal::TableRows&);
    template <typename RendererType, typename Char>
    friend void RenderLongCodeLine(RendererType&, std::basic_string_view<Char>, const uint8_t*, std::string_view, bool&,
        const CodeBlockText&, double, double, double);
    template <typename RendererType>
    friend void RenderFootnoteSection(RendererType&, const Internal::Footnotes&, const Internal::PageNotes*);
    template <typename RendererType>
    friend void RenderBook(RendererType&, ImageRegistry&, const BookSource&, BookParse&, bool, bool);
    template <typename RendererType>
    friend struct PageNoteLayout;
    template <typename RendererType>
    friend struct DeckLayout;

    ImageRegistry* images = nullptr;
    PdfStyle style = PdfStyle::Elegant;
    bool winAnsiText = false;
    double margin = 54.0;       // the left edge of the text, nested blocks' further in, and its width
    double textW = 487.0;
    double bodySize = 11.5;
    double lineHeight = 15.5;
    double y = 0.0;
    double pageW = 595.0;
    double pageH = 842.0;
    double pageMargin = 0.0;    // the page's own margin, the top of its text and the height that has
    double pageTop = 0.0;
    double pageRoom = 0.0;
    int listDepth = 0;   // the list items the blocks being drawn are nested in
    // The page being rendered is the tail of `content`, so painting is a plain append.
    std::string& content;
    SizeMemo sizeMemo;              // the font size the text written last had
    std::vector<size_t> pageStarts;
    std::vector<std::vector<LinkRect>> pageLinks;
    RunLinkUrls runLinkUrls;        // the target of the last link a run drew (AddRunLink)
    std::vector<HeadingMark> headings;
    std::vector<SourceBlock>* sourceMap = nullptr;   // PdfOptions::sourceMap (SetSourceMap)
    std::vector<HeadingMark> ids;   // where the HTML ids (Block::Anchor) are, for "#id" links
    // The theme's colours, `quoteBar` that of the bar beside a plain quote.
    const std::string_view headingColor;
    const std::string_view linkColor;
    const std::string_view ruleColor;
    const std::string_view quoteBar;
    const DocumentColors& documentColors;   // the theme palette's, or the style's own
    const RunColors* textColors = &documentColors.body;   // of paragraphs: the document's, or a quote's
    QuotePanel* panel = nullptr;            // of the innermost quote being drawn (RenderQuote)

    // Notes where a heading's first line is drawn, for its outline entry and the links to it.
    // A line `firstLine` high that does not fit moves to the next page first, as drawing it
    // would; 0 notes the current place.
    void MarkHeading(int level, const std::string& text, double firstLine) {
        if (text.empty()) return;
        if (firstLine > 0.0) Ensure(firstLine);
        headings.push_back({ level, text, pageStarts.size() - 1, y });
    }
    // An HTML id: "#id" links go where the next block starts.
    RAYOMD_COLD void MarkAnchor(const std::string& id) {
        if (!id.empty()) ids.push_back({ 0, id, pageStarts.size() - 1, y });
    }
    MathPool math;
    const Internal::Footnotes* footnotes = nullptr;
    NoteMarks noteMarks;
    MathFallbackFont latinMathFallback{};
    // Highlighted code: whether to highlight it, the classes of a block's bytes, one of its lines
    // as WrapAsciiLiteral keeps it when that is not the line as it is, with the classes of its
    // bytes, and the runs of one colour of a line, kept from block to block.
    bool highlightCode = true;
    std::vector<uint8_t> codeClasses;
    std::string codeLine;
    std::vector<uint8_t> codeLineClasses;
    std::vector<CodeRun> codeRuns;
    // The table of contents' entries, and where each ended (RenderContents).
    const std::vector<Internal::ContentsEntry>* contents = nullptr;
    // The headings' numbers (SetNumbers), and the next of them to draw.
    const std::vector<Internal::HeadingNumber>* numbers = nullptr;
    size_t nextNumber = 0;
    std::vector<ContentsLine> contentsLines;

    double MaxMathHeight() const {
        return (fitH - pageMargin * 2.0) * 0.5;
    }

    // Latin text in a formula (\text{café}, a degree sign) is measured and painted in
    // Helvetica at the text size the formula stands in, as the Unicode renderer does with its
    // font. ASCII documents keep no fallback, so their formulas lay out as they always did.
    static double MeasureLatinMathFallback(void*, std::string_view utf8, double size) {
        std::string text;
        RayoMd::Text::TranscodeToWinAnsiLossy(utf8, text);
        return AsciiTextWidth(text, size / kMathSizeFactor, StandardTextFont::Regular);
    }

    static void EmitLatinMathFallback(void*, std::string& content, std::string_view utf8, double x,
        double baseline, double size, std::string_view rgb) {
        std::string text;
        RayoMd::Text::TranscodeToWinAnsiLossy(utf8, text);
        TailWriter out(content, 48 + rgb.size() + kOperandBytes * 3 + text.size() * 2);
        out.Lit("q ");
        out.Bytes(rgb);
        out.Lit(" rg BT /F1 ");
        out.Fixed(size / kMathSizeFactor);
        out.Lit(" Tf 1 0 0 1 ");
        out.Fixed(x);
        out.Lit(" ");
        out.Fixed(baseline);
        out.Lit(" Tm (");
        out.cursor = WriteEscapedLiteral(out.cursor, text);
        out.Lit(") Tj ET Q\n");
    }

    // Formula source as the math module reads it: UTF-8, so transcoded Latin text goes back
    // into `storage`. MathFallback() shows the characters the math fonts do not have.
    std::string_view MathSource(std::string_view tex, std::string& storage) const {
        if (!winAnsiText || IsAllAscii(tex)) return tex;
        storage = RayoMd::Text::WinAnsiToUtf8(tex);
        return storage;
    }
    const MathFallbackFont* MathFallback() const { return winAnsiText ? &latinMathFallback : nullptr; }

    // A list item: its text, and under it its other blocks, from one edge; its bullet, number or
    // checkbox before that, drawn with the text's first line (DrawItemMarker).
    void RenderItem(const Block& block) {
        double edge = (listDepth == 0 ? kItemIndent : kNestedItemIndent) + block.level * 18.0 + bodySize * 0.75;
        // Numbers end at the edge, longer ones further left, but not far out of the column.
        if (block.type == BlockType::Numbered && block.number > 99) edge = std::max(edge, ItemNumberWidth(block) - 8.0);
        if (block.text.empty()) ReserveItem(*this, block, edge);
        RenderParagraph(block.text, margin + edge, textW - edge, &block);
        y -= 2.0;
        if (!block.children.empty()) RenderIndentedBlocks(block.children, edge);
    }

    // What stands before an item's first line, whose text starts at x and whose top is y: a task's
    // checkbox, a bullet by nesting depth, or its number.
    void DrawItemMarker(const Block& item, double x) {
        if (item.task == 0 && item.type == BlockType::Bullet) {
            const int depth = listDepth + item.level;
            AppendBulletMarker(content, x - bodySize * 0.75, y - bodySize, bodySize, depth, documentColors.bullet);
        } else {
            DrawNumberOrCheckbox(item, x);
        }
    }
    RAYOMD_COLD void DrawNumberOrCheckbox(const Block& item, double x) {
        if (item.task != 0) {
            const double side = bodySize * 0.7;
            AppendCheckbox(content, x - side - 5.0, y - bodySize - 0.4, side, item.task == 2);
            return;
        }
        const std::string number = std::to_string(item.number) + '.';
        Text(x - ItemNumberWidth(item), y - bodySize, bodySize, number, "F1", textColors->text);
    }
    RAYOMD_COLD double ItemNumberWidth(const Block& item) const {
        return Internal::StandardTextWidth(std::to_string(item.number) + ". ", bodySize, StandardTextFont::Regular);
    }

    // Nested blocks stand further in: by `left`, a quote's also by `right` at the other side.
    // Indent returns where the text was, for RestoreColumn.
    struct TextColumn {
        double left;
        double width;
    };
    TextColumn Indent(double left, double right = 0.0) {
        const TextColumn column{ margin, textW };
        margin += left;
        textW -= left + right;
        return column;
    }
    void RestoreColumn(const TextColumn& column) {
        margin = column.left;
        textW = column.width;
    }

    // Blocks nested in a list item: one list level deeper.
    void RenderIndentedBlocks(const std::vector<Block>& blocks, double inset) {
        const TextColumn column = Indent(inset);
        listDepth++;
        RenderBlocks(*this, blocks);
        listDepth--;
        RestoreColumn(column);
    }

    // The standard fonts are not embedded, so these documents are never tagged (PDF/UA): the
    // hooks of the block loops the renderers share do nothing here.
    void TagEnterBlocks() {}
    // Text from the right is the Unicode renderer's: in the standard fonts all of it runs from the left.
    static constexpr bool FromRight() { return false; }
    static constexpr bool PageFromRight() { return false; }
    static constexpr uint8_t AlignOf(uint8_t align) { return align; }
    static constexpr double PlaceOf(double x, double) { return x; }
    static constexpr void TurnForNotes() {}
    static constexpr void TurnForNote(const Block&) {}
    static constexpr void TurnBack() {}
    // The block loop's test for a layout cut short (the Unicode renderer's ProbeFallback).
    static constexpr bool StopRender() { return false; }
    void TagLeaveBlocks() {}
    void TagBlock(const Block&, const Block*) {}
    void TagCaptioned() {}
    void TagArtifact() {}
    void TagFile(size_t) {}
    int TagBeginNote(size_t) { return -1; }
    int TagBeginFootNote(size_t) { return -1; }
    void TagEndFootNote(int) {}
    static int TagBegin(Internal::StructType) { return -1; }
    static constexpr bool Tagged() { return false; }
    void TagEnd(int) {}
    void TagTableBegin(size_t) {}
    void TagTableRowStart(size_t, size_t, bool) {}
    void TagCell(size_t, bool) {}
    void TagTableRowEnd() {}
    void TagTableEnd() {}

    void NewPage() {
        if (panel != nullptr) {
            panel->newPage(this);
            return;
        }
        // Page footnotes: the page's notes go at its foot first; none ends inside their own layout.
        if (pageNotes != nullptr && pageNotes->pageEnds(this)) return;
        if (pageBottoms != nullptr) EndLongPage();
        StartPageContent(content, pageStarts);
        pageLinks.push_back({});
        y = pageTop;
    }

    void RenderPageBreak() {
        if (!pageStarts.empty() && content.size() > pageStarts.back()) NewPage();
    }

    void Ensure(double needed) {
        if (y - needed < textBottom) NewPage();
    }

    // Ensure for a line of the cold paths, whose footnote references keep room below it for their
    // notes with page footnotes (PageNoteLayout::Reserve).
    template <typename Line>
    void EnsureNotes(const Line& line, double needed) {
        if (pageNotes != nullptr) PageNoteLayout<StandardRenderer>::Reserve(*this, line, needed);
        else Ensure(needed);
    }

    void Rect(double x, double top, double w, double h, std::string_view color, bool stroke = false) {
        TailWriter out(content, 32 + color.size() + kOperandBytes * 4);
        out.Lit("q ");
        out.Short(color);
        if (stroke) out.Lit(" RG 0.45 w ");
        else out.Lit(" rg ");
        out.Fixed(x);
        out.Lit(" ");
        out.Fixed(top - h);
        out.Lit(" ");
        out.Fixed(w);
        out.Lit(" ");
        out.Fixed(h);
        out.Lit(" re ");
        if (stroke) out.Lit("S Q\n");
        else out.Lit("f Q\n");
    }

    // Emphasis and code state of a piece of text, one bit each. The standard fonts show bold
    // and italic in faces of their own and strike-through as a line; code keeps Courier
    // whatever its emphasis.
    enum : uint8_t { kStyleBold = 1, kStyleItalic = 2, kStyleCode = 4, kStyleStrike = 8 };
    // A <br> in a run of its own (Internal::InlineRun::lineBreak); never part of a face.
    static constexpr uint8_t kStyleBreak = 16;
    // HTML's <u> and <mark> (Internal::kDecorUnderline and kDecorMark, shifted): drawn with the
    // text, never part of a face.
    static constexpr uint8_t kStyleUnderline = 32;
    static constexpr uint8_t kStyleMark = 64;
    static constexpr int kStyleDecorShift = 5;
    // The state of an Internal::InlineSpan or Internal::InlineRun.
    template <typename Span>
    static uint8_t SpanStyle(const Span& span) {
        return static_cast<uint8_t>((span.bold ? kStyleBold : 0) | (span.italic ? kStyleItalic : 0) |
            (span.code ? kStyleCode : 0) | (span.strike ? kStyleStrike : 0) | (span.decor << kStyleDecorShift));
    }
    // The same for an Internal::InlineRun, whose <br> (lineBreak) gives a segment of its own.
    static uint8_t SpanStyle(const Internal::InlineRun& run) {
        return static_cast<uint8_t>((run.bold ? kStyleBold : 0) | (run.italic ? kStyleItalic : 0) |
            (run.code ? kStyleCode : 0) | (run.strike ? kStyleStrike : 0) | (run.lineBreak ? kStyleBreak : 0) |
            (run.decor << kStyleDecorShift));
    }
    // The font whose advances measure text in `style`: Helvetica-Oblique has those of Helvetica.
    static StandardTextFont StyleFont(uint8_t style) {
        return (style & kStyleCode) ? StandardTextFont::Mono :
            (style & kStyleBold) ? StandardTextFont::Bold : StandardTextFont::Regular;
    }
    // WordAdvances(StyleFont(style)), read from a table of pointers. A loop that looks up a
    // byte at a time then indexes one register; from the computed font index GCC keeps the
    // table base and the font offset apart and adds them for every byte.
    static const StandardWordAdvances& StyleAdvances(uint8_t style) {
        constexpr const StandardWordAdvances* R = &Internal::kStandardWordAdvances[0];
        constexpr const StandardWordAdvances* B = &Internal::kStandardWordAdvances[1];
        constexpr const StandardWordAdvances* M = &Internal::kStandardWordAdvances[2];
        static constexpr const StandardWordAdvances* kByStyle[16] = { R, B, R, B, M, M, M, M, R, B, R, B, M, M, M, M };
        return *kByStyle[style & 15];
    }
    // /F1 Helvetica, /F2 Helvetica-Bold, /F4 Helvetica-Oblique, /F5 Helvetica-BoldOblique or
    // /F3 Courier. The oblique faces go into the PDF only when text was shown in them.
    std::string_view StyleFontName(uint8_t styleBits) {
        static constexpr std::string_view kFaceNames[8] = { "F1", "F2", "F4", "F5", "F3", "F3", "F3", "F3" };
        const unsigned face = styleBits & (kStyleBold | kStyleItalic | kStyleCode);
        facesUsed = static_cast<uint8_t>(facesUsed | (1u << face));
        return kFaceNames[face];
    }
    uint8_t facesUsed = 0;      // bit n set: text was shown in the face of style n

    // The background of code `text`, which starts at x and is `width` wide, from its first
    // glyph on: the space shown before a code word stays clear, and so does the word before.
    void CodeBackground(double x, double top, double width, double lh, std::string_view text, double size,
        std::string_view fill) {
        size_t spaces = 0;
        while (spaces < text.size() && text[spaces] == ' ') spaces++;
        const double skip = UnitsToPoints(WordAdvances(StandardTextFont::Mono).space * spaces, size);
        Rect(x + skip - 1.5, top + 1.0, width - skip + 3.0, lh, fill);
    }

    // A line through struck text, as the Unicode renderer draws it. A leading space of the
    // piece is not struck.
    RAYOMD_COLD void StrikeThrough(double x, double baseline, double width, double size, std::string_view text,
        uint8_t styleBits, std::string_view color) {
        size_t spaces = 0;
        while (spaces < text.size() && text[spaces] == ' ') spaces++;
        const double skip = UnitsToPoints(StyleAdvances(styleBits).space * spaces, size);
        if (width <= skip) return;
        TailWriter out(content, 32 + color.size() + kOperandBytes * 4);
        out.Lit("q ");
        out.Bytes(color);
        out.Lit(" RG 0.55 w ");
        out.Fixed(x + skip);
        out.Lit(" ");
        out.Fixed(baseline + size * 0.34);
        out.Lit(" m ");
        out.Fixed(x + width);
        out.Lit(" ");
        out.Fixed(baseline + size * 0.34);
        out.Lit(" l S Q\n");
    }

    // HTML's <mark> behind a piece of text (`mark`, painted before the text) or <u> under it (after
    // it, in the text's colour), from its first glyph: a leading space of the piece stays clear.
    RAYOMD_COLD void PaintDecor(double x, double baseline, double width, double size, std::string_view text,
        uint8_t styleBits, bool mark, std::string_view color) {
        size_t spaces = 0;
        while (spaces < text.size() && text[spaces] == ' ') spaces++;
        const double skip = UnitsToPoints(StyleAdvances(styleBits).space * spaces, size);
        if (width <= skip) return;
        if (mark) Rect(x + skip, baseline + size * 0.88, width - skip, size * 1.10, kMarkFill);
        else Rect(x + skip, baseline - size * 0.0825, width - skip, size * 0.055, color);
    }

    struct AsciiSpan {
        std::string text;
        SharedUrl url;
        uint8_t style = 0;  // kStyle* bits
        int math = -1;   // index into `math` when the span is a formula; text is empty then
    };

    struct AsciiWord {
        std::string text;
        SharedUrl url;
        uint8_t style = 0;
        int math = -1;
    };

    void AddLink(double x, double baseline, double width, double size, const SharedUrl& url) {
        if (url.empty() || width <= 0.0 || pageLinks.empty()) return;
        AddLinkRect(pageLinks.back(), x, baseline, width, size, url);
    }

    // AddLink for a run of `runs`, whose target is a view into their parse: one copy of it for all
    // the link's rectangles (RunLinkUrls).
    template <typename Runs>
    RAYOMD_HOT_INLINE void AddRunLink(double x, double baseline, double width, double size, std::string_view url,
        const Runs& runs) {
        if (url.empty() || width <= 0.0 || pageLinks.empty()) return;
        AddLinkRect(pageLinks.back(), x, baseline, width, size, runLinkUrls.Get(url, runs.parse));
    }

    void PushAsciiSpan(std::vector<AsciiSpan>& spans, std::string&& text, SharedUrl&& url, uint8_t styleBits) {
        if (text.empty()) return;
        if (!spans.empty() && spans.back().url == url && spans.back().style == styleBits && spans.back().math == kNoFormula) {
            spans.back().text += text;
        } else {
            spans.emplace_back();
            AsciiSpan& span = spans.back();
            span.text = std::move(text);
            span.url = std::move(url);
            span.style = styleBits;
        }
    }

    // A formula becomes one span that refers to the pool. A formula that is empty
    // or cannot fit the line is shown as its TeX source in code style instead.
    RAYOMD_MATH_COLD void PushAsciiMathSpan(std::vector<AsciiSpan>& spans, const Internal::InlineSpan& span, double size,
        double width, bool bold) {
        if (Internal::IsScript(span.math)) {
            // <sup> or <sub>: its text as one box in the pool, at the size of a note's number.
            const double scriptWidth = AsciiTextWidth(span.text, size * kNoteSizeFactor, StandardTextFont::Regular);
            MathAppend(spans).math = math.AddScript(span.text, scriptWidth, size, span.math == Internal::InlineMath::Sub);
            return;
        }
        const int note = FootnoteNumber(footnotes, span);
        if (note != 0 || span.math == Internal::InlineMath::Note) {
            PushAsciiNoteSpan(spans, note, span.text, size);
            return;
        }
        std::string utf8;
        int index = math.Add(MathSource(span.text, utf8), size, span.math == Internal::InlineMath::Display, bold,
            width, MaxMathHeight(), MathFallback());
        AsciiSpan& added = MathAppend(spans);
        if (index < 0) {
            added.text = MathSourceText(span);
            added.style = kStyleCode;
            math.MarkSourceShown();
            return;
        }
        added.math = index;
        if (t_emoji != nullptr) added.url = span.url;       // that of a link around an emoji
    }

    // A footnote reference as one box in the pool; one to a note the document lost, as written.
    RAYOMD_MATH_COLD void PushAsciiNoteSpan(std::vector<AsciiSpan>& spans, int note, const std::string& label, double size) {
        if (note == 0) {
            MathAppend(spans).text = "[^" + label + "]";
            return;
        }
        const std::string number = std::to_string(note);
        const double width = AsciiTextWidth(number, size * kNoteSizeFactor, StandardTextFont::Regular);
        MathAppend(spans).math = math.AddNote(note, width, size);
    }

    // A footnote reference: its number raised, in the link colour, linking to the note ("#^N").
    // The first reference of a note is where the note's number links back to ("#^rN").
    RAYOMD_MATH_COLD double PaintNote(int index, double x, double baseline) {
        const int note = math.Note(index);
        const double size = math.NoteSize(index);
        const double raised = baseline + size * kNoteRiseFactor;
        const double width = math.Width(index);
        const std::string number = std::to_string(note);
        Text(x, raised, size * kNoteSizeFactor, number, "F1", linkColor);
        AddLink(x, raised, width, size * kNoteSizeFactor, SharedUrl("#^" + number));
        if (pageNotes == nullptr) noteMarks.MarkReference(note, pageStarts.size() - 1, baseline + size);
        else NoteReferenced(*pageNotes, noteMarks, note, pageStarts.size() - 1, baseline + size);
        return width;
    }

    // A script: its text in `color`, raised as a note's number or lowered, no link.
    RAYOMD_MATH_COLD double PaintScript(int index, double x, double baseline, std::string_view color) {
        const double size = math.NoteSize(index);
        const double shift = math.Script(index) == 2 ? -size * kScriptDropFactor : size * kNoteRiseFactor;
        Text(x, baseline + shift, size * kNoteSizeFactor, math.ScriptText(index), "F1", color);
        return math.Width(index);
    }

    std::vector<AsciiSpan> ParseAsciiLinkSpans(const std::string& text, double size, double width) {
        std::vector<AsciiSpan> spans;
        std::vector<Internal::InlineSpan> inlineSpans = Internal::ParseInlineSpans(text);
        spans.reserve(inlineSpans.size());
        for (Internal::InlineSpan& span : inlineSpans) {
            if (span.math != Internal::InlineMath::None) {
                PushAsciiMathSpan(spans, span, size, width, false);
                continue;
            }
            if (span.lineBreak && t_emoji != nullptr) {
                MathAppend(spans).math = kLineBreak;
                continue;
            }
            PushAsciiSpan(spans, std::move(span.text), std::move(span.url), SpanStyle(span));
        }
        return spans;
    }

    // Heading and table-cell text (Block::hasMath): plain text with formulas between
    // kMathTextOpen and kMathTextClose. No Markdown is interpreted here.
    RAYOMD_MATH_COLD std::vector<AsciiSpan> MathTextSpans(const std::string& text, double size, double width, bool bold) {
        std::vector<AsciiSpan> spans;
        Internal::ForEachMathTextSegment(text, [&](std::string_view segment, bool isMath) {
            if (!isMath) {
                if (!segment.empty()) MathAppend(spans).text.assign(segment.data(), segment.size());
                return;
            }
            Internal::InlineSpan span;
            span.text.assign(segment.data(), segment.size());
            span.math = Internal::InlineMath::Inline;
            PushAsciiMathSpan(spans, span, size, width, bold);
        });
        return spans;
    }

    // Word list of formula-bearing text: the words WrapAsciiLinks walks, plus one word
    // per formula.
    RAYOMD_MATH_COLD std::vector<AsciiWord> SplitAsciiMathWords(const std::vector<AsciiSpan>& spans) {
        std::vector<AsciiWord> words;
        for (const AsciiSpan& span : spans) {
            if (span.math != kNoFormula) {
                AsciiWord& box = MathAppend(words);
                box.math = span.math;
                if (t_emoji != nullptr) box.url = span.url;
                continue;
            }
            const size_t length = span.text.size();
            for (size_t start = 0; start < length;) {
                while (start < length && IsSpace(span.text[start])) start++;
                size_t end = start;
                while (end < length && !IsSpace(span.text[end])) end++;
                if (end > start) {
                    AsciiWord& word = MathAppend(words);
                    word.text.assign(span.text, start, end - start);
                    word.url = span.url;
                    word.style = span.style;
                }
                start = end;
            }
        }
        return words;
    }

    // Appends one word to the line being filled, with a leading space when `spaced`. It is
    // merged into the previous span when link, code and emphasis are the same.
    void AppendAsciiWord(std::vector<AsciiSpan>& line, std::string_view word, bool spaced, const SharedUrl& url,
        uint8_t styleBits) {
        if (!line.empty()) {
            AsciiSpan& last = line.back();
            if (last.url == url && last.style == styleBits) {
                if (spaced) last.text.push_back(' ');
                last.text.append(word.data(), word.size());
                return;
            }
        }
        line.emplace_back();
        AsciiSpan& span = line.back();
        span.text.reserve(word.size() + 1);
        if (spaced) span.text.push_back(' ');
        span.text.append(word.data(), word.size());
        span.url = url;
        span.style = styleBits;
    }

    // Exact width of text next to formulas and of heading and table-cell text with formulas,
    // in the font that shows it.
    static double MathTextWidth(std::string_view text, double size, bool mono, bool bold) {
        return Internal::StandardTextWidth(text, size, mono ? Internal::StandardTextFont::Mono :
            (bold ? Internal::StandardTextFont::Bold : Internal::StandardTextFont::Regular));
    }

    // Line filling for text that contains at least one formula. Same greedy rule as
    // WrapAsciiRuns: words that touch in the source (joins) stay together without a space,
    // a formula is one unbreakable word, and a $$...$$ formula gets a line of its own.
    // `bold` text (headings, header cells) is measured in Helvetica-Bold, like bold emphasis.
    RAYOMD_MATH_COLD std::vector<std::vector<AsciiSpan>> WrapAsciiMathWords(const std::vector<AsciiWord>& words,
        const std::vector<unsigned char>& joins, double width, double size, bool bold) {
        std::vector<std::vector<AsciiSpan>> lines;
        std::vector<AsciiSpan> line;
        double lineWidth = 0.0;
        const double spaceWidth = UnitsToPoints(WordAdvances(StandardTextFont::Regular).space, size);
        const double codeSpaceWidth = UnitsToPoints(WordAdvances(StandardTextFont::Mono).space, size);
        auto wordFont = [bold](const AsciiWord& word) {
            return StyleFont(bold ? static_cast<uint8_t>(word.style | kStyleBold) : word.style);
        };
        std::vector<double> widths(words.size());
        for (size_t index = 0; index < words.size(); index++) {
            const AsciiWord& word = words[index];
            widths[index] = word.math >= 0 ? math.Width(word.math) : AsciiTextWidth(word.text, size, wordFont(word));
        }
        // Appends text to the line: merged into the previous span when the style is the
        // same (never into a formula), as AppendAsciiWord does for plain text.
        auto appendText = [&](std::string text, const SharedUrl& url, uint8_t styleBits) {
            if (!line.empty()) {
                AsciiSpan& last = line.back();
                if (last.math < 0 && last.style == styleBits && last.url == url) {
                    last.text += text;
                    return;
                }
            }
            AsciiSpan& added = MathAppend(line);
            added.text = std::move(text);
            added.url = url;
            added.style = styleBits;
        };
        auto flush = [&]() {
            if (!line.empty()) MathAppend(lines).swap(line);
            line.clear();
            lineWidth = 0.0;
        };

        bool groupOverflows = false;
        for (size_t index = 0; index < words.size(); index++) {
            const AsciiWord& word = words[index];
            if (word.math != kNoFormula) {
                if (word.math == kLineBreak) {
                    // The line ends here, and one more after it leaves an empty line.
                    if (!line.empty()) flush();
                    else if (!lines.empty() && words[index - 1].math == kLineBreak) MathAppend(lines);
                    continue;
                }
                if (math.IsDisplay(word.math)) {
                    flush();
                    MathAppend(MathAppend(lines)).math = word.math;
                    continue;
                }
            }
            // The space before a word is shown, and measured, in the font of that word.
            const double space = (word.style & kStyleCode) ? codeSpaceWidth : spaceWidth;
            const bool joined = joins[index] != 0;
            bool needsSpace = !line.empty() && !joined;
            if (!joined) {
                double groupWidth = widths[index];
                for (size_t next = index + 1; next < words.size() && joins[next] != 0 &&
                    !(words[next].math >= 0 && math.IsDisplay(words[next].math)); next++) {
                    groupWidth += widths[next];
                }
                if (!line.empty() && lineWidth + groupWidth + (needsSpace ? space : 0.0) > width) {
                    flush();
                    needsSpace = false;
                }
                groupOverflows = lineWidth + groupWidth + (needsSpace ? space : 0.0) > width;
            } else if (groupOverflows && !line.empty() && lineWidth + widths[index] > width) {
                // Words that touch but are wider than a line together break where they touch.
                flush();
            }
            if (word.math >= 0) {
                if (needsSpace) {
                    appendText(" ", SharedUrl(), 0);
                    lineWidth += spaceWidth;
                }
                MathAppend(line).math = word.math;
                if (t_emoji != nullptr) LinkBox(line, word.url);
                lineWidth += widths[index];
                continue;
            }
            if (widths[index] > width) {
                // A word wider than the line is split by character, as WrapAsciiText does.
                flush();
                std::string part;
                double partWidth = 0.0;
                for (char ch : word.text) {
                    double chWidth = AsciiCharWidth(ch, size, wordFont(word));
                    if (!part.empty() && partWidth + chWidth > width) {
                        appendText(std::move(part), word.url, word.style);
                        flush();
                        part.clear();
                        partWidth = 0.0;
                    }
                    part.push_back(ch);
                    partWidth += chWidth;
                }
                appendText(std::move(part), word.url, word.style);
                lineWidth = partWidth;
                continue;
            }
            std::string textRun = word.text;
            double wordWidth = widths[index];
            if (needsSpace) {
                textRun.insert(textRun.begin(), ' ');
                wordWidth += space;
            }
            appendText(std::move(textRun), word.url, word.style);
            lineWidth += wordWidth;
        }

        flush();
        if (lines.empty()) MathAppend(lines);
        return lines;
    }

    // Wraps heading or table-cell text that carries formulas (Block::hasMath).
    // With `markdown` it is inline Markdown.
    RAYOMD_MATH_COLD std::vector<std::vector<AsciiSpan>> WrapMathText(const std::string& text, double width, double size, bool bold,
        bool markdown = false) {
        std::vector<AsciiSpan> spans = markdown ? ParseAsciiLinkSpans(text, size, width) : MathTextSpans(text, size, width, bold);
        std::vector<AsciiWord> words = SplitAsciiMathWords(spans);
        return WrapAsciiMathWords(words, MarkWordJoins(spans, words.size()), width, size, bold);
    }

    using MathCell = MathTableCell<AsciiSpan, AsciiLines>;
    std::vector<MathCell> mathTableCells;   // RenderMathTable's cells, by column

    // A table cell inside a table with formulas. A cell without a formula wraps
    // exactly as RenderTable wraps it.
    RAYOMD_MATH_COLD void WrapMathCell(std::string_view cell, double width, double size, bool bold, MathCell& out) {
        out.formula = memchr(cell.data(), Internal::kMathTextOpen, cell.size()) != nullptr || out.markdown;
        if (out.formula) out.formulaLines = WrapMathText(std::string(cell), width, size, bold, out.markdown);
        else WrapAsciiTextCold(cell, width, size, bold ? StandardTextFont::Bold : StandardTextFont::Regular, out.plain);
    }

    static constexpr bool HasRight() { return false; }
    MathLineExtent MathCellExtent(const MathCell& cell, size_t i) const {
        return cell.formula ? MeasureMathLine(math, cell.formulaLines[i], kCellSize, kCellLine) : MathLineExtent{};
    }

    // A plain line's width as the font shows it: not the wrapped width, which counts bytes
    // without a glyph as RenderTable does.
    double MathCellLineWidth(const MathCell& cell, size_t i, double size, bool bold) const {
        if (cell.formula) return MathLineWidth(cell.formulaLines[i], size, bold);
        return MathTextWidth(cell.plain.Text(i), size, false, bold);
    }

    RAYOMD_MATH_COLD void PaintMathCellLine(const MathCell& cell, size_t i, double x, double baseline, double size,
        std::string_view color, bool bold) {
        if (!cell.formula) Text(x, baseline, size, cell.plain.Text(i), bold ? "F2" : "F1", color);
        else if (cell.markdown) PaintMarkdownLine(cell.formulaLines[i], x, baseline + size, baseline, size, kCellLine, color, bold);
        else PaintMathTextLine(cell.formulaLines[i], x, baseline, size, color, bold);
    }

    double MathLineWidth(const std::vector<AsciiSpan>& line, double size, bool bold) const {
        double width = 0.0;
        for (const AsciiSpan& span : line) {
            width += span.math >= 0 ? math.Width(span.math) : MathTextWidth(span.text, size, false, bold);
        }
        return width;
    }

    // Paints a line of inline Markdown with formulas or emoji, of a paragraph or a cell, from x: its text of `size` in
    // `textColor` or what its style has, all of it `bold` in a header cell. Its box begins at `top` and is `lh` high.
    RAYOMD_MATH_COLD void PaintMarkdownLine(const std::vector<AsciiSpan>& line, double x, double top, double baseline, double size, double lh,
        std::string_view textColor, bool bold) {
        for (const AsciiSpan& span : line) {
            if (span.math >= 0) {
                if (t_emoji != nullptr) AddLink(x, baseline, math.Width(span.math), size, span.url);
                x += math.Script(span.math) != 0 ? PaintScript(span.math, x, baseline, textColor)
                    : math.Note(span.math) != 0 ? PaintNote(span.math, x, baseline)
                    : math.Emit(span.math, content, x, baseline, textColor);
                continue;
            }
            const uint8_t look = bold ? static_cast<uint8_t>(span.style | kStyleBold) : span.style;
            const bool code = (look & kStyleCode) != 0;
            const double width = MathTextWidth(span.text, size, code, (look & kStyleBold) != 0);
            if (code) CodeBackground(x, top, width, lh, span.text, size, textColors->codeFill);
            const std::string_view color = span.url.empty() ? (code ? textColors->code : textColor) : linkColor;
            if (look & kStyleMark) PaintDecor(x, baseline, width, size, span.text, look, true, color);
            Text(x, baseline, size, span.text, StyleFontName(look), color);
            if (look & kStyleStrike) StrikeThrough(x, baseline, width, size, span.text, look, color);
            if (look & kStyleUnderline) PaintDecor(x, baseline, width, size, span.text, look, false, color);
            AddLink(x, baseline, width, size, span.url);
            x += width;
        }
    }

    // Paints a line of plain text and formulas in one colour (headings, table cells).
    RAYOMD_MATH_COLD void PaintMathTextLine(const std::vector<AsciiSpan>& line, double x, double baseline, double size,
        std::string_view color, bool bold) {
        double cursor = x;
        for (const AsciiSpan& span : line) {
            if (span.math >= 0) {
                cursor += math.Note(span.math) != 0 ? PaintNote(span.math, cursor, baseline)
                    : math.Emit(span.math, content, cursor, baseline, color);
                continue;
            }
            Text(cursor, baseline, size, span.text, bold ? "F2" : "F1", color);
            cursor += MathTextWidth(span.text, size, false, bold);
        }
    }

    void TableFill(double x, double top, double w, double h) { Rect(x, top, w, h, documentColors.tableFill); }
    RAYOMD_HOT_INLINE void TableStroke(const TableColumn& column, const CellBorderText& row) { AppendCellBorder(content, column, row); }
    std::string_view TableTextColor(bool) const { return documentColors.body.text; }

    // One piece of a wrapped line: text[begin, end) of the paragraph's run buffer, in the
    // link, code and emphasis state of the span it came from.
    struct AsciiRun {
        uint32_t begin = 0;
        uint32_t end = 0;
        uint32_t widthUnits = 0;        // advance of the text in AFM units; a run never outgrows its line
        uint8_t style = 0;              // kStyle* bits
        std::string_view url;           // link target, in AsciiRuns::parsed
    };

    // A stretch of the parsed text in one link, code and emphasis state.
    struct AsciiSegment {
        uint32_t begin = 0;
        uint32_t end = 0;
        uint8_t style = 0;
        std::string_view url;
    };

    // The wrapped lines of one paragraph, kept flat: the text of every run lies in one
    // buffer and a line is a range of runs. One object serves all paragraphs, so wrapping
    // builds no string and no vector per line.
    struct AsciiRuns {
        Internal::InlineRuns parsed;        // the paragraph as parsed; holds the link targets
        uint64_t parse = 0;                 // NextRunsParse of `parsed`, for RunLinkUrls
        std::vector<AsciiSegment> segments;
        std::string text;
        std::vector<AsciiRun> runs;
        std::vector<uint32_t> lineEnds;     // one past the last run of each line
        bool plain = false;                 // no byte of the parsed text needs escaping (HasLiteralSpecial)

        std::string_view Text(const AsciiRun& run) const {
            return std::string_view(text.data() + run.begin, run.end - run.begin);
        }
        // AsciiTextWidth(Text(run), size, StyleFont(run.style)), without reading the text again.
        double Width(const AsciiRun& run, double size) const {
            return UnitsToPoints(run.widthUnits, size);
        }
        size_t Bytes() const {
            return KeptBytes(parsed) + KeptBytes(segments) + KeptBytes(text) + KeptBytes(runs) + KeptBytes(lineEnds);
        }
        // Page footnotes (SwapFootBuffers), member by member: std::swap of the whole struct got a
        // second caller and went out of line in the destructor's KeptBuffer::Give.
        RAYOMD_COLD void Swap(AsciiRuns& other) {
            SwapInlineRuns(parsed, other.parsed);
            std::swap(parse, other.parse);
            segments.swap(other.segments);
            text.swap(other.text);
            runs.swap(other.runs);
            lineEnds.swap(other.lineEnds);
            std::swap(plain, other.plain);
        }
    };
    AsciiRuns paragraphRuns;
    std::vector<AsciiRuns> tableCells;      // the cells with inline Markdown of a table row, by column
    std::vector<AsciiLines> tableLines;     // the other cells of a table row, by column

    // Paints runs [begin, end) of `runs` as one line from x: code backgrounds `lh` high from
    // `top`, the text on `baseline`, strike lines and link rectangles.
    RAYOMD_SHARED void PaintAsciiRuns(const AsciiRuns& runs, size_t begin, size_t end, double x, double top,
        double baseline, double size, double lh, const RunColors& colors) {
        for (size_t index = begin; index < end; index++) {
            const AsciiRun& run = runs.runs[index];
            const double spanWidth = runs.Width(run, size);
            const bool code = (run.style & kStyleCode) != 0;
            if (code) CodeBackground(x, top, spanWidth, lh, runs.Text(run), size, colors.codeFill);
            const std::string_view color = run.url.empty() ? (code ? colors.code : colors.text) : linkColor;
            if (run.style & kStyleMark) PaintDecor(x, baseline, spanWidth, size, runs.Text(run), run.style, true, color);
            Text(x, baseline, size, runs.Text(run), StyleFontName(run.style), color, runs.plain);
            if (run.style & kStyleStrike) StrikeThrough(x, baseline, spanWidth, size, runs.Text(run), run.style, color);
            if (run.style & kStyleUnderline) PaintDecor(x, baseline, spanWidth, size, runs.Text(run), run.style, false, color);
            AddRunLink(x, baseline, spanWidth, size, run.url, runs);
            x += spanWidth;
        }
    }

    // AFM units of parsed text [begin, end) from segment `first` on, each byte in the font of its
    // segment: a word too long for the prefix sums (WrapMeasure).
    RAYOMD_COLD static uint64_t LongRunUnits(const AsciiRuns& out, size_t first, size_t begin, size_t end) {
        const char* const source = out.parsed.text.data();
        uint64_t units = 0;
        for (size_t piece = first; begin < end; piece++) {
            const size_t stop = std::min<size_t>(end, out.segments[piece].end);
            const uint16_t* advances = StyleAdvances(out.segments[piece].style).byte;
            for (; begin < stop; begin++) units += advances[static_cast<unsigned char>(source[begin])];
        }
        return units;
    }

    // What PlaceWideAsciiWord hands back: by value, so WrapAsciiInline keeps them in registers.
    struct AsciiLineState {
        char* cursor;
        size_t lineStart;
        uint64_t lineUnits;
    };

    // Appends `length` bytes of parsed text at `from`, `units` wide, in link and style state
    // `url` and `style`, to the line whose first run is `lineStart`, after a space `spaceUnits`
    // wide unless that is 0. The text joins the last run of the line when the state is the
    // same. Buffer starts come by value: a byte written through `cursor` might alias `out`.
    // The bytes are copied late: what was copied ends at `cursor`, and `pendingLength` bytes of
    // parsed text at `pending` come next. Text that goes on where the pending bytes end in the
    // parsed text (a word one space after the one before, a word across spans) joins them, so
    // a line takes a copy or two instead of a call per word; FlushAsciiRunText copies the rest.
    static RAYOMD_HOT_INLINE void AppendAsciiRunText(AsciiRuns& out, char* textBegin, char*& cursor,
        const char*& pending, size_t& pendingLength, size_t lineStart, uint8_t style, std::string_view url,
        const char* from, size_t length, uint32_t units, uint32_t spaceUnits) {
        AsciiRun* run = out.runs.size() != lineStart ? &out.runs.back() : nullptr;
        const size_t offset = static_cast<size_t>(cursor - textBegin) + pendingLength;
        if (!run || run->style != style || !SameText(run->url, url)) {
            out.runs.emplace_back();
            run = &out.runs.back();
            run->begin = static_cast<uint32_t>(offset);
            run->style = style;
            run->url = url;
        }
        const size_t spaced = spaceUnits != 0 ? 1 : 0;
        if (pending + pendingLength == from - spaced && (spaced == 0 || from[-1] == ' ')) {
            pendingLength += spaced + length;
        } else {
            memcpy(cursor, pending, pendingLength);
            cursor += pendingLength;
            if (spaced != 0) *cursor++ = ' ';
            pending = from;
            pendingLength = length;
        }
        run->widthUnits += units + spaceUnits;
        run->end = static_cast<uint32_t>(offset + spaced + length);
    }

    static RAYOMD_HOT_INLINE void FlushAsciiRunText(char*& cursor, const char* pending, size_t& pendingLength) {
        memcpy(cursor, pending, pendingLength);
        cursor += pendingLength;
        pendingLength = 0;
    }

    // A word wider than a whole line, cut by character where the line is full; the last part
    // stays open for the words after it. The line is empty when this is called.
    RAYOMD_COLD static AsciiLineState PlaceWideAsciiWord(AsciiRuns& out, char* cursor, size_t lineStart,
        uint64_t lineUnits, size_t firstSegment, size_t wordStart, size_t wordEnd, uint64_t maxUnits) {
        char* const textBegin = &out.text[0];
        const char* const source = out.parsed.text.data();
        const char* pending = source;
        size_t pendingLength = 0;
        for (size_t piece = firstSegment, begin = wordStart; begin < wordEnd; piece++) {
            const AsciiSegment& current = out.segments[piece];
            const uint16_t* advances = StyleAdvances(current.style).byte;
            const size_t end = std::min<size_t>(wordEnd, current.end);
            size_t partStart = begin;
            uint32_t partUnits = 0;
            for (size_t ch = begin; ch < end; ch++) {
                const unsigned charUnits = advances[static_cast<unsigned char>(source[ch])];
                if (lineUnits + partUnits + charUnits > maxUnits && (ch > partStart || out.runs.size() != lineStart)) {
                    // The next line begins with source[ch], or behind a '/' or '-' of this piece before it.
                    const size_t cut = ch > partStart ? WordPartEnd(source, partStart, ch) : ch;
                    if (cut > partStart) {
                        partUnits -= static_cast<uint32_t>(LongWordUnits(source, cut, ch, advances));
                        AppendAsciiRunText(out, textBegin, cursor, pending, pendingLength, lineStart, current.style,
                            current.url, source + partStart, cut - partStart, partUnits, 0);
                    }
                    out.lineEnds.push_back(static_cast<uint32_t>(out.runs.size()));
                    lineStart = out.runs.size();
                    lineUnits = 0;
                    partStart = cut;
                    partUnits = 0;
                    ch = cut - 1;
                    continue;
                }
                partUnits += charUnits;
            }
            if (end > partStart) {
                AppendAsciiRunText(out, textBegin, cursor, pending, pendingLength, lineStart, current.style, current.url,
                    source + partStart, end - partStart, partUnits, 0);
                lineUnits += partUnits;
            }
            begin = end;
        }
        FlushAsciiRunText(cursor, pending, pendingLength);
        return { cursor, lineStart, lineUnits };
    }

    // Wraps `text` into `out` with the line breaks and span boundaries of WrapAsciiLinks. A word
    // is everything between two white spaces of the source, so it may cross link, code and
    // emphasis boundaries ("[link](u).", "`code`s"): it gets no space and no line break inside,
    // and is cut by character only when it is wider than a whole line. Returns false for text
    // with explicit line breaks or possible formulas, which take the general path.
    bool WrapAsciiRuns(const std::string& text, double width, double size, AsciiRuns& out) {
        const unsigned test = Internal::ParagraphRunsTest(text, footnotes != nullptr);
        if (test == Internal::kParagraphGeneral) return false;
        // A paragraph with HTML scripts (<sup>, <sub>) takes the general path, which boxes them.
        return WrapAsciiInline(text, width, size, 0, out, false, test == Internal::kParagraphSymbol) && !out.parsed.scripts;
    }

    // WrapAsciiRuns for one line of inline Markdown without formulas, such as a table cell;
    // every run gets the style bits `baseStyle` too (a bold header). Returns false only for
    // text too long for the run offsets. `recognizeMath` false (text without '$' and "\(")
    // spares the parser its own search for them, `maySymbols` false (text without 0xE2) the
    // search for status symbols.
    bool WrapAsciiInline(std::string_view text, double width, double size, uint8_t baseStyle, AsciiRuns& out,
        bool recognizeMath = true, bool maySymbols = true) {
        if (text.size() >= 0x40000000u) return false;
        Internal::ParseInlineRuns(text, out.parsed, recognizeMath, Internal::kDefaultLookaheadBudget, maySymbols);
        out.parse = NextRunsParse();
        out.segments.clear();
        out.runs.clear();
        out.lineEnds.clear();
        out.plain = !RayoMd::Text::HasLiteralSpecial(out.parsed.text);
        const std::vector<Internal::InlineRun>& parsed = out.parsed.runs;
        for (size_t first = 0; first < parsed.size();) {
            const uint8_t styleBits = static_cast<uint8_t>(SpanStyle(parsed[first]) | baseStyle);
            const std::string_view url = out.parsed.Url(parsed[first]);
            size_t last = first;
            while (last + 1 < parsed.size() && (SpanStyle(parsed[last + 1]) | baseStyle) == styleBits &&
                out.parsed.Url(parsed[last + 1]) == url) {
                last++;
            }
            out.segments.push_back({ static_cast<uint32_t>(parsed[first].begin), static_cast<uint32_t>(parsed[last].end),
                styleBits, url });
            first = last + 1;
        }
        // Every word is written once, with at most one space in front of it. The buffer only
        // grows: resized to each paragraph, it zero-filled twice the paragraph first.
        const size_t room = out.parsed.text.size() * 2 + 1;
        if (out.text.size() < room) out.text.resize(room);
        char* const textBegin = &out.text[0];
        char* cursor = textBegin;
        const char* const source = out.parsed.text.data();
        const char* pending = source;       // parsed text to copy at `cursor`, `pendingLength` bytes
        size_t pendingLength = 0;
        size_t lineStart = 0;       // index of the first run of the line being filled
        uint64_t lineUnits = 0;
        const uint64_t maxUnits = MaxUnits(width, size);

        // The units of every byte in the font of its segment, and the words, one pass each: a
        // word is one subtraction, and the loop below takes a line's words without a branch that
        // mispredicts at each word's end.
        const size_t segmentCount = out.segments.size();
        const AsciiSegment* const segments = out.segments.data();
        const size_t total = segmentCount != 0 ? out.segments.back().end : 0;
        const WrapMeasure::View measured = WrapScratch().Size(total);
        const uint32_t* const prefix = measured.prefix;
        const size_t firstEnd = segmentCount != 0 ? std::min<size_t>(segments[0].end, total) : 0;
        uint32_t* const bounds = measured.bounds;
        const size_t words =
            WrapMeasure::Words(source, total, firstEnd, StyleAdvances(segmentCount != 0 ? segments[0].style : 0).byte, measured);
        bounds[words * 2] = static_cast<uint32_t>(total);   // past the last word: the end
        for (size_t segment = 1, begin = firstEnd; segment < segmentCount; segment++) {
            const size_t end = segments[segment].end;
            if (end <= begin) continue;
            Internal::SumAdvances(source + begin, end - begin, StyleAdvances(segments[segment].style).byte,
                measured.prefix + begin);
            begin = end;
        }

        size_t segment = 0;
        size_t segmentStart = 0;    // where the bytes of `segment` begin: the end of the one before
        for (size_t word = 0;; word++) {
            // The segment of the word's first byte (past the last word, the end); a <br> passed
            // on the way is one space: the line ends there, and each one more after it leaves an
            // empty line.
            const size_t wordStart = bounds[word * 2];
            while (segment < segmentCount && segments[segment].end <= wordStart) {
                if (segments[segment].style & kStyleBreak) {
                    for (size_t count = segments[segment].end - segmentStart; count != 0; count--) {
                        if (out.runs.size() == lineStart && out.lineEnds.empty()) continue;
                        out.lineEnds.push_back(static_cast<uint32_t>(out.runs.size()));
                        lineStart = out.runs.size();
                        lineUnits = 0;
                    }
                }
                segmentStart = segments[segment].end;
                segment++;
            }
            if (word == words) break;
            size_t wordEnd = bounds[word * 2 + 1];
            const AsciiSegment& current = segments[segment];
            const uint32_t segmentSpace = StyleAdvances(current.style).space;
            // A word that reaches past the end of its segment goes on in the segments after it:
            // "[link](u)." and "`code`s" are one word each.
            const bool pieces = wordEnd > current.end;
            const uint64_t wordUnits = wordEnd - wordStart < Internal::kPrefixWordBytes
                ? static_cast<uint32_t>(prefix[wordEnd] - prefix[wordStart]) : LongRunUnits(out, segment, wordStart, wordEnd);

            uint32_t spaceUnits = out.runs.size() != lineStart ? segmentSpace : 0;
            if (spaceUnits != 0 && lineUnits + spaceUnits + wordUnits > maxUnits) {
                out.lineEnds.push_back(static_cast<uint32_t>(out.runs.size()));
                lineStart = out.runs.size();
                lineUnits = 0;
                spaceUnits = 0;
            }
            if (wordUnits > maxUnits) {
                FlushAsciiRunText(cursor, pending, pendingLength);
                const AsciiLineState state = PlaceWideAsciiWord(out, cursor, lineStart, lineUnits, segment, wordStart, wordEnd, maxUnits);
                cursor = state.cursor;
                lineStart = state.lineStart;
                lineUnits = state.lineUnits;
                continue;
            }
            lineUnits += spaceUnits + wordUnits;
            if (pieces) {
                // In one piece per segment the word touches.
                for (size_t piece = segment, begin = wordStart; begin < wordEnd; piece++) {
                    const AsciiSegment& part = segments[piece];
                    const size_t end = std::min<size_t>(wordEnd, part.end);
                    if (end <= begin) continue;
                    const uint64_t units = end - begin < Internal::kPrefixWordBytes
                        ? static_cast<uint32_t>(prefix[end] - prefix[begin]) : LongRunUnits(out, piece, begin, end);
                    AppendAsciiRunText(out, textBegin, cursor, pending, pendingLength, lineStart, part.style, part.url,
                        source + begin, end - begin, static_cast<uint32_t>(units), spaceUnits);
                    spaceUnits = 0;
                    begin = end;
                }
                continue;
            }
            AppendAsciiRunText(out, textBegin, cursor, pending, pendingLength, lineStart, current.style, current.url,
                source + wordStart, wordEnd - wordStart, static_cast<uint32_t>(wordUnits), spaceUnits);
            // The words after it in its segment one space apart, as long as they fit, join its
            // run and the pending text, which ends where the word does.
            const size_t joinedFrom = wordEnd;
            const size_t segmentEnd = current.end;
            uint64_t joinedUnits = 0;
            while (word + 1 < words) {
                const size_t nextStart = bounds[word * 2 + 2];
                const size_t nextEnd = bounds[word * 2 + 3];
                if (nextStart != wordEnd + 1 || nextEnd > segmentEnd || source[wordEnd] != ' ' ||
                    nextEnd - nextStart >= Internal::kPrefixWordBytes) {
                    break;
                }
                const uint64_t units = segmentSpace + static_cast<uint64_t>(static_cast<uint32_t>(prefix[nextEnd] - prefix[nextStart]));
                if (lineUnits + units > maxUnits) break;
                lineUnits += units;
                joinedUnits += units;
                wordEnd = nextEnd;
                word++;
            }
            AsciiRun& run = out.runs.back();
            run.widthUnits += static_cast<uint32_t>(joinedUnits);
            run.end += static_cast<uint32_t>(wordEnd - joinedFrom);
            pendingLength += wordEnd - joinedFrom;
        }

        FlushAsciiRunText(cursor, pending, pendingLength);
        // out.text keeps its size: the runs say where their text is.
        if (out.runs.size() != lineStart) out.lineEnds.push_back(static_cast<uint32_t>(out.runs.size()));
        if (out.lineEnds.empty()) out.lineEnds.push_back(0);
        return true;
    }

    std::vector<std::vector<AsciiSpan>> WrapAsciiLinks(const std::string& text, double width, double size) {
        if (text.find('\n') != std::string::npos) {
            std::vector<std::vector<AsciiSpan>> explicitLines;
            size_t start = 0;
            while (start <= text.size()) {
                size_t end = text.find('\n', start);
                std::string segment = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
                std::vector<std::vector<AsciiSpan>> wrapped = WrapAsciiLinks(segment, width, size);
                explicitLines.insert(explicitLines.end(), std::make_move_iterator(wrapped.begin()),
                    std::make_move_iterator(wrapped.end()));
                if (end == std::string::npos) break;
                start = end + 1;
            }
            return explicitLines;
        }
        std::vector<AsciiSpan> spans = ParseAsciiLinkSpans(text, size, width);
        if (math.Active()) {
            std::vector<AsciiWord> mathWords = SplitAsciiMathWords(spans);
            return WrapAsciiMathWords(mathWords, MarkWordJoins(spans, mathWords.size()), width, size, false);
        }
        std::vector<std::vector<AsciiSpan>> lines;
        lines.reserve(std::max<size_t>(1, text.size() / 72));
        std::vector<AsciiSpan> line;
        double lineWidth = 0.0;
        auto newLine = [&]() {
            lines.push_back(std::move(line));
            line.clear();
            lineWidth = 0.0;
        };
        // Width of what continues the word that ends span `index` without a space: the first
        // word of each following span, for as long as the span before it ends inside a word.
        auto gluedWidth = [&](size_t index) {
            double glued = 0.0;
            for (size_t next = index + 1; next < spans.size(); next++) {
                const std::string& following = spans[next].text;
                size_t end = 0;
                while (end < following.size() && !IsSpace(following[end])) end++;
                glued += AsciiTextWidth(std::string_view(following.data(), end), size, StyleFont(spans[next].style));
                if (end < following.size()) break;
            }
            return glued;
        };

        // The words are views into the spans: nothing is copied until a word lands in a line.
        // A word that starts a span where the span before ends inside a word continues that
        // word ("[link](u).", "`code`s"): no space and no line break between them.
        bool endsInWord = false;
        bool groupOverflows = false;
        for (size_t index = 0; index < spans.size(); index++) {
            const AsciiSpan& span = spans[index];
            const std::string& source = span.text;
            const StandardTextFont font = StyleFont(span.style);
            for (size_t at = 0; at < source.size();) {
                const bool glued = at == 0 && endsInWord && !IsSpace(source[0]);
                while (at < source.size() && IsSpace(source[at])) at++;
                size_t end = at;
                while (end < source.size() && !IsSpace(source[end])) end++;
                if (end == at) break;
                std::string_view word(source.data() + at, end - at);
                at = end;

                double wordWidth = AsciiTextWidth(word, size, font);
                const double spaceWidth = UnitsToPoints(WordAdvances(font).space, size);
                bool needsSpace = false;
                if (glued) {
                    // Only words glued into something wider than a line break where they touch.
                    if (groupOverflows && !line.empty() && lineWidth + wordWidth > width) newLine();
                } else {
                    const double groupWidth = end == source.size() ? wordWidth + gluedWidth(index) : wordWidth;
                    needsSpace = !line.empty();
                    double addWidth = groupWidth + (needsSpace ? spaceWidth : 0.0);
                    if (!line.empty() && lineWidth + addWidth > width) {
                        newLine();
                        needsSpace = false;
                    }
                    groupOverflows = lineWidth + groupWidth + (needsSpace ? spaceWidth : 0.0) > width;
                }

                if (wordWidth > width) {
                    // Wider than a whole line: cut by character; the last part stays open.
                    size_t partStart = 0;
                    double partWidth = 0.0;
                    for (size_t ch = 0; ch < word.size(); ch++) {
                        const double chWidth = AsciiCharWidth(word[ch], size, font);
                        if (lineWidth + partWidth + chWidth > width && (ch > partStart || !line.empty())) {
                            if (ch > partStart) AppendAsciiWord(line, word.substr(partStart, ch - partStart), false, span.url, span.style);
                            newLine();
                            partStart = ch;
                            partWidth = 0.0;
                        }
                        partWidth += chWidth;
                    }
                    AppendAsciiWord(line, word.substr(partStart), false, span.url, span.style);
                    lineWidth += partWidth;
                    continue;
                }

                if (needsSpace) wordWidth += spaceWidth;
                AppendAsciiWord(line, word, needsSpace, span.url, span.style);
                lineWidth += wordWidth;
            }
            if (!source.empty()) endsInWord = !IsSpace(source.back());
        }

        if (!line.empty()) lines.push_back(std::move(line));
        if (lines.empty()) lines.push_back({});
        return lines;
    }

    void DrawImage(int imageIndex, double x, double top, double w, double h) {
        std::string& c = content;
        c += "q ";
        AppendF(c, w);
        c += " 0 0 ";
        AppendF(c, h);
        c += " ";
        AppendF(c, x);
        c += " ";
        AppendF(c, top - h);
        c += " cm /";
        c += "Im";
        AppendSize(c, (size_t)imageIndex + 1);
        c += " Do Q\n";
    }

    // An image that cannot be shown: its alt text, or else its source, as a paragraph. The
    // text of a linked image is a link.
    void RenderImageFallback(const Block& block) {
        if (ShowPdfPages(*this, block)) return;
        const Internal::ImageSource& image = *block.image;
        std::string fallback = block.text.empty() ? image.src : block.text;
        if (fallback.empty()) fallback = "image";
        if (image.link.empty()) {
            if (block.align >= 2) RenderAlignedParagraph(fallback, block.align);
            else RenderParagraph(fallback);
            return;
        }
        const double lh = bodySize * 1.35;
        AsciiLines lines;
        WrapAsciiTextCold(fallback, textW, bodySize, StandardTextFont::Regular, lines);
        const SharedUrl link(image.link);
        for (size_t i = 0; i < lines.Count(); i++) {
            Ensure(lh);
            Text(margin, y - bodySize, bodySize, lines.Text(i), "F1", linkColor);
            AddLink(margin, y - bodySize, lines.Width(i), bodySize, link);
            y -= lh;
        }
        y -= 5.0;
    }

    // Paths, URLs and diagrams are UTF-8; transcoded Latin text goes back first, into `utf8`.
    bool HasWinAnsiText() const { return winAnsiText; }
    const std::string& ImagePath(const std::string& source, std::string& utf8) const {
        if (!winAnsiText || IsAllAscii(source)) return source;
        utf8 = RayoMd::Text::WinAnsiToUtf8(source);
        return utf8;
    }
    RAYOMD_COLD double FormulaHeight(const std::string& tex) {
        MathFormula formula;
        std::string utf8;
        if (!LayoutMathToFit(MathSource(tex, utf8), bodySize, true, false, textW, fitH - pageMargin * 2.0 - kDisplayMathAbove - 3.0,
                MathFallback(), formula)) return 0.0;
        return formula.Ascent() + formula.Descent();
    }
    // The height of a table's row as RenderTable or RenderMathTable draws it.
    RAYOMD_COLD double TableRowHeight(const Block& block, size_t row, const std::vector<TableColumn>& layout) {
        const size_t columns = layout.size();
        if (block.hasMath) return MathTableRowHeight(*this, block.rows, row, layout);
        AsciiRuns runs;
        AsciiLines plain;
        size_t lines = 1;
        for (size_t c = 0; c < columns; c++) {
            const std::string_view cell = block.rows[row][c];
            if (Internal::NeedsInlineParse(cell) && WrapAsciiInline(cell, layout[c].text, kCellSize, row == 0 ? kStyleBold : 0, runs)) {
                lines = std::max(lines, runs.lineEnds.size());
            } else {
                WrapAsciiTextCold(cell, layout[c].text, kCellSize, row == 0 ? StandardTextFont::Bold : StandardTextFont::Regular, plain);
                lines = std::max(lines, plain.Count());
            }
        }
        return static_cast<double>(lines) * kCellLine + kCellPad * 2.0;
    }
    // The height a page has for a picture and the 10 points after it, in a quote less what its panel takes; less
    // for one after a heading that would else have a page to itself (LeadRoom::After).
    double MaxImageHeight(const Block& block) const {
        return &block == fitted ? fittedHeight : fitH - pageMargin * 2.0 - 10.01 - (panel != nullptr ? 6.0 : 0.0);
    }
    const Block* fitted = nullptr;
    double fittedHeight = 0.0;

    // The height a block of an image, a row of them (the highest) or a diagram is drawn at; 0 for one shown as
    // text and for other code. What cannot be shown is counted when it is drawn.
    RAYOMD_COLD double PictureHeight(const Block& block) {
        int index = -1;
        double w = 0.0, h = 0.0;
        if (block.type == BlockType::Code) return block.codeLanguage == Internal::kMermaidCode && FitDiagram(block, index, w, h) ? h : 0.0;
        if (images == nullptr) return 0.0;
        const uint32_t failed = images->FailedImages();
        const double maxH = MaxImageHeight(block);
        Internal::ImageSource page;   // the first of several of a PDF file
        const bool pages = Internal::FirstOfPages(*block.image, page);
        bool shown = FitImage(*this, pages ? page : *block.image, block.text, maxH, index, w, h);
        if (pages) Internal::ForgetImageBase(page);
        double height = h;
        for (size_t item = 0; shown && item < block.image->row.size(); item++) {
            shown = FitImage(*this, block.image->row[item], block.image->row[item].alt, maxH, index, w, h);
            height = std::max(height, h);
        }
        images->ForgetFailures(failed);
        return shown ? height : 0.0;
    }

    void RenderImage(const Block& block) {
        if (!block.image->row.empty()) {
            RenderImageRow(block);
            return;
        }
        int index = -1;
        double w = 0.0, h = 0.0;
        if (!FitImage(*this, *block.image, block.text, MaxImageHeight(block), index, w, h)) {
            RenderImageFallback(block);
            return;
        }

        Ensure(h + 10.0);
        double x = ImageLeft(block.align, margin, textW, w);
        DrawImage(index, x, y, w, h);
        const std::string& link = block.image->link;
        if (!link.empty() && !pageLinks.empty()) pageLinks.back().push_back({ x, y - h, x + w, y, SharedUrl(link) });
        y -= h + 10.0;
    }

    // A paragraph of only images (ImageSource::row): left to right 6 points apart, on as many
    // lines as the text width needs, each line placed as the block's alignment says (at the
    // margin without one), each image with its link. When one of them cannot be shown, the row
    // is a paragraph of their alt texts.
    RAYOMD_COLD void RenderImageRow(const Block& block) {
        struct Placed {
            int index;
            double w;
            double h;
            const Internal::ImageSource* source;
        };
        const double maxW = textW;
        const double maxH = MaxImageHeight(block);
        std::vector<Placed> placed;
        const auto add = [&](const Internal::ImageSource& source, const std::string& alt) {
            int index = -1;
            double w = 0.0, h = 0.0;
            if (!FitImage(*this, source, alt, maxH, index, w, h)) return false;
            placed.push_back({ index, w, h, &source });
            return true;
        };
        bool shown = add(*block.image, block.text);
        for (size_t item = 0; shown && item < block.image->row.size(); item++) {
            shown = add(block.image->row[item], block.image->row[item].alt);
        }
        if (!shown) {
            if (ShowPdfPages(*this, block)) return;
            const std::string text = ImageRowText(block);
            if (block.align >= 2) RenderAlignedParagraph(text, block.align);
            else RenderParagraph(text);
            return;
        }
        for (size_t first = 0; first < placed.size();) {
            double used = placed[first].w;
            double tall = placed[first].h;
            size_t last = first + 1;
            for (; last < placed.size() && used + 6.0 + placed[last].w <= maxW; last++) {
                used += 6.0 + placed[last].w;
                tall = std::max(tall, placed[last].h);
            }
            Ensure(tall + 10.0);
            double x = margin + AlignShift(maxW, used, block.align);
            for (size_t item = first; item < last; item++) {
                const Placed& image = placed[item];
                const double top = y - (tall - image.h);    // the images of a line stand on one bottom
                DrawImage(image.index, x, top, image.w, image.h);
                const std::string& link = image.source->link;
                if (!link.empty() && !pageLinks.empty()) pageLinks.back().push_back({ x, top - image.h, x + image.w, top, SharedUrl(link) });
                x += image.w + 6.0;
            }
            y -= tall + (last < placed.size() ? 6.0 : 10.0);
            first = last;
        }
    }

    // `plain`: the text holds no byte WriteEscapedLiteral would change (HasLiteralSpecial).
    void Text(double x, double baseline, double size, std::string_view text, std::string_view fontName,
        std::string_view color = "0.08 0.08 0.08", bool plain = false) {
        if (text.empty()) return;
        TailWriter out(content, 48 + color.size() + fontName.size() + kOperandBytes * 3 + text.size() * 2);
        out.Lit("q ");
        out.Short(color);
        out.Lit(" rg BT /");
        out.Bytes(fontName);
        out.Lit(" ");
        out.Fixed(sizeMemo.Get(size));
        out.Lit(" Tf 1 0 0 1 ");
        out.Fixed(x);
        out.Lit(" ");
        out.Fixed(baseline);
        out.Lit(" Tm (");
        out.cursor = WriteLiteral(out.cursor, text, plain);
        out.Lit(") Tj ET Q\n");
    }

    void DrawTextLine(double x, double size, std::string_view line, std::string_view fontName = "F1", std::string_view color = "0.08 0.08 0.08", [[maybe_unused]] bool mono = false) {
        double lh = size * 1.35;
        Ensure(lh);
        Text(x, y - size, size, line, fontName, color);
        y -= lh;
    }

    // `keep` is the room under its first line that the heading needs on its page (HeadingKeep).
    void RenderHeading(const Block& block, double keep) {
        int level = std::max(1, std::min(6, block.level));
        double size = kHeadingSizes[level];
        if (y < pageTop - 4.0) y -= level <= 2 ? 12.0 : 8.0;
        Ensure(size * 1.35 + keep);
        if (block.hasMath) {
            RenderMathTextLines(block.text, level, margin, textW, size, headingColor, true);
            y -= level <= 2 ? 8.0 : 5.0;
            return;
        }
        MarkHeading(level, block.text, size * 1.35);
        ForEachWrappedAsciiLine(block.text, textW, size, StandardTextFont::Bold,
            [&](std::string_view line, double) { DrawTextLine(margin, size, line, "F2", headingColor); });
        y -= level <= 2 ? 8.0 : 5.0;
    }

    // A heading an HTML element centres or sets right (Block::align 2 or 3): as RenderHeading
    // draws it, each line moved by what it leaves of the text width; one with formulas as
    // RenderHeading draws it (a call of RenderHeading here took it out of RenderBlocks). Also a
    // heading with a `number` (--number-headings), drawn before its text; its mark keeps the text
    // alone, so its #anchor stays the heading's own. And one in a quote, smaller and in its colour.
    RAYOMD_COLD void RenderAlignedHeading(const Block& block, double keep, std::string_view number = {}) {
        const int level = std::max(1, std::min(6, block.level));
        const double size = HeadingSizes()[level];
        const double width = textW;
        const std::string_view color = panel != nullptr ? kQuoteHeadingColor : headingColor;
        if (y < (panel != nullptr ? panel->textTop : pageTop) - 4.0) y -= level <= 2 ? 12.0 : 8.0;
        Ensure(size * 1.35 + keep);
        const std::string numbered = number.empty() ? std::string() : NumberedText(number, block.text);
        const std::string& shown = number.empty() ? block.text : numbered;
        if (block.hasMath) {
            RenderMathTextLines(shown, level, margin, width, size, color, true, &block.text);
        } else {
            MarkHeading(level, block.text, size * 1.35);
            ForEachWrappedAsciiLine(shown, width, size, StandardTextFont::Bold,
                [&](std::string_view line, double used) {
                    DrawTextLine(margin + AlignShift(width, used, block.align), size, line, "F2", color);
                });
        }
        y -= level <= 2 ? 8.0 : 5.0;
    }

    const double* HeadingSizes() const { return panel != nullptr ? kQuoteHeadingSizes : kHeadingSizes; }

    // The number of a heading of the top level (SetNumbers, in the headings' order); none for
    // others, which the list does not hold.
    RAYOMD_COLD std::string_view NumberOf(const Block& block) {
        if (numbers == nullptr || nextNumber >= numbers->size() || (*numbers)[nextNumber].heading != block.text.data()) return {};
        return (*numbers)[nextNumber++].number;
    }

    // Heading lines that contain formulas: plain text and formulas in one colour,
    // each line as tall as its tallest formula needs. The
    // heading, at `level`, is noted once its first line has found its page, as `markText` when
    // that is given (the text without its number).
    RAYOMD_MATH_COLD void RenderMathTextLines(const std::string& text, int level, double x, double width, double size,
        std::string_view color, bool bold, const std::string* markText = nullptr) {
        math.Clear();
        double lh = size * 1.35;
        bool marked = false;
        for (const auto& line : WrapMathText(text, width, size, bold)) {
            MathLineExtent extent = MeasureMathLine(math, line, size, lh);
            double extra = extent.above + extent.below;
            EnsureNotes(line, lh + extra);
            if (!marked) {
                MarkHeading(level, markText != nullptr ? *markText : text, 0.0);
                marked = true;
            }
            y -= extent.above;
            PaintMathTextLine(line, x, y - size, size, color, bold);
            y -= lh + extent.below;
        }
    }

    // Paragraph lines of a text that contains formulas, a list item's with its marker. A line grows by
    // exactly what its tallest formula needs beyond the normal line box; the text
    // baseline, code backgrounds and link rectangles keep their usual offsets.
    RAYOMD_MATH_COLD void RenderMathLines(const std::vector<std::vector<AsciiSpan>>& lines, double x, double width, uint8_t align = 0,
        const Block* item = nullptr) {
        const std::string_view textColor = textColors->text;
        for (const auto& line : lines) {
            MathLineExtent extent = MeasureMathLine(math, line, bodySize, lineHeight);
            double extra = extent.above + extent.below;
            EnsureNotes(line, lineHeight + extra);
            y -= extent.above;
            if (item != nullptr) DrawItemMarker(*std::exchange(item, nullptr), x);
            double cursor = x;
            if (IsDisplayMathLine(math, line)) {
                cursor = x + std::max(0.0, (width - math.Width(line[0].math)) * 0.5);
            } else if (align >= 2) {
                double used = 0.0;
                for (const AsciiSpan& span : line) {
                    used += span.math >= 0 ? math.Width(span.math)
                        : MathTextWidth(span.text, bodySize, (span.style & kStyleCode) != 0, (span.style & kStyleBold) != 0);
                }
                cursor = x + AlignShift(width, used, align);
            }
            double baseline = y - bodySize;
            PaintMarkdownLine(line, cursor, y, baseline, bodySize, lineHeight, textColor, false);
            y -= lineHeight + extent.below;
        }
    }

    void RenderParagraph(const std::string& text) {
        RenderParagraph(text, margin, textW);
    }

    // `item`: the list item whose text this is, which has its marker before the first line.
    void RenderParagraph(const std::string& text, double x, double width, const Block* item = nullptr) {
        const double lh = bodySize * 1.35;
        unsigned char seen = 0;
        if (Internal::NeedsInlineParse(text, RayoMd::Text::kByteLineFeed, &seen)) {
            if (math.Active()) math.Clear();
            if (WrapAsciiRuns(text, width, bodySize, paragraphRuns)) {
                if (item != nullptr) {
                    Ensure(lh);
                    DrawItemMarker(*item, x);
                }
                size_t index = 0;
                for (const uint32_t lineEnd : paragraphRuns.lineEnds) {
                    Ensure(lh);
                    PaintAsciiRuns(paragraphRuns, index, lineEnd, x, y, y - bodySize, bodySize, lh, *textColors);
                    index = lineEnd;
                    y -= lh;
                }
                y -= 5.0;
                return;
            }
            const std::vector<std::vector<AsciiSpan>> lines = WrapAsciiLinks(text, width, bodySize);
            if (math.Active()) {
                RenderMathLines(lines, x, width, 0, item);
                y -= 5.0;
                return;
            }
            if (item != nullptr) {
                Ensure(lh);
                DrawItemMarker(*item, x);
            }
            for (const auto& line : lines) {
                Ensure(lh);
                double cursor = x;
                double baseline = y - bodySize;
                for (const AsciiSpan& span : line) {
                    const bool code = (span.style & kStyleCode) != 0;
                    double spanWidth = AsciiTextWidth(span.text, bodySize, StyleFont(span.style));
                    if (code) CodeBackground(cursor, y, spanWidth, lh, span.text, bodySize, textColors->codeFill);
                    const std::string_view color =
                        span.url.empty() ? (code ? textColors->code : textColors->text) : linkColor;
                    if (span.style & kStyleMark) {
                        PaintDecor(cursor, baseline, spanWidth, bodySize, span.text, span.style, true, color);
                    }
                    Text(cursor, baseline, bodySize, span.text, StyleFontName(span.style), color);
                    if (span.style & kStyleStrike) StrikeThrough(cursor, baseline, spanWidth, bodySize, span.text, span.style, color);
                    if (span.style & kStyleUnderline) {
                        PaintDecor(cursor, baseline, spanWidth, bodySize, span.text, span.style, false, color);
                    }
                    AddLink(cursor, baseline, spanWidth, bodySize, span.url);
                    cursor += spanWidth;
                }
                y -= lh;
            }
            y -= 5.0;
            return;
        }

        // Without ( ) \ or control bytes (and without the symbols ForEachWrappedAsciiLine rewrites)
        // no line needs escaping; NeedsInlineParse saw every byte. It found no inline syntax, so
        // only text with a symbol needs ForEachWrappedAsciiLine's stripped copy.
        const bool plain = (seen & (RayoMd::Text::kByteLiteralSpecial | RayoMd::Text::kByteSymbolLead)) == 0;
        const auto emitLine = [&](std::string_view line, double) {
            Ensure(lh);
            Text(x, y - bodySize, bodySize, line, "F1", textColors->text, plain);
            y -= lh;
        };
        if (item != nullptr) {
            Ensure(lh);
            DrawItemMarker(*item, x);
        }
        if (seen & RayoMd::Text::kByteSymbolLead) {
            ForEachWrappedAsciiLine(text, width, bodySize, StandardTextFont::Regular, emitLine);
        } else {
            WrapAsciiWords(text, width, bodySize, StandardTextFont::Regular, emitLine);
        }
        y -= 5.0;
    }

    // A paragraph an HTML element centres or sets right (Block::align 2 or 3): wrapped as
    // RenderParagraph wraps it, each line moved by what it leaves of the text width. Plain text
    // takes the runs too: a call of NeedsInlineParse here took it out of RenderParagraph.
    RAYOMD_COLD void RenderAlignedParagraph(const std::string& text, uint8_t align) {
        const double x = margin;
        const double width = textW;
        const double lh = bodySize * 1.35;
        if (math.Active()) math.Clear();
        if (WrapAsciiRuns(text, width, bodySize, paragraphRuns)) {
            size_t index = 0;
            for (const uint32_t lineEnd : paragraphRuns.lineEnds) {
                uint64_t units = 0;
                for (size_t run = index; run < lineEnd; run++) units += paragraphRuns.runs[run].widthUnits;
                Ensure(lh);
                PaintAsciiRuns(paragraphRuns, index, lineEnd, x + AlignShift(width, UnitsToPoints(units, bodySize), align), y,
                    y - bodySize, bodySize, lh, *textColors);
                index = lineEnd;
                y -= lh;
            }
            y -= 5.0;
            return;
        }
        const std::vector<std::vector<AsciiSpan>> lines = WrapAsciiLinks(text, width, bodySize);
        if (math.Active()) {
            RenderMathLines(lines, x, width, align);
            y -= 5.0;
            return;
        }
        for (const auto& line : lines) {
            Ensure(lh);
            double used = 0.0;
            for (const AsciiSpan& span : line) used += AsciiTextWidth(span.text, bodySize, StyleFont(span.style));
            double cursor = x + AlignShift(width, used, align);
            const double baseline = y - bodySize;
            for (const AsciiSpan& span : line) {
                const bool code = (span.style & kStyleCode) != 0;
                const double spanWidth = AsciiTextWidth(span.text, bodySize, StyleFont(span.style));
                if (code) CodeBackground(cursor, y, spanWidth, lh, span.text, bodySize, textColors->codeFill);
                const std::string_view color =
                    span.url.empty() ? (code ? textColors->code : textColors->text) : linkColor;
                if (span.style & kStyleMark) PaintDecor(cursor, baseline, spanWidth, bodySize, span.text, span.style, true, color);
                Text(cursor, baseline, bodySize, span.text, StyleFontName(span.style), color);
                if (span.style & kStyleStrike) StrikeThrough(cursor, baseline, spanWidth, bodySize, span.text, span.style, color);
                if (span.style & kStyleUnderline) {
                    PaintDecor(cursor, baseline, spanWidth, bodySize, span.text, span.style, false, color);
                }
                AddLink(cursor, baseline, spanWidth, bodySize, span.url);
                cursor += spanWidth;
            }
            y -= lh;
        }
        y -= 5.0;
    }

    // An alert's title, bold in the colour of its bar: its kind, or an Obsidian callout's own title, wrapped.
    RAYOMD_COLD void RenderAlertTitle(const Block& block) {
        if (t_emoji != nullptr && block.text.find(Internal::kEmojiMark) != std::string::npos) {
            math.Clear();
            for (const auto& line : WrapMathText(Internal::WithMarksIn(block.text, Internal::kMathTextOpen, Internal::kMathTextClose), textW, bodySize, true)) {
                Ensure(lineHeight);
                PaintMathTextLine(line, margin, y - bodySize, bodySize, panel->bar, true);
                y -= lineHeight;
            }
            math.Clear();
            return;
        }
        AsciiLines lines;
        WrapAsciiTextCold(block.text.empty() ? std::string_view(kAlertTitles[block.alert]) : std::string_view(block.text), textW,
            bodySize, StandardTextFont::Bold, lines);
        for (size_t i = 0; i < lines.Count(); i++) {
            Ensure(lineHeight);
            Text(margin, y - bodySize, bodySize, lines.Text(i), "F2", panel->bar);
            y -= lineHeight;
        }
    }

    // A ```mermaid fence as its diagram, as the Unicode renderer draws it (RenderDiagram there); the
    // source of a transcoded Latin document goes back to the UTF-8 the module reads.
    RAYOMD_COLD bool FitDiagram(const Block& block, int& index, double& w, double& h) {
        std::string utf8;
        if (images == nullptr || !images->DocumentDiagram(ImagePath(block.text, utf8), index)) return false;
        const PdfImage& image = images->Get(index);
        const double scale = std::min(1.0, std::min(textW / (image.width * 0.75), MaxImageHeight(block) / (image.height * 0.75)));
        w = image.width * 0.75 * scale;
        h = image.height * 0.75 * scale;
        return true;
    }
    RAYOMD_COLD bool RenderDiagram(const Block& block) {
        int index = -1;
        double w = 0.0, h = 0.0;
        if (!FitDiagram(block, index, w, h)) return false;
        Ensure(h + 10.0);
        DrawImage(index, margin + (textW - w) / 2.0, y, w, h);
        y -= h + 10.0;
        return true;
    }

    void RenderCode(const Block& block) {
        if (block.codeLanguage == Internal::kMermaidCode && RenderDiagram(block)) return;
        const std::string_view text = CodeLines(block.text);
        if (memchr(text.data(), '\t', text.size()) != nullptr) RenderTabbedCode(text, block.codeLanguage);
        else RenderCodeText(text, block.codeLanguage);
    }
    RAYOMD_COLD void RenderTabbedCode(std::string_view text, uint8_t language) {
        RenderCodeText(ExpandCodeTabs(text, true), language);
    }
    static double CodeAdvance(char, double size) { return UnitsToPoints(WordAdvances(StandardTextFont::Mono).space, size); }
    // The bytes of code Courier shows: printable ASCII, and the letters of a transcoded Latin document.
    bool ShowsInCode(char ch) const {
        return (unsigned char)ch - 32u < 95u || (winAnsiText && (unsigned char)ch >= 0x80);
    }
    // Code without tabs (ExpandCodeTabs) or the last line's end (CodeLines).
    void RenderCodeText(std::string_view text, uint8_t language) {
        if (Highlighted(language) && highlightCode) {
            RenderHighlightedCode(text, language);
            return;
        }
        // SplitLines' lines, read where they are, as in RenderHighlightedCode: a byte-order mark and CRs
        // are not printable, so they go either way.
        double size = 9.5;
        double lh = size * 1.35;
        double x = margin + 8.0;
        double width = textW - 16.0;
        const size_t perLine = (size_t)std::max<uint64_t>(1, MaxUnits(width, size) / WordAdvances(StandardTextFont::Mono).space);
        const CodeBlockText blockText(margin, textW, lh, x);
        bool first = true;
        for (size_t start = 0;;) {
            size_t end = text.find('\n', start);
            const bool last = end == std::string::npos;
            if (last) end = text.size();
            std::string_view line(text.data() + start, end - start);
            size_t printable = 0;
            while (printable < line.size() && (unsigned char)line[printable] - 32u < 95u) printable++;
            if (printable < line.size()) {
                codeLine.resize(line.size());
                size_t kept = 0;
                for (const char ch : line) {
                    if (ShowsInCode(ch)) codeLine[kept++] = ch;
                }
                line = std::string_view(codeLine.data(), kept);
            }
            if (line.size() > perLine) {
                RenderLongCodeLine(*this, line, nullptr, documentColors.codeTile, first, blockText, size, lh, width);
            } else {
                CodeTile(lh, first, documentColors.codeTile, blockText);
                // DrawTextLine's line in the colour of plain code, one run; an empty one draws nothing.
                if (!line.empty()) {
                    const CodeRun plain{ static_cast<uint32_t>(line.size()), 0 };
                    PaintCodeLine(blockText, y - size, size, line, &plain, 1);
                }
                y -= lh;
            }
            if (last || BuildCancelled()) break;
            start = end + 1;
        }
        y -= 8.0;
    }

    // Makes room for a line of code `lh` high and draws its tile. The first line of a block on a
    // page has one that reaches 3 points above it, the others one that starts at their top, below
    // the descenders of the line before: drawn over them, it hid underscores. Each tile reaches 2
    // points into the next, so that the block is one tint. Out of line: written into RenderCode,
    // it moved GCC's inlining of hot calls elsewhere (+0.3 % on baseline.md).
    RAYOMD_SHARED void CodeTile(double lh, bool& first, std::string_view color, const CodeBlockText& block) {
        const size_t pages = pageStarts.size();
        Ensure(lh + 4.0);
        if (pageStarts.size() != pages) first = true;
        const double pad = first ? 3.0 : 0.0;
        // Rect(margin, y + pad, textW, lh + 2.0 + pad, color), with all but the
        // bottom formatted once a block.
        TailWriter out(content, 32 + color.size() + kOperandBytes * 4);
        out.Lit("q ");
        out.Short(color);
        out.Lit(" rg ");
        out.Fixed(block.left);
        out.Lit(" ");
        out.Fixed((y + pad) - (lh + 2.0 + pad));
        out.Lit(" ");
        out.Fixed(block.width);
        out.Lit(" ");
        out.Fixed(first ? block.firstHeight : block.height);
        out.Lit(" re f Q\n");
        first = false;
    }

    // A fenced block in a language the lexer knows (Block::codeLanguage): RenderCode's lines and
    // tiles, each run of characters in the colour of its token class; a diff's added and removed
    // lines on tinted tiles. Out of line, but not cold: it runs for every character of the code,
    // and a cold function is optimized for size.
    RAYOMD_SHARED void RenderHighlightedCode(std::string_view text, uint8_t language) {
        codeClasses.resize(text.size());
        Internal::ClassifyCode(language, text, codeClasses.data());
        const double size = 9.5;
        const double lh = size * 1.35;
        const double x = margin + 8.0;
        const double width = textW - 16.0;
        const CodeBlockText blockText(margin, textW, lh, x);
        // As many Courier characters as fit a line, and at least one.
        const size_t perLine = (size_t)std::max<uint64_t>(1, MaxUnits(width, size) / WordAdvances(StandardTextFont::Mono).space);
        bool first = true;
        for (size_t start = 0;;) {
            size_t end = text.find('\n', start);
            const bool last = end == std::string::npos;
            if (last) end = text.size();
            // The bytes Courier shows (ShowsInCode).
            // A line of printable ASCII, the usual one, is read where it is.
            std::string_view line(text.data() + start, end - start);
            const uint8_t* lineClasses = codeClasses.data() + start;
            size_t printable = 0;
            while (printable < line.size() && (unsigned char)line[printable] - 32u < 95u) printable++;
            if (printable < line.size()) {
                codeLine.resize(line.size());
                codeLineClasses.resize(line.size());
                size_t kept = 0;
                for (size_t at = 0; at < line.size(); at++) {
                    if (!ShowsInCode(line[at])) continue;
                    codeLine[kept] = line[at];
                    codeLineClasses[kept++] = lineClasses[at];
                }
                line = std::string_view(codeLine.data(), kept);
                lineClasses = codeLineClasses.data();
            }
            const std::string_view tile = Internal::CodeLineTile(end > start ? codeClasses[start] : (uint8_t)Internal::kCodePlain);
            const std::string_view shownTile = !tile.empty() ? tile : documentColors.codeTile;
            if (line.size() > perLine) {
                RenderLongCodeLine(*this, line, lineClasses, shownTile, first, blockText, size, lh, width);
            } else {
                CodeTile(lh, first, shownTile, blockText);
                if (!line.empty()) {
                    const size_t runCount = SplitCodeRuns(line.data(), line.size(), lineClasses, codeRuns);
                    PaintCodeLine(blockText, y - size, size, line, codeRuns.data(), runCount);
                }
                y -= lh;
            }
            if (last || BuildCancelled()) break;
            start = end + 1;
        }
        y -= 8.0;
    }

    // A line of highlighted code at the block's left edge (CodeBlockText) in Courier: one text
    // object with each of its `runCount` runs after its colour, which for one run is the text
    // object Text writes.
    RAYOMD_SHARED void PaintCodeLine(const CodeBlockText& block, double baseline, double size, std::string_view text,
        const CodeRun* runs, size_t runCount) {
        TailWriter out(content, 48 + kOperandBytes * 3 + text.size() * 2 + runCount * 32);
        size_t begin = 0;
        for (size_t index = 0; index < runCount; index++) {
            const CodeRun& run = runs[index];
            const std::string_view color = Internal::CodeColor(run.color);
            if (index == 0) {
                out.Lit("q ");
                out.Short(color);
                out.Lit(" rg BT /F3 ");
                out.Fixed(sizeMemo.Get(size));
                out.Lit(" Tf 1 0 0 1 ");
                out.Fixed(block.x);
                out.Lit(" ");
                out.Fixed(baseline);
                out.Lit(" Tm (");
            } else {
                out.Short(color);
                out.Lit(" rg (");
            }
            out.cursor = WriteEscapedLiteral(out.cursor, text.substr(begin, run.end - begin));
            out.Lit(") Tj ");
            begin = run.end;
        }
        out.Lit("ET Q\n");
    }

    // A book's title, or a part's, alone on a page and centred a little above its middle, as a
    // level-1 heading is drawn; with `mark` its bookmark (RenderBook).
    RAYOMD_COLD void RenderTitlePage(const std::string& text, bool mark) {
        RenderPageBreak();
        const double size = kHeadingSizes[1];
        AsciiLines lines;
        WrapAsciiTextCold(text, textW, size, StandardTextFont::Bold, lines);
        // A long page puts the nominal page at its top and keeps it whole; `top` is 0 on others.
        const double top = pageH - fitH;
        y = top + std::min(fitH - margin, fitH * 0.6 + (double)lines.Count() * size * 1.35 * 0.5);
        if (mark) MarkHeading(1, text, 0.0);
        for (size_t i = 0; i < lines.Count(); i++) {
            DrawTextLine((pageW - lines.Width(i)) * 0.5, size, lines.Text(i), "F2", headingColor);
        }
        if (pageBottoms != nullptr) y = std::min(y, top + margin);
    }

    // An entry of the table of contents with formulas, typeset as in its heading; `last` is where it ends.
    RAYOMD_MATH_COLD void RenderContentsFormulas(const std::string& text, double x, double width, bool bold, const SharedUrl& link,
        ContentsLine& last) {
        const double lh = bodySize * 1.35;
        math.Clear();
        for (const auto& line : WrapMathText(text, width, bodySize, bold)) {
            const MathLineExtent extent = MeasureMathLine(math, line, bodySize, lh);
            Ensure(lh + extent.above + extent.below);
            y -= extent.above;
            const double baseline = y - bodySize;
            const double used = MathLineWidth(line, bodySize, bold);
            PaintMathTextLine(line, x, baseline, bodySize, documentColors.body.text, bold);
            AddLink(x, baseline, used, bodySize, link);
            last = { last.entry, pageStarts.size() - 1, baseline, x + used };
            y -= lh + extent.below;
        }
        math.Clear();
    }

    // The table of contents (contents.h), once: a title, then each entry indented by its level and
    // linked to its heading, the top level in bold with room above it. The page numbers come later
    // (ContentsNumbers), so the entries' text ends 2.55 em before the right margin.
    RAYOMD_COLD void RenderContents() {
        if (contents == nullptr || contents->empty() || !contentsLines.empty()) return;
        const double titleSize = kHeadingSizes[1];
        if (y < pageTop - 4.0) y -= 12.0;
        Ensure(titleSize * 1.35 + lineHeight * 2.0);
        DrawTextLine(margin, titleSize, "Contents", "F2", headingColor);
        y -= 8.0;
        const double em = bodySize;
        const double lh = bodySize * 1.35;
        AsciiLines lines;
        contentsLines.resize(contents->size());
        for (size_t index = 0; index < contents->size(); index++) {
            const Internal::ContentsEntry& entry = (*contents)[index];
            const bool top = entry.level == 1;
            if (top && index > 0) y -= em * 0.5;
            const double x = margin + (entry.level - 1) * 1.5 * em;
            char url[24] = "#\x01";
            const SharedUrl link(std::string_view(url, (size_t)(std::to_chars(url + 2, url + sizeof(url), index).ptr - url)));
            ContentsLine& last = contentsLines[index];
            last = { index, pageStarts.size() - 1, y - bodySize, x };
            const double width = margin + textW - x - 2.55 * em;
            if (HasFormulas(entry.text)) {
                RenderContentsFormulas(entry.text, x, width, top, link, last);
                continue;
            }
            WrapAsciiTextCold(entry.text, width, bodySize,
                top ? StandardTextFont::Bold : StandardTextFont::Regular, lines);
            for (size_t i = 0; i < lines.Count(); i++) {
                Ensure(lh);
                const double baseline = y - bodySize;
                Text(x, baseline, bodySize, lines.Text(i), top ? "F2" : "F1", documentColors.body.text);
                AddLink(x, baseline, lines.Width(i), bodySize, link);
                last = { index, pageStarts.size() - 1, baseline, x + lines.Width(i) };
                y -= lh;
            }
        }
        y -= 5.0;
    }

    // Text at (x, baseline) in the body size and `fontName`, appended to `out`, a stream of its own;
    // `spacing` is added after each character (Tc).
    RAYOMD_COLD void AppendOverlayText(std::string& out, double x, double baseline, std::string_view text,
        std::string_view fontName, std::string_view color, double spacing) const {
        TailWriter w(out, 96 + color.size() + fontName.size() + kOperandBytes * 4 + text.size() * 2);
        w.Lit("q ");
        w.Bytes(color);
        w.Lit(" rg BT /");
        w.Bytes(fontName);
        w.Lit(" ");
        w.Fixed(bodySize);
        w.Lit(" Tf ");
        if (spacing > 0.0) {
            w.Fixed(spacing);
            w.Lit(" Tc ");
        }
        w.Lit("1 0 0 1 ");
        w.Fixed(x);
        w.Lit(" ");
        w.Fixed(baseline);
        w.Lit(" Tm (");
        w.cursor = WriteEscapedLiteral(w.cursor, text);
        w.Lit(") Tj ET Q\n");
    }

    void RenderMath(const std::string& text) {
        RenderDisplayMath(text);
    }

    // Display math: one unbreakable formula, centred in the available width.
    // A formula that is empty or does not fit the page even at half size is shown as its source.
    RAYOMD_MATH_COLD void RenderDisplayMath(const std::string& tex) {
        const double maxHeight = fitH - pageMargin * 2.0 - kDisplayMathAbove - 3.0;
        MathFormula formula;
        std::string utf8;
        if (!LayoutMathToFit(MathSource(tex, utf8), bodySize, true, false, textW, maxHeight, MathFallback(),
            formula)) {
            RenderMathSource(tex);
            return;
        }
        const double total = kDisplayMathAbove + formula.Ascent() + formula.Descent();
        Ensure(total + 2.0);
        formula.Emit(content, margin + (textW - formula.Width()) * 0.5, y - kDisplayMathAbove - formula.Ascent(),
            textColors->text, math.GlyphUse());
        math.MarkUsed();
        y -= total;
        y -= kDisplayMathBelow;
    }

    // The pre-math rendering of a formula block: its source in a tinted box.
    RAYOMD_MATH_COLD void RenderMathSource(const std::string& text) {
        double size = 10.5;
        double pitch = size * 1.35;   // what DrawTextLine advances by
        bool first = true;
        for (const auto& rawLine : SplitLines(text)) {
            for (const auto& line : WrapAsciiLiteral(rawLine, textW - 24.0, size)) {
                size_t pageCount = pageStarts.size();
                Ensure(pitch + 8.0);
                if (pageStarts.size() != pageCount) first = true;
                // One tile per line, flush with its neighbours, so the tint never covers text.
                double pad = first ? 4.0 : 0.0;
                Rect(margin, y + pad, textW, pitch + pad, documentColors.sourceTile);
                DrawTextLine(margin + 12.0, size, line, "F3", "0.10 0.10 0.10", true);
                first = false;
            }
        }
        Rect(margin, y, textW, 4.0, documentColors.sourceTile);
        y -= 12.0;
    }

    static constexpr bool kByteText = true;   // ASCII or WinAnsi: a byte a character
    static constexpr double MostCellLine() { return kCellLine; }
    static constexpr double TextScale() { return 1.0; }
    // The columns of a table, which a heading right before it may have measured already (LeadRoom).
    std::vector<TableColumn> measuredColumns;
    const Block* measuredTable = nullptr;
    std::vector<TableColumn> TakeTableColumns(const Block& block) {
        if (measuredTable != &block) return MeasureTableColumns(*this, block.rows);
        measuredTable = nullptr;
        return std::move(measuredColumns);
    }

    void RenderTable(const Block& block) {
        const Internal::TableRows& rows = block.rows;
        if (rows.empty()) return;
        const size_t columns = rows.Columns();

        const std::vector<TableColumn> layout = TakeTableColumns(block);
        double tableWidth = textW;
        constexpr double size = kCellSize, lh = kCellLine, pad = kCellPad;
        Ensure(LeadRoom<StandardRenderer>::Table(*this, block, layout));
        y -= 3.0;

        // A cell with inline Markdown is wrapped into runs, any other into plain lines.
        std::vector<unsigned char> styled(columns, 0);
        // Grow rarely (to the widest table); a new vector keeps resize code out of the binary.
        if (tableCells.size() < columns) tableCells = std::vector<AsciiRuns>(columns);
        if (tableLines.size() < columns) tableLines = std::vector<AsciiLines>(columns);
        // A table that goes on to a new page repeats its header row there, unless it and the row
        // that moved do not fit a page together: the loop draws row 0 again, then that row.
        double headerHeight = 0.0;  // the header row's height; 0 when it was cut into slices
        size_t resumeRow = 0;       // the row to draw after a repeated header row, or 0
        for (size_t r = 0; r < rows.size(); r++) {
            if (BuildCancelled()) break;
            size_t maxLines = 1;
            for (size_t c = 0; c < columns; c++) {
                const std::string_view cell = rows[r][c];
                styled[c] = Internal::NeedsInlineParse(cell) &&
                    WrapAsciiInline(cell, layout[c].text, size, r == 0 ? kStyleBold : 0, tableCells[c]);
                if (!styled[c]) {
                    WrapAsciiText(cell, layout[c].text, size, r == 0 ? StandardTextFont::Bold : StandardTextFont::Regular,
                        tableLines[c]);
                }
                maxLines = std::max(maxLines, styled[c] ? tableCells[c].lineEnds.size() : tableLines[c].Count());
            }

            // A row taller than a page is drawn in slices, each with cell borders of its own.
            size_t first = 0;
            size_t count = maxLines;
            double rowHeight = maxLines * lh + pad * 2.0;
            if (rowHeight + 5.0 > pageRoom) {
                count = TallTableRowSlice(first, maxLines, lh, pad);
            } else if (r == 0) {
                // The header row keeps a line of the next row with it.
                headerHeight = rowHeight;
                Ensure(rowHeight + 5.0 + (rows.size() > 1 ? lh + pad * 2.0 : 0.0));
            } else if (y - rowHeight - 5.0 < textBottom) {
                NewPage();
                if (headerHeight > 0.0 && headerHeight + rowHeight + 5.0 <= pageRoom) {
                    resumeRow = r;
                    r = static_cast<size_t>(-1);
                    continue;
                }
            }
            for (;;) {
                rowHeight = count * lh + pad * 2.0;
                double top = y;
                if (r == 0) Rect(margin, top, tableWidth, rowHeight, documentColors.tableFill);
                const CellBorderText border(top, rowHeight, documentColors.cellStroke);
                for (size_t c = 0; c < columns; c++) {
                    const TableColumn& column = layout[c];
                    TableStroke(column, border);
                    int align = rows.Align(c);
                    if (styled[c]) {
                        const AsciiRuns& cellRuns = tableCells[c];
                        const size_t end = std::min(cellRuns.lineEnds.size(), first + count);
                        for (size_t li = first; li < end; li++) {
                            const size_t runBegin = li == 0 ? 0 : cellRuns.lineEnds[li - 1];
                            const size_t runEnd = cellRuns.lineEnds[li];
                            double tx = column.x + pad;
                            if (align == 0 || align == 1) {
                                uint64_t units = 0;
                                for (size_t run = runBegin; run < runEnd; run++) units += cellRuns.runs[run].widthUnits;
                                const double lw = UnitsToPoints(units, size);
                                tx = align == 0 ? column.x + (column.width - lw) * 0.5 : column.x + column.width - pad - lw;
                            }
                            PaintAsciiRuns(cellRuns, runBegin, runEnd, tx, top - pad - (li - first) * lh,
                                top - pad - size - (li - first) * lh, size, lh, documentColors.body);
                        }
                        continue;
                    }
                    const AsciiLines& cellLines = tableLines[c];
                    const size_t end = std::min(cellLines.Count(), first + count);
                    for (size_t li = first; li < end; li++) {
                        double tx = column.x + pad;
                        double lw = cellLines.Width(li);
                        if (align == 0) tx = column.x + (column.width - lw) * 0.5;
                        else if (align == 1) tx = column.x + column.width - pad - lw;
                        Text(tx, top - pad - size - (li - first) * lh, size, cellLines.Text(li), r == 0 ? "F2" : "F1",
                            documentColors.body.text);
                    }
                }
                y -= rowHeight;
                first += count;
                if (first == maxLines) break;
                count = TallTableRowSlice(first, maxLines, lh, pad);
            }
            if (resumeRow != 0) {
                r = resumeRow - 1;
                resumeRow = 0;
            }
        }
        y -= 9.0;
    }

    // How many lines of a table row taller than a page go on this page from line `first` on:
    // as many as fit, at least one. The rest of a row, or a row with no room left here, goes
    // on a new page. Drawing stays in RenderTable, so this rare path adds no caller to the
    // helpers the table loop inlines.
    RAYOMD_COLD size_t TallTableRowSlice(size_t first, size_t lineCount, double lh, double pad) {
        auto fitting = [&]() {
            const double room = y - textBottom - 5.0 - pad * 2.0;
            return room >= lh ? static_cast<size_t>(room / lh) : size_t(0);
        };
        if (first > 0) NewPage();
        size_t fit = fitting();
        if (fit == 0) {
            NewPage();
            fit = std::max<size_t>(1, fitting());
        }
        return std::min(fit, lineCount - first);
    }

    void RenderRule() {
        Ensure(18.0);
        y -= 5.0;
        std::string& c = content;
        c += "q ";
        c += ruleColor;
        c += " RG 0.8 w ";
        AppendF(c, margin);
        c += " ";
        AppendF(c, y);
        c += " m ";
        AppendF(c, margin + textW);
        c += " ";
        AppendF(c, y);
        c += " l S Q\n";
        y -= 13.0;
    }

    // PdfPageSize::autoHeight (StartLongPages, after the first page began): pages kMaxPageSide
    // high, fullH, from their top, pageH, at kLongPageTop to below 0 (long_page.h), so that the
    // bottom limit is a margin above kLongPageTop - kMaxPageSide; their content fitted to the
    // nominal height, fitH, which ResolvePageSize gave as the height; and the bottom of each
    // finished page's box noted (EndLongPage, from NewPage). For fixed sizes fullH and fitH are
    // pageH, and pageBottoms is null. Set by the constructor alone: a default value is one store
    // more there, which took it out of BuildStandardPdfBytes (+3.3 KB).
    double fitH;
    double fullH;
    std::vector<double>* pageBottoms = nullptr;
    RAYOMD_COLD void StartLongPages() {
        fullH = Internal::kMaxPageSide;
        pageH = Internal::kLongPageTop;
        textBottom = margin + (pageH - fullH);
        pageTop = pageH - margin;
        pageRoom = fullH - margin * 2.0;
        y = pageTop;
        pageBottoms = Internal::LongPageBottoms();
    }
    RAYOMD_COLD void EndLongPage() { Internal::EndLongPage(*pageBottoms, y, margin); }
    RAYOMD_COLD const double* EndLongPages() {
        if (pageBottoms->size() < pageStarts.size()) EndLongPage();
        return pageBottoms->data();
    }
    // Page footnotes (PageNoteLayout): the buffers the paint paths share traded for the notes' own
    // (FootBuffers), so that the paragraph, table row or code block the page broke goes on. The
    // paragraph's and the table's runs and lines trade places with the thread's kept ones
    // (KeptBuffer), which hold what the renderer brought when it started until it ends: no second
    // destructor for them.
    RAYOMD_COLD void SwapFootBuffers(FootBuffers& spare) {
        WrapMeasure& wrap = WrapScratch();
        wrap.buffer.swap(spare.wrap.buffer);
        wrap.breaks.swap(spare.wrap.breaks);
        paragraphRuns.Swap(KeptBuffer<AsciiRuns>::Held());
        tableCells.swap(KeptBuffer<std::vector<AsciiRuns>>::Held());
        tableLines.swap(KeptBuffer<std::vector<AsciiLines>>::Held());
        mathTableCells.swap(*static_cast<std::vector<MathCell>*>(spare.mathTableCells));
        math.SwapItems(spare.math);
        codeClasses.swap(spare.codeClasses);
        codeLine.swap(spare.codeText);
        codeLineClasses.swap(spare.codeLineClasses);
        codeRuns.swap(spare.codeRuns);
        std::swap(runLinkUrls, spare.runLinkUrls);
    }
    // The notes' measuring layout (PageNoteCore::Measure): nothing to set aside here, as these
    // documents are never tagged and their fonts lack no glyph they count.
    static constexpr bool kTagged = false;
    PageNoteState* pageNotes = nullptr;   // while a document's notes go at the foot of its pages
    // The lowest y text may reach, which the bottom tests (Ensure, the tables') compare with: the
    // margin (on a long page a margin above its bottom, StartLongPages), nested blocks' as theirs
    // (Indent), and with page footnotes the room kept at the foot
    // of the page for its notes above it. A member of its own, not margin + a reserve: Ensure
    // inlines at about 60 sites and keeps its size.
    double textBottom = 0.0;
};

// ---- A deck's text in the document's TrueType fonts ------------------------------------------

// Appends the text objects that show `text` in style `face` from (x, baseline), with the space `letters` at each letter.
RAYOMD_COLD static void ShowInDeck(DeckFonts& fonts, std::string& out, unsigned face, std::wstring_view text, double x, double baseline, double size, double letters) {
    fonts.ForEachPart(text, face, [&](const DeckFonts::Choice& choice, std::wstring_view codes) {
        const TtfFont& font = *fonts.Font(choice.font);
        const auto place = [&](double left) {
            if (choice.slanted) AppendLit(out, " 1 0 0.18 1 ");
            else AppendLit(out, " 1 0 0 1 ");
            AppendF(out, left);
            out += ' ';
            AppendF(out, baseline);
            AppendLit(out, " Tm ");
        };
        AppendLit(out, "BT /F");
        out += (char)('1' + choice.font);
        out += ' ';
        AppendF(out, size);
        AppendLit(out, " Tf");
        place(x);
        const size_t at = out.size();
        out.resize(at + CidTextBytes(codes));
        out.resize((size_t)(WriteCidText(&out[at], font, codes, fonts.Cids(choice.font)) - out.data()));
        const std::string shown = choice.twice ? out.substr(at) : std::string();
        AppendLit(out, " Tj");
        if (choice.twice) {
            place(x + size * 0.025);
            out += shown;
            AppendLit(out, " Tj");
        }
        AppendLit(out, " ET\n");
        x += TextWidth(font, codes, size);
        if (letters != 0.0) ForEachCodepoint(codes, [&](uint32_t) { x += letters; });
    });
}

class UnicodeSlideFonts final : public Internal::SlideFonts {
public:
    // `formulas`: what the document's font is to a formula (MathFallbackFont). `layout`: of text from the right, or null.
    RAYOMD_COLD UnicodeSlideFonts(DeckFonts& deckFonts, const Internal::MathFallbackFont& formulas, RightLayout* layout)
        : fonts(deckFonts), fallback(TextOfFormulas(formulas)) {
        math = &fallback;
        if (layout == nullptr) return;
        right = &layout->text;
        fromRight = layout->fromRight;
    }
    RAYOMD_COLD double Width(std::string_view text, uint8_t face) override { return fonts.Width(Utf8ToWide(text), face); }
    RAYOMD_COLD void Show(std::string& out, uint8_t face, std::string_view text, double x, double baseline, double size, double letters) override {
        ShowInDeck(fonts, out, face, Utf8ToWide(text), x, baseline, size, letters);
    }
    RAYOMD_COLD uint8_t RightFace(uint8_t face) override { return fonts.RightFace(face); }
    RAYOMD_COLD bool MetRight() const override { return fonts.NeedsRight(); }
    std::string_view Ellipsis() const override { return fonts.Font(DeckFonts::kRegular)->HasGlyph(0x2026) ? "\xE2\x80\xA6" : "..."; }

private:
    RAYOMD_COLD const uint16_t* LoadAdvances(uint8_t face) override {
        const TtfFont& font = *fonts.Font(fonts.Choose(face).font);
        for (uint16_t ch = 0; ch < 128; ch++) advances[face][ch] = ch < 32 ? 0 : font.WidthForCid(ch);
        return advances[face];
    }

    DeckFonts& fonts;
    const Internal::MathFallbackFont fallback;
    uint16_t advances[Internal::kSlideFaces][128];
};

// ---- A theme's header, footer and cover (laid out in theme.cpp) ------------------------------

// A theme's text in the standard fonts: Helvetica, /F1, or Helvetica-Bold, /F2, in
// WinAnsiEncoding; a character outside it is '?'.
class StandardThemeText final : public Internal::ThemeTextFont {
public:
    double Width(std::string_view utf8, double size, bool bold) const override {
        return Internal::StandardTextWidth(WinAnsi(utf8), size, bold ? StandardTextFont::Bold : StandardTextFont::Regular);
    }
    void Emit(std::string& out, std::string_view utf8, double x, double baseline, double size, bool bold) const override {
        const std::string text = WinAnsi(utf8);
        out += bold ? "BT /F2 " : "BT /F1 ";
        AppendF(out, size);
        out += " Tf 1 0 0 1 ";
        AppendF(out, x);
        out += " ";
        AppendF(out, baseline);
        out += " Tm (";
        const size_t at = out.size();
        out.resize(at + text.size() * 2);
        out.resize((size_t)(WriteEscapedLiteral(&out[at], text) - out.data()));
        out += ") Tj ET\n";
    }
    std::string_view Ellipsis() const override { return "\xE2\x80\xA6"; }

private:
    static std::string WinAnsi(std::string_view utf8) {
        std::string winAnsi;
        if (IsAllAscii(utf8)) return std::string(utf8);
        RayoMd::Text::TranscodeToWinAnsiLossy(utf8, winAnsi);
        return winAnsi;
    }
};

// A theme's text in the document's TrueType font, /F1, whose subset gets its glyphs; bold text in
// the theme's bold face, /F2, when it has one, else drawn twice, a little apart, as the renderer
// draws it.
class UnicodeThemeText final : public Internal::ThemeTextFont {
public:
    UnicodeThemeText(const TtfFont& documentFont, UsedCidSet& usedCids, const TtfFont* boldFont = nullptr,
        UsedCidSet* boldCids = nullptr, RightLayout* rightLayout = nullptr, DeckFonts* deckFonts = nullptr)
        : font(documentFont), cids(usedCids), bold(boldFont), boldSet(boldCids), right(rightLayout), deck(deckFonts) {}
    double Width(std::string_view utf8, double size, bool isBold) const override {
        if (deck != nullptr) return deck->Width(deck->Shown(utf8, isBold), isBold) * size;
        const bool face = isBold && bold != nullptr;
        return TextWidth(face ? *bold : font, Shown(utf8, face), size);
    }
    void Emit(std::string& out, std::string_view utf8, double x, double baseline, double size, bool isBold) const override {
        if (deck != nullptr) {
            ShowInDeck(*deck, out, isBold, deck->Shown(utf8, isBold), x, baseline, size, 0.0);
            return;
        }
        const bool face = isBold && bold != nullptr;
        const std::wstring text = Shown(utf8, face);
        out += face ? "BT /F2 " : "BT /F1 ";
        AppendF(out, size);
        out += " Tf 1 0 0 1 ";
        AppendF(out, x);
        out += " ";
        AppendF(out, baseline);
        out += " Tm ";
        const size_t at = out.size();
        if (right != nullptr) {
            AppendRightCodes(out, text, *right, face ? 1 : 0, face ? *bold : font, face ? *boldSet : cids, size);
        } else {
            out.resize(at + CidTextBytes(text));
            out.resize((size_t)(WriteCidText(&out[at], face ? *bold : font, text, face ? *boldSet : cids) - out.data()));
        }
        const size_t textBytes = out.size() - at;
        out += " Tj";
        if (isBold && !face) {
            out.reserve(out.size() + textBytes + 64);   // the copy below reads `out` itself
            out += " 1 0 0 1 ";
            AppendF(out, x + size * 0.025);
            out += " ";
            AppendF(out, baseline);
            out += " Tm ";
            out.append(out.data() + at, textBytes);
            out += " Tj";
        }
        out += " ET\n";
    }
    std::string_view Ellipsis() const override { return font.HasGlyph(0x2026) ? "\xE2\x80\xA6" : "..."; }

private:
    // A field with text from the right, as it is seen.
    std::wstring Shown(std::string_view utf8, bool face) const {
        const std::wstring text = Utf8ToWide(utf8);
        return right != nullptr ? right->text.Line(text, face ? 1 : 0, Internal::Bidi::kAuto) : text;
    }

    const TtfFont& font;
    UsedCidSet& cids;
    const TtfFont* bold;
    UsedCidSet* boldSet;
    RightLayout* right;
    DeckFonts* deck;    // of one with text from the right
};

// The theme's logo registered with the document's images, when the theme has one.
RAYOMD_COLD static Internal::ThemeLogoImage ThemeLogo(ImageRegistry& images) {
    Internal::ThemeLogoImage logo;
    if (!images.ResolveThemeLogo(logo.index)) return logo;
    const PdfImage& image = images.Get(logo.index);
    if (image.width > 0 && image.height > 0) logo.aspect = (double)image.width / (double)image.height;
    return logo;
}

// The theme's header and footer streams, one per page, and its cover page's stream, `coverHeight`
// high (a long page's nominal height). {title} is the front matter's title, else the first
// heading's text (WinAnsi with `winAnsi`).
RAYOMD_COLD static void LayOutTheme(const PdfOptions& options, const Internal::ThemeTextFont& font,
    const DocumentMetadata& metadata, const std::vector<HeadingMark>& headings, bool winAnsi, size_t pages,
    const Internal::ThemePage& page, double coverHeight, const Internal::ThemeLogoImage& logo, const ThemePalette& palette,
    std::vector<std::string>& bands, std::string& cover) {
    const std::string title = !metadata.title.empty() || headings.empty() ? metadata.title
        : PlainHeading(headings.front().text, winAnsi, true);
    const Internal::ThemeDocument document{ title, metadata.author, metadata.subject, metadata.date };
    // PDF/A's and PDF/UA's page numbers too: a footer in the document's font, as Helvetica is not
    // embedded.
    if (Internal::HasThemeBands(options.theme) || ((options.pdfa || options.pdfua) && options.pageNumbers)) {
        bands = Internal::ThemeBandStreams(options.theme, options.pageNumbers, document, pages, page, logo, font, palette.muted);
    }
    if (options.theme.cover) {
        const Internal::ThemePage coverPage{ page.width, coverHeight, page.margin };
        cover = Internal::ThemeCoverStream(document, coverPage, logo, font, palette.heading, palette.rule, palette.text,
            palette.muted);
    }
}

// The cover as the first page: the fonts it names, `fonts`, and every image, as the other pages
// have them.
RAYOMD_COLD static int AddCoverPage(PdfObjects& pdf, int pagesId, double pageW, double pageH, const std::string& fonts,
    const std::vector<int>& imageObjectIds, const std::string& stream) {
    const int contentId = pdf.AddStream("", stream);
    std::string page = "<< /Type /Page /Parent ";
    AppendInt(page, pagesId);
    page += " 0 R /MediaBox [0 0 ";
    AppendF(page, pageW);
    page += " ";
    AppendF(page, pageH);
    page += "] /Resources << /Font << ";
    page += fonts;
    page += " >>";
    AppendXObjectResources(page, imageObjectIds);
    page += " >> /Contents ";
    AppendInt(page, contentId);
    page += " 0 R >>";
    return pdf.Add(std::move(page));
}

// A cover page goes before the rendered pages: the source map's pages move one on.
RAYOMD_COLD static void ShiftSourceMapPages(std::vector<SourceBlock>& map) {
    for (SourceBlock& entry : map) {
        entry.page++;
        entry.endPage++;
    }
}

// With a cover, a viewer numbers the pages as the footer does: "Cover", then 1, 2 and on.
constexpr const char* kCoverPageLabels = " /PageLabels << /Nums [0 << /P (Cover) >> 1 << /S /D >>] >>";

// The page objects in /Kids, the cover first when there is one, and their /Count.
static std::string PagesDictionary(const std::vector<int>& pageIds, int coverId) {
    std::string pages;
    pages.reserve(48 + pageIds.size() * 8);
    AppendLit(pages, "<< /Type /Pages /Kids [");
    if (coverId != 0) {
        AppendInt(pages, coverId);
        AppendLit(pages, " 0 R ");
    }
    for (int id : pageIds) {
        AppendInt(pages, id);
        AppendLit(pages, " 0 R ");
    }
    AppendLit(pages, "] /Count ");
    AppendSize(pages, pageIds.size() + (coverId != 0));
    AppendLit(pages, " >>");
    return pages;
}

// A page's /Contents: its own stream, and those of the page number, or the theme's header and
// footer, and of the table of contents' page numbers, when there are.
static void AppendContents(std::string& page, int contentId, int numberId, int contentsId) {
    AppendLit(page, " /Contents ");
    if (numberId == 0 && contentsId == 0) {
        AppendInt(page, contentId);
        AppendLit(page, " 0 R");
        return;
    }
    AppendLit(page, "[");
    AppendInt(page, contentId);
    AppendLit(page, " 0 R");
    if (numberId != 0) {
        AppendLit(page, " ");
        AppendInt(page, numberId);
        AppendLit(page, " 0 R");
    }
    if (contentsId != 0) {
        AppendLit(page, " ");
        AppendInt(page, contentsId);
        AppendLit(page, " 0 R");
    }
    AppendLit(page, "]");
}

// The heading of each entry of the table of contents, an index into the renderer's `headings`, or
// npos for one not drawn: found by the address of its text, which a heading mark keeps. Both are in
// the order of the document, the marks with those of quotes, lists and notes between.
RAYOMD_COLD static std::vector<size_t> ContentsHeadings(const std::vector<Internal::ContentsEntry>& entries,
    const std::vector<HeadingMark>& headings) {
    std::vector<size_t> found(entries.size(), std::string::npos);
    size_t mark = 0;
    for (size_t index = 0; index < entries.size(); index++) {
        size_t at = mark;
        while (at < headings.size() && headings[at].text.data() != entries[index].heading) at++;
        if (at == headings.size()) continue;
        found[index] = at;
        mark = at + 1;
    }
    return found;
}

// The table of contents' page numbers, one stream per page (ContentsNumbers), once the pages of
// its headings are known; `targets` gets the heading of each entry, for the links to them.
template <typename RendererType>
RAYOMD_COLD static std::vector<std::string> ContentsOverlays(RendererType& renderer,
    const std::vector<Internal::ContentsEntry>& entries, std::vector<size_t>& targets) {
    std::vector<std::string> overlays;
    if (entries.empty()) return overlays;
    const std::vector<HeadingMark>& headings = renderer.Headings();
    targets = ContentsHeadings(entries, headings);
    std::vector<size_t> pages(targets.size(), std::string::npos);
    for (size_t index = 0; index < targets.size(); index++) {
        if (targets[index] != std::string::npos) pages[index] = headings[targets[index]].page;
    }
    renderer.ContentsNumbers(pages, overlays);
    return overlays;
}

// A book's files parsed (Internal::ParseBookFiles), and the entries of its table of contents.
RAYOMD_COLD static std::vector<Internal::ContentsEntry> ParseBook(const BookSource& source, const PdfOptions& options,
    BookParse& parse, bool winAnsi) {
    parse.files.winAnsi = winAnsi;
    Internal::ParseBookFiles(source.book->chapters, &source.texts, source.titles, options, parse.files);
    parse.contentsFirst = options.toc;
    parse.noteMarks.resize(source.book->chapters.size());
    return std::move(parse.files.contents);
}

// A book's metadata: the front matter of its first file, with the book's title.
RAYOMD_COLD static DocumentMetadata BookMetadata(const Book& book) {
    DocumentMetadata metadata;
    for (const BookChapter& chapter : book.chapters) {
        if (chapter.part) continue;
        metadata = FrontMatterMetadata(chapter.markdown);
        break;
    }
    if (!book.title.empty()) metadata.title = book.title;
    return metadata;
}

// The link annotations of a book's pages (AddLinkAnnotationObjects, BookTargets), tagged with
// `tags` (PDF/UA). `ids` are where the HTML ids of its files are drawn.
RAYOMD_COLD static std::vector<std::vector<int>> AddBookLinkAnnotations(PdfObjects& pdf,
    const std::vector<std::vector<LinkRect>>& links, bool winAnsi, const std::vector<HeadingMark>& headings,
    const std::vector<HeadingMark>& ids, const Book& book, const BookParse& parse, double pageTop,
    const std::vector<size_t>* contents, std::vector<InternalLink>& internalLinks, bool print,
    Internal::StructTree* tags = nullptr) {
    BookTargets targets(headings, ids, book, parse, winAnsi, pageTop, contents);
    if (tags != nullptr) return AddLinkAnnotationObjects<BookTargets, true>(pdf, links, winAnsi, targets, internalLinks, print, tags);
    return AddLinkAnnotationObjects(pdf, links, winAnsi, targets, internalLinks, print);
}

#ifdef RAYOMD_BUILD_SESSION
// BuildSession (build_session.h): a document laid out a top-level block at a time, the renderer's
// state before each noted (LayoutSession::Mark), and each run of blocks that the session's last
// build laid out from the same state taken from its tape instead of being laid out (Replay). Cold:
// only the builds of a session come here, and only builds with RAYOMD_BUILD_SESSION (the engine
// library and the tests, not the command lines) compile it.
RAYOMD_COLD static bool SessionHasCid(const void* set, uint16_t cid) {
    return static_cast<const UsedCidSet*>(set)->Has(cid);
}
RAYOMD_COLD static void SessionAddCid(void* set, uint16_t cid) {
    static_cast<UsedCidSet*>(set)->Add(cid);
}
RAYOMD_COLD static const CidList& SessionCids(const void* set) {
    return static_cast<const UsedCidSet*>(set)->Recorded();
}
RAYOMD_COLD static Internal::LayoutCids SessionCidSet(UsedCidSet* set) {
    Internal::LayoutCids cids;
    if (set == nullptr) return cids;
    cids.set = set;
    cids.has = SessionHasCid;
    cids.add = SessionAddCid;
    cids.recorded = SessionCids;
    cids.missing = &set->missing;
    cids.missingBmp = &set->missingBmp;
    return cids;
}

RAYOMD_COLD static void SessionStartPage(std::string& content, std::vector<size_t>& pageStarts) {
    StartPageContent(content, pageStarts);
}
#ifdef RAYOMD_STRING_SET_LENGTH
RAYOMD_COLD static void SessionGrow(std::string& content, size_t size) {
    ResizeForOverwrite(content, size);
}
#endif

template <typename RendererType>
struct SessionAccess {
    static constexpr bool kUnicode = std::is_same<RendererType, Renderer>::value;

    // What blocks change and set back (margins of nested blocks, note sizes, a quote's bar, a table
    // header's bold): a run may start or end only where these are as the layout began.
    struct Settings {
        double margin, bodySize, lineHeight, textBottom, pageH, fullH, fitH;
        const RunColors* textColors;
        int listDepth;
        bool wrapBold;

        bool operator==(const Settings& other) const {
            return margin == other.margin && bodySize == other.bodySize && lineHeight == other.lineHeight &&
                textBottom == other.textBottom && pageH == other.pageH && fullH == other.fullH && fitH == other.fitH &&
                textColors == other.textColors && listDepth == other.listDepth && wrapBold == other.wrapBold;
        }
    };
    static Settings SettingsOf(const RendererType& r) {
        Settings settings{ r.margin, r.bodySize, r.lineHeight, r.textBottom, r.pageH, r.fullH, r.fitH, r.textColors,
            r.listDepth, false };
        if constexpr (kUnicode) settings.wrapBold = r.wrapBold;
        return settings;
    }
    static void Fonts(const RendererType& r, const void* fonts[Internal::kLayoutCidSets]) {
        if constexpr (kUnicode) {
            fonts[0] = &r.font;
            for (int face = 1; face < 4; face++) fonts[face] = r.faces[face];
        }
    }
    static Internal::LayoutTarget Target(RendererType& r) {
        Internal::LayoutTarget target;
        target.content = &r.content;
        target.pageStarts = &r.pageStarts;
        target.pageLinks = &r.pageLinks;
        target.headings = &r.headings;
        target.ids = &r.ids;
        target.contentsLines = &r.contentsLines;
        target.pageBottoms = r.pageBottoms;
        target.glyphs = r.math.GlyphUse();
        target.startPage = SessionStartPage;
        target.gapBefore = PageGapBefore;
#ifdef RAYOMD_STRING_SET_LENGTH
        target.grow = SessionGrow;
#endif
        target.fileGaps = g_pageGaps;
        if constexpr (kUnicode) {
            target.cids[0] = SessionCidSet(&r.usedCids);
            for (int face = 0; face < 3; face++) target.cids[face + 1] = SessionCidSet(r.faceCids[face].get());
            target.probing = r.probing;
        }
        return target;
    }
    static void Probing(const RendererType& r, Internal::LayoutTarget& target) {
        if constexpr (kUnicode) target.probing = r.probing;
    }
    static Internal::LayoutMark Mark(const RendererType& r, bool pageBreakPending, const Settings& start) {
        Internal::LayoutMark mark;
        mark.y = r.y;
        mark.nextNumber = static_cast<uint32_t>(r.nextNumber);
        if constexpr (!kUnicode) mark.facesUsed = r.facesUsed;
        mark.flags = static_cast<uint8_t>((pageBreakPending ? Internal::LayoutMark::kPending : 0) |
            (r.math.Active() ? Internal::LayoutMark::kMathActive : 0) | (r.math.Used() ? Internal::LayoutMark::kMathUsed : 0) |
            (r.math.LaidOut() ? Internal::LayoutMark::kMathLaidOut : 0) |
            (SettingsOf(r) == start ? Internal::LayoutMark::kResumable : 0));
        return mark;
    }
    // The state after a replayed run, as laying it out would have left it. The formulas' boxes of
    // the block before stay; only whether there are any (MathPool::Active) is read before a block
    // clears them.
    static void Resume(RendererType& r, const Internal::LayoutMark& mark) {
        r.y = mark.y;
        r.nextNumber = mark.nextNumber;
        if constexpr (!kUnicode) r.facesUsed = mark.facesUsed;
        if ((mark.flags & Internal::LayoutMark::kMathUsed) != 0) r.math.MarkUsed();
        if ((mark.flags & Internal::LayoutMark::kMathLaidOut) != 0) r.math.MarkLaidOut();
        if ((mark.flags & Internal::LayoutMark::kMathActive) == 0) {
            if (r.math.Active()) r.math.Clear();
        } else if (!r.math.Active()) {
            r.math.MarkSourceShown();
        }
    }

    // The top-level blocks in a session (Internal::CurrentLayoutSession): each laid out with
    // RenderBlockRange as RenderBlocks lays it out, or taken from the session's last build in runs.
    // Footnotes are laid out with the text, which the tape does not hold: such a document is laid
    // out whole, and the session forgets its last build.
    RAYOMD_COLD static void Render(RendererType& renderer, const std::vector<Block>& blocks,
        const Internal::Footnotes& footnotes, const std::vector<Internal::ContentsEntry>& contents,
        const std::vector<Internal::HeadingNumber>& numbers, bool notesAtFoot, Internal::LayoutSession& session, uint8_t kind) {
        if (!footnotes.notes.empty() || blocks.empty()) {
            session.Forget();
            if (footnotes.notes.empty()) renderer.Render(blocks);
            else RenderWithFootnotes(renderer, blocks, footnotes, notesAtFoot);
            return;
        }
        const void* fonts[Internal::kLayoutCidSets] = {};
        Fonts(renderer, fonts);
        session.Begin(kind, fonts, blocks, contents, numbers);
        std::vector<SourceBlock>* const sourceMap = renderer.sourceMap;
        renderer.sourceMap = &session.SourceMap();
        Internal::LayoutTarget target = Target(renderer);
        const Settings start = SettingsOf(renderer);
        const Block* const first = blocks.data();
        const Block* const end = first + blocks.size();
        bool pageBreakPending = false;
        for (size_t index = 0;;) {
            if (index < blocks.size() && (renderer.StopRender() || BuildCancelled())) break;
            Internal::LayoutMark mark = Mark(renderer, pageBreakPending, start);
            session.Mark(index, mark, target);
            if (index == blocks.size()) break;
            Probing(renderer, target);
            const size_t run = session.Replayable(index, target);
            if (run > index) {
                const Internal::LayoutMark state = session.Replay(index, run, target);
                Resume(renderer, state);
                pageBreakPending = (state.flags & Internal::LayoutMark::kPending) != 0;
                index = run;
                continue;
            }
            RenderBlockRange(renderer, first + index, first + index + 1, end, pageBreakPending);
            index++;
        }
        renderer.sourceMap = sourceMap;
    }
    RAYOMD_COLD static void RenderAny(void* renderer, const std::vector<Block>& blocks, const Internal::Footnotes& footnotes,
        const std::vector<Internal::ContentsEntry>& contents, const std::vector<Internal::HeadingNumber>& numbers,
        bool notesAtFoot, Internal::LayoutSession& session, uint8_t kind) {
        Render(*static_cast<RendererType*>(renderer), blocks, footnotes, contents, numbers, notesAtFoot, session, kind);
    }
    // The layout of a session's build is done (before the builder compresses or recolours the content).
    RAYOMD_COLD static void EndLayout(void* renderer, Internal::LayoutSession& session, std::vector<SourceBlock>* sourceMap) {
        session.EndLayout(Target(*static_cast<RendererType*>(renderer)), sourceMap);
    }
    // A session's build is made: its tape takes the layout, the blocks and their tables.
    RAYOMD_COLD static void Commit(void* renderer, Internal::LayoutSession& session, std::vector<Block>& blocks,
        std::vector<Internal::ContentsEntry>& contents, std::vector<Internal::HeadingNumber>& numbers) {
        Internal::LayoutTarget target = Target(*static_cast<RendererType*>(renderer));
        session.Commit(target, blocks, contents, numbers);
    }
};

// The page dictionaries of a session's build after its first, on pages of a fixed size: the first's
// text before its /Contents (NotePagePrefix), which every page has (the fonts, formula fonts and
// images are the document's), and then the page's own objects, written one after another into the
// tape (AssemblyTape::pages) instead of a string each. Each gets its object now and its view once
// the tape no longer grows (FinishSessionPages).
RAYOMD_COLD static void NotePagePrefix(Internal::AssemblyTape& tape, const std::string& page) {
    const size_t contents = page.find(" /Contents ");
    if (contents != std::string::npos) tape.pagePrefix.assign(page, 0, contents);
}
RAYOMD_COLD static int AddSessionPage(Internal::AssemblyTape& tape, PdfObjects& pdf, int contentId, int numberId, int contentsId,
    const std::vector<int>* annotations) {
    std::string& pages = tape.pages;
    const size_t begin = pages.size();
    pages += tape.pagePrefix;
    AppendContents(pages, contentId, numberId, contentsId);
    if (annotations != nullptr) AppendPageAnnotations(pages, *annotations);
    AppendLit(pages, " >>");
    const int id = pdf.Reserve();
    tape.pending.push_back({ id, begin, pages.size() });
    return id;
}
RAYOMD_COLD static void FinishSessionPages(Internal::AssemblyTape& tape, PdfObjects& pdf) {
    const std::string_view pages(tape.pages);
    for (const Internal::AssemblyTape::Pending& object : tape.pending) pdf.SetView(object.id, pages.substr(object.begin, object.end - object.begin));
    tape.pending.clear();
}

// Only a BuildSession asks for these (build_session.cpp).
RAYOMD_COLD Internal::SessionCalls Internal::SessionRendererCalls() {
    return { { SessionAccess<StandardRenderer>::RenderAny, SessionAccess<Renderer>::RenderAny },
        { SessionAccess<StandardRenderer>::EndLayout, SessionAccess<Renderer>::EndLayout },
        { SessionAccess<StandardRenderer>::Commit, SessionAccess<Renderer>::Commit } };
}
#endif

// Page content is rendered straight into the output buffer. A buffer the caller reuses
// keeps its capacity; a new one starts at the size a document of this length usually
// needs, so it does not grow several times while the pages are rendered, and with the gap
// left before the first page (StartPageContent): the objects before it, its images' streams
// among them, which would else be copied when the first page's content outgrew the gap.
static void PrepareOutput(std::string& pdfBytes, size_t expectedBytes) {
    constexpr size_t kMaxInitialReserve = 64u * 1024u * 1024u;
    pdfBytes.clear();
    // A document is built again when an emoji turns out to be text (BuildWithEmoji): without the images of the build before.
    if (g_output != nullptr) g_output->Clear();
    expectedBytes = std::min(expectedBytes, kMaxInitialReserve) + PageGapBefore(0);
    if (pdfBytes.capacity() < expectedBytes) pdfBytes.reserve(expectedBytes);
}

// --number-headings: the numbers of a document's or a book's headings (Internal::NumberHeadings),
// and the table of contents' entries numbered as their headings are.
RAYOMD_COLD static std::vector<Internal::HeadingNumber> NumberDocument(const PdfOptions& options,
    const std::vector<Block>& blocks, const BookSource* book, const BookParse* bookParse,
    std::vector<Internal::ContentsEntry>& contents) {
    std::vector<Internal::HeadingNumber> numbers;
    if (book == nullptr) {
        numbers = Internal::NumberHeadings(blocks, options.numberHeadings);
    } else {
        const std::vector<BookChapter>& chapters = book->book->chapters;
        std::vector<Internal::BookContentsFile> listed(chapters.size());
        for (size_t index = 0; index < chapters.size(); index++) {
            listed[index] = { chapters[index].part ? nullptr : &bookParse->files.blocks[index], &book->titles[index],
                std::max(0, chapters[index].depth) };
        }
        numbers = Internal::NumberBookHeadings(listed, options.numberHeadings);
    }
    Internal::NumberContents(contents, numbers);
    return numbers;
}

// --number-headings: the marks the bookmarks are made of, each numbered heading's text after its
// number. `headings` as anchors and titles take them (TitledHeadings), `drawn` the renderer's
// own, whose texts are the headings' blocks', by which `numbers` names them; anchors keep
// `headings`, so a #link goes by the heading's own text.
struct NumberedMarks {
    std::vector<HeadingMark> marks;
    std::vector<std::string> titles;
};
RAYOMD_COLD static const std::vector<HeadingMark>& NumberedHeadings(const std::vector<HeadingMark>& headings,
    const std::vector<HeadingMark>& drawn, const std::vector<Internal::HeadingNumber>& numbers, NumberedMarks& out) {
    out.marks = headings;
    out.titles.reserve(numbers.size());   // no growth: the marks see into it
    size_t next = 0;
    for (size_t index = 0; index < drawn.size() && next < numbers.size(); index++) {
        if (drawn[index].text.data() != numbers[next].heading) continue;
        out.titles.push_back(NumberedText(numbers[next++].number, headings[index].text));
        out.marks[index].text = out.titles.back();
    }
    return out.marks;
}

// What a build keeps of its raster images: a layout for a PPTX their sizes, one for PNG pages their files.
static ImageBytes RasterBytes(const BuildExtras* extras) {
    return extras == nullptr ? ImageBytes::Decoded : extras->geometry != nullptr ? ImageBytes::Sized
        : extras->pages != nullptr ? ImageBytes::Drawable : ImageBytes::Decoded;
}

// A font as PNG pages are drawn with it; none for null.
RAYOMD_COLD static Internal::DocumentFont SceneFont(const TtfFont* font) {
    Internal::DocumentFont scene;
    if (font == nullptr) return scene;
    scene.font = font;
    scene.file = std::string_view(reinterpret_cast<const char*>(font->bytes.data()), font->bytes.size());
    scene.cff = font->cff.get();
    scene.glyphs = font->glyphForBmp.data();
    scene.width = [](const void* of, uint16_t cid) { return static_cast<const TtfFont*>(of)->WidthForCid(cid); };
    scene.load = font->loadId;
    if (font->right != nullptr) {
        // Its built glyphs mean something else in every build, so the letters kept from page to page are this one's own.
        scene.load = TtfFont::NextLoad();
        scene.right = font->right;
        scene.rightFace = font->rightFace;
        scene.glyphCount = font->glyphCount;
    }
    return scene;
}

static const TtfFont* GetCachedFont();
struct FallbackCheck;
RAYOMD_COLD static bool NeedsRebuild(FallbackCheck& check, const TtfFont& font, const CidList& used, bool formulas, bool svg);
RAYOMD_COLD static CidList CharactersOf(const CidList& used, const RightLayout& right);

// After a layout of marked emoji: finds the marks that were painted as text, or are in the address of a link.
template <typename RendererType>
RAYOMD_COLD static void NoteEmojiText(RendererType& renderer, const std::string& content) {
    constexpr bool wide = std::is_same<RendererType, Renderer>::value;
    bool painted = true;
    if constexpr (wide) {
        const CidList& shown = renderer.UsedCids();
        painted = std::find(shown.begin(), shown.end(), (uint16_t)Internal::kEmojiMark) != shown.end();
    }
    const std::vector<size_t>& starts = renderer.PageStarts();
    for (size_t page = 0; painted && page < starts.size(); page++) {
        // Not the gap after a page, which has what an earlier build left there.
        const size_t end = page + 1 < starts.size() ? starts[page + 1] - PageGapBefore(page + 1) : content.size();
        t_emoji->NoteText(std::string_view(content).substr(starts[page], end - starts[page]), wide);
    }
    for (const std::vector<LinkRect>& links : renderer.PageLinks()) {
        for (const LinkRect& link : links) t_emoji->NoteText(link.url.View(), false);
    }
}

// The source as the caller gave it, which a build of marked emoji has not.
static const std::string& SourceGiven(const std::string& source);

// Whether a layout that knows nothing of text from the right (RightLayout) has met some and is to be made again; a PPTX's is
// not, as PowerPoint orders its text.
RAYOMD_COLD static bool NeedsRight(const Renderer& renderer, const BuildExtras* extras) {
    if (extras == nullptr || extras->fonts == nullptr) return renderer.NeedsRight();
    return extras->geometry == nullptr && extras->fonts->NeedsRight();
}

// What the end of a build without a PDF (BuildExtras::geometry, pages) takes from its builder.
struct LaidOut {
    const PdfOptions& options;
    const BuildExtras& extras;
    const std::string& source;                                // the document as given
    const BookSource* book;
    bool notes;                                               // headings may hold footnote references
    const std::vector<Internal::ContentsEntry>& contents;
    const ThemePalette& palette;
    ImageRegistry& images;
    const Internal::ThemeTextFont& text;
    bool winAnsi;
    const TtfFont* const* fonts;                              // the regular, bold, italic and bold italic, or null; a deck's are its own
    std::string& content;                                     // of the pages, from the renderer's PageStarts on
    BuildResult& stats;
    const TtfFont* documentFont;                              // the regular one, not its copy for text from the right, or null
    const RightLayout* right;                                 // or null
};

// The end of such a build: the pages, with what a PDF puts on them after the layout (a theme's bands and
// cover, the page numbers, those of a table of contents), go to BuildExtras::pages. With `check` the
// document is not finished when it should be drawn in another font: `check` says so (NeedsRebuild).
template <typename RendererType>
RAYOMD_COLD static bool FinishWithoutPdf(RendererType& renderer, const LaidOut& b, FallbackCheck* check, size_t* missing) {
    const PdfOptions& options = b.options;
    const bool pages = b.extras.pages != nullptr;
    // An emoji found no box: the document is built again before any page is given away.
    if (pages && t_emoji != nullptr && !t_emoji->Whole()) return false;
    const std::vector<size_t>& starts = renderer.PageStarts();
    const double* const bottoms = renderer.PageBottoms();
    std::vector<std::string> overlays, bands;
    std::string cover;
    if (pages) {
        std::vector<HeadingMark> titled;
        std::vector<std::string> titles;
        const std::vector<HeadingMark>& headings = b.notes ? TitledHeadings(renderer.Headings(), titled, titles) : renderer.Headings();
        std::vector<size_t> targets;
        overlays = ContentsOverlays(renderer, b.contents, targets);
        if (Internal::HasThemeBands(options.theme) || options.theme.cover) {
            const DocumentMetadata metadata = b.extras.deck != nullptr ? b.extras.deck->meta
                : b.book == nullptr ? FrontMatterMetadata(b.source) : BookMetadata(*b.book->book);
            LayOutTheme(options, b.text, metadata, headings, b.winAnsi, starts.size(),
                { renderer.PageWidth(), renderer.PageHeight(), renderer.Margin(), bottoms }, renderer.FitHeight(),
                ThemeLogo(b.images), b.palette, bands, cover);
        }
    }
    if constexpr (std::is_same<RendererType, Renderer>::value) {
        if (NeedsRight(renderer, &b.extras)) return true;
        if (check != nullptr && NeedsRebuild(*check, *b.documentFont, b.right != nullptr ? CharactersOf(renderer.UsedCids(), *b.right) : renderer.UsedCids(),
                renderer.FormulasLaidOut(), b.images.SvgAttempted())) {
            return true;
        }
        *missing = b.extras.fonts != nullptr ? b.extras.fonts->Missing() : renderer.MissingCharacters();
    }
    b.stats.pages = static_cast<uint32_t>(pages ? starts.size() + (options.theme.cover ? 1 : 0) : b.extras.deck->slides.size());
    b.stats.failedImages = b.images.FailedImages();
    if (!pages) return true;

    if (options.blackText) Internal::PrintColors(b.content, starts, bands, cover, overlays);
    const Internal::PageNumberObjects* const numbers = options.pageNumbers && bands.empty()
        ? &Internal::WritePageNumbers(starts.size(), renderer.Margin(), renderer.PageWidth(), b.fonts != nullptr ? "FN" : "F1", bottoms,
            options.blackText)
        : nullptr;
    Internal::PageScene scene;
    scene.width = renderer.PageWidth();
    if (options.theme.cover) scene.pages.push_back({ { cover, {}, {} }, 0.0, renderer.FitHeight() });
    for (size_t page = 0; page < starts.size(); page++) {
        const size_t end = page + 1 < starts.size() ? starts[page + 1] - PageGapBefore(page + 1) : b.content.size();
        Internal::ScenePage shown;
        shown.layers[0] = std::string_view(b.content).substr(starts[page], end - starts[page]);
        if (!bands.empty()) {
            shown.layers[1] = bands[page];
        } else if (numbers != nullptr) {
            constexpr std::string_view kBegin = "stream\n", kEnd = "\nendstream";
            shown.layers[1] = numbers->Object(page);
            shown.layers[1].remove_prefix(shown.layers[1].find(kBegin) + kBegin.size());
            shown.layers[1].remove_suffix(kEnd.size());
        }
        if (page < overlays.size()) shown.layers[2] = overlays[page];
        shown.bottom = bottoms != nullptr ? bottoms[page] : 0.0;
        shown.top = renderer.PageHeight();
        scene.pages.push_back(shown);
    }
    for (const SharedPdfImage& image : b.images.Images()) scene.images.push_back({ image->width, image->height, image->stream, image->svg.get() });
    static constexpr int kNumbers[4] = { 0, 1, 3, 4 };   // /F1, /F2, /F4 and /F5
    for (int face = 0; b.fonts != nullptr && face < 4; face++) scene.fonts[kNumbers[face]] = SceneFont(b.fonts[face]);
    for (size_t script = 0; b.right != nullptr && script < RightLayout::kScripts; script++) {
        scene.fonts[5 + script] = SceneFont(b.right->scripts[script].font.get());    // /F6 and /F7
    }
    if (b.extras.fonts != nullptr) {
        for (uint8_t number = 0; number < DeckFonts::kCount; number++) {
            if (b.extras.fonts->Used(number)) scene.fonts[number] = SceneFont(b.extras.fonts->Font(number));
        }
    }
    scene.serif = b.extras.deck != nullptr && b.extras.deck->theme == Internal::DeckTheme::SlidevSeriph && b.fonts == nullptr;
    scene.emoji = t_emoji;
    scene.fallback = [] { return SceneFont(GetCachedFont()); };
    const BuildResult drawn = b.extras.pages->Take(scene);
    b.stats.failedImages += drawn.failedImages;
    if (drawn) return true;
    g_lastError = static_cast<int>(drawn.error);
    return false;
}

// Times' faces, a bit of `faces` each, for the slides of a serif theme (StandardSlideFonts), and their names
// among a page's `fonts`.
RAYOMD_COLD static void AddTimesFonts(PdfObjects& pdf, unsigned faces, std::string& fonts) {
    static constexpr const char* kFaces[4] = { "Times-Roman", "Times-Bold", "Times-Italic", "Times-BoldItalic" };
    for (unsigned face = 0; face < 4; face++) {
        if ((faces >> face & 1) == 0) continue;
        std::string font = "<< /Type /Font /Subtype /Type1 /BaseFont /";
        font += kFaces[face];
        font += " /Encoding /WinAnsiEncoding >>";
        fonts += " /S";
        fonts += "1245"[face];
        fonts += ' ';
        AppendInt(fonts, pdf.Add(std::move(font)));
        fonts += " 0 R";
    }
}

// `text` is ASCII, or with `winAnsi` the document transcoded to WinAnsiEncoding; `source` is
// the document as given, which a reversible PDF embeds. With `book`, the book's files instead,
// and `text` all of their text.
static bool BuildStandardPdfBytes(const std::string& text, const std::string& source, bool winAnsi,
    const PdfOptions& options, std::string& pdfBytes, BuildResult& stats, const BookSource* book = nullptr,
    const BuildExtras* extras = nullptr) {
    // Character references come out as the WinAnsi codes the standard fonts show.
    const Internal::WinAnsiReferences references(extras == nullptr || extras->deck == nullptr);
#ifdef RAYOMD_BUILD_SESSION
    // A BuildSession's builds parse into its blocks, which its next build's parse reuses.
    std::vector<Block> ownBlocks;
    std::vector<Block>& blocks = Internal::BuildBlocks(ownBlocks, book);
#else
    std::vector<Block> blocks;
#endif
    Internal::Footnotes ownNotes;
    Internal::Deck* const deck = extras != nullptr ? extras->deck : nullptr;
    const Internal::Footnotes& footnotes = deck != nullptr ? *extras->notes : ownNotes;
    std::vector<Internal::ContentsEntry> contents;   // the entries of the table of contents, if any
    std::unique_ptr<BookParse> bookParse;   // a book's files: off the stack, which single documents keep as it was
    {
        RayoMd::Profiling::ScopedPhase profile(RayoMd::Profiling::Phase::Parse);
        if (deck != nullptr) {
            // Parsed (BuildDeck).
        } else if (book == nullptr) {
            blocks = ParseMarkdown(text, &ownNotes);
            if (options.pageBreakBeforeLevel > 0) Internal::BreakBeforeHeadings(blocks, options.pageBreakBeforeLevel);
            Internal::CrossReference(blocks, ownNotes, text, false, options);
#ifdef RAYOMD_BUILD_SESSION
            // A session's parse it keeps for the next build holds no marker: nothing to place.
            if (options.toc || !Internal::SessionParseUnmarked())
#endif
            contents = Internal::PlaceContents(blocks, options.toc, options.tocDepth);
        } else {
            bookParse = std::make_unique<BookParse>();
            contents = ParseBook(*book, options, *bookParse, true);
        }
    }
    if (BuildCancelled()) return CancelBuild();
    std::vector<Internal::HeadingNumber> numbers;   // --number-headings
    if (options.numberHeadings > 0) numbers = NumberDocument(options, blocks, book, bookParse.get(), contents);
    PdfObjects pdf;
    // A session's build replays page content page by page, each after its gap (build_session.cpp).
    if (!options.blackText && !options.compress) pdf.LeaveGaps();
    int pagesId = pdf.Reserve();
    // WinAnsiEncoding: without it the fonts' built-in StandardEncoding shows the straight
    // quote and the backtick as curly quotes, and transcoded Latin text has no codes above
    // 0x7F. The text widths in math_font_metrics.inc follow it.
    int fontRegularId = pdf.Add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
    int fontBoldId = pdf.Add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold /Encoding /WinAnsiEncoding >>");
    int fontMonoId = pdf.Add("<< /Type /Font /Subtype /Type1 /BaseFont /Courier /Encoding /WinAnsiEncoding >>");

    ImageRegistry imageRegistry(options, RasterBytes(extras));
    PrepareOutput(pdfBytes, text.size() * 4 + 32 * 1024);
    const ThemePalette palette(options.theme);
    StandardRenderer renderer(pdfBytes, options.style, options.margin, options.pageSize, &imageRegistry, winAnsi, palette);
    if (!options.highlightCode) renderer.DisableHighlighting();
    if (!contents.empty()) renderer.SetContents(&contents);
    if (!numbers.empty()) renderer.SetNumbers(&numbers);
    if (options.sourceMap != nullptr) {
        options.sourceMap->clear();
        renderer.SetSourceMap(options.sourceMap);
    }
    // A build of a BuildSession lays its blocks out one at a time and takes those it can from the last.
    Internal::LayoutSession* const session = book == nullptr ? Internal::CurrentLayoutSession() : nullptr;
    unsigned timesFaces = 0;   // a serif deck's
    {
        RayoMd::Profiling::ScopedPhase profile(RayoMd::Profiling::Phase::Render);
        const bool notesAtFoot = options.footnotes == FootnotePlacement::Page;
        if (book == nullptr) imageRegistry.FitPhotosAhead(deck != nullptr ? *extras->blocks : blocks);
        if (book != nullptr) RenderBook(renderer, imageRegistry, *book, *bookParse, !book->title.empty() && !options.theme.cover, notesAtFoot);
        else if (session != nullptr) session->calls.render[0](&renderer, blocks, footnotes, contents, numbers, notesAtFoot, *session, winAnsi ? 1 : 0);
        else if (deck != nullptr) timesFaces = DeckLayout<StandardRenderer>::RenderStandard(renderer, *extras);
        else if (footnotes.notes.empty()) renderer.Render(blocks);
        else RenderWithFootnotes(renderer, blocks, footnotes, notesAtFoot);
    }
    if (BuildCancelled()) return CancelBuild();
    if (t_emoji != nullptr) NoteEmojiText(renderer, pdfBytes);
    if (extras != nullptr && (extras->geometry != nullptr || extras->pages != nullptr)) {
        return FinishWithoutPdf(renderer, LaidOut{ options, *extras, source, book, !footnotes.notes.empty() || (bookParse && bookParse->files.notes),
            contents, palette, imageRegistry, StandardThemeText(), winAnsi, nullptr, pdfBytes, stats, nullptr, nullptr }, nullptr, nullptr);
    }
    if (session != nullptr) session->calls.endLayout[0](&renderer, *session, options.sourceMap);
#ifdef RAYOMD_BUILD_SESSION
    // A session's build takes what it can of the last build's assembly (AssemblyTape).
    SessionAssembly assembly(session, winAnsi, false);
    SessionAnnotations sessionLinks{ assembly };
#endif
    // The headings without their footnote references, for anchors, bookmarks and titles.
    std::vector<HeadingMark> titledHeadings;
    std::vector<std::string> headingTitles;
    const std::vector<HeadingMark>& headings = footnotes.notes.empty() && (bookParse == nullptr || !bookParse->files.notes)
        ? renderer.Headings()
        : TitledHeadings(renderer.Headings(), titledHeadings, headingTitles);
    RayoMd::Profiling::ScopedPhase assemblyProfile(RayoMd::Profiling::Phase::Assembly);
    const Internal::ThemeLogoImage logo = ThemeLogo(imageRegistry);
    std::vector<int> imageObjectIds = AddImageObjects(pdf, imageRegistry.Images(), fontRegularId, fontBoldId, options.compress);
    std::vector<size_t> contentsTargets;   // the heading of each entry of the table of contents
    std::vector<std::string> contentsOverlays = ContentsOverlays(renderer, contents, contentsTargets);
    HeadingTargets headingTargets(headings, winAnsi, renderer.PageHeight(), renderer.Notes(), &renderer.Ids());
    if (!contents.empty()) headingTargets.SetContents(&contentsTargets);
    std::vector<InternalLink> internalLinks;
    std::vector<std::vector<int>> annotationIds = book == nullptr
#ifdef RAYOMD_BUILD_SESSION
        ? AddLinkAnnotationObjects(pdf, renderer.PageLinks(), winAnsi, headingTargets, internalLinks, false, nullptr,
            assembly.next != nullptr ? &sessionLinks : nullptr)
#else
        ? AddLinkAnnotationObjects(pdf, renderer.PageLinks(), winAnsi, headingTargets, internalLinks, false)
#endif
        : AddBookLinkAnnotations(pdf, renderer.PageLinks(), winAnsi, headings, renderer.Ids(), *book->book, *bookParse,
            renderer.PageHeight(), contents.empty() ? nullptr : &contentsTargets, internalLinks, false);
    std::vector<int> mathFontIds;
    std::vector<std::shared_ptr<const MathFaceObjects>> mathFaceKeep;
    if (renderer.MathUsed()) mathFontIds = AddMathFontObjects(pdf, renderer.MathGlyphs(), options.compress, mathFaceKeep);
    // The italic faces only when emphasis used them, so other documents keep their bytes.
    const int fontObliqueId = renderer.ObliqueUsed()
        ? pdf.Add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Oblique /Encoding /WinAnsiEncoding >>") : 0;
    const int fontBoldObliqueId = renderer.BoldObliqueUsed()
        ? pdf.Add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-BoldOblique /Encoding /WinAnsiEncoding >>") : 0;

    const DocumentMetadata metadata = deck != nullptr ? deck->meta : book == nullptr ? FrontMatterMetadata(source) : BookMetadata(*book->book);
    const double* const bottoms = renderer.PageBottoms();   // long pages' boxes, or nullptr
    std::vector<std::string> bands;   // a theme's header and footer, one stream per page
    std::string cover;                // and its cover page
    if (Internal::HasThemeBands(options.theme) || options.theme.cover) {
        LayOutTheme(options, StandardThemeText(), metadata, headings, winAnsi, renderer.PageStarts().size(),
            { renderer.PageWidth(), renderer.PageHeight(), renderer.Margin(), bottoms }, renderer.FitHeight(), logo,
            palette, bands, cover);
    }
    std::vector<bool> flatePages;   // --compress: the pages whose content stream is compressed
    if (options.blackText) Internal::PrintColors(pdfBytes, renderer.PageStarts(), bands, cover, contentsOverlays);
    if (options.compress) CompressPageContents(pdfBytes, renderer.PageStarts(), flatePages);
    std::vector<int> pageIds;
    // The formula fonts and images every page names, written once and not per page (empty, and so
    // no allocation, without formulas or images).
    std::string pageMathFonts, pageImages;
    AppendMathFontResources(pageMathFonts, mathFontIds);
    if (t_emoji != nullptr) AddEmojiFonts(pdf, *t_emoji, pageMathFonts);
    if (timesFaces != 0) AddTimesFonts(pdf, timesFaces, pageMathFonts);
    AppendXObjectResources(pageImages, imageObjectIds);
    // --page-numbers' objects, written for all pages at once into the thread's buffer, which the
    // objects view until BuildInto.
    const Internal::PageNumberObjects* const numberObjects = options.pageNumbers && bands.empty()
        ? &Internal::WritePageNumbers(renderer.PageStarts().size(), renderer.Margin(), renderer.PageWidth(), "F1", bottoms,
            options.blackText)
        : nullptr;
    const std::vector<size_t>& pageStarts = renderer.PageStarts();
    for (size_t pageIndex = 0; pageIndex < pageStarts.size(); pageIndex++) {
        const size_t pageEnd = pageIndex + 1 < pageStarts.size() ? pageStarts[pageIndex + 1] - PageGapBefore(pageIndex + 1)
            : pdfBytes.size();
        int contentId = pdf.AddStreamInPlace(!flatePages.empty() && flatePages[pageIndex] ? "/Filter /FlateDecode" : "",
            pageStarts[pageIndex], pageEnd - pageStarts[pageIndex]);
        const int numberId = !bands.empty() ? pdf.AddStreamView("", bands[pageIndex])
            : numberObjects != nullptr ? pdf.AddView(numberObjects->Object(pageIndex))
            : 0;
        const int contentsId = pageIndex < contentsOverlays.size() && !contentsOverlays[pageIndex].empty()
            ? pdf.AddStream("", contentsOverlays[pageIndex]) : 0;
#ifdef RAYOMD_BUILD_SESSION
        if (assembly.next != nullptr && pageIndex > 0 && bottoms == nullptr && !assembly.next->pagePrefix.empty()) {
            pageIds.push_back(AddSessionPage(*assembly.next, pdf, contentId, numberId, contentsId,
                pageIndex < annotationIds.size() ? &annotationIds[pageIndex] : nullptr));
            continue;
        }
#endif
        std::string page;
        page.reserve(192 + pageMathFonts.size() + pageImages.size());
        AppendLit(page, "<< /Type /Page /Parent ");
        AppendInt(page, pagesId);
        if (bottoms == nullptr) {
            AppendLit(page, " 0 R /MediaBox [0 0 ");
            AppendF(page, renderer.PageWidth());
            AppendLit(page, " ");
            AppendF(page, renderer.PageHeight());
        } else {
            Internal::AppendLongMediaBox(page, renderer.PageWidth(), bottoms[pageIndex]);
        }
        AppendLit(page, "] /Resources << /Font << /F1 ");
        AppendInt(page, fontRegularId);
        AppendLit(page, " 0 R /F2 ");
        AppendInt(page, fontBoldId);
        AppendLit(page, " 0 R /F3 ");
        AppendInt(page, fontMonoId);
        AppendLit(page, " 0 R");
        if (fontObliqueId != 0) {
            AppendLit(page, " /F4 ");
            AppendInt(page, fontObliqueId);
            AppendLit(page, " 0 R");
        }
        if (fontBoldObliqueId != 0) {
            AppendLit(page, " /F5 ");
            AppendInt(page, fontBoldObliqueId);
            AppendLit(page, " 0 R");
        }
        page += pageMathFonts;
        AppendLit(page, " >>");
        page += pageImages;
        AppendLit(page, " >>");
        AppendContents(page, contentId, numberId, contentsId);
        if (pageIndex < annotationIds.size()) AppendPageAnnotations(page, annotationIds[pageIndex]);
        AppendLit(page, " >>");
#ifdef RAYOMD_BUILD_SESSION
        if (assembly.next != nullptr && pageIndex == 0) NotePagePrefix(*assembly.next, page);
#endif
        pageIds.push_back(pdf.Add(std::move(page)));
    }
#ifdef RAYOMD_BUILD_SESSION
    if (assembly.next != nullptr) FinishSessionPages(*assembly.next, pdf);
#endif

    int coverId = 0;
    if (options.theme.cover) {
        std::string fonts = "/F1 ";
        AppendInt(fonts, fontRegularId);
        fonts += " 0 R /F2 ";
        AppendInt(fonts, fontBoldId);
        fonts += " 0 R";
        coverId = AddCoverPage(pdf, pagesId, renderer.PageWidth(), renderer.FitHeight(), fonts, imageObjectIds, cover);
        if (coverId != 0 && options.sourceMap != nullptr) ShiftSourceMapPages(*options.sourceMap);
    }
    pdf.Set(pagesId, PagesDictionary(pageIds, coverId));
    AddInternalLinks(pdf, internalLinks, pageIds, false);

    std::string catalog;
    catalog.reserve(options.embedSource ? 256 : 64);
    AppendLit(catalog, "<< /Type /Catalog /Pages ");
    AppendInt(catalog, pagesId);
    AppendLit(catalog, " 0 R");
    AppendLanguage(catalog, metadata);
    if (coverId != 0) catalog += kCoverPageLabels;
    KeptLocal<std::string, 1> outline;      // kept from export to export; must outlive BuildInto
    NumberedMarks numberedMarks;
    AddOutline(pdf, catalog, numbers.empty() ? headings : NumberedHeadings(headings, renderer.Headings(), numbers, numberedMarks),
#ifdef RAYOMD_BUILD_SESSION
        pageIds, winAnsi, deck != nullptr, nullptr, assembly.next != nullptr ? assembly.next->outline : outline.value,
        assembly.next != nullptr ? &assembly : nullptr);
#else
        pageIds, winAnsi, deck != nullptr, nullptr, outline.value);
#endif
    if (options.embedSource) AddReversibleSource(pdf, catalog, SourceGiven(source));
    AppendLit(catalog, " >>");
    int catalogId = pdf.Add(std::move(catalog));
    int infoId = pdf.Add(InfoDictionary(kStandardProducer, metadata, headings, winAnsi, deck != nullptr));

    pdf.BuildInto(catalogId, infoId, pdfBytes, options.embedSource);
    stats.pages = static_cast<uint32_t>(pageStarts.size() + (coverId != 0));
    stats.failedImages = imageRegistry.FailedImages();
    stats.photosLeft = imageRegistry.PhotosLeft();
    if (session != nullptr) session->calls.commit[0](&renderer, *session, blocks, contents, numbers);
    return true;
}

// Whether the user names the documents' font (TtfFont::Load).
RAYOMD_COLD static bool FontNamed() {
#ifdef _WIN32
    const wchar_t* const name = _wgetenv(L"RAYOMD_FONT");
#else
    const char* const name = std::getenv("RAYOMD_FONT");
#endif
    return name != nullptr && *name != 0;
}

static const TtfFont* GetCachedFont() {
    // The font's own `loaded`, which lies before its arrays, not a flag after them.
    struct CachedFont {
        CachedFont() { font.Load(); }
        TtfFont font;
    };
    static const CachedFont cached;
    return cached.font.loaded ? &cached.font : nullptr;
}

// A theme's font, loaded once per path and kept while the file keeps its stamp (RayoMd::File::
// StampOf): a font file replaced or rewritten is loaded again, and one that could not be loaded
// is tried again once it changes. Shared: a build on another thread may still use the one before.
// Null when it cannot be read or is no TrueType or OpenType font.
RAYOMD_COLD static std::shared_ptr<const TtfFont> ThemeFont(const std::string& pathUtf8, bool script = false) {
    struct Entry {
        RayoMd::File::Stamp stamp;
        std::shared_ptr<const TtfFont> font;
    };
    static std::mutex mutex;
    static std::map<std::string, Entry> loaded[2];    // with `script` apart: a theme's font has to show Latin text
#ifdef _WIN32
    // Theme fonts are local files, as ResolveThemeFile's logo is: checked before the stamp, whose
    // stat would already reach a share.
    if (!Internal::IsLocalThemeFile(pathUtf8)) return nullptr;
#endif
    const RayoMd::File::Stamp stamp = RayoMd::File::StampOf(PathFromUtf8(pathUtf8));
    std::lock_guard<std::mutex> lock(mutex);
    std::map<std::string, Entry>& fonts = loaded[script];
    auto found = fonts.find(pathUtf8);
    if (found != fonts.end() && found->second.stamp == stamp) return found->second.font;
    // TtfFont's own operator new (calloc): its width cache must start zeroed, so no make_shared.
    std::shared_ptr<TtfFont> font(new TtfFont());
#ifdef _WIN32
    if (!font->TryLoad(Utf8ToWide(pathUtf8), script)) font.reset();
#else
    if (!font->TryLoad(pathUtf8, script)) font.reset();
#endif
    Entry& entry = fonts[pathUtf8];
    entry = { stamp, std::move(font) };
    return entry.font;
}

// Whether the theme's own header and footer text has characters the standard fonts cannot show:
// they have WinAnsi's only.
RAYOMD_COLD static bool ThemeTextNeedsUnicode(const PdfTheme& theme) {
    std::string winAnsi;
    for (const std::string* field : { &theme.headerLeft, &theme.headerCenter, &theme.headerRight, &theme.footerLeft,
             &theme.footerCenter, &theme.footerRight }) {
        if (!IsAllAscii(*field) && !RayoMd::Text::TranscodeToWinAnsi(*field, &winAnsi)) return true;
    }
    return false;
}

// Fonts for documents with characters the default font has no glyph for: RAYOMD_FALLBACK_FONT,
// then broad CJK and multi-script fonts where the common systems install them. Such a document
// is drawn in one font, so a candidate must show Latin text too (Droid Sans Fallback does
// not). Noto Sans CJK's first face is Noto Sans CJK JP, which has the Chinese and Korean
// characters too, in their Japanese forms where Han forms differ.
#ifdef _WIN32
static const wchar_t* const kFallbackFontNames[] = { L"msyh.ttc", L"msjh.ttc", L"YuGothR.ttc", L"meiryo.ttc",
    L"msgothic.ttc", L"malgun.ttf", L"Nirmala.ttf", L"seguisym.ttf", L"simsun.ttc", L"arialuni.ttf" };
#else
static const char* const kFallbackFontNames[] = {
    "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",                    // Arch
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",               // Debian, Ubuntu
    "/usr/share/fonts/google-noto-sans-cjk-fonts/NotoSansCJK-Regular.ttc",  // Fedora
    "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",                       // Debian, Ubuntu
    "/usr/share/fonts/wqy-microhei/wqy-microhei.ttc",                       // Fedora
    "/usr/share/fonts/wenquanyi/wqy-microhei/wqy-microhei.ttc",             // Arch
    "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc",
    "/usr/share/fonts/wqy-zenhei/wqy-zenhei.ttc",
    "/usr/share/fonts/truetype/arphic/uming.ttc",
    "/usr/share/fonts/truetype/freefont/FreeSans.ttf",                      // many alphabets, Indic too
    "/usr/share/fonts/gnu-free/FreeSans.ttf",
    "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",                 // macOS
    "/Library/Fonts/Arial Unicode.ttf",
};
#endif
static constexpr size_t kFallbackFontCount = 1 + sizeof(kFallbackFontNames) / sizeof(kFallbackFontNames[0]);

// Candidate `index` of the fallback fonts; 0 is RAYOMD_FALLBACK_FONT.
RAYOMD_COLD static bool LoadFallbackFont(size_t index, TtfFont& font) {
#ifdef _WIN32
    if (index == 0) {
        const wchar_t* path = _wgetenv(L"RAYOMD_FALLBACK_FONT");
        return path && *path && font.TryLoad(std::wstring(path));
    }
    wchar_t winDir[MAX_PATH] = {};
    if (!GetWindowsDirectoryW(winDir, MAX_PATH)) return false;
    return font.TryLoad(std::wstring(winDir) + L"\\Fonts\\" + kFallbackFontNames[index - 1]);
#else
    if (index == 0) {
        const char* path = std::getenv("RAYOMD_FALLBACK_FONT");
        return path && *path && font.TryLoad(std::string(path));
    }
    return font.TryLoad(std::string(kFallbackFontNames[index - 1]));
#endif
}

// What layout paints besides the text: spaces, page and note numbers, the dots and slash of
// numbering, '?' for a character beyond the BMP and the ellipsis of a line cut short.
static constexpr uint16_t kLayoutChars[] = { 0x20, 0x2E, 0x2F, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37,
    0x38, 0x39, 0x3F, 0x2026 };

// ChooseFallbackFont's answer: `font` null when no fallback font does better. `stable` when the
// primary font and every candidate it compared have a glyph for each of kLayoutChars: then the
// choice is the same for any characters that differ from `used` in those only.
struct FallbackChoice {
    const TtfFont* font;
    bool stable;
};

// The font that has glyphs for more of the characters `used` than `primary`, the most of them.
// Each candidate is read once, for the characters it covers; one stays in memory once it is
// chosen, and is never freed then.
RAYOMD_COLD static FallbackChoice ChooseFallbackFont(const TtfFont& primary, const CidList& used) {
    auto hasLayoutChars = [](auto&& hasGlyph) {
        for (const uint16_t cid : kLayoutChars) {
            if (!hasGlyph(cid)) return false;
        }
        return true;
    };
    bool stable = hasLayoutChars([&](uint16_t cid) { return primary.HasGlyph(cid); });
    // Control characters have no glyph anywhere: no reason to change fonts.
    size_t fewest = 0;
    for (const uint16_t cid : used) fewest += cid >= 0x20 && !primary.HasGlyph(cid);
    if (fewest == 0) return { nullptr, stable };
    // The others as bits in `wanted`, in the words listed in `words`, so that a candidate's count
    // takes a word at a time: a page of CJK has thousands of characters (each `used` CID comes once).
    uint64_t wanted[1024];
    uint16_t words[1024];
    uint64_t touched[16] = {};
    size_t wordCount = 0;
    for (const uint16_t cid : used) {
        if (cid < 0x20) continue;
        const uint32_t word = cid >> 6;
        const uint64_t wordBit = 1ull << (word & 63);
        if ((touched[word >> 6] & wordBit) == 0) {
            touched[word >> 6] |= wordBit;
            wanted[word] = 0;
            words[wordCount++] = (uint16_t)word;
        }
        wanted[word] |= 1ull << (cid & 63);
    }
    const auto missingIn = [&](const std::vector<uint64_t>& coverage) {
        size_t count = 0;
        for (size_t index = 0; index < wordCount; index++) {
            for (uint64_t missing = wanted[words[index]] & ~coverage[words[index]]; missing != 0; missing &= missing - 1) count++;
        }
        return count;
    };

    struct Candidate {
        bool probed = false;
        bool chosen = false;
        std::vector<uint64_t> coverage;     // a bit per BMP code point it has a glyph for; empty if it did not load
        std::unique_ptr<TtfFont> font;
    };
    static std::mutex mutex;
    static Candidate candidates[kFallbackFontCount];
    std::lock_guard<std::mutex> lock(mutex);
    size_t best = kFallbackFontCount;
    for (size_t index = 0; index < kFallbackFontCount && fewest != 0; index++) {
        Candidate& candidate = candidates[index];
        if (!candidate.probed) {
            candidate.probed = true;
            auto loaded = std::make_unique<TtfFont>();
            if (LoadFallbackFont(index, *loaded)) {
                candidate.coverage.assign(1024, 0);
                for (uint32_t cp = 0; cp < 65536; cp++) {
                    if (loaded->HasGlyph(cp)) candidate.coverage[cp >> 6] |= 1ull << (cp & 63);
                }
                candidate.font = std::move(loaded);
            }
        }
        if (candidate.coverage.empty()) continue;
        const auto covers = [&](uint16_t cid) { return (candidate.coverage[cid >> 6] >> (cid & 63)) & 1; };
        stable = stable && hasLayoutChars(covers);
        const size_t count = missingIn(candidate.coverage);
        if (count < fewest) {
            best = index;
            fewest = count;
        }
    }
    for (size_t index = 0; index < kFallbackFontCount; index++) {
        if (index != best && !candidates[index].chosen) candidates[index].font.reset();
    }
    if (best == kFallbackFontCount) return { nullptr, stable };
    Candidate& chosen = candidates[best];
    if (!chosen.font) {
        chosen.font = std::make_unique<TtfFont>();
        if (!LoadFallbackFont(best, *chosen.font)) {
            chosen.font.reset();
            return { nullptr, stable };
        }
    }
    chosen.chosen = true;
    return { chosen.font.get(), stable };
}

// Whether `c` is a letter that runs from the right.
static bool IsRightLetter(uint16_t c) {
    const Internal::BidiClass kind = Internal::BidiClassOf(c);
    return kind == Internal::BidiClass::R || kind == Internal::BidiClass::AL;
}

bool DeckFonts::Load(uint8_t number) {
    Slot& slot = fonts_[number];
    if (!slot.tried) {
        slot.tried = true;
        if (slot.font == nullptr && !slot.path.empty()) slot.font = ThemeFont(slot.path);
        if (slot.font != nullptr) {
            slot.cids.reset(new UsedCidSet());
            if (right_ != nullptr) Copy(number);
        }
    }
    return slot.font != nullptr;
}

// Font `number` becomes a copy that has the codes of text from the right.
RAYOMD_COLD void DeckFonts::Copy(uint8_t number) {
    Slot& slot = fonts_[number];
    std::shared_ptr<TtfFont> copy(new TtfFont());    // of zeros: no make_shared
    copy->TakeFrom(*slot.font, *right_, RightFaceOf(number));
    slot.original = std::move(slot.font);
    slot.font = std::move(copy);
}

RAYOMD_COLD void DeckFonts::SetRight(RightLayout& layout) {
    right_ = &layout.text;
    // What the layout before this one showed is forgotten.
    for (uint8_t number = kBold; number < kCount; number++) {
        if (number >= kSpare) fonts_[number].font.reset();
        fonts_[number].cids.reset();
        fonts_[number].tried = false;
    }
    script_ = layout.scripts[0].font != nullptr;
    if (script_) {
        fonts_[kSpare].font = std::move(layout.scripts[0].font);
        fonts_[kSpare].cids = std::move(layout.scripts[0].cids);
    }
    prepared_ = false;
    astral_.clear();
    Prepare();    // RightText asks the others for characters that have no code of their own
}

// Fonts with characters beyond the BMP (emoji, ancient scripts), as outlines; a system's fallback fonts are
// asked after them.
#ifdef _WIN32
static const char* const kAstralFontNames[] = { "seguiemj.ttf", "seguisym.ttf" };
#else
static const char* const kAstralFontNames[] = {
    "/usr/share/fonts/truetype/noto/NotoEmoji-Regular.ttf",
    "/usr/share/fonts/noto/NotoEmoji-Regular.ttf",
    "/usr/share/fonts/truetype/ancient-scripts/Symbola_hint.ttf",
    "/usr/share/fonts/TTF/Symbola.ttf",
    "/usr/share/fonts/truetype/noto/NotoSansSymbols2-Regular.ttf",
    "/usr/share/fonts/noto/NotoSansSymbols2-Regular.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
    "/usr/share/fonts/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
    "/System/Library/Fonts/Apple Symbols.ttf",
};
#endif

// The fonts for the characters of the deck that its regular face lacks: that of other documents first, then of the
// fallback fonts the one that has most of what is left, and so on; and one for those beyond the BMP.
RAYOMD_COLD void DeckFonts::Prepare() {
    if (prepared_) return;
    prepared_ = true;
    CidList wanted;
    Internal::NonAsciiCodepoints(text_, wanted);
    const auto drop = [&wanted](const TtfFont& font) {
        const size_t before = wanted.size();
        wanted.erase(std::remove_if(wanted.begin(), wanted.end(), [&font](uint16_t cp) { return font.HasGlyph(cp); }), wanted.end());
        return wanted.size() != before;
    };
    drop(*Font(kRegular));
    uint8_t next = kSpare;
    if (script_) drop(*Font(next++));
    const auto take = [&](const TtfFont* font) {
        if (font == nullptr || font == Font(kRegular) || !drop(*font)) return false;
        fonts_[next].font = std::shared_ptr<const TtfFont>(std::shared_ptr<const TtfFont>(), font);
        fonts_[next].cids.reset(new UsedCidSet());
        if (right_ != nullptr) Copy(next);
        next++;
        return true;
    };
    if (!wanted.empty()) take(GetCachedFont());
    while (!wanted.empty() && next < kAstral && take(ChooseFallbackFont(*Font(kRegular), wanted).font)) {}

    for (size_t at = 0; at < text_.size(); at++) {
        if ((unsigned char)text_[at] < 0xF0) continue;
        uint32_t cp = 0;
        size_t length = 0;
        if (RayoMd::Text::DecodeUtf8(text_, at, cp, length) && cp > 0xffff) astral_.push_back(cp);
    }
    std::sort(astral_.begin(), astral_.end());
    astral_.erase(std::unique(astral_.begin(), astral_.end()), astral_.end());
    astral_.resize(std::min<size_t>(astral_.size(), 0xF8FF - kPrivate));
    size_t most = 0;
    const size_t names = std::size(kAstralFontNames);
    for (size_t index = 0; index < names + kFallbackFontCount && most < astral_.size(); index++) {
        std::unique_ptr<TtfFont> font(new TtfFont());
#ifdef _WIN32
        wchar_t windows[MAX_PATH] = {};
        const bool loaded = index < names ? GetWindowsDirectoryW(windows, MAX_PATH) != 0 &&
            font->TryLoad(std::wstring(windows) + L"\\Fonts\\" + Utf8ToWide(kAstralFontNames[index])) : LoadFallbackFont(index - names, *font);
#else
        const bool loaded = index < names ? font->TryLoad(std::string(kAstralFontNames[index])) : LoadFallbackFont(index - names, *font);
#endif
        if (!loaded) continue;
        const size_t found = font->MapPrivate(astral_, kPrivate);
        if (found <= most) continue;
        most = found;
        fonts_[kAstral].font = std::move(font);
    }
    if (most != 0) fonts_[kAstral].cids.reset(new UsedCidSet());
}

RAYOMD_COLD DeckFonts::Choice DeckFonts::Other(const Choice& own, unsigned face, uint32_t& cp) {
    Prepare();
    const bool bold = (face & 5) == 1;
    if (cp > 0xffff) {
        const auto known = std::lower_bound(astral_.begin(), astral_.end(), cp);
        if (known == astral_.end() || *known != cp || Font(kAstral) == nullptr) return own;
        const uint16_t code = (uint16_t)(kPrivate + (known - astral_.begin()));
        if (!Font(kAstral)->HasGlyph(code)) return own;
        cp = code;
        return { kAstral, bold, false };
    }
    // A bold or italic face may lack what the regular one has; code looks like code as long as any other has it.
    if (own.font != kMono && Font(kRegular)->HasGlyph(cp)) return { kRegular, bold, (face & 2) != 0 };
    for (uint8_t number = kSpare; number < kAstral; number++) {
        if (Font(number) != nullptr && Font(number)->HasGlyph(cp)) return { number, bold, false };
    }
    if (Font(kRegular)->HasGlyph(cp)) return { kRegular, false, false };
    return own;
}

// Whether `text` has "svg" in any ASCII case: memchr finds each 'v' and 'V'.
static bool ContainsSvgNoCase(std::string_view text) {
    for (const char v : { 'v', 'V' }) {
        for (size_t at = text.find(v, 1); at != std::string_view::npos && at + 1 < text.size(); at = text.find(v, at + 1)) {
            if ((text[at - 1] | 0x20) == 's' && (text[at + 1] | 0x20) == 'g') return true;
        }
    }
    return false;
}

// Whether a document may be drawn in a fallback font guessed before its layout (GuessFallbackFont):
// not when what layout adds besides the text could differ between two fonts: a theme's bands and
// cover, page numbers in the document's font, or images from URLs, which may be SVG.
static bool FallbackGuessAllowed(const PdfOptions& options) {
    return !Internal::HasThemeBands(options.theme) && !options.theme.cover &&
        !((options.pdfa || options.pdfua) && options.pageNumbers) && !options.enableUrlImages;
}

// The fallback font for a document whose text has characters the primary font lacks, chosen from
// the characters of its source (with the notes it embeds), so that it is laid out in that font at
// once; null when the source has a formula or names an SVG, which draw text in the document's
// font, or when the choice could depend on what layout adds (FallbackChoice::stable). The build
// checks the guess (NeedsRebuild).
RAYOMD_COLD static const TtfFont* GuessFallbackFont(const TtfFont& primary, std::string_view markdown) {
    if (const Internal::EmbedSet* embeds = Internal::CurrentEmbeds()) markdown = embeds->all;
    if (markdown.find('$') != std::string_view::npos || markdown.find("\\(") != std::string_view::npos ||
        markdown.find("\\[") != std::string_view::npos || markdown.find("math") != std::string_view::npos ||
        ContainsSvgNoCase(markdown)) {
        return nullptr;
    }
    CidList scan;
    Internal::NonAsciiCodepoints(markdown, scan);
    const FallbackChoice choice = ChooseFallbackFont(primary, scan);
    return choice.stable ? choice.font : nullptr;
}

// A build in the system's font, or in a guessed fallback font (GuessFallbackFont), that may have
// to be made again: `redraw` in another font, or with `unstable`, from the start as without a guess.
// With `stopEarly` a build in the primary font probes for a guess (Renderer::ProbeFallback); when
// it finds `guess`, the build stops there.
struct FallbackCheck {
    const TtfFont* primary;
    const TtfFont* redraw = nullptr;
    bool rebuild = false;
    bool unstable = false;
    bool stopEarly = false;
    const TtfFont* guess = nullptr;
};

// After laying out in `font` the characters `used`: whether the document is to be built again
// (`check` says how). Drawn in the primary font, it is when a fallback font has more of them.
// Drawn in a guessed font, the guess stands when the primary font's choice for these characters is
// that font and would be for the characters the primary font's layout paints, which differ in
// kLayoutChars only, as long as both fonts show a missing character as their '?' and no formula
// or SVG drew text in the document's font.
RAYOMD_COLD static bool NeedsRebuild(FallbackCheck& check, const TtfFont& font, const CidList& used, bool formulas, bool svg) {
    if (&font == check.primary) {
        check.redraw = ChooseFallbackFont(font, used).font;
        check.rebuild = check.redraw != nullptr;
        return check.rebuild;
    }
    const FallbackChoice choice = ChooseFallbackFont(*check.primary, used);
    if (!choice.stable || !font.HasGlyph('?') || !check.primary->HasGlyph('?') || formulas || svg) {
        check.unstable = check.rebuild = true;
        return true;
    }
    if (choice.font != &font) {
        check.redraw = choice.font ? choice.font : check.primary;
        check.rebuild = true;
        return true;
    }
    return false;
}

// PDF/UA: the streams a page draws besides its own are decoration, artifacts: a theme's header and
// footer, and the page numbers, as pagination, and a cover page and the table of contents' dots
// and numbers.
RAYOMD_COLD static void MarkArtifacts(std::vector<std::string>& bands, std::string& cover, std::vector<std::string>& overlays) {
    for (std::string& band : bands) band = "/Artifact << /Type /Pagination >> BDC\n" + band + "\nEMC\n";
    if (!cover.empty()) cover = "/Artifact BMC\n" + cover + "\nEMC\n";
    for (std::string& overlay : overlays) {
        if (!overlay.empty()) overlay = "/Artifact BMC\n" + overlay + "\nEMC\n";
    }
}

// PDF/UA: a page's key in the ParentTree, and its annotations in the order of its structure.
RAYOMD_COLD static void AppendTaggedPage(std::string& page, size_t pageIndex) {
    page += " /StructParents ";
    AppendSize(page, pageIndex);
    page += " /Tabs /S";
}

// PDF/UA: the formulas' MathML, for each a file specification and then its stream. With `names`, their entries in
// the catalog's name tree of files, which PDF/A-4f asks for.
RAYOMD_COLD static void AddFormulaFiles(PdfObjects& pdf, Internal::StructTree& tags, bool compress, std::string* names) {
    const Internal::FormulaTexts& formulas = tags.WriteFormulaFiles(pdf.Count() + 1);
    std::string dictionary, packed;
    for (size_t file = 0; file < formulas.FileCount(); file++) {
        const int id = pdf.AddView(formulas.Specification(file));
        const std::string_view mathml = formulas.MathMl(file);
        dictionary = "/Type /EmbeddedFile /Subtype /application#2Fmathml+xml /Params << /Size ";
        AppendSize(dictionary, mathml.size());
        AppendLit(dictionary, " >>");
        if (compress && CompressPayload(mathml, packed)) {
            AppendLit(dictionary, " /Filter /FlateDecode");
            pdf.AddStream(dictionary, packed);
        } else {
            pdf.AddStreamView(dictionary, mathml);
        }
        if (names == nullptr) continue;
        // By object, in as many digits each: a name tree is in the order of its names.
        const std::string number = std::to_string(id);
        AppendLit(*names, " (formula");
        names->append(10 - number.size(), '0');
        *names += number;
        AppendLit(*names, ") ");
        *names += number;
        AppendLit(*names, " 0 R");
    }
}

// PDF/UA: the structure tree's objects, numbered one after another from its root, which it
// returns; they view the tree's buffer, which outlives BuildInto.
RAYOMD_COLD static int AddStructTree(PdfObjects& pdf, Internal::StructTree& tags, const std::vector<int>& pageIds) {
    const int root = pdf.Reserve();
    const size_t count = tags.ObjectCount();
    for (size_t index = 1; index < count; index++) pdf.Reserve();
    tags.Write(root, pageIds);
    for (size_t index = 0; index < count; index++) pdf.SetView(root + (int)index, tags.Object(index));
    return root;
}

// PDF/UA: whether a document's words are English, as they are when it names no language.
RAYOMD_COLD static bool SpeaksEnglish(const DocumentMetadata& metadata) {
    const std::string& lang = metadata.lang;
    return lang.empty() || ((lang.size() == 2 || (lang.size() > 2 && lang[2] == '-')) && (lang[0] | 0x20) == 'e' &&
        (lang[1] | 0x20) == 'n');
}

// PDF/UA: a language and a title every tagged document has; English when the front matter names
// no language, and without a title or heading, the name of the file.
RAYOMD_COLD static void TaggedDocumentDefaults(DocumentMetadata& metadata, const std::vector<HeadingMark>& headings,
    const std::string& sourcePath) {
    if (metadata.lang.empty()) metadata.lang = "en";
    if (!metadata.title.empty() || !headings.empty()) return;
    const RayoMd::File::Path source = PathFromUtf8(sourcePath);
    metadata.title = PathToUtf8(RayoMd::File::Path(RayoMd::File::StemOf(RayoMd::File::PathView(source))));
    if (metadata.title.empty()) metadata.title = "Document";
}

// A theme's own bold, italic and bold italic faces (PdfTheme::fontBoldPath ...), each optional.
struct ThemeFaces {
    const TtfFont* bold = nullptr;
    const TtfFont* italic = nullptr;
    const TtfFont* boldItalic = nullptr;
};

// The object ids of a text font (SetTextFontObjects) and what has to outlive BuildInto: the
// cached objects it references, a subset's plan that BuildInto writes, compressed CMaps.
struct TextFontIds {
    int file = 0;
    int cidMap = 0;
    int toUnicode = 0;
    int descriptor = 0;
    int cidFont = 0;
    int type0 = 0;
};
struct TextFontObjects {
    SubsetFontPlan plan;
    const SubsetFontWriter writer{ plan };
    std::shared_ptr<const std::string> file;
    std::shared_ptr<const std::string> cidMap;
    std::shared_ptr<const std::string> toUnicode;
    std::string cidMapFlate;
    std::string toUnicodeFlate;
};

// `cmap` (MakeToUnicodeCMap) with the characters beyond the BMP `astral` for the codes that stand for them
// (DeckFonts::kPrivate), as pairs of surrogates.
RAYOMD_COLD static std::shared_ptr<const std::string> AstralCMap(const std::string& cmap, const std::vector<uint32_t>& astral) {
    auto mapped = std::make_shared<std::string>(cmap);
    for (size_t index = 0; index < astral.size(); index++) {
        std::string from = "> <";
        AppendHex4(from, (uint16_t)(DeckFonts::kPrivate + index));
        const size_t at = mapped->find(from);
        if (at == std::string::npos) continue;
        std::string to;
        AppendHex4(to, (uint16_t)(0xD800 + ((astral[index] - 0x10000) >> 10)));
        AppendHex4(to, (uint16_t)(0xDC00 + ((astral[index] - 0x10000) & 0x3ff)));
        mapped->replace(at + 3, 4, to);
    }
    return mapped;
}

// The objects of a text font showing `used`: its program (a TrueType subset, FontFile2, or a
// CID-keyed CFF whose CIDs are those of the page content, FontFile3, with no CIDToGIDMap then:
// that object is null), the CIDToGIDMap, the ToUnicode CMap, the FontDescriptor with `flags`,
// `italicAngle` and `stemV`, the CIDFont and the Type0 font, under `ids`.
static void SetTextFontObjects(PdfObjects& pdf, const TtfFont& font, const CidList& used, bool compress,
    const TextFontIds& ids, int flags, int italicAngle, int stemV, TextFontObjects& keep,
    const std::vector<uint32_t>* astral = nullptr) {
    std::string cidKey = MakeCidKey(font, used);
    const std::string fontName = SubsetFontName(font, used);
    const bool cff = font.cff != nullptr;
    SubsetGlyphList subsetGlyphs(font, used);
    keep.cidMap = cff ? nullptr : MakeCidToGidMap(font, used, subsetGlyphs, cidKey);
    keep.toUnicode = MakeToUnicodeCMap(font, used, cidKey);
    if (astral != nullptr) keep.toUnicode = AstralCMap(*keep.toUnicode, *astral);

    // The cached font objects are referenced, not copied: the shared pointers keep them alive
    // until BuildInto. A subset not cached is written by BuildInto from its plan.
    keep.file = cff ? CachedCffFontFileObject(font, used, cidKey, compress)
        : CachedFontFileObject(font, subsetGlyphs, cidKey, compress, keep.plan);
    if (keep.file) pdf.SetView(ids.file, *keep.file);
    else pdf.SetStreamWriter(ids.file, FontFileHeader(keep.plan.size), keep.plan.size, keep.writer);
    if (cff) pdf.Set(ids.cidMap, std::string("null"));
    else SetPayloadStream(pdf, ids.cidMap, *keep.cidMap, compress, keep.cidMapFlate);
    SetPayloadStream(pdf, ids.toUnicode, *keep.toUnicode, compress, keep.toUnicodeFlate);

    std::string desc;
    desc.reserve(288);
    AppendLit(desc, "<< /Type /FontDescriptor /FontName /");
    desc += fontName;
    AppendLit(desc, " /Flags ");
    AppendInt(desc, flags);
    AppendLit(desc, " /FontBBox [");
    AppendInt(desc, font.Metric(font.xMin));
    AppendLit(desc, " ");
    AppendInt(desc, font.Metric(font.yMin));
    AppendLit(desc, " ");
    AppendInt(desc, font.Metric(font.xMax));
    AppendLit(desc, " ");
    AppendInt(desc, font.Metric(font.yMax));
    AppendLit(desc, "] /ItalicAngle ");
    AppendInt(desc, italicAngle);
    AppendLit(desc, " /Ascent ");
    AppendInt(desc, font.Metric(font.ascent));
    AppendLit(desc, " /Descent ");
    AppendInt(desc, font.Metric(font.descent));
    AppendLit(desc, " /CapHeight ");
    AppendInt(desc, (int)(font.Metric(font.ascent) * 0.72));
    AppendLit(desc, " /StemV ");
    AppendInt(desc, stemV);
    AppendLit(desc, cff ? " /FontFile3 " : " /FontFile2 ");
    AppendInt(desc, ids.file);
    AppendLit(desc, " 0 R >>");
    pdf.Set(ids.descriptor, std::move(desc));

    std::string cidFont;
    cidFont.reserve(320);
    AppendLit(cidFont, cff ? "<< /Type /Font /Subtype /CIDFontType0 /BaseFont /" : "<< /Type /Font /Subtype /CIDFontType2 /BaseFont /");
    cidFont += fontName;
    AppendLit(cidFont, " /CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >>"
        " /FontDescriptor ");
    AppendInt(cidFont, ids.descriptor);
    if (!cff) {
        AppendLit(cidFont, " 0 R /CIDToGIDMap ");
        AppendInt(cidFont, ids.cidMap);
    }
    AppendLit(cidFont, " 0 R /DW 500 /W ");
    cidFont += *MakeWidths(font, used, cidKey);
    AppendLit(cidFont, " >>");
    pdf.Set(ids.cidFont, std::move(cidFont));

    std::string type0;
    type0.reserve(224);
    AppendLit(type0, "<< /Type /Font /Subtype /Type0 /BaseFont /");
    type0 += fontName;
    AppendLit(type0, " /Encoding /Identity-H /DescendantFonts [");
    AppendInt(type0, ids.cidFont);
    AppendLit(type0, " 0 R] /ToUnicode ");
    AppendInt(type0, ids.toUnicode);
    AppendLit(type0, " 0 R >>");
    pdf.Set(ids.type0, std::move(type0));
}

// A theme face's FontDescriptor entries: nonsymbolic, italic (64) when its post table gives an
// italic angle, and that angle; a bold stem from weight class 600 (OS/2).
RAYOMD_COLD static void ThemeFaceStyle(const TtfFont& face, int& flags, int& italicAngle, int& stemV) {
    italicAngle = 0;
    auto post = face.tables.find("post");
    if (post != face.tables.end() && post->second.length >= 8) {
        const int32_t fixed = (int32_t)ReadU32(face.bytes, post->second.offset + 4);
        italicAngle = (int)RayoMd::ExactMath::LRound(fixed / 65536.0);
    }
    flags = 32 | (italicAngle != 0 ? 64 : 0);
    auto os2 = face.tables.find("OS/2");
    const bool bold = os2 != face.tables.end() && os2->second.length >= 6 && ReadU16(face.bytes, os2->second.offset + 4) >= 600;
    stemV = bold ? 140 : 80;
}

// What a deck's other fonts than the regular one take in a PDF: their Type0 fonts' ids, those of the others with
// their names among a form's fonts, and what has to outlive BuildInto.
struct DeckFontObjects {
    int type0[DeckFonts::kCount] = {};
    std::string names;
    std::unique_ptr<TextFontObjects> objects[DeckFonts::kCount];
};

RAYOMD_COLD static void AttachDeckFonts(DeckFonts& fonts, const TtfFont& font, UsedCidSet& cids, ImageRegistry& images) {
    fonts.Attach(font, cids);
    const bool bold = fonts.Choose(1).font == DeckFonts::kBold;
    images.SetFont(&font, &cids, bold ? fonts.Font(DeckFonts::kBold) : nullptr, bold ? &fonts.Cids(DeckFonts::kBold) : nullptr);
    images.SetDeckFonts(&fonts);
}

// The deck's theme text (its cover) in its regular and bold fonts.
RAYOMD_COLD static UnicodeThemeText DeckThemeText(DeckFonts& fonts) {
    const TtfFont* const bold = fonts.Font(DeckFonts::kBold);
    return UnicodeThemeText(*fonts.Font(DeckFonts::kRegular), fonts.Cids(DeckFonts::kRegular), bold, bold != nullptr ? &fonts.Cids(DeckFonts::kBold) : nullptr,
        nullptr, fonts.Right() ? &fonts : nullptr);
}

// Ids for the fonts that have shown text, and for those a cover will be in, the bold one and with text from the right any;
// the bold one's, or 0.
RAYOMD_COLD static int ReserveDeckFonts(PdfObjects& pdf, const DeckFonts& fonts, bool cover, DeckFontObjects& ids) {
    for (uint8_t number = 1; number < DeckFonts::kCount; number++) {
        const bool covers = cover && (number == DeckFonts::kBold || fonts.Right()) && fonts.Loaded(number);
        if (!fonts.Used(number) && !covers) continue;
        ids.type0[number] = pdf.Reserve();
        if (number == DeckFonts::kBold) continue;
        ids.names += " /F";
        ids.names += (char)('1' + number);
        ids.names += ' ';
        AppendInt(ids.names, ids.type0[number]);
        ids.names += " 0 R";
    }
    return ids.type0[DeckFonts::kBold];
}

// Those fonts' objects, and their names among a page's `resources`.
RAYOMD_COLD static void AddDeckFonts(PdfObjects& pdf, const DeckFonts& fonts, bool compress, DeckFontObjects& ids, std::string& resources) {
    for (uint8_t number = 1; number < DeckFonts::kCount; number++) {
        if (ids.type0[number] == 0) continue;
        UsedCidSet& cids = fonts.Cids(number);
        if (cids.Values().empty()) cids.Add(0x20);
        int flags = 32, italicAngle = 0, stemV = 80;
        ThemeFaceStyle(*fonts.Font(number), flags, italicAngle, stemV);
        if (number == DeckFonts::kMono) flags |= 1;
        TextFontIds own;
        own.file = pdf.Reserve();
        own.cidMap = pdf.Reserve();
        own.toUnicode = pdf.Reserve();
        own.descriptor = pdf.Reserve();
        own.cidFont = pdf.Reserve();
        own.type0 = ids.type0[number];
        ids.objects[number] = std::make_unique<TextFontObjects>();
        SetTextFontObjects(pdf, *fonts.Font(number), cids.Values(), compress, own, flags, italicAngle, stemV, *ids.objects[number],
            number == DeckFonts::kAstral ? &fonts.Astral() : nullptr);
    }
    if (ids.type0[DeckFonts::kBold] != 0) {
        resources += " /F2 ";
        AppendInt(resources, ids.type0[DeckFonts::kBold]);
        resources += " 0 R";
    }
    resources += ids.names;
}

// ---- Fonts for text from the right (RightLayout) ---------------------------------------------

// How many of `letters` a font lacks.
RAYOMD_COLD static size_t LackedBy(const TtfFont& font, const CidList& letters) {
    return (size_t)std::count_if(letters.begin(), letters.end(), [&font](uint16_t letter) { return !font.HasGlyph(letter); });
}

#ifndef _WIN32
// Fonts by other names and in other places, as a user's own folder, with letters from the right: looked for once in a process,
// when a document has some that none of those has (NextScriptFont).
struct FoundScriptFonts {
    std::vector<std::string> paths;
    std::vector<uint32_t> ends;     // of the letters of each among `letters`, ascending
    CidList letters;
    RAYOMD_COLD FoundScriptFonts() {
        Internal::FontFolders fonts({ "arab", "naskh", "persian", "farsi", "vazir", "urdu", "nastaliq", "amiri", "hebrew", "syriac", "thaana", "nko" });
        const std::unique_ptr<TtfFont> font(new TtfFont());
        const std::string* path = nullptr;
        for (int attempt = 0; attempt < 48 && (path = fonts.Next()) != nullptr; attempt++) {
            const size_t before = letters.size();
            if (!font->TryLoad(*path, true)) continue;
            for (uint32_t c = 0x0590; c <= 0x08FF; c++) {
                if (IsRightLetter((uint16_t)c) && font->HasGlyph(c)) letters.push_back((uint16_t)c);
            }
            if (letters.size() == before) continue;
            paths.push_back(*path);
            ends.push_back((uint32_t)letters.size());
        }
    }
    // The one that lacks fewer than `fewest` of `wanted`, the fewest of them; null for none.
    RAYOMD_COLD const std::string* For(const CidList& wanted, size_t fewest) const {
        const std::string* best = nullptr;
        auto begin = letters.begin();
        for (size_t index = 0; index < paths.size(); index++) {
            const auto end = letters.begin() + ends[index];
            const size_t missing = (size_t)std::count_if(wanted.begin(), wanted.end(), [&](uint16_t letter) { return !std::binary_search(begin, end, letter); });
            begin = end;
            if (missing >= fewest) continue;
            fewest = missing;
            best = &paths[index];
        }
        return best;
    }
};
#endif

// The font for `letters`, which a build lacks `fewest` of in the fonts it has: the first of those with the fewest of all, or null
// where that is no fewer. With `named` the one that RAYOMD_FONT names, where it is no document's font for want of Latin letters
// and has some of these; then RAYOMD_FALLBACK_FONT's before the others.
RAYOMD_COLD static std::shared_ptr<const TtfFont> FindScriptFont(const CidList& letters, size_t fewest, bool named) {
    std::shared_ptr<const TtfFont> best;
    size_t next = 0;
    for (int index = named ? 0 : 1; fewest != 0 || index == 0; index++) {
        std::string path;
        if (index < 2) {
#ifdef _WIN32
            const wchar_t* const variable = _wgetenv(index == 0 ? L"RAYOMD_FONT" : L"RAYOMD_FALLBACK_FONT");
            if (variable != nullptr) path = PathToUtf8(variable);
#else
            const char* const variable = std::getenv(index == 0 ? "RAYOMD_FONT" : "RAYOMD_FALLBACK_FONT");
            if (variable != nullptr) path = variable;
#endif
            if (path.empty()) continue;
        } else {
            path = Internal::NextScriptFont(next);
            if (path.empty()) break;
        }
        std::shared_ptr<const TtfFont> found = ThemeFont(path, true);
        if (found == nullptr) continue;
        const size_t missing = LackedBy(*found, letters);
        if (index == 0) {
            if (!found->HasGlyph('A') && missing < letters.size()) return found;
            continue;
        }
        if (missing >= fewest) continue;
        fewest = missing;
        best = std::move(found);
    }
#ifndef _WIN32
    if (fewest == 0) return best;
    static const FoundScriptFonts others;
    if (const std::string* const path = others.For(letters, fewest)) {
        if (std::shared_ptr<const TtfFont> found = ThemeFont(*path, true)) return found;
    }
#endif
    return best;
}

// What a document with text from the right is laid out with, in `font` and a theme's `faces`, or a deck in its fonts `slides`.
// A theme's font shows all of a document's text; another gets one or two for the letters it lacks, a deck's one, as it has others.
RAYOMD_COLD static std::unique_ptr<RightLayout> MakeRightLayout(const std::string& markdown, const DocumentMetadata& metadata, const TtfFont& font,
    const ThemeFaces* faces, const PdfOptions& options, const DeckFonts* slides) {
    const Internal::EmbedSet* const embeds = Internal::CurrentEmbeds();
    const std::string& source = slides != nullptr ? slides->Text() : embeds != nullptr ? embeds->all : markdown;
    std::unique_ptr<RightLayout> right(new RightLayout(source));
    right->declared = Internal::WayOf(metadata);
    right->text.SetLanguage(metadata.lang);
    const TtfFont* const own[4] = { &font, faces ? faces->bold : nullptr, faces ? faces->italic : nullptr, faces ? faces->boldItalic : nullptr };
    for (uint8_t face = 0; face < 4; face++) {
        if (own[face] == nullptr) continue;
        right->fonts[face].reset(new TtfFont());
        right->fonts[face]->TakeFrom(*own[face], right->text, face);
    }
    if (!options.theme.fontPath.empty() && slides == nullptr) return right;
    CidList letters;
    Internal::NonAsciiCodepoints(source, letters);
    letters.erase(std::remove_if(letters.begin(), letters.end(), [](uint16_t c) { return !IsRightLetter(c); }), letters.end());
    size_t lacked = LackedBy(font, letters);
    for (size_t script = 0; script < (slides != nullptr ? 1 : RightLayout::kScripts); script++) {
        RightLayout::Script& to = right->scripts[script];
        to.original = FindScriptFont(letters, lacked, script == 0 && options.theme.fontPath.empty());
        if (to.original == nullptr) break;
        to.font.reset(new TtfFont());
        to.font->TakeFrom(*to.original, right->text, RightLayout::kScriptFaces[script]);
        to.cids.reset(new UsedCidSet());
        // What is left for the second.
        letters.erase(std::remove_if(letters.begin(), letters.end(), [&](uint16_t c) { return font.HasGlyph(c) || to.original->HasGlyph(c); }),
            letters.end());
        lacked = letters.size();
    }
    return right;
}

// Whether the document runs from the right, as EPUB and HTML find it (export_parse.cpp): by its front matter, else the first
// letter of its blocks.
RAYOMD_COLD static bool DocumentRunsFromRight(Internal::TextWay declared, const std::vector<Block>& blocks, const BookParse* book) {
    if (declared != Internal::TextWay::None) return declared == Internal::TextWay::Right;
    if (book == nullptr) return Internal::WayOf(blocks, false) == Internal::TextWay::Right;
    for (const std::vector<Block>& file : book->files.blocks) {
        const Internal::TextWay way = Internal::WayOf(file, false);
        if (way != Internal::TextWay::None) return way == Internal::TextWay::Right;
    }
    return false;
}

// Of the CIDs `used` those that are characters, and the others the font lacks, which another may have.
RAYOMD_COLD static CidList CharactersOf(const CidList& used, const RightLayout& right) {
    CidList characters(right.text.lacked.begin(), right.text.lacked.end());
    for (const uint16_t cid : used) {
        if (right.text.Find(cid) == nullptr) characters.push_back(cid);
    }
    std::sort(characters.begin(), characters.end());
    characters.erase(std::unique(characters.begin(), characters.end()), characters.end());
    return characters;
}

// Those fonts' ids and what has to outlive BuildInto.
struct ScriptFontObjects {
    int type0[RightLayout::kScripts] = {};
    std::unique_ptr<TextFontObjects> objects[RightLayout::kScripts];
};

RAYOMD_COLD static void AppendScriptName(std::string& names, size_t script, int id) {
    names += ' ';
    names += kFaceFonts[RightLayout::kScriptFaces[script]];
    AppendInt(names, id);
    names += " 0 R";
}

// Ids for them, and their names among those of a form.
RAYOMD_COLD static void ReserveScriptFonts(PdfObjects& pdf, const RightLayout& right, ScriptFontObjects& fonts, std::string& names) {
    for (size_t script = 0; script < RightLayout::kScripts; script++) {
        if (right.scripts[script].cids == nullptr) continue;
        fonts.type0[script] = pdf.Reserve();
        AppendScriptName(names, script, fonts.type0[script]);
    }
}

RAYOMD_COLD static void AddScriptFonts(PdfObjects& pdf, const RightLayout& right, bool compress, ScriptFontObjects& fonts, std::string& resources) {
    for (size_t script = 0; script < RightLayout::kScripts; script++) {
        if (fonts.type0[script] == 0) continue;
        UsedCidSet& cids = *right.scripts[script].cids;
        const bool shown = !cids.Values().empty();
        if (!shown) cids.Add(0x20);
        const TtfFont& font = *right.scripts[script].font;
        int flags = 32, italicAngle = 0, stemV = 80;
        ThemeFaceStyle(font, flags, italicAngle, stemV);
        TextFontIds ids;
        ids.file = pdf.Reserve();
        ids.cidMap = pdf.Reserve();
        ids.toUnicode = pdf.Reserve();
        ids.descriptor = pdf.Reserve();
        ids.cidFont = pdf.Reserve();
        ids.type0 = fonts.type0[script];
        fonts.objects[script] = std::make_unique<TextFontObjects>();
        SetTextFontObjects(pdf, font, cids.Values(), compress, ids, flags, italicAngle, stemV, *fonts.objects[script]);
        if (shown) AppendScriptName(resources, script, ids.type0);
    }
}

// With `check`, a document laid out in a font that is not the one it should be drawn in is not
// built: `check` says what to build instead (NeedsRebuild).
// With `book`, the book's files instead of `markdown`, which then has all of their text. With
// `faces`, a theme's bold and italic faces, which draw the text in their styles.
// With `right` it has text from the right, laid out with that; without, a layout that meets such text stops, and
// `needsRight` asks for one.
static bool LayOutUnicodePdf(const std::string& markdown, const TtfFont& documentFont, const PdfOptions& options,
    std::string& pdfBytes, FallbackCheck* check, size_t& missingCharacters, BuildResult& stats,
    const BookSource* book, const ThemeFaces* faces, const BuildExtras* extras, RightLayout* right, bool& needsRight) {
    const TtfFont& font = right != nullptr ? *right->fonts[0] : documentFont;
#ifdef RAYOMD_BUILD_SESSION
    // A BuildSession's builds parse into its blocks, which its next build's parse reuses.
    std::vector<Block> ownBlocks;
    std::vector<Block>& blocks = Internal::BuildBlocks(ownBlocks, book);
#else
    std::vector<Block> blocks;
#endif
    Internal::Footnotes ownNotes;
    Internal::Deck* const deck = extras != nullptr ? extras->deck : nullptr;
    const Internal::Footnotes& footnotes = deck != nullptr ? *extras->notes : ownNotes;
    std::vector<Internal::ContentsEntry> contents;   // the entries of the table of contents, if any
    std::unique_ptr<BookParse> bookParse;   // a book's files: off the stack, which single documents keep as it was
    {
        RayoMd::Profiling::ScopedPhase profile(RayoMd::Profiling::Phase::Parse);
        if (deck != nullptr) {
            // Parsed (BuildDeck).
        } else if (book == nullptr) {
            blocks = ParseMarkdown(markdown, &ownNotes);
            if (options.pageBreakBeforeLevel > 0) Internal::BreakBeforeHeadings(blocks, options.pageBreakBeforeLevel);
            Internal::CrossReference(blocks, ownNotes, markdown, true, options);
#ifdef RAYOMD_BUILD_SESSION
            // A session's parse it keeps for the next build holds no marker: nothing to place.
            if (options.toc || !Internal::SessionParseUnmarked())
#endif
            contents = Internal::PlaceContents(blocks, options.toc, options.tocDepth);
        } else {
            bookParse = std::make_unique<BookParse>();
            contents = ParseBook(*book, options, *bookParse, false);
        }
    }
    if (BuildCancelled()) return CancelBuild();
    std::vector<Internal::HeadingNumber> numbers;   // --number-headings
    if (options.numberHeadings > 0) numbers = NumberDocument(options, blocks, book, bookParse.get(), contents);

    PdfObjects pdf;
    // A session's build replays page content page by page, each after its gap (build_session.cpp).
    if (!options.blackText && !options.compress) pdf.LeaveGaps();

    int fontFileId = pdf.Reserve();
    int cidMapId = pdf.Reserve();
    int toUnicodeId = pdf.Reserve();
    int descriptorId = pdf.Reserve();
    int cidFontId = pdf.Reserve();
    int type0FontId = pdf.Reserve();
    int pagesId = pdf.Reserve();

    ImageRegistry imageRegistry(options, RasterBytes(extras));
    PrepareOutput(pdfBytes, markdown.size() * 8 + 256 * 1024);
    const ThemePalette palette(options.theme);
    Renderer renderer(pdfBytes, font, type0FontId, options.style, options.margin, options.pageSize, &imageRegistry, palette);
    // PDF/UA: the structure tree that the pages' marked content goes into; off the stack, which
    // untagged documents keep as it was.
    std::unique_ptr<Internal::StructTree> tags;
    if (options.pdfua) {
        tags = std::make_unique<Internal::StructTree>(pdfBytes);
        if (options.pdfua2) tags->SetPart2();
        tags->SetEnglish(SpeaksEnglish(book == nullptr ? FrontMatterMetadata(markdown) : BookMetadata(*book->book)));
        renderer.SetTags(tags.get());
    }
    // A theme's bold and italic faces, which the renderer draws those styles in and the SVG text its bold.
    const TtfFont* faceFonts[4] = { &font, faces ? faces->bold : nullptr, faces ? faces->italic : nullptr,
        faces ? faces->boldItalic : nullptr };
    if (right != nullptr) {
        for (int face = 1; face < 4; face++) faceFonts[face] = right->fonts[face].get();
        right->fromRight = DocumentRunsFromRight(right->declared, deck != nullptr ? *extras->blocks : blocks, bookParse.get());
        renderer.SetRight(*right);
        imageRegistry.SetRight(right);
        if (tags && right->fromRight) tags->SetWritingMode(0, true);
    }
    if (faces != nullptr) renderer.SetFaces(faceFonts[1], faceFonts[2], faceFonts[3]);
    imageRegistry.SetFont(&font, &renderer.Cids(), faceFonts[1], faceFonts[1] ? renderer.FaceCidSet(1) : nullptr);
    DeckFonts* const deckFonts = extras != nullptr ? extras->fonts : nullptr;
    if (deckFonts != nullptr) AttachDeckFonts(*deckFonts, font, renderer.Cids(), imageRegistry);
    if (!options.highlightCode) renderer.DisableHighlighting();
    if (!contents.empty()) renderer.SetContents(&contents);
    if (!numbers.empty()) renderer.SetNumbers(&numbers);
    if (options.sourceMap != nullptr) {
        options.sourceMap->clear();
        renderer.SetSourceMap(options.sourceMap);
    }
    if (check != nullptr && check->stopEarly && right == nullptr) renderer.ProbeFallback(markdown);
    // A build of a BuildSession lays its blocks out one at a time and takes those it can from the last;
    // a tagged one is laid out whole, as the tape does not hold the structure tree.
    Internal::LayoutSession* session = book == nullptr ? Internal::CurrentLayoutSession() : nullptr;
    if (session != nullptr && (tags || right != nullptr)) {
        session->Forget();
        session = nullptr;
    }
    {
        RayoMd::Profiling::ScopedPhase profile(RayoMd::Profiling::Phase::Render);
        const bool notesAtFoot = options.footnotes == FootnotePlacement::Page;
        if (book == nullptr) imageRegistry.FitPhotosAhead(deck != nullptr ? *extras->blocks : blocks);
        if (book != nullptr) RenderBook(renderer, imageRegistry, *book, *bookParse, !book->title.empty() && !options.theme.cover, notesAtFoot);
        else if (session != nullptr) session->calls.render[1](&renderer, blocks, footnotes, contents, numbers, notesAtFoot, *session, 2);
        else if (deck != nullptr) {
            UnicodeSlideFonts fonts(*deckFonts, renderer.MathFallback(), right);
            DeckLayout<Renderer>::Render(renderer, *extras, fonts);
        }
        else if (footnotes.notes.empty()) renderer.Render(blocks);
        else RenderWithFootnotes(renderer, blocks, footnotes, notesAtFoot);
    }
    if (BuildCancelled()) return CancelBuild();
    if (NeedsRight(renderer, extras)) return needsRight = true;
    if (t_emoji != nullptr) NoteEmojiText(renderer, pdfBytes);
    // Laid out to find a fallback font to draw the document in: it was found.
    if (renderer.Guess() != nullptr) {
        check->guess = renderer.Guess();
        return true;
    }
    if (extras != nullptr && (extras->geometry != nullptr || extras->pages != nullptr)) {
        const bool finished = FinishWithoutPdf(renderer, LaidOut{ options, *extras, markdown, book, !footnotes.notes.empty() || (bookParse && bookParse->files.notes),
            contents, palette, imageRegistry, deckFonts != nullptr ? DeckThemeText(*deckFonts)
                : UnicodeThemeText(font, renderer.Cids(), faceFonts[1], faceFonts[1] ? renderer.FaceCidSet(1) : nullptr, right),
            false, faceFonts, pdfBytes, stats, &documentFont, right }, check, &missingCharacters);
        needsRight = NeedsRight(renderer, extras);
        return finished;
    }
    if (session != nullptr) session->calls.endLayout[1](&renderer, *session, options.sourceMap);
#ifdef RAYOMD_BUILD_SESSION
    // A session's build takes what it can of the last build's assembly (AssemblyTape).
    SessionAssembly assembly(session, false, options.pdfa);
    SessionAnnotations sessionLinks{ assembly };
#endif
    if (tags) tags->Finish();
    // The headings without their footnote references, for anchors, bookmarks and titles.
    std::vector<HeadingMark> titledHeadings;
    std::vector<std::string> headingTitles;
    const std::vector<HeadingMark>& headings = footnotes.notes.empty() && (bookParse == nullptr || !bookParse->files.notes)
        ? renderer.Headings()
        : TitledHeadings(renderer.Headings(), titledHeadings, headingTitles);
    RayoMd::Profiling::ScopedPhase assemblyProfile(RayoMd::Profiling::Phase::Assembly);
    const Internal::ThemeLogoImage logo = ThemeLogo(imageRegistry);
    // A Type0 font for each face of a theme, /F2, /F4 and /F5, before the SVG forms that name its bold one.
    int faceType0[4] = { type0FontId, 0, 0, 0 };
    for (int face = 1; face < 4; face++) {
        if (faceFonts[face] != nullptr) faceType0[face] = pdf.Reserve();
    }
    DeckFontObjects deckObjects;
    if (deckFonts != nullptr) faceType0[1] = ReserveDeckFonts(pdf, *deckFonts, options.theme.cover, deckObjects);
    ScriptFontObjects scriptObjects;
    if (right != nullptr) ReserveScriptFonts(pdf, *right, scriptObjects, deckObjects.names);
    std::vector<int> imageObjectIds = AddImageObjects(pdf, imageRegistry.Images(), type0FontId, faceType0[1], options.compress, deckObjects.names);
    // The table of contents' page numbers, before the font subset is made, which then has their glyphs.
    std::vector<size_t> contentsTargets;   // the heading of each entry of the table of contents
    std::vector<std::string> contentsOverlays = ContentsOverlays(renderer, contents, contentsTargets);
    HeadingTargets headingTargets(headings, false, renderer.PageHeight(), renderer.Notes(), &renderer.Ids());
    if (!contents.empty()) headingTargets.SetContents(&contentsTargets);
    std::vector<InternalLink> internalLinks;
    std::vector<std::vector<int>> annotationIds = book != nullptr
        ? AddBookLinkAnnotations(pdf, renderer.PageLinks(), false, headings, renderer.Ids(), *book->book, *bookParse,
            renderer.PageHeight(), contents.empty() ? nullptr : &contentsTargets, internalLinks, options.pdfa, tags.get())
        : tags ? AddLinkAnnotationObjects<HeadingTargets, true>(pdf, renderer.PageLinks(), false, headingTargets, internalLinks,
            options.pdfa, tags.get())
#ifdef RAYOMD_BUILD_SESSION
        : AddLinkAnnotationObjects(pdf, renderer.PageLinks(), false, headingTargets, internalLinks, options.pdfa, nullptr,
            assembly.next != nullptr ? &sessionLinks : nullptr);
#else
        : AddLinkAnnotationObjects(pdf, renderer.PageLinks(), false, headingTargets, internalLinks, options.pdfa);
#endif
    std::vector<int> mathFontIds;
    std::vector<std::shared_ptr<const MathFaceObjects>> mathFaceKeep;
    if (renderer.MathUsed()) mathFontIds = AddMathFontObjects(pdf, renderer.MathGlyphs(), options.compress, mathFaceKeep);

    // A theme's header and footer, one stream per page, PDF/A's and PDF/UA's page numbers, and a
    // theme's cover page, before the font subset is made, which then has their glyphs.
    DocumentMetadata metadata = deck != nullptr ? deck->meta : book == nullptr ? FrontMatterMetadata(markdown) : BookMetadata(*book->book);
    const double* const bottoms = renderer.PageBottoms();   // long pages' boxes, or nullptr
    std::vector<std::string> bands;
    std::string cover;
    if (Internal::HasThemeBands(options.theme) || options.theme.cover || ((options.pdfa || options.pdfua) && options.pageNumbers)) {
        LayOutTheme(options, deckFonts != nullptr ? DeckThemeText(*deckFonts)
            : UnicodeThemeText(font, renderer.Cids(), faceFonts[1], faceFonts[1] ? renderer.FaceCidSet(1) : nullptr, right), metadata, headings, false,
            renderer.PageStarts().size(), { renderer.PageWidth(), renderer.PageHeight(), renderer.Margin(), bottoms },
            renderer.FitHeight(), logo, palette, bands, cover);
    }
    if (NeedsRight(renderer, extras)) return needsRight = true;    // in a theme's header, footer or cover
    if (tags) MarkArtifacts(bands, cover, contentsOverlays);
    const CidList& used = renderer.UsedCids();
    if (check != nullptr && NeedsRebuild(*check, documentFont, right != nullptr ? CharactersOf(used, *right) : used,
            renderer.FormulasLaidOut(), imageRegistry.SvgAttempted())) {
        return true;
    }
    missingCharacters = deckFonts != nullptr ? deckFonts->Missing() : renderer.MissingCharacters();
    TextFontObjects fontObjects;
    SetTextFontObjects(pdf, font, used, options.compress,
        { fontFileId, cidMapId, toUnicodeId, descriptorId, cidFontId, type0FontId }, 32, 0, 80, fontObjects);
    // A theme's faces, each with objects of its own; one that drew nothing still gets a subset
    // (of the space) for its reserved font, and stays out of the pages' resources.
    std::unique_ptr<TextFontObjects> faceObjects[4];
    bool faceShown[4] = { true, false, false, false };
    for (int face = 1; face < 4; face++) {
        if (faceFonts[face] == nullptr) continue;
        UsedCidSet& faceCids = *renderer.FaceCidSet(face);
        faceShown[face] = !faceCids.Values().empty();
        if (!faceShown[face]) faceCids.Add(0x20);
        int flags = 32, italicAngle = 0, stemV = 80;
        ThemeFaceStyle(*faceFonts[face], flags, italicAngle, stemV);
        TextFontIds ids;
        ids.file = pdf.Reserve();
        ids.cidMap = pdf.Reserve();
        ids.toUnicode = pdf.Reserve();
        ids.descriptor = pdf.Reserve();
        ids.cidFont = pdf.Reserve();
        ids.type0 = faceType0[face];
        faceObjects[face] = std::make_unique<TextFontObjects>();
        SetTextFontObjects(pdf, *faceFonts[face], faceCids.Values(), options.compress, ids, flags, italicAngle, stemV,
            *faceObjects[face]);
    }
    // " /F2 n 0 R" ... for the faces of a theme that drew something.
    std::string faceResources;
    static constexpr char kFaceResources[4][5] = { " /F1", " /F2", " /F4", " /F5" };
    for (int face = 1; face < 4; face++) {
        if (!faceShown[face]) continue;
        faceResources += kFaceResources[face];
        faceResources += ' ';
        AppendInt(faceResources, faceType0[face]);
        faceResources += " 0 R";
    }

    if (deckFonts != nullptr) AddDeckFonts(pdf, *deckFonts, options.compress, deckObjects, faceResources);
    if (right != nullptr) AddScriptFonts(pdf, *right, options.compress, scriptObjects, faceResources);

    // Helvetica for the page numbers; a theme's header and footer, and PDF/A's numbers, use the document's font.
    const int numberFontId = options.pageNumbers && bands.empty()
        ? pdf.Add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>") : 0;
    std::vector<bool> flatePages;   // --compress: the pages whose content stream is compressed
    if (options.blackText) Internal::PrintColors(pdfBytes, renderer.PageStarts(), bands, cover, contentsOverlays);
    if (options.compress) CompressPageContents(pdfBytes, renderer.PageStarts(), flatePages);
    std::vector<int> pageIds;
    // The formula fonts and images every page names, written once and not per page (the GUI's
    // preview of 700 copies of tester.md has 4,200 pages; empty strings without formulas or images).
    std::string pageMathFonts, pageImages;
    AppendMathFontResources(pageMathFonts, mathFontIds);
    if (t_emoji != nullptr) AddEmojiFonts(pdf, *t_emoji, pageMathFonts);
    AppendXObjectResources(pageImages, imageObjectIds);
    const Internal::PageNumberObjects* const numberObjects = options.pageNumbers && bands.empty()
        ? &Internal::WritePageNumbers(renderer.PageStarts().size(), renderer.Margin(), renderer.PageWidth(), "FN", bottoms,
            options.blackText)
        : nullptr;
    const std::vector<size_t>& pageStarts = renderer.PageStarts();
    for (size_t pageIndex = 0; pageIndex < pageStarts.size(); pageIndex++) {
        const size_t pageEnd = pageIndex + 1 < pageStarts.size() ? pageStarts[pageIndex + 1] - PageGapBefore(pageIndex + 1)
            : pdfBytes.size();
        int contentId = pdf.AddStreamInPlace(!flatePages.empty() && flatePages[pageIndex] ? "/Filter /FlateDecode" : "",
            pageStarts[pageIndex], pageEnd - pageStarts[pageIndex]);
        const int numberId = !bands.empty() ? pdf.AddStreamView("", bands[pageIndex])
            : numberObjects != nullptr ? pdf.AddView(numberObjects->Object(pageIndex))
            : 0;
        const int contentsId = pageIndex < contentsOverlays.size() && !contentsOverlays[pageIndex].empty()
            ? pdf.AddStream("", contentsOverlays[pageIndex]) : 0;
#ifdef RAYOMD_BUILD_SESSION
        if (assembly.next != nullptr && pageIndex > 0 && bottoms == nullptr && !assembly.next->pagePrefix.empty()) {
            pageIds.push_back(AddSessionPage(*assembly.next, pdf, contentId, numberId, contentsId,
                pageIndex < annotationIds.size() ? &annotationIds[pageIndex] : nullptr));
            continue;
        }
#endif
        std::string page;
        page.reserve(160 + pageMathFonts.size() + pageImages.size());
        AppendLit(page, "<< /Type /Page /Parent ");
        AppendInt(page, pagesId);
        if (bottoms == nullptr) {
            AppendLit(page, " 0 R /MediaBox [0 0 ");
            AppendF(page, renderer.PageWidth());
            AppendLit(page, " ");
            AppendF(page, renderer.PageHeight());
        } else {
            Internal::AppendLongMediaBox(page, renderer.PageWidth(), bottoms[pageIndex]);
        }
        AppendLit(page, "] /Resources << /Font << /F1 ");
        AppendInt(page, type0FontId);
        AppendLit(page, " 0 R");
        page += faceResources;
        if (numberFontId != 0) {
            AppendLit(page, " /FN ");
            AppendInt(page, numberFontId);
            AppendLit(page, " 0 R");
        }
        page += pageMathFonts;
        AppendLit(page, " >>");
        page += pageImages;
        AppendLit(page, " >>");
        AppendContents(page, contentId, numberId, contentsId);
        if (pageIndex < annotationIds.size()) AppendPageAnnotations(page, annotationIds[pageIndex]);
        if (tags) AppendTaggedPage(page, pageIndex);
        AppendLit(page, " >>");
#ifdef RAYOMD_BUILD_SESSION
        if (assembly.next != nullptr && pageIndex == 0) NotePagePrefix(*assembly.next, page);
#endif
        pageIds.push_back(pdf.Add(std::move(page)));
    }
#ifdef RAYOMD_BUILD_SESSION
    if (assembly.next != nullptr) FinishSessionPages(*assembly.next, pdf);
#endif

    int coverId = 0;
    if (options.theme.cover) {
        std::string fonts = "/F1 ";
        AppendInt(fonts, type0FontId);
        fonts += " 0 R";
        fonts += faceResources;
        coverId = AddCoverPage(pdf, pagesId, renderer.PageWidth(), renderer.FitHeight(), fonts, imageObjectIds, cover);
        if (coverId != 0 && options.sourceMap != nullptr) ShiftSourceMapPages(*options.sourceMap);
    }
    pdf.Set(pagesId, PagesDictionary(pageIds, coverId));
    const bool ua2 = tags != nullptr && options.pdfua2;
    // PDF/A-4f asks for a name tree of files; the source's (AddReversibleSource) is one.
    std::string formulaNames;
    if (tags) {
        AddFormulaFiles(pdf, *tags, options.compress, ua2 && options.pdfa && !options.embedSource ? &formulaNames : nullptr);
        if (!contents.empty()) tags->SetContents(&contentsTargets);
    }
    const int structTreeRoot = tags ? AddStructTree(pdf, *tags, pageIds) : 0;
    AddInternalLinks(pdf, internalLinks, pageIds, options.pdfa, renderer.PageHeight(), tags.get());

    std::string catalog;
    catalog.reserve(options.embedSource || options.pdfa || options.pdfua ? 512 : 64);
    AppendLit(catalog, "<< /Type /Catalog /Pages ");
    AppendInt(catalog, pagesId);
    AppendLit(catalog, " 0 R");
    if (tags) TaggedDocumentDefaults(metadata, headings, options.sourcePath);
    AppendLanguage(catalog, metadata);
    if (coverId != 0) catalog += kCoverPageLabels;
    KeptLocal<std::string, 1> outline;      // kept from export to export; must outlive BuildInto
    NumberedMarks numberedMarks;
    AddOutline(pdf, catalog, numbers.empty() ? headings : NumberedHeadings(headings, renderer.Headings(), numbers, numberedMarks),
#ifdef RAYOMD_BUILD_SESSION
        pageIds, false, deck != nullptr, ua2 ? tags.get() : nullptr, assembly.next != nullptr ? assembly.next->outline : outline.value,
        assembly.next != nullptr ? &assembly : nullptr);
#else
        pageIds, false, deck != nullptr, ua2 ? tags.get() : nullptr, outline.value);
#endif
    const char* const producer = kUnicodeProducer;
    const std::string& source = deck != nullptr ? *extras->source : markdown;
    if (options.pdfa || tags) {
        AddArchivalCatalogEntries(pdf, catalog, metadata, headings, producer,
            options.embedSource ? std::string_view(SourceGiven(source)) : std::string_view(), options.pdfa, structTreeRoot, deck != nullptr,
            ua2, !formulaNames.empty());
    }
    if (!formulaNames.empty()) catalog += " /Names << /EmbeddedFiles << /Names [" + formulaNames + "] >> >>";
    if (options.embedSource) AddReversibleSource(pdf, catalog, SourceGiven(source), !options.pdfa && !tags, ua2);
    AppendLit(catalog, " >>");
    int catalogId = pdf.Add(std::move(catalog));
    const std::vector<HeadingMark> noHeadings;      // PDF/A and PDF/UA: `metadata` has the title
    // PDF/A-4 has no Info dictionary.
    const int infoId = ua2 && options.pdfa ? 0
        : pdf.Add(InfoDictionary(producer, metadata, options.pdfa || tags ? noHeadings : headings, false, deck != nullptr));

    // PDF/A-3 and PDF/UA-1 are PDF 1.7, also with the source embedded, PDF/UA-2 and PDF/A-4 PDF 2.0; PDF/A and
    // PDF 2.0 have a file identifier.
    pdf.BuildInto(catalogId, infoId, pdfBytes, ua2 || (options.embedSource && !options.pdfa && !tags), options.pdfa || ua2);
    stats.pages = static_cast<uint32_t>(pageStarts.size() + (coverId != 0));
    stats.failedImages = imageRegistry.FailedImages();
    stats.photosLeft = imageRegistry.PhotosLeft();
    if (session != nullptr) session->calls.commit[1](&renderer, *session, blocks, contents, numbers);
    return true;
}

// The document in TrueType font `font` (LayOutUnicodePdf), again with a RightLayout once text from the right is met.
static bool BuildUnicodePdfBytes(const std::string& markdown, const TtfFont& font, const PdfOptions& options,
    std::string& pdfBytes, FallbackCheck* check, size_t& missingCharacters, BuildResult& stats,
    const BookSource* book = nullptr, const ThemeFaces* faces = nullptr, const BuildExtras* extras = nullptr) {
    bool needsRight = false;
    if (!LayOutUnicodePdf(markdown, font, options, pdfBytes, check, missingCharacters, stats, book, faces, extras, nullptr, needsRight)) {
        return false;
    }
    if (!needsRight) return true;
    if (check != nullptr) check->guess = nullptr;
    DeckFonts* const slides = extras != nullptr ? extras->fonts : nullptr;
    const std::unique_ptr<RightLayout> right = MakeRightLayout(markdown, extras != nullptr && extras->deck != nullptr ? extras->deck->meta
            : FrontMatterMetadata(book == nullptr ? markdown : book->texts.front()), font, faces, options, slides);
    if (slides != nullptr) slides->SetRight(*right);
    return LayOutUnicodePdf(markdown, font, options, pdfBytes, check, missingCharacters, stats, book, faces, extras, right.get(), needsRight);
}

// The fonts that show a document's text (BuildPdf, BuildBookPdf): the standard fonts for ASCII,
// and in WinAnsiEncoding for Latin text, which `winAnsi` then gets; else a TrueType font.
enum class TextFonts : uint8_t { Ascii, WinAnsi, TrueType };

static TextFonts ChooseFonts(const std::string& markdown, const PdfOptions& options, std::string& winAnsi) {
    // A theme's font shows all text, and a theme's header and footer text that is not WinAnsi
    // needs a TrueType font too, as PDF/A and PDF/UA, which embed every font, do for all text.
    if (!options.theme.fontPath.empty() || options.pdfa || options.pdfua || ThemeTextNeedsUnicode(options.theme)) {
        return TextFonts::TrueType;
    }
    // A character reference counts as the character it stands for: "&copy;" needs the WinAnsi
    // text of the standard fonts, "&rarr;" a Unicode font. A document is searched for them only
    // where it would otherwise go to the standard fonts.
    const bool ascii = IsPlainAsciiDocument(markdown);
    Internal::ReferenceNeed references = Internal::ReferenceNeed::Ascii;
    if (ascii && (references = Internal::CharacterReferenceNeed(markdown)) == Internal::ReferenceNeed::Ascii) {
        return TextFonts::Ascii;
    }
    // Latin text needs no font file: the standard fonts show it in WinAnsiEncoding.
    if (references != Internal::ReferenceNeed::Unicode && RayoMd::Text::TranscodeToWinAnsi(markdown, &winAnsi) &&
        (ascii || Internal::CharacterReferenceNeed(markdown) != Internal::ReferenceNeed::Unicode)) {
        return TextFonts::WinAnsi;
    }
    return TextFonts::TrueType;
}

#ifdef RAYOMD_BUILD_SESSION
// ChooseFonts in a BuildSession's build: from what the session keeps of its text, without reading all
// of it (LayoutSession::TextFonts); `transcoded` then the session's WinAnsi text when it is chosen.
// The options' test repeats ChooseFonts' first line: a function of both moved what GCC inlined into
// the command lines' BuildDocument, which compile none of this.
RAYOMD_COLD static TextFonts SessionFonts(const std::string& markdown, const PdfOptions& options, std::string& winAnsi,
    const std::string*& transcoded) {
    Internal::LayoutSession* const session = Internal::CurrentLayoutSession();
    if (session != nullptr && options.theme.fontPath.empty() && !options.pdfa && !options.pdfua &&
        !ThemeTextNeedsUnicode(options.theme)) {
        const uint8_t fonts = session->TextFonts(markdown, transcoded);
        if (fonts != Internal::LayoutSession::kNotKept) return static_cast<TextFonts>(fonts);
    }
    return ChooseFonts(markdown, options, winAnsi);
}
#endif

// A document in a TrueType font (TextFonts::TrueType): the theme's, without a fallback font: the
// company's look; else the system's, built again in a fallback font that has more of the
// characters it lacks. When a fallback font may be guessed (FallbackGuessAllowed), the layout in
// the system's font stops at the first such character if GuessFallbackFont picks one from the
// source, and the document is laid out in that one. Without a font PDF/A fails, and other documents
// take the standard fonts, which show what they can. `unicode(font, check, missing, faces)` builds
// in a TrueType font, with a theme's bold and italic `faces` when it has them, and `lossy(missing)`
// in the standard fonts; false with g_lastError set when nothing is built.
template <typename Unicode, typename Lossy>
static bool BuildInTrueType(const PdfOptions& options, uint32_t& missingCharacters, Unicode unicode, Lossy lossy) {
    size_t missing = 0;
    bool built = false;
    if (!options.theme.fontPath.empty()) {
        // Held for the whole build: the cache may load a changed file again meanwhile.
        const std::shared_ptr<const TtfFont> held[4] = { ThemeFont(options.theme.fontPath),
            options.theme.fontBoldPath.empty() ? nullptr : ThemeFont(options.theme.fontBoldPath),
            options.theme.fontItalicPath.empty() ? nullptr : ThemeFont(options.theme.fontItalicPath),
            options.theme.fontBoldItalicPath.empty() ? nullptr : ThemeFont(options.theme.fontBoldItalicPath) };
        const TtfFont* font = held[0].get();
        ThemeFaces faces;
        faces.bold = held[1].get();
        faces.italic = held[2].get();
        faces.boldItalic = held[3].get();
        const bool facesLoaded = (options.theme.fontBoldPath.empty() || faces.bold != nullptr) &&
            (options.theme.fontItalicPath.empty() || faces.italic != nullptr) &&
            (options.theme.fontBoldItalicPath.empty() || faces.boldItalic != nullptr);
        if (!font || !facesLoaded) {
            g_lastError = static_cast<int>(BuildError::ThemeFontUnavailable);
            return false;
        }
        const bool anyFace = faces.bold != nullptr || faces.italic != nullptr || faces.boldItalic != nullptr;
        built = unicode(*font, nullptr, missing, anyFace ? &faces : nullptr);
    } else {
        const TtfFont* font = nullptr;
        {
            RayoMd::Profiling::ScopedPhase fontProfile(RayoMd::Profiling::Phase::Font);
            font = GetCachedFont();
        }
        if (font) {
            FallbackCheck check{ font };
            check.stopEarly = FallbackGuessAllowed(options);
            built = unicode(*font, &check, missing, nullptr);
            if (built && check.guess != nullptr) {
                const TtfFont* const guess = check.guess;
                check = FallbackCheck{ font };
                built = unicode(*guess, &check, missing, nullptr);
                if (built && check.unstable) {
                    check = FallbackCheck{ font };
                    built = unicode(*font, &check, missing, nullptr);
                }
            }
            if (built && check.rebuild) built = unicode(*check.redraw, nullptr, missing, nullptr);
        } else if (options.pdfa || options.pdfua) {
            g_lastError = static_cast<int>(BuildError::PdfaFontUnavailable);
            return false;
        } else {
            // The caller learns how many characters the standard fonts could not show.
            built = lossy(missing);
        }
    }
    missingCharacters = static_cast<uint32_t>(std::min<size_t>(missing, UINT32_MAX));
    return built;
}

// A book's text for the standard fonts in WinAnsiEncoding (BuildDocument), with `lossy` what they
// cannot show as they can.
RAYOMD_COLD static void TranscodeBook(BookSource& source, bool lossy) {
    const auto transcode = [lossy](std::string& text) {
        std::string latin;
        if (lossy) RayoMd::Text::TranscodeToWinAnsiLossy(text, latin);
        else RayoMd::Text::TranscodeToWinAnsi(text, &latin);
        text = std::move(latin);
    };
    transcode(source.title);
    for (std::string& text : source.texts) transcode(text);
    for (std::string& text : source.titles) transcode(text);
}

static thread_local const std::string* t_sourceGiven = nullptr;

static const std::string& SourceGiven(const std::string& source) {
    return t_sourceGiven != nullptr ? *t_sourceGiven : source;
}

static bool MayShowEmoji(const PdfOptions& options) { return options.emoji == EmojiStyle::Color && t_emoji == nullptr; }
// Whether a deck takes in slides of other files, whose emoji nobody sees before it is read (deck.h).
static bool TakesSlides(const std::string& markdown) { return markdown.find("\nsrc:") != std::string::npos; }

// Whether a document has emoji to be shown in colour: the first at `from` or behind, from 0 or a character reference on also one
// that is such a reference.
static bool WantsEmoji(const std::string& markdown, const PdfOptions& options, size_t from) {
    if (!MayShowEmoji(options)) return false;
    if (from == 0 || (from < markdown.size() && markdown[from] == '&')) {
        // Without a font only the first is looked at, for the warning.
        std::string typed;
        if (Internal::EmojiFont() != nullptr ? Internal::HasEmojiReference(markdown, from)
                                             : Internal::EmojiReferenceEnd(markdown, from, typed) != from) return true;
    }
    return Internal::HasEmoji(markdown, from);
}

// Builds a document that does (WantsEmoji), or with `book` that book, with its emoji marked (emoji.h): `build(text, book)` does.
// With `embeds`, the notes it embeds, these too. Where a mark found no box, as in a formula, it is built again with the character that stood there; as long as each build finds
// a new one, but not without end. -1 on a system without a font for them, and where marks do not settle: the caller then builds
// the document as it is.
struct MarkedBuild {                    // `build`, by reference
    template <typename Build>
    explicit MarkedBuild(const Build& build) : self(&build), call([](const void* of, const std::string& text, BookSource* book, Internal::EmbedSet* embeds) {
        return (*static_cast<const Build*>(of))(text, book, embeds);
    }) {}
    const void* self;
    bool (*call)(const void* self, const std::string& text, BookSource* book, Internal::EmbedSet* embeds);
};
RAYOMD_COLD static int BuildWithEmoji(const std::string& markdown, const BookSource* book, const Internal::EmbedSet* embeds, BuildResult& stats,
    const MarkedBuild& build) {
    const Internal::ColorFont* const font = Internal::EmojiFont();
    if (font == nullptr) {
        stats.lacksEmojiFont = true;
        return -1;
    }
    // `markdown` is all the text there is, a book's too: one that has the marks' own character has its emoji as text.
    if (Internal::TypesMark(embeds != nullptr ? embeds->all : markdown)) return -1;
    const bool deckFiles = book == nullptr && embeds == nullptr && TakesSlides(markdown);      // which may have the only ones
    struct Scope {
        Internal::EmojiSet emoji;
        const Internal::PicturesScope pictures{ emoji };
        Scope(const Internal::ColorFont& of, const std::string* source) : emoji(of) {
            t_emoji = &emoji;
            t_sourceGiven = source;
        }
        ~Scope() {
            t_emoji = nullptr;
            t_sourceGiven = nullptr;
        }
    } scope(*font, &markdown);
    Internal::EmojiSet& emoji = scope.emoji;
    constexpr int kMaxBuilds = 6;
    for (int round = 0; round < kMaxBuilds; round++) {
        emoji.Restart();
        std::string marked;
        std::unique_ptr<BookSource> own;
        std::unique_ptr<Internal::EmbedSet> ownEmbeds;
        bool any = deckFiles;
        if (embeds != nullptr) {
            ownEmbeds = std::make_unique<Internal::EmbedSet>(*embeds);
            any = emoji.Mark(markdown, marked, *ownEmbeds);
        } else if (book == nullptr) {
            any = emoji.Mark(markdown, marked) || any;
        } else {
            own = std::make_unique<BookSource>(*book);
            marked = book->title;
            for (size_t index = 0; index < book->texts.size(); index++) {
                any = emoji.Mark(book->texts[index], own->texts[index]) || any;
                marked += '\n';
                marked += book->titles[index];
                marked += '\n';
                marked += own->texts[index];
            }
        }
        if (!any) return -1;
        const bool built = build.call(build.self, marked, own.get(), ownEmbeds.get());
        if (BuildCancelled()) return 0;
        switch (emoji.Settle()) {
        case Internal::EmojiSet::Outcome::Whole: return built ? 1 : 0;
        case Internal::EmojiSet::Outcome::Lost: return -1;
        case Internal::EmojiSet::Outcome::Again: g_lastError = 0;
        }
    }
    return -1;
}

static bool BuildDocument(const std::string& markdown, const PdfOptions& options, std::string& pdfBytes,
    BuildResult& stats, uint32_t& missingCharacters, BookSource* book, const BuildExtras* extras = nullptr);

RAYOMD_COLD static int BuildDocumentWithEmoji(const std::string& markdown, const PdfOptions& options, std::string& pdfBytes,
    BuildResult& stats, uint32_t& missingCharacters, const BookSource* book, const BuildExtras* extras) {
    const auto build = [&](const std::string& text, BookSource* own, Internal::EmbedSet*) {
        return BuildDocument(text, options, pdfBytes, stats, missingCharacters, own, extras);
    };
    return BuildWithEmoji(markdown, book, nullptr, stats, MarkedBuild(build));
}

// A document, or with `book` that book, of which `markdown` is then all the text, in the fonts its
// text takes (ChooseFonts); `missingCharacters` gets how many characters they could not show.
static bool BuildDocument(const std::string& markdown, const PdfOptions& options, std::string& pdfBytes,
    BuildResult& stats, uint32_t& missingCharacters, BookSource* book, const BuildExtras* extras) {
    KeptLocal<std::string, 3> keptWinAnsi;  // the transcoded text, kept from export to export
    std::string& winAnsi = keptWinAnsi.value;
#ifdef RAYOMD_BUILD_SESSION
    const std::string* transcoded = nullptr;
    const TextFonts fonts = book == nullptr ? SessionFonts(markdown, options, winAnsi, transcoded) : ChooseFonts(markdown, options, winAnsi);
    const std::string& standard = transcoded != nullptr ? *transcoded : winAnsi;
#else
    const std::string& standard = winAnsi;
    const TextFonts fonts = ChooseFonts(markdown, options, winAnsi);
#endif
    // Emoji are in no text that is ASCII, nor in Latin text without status symbols: ChooseFonts has read it, but for a theme's
    // font and where every font is embedded. With `extras` the build hands on what it cannot take back, a PNG's pages: whether there
    // are any, as character references too, is found out before.
    const size_t emoji = fonts == TextFonts::Ascii ? std::string::npos
        : extras != nullptr || options.pdfa || options.pdfua || !options.theme.fontPath.empty() ? 0 : RayoMd::Text::TakeEmojiHint(markdown);
    if (emoji != std::string::npos && WantsEmoji(markdown, options, emoji)) {
        const int built = BuildDocumentWithEmoji(markdown, options, pdfBytes, stats, missingCharacters, book, extras);
        if (built >= 0) return built != 0;
    }
    switch (fonts) {
    case TextFonts::Ascii:
        return BuildStandardPdfBytes(markdown, markdown, false, options, pdfBytes, stats, book, extras);
    case TextFonts::WinAnsi:
        if (book != nullptr) TranscodeBook(*book, false);
        return BuildStandardPdfBytes(standard, markdown, true, options, pdfBytes, stats, book, extras);
    case TextFonts::TrueType:
        break;
    }
    const auto inTrueType = [&] {
        return BuildInTrueType(options, missingCharacters,
            [&](const TtfFont& font, FallbackCheck* check, size_t& missing, const ThemeFaces* faces) {
                return BuildUnicodePdfBytes(markdown, font, options, pdfBytes, check, missing, stats, book, faces, extras);
            },
            [&](size_t& missing) {
                missing = RayoMd::Text::TranscodeToWinAnsiLossy(markdown, winAnsi);
                if (book != nullptr) TranscodeBook(*book, true);
                return BuildStandardPdfBytes(winAnsi, markdown, true, options, pdfBytes, stats, book, extras);
            });
    };
    const bool built = inTrueType();
    // What the fonts lack may be an emoji written as a character reference, which nobody has looked for yet. Not in a book, whose
    // files may be WinAnsi by now.
    if (!built || missingCharacters == 0 || emoji == 0 || book != nullptr || options.emoji != EmojiStyle::Color || t_emoji != nullptr ||
        Internal::EmojiFont() == nullptr || !Internal::HasEmojiReference(markdown)) return built;
    const int again = BuildDocumentWithEmoji(markdown, options, pdfBytes, stats, missingCharacters, book, extras);
    return again >= 0 ? again != 0 : inTrueType();
}

// A document of Obsidian's dialect whose standalone embeds name notes (ResolveEmbeds), built as
// BuildDocument builds one: its fonts chosen for its text and the notes', which the parser splices
// in (EmbedScope), transcoded with it for the standard fonts. -1 when it embeds no note, and the
// caller builds it as any other document; else whether it was built.
RAYOMD_COLD static bool BuildEmbedded(const std::string& markdown, const PdfOptions& options, Internal::EmbedSet& embeds,
    std::string& pdfBytes, BuildResult& stats, uint32_t& missingCharacters, const BuildExtras* extras) {
    const Internal::EmbedScope scope(embeds);
    // The notes' text for the standard fonts; with `lossy`, how many characters they cannot show.
    const auto transcode = [&embeds](bool lossy) {
        size_t missing = 0;
        for (Internal::EmbedEntry& entry : embeds.entries) {
            if (IsAllAscii(entry.text)) continue;
            std::string latin;
            if (lossy) missing += RayoMd::Text::TranscodeToWinAnsiLossy(entry.text, latin);
            else RayoMd::Text::TranscodeToWinAnsi(entry.text, &latin);
            entry.text = std::move(latin);
        }
        return missing;
    };
    std::string winAnsi;
    switch (ChooseFonts(embeds.all, options, winAnsi)) {
    case TextFonts::Ascii:
        return BuildStandardPdfBytes(markdown, markdown, false, options, pdfBytes, stats, nullptr, extras);
    case TextFonts::WinAnsi:
        transcode(false);
        winAnsi.clear();
        RayoMd::Text::TranscodeToWinAnsi(markdown, &winAnsi);
        return BuildStandardPdfBytes(winAnsi, markdown, true, options, pdfBytes, stats, nullptr, extras);
    case TextFonts::TrueType:
        break;
    }
    return BuildInTrueType(options, missingCharacters,
        [&](const TtfFont& font, FallbackCheck* check, size_t& missing, const ThemeFaces* faces) {
            return BuildUnicodePdfBytes(markdown, font, options, pdfBytes, check, missing, stats, nullptr, faces, extras);
        },
        [&](size_t& missing) {
            missing = RayoMd::Text::TranscodeToWinAnsiLossy(markdown, winAnsi) + transcode(true);
            return BuildStandardPdfBytes(winAnsi, markdown, true, options, pdfBytes, stats, nullptr, extras);
        });
}
RAYOMD_COLD static int BuildWithEmbeds(const std::string& markdown, const PdfOptions& options, std::string& pdfBytes,
    BuildResult& stats, uint32_t& missingCharacters, const BuildExtras* extras = nullptr) {
    Internal::EmbedSet embeds;
    if (!Internal::ResolveEmbeds(markdown, options, embeds)) return -1;
    if (WantsEmoji(embeds.all, options, 0)) {
        const auto build = [&](const std::string& text, BookSource*, Internal::EmbedSet* marked) {
            return BuildEmbedded(text, options, *marked, pdfBytes, stats, missingCharacters, extras);
        };
        const int built = BuildWithEmoji(markdown, nullptr, &embeds, stats, MarkedBuild(build));
        if (built >= 0) return built;
    }
    return BuildEmbedded(markdown, options, embeds, pdfBytes, stats, missingCharacters, extras);
}

// The fonts of a deck in TrueType fonts, and the regular one, which `held` keeps: the theme's; else RAYOMD_FONT's; else
// the system's family that looks like Helvetica, or Times in a serif theme; else any document's. Code is in the
// system's monospaced font. Null with g_lastError set when the theme's cannot be read, and null alone when the
// system has none.
RAYOMD_COLD static const TtfFont* ChooseDeckFonts(const PdfTheme& theme, bool serif, DeckFonts& fonts, std::shared_ptr<const TtfFont>& held) {
    std::string paths[Internal::kFaceStyles];
    if (Internal::FindSystemFamily(Internal::FontKind::Mono, paths)) fonts.SetPath(DeckFonts::kMono, paths[Internal::kRegularFace]);
    if (!theme.fontPath.empty()) {
        held = ThemeFont(theme.fontPath);
        bool loaded = held != nullptr;
        const std::pair<uint8_t, const std::string*> faces[] = { { DeckFonts::kBold, &theme.fontBoldPath }, { DeckFonts::kItalic, &theme.fontItalicPath },
            { DeckFonts::kBoldItalic, &theme.fontBoldItalicPath } };
        for (const auto& [number, path] : faces) {
            if (path->empty()) continue;
            std::shared_ptr<const TtfFont> face = ThemeFont(*path);
            loaded = loaded && face != nullptr;
            fonts.SetFont(number, std::move(face));
        }
        if (!loaded) g_lastError = static_cast<int>(BuildError::ThemeFontUnavailable);
        return loaded ? held.get() : nullptr;
    }
    const Internal::FontKind kind = serif ? Internal::FontKind::Serif : Internal::FontKind::Sans;
    for (size_t next = 0; !FontNamed() && Internal::NextSystemFamily(kind, next, paths);) {
        held = ThemeFont(paths[Internal::kRegularFace]);
        if (held == nullptr) continue;
        fonts.SetPath(DeckFonts::kBold, paths[Internal::kBoldFace]);
        fonts.SetPath(DeckFonts::kItalic, paths[Internal::kItalicFace]);
        fonts.SetPath(DeckFonts::kBoldItalic, paths[Internal::kBoldItalicFace]);
        return held.get();
    }
    return GetCachedFont();
}

// A document that is a deck of slides (Internal::BuildsDeck), a page a slide: its text as the deck's pass
// gives it (Internal::ReadDeck, into `extras`' deck), parsed once, in fonts chosen as BuildDocument chooses
// them for it and for the slides' headers and footers, but not for the notes, which are not shown. The deck
// decides its pages: what the options say of page size, margin, style and contents has no part in it.
RAYOMD_COLD static bool BuildDeck(const std::string& markdown, const PdfOptions& options, std::string& pdfBytes,
    BuildResult& stats, uint32_t& missingCharacters, BuildExtras& extras) {
    Internal::Deck& deck = *extras.deck;
    if (!Internal::ReadDeck(markdown, options, deck)) return CancelBuild();
    const Internal::SlideTextScope slideText;
    std::vector<Block> ownBlocks;
    Internal::Footnotes ownNotes;
    std::vector<Block>& blocks = extras.geometry != nullptr ? extras.geometry->blocks : ownBlocks;
    Internal::Footnotes& notes = extras.geometry != nullptr ? extras.geometry->notes : ownNotes;
    {
        // The PPTX is written from the layout's parse, and its fonts have the status symbols.
        const Internal::KeepSymbolsScope symbols(extras.geometry != nullptr);
        blocks = ParseMarkdown(deck.text, &notes);
    }
    Internal::CrossReferenceSlides(blocks, notes, markdown, options);
    Internal::MarkContents(blocks);
    Internal::DivideDeck(deck, blocks, notes);
    if (BuildCancelled()) return CancelBuild();
    extras.blocks = &blocks;
    extras.notes = &notes;
    extras.source = &SourceGiven(markdown);
    extras.options = &options;

    const auto own = std::make_unique<PdfOptions>(options);
    own->style = PdfStyle::Elegant;
    own->margin = PdfMargin::CustomPoints(40.0);
    own->pageSize = PdfPageSize{ deck.width, deck.height };
    own->pageNumbers = own->toc = false;
    own->pageBreakBeforeLevel = own->numberHeadings = 0;
    own->footnotes = FootnotePlacement::End;
    own->slides = SlideSyntax::On;
    // A theme's header and footer are the slides' own (Internal::ThemeEdges); its cover goes before a deck
    // that does not begin with its title.
    own->theme.cover = own->theme.cover && !deck.titled;
    std::string winAnsi;
    PdfTheme& theme = own->theme;
    if (Internal::HasThemeBands(theme)) {
        for (const std::string* shown : { &deck.title, &deck.meta.author, &deck.meta.subject, &deck.meta.date }) deck.bands += *shown + '\n';
    }
    TextFonts fonts = ChooseFonts(deck.text + deck.bands, *own, winAnsi);
    for (std::string* field : { &theme.headerLeft, &theme.headerCenter, &theme.headerRight, &theme.footerLeft, &theme.footerCenter, &theme.footerRight }) field->clear();
    if (fonts == TextFonts::TrueType && extras.geometry != nullptr && theme.fontPath.empty()) {
        // A layout for text that Arial will show: letters the standard fonts have without their marks
        // are as wide in Arial as those (Polish, Czech), so Helvetica's widths are the right ones.
        winAnsi.clear();
        RayoMd::Text::TranscodeToWinAnsiLossy(deck.text, winAnsi);
        const auto marks = [](const std::string& text) {
            size_t count = 0;
            for (size_t at = text.find('?'); at != std::string::npos; at = text.find('?', at + 1)) count++;
            return count;
        };
        if (marks(winAnsi) == marks(deck.text)) fonts = TextFonts::WinAnsi;
    }
    if (fonts != TextFonts::TrueType) {
        return BuildStandardPdfBytes(deck.text, markdown, false, *own, pdfBytes, stats, nullptr, &extras);
    }
    const std::string shown = deck.text + deck.bands;
    DeckFonts deckFonts(shown);
    std::shared_ptr<const TtfFont> held;
    const TtfFont* const font = ChooseDeckFonts(theme, deck.theme == Internal::DeckTheme::SlidevSeriph, deckFonts, held);
    if (font != nullptr) {
        extras.fonts = &deckFonts;
        size_t missing = 0;
        const bool built = BuildUnicodePdfBytes(deck.text, *font, *own, pdfBytes, nullptr, missing, stats, nullptr, nullptr, &extras);
        missingCharacters = static_cast<uint32_t>(std::min<size_t>(missing, UINT32_MAX));
        extras.fonts = nullptr;
        return built;
    }
    if (g_lastError != 0) return false;
    if (own->pdfa) {
        g_lastError = static_cast<int>(BuildError::PdfaFontUnavailable);
        return false;
    }
    // The standard fonts show what they can.
    winAnsi.clear();
    missingCharacters = static_cast<uint32_t>(RayoMd::Text::TranscodeToWinAnsiLossy(shown, winAnsi));
    return BuildStandardPdfBytes(deck.text, markdown, false, *own, pdfBytes, stats, nullptr, &extras);
}

// BuildPdf's deck: a PDF of its slides.
RAYOMD_COLD static bool BuildSlides(const std::string& markdown, const PdfOptions& options, std::string& pdfBytes, BuildResult& stats,
    uint32_t& missingCharacters) {
    const auto build = [&](const std::string& text, BookSource*, Internal::EmbedSet*) {
        const auto deck = std::make_unique<Internal::Deck>();
        BuildExtras extras;
        extras.deck = deck.get();
        return BuildDeck(text, options, pdfBytes, stats, missingCharacters, extras);
    };
    const int built = WantsEmoji(markdown, options, 0) || (TakesSlides(markdown) && MayShowEmoji(options)) ? BuildWithEmoji(markdown, nullptr, nullptr, stats, MarkedBuild(build)) : -1;
    return built >= 0 ? built != 0 : build(markdown, nullptr, nullptr);
}

// The options of a build that makes no PDF: without what is a PDF's alone.
RAYOMD_COLD static std::unique_ptr<PdfOptions> WithoutPdf(const PdfOptions& options) {
    auto own = std::make_unique<PdfOptions>(options);
    own->pdfa = own->pdfua = own->embedSource = own->compress = false;
    own->sourceMap = nullptr;
    return own;
}

BuildResult LayOutDeck(const std::string& markdown, const PdfOptions& options, Internal::Deck& deck, Internal::DeckGeometry& geometry) {
    g_lastError = 0;
    const CancelScope cancelScope(options.cancel);
    const Internal::DialectScope dialectScope(options.dialect, options.hideTags);
    const auto own = WithoutPdf(options);
    BuildExtras extras;
    extras.deck = &deck;
    extras.geometry = &geometry;
    std::string content;
    BuildResult result;
    if (BuildCancelled() || !BuildDeck(markdown, *own, content, result, result.missingCharacters, extras) || BuildCancelled()) {
        return { BuildCancelled() ? BuildError::Cancelled : static_cast<BuildError>(g_lastError) };
    }
    return result;
}

// The result of a build for PNG pages.
RAYOMD_COLD static BuildResult PagesResult(bool built, BuildResult& stats, uint32_t missingCharacters) {
    if (BuildCancelled()) built = CancelBuild();
    if (!built) return { static_cast<BuildError>(g_lastError) };
    stats.missingCharacters = missingCharacters;
    return stats;
}

RAYOMD_COLD BuildResult Internal::DrawPages(const std::string& markdown, const PdfOptions& options, PageSink& sink) {
    g_lastError = 0;
    const CancelScope cancelScope(options.cancel);
    const DialectScope dialectScope(options.dialect, options.hideTags);
    const auto own = WithoutPdf(options);
    BuildExtras extras;
    extras.pages = &sink;
    std::unique_ptr<Deck> deck;
    std::string content;
    BuildResult stats;
    uint32_t missingCharacters = 0;
    // As BuildPdf chooses.
    int built = -1;
    if (BuildCancelled()) {
        built = 0;
    } else if (BuildsDeck(markdown, *own)) {
        const auto build = [&](const std::string& text, BookSource*, Internal::EmbedSet*) {
            deck = std::make_unique<Deck>();
            extras.deck = deck.get();
            return BuildDeck(text, *own, content, stats, missingCharacters, extras);
        };
        built = WantsEmoji(markdown, *own, 0) || (TakesSlides(markdown) && MayShowEmoji(*own)) ? BuildWithEmoji(markdown, nullptr, nullptr, stats, MarkedBuild(build)) : -1;
        if (built < 0) built = build(markdown, nullptr, nullptr);
    } else if (options.dialect == MarkdownDialect::Obsidian && MayEmbedNotes(markdown, *own)) {
        built = BuildWithEmbeds(markdown, *own, content, stats, missingCharacters, &extras);
    }
    if (built < 0) built = BuildDocument(markdown, *own, content, stats, missingCharacters, nullptr, &extras);
    return PagesResult(built != 0, stats, missingCharacters);
}

BuildResult BuildPdf(const std::string& markdown, const PdfOptions& options, std::string& pdfBytes) {
    if (&markdown == &pdfBytes) {
        // Pages are rendered straight into pdfBytes, so the source needs storage of its own.
        const std::string source = markdown;
        return BuildPdf(source, options, pdfBytes);
    }
    const auto profileBefore = RayoMd::Profiling::Capture();
    if (options.embedSource) {
        if (markdown.size() > RayoMd::PdfSource::kMaxSourceBytes) {
            g_lastError = static_cast<int>(BuildError::SourceTooLarge);
            return { BuildError::SourceTooLarge };
        }
        if (!RayoMd::PdfSource::IsValidUtf8(markdown)) {
            g_lastError = static_cast<int>(BuildError::InvalidSourceUtf8);
            return { BuildError::InvalidSourceUtf8 };
        }
    }
    g_lastError = 0;
    const CancelScope cancelScope(options.cancel);
    const Internal::DialectScope dialectScope(options.dialect, options.hideTags);
    uint32_t missingCharacters = 0;
    BuildResult stats;
    // Slides, and Obsidian's note embeds: nothing for any other document.
    const int special = BuildCancelled() ? 0
        : Internal::BuildsDeck(markdown, options) ? BuildSlides(markdown, options, pdfBytes, stats, missingCharacters)
        : options.dialect == MarkdownDialect::Obsidian && Internal::MayEmbedNotes(markdown, options)
        ? BuildWithEmbeds(markdown, options, pdfBytes, stats, missingCharacters) : -1;
    bool built = special >= 0 ? special != 0 : BuildDocument(markdown, options, pdfBytes, stats, missingCharacters, nullptr);
    if (BuildCancelled()) {
        pdfBytes.clear();
        built = CancelBuild();
    }
    if (built && options.embedSource && pdfBytes.size() > RayoMd::PdfSource::kMaxPdfBytes) {
        pdfBytes.clear();
        g_lastError = static_cast<int>(BuildError::ReversiblePdfTooLarge);
        built = false;
    }
    RayoMd::Profiling::EmitDelta("build", profileBefore, RayoMd::Profiling::Capture());
    if (!built) return BuildResult{ static_cast<BuildError>(g_lastError) };
    BuildResult result = stats;
    result.missingCharacters = missingCharacters;
    return result;
}

namespace {

// What `build` makes of its text, with the large images as pieces of `output` where that takes them: not (`plain`) a
// file with an identifier, which is made of all of its bytes, or an embedded source.
template <typename Build>
BuildResult BuildInPieces(RayoMd::File::Pieces& output, bool plain, const Build& build) {
    g_output = output.apart && plain ? &output : nullptr;
    const BuildResult result = build(output.bytes);
    g_output = nullptr;
    if (!result) output.Clear();
    return result;
}

} // namespace

BuildResult BuildPdf(const std::string& markdown, const PdfOptions& options, RayoMd::File::Pieces& output) {
    return BuildInPieces(output, !options.embedSource && !options.pdfa && !options.pdfua2,
        [&](std::string& bytes) { return BuildPdf(markdown, options, bytes); });
}

BuildResult BuildBookPdf(const Book& book, const PdfOptions& options, RayoMd::File::Pieces& output) {
    return BuildInPieces(output, !options.pdfa && !options.pdfua2, [&](std::string& bytes) { return BuildBookPdf(book, options, bytes); });
}

// A book (BuildBookPdf, DrawBookPages) built as one document: its files' text as the renderer reads it, and
// all of it, for the choice of its fonts and the output buffer's first size.
static bool BuildBook(const Book& book, const PdfOptions& options, std::string& pdfBytes, BuildResult& stats,
    uint32_t& missingCharacters, const BuildExtras* extras = nullptr) {
    PdfOptions bookOptions = options;
    bookOptions.sourceMap = nullptr;
    bookOptions.embedSource = false;
    bookOptions.sourcePath = book.directory.empty() ? std::string() : book.directory + '/';
    // A book's images lie in its folder, which is the vault of linked notes (ReadLinkedBook).
    bookOptions.vaultRoot.clear();
    BookSource source;
    source.book = &book;
    source.title = book.title;
    std::string all = book.title;
    for (const BookChapter& chapter : book.chapters) source.texts.push_back(chapter.markdown);
    // --backlinks: each file ends with the files that link to it, as links.
    if (options.backlinks) Internal::AddBacklinks(book, source.texts);
    for (size_t index = 0; index < book.chapters.size(); index++) {
        const BookChapter& chapter = book.chapters[index];
        source.titles.push_back(chapter.title);
        all += '\n';
        all += chapter.title;
        all += '\n';
        all += source.texts[index];
    }
    return !BuildCancelled() && BuildDocument(all, bookOptions, pdfBytes, stats, missingCharacters, &source, extras);
}

BuildResult BuildBookPdf(const Book& book, const PdfOptions& options, std::string& pdfBytes) {
    const auto profileBefore = RayoMd::Profiling::Capture();
    g_lastError = 0;
    const CancelScope cancelScope(options.cancel);
    const Internal::DialectScope dialectScope(options.dialect, options.hideTags);
    uint32_t missingCharacters = 0;
    BuildResult stats;
    bool built = BuildBook(book, options, pdfBytes, stats, missingCharacters);
    if (BuildCancelled()) {
        pdfBytes.clear();
        built = CancelBuild();
    }
    RayoMd::Profiling::EmitDelta("book", profileBefore, RayoMd::Profiling::Capture());
    if (!built) return BuildResult{ static_cast<BuildError>(g_lastError) };
    BuildResult result = stats;
    result.missingCharacters = missingCharacters;
    return result;
}

RAYOMD_COLD BuildResult Internal::DrawBookPages(const Book& book, const PdfOptions& options, PageSink& sink) {
    g_lastError = 0;
    const CancelScope cancelScope(options.cancel);
    const DialectScope dialectScope(options.dialect, options.hideTags);
    BuildExtras extras;
    extras.pages = &sink;
    std::string content;
    BuildResult stats;
    uint32_t missingCharacters = 0;
    const bool built = BuildBook(book, *WithoutPdf(options), content, stats, missingCharacters, &extras);
    return PagesResult(built, stats, missingCharacters);
}

bool BuildPdfBytes(const std::string& markdown, const BuildOptions& options, std::string& pdfBytes) {
    return BuildPdf(markdown, Internal::PdfOptionsFromLegacy(options), pdfBytes).Ok();
}

bool BuildPdfBytes(const std::string& markdown, int styleIdx, int marginIdx, std::string& pdfBytes) {
    BuildOptions options;
    options.styleIdx = styleIdx;
    options.marginIdx = marginIdx;
    return BuildPdfBytes(markdown, options, pdfBytes);
}

} // namespace TinyPdf
