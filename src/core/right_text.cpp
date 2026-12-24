// SPDX-License-Identifier: Apache-2.0

#include "right_text.h"

#include "unicode_props.h"

#include <algorithm>
#include <cstdlib>
#include <iterator>

namespace TinyPdf::Internal {
namespace {

// Codes for characters that need one of their own, a range after another: low ones first, as a font's CIDToGIDMap goes up to
// the highest. A character of the first two ranges gets a code itself (Reserved); the others are taken where the build
// shows none of their characters. None has the high byte of a carriage return or a parenthesis, which strings escape.
struct Range {
    uint16_t first, last;
};
constexpr Range kRanges[] = { { 0x0900, 0x0CFF }, { 0x0E00, 0x1FFF }, { 0xE000, 0xF8FF }, { 0xAC00, 0xD7A3 }, { 0x6000, 0x9FFF } };
constexpr size_t kMaxWord = 1024;       // characters shaped at once; a longer word in parts, which join
constexpr size_t kMaxMarks = 32;        // looked over for the letter that one joins to
constexpr uint32_t kLeftMark = 0x200E, kLeftIsolate = 0x2066, kIsolateEnd = 0x2069;

bool IsBlank(uint32_t c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// The scripts that run from the right, with their marks, digits and signs.
bool OfRightScript(uint32_t c) {
    return (c >= 0x0590 && c <= 0x08FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFC) ||
        (c >= 0x10800 && c <= 0x10FFF) || (c >= 0x1E800 && c <= 0x1EFFF);
}

// What only says which way text runs: it shows nothing.
bool IsDirectional(uint32_t c) {
    return c == 0x061C || c == kLeftMark || c == 0x200F || (c >= 0x202A && c <= 0x202E) || (c >= kLeftIsolate && c <= kIsolateEnd);
}

// Those of them that the algorithm leaves in the line, where they stand between others.
bool IsSign(uint32_t c) {
    return IsDirectional(c) && (c < 0x202A || c > 0x202E);
}

// The zero-width non-joiner and joiner.
bool IsJoinControl(uint32_t c) {
    return c == 0x200C || c == 0x200D;
}

bool IsMark(uint32_t c) {
    return BidiClassOf(c) == BidiClass::NSM;
}

bool IsRightLetter(BidiClass kind) {
    return kind == BidiClass::R || kind == BidiClass::AL;
}

// Whether what a character shows depends on its neighbours.
bool IsShaped(uint32_t c) {
    if (c < 0x0590) return false;
    const BidiClass kind = BidiClassOf(c);
    return IsRightLetter(kind) || (kind == BidiClass::NSM && OfRightScript(c));
}

// Most of those letters, without a look at the tables: Hebrew's, and Arabic's with Persian's, Urdu's and the like.
bool IsUsualRightLetter(uint32_t c) {
    return (c >= 0x05D0 && c <= 0x05EA) || (c >= 0x0620 && c <= 0x064A) || (c >= 0x066E && c <= 0x06D3 && c != 0x0670);
}

// Digits that some languages have in forms of their own.
bool IsArabicDigit(uint32_t c) {
    return (c >= 0x0660 && c <= 0x0669) || (c >= 0x06F0 && c <= 0x06F9);
}

bool IsLatin(uint32_t c) {
    return (c | 0x20) >= 'a' && (c | 0x20) <= 'z';
}

int16_t Short(int64_t value) {
    return static_cast<int16_t>(std::clamp<int64_t>(value, INT16_MIN, INT16_MAX));
}

} // namespace

uint32_t KeyIndex::Find(const uint32_t* key, size_t size) {
    if (entries_.size() * 4 >= slots_.size() * 3) Grow();
    uint32_t hash = 2166136261u;
    for (size_t at = 0; at < size; at++) hash = (hash ^ key[at]) * 16777619u;
    hash ^= hash >> 15;
    const size_t mask = slots_.size() - 1;
    size_t slot = hash & mask;
    for (; slots_[slot] != 0; slot = (slot + 1) & mask) {
        last_ = slots_[slot] - 1;
        const Entry& entry = entries_[last_];
        if (entry.hash == hash && entry.size == size && std::equal(key, key + size, keys_.begin() + entry.begin)) return entry.number;
    }
    last_ = entries_.size();
    slots_[slot] = static_cast<uint32_t>(last_ + 1);
    entries_.push_back({ hash, static_cast<uint32_t>(keys_.size()), static_cast<uint32_t>(size), kNew });
    keys_.insert(keys_.end(), key, key + size);
    return kNew;
}

void KeyIndex::Grow() {
    slots_.assign(std::max<size_t>(slots_.size() * 2, 1024), 0);
    const size_t mask = slots_.size() - 1;
    for (size_t index = 0; index < entries_.size(); index++) {
        size_t slot = entries_[index].hash & mask;
        while (slots_[slot] != 0) slot = (slot + 1) & mask;
        slots_[slot] = static_cast<uint32_t>(index + 1);
    }
}

void RightText::FreeSlots::operator()(uint16_t* slots) const {
    std::free(slots);
}

RightText::RightText(std::string_view source) : source_(source) {}

RightText::~RightText() = default;

void RightText::SetLanguage(std::string_view language) {
    // The tags as HarfBuzz gives them.
    static constexpr char kTags[][2][5] = { { "ar", "ARA " }, { "fa", "FAR " }, { "ur", "URD " }, { "he", "IWR " }, { "iw", "IWR " }, { "ps", "PAS " },
        { "ckb", "KUR " }, { "ku", "KUR " }, { "sd", "SND " }, { "ug", "UYG " }, { "ks", "KSH " }, { "yi", "JII " } };
    const std::string_view primary = language.substr(0, language.find('-'));
    for (const auto& tag : kTags) {
        if (primary.size() != std::char_traits<char>::length(tag[0]) ||
            !std::equal(primary.begin(), primary.end(), tag[0], [](char a, char b) { return (a | 0x20) == b; })) continue;
        for (size_t at = 0; at < 4; at++) language_ = language_ << 8 | static_cast<unsigned char>(tag[1][at]);
        return;
    }
}

bool RightText::Reserved(uint32_t c) const {
    if (c < kRanges[0].first || c > 0xFFFF) return false;
    for (size_t range = 0; range < std::size(kRanges); range++) {
        if ((ranges_ >> range & 1) != 0 && c >= kRanges[range].first && c <= kRanges[range].last) return true;
    }
    return false;
}

bool RightText::Plain(std::wstring_view text) const {
    for (const wchar_t unit : text) {
        const uint32_t c = static_cast<uint16_t>(unit);
        if (c < 0x0590) continue;
        if (OfRightScript(c) || IsDirectional(c) || Reserved(c)) return false;
        if (c == 0xD802 || c == 0xD803 || c == 0xD83A || c == 0xD83B) return false;   // the first halves of the last of those scripts
    }
    return true;
}

void RightText::Begin(bool fromRight) {
    fromRight_ = fromRight;
    chars_.clear();
    pieces_.clear();
}

void RightText::Add(std::wstring_view text, uint8_t face, uint8_t kind) {
    const uint32_t first = static_cast<uint32_t>(chars_.size());
    chars_.resize(first + text.size());
    uint32_t* out = chars_.data() + first;
    for (size_t at = 0; at < text.size(); at++) {
        uint32_t c = static_cast<uint16_t>(text[at]);
        if (c >= 0xD800 && c <= 0xDBFF && at + 1 < text.size() && (text[at + 1] & 0xFC00) == 0xDC00) {
            c = 0x10000 + ((c - 0xD800) << 10) + (static_cast<uint16_t>(text[++at]) - 0xDC00u);
        }
        *out++ = IsBlank(c) ? ' ' : c;
    }
    chars_.resize(static_cast<size_t>(out - chars_.data()));
    pieces_.push_back({ first, static_cast<uint32_t>(chars_.size()), 0, 0, 0, 0, face, kind, false });
}

void RightText::AddBox(uint32_t like) {
    const uint32_t first = static_cast<uint32_t>(chars_.size());
    pieces_.push_back({ first, first + 1, 0, 0, 0, 0, 0, 0, true });
    chars_.push_back(like);
}

// Whether chars_[first, last), a link in text from the right, has letters and nothing of a script that runs from there.
bool RightText::RunsApart(size_t first, size_t last) const {
    bool letters = false;
    for (size_t at = first; at < last; at++) {
        if (OfRightScript(chars_[at])) return false;
        letters = letters || BidiClassOf(chars_[at]) == BidiClass::L;
    }
    return letters;
}

// Whether FindLevels has to mark something.
bool RightText::NeedsMarks() const {
    if (std::any_of(pieces_.begin(), pieces_.end(), [this](const Piece& piece) { return (piece.kind & (fromRight_ ? kCode | kLink : kCode)) != 0; })) return true;
    if (!fromRight_) return false;
    for (size_t at = 0; at < chars_.size(); at++) {
        const uint32_t c = chars_[at];
        if (c == '+' || c == '#' || (c == '.' && at + 1 < chars_.size() && IsLatin(chars_[at + 1]))) return true;
    }
    return false;
}

// The level of each of chars_, with code and links apart from the text around them. Of text from the right also what a name
// in Latin letters ends or begins with stays on its side: "C++", "C#", ".NET" (rule HL3 of the algorithm allows such signs).
const uint8_t* RightText::FindLevels() {
    if (!NeedsMarks()) {
        bidi_.Resolve(chars_.data(), chars_.size(), fromRight_ ? 1 : 0);
        return bidi_.Levels().data();
    }
    marked_.clear();
    places_.clear();
    // Pieces [begin, end).
    const auto add = [&](size_t begin, size_t end, bool apart) {
        if (apart) {
            marked_.push_back(kLeftIsolate);
            pieces_[begin].open = static_cast<uint32_t>(marked_.size());
        }
        for (size_t at = pieces_[begin].first; at < pieces_[end - 1].last; at++) {
            const uint32_t c = chars_[at];
            const uint32_t before = at > 0 ? chars_[at - 1] : ' ', after = at + 1 < chars_.size() ? chars_[at + 1] : ' ';
            const bool names = fromRight_ && !apart;
            if (names && c == '.' && IsLatin(after) && (IsBlank(before) || before == '(')) marked_.push_back(kLeftMark);
            places_.push_back(static_cast<uint32_t>(marked_.size()));
            marked_.push_back(c);
            if (names && (c == '+' || c == '#') && after != c && !IsLatin(after) && (IsLatin(before) || (before == c && at > 1 && IsLatin(chars_[at - 2])))) {
                marked_.push_back(kLeftMark);
            }
        }
        if (apart) {
            marked_.push_back(kIsolateEnd);
            pieces_[end - 1].close = static_cast<uint32_t>(marked_.size());
        }
    };
    for (size_t piece = 0; piece < pieces_.size();) {
        size_t next = piece + 1;
        if ((pieces_[piece].kind & kLink) != 0) {
            while (next < pieces_.size() && (pieces_[next].kind & kGoesOn) != 0) next++;
            if (fromRight_ && RunsApart(pieces_[piece].first, pieces_[next - 1].last)) {
                add(piece, next, true);
                piece = next;
                continue;
            }
        }
        for (; piece < next; piece++) add(piece, piece + 1, (pieces_[piece].kind & kCode) != 0);
    }
    bidi_.Resolve(marked_.data(), marked_.size(), fromRight_ ? 1 : 0);
    const std::vector<uint8_t>& levels = bidi_.Levels();
    charLevels_.resize(chars_.size());
    for (size_t at = 0; at < charLevels_.size(); at++) charLevels_[at] = levels[places_[at]];
    return charLevels_.data();
}

void RightText::Resolve() {
    codes_.clear();
    levels_.clear();
    signs_.clear();
    top_ = bottom_ = 0;
    next_ = nextSign_ = 0;
    line_.clear();
    stretches_.clear();
    const uint8_t* const levels = FindLevels();
    const uint32_t* const chars = chars_.data();
    for (Piece& piece : pieces_) {
        piece.codes = static_cast<uint32_t>(codes_.size());
        if (piece.open != 0) signs_.push_back({ piece.codes, bidi_.Levels()[piece.open - 1] });
        textFace_ = piece.face;
        for (size_t at = piece.first; at < piece.last;) {
            const uint32_t c = chars[at];
            const uint8_t level = levels[at];
            size_t end = at + 1;
            if (piece.box) {
                codes_ += static_cast<wchar_t>(kBox);
            } else if (c == ' ') {
                codes_ += L' ';
            } else if (!IsDirectional(c)) {
                const size_t last = std::min<size_t>(piece.last, at + kMaxWord);
                while (end < last && levels[end] == level && chars[end] != ' ' && !IsDirectional(chars[end])) end++;
                AddWord(at, end, (level & 1) != 0);
            } else if (IsSign(c)) {
                signs_.push_back({ static_cast<uint32_t>(codes_.size()), level });
            }
            levels_.resize(codes_.size(), level);
            at = end;
        }
        piece.codesEnd = static_cast<uint32_t>(codes_.size());
        if (piece.close != 0) signs_.push_back({ piece.codesEnd, bidi_.Levels()[piece.close - 1] });
    }
}

// The face that shows a character of the piece's text: its own, or for one of a script from the right the first that has it,
// where the one for them goes first and its own next.
uint8_t RightText::FaceFor(uint32_t c) const {
    if (!OfRightScript(c)) return textFace_;
    const bool script = faces_[kScriptFace].glyphs != nullptr;
    if (script && GlyphOf(kScriptFace, c) != 0) return kScriptFace;
    if (GlyphOf(textFace_, c) != 0) return textFace_;
    for (const uint8_t face : { static_cast<uint8_t>(0), kOtherFace, static_cast<uint8_t>(kOtherFace + 1) }) {
        if (faces_[face].glyphs != nullptr && GlyphOf(face, c) != 0) return face;
    }
    return script ? kScriptFace : textFace_;    // which may have the parts of it
}

uint16_t RightText::GlyphOf(uint8_t face, uint32_t c) const {
    const ShapeFont& font = faces_[face].shape;
    return font.glyph(font.font, c);
}

// As the renderers measure one (TtfFont::WidthForCid).
uint16_t RightText::WidthOf(uint8_t face, uint16_t glyph) const {
    const Face& of = faces_[face];
    return static_cast<uint16_t>((of.shape.advance(of.shape.font, glyph) * 1000u + of.unitsPerEm / 2u) / of.unitsPerEm);
}

// The character beside chars_[at] that a letter there may join to; 0 for none.
uint32_t RightText::Neighbour(size_t at, bool before) const {
    for (size_t step = 0; step < kMaxMarks; step++) {
        if (before ? at == 0 : at == chars_.size()) return 0;
        const uint32_t c = chars_[before ? --at : at++];
        if (JoiningTypeOf(c) != JoiningType::Transparent) return c;
    }
    return 0;
}

// The codes of chars_[begin, end), a word or a part of one that runs one way.
void RightText::AddWord(size_t begin, size_t end, bool fromRight) {
    const uint32_t* const first = chars_.data() + begin;
    const uint32_t* const last = chars_.data() + end;
    if (!IsUsualRightLetter(*first) && std::none_of(first, last, [this](uint32_t c) { return IsShaped(c) || (language_ != 0 && IsArabicDigit(c)); })) {
        for (const uint32_t* c = first; c != last; c++) AddCharacter(*c, fromRight);
        return;
    }
    const auto joins = [&](size_t at, bool toLeft) {
        const bool apart = toLeft ? at == 0 || chars_[at - 1] == ' ' : at == chars_.size() || chars_[at] == ' ';
        return static_cast<uint32_t>(apart ? JoiningType::None : JoiningTypeOf(Neighbour(at, toLeft)));
    };
    key_.assign(first, last);
    key_.push_back(joins(begin, true) << 12 | joins(end, false) << 8 | (fromRight ? 16u : 0u) | textFace_);
    const uint32_t known = knownWords_.Find(key_.data(), key_.size());
    if (known != KeyIndex::kNew) {
        const Word& word = words_[known];
        codes_.append(wordCodes_, word.begin, word.size);
        top_ = std::max<int>(top_, word.top);
        bottom_ = std::min<int>(bottom_, word.bottom);
        return;
    }
    knownWords_.Set(static_cast<uint32_t>(words_.size()));
    const size_t start = codes_.size();
    for (size_t at = begin; at < end;) {
        const uint8_t of = FaceFor(chars_[at]);
        size_t to = at + 1;
        while (to < end && (IsMark(chars_[to]) || IsJoinControl(chars_[to]) || FaceFor(chars_[to]) == of)) to++;
        ShapePart(at, to, of, fromRight);
        at = to;
    }
    Word word{ static_cast<uint32_t>(wordCodes_.size()), static_cast<uint32_t>(codes_.size() - start), 0, 0 };
    for (size_t at = start; at < codes_.size(); at++) {
        const Code* const made = Find(static_cast<uint16_t>(codes_[at]));
        if (made == nullptr) continue;
        word.top = std::max(word.top, made->top);
        word.bottom = std::min(word.bottom, made->bottom);
    }
    top_ = std::max<int>(top_, word.top);
    bottom_ = std::min<int>(bottom_, word.bottom);
    words_.push_back(word);
    wordCodes_.append(codes_, start, std::wstring::npos);
}

void RightText::ShapePart(size_t begin, size_t end, uint8_t face, bool fromRight) {
    const uint32_t* const text = chars_.data() + begin;
    shaped_.assign(text, text + (end - begin));
    for (uint32_t& c : shaped_) {
        const uint32_t mirror = fromRight ? BidiMirror(c) : c;
        if (mirror != c && GlyphOf(face, mirror) != 0) c = mirror;
    }
    if (shapers_[face] == nullptr) shapers_[face] = std::make_unique<Shaper>(faces_[face].shape);
    run_.clear();
    shapers_[face]->Shape(shaped_.data(), shaped_.size(), Neighbour(begin, true), Neighbour(end, false), fromRight, run_);

    // Its clusters as they are read.
    const size_t count = run_.size();
    const auto cluster = [&](size_t index) {
        return index == count ? static_cast<uint32_t>(shaped_.size()) : run_[fromRight ? count - 1 - index : index].cluster;
    };
    const auto after = [&](size_t index) {
        const uint32_t own = cluster(index);
        do index++;
        while (index < count && cluster(index) == own);
        return index;
    };
    for (size_t at = 0; at < count;) {
        const size_t glyphsEnd = after(at);
        size_t next = glyphsEnd;
        // Join controls after a letter, which show nothing, share its place.
        while (next < count && IsJoinControl(text[cluster(next)]) && cluster(after(next)) == cluster(next) + 1) next = after(next);
        AddCluster(text + cluster(at), cluster(next) - cluster(at), run_.data() + (fromRight ? count - glyphsEnd : at), glyphsEnd - at, face, fromRight);
        at = next;
    }
}

// A code for each character of a cluster: its letters share its width and the one furthest left draws all of it; marks
// have no width.
void RightText::AddCluster(const uint32_t* text, size_t size, const ShapedGlyph* glyphs, size_t count, uint8_t face, bool fromRight) {
    cluster_.clear();
    int64_t pen = 0;
    uint32_t lacking = 0;
    for (size_t index = 0; index < count; index++) {
        const ShapedGlyph& glyph = glyphs[index];
        if (glyph.glyph != 0) cluster_.push_back({ glyph.glyph, Short(pen + glyph.x), Short(glyph.y) });
        else lacking++;
        pen += glyph.advance;
    }
    if (cluster_.empty()) {
        // The font has none of it: its letters as they are, which the renderers count.
        for (size_t at = 0; at < size; at++) {
            if (IsMark(text[at])) missing++;
            else if (!IsJoinControl(text[at])) AddRaw(text[at]);
        }
        return;
    }
    missing += lacking;    // marks it does not have, which keep an empty code
    const uint32_t unitsPerEm = faces_[face].unitsPerEm;
    const uint32_t width = static_cast<uint32_t>((std::clamp<int64_t>(pen, 0, INT16_MAX) * 1000 + unitsPerEm / 2) / unitsPerEm);
    // Marks without a letter: the first is drawn as one.
    size_t letters = 0;
    for (size_t at = 0; at < size; at++) letters += !IsMark(text[at]);
    const bool alone = letters == 0;
    if (alone) letters = 1;
    size_t letter = 0;
    for (size_t at = 0; at < size; at++) {
        const uint32_t c = text[at];
        if (alone ? at != 0 : IsMark(c)) {
            AddMade(face, 0, c, nullptr, 0);
            continue;
        }
        const size_t place = fromRight ? letters - 1 - letter : letter;    // from the left
        const uint32_t share = static_cast<uint32_t>(width * (place + 1) / letters - width * place / letters);
        letter++;
        const Glyph* const first = cluster_.data();
        if (size == 1 && cluster_.size() == 1 && first->x == 0 && first->y == 0 && face == textFace_ && !Reserved(c) &&
            GlyphOf(face, c) == first->id && WidthOf(face, first->id) == share) {
            AddRaw(c);
        } else {
            AddMade(face, share, c, first, place == 0 ? cluster_.size() : 0);
        }
    }
}

// A character whose neighbours do not matter.
void RightText::AddCharacter(uint32_t c, bool fromRight) {
    uint8_t of = FaceFor(c);
    const uint32_t mirror = fromRight ? BidiMirror(c) : c;
    uint16_t glyph = GlyphOf(of, mirror);
    const bool mirrored = mirror != c && glyph != 0;
    if (!mirrored) glyph = GlyphOf(of, c);
    // One that cannot stand for itself is shown by any font that has it.
    for (uint8_t face = 0; glyph == 0 && face < kFaces && Reserved(c); face++) {
        if (faces_[face].glyphs == nullptr) continue;
        glyph = GlyphOf(face, c);
        if (glyph != 0) of = face;
    }
    if (of == textFace_ && !mirrored && !Reserved(c)) {
        AddRaw(c);
    } else if (glyph != 0) {
        const Glyph drawn{ glyph, 0, 0 };
        AddMade(of, WidthOf(of, glyph), c, &drawn, 1);
    } else if (Reserved(c)) {
        // It cannot be its own code, which the renderers show as '?' and count.
        glyph = GlyphOf(of, '?');
        const Glyph drawn{ glyph, 0, 0 };
        AddMade(of, WidthOf(of, glyph), c, &drawn, 1);
        missing++;
        if (c <= 0xFFFF) lacked.push_back(static_cast<uint16_t>(c));
    } else {
        AddRaw(c);
    }
}

void RightText::AddRaw(uint32_t c) {
    if (c > 0xFFFF) {
        codes_ += static_cast<wchar_t>(0xD800 + ((c - 0x10000) >> 10));
        c = 0xDC00 + (c & 0x3FF);
    }
    codes_ += static_cast<wchar_t>(c);
}

void RightText::AddMade(uint8_t face, uint32_t width, uint32_t c, const Glyph* glyphs, size_t count) {
    const uint32_t code = Make(face, width, c, glyphs, count);
    AddRaw(code != 0 ? code : c);
}

wchar_t RightText::Blank(uint8_t face, uint8_t own) {
    const uint32_t code = Make(face, WidthOf(own, GlyphOf(own, ' ')), ' ', nullptr, 0);
    return code != 0 ? static_cast<wchar_t>(code) : L' ';
}

// The code of `face` for this character, width and glyphs; 0 where none is left.
uint32_t RightText::Make(uint8_t face, uint32_t width, uint32_t c, const Glyph* glyphs, size_t count) {
    key_.assign({ width << 8 | face, c });
    for (size_t index = 0; index < count; index++) {
        key_.push_back(glyphs[index].id);
        key_.push_back(static_cast<uint32_t>(static_cast<uint16_t>(glyphs[index].x)) << 16 | static_cast<uint16_t>(glyphs[index].y));
    }
    const uint32_t known = known_.Find(key_.data(), key_.size());
    const uint32_t code = known != KeyIndex::kNew ? known : NextCode();
    if (known == KeyIndex::kNew) known_.Set(code);
    if (code == 0 || known != KeyIndex::kNew) return code;
    const Face& of = faces_[face];
    int top = 0, bottom = 0;
    for (size_t index = 0; index < count; index++) {
        int16_t box[4] = {};
        if (of.shape.box == nullptr || !of.shape.box(of.shape.font, glyphs[index].id, box)) continue;
        top = std::max(top, box[3] + glyphs[index].y);
        bottom = std::min(bottom, box[1] + glyphs[index].y);
    }
    made_.push_back({ c, static_cast<uint32_t>(glyphs_.size()), static_cast<uint16_t>(count), static_cast<uint16_t>(width),
        Short(static_cast<int64_t>(top) * 1000 / of.unitsPerEm), Short(static_cast<int64_t>(bottom) * 1000 / of.unitsPerEm), face });
    if (count != 0) glyphs_.insert(glyphs_.end(), glyphs, glyphs + count);
    slots_[code] = static_cast<uint16_t>(made_.size());
    // The font's own glyph where that is all of it, else one built for it, as long as there are numbers for them.
    const size_t built = of.shape.glyphCount + built_[face].size();
    const bool own = count == 1 && glyphs->x == 0 && glyphs->y == 0 && WidthOf(face, glyphs->id) == width;
    if (!own && built <= 0xFFFF) {
        of.glyphs[code] = static_cast<uint16_t>(built);
        built_[face].push_back(static_cast<uint16_t>(code));
    } else {
        of.glyphs[code] = count != 0 ? glyphs->id : GlyphOf(face, ' ');
    }
    return code;
}

// 0 when none is left.
uint32_t RightText::NextCode() {
    if (slots_ == nullptr) {
        slots_.reset(static_cast<uint16_t*>(std::calloc(0x10000, sizeof(uint16_t))));
        if (slots_ == nullptr) std::abort();
        nextCode_ = kRanges[0].first;
        lastCode_ = kRanges[0].last;
    }
    while (nextCode_ > lastCode_) {
        if (range_ + 1 >= std::size(kRanges)) return 0;
        const Range& range = kRanges[++range_];
        bool shown = false;
        for (size_t at = 0; at + 2 < source_.size() && !shown && (ranges_ >> range_ & 1) == 0; at++) {
            const auto byte = [&](size_t offset) { return static_cast<uint32_t>(static_cast<unsigned char>(source_[at + offset])); };
            if ((byte(0) & 0xF0) != 0xE0) continue;    // three bytes in UTF-8
            const uint32_t c = (byte(0) & 15) << 12 | (byte(1) & 63) << 6 | (byte(2) & 63);
            shown = c >= range.first && c <= range.last;
        }
        if (shown) continue;
        ranges_ |= 1u << range_;
        nextCode_ = range.first;
        lastCode_ = range.last;
    }
    return nextCode_++;
}

void RightText::Put(std::wstring_view codes, uint32_t tag, bool apart) {
    if (codes.empty()) return;
    const size_t begin = line_.size();
    line_ += codes;
    if (codes.front() != L' ') {
        while (next_ < codes_.size() && codes_[next_] == L' ') next_++;
    }
    // Most often the paragraph's own codes from there on.
    if (codes_.compare(next_, codes.size(), codes) == 0) {
        AddStretches(begin, line_.size(), tag, apart);
        if (codes.back() == L' ') next_--;    // the next word finds its blank there
        return;
    }
    // Else words that are more than a blank apart there.
    for (size_t at = begin; at < line_.size();) {
        size_t end = at + 1;
        const bool blank = line_[at] == L' ';
        if (!blank) {
            while (next_ < codes_.size() && codes_[next_] == L' ') next_++;
            while (end < line_.size() && line_[end] != L' ') end++;
        }
        AddStretches(at, end, tag, apart);
        if (blank) next_--;
        at = end;
    }
}

// line_[begin, end), codes_ from next_ on, as stretches of one level each, with the signs between them; the blanks they start
// with on their own with `apart`.
void RightText::AddStretches(size_t begin, size_t end, uint32_t tag, bool& apart) {
    const uint8_t around = static_cast<uint8_t>(fromRight_);
    const auto levelAt = [&](size_t place) { return place < levels_.size() ? levels_[place] : around; };
    for (size_t at = begin; at < end;) {
        for (; nextSign_ < signs_.size() && signs_[nextSign_].before <= next_; nextSign_++) {
            stretches_.push_back({ tag, static_cast<uint32_t>(at), static_cast<uint32_t>(at), signs_[nextSign_].level, false });
        }
        const size_t most = nextSign_ < signs_.size() ? std::min(end, at + (signs_[nextSign_].before - next_)) : end;
        const uint8_t level = levelAt(next_);
        const bool blank = apart && line_[at] == L' ';
        const size_t first = at++;
        next_++;
        while (at < most && levelAt(next_) == level && (!apart || (line_[at] == L' ') == blank)) at++, next_++;
        if (!blank) apart = false;
        stretches_.push_back({ tag, static_cast<uint32_t>(first), static_cast<uint32_t>(at), level, blank });
    }
}

void RightText::PutBox(uint32_t tag) {
    constexpr wchar_t kUnit = static_cast<wchar_t>(kBox);
    Put(std::wstring_view(&kUnit, 1), tag);
}

void RightText::PutBlanks(size_t count, uint32_t tag) {
    if (count == 0) return;
    const uint32_t begin = static_cast<uint32_t>(line_.size());
    line_.append(count, L' ');
    stretches_.push_back({ tag, begin, static_cast<uint32_t>(line_.size()), static_cast<uint8_t>(fromRight_), false });
}

const std::vector<RightText::Part>& RightText::EndLine(bool mirrored, bool byWay) {
    // Codes of one level stay together, so it is their stretches that change places.
    stretchLevels_.clear();
    for (const Stretch& stretch : stretches_) stretchLevels_.push_back(stretch.level);
    Bidi::Order(stretchLevels_.data(), stretchLevels_.size(), order_);
    shown_.clear();
    parts_.clear();
    const Stretch* before = nullptr;
    for (const uint32_t index : order_) {
        const Stretch& stretch = stretches_[index];
        if (stretch.begin == stretch.end) continue;    // a sign
        const uint32_t begin = static_cast<uint32_t>(shown_.size());
        if (before == nullptr || before->tag != stretch.tag || before->blank != stretch.blank || (byWay && before->level != stretch.level)) {
            parts_.push_back({ stretch.tag, begin, begin, stretch.blank, (stretch.level & 1) != 0, stretch.begin });
        }
        before = &stretch;
        shown_.append(line_, stretch.begin, stretch.end - stretch.begin);
        if ((stretch.level & 1) != 0) {
            std::reverse(shown_.begin() + begin, shown_.end());
            // The halves of a character beyond U+FFFF keep their order.
            for (size_t at = begin; at + 1 < shown_.size(); at++) {
                if ((shown_[at] & 0xFC00) == 0xDC00 && (shown_[at + 1] & 0xFC00) == 0xD800) std::swap(shown_[at], shown_[at + 1]);
            }
        }
        parts_.back().end = static_cast<uint32_t>(shown_.size());
        parts_.back().first = std::min(parts_.back().first, stretch.begin);
    }
    if (mirrored) std::reverse(parts_.begin(), parts_.end());
    line_.clear();
    stretches_.clear();
    return parts_;
}

int RightText::Depth(std::wstring_view codes) const {
    int bottom = 0;
    for (const wchar_t code : codes) {
        const Code* const made = Find(static_cast<uint16_t>(code));
        if (made != nullptr) bottom = std::min<int>(bottom, made->bottom);
    }
    return -bottom;
}

bool RightText::ShowsFromRight(std::wstring_view codes) const {
    return std::any_of(codes.begin(), codes.end(), [this](wchar_t code) { return IsRightLetter(BidiClassOf(CharacterOf(code))); });
}

std::wstring RightText::Read(std::wstring_view codes) const {
    std::wstring text;
    for (const wchar_t code : codes) {
        const uint32_t c = CharacterOf(code);
        if (c <= 0xFFFF) text += static_cast<wchar_t>(c);
    }
    if (ShowsFromRight(codes)) std::reverse(text.begin(), text.end());
    return text;
}

void RightText::WaysOf(std::wstring_view codes, std::vector<uint8_t>& ways) const {
    ways.assign(codes.size(), 2);
    uint8_t way = 2;
    size_t open = 0;    // signs before the first letter go as it does
    for (size_t at = 0; at < codes.size(); at++) {
        switch (BidiClassOf(CharacterOf(codes[at]))) {
        case BidiClass::R:
        case BidiClass::AL:
        case BidiClass::NSM: way = 1; break;
        case BidiClass::L:
        case BidiClass::EN:
        case BidiClass::AN: way = 0; break;
        default: break;
        }
        ways[at] = way;
        if (way == 2) continue;
        for (; open < at && ways[open] == 2; open++) ways[open] = way;
        open = at;
    }
    std::replace(ways.begin(), ways.end(), static_cast<uint8_t>(2), static_cast<uint8_t>(fromRight_));
}

std::wstring RightText::Line(std::wstring_view text, uint8_t face, uint8_t base) {
    if (base == Bidi::kAuto) {
        base = 0;
        for (const wchar_t unit : text) {
            const BidiClass kind = BidiClassOf(static_cast<uint16_t>(unit));
            if (kind != BidiClass::L && !IsRightLetter(kind)) continue;
            base = kind != BidiClass::L;
            break;
        }
    }
    if (base == 0 && Plain(text)) return std::wstring(text);
    Begin(base != 0);
    Add(text, face);
    Resolve();
    Put(Codes(0), 0);
    EndLine(false);
    return shown_;
}

} // namespace TinyPdf::Internal
