// SPDX-License-Identifier: Apache-2.0
#pragma once

// Font files whose TrueType outlines the rasterizer of src/raster/ draws: DOCX's and PPTX's pictures
// (form_raster.h) and PNG pages (page_text.h). Where the common systems keep faces that look like the
// PDF's standard fonts, and one opened. Built at -Os.

#include "../common/file_io.h"
#include "../raster/sfnt.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace TinyPdf::Internal {

// A face of a font file, mapped read-only where the system maps files (as the PDF's fonts are: only
// the pages the glyphs drawn lie on are read), else read whole; with the file's path and its stamp,
// which tell one face from another from build to build.
struct FaceFile {
    FaceFile() = default;
    FaceFile(const FaceFile&) = delete;
    FaceFile& operator=(const FaceFile&) = delete;
    ~FaceFile();

    const uint8_t* data = nullptr;
    size_t size = 0;
    bool mapped = false;
    std::string owned;
    RayoMd::Raster::FontFace face;
    std::string path;
    RayoMd::File::Stamp stamp;
};

// The first face of the font file at `path` (UTF-8); null for an empty path, a file that cannot be read
// (a regular file of at most kMaxFontBytes) and one without TrueType outlines.
std::unique_ptr<FaceFile> OpenFaceFile(const std::string& path);

// The regular face of the first of the system's sans families that opens, Helvetica's look first
// (Liberation Sans, Arial), and the paths of the family's faces: regular, bold, italic, bold italic,
// which need not all be there. Null, with no paths, when the system has none of them.
enum FaceStyle : size_t { kRegularFace, kBoldFace, kItalicFace, kBoldItalicFace, kFaceStyles };
std::unique_ptr<FaceFile> OpenSystemSans(std::string (&paths)[kFaceStyles]);
// A monospaced face, Courier's advances first (Liberation Mono, Courier New); null when there is none.
std::unique_ptr<FaceFile> OpenSystemMono();

} // namespace TinyPdf::Internal
