// SPDX-License-Identifier: Apache-2.0

#pragma once

// Where the common systems keep the font families that look like the PDF's standard fonts: what a deck whose
// text those cannot show is set in (slides.h), and what PNG pages and pictures draw them in (face_files.h).
// Built at -Os.

#include <cstddef>
#include <cstdint>
#include <string>

namespace TinyPdf::Internal {

enum FaceStyle : size_t { kRegularFace, kBoldFace, kItalicFace, kBoldItalicFace, kFaceStyles };
enum class FontKind : uint8_t { Sans, Serif, Mono };

// The files of a family of `kind` the system has, from place `next` of the list on, those that look like
// Helvetica, Times or Courier first (Liberation, Arial and its fellows): regular, bold, italic, bold italic,
// empty for one that is not there; of a monospaced one the regular alone. `next` moves past it, for the one
// after. False, with nothing changed but `next`, when there is none.
bool NextSystemFamily(FontKind kind, size_t& next, std::string (&paths)[kFaceStyles]);
// The first of them.
inline bool FindSystemFamily(FontKind kind, std::string (&paths)[kFaceStyles]) {
    size_t next = 0;
    return NextSystemFamily(kind, next, paths);
}

} // namespace TinyPdf::Internal
