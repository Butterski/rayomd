// SPDX-License-Identifier: Apache-2.0

#pragma once

// Shaping of right-to-left scripts: the glyphs a word of Arabic, Hebrew, Syriac, Thaana or N'Ko is set with, and
// where they stand, by the OpenType tables of its font (GSUB, GPOS, GDEF); by Unicode's presentation forms where a font
// has none. Fonts are untrusted: every read is checked and every step counted.

#include "../common/compiler.h"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// A font as it is shaped with: its tables as they lie in its file, empty for one it lacks, and its characters and advances.
struct ShapeFont {
    std::string_view gsub;
    std::string_view gpos;
    std::string_view gdef;
    uint16_t glyphCount = 0;
    uint16_t unitsPerEm = 1000;
    uint32_t language = 0;                                                // an OpenType language system ('FAR '), 0 for none
    const void* font = nullptr;                                           // what the functions are asked about
    uint16_t (*glyph)(const void* font, uint32_t codePoint) = nullptr;    // 0 for a character it lacks
    uint16_t (*advance)(const void* font, uint16_t glyph) = nullptr;      // in the font's units
    // The box of a glyph's outline (left, bottom, right, top); false for one without. For marks of fonts that do not say
    // where those go.
    bool (*box)(const void* font, uint16_t glyph, int16_t (&box)[4]) = nullptr;
};

struct ShapedGlyph {
    uint16_t glyph;      // 0 where the font lacks a character
    uint32_t cluster;    // the first of the characters it stands for: a cluster has those up to the next one's first
    int32_t advance;     // in the font's units, as the two below
    int32_t x;           // from the pen to the glyph's origin
    int32_t y;
};

class Shaper {
public:
    explicit Shaper(const ShapeFont& font);

    // Appends to `out` the glyphs of text[0, size), code points of one direction and script in the order they are read,
    // mirrored already: from the left, as they are shown. `before` and `after` are the characters next to the text, which its
    // first and last letter may join to; 0 for none. A letter and its marks are one cluster; clusters follow each other in
    // the order they are read, the first from the start of the text on. Characters that show nothing (ZWNJ, ZWJ and the
    // like) have no glyph: they are in the cluster before them.
    void Shape(const uint32_t* text, size_t size, uint32_t before, uint32_t after, bool fromRight, std::vector<ShapedGlyph>& out);

private:
    // Three bits a glyph, by parts of its number: a glyph whose bits are not all here is not in the set.
    struct Digest {
        static constexpr unsigned kShifts[3] = { 0, 4, 9 };
        uint64_t bits[3];

        static uint64_t Bit(unsigned glyph, unsigned part) { return uint64_t(1) << (glyph >> kShifts[part] & 63); }
        RAYOMD_HOT_INLINE void Add(unsigned glyph) {
            for (unsigned part = 0; part < 3; part++) bits[part] |= Bit(glyph, part);
        }
        void AddRange(unsigned first, unsigned last);
        void Fill() { bits[0] = bits[1] = bits[2] = ~uint64_t(0); }
        RAYOMD_HOT_INLINE bool Has(unsigned glyph) const {
            return (bits[0] >> (glyph >> kShifts[0] & 63) & bits[1] >> (glyph >> kShifts[1] & 63) &
                bits[2] >> (glyph >> kShifts[2] & 63) & 1) != 0;
        }
        RAYOMD_HOT_INLINE bool Meets(const Digest& other) const {
            return (bits[0] & other.bits[0]) != 0 && (bits[1] & other.bits[1]) != 0 && (bits[2] & other.bits[2]) != 0;
        }
    };
    // Offsets are from the start of GSUB or GPOS, extension subtables already followed. They only say where to read: every
    // read is checked again.
    struct Subtable {
        uint32_t at;
        uint32_t coverage;
        Digest starts;      // the glyphs of the coverage, those it applies at
        Digest needs;       // of one more coverage a context has, some glyph of which must be in the word
        uint8_t type;
    };
    struct Lookup {
        uint32_t first;         // of its subtables
        uint32_t count;
        uint16_t flag;
        uint32_t marks;         // the coverage of its mark filtering set, in GDEF
        Digest starts;
    };
    struct Table {
        std::string_view data;
        bool positions = false;
        std::vector<Lookup> lookups;        // by index in its LookupList
        std::vector<Subtable> subtables;
    };
    static constexpr size_t kStages = 13;
    // The lookups a script's text is shaped with, set in one direction.
    struct Plan {
        bool made;
        bool joins;             // letters take forms
        bool presentation;      // of Unicode's presentation forms, as the font has none of its own
        bool mirrors;           // 'rtlm' is there
        bool positions;         // by GPOS
        bool marks;             // GPOS places marks
        std::vector<uint32_t> uses;     // lookups, each with FeatureMask's bits from bit 16 on: at which glyphs it applies
        uint32_t ends[kStages + 1];     // of each stage's uses; the last is GPOS's
    };
    struct Glyph {
        uint32_t character;
        uint32_t cluster;
        uint16_t glyph;
        uint16_t props;         // its GDEF class as the bit of LookupFlag that skips it, a mark's attachment class above
        uint16_t mask;          // the features by letter that apply to it
        uint16_t ligature;      // the ligature it is, or whose part it stands on; 0 for none
        uint8_t part;           // which part that is, from 1; a ligature's own: how many it has
        uint8_t order;          // the key marks are sorted by, 0 for what is no mark
        uint8_t kind;           // GlyphKind
        int32_t advance, x, y;
        int32_t parent;         // how far away the glyph is that this one hangs on; 0 for none
        int32_t pen;            // the advances up to it and its own
    };
    struct Features;
    enum class By : uint8_t { Any, Glyph, Class, Coverage };
    // How the values of a sequence are compared with glyphs: their numbers, classes in the ClassDef at `table`, coverages
    // by their offset from `table`.
    struct Match {
        By by;
        uint32_t table;
    };
    enum Source : uint8_t { kGsub, kGpos, kGdef };
    struct Answer {
        uint32_t where;     // the offset of a coverage or ClassDef, and the Source in the two highest bits; 0 for no answer
        uint16_t glyph;
        uint16_t value;
    };
    static constexpr unsigned kAnswerBits = 11;
    static constexpr unsigned kMaxInput = 64;
    static constexpr size_t kNone = SIZE_MAX;

    unsigned U16(uint32_t at) const;        // of data_, as the four below; 0 past its end
    int S16(uint32_t at) const;
    uint32_t U32(uint32_t at) const;
    uint32_t Follow(uint32_t base, uint32_t at) const;
    uint32_t FollowFar(uint32_t base, uint32_t at) const;

    void ReadLookups(Table& table, std::string_view data);
    void AddCoverage(uint32_t coverage, Digest& digest, uint32_t& budget) const;
    uint32_t ChooseScript(uint32_t tag, uint32_t& chosen) const;
    void FindFeatures(uint32_t script, Features& found) const;
    const Plan& PlanFor(unsigned script, bool fromRight);

    uint16_t GlyphOf(uint32_t character) const { return font_.glyph(font_.font, character); }
    int32_t AdvanceOf(uint16_t glyph) const {
        return font_.advance(font_.font, glyph < font_.glyphCount ? glyph : uint16_t(0));
    }
    unsigned Look(Source source, uint32_t at, unsigned glyph, bool classes);
    int Covered(uint32_t coverage, unsigned glyph);
    unsigned ClassOf(uint32_t classes, unsigned glyph);
    uint16_t PropsOf(unsigned glyph);
    bool Spend(size_t steps) { return (work_ -= static_cast<int64_t>(steps)) >= 0; }

    // The word's glyphs lie in store_ with a hole before the glyph `gap_`, where the last ones came or went.
    Glyph& At(size_t index) { return store_[index < gap_ ? index : index + hole_]; }
    void MoveGap(size_t to);
    bool Open(size_t at, size_t more);
    void Close(size_t at, size_t fewer);

    void Load(const uint32_t* text, size_t begin, size_t end);
    void Put(uint32_t character, uint16_t glyph, uint32_t cluster, uint16_t mask);
    void OrderMarks();
    void SortMarks(size_t begin, size_t end);
    void Compose();
    void Join(uint32_t before, uint32_t after);
    void SetPresentationForms();
    void Combine(bool marks);

    void Apply(const Table& table, uint32_t begin, uint32_t end);
    bool ApplyHere(const Lookup& lookup);
    bool Substitute(uint32_t at, unsigned type, unsigned covered);
    bool Position(uint32_t at, unsigned type, unsigned covered);
    bool Visible(const Glyph& glyph, unsigned flag);
    bool MarkVisible(const Glyph& glyph, unsigned flag);
    bool Matches(Match match, unsigned value, unsigned glyph);
    size_t Step(size_t from, int by, Match match, unsigned value, bool context, unsigned flag);
    static unsigned PartOf(const Glyph& glyph);
    static unsigned PartsOf(const Glyph& glyph);
    static unsigned PartsAdded(const Glyph& glyph);
    bool SamePart(size_t first, size_t other);
    bool Input(uint32_t values, unsigned count, Match match, uint32_t* places);
    bool Context(uint32_t at, bool chained, unsigned covered);
    bool Rule(uint32_t at, const Match* matches, bool chained, bool whole);
    void ApplyRecords(uint32_t records, unsigned count, uint32_t* places, unsigned size);

    void Replace(Glyph& glyph, unsigned with, uint16_t propsWithoutClasses);
    bool Multiply(uint32_t sequence);
    void Ligate(const uint32_t* places, unsigned size, unsigned with);
    void MergeClusters(size_t begin, size_t end);

    static unsigned ValueSize(unsigned format);
    void Adjust(Glyph& glyph, uint32_t value, unsigned format) const;
    bool PlacePair(uint32_t at, unsigned covered);
    bool PlaceCursive(uint32_t at, unsigned covered);
    bool PlaceMark(uint32_t at, unsigned type, unsigned covered);
    bool HangMark(size_t on, uint32_t marks, unsigned mark, uint32_t anchors, unsigned row, unsigned classes);
    void SettleChains();
    void PlaceMarksByBoxes(bool fromRight);

    // What nearly every step reads comes first: the word, and what is being applied to it.
    std::vector<Glyph> store_;
    size_t count_ = 0;
    size_t gap_ = 0;
    size_t hole_ = 0;
    size_t at_ = 0;
    int64_t work_ = 0;              // steps left
    std::string_view data_;         // the table being read
    const Table* table_ = nullptr;
    const Lookup* lookup_ = nullptr;
    const Plan* plan_ = nullptr;
    Source source_ = kGsub;
    uint16_t mask_ = 0;
    uint16_t ligatures_ = 0;        // made in this word
    uint8_t depth_ = 0;
    uint8_t script_ = 0;
    bool fromRight_ = false;
    size_t limit_ = 0;              // of count_
    Digest word_ = {};              // of all its glyphs, and of some it had

    uint32_t classes_;              // GDEF's GlyphClassDef, attachment classes and mark filtering sets
    uint32_t attachments_;
    uint32_t markSets_;
    std::vector<Answer> answers_;       // of coverages, then of classes
    std::vector<Plan> plans_;           // by script and direction
    ShapeFont font_;
    Table substitutions_;
    Table positions_;
};

} // namespace TinyPdf::Internal
