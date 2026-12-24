// SPDX-License-Identifier: Apache-2.0

#include "emoji.h"

#include "../common/compiler.h"
#include "../common/path.h"
#include "../common/text_utils.h"
#include "dialect.h"
#include "font_families.h"
#include "inline_markdown.h"
#include "label.h"
#include "math_text.h"
#include "unicode_props.h"

#include <algorithm>
#include <cstdlib>
#include <memory>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define RAYOMD_EMOJI_SSE2 1
#endif

namespace TinyPdf::Internal {

namespace {

constexpr uint32_t kTextSelector = 0xFE0E, kPictureSelector = 0xFE0F, kKeycap = 0x20E3, kJoiner = 0x200D;
// Marks a build may have; the emoji after them are text.
constexpr size_t kMaxMarks = 100000;
constexpr size_t kMaxEmojiBytes = 128;      // of one emoji: more than three times the longest of Unicode's
constexpr uint64_t kMaxFontWork = 16000000; // of the emoji of a build (ColorFont::Glyph::work): all of Noto's take 10 million
// N in decimal, in ten characters from this one on: none is part of a name, a number or a heading's anchor.
constexpr char kDigitZero = 0x0E;

constexpr bool IsDigit(char c) { return c >= kDigitZero && c < kDigitZero + 10; }
constexpr bool IsFlagLetter(uint32_t c) { return c >= 0x1F1E6 && c <= 0x1F1FF; }
constexpr bool IsSkinTone(uint32_t c) { return c >= 0x1F3FB && c <= 0x1F3FF; }
constexpr bool IsTag(uint32_t c) { return c >= 0xE0020 && c <= 0xE007F; }

// The character at `at`, which moves past it; 0 at the end and for what is not UTF-8.
uint32_t Next(std::string_view text, size_t& at) {
    if (at >= text.size()) return 0;
    const unsigned char first = static_cast<unsigned char>(text[at]);
    if (first < 0x80) {
        at++;
        return first;
    }
    uint32_t c = 0;
    size_t length = 0;
    if (!RayoMd::Text::DecodeUtf8(text, at, c, length)) return 0;
    at += length;
    return c;
}

unsigned char ByteAt(std::string_view text, size_t at) { return at < text.size() ? static_cast<unsigned char>(text[at]) : uint8_t(0); }

// Whether an emoji has its first character from U+0800 on at `at`, or the selector that makes one of the two bytes before
// it. The bytes 0xE2, 0xE3 and 0xEF and those from 0xF0 on are asked; most are told by the next two.
bool BeginsEmoji(std::string_view text, size_t at) {
    const unsigned char first = ByteAt(text, at), second = ByteAt(text, at + 1), third = ByteAt(text, at + 2);
    if (first == 0xEF) return second == 0xB8 && third == 0x8F && at >= 2 && EmojiEnd(text, at - 2) != at - 2;     // U+FE0F after (C)
    if (first == 0xE3 && !(second == 0x80 && (third == 0xB0 || third == 0xBD)) && !(second == 0x8A && (third == 0x97 || third == 0x99))) return false;
    if (first == 0xE2 && second < 0x8C) {       // up to U+22FF: dashes, quotes, arrows and signs, a picture only by a selector
        if (second == 0x83 && third == 0xA3) {      // a keycap, one or four bytes behind its beginning
            return (at >= 1 && EmojiEnd(text, at - 1) != at - 1) || (at >= 4 && EmojiEnd(text, at - 4) != at - 4);
        }
        return ByteAt(text, at + 3) == 0xEF && EmojiEnd(text, at) != at;
    }
    return EmojiEnd(text, at) != at;
}

// SetEmojiFont
const ColorFont* gChosen = nullptr;
bool gIsChosen = false;

} // namespace

size_t EmojiEnd(std::string_view text, size_t at) {
    text = text.substr(0, at + kMaxEmojiBytes);     // one is asked for at each of its characters
    size_t end = at;
    const uint32_t c = Next(text, end);
    if ((c >= '0' && c <= '9') || c == '#' || c == '*') {
        uint32_t next = Next(text, end);
        if (next == kPictureSelector) next = Next(text, end);
        return next == kKeycap ? end : at;
    }
    if (IsFlagLetter(c)) return IsFlagLetter(Next(text, end)) ? end : at;
    const EmojiKind kind = EmojiKindOf(c);
    if (kind == EmojiKind::None) return at;
    // Those past U+FFFF are pictures without a selector too: no font for text here has them.
    bool picture = kind == EmojiKind::Picture || c > 0xFFFF;
    for (;;) {
        size_t next = end;
        uint32_t after = Next(text, next);
        if (after == kTextSelector) return at;
        if (after == kPictureSelector || IsSkinTone(after)) {
            picture = true;
            end = next;
            after = Next(text, next);
        }
        for (; IsTag(after); after = Next(text, next)) end = next;
        if (after != kJoiner) break;
        if (EmojiKindOf(Next(text, next)) == EmojiKind::None) break;
        picture = true;
        end = next;
    }
    return picture ? end : at;
}

bool HasEmoji(std::string_view text, size_t from) {
    size_t at = from;
#ifdef RAYOMD_EMOJI_SSE2
    const __m128i first = _mm_set1_epi8(static_cast<char>(0xE2)), third = _mm_set1_epi8(static_cast<char>(0xE3)), late = _mm_set1_epi8(static_cast<char>(0xEF));
    const auto load = [&](size_t offset) RAYOMD_HOT_LAMBDA { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(text.data() + at + offset)); };
    const auto higher = [](__m128i a, __m128i b) RAYOMD_HOT_LAMBDA { return _mm_max_epu8(a, b); };
    const auto highest = [&](size_t offset) RAYOMD_HOT_LAMBDA {
        return higher(higher(higher(load(offset), load(offset + 16)), higher(load(offset + 32), load(offset + 48))),
            higher(higher(load(offset + 64), load(offset + 80)), higher(load(offset + 96), load(offset + 112))));
    };
    // Most text has characters of one and two bytes only.
    const auto isLow = [&](__m128i most) RAYOMD_HOT_LAMBDA { return _mm_movemask_epi8(_mm_cmpeq_epi8(higher(most, first), most)) == 0; };
    const auto found = [&](size_t size) {
        for (size_t step = 0; step < size; step += 16) {
            const __m128i bytes = load(step);
            const __m128i few = _mm_or_si128(_mm_cmpeq_epi8(bytes, first), _mm_cmpeq_epi8(bytes, third));
            unsigned leads = static_cast<unsigned>(_mm_movemask_epi8(_mm_or_si128(few, _mm_cmpeq_epi8(higher(bytes, late), bytes))));
            for (size_t index = step; leads != 0; index++, leads >>= 1) {
                if ((leads & 1) != 0 && BeginsEmoji(text, at + index)) return true;
            }
        }
        return false;
    };
    for (; at + 256 <= text.size(); at += 256) {
        if (!isLow(higher(highest(0), highest(128))) && found(256)) return true;
    }
    // The last 128 bytes may be some of those before again.
    while (at < text.size() && text.size() - from >= 128) {
        const size_t next = std::min(at + 128, text.size());
        at = next - 128;
        if (!isLow(highest(0)) && found(128)) return true;
        at = next;
    }
#endif
    for (; at < text.size(); at++) {
        if (ByteAt(text, at) >= 0xE2 && BeginsEmoji(text, at)) return true;
    }
    return false;
}

size_t EmojiReferenceEnd(std::string_view text, size_t at, std::string& typed) {
    // Joiners, selectors and what they join may be references too, or not. Once to read them, and once up to the emoji's end.
    size_t next = at;
    for (size_t limit = kMaxEmojiBytes, round = 0; round < 2; round++) {
        typed.clear();
        for (next = at; typed.size() < limit && next < text.size();) {
            uint32_t c = 0;
            size_t length = MatchCharacterReference(text, next, c);
            if (length == 0 && !RayoMd::Text::DecodeUtf8(text, next, c, length)) break;
            if (c < 0x80) break;
            AppendUtf8(typed, c);
            next += length;
        }
        limit = EmojiEnd(typed, 0);
    }
    return next;
}

bool HasEmojiReference(std::string_view text, size_t from) {
    std::string typed;
    // Code has fewer of '#' than of '&'.
    for (size_t at = text.find('#', from); at != std::string_view::npos; at = text.find('#', at + 1)) {
        if (at > 0 && text[at - 1] == '&' && EmojiReferenceEnd(text, at - 1, typed) != at - 1) return true;
    }
    return false;
}

bool TypesMark(std::string_view text) {
    if (text.find(kEmojiMark) != std::string_view::npos) return true;
    for (size_t at = text.find("&#"); at != std::string_view::npos; at = text.find("&#", at + 2)) {
        size_t digit = at + 2;
        if ((ByteAt(text, digit) | 0x20) == 'x') digit++;
        while (ByteAt(text, digit) == '0') digit++;
        if (ByteAt(text, digit) == '4' && ByteAt(text, digit + 1) == ';') return true;
    }
    return false;
}

static ShapeFont ShapeFontOf(const ColorFont& font) {
    ShapeFont shape;
    shape.gsub = font.Table("GSUB");
    shape.gdef = font.Table("GDEF");
    shape.glyphCount = font.GlyphCount();
    shape.unitsPerEm = static_cast<uint16_t>(font.UnitsPerEm());
    shape.font = &font;
    shape.glyph = [](const void* of, uint32_t c) { return static_cast<const ColorFont*>(of)->GlyphOf(c); };
    shape.advance = [](const void* of, uint16_t glyph) { return static_cast<const ColorFont*>(of)->Advance(glyph); };
    return shape;
}

EmojiShaper::EmojiShaper(const ColorFont& font) : font_(font), shaper_(ShapeFontOf(font)) {}

void EmojiShaper::Shape(std::string_view emoji, std::vector<uint16_t>& glyphs) {
    std::vector<uint32_t> characters;
    for (size_t at = 0; at < emoji.size();) {
        const uint32_t c = Next(emoji, at);
        if (c == 0) break;
        // A selector has done its work, unless the font's sequences are written with it.
        if (c != kPictureSelector || font_.GlyphOf(c) != 0) characters.push_back(c);
    }
    std::vector<ShapedGlyph> shaped;
    // The shaper takes emoji for a script from the right, whose text it would turn around when told that this runs from the
    // left; the letters of flags do run from there.
    const bool right = !characters.empty() && !IsFlagLetter(characters[0]);
    shaper_.Shape(characters.data(), characters.size(), 0, 0, right, shaped);
    if (right) std::reverse(shaped.begin(), shaped.end());
    glyphs.clear();
    for (const ShapedGlyph& glyph : shaped) {
        if (glyph.advance != 0) glyphs.push_back(glyph.glyph);
    }
}

const ColorFont* EmojiFont() {
    if (gIsChosen) return gChosen;
    static const ColorFont* const found = []() -> const ColorFont* {
#ifdef _WIN32
        const wchar_t* const variable = _wgetenv(L"RAYOMD_EMOJI_FONT");
        if (variable != nullptr) return ColorFont::Open(RayoMd::File::PathToUtf8(variable)).release();
#else
        const char* const variable = std::getenv("RAYOMD_EMOJI_FONT");
        if (variable != nullptr) return ColorFont::Open(variable).release();
#endif
        for (size_t next = 0;;) {
            const std::string path = NextEmojiFont(next);
            if (path.empty()) return nullptr;
            if (std::unique_ptr<const ColorFont> font = ColorFont::Open(path)) return font.release();
        }
    }();
    return found;
}

void SetEmojiFont(const ColorFont* font) {
    gChosen = font;
    gIsChosen = true;
}

// ---- The marks of a build --------------------------------------------------------------------------------------------------

size_t EmojiSet::NumberOf(std::string_view mark) const {
    if (mark.size() < 2 || mark.size() > 7 || mark[0] != kEmojiMark) return SIZE_MAX;
    size_t number = 0;
    for (const char digit : mark.substr(1)) {
        if (!IsDigit(digit)) return SIZE_MAX;
        number = number * 10 + static_cast<size_t>(digit - kDigitZero);
    }
    return number < marks_.size() ? number : SIZE_MAX;
}

bool EmojiSet::Measure(std::string_view mark, uint32_t& picture, double& width) {
    const size_t number = NumberOf(mark);
    if (number == SIZE_MAX) return false;
    marks_[number].boxed = true;
    picture = marks_[number].shape;
    width = static_cast<double>(font_.Advance(shapes_[picture].glyph)) / font_.UnitsPerEm();
    return true;
}

std::string_view EmojiSet::TextOf(std::string_view mark) const {
    const size_t number = NumberOf(mark);
    return number != SIZE_MAX ? std::string_view(shapes_[marks_[number].shape].text) : std::string_view();
}

void EmojiSet::Show(std::string& content, uint32_t picture, double size, double x, double baseline) {
    int32_t& code = shapes_[picture].code;
    if (code < 0) {
        code = static_cast<int32_t>(shown_.size());
        shown_.push_back(picture);
    }
    const size_t index = static_cast<size_t>(code);
    constexpr const char* kHex = "0123456789ABCDEF";
    content += "BT /E";
    content += std::to_string(index / kCodes + 1);
    content += ' ';
    RayoMd::Text::AppendFixed2(content, size);
    content += " Tf ";
    RayoMd::Text::AppendFixed2(content, x);
    content += ' ';
    RayoMd::Text::AppendFixed2(content, baseline);
    content += " Td <";
    content += kHex[index % kCodes >> 4];
    content += kHex[index % kCodes & 15];
    content += "> Tj ET\n";
}

void EmojiSet::Restart() {
    for (Shape& shape : shapes_) shape.code = -1;
    shown_.clear();
    marks_.clear();
    met_ = 0;
    lost_ = false;
}

// The pass that writes the marks. It leaves alone what is not text: code, tags, addresses and the names links go by. It need
// not be exact, as Settle finds what it takes too much of; what it misses stays text. Searches that fail are remembered, and
// all of them are charged to what the text's size allows (Find): past that the rest stays as it is.
struct EmojiSet::Marker {
    EmojiSet& set;
    const std::string_view text;
    std::string& out;
    size_t at = 0;
    size_t copied = 0;              // of `text`, what is in `out`
    size_t work = text.size() * 32 + 65536;     // left, in bytes searched
    bool any = false;

    size_t paragraphEnd = 0;        // the next blank line, or the end
    size_t lineEnd = 0;
    enum Search : size_t { kParenthesis, kBracket, kTagEnd, kCommentEnd, kElementEnd, kBraceEnd, kFigure, kTicks = 12, kSearches = 24 };
    size_t failed[kSearches] = {};  // up to where such a search finds nothing
    char fence = 0;                 // of the code block it is in
    size_t fenceSize = 0;
    size_t fenceQuotes = 0;
    size_t fenceColumn = 0;         // of the item its first line begins
    bool labels = false;            // a link's name defined below has an emoji
    size_t linked = 0;              // up to there text is that of links with an address
    size_t figures = 0;             // up to there a picture may be a figure with a name

    size_t LineEnd() {
        if (at >= lineEnd) lineEnd = std::min(text.find('\n', at), text.size());
        return lineEnd;
    }

    size_t ParagraphEnd() {
        if (at < paragraphEnd) return paragraphEnd;
        for (size_t line = text.find('\n', at); line != std::string_view::npos; line = text.find('\n', line + 1)) {
            const size_t next = text.find_first_not_of(" \t\r>", line + 1);
            if (next == std::string_view::npos || text[next] == '\n') return paragraphEnd = std::max(line, at + 1);
        }
        return paragraphEnd = text.size();
    }

    // Where `wanted` is next, from `from` on and whole before `limit`; `limit` for nowhere.
    size_t Find(std::string_view wanted, size_t from, size_t limit) {
        const size_t found = std::min(text.substr(0, limit).find(wanted, from), limit);
        work -= std::min(work, found - std::min(from, found));
        return found;
    }

    // Goes on behind the next `closer`, searched from `from` on, before `limit`; false when there is none.
    bool SkipTo(Search search, std::string_view closer, size_t from, size_t limit) {
        if (at < failed[search]) return false;
        const size_t found = Find(closer, from, limit);
        if (found == limit) {
            failed[search] = limit;
            return false;
        }
        at = found + closer.size();
        return true;
    }

    void Mark() {
        SkipFrontMatter();
        labels = DefinesLabels();
        for (bool begins = true; at < text.size() && work != 0;) {
            if (begins && SkipLine()) continue;
            begins = text[at] == '\n';
            if (!SkipSyntax()) MarkEmoji();
        }
        out.append(text.substr(copied));
    }

    void SkipFrontMatter() {
        if (text.substr(0, 3) == "\xEF\xBB\xBF") at = 3;
        if (text.substr(at, 4) != "---\n" && text.substr(at, 5) != "---\r\n") return;
        const size_t end = text.find("\n---", at + 3);
        if (end != std::string_view::npos) at = end + 4;
    }

    // Whether a line defines a link by a name with an emoji: "[name]: address".
    bool DefinesLabels() const {
        for (size_t line = 0; line < text.size(); line++) {
            const size_t first = text.find_first_not_of(' ', line), end = std::min(text.find('\n', line), text.size());
            if (first < end && text[first] == '[') {
                const size_t close = text.substr(0, end).find("]:", first);
                if (close != std::string_view::npos && HasEmoji(text.substr(first, close - first))) return true;
            }
            line = end;
        }
        return false;
    }

    // At the start of a line: goes past one of a code block, or a definition; false for text.
    bool SkipLine() {
        const size_t end = LineEnd();
        size_t first = at, quotes = 0, column = 0;
        for (;;) {
            while (first < end && (text[first] == ' ' || text[first] == '\t')) first++;
            if (first < end && text[first] == '>') {
                quotes++;
                first++;
                continue;
            }
            // A bullet or a number, and what follows it.
            size_t marker = first;
            while (marker < end && marker - first < 9 && text[marker] >= '0' && text[marker] <= '9') marker++;
            const bool item = marker < end && (marker > first ? text[marker] == '.' || text[marker] == ')' : text[marker] == '-' || text[marker] == '*' || text[marker] == '+');
            if (!item || marker + 1 >= end || text[marker + 1] != ' ') break;
            first = marker + 2;
            column = first - at;
        }
        size_t run = first;
        while (run < end && (text[run] == '`' || text[run] == '~') && text[run] == text[first]) run++;
        const bool ticks = run - first >= 3;
        if (fence != 0) {
            const bool blank = first == end || text[first] == '\r';
            const bool left = quotes < fenceQuotes || (!blank && fenceColumn != 0 && column == 0 && first - at < fenceColumn);
            if (!left) {
                if (ticks && text[first] == fence && run - first >= fenceSize && text.find_first_not_of(" \t\r", run) >= end) fence = 0;
                at = std::min(end + 1, text.size());
                return true;
            }
            fence = 0;
        }
        if (ticks && (text[first] == '~' || text.substr(run, end - run).find('`') == std::string_view::npos)) {
            fence = text[first];
            fenceSize = run - first;
            fenceQuotes = quotes;
            fenceColumn = column;
            // ```{#lst:x caption="..."}: the caption is text.
            for (at = Find(kListingSign, run, end); at < end;) MarkEmoji();
            at = std::min(end + 1, text.size());
            return true;
        }
        if (first < end && text[first] == '[') {
            const size_t close = text.substr(0, end).find("]:", first);
            if (close == std::string_view::npos) return false;
            at = text[first + 1] == '^' ? close + 2 : std::min(end + 1, text.size());     // a note's text is text
            return at >= end;
        }
        return false;
    }

    // Goes past what begins at `at` and is no text, or over one character that begins nothing; false where an emoji may be.
    bool SkipSyntax() {
        const char next = at + 1 < text.size() ? text[at + 1] : '\0';
        switch (text[at]) {
        case '\\':
            // Before an emoji it is one that shows, but would escape a mark: that emoji stays text.
            at += 1 + (static_cast<signed char>(next) > 0);
            if (static_cast<signed char>(next) < 0) at = EmojiEnd(text, at);
            return true;
        case '`': {
            const size_t run = std::min(text.find_first_not_of('`', at), text.size()), size = run - at;
            const Search search = static_cast<Search>(kTicks + std::min<size_t>(size, kSearches - kTicks) - 1);
            const size_t limit = ParagraphEnd();
            size_t close = at < failed[search] ? limit : run;
            while (close < limit) {
                close = Find(text.substr(at, size), close, limit);
                const size_t behind = close < limit ? std::min(text.find_first_not_of('`', close), text.size()) : limit;
                if (close < limit && behind - close == size) break;
                close = behind;
            }
            if (close >= limit) failed[search] = limit;
            at = close < limit ? close + size : run;
            return true;
        }
        case '<':
            if ((next | 0x20) < 'a' && next != '/' && next != '!' && next != '?') break;
            if (text.compare(at, 4, "<!--") == 0) {
                if (SkipTo(kCommentEnd, "-->", at + 4, text.size())) return true;
                break;
            }
            for (const std::string_view name : { "<pre", "<code", "<script", "<style" }) {
                if (text.compare(at, name.size(), name) != 0) continue;
                const std::string close = "</" + std::string(name.substr(1)) + ">";
                if (SkipTo(kElementEnd, close, at, text.size())) return true;
            }
            if (SkipTo(kTagEnd, ">", at, ParagraphEnd())) return true;
            break;
        case '!':
            if (next != '[') break;
            if (ByteAt(text, at + 2) == '[' && ObsidianDialect()) {
                // "![[note]]" that stays a link has its text there; "![[picture.png]]" the picture's name.
                const std::string_view inner = text.substr(at + 3, Find("]]", at + 3, LineEnd()) - std::min(at + 3, LineEnd()));
                if (IsNoteTarget(inner.substr(0, inner.find_first_of("#|")))) {
                    at += 3;
                    return true;
                }
            }
            at++;
            if (at < figures) return true;
            // A picture's text, which stands in for it, up to the bracket: its address is behind that. That of a figure with a name
            // is its caption (crossref.h).
            if (const size_t before = at; SkipTo(kFigure, kFigureSign, at, ParagraphEnd())) {
                figures = at;
                at = before;
            } else if (SkipTo(kBracket, "]", at, ParagraphEnd())) {
                at--;
            }
            return true;
        case ']':
            if (next == '(') {
                const size_t open = at + 1, limit = ParagraphEnd();
                if (!SkipTo(kParenthesis, ")", open, limit)) break;
                // As many more as are opened within.
                for (size_t inner = Find("(", open + 1, at); inner < at && at < limit; inner = Find("(", inner + 1, at)) {
                    if (!SkipTo(kParenthesis, ")", at, limit)) break;
                }
                return true;
            }
            if (next == '[' && SkipTo(kBracket, "]", at + 1, ParagraphEnd())) return true;
            break;
        case '[':
            if (next == '^' && SkipTo(kBracket, "]", at, ParagraphEnd())) return true;
            if (next == '[' && ObsidianDialect()) break;        // "[[note]]", whose text is its address too
            if (labels && at >= linked) {
                const size_t before = at;
                if (!SkipTo(kBracket, "]", at, ParagraphEnd())) break;
                // "[text](address)" and "[text][name]" have their text here.
                const char behind = ByteAt(text, at) == '[' ? static_cast<char>(ByteAt(text, at + 1) == ']' ? 0 : '(') : static_cast<char>(ByteAt(text, at));
                if (behind != '(') return true;
                linked = at;        // each bracket before finds the same one
                at = before;
            }
            break;
        case '#':
            // A tag that is left out goes with its emoji.
            if (HiddenTags() && next != ' ' && (at == 0 || std::string_view(" \t\n").find(text[at - 1]) != std::string_view::npos)) {
                at = std::min(text.find_first_of(" \t\r\n", at), text.size());
                return true;
            }
            return false;           // or a keycap
        case '&': {
            std::string typed;
            const size_t end = next == '#' ? EmojiReferenceEnd(text, at, typed) : at;
            if (end == at) break;
            Put(typed, end);
            return true;
        }
        case '{':
            if (next == '#' && SkipTo(kBraceEnd, "}", at, LineEnd())) return true;
            break;
        case ':':
            if (text.compare(at, 3, "://") == 0) {
                at = std::min(text.find_first_of(" \t\r\n<>\"", at), text.size());
                return true;
            }
            break;
        default: return false;
        }
        at++;
        return true;
    }

    // Writes the mark of `emoji`, what `text` has up to `end`.
    void Put(std::string_view emoji, size_t end) {
        out.append(text.substr(copied, at - copied));
        copied = at;
        if (set.Put(emoji, out)) {
            any = true;
            copied = end;
        }
        at = end;
    }

    void MarkEmoji() {
        const unsigned char first = ByteAt(text, at);
        // What is ASCII begins a keycap at most.
        const size_t end = first >= 0xC2 || ByteAt(text, at + 1) >= 0xE2 ? EmojiEnd(text, at) : at;
        if (end == at) {
            at++;
            return;
        }
        Put(text.substr(at, end - at), end);
    }
};

bool EmojiSet::Mark(std::string_view markdown, std::string& out) {
    out.clear();
    out.reserve(markdown.size() + markdown.size() / 8 + 16);
    Marker marker{ *this, markdown, out };
    marker.Mark();
    return marker.any;
}

bool EmojiSet::Mark(const std::string& markdown, std::string& out, EmbedSet& embeds) {
    bool any = Mark(markdown, out);
    embeds.all = out;
    std::string marked;
    for (EmbedEntry& entry : embeds.entries) {
        any = Mark(entry.text, marked) || any;
        entry.text.swap(marked);
        embeds.all += '\n';
        embeds.all += entry.text;
    }
    return any;
}

// The glyphs of an emoji among shapes_.
const std::vector<uint32_t>& EmojiSet::ShapesOf(std::string_view emoji) {
    const auto [entry, added] = known_.try_emplace(std::string(emoji));
    std::vector<uint32_t>& shapes = entry->second;
    if (!added) return shapes;
    std::vector<uint16_t> glyphs;
    shaper_.Shape(emoji, glyphs);
    for (const uint16_t glyph : glyphs) {
        if (glyph == 0 || work_ > kMaxFontWork) return shapes;
        const ColorFont::Glyph& look = font_.Look(glyph);
        work_ += look.work;
        if (!look.drawable) return shapes;
    }
    for (size_t index = 0; index < glyphs.size(); index++) {
        shapes.push_back(static_cast<uint32_t>(shapes_.size()));
        shapes_.push_back({ index == 0 ? std::string(emoji) : std::string(), glyphs[index], -1 });
    }
    return shapes;
}

// Appends the marks of an emoji; false, with nothing appended, for one that stays text.
bool EmojiSet::Put(std::string_view emoji, std::string& out) {
    const uint32_t place = met_++;
    if (text_.size() <= place) text_.resize(place + 1);
    if (text_[place] || marks_.size() >= kMaxMarks) return false;
    const std::vector<uint32_t>& shapes = ShapesOf(emoji);
    for (const uint32_t shape : shapes) {
        char digits[8];
        char* first = digits + sizeof(digits);
        size_t number = marks_.size();
        do *--first = static_cast<char>(kDigitZero + number % 10); while ((number /= 10) != 0);
        out += kMarkSign;
        out += kEmojiMark;
        out.append(first, static_cast<size_t>(digits + sizeof(digits) - first));
        out += kMarkSign;
        marks_.push_back({ shape, place, false });
    }
    return !shapes.empty();
}

bool EmojiSet::Whole() const {
    return !lost_ && std::all_of(marks_.begin(), marks_.end(), [](const Placed& mark) { return mark.boxed; });
}

EmojiSet::Outcome EmojiSet::Settle() {
    bool more = false;
    for (const Placed& mark : marks_) {
        if (mark.boxed) continue;
        text_[mark.emoji] = true;
        more = true;
    }
    return more ? Outcome::Again : lost_ ? Outcome::Lost : Outcome::Whole;
}

void EmojiSet::NoteText(std::string_view painted, bool wide) {
    // Of a code of two bytes the first is 0.
    const auto is = [&](size_t at) { return !wide || (at > 0 && painted[at - 1] == 0); };
    for (size_t at = painted.find(kEmojiMark); at != std::string_view::npos; at = painted.find(kEmojiMark, at + 1)) {
        if (!is(at)) continue;
        // Its digits up to the dollar sign, which a line's end may part with operators.
        std::string mark(1, kEmojiMark);
        const size_t end = std::min(painted.size(), at + 400);
        for (size_t next = at + 1; next < end && !((painted[next] == '$' || painted[next] == kEmojiMark) && is(next)); next++) {
            if (IsDigit(painted[next]) && is(next)) mark += painted[next];
        }
        const size_t number = NumberOf(mark);
        if (number == SIZE_MAX) lost_ = true;
        else marks_[number].boxed = false;
    }
}

} // namespace TinyPdf::Internal
