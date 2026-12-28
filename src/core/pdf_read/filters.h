// SPDX-License-Identifier: Apache-2.0
// From RayoPDF (Apache-2.0, same authors), src/pdf/filters.h at commit 90736c6, cut to what pdf_page.cpp needs.
// A fix to either belongs in both.
// Stream filters (ISO 32000-1 section 7.4): the general-purpose ones decoded here, image-only ones
// recognised and left to the image writer. Every decoder is bounded by an output limit, never
// reads past its input, and salvages: data decoded before a corrupt or truncated point is kept.
#pragma once

#include "../inflate.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace RayoPdf {

// From the best to the worst (Worse).
enum class StreamStatus : uint8_t {
    Ok,
    Salvaged,     // decoding stopped at corrupt or truncated data; the output before it is kept
    Unsupported,  // a filter not decoded here (an image filter, Brotli, an unknown name); the
                  // output holds the data as it stands before that filter
    TooLarge,     // the output would pass the limit; the output is cut at the limit
    Corrupt,      // nothing usable
    NotStream,    // the value is no stream
};

inline StreamStatus Worse(StreamStatus a, StreamStatus b) { return std::max(a, b); }

namespace Filters {

enum class Kind : uint8_t {
    Flate,      // FlateDecode, Fl
    Lzw,        // LZWDecode, LZW
    Ascii85,    // ASCII85Decode, A85
    AsciiHex,   // ASCIIHexDecode, AHx
    RunLength,  // RunLengthDecode, RL
    Crypt,      // Crypt: its data is as it stands, as encrypted files are refused
    Unknown,    // an image filter (DCT, JPX, JBIG2, CCITT), Brotli or no name of a filter
};

// The filter a /Filter name (full or abbreviated) names.
Kind KindOf(std::string_view name);

// /DecodeParms of Flate and LZW: the predictor (1 none, 2 TIFF, 10-15 PNG) and its image shape.
struct Params {
    int predictor = 1;
    int colors = 1;            // 1 to 32
    int bitsPerComponent = 8;  // 1, 2, 4, 8 or 16
    int columns = 1;
    int earlyChange = 1;       // LZW only
};

// Decodes `in` with one filter, not Crypt or Unknown, into `out` (replaced), at most `limit` bytes. `work` is what decoding
// may cost, and becomes what it did (budget.h), whatever is left of the output; reading `in` once is not counted.
// `asked` may end it on the way.
StreamStatus Decode(Kind kind, const Params& params, std::string_view in, std::string& out, size_t limit, uint64_t& work,
                    const RayoMd::Inflate::Asked& asked = {});

// One filter of a stream's /Filter with its /DecodeParms.
struct Stage {
    Kind kind = Kind::Unknown;
    Params params;
};

} // namespace Filters
} // namespace RayoPdf
