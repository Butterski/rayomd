// SPDX-License-Identifier: Apache-2.0

#pragma once

// Where the common systems keep a serif family: what a deck in a serif theme is set in where Times will not
// do (slides.h), and what PNG pages draw Times in (page_text.h). Built at -Os.

#include <cstddef>
#include <string>

namespace TinyPdf::Internal {

enum FaceStyle : size_t { kRegularFace, kBoldFace, kItalicFace, kBoldItalicFace, kFaceStyles };

// The files of the first serif family the system has, Times' look first (Liberation Serif, Times New Roman):
// regular, bold, italic, bold italic, empty for one that is not there. False when it has none of them.
bool FindSystemSerif(std::string (&paths)[kFaceStyles]);

} // namespace TinyPdf::Internal
