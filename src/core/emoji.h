// SPDX-License-Identifier: Apache-2.0

#pragma once

// Emoji in the colours of the system's emoji font, on PDF and PNG pages and slides (docs/development/native_emoji.md).
//
// Before a document is parsed, each of its emoji is written as a mark, "$\x04N$" with N in control characters (kEmojiMark in
// inline_markdown.h). Its dollar signs are kMarkSign until the parser begins, so that what else looks for formulas, as Obsidian's
// comments and tags or a deck's pictures do, pairs none of them. The parser takes a mark for a formula, the renderers lay that out as the box a formula is
// (InlinePictures in math_layout.h), and the box is filled with one character of a Type 3 font, /E1 and on
// (emoji_fonts.h), or with pixels (color_tile.h). So one hook serves paragraphs, headings, lists, tables, quotes, notes and
// slides, and the text around an emoji keeps its font.
//
// A mark is read on no page: one in a place that takes no formula, or that is painted as text after all, is found
// (NoteText, Settle), and the document is built again with what stood there. Built at -Os; in a build with RAYOMD_EMOJI=OFF
// nothing here is called, and emoji.cpp is left out.

#include "color_font.h"
#include "embeds.h"
#include "math_layout.h"
#include "shaping.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal {

constexpr size_t kMaxEmojiBytes = 128;      // of one emoji: more than three times the longest of Unicode's
// The end of the emoji that begins at text[at], or `at`: a sequence of UTS #51 (one with a skin tone, joined ones, a flag, a
// keycap) that is shown as a picture, by itself or as U+FE0F asks. U+FE0E asks for text. It reads kMaxEmojiBytes at most.
size_t EmojiEnd(std::string_view text, size_t at);
// Whether `text` has any, as it is or as a character reference ("&#128640;").
bool HasEmoji(std::string_view text);
// Whether `text` has a mark's character (kEmojiMark) of its own, as it is or as the reference "&#4;".
bool TypesMark(std::string_view text);
// Finds the glyphs of emoji by the sequences of a font (its GSUB table), and which emoji are pictures.
class EmojiShaper {
public:
    explicit EmojiShaper(const ColorFont& font);
    // Those of one emoji: one where the font has the sequence, else those of its parts. False, and none, for one that stays
    // text: the font lacks a part of it or has it as nothing that can be drawn, or the glyphs met so far took too much.
    bool Shape(std::string_view emoji, std::vector<uint16_t>& glyphs);

private:
    bool Drawable(uint16_t glyph);

    const ColorFont& font_;
    Shaper shaper_;
    std::vector<bool> met_;             // by glyph: whether `work_` has it
    uint64_t work_ = 0;                 // that measuring the glyphs has taken
};

// The font for emoji: what the environment variable RAYOMD_EMOJI_FONT names, else the first of the system's that has
// colours this can draw. Looked for once in a process; null for none.
const ColorFont* EmojiFont();
// For tests, which are not to depend on the system's: this font from now on, or none for null. Not while anything is built.
void SetEmojiFont(const ColorFont* font);

// The emoji of one build.
class EmojiSet final : public InlinePictures {
public:
    static constexpr size_t kCodes = 255;       // of a font

    struct Shape {
        std::string text;       // the emoji in the source; empty for a further glyph of one that has several
        uint16_t glyph;
        int32_t code;           // its place in Shown, -1 before it is
    };

    explicit EmojiSet(const ColorFont& font) : font_(font), shaper_(font) {}

    const ColorFont& Font() const { return font_; }
    const std::vector<Shape>& Glyphs() const { return shapes_; }
    // The glyphs on the pages, numbers of Glyphs, in the order of their codes: kCodes a font.
    const std::vector<uint32_t>& Shown() const { return shown_; }

    // Forgets the marks of the last build, but not which emoji stay text.
    void Restart();
    // `markdown`, which types none (TypesMark), with its emoji as marks, but for those in code, addresses and tags;
    // whether there are any. Of a book's files one after the other.
    bool Mark(std::string_view markdown, std::string& out) override;
    // The same of a document and the notes it embeds, whose texts in `embeds`, a copy of its set, are marked in place.
    bool Mark(const std::string& markdown, std::string& out, EmbedSet& embeds);
    // Finds marks in what a build painted as text, `wide` in codes of two bytes, or has as the address of a link.
    void NoteText(std::string_view painted, bool wide);
    // Whether all marks so far became boxes and none was painted.
    bool Whole() const;
    // After a build. Whole: none is left. Again: some emoji are text from now on, and the document is to be built once more.
    // Lost: a mark was painted that cannot be told.
    enum class Outcome : uint8_t { Whole, Again, Lost };
    Outcome Settle();

    // InlinePictures
    bool Measure(std::string_view mark, uint32_t& picture, double& width) override;
    void Show(std::string& content, uint32_t picture, double size, double x, double baseline) override;
    std::string_view TextOf(std::string_view mark) const override;

private:
    struct Placed {
        uint32_t shape;
        uint32_t emoji;         // which of the source's it is, counted from the first
        bool boxed;
    };
    struct Marker;

    size_t NumberOf(std::string_view mark) const;       // SIZE_MAX for what is no mark
    bool Put(std::string_view emoji, std::string& out);
    const std::vector<uint32_t>& ShapesOf(std::string_view emoji);

    const ColorFont& font_;
    std::vector<Shape> shapes_;
    EmojiShaper shaper_;
    std::unordered_map<std::string, std::vector<uint32_t>> known_;     // an emoji's shapes, none for one that is text
    std::vector<uint32_t> shown_;
    std::vector<Placed> marks_;         // by their numbers
    std::vector<bool> text_;            // by the source's emoji: those that stay text
    uint32_t met_ = 0;                  // of those, in this build
    bool lost_ = false;
};

} // namespace TinyPdf::Internal
