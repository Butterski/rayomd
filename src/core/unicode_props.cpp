// SPDX-License-Identifier: Apache-2.0

#include "unicode_props.h"

#include <algorithm>
#include <cstddef>
#include <iterator>

namespace TinyPdf::Internal {
namespace {

// A character and the one that mirrors it, and as many after it as `kind` counts.
enum MirrorKind : uint8_t {
    kMirrorCount = 0x1F,
    kMirrorTurns = 0x20,    // each two characters mirror each other; else all are as far from theirs as the first
    kMirrorOpens = 0x40,    // brackets, the first an opening one
    kMirrorCloses = 0x80,   // a closing bracket
};

struct CharacterPair {
    uint16_t composed, base, mark;
};

#include "unicode_props.inc"

constexpr uint32_t kTableEnd = 0x20000;

constexpr uint8_t Packed(BidiClass type, JoiningType joining) {
    return static_cast<uint8_t>(static_cast<unsigned>(type) | static_cast<unsigned>(joining) << 5);
}

// Of the planes past the tables: ideographs, private use, the tags and variation selectors of plane 14, noncharacters.
uint8_t FarProperties(uint32_t codePoint) {
    if (codePoint > 0x10FFFF) return Packed(BidiClass::L, JoiningType::None);
    if ((codePoint & 0xFFFE) == 0xFFFE) return Packed(BidiClass::BN, JoiningType::None);
    if (codePoint < 0xE0000 || codePoint > 0xE0FFF) return Packed(BidiClass::L, JoiningType::None);
    if (codePoint >= 0xE0100 && codePoint <= 0xE01EF) return Packed(BidiClass::NSM, JoiningType::Transparent);
    const bool tag = codePoint == 0xE0001 || (codePoint >= 0xE0020 && codePoint <= 0xE007F);
    return Packed(BidiClass::BN, tag ? JoiningType::Transparent : JoiningType::None);
}

uint8_t Properties(uint32_t codePoint) {
    if (codePoint >= kTableEnd) return FarProperties(codePoint);
    const size_t middle = size_t(kPropertyTop[codePoint >> 7]) * 8 + (codePoint >> 4 & 7);
    return kPropertyLeaves[kPropertyMiddle[middle] + (codePoint & 15)];
}

// The mirrors past U+FFFF are in U+1D800 to U+1DFFF: the tables have them less 0x10000, where the surrogates are.
constexpr uint32_t kFarMirrors = 0x1D800;
constexpr bool IsFarMirror(uint32_t codePoint) { return (codePoint & ~uint32_t(0x7FF)) == kFarMirrors; }
constexpr bool IsSurrogate(uint32_t codePoint) { return (codePoint & ~uint32_t(0x7FF)) == 0xD800; }

// The character that mirrors `codePoint`, or 0, and whether they are brackets: kMirrorOpens or kMirrorCloses for the first.
uint32_t FindMirror(uint32_t codePoint, uint8_t& bracket) {
    bracket = 0;
    if (IsSurrogate(codePoint) || (codePoint > 0xFFFF && !IsFarMirror(codePoint))) return 0;
    const uint16_t character = static_cast<uint16_t>(codePoint);
    const uint16_t* const after = std::upper_bound(std::begin(kMirrorFirst), std::end(kMirrorFirst), character);
    if (after == std::begin(kMirrorFirst)) return 0;
    const size_t run = static_cast<size_t>(after - std::begin(kMirrorFirst)) - 1;
    const uint32_t offset = character - uint32_t(kMirrorFirst[run]);
    const uint8_t kind = kMirrorKinds[run];
    if (offset >= (kind & kMirrorCount)) return 0;
    bracket = kind & (kMirrorOpens | kMirrorCloses);
    if (bracket != 0 && (kind & kMirrorTurns) != 0 && (offset & 1) != 0) bracket = kMirrorCloses;
    const uint32_t mirror = (kind & kMirrorTurns) != 0 ? kMirrorFirst[run] + (offset ^ 1) : kMirrorOf[run] + offset;
    return IsSurrogate(mirror) ? mirror + 0x10000 : mirror;
}

} // namespace

BidiClass BidiClassOf(uint32_t codePoint) { return static_cast<BidiClass>(Properties(codePoint) & 0x1F); }

JoiningType JoiningTypeOf(uint32_t codePoint) { return static_cast<JoiningType>(Properties(codePoint) >> 5); }

uint32_t BidiMirror(uint32_t codePoint) {
    uint8_t bracket;
    const uint32_t mirror = FindMirror(codePoint, bracket);
    return mirror != 0 ? mirror : codePoint;
}

uint32_t BidiBracket(uint32_t codePoint, bool& opens) {
    uint8_t bracket;
    const uint32_t paired = FindMirror(codePoint, bracket);
    opens = bracket == kMirrorOpens;
    if (bracket == 0) return 0;
    return paired == 0x2329 ? 0x3008 : paired == 0x232A ? 0x3009 : paired;
}

uint8_t CombiningClassOf(uint32_t codePoint) {
    // A run: its first character from bit 15 on, the number of characters after it in 7 bits, their class in 8.
    if (codePoint >= kTableEnd) return 0;
    const uint32_t* const after = std::upper_bound(std::begin(kMarks), std::end(kMarks), codePoint << 15 | 0x7FFF);
    if (after == std::begin(kMarks)) return 0;
    const uint32_t run = after[-1];
    return codePoint - (run >> 15) <= (run >> 8 & 0x7F) ? static_cast<uint8_t>(run) : uint8_t(0);
}

uint32_t ComposePair(uint32_t base, uint32_t mark) {
    for (const CharacterPair& pair : kPairs) {
        if (pair.mark == mark && pair.base == base) return pair.composed;
    }
    return 0;
}

bool DecomposePair(uint32_t codePoint, uint32_t& base, uint32_t& mark) {
    const CharacterPair* const end = kPairs + kDecompositions;     // what follows only composes
    const CharacterPair* const pair = std::lower_bound(kPairs, end, codePoint,
        [](const CharacterPair& entry, uint32_t composed) { return entry.composed < composed; });
    if (pair == end || pair->composed != codePoint) return false;
    base = pair->base;
    mark = pair->mark;
    return true;
}

EmojiKind EmojiKindOf(uint32_t codePoint) {
    // A run: its first character from bit 8 on, the number of characters after it in 7 bits, whether they are pictures.
    if (codePoint > 0x10FFFF) return EmojiKind::None;
    const uint32_t* const after = std::upper_bound(std::begin(kEmoji), std::end(kEmoji), codePoint << 8 | 0xFF);
    if (after == std::begin(kEmoji)) return EmojiKind::None;
    const uint32_t run = after[-1];
    if (codePoint - (run >> 8) > (run >> 1 & 0x7F)) return EmojiKind::None;
    return (run & 1) != 0 ? EmojiKind::Picture : EmojiKind::Text;
}

uint32_t PresentationForm(uint32_t letter, unsigned form) {
    for (const uint32_t run : kForms) {
        const unsigned index = form - (run >> 22 & 3);
        if (letter == 0x600 + (run >> 24) && index < (run >> 16 & 7)) return (run & 0xFFFF) + index;
    }
    return 0;
}

uint32_t PresentationLigature(uint32_t first, uint32_t second) {
    for (const CharacterPair& pair : kLigatures) {
        if (pair.base == first && pair.mark == second) return pair.composed;
    }
    return 0;
}

} // namespace TinyPdf::Internal
