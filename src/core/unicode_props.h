// SPDX-License-Identifier: Apache-2.0

#pragma once

// The properties of characters that right-to-left text is laid out by, of the Unicode version named in unicode_props.inc:
// for the Bidirectional Algorithm (bidi.h), and for the shaping of Arabic, Hebrew and the scripts like them. Also which
// characters are emoji (emoji.h).

#include <cstdint>

namespace TinyPdf::Internal {

enum class BidiClass : uint8_t { L, R, AL, EN, ES, ET, AN, CS, NSM, BN, B, S, WS, ON, LRE, LRO, RLE, RLO, PDF, LRI, RLI, FSI, PDI };

// Three table loads, as JoiningTypeOf; unassigned characters have the defaults of DerivedBidiClass.txt. What is past
// U+10FFFF is L.
BidiClass BidiClassOf(uint32_t codePoint);

// Bidi_Mirroring_Glyph, else the character itself.
uint32_t BidiMirror(uint32_t codePoint);

// The bracket that pairs with one (Bidi_Paired_Bracket), `opens` for an opening bracket; 0 for what is no bracket. For
// U+2329 and U+232A it is U+3009 and U+3008, which those are canonically equivalent to: they pair with either.
uint32_t BidiBracket(uint32_t codePoint, bool& opens);

enum class JoiningType : uint8_t { None, Right, Left, Dual, Causing, Transparent };     // U, R, L, D, C, T of ArabicShaping.txt

JoiningType JoiningTypeOf(uint32_t codePoint);

// Canonical_Combining_Class of the marks used with Hebrew, Arabic, Syriac, Thaana, N'Ko, Samaritan, Mandaic, Adlam and
// Hanifi Rohingya (by Script and Script_Extensions) and of U+0300 to U+036F; 0 for every other character, also for marks
// of other scripts.
uint8_t CombiningClassOf(uint32_t codePoint);

// The character of those scripts that `base` and `mark` after it are canonically equivalent to (U+0622 for U+0627 U+0653),
// 0 for none. Also those that normalization leaves apart, as U+FB2A for U+05E9 U+05C1, and U+FB2C for U+FB2A U+05BC,
// whose marks are in the other order.
uint32_t ComposePair(uint32_t base, uint32_t mark);

// The canonical decomposition of a character of those scripts, one step (U+FB2C is U+FB49 U+05C1); false for one without.
bool DecomposePair(uint32_t codePoint, uint32_t& base, uint32_t& mark);

// The presentation form of an Arabic letter, 0 for none: `form` 0 isolated, 1 final, 2 initial, 3 medial.
uint32_t PresentationForm(uint32_t letter, unsigned form);

// The ligature of two presentation forms, as U+FEFB for U+FEDF U+FE8E, or of a shadda and a vowel; 0 for none.
uint32_t PresentationLigature(uint32_t first, uint32_t second);

// Emoji (emoji-data.txt): Text for one that is shown as text unless U+FE0F follows, as U+2764, a digit or U+00A9; Picture for
// one shown in colour by itself (Emoji_Presentation).
enum class EmojiKind : uint8_t { None, Text, Picture };

EmojiKind EmojiKindOf(uint32_t codePoint);

} // namespace TinyPdf::Internal
