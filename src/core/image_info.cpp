// SPDX-License-Identifier: Apache-2.0

#include "image_info.h"

#include <cstring>

namespace TinyPdf::Internal {
namespace {

uint32_t Big16(const unsigned char* p) {
    return static_cast<uint32_t>(p[0]) << 8 | p[1];
}

uint32_t Big32(const unsigned char* p) {
    return Big16(p) << 16 | Big16(p + 2);
}

// The first frame header's size: markers are walked by their lengths from the start of image to
// the start of scan (which ends the header), fill bytes 0xFF skipped.
bool JpegSize(const unsigned char* p, size_t size, uint32_t& width, uint32_t& height) {
    size_t at = 2;
    while (at + 1 < size) {
        if (p[at] != 0xFF) return false;
        const unsigned char marker = p[at + 1];
        if (marker == 0xFF) {
            at++;
            continue;
        }
        at += 2;
        // Markers without a segment: TEM and the restart markers.
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
        if (marker == 0xD8 || marker == 0xD9 || marker == 0xDA || at + 2 > size) return false;
        const size_t length = Big16(p + at);
        if (length < 2 || at + length > size) return false;
        const bool frame = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
        if (frame) {
            if (length < 7) return false;
            height = Big16(p + at + 3);
            width = Big16(p + at + 5);
            return width != 0 && height != 0;
        }
        at += length;
    }
    return false;
}

} // namespace

bool ImagePixelSize(std::string_view bytes, uint32_t& width, uint32_t& height) {
    const auto* p = reinterpret_cast<const unsigned char*>(bytes.data());
    const size_t size = bytes.size();
    width = height = 0;
    if (size >= 24 && std::memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0) {
        if (std::memcmp(p + 12, "IHDR", 4) != 0) return false;
        width = Big32(p + 16);
        height = Big32(p + 20);
        // PNG's sides are at most 2^31 - 1.
        return width != 0 && height != 0 && width < 0x80000000u && height < 0x80000000u;
    }
    if (size >= 4 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) return JpegSize(p, size, width, height);
    if (size >= 10 && (std::memcmp(p, "GIF87a", 6) == 0 || std::memcmp(p, "GIF89a", 6) == 0)) {
        width = static_cast<uint32_t>(p[6]) | static_cast<uint32_t>(p[7]) << 8;
        height = static_cast<uint32_t>(p[8]) | static_cast<uint32_t>(p[9]) << 8;
        return width != 0 && height != 0;
    }
    return false;
}

} // namespace TinyPdf::Internal
