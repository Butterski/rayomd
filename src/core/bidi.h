// SPDX-License-Identifier: Apache-2.0

#pragma once

// The Unicode Bidirectional Algorithm (Unicode Standard Annex #9) of the Unicode version in unicode_props.h: the
// embedding levels of a paragraph's characters, and the order a line shows them in.

#include "unicode_props.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace TinyPdf::Internal {

// Keeps its buffers from paragraph to paragraph. Texts have fewer than 2^32 - 1 characters; time and memory are linear in them.
class Bidi {
public:
    static constexpr uint8_t kAuto = 0xFF;   // the paragraph's level from its first strong character (P2, P3), 0 without one

    // Resolves a paragraph (rules X1 to I2): text[0, size) in code points; `base` 0, 1 or kAuto. Returns the paragraph's
    // level. A character rule X9 removes has the level of the one before it (the paragraph's at the start). A paragraph
    // separator (B) within the text ends every embedding and isolate and has the paragraph's level; what follows is resolved
    // as a paragraph of its own (P1), but at the same level.
    uint8_t Resolve(const uint32_t* text, size_t size, uint8_t base);
    // The same from classes, with `text` for the brackets (rule N0) or null for text without any.
    uint8_t ResolveClasses(const BidiClass* classes, const uint32_t* text, size_t size, uint8_t base);

    // By character, before rule L1.
    const std::vector<uint8_t>& Levels() const { return levels_; }

    // Rule L1 for the line text[begin, end): the levels of its characters into `levels` (size end - begin).
    void LineLevels(size_t begin, size_t end, uint8_t* levels) const;

    // Rule L2: order[k] is the index of what a line of these levels shows at place k from the left.
    static void Order(const uint8_t* levels, size_t size, std::vector<uint32_t>& order);

private:
    // A level run (BD7) of the characters rule X9 leaves, by their places in types_ and at_.
    struct Run {
        uint32_t begin;
        uint32_t next;      // the run that goes on its isolating run sequence, or kNone
        uint8_t level;
        bool continues;     // it is such a run
    };
    // An isolating run sequence (BD13): its characters' types, and where they are in the text (`at`; null: from `first` on).
    struct Sequence {
        BidiClass* types;
        const uint32_t* at;
        size_t first;
        size_t size;
        uint8_t level;
        BidiClass before, after;    // sos and eos: L or R

        size_t At(size_t index) const { return at != nullptr ? at[index] : first + index; }
    };
    struct Pair {
        uint32_t open, close;       // places in the sequence; close 0: none matches
        uint32_t holds;             // the strong types between them, a bit each
    };

    uint8_t ResolveParagraph(const uint32_t* text, uint8_t base);
    uint8_t FirstStrongLevel() const;
    void SettleFirstStrongIsolates(size_t size);
    void ResolvePart(const uint32_t* text, size_t begin, size_t end, uint32_t found);
    size_t ResolveExplicit(size_t begin, size_t end);
    void ResolveSequence(const uint32_t* text, const Sequence& sequence);
    void ResolveBrackets(const uint32_t* text, const Sequence& sequence);

    std::vector<BidiClass> classes_;
    std::vector<uint8_t> levels_;
    uint8_t base_ = 0;

    std::vector<BidiClass> types_;      // of the part being resolved
    std::vector<uint32_t> at_;
    std::vector<Run> runs_;
    std::vector<BidiClass> joinedTypes_;    // of a sequence of several runs
    std::vector<uint32_t> joinedAt_;
    std::vector<Pair> pairs_;
    std::vector<uint32_t> open_;        // isolates not closed yet
};

} // namespace TinyPdf::Internal
