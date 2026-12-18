// SPDX-License-Identifier: Apache-2.0

#pragma once

// The pixel size of an image from its header, without decoding it: what a DOCX needs to size a
// picture that it stores as it is. Every read is bounds-checked: image files are untrusted.
// Built at -Os.

#include <cstdint>
#include <string_view>

namespace TinyPdf::Internal {

// The width and height in pixels of a PNG (its IHDR chunk), a JPEG (its first frame header, SOF0
// to SOF15 but the DHT, JPG and DAC markers among them) or a GIF (its logical screen), each at
// least 1; false for other bytes, a header cut short or a zero side.
bool ImagePixelSize(std::string_view bytes, uint32_t& width, uint32_t& height);

} // namespace TinyPdf::Internal
