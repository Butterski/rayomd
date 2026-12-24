// SPDX-License-Identifier: Apache-2.0

// Needs <algorithm>, <chrono>, <cmath>, <cstdint>, <filesystem>, <fstream>, <iostream>, <map>, <random>, <set>, <string>,
// <string_view>, <vector>, ../src/core/bidi.h, ../src/core/markdown_parser.h, ../src/core/right_text.h,
// ../src/core/text_way.h, ../src/core/unicode_props.h, rayomd/tiny_pdf.h.
// Text from the right in PDFs (right_text.h, docs/development/native_rtl.md): the codes of a paragraph and the order of its
// lines, and what whole pages show where, read back from the PDF. The pages need a font with the letters: DejaVu Sans, where
// it is installed. Included inside the anonymous namespace of tests/core_tests.cpp.

namespace right_text_tests {

using TinyPdf::Internal::Bidi;
using TinyPdf::Internal::BidiClass;
using TinyPdf::Internal::RightText;

bool Fail(const std::string& what) {
    std::cerr << "text from the right: " << what << std::endl;
    return false;
}

std::string Utf8(const std::u32string& text) {
    std::string out;
    for (const char32_t c : text) {
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | c >> 6);
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | c >> 12);
            out += static_cast<char>(0x80 | (c >> 6 & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | c >> 18);
            out += static_cast<char>(0x80 | (c >> 12 & 0x3F));
            out += static_cast<char>(0x80 | (c >> 6 & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

std::wstring Wide(const std::u32string& text) {
    std::wstring out;
    for (const char32_t c : text) {
        if (c > 0xFFFF) {
            out += static_cast<wchar_t>(0xD800 + ((c - 0x10000) >> 10));
            out += static_cast<wchar_t>(0xDC00 + (c & 0x3FF));
        } else {
            out += static_cast<wchar_t>(c);
        }
    }
    return out;
}

// A face without tables: a glyph for every character below U+FFFE but those of `lacks`, its number the character's, and
// advances that differ. Joined letters are then the presentation forms.
struct PlainFace {
    std::vector<uint16_t> glyphs = std::vector<uint16_t>(0x10000);
    std::set<uint32_t> lacks;

    RightText::Face Face() {
        RightText::Face face;
        face.shape.glyphCount = 0x4000;
        face.shape.font = this;
        face.shape.glyph = [](const void* font, uint32_t c) {
            return static_cast<const PlainFace*>(font)->lacks.count(c) != 0 || c > 0xFFFF ? static_cast<uint16_t>(0) : Glyph(c);
        };
        face.shape.advance = [](const void*, uint16_t glyph) { return static_cast<uint16_t>(400 + glyph % 13 * 20); };
        face.glyphs = glyphs.data();
        return face;
    }
    static uint16_t Glyph(uint32_t c) { return static_cast<uint16_t>(1 + (c * 2654435761u >> 18) % 0x3FFF); }
};

// ---- The order of lines -----------------------------------------------------------------------------

struct Piece {
    std::u32string text;
    uint8_t kind = 0;
    bool box = false;
};

// The characters of the paragraph's lines as they are seen from the left, one line after another, by the algorithm itself:
// `breaks` are the blanks that lines end at, counted.
std::vector<std::u32string> Reference(const std::vector<Piece>& pieces, bool fromRight, const std::set<size_t>& breaks) {
    std::vector<uint32_t> text;
    std::vector<bool> shown;
    for (const Piece& piece : pieces) {
        const bool apart = (piece.kind & RightText::kCode) != 0;
        if (apart) text.push_back(0x2066), shown.push_back(false);
        for (const char32_t c : piece.text) text.push_back(c), shown.push_back(!(c >= 0x200E && c <= 0x200F) && !(c >= 0x2066 && c <= 0x2069));
        if (apart) text.push_back(0x2069), shown.push_back(false);
    }
    Bidi bidi;
    bidi.Resolve(text.data(), text.size(), fromRight ? 1 : 0);
    std::vector<std::u32string> lines;
    std::vector<uint32_t> order;
    size_t blanks = 0;
    for (size_t begin = 0; begin < text.size() || lines.empty();) {
        size_t end = begin;
        for (; end < text.size(); end++) {
            if (text[end] == ' ' && breaks.count(blanks++) != 0) break;
        }
        Bidi::Order(bidi.Levels().data() + begin, end - begin, order);
        std::u32string line;
        for (const uint32_t place : order) {
            if (shown[begin + place]) line += static_cast<char32_t>(text[begin + place]);
        }
        lines.push_back(line);
        begin = end + 1;
    }
    return lines;
}

// A code as the character it is read as.
char32_t CharacterOf(const RightText& text, wchar_t code) {
    const RightText::Code* const made = text.Find(static_cast<uint16_t>(code));
    return made != nullptr ? static_cast<char32_t>(made->character) : static_cast<char32_t>(static_cast<uint16_t>(code));
}

bool CheckOrder() {
    std::mt19937 random(7);
    const auto below = [&random](uint32_t count) { return random() % count; };
    const char32_t letters[] = U"abzAZ\u0627\u0628\u0644\u0645\u06CC\u05D0\u05E9019\u06F1\u0661()[].,:/-+%#\u00AB\u00BB\u061F\u060C\u064E\u0651\u200C\u200E\u200F\u2067\u2069\u2026\u0928\uE000";
    PlainFace plain;
    RightText text("");
    text.SetFace(0, plain.Face());
    for (int round = 0; round < 6000; round++) {
        const bool fromRight = below(2) != 0;
        std::vector<Piece> pieces(1 + below(4));
        size_t blanks = 0;
        for (Piece& piece : pieces) {
            if (below(5) == 0) piece.kind = RightText::kCode;
            if (below(12) == 0) {
                piece = { std::u32string(1, U"\uFFFC1a\u0627"[below(4)]), 0, true };
                continue;
            }
            const size_t size = below(14);
            char32_t before = U' ';     // the last one that is shown
            for (size_t at = 0; at < size; at++) {
                char32_t c = below(5) == 0 ? U' ' : letters[below(static_cast<uint32_t>(std::size(letters) - 1))];
                // Not where blanks would follow each other, and none of what RightText adds signs of its own to.
                if ((c == U' ' && (at == 0 || at + 1 == size || before == U' ')) || (fromRight && (c == U'+' || c == U'#' || c == U'.'))) c = U'x';
                piece.text += c;
                blanks += c == U' ';
                if ((c < 0x200E || c > 0x200F) && (c < 0x2066 || c > 0x2069)) before = c;
            }
        }
        std::set<size_t> breaks;
        for (size_t blank = 0; blank < blanks; blank++) {
            if (below(3) == 0) breaks.insert(blank);
        }
        text.Begin(fromRight);
        for (const Piece& piece : pieces) {
            if (piece.box) text.AddBox(piece.text[0]);
            else text.Add(Wide(piece.text), 0, piece.kind);
        }
        text.Resolve();
        // Broken as a renderer breaks them: each piece's codes from blank to blank, the breaking blanks left out.
        const std::vector<std::u32string> wanted = Reference(pieces, fromRight, breaks);
        size_t line = 0, blank = 0;
        const bool mirrored = below(2) != 0;
        const auto end = [&] {
            std::u32string seen;
            uint32_t last = 0;
            std::vector<RightText::Part> parts = text.EndLine(mirrored, below(2) != 0);
            if (mirrored) std::reverse(parts.begin(), parts.end());
            for (const RightText::Part& part : parts) {
                if (part.begin != last || part.end <= part.begin) return false;
                last = part.end;
                for (const wchar_t code : text.Shown(part)) {
                    seen += pieces[part.tag].box ? pieces[part.tag].text[0] : CharacterOf(text, code);
                }
            }
            if (line < wanted.size() && seen == wanted[line++]) return true;
            Fail("line " + std::to_string(line) + " of round " + std::to_string(round) + " shows " + Utf8(seen) + ", not " + (line <= wanted.size() ? Utf8(wanted[line - 1]) : "nothing"));
            return false;
        };
        for (size_t piece = 0; piece < pieces.size(); piece++) {
            if (pieces[piece].box) {
                text.PutBox(static_cast<uint32_t>(piece));
                continue;
            }
            const std::wstring codes(text.Codes(piece));
            for (size_t at = 0; at <= codes.size();) {
                size_t next = at;
                bool breaking = false;
                while (next < codes.size() && !(codes[next] == L' ' && (breaking = breaks.count(blank++) != 0))) next++;
                text.Put(std::wstring_view(codes).substr(at, next - at), static_cast<uint32_t>(piece), below(2) != 0);
                if (!breaking) break;
                if (!end()) return false;
                at = next + 1;
            }
        }
        if (!end()) return false;
        if (line != wanted.size()) return Fail("a paragraph's lines are as many as it has");
    }
    return true;
}

// ---- Codes ------------------------------------------------------------------------------------------

// The codes of `source` as they are read.
std::vector<RightText::Code> Codes(RightText& text, const std::u32string& source, bool fromRight) {
    text.Begin(fromRight);
    text.Add(Wide(source), 0);
    text.Resolve();
    std::vector<RightText::Code> codes;
    for (const wchar_t code : text.Codes(0)) {
        const RightText::Code* const made = text.Find(static_cast<uint16_t>(code));
        const uint16_t glyph = PlainFace::Glyph(static_cast<uint16_t>(code));
        codes.push_back(made != nullptr ? *made : RightText::Code{ static_cast<uint16_t>(code), 0, 0xFFFF, static_cast<uint16_t>(400 + glyph % 13 * 20), 0, 0, 0 });
    }
    return codes;
}

bool CheckCodes() {
    PlainFace plain;
    RightText text("");
    text.SetFace(0, plain.Face());
    const auto width = [](uint32_t c) { return static_cast<uint32_t>(400 + PlainFace::Glyph(c) % 13 * 20); };
    const auto drawn = [&text](const RightText::Code& code) { return code.glyphCount == 1 ? text.GlyphsOf(code)->id : 0; };

    // Each character one code with the character as it was written; the forms are the font's.
    std::vector<RightText::Code> codes = Codes(text, U"\u0633\u0644\u0645", true);    // seen, lam, meem
    if (codes.size() != 3 || codes[0].character != 0x0633 || drawn(codes[0]) != PlainFace::Glyph(0xFEB3) || drawn(codes[1]) != PlainFace::Glyph(0xFEE0) ||
        drawn(codes[2]) != PlainFace::Glyph(0xFEE2) || codes[2].character != 0x0645 || codes[1].width != width(0xFEE0)) {
        return Fail("joined letters");
    }
    // A ligature is drawn by its left letter, the one read last; both share its width.
    codes = Codes(text, U"\u0644\u0627", true);
    if (codes.size() != 2 || codes[0].glyphCount != 0 || drawn(codes[1]) != PlainFace::Glyph(0xFEFB) || codes[0].character != 0x0644 || codes[1].character != 0x0627 ||
        codes[0].width + codes[1].width != width(0xFEFB) || codes[0].width < width(0xFEFB) / 2 || codes[0].width > width(0xFEFB) / 2 + 1) {
        return Fail("lam-alef");
    }
    // A non-joiner has a share of the letter before it, which does not join; marks have no width.
    codes = Codes(text, U"\u06CC\u200C\u062E", true);
    if (codes.size() != 3 || codes[1].character != 0x200C || drawn(codes[1]) != PlainFace::Glyph(0xFBFC) || codes[0].glyphCount != 0 ||
        codes[0].width + codes[1].width != width(0xFBFC)) {
        return Fail("a zero-width non-joiner");
    }
    codes = Codes(text, U"\u0628\u0650\u0651", true);
    if (codes.size() != 3 || codes[0].character != 0x0628 || codes[0].glyphCount < 2 || codes[1].width != 0 || codes[1].glyphCount != 0 || codes[1].character != 0x0650 ||
        codes[2].width != 0 || codes[2].character != 0x0651 || text.GlyphsOf(codes[0])->id == 0) {
        return Fail("a letter with marks");
    }
    // Brackets are drawn as their mirror images and read as written.
    codes = Codes(text, U"(\u05D0\u00BB", true);
    if (codes.size() != 3 || codes[0].character != '(' || drawn(codes[0]) != PlainFace::Glyph(')') || codes[2].character != 0xBB || drawn(codes[2]) != PlainFace::Glyph(0xAB)) {
        return Fail("mirrored brackets");
    }
    codes = Codes(text, U"(a) \u05D0", false);
    if (codes[0].glyphCount != 0xFFFF || codes[2].character != ')') return Fail("brackets in text from the left");
    // Signs that only say which way text goes are gone; characters of the ranges codes come from get codes of their own.
    codes = Codes(text, U"\u200Fa\u202A\u0905\u1E00\u202C\u061C", false);
    if (codes.size() != 3 || codes[1].character != 0x0905 || drawn(codes[1]) != PlainFace::Glyph(0x0905) || codes[2].character != 0x1E00) {
        return Fail("directional signs and characters of the codes' ranges");
    }
    // What the font lacks: letters stay for the renderer to count, marks draw nothing, and a character of those ranges is a '?'.
    plain.lacks = { 0x0628, 0xFE8F, 0xFE90, 0xFE91, 0xFE92, 0x0670, 0x0905 };
    RightText poor("");
    poor.SetFace(0, plain.Face());
    codes = Codes(poor, U"\u0628 \u0633\u0670 \u0905", true);
    if (codes.size() != 6 || codes[0].glyphCount != 0xFFFF || codes[0].character != 0x0628 || codes[2].character != 0x0633 || codes[2].glyphCount != 1 ||
        codes[3].character != 0x0670 || codes[5].character != 0x0905 || poor.GlyphsOf(codes[5])->id != PlainFace::Glyph('?') || poor.missing != 2 || poor.lacked != std::vector<uint16_t>{ 0x0905 }) {
        return Fail("letters the font lacks: " + std::to_string(codes.size()) + " codes, " + std::to_string(poor.missing) + " missing");
    }
    return true;
}

// The face each letter is shown by: that for scripts from the right where it has the letter, then the text's own, then others.
bool CheckFaces() {
    PlainFace own, bold, script, other;
    own.lacks = { 0x05D0, 0xFE8F, 0x0628 };
    bold.lacks = { 0x05D0, 0x0633, 0x0628 };
    script.lacks = { 'a', 0x05D0, 0x05D1, 0x0633 };
    RightText text("");
    text.SetFace(0, own.Face());
    text.SetFace(1, bold.Face());
    text.SetFace(RightText::kScriptFace, script.Face());
    text.SetFace(RightText::kOtherFace, other.Face());
    const auto faces = [&text](const std::u32string& source, uint8_t face) {
        std::string found;
        text.Begin(true);
        text.Add(Wide(source), face);
        text.Resolve();
        for (const wchar_t code : text.Codes(0)) found += static_cast<char>('0' + text.FaceOf(code, face));
        return found;
    };
    // Beh is in the script's face, seen only in the text's, bet in the text's though it is Hebrew, alef only in another.
    if (faces(U"a \u0628 \u0633 \u05D1 \u05D0", 0) != "004000006") return Fail("the face of each letter: " + faces(U"a \u0628 \u0633 \u05D1 \u05D0", 0));
    if (faces(U"a \u0633 \u05D1", 1) != "11011") return Fail("the face of each bold letter: " + faces(U"a \u0633 \u05D1", 1));
    return true;
}

// Which way a block runs: by its first letter, in text from the right by its words.
bool CheckWays() {
    using TinyPdf::Internal::TextWay;
    const struct {
        std::u32string text;
        TextWay alone, among;
    } blocks[] = {
        { U"\u0633\u0644\u0627\u0645 English words follow it", TextWay::Right, TextWay::Right },
        { U"This line mixes English with \u0641\u0627\u0631\u0633\u06CC and \u0627\u0644\u0639\u0631\u0628\u064A\u0629.", TextWay::Left, TextWay::Left },
        { U"HTTP (Hypertext Transfer Protocol) \u06CC\u06A9 \u067E\u0631\u0648\u062A\u06A9\u0644 \u0627\u0633\u062A.", TextWay::Left, TextWay::Right },
        { U"npm run build \u0631\u0627 \u0627\u062C\u0631\u0627 \u06A9\u0646", TextWay::Left, TextWay::Right },
        { U"Node.js \u05D8\u05D5\u05D1", TextWay::Left, TextWay::Right },
        { U"API\u200C\u0647\u0627", TextWay::Left, TextWay::Right },
        { U"all API\u200C\u0647\u0627 of words", TextWay::Left, TextWay::Left },
        { U"`\u0633` <b title=\"\u0633\"> $\u0633$ &lrm; 12 (one)", TextWay::Left, TextWay::Left },
        { U"12 ... `code` \u2026", TextWay::None, TextWay::None },
        { U"\u06F1\u06F2", TextWay::Right, TextWay::Right },
    };
    for (const auto& block : blocks) {
        const std::string text = Utf8(block.text);
        if (TinyPdf::Internal::WayOf(std::string_view(text), false) != block.alone || TinyPdf::Internal::WayOf(std::string_view(text), true) != block.among) return Fail("the way of: " + text);
    }
    return true;
}

// Character references to joiners and direction marks: characters where letters run from the right near them, else nothing.
bool CheckReferences() {
    using TinyPdf::Internal::StripInlineMarkdown;
    const auto is = [](const std::u32string& source, const std::u32string& shown) { return StripInlineMarkdown(Utf8(source)) == Utf8(shown); };
    if (!is(U"\u0645\u06CC&zwnj;\u0634\u0648\u062F", U"\u0645\u06CC\u200C\u0634\u0648\u062F") || !is(U"\u05D0&#8205;", U"\u05D0\u200D") ||
        !is(U"C++&lrm; \u0648 &rlm;**Python**", U"C++\u200E \u0648 \u200FPython")) {
        return Fail("joiners and marks among letters from the right");
    }
    if (!is(U"a&zwnj;b&lrm; C++&rlm;", U"ab C++") || !is(U"\u0645&shy;\u0627", U"\u0645\u0627") || !is(U"&zwj;" + std::u32string(300, U'a') + U"\u0645", std::u32string(300, U'a') + U"\u0645")) {
        return Fail("joiners and marks among other letters");
    }
    return true;
}

// Names, code and links in text from the right.
bool CheckApart() {
    PlainFace plain;
    RightText text("");
    text.SetFace(0, plain.Face());
    const auto line = [&text](const std::vector<Piece>& pieces, bool fromRight) {
        text.Begin(fromRight);
        for (const Piece& piece : pieces) text.Add(Wide(piece.text), 0, piece.kind);
        text.Resolve();
        for (size_t piece = 0; piece < pieces.size(); piece++) text.Put(text.Codes(piece), static_cast<uint32_t>(piece));
        std::u32string seen;
        for (const RightText::Part& part : text.EndLine(false)) {
            for (const wchar_t code : text.Shown(part)) seen += CharacterOf(text, code);
        }
        return seen;
    };
    constexpr uint8_t kCode = RightText::kCode, kLink = RightText::kLink, kMore = RightText::kGoesOn;
    const struct {
        std::vector<Piece> pieces;
        bool fromRight;
        std::u32string seen;
    } cases[] = {
        { { { U"\u05D0 C++ \u05D1" } }, true, U"\u05D1 C++ \u05D0" },
        { { { U"\u05D0 C# F#, \u05D1" } }, true, U"\u05D1 ,C# F# \u05D0" },
        { { { U"\u05D0 .NET \u05D1 (.md)." } }, true, U".).md( \u05D1 .NET \u05D0" },
        { { { U"\u05D0+ 1+2 \u05D1" } }, true, U"\u05D1 1+2 +\u05D0" },
        { { { U"\u05D0 " }, { U"a.b()", kCode }, { U" \u05D1" } }, true, U"\u05D1 a.b() \u05D0" },
        { { { U"x \u05D0 " }, { U"5", kCode }, { U" y" } }, false, U"x \u05D0 5 y" },
        { { { U"\u05D0 " }, { U"Hello, ", kLink }, { U"world!", kMore }, { U" \u05D1" } }, true, U"\u05D1 Hello, world! \u05D0" },
        { { { U"\u05D0 " }, { U"a! ", kLink }, { U"\u05D2", kMore }, { U" \u05D1" } }, true, U"\u05D1 \u05D2 !a \u05D0" },
        { { { U"\u05D0 " }, { U"12!", kLink }, { U" \u05D1" } }, true, U"\u05D1 !12 \u05D0" },
    };
    for (const auto& item : cases) {
        const std::u32string seen = line(item.pieces, item.fromRight);
        if (seen != item.seen) return Fail("names, code and links: " + Utf8(seen) + ", not " + Utf8(item.seen));
    }
    return true;
}

// More codes than there are: a text stays whole, and no two characters share a code while there are some.
bool CheckManyCodes() {
    PlainFace plain;
    const auto face = [&plain] {
        RightText::Face made = plain.Face();
        // Marks are placed by boxes, each at a height of its own.
        made.shape.box = [](const void*, uint16_t glyph, int16_t (&box)[4]) {
            box[0] = box[1] = 0;
            box[2] = static_cast<int16_t>(100 + glyph % 50);
            box[3] = static_cast<int16_t>(100 + glyph % 700);
            return true;
        };
        return made;
    };
    const std::u32string hangul = U"\uAC00\uAC01";    // of a range that codes may not come from then
    const std::string source = Utf8(hangul);
    RightText text(source);
    text.SetFace(0, face());
    std::map<uint16_t, std::u32string> known;
    size_t raw = 0, codes = 0;
    const char32_t marks[] = U"\u064B\u064C\u064D\u064E\u064F\u0650\u0651\u0652\u0653\u0654\u0655\u0656\u0657\u0658\u0670";
    const size_t kinds = std::size(marks) - 1;
    for (char32_t letter = 0x0628; letter < 0x06D4 && raw < 100; letter++) {
        if (letter == 0x0640) letter = 0x0641;
        if (letter == 0x064B) letter = 0x0671;
        for (size_t mark = 0; mark < kinds * kinds * kinds && raw < 100; mark++) {
            const std::u32string word{ letter, marks[mark % kinds], marks[mark / kinds % kinds], marks[mark / kinds / kinds] };
            text.Begin(true);
            text.Add(Wide(word), 0);
            text.Resolve();
            const std::wstring_view shown = text.Codes(0);
            codes += shown.size();
            if (shown.empty() || CharacterOf(text, shown[0]) != letter) return Fail("a letter of many is read as it was written");
            const RightText::Code* const made = text.Find(static_cast<uint16_t>(shown[0]));
            if (made == nullptr) {
                raw++;
                continue;
            }
            std::u32string what{ made->character, made->width };
            for (size_t part = 0; part < made->glyphCount; part++) {
                const RightText::Glyph& glyph = text.GlyphsOf(*made)[part];
                what += { glyph.id, static_cast<char32_t>(static_cast<uint16_t>(glyph.x)), static_cast<char32_t>(static_cast<uint16_t>(glyph.y)) };
            }
            const auto entry = known.emplace(static_cast<uint16_t>(shown[0]), what);
            if (entry.first->second != what) return Fail("a code for two letters");
            if (shown[0] >= 0xAC00 && shown[0] <= 0xD7A3) return Fail("a code that is a character of the build");
        }
    }
    if (raw == 0 || known.size() < 25000) return Fail("codes until there are none: " + std::to_string(known.size()) + ", then " + std::to_string(raw));
    return true;
}

// ---- Pages ------------------------------------------------------------------------------------------

struct Shown {
    size_t page;
    double x, y, width;      // its left end on the baseline, and its advance
    char32_t character;
    std::string font;
    double size;
};

// What the pages of an uncompressed PDF show, in the order it is written: the texts in Type0 fonts by their ToUnicode and /W.
std::vector<Shown> Read(const std::string& pdf) {
    const auto object = [&pdf](int id) {
        const std::string head = "\n" + std::to_string(id) + " 0 obj\n";
        const size_t at = pdf.find(head);
        return at == std::string::npos ? std::string_view() : std::string_view(pdf).substr(at + head.size());
    };
    const auto reference = [](std::string_view dictionary, std::string_view key) {
        const size_t at = dictionary.substr(0, dictionary.find("endobj")).find(key);
        return at == std::string_view::npos ? 0 : std::atoi(dictionary.data() + at + key.size());
    };
    const auto stream = [](std::string_view body) {
        const size_t at = body.find("stream\n") + 7;
        return body.substr(at, static_cast<size_t>(std::atol(body.data() + body.find("/Length ") + 8)));
    };
    struct Font {
        std::map<uint32_t, char32_t> characters;
        std::map<uint32_t, int> widths;
    };
    std::map<int, Font> fonts;
    const auto fontOf = [&](int id) -> const Font& {
        const auto known = fonts.find(id);
        if (known != fonts.end()) return known->second;
        Font& font = fonts[id];
        const std::string_view type0 = object(id);
        if (reference(type0, "/ToUnicode ") == 0) return font;
        const std::string map(stream(object(reference(type0, "/ToUnicode "))));
        for (size_t at = map.find("beginbfchar"); (at = map.find("\n<", at)) != std::string::npos; at++) {
            char* end = nullptr;
            const uint32_t code = static_cast<uint32_t>(std::strtoul(map.c_str() + at + 2, &end, 16));
            if (end[0] != '>' || end[1] != ' ') continue;
            const size_t to = map.find('>', at + 9);
            char32_t c = static_cast<char32_t>(std::strtoul(map.substr(at + 9, 4).c_str(), nullptr, 16));
            if (to - (at + 9) == 8) c = 0x10000 + ((c - 0xD800) << 10) + (static_cast<char32_t>(std::strtoul(map.substr(at + 13, 4).c_str(), nullptr, 16)) - 0xDC00);
            else if (to - (at + 9) != 4) c = 0xFFFFFFFF;    // more characters than one
            font.characters[code] = c;
        }
        const std::string_view cid = object(reference(type0, "/DescendantFonts ["));
        const std::string widths(cid.substr(cid.find("/W [") + 4, cid.find("] >>") - cid.find("/W [") - 4));
        const char* at = widths.c_str();
        for (char* end = nullptr;; at = end + 2) {
            const uint32_t code = static_cast<uint32_t>(std::strtoul(at, &end, 10));
            if (end == at) break;
            font.widths[code] = static_cast<int>(std::strtol(end + 3, &end, 10));
        }
        return font;
    };

    std::vector<Shown> shown;
    const size_t kids = pdf.find("/Kids [");
    size_t page = 0;
    for (const char* at = pdf.c_str() + kids + 7; *at != ']'; page++) {
        const std::string_view dictionary = object(std::atoi(at));
        at = std::strstr(at, " 0 R") + 4;
        while (*at == ' ') at++;
        std::map<std::string, int> names;
        const size_t end = dictionary.find("endobj");
        for (size_t name = dictionary.find("/F"); name < end; name = dictionary.find("/F", name + 1)) {
            if (dictionary[name + 3] == ' ') names[std::string(dictionary.substr(name + 1, 2))] = std::atoi(dictionary.data() + name + 4);
        }
        std::string content;
        size_t contents = dictionary.find("/Contents ") + 10;
        const bool several = dictionary[contents] == '[';
        contents += several;
        do {
            content += stream(object(std::atoi(dictionary.data() + contents)));
            content += '\n';
            contents = dictionary.find(" 0 R", contents) + 5;
        } while (several && dictionary[contents - 1] != ']');

        std::vector<std::string> operands;
        std::vector<std::pair<double, double>> saved;
        std::pair<double, double> origin;
        std::string font;
        double size = 0.0, x = 0.0, y = 0.0, spacing = 0.0;
        for (size_t c = 0; c < content.size();) {
            if (content[c] == ' ' || content[c] == '\n') {
                c++;
                continue;
            }
            std::string token;
            if (content[c] == '(') {
                token = "(";
                for (c++; content[c] != ')'; c++) {
                    if (content[c] == '\\') token += content[++c] == 'r' ? '\r' : content[c];
                    else token += content[c];
                }
                c++;
            } else {
                do token += content[c++];
                while (c < content.size() && content[c] != ' ' && content[c] != '\n' && content[c] != '(' && content[c] != '/');
            }
            const auto number = [&operands](size_t fromEnd) { return operands.size() < fromEnd ? 0.0 : std::atof(operands[operands.size() - fromEnd].c_str()); };
            if (token == "Tf") {
                font = operands[operands.size() - 2].substr(1);
                size = number(1);
            } else if (token == "Tm") {
                x = number(2);
                y = number(1);
            } else if (token == "Tc") {
                spacing = number(1);
            } else if (token == "BT") {
                spacing = 0.0;
            } else if (token == "q") {
                saved.push_back(origin);
            } else if (token == "Q") {
                if (!saved.empty()) origin = saved.back(), saved.pop_back();
            } else if (token == "cm") {
                origin.first += number(2);
                origin.second += number(1);
            } else if (token == "Tj" && names.count(font) != 0) {
                const Font& of = fontOf(names[font]);
                const std::string& codes = operands.back();
                for (size_t at2 = 1; !of.characters.empty() && at2 + 1 < codes.size(); at2 += 2) {
                    const uint32_t code = static_cast<uint32_t>(static_cast<unsigned char>(codes[at2])) << 8 | static_cast<unsigned char>(codes[at2 + 1]);
                    const auto character = of.characters.find(code);
                    const auto wide = of.widths.find(code);
                    const double advance = (wide != of.widths.end() ? wide->second : 500) * size * 0.001;
                    shown.push_back({ page, origin.first + x, origin.second + y, advance, character != of.characters.end() ? character->second : U'\uFFFD', font, size });
                    x += advance + spacing;
                }
            } else if (token[0] == '(' || token[0] == '/' || token[0] == '-' || token[0] == '.' || (token[0] >= '0' && token[0] <= '9')) {
                operands.push_back(token);
                continue;
            }
            operands.clear();
        }
    }
    return shown;
}

// A line of a page: its characters from the left, bold's second copies left out.
struct Line {
    size_t page;
    double y, left, right;
    std::u32string text;
    std::vector<Shown> parts;
};

std::vector<Line> Lines(const std::string& pdf) {
    std::vector<Line> lines;
    for (const Shown& c : Read(pdf)) {
        auto line = std::find_if(lines.begin(), lines.end(), [&c](const Line& one) { return one.page == c.page && std::fabs(one.y - c.y) < 0.5; });
        if (line == lines.end()) line = lines.insert(lines.end(), Line{ c.page, c.y, 0, 0, {}, {} });
        const bool again = std::any_of(line->parts.begin(), line->parts.end(), [&c](const Shown& one) { return one.character == c.character && (std::fabs(one.x + 0.28 - c.x) < 0.02 || std::fabs(one.x + 0.025 * c.size - c.x) < 0.02); });
        if (!again) line->parts.push_back(c);
    }
    for (Line& line : lines) {
        std::stable_sort(line.parts.begin(), line.parts.end(), [](const Shown& a, const Shown& b) { return a.x < b.x - 0.001; });
        for (const Shown& c : line.parts) line.text += c.character;
        line.left = line.parts.front().x;
        line.right = line.parts.back().x + line.parts.back().width;
    }
    return lines;
}

std::u32string Backwards(std::u32string text) {
    std::reverse(text.begin(), text.end());
    return text;
}

const Line* Find(const std::vector<Line>& lines, const std::u32string& text) {
    const auto found = std::find_if(lines.begin(), lines.end(), [&text](const Line& line) { return line.text.find(text) != std::u32string::npos; });
    return found == lines.end() ? nullptr : &*found;
}

// Whether the PDF has a filled rectangle of the size at x (each within 0.02).
bool HasRectangle(const std::string& pdf, double x, double width) {
    for (size_t at = pdf.find(" re f"); at != std::string::npos; at = pdf.find(" re f", at + 1)) {
        const size_t begin = pdf.rfind("rg ", at) + 3;
        char* end = nullptr;
        const double left = std::strtod(pdf.c_str() + begin, &end);
        std::strtod(end, &end);
        if (std::fabs(left - x) < 0.02 && std::fabs(std::strtod(end, nullptr) - width) < 0.02) return true;
    }
    return false;
}

const std::u32string kSalam = U"\u0633\u0644\u0627\u0645", kDonya = U"\u062F\u0646\u06CC\u0627", kKetab = U"\u06A9\u062A\u0627\u0628";
constexpr double kLeft = 54.0, kRight = 595.0 - 54.0;    // of the text, with the default margin

bool CheckPages() {
    const std::u32string salam = Backwards(kSalam), donya = Backwards(kDonya), ketab = Backwards(kKetab);
    const auto build = [](const std::u32string& markdown, std::string& pdf, TinyPdf::PdfOptions options = {}) {
        const TinyPdf::BuildResult result = TinyPdf::BuildPdf(Utf8(markdown), options, pdf);
        return result.Ok() && result.missingCharacters == 0;
    };
    const auto at = [](double a, double b) { return std::fabs(a - b) < 0.03; };
    std::string pdf;

    // The two lines of issue 67: each in its order, on its side, one character a code.
    if (!build(U"This line mixes English with " + kSalam + U" and " + kDonya + U".\n\n" + kSalam + U" with (PDF 2) " + kDonya + U"!\n", pdf)) return Fail("a document of both ways");
    std::vector<Line> lines = Lines(pdf);
    if (lines.size() != 2 || lines[0].text != U"This line mixes English with " + salam + U" and " + donya + U"." || !at(lines[0].left, kLeft) ||
        lines[1].text != U"!" + donya + U" with (PDF 2) " + salam || !at(lines[1].right, kRight)) {
        return Fail("the lines of both ways: " + (lines.size() == 2 ? Utf8(lines[0].text) + " | " + Utf8(lines[1].text) : std::to_string(lines.size())));
    }
    if (pdf.find("/ReversedChars") != std::string::npos || pdf.find("/ActualText") != std::string::npos || pdf.find("/Direction") != std::string::npos) {
        return Fail("what readers of a PDF would turn around twice");
    }

    // A list, a quote and a table from the right, and an item of the other way in the list.
    if (!build(U"# " + kSalam + U"\n\n1. " + kKetab + U"\n2. Book one.\n   - " + kDonya + U"\n\n> " + kDonya + U" " + kKetab + U"\n\n| " + kSalam + U" | b |\n|---|---|\n| 1 | " +
            kKetab + U" |\n", pdf)) {
        return Fail("blocks from the right");
    }
    lines = Lines(pdf);
    const Line* const heading = Find(lines, salam);
    const Line* const first = Find(lines, ketab + U" .1");
    const Line* const second = Find(lines, U"Book one. .2");
    const Line* const nested = first != nullptr && second != nullptr ? Find(lines, donya) : nullptr;
    const Line* const quote = Find(lines, ketab + U" " + donya);
    const Line* const head = Find(lines, U"b" + salam);
    const Line* const row = Find(lines, ketab + U"1");
    if (heading == nullptr || first == nullptr || second == nullptr || nested == nullptr || quote == nullptr || head == nullptr || row == nullptr) {
        std::string all;
        for (const Line& line : lines) all += "\n" + Utf8(line.text);
        return Fail("the lines of blocks from the right:" + all);
    }
    // The numbers' dots in one line, the text's edge a blank before them, what is nested further in, its bullet at its right.
    const auto dot = [](const Line& line) { return line.parts[line.parts.size() - 2].x; };
    const double edge = first->parts[kKetab.size() - 1].x + first->parts[kKetab.size() - 1].width;
    if (!at(heading->right, kRight) || first->right > kRight || !at(dot(*first), dot(*second)) || !at(edge, second->parts[8].x + second->parts[8].width) ||
        nested->right > edge - 10.0 || !at(quote->right, kRight - 14.0)) {
        return Fail("where blocks from the right stand");
    }
    if (!HasRectangle(pdf, kRight - 3.0, 3.0) || HasRectangle(pdf, kLeft, 3.0)) return Fail("the bar of a quote from the right");
    // The first column at the right, its cells against their right edges; a number goes with the table.
    if (!at(head->right, kRight - 5.0) || !at(row->right, kRight - 5.0) || row->left < (kLeft + kRight) / 2 - 100.0 || !at(head->left, row->left - (row->left - head->left))) {
        return Fail("a table from the right");
    }

    // Lines are as far apart as the letters need: with vowel signs above and below more than usual, in paragraphs and in cells.
    std::u32string tall;
    for (int word = 0; word < 60; word++) tall += U" \u0644\u0651\u064E\u064A\u064D";
    if (!build(tall + U"\n\n| a | b |\n|---|---|\n| 1 | " + tall + U" |\n\n| a | $x$ |\n|---|---|\n| 1 | " + tall + U" |\n", pdf)) return Fail("vowel signs");
    lines = Lines(pdf);
    std::vector<double> pitches;
    for (size_t line = 1; line < lines.size(); line++) {
        if (lines[line].text.find(U'1') == std::u32string::npos && lines[line].text.size() > 20 && lines[line - 1].text.size() > 20) pitches.push_back(lines[line - 1].y - lines[line].y);
    }
    if (pitches.size() < 3 || std::any_of(pitches.begin(), pitches.end(), [](double pitch) { return pitch < 17.0 || pitch > 21.5; })) {
        return Fail("the lines of letters with vowel signs: " + std::to_string(pitches.size()) + " pitches from " + std::to_string(pitches.empty() ? 0.0 : pitches[0]));
    }

    // In a document from the left a block from the right stands right, and code runs from the left everywhere.
    if (!build(U"Text\n\n" + kSalam + U"\n\n```\n# " + kDonya + U" x\n```\n\n`" + kKetab + U" = 5` a\n", pdf)) return Fail("a block from the right among others");
    lines = Lines(pdf);
    const Line* const code = Find(lines, U"# " + donya + U" x");
    if (lines.size() != 4 || !at(lines[0].left, kLeft) || !at(lines[1].right, kRight) || code == nullptr || !at(code->left, kLeft + 8.0) || !at(lines[3].left, kLeft)) {
        return Fail("a block from the right in a document from the left");
    }

    // The way a front matter or a dir attribute gives.
    if (!build(U"Text\n\n<div dir=\"rtl\">\n\nPython " + kSalam + U"\n\n</div>\n\nPython " + kDonya + U"\n\n<p dir=\"rtl\">English.</p>\n", pdf)) return Fail("a dir attribute");
    lines = Lines(pdf);
    if (lines.size() != 4 || lines[1].text != salam + U" Python" || !at(lines[1].right, kRight) || lines[2].text != U"Python " + donya || !at(lines[2].left, kLeft) ||
        lines[3].text != U".English" || !at(lines[3].right, kRight)) {
        return Fail("text in <div dir=\"rtl\">");
    }
    if (!build(U"---\ndir: rtl\n---\nPython " + kSalam + U"\n\n12\n", pdf)) return Fail("a front matter's dir");
    lines = Lines(pdf);
    if (lines.size() != 2 || lines[0].text != salam + U" Python" || !at(lines[1].right, kRight)) return Fail("dir: rtl in the front matter");
    if (!build(U"---\ndir: ltr\nlang: fa\n---\n" + kSalam + U"\n\n12\n", pdf)) return Fail("a front matter's dir");
    lines = Lines(pdf);
    if (lines.size() != 2 || !at(lines[0].right, kRight) || !at(lines[1].left, kLeft)) return Fail("dir: ltr in the front matter");

    // Lines broken as they are read: the first words on the first line.
    std::u32string longer;
    for (int word = 0; word < 60; word++) longer += (word != 0 ? U" " : U"") + (word % 7 == 0 ? U"word" + std::u32string(1, char32_t(U'a' + word / 7)) : word % 2 == 0 ? kKetab : kSalam);
    if (!build(kDonya + U" **" + longer + U"** " + kDonya + U"\n", pdf)) return Fail("a long paragraph from the right");
    lines = Lines(pdf);
    std::u32string read;
    for (const Line& line : lines) {
        if (!at(line.right, kRight) || line.left < kLeft - 0.03) return Fail("the lines of a paragraph from the right are flush right");
        std::u32string text = line.text;    // read back word by word from the right
        for (size_t end = text.size(); end > 0;) {
            const size_t blank = text.rfind(U' ', end - 1);
            const size_t begin = blank == std::u32string::npos ? 0 : blank + 1;
            const std::u32string word = text.substr(begin, end - begin);
            read += (word[0] < 0x80 ? word : Backwards(word)) + U" ";
            end = blank == std::u32string::npos ? 0 : blank;
        }
    }
    if (lines.size() < 3 || read != kDonya + U" " + longer + U" " + kDonya + U" ") {
        return Fail("the words of a paragraph from the right in the order they are read: " + Utf8(read));
    }
    return true;
}

// Tagged pages show the same, tell the way of the document and mark codes that stand backwards.
bool CheckTagged() {
    const std::string markdown = Utf8(U"---\nlang: fa\n---\n# " + kSalam + U"\n\n" + kSalam + U" [" + kDonya + U" 2](https://e.com) with **PDF** (" + kKetab + U").\n\nEnglish\n\n- " + kKetab +
        U"\n\n| a | " + kSalam + U" |\n|---|---|\n| " + kDonya + U" | 5 |\n");
    TinyPdf::PdfOptions options;
    std::string plain, tagged;
    options.pdfa = true;
    if (!TinyPdf::BuildPdf(markdown, options, plain).Ok()) return Fail("PDF/A");
    options.pdfa = false;
    options.pdfua = true;
    if (!TinyPdf::BuildPdf(markdown, options, tagged).Ok()) return Fail("PDF/UA");
    const std::vector<Line> a = Lines(plain), b = Lines(tagged);
    if (a.size() != b.size()) return Fail("a tagged page has other lines");
    for (size_t line = 0; line < a.size(); line++) {
        // Bold is drawn once there, 0.14 further right.
        if (a[line].text != b[line].text || std::fabs(a[line].left - b[line].left) > 0.17 || std::fabs(a[line].right - b[line].right) > 0.17) {
            return Fail("a tagged line differs: " + Utf8(a[line].text) + " | " + Utf8(b[line].text));
        }
    }
    const auto count = [&tagged](std::string_view what) {
        size_t found = 0;
        for (size_t at = tagged.find(what); at != std::string::npos; at = tagged.find(what, at + 1)) found++;
        return found;
    };
    // The words of three scripts' letters, each a stretch that is read from the right with the signs that go with it.
    if (count("/WritingMode /RlTb") != 1 || count("/WritingMode /LrTb") != 1 || count("/ReversedChars BMC") != 7 || plain.find("/ReversedChars") != std::string::npos) {
        return Fail("the marks of tagged text from the right: " + std::to_string(count("/WritingMode /RlTb")) + ", " + std::to_string(count("/WritingMode /LrTb")) + ", " +
            std::to_string(count("/ReversedChars BMC")));
    }
    // The link's text for its annotation, as it is read.
    std::string hex;
    for (const char32_t c : kDonya) {
        const char* const digits = "0123456789ABCDEF";
        for (int shift = 12; shift >= 0; shift -= 4) hex += digits[c >> shift & 15];
    }
    if (tagged.find("/Contents <FEFF" + hex) == std::string::npos) return Fail("a link's text as it is read");
    return true;
}

// A build does not depend on what the process built before: diagrams and other texts with codes of an earlier one.
bool CheckHistory() {
    const std::string diagram = Utf8(kSalam + U"\n\n```mermaid\nflowchart LR\n  A[" + kKetab + U"] --> B[" + kDonya + U" 2]\n```\n");
    const std::string other = Utf8(kDonya + U" " + kKetab + U" \u0686\u0647 \u062E\u0628\u0631\n\n") + diagram;
    std::string first, second, third;
    if (!TinyPdf::BuildPdf(diagram, {}, first).Ok() || !TinyPdf::BuildPdf(other, {}, second).Ok() || !TinyPdf::BuildPdf(diagram, {}, third).Ok()) return Fail("a diagram from the right");
    const auto body = [](const std::string& pdf) { return pdf.substr(0, pdf.find("/CreationDate")); };
    if (body(first) != body(third)) return Fail("a diagram's text depends on another build");
    return true;
}

// A session's builds are BuildPdf's while such text comes and goes.
bool CheckSession() {
    TinyPdf::BuildSession session;
    std::string base = "# Title\n\n", kept;
    for (int block = 0; block < 60; block++) base += "Paragraph " + std::to_string(block) + " with \xC5\x81\xC3\xB3" "d\xC5\xBA and more words.\n\n- item\n\n";
    const std::string salam = Utf8(kSalam);
    const std::string texts[] = { base, base + salam + "\n", base + salam + " a\n", salam + "\n\n" + base, base, base + "x\n", base + "`" + salam + "`\n", base };
    for (size_t step = 0; step < std::size(texts); step++) {
        TinyPdf::PdfOptions options;
        std::vector<TinyPdf::SourceBlock> map, wholeMap;
        options.sourceMap = &map;
        std::string whole;
        const TinyPdf::BuildResult a = session.Build(texts[step], options, kept);
        options.sourceMap = &wholeMap;
        const TinyPdf::BuildResult b = TinyPdf::BuildPdf(texts[step], options, whole);
        const auto same = [](const TinyPdf::SourceBlock& x, const TinyPdf::SourceBlock& y) {
            return x.firstLine == y.firstLine && x.endLine == y.endLine && x.page == y.page && x.endPage == y.endPage && x.top == y.top && x.bottom == y.bottom;
        };
        if (!a.Ok() || !b.Ok() || a.pages != b.pages || a.missingCharacters != b.missingCharacters || kept.substr(0, kept.find("/CreationDate")) != whole.substr(0, whole.find("/CreationDate")) ||
            !std::equal(map.begin(), map.end(), wholeMap.begin(), wholeMap.end(), same)) {
            return Fail("a session's build differs in step " + std::to_string(step));
        }
    }
    return true;
}

// Whether documents are set in DejaVu Sans, whose letters the pages of these tests need; never on Windows.
bool HasFont() {
    std::error_code error;
    return std::getenv("RAYOMD_FONT") == nullptr && std::filesystem::is_regular_file("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", error);
}

bool Check() {
    if (!CheckOrder() || !CheckCodes() || !CheckFaces() || !CheckWays() || !CheckReferences() || !CheckApart() || !CheckManyCodes()) return false;
    return !HasFont() || (CheckPages() && CheckTagged() && CheckHistory() && CheckSession());
}

} // namespace right_text_tests
