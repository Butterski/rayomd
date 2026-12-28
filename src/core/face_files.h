// SPDX-License-Identifier: Apache-2.0
#pragma once

// Font files whose TrueType outlines the rasterizer of src/raster/ draws: DOCX's and PPTX's pictures
// (form_raster.h) and PNG pages (page_text.h), opened. Built at -Os.

#include "../common/file_io.h"
#include "../raster/sfnt.h"
#include "font_families.h"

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

// The font file at `path` (UTF-8), its face not opened; null for an empty path and a file that cannot be read (a regular
// file of at most kMaxFontBytes).
std::unique_ptr<FaceFile> OpenFontFile(const std::string& path);

// The first face of that file; null for one without TrueType outlines too.
std::unique_ptr<FaceFile> OpenFaceFile(const std::string& path);

// The regular face of the first of the system's families of `kind` that opens, and the paths of the family's
// faces (NextSystemFamily). Null, with no paths, when the system has none of them.
std::unique_ptr<FaceFile> OpenSystemFamily(FontKind kind, std::string (&paths)[kFaceStyles]);

} // namespace TinyPdf::Internal
