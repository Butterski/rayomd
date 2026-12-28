// SPDX-License-Identifier: Apache-2.0

#pragma once

// Where the common systems keep the font families that look like the PDF's standard fonts: what a deck whose
// text those cannot show is set in (slides.h), and what PNG pages and pictures draw them in (face_files.h).
// Also where they have fonts for scripts that run from the right, and any others. Built at -Os.

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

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

// The next font that has letters of scripts that run from the right, from place `next` of the list on, which moves past it;
// many have no Latin ones. It may not be there. Empty behind the last.
std::string NextScriptFont(size_t& next);

// The same for fonts with emoji in colour.
std::string NextEmojiFont(size_t& next);

#ifndef _WIN32
// The fonts in the folders where systems and users have them, for text no known one shows.
class FontFolders {
public:
    // At most the first 20,000 entries of those folders, which are entered (not through links), unreadable ones passed over.
    // Names with one of `wanted` suit better.
    explicit FontFolders(std::initializer_list<const char*> wanted);
    // The one whose name suits best as a regular text font, of equals the first found, and then the next; null behind the last.
    const std::string* Next();

private:
    std::vector<std::string> paths_;
    std::vector<int> scores_;
};
#endif

} // namespace TinyPdf::Internal
