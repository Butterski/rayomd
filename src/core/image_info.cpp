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

// The orientation an EXIF segment's first directory has, 0 for none: read entry by entry within `size`,
// following no offset but the directory's, so no file makes it loop.
uint8_t ExifOrientation(const unsigned char* p, size_t size) {
    if (size < 14 || std::memcmp(p, "Exif\0\0", 6) != 0) return 0;
    p += 6;
    size -= 6;
    const bool little = p[0] == 'I';
    if (p[0] != p[1] || (!little && p[0] != 'M')) return 0;
    const auto two = [&](size_t at) -> uint32_t { return little ? p[at] | static_cast<uint32_t>(p[at + 1]) << 8 : Big16(p + at); };
    const size_t directory = little ? two(4) | two(6) << 16 : Big32(p + 4);
    if (two(2) != 42 || directory > size - 2) return 0;
    size_t left = (size - directory - 2) / 12;
    if (left > two(directory)) left = two(directory);
    for (size_t at = directory + 2; left > 0; left--, at += 12) {
        if (two(at) != 0x0112) continue;
        const uint32_t value = two(at + 8);
        return two(at + 2) == 3 && value >= 1 && value <= 8 ? static_cast<uint8_t>(value) : 0;
    }
    return 0;
}

// The first frame header's size: markers are walked by their lengths from the start of image to
// the start of scan (which ends the header), fill bytes 0xFF skipped.
bool JpegSize(const unsigned char* p, size_t size, uint32_t& width, uint32_t& height, uint8_t& orientation) {
    bool exif = false;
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
        if (marker == 0xE1 && !exif) {
            const uint8_t told = ExifOrientation(p + at + 2, length - 2);
            if (told != 0) orientation = told;
            exif = told != 0;
        }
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
    uint8_t orientation = 1;
    return ImagePixelSize(bytes, width, height, orientation);
}

bool ImagePixelSize(std::string_view bytes, uint32_t& width, uint32_t& height, uint8_t& orientation) {
    orientation = 1;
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
    if (size >= 4 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) return JpegSize(p, size, width, height, orientation);
    if (size >= 10 && (std::memcmp(p, "GIF87a", 6) == 0 || std::memcmp(p, "GIF89a", 6) == 0)) {
        width = static_cast<uint32_t>(p[6]) | static_cast<uint32_t>(p[7]) << 8;
        height = static_cast<uint32_t>(p[8]) | static_cast<uint32_t>(p[9]) << 8;
        return width != 0 && height != 0;
    }
    return false;
}

} // namespace TinyPdf::Internal
