// SPDX-License-Identifier: Apache-2.0
// From RayoPDF (Apache-2.0, same authors), src/pdf/filters.cpp at commit 90736c6, cut to what pdf_page.cpp needs.
// A fix to either belongs in both.
// The general-purpose stream filters of ISO 32000-1 section 7.4 and the PNG predictors of 7.4.4.4. The PNG row filters are
// forked from RayoMD src/core/png_filter.cpp at ef106ca (UnfilterBytes, Paeth; Apache-2.0, same author), generalized to any
// bytes per pixel and to unfiltering in place.
#include "filters.h"

#include "../inflate.h"
#include "syntax.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace RayoPdf::Filters {
namespace {

using RayoMd::Inflate::Asked;
using RayoMd::Inflate::kAskedBytes;

using Syntax::IsWhite;

// A Flate stream inflating more than this many times its size is a bomb; past it the output is
// cut as at the limit.
constexpr size_t kMaxFlateRatio = 1000;
constexpr size_t kFlateAllowance = size_t(64) << 10;
// The work of a byte that LZW gives, as the budget counts it.
constexpr uint64_t kLzwByte = 4;
// Predictor rows longer than this are no image a PDF holds.
constexpr size_t kMaxRowBytes = size_t(1) << 20;

size_t SaturatingAdd(size_t a, size_t b) { return a > SIZE_MAX - b ? SIZE_MAX : a + b; }
size_t SaturatingMul(size_t a, size_t b) { return b != 0 && a > SIZE_MAX / b ? SIZE_MAX : a * b; }

// The status of a decoder that stopped at bad data: what came before is kept when there is any.
StreamStatus Stopped(const std::string& out) { return out.empty() ? StreamStatus::Corrupt : StreamStatus::Salvaged; }

StreamStatus Ascii85(std::string_view in, std::string& out, size_t limit, const Asked& asked) {
    out.clear();
    size_t i = 0;
    // A leading "<~" (the PostScript form) is no data.
    while (i < in.size() && IsWhite(static_cast<unsigned char>(in[i]))) i++;
    if (in.size() - i >= 2 && in[i] == '<' && in[i + 1] == '~') i += 2;
    uint32_t group = 0;
    int count = 0;
    bool bad = false;
    bool more = false;  // output past the limit
    for (; i < in.size(); i++) {
        if (i % kAskedBytes == kAskedBytes - 1 && !asked()) return Stopped(out);
        const unsigned char c = static_cast<unsigned char>(in[i]);
        if (IsWhite(c)) continue;
        if (c == '~') break;  // "~>", or a lone '~' at the end
        if (c == 'z' && count == 0) {
            if (out.size() + 4 > limit) {
                more = true;
                break;
            }
            out.append(4, '\0');
            continue;
        }
        if (c < '!' || c > 'u') {
            bad = true;
            break;
        }
        const uint64_t next = uint64_t(group) * 85 + (c - '!');
        if (next > UINT32_MAX) {
            bad = true;
            break;
        }
        group = static_cast<uint32_t>(next);
        if (++count == 5) {
            if (out.size() + 4 > limit) {
                more = true;
                break;
            }
            const char bytes[4] = {static_cast<char>(group >> 24), static_cast<char>(group >> 16),
                                   static_cast<char>(group >> 8), static_cast<char>(group)};
            out.append(bytes, 4);
            group = 0;
            count = 0;
        }
    }
    if (more) {
        out.resize(std::min(out.size(), limit));
        return StreamStatus::TooLarge;
    }
    if (!bad && count == 1) bad = true;  // one character cannot end a group
    if (!bad && count > 1) {
        // A final partial group of n characters is padded with 'u' and gives n - 1 bytes.
        uint64_t value = group;
        for (int k = count; k < 5; k++) value = value * 85 + 84;
        if (value > UINT32_MAX) {
            bad = true;
        } else {
            for (int k = 0; k < count - 1; k++) {
                if (out.size() >= limit) return StreamStatus::TooLarge;
                out.push_back(static_cast<char>(value >> (24 - 8 * k)));
            }
        }
    }
    return bad ? Stopped(out) : StreamStatus::Ok;
}

StreamStatus AsciiHex(std::string_view in, std::string& out, size_t limit, const Asked& asked) {
    out.clear();
    out.reserve(std::min(limit, in.size() / 2 + 1));
    int high = -1;
    for (size_t i = 0; i < in.size(); i++) {
        if (i % kAskedBytes == kAskedBytes - 1 && !asked()) return Stopped(out);
        const unsigned char c = static_cast<unsigned char>(in[i]);
        if (c == '>') break;
        if (IsWhite(c)) continue;
        const int d = Syntax::kHexValues.of[c];
        if (d < 0) return Stopped(out);
        if (high < 0) {
            high = d;
            continue;
        }
        if (out.size() >= limit) return StreamStatus::TooLarge;
        out.push_back(static_cast<char>(high << 4 | d));
        high = -1;
    }
    if (high >= 0) {
        // An odd final digit is followed by 0.
        if (out.size() >= limit) return StreamStatus::TooLarge;
        out.push_back(static_cast<char>(high << 4));
    }
    return StreamStatus::Ok;
}

// RunLength (ISO 32000-1 section 7.4.5): a byte below 128 and that many bytes and one more as they are, or a byte above it
// and one that stands 257 less it times; 128 ends the data, as does the stream.
StreamStatus RunLength(std::string_view in, std::string& out, size_t limit, const Asked& asked) {
    out.clear();
    out.reserve(std::min(limit, SaturatingMul(in.size(), 4)));    // each time it grows it is copied, and nobody asked
    size_t next = kAskedBytes;
    for (size_t at = 0; at < in.size();) {
        if (out.size() >= next) {
            if (!asked()) return Stopped(out);
            next = out.size() + kAskedBytes;
        }
        const unsigned length = static_cast<unsigned char>(in[at++]);
        if (length == 128) break;
        const size_t left = in.size() - at;
        const bool repeated = length > 128;
        const size_t count = repeated ? 257 - length : length + 1;
        const size_t given = repeated && left != 0 ? count : std::min(count, left);
        const size_t kept = std::min(given, limit - out.size());
        if (repeated && kept != 0) out.append(kept, in[at]);
        else out.append(in.data() + at, kept);
        if (kept < given) return StreamStatus::TooLarge;
        if (given < count) return Stopped(out);
        at += repeated ? 1 : count;
    }
    return StreamStatus::Ok;
}

// LZW with 9 to 12-bit codes (ISO 32000-1 section 7.4.4.2): 256 clears the table, 257 ends the
// data, as does the stream; with EarlyChange 1 the code width grows one code early.
StreamStatus Lzw(std::string_view in, std::string& out, size_t limit, int earlyChange, const Asked& asked) {
    constexpr unsigned kCodes = 4096;
    constexpr unsigned kFirstCode = 258;
    struct Code {
        uint16_t prefix;
        uint16_t length;
        uint8_t last;
        uint8_t first;
    };
    Code table[kCodes];    // set below `next`
    for (unsigned c = 0; c < 256; c++) table[c] = {0, 1, static_cast<uint8_t>(c), static_cast<uint8_t>(c)};
    out.clear();
    out.reserve(std::min(limit, SaturatingMul(in.size(), 4)));
    const unsigned early = earlyChange == 0 ? 0 : 1;
    unsigned next = kFirstCode;
    unsigned width = 9;
    unsigned previous = kCodes;    // none
    uint32_t bits = 0;
    unsigned have = 0;
    size_t at = 0;
    size_t nextAsked = kAskedBytes;    // of the output; codes that give none (256) are of its size
    size_t cleared = 0;
    while (true) {
        if (out.size() + cleared >= nextAsked) {
            if (!asked()) return Stopped(out);
            nextAsked = out.size() + cleared + kAskedBytes;
        }
        while (have < width && at < in.size()) {
            bits = bits << 8 | static_cast<unsigned char>(in[at++]);
            have += 8;
        }
        if (have < width) return StreamStatus::Ok;
        have -= width;
        const unsigned code = bits >> have & ((1u << width) - 1);
        if (code == 257) return StreamStatus::Ok;
        if (code == 256) {
            next = kFirstCode;
            width = 9;
            previous = kCodes;
            cleared++;
            continue;
        }
        // The string of `code`; for the code being defined, the previous string plus its first byte.
        const bool defining = code == next;
        if (code > next || (defining && previous == kCodes)) return Stopped(out);
        const unsigned source = defining ? previous : code;
        size_t left = table[source].length;
        const size_t start = out.size();
        out.resize(start + left + (defining ? 1 : 0));
        char* const string = &out[start];
        if (defining) string[left] = static_cast<char>(table[source].first);
        for (unsigned c = source; left > 0; c = table[c].prefix) string[--left] = static_cast<char>(table[c].last);
        if (out.size() > limit) {
            out.resize(limit);
            return StreamStatus::TooLarge;
        }
        if (previous != kCodes && next < kCodes) {
            table[next++] = {static_cast<uint16_t>(previous), static_cast<uint16_t>(table[previous].length + 1),
                             static_cast<uint8_t>(string[0]), table[previous].first};
        }
        previous = code;
        if (next + early >= (1u << width) && width < 12) width++;
    }
}

// The Paeth predictor (whichever of a, b, c is nearest to p = a + b - c, in that order on ties).
inline int Paeth(int a, int b, int c) {
    const int pa = std::abs(b - c);
    const int pb = std::abs(a - c);
    const int pc = std::abs(a + b - 2 * c);
    const int bc = pb <= pc ? b : c;
    return (pa <= pb && pa <= pc) ? a : bc;
}

// One PNG row (filter types 0-4) into `row` from `raw`, which may start at or after `row` in the
// same buffer: each byte is read before the byte under it is written. False for an unknown type.
bool UnfilterBytes(uint8_t filter, const uint8_t* raw, const uint8_t* up, size_t rowBytes, size_t bpp, uint8_t* row) {
    const size_t lead = std::min(bpp, rowBytes);
    switch (filter) {
        case 0:
            std::memmove(row, raw, rowBytes);
            return true;
        case 1:
            std::memmove(row, raw, lead);
            for (size_t x = lead; x < rowBytes; x++) row[x] = static_cast<uint8_t>(raw[x] + row[x - bpp]);
            return true;
        case 2:
            for (size_t x = 0; x < rowBytes; x++) row[x] = static_cast<uint8_t>(raw[x] + up[x]);
            return true;
        case 3:
            for (size_t x = 0; x < lead; x++) row[x] = static_cast<uint8_t>(raw[x] + (up[x] >> 1));
            for (size_t x = lead; x < rowBytes; x++) {
                row[x] = static_cast<uint8_t>(raw[x] + ((row[x - bpp] + up[x]) >> 1));
            }
            return true;
        case 4:
            for (size_t x = 0; x < lead; x++) row[x] = static_cast<uint8_t>(raw[x] + up[x]);
            for (size_t x = lead; x < rowBytes; x++) {
                row[x] = static_cast<uint8_t>(raw[x] + Paeth(row[x - bpp], up[x], up[x - bpp]));
            }
            return true;
        default:
            return false;
    }
}

// PNG predictors 10-15: every row has its own filter type byte. In place.
StreamStatus UnpredictPng(std::string& data, size_t rowBytes, size_t bpp, const Asked& asked) {
    uint8_t* const base = reinterpret_cast<uint8_t*>(&data[0]);
    const size_t size = data.size();
    std::vector<uint8_t> zeros(std::min(rowBytes, size), 0);  // a row is as long as its data at most
    const uint8_t* up = zeros.data();
    size_t in = 0;
    size_t out = 0;
    size_t next = kAskedBytes;
    StreamStatus status = StreamStatus::Ok;
    while (in < size) {
        if (in >= next) {
            if (!asked()) {
                status = StreamStatus::Salvaged;
                break;
            }
            next = in + kAskedBytes;
        }
        const uint8_t filter = base[in];
        size_t n = rowBytes;
        if (size - in - 1 < rowBytes) {
            // A short last row is kept as far as it goes.
            n = size - in - 1;
            status = StreamStatus::Salvaged;
            if (n == 0) break;
        }
        uint8_t* const row = base + out;
        if (!UnfilterBytes(filter, base + in + 1, up, n, bpp, row)) {
            // An unknown filter type: the row as it stands.
            std::memmove(row, base + in + 1, n);
            status = StreamStatus::Salvaged;
        }
        up = row;
        in += 1 + n;
        out += n;
        if (n < rowBytes) break;
    }
    data.resize(out);
    return status;
}

// The bytes of one row (without a PNG filter byte) and of one pixel; false for a shape no image has.
bool RowShape(const Params& params, size_t& rowBytes, size_t& bpp) {
    const int bpc = params.bitsPerComponent;
    if (params.colors < 1 || params.colors > 32 || params.columns < 1 ||
        (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8 && bpc != 16)) {
        return false;
    }
    const size_t bitsPerPixel = static_cast<size_t>(params.colors) * static_cast<size_t>(bpc);
    const size_t bits = SaturatingMul(bitsPerPixel, static_cast<size_t>(params.columns));
    if (bits / 8 > kMaxRowBytes) return false;
    rowBytes = (bits + 7) / 8;
    bpp = std::max<size_t>(1, (bitsPerPixel + 7) / 8);
    return true;
}

} // namespace

Kind KindOf(std::string_view name) {
    static constexpr struct {
        std::string_view name;
        Kind kind;
    } kNames[] = {
        {"FlateDecode", Kind::Flate}, {"Fl", Kind::Flate}, {"LZWDecode", Kind::Lzw}, {"LZW", Kind::Lzw},
        {"ASCII85Decode", Kind::Ascii85}, {"A85", Kind::Ascii85}, {"ASCIIHexDecode", Kind::AsciiHex}, {"AHx", Kind::AsciiHex},
        {"RunLengthDecode", Kind::RunLength}, {"RL", Kind::RunLength}, {"Crypt", Kind::Crypt},
    };
    for (const auto& known : kNames) {
        if (known.name == name) return known.kind;
    }
    return Kind::Unknown;  // the image filters among them, whose data is copied as it is
}

StreamStatus Decode(Kind kind, const Params& params, std::string_view in, std::string& out, size_t limit, uint64_t& work,
                    const Asked& asked) {
    if (kind != Kind::Flate && kind != Kind::Lzw) {
        // These cost what they read, which the caller knows, and what they give.
        const StreamStatus status = kind == Kind::Ascii85 ? Ascii85(in, out, limit, asked)
                                    : kind == Kind::AsciiHex ? AsciiHex(in, out, limit, asked)
                                                             : RunLength(in, out, limit, asked);
        work = out.size();
        return status;
    }
    // 10 and above are PNG's predictors. TIFF's (2) is for images, whose data nothing here reads.
    const int predictor = params.predictor;
    const bool png = predictor >= 10;
    size_t rowBytes = 0;
    size_t bpp = 1;
    if (predictor == 2 || (png && !RowShape(params, rowBytes, bpp))) {
        out.clear();
        work = 0;
        return StreamStatus::Corrupt;
    }
    // PNG rows carry a filter byte each: the data before the predictor may be that much longer.
    size_t decodeLimit = limit;
    if (png) decodeLimit = SaturatingAdd(SaturatingAdd(limit, limit / rowBytes), rowBytes + 1);
    StreamStatus status = StreamStatus::Ok;
    if (kind == Kind::Flate) {
        const size_t bomb = SaturatingAdd(SaturatingMul(in.size(), kMaxFlateRatio), kFlateAllowance);
        switch (RayoMd::Inflate::InflateAll(in, out, std::min(decodeLimit, bomb), work, asked)) {
            case RayoMd::Inflate::Result::Ok: break;
            case RayoMd::Inflate::Result::Salvaged: status = StreamStatus::Salvaged; break;
            case RayoMd::Inflate::Result::TooLarge: status = StreamStatus::TooLarge; break;
            case RayoMd::Inflate::Result::Corrupt: return StreamStatus::Corrupt;
        }
    } else {
        status = Lzw(in, out, decodeLimit, params.earlyChange, asked);
        work = kLzwByte * out.size();
        if (status == StreamStatus::Corrupt) return status;
    }
    if (png) status = Worse(status, UnpredictPng(out, rowBytes, bpp, asked));
    if (out.size() > limit) {
        out.resize(limit);
        status = StreamStatus::TooLarge;
    }
    return status;
}

} // namespace RayoPdf::Filters
