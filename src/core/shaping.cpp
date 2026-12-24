// SPDX-License-Identifier: Apache-2.0

#include "shaping.h"

#include "unicode_props.h"
#include "../common/compiler.h"

#include <algorithm>
#include <cstddef>
#include <iterator>

namespace TinyPdf::Internal {
namespace {

// Reading tables --------------------------------------------------------------------------------------------------------

using View = std::string_view;

// Where an offset of 0 leads, and one past what an offset can say: every read there gives 0, which is an empty list, a
// coverage of nothing or class 0. Tables are cut to this size, so sums of a few 16-bit lengths and it fit 32 bits.
constexpr uint32_t kNull = 1u << 30;

RAYOMD_HOT_INLINE const uint8_t* Bytes(View table, uint32_t at) { return reinterpret_cast<const uint8_t*>(table.data()) + at; }

RAYOMD_HOT_INLINE unsigned Load16(const uint8_t* at) { return unsigned(at[0]) << 8 | at[1]; }

RAYOMD_HOT_INLINE unsigned Read16(View table, uint32_t at) {
    return size_t(at) + 2 <= table.size() ? Load16(Bytes(table, at)) : 0;
}

View Cut(View table) { return { table.data(), std::min<size_t>(table.size(), kNull) }; }

// The place of an entry in an array whose size is a product of two or three 16-bit numbers.
uint32_t Entry(uint32_t array, uint64_t index, unsigned size) {
    const uint64_t at = array + index * size;
    return at < kNull ? static_cast<uint32_t>(at) : kNull;
}

// The last of `count` entries of `size` bytes from `at` on, sorted by the number they begin with, whose number is at most
// `glyph`; null when there is none or the entries are not all in the table.
const uint8_t* FindEntry(View table, uint32_t at, unsigned count, unsigned size, unsigned glyph) {
    if (count == 0 || at + uint64_t(count) * size > table.size()) return nullptr;
    const uint8_t* entry = Bytes(table, at);
    while (count > 1) {
        const unsigned half = count / 2;
        if (Load16(entry + size_t(half) * size) <= glyph) entry += size_t(half) * size;
        count -= half;
    }
    return Load16(entry) <= glyph ? entry : nullptr;
}

// The coverage index of a glyph, -1 for one that is not covered.
int FindCoverage(View table, uint32_t coverage, unsigned glyph) {
    const unsigned format = Read16(table, coverage);
    if (format != 1 && format != 2) return -1;
    const unsigned size = format == 1 ? 2 : 6;
    const uint8_t* const entry = FindEntry(table, coverage + 4, Read16(table, coverage + 2), size, glyph);
    if (entry == nullptr) return -1;
    const unsigned first = Load16(entry);
    if (format == 1) return first == glyph ? static_cast<int>((entry - Bytes(table, coverage + 4)) / 2) : -1;
    return glyph <= Load16(entry + 2) ? static_cast<int>(Load16(entry + 4) + glyph - first) : -1;
}

unsigned FindClass(View table, uint32_t classes, unsigned glyph) {
    const unsigned format = Read16(table, classes);
    if (format == 1) {
        const unsigned index = glyph - Read16(table, classes + 2);
        return index < Read16(table, classes + 4) ? Read16(table, classes + 6 + index * 2) : 0;
    }
    if (format != 2) return 0;
    const uint8_t* const entry = FindEntry(table, classes + 4, Read16(table, classes + 2), 6, glyph);
    return entry != nullptr && glyph <= Load16(entry + 2) ? Load16(entry + 4) : 0;
}

// What fonts call things ------------------------------------------------------------------------------------------------

constexpr uint32_t Tag(const char (&name)[5]) {
    return uint32_t(uint8_t(name[0])) << 24 | uint32_t(uint8_t(name[1])) << 16 | uint32_t(uint8_t(name[2])) << 8 |
        uint32_t(uint8_t(name[3]));
}

enum LookupFlag : unsigned {
    kRightToLeft = 0x0001,
    kBase = 0x0002,             // skip bases, ligatures, marks: the bits a glyph's class has in Glyph::props
    kLigature = 0x0004,
    kMark = 0x0008,
    kClasses = kBase | kLigature | kMark,
    kMarkSet = 0x0010,
    kAttachment = 0xFF00,
};

enum Script : uint8_t {
    kArabic, kHebrew, kSyriac, kThaana, kNko, kSamaritan, kMandaic, kRohingya, kAdlam, kLatin, kOtherLeft, kOtherRight
};

struct ScriptRules {
    uint32_t tag;
    bool fromRight;
    bool joins;
};
constexpr uint32_t kDefaultScript = Tag("DFLT");
constexpr ScriptRules kScripts[] = {
    { Tag("arab"), true, true }, { Tag("hebr"), true, false }, { Tag("syrc"), true, true }, { Tag("thaa"), true, false },
    { Tag("nko "), true, true }, { Tag("samr"), true, false }, { Tag("mand"), true, true }, { Tag("rohg"), true, true },
    { Tag("adlm"), true, true }, { Tag("latn"), false, false }, { kDefaultScript, false, false },
    { kDefaultScript, true, false },
};

struct ScriptRange {
    uint32_t first, last;
    Script script;
};
constexpr ScriptRange kScriptRanges[] = {
    { 0x0000, 0x024F, kLatin }, { 0x0590, 0x05FF, kHebrew }, { 0x0600, 0x06FF, kArabic }, { 0x0700, 0x074F, kSyriac },
    { 0x0750, 0x077F, kArabic }, { 0x0780, 0x07BF, kThaana }, { 0x07C0, 0x07FF, kNko }, { 0x0800, 0x083F, kSamaritan },
    { 0x0840, 0x085F, kMandaic }, { 0x0860, 0x086F, kSyriac }, { 0x0870, 0x08FF, kArabic }, { 0x1E00, 0x1EFF, kLatin },
    { 0xFB1D, 0xFB4F, kHebrew }, { 0xFB50, 0xFDFF, kArabic }, { 0xFE70, 0xFEFC, kArabic }, { 0x10D00, 0x10D3F, kRohingya },
    { 0x10EC0, 0x10EFF, kArabic }, { 0x1E900, 0x1E95F, kAdlam }, { 0x1EE00, 0x1EEFF, kArabic },
};

// Bits of Glyph::mask, and of a plan's uses above the lookup. The forms are in the order of PresentationForm's `form`, then
// Syriac's own.
enum FeatureMask : uint16_t {
    kEverywhere = 1,
    kIsolated = 2,
    kFinal = 4,
    kInitial = 8,
    kMedial = 16,
    kFinal2 = 32,       // of an alaph after a letter that does not join to it,
    kFinal3 = 64,       // after dalath and rish,
    kMedial2 = 128,     // and of one joined to the letter before it within a word
    kMirrored = 256,    // the font has no mirrored character for it
    kForms = kIsolated | kFinal | kInitial | kMedial | kFinal2 | kFinal3 | kMedial2,
    kKeepsZwj = 512,    // of uses only: what its sequences do not pass over
    kKeepsZwnj = 1024,
};

// The stages letters that join are shaped in. The lookups of a stage run in the order of their list, whichever feature has
// them. Scripts whose letters do not join have the first two, the second with everything of the later ones.
enum Stage : uint8_t { kStageRequired, kStageDirection, kStageCompose, kStageRlig = 10, kStageCalt = 11, kStageLast = 12 };
enum FeatureBits : uint8_t {
    kFromRight = 1,     // only in text from the right, from the left
    kFromLeft = 2,
    kJoined = 4,        // only in scripts whose letters join
    kZwj = 8,           // where letters join, a ZWJ parts what it would combine
    kBothJoiners = 16,  // ZWJ and ZWNJ do in every script
};
struct Feature {
    uint32_t tag;
    uint16_t mask;
    uint8_t stage;
    uint8_t bits;
};
constexpr Feature kFeatures[] = {
    { Tag("rvrn"), kEverywhere, kStageRequired, 0 },
    { Tag("rtla"), kEverywhere, kStageDirection, kFromRight },
    { Tag("rtlm"), kMirrored, kStageDirection, kFromRight },
    { Tag("ltra"), kEverywhere, kStageDirection, kFromLeft },
    { Tag("ltrm"), kEverywhere, kStageDirection, kFromLeft },
    { Tag("ccmp"), kEverywhere, kStageCompose, kZwj },
    { Tag("locl"), kEverywhere, kStageCompose, kZwj },
    { Tag("isol"), kIsolated, 3, kJoined | kZwj },
    { Tag("fina"), kFinal, 4, kJoined | kZwj },
    { Tag("fin2"), kFinal2, 5, kJoined | kZwj },
    { Tag("fin3"), kFinal3, 6, kJoined | kZwj },
    { Tag("medi"), kMedial, 7, kJoined | kZwj },
    { Tag("med2"), kMedial2, 8, kJoined | kZwj },
    { Tag("init"), kInitial, 9, kJoined | kZwj },
    { Tag("rlig"), kEverywhere, kStageRlig, kZwj },
    { Tag("calt"), kEverywhere, kStageCalt, kZwj },
    { Tag("liga"), kEverywhere, kStageLast, kZwj },
    { Tag("clig"), kEverywhere, kStageLast, kZwj },
    { Tag("mset"), kEverywhere, kStageLast, kJoined | kZwj },
    { Tag("rclt"), kEverywhere, kStageLast, 0 },
    { Tag("abvm"), kEverywhere, kStageLast, 0 },
    { Tag("blwm"), kEverywhere, kStageLast, 0 },
    { Tag("curs"), kEverywhere, kStageLast, 0 },
    { Tag("dist"), kEverywhere, kStageLast, 0 },
    { Tag("kern"), kEverywhere, kStageLast, 0 },
    { Tag("mark"), kEverywhere, kStageLast, kBothJoiners },
    { Tag("mkmk"), kEverywhere, kStageLast, kBothJoiners },
};
constexpr size_t kFeatureCount = std::size(kFeatures);

constexpr size_t FeatureAt(const char (&name)[5]) {
    size_t index = 0;
    while (kFeatures[index].tag != Tag(name)) index++;
    return index;
}

// Characters --------------------------------------------------------------------------------------------------------------

constexpr uint32_t kZwnjCharacter = 0x200C, kZwjCharacter = 0x200D, kGraphemeJoiner = 0x034F, kAlaph = 0x0710;

enum GlyphKind : uint8_t {
    kIsMark = 1,        // the character is one, whatever the font says
    kIgnorable = 2,     // it shows nothing, and no lookup has replaced it
    kHidden = 4,        // lookups that substitute do not pass over it
    kWhole = 8,         // Glyph::part counts the parts of the ligature it is
    kPiece = 16,        // one of several that a glyph was replaced by
    kCursive = 32,      // it hangs on a letter it is joined to, not on what it marks
};

bool IsMark(uint32_t character) { return character >= 0x300 && BidiClassOf(character) == BidiClass::NSM; }

// Default_Ignorable_Code_Point but for Hangul's fillers, which take room in many fonts.
bool IsIgnorable(uint32_t character) {
    const auto within = [character](uint32_t first, uint32_t last) { return character - first <= last - first; };
    if (character < 0x2000) {
        return character == 0xAD || character == kGraphemeJoiner || character == 0x61C || within(0x17B4, 0x17B5) ||
            within(0x180B, 0x180F);
    }
    if (character < 0xFE00) return within(0x200B, 0x200F) || within(0x202A, 0x202E) || within(0x2060, 0x206F);
    return within(0xFE00, 0xFE0F) || character == 0xFEFF || within(0xFFF0, 0xFFF8) || within(0x1D173, 0x1D17A) ||
        within(0xE0000, 0xE0FFF);
}

// A character whose script is that of the text: not a direction mark, nor the punctuation Arabic shares with other scripts.
bool IsLetter(uint32_t character) {
    const BidiClass type = BidiClassOf(character);
    return (type == BidiClass::L || type == BidiClass::R || type == BidiClass::AL) && character != 0x61B &&
        character != 0x61F && character != 0x640 && !IsIgnorable(character);
}

bool IsSpace(uint32_t character) {
    return character == 0xA0 || character == 0x202F || BidiClassOf(character) == BidiClass::WS;
}

// The script of the first letter; of the first sign of a script when there is no letter; else what the language is written
// in, Arabic when that is not known.
Script ScriptOf(const uint32_t* text, size_t size, uint32_t language) {
    Script script = language == Tag("IWR ") || language == Tag("JII ") ? kHebrew : kArabic;
    bool found = false;
    for (size_t index = 0; index < size; index++) {
        const uint32_t character = text[index];
        Script own = BidiClassOf(character) == BidiClass::L ? kOtherLeft : kOtherRight;
        for (const ScriptRange& range : kScriptRanges) {
            if (character >= range.first && character <= range.last) own = range.script;
        }
        if (IsLetter(character)) return own;
        if (own < kLatin && !found) {
            script = own;
            found = true;
        }
    }
    return script;
}

// Digits without letters go from the left in every script.
bool IsNumber(const uint32_t* text, size_t size) {
    bool digits = false;
    for (size_t index = 0; index < size; index++) {
        if (IsLetter(text[index]) || text[index] == 0x640) return false;
        const BidiClass type = BidiClassOf(text[index]);
        digits |= type == BidiClass::EN || type == BidiClass::AN;
    }
    return digits;
}

// The key a mark is sorted by among those of its letter. For Arabic and Hebrew it is not the canonical class: the shadda
// comes before the vowels, whichever was typed first, and the points of a Hebrew letter from the inside out.
uint8_t OrderOf(uint32_t character) {
    static constexpr uint8_t kOrders[] = { 22, 15, 16, 17, 23, 18, 19, 20, 21, 14, 24, 12, 25, 13, 10, 11, 26,
        28, 29, 30, 31, 32, 33, 27 };
    const unsigned canonical = CombiningClassOf(character);
    return canonical - 10 < std::size(kOrders) ? kOrders[canonical - 10] : static_cast<uint8_t>(canonical);
}
constexpr uint8_t kOrderPatah = 20, kOrderQamats = 21, kOrderSheva = 22, kOrderHiriq = 23, kOrderMeteg = 25;
constexpr uint8_t kOrderBelow = 220, kOrderAbove = 230;
constexpr uint8_t kOrderModifierBelow = 25, kOrderModifierAbove = 26;       // both before the shadda's 27

// Modifier_Combining_Mark (PropList.txt, Unicode 18.0): marks that belong to the letter rather than to its vowel.
bool IsModifier(uint32_t character) {
    static constexpr uint32_t kModifiers[] = { 0x654, 0x655, 0x658, 0x6DC, 0x6E3, 0x6E7, 0x6E8, 0x8CA, 0x8CB, 0x8CD, 0x8CE, 0x8CF,
        0x8D3, 0x8F3, 0x10EF4, 0x10EF6, 0x10EF9 };
    for (const uint32_t modifier : kModifiers) {
        if (character == modifier) return true;
    }
    return false;
}

// Budgets -----------------------------------------------------------------------------------------------------------------

// Contexts within contexts. Real fonts go 1 deep, one goes 3.
constexpr unsigned kMaxDepth = 8;
// Marks of one letter that are sorted: what is longer is no text.
constexpr size_t kMaxSorted = 32;
// Letters and marks that hang on one another in a row, as they do in the word's order: HarfBuzz's limit.
constexpr size_t kMaxHanging = 64;
// Marks set one beyond the other over a letter: their sizes add up in 32 bits.
constexpr size_t kMaxStacked = 4096;
constexpr size_t kMaxDecomposed = 4;        // the longest decomposition has three characters
// What a table may have in all, as offsets can overlap: many times what the largest fonts have.
constexpr uint32_t kMaxSubtables = 16384;
constexpr uint32_t kMaxCoverageEntries = 1u << 20;
// Glyphs a word may grow to: a character becomes a letter and a few marks, one that is a whole phrase some twenty.
constexpr size_t kMinGrowth = 4096;
constexpr size_t kMaxGrowth = 8;
// Steps a word may take: a glyph looked at or moved, a rule or nested lookup tried, eight subtables passed over. Of the
// fonts tried Noto Nastaliq Urdu takes the most, a fifth of this.
constexpr int64_t kStepsPerCharacter = 2048;
constexpr int64_t kMinSteps = 16384;

// A hostile font's numbers wrap.
void Add(int32_t& to, int32_t more) { to = static_cast<int32_t>(static_cast<uint32_t>(to) + static_cast<uint32_t>(more)); }
void Subtract(int32_t& from, int32_t less) {
    from = static_cast<int32_t>(static_cast<uint32_t>(from) - static_cast<uint32_t>(less));
}

} // namespace

// The font ----------------------------------------------------------------------------------------------------------------

unsigned Shaper::U16(uint32_t at) const { return Read16(data_, at); }

int Shaper::S16(uint32_t at) const { return static_cast<int16_t>(Read16(data_, at)); }

uint32_t Shaper::U32(uint32_t at) const { return uint32_t(U16(at)) << 16 | U16(at + 2); }

// What the offset of 16 or 32 bits at `at` leads to, counted from `base`.
uint32_t Shaper::Follow(uint32_t base, uint32_t at) const {
    const unsigned offset = Read16(data_, at);
    return offset != 0 ? base + offset : kNull;
}

uint32_t Shaper::FollowFar(uint32_t base, uint32_t at) const {
    const uint32_t offset = U32(at);
    return offset != 0 && offset < kNull && base + offset < kNull ? base + offset : kNull;
}

void Shaper::Digest::AddRange(unsigned first, unsigned last) {
    if (last < first) return;
    for (unsigned part = 0; part < 3; part++) {
        if ((last >> kShifts[part]) - (first >> kShifts[part]) >= 63) {
            bits[part] = ~uint64_t(0);
            continue;
        }
        // The bits from the first one's to the last one's, round the end where that is the lower one.
        const uint64_t from = Bit(first, part), to = Bit(last, part);
        bits[part] |= to + (to - from) - (to < from ? 1 : 0);
    }
}

// Where a table has the features of a script, by their place in kFeatures; then the one its language requires.
struct Shaper::Features {
    uint32_t at[kFeatureCount + 1];
    size_t required = kFeatureCount;        // which of kFeatures that is

    Features() { std::fill(std::begin(at), std::end(at), kNull); }
};

Shaper::Shaper(const ShapeFont& font) :
    classes_(kNull), attachments_(kNull), markSets_(kNull), answers_(size_t(2) << kAnswerBits),
    plans_(std::size(kScripts) * 2), font_(font) {
    font_.gdef = data_ = Cut(font.gdef);
    if (U16(0) == 1) {
        classes_ = Follow(0, 4);
        attachments_ = Follow(0, 10);
        if (U16(2) >= 2) markSets_ = Follow(0, 12);
    }
    positions_.positions = true;
    ReadLookups(substitutions_, font.gsub);
    ReadLookups(positions_, font.gpos);
}

void Shaper::ReadLookups(Table& table, View data) {
    data_ = Cut(data);
    if (U16(0) != 1) return;
    table.data = data_;
    const uint32_t list = Follow(0, 8);
    if (list >= data_.size()) return;
    table.lookups = std::vector<Lookup>(std::min<size_t>(U16(list), (data_.size() - list) / 2));
    // Extensions come after contexts and their chained kind.
    const unsigned context = table.positions ? 7 : 5;
    uint32_t entries = kMaxCoverageEntries, left = kMaxSubtables;
    uint32_t at = list;
    for (Lookup& lookup : table.lookups) {
        const uint32_t start = Follow(list, at += 2);
        const unsigned count = U16(start + 4);
        lookup.flag = static_cast<uint16_t>(U16(start + 2));
        if ((lookup.flag & kMarkSet) != 0) {
            const unsigned set = U16(start + 6 + count * 2);
            data_ = font_.gdef;
            if (set < U16(markSets_ + 2)) lookup.marks = FollowFar(markSets_, markSets_ + 4 + set * 4);
            else lookup.flag &= uint16_t(~kMarkSet);        // a set the font lacks filters nothing
            data_ = table.data;
        }
        lookup.first = static_cast<uint32_t>(table.subtables.size());
        for (unsigned part = 0; part < count && left > 0; part++, left--) {
            table.subtables.emplace_back();
            Subtable& subtable = table.subtables.back();
            subtable.at = Follow(start, start + 6 + part * 2);
            unsigned type = U16(start);
            if (type == context + 2) {
                type = U16(subtable.at + 2);
                subtable.at = FollowFar(subtable.at, subtable.at + 4);
            }
            if (type - 1 > context || (!table.positions && type == 3) || subtable.at >= data_.size()) {
                table.subtables.pop_back();
                continue;
            }
            subtable.type = static_cast<uint8_t>(type);
            // A context of coverages has one for each glyph: the first of the input counts here, one beside it tells
            // whether the word can have the others.
            uint32_t coverage = subtable.at + 2, other = kNull;
            if (type >= context && U16(subtable.at) == 3) {
                if (type == context) {
                    if (U16(coverage) > 1) other = coverage + 6;
                    coverage += 4;
                } else {
                    const unsigned before = U16(coverage);
                    if (before != 0) other = coverage + 2;
                    coverage += 4 + before * 2;
                    if (U16(coverage - 2) > 1) other = coverage + 2;
                    else if (U16(coverage + 2) != 0) other = coverage + 4;
                }
            }
            subtable.coverage = Follow(subtable.at, coverage);
            AddCoverage(subtable.coverage, subtable.starts, entries);
            if (other != kNull) AddCoverage(Follow(subtable.at, other), subtable.needs, entries);
            else subtable.needs.Fill();
            for (unsigned bit = 0; bit < 3; bit++) lookup.starts.bits[bit] |= subtable.starts.bits[bit];
        }
        lookup.count = static_cast<uint32_t>(table.subtables.size()) - lookup.first;
    }
}

void Shaper::AddCoverage(uint32_t coverage, Digest& digest, uint32_t& budget) const {
    const unsigned format = U16(coverage), count = U16(coverage + 2);
    if (budget < count) {       // past it a digest rules nothing out
        digest.Fill();
        return;
    }
    budget -= count;
    for (unsigned index = 0; index < count; index++) {
        const uint32_t entry = coverage + 4 + index * (format == 1 ? 2 : 6);
        const unsigned glyph = U16(entry);
        digest.AddRange(glyph, format == 1 ? glyph : U16(entry + 2));
    }
}

// Which script's features the table has for `tag`: its own, else those of the first of the general ones that it has.
uint32_t Shaper::ChooseScript(uint32_t tag, uint32_t& chosen) const {
    const uint32_t list = Follow(0, 4);
    const uint32_t end = list + 2 + U16(list) * 6;
    for (const uint32_t wanted : { tag, kDefaultScript, Tag("dflt"), Tag("latn") }) {
        for (uint32_t record = list + 2; record < end; record += 6) {
            if (U32(record) != wanted) continue;
            chosen = wanted;
            return Follow(list, record + 4);
        }
    }
    return kNull;
}

// The features the table has for a script in the document's language.
void Shaper::FindFeatures(uint32_t script, Features& found) const {
    uint32_t system = Follow(script, script);
    const uint32_t end = script + 4 + U16(script + 2) * 6;
    bool own = false;
    for (uint32_t record = script + 4; record < end && !own; record += 6) {
        const uint32_t name = U32(record);
        own = font_.language != 0 && name == font_.language;
        if (own || name == Tag("dflt")) system = Follow(script, record + 4);
    }
    const uint32_t list = Follow(0, 6);
    const unsigned count = system != kNull ? U16(system + 4) : 0;
    // The one the language requires comes last and also under its name.
    for (unsigned index = 0; index <= count && system != kNull; index++) {
        const bool required = index == count;
        const unsigned feature = U16(system + (required ? 2 : 6 + index * 2));
        if (feature >= U16(list)) continue;
        const uint32_t record = list + 2 + feature * 6;
        const uint32_t name = U32(record), at = Follow(list, record + 4);
        size_t known = 0;
        while (known < kFeatureCount && kFeatures[known].tag != name) known++;
        if (required) {
            found.required = known;
            found.at[kFeatureCount] = at;
        } else if (known < kFeatureCount && found.at[known] == kNull) {
            found.at[known] = at;
        }
    }
}

const Shaper::Plan& Shaper::PlanFor(unsigned script, bool fromRight) {
    Plan& plan = plans_[script * 2 + (fromRight ? 1 : 0)];
    if (plan.made) return plan;
    plan.made = true;

    uint32_t chosen[2] = {};
    Features found[2];
    for (size_t index = 0; index < 2; index++) {
        data_ = index == 0 ? substitutions_.data : positions_.data;
        FindFeatures(ChooseScript(kScripts[script].tag, chosen[index]), found[index]);
    }
    bool has[kFeatureCount];
    for (size_t index = 0; index < kFeatureCount; index++) {
        has[index] = found[0].at[index] != kNull || found[1].at[index] != kNull;
    }
    // Hebrew points are placed by a font that says so for Hebrew, or by their boxes.
    plan.positions = !positions_.data.empty() && (script != kHebrew || chosen[1] == kScripts[kHebrew].tag);
    plan.joins = kScripts[script].joins && (script == kArabic || chosen[0] != kDefaultScript);
    plan.mirrors = fromRight && has[FeatureAt("rtlm")];
    plan.marks = plan.positions && has[FeatureAt("mark")];
    plan.presentation = script == kArabic && !has[FeatureAt("isol")] && !has[FeatureAt("fina")] && !has[FeatureAt("medi")] &&
        !has[FeatureAt("init")];

    // The stage of a feature, kStages for one this text is not shaped with.
    const bool mergeLast = has[FeatureAt("rclt")];
    const auto stageOf = [&](size_t index) -> size_t {
        const Feature& feature = kFeatures[index];
        if ((feature.bits & (fromRight ? kFromLeft : kFromRight)) != 0) return kStages;
        if (!plan.joins) return (feature.bits & kJoined) != 0 ? kStages : std::min<size_t>(feature.stage, kStageDirection);
        size_t stage = feature.stage;
        if (stage == kStageRlig && script != kArabic) stage = kStageCalt;
        return stage == kStageCalt && mergeLast ? size_t(kStageLast) : stage;
    };

    for (size_t stage = 0; stage <= kStages; stage++) {
        const bool last = stage == kStages;       // GPOS is one stage, after all of GSUB's
        const Table& table = last ? positions_ : substitutions_;
        data_ = table.data;
        // One for every lookup, then those that are wanted.
        const uint32_t begin = static_cast<uint32_t>(plan.uses.size());
        plan.uses.resize(begin + table.lookups.size());
        uint32_t* const wanted = plan.uses.data() + begin;
        for (size_t index = 0; index <= kFeatureCount; index++) {
            const Features& features = found[last ? 1 : 0];
            const bool required = index == kFeatureCount;
            size_t own = kStageRequired;
            if (!required || features.required < kFeatureCount) own = stageOf(required ? features.required : index);
            if (own == kStages && required) own = kStageRequired;
            if (own == kStages || (!last && own != stage) || (last && !plan.positions)) continue;
            const uint8_t bits = required ? uint8_t(0) : kFeatures[index].bits;
            uint32_t use = required ? uint32_t(kEverywhere) : kFeatures[index].mask;
            if ((bits & kBothJoiners) != 0) use |= kKeepsZwj | kKeepsZwnj;
            if ((bits & kZwj) != 0 && plan.joins) use |= kKeepsZwj;
            const uint32_t feature = features.at[index];
            for (unsigned entry = U16(feature + 2); entry-- > 0;) {
                const unsigned lookup = U16(feature + 4 + entry * 2);
                if (lookup >= table.lookups.size() || table.lookups[lookup].count == 0) continue;
                wanted[lookup] |= use << 16 | lookup;
            }
        }
        uint32_t end = begin;
        for (size_t lookup = 0; lookup < table.lookups.size(); lookup++) {
            if (wanted[lookup] != 0) plan.uses[end++] = wanted[lookup];
        }
        plan.uses.resize(end);
        plan.ends[stage] = end;
    }
    return plan;
}

// A coverage index and one more, 0 for a glyph that is not covered; or a glyph's class. The same few glyphs are asked about
// for word after word: what was found is kept, one answer in each place.
unsigned Shaper::Look(Source source, uint32_t at, unsigned glyph, bool classes) {
    if (at >= kNull) return 0;
    const uint32_t where = at | uint32_t(source) << 30;
    const uint32_t place = (where * 0x9E3779B1u + glyph * 0x85EBCA6Bu) >> (32 - kAnswerBits);
    Answer& answer = answers_[classes ? (size_t(1) << kAnswerBits) + place : place];
    if (answer.where != where || answer.glyph != glyph) {
        const View table = source == kGdef ? font_.gdef : source == kGpos ? positions_.data : substitutions_.data;
        answer.where = where;
        answer.glyph = static_cast<uint16_t>(glyph);
        answer.value = static_cast<uint16_t>(classes ? FindClass(table, at, glyph) : FindCoverage(table, at, glyph) + 1);
    }
    return answer.value;
}

int Shaper::Covered(uint32_t coverage, unsigned glyph) { return int(Look(source_, coverage, glyph, false)) - 1; }

unsigned Shaper::ClassOf(uint32_t classes, unsigned glyph) { return Look(source_, classes, glyph, true); }

uint16_t Shaper::PropsOf(unsigned glyph) {
    const unsigned type = Look(kGdef, classes_, glyph, true);
    if (type == 0 || type > 3) return 0;
    const unsigned attachment = type == 3 ? Look(kGdef, attachments_, glyph, true) & 0xFF : 0;
    return static_cast<uint16_t>(attachment << 8 | 1u << type);
}

// The word's glyphs -------------------------------------------------------------------------------------------------------

void Shaper::MoveGap(size_t to) {
    if (hole_ != 0 && to != gap_) {
        Glyph* const store = store_.data();
        if (to < gap_) std::copy_backward(store + to, store + gap_, store + gap_ + hole_);
        else std::copy(store + gap_ + hole_, store + to + hole_, store + gap_);
        Spend(to < gap_ ? gap_ - to : to - gap_);
    }
    gap_ = to;
}

// Makes room for `more` glyphs before the one at `at`; false when the word would grow past its limit: its lookups end then.
bool Shaper::Open(size_t at, size_t more) {
    if (more > limit_ - count_) {
        work_ = -1;
        return false;
    }
    MoveGap(at);
    if (hole_ < more) {
        const size_t tail = count_ - gap_, size = store_.size();
        store_.resize(size + more + size / 2);
        std::copy_backward(store_.data() + size - tail, store_.data() + size, store_.data() + store_.size());
        hole_ = store_.size() - count_;
    }
    count_ += more;
    gap_ += more;
    hole_ -= more;
    return true;
}

void Shaper::Close(size_t at, size_t fewer) {
    MoveGap(at);
    count_ -= fewer;
    hole_ += fewer;
}

// Glyphs [begin, end) and what is in their first and last cluster become one cluster. Clusters go up from glyph to glyph, or
// down in text shaped against its direction.
void Shaper::MergeClusters(size_t begin, size_t end) {
    const uint32_t first = At(begin).cluster, last = At(end - 1).cluster;
    if (first == last) return;
    while (begin > 0 && At(begin - 1).cluster == first) begin--;
    while (end < count_ && At(end).cluster == last) end++;
    Spend(end - begin);
    for (size_t index = begin; index < end; index++) At(index).cluster = std::min(first, last);
}

// From characters to glyphs -------------------------------------------------------------------------------------------------

void Shaper::Put(uint32_t character, uint16_t glyph, uint32_t cluster, uint16_t mask) {
    if (count_ == store_.size()) store_.resize(count_ + count_ / 2 + 32);
    Glyph& made = store_[count_++];
    made = Glyph{};
    made.character = character;
    made.cluster = cluster;
    made.glyph = glyph;
    made.mask = mask;
    if (IsIgnorable(character)) made.kind = character == kGraphemeJoiner ? kIgnorable | kHidden : kIgnorable;
    if (IsMark(character)) {
        made.kind |= kIsMark;
        made.order = OrderOf(character);
    }
}

// Characters [begin, end), a letter and its marks. One with marks is taken apart as far as the font has the parts, to be put
// together again when the marks are in order; one without only when the font lacks it.
void Shaper::Load(const uint32_t* text, size_t begin, size_t end) {
    const bool alone = end - begin == 1;
    for (size_t index = begin; index < end; index++) {
        const uint32_t character = text[index];
        const uint32_t cluster = static_cast<uint32_t>(begin);
        uint16_t mask = kEverywhere;
        uint16_t glyph = GlyphOf(character);
        if (plan_->mirrors) {
            const uint32_t mirror = BidiMirror(character);
            if (mirror == character || GlyphOf(mirror) == 0) mask |= kMirrored;
        }
        uint32_t marks[kMaxDecomposed], part = character, base = 0;
        uint16_t baseGlyph = 0;
        size_t found = 0;
        if (!alone || glyph == 0) {
            for (size_t level = 0; level < kMaxDecomposed; level++) {
                if (!DecomposePair(part, part, marks[level]) || GlyphOf(marks[level]) == 0) break;
                const uint16_t partGlyph = GlyphOf(part);
                if (partGlyph == 0) continue;
                found = level + 1;
                base = part;
                baseGlyph = partGlyph;
                if (alone) break;
            }
        }
        if (found != 0) {
            Put(base, baseGlyph, cluster, mask);
            while (found-- > 0) Put(marks[found], GlyphOf(marks[found]), cluster, mask);
            continue;
        }
        if (glyph == 0) glyph = IsSpace(character) ? GlyphOf(' ') : character == 0x2011 ? GlyphOf(0x2010) : uint16_t(0);
        Put(character, glyph, cluster, mask);
    }
}

void Shaper::SortMarks(size_t begin, size_t end) {
    Glyph* const glyphs = store_.data();
    for (size_t index = begin + 1; index < end; index++) {
        for (size_t to = index; to > begin && glyphs[to - 1].order > glyphs[to].order; to--) {
            std::swap(glyphs[to - 1], glyphs[to]);
        }
    }
}

void Shaper::OrderMarks() {
    Glyph* const glyphs = store_.data();
    for (size_t begin = 0; begin < count_; begin++) {
        if (glyphs[begin].order == 0) continue;
        size_t end = begin + 1;
        while (end < count_ && glyphs[end].order != 0) end++;
        if (end - begin <= kMaxSorted) {
            SortMarks(begin, end);
            if (plan_->joins) {
                // Unicode Standard Annex #53: of the marks below and of those above, the modifiers that are the first of
                // them go before all others.
                bool first = true;
                uint8_t last = 0;
                for (size_t index = begin; index < end; index++) {
                    Glyph& mark = glyphs[index];
                    first = (first || mark.order != last) && IsModifier(mark.character);
                    last = mark.order;
                    if (first && last == kOrderBelow) mark.order = kOrderModifierBelow;
                    if (first && last == kOrderAbove) mark.order = kOrderModifierAbove;
                }
                SortMarks(begin, end);
            }
            // Hiriq or sheva after patah or qamats stands beside it, as in Yerushalaim: a meteg or a sign below goes before.
            for (size_t index = begin + 2; script_ == kHebrew && index < end; index++) {
                const uint8_t first = glyphs[index - 2].order, second = glyphs[index - 1].order, third = glyphs[index].order;
                if ((first == kOrderPatah || first == kOrderQamats) && (second == kOrderSheva || second == kOrderHiriq) &&
                    (third == kOrderMeteg || third == kOrderBelow)) {
                    std::swap(glyphs[index - 1], glyphs[index]);
                    break;
                }
            }
        }
        begin = end;
    }
    // A grapheme joiner that kept no marks apart is passed over like others that show nothing.
    for (size_t index = 1; index + 1 < count_; index++) {
        if (glyphs[index].character != kGraphemeJoiner) continue;
        const uint8_t next = glyphs[index + 1].order;
        if (next == 0 || glyphs[index - 1].order <= next) glyphs[index].kind &= uint8_t(~kHidden);
    }
}

// A letter and a mark become the character that is both, where the font has it and no mark between them is as near to the
// letter.
void Shaper::Compose() {
    Glyph* const glyphs = store_.data();
    size_t starter = 0, kept = 1;
    for (size_t index = 1; index < count_; index++) {
        const Glyph& mark = glyphs[index];
        if ((mark.kind & kIsMark) != 0 && (starter == kept - 1 || glyphs[kept - 1].order < mark.order)) {
            const uint32_t composed = ComposePair(glyphs[starter].character, mark.character);
            // Unicode keeps Hebrew's apart. They serve fonts that do not say where points go.
            const bool apart = composed >= 0xFB1D && composed <= 0xFB4F && (plan_->marks || script_ != kHebrew);
            const uint16_t glyph = composed != 0 && !apart ? GlyphOf(composed) : uint16_t(0);
            if (glyph != 0) {
                glyphs[starter].character = composed;
                glyphs[starter].glyph = glyph;
                continue;
            }
        }
        glyphs[kept] = mark;
        if (glyphs[kept].order == 0) starter = kept;
        kept++;
    }
    count_ = kept;
}

// The Unicode Standard, 9.2, rules R1 to R7, in reading order; Syriac's alaph after 9.3.
void Shaper::Join(uint32_t before, uint32_t after) {
    JoiningType last = JoiningTypeOf(before);
    if (last == JoiningType::Transparent) last = JoiningType::None;
    uint32_t lastCharacter = before;
    Glyph* lastGlyph = nullptr;
    for (size_t index = 0; index <= count_; index++) {
        const uint32_t character = index < count_ ? store_[index].character : after;
        const JoiningType type = JoiningTypeOf(character);
        if (type == JoiningType::Transparent) continue;
        const bool back = type == JoiningType::Dual || type == JoiningType::Right || type == JoiningType::Causing;
        const bool on = last == JoiningType::Dual || last == JoiningType::Left || last == JoiningType::Causing;
        const bool joined = back && on;
        if (lastGlyph != nullptr) {
            const uint16_t form = lastGlyph->mask & kForms;
            uint16_t now = form;
            if (joined) now = form == kIsolated ? kInitial : kMedial;
            else if (back && lastCharacter == kAlaph) now = form == kFinal ? kMedial2 : kIsolated;
            lastGlyph->mask = static_cast<uint16_t>((lastGlyph->mask & ~kForms) | now);
        }
        if (index == count_) break;
        lastGlyph = nullptr;
        if (type != JoiningType::None) {
            uint16_t form = joined ? kFinal : kIsolated;
            if (character == kAlaph && !joined && last != JoiningType::None) {
                const uint32_t dalath = lastCharacter;      // or rish
                form = dalath == 0x715 || dalath == 0x716 || dalath == 0x72A || dalath == 0x72F ? kFinal3 : kFinal2;
            }
            lastGlyph = &store_[index];
            lastGlyph->mask |= form;
        }
        last = type;
        lastCharacter = character;
    }
}

// Letters by Unicode's characters for their forms, for a font that has those and no features for forms.
void Shaper::SetPresentationForms() {
    for (size_t index = 0; index < count_; index++) {
        Glyph& glyph = At(index);
        unsigned form = 0;
        while (form < 4 && (glyph.mask & kIsolated << form) == 0) form++;
        if (form == 4 || (glyph.props & kMark) != 0 || glyph.glyph == 0 || glyph.glyph != GlyphOf(glyph.character)) continue;
        const uint32_t shaped = PresentationForm(glyph.character, form);
        const uint16_t with = shaped != 0 ? GlyphOf(shaped) : uint16_t(0);
        if (with == 0) continue;
        Replace(glyph, with, 0);
        glyph.character = shaped;
    }
    Combine(false);
    Combine(true);
}

// Puts together the pairs Unicode has a character for: letters over the marks between them, or a shadda and the vowel after
// it.
void Shaper::Combine(bool marks) {
    lookup_ = nullptr;
    table_ = &substitutions_;
    mask_ = kEverywhere;
    const unsigned flag = marks ? 0u : unsigned(kMark);
    for (at_ = 0; at_ < count_;) {
        const uint32_t first = At(at_).character;
        const size_t next = ((At(at_).kind & kIsMark) != 0) == marks ? Step(at_, 1, { By::Any, 0 }, 0, false, flag) : kNone;
        const uint32_t both = next != kNone && SamePart(at_, next) ? PresentationLigature(first, At(next).character) : 0;
        const uint16_t with = both != 0 ? GlyphOf(both) : uint16_t(0);
        if (with == 0) {
            at_++;
            continue;
        }
        At(at_).character = both;
        const uint32_t places[2] = { static_cast<uint32_t>(at_), static_cast<uint32_t>(next) };
        Ligate(places, 2, with);
    }
}

// Lookups -----------------------------------------------------------------------------------------------------------------

// Whether a lookup with these flags sees a glyph.
RAYOMD_HOT_INLINE bool Shaper::Visible(const Glyph& glyph, unsigned flag) {
    if ((glyph.props & flag & kClasses) != 0) return false;
    return (glyph.props & kMark) == 0 || (flag & (kMarkSet | kAttachment)) == 0 || MarkVisible(glyph, flag);
}

bool Shaper::MarkVisible(const Glyph& glyph, unsigned flag) {
    if ((flag & kMarkSet) != 0) return Look(kGdef, lookup_->marks, glyph.glyph, false) != 0;
    return ((glyph.props ^ flag) & kAttachment) == 0;
}

// The lookups `uses`[begin, end) of the plan, each over the whole word.
void Shaper::Apply(const Table& table, uint32_t begin, uint32_t end) {
    if (begin == end || !Spend(end - begin)) return;
    table_ = &table;
    data_ = table.data;
    source_ = table.positions ? kGpos : kGsub;
    Digest word = {};
    for (size_t index = 0; index < count_; index++) word.Add(At(index).glyph);
    word_ = word;
    for (uint32_t use = begin; use < end; use++) {
        const Lookup& lookup = table.lookups[plan_->uses[use] & 0xFFFF];
        if (!lookup.starts.Meets(word_)) continue;
        mask_ = static_cast<uint16_t>(plan_->uses[use] >> 16);
        lookup_ = &lookup;
        for (at_ = 0; at_ < count_;) {
            const size_t at = at_;
            const Glyph& glyph = At(at);
            if (!Spend(1)) return;
            const bool here = lookup.starts.Has(glyph.glyph) && (glyph.mask & mask_) != 0 && Visible(glyph, lookup.flag);
            if (!here || !ApplyHere(lookup)) at_ = at + 1;
        }
    }
}

// The first subtable of a lookup that applies at the glyph at_ does, and at_ goes on past what it has dealt with.
bool Shaper::ApplyHere(const Lookup& lookup) {
    lookup_ = &lookup;
    if (!Spend(1 + lookup.count / 8)) return false;
    const unsigned glyph = At(at_).glyph;
    const Subtable* const subtables = table_->subtables.data() + lookup.first;
    for (uint32_t index = 0; index < lookup.count; index++) {
        const Subtable& subtable = subtables[index];
        if (!subtable.starts.Has(glyph) || !subtable.needs.Meets(word_)) continue;
        const int covered = Covered(subtable.coverage, glyph);
        if (covered < 0) continue;
        const auto apply = table_->positions ? &Shaper::Position : &Shaper::Substitute;
        if ((this->*apply)(subtable.at, subtable.type, static_cast<unsigned>(covered))) return true;
    }
    return false;
}

bool Shaper::Matches(Match match, unsigned value, unsigned glyph) {
    if (match.by == By::Glyph) return glyph == value;
    if (match.by == By::Class) return ClassOf(match.table, glyph) == value;
    return value != 0 && Covered(match.table + value, glyph) >= 0;
}

// The next glyph after `from` (`by` 1) or before it (-1) that the lookup sees, when it is the one looked for; else kNone.
// What shows nothing is passed over unless it is looked for itself. `context`: the glyph is beside the input, not in it.
size_t Shaper::Step(size_t from, int by, Match match, unsigned value, bool context, unsigned flag) {
    const bool positions = table_->positions;
    for (;;) {
        from += static_cast<size_t>(by);
        if (from >= count_ || !Spend(1)) return kNone;
        const Glyph& glyph = At(from);
        if (!Visible(glyph, flag)) continue;
        bool passed = (glyph.kind & kIgnorable) != 0;
        if (passed) {
            const bool zwnj = glyph.character == kZwnjCharacter && !positions && !(context && (mask_ & kKeepsZwnj) == 0);
            const bool zwj = glyph.character == kZwjCharacter && !context && (mask_ & kKeepsZwj) != 0;
            passed = !zwnj && !zwj && (positions || (glyph.kind & kHidden) == 0);
        }
        const bool wanted = match.by == By::Any ? !passed : Matches(match, value, glyph.glyph);
        if (wanted && (context || (glyph.mask & mask_) != 0)) return from;
        if (!passed) return kNone;
    }
}

// Which part of a ligature a glyph stands on, how many parts it has itself, and how many it adds to a ligature: of the
// pieces of a glyph only the first counts.
unsigned Shaper::PartOf(const Glyph& glyph) { return (glyph.kind & kWhole) != 0 ? 0 : glyph.part; }

unsigned Shaper::PartsOf(const Glyph& glyph) {
    return (glyph.props & kLigature) != 0 && (glyph.kind & kWhole) != 0 ? glyph.part : 1;
}

unsigned Shaper::PartsAdded(const Glyph& glyph) { return (glyph.kind & kPiece) != 0 && PartOf(glyph) != 0 ? 0 : PartsOf(glyph); }

// Marks on different parts of a ligature do not go together, unless the lookup passes over that ligature.
bool Shaper::SamePart(size_t first, size_t other) {
    const Glyph& one = At(first);
    const Glyph& two = At(other);
    const uint16_t ligature = one.ligature;
    if (ligature == 0 || PartOf(one) == 0) return two.ligature == 0 || PartOf(two) == 0 || two.ligature == ligature;
    if (two.ligature == ligature && PartOf(two) == PartOf(one)) return true;
    while (first > 0 && At(first - 1).ligature == ligature && PartOf(At(first - 1)) != 0 && Spend(1)) first--;
    return first > 0 && At(first - 1).ligature == ligature && lookup_ != nullptr && !Visible(At(first - 1), lookup_->flag);
}

// Matches `count` glyphs after the one at_ with the values at `values`; the places of all into `places`.
bool Shaper::Input(uint32_t values, unsigned count, Match match, uint32_t* places) {
    size_t at = at_;
    places[0] = static_cast<uint32_t>(at);
    for (unsigned index = 0; index < count; index++) {
        at = Step(at, 1, match, U16(values + index * 2), false, lookup_->flag);
        if (at == kNone || !SamePart(at_, at)) return false;
        places[index + 1] = static_cast<uint32_t>(at);
    }
    return true;
}

// GSUB 5 and 6, GPOS 7 and 8.
bool Shaper::Context(uint32_t at, bool chained, unsigned covered) {
    const unsigned format = U16(at);
    if (format == 3) {
        const Match matches[3] = { { By::Coverage, at }, { By::Coverage, at }, { By::Coverage, at } };
        return Rule(at + 2, matches, chained, true);
    }
    if (format != 1 && format != 2) return false;
    Match matches[3] = { { By::Glyph, 0 }, { By::Glyph, 0 }, { By::Glyph, 0 } };       // before the input, in it, after it
    uint32_t sets = at + 4;
    if (format == 2) {
        for (Match& match : matches) {
            match = { By::Class, Follow(at, sets) };
            if (chained) sets += 2;
        }
        if (!chained) sets += 2;
        covered = ClassOf(matches[1].table, At(at_).glyph);
    }
    if (covered >= U16(sets)) return false;
    const uint32_t rules = Follow(at, sets + 2 + covered * 2);
    const unsigned count = U16(rules);
    for (unsigned index = 0; index < count; index++) {
        if (!Spend(1)) return false;
        if (Rule(Follow(rules, rules + 2 + index * 2), matches, chained, false)) return true;
    }
    return false;
}

// One rule: what is before the input (from it outwards), the input, what comes after, the lookups to apply. `whole`: the
// input has the first glyph too, which its coverage has matched already.
bool Shaper::Rule(uint32_t at, const Match* matches, bool chained, bool whole) {
    const uint32_t before = at + 2;
    const unsigned beforeCount = chained ? U16(at) : 0;
    if (chained) at = before + beforeCount * 2;
    const unsigned size = U16(at);
    if (size == 0 || size > kMaxInput) return false;
    unsigned records = chained ? 0 : U16(at + 2);
    const uint32_t input = at + (chained ? 2 : 4) + (whole ? 2 : 0);
    uint32_t places[kMaxInput];
    if (!Input(input, size - 1, matches[1], places)) return false;
    at = input + (size - 1) * 2;
    if (chained) {
        const unsigned flag = lookup_->flag;
        const unsigned afterCount = U16(at);
        size_t place = places[size - 1];
        for (unsigned index = 0; index < afterCount; index++) {
            place = Step(place, 1, matches[2], U16(at + 2 + index * 2), true, flag);
            if (place == kNone) return false;
        }
        place = at_;
        for (unsigned index = 0; index < beforeCount; index++) {
            place = Step(place, -1, matches[0], U16(before + index * 2), true, flag);
            if (place == kNone) return false;
        }
        at += 2 + afterCount * 2;
        records = U16(at);
        at += 2;
    }
    ApplyRecords(at, records, places, size);
    return true;
}

// The lookups of a rule that has matched, each at a glyph of the input as the ones before it have left that.
void Shaper::ApplyRecords(uint32_t records, unsigned count, uint32_t* places, unsigned size) {
    const Lookup* const outer = lookup_;
    ptrdiff_t end = ptrdiff_t(places[size - 1]) + 1;
    for (unsigned index = 0; index < count && Spend(1); index++) {
        const unsigned place = U16(records + index * 4);
        const unsigned lookup = U16(records + index * 4 + 2);
        if (place >= size || places[place] >= count_ || depth_ >= kMaxDepth || lookup >= table_->lookups.size()) continue;
        const size_t before = count_;
        at_ = places[place];
        depth_++;
        const bool applied = ApplyHere(table_->lookups[lookup]);
        depth_--;
        lookup_ = outer;
        if (!applied || count_ == before) continue;
        // Glyphs that came are taken to be right after this place, those that went to have been the next ones of the input.
        ptrdiff_t change = ptrdiff_t(count_) - ptrdiff_t(before);
        end += change;
        if (end < ptrdiff_t(places[place])) {
            change += ptrdiff_t(places[place]) - end;
            end = ptrdiff_t(places[place]);
        }
        const unsigned next = place + 1;
        if (change > 0) {
            if (change + ptrdiff_t(size) > ptrdiff_t(kMaxInput)) break;
            const unsigned more = static_cast<unsigned>(change);
            for (unsigned entry = size; entry-- > next;) places[entry + more] = places[entry] + more;
            for (unsigned entry = 0; entry < more; entry++) places[next + entry] = places[place] + 1 + entry;
            size += more;
        } else {
            const unsigned fewer = static_cast<unsigned>(std::min(-change, ptrdiff_t(size - next)));
            for (unsigned entry = next; entry + fewer < size; entry++) places[entry] = places[entry + fewer] - fewer;
            size -= fewer;
        }
    }
    at_ = static_cast<size_t>(end);
}

// Substitution ------------------------------------------------------------------------------------------------------------

bool Shaper::Substitute(uint32_t at, unsigned type, unsigned covered) {
    if (type >= 5) return Context(at, type == 6, covered);
    if (type == 1 && U16(at) == 1) {
        Glyph& glyph = At(at_++);
        Replace(glyph, (glyph.glyph + U16(at + 4)) & 0xFFFF, 0);
        return true;
    }
    if (covered >= U16(at + 4)) return false;
    if (type == 1) {
        if (U16(at) != 2) return false;
        Replace(At(at_++), U16(at + 6 + covered * 2), 0);
        return true;
    }
    const uint32_t entry = Follow(at, at + 6 + covered * 2);
    if (type == 2) return Multiply(entry);
    const unsigned count = U16(entry);
    for (unsigned index = 0; index < count; index++) {
        const uint32_t ligature = Follow(entry, entry + 2 + index * 2);
        const unsigned size = U16(ligature + 2);
        if (!Spend(1)) return false;
        if (size == 0 || size > kMaxInput) continue;
        uint32_t places[kMaxInput];
        if (!Input(ligature + 4, size - 1, { By::Glyph, 0 }, places)) continue;
        if (size == 1) Replace(At(at_++), U16(ligature), 0);
        else Ligate(places, size, U16(ligature));
        return true;
    }
    return false;
}

// `propsWithoutClasses`: what the glyph is in a font that does not say; 0 for what it was.
void Shaper::Replace(Glyph& glyph, unsigned with, uint16_t propsWithoutClasses) {
    glyph.glyph = static_cast<uint16_t>(with);
    glyph.kind &= uint8_t(~kIgnorable);
    word_.Add(with);
    if (classes_ != kNull) glyph.props = PropsOf(with);
    else if (propsWithoutClasses != 0) glyph.props = propsWithoutClasses;
}

// One glyph becomes those of a Sequence table, none at all when it is empty.
bool Shaper::Multiply(uint32_t sequence) {
    if (sequence == kNull) return false;
    const unsigned count = U16(sequence);
    if (count == 0) {
        Close(at_, 1);
        return true;
    }
    if (count > 1 && !Open(at_ + 1, count - 1)) return false;
    const Glyph whole = At(at_);
    for (unsigned index = 0; index < count; index++) {
        Glyph& piece = At(at_ + index);
        piece = whole;
        if (count > 1) {
            if (whole.ligature == 0) {
                piece.part = static_cast<uint8_t>(std::min(index, 255u));
                piece.kind &= uint8_t(~kWhole);
            }
            piece.kind |= kPiece;
        }
        const bool parted = count > 1 && (whole.props & kLigature) != 0;
        Replace(piece, U16(sequence + 2 + index * 2), parted ? uint16_t(kBase) : uint16_t(0));
    }
    at_ += count;
    return true;
}

// Glyphs at `places` become one. The marks between them stay after it and remember which part they stood on. Marks alone
// make a mark, a base and its marks a base; anything else a ligature with an identity of its own.
void Shaper::Ligate(const uint32_t* places, unsigned size, unsigned with) {
    const size_t start = places[0], end = size_t(places[size - 1]) + 1;
    MergeClusters(start, end);
    bool allMarks = true;
    unsigned total = PartsOf(At(start));
    for (unsigned index = 1; index < size; index++) {
        allMarks &= (At(places[index]).props & kMark) != 0;
        total += PartsAdded(At(places[index]));
    }
    Glyph& first = At(start);
    const bool onlyMarks = allMarks && (first.props & kMark) != 0;
    const bool ligature = !(onlyMarks || (allMarks && (first.props & kBase) != 0));
    uint16_t id = 0;
    uint16_t lastId = first.ligature;
    unsigned lastParts = PartsOf(first), parts = lastParts;
    if (ligature) {
        if (++ligatures_ == 0) ligatures_ = 1;
        id = first.ligature = ligatures_;
        first.part = static_cast<uint8_t>(std::min(total, 255u));
        first.kind = uint8_t((first.kind | kWhole) & ~kIsMark);
    }
    first.kind &= uint8_t(~kPiece);
    Replace(first, with, ligature ? uint16_t(kLigature) : uint16_t(0));

    const auto stand = [&](Glyph& mark) {
        const unsigned own = PartOf(mark);
        const unsigned part = own != 0 ? std::min(own, lastParts) : lastParts;
        mark.part = static_cast<uint8_t>(std::min(parts - lastParts + part, 255u));
        mark.ligature = id;
        mark.kind &= uint8_t(~kWhole);
    };
    size_t kept = start + 1;
    unsigned next = 1;
    for (size_t index = start + 1; index < end; index++) {
        Glyph& glyph = At(index);
        if (index == places[next]) {
            lastId = glyph.ligature;
            lastParts = PartsAdded(glyph);
            parts += lastParts;
            next++;
            continue;
        }
        if (ligature) stand(glyph);
        At(kept++) = glyph;
    }
    if (!onlyMarks && lastId != 0) {
        for (size_t index = end; index < count_ && Spend(1); index++) {
            Glyph& mark = At(index);
            if (mark.ligature != lastId || PartOf(mark) == 0) break;
            stand(mark);
        }
    }
    Close(kept, end - kept);
    at_ = kept;
}

// Positions ---------------------------------------------------------------------------------------------------------------

bool Shaper::Position(uint32_t at, unsigned type, unsigned covered) {
    switch (type) {
        case 1: {
            const unsigned format = U16(at + 4);
            if (U16(at) == 1) {
                Adjust(store_[at_], at + 6, format);
            } else {
                if (U16(at) != 2 || covered >= U16(at + 6)) return false;
                Adjust(store_[at_], at + 8 + covered * ValueSize(format), format);
            }
            at_++;
            return true;
        }
        case 2: return PlacePair(at, covered);
        case 3: return PlaceCursive(at, covered);
        case 4:
        case 5:
        case 6: return PlaceMark(at, type, covered);
        default: return Context(at, type == 8, covered);
    }
}

unsigned Shaper::ValueSize(unsigned format) {
    unsigned size = 0;
    for (; format != 0; format &= format - 1) size += 2;
    return size;
}

void Shaper::Adjust(Glyph& glyph, uint32_t value, unsigned format) const {
    int32_t* const fields[] = { &glyph.x, &glyph.y, &glyph.advance };
    for (unsigned bit = 0; bit < 3; bit++) {
        if ((format >> bit & 1) == 0) continue;
        Add(*fields[bit], S16(value));
        value += 2;
    }
}

bool Shaper::PlacePair(uint32_t at, unsigned covered) {
    const size_t next = Step(at_, 1, { By::Any, 0 }, 0, false, lookup_->flag);
    if (next == kNone) return false;
    const unsigned format = U16(at), firstFormat = U16(at + 4), secondFormat = U16(at + 6);
    const unsigned firstSize = ValueSize(firstFormat), size = firstSize + ValueSize(secondFormat);
    const unsigned glyph = store_[next].glyph;
    uint32_t values;
    if (format == 1) {
        if (covered >= U16(at + 8)) return false;
        const uint32_t set = Follow(at, at + 10 + covered * 2);
        const uint8_t* const pair = FindEntry(data_, set + 2, U16(set), size + 2, glyph);
        if (pair == nullptr || Load16(pair) != glyph) return false;
        values = static_cast<uint32_t>(pair - Bytes(data_, 0)) + 2;
    } else if (format == 2) {
        const unsigned first = ClassOf(Follow(at, at + 8), store_[at_].glyph);
        const unsigned second = ClassOf(Follow(at, at + 10), glyph);
        const unsigned seconds = U16(at + 14);
        if (first >= U16(at + 12) || second >= seconds) return false;
        values = Entry(at + 16, uint64_t(first) * seconds + second, size);
    } else {
        return false;
    }
    Adjust(store_[at_], values, firstFormat);
    Adjust(store_[next], values + firstSize, secondFormat);
    at_ = secondFormat != 0 ? next + 1 : next;
    return true;
}

// Two letters that are joined: where the one before is left is where this one is entered.
bool Shaper::PlaceCursive(uint32_t at, unsigned covered) {
    const unsigned count = U16(at + 4);
    if (covered >= count) return false;
    const uint32_t entry = Follow(at, at + 6 + covered * 4);
    if (entry == kNull) return false;
    const size_t before = Step(at_, -1, { By::Any, 0 }, 0, false, lookup_->flag);
    if (before == kNone) return false;
    const int place = Covered(Follow(at, at + 2), store_[before].glyph);
    if (place < 0 || static_cast<unsigned>(place) >= count) return false;
    const uint32_t exit = Follow(at, at + 8 + static_cast<unsigned>(place) * 4);
    if (exit == kNull) return false;

    Glyph& first = store_[before];
    Glyph& second = store_[at_];
    int32_t leave = S16(exit + 2), enter = S16(entry + 2);
    Add(leave, first.x);
    Add(enter, second.x);
    if (fromRight_) {
        Subtract(first.advance, leave);
        Subtract(first.x, leave);
        second.advance = enter;
    } else {
        first.advance = leave;
        Subtract(second.advance, enter);
        Subtract(second.x, enter);
    }
    // The last letter of a word stands on the line, or the first.
    const bool lastStands = (lookup_->flag & kRightToLeft) != 0;
    const size_t child = lastStands ? before : at_, parent = lastStands ? at_ : before;
    const int up = S16(entry + 4) - S16(exit + 4);
    Glyph& hanging = store_[child];
    hanging.parent = static_cast<int32_t>(ptrdiff_t(parent) - ptrdiff_t(child));
    hanging.kind |= kCursive;
    hanging.y = lastStands ? up : -up;
    Glyph& standing = store_[parent];
    if (standing.parent == -hanging.parent) standing.parent = standing.y = 0;
    at_++;
    return true;
}

// GPOS 4, 5 and 6: a mark on a base, on a part of a ligature, on another mark.
bool Shaper::PlaceMark(uint32_t at, unsigned type, unsigned covered) {
    const uint32_t others = Follow(at, at + 4);
    const Glyph& mark = store_[at_];
    size_t on = at_;
    if (type == 6) {
        on = Step(on, -1, { By::Any, 0 }, 0, false, lookup_->flag & ~unsigned(kClasses));
        if (on == kNone || (store_[on].props & kMark) == 0) return false;
        const Glyph& other = store_[on];
        // Marks of one part, or one that is a ligature itself.
        if (mark.ligature == other.ligature ? mark.ligature != 0 && PartOf(mark) != PartOf(other) :
            (mark.ligature == 0 || PartOf(mark) != 0) && (other.ligature == 0 || PartOf(other) != 0)) return false;
    } else {
        for (;;) {
            on = Step(on, -1, { By::Any, 0 }, 0, false, kMark);
            if (on == kNone) return false;
            // Of the pieces a glyph was replaced by, the last that is covered or, for a base, the first after a break.
            const Glyph& base = store_[on];
            if ((base.kind & kPiece) == 0 || PartOf(base) == 0 || Covered(others, base.glyph) >= 0) break;
            if (type == 5) continue;
            if (on == 0) break;
            const Glyph& before = store_[on - 1];
            if ((before.props & kMark) != 0 || (before.kind & kPiece) == 0 || before.ligature != base.ligature ||
                PartOf(base) != PartOf(before) + 1) break;
        }
    }
    const Glyph& other = store_[on];
    const int place = Covered(others, other.glyph);
    if (place < 0) return false;
    const unsigned classes = U16(at + 6);
    const uint32_t marks = Follow(at, at + 8);
    uint32_t anchors = Follow(at, at + 10);
    unsigned row = static_cast<unsigned>(place);
    if (type == 5) {
        if (row >= U16(anchors)) return false;
        anchors = Follow(anchors, anchors + 2 + row * 2);
        const unsigned parts = U16(anchors);
        if (parts == 0) return false;
        const bool own = other.ligature != 0 && other.ligature == mark.ligature && PartOf(mark) != 0;
        row = (own ? std::min(parts, PartOf(mark)) : parts) - 1;
    }
    return HangMark(on, marks, covered, anchors, row, classes);
}

bool Shaper::HangMark(size_t on, uint32_t marks, unsigned mark, uint32_t anchors, unsigned row, unsigned classes) {
    if (mark >= U16(marks) || row >= U16(anchors)) return false;
    const unsigned type = U16(marks + 2 + mark * 4);
    if (type >= classes) return false;
    const uint32_t anchor = Follow(anchors, Entry(anchors + 2, uint64_t(row) * classes + type, 2));
    if (anchor == kNull) return false;
    const uint32_t own = Follow(marks, marks + 4 + mark * 4);
    // As high as what it hangs on, which may hang on other letters.
    int32_t up = S16(anchor + 4) - S16(own + 4);
    Add(up, store_[on].y);
    for (size_t letter = on; (store_[letter].kind & kCursive) != 0 && store_[letter].parent != 0 && Spend(1);) {
        letter += static_cast<size_t>(ptrdiff_t(store_[letter].parent));
        Add(up, store_[letter].y);
    }
    Glyph& glyph = store_[at_];
    glyph.parent = static_cast<int32_t>(ptrdiff_t(on) - ptrdiff_t(at_));
    glyph.kind &= uint8_t(~kCursive);
    glyph.x = S16(anchor + 2) - S16(own + 2);
    glyph.y = up;
    at_++;
    return true;
}

// Offsets from what a glyph hangs on become offsets from the pen.
void Shaper::SettleChains() {
    int32_t pen = 0;
    bool any = false;
    for (size_t index = 0; index < count_; index++) {
        Glyph& glyph = store_[index];
        Add(pen, glyph.advance);
        glyph.pen = pen;
        any |= glyph.parent != 0;
    }
    if (!any) return;
    for (size_t place = 0; place < count_; place++) {
        // From the far end on: letters mostly hang on the next one, which is settled then.
        size_t index = fromRight_ ? count_ - 1 - place : place;
        uint32_t path[kMaxHanging];
        size_t depth = 0;
        while (store_[index].parent != 0 && depth < kMaxHanging) {
            path[depth++] = static_cast<uint32_t>(index);
            const int32_t away = store_[index].parent;
            store_[index].parent = 0;       // a circle ends here
            index += static_cast<size_t>(ptrdiff_t(away));
        }
        for (; depth > 0; index = path[depth]) {
            Glyph& glyph = store_[path[--depth]];
            const Glyph& parent = store_[index];
            if ((glyph.kind & kCursive) != 0) {
                Add(glyph.y, parent.y);
                continue;
            }
            Add(glyph.x, parent.x);
            Add(glyph.x, fromRight_ ? glyph.pen : parent.pen);
            Subtract(glyph.x, fromRight_ ? parent.pen : glyph.pen);
            if (!fromRight_) {
                Add(glyph.x, glyph.advance);
                Subtract(glyph.x, parent.advance);
            }
        }
    }
}

namespace {

// Where a mark goes: across the letter, up or down from it, and whether a gap keeps it off.
enum Place : uint8_t { kLeft = 1, kRight = 2, kAbove = 4, kBelow = 8, kGap = 16 };
constexpr uint8_t kUp = kAbove | kGap, kDown = kBelow | kGap;

uint8_t PlaceOf(unsigned order) {
    // By OrderOf's keys from 10 on, the dagesh's 12 being within the letter; then by the even classes from 200 on.
    static constexpr uint8_t kNear[] = { kUp | kRight, kUp | kLeft, 0, kAbove, kUp | kLeft, kDown, kDown, kDown, kDown, kDown,
        kDown, kDown, kDown, kDown, kDown, kDown, kUp, kUp, kUp, kUp, kDown, kUp, kUp, kDown, kUp, kUp, kUp };
    static constexpr uint8_t kClassed[] = { kBelow | kLeft, kBelow, 0, 0, 0, 0, 0, kAbove, kAbove | kRight, kDown | kLeft,
        kDown, kDown | kRight, 0, 0, kUp | kLeft, kUp, kUp | kRight, kUp };
    if (order - 10 < std::size(kNear)) return kNear[order - 10];
    if (order == 233) return kDown;
    return order % 2 == 0 && (order - 200) / 2 < std::size(kClassed) ? kClassed[(order - 200) / 2] : uint8_t(0);
}

} // namespace

// For a font that does not say where marks go: above and below the letter by the boxes of the outlines, one beyond the other.
void Shaper::PlaceMarksByBoxes(bool fromRight) {
    const int gapSize = font_.unitsPerEm / 16;
    struct Box {
        int left, width, top, bottom;
    };
    for (size_t begin = 0, end; begin < count_; begin = end) {
        const Glyph& base = store_[begin];
        end = begin + 1;
        if ((base.kind & kIsMark) != 0) continue;
        while (end < count_ && end - begin < kMaxStacked && (store_[end].kind & (kIsMark | kIgnorable)) != 0) end++;
        if (end == begin + 1) continue;
        int16_t outline[4];
        if (base.glyph >= font_.glyphCount || !font_.box(font_.font, base.glyph, outline)) outline[1] = outline[3] = 0;
        const Box whole = { base.x, AdvanceOf(base.glyph), outline[3] + base.y, outline[1] + base.y };
        const int parts = PartsOf(base);
        Box part = whole, room = whole;
        int lastPart = -1;
        int lastPlace = -1;
        int pen = fromRight_ ? 0 : -base.advance;
        for (size_t index = begin + 1; index < end; index++) {
            Glyph& mark = store_[index];
            if (mark.order == 0) {
                pen += fromRight_ ? mark.advance : -mark.advance;
                continue;
            }
            if (parts > 1) {
                int own = int(PartOf(mark)) - 1;
                if (base.ligature == 0 || base.ligature != mark.ligature || own >= parts) own = parts - 1;
                if (own != lastPart) {
                    lastPart = own;
                    lastPlace = -1;
                    part = whole;
                    part.left += (fromRight ? parts - 1 - own : own) * whole.width / parts;
                    part.width = whole.width / parts;
                }
            }
            const uint8_t place = PlaceOf(mark.order);
            if (place != lastPlace) room = part;     // those of another place start from the letter again
            lastPlace = place;
            mark.advance = 0;
            int16_t box[4];
            if (mark.glyph >= font_.glyphCount || !font_.box(font_.font, mark.glyph, box)) continue;
            const int width = box[2] - box[0], tall = box[3] - box[1];
            int x = room.left - box[0], y = 0;
            if ((place & kRight) != 0) x += room.width - width;
            else if ((place & kLeft) == 0) x += (room.width - width) / 2;
            if ((place & kBelow) != 0) {
                if ((place & kGap) != 0) room.bottom -= gapSize;
                y = room.bottom - box[3];
                if (y > 0) {                        // never up
                    room.bottom -= y;
                    y = 0;
                }
                room.bottom -= tall;
            } else if ((place & kAbove) != 0) {
                if ((place & kGap) != 0) room.top += gapSize;
                y = room.top - box[1];
                if (y <= 0) {                       // down by half the way
                    const int up = -(y / 2);
                    room.top += up;
                    y += up;
                }
                room.top += tall;
            }
            mark.x = x + pen;
            mark.y = y;
        }
    }
}

// A word ------------------------------------------------------------------------------------------------------------------

void Shaper::Shape(const uint32_t* text, size_t size, uint32_t before, uint32_t after, bool fromRight,
    std::vector<ShapedGlyph>& out) {
    if (size == 0) return;
    const Script script = ScriptOf(text, size, font_.language);
    script_ = script;
    plan_ = &PlanFor(script, fromRight);
    // Letters set against their script's direction are shaped in it, from the last to the first.
    const bool turned = kScripts[script].fromRight != fromRight && !(kScripts[script].fromRight && IsNumber(text, size));
    fromRight_ = fromRight != turned;
    if (turned) std::swap(before, after);

    count_ = 0;
    ligatures_ = 0;
    depth_ = 0;
    bool simple = true;
    size_t earlier = 0, latest = 0;     // where the glyphs of the last two of these pieces of text begin
    for (size_t left = size; left > 0;) {
        size_t begin = 0;
        earlier = latest;
        latest = count_;
        if (turned) {
            for (begin = left - 1; begin > 0 && (IsMark(text[begin]) || text[begin] == kZwjCharacter);) begin--;
        }
        for (size_t from = begin, to; from < left; from = to) {
            for (to = from + 1; to < left && IsMark(text[to]);) to++;
            const size_t loaded = count_;
            Load(text, from, to);
            simple &= count_ == loaded + 1;
        }
        left = begin;
    }
    // Marks a text begins with come to stand after the letter that follows them, and are ordered with its own.
    for (size_t index = earlier; turned && IsMark(text[0]) && index < count_; index++) store_[index].cluster = 0;
    if (!simple) {
        OrderMarks();
        Compose();
    }
    if (plan_->joins) Join(before, after);
    gap_ = count_;
    hole_ = store_.size() - count_;
    limit_ = count_ * kMaxGrowth + kMinGrowth;
    work_ = static_cast<int64_t>(count_) * kStepsPerCharacter + kMinSteps;
    for (size_t index = 0; index < count_; index++) {
        Glyph& glyph = At(index);
        glyph.props = classes_ != kNull ? PropsOf(glyph.glyph) :
            (glyph.kind & (kIsMark | kIgnorable)) == kIsMark ? uint16_t(kMark) : uint16_t(kBase);
    }

    uint32_t done = 0;
    for (size_t stage = 0; stage < kStages; stage++) {
        Apply(substitutions_, done, plan_->ends[stage]);
        done = plan_->ends[stage];
        if (stage == kStageRlig && plan_->presentation) SetPresentationForms();
    }
    MoveGap(count_);

    for (size_t index = 0; index < count_; index++) {
        Glyph& glyph = At(index);
        glyph.advance = AdvanceOf(glyph.glyph);
        glyph.x = glyph.y = glyph.parent = 0;
        glyph.kind &= uint8_t(~kCursive);
    }
    Apply(positions_, done, plan_->ends[kStages]);
    const bool unplaced = !plan_->positions && font_.box == nullptr;
    for (size_t index = 0; index < count_; index++) {
        Glyph& glyph = At(index);
        if ((glyph.props & kMark) != 0 || (unplaced && (glyph.kind & kIsMark) != 0)) {
            if (!plan_->positions && !fromRight_) Subtract(glyph.x, glyph.advance);    // over the glyph before it
            glyph.advance = 0;
        }
        if ((glyph.kind & kIgnorable) != 0) glyph.advance = glyph.x = 0;
    }
    SettleChains();
    if (!plan_->positions && font_.box != nullptr) PlaceMarksByBoxes(fromRight);

    // Out from left to right. In reading order a cluster goes on with what shows nothing before the next one, and the first
    // begins with the text.
    const size_t start = out.size();
    for (size_t place = 0; place < count_; place++) {
        const Glyph& glyph = At(fromRight_ ? count_ - 1 - place : place);
        if ((glyph.kind & kIgnorable) != 0) continue;
        const uint16_t shown = glyph.glyph < font_.glyphCount ? glyph.glyph : uint16_t(0);
        out.push_back({ shown, glyph.cluster, glyph.advance, glyph.x, glyph.y });
    }
    uint32_t own = UINT32_MAX, cluster = 0;
    for (size_t place = 0, shown = out.size() - start; place < shown; place++) {
        ShapedGlyph& glyph = out[start + (fromRight ? shown - 1 - place : place)];
        if (glyph.cluster != own) {
            own = glyph.cluster;
            if (place != 0 && !IsIgnorable(text[own])) cluster = own;
        }
        glyph.cluster = cluster;
    }
}

} // namespace TinyPdf::Internal
