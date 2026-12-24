// SPDX-License-Identifier: Apache-2.0

// The rules of UAX #9 by their names there (P2 to L2). Each pass over a sequence joins the rules that look at the same
// neighbours; every loop goes forward over the text once, but for the search of a bracket in a stack of at most 63.

#include "bidi.h"

#include <algorithm>

namespace TinyPdf::Internal {
namespace {

constexpr uint8_t kMaxDepth = 125;          // BD2
constexpr size_t kMaxOpenBrackets = 63;     // BD16
constexpr uint32_t kNone = 0xFFFFFFFF;

constexpr uint32_t Bit(BidiClass type) { return uint32_t(1) << static_cast<unsigned>(type); }
constexpr bool IsOneOf(BidiClass type, uint32_t bits) { return (Bit(type) & bits) != 0; }

constexpr uint32_t kIsolateStarts = Bit(BidiClass::LRI) | Bit(BidiClass::RLI) | Bit(BidiClass::FSI);
constexpr uint32_t kIsolates = kIsolateStarts | Bit(BidiClass::PDI);
constexpr uint32_t kStrong = Bit(BidiClass::L) | Bit(BidiClass::R) | Bit(BidiClass::AL);
// The characters rule X9 removes.
constexpr uint32_t kRemoved = Bit(BidiClass::LRE) | Bit(BidiClass::RLE) | Bit(BidiClass::LRO) | Bit(BidiClass::RLO) |
    Bit(BidiClass::PDF) | Bit(BidiClass::BN);
// The types that are not neutral once the weak ones are resolved.
constexpr uint32_t kResolved = Bit(BidiClass::L) | Bit(BidiClass::R) | Bit(BidiClass::EN) | Bit(BidiClass::AN);

constexpr BidiClass DirectionOf(uint8_t level) { return (level & 1) != 0 ? BidiClass::R : BidiClass::L; }
// Numbers count as R for the neutrals beside them.
constexpr BidiClass SideOf(BidiClass resolved) { return resolved == BidiClass::L ? BidiClass::L : BidiClass::R; }

// I1, I2.
constexpr uint8_t ImplicitLevel(BidiClass resolved, uint8_t level) {
    if ((level & 1) != 0) return static_cast<uint8_t>(level + (resolved == BidiClass::R ? 0 : 1));
    return static_cast<uint8_t>(level + (resolved == BidiClass::L ? 0 : resolved == BidiClass::R ? 1 : 2));
}

// The least level above `level` that is odd (`right`) or even.
constexpr uint8_t NextLevel(uint8_t level, bool right) {
    return static_cast<uint8_t>(right ? (level + 1) | 1 : (level + 2) & ~1);
}

} // namespace

uint8_t Bidi::Resolve(const uint32_t* text, size_t size, uint8_t base) {
    classes_.resize(size);
    for (size_t at = 0; at < size; at++) classes_[at] = BidiClassOf(text[at]);
    return ResolveParagraph(text, base);
}

uint8_t Bidi::ResolveClasses(const BidiClass* classes, const uint32_t* text, size_t size, uint8_t base) {
    classes_.resize(size);
    std::copy_n(classes, size, classes_.data());
    return ResolveParagraph(text, base);
}

uint8_t Bidi::ResolveParagraph(const uint32_t* text, uint8_t base) {
    const size_t size = classes_.size();
    base_ = base == kAuto ? FirstStrongLevel() : base;
    levels_.resize(size);
    types_.resize(size);
    for (size_t begin = 0; begin < size; begin++) {
        uint32_t found = 0;
        size_t end = begin;
        for (; end < size && classes_[end] != BidiClass::B; end++) found |= Bit(classes_[end]);
        ResolvePart(text, begin, end, found);
        if (end < size) levels_[end] = base_;   // X8
        begin = end;
    }
    return base_;
}

// P2 and P3.
uint8_t Bidi::FirstStrongLevel() const {
    size_t open = 0;
    for (const BidiClass type : classes_) {
        if (type == BidiClass::B) open = 0;
        else if (IsOneOf(type, kIsolateStarts)) open++;
        else if (type == BidiClass::PDI) open -= open > 0 ? 1 : 0;
        else if (open == 0 && IsOneOf(type, kStrong)) return type == BidiClass::L ? 0 : 1;
    }
    return 0;
}

// X5c: makes each FSI of types_[0, size) an LRI or RLI by the first strong character in it and in no isolate within it.
void Bidi::SettleFirstStrongIsolates(size_t size) {
    constexpr uint32_t kSettled = uint32_t(1) << 31;    // beside an isolate's place: it has its direction
    open_.clear();
    for (size_t at = 0; at < size; at++) {
        const BidiClass type = types_[at];
        if (IsOneOf(type, kIsolateStarts)) {
            open_.push_back(static_cast<uint32_t>(at) | (type == BidiClass::FSI ? 0 : kSettled));
            if (type == BidiClass::FSI) types_[at] = BidiClass::LRI;
        } else if (type == BidiClass::PDI) {
            if (!open_.empty()) open_.pop_back();
        } else if (IsOneOf(type, kStrong) && !open_.empty() && (open_.back() & kSettled) == 0) {
            if (type != BidiClass::L) types_[open_.back()] = BidiClass::RLI;
            open_.back() |= kSettled;
        }
    }
}

// The text between two paragraph separators, `found` the classes in it.
void Bidi::ResolvePart(const uint32_t* text, size_t begin, size_t end, uint32_t found) {
    const size_t size = end - begin;
    std::copy_n(classes_.data() + begin, size, types_.data());
    if ((found & (kRemoved | kIsolates)) == 0) {
        const BidiClass side = DirectionOf(base_);
        ResolveSequence(text, { types_.data(), nullptr, begin, size, base_, side, side });
        return;
    }
    if (IsOneOf(BidiClass::FSI, found)) SettleFirstStrongIsolates(size);
    const size_t kept = ResolveExplicit(begin, end);

    // X10: the sequences, each from its first run on.
    const auto endOf = [&](size_t run) { return run + 1 < runs_.size() ? runs_[run + 1].begin : kept; };
    for (size_t first = 0; first < runs_.size(); first++) {
        const Run& run = runs_[first];
        if (run.continues) continue;
        Sequence sequence = { types_.data() + run.begin, at_.data() + run.begin, 0, endOf(first) - run.begin, run.level,
            BidiClass::L, BidiClass::L };
        size_t last = first;
        if (run.next != kNone) {
            if (joinedTypes_.size() < kept) {
                joinedTypes_.resize(kept);
                joinedAt_.resize(kept);
            }
            sequence.types = joinedTypes_.data();
            sequence.at = joinedAt_.data();
            sequence.size = 0;
            for (uint32_t next = static_cast<uint32_t>(first); next != kNone; next = runs_[next].next) {
                const size_t from = runs_[next].begin, count = endOf(next) - from;
                std::copy_n(types_.data() + from, count, joinedTypes_.data() + sequence.size);
                std::copy_n(at_.data() + from, count, joinedAt_.data() + sequence.size);
                sequence.size += count;
                last = next;
            }
        }
        const uint8_t before = first > 0 ? runs_[first - 1].level : base_;
        const bool open = IsOneOf(classes_[sequence.at[sequence.size - 1]], kIsolateStarts);
        const uint8_t after = !open && last + 1 < runs_.size() ? runs_[last + 1].level : base_;
        sequence.before = DirectionOf(std::max(run.level, before));
        sequence.after = DirectionOf(std::max(run.level, after));
        ResolveSequence(text, sequence);
    }
    for (size_t at = begin; at < end; at++) {
        if (IsOneOf(classes_[at], kRemoved)) levels_[at] = at > 0 ? levels_[at - 1] : base_;
    }
}

// X1 to X9 for the text between begin and end, whose classes are at the start of types_, FSIs settled: leaves the
// characters X9 does not remove in types_ and at_, returns their number, and their level runs in runs_.
size_t Bidi::ResolveExplicit(size_t begin, size_t end) {
    struct Status {
        uint8_t level;
        BidiClass override;     // ON: neutral
        bool isolate;
        uint32_t run;           // the one an isolate's initiator is in
    };
    Status stack[kMaxDepth + 2];
    Status* top = stack;
    *top = { base_, BidiClass::ON, false, kNone };
    size_t openIsolates = 0, overflowIsolates = 0, overflowEmbeddings = 0;

    runs_.clear();
    if (at_.size() < end - begin) at_.resize(end - begin);
    size_t kept = 0;
    for (size_t at = begin; at < end; at++) {
        const BidiClass type = types_[at - begin];
        uint32_t opener = kNone;
        switch (type) {
        case BidiClass::RLE:
        case BidiClass::LRE:
        case BidiClass::RLO:
        case BidiClass::LRO: {      // X2 to X5
            const uint8_t level = NextLevel(top->level, type == BidiClass::RLE || type == BidiClass::RLO);
            if (overflowIsolates > 0) continue;
            if (level > kMaxDepth || overflowEmbeddings > 0) {
                overflowEmbeddings++;
                continue;
            }
            *++top = { level, type == BidiClass::RLO ? BidiClass::R : type == BidiClass::LRO ? BidiClass::L : BidiClass::ON,
                false, kNone };
            continue;
        }
        case BidiClass::PDF:        // X7
            if (overflowIsolates > 0) continue;
            if (overflowEmbeddings > 0) overflowEmbeddings--;
            else if (!top->isolate && top != stack) top--;
            continue;
        case BidiClass::BN:
            continue;
        case BidiClass::PDI:        // X6a
            if (overflowIsolates > 0) {
                overflowIsolates--;
            } else if (openIsolates > 0) {
                overflowEmbeddings = 0;
                while (!top->isolate) top--;
                opener = top->run;
                top--;
                openIsolates--;
            }
            break;
        default:
            break;
        }

        const uint8_t level = top->level;
        if (runs_.empty() || runs_.back().level != level) {
            // What an isolate holds is above its level, so its initiator ends the run it is in and its PDI starts one.
            if (opener != kNone) runs_[opener].next = static_cast<uint32_t>(runs_.size());
            runs_.push_back({ static_cast<uint32_t>(kept), kNone, level, opener != kNone });
        }
        types_[kept] = top->override != BidiClass::ON ? top->override : type;
        at_[kept++] = static_cast<uint32_t>(at);

        if (IsOneOf(type, kIsolateStarts)) {    // X5a, X5b
            const uint8_t inner = NextLevel(level, type == BidiClass::RLI);
            if (inner > kMaxDepth || overflowIsolates > 0 || overflowEmbeddings > 0) {
                overflowIsolates++;
            } else {
                openIsolates++;
                *++top = { inner, BidiClass::ON, true, static_cast<uint32_t>(runs_.size() - 1) };
            }
        }
    }
    return kept;
}

void Bidi::ResolveSequence(const uint32_t* text, const Sequence& sequence) {
    BidiClass* const types = sequence.types;
    const size_t size = sequence.size;

    // W1 to W4. `previous` is the type before this one after W1 alone; a mark after an isolate's initiator or PDI, ON by
    // the rule, takes that type too, as neutral as ON.
    BidiClass previous = sequence.before, strong = sequence.before;
    for (size_t at = 0; at < size; at++) {
        BidiClass type = types[at];
        if (type == BidiClass::NSM) type = previous;
        previous = type;
        if (IsOneOf(type, kStrong)) {
            strong = type;
            if (type == BidiClass::AL) type = BidiClass::R;
        } else if (type == BidiClass::EN || type == BidiClass::AN) {
            if (strong == BidiClass::AL) type = BidiClass::AN;
            if (at >= 2 && types[at - 2] == type &&
                (types[at - 1] == BidiClass::CS || (types[at - 1] == BidiClass::ES && type == BidiClass::EN))) {
                types[at - 1] = type;
            }
        }
        types[at] = type;
    }

    // W5 to W7. The separators and terminators that are left, ON by W6, are neutral as they are.
    strong = sequence.before;
    bool number = false, neutrals = false;
    for (size_t at = 0; at < size; at++) {
        const BidiClass type = types[at];
        const BidiClass european = strong == BidiClass::L ? BidiClass::L : BidiClass::EN;
        if (type == BidiClass::ET) {
            size_t end = at + 1;
            while (end < size && types[end] == BidiClass::ET) end++;
            const bool beside = number || (end < size && types[end] == BidiClass::EN);
            if (beside) std::fill(types + at, types + end, european);
            else neutrals = true;
            at = end - 1;
            number = false;
            continue;
        }
        number = type == BidiClass::EN;
        if (number) types[at] = european;
        else if (type == BidiClass::L || type == BidiClass::R) strong = type;
        else if (type != BidiClass::AN) neutrals = true;
    }

    if (neutrals && text != nullptr) ResolveBrackets(text, sequence);

    // N1, N2, I1, I2.
    for (size_t at = 0; at < size; at++) {
        if (IsOneOf(types[at], kResolved)) {
            levels_[sequence.At(at)] = ImplicitLevel(types[at], sequence.level);
            continue;
        }
        size_t end = at + 1;
        while (end < size && !IsOneOf(types[end], kResolved)) end++;
        const BidiClass before = at > 0 ? SideOf(types[at - 1]) : sequence.before;
        const BidiClass after = end < size ? SideOf(types[end]) : sequence.after;
        const uint8_t level = before == after ? ImplicitLevel(before, sequence.level) : sequence.level;
        for (; at < end; at++) levels_[sequence.At(at)] = level;
        at--;
    }
}

// N0.
void Bidi::ResolveBrackets(const uint32_t* text, const Sequence& sequence) {
    BidiClass* const types = sequence.types;
    const size_t size = sequence.size;

    // BD16. The pairs come in the order of their opening brackets. What a pair holds is known at its closing one: no rule
    // changes it before the pair's turn, as the pairs within it come later.
    struct Open {
        uint32_t closing;
        uint32_t pair;
        uint32_t holds;     // up to the bracket above it in the stack
    };
    Open stack[kMaxOpenBrackets];
    size_t depth = 0;
    pairs_.clear();
    for (size_t at = 0; at < size; at++) {
        const BidiClass type = types[at];
        if (type != BidiClass::ON) {
            if (depth > 0 && IsOneOf(type, kResolved)) stack[depth - 1].holds |= Bit(SideOf(type));
            continue;
        }
        const uint32_t character = text[sequence.At(at)];
        bool opens = false;
        const uint32_t paired = BidiBracket(character, opens);
        if (paired == 0) continue;
        if (opens) {
            if (depth == kMaxOpenBrackets) return;
            stack[depth++] = { paired, static_cast<uint32_t>(pairs_.size()), 0 };
            pairs_.push_back({ static_cast<uint32_t>(at), 0, 0 });
            continue;
        }
        const uint32_t closing = character == 0x232A ? 0x3009 : character;     // as BidiBracket gives them
        size_t match = depth;
        while (match > 0 && stack[match - 1].closing != closing) match--;
        if (match == 0) continue;
        uint32_t holds = 0;
        for (; depth >= match; depth--) holds |= stack[depth - 1].holds;
        if (depth > 0) stack[depth - 1].holds |= holds;
        Pair& pair = pairs_[stack[depth].pair];
        pair.close = static_cast<uint32_t>(at);
        pair.holds = holds;
    }

    const BidiClass along = DirectionOf(sequence.level);
    BidiClass context = sequence.before;
    size_t seen = 0;
    for (const Pair& pair : pairs_) {
        if (pair.close == 0 || pair.holds == 0) continue;
        for (; seen < pair.open; seen++) {
            if (IsOneOf(types[seen], kResolved)) context = SideOf(types[seen]);
        }
        // Without the embedding's direction inside, what is inside runs against it, and N0 c comes to the context's.
        const BidiClass side = (pair.holds & Bit(along)) != 0 ? along : context;
        for (size_t at : { pair.open, pair.close }) {
            types[at] = side;
            while (++at < size && classes_[sequence.At(at)] == BidiClass::NSM) types[at] = side;
        }
    }
}

void Bidi::LineLevels(size_t begin, size_t end, uint8_t* levels) const {
    constexpr uint32_t kSeparators = Bit(BidiClass::S) | Bit(BidiClass::B);
    constexpr uint32_t kBlanks = Bit(BidiClass::WS) | kIsolates | kRemoved;
    bool reset = true;
    for (size_t at = end; at > begin; at--) {
        const BidiClass type = classes_[at - 1];
        reset = IsOneOf(type, kSeparators) || (reset && IsOneOf(type, kBlanks));
        levels[at - 1 - begin] = reset ? base_ : levels_[at - 1];
    }
}

void Bidi::Order(const uint8_t* levels, size_t size, std::vector<uint32_t>& order) {
    order.resize(size);
    uint8_t highest = 0, lowest = 0xFF;     // lowest: of the odd ones
    for (size_t at = 0; at < size; at++) {
        order[at] = static_cast<uint32_t>(at);
        highest = std::max(highest, levels[at]);
        if ((levels[at] & 1) != 0) lowest = std::min(lowest, levels[at]);
    }
    // What is at a level or above stays in its places from level to level.
    for (unsigned level = highest; level >= lowest; level--) {
        for (size_t at = 0; at < size; at++) {
            if (levels[at] < level) continue;
            size_t end = at + 1;
            while (end < size && levels[end] >= level) end++;
            std::reverse(order.data() + at, order.data() + end);
            at = end;
        }
    }
}

} // namespace TinyPdf::Internal
