// SPDX-License-Identifier: Apache-2.0

#pragma once

// The emoji of a PDF as glyphs of Type 3 fonts, the only ones a PDF has with colours of their own: a stream of operators for
// a painted glyph, its picture for one of a strike. A character code is an emoji whole, which its ToUnicode entry says, so
// that it is found and copied. A glyph is drawn once a process and font. Built at -Os.

#include "emoji.h"

#include <string>
#include <vector>

namespace TinyPdf::Internal {

struct EmojiFonts {
    std::vector<std::string> objects;   // the bodies of consecutive objects
    std::vector<int> fonts;             // the numbers of those that are fonts: /E1 and on
};

// The fonts of the emoji `emoji` has shown (EmojiSet::Shown), their first object to have the number `first`.
EmojiFonts MakeEmojiFonts(const EmojiSet& emoji, int first);

} // namespace TinyPdf::Internal
