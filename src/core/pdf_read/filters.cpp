// SPDX-License-Identifier: Apache-2.0
// From RayoPDF (Apache-2.0, same authors), src/pdf/filters.cpp at commit 90736c6, cut to what pdf_page.cpp needs.
// A fix to either belongs in both.
// The general-purpose stream filters of ISO 32000-1 section 7.4 and the predictors of 7.4.4.4
//. The PNG row filters are forked from RayoMD src/core/png_filter.cpp at ef106ca
// (UnfilterBytes, Paeth; Apache-2.0, same author), generalized to any bytes per pixel and to
// unfiltering in place.
#include "filters.h"

#include "../inflate.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace RayoPdf::Filters {
namespace {

// A Flate stream inflating more than this many times its size is a bomb; past it the output is
// cut as at the limit.
constexpr size_t kMaxFlateRatio = 1000;
constexpr size_t kFlateAllowance = size_t(64) << 10;
// The work of a byte that LZW gives, as the budget counts it.
constexpr uint64_t kLzwByte = 4;
// Predictor rows longer than this are no image a PDF holds.
constexpr size_t kMaxRowBytes = size_t(1) << 28;

bool IsWhite(unsigned char c) { return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32; }

int HexDigit(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

size_t SaturatingAdd(size_t a, size_t b) { return a > SIZE_MAX - b ? SIZE_MAX : a + b; }
size_t SaturatingMul(size_t a, size_t b) { return b != 0 && a > SIZE_MAX / b ? SIZE_MAX : a * b; }

// The status of a decoder that stopped at bad data: what came before is kept when there is any.
StreamStatus Stopped(const std::string& out) { return out.empty() ? StreamStatus::Corrupt : StreamStatus::Salvaged; }

StreamStatus Ascii85(std::string_view in, std::string& out, size_t limit) {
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

StreamStatus AsciiHex(std::string_view in, std::string& out, size_t limit) {
    out.clear();
    out.reserve(std::min(limit, in.size() / 2 + 1));
    int high = -1;
    for (size_t i = 0; i < in.size(); i++) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        if (c == '>') break;
        if (IsWhite(c)) continue;
        const int d = HexDigit(c);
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

// RunLength (ISO 32000-1 section 7.4.5), resumable: Run appends output a piece at a time.
class RunLengthReader {
public:
    void Start(std::string_view in, size_t limit) {
        in_ = in;
        limit_ = limit;
        i_ = 0;
        total_ = 0;
        ended_ = false;
        status_ = StreamStatus::Ok;
    }

    // Appends output to `out` until it has grown by at least `chunk` bytes or the data ends;
    // false once it has ended (Status then set).
    bool Run(std::string& out, size_t chunk) {
        const size_t start = out.size();
        while (!ended_ && out.size() - start < chunk) Step(out);
        return !ended_;
    }

    StreamStatus Status() const { return status_; }

private:
    void End(StreamStatus status) {
        ended_ = true;
        status_ = status;
    }

    // One run.
    void Step(std::string& out) {
        if (i_ >= in_.size()) return End(StreamStatus::Ok);  // no end-of-data byte: the data ends with the stream
        const unsigned length = static_cast<unsigned char>(in_[i_++]);
        if (length == 128) return End(StreamStatus::Ok);
        if (length < 128) {
            size_t n = length + 1;
            const bool truncated = n > in_.size() - i_;
            if (truncated) n = in_.size() - i_;
            if (total_ + n > limit_) {
                out.append(in_.data() + i_, limit_ - total_);
                return End(StreamStatus::TooLarge);
            }
            out.append(in_.data() + i_, n);
            total_ += n;
            i_ += n;
            if (truncated) End(Stopped());
            return;
        }
        if (i_ >= in_.size()) return End(Stopped());
        const size_t n = 257 - length;
        if (total_ + n > limit_) {
            out.append(limit_ - total_, in_[i_]);
            return End(StreamStatus::TooLarge);
        }
        out.append(n, in_[i_++]);
        total_ += n;
    }

    // The status of a decoder that stopped at bad data: what came before is kept when there is any.
    StreamStatus Stopped() const { return total_ == 0 ? StreamStatus::Corrupt : StreamStatus::Salvaged; }

    std::string_view in_;
    size_t limit_ = 0;
    size_t i_ = 0;
    size_t total_ = 0;
    bool ended_ = false;
    StreamStatus status_ = StreamStatus::Ok;
};

StreamStatus RunLength(std::string_view in, std::string& out, size_t limit) {
    out.clear();
    RunLengthReader reader;
    reader.Start(in, limit);
    reader.Run(out, SIZE_MAX);
    return reader.Status();
}

// LZW with 9 to 12-bit codes (ISO 32000-1 section 7.4.4.2): 256 clears the table, 257 ends the
// data; with EarlyChange 1 the code width grows one code early. Resumable, as RunLengthReader.
class LzwReader {
public:
    void Start(std::string_view in, size_t limit, int earlyChange) {
        in_ = in;
        limit_ = limit;
        early_ = earlyChange == 0 ? 0 : 1;
        table_.resize(4096);
        for (unsigned c = 0; c < 256; c++) table_[c] = {0, 1, static_cast<uint8_t>(c), static_cast<uint8_t>(c)};
        next_ = 258;
        width_ = 9;
        previous_ = -1;
        bits_ = 0;
        have_ = 0;
        i_ = 0;
        total_ = 0;
        ended_ = false;
        status_ = StreamStatus::Ok;
    }

    bool Run(std::string& out, size_t chunk) {
        const size_t start = out.size();
        while (!ended_ && out.size() - start < chunk) Step(out);
        return !ended_;
    }

    StreamStatus Status() const { return status_; }

private:
    struct Code {
        uint16_t prefix;
        uint16_t length;
        uint8_t last;
        uint8_t first;
    };

    void End(StreamStatus status) {
        ended_ = true;
        status_ = status;
    }

    // One code.
    void Step(std::string& out) {
        while (have_ < width_ && i_ < in_.size()) {
            bits_ = (bits_ << 8) | static_cast<unsigned char>(in_[i_++]);
            have_ += 8;
        }
        if (have_ < width_) return End(StreamStatus::Ok);  // no end-of-data code: the data ends with the stream
        const unsigned code = (bits_ >> (have_ - width_)) & ((1u << width_) - 1);
        have_ -= width_;
        if (code == 256) {
            next_ = 258;
            width_ = 9;
            previous_ = -1;
            return;
        }
        if (code == 257) return End(StreamStatus::Ok);
        if (code > next_ || (code == next_ && previous_ < 0)) {
            return End(total_ == 0 ? StreamStatus::Corrupt : StreamStatus::Salvaged);
        }
        // The string of `code`; for the code being defined, the previous string plus its first byte.
        const bool defining = code == next_;
        const unsigned source = defining ? static_cast<unsigned>(previous_) : code;
        const size_t length = table_[source].length + (defining ? 1 : 0);
        const size_t at = out.size();
        out.resize(at + length);
        char* const p = &out[0] + at;
        size_t k = table_[source].length;
        if (defining) p[k] = static_cast<char>(table_[source].first);
        for (unsigned c = source; k > 0; c = table_[c].prefix) p[--k] = static_cast<char>(table_[c].last);
        if (total_ + length > limit_) {
            out.resize(at + (limit_ - total_));
            return End(StreamStatus::TooLarge);
        }
        total_ += length;
        if (previous_ >= 0 && next_ < 4096) {
            const uint8_t first = static_cast<uint8_t>(p[0]);
            table_[next_] = {static_cast<uint16_t>(previous_), static_cast<uint16_t>(table_[previous_].length + 1),
                             first, table_[previous_].first};
            next_++;
        }
        previous_ = static_cast<int>(code);
        if (next_ + early_ >= (1u << width_) && width_ < 12) width_++;
    }

    std::string_view in_;
    size_t limit_ = 0;
    unsigned early_ = 1;
    std::vector<Code> table_;
    unsigned next_ = 258;
    unsigned width_ = 9;
    int previous_ = -1;
    uint32_t bits_ = 0;
    unsigned have_ = 0;
    size_t i_ = 0;
    size_t total_ = 0;
    bool ended_ = false;
    StreamStatus status_ = StreamStatus::Ok;
};

StreamStatus Lzw(std::string_view in, std::string& out, size_t limit, int earlyChange) {
    out.clear();
    LzwReader reader;
    reader.Start(in, limit, earlyChange);
    reader.Run(out, SIZE_MAX);
    return reader.Status();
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
StreamStatus UnpredictPng(std::string& data, size_t rowBytes, size_t bpp) {
    uint8_t* const base = reinterpret_cast<uint8_t*>(&data[0]);
    const size_t size = data.size();
    std::vector<uint8_t> zeros(std::min(rowBytes, size), 0);  // a row is as long as its data at most
    const uint8_t* up = zeros.data();
    size_t in = 0;
    size_t out = 0;
    StreamStatus status = StreamStatus::Ok;
    while (in < size) {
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

StreamStatus Worse(StreamStatus a, StreamStatus b) {
    const auto rank = [](StreamStatus s) {
        switch (s) {
            case StreamStatus::Ok: return 0;
            case StreamStatus::Salvaged: return 1;
            case StreamStatus::Unsupported: return 2;
            case StreamStatus::TooLarge: return 3;
            case StreamStatus::Corrupt: return 4;
            case StreamStatus::NotStream: return 5;
        }
        return 5;
    };
    return rank(a) >= rank(b) ? a : b;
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

StreamStatus Decode(Kind kind, const Params& params, std::string_view in, std::string& out, size_t limit, uint64_t& work) {
    const uint64_t allowed = work;
    work = 0;
    switch (kind) {
        // These cost what they read, which the caller knows, and what they give.
        case Kind::Ascii85:
        case Kind::AsciiHex:
        case Kind::RunLength: {
            const StreamStatus status = kind == Kind::Ascii85 ? Ascii85(in, out, limit)
                                        : kind == Kind::AsciiHex ? AsciiHex(in, out, limit)
                                                                 : RunLength(in, out, limit);
            work = out.size();
            return status;
        }
        case Kind::Flate:
        case Kind::Lzw: break;
        default:
            out.assign(in.data(), in.size());
            return StreamStatus::Unsupported;
    }
    // 10 and above are PNG's predictors. TIFF's (2) is for images, whose data nothing here reads.
    const int predictor = params.predictor;
    const bool png = predictor >= 10;
    size_t rowBytes = 0;
    size_t bpp = 1;
    if (predictor == 2 || (png && !RowShape(params, rowBytes, bpp))) {
        out.clear();
        return StreamStatus::Corrupt;
    }
    // PNG rows carry a filter byte each: the data before the predictor may be that much longer.
    size_t decodeLimit = limit;
    if (png) decodeLimit = SaturatingAdd(SaturatingAdd(limit, limit / rowBytes), rowBytes + 1);
    StreamStatus status = StreamStatus::Ok;
    if (kind == Kind::Flate) {
        const size_t bomb = SaturatingAdd(SaturatingMul(in.size(), kMaxFlateRatio), kFlateAllowance);
        work = allowed;
        switch (RayoMd::Inflate::InflateAll(in, out, std::min(decodeLimit, bomb), work)) {
            case RayoMd::Inflate::Result::Ok: break;
            case RayoMd::Inflate::Result::Salvaged: status = StreamStatus::Salvaged; break;
            case RayoMd::Inflate::Result::TooLarge: status = StreamStatus::TooLarge; break;
            case RayoMd::Inflate::Result::Corrupt: return StreamStatus::Corrupt;
        }
    } else {
        status = Lzw(in, out, decodeLimit, params.earlyChange);
        work = kLzwByte * out.size();
        if (status == StreamStatus::Corrupt) return status;
    }
    if (png) status = Worse(status, UnpredictPng(out, rowBytes, bpp));
    if (out.size() > limit) {
        out.resize(limit);
        status = StreamStatus::TooLarge;
    }
    return status;
}

} // namespace RayoPdf::Filters
