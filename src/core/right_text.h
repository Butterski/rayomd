// SPDX-License-Identifier: Apache-2.0

#pragma once

// Text that runs from the right, alone or among text that runs from the left, on PDF and PNG pages
// (docs/development/native_rtl.md). The renderers break and paint strings of codes, each a glyph and a width of a font, from
// the left. This makes such codes of a paragraph, one for each character, in the order they are read: a cluster of letters
// in the forms that join it, with its marks (shaping.h), is drawn by one of its codes, the others draw nothing, so that a
// reader of the PDF finds every character once. The renderers break the codes into lines as those of any text; then each
// line is put in the order it is seen in, by the levels of the Unicode Bidirectional Algorithm (bidi.h). A character that
// stands for itself is its own code, others get one that no character of the build has. One for a build; built at -Os.

#include "bidi.h"
#include "shaping.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// Numbers for keys of 32-bit values, by what they hold.
class KeyIndex {
public:
    static constexpr uint32_t kNew = 0xFFFFFFFF;
    // The number that `key` was given (Set), or kNew the first time it is asked for: the next Set gives it one.
    uint32_t Find(const uint32_t* key, size_t size);
    void Set(uint32_t number) { entries_[last_].number = number; }

private:
    struct Entry {
        uint32_t hash;
        uint32_t begin, size;    // of keys_
        uint32_t number;
    };
    void Grow();

    std::vector<uint32_t> keys_;     // one after another
    std::vector<Entry> entries_;
    std::vector<uint32_t> slots_;    // open addressing, a power of two: an entry's place plus one, 0 for none
    size_t last_ = 0;
};

class RightText {
public:
    // The fonts: the document's own by their bold (1) and italic (2) bits, one for the scripts that run from the right, a
    // deck's monospaced one, and others, each for characters that those before it lack.
    static constexpr uint8_t kScriptFace = 4, kMonoFace = 5, kOtherFace = 6;
    static constexpr size_t kFaces = 8;

    struct Face {
        ShapeFont shape;
        uint16_t unitsPerEm = 1000;
        uint16_t* glyphs = nullptr;    // by code: of a copy of the font that this build may write to, not what `shape` reads; null for no face
    };

    // `source`: all that the build shows, which outlives this.
    explicit RightText(std::string_view source);
    ~RightText();
    RightText(const RightText&) = delete;
    RightText& operator=(const RightText&) = delete;

    // The language of the text, a BCP 47 tag, before its faces: fonts have other forms for some, as Urdu's of 4, 6 and 7.
    void SetLanguage(std::string_view language);
    void SetFace(uint8_t number, const Face& face) {
        faces_[number] = face;
        faces_[number].shape.language = language_;
    }

    // Whether `text` is shown as it is where it runs from the left.
    bool Plain(std::wstring_view text) const;

    // ---- A paragraph: its pieces in the order they are read, then Resolve.
    void Begin(bool fromRight);
    // Text of one style. `code` runs from the left, whatever is around it; so does the text of a link, all of it, that has
    // no letter from the right: `link` begins one, `goesOn` is more of the one before.
    enum : uint8_t { kCode = 1, kLink = 2, kGoesOn = 4 };
    void Add(std::wstring_view text, uint8_t face, uint8_t kind = 0);
    // Something else on the line, as a formula, which takes the place a character like `like` would.
    void AddBox(uint32_t like);
    void Resolve();
    std::wstring_view Codes(size_t piece) const { return std::wstring_view(codes_).substr(pieces_[piece].codes, pieces_[piece].codesEnd - pieces_[piece].codes); }
    // The level of each of them, and of the signs of direction, which show nothing but stand between what is beside them (an
    // isolate's too, around code): for a line put in order without those below.
    const uint8_t* Levels(size_t piece) const { return levels_.data() + pieces_[piece].codes; }
    struct Sign {
        uint32_t before;        // the code it stands before, counted from the first of the paragraph's
        uint8_t level;
    };
    const std::vector<Sign>& Signs() const { return signs_; }
    uint32_t CodesBefore(size_t piece) const { return pieces_[piece].codes; }
    bool FromRight() const { return fromRight_; }

    // ---- Its lines, in order: what each has of the pieces' codes, words a blank apart, and boxes; then EndLine.
    struct Part {
        uint32_t tag;
        uint32_t begin, end;    // of Shown
        bool blank;             // the blanks a piece began with (`apart`), which its style does not reach
        bool fromRight;         // with `byWay`: its codes stand backwards
        uint32_t first;         // of the line's codes as they are read, its first
    };
    void Put(std::wstring_view codes, uint32_t tag, bool apart = false);
    void PutBox(uint32_t tag);
    // Blanks that begin a line and are none of the paragraph's.
    void PutBlanks(size_t count, uint32_t tag);
    // The line as it is painted, valid until the next Put: from the left, or with `mirrored` the parts from the right; the
    // codes of a part always from the left. With `byWay` no part has codes of two levels.
    const std::vector<Part>& EndLine(bool mirrored, bool byWay = false);
    std::wstring_view Shown(const Part& part) const { return std::wstring_view(shown_).substr(part.begin, part.end - part.begin); }

    // A line alone, from the left as it is seen: `base` 0, 1 or Bidi::kAuto.
    std::wstring Line(std::wstring_view text, uint8_t face, uint8_t base);

    // ---- The codes, for the fonts of the PDF
    struct Glyph {              // of a face, drawn from the code's place, in the font's units
        uint16_t id;
        int16_t x, y;
    };
    struct Code {
        uint32_t character;
        uint32_t glyphs;
        uint16_t glyphCount;
        uint16_t width;         // 1/1000 em, as what is drawn above and below the baseline
        int16_t top, bottom;
        uint8_t face;
    };
    // What a reader of the PDF finds in `codes`, a stretch of a line: its characters in the order they are read.
    std::wstring Read(std::wstring_view codes) const;
    // Whether letters among them run from the right.
    bool ShowsFromRight(std::wstring_view codes) const;
    // Which way each code of a line goes by its letter: 1 from the right; signs as the letter before them.
    void WaysOf(std::wstring_view codes, std::vector<uint8_t>& ways) const;
    // How high the letters of the last paragraph are, from the lowest to the highest, in 1/1000 em, and how far below the
    // baseline those of `codes` reach.
    int Height() const { return top_ - bottom_; }
    int Top() const { return top_; }
    int Depth(std::wstring_view codes) const;
    // The code of a blank that `face` shows as wide as one of `own`: between words in `face`, which stay in one stretch with it.
    wchar_t Blank(uint8_t face, uint8_t own);
    // The face that shows a code of text in `face`.
    uint8_t FaceOf(wchar_t code, uint8_t face) const {
        const Code* const made = Find(static_cast<uint16_t>(code));
        return made != nullptr ? made->face : face;
    }
    // Null for a code that is its character's own.
    const Code* Find(uint16_t code) const { return slots_ != nullptr && slots_[code] != 0 ? &made_[slots_[code] - 1u] : nullptr; }
    const Glyph* GlyphsOf(const Code& code) const { return glyphs_.data() + code.glyphs; }
    // Glyphs of a face that its font does not have, for codes that draw nothing, several glyphs, or one with another width:
    // `glyph` is the font's glyph count and on. Null for the font's own.
    const Code* Built(uint8_t face, uint32_t glyph) const {
        const uint32_t index = glyph - faces_[face].shape.glyphCount;
        return index < built_[face].size() ? Find(built_[face][index]) : nullptr;
    }

    uint16_t UnitsPerEm(uint8_t face) const { return faces_[face].unitsPerEm; }

    uint32_t missing = 0;             // marks that no font has, which are not shown, and characters shown as '?'
    std::vector<uint16_t> lacked;     // those characters, which another font may have

private:
    static constexpr uint32_t kBox = 0xFFFC;
    struct Piece {
        uint32_t first, last;         // of chars_
        uint32_t codes, codesEnd;     // of codes_
        uint32_t open, close;         // the places in marked_ of the signs before and behind it plus one, 0 for none
        uint8_t face;
        uint8_t kind;
        bool box;
    };
    struct FreeSlots {
        void operator()(uint16_t* slots) const;
    };

    bool Reserved(uint32_t c) const;
    uint8_t FaceFor(uint32_t c) const;
    uint32_t CharacterOf(wchar_t code) const {
        const Code* const made = Find(static_cast<uint16_t>(code));
        return made != nullptr ? made->character : static_cast<uint16_t>(code);
    }
    uint16_t GlyphOf(uint8_t face, uint32_t c) const;
    uint16_t WidthOf(uint8_t face, uint16_t glyph) const;
    uint32_t Neighbour(size_t at, bool before) const;
    const uint8_t* FindLevels();
    bool NeedsMarks() const;
    bool RunsApart(size_t first, size_t last) const;
    void AddStretches(size_t begin, size_t end, uint32_t tag, bool& apart);
    // What these append to codes_:
    void AddWord(size_t begin, size_t end, bool fromRight);
    void ShapePart(size_t begin, size_t end, uint8_t face, bool fromRight);
    void AddCluster(const uint32_t* text, size_t size, const ShapedGlyph* glyphs, size_t count, uint8_t face, bool fromRight);
    void AddCharacter(uint32_t c, bool fromRight);
    void AddRaw(uint32_t c);
    void AddMade(uint8_t face, uint32_t width, uint32_t c, const Glyph* glyphs, size_t count);
    uint32_t Make(uint8_t face, uint32_t width, uint32_t c, const Glyph* glyphs, size_t count);
    uint32_t NextCode();

    const std::string_view source_;
    uint32_t language_ = 0;           // an OpenType language system
    Face faces_[kFaces];
    std::unique_ptr<Shaper> shapers_[kFaces];

    Bidi bidi_;
    bool fromRight_ = false;
    std::vector<uint32_t> chars_;     // of the paragraph
    std::vector<uint8_t> charLevels_;
    std::vector<uint32_t> marked_;    // them with the signs that keep code and links apart
    std::vector<uint32_t> places_;    // of chars_ in marked_
    uint8_t textFace_ = 0;            // of the piece whose codes are being made
    std::vector<Piece> pieces_;
    std::wstring codes_;
    std::vector<uint8_t> levels_;     // of each code
    std::vector<Sign> signs_;

    int top_ = 0, bottom_ = 0;        // of its letters

    // Codes of a line next to each other that have one level and tag; none for a sign.
    struct Stretch {
        uint32_t tag;
        uint32_t begin, end;          // of line_
        uint8_t level;
        bool blank;
    };
    size_t next_ = 0;                 // the first of codes_ that no line has yet, and the first of signs_
    size_t nextSign_ = 0;
    std::wstring line_;
    std::vector<Stretch> stretches_;
    std::vector<uint8_t> stretchLevels_;
    std::vector<uint32_t> order_;
    std::wstring shown_;
    std::vector<Part> parts_;

    std::unique_ptr<uint16_t[], FreeSlots> slots_;    // by code: its place in made_ plus one
    std::vector<Code> made_;
    std::vector<Glyph> glyphs_;
    std::vector<uint16_t> built_[kFaces];             // the codes with a built glyph, in the order of those
    uint32_t ranges_ = 3;                             // of kRanges, those codes are from, a bit each
    size_t range_ = 0;
    uint32_t nextCode_ = 0, lastCode_ = 0;

    KeyIndex known_;                  // codes by what they are
    KeyIndex knownWords_;             // places in words_ by a word's characters and what they join to
    std::vector<uint32_t> key_;
    struct Word {
        uint32_t begin, size;         // of wordCodes_
        int16_t top, bottom;
    };
    std::vector<Word> words_;
    std::wstring wordCodes_;
    std::vector<uint32_t> shaped_;    // the characters being shaped, mirrored, their glyphs, and those of one cluster
    std::vector<ShapedGlyph> run_;
    std::vector<Glyph> cluster_;
};

} // namespace TinyPdf::Internal
