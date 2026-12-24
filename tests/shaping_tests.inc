// SPDX-License-Identifier: Apache-2.0

// Needs <algorithm>, <fstream>, <functional>, <iostream>, <iterator>, <string>, <string_view>, <vector>,
// ../src/core/rayomd_pdf_source.h, ../src/core/shaping.h, ../src/core/unicode_props.h; parse_limits_tests::Bounded, so it is
// included after parse_limits_tests.inc.
// Shaping (shaping.h) with fonts whose tables are made here: a few lookups each, of every type, format and flag.
// Included inside the anonymous namespace of tests/core_tests.cpp.
//
// What each case expects was taken from HarfBuzz 15.2.0, given the same tables, characters, advances and boxes (its
// hb_face_create_for_tables and hb_font_funcs_t), what it shows nothing for left out. Where this shaper goes another way on
// purpose, the case is in ForEachOwnCase. Another shaper can be asked the same through ForEachCase.

namespace shaping_tests {

using TinyPdf::Internal::ShapedGlyph;
using TinyPdf::Internal::ShapeFont;
using TinyPdf::Internal::Shaper;

// Tables ------------------------------------------------------------------------------------------------------------------

using Bytes = std::string;

// A piece of a table: a number of 16 bits, a tag, or a part that a 16-bit offset leads to, 0 for an empty one.
struct Item {
    std::vector<int> words;
    Bytes child;
    bool offset = false;

    Item(int word) : words{ word } {}
    Item(const char* tag) : words{ tag[0] << 8 | tag[1], tag[2] << 8 | tag[3] } {}
    Item(const Bytes& part) : words{ 0 }, child(part), offset(true) {}
};
using Items = std::vector<Item>;

void PutWord(Bytes& bytes, size_t at, size_t word) {
    bytes[at] = static_cast<char>(word >> 8);
    bytes[at + 1] = static_cast<char>(word);
}

// The items one after the other, then the parts, their offsets counted from the start.
Bytes Pack(const Items& items) {
    Bytes out;
    std::vector<size_t> places;
    for (const Item& item : items) {
        places.push_back(out.size());
        for (const int word : item.words) {
            out.resize(out.size() + 2);
            PutWord(out, out.size() - 2, static_cast<uint16_t>(word));
        }
    }
    for (size_t index = 0; index < items.size(); index++) {
        if (!items[index].offset || items[index].child.empty()) continue;
        PutWord(out, places[index], out.size());
        out += items[index].child;
    }
    return out;
}

Bytes Pack(Items head, const Items& tail) {
    head.insert(head.end(), tail.begin(), tail.end());
    return Pack(head);
}

Items Counted(const Items& items) {
    Items out = { static_cast<int>(items.size()) };
    out.insert(out.end(), items.begin(), items.end());
    return out;
}

struct Range {
    int first, last, value;
};

Bytes Coverage(std::vector<int> glyphs) {
    std::sort(glyphs.begin(), glyphs.end());
    return Pack({ 1 }, Counted(Items(glyphs.begin(), glyphs.end())));
}

Bytes Ranges(const std::vector<Range>& ranges) {     // a coverage of format 2; with classes a ClassDef of format 2
    Items items = { 2, static_cast<int>(ranges.size()) };
    for (const Range& range : ranges) items.insert(items.end(), { range.first, range.last, range.value });
    return Pack(items);
}

Bytes Classes(int first, const std::vector<int>& classes) {
    return Pack({ 1, first }, Counted(Items(classes.begin(), classes.end())));
}

Bytes Lookup(int type, int flag, const std::vector<Bytes>& subtables, int markSet = -1) {
    Items items = Counted(Items(subtables.begin(), subtables.end()));
    if (markSet >= 0) items.push_back(markSet);
    return Pack({ type, flag }, items);
}

Bytes Extension(int type, const Bytes& subtable) { return Pack({ 1, type, 0, 8 }) + subtable; }

struct Feature {
    const char* tag;
    std::vector<int> lookups;
};

struct System {
    const char* language;       // "" for a script's default
    std::vector<int> features;
    int required = 0xFFFF;
};

struct ScriptSystems {
    const char* tag;
    std::vector<System> systems;
};

Bytes Layout(const std::vector<ScriptSystems>& scripts, const std::vector<Feature>& features,
    const std::vector<Bytes>& lookups) {
    const auto pack = [](const System& system) {
        return Pack({ 0, system.required }, Counted(Items(system.features.begin(), system.features.end())));
    };
    Items scriptItems = { static_cast<int>(scripts.size()) }, featureItems = { static_cast<int>(features.size()) };
    for (const ScriptSystems& script : scripts) {
        Items named = { 0 }, all = { Bytes() };
        for (const System& system : script.systems) {
            if (system.language[0] == '\0') {
                all[0] = pack(system);
                continue;
            }
            named.insert(named.end(), { system.language, pack(system) });
            named[0].words[0]++;
        }
        scriptItems.insert(scriptItems.end(), { script.tag, Pack(all, named) });
    }
    for (const Feature& feature : features) {
        featureItems.insert(featureItems.end(), { feature.tag,
            Pack({ 0 }, Counted(Items(feature.lookups.begin(), feature.lookups.end()))) });
    }
    return Pack({ 1, 0, Pack(scriptItems), Pack(featureItems), Pack(Counted(Items(lookups.begin(), lookups.end()))) });
}

// All features for one script in every language.
Bytes Layout(const char* script, const std::vector<Feature>& features, const std::vector<Bytes>& lookups) {
    std::vector<int> all;
    for (size_t index = 0; index < features.size(); index++) all.push_back(static_cast<int>(index));
    return Layout({ { script, { { "", all } } } }, features, lookups);
}

Bytes Gdef(const Bytes& classes, const Bytes& attachments = Bytes(), const std::vector<Bytes>& sets = {}) {
    if (sets.empty()) return Pack({ 1, 0, classes, 0, 0, attachments });
    Items items = { 1, static_cast<int>(sets.size()) };
    Bytes covers;
    for (const Bytes& set : sets) {
        items.insert(items.end(), { 0, static_cast<int>(4 + sets.size() * 4 + covers.size()) });
        covers += set;
    }
    return Pack({ 1, 2, classes, 0, 0, attachments, Pack(items) + covers });
}

// Substitutions
Bytes Shift(const Bytes& coverage, int by) { return Pack({ 1, coverage, by }); }
Bytes Swap(const std::vector<int>& from, const std::vector<int>& to) {
    return Pack({ 2, Coverage(from) }, Counted(Items(to.begin(), to.end())));
}
Bytes Expand(int glyph, const std::vector<int>& to) {
    return Pack({ 1, Coverage({ glyph }), 1, Pack(Counted(Items(to.begin(), to.end()))) });
}
Bytes Ligature(const std::vector<int>& parts, int glyph) {
    Items items = { glyph, static_cast<int>(parts.size()) };
    items.insert(items.end(), parts.begin() + 1, parts.end());
    return Pack({ 1, Coverage({ parts[0] }), 1, Pack({ 1, Pack(items) }) });
}

// Contexts: `records` are pairs of a place and a lookup.
Bytes Rule(const Items& input, const Items& records) {       // the input without its first glyph
    Items items = { static_cast<int>(input.size()) + 1, static_cast<int>(records.size() / 2) };
    items.insert(items.end(), input.begin(), input.end());
    return Pack(items, records);
}
Bytes ChainRule(const Items& before, const Items& input, const Items& after, const Items& records) {
    Items items = Counted(before);
    items.push_back(static_cast<int>(input.size()) + 1);
    items.insert(items.end(), input.begin(), input.end());
    const Items ahead = Counted(after);
    items.insert(items.end(), ahead.begin(), ahead.end());
    items.push_back(static_cast<int>(records.size() / 2));
    return Pack(items, records);
}
Bytes Covers(const Items& input, const Items& records) {
    Items items = { 3, static_cast<int>(input.size()), static_cast<int>(records.size() / 2) };
    items.insert(items.end(), input.begin(), input.end());
    return Pack(items, records);
}
Bytes ChainCovers(const Items& before, const Items& input, const Items& after, const Items& records) {
    Items items = { 3 };
    for (const Items* part : { &before, &input, &after }) {
        const Items counted = Counted(*part);
        items.insert(items.end(), counted.begin(), counted.end());
    }
    items.push_back(static_cast<int>(records.size() / 2));
    return Pack(items, records);
}

// Positions
Bytes Anchor(int x, int y) { return Pack({ 1, x, y }); }
struct Mark {
    int glyph, type, x, y;
};
// Marks on bases (type 4) or marks (6): a row of anchors for each of `bases`, one for each class, or for `parts` rows a
// base the parts of a ligature (5).
Bytes MarkLookup(int type, int flag, const std::vector<Mark>& marks, const std::vector<int>& bases, int classes,
    const std::vector<Items>& anchors, int markSet = -1) {
    std::vector<int> covered;
    Items markItems = { static_cast<int>(marks.size()) };
    for (const Mark& mark : marks) {
        covered.push_back(mark.glyph);
        markItems.insert(markItems.end(), { mark.type, Anchor(mark.x, mark.y) });
    }
    Items rows = { static_cast<int>(bases.size()) };
    for (const Items& row : anchors) {
        if (type == 5) rows.push_back(Pack({ static_cast<int>(row.size()) / classes }, row));
        else rows.insert(rows.end(), row.begin(), row.end());
    }
    return Lookup(type, flag, { Pack({ 1, Coverage(covered), Coverage(bases), classes, Pack(markItems), Pack(rows) }) },
        markSet);
}

// The font ----------------------------------------------------------------------------------------------------------------

struct Font {
    Bytes gsub, gpos, gdef;
    std::vector<uint32_t> missing;      // characters it has no glyph for
    bool presentation = false;          // it has Unicode's presentation forms
    bool boxes = false;
    uint32_t language = 0;
};

uint32_t TagOf(const char* name) {
    return uint32_t(uint8_t(name[0])) << 24 | uint32_t(uint8_t(name[1])) << 16 | uint32_t(uint8_t(name[2])) << 8 | uint8_t(name[3]);
}

struct Block {
    uint32_t first, last;
    uint16_t glyph;
};
constexpr Block kBlocks[] = {
    { 0x20, 0x7E, 1 }, { 0x600, 0x6FF, 100 }, { 0x590, 0x5FF, 400 }, { 0x700, 0x74F, 520 }, { 0x7C0, 0x7FF, 600 },
    { 0x200B, 0x200F, 670 }, { 0x34F, 0x34F, 675 }, { 0x2010, 0x2010, 676 }, { 0x2208, 0x220D, 677 },
    { 0xFB1D, 0xFB4F, 690 },
    { 0x300, 0x34E, 1800 }, { 0x10EC0, 0x10EFF, 750 }, { 0xFB50, 0xFDFF, 900 }, { 0xFE70, 0xFEFC, 1600 },
};
constexpr uint16_t kGlyphs = 4000;

constexpr int G(uint32_t character) {
    for (const Block& block : kBlocks) {
        if (character >= block.first && character <= block.last) return static_cast<int>(block.glyph + character - block.first);
    }
    return 0;
}

uint16_t GlyphOf(const void* font, uint32_t character) {
    const Font& own = *static_cast<const Font*>(font);
    if (character >= 0xFB50 && character <= 0xFEFC && !own.presentation) return 0;
    if (std::find(own.missing.begin(), own.missing.end(), character) != own.missing.end()) return 0;
    return static_cast<uint16_t>(G(character));
}

uint16_t AdvanceOf(const void*, uint16_t glyph) { return static_cast<uint16_t>(400 + glyph % 97 * 2); }

bool BoxOf(const void*, uint16_t glyph, int16_t (&box)[4]) {
    if (glyph < 100) return false;
    box[0] = static_cast<int16_t>(glyph % 5 * 10 - 20);
    box[1] = static_cast<int16_t>(glyph % 7 * 60 - 200);
    box[2] = static_cast<int16_t>(box[0] + 150 + glyph % 11 * 30);
    box[3] = static_cast<int16_t>(box[1] + 101 + glyph % 13 * 50);
    return true;
}

ShapeFont FontOf(const Font& font) {
    ShapeFont out;
    out.gsub = font.gsub;
    out.gpos = font.gpos;
    out.gdef = font.gdef;
    out.glyphCount = kGlyphs;
    out.language = font.language;
    out.font = &font;
    out.glyph = GlyphOf;
    out.advance = AdvanceOf;
    out.box = font.boxes ? BoxOf : nullptr;
    return out;
}

// Glyphs from left to right: glyph@cluster, then =advance where it is not the font's, +x,y where it is moved.
std::string Describe(const std::vector<ShapedGlyph>& glyphs) {
    std::string out;
    for (const ShapedGlyph& glyph : glyphs) {
        if (!out.empty()) out += ' ';
        out += std::to_string(glyph.glyph) + '@' + std::to_string(glyph.cluster);
        if (glyph.advance != AdvanceOf(nullptr, glyph.glyph)) out += '=' + std::to_string(glyph.advance);
        if (glyph.x != 0 || glyph.y != 0) out += '+' + std::to_string(glyph.x) + ',' + std::to_string(glyph.y);
    }
    return out;
}

using Text = std::vector<uint32_t>;
struct Way {
    bool fromRight = true;
    uint32_t before = 0;
    uint32_t after = 0;
};

std::string Shaped(const Font& font, const Text& text, const Way& way) {
    std::vector<ShapedGlyph> out;
    Shaper(FontOf(font)).Shape(text.data(), text.size(), way.before, way.after, way.fromRight, out);
    return Describe(out);
}

// Characters
constexpr uint32_t kBeh = 0x628, kAlef = 0x627, kLam = 0x644, kMeem = 0x645, kHeh = 0x647, kReh = 0x631, kSeen = 0x633,
    kHamza = 0x621;
constexpr uint32_t kFathatan = 0x64B, kDammatan = 0x64C, kFatha = 0x64E, kDamma = 0x64F, kKasra = 0x650, kShadda = 0x651,
    kSukun = 0x652;
constexpr uint32_t kMaddaAbove = 0x653, kHamzaAbove = 0x654, kHamzaBelow = 0x655;
constexpr uint32_t kTatweel = 0x640, kZwnj = 0x200C, kZwj = 0x200D, kLrm = 0x200E, kCgj = 0x34F;

// Given a name, a font, a text, what is expected and the way the text is set.
using Visit = std::function<void(const char*, const Font&, const Text&, const char*, const Way&)>;

// Fonts of the cases ------------------------------------------------------------------------------------------------------

// Arabic marks are marks, everything else of the block a base.
Bytes ArabicClasses() {
    return Ranges({ { G(0x600), G(0x64A), 1 }, { G(0x64B), G(0x65F), 3 }, { G(0x660), G(0x66F), 1 },
        { G(0x670), G(0x670), 3 },
        { G(0x671), G(0x6D5), 1 }, { G(0x6D6), G(0x6DC), 3 }, { 2000, 3299, 1 }, { 3300, 3399, 2 }, { 3400, 3499, 3 } });
}

const std::vector<Feature>& FormFeatures() {
    static const std::vector<Feature> features = { { "isol", { 0 } }, { "fina", { 1 } }, { "medi", { 2 } },
        { "init", { 3 } } };
    return features;
}

// Every character of the Arabic block and its forms: isolated 2000 more, final 2300, medial 2600, initial 2900.
std::vector<Bytes> FormLookups() {
    std::vector<Bytes> lookups;
    for (const int by : { 2000, 2300, 2600, 2900 }) {
        lookups.push_back(Lookup(1, 0, { Shift(Ranges({ { G(0x600), G(0x6FF), 0 } }), by) }));
    }
    return lookups;
}

Font Formed(const std::vector<Feature>& features = {}, const std::vector<Bytes>& lookups = {}) {
    std::vector<Feature> allFeatures = FormFeatures();
    std::vector<Bytes> allLookups = FormLookups();
    allFeatures.insert(allFeatures.end(), features.begin(), features.end());
    allLookups.insert(allLookups.end(), lookups.begin(), lookups.end());
    Font font;
    font.gsub = Layout("arab", allFeatures, allLookups);
    font.gdef = Gdef(ArabicClasses());
    return font;
}

// One feature with all the lookups, or the first of them where the others serve contexts; no forms.
Font Substituting(const std::vector<Bytes>& lookups, std::vector<int> used = { 0 }, const char* feature = "ccmp") {
    Font font;
    font.gsub = Layout("arab", { { feature, used } }, lookups);
    font.gdef = Gdef(ArabicClasses(), Ranges({ { G(kFatha), G(kFatha), 1 }, { G(kKasra), G(kKasra), 2 },
        { G(kShadda), G(kShadda), 1 } }),
        { Coverage({ G(kFatha), G(kSukun) }), Coverage({ G(kKasra) }) });
    return font;
}

Font Positioning(const std::vector<Bytes>& lookups, std::vector<int> used = { 0 },
    const std::vector<Bytes>& substitutions = {}) {
    const std::vector<Bytes> nothing = { Lookup(1, 0, { Shift(Coverage({ G('~') }), 0) }) };
    Font font = Substituting(substitutions.empty() ? nothing : substitutions);
    font.gpos = Layout("arab", { { "kern", used } }, lookups);
    return font;
}

// Cases -------------------------------------------------------------------------------------------------------------------

void JoiningCases(const Visit& check) {
    const Font font = Formed();
    check("a dual-joining letter alone, two, three, four", font, Text{ kBeh }, "2140@0", Way{});
    check("two", font, Text{ kBeh, kBeh }, "2440@1 3040@0", Way{});
    check("four", font, Text{ kBeh, kBeh, kBeh, kBeh }, "2440@3 2740@2 2740@1 3040@0", Way{});
    check("right-joining letters", font, Text{ kBeh, kAlef, kBeh, kReh, kAlef }, "2139@4 2449@3 3040@2 2439@1 3040@0",
        Way{});
    check("a letter that does not join", font, Text{ kBeh, kHamza, kBeh, kBeh }, "2440@3 3040@2 133@1 2140@0", Way{});
    check("tatweel", font, Text{ kBeh, kTatweel, kAlef, kTatweel, kBeh }, "2440@4 3064@3 2439@2 2764@1 3040@0", Way{});
    check("left-joining letters", font, Text{ kBeh, 0x10ED9, kBeh, 0x10ED9 }, "775@3 2440@2 775@1 2140@0", Way{});
    check("marks do not part letters", font, Text{ kBeh, kFatha, kShadda, kBeh, kKasra, kAlef, kFatha },
        "178@5=0 2439@5 180@3=0 2740@3 178@0=0 181@0=0 3040@0", Way{});
    check("marks the font lacks do not either", font, Text{ kBeh, 0x8D4, kBeh }, "2440@2 0@0=0 3040@0", Way{});
    check("ZWNJ parts them", font, Text{ kBeh, kZwnj, kBeh }, "2140@2 2140@0", Way{});
    check("ZWJ joins a letter to nothing", font, Text{ kHeh, kZwj }, "3071@0", Way{});
    check("ZWJ before a letter", font, Text{ kZwj, kHeh }, "2471@0", Way{});
    check("a direction mark is passed over", font, Text{ kBeh, kLrm, kBeh }, "2440@2 3040@0", Way{});
    check("the characters beside the text join", font, Text{ kBeh }, "2740@0", Way{ true, kBeh, kBeh });
    check("alef before joins to nothing after it", font, Text{ kBeh, kAlef }, "2439@1 3040@0", Way{ true, kAlef, kBeh });
    check("a mark beside the text says nothing", font, Text{ kBeh }, "2140@0", Way{ true, kFatha, kFatha });
    check("a space beside the text", font, Text{ kBeh }, "2140@0", Way{ true, ' ', ' ' });

    // Syriac: alaph (0710) has forms of its own at the end of a word, after a letter that does not join to it, after dalath.
    Font syriac;
    const std::vector<Feature> features = { { "isol", { 0 } }, { "fina", { 1 } }, { "fin2", { 2 } }, { "fin3", { 3 } },
        { "medi", { 4 } },
        { "med2", { 5 } }, { "init", { 6 } }, { "rlig", { 8 } }, { "calt", { 7 } } };
    std::vector<Bytes> lookups;
    for (int by = 1000; by < 1700; by += 100) {
        lookups.push_back(Lookup(1, 0, { Shift(Ranges({ { G(0x700), G(0x74F), 0 } }), by) }));
    }
    // In one stage for this script: the lookup of 'calt' comes first in the list and leaves nothing for that of 'rlig'.
    lookups.push_back(Lookup(1, 0, { Swap({ 1000 + G(0x712) }, { 3500 }) }));
    lookups.push_back(Lookup(1, 0, { Swap({ 1000 + G(0x712), 3500 }, { 3600, 3700 }) }));
    syriac.gsub = Layout("syrc", features, lookups);
    check("alaph after beth", syriac, Text{ 0x712, 0x710 }, "1636@1 2138@0", Way{});
    check("alaph within a word", syriac, Text{ 0x712, 0x710, 0x712 }, "3700@2 2036@1 2138@0", Way{});
    check("alaph after a letter that does not join", syriac, Text{ 0x717, 0x710 }, "1736@1 1543@0", Way{});
    check("alaph after dalath", syriac, Text{ 0x715, 0x710 }, "1836@1 1541@0", Way{});
    check("alaph after rish", syriac, Text{ 0x72A, 0x710 }, "1836@1 1562@0", Way{});
    check("alaph after dotless dalath and Persian dhalath", syriac, Text{ 0x716, 0x710, ' ', 0x72F, 0x710 },
        "1836@4 1567@3 1@2 1836@1 1542@0", Way{});
    check("alaph after dalath within a word", syriac, Text{ 0x715, 0x710, 0x712 }, "3700@2 1536@1 1541@0", Way{});
    check("alaph after alaph", syriac, Text{ 0x710, 0x710, 0x710 }, "1736@2 1536@1 1536@0", Way{});
    check("alaph before a space", syriac, Text{ 0x712, 0x710, ' ', 0x712 }, "3700@3 1@2 1636@1 2138@0", Way{});
    check("alaph after a space", syriac, Text{ 0x712, ' ', 0x710 }, "1536@2 1@1 3700@0", Way{});
    check("alaph at the end, a letter beside the text", syriac, Text{ 0x712, 0x710 }, "2036@1 2138@0",
        Way{ true, 0, 0x712 });
    check("alaph first, a letter beside the text", syriac, Text{ 0x710 }, "1736@0", Way{ true, 0x717, 0 });

    Font nko;
    lookups.clear();
    for (int by = 1000; by < 1400; by += 100) {
        lookups.push_back(Lookup(1, 0, { Shift(Ranges({ { G(0x7C0), G(0x7FF), 0 } }), by) }));
    }
    nko.gsub = Layout("nko ", FormFeatures(), lookups);
    check("N'Ko joins", nko, Text{ 0x7CA, 0x7CB, 0x7CC }, "1712@2 1811@1 1910@0", Way{});
    nko.gsub = Layout("DFLT", FormFeatures(), lookups);
    check("only a font that knows N'Ko joins it", nko, Text{ 0x7CA, 0x7CB, 0x7CC }, "612@2 611@1 610@0", Way{});
}

void MarkCases(const Visit& check) {
    Font font;
    font.gdef = Gdef(ArabicClasses());
    check("shadda goes before the vowel typed first", font, Text{ kBeh, kKasra, kShadda }, "180@0=0 181@0=0 140@0", Way{});
    check("shadda typed first stays", font, Text{ kBeh, kShadda, kKasra }, "180@0=0 181@0=0 140@0", Way{});
    check("tanwin, vowels, sukun, alef above", font, Text{ kBeh, 0x670, kSukun, kKasra, kDamma, kFatha, 0x64D, kDammatan,
        kFathatan, kShadda }, "212@0=0 182@0=0 180@0=0 179@0=0 178@0=0 177@0=0 176@0=0 175@0=0 181@0=0 140@0", Way{});
    check("marks of one class keep their order", font, Text{ kBeh, 0x6D7, 0x6D6, 0x6D7 }, "315@0=0 314@0=0 315@0=0 140@0",
        Way{});
    check("hamza above is the letter's: before shadda", font, Text{ kSeen, kFatha, kShadda, kHamzaAbove },
        "178@0=0 181@0=0 184@0=0 151@0", Way{});
    check("hamza below before hamza above", font, Text{ kSeen, kHamzaAbove, kFatha, kHamzaBelow },
        "178@0=0 184@0=0 185@0=0 151@0", Way{});
    check("a modifier after another sign above is not first", font, Text{ kBeh, kFatha, 0x6D6, kHamzaAbove },
        "184@0=0 314@0=0 178@0=0 140@0", Way{});
    check("only the first modifiers move", font, Text{ kBeh, kFatha, kHamzaAbove, 0x6DC, 0x6D6, 0x658 },
        "188@0=0 314@0=0 178@0=0 320@0=0 184@0=0 140@0", Way{});
    Text many = { kBeh };
    for (int index = 0; index < 32; index++) many.push_back(index % 2 == 0 ? kKasra : kShadda);
    check("32 marks are sorted", font, many,
        "180@0=0 180@0=0 180@0=0 180@0=0 180@0=0 180@0=0 180@0=0 180@0=0 180@0=0 180@0=0 180@0=0 180@0=0 180@0=0 180@0=0 180@0=0 180@0=0 181@0=0 181@0=0 181@0=0 181@0=0 181@0=0 181@0=0 181@0=0 181@0=0 181@0=0 181@0=0 181@0=0 181@0=0 181@0=0 181@0=0 181@0=0 181@0=0 140@0", Way{});
    many.push_back(kShadda);
    check("33 are left as they are", font, many,
        "181@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 181@0=0 180@0=0 140@0", Way{});
    check("a grapheme joiner keeps marks apart", font, Text{ kBeh, kKasra, kCgj, kShadda }, "181@0=0 180@0=0 140@0", Way{});

    check("composed where the font has it", font, Text{ kAlef, kMaddaAbove }, "134@0", Way{});
    check("under a vowel", font, Text{ kAlef, kFatha, kHamzaAbove, kBeh }, "140@3 178@0=0 135@0", Way{});
    check("over a mark nearer to it", font, Text{ kAlef, kFatha, kMaddaAbove }, "178@0=0 134@0", Way{});
    check("not over a mark as near to the letter", font, Text{ kAlef, 0x6D6, kMaddaAbove }, "183@0=0 314@0=0 139@0", Way{});
    check("not with what is no letter's", font, Text{ kAlef, kZwnj, kMaddaAbove }, "183@0=0 139@0", Way{});
    check("a composed letter with marks", font, Text{ 0x623, kFatha }, "178@0=0 135@0", Way{});
    check("a composed letter and one more hamza", font, Text{ 0x623, kHamzaAbove }, "184@0=0 135@0", Way{});
    font.missing = { 0x622, 0x623 };
    check("taken apart where the font lacks it", font, Text{ 0x622, kBeh, 0x623, kFatha },
        "178@2=0 184@2=0 139@2 140@1 183@0=0 139@0", Way{});
    check("not composed where the font lacks it", font, Text{ kAlef, kMaddaAbove }, "183@0=0 139@0", Way{});
    font.missing = { 0x622, kMaddaAbove };
    check("a part is missing too: the character has no glyph", font, Text{ 0x622, kBeh }, "140@1 0@0", Way{});

    Font spaces;
    check("a no-break space the font lacks is a space", spaces, Text{ kBeh, 0xA0, kBeh }, "140@2 1@1 140@0", Way{});
    check("a no-break hyphen a hyphen", spaces, Text{ kBeh, 0x2011, kBeh }, "140@2 676@1 140@0", Way{});

    Font hebrew;
    hebrew.gdef = Gdef(Ranges({ { G(0x591), G(0x5C7), 3 }, { G(0x5D0), G(0x5EA), 1 } }));
    hebrew.gpos = Layout("hebr", { { "mark", { 0 } } }, { MarkLookup(4, 0, { { G(0x5B0), 0, 10, 20 } }, { G(0x5D0) }, 1,
        { { Anchor(300, 400) } }) });
    check("points from the inside out: shin dot, dagesh, rafe, holam, sheva", hebrew,
        Text{ 0x5E9, 0x5B0, 0x5B9, 0x5BF, 0x5BC, 0x5C2, 0x5C1 }, "432@0=0 441@0=0 447@0=0 444@0=0 450@0=0 449@0=0 489@0",
        Way{});
    check("the vowels in order, meteg last", hebrew,
        Text{ 0x5D1, 0x5BD, 0x5BB, 0x5B8, 0x5B7, 0x5B6, 0x5B5, 0x5B4, 0x5B3, 0x5B2, 0x5B1 },
        "445@0=0 443@0=0 436@0=0 440@0=0 439@0=0 438@0=0 437@0=0 435@0=0 434@0=0 433@0=0 465@0", Way{});
    check("varika, a sign above, a sign below", hebrew, Text{ 0x5D1, 0x591, 0x592, 0xFB1E, 0x5B0 },
        "402@0=0 401@0=0 691@0 432@0=0 465@0", Way{});
    check("Yerushalaim: meteg goes before hiriq", hebrew, Text{ 0x5DC, 0x5B8, 0x5B4, 0x5BD },
        "436@0=0 445@0=0 440@0=0 476@0", Way{});
    check("a sign below before sheva after patah", hebrew, Text{ 0x5DC, 0x5B7, 0x5B0, 0x591 },
        "432@0=0 401@0=0 439@0=0 476@0", Way{});
    check("not after other vowels", hebrew, Text{ 0x5DC, 0x5B6, 0x5B4, 0x5BD }, "445@0=0 436@0=0 438@0=0 476@0", Way{});
    check("Hebrew stays apart where the font places points", hebrew, Text{ 0x5E9, 0x5C1, 0x5BC, 0x5D9, 0x5B4 },
        "436@3=0 473@3 444@0=0 449@0=0 489@0", Way{});
    check("also what was typed composed", hebrew, Text{ 0xFB2C, 0x5B0 }, "432@0=0 444@0=0 449@0=0 489@0", Way{});
    check("but not what has no marks", hebrew, Text{ 0xFB2C, 0x5D1 }, "465@1 705@0", Way{});
    check("Arabic's modifiers do not go first in Hebrew", hebrew, Text{ 0x5D1, 0x591, kHamzaAbove }, "184@0 401@0=0 465@0",
        Way{});
    hebrew.missing = { 0xFB2C, 0xFB2A };
    check("two steps apart", hebrew, Text{ 0xFB2C }, "449@0=0 734@0", Way{});
    check("GPOS places the point", hebrew, Text{ 0x5D0, 0x5B0 }, "432@0=0+290,380 464@0", Way{});

    // Without a script of its own in GPOS, Hebrew is composed and placed by boxes.
    hebrew.missing.clear();
    hebrew.gpos = Layout("DFLT", { { "mark", { 0 } } }, { MarkLookup(4, 0, { { G(0x5B0), 0, 10, 20 } }, { G(0x5D0) }, 1,
        { { Anchor(300, 400) } }) });
    check("Hebrew composed", hebrew, Text{ 0x5E9, 0x5BC, 0x5C1, 0x5D9, 0x5B4, 0x5D0, 0x5B7, 0x5D5, 0x5B9, 0x5D1, 0x5BF },
        "737@9 736@7 707@5 690@3 705@0", Way{});
    check("Hebrew not placed", hebrew, Text{ 0x5D0, 0x5B0 }, "432@0=0 464@0", Way{});
    hebrew.boxes = true;
    check("points by their boxes: below, beside, within, above", hebrew,
        Text{ 0x5D7, 0x5B0, 0x5D7, 0x5BC, 0x5D7, 0x5C1, 0x5D7, 0x5C2, 0x5D7, 0x5BF, 0x5D7, 0x5B9, 0x5D7, 0xFB1E },
        "691@12=0+83,133 471@12 441@10=0+10,433 471@10 447@8=0+103,11 471@8 450@6=0+20,313 471@6 449@4=0+126,373 471@4 444@2=0+128,0 471@2 432@0=0+163,-493 471@0", Way{});
    check("cedilla, horn, comma beside: no gap, right", hebrew, Text{ 0x5D7, 0x327, 0x5D7, 0x31B, 0x5D7, 0x315 },
        "1821@4=0+246,373 471@4 1827@2=0+386,371 471@2 1839@0=0+158,-581 471@0", Way{});
    check("a point below stays where it is rather than go up", hebrew, Text{ 0x5D4, 0x5C7, 0x5B0 },
        "432@0=0+160,-613 455@0=0+165,0 468@0", Way{});
    check("two below one another, one above", hebrew, Text{ 0x5D7, 0x5B7, 0x5BD, 0x5B9, 0x592 },
        "402@0=0+118,253 445@0=0+153,-1096 439@0=0+38,-843 441@0=0+10,433 471@0", Way{});
    check("signs by their class", hebrew, Text{ 0x5D7, 0x59A, 0x5D7, 0x5AE, 0x5D7, 0x591, 0x5D7, 0x592 },
        "402@6=0+118,253 471@6 401@4=0+143,-713 471@4 430@2=0+20,253 471@2 410@0=0+346,-633 471@0", Way{});

    Font arabic;
    arabic.gdef = Gdef(ArabicClasses());
    arabic.boxes = true;
    check("vowels by their boxes", arabic, Text{ kBeh, kFathatan, kBeh, kDammatan, kBeh, 0x64D, kBeh, kFatha, kBeh, kDamma,
        kBeh, kKasra }, "180@10=0+128,-1013 140@10 179@8=0+103,423 140@8 178@6=0+128,483 140@6 177@4=0+153,-683 140@4 176@2=0+178,603 140@2 175@0=0+38,663 140@0", Way{});
    check("shadda under a vowel, sukun, alef above, signs", arabic,
        Text{ kBeh, kShadda, kDamma, kBeh, kSukun, kBeh, 0x670, kBeh, kMaddaAbove, 0x65C },
        "183@7=0+53,603 192@7=0+93,-843 140@7 212@5=0+123,543 140@5 182@3=0+78,663 140@3 179@0=0+103,1186 181@0=0+103,303 140@0", Way{});
    check("a mark above goes down by half the way", arabic, Text{ 0x6AD, kShadda, kFatha },
        "178@0=0+164,844 181@0=0+139,-99 273@0", Way{});
    check("from the left", arabic, Text{ '1', kFatha, kKasra, '2' }, "18@0 178@0=0+-333,82 180@0=0+-333,-813 19@3",
        Way{ false, 0, 0 });
    check("a mark without a letter, one over a space", arabic, Text{ kFatha, ' ', kFatha }, "178@1=0+86,82 1@1 178@0=0",
        Way{});
    check("joiners between a letter and its marks", arabic, Text{ kBeh, kZwj, kFatha, kZwnj, kShadda },
        "181@0=0+103,916 178@0=0+128,483 140@0", Way{});
    arabic.gsub = Layout("arab", { { "liga", { 0 } } }, { Lookup(4, 8,
        { Ligature({ G(kLam), G(kMeem), G(kHeh) }, 3300) }) });
    check("on the parts of a ligature", arabic, Text{ kLam, kFatha, kMeem, kKasra, kFatha, kHeh, kFatha, kShadda },
        "178@0=0+-48,1476 181@0=0+-73,533 180@0=0+86,-833 178@0=0+86,713 178@0=0+221,713 3300@0", Way{});
    arabic.gsub = Layout("arab", { { "liga", { 0, 1 } } },
        { Lookup(4, 8, { Ligature({ G(kMeem), G(kHeh) }, 3301) }), Lookup(4, 8, { Ligature({ G(kLam), 3301 }, 3300) }) });
    check("on the parts of a ligature of ligatures", arabic, Text{ kLam, kFatha, kMeem, kKasra, kHeh, kFatha },
        "178@0=0+-48,713 180@0=0+86,-833 178@0=0+221,713 3300@0", Way{});
    arabic.gsub = Layout("arab", { { "liga", { 0 } } }, { Lookup(4, 0, { Ligature({ G(kFatha), G(kLam) }, 3300) }) });
    check("on a ligature that began with a mark", arabic, Text{ kFatha, kLam, kKasra }, "180@0=0+-14,-833 3300@0", Way{});
    arabic.gsub = Layout("arab", { { "liga", { 0 } } }, { Lookup(4, 8,
        { Ligature({ G(kLam), G(kMeem), G(kHeh) }, 3300) }) });
    arabic.gdef.clear();
    check("in a font without classes", arabic, Text{ kLam, kFatha, kMeem, kHeh, kFatha, kBeh, kFatha },
        "178@5=0+128,483 140@5 178@0=0+-48,713 178@0=0+221,713 3300@0", Way{});
    arabic.boxes = false;
    check("no boxes: marks have no width", arabic, Text{ kBeh, kFatha }, "178@0=0 140@0", Way{});
    check("from the left they stand over the glyph before", arabic, Text{ '1', kFatha }, "18@0 178@0=0+-562,0",
        Way{ false, 0, 0 });
}

void PresentationCases(const Visit& check) {
    Font font;
    font.presentation = true;
    check("forms of dual-joining letters", font, Text{ kBeh, ' ', kBeh, kSeen, kBeh }, "1632@4 1668@3 1633@2 1@1 1631@0",
        Way{});
    check("Persian letters, alef maksura", font, Text{ 0x6A9, 0x6CC, 0x67E, ' ', 0x649, 0x649, 0x649, ' ', 0x698 },
        "958@8 1@7 1728@6 1053@5 1052@4 1@3 907@2 1075@1 964@0", Way{});
    check("letters without all forms", font, Text{ kBeh, kAlef, kHamza, 0x6BA, 0x6BA }, "979@4 286@3 133@2 1630@1 1633@0",
        Way{});
    check("lam-alef, isolated and final", font, Text{ kLam, kAlef, kBeh, kLam, 0x622 }, "1734@3 1633@2 1739@0", Way{});
    check("over a vowel, and its vowel after it", font, Text{ kLam, kFatha, kAlef, kKasra }, "180@0=0 178@0=0 1739@0",
        Way{});
    check("shadda and a vowel", font, Text{ kBeh, kFatha, kShadda, kBeh, kShadda, kKasra },
        "1174@3=0 1632@3 1172@0=0 1633@0", Way{});
    check("not of two parts of a ligature", font, Text{ kLam, kShadda, kAlef, kFatha }, "178@0=0 181@0=0 1739@0", Way{});
    check("ZWJ makes a form, ZWNJ parts lam and alef", font, Text{ kLam, kZwj, ' ', kLam, kZwnj, kAlef },
        "1629@5 1709@3 1@2 1711@0", Way{});
    font.missing = { 0xFEFB, 0xFE91 };
    check("what the font lacks stays", font, Text{ kLam, kAlef, kBeh, kBeh }, "1632@3 140@2 1630@1 1711@0", Way{});
    font.missing.clear();
    // Letters a lookup has replaced already have no form.
    font.gsub = Layout("arab", { { "ccmp", { 0 } }, { "rlig", { 1 } } },
        { Lookup(1, 0, { Shift(Coverage({ G(kBeh) }), 2000) }),
        Lookup(1, 0, { Shift(Coverage({ G(kSeen) }), 2000) }) });
    check("beside other features of the font", font, Text{ kBeh, kLam, kAlef, kSeen, kSeen }, "2151@4 2151@3 1740@1 2140@0",
        Way{});
    font.gsub = Layout("arab", { { "init", { 0 } } }, { Lookup(1, 0, { Shift(Coverage({ G(kBeh) }), 2000) }) });
    check("a font with a form of its own has none of Unicode's", font, Text{ kBeh, kLam, kAlef }, "139@2 168@1 2140@0",
        Way{});
}

void SubstitutionCases(const Visit& check) {
    const int beh = G(kBeh), alef = G(kAlef), lam = G(kLam), meem = G(kMeem), heh = G(kHeh);
    const int fatha = G(kFatha), kasra = G(kKasra), shadda = G(kShadda), sukun = G(kSukun);
    const Text word = { kBeh, kLam, kMeem, kHeh, kLam };

    check("a shift, round the end", Substituting({ Lookup(1, 0, { Shift(Coverage({ lam }), 65000) }) }), word,
        "0@4 171@3 169@2 0@1 140@0", Way{});
    check("one for one", Substituting({ Lookup(1, 0, { Swap({ beh, lam }, { 2001, 2002 }) }) }), word,
        "2002@4 171@3 169@2 2002@1 2001@0", Way{});
    check("a glyph past the font's last has none", Substituting({ Lookup(1, 0, { Swap({ lam }, { 5000 }) }) }), word,
        "0@4 171@3 169@2 0@1 140@0", Way{});
    check("one for three", Substituting({ Lookup(2, 0, { Expand(lam, { 2001, 2002, 2003 }) }) }), word,
        "2003@4 2002@4 2001@4 171@3 169@2 2003@1 2002@1 2001@1 140@0", Way{});
    check("one for one by a sequence", Substituting({ Lookup(2, 0, { Expand(lam, { 2001 }) }) }), word,
        "2001@4 171@3 169@2 2001@1 140@0", Way{});
    check("one for none", Substituting({ Lookup(2, 0, { Expand(lam, {}) }) }), word, "171@3 169@2 140@0", Way{});
    check("the first one for none", Substituting({ Lookup(2, 0, { Expand(beh, {}) }) }), word, "168@4 171@3 169@2 168@0",
        Way{});
    check("two for one", Substituting({ Lookup(4, 0, { Ligature({ lam, meem }, 3300) }) }), word,
        "168@4 171@3 3300@1 140@0", Way{});
    check("one for one by a ligature", Substituting({ Lookup(4, 0, { Ligature({ lam }, 3300) }) }), word,
        "3300@4 171@3 169@2 3300@1 140@0", Way{});
    check("the first ligature of a set that matches", Substituting({ Lookup(4, 0, { Pack({ 1, Coverage({ lam }), 1,
        Pack({ 3, Pack({ 3301, 3, meem, lam }), Pack({ 3302, 3, meem, heh }), Pack({ 3303, 2, meem }) }) }) }) }), word,
        "168@4 3302@1 140@0", Way{});
    check("the first subtable that applies", Substituting({ Lookup(1, 0,
        { Swap({ beh }, { 2001 }), Swap({ beh, lam }, { 2002, 2003 }) }) }), word, "2003@4 171@3 169@2 2003@1 2001@0",
        Way{});
    check("behind an extension", Substituting({ Lookup(7, 0,
        { Extension(4, Ligature({ lam, meem }, 3300)), Extension(4, Ligature({ beh }, 2001)) }) }), word,
        "168@4 171@3 3300@1 2001@0", Way{});
    check("lookups in the order of their list", Substituting({ Lookup(1, 0, { Swap({ beh }, { 2001 }) }),
        Lookup(1, 0, { Swap({ 2001 }, { 2002 }) }) }, { 1, 0 }), word, "168@4 171@3 169@2 168@1 2002@0", Way{});

    // Flags
    const Text marked = { kLam, kFatha, kMeem, kKasra, kHeh, kFatha };
    const Bytes both = Ligature({ lam, meem }, 3300);
    check("a mark is in the way", Substituting({ Lookup(4, 0, { both }) }), marked,
        "178@4=0 171@4 180@2=0 169@2 178@0=0 168@0", Way{});
    check("marks passed over", Substituting({ Lookup(4, 8, { both }) }), marked, "178@4=0 171@4 180@0=0 178@0=0 3300@0",
        Way{});
    check("marks outside a filtering set passed over", Substituting({ Lookup(4, 0x10, { both }, 1) }), marked,
        "178@4=0 171@4 180@0=0 178@0=0 3300@0", Way{});
    check("marks in it are not", Substituting({ Lookup(4, 0x10, { both }, 0) }), marked,
        "178@4=0 171@4 180@2=0 169@2 178@0=0 168@0", Way{});
    check("a set the font lacks filters nothing", Substituting({ Lookup(4, 0x10, { both }, 7) }), marked,
        "178@4=0 171@4 180@2=0 169@2 178@0=0 168@0", Way{});
    check("marks of another attachment class passed over", Substituting({ Lookup(4, 0x200, { both }) }), marked,
        "178@4=0 171@4 180@0=0 178@0=0 3300@0", Way{});
    check("those of the class are not", Substituting({ Lookup(4, 0x100, { both }) }), marked,
        "178@4=0 171@4 180@2=0 169@2 178@0=0 168@0", Way{});
    check("bases passed over", Substituting({ Lookup(4, 2, { Ligature({ fatha, kasra }, 3400) }) }), marked,
        "178@4=0 171@4 169@0 3400@0=0 168@0", Way{});
    check("a lookup does not start at what it passes over",
        Substituting({ Lookup(1, 8, { Swap({ lam, fatha }, { 2001, 2002 }) }) }), marked,
        "178@4=0 171@4 180@2=0 169@2 178@0=0 2001@0", Way{});
    check("ligatures passed over", Substituting({ Lookup(4, 0, { both }), Lookup(4, 4, { Ligature({ beh, heh }, 3301) }) },
        { 0, 1 }),
        Text{ kBeh, kLam, kMeem, kHeh }, "3300@0 3301@0", Way{});

    // What shows nothing
    check("a ZWJ is in a ligature's way", Substituting({ Lookup(4, 0, { both }) }), Text{ kLam, kZwj, kMeem },
        "169@2 168@0", Way{});
    check("a ZWNJ too", Substituting({ Lookup(4, 0, { both }) }), Text{ kLam, kZwnj, kMeem }, "169@2 168@0", Way{});
    check("a direction mark is not", Substituting({ Lookup(4, 0, { both }) }), Text{ kLam, kLrm, kMeem }, "3300@0", Way{});
    check("a ZWNJ the ligature asks for", Substituting({ Lookup(4, 0, { Ligature({ lam, G(kZwnj), meem }, 3300) }) }),
        Text{ kLam, kZwnj, kMeem }, "3300@0", Way{});
    check("a ZWNJ with a glyph of its own shows", Substituting({ Lookup(1, 0, { Swap({ G(kZwnj) }, { 2001 }) }) }),
        Text{ kLam, kZwnj, kMeem }, "169@2 2001@0 168@0", Way{});
    check("a grapheme joiner that parts marks parts ligatures",
        Substituting({ Lookup(4, 0, { Ligature({ kasra, shadda }, 3400) }) }), Text{ kBeh, kKasra, kCgj, kShadda },
        "181@0=0 180@0=0 140@0", Way{});
    check("one that does not is passed over", Substituting({ Lookup(4, 0, { Ligature({ shadda, kasra }, 3400) }) }),
        Text{ kBeh, kShadda, kCgj, kKasra }, "3400@0=0 140@0", Way{});
    const Bytes beside = Lookup(6, 0, { ChainCovers({ Coverage({ lam }) }, { Coverage({ meem }) }, {}, { 0, 1 }) });
    const Bytes other = Lookup(1, 0, { Shift(Ranges({ { G(0x600), G(0x6FF), 0 } }), 2000) });
    check("contexts pass over joiners beside the input", Substituting({ beside, other }),
        Text{ kLam, kZwj, kMeem, kLam, kZwnj, kMeem }, "2169@5 168@3 2169@2 168@0", Way{});
    check("those of 'mark' do not", Substituting({ beside, other }, { 0 }, "mark"),
        Text{ kLam, kZwj, kMeem, kLam, kZwnj, kMeem }, "169@5 168@3 2169@2 168@0", Way{});
    check("'curs' passes over a ZWJ in the input", Substituting({ Lookup(4, 0, { both }) }, { 0 }, "curs"),
        Text{ kLam, kZwj, kMeem, kLam, kZwnj, kMeem }, "169@5 168@3 3300@0", Way{});

    // Parts of ligatures and of glyphs
    const auto ligated = [&](std::vector<Bytes> more, std::vector<int> used) {
        more.insert(more.begin(), Lookup(4, 8, { Ligature({ lam, meem }, 3300) }));
        return Substituting(more, used);
    };
    check("marks of two parts do not go together", ligated({ Lookup(4, 0, { Ligature({ fatha, kasra }, 3400) }) },
        { 0, 1 }), Text{ kLam, kFatha, kMeem, kKasra }, "180@0=0 178@0=0 3300@0", Way{});
    check("those of one part do", ligated({ Lookup(4, 0, { Ligature({ shadda, kasra }, 3400) }) }, { 0, 1 }),
        Text{ kLam, kShadda, kKasra, kMeem }, "3400@0=0 3300@0", Way{});
    check("those of two do when the ligature is passed over",
        ligated({ Lookup(4, 4, { Ligature({ fatha, kasra }, 3400) }) }, { 0, 1 }), Text{ kLam, kFatha, kMeem, kKasra },
        "3400@0=0 3300@0", Way{});
    check("a letter's mark and a part's do not", ligated({ Lookup(4, 6, { Ligature({ fatha, kasra }, 3400) }) }, { 0, 1 }),
        Text{ kBeh, kFatha, kLam, kKasra, kMeem }, "180@2=0 3300@2 178@0=0 140@0", Way{});
    check("those of the same part of two ligatures do not",
        ligated({ Lookup(4, 4, { Ligature({ kasra, fatha }, 3400) }) }, { 0, 1 }),
        Text{ kLam, kKasra, kMeem, kLam, kFatha, kMeem }, "3300@0 3400@0=0 3300@0", Way{});
    check("a part's mark and one of another letter do not",
        ligated({ Lookup(4, 2, { Ligature({ kasra, fatha }, 3400) }) }, { 0, 1 }),
        Text{ kLam, kMeem, kKasra, kHeh, kFatha, kLam, kKasra, kMeem, kFatha },
        "178@5=0 180@5=0 3300@5 171@0 3400@0=0 3300@0", Way{});

    // Contexts
    const Bytes one = Lookup(1, 0, { Shift(Ranges({ { G(0x600), G(0x6FF), 0 } }), 2000) });
    const Bytes two = Lookup(1, 0, { Shift(Ranges({ { G(0x600), G(0x6FF), 0 } }), 2300) });
    const Bytes classes = Ranges({ { lam, lam, 1 }, { meem, meem, 2 }, { heh, heh, 3 } });
    check("a context of glyphs", Substituting({ Lookup(5, 0, { Pack({ 1, Coverage({ lam }), 1,
        Pack({ 2, Rule({ heh }, { 0, 1 }), Rule({ meem, heh }, { 0, 1, 2, 2 }) }) }) }), one, two }), word,
        "168@4 2471@3 169@2 2168@1 140@0", Way{});
    check("a context of classes", Substituting({ Lookup(5, 0, { Pack({ 2, Coverage({ lam }), classes, 2, Bytes(),
        Pack({ 2, Rule({ 3 }, { 0, 1 }), Rule({ 2, 3 }, { 1, 1, 2, 2 }) }) }) }), one, two }), word,
        "168@4 2471@3 2169@2 168@1 140@0", Way{});
    check("a context of coverages", Substituting({ Lookup(5, 0,
        { Covers({ Coverage({ lam, beh }), Coverage({ lam, meem }) }, { 0, 1, 1, 2 }) }), one, two }), word,
        "168@4 171@3 169@2 2468@1 2140@0", Way{});
    check("a chain of glyphs, from the input outwards", Substituting({ Lookup(6, 0, { Pack({ 1, Coverage({ meem }), 1,
        Pack({ 2, ChainRule({ beh, lam }, {}, { heh }, { 0, 1 }),
        ChainRule({ lam, beh }, { heh }, { lam }, { 0, 1, 1, 2 }) }) }) }), one, two }), word,
        "168@4 2471@3 2169@2 168@1 140@0", Way{});
    check("a chain of classes", Substituting({ Lookup(6, 0,
        { Pack({ 2, Coverage({ meem }), Ranges({ { lam, lam, 5 }, { beh, beh, 6 } }), classes,
        Ranges({ { heh, heh, 7 } }), 3, Bytes(), Bytes(),
        Pack({ 2, ChainRule({ 5, 5 }, {}, { 7 }, { 0, 2 }), ChainRule({ 5, 6 }, {}, { 7 }, { 0, 1 }) }) }) }), one, two }),
        word, "168@4 171@3 169@2 168@1 140@0", Way{});
    check("classes from the first glyph on", Substituting({ Lookup(5, 0,
        { Pack({ 2, Coverage({ lam }), Classes(lam, { 1, 2, 0, 3 }), 2, Bytes(),
        Pack({ 1, Rule({ 2 }, { 1, 1 }) }) }) }), one }), word, "168@4 171@3 2169@2 168@1 140@0", Way{});
    check("a chain of coverages", Substituting({ Lookup(6, 0,
        { ChainCovers({ Coverage({ lam }), Coverage({ beh }) }, { Coverage({ meem }), Coverage({ heh }) },
        { Coverage({ lam }) }, { 1, 1, 0, 2 }) }), one, two }), word, "168@4 2171@3 2469@2 168@1 140@0", Way{});
    check("one that does not match before", Substituting({ Lookup(6, 0,
        { ChainCovers({ Coverage({ lam }), Coverage({ meem }) }, { Coverage({ meem }) }, {}, { 0, 1 }) }), one }), word,
        "168@4 171@3 169@2 168@1 140@0", Way{});
    check("one that does not match after", Substituting({ Lookup(6, 0,
        { ChainCovers({}, { Coverage({ meem }) }, { Coverage({ heh }), Coverage({ heh }) }, { 0, 1 }) }), one }), word,
        "168@4 171@3 169@2 168@1 140@0", Way{});
    check("a context without lookups shields its glyphs",
        Substituting({ Lookup(6, 0, { ChainCovers({}, { Coverage({ lam }) }, { Coverage({ meem }) }, {}),
        ChainCovers({}, { Coverage({ lam, beh }) }, {}, { 0, 1 }) }), one }), word, "2168@4 171@3 169@2 168@1 2140@0",
        Way{});
    check("a context goes on after its input", Substituting({ Lookup(5, 0,
        { Covers({ Coverage({ beh }), Coverage({ beh }) }, { 0, 1 }) }), one }), Text{ kBeh, kBeh, kBeh, kBeh, kBeh },
        "140@4 140@3 2140@2 140@1 2140@0", Way{});
    check("marks passed over within it", Substituting({ Lookup(5, 8,
        { Covers({ Coverage({ lam }), Coverage({ meem }), Coverage({ heh }) }, { 1, 1, 2, 2 }) }), one, two }), marked,
        "178@4=0 2471@4 180@2=0 2169@2 178@0=0 168@0", Way{});
    check("a nested lookup that grows moves the places after it",
        Substituting({ Lookup(5, 0, { Covers({ Coverage({ lam }), Coverage({ meem }), Coverage({ heh }) },
        { 0, 1, 1, 2, 3, 3, 4, 3 }) }),
        Lookup(2, 0, { Expand(lam, { 2001, 2002, 2003 }) }), Lookup(1, 0, { Swap({ 2002 }, { 2005 }) }), two }), word,
        "168@4 2471@3 2469@2 2003@1 2005@1 2001@1 140@0", Way{});
    check("one that shrinks takes them away", Substituting({ Lookup(5, 0,
        { Covers({ Coverage({ lam }), Coverage({ meem }), Coverage({ heh }), Coverage({ lam }) }, { 0, 1, 1, 2, 2, 3 }) }),
        Lookup(4, 0, { Ligature({ lam, meem }, 3300) }), two, one }), word, "2168@4 2471@3 3300@1 140@0", Way{});
    check("one that takes its own glyph away", Substituting({ Lookup(5, 0,
        { Covers({ Coverage({ lam }), Coverage({ meem }), Coverage({ heh }) }, { 2, 1, 0, 2 }) }),
        Lookup(2, 0, { Expand(heh, {}) }), two }), word, "168@4 169@2 2468@1 140@0", Way{});
    check("one that takes more than the input", Substituting({ Lookup(5, 0,
        { Covers({ Coverage({ lam }), Coverage({ meem }) }, { 0, 1, 1, 2, 0, 3 }) }),
        Lookup(4, 0, { Ligature({ lam, meem, heh, lam }, 3300) }), two, Lookup(1, 0, { Swap({ 3300 }, { 3301 }) }) }),
        Text{ kBeh, kLam, kMeem, kHeh, kLam, kBeh, kLam, kMeem }, "2469@7 168@6 140@5 3301@1 140@0", Way{});
    const Bytes step = Lookup(1, 0, { Swap({ beh, 2001 }, { 2001, 2002 }) });
    check("a context does not go back before the glyph it began at",
        Substituting({ Lookup(5, 0, { Covers({ Coverage({ lam }), Coverage({ meem }) }, { 0, 1 }),
        Covers({ Coverage({ beh, 2001 }) }, { 0, 2 }) }),
        Lookup(4, 0, { Ligature({ lam, meem, heh, lam, beh }, 3300) }), step }),
        Text{ kBeh, kBeh, kLam, kMeem, kHeh, kLam, kBeh, kBeh }, "2001@7 3300@2 2001@1 2001@0", Way{});
    check("nor to glyphs it has made", Substituting({ Lookup(5, 0, { Covers({ Coverage({ beh }) }, { 0, 1 }) }),
        Lookup(2, 0, { Expand(beh, { beh, beh, lam }) }) }), Text{ kBeh, kBeh }, "168@1 140@1 140@1 168@0 140@0 140@0",
        Way{});
    check("its own flags hold after a nested lookup's", Substituting({ Lookup(5, 0x10,
        { Covers({ Coverage({ fatha, kasra }) }, { 0, 1 }) }, 0), one }), Text{ kBeh, kFatha, kBeh, kKasra, kBeh, kFatha },
        "2178@4=0 140@4 180@2=0 140@2 2178@0=0 140@0", Way{});
    check("places past the input are nothing", Substituting({ Lookup(5, 0,
        { Covers({ Coverage({ lam }) }, { 1, 1, 0, 9, 0, 1 }) }), one }), word, "2168@4 171@3 169@2 2168@1 140@0", Way{});
    std::vector<Bytes> nested;
    for (int depth = 1; depth <= 8; depth++) {
        nested.push_back(Lookup(5, 0, { Covers({ Coverage({ lam }) }, { 0, depth }) }));
    }
    nested.push_back(one);
    check("contexts within contexts", Substituting(nested), word, "2168@4 171@3 169@2 2168@1 140@0", Way{});
    check("a nested lookup has its own flags", Substituting({ Lookup(5, 0, { Covers({ Coverage({ lam }) }, { 0, 1 }) }),
        Lookup(4, 8, { both }) }), marked, "178@4=0 171@4 180@0=0 178@0=0 3300@0", Way{});
    check("and starts where it is told, whatever they are",
        Substituting({ Lookup(5, 0, { Covers({ Coverage({ lam }), Coverage({ fatha }) }, { 1, 1 }) }),
        Lookup(1, 8, { Swap({ fatha }, { 3401 }) }) }), marked, "178@4=0 171@4 180@2=0 169@2 3401@0=0 168@0", Way{});
    std::vector<int> parts(64, beh);
    check("an input of 64", Substituting({ Lookup(4, 0, { Ligature(parts, 3300) }) }), Text(65, kBeh), "140@64 3300@0",
        Way{});
    parts.push_back(beh);
    check("none of 65", Substituting({ Lookup(4, 0, { Ligature(parts, 3300) }) }), Text(65, kBeh),
        "140@64 140@63 140@62 140@61 140@60 140@59 140@58 140@57 140@56 140@55 140@54 140@53 140@52 140@51 140@50 140@49 140@48 140@47 140@46 140@45 140@44 140@43 140@42 140@41 140@40 140@39 140@38 140@37 140@36 140@35 140@34 140@33 140@32 140@31 140@30 140@29 140@28 140@27 140@26 140@25 140@24 140@23 140@22 140@21 140@20 140@19 140@18 140@17 140@16 140@15 140@14 140@13 140@12 140@11 140@10 140@9 140@8 140@7 140@6 140@5 140@4 140@3 140@2 140@1 140@0", Way{});
    check("without classes a ligature's marks", [&] {
        Font font = Substituting({ Lookup(4, 8, { both }), Lookup(4, 4, { Ligature({ beh, heh }, 3301) }) }, { 0, 1 });
        font.gdef.clear();
        return font;
    }(), Text{ kBeh, kLam, kFatha, kMeem, kHeh }, "171@4 178@1=0 3300@1 140@0", Way{});
    check("without classes a ligature taken apart is a base", [&] {
        Font font = Substituting({ Lookup(4, 8, { both }), Lookup(2, 0, { Expand(3300, { 2001, 2002 }) }),
            Lookup(4, 2, { Ligature({ fatha, kasra }, 3400) }) }, { 0, 1, 2 });
        font.gdef.clear();
        return font;
    }(), Text{ kFatha, kLam, kMeem, kKasra }, "2002@0 2001@0 3400@0=0", Way{});
    check("without classes a letter with its mark is a base, and what a ligature of one gives", [&] {
        Font font = Substituting({ Lookup(4, 0, { Ligature({ lam, fatha }, 2001) }),
            Lookup(4, 0, { Ligature({ alef }, 2002) }), Lookup(4, 4, { Ligature({ beh, meem }, 3301) }) }, { 0, 1, 2 });
        font.gdef.clear();
        return font;
    }(), Text{ kBeh, kLam, kFatha, kMeem, ' ', kBeh, kAlef, kMeem }, "169@7 2002@6 140@5 1@4 169@3 2001@1 140@0", Way{});
    check("a letter and marks stay a base, marks a mark",
        Substituting({ Lookup(4, 0, { Ligature({ lam, fatha }, 2001), Ligature({ shadda, sukun }, 3400) }),
        Lookup(1, 8, { Swap({ 2001, 3400 }, { 2002, 3401 }) }) }, { 0, 1 }),
        Text{ kLam, kFatha, kBeh, kShadda, kSukun }, "3400@2=0 140@2 2002@0", Way{});
    check("clusters of what a ligature takes", Substituting({ Lookup(4, 8,
        { Ligature({ lam, meem }, 3300), Ligature({ 3300, heh }, 3301) }) }),
        Text{ kBeh, kFatha, kLam, kFatha, kShadda, kMeem, kKasra, kZwj, kHeh, kFatha, kReh },
        "149@10 178@8=0 171@8 180@2=0 178@2=0 181@2=0 3300@2 178@0=0 140@0", Way{});
    check("a text that begins with what shows nothing", Substituting({ one }),
        Text{ kZwj, kLrm, kBeh, kZwj, kFatha, kReh, kZwnj }, "2149@5 2178@0=0 2140@0", Way{});
    check("nothing that shows", Substituting({ one }), Text{ kZwnj, kLrm }, "", Way{});
}

void StageCases(const Visit& check) {
    const int beh = G(kBeh), lam = G(kLam);
    const auto turn = [](int from, int to) { return Lookup(1, 0, { Swap({ from }, { to }) }); };
    // Lookups that undo or go on with each other show the order of the stages.
    check("ccmp before the forms, whatever the order of the list", Formed({ { "ccmp", { 5 } }, { "rlig", { 4 } } },
        { turn(2000 + G(kSeen), 3500), turn(beh, G(kSeen)) }), Text{ kBeh }, "3500@0", Way{});
    check("isol, fina, medi, init, rlig, calt, then liga",
        Formed({ { "rlig", { 6 } }, { "calt", { 5 } }, { "liga", { 4 } } },
        { turn(3502, 3503), turn(3501, 3502), turn(2000 + beh, 3501) }), Text{ kBeh }, "3503@0", Way{});
    check("with rclt calt and liga are one stage", Formed({ { "calt", { 5 } }, { "liga", { 4 } }, { "rclt", { 6 } } },
        { turn(3501, 3502), turn(2000 + beh, 3501), turn(3501, 3503) }), Text{ kBeh }, "3503@0", Way{});
    check("clig, mset and the features for positions come last",
        Formed({ { "clig", { 4 } }, { "mset", { 5 } }, { "kern", { 6 } }, { "mark", { 7 } }, { "mkmk", { 8 } },
        { "abvm", { 9 } },
        { "blwm", { 10 } }, { "dist", { 11 } } }, { turn(2000 + beh, 3501), turn(3501, 3502), turn(3502, 3503),
        turn(3503, 3504), turn(3504, 3505), turn(3505, 3506), turn(3506, 3507), turn(3507, 3508) }),
        Text{ kBeh }, "3508@0", Way{});
    check("features that are off", Formed({ { "dlig", { 4 } }, { "ss01", { 4 } }, { "cswh", { 4 } }, { "aalt", { 4 } } },
        { turn(2000 + beh, 3501) }), Text{ kBeh }, "2140@0", Way{});
    // A context of 'init' starts at an initial letter and takes only initial ones into its input; around it any.
    Font forms;
    forms.gdef = Gdef(ArabicClasses());
    const Bytes any = Coverage({ beh, lam });
    forms.gsub = Layout("arab", { { "init", { 0 } } }, { Lookup(4, 0, { Ligature({ beh, lam }, 3300) }) });
    check("a form's lookup takes no letters of other forms", forms, Text{ kBeh, kLam }, "168@1 140@0", Way{});
    forms.gsub = Layout("arab", { { "init", { 0 } }, { "fina", { 1 } } }, { Lookup(4, 0, { Ligature({ beh, lam }, 3300) }),
        Lookup(6, 0, { ChainCovers({ any }, { any }, {}, { 0, 2 }) }), Lookup(1, 0, { Shift(any, 2000) }) });
    check("a form's input is of that form, what is beside it not", forms, Text{ kBeh, kLam, ' ', kBeh, kLam },
        "2168@4 140@3 1@2 2168@1 140@0", Way{});

    // Features by script and language
    const std::vector<Feature> features = { { "ccmp", { 0 } }, { "ccmp", { 1 } }, { "ccmp", { 2 } }, { "zzzz", { 3 } },
        { "liga", { 4 } }, { "rlig", { 3 } } };
    const std::vector<Bytes> lookups = { turn(beh, 3501), turn(beh, 3502), turn(beh, 3503), turn(beh, 3504),
        turn(3504, 3505) };
    const std::vector<ScriptSystems> scripts = { { "DFLT", { { "", { 0 } } } },
        { "arab", { { "", { 1 } }, { "ARA ", { 1, 2 }, 0 }, { "FAR ", { 2 } }, { "KUR ", { 5 }, 4 }, { "TRK ", { 1, 2 } },
        { "URD ", { 2 }, 3 } } } };
    Font font;
    font.gsub = Layout(scripts, features, lookups);
    check("no language: the script's default", font, Text{ kBeh }, "3502@0", Way{});
    font.language = TagOf("FAR ");
    check("Persian's own", font, Text{ kBeh }, "3503@0", Way{});
    font.language = TagOf("SND ");
    check("a language the font does not know: the default", font, Text{ kBeh }, "3502@0", Way{});
    font.language = TagOf("URD ");
    check("a required feature comes first", font, Text{ kBeh }, "3504@0", Way{});
    font.language = TagOf("ARA ");
    check("a required feature in the stage of its name", font, Text{ kBeh }, "3501@0", Way{});
    font.language = TagOf("TRK ");
    check("the first feature of a name counts", font, Text{ kBeh }, "3502@0", Way{});
    font.language = TagOf("KUR ");
    check("a required feature with a stage of its own", font, Text{ kBeh }, "3505@0", Way{});
    font.language = 0;
    font.gsub = Layout({ { "arab", { { "dflt", { 2 } }, { "", { 1 } } } } }, features, lookups);
    check("a language system called dflt", font, Text{ kBeh }, "3503@0", Way{});
    font.gsub = Layout({ { "DFLT", { { "", { 0 } } } }, { "dflt", { { "", { 1 } } } }, { "latn", { { "", { 2 } } } } },
        features, lookups);
    check("DFLT for a script the font lacks", font, Text{ kBeh }, "3501@0", Way{});
    font.gsub = Layout({ { "dflt", { { "", { 1 } } } }, { "latn", { { "", { 2 } } } } }, features, lookups);
    check("dflt", font, Text{ kBeh }, "3502@0", Way{});
    font.gsub = Layout({ { "cyrl", { { "", { 1 } } } }, { "latn", { { "", { 2 } } } } }, features, lookups);
    check("latn", font, Text{ kBeh }, "3503@0", Way{});
    font.gsub = Layout({ { "cyrl", { { "", { 1 } } } } }, features, lookups);
    check("none", font, Text{ kBeh }, "140@0", Way{});

    // Hebrew in one stage: lookups in the order of the list alone
    Font hebrew;
    const int bet = G(0x5D1);
    hebrew.gsub = Layout("hebr", { { "ccmp", { 2, 5 } }, { "liga", { 1 } }, { "rvrn", { 3 } }, { "mset", { 4 } },
        { "isol", { 4 } } },
        { turn(1, 1), turn(3501, 3502), turn(bet, 3503), turn(bet, 3501), turn(3502, 3504), turn(3502, 3505) });
    check("Hebrew: rvrn, then all others", hebrew, Text{ 0x5D1 }, "3505@0", Way{});
    hebrew.gsub = Layout("hebr", { { "liga", { 0 } } }, { Lookup(4, 0, { Ligature({ bet, G(0x5D2) }, 3300) }) });
    check("in Hebrew a ZWJ does not part a ligature, a ZWNJ does", hebrew, Text{ 0x5D1, kZwj, 0x5D2, 0x5D1, kZwnj, 0x5D2 },
        "466@5 465@3 3300@0", Way{});

    // Directions
    Font ways;
    ways.gsub = Layout("arab", { { "rtla", { 0 } }, { "rtlm", { 1, 4 } }, { "ltra", { 2 } }, { "ltrm", { 3 } } },
        { turn(G('1'), 3501), turn(G(0x2208), 3502), turn(G('1'), 3503), turn(G('2'), 3504),
        Lookup(1, 0, { Swap({ G('('), G('*') }, { 3505, 3506 }) }) });
    ways.missing = { 0x220B };
    check("from the right: rtla, and rtlm for what has no mirror in the font", ways,
        Text{ kBeh, '1', '2', 0x2208, '(', '*' }, "3506@5 9@4 3502@3 19@2 3501@1 140@0", Way{});
    check("from the left: ltra and ltrm", ways, Text{ '1', '2', 0x2208 }, "3503@0 3504@1 677@2", Way{ false, 0, 0 });
    check("letters set from the left join the way they are seen", Formed(),
        Text{ kBeh, kFatha, kLam, kAlef, kShadda, kFatha }, "178@0=0 2440@0 3068@2 178@3=0 181@3=0 2139@3",
        Way{ false, 0, 0 });
    check("a mark without a letter goes to the one after it", Formed(), Text{ kShadda, kBeh, kFatha, kLam },
        "178@0=0 181@0=0 2440@0 3068@3", Way{ false, 0, 0 });
    check("a ZWJ goes with the letter before it", Formed(), Text{ kBeh, kZwj, kZwnj, kLam }, "3040@0 2168@3",
        Way{ false, 0, 0 });
    check("digits are not turned round", Formed({ { "liga", { 4 } } },
        { Lookup(4, 0, { Ligature({ G(0x661), G(0x662) }, 3300) }) }), Text{ 0x661, 0x662, '.', '3' }, "3300@0 15@2 20@3",
        Way{ false, 0, 0 });
    check("digits with a tatweel are", Formed({ { "liga", { 4 } } },
        { Lookup(4, 0, { Ligature({ G(0x661), G(0x662) }, 3300) }) }), Text{ 0x661, 0x662, kTatweel }, "197@0 198@1 2164@2",
        Way{ false, 0, 0 });
    Font latin;
    latin.gsub = Layout("latn", { { "liga", { 0 } } }, { Lookup(4, 0, { Ligature({ G('f'), G('i') }, 3300) }) });
    check("Latin from the left", latin, Text{ 'f', 'i', 'x' }, "3300@0 89@2", Way{ false, 0, 0 });
    check("Latin from the right", latin, Text{ 'f', 'i', 'x', 'i', 'f' }, "3300@3 89@2 74@1 71@0", Way{});
}

void PositionCases(const Visit& check) {
    const int beh = G(kBeh), lam = G(kLam), meem = G(kMeem), heh = G(kHeh), alef = G(kAlef);
    const int fatha = G(kFatha), kasra = G(kKasra), shadda = G(kShadda);
    const Text word = { kBeh, kLam, kMeem, kHeh, kLam };
    const Way left = { false, 0, 0 };

    check("one value for all", Positioning({ Lookup(1, 0, { Pack({ 1, Coverage({ beh, heh }), 7, 10, 20, -30 }) }) }), word,
        "168@4 171@3=518+10,20 169@2 168@1 140@0=456+10,20", Way{});
    check("a value each, with fields that are not used",
        Positioning({ Lookup(1, 0, { Pack({ 2, Coverage({ beh, heh }), 0x5D, 2, 1, 2, 3, 0, 4, 5, 6, 0 }) }) }), word,
        "168@4 171@3=554+5,0 169@2 168@1 140@0=488+1,0", Way{});
    check("the second of a lookup's subtables", Positioning({ Lookup(1, 0,
        { Pack({ 1, Coverage({ beh }), 1, 10 }), Pack({ 1, Coverage({ beh, lam }), 4, 11 }) }) }), word,
        "168@4=553 171@3 169@2 168@1=553 140@0+10,0", Way{});
    const Bytes pairs = Pack({ 1, Coverage({ beh, lam }), 4, 0, 2, Pack({ 1, lam, -50 }),
        Pack({ 2, meem, -60, heh, -70 }) });
    check("pairs of glyphs", Positioning({ Lookup(2, 0, { pairs }) }), word, "168@4 171@3 169@2 168@1=482 140@0=436",
        Way{});
    check("pairs it does not have", Positioning({ Lookup(2, 0, { pairs }) }), Text{ kBeh, kMeem, kLam, kLam, kBeh, kAlef },
        "139@5 140@4 168@3 168@2 169@1 140@0", Way{});
    check("over a ZWNJ and a ZWJ", Positioning({ Lookup(2, 0, { pairs }) }), Text{ kBeh, kZwnj, kLam, kZwj, kMeem },
        "169@4 168@2=482 140@0=436", Way{});
    check("over marks", Positioning({ Lookup(2, 8, { pairs }) }), Text{ kBeh, kFatha, kLam, kKasra, kMeem },
        "169@4 180@2=0 168@2=482 178@0=0 140@0=436", Way{});
    check("a pair with two values", Positioning({ Lookup(2, 0,
        { Pack({ 1, Coverage({ beh, lam, meem }), 5, 2, 3, Pack({ 1, lam, 1, 2, 3 }), Pack({ 1, meem, 4, 5, 6 }),
        Pack({ 1, heh, 7, 8, 9 }) }) }) }), word, "168@4 171@3+0,9 169@2=552+7,0 168@1+0,3 140@0=488+1,0", Way{});
    check("the next subtable when a pair is missing", Positioning({ Lookup(2, 0,
        { Pack({ 1, Coverage({ lam }), 4, 0, 1, Pack({ 1, heh, -50 }) }), pairs }) }), word,
        "168@4 171@3 169@2 168@1=482 140@0=436", Way{});
    const Bytes matrix = Pack({ 2, Coverage({ beh, lam, meem }), 4, 0, Ranges({ { lam, meem, 1 } }),
        Ranges({ { lam, lam, 1 }, { heh, heh, 2 } }), 2, 3, 0, -10, -20, 0, -30, -40 });
    check("pairs of classes", Positioning({ Lookup(2, 0, { matrix }) }), word, "168@4 171@3 169@2=504 168@1 140@0=476",
        Way{});
    check("a class past the matrix", Positioning({ Lookup(2, 0,
        { Pack({ 2, Coverage({ beh, lam }), 4, 0, Ranges({ { lam, lam, 1 } }),
        Ranges({ { lam, lam, 1 }, { meem, meem, 2 } }), 1, 2, 5, 6, 7, 8 }), pairs }) }),
        Text{ kBeh, kLam, kMeem, kBeh, kMeem }, "169@4 140@3 169@2 168@1=482 140@0=492", Way{});
    check("a pair of classes without a value ends the search", Positioning({ Lookup(2, 0, { matrix, pairs }) }), word,
        "168@4 171@3 169@2=504 168@1 140@0=476", Way{});
    check("pairs of classes from the left", Positioning({ Lookup(2, 0,
        { Pack({ 2, Coverage({ G('1') }), 4, 1, Bytes(), Classes(G('2'), { 1 }), 1, 2, 0, 0, -10, 7 }) }) }),
        Text{ '1', '2', '1', '1' }, "18@0=426 19@1+7,0 18@2 18@3", left);

    // Letters that hang on each other
    const auto joined = [&](int flag) {
        return Lookup(3, flag, { Pack({ 1, Coverage({ beh, lam, meem, heh }), 4, Bytes(), Anchor(10, 50), Anchor(300, 20),
            Anchor(20, 70), Anchor(310, 0), Anchor(30, 110), Anchor(320, -40), Bytes() }) });
    };
    check("the last letter on the line", Positioning({ joined(9) }), word,
        "168@4 171@3=320 169@2=280+-30,-150 168@1=280+-20,-220 140@0=476+-10,-250", Way{});
    check("the first letter on the line", Positioning({ joined(8) }), word,
        "168@4 171@3=320+0,250 169@2=280+-30,100 168@1=280+-20,30 140@0=476+-10,0", Way{});
    check("over marks", Positioning({ joined(9) }), Text{ kBeh, kFatha, kLam, kKasra, kMeem },
        "169@4=310 180@2=0 168@2=280+-20,-70 178@0=0 140@0=476+-10,-100", Way{});
    check("from the left, turned round", Positioning({ joined(9) }), word,
        "140@0 168@1=300 169@2=514+-30,-90 171@3=320 168@4=522+-20,-110", left);
    Font digits = Positioning({ Lookup(3, 0, { Pack({ 1, Coverage({ G('1'), G('2') }), 2, Anchor(15, 25), Anchor(400, 60),
        Anchor(35, 5), Anchor(420, 90) }) }) });
    check("from the left", digits, Text{ '1', '2', '1' }, "18@0=400 19@1=385+-35,55 18@2=421+-15,120", left);
    digits.gpos = Layout("arab", { { "curs", { 0 } } }, { Lookup(3, 1,
        { Pack({ 1, Coverage({ G('1'), G('2') }), 2, Anchor(15, 25), Anchor(400, 60), Anchor(35, 5),
        Anchor(420, 90) }) }) });
    check("from the left, the last on the line", digits, Text{ '1', '2', '1' },
        "18@0=400+0,-120 19@1=385+-35,-65 18@2=421+-15,0", left);
    const Bytes moved = Lookup(1, 0, { Pack({ 1, Coverage({ beh, lam, meem }), 7, 3, 5, 7 }) });
    check("moved letters that hang on each other", Positioning({ moved, joined(9) }, { 0, 1 }), word,
        "168@4=549+3,5 171@3=320 169@2=280+-30,-150 168@1=280+-20,-220 140@0=480+-10,-250", Way{});
    check("two that hang on each other: the later link holds", Positioning({ joined(8), joined(9) }, { 0, 1 }),
        Text{ kBeh, kLam }, "168@1=300 140@0=476+-10,-30", Way{});

    // Marks
    const std::vector<Mark> marks = { { fatha, 0, 100, 500 }, { kasra, 1, 90, -20 }, { shadda, 0, 110, 480 } };
    const auto onBase = [&](int flag) {
        return MarkLookup(4, flag, marks, { beh, lam }, 2,
            { { Anchor(250, 700), Anchor(260, -100), Anchor(200, 900), Bytes() } });
    };
    check("marks on their letters", Positioning({ onBase(0) }),
        Text{ kBeh, kFatha, kKasra, kLam, kFatha, kKasra, kMeem, kFatha },
        "178@6=0 169@6 180@3=0 178@3=0+100,400 168@3 180@0=0+170,-80 178@0=0+150,200 140@0", Way{});
    check("from the left", Positioning({ onBase(0) }), Text{ kBeh, kFatha, kKasra, kLam, kFatha },
        "180@0=0+170,-80 178@0=0+150,200 140@0 178@3=0+100,400 168@3", left);
    const Bytes onDigit = MarkLookup(4, 0, { { G('2'), 0, 10, 20 }, { fatha, 0, 100, 500 } }, { G('1') }, 1,
        { { Anchor(250, 700) } });
    check("from the left on a digit", Positioning({ onDigit }), Text{ '1', kFatha, '1', '2', '3' },
        "18@0 178@0=0+-286,200 18@2 19@3+-196,680 20@4", left);
    check("on a digit from the right, one that is no mark by its class", Positioning({ onDigit }),
        Text{ kBeh, '1', '2', kFatha }, "178@2=0 19@2+678,680 18@1 140@0", Way{});
    check("a mark that hung as letters do", Positioning({ Lookup(3, 1,
        { Pack({ 1, Coverage({ beh, fatha }), 2, Anchor(5, 6), Anchor(7, 80), Anchor(9, 10), Anchor(11, 120) }) }),
        onBase(0) }, { 0, 1 }), Text{ kBeh, kFatha, kBeh }, "140@2=5 178@0=0+143,16 140@0=479+-7,-54", Way{});
    check("over marks between, over what shows nothing", Positioning({ onBase(0) }),
        Text{ kBeh, kSukun, kZwj, kLrm, kFatha }, "178@0=0+150,200 182@0=0 140@0", Way{});
    check("no anchor: the next subtable", Positioning({ Lookup(4, 0,
        { onBase(0).substr(8), Pack({ 1, Coverage({ kasra }), Coverage({ lam }), 1, Pack({ 1, 0, Anchor(1, 2) }),
        Pack({ 1, Anchor(30, 40) }) }) }) }), Text{ kLam, kKasra }, "180@0=0+29,38 168@0", Way{});
    check("on letters that hang on each other", Positioning({ joined(9), onBase(0) }, { 0, 1 }),
        Text{ kBeh, kFatha, kLam, kFatha, kMeem, kHeh },
        "171@5=320 169@4=280+-30,-150 178@2=0+80,180 168@2=280+-20,-220 178@0=0+140,-50 140@0=476+-10,-250", Way{});
    check("on a moved letter", Positioning({ onBase(0), moved }, { 0, 1 }), Text{ kBeh, kFatha, kKasra },
        "180@0=0+173,-80 178@0=0+153,200 140@0=493+3,5", Way{});
    check("a mark that a value has made wide has no width",
        Positioning({ Lookup(1, 0, { Pack({ 1, Coverage({ fatha }), 5, 12, 300 }) }) }), Text{ kBeh, kFatha, kLam },
        "168@2 178@0=0+12,0 140@0", Way{});

    const Bytes lamMeemHeh = Lookup(4, 8, { Ligature({ lam, meem, heh }, 3300) });
    const Bytes onLigature = MarkLookup(5, 0, marks, { 3300 }, 2,
        { { Anchor(600, 700), Anchor(610, -100), Anchor(400, 710), Bytes(), Anchor(200, 720), Anchor(210, -120) } });
    check("on the parts of a ligature", Positioning({ onLigature }, { 0 }, { lamMeemHeh }),
        Text{ kLam, kFatha, kMeem, kFatha, kHeh, kFatha }, "178@0=0+100,220 178@0=0+300,210 178@0=0+500,200 3300@0", Way{});
    check("a part without that anchor", Positioning({ onLigature }, { 0 }, { lamMeemHeh }),
        Text{ kLam, kKasra, kMeem, kKasra, kHeh, kKasra }, "180@0=0+120,-100 180@0=0 180@0=0+520,-80 3300@0", Way{});
    check("a ligature with parts the font has no anchors for",
        Positioning({ MarkLookup(5, 0, marks, { 3300 }, 2, { { Anchor(600, 700), Anchor(610, -100) } }) }, { 0 },
        { lamMeemHeh }), Text{ kLam, kMeem, kFatha, kHeh, kKasra }, "180@0=0+520,-80 178@0=0+500,200 3300@0", Way{});
    check("a ligature of ligatures", Positioning({ onLigature }, { 0 },
        { Lookup(4, 8, { Ligature({ meem, heh }, 3301), Ligature({ lam, 3301 }, 3300) }) }),
        Text{ kLam, kFatha, kMeem, kFatha, kHeh, kFatha }, "178@2=0 178@2=0 3301@2 178@0=0 168@0", Way{});
    Font again = Positioning({ onLigature }, { 0 }, { Lookup(4, 8, { Ligature({ meem, heh }, 3301) }),
        Lookup(4, 8, { Ligature({ lam, 3301 }, 3300) }) });
    again.gsub = Layout("arab", { { "ccmp", { 0, 1 } } },
        { Lookup(4, 8, { Ligature({ meem, heh }, 3301) }), Lookup(4, 8, { Ligature({ lam, 3301 }, 3300) }) });
    check("marks after the last part of a ligature of ligatures", again,
        Text{ kLam, kFatha, kMeem, kFatha, kHeh, kFatha, kKasra },
        "180@0=0+120,-100 178@0=0+100,220 178@0=0+300,210 178@0=0+500,200 3300@0", Way{});
    again.gsub = Layout("arab", { { "ccmp", { 0, 1 } } },
        { Lookup(4, 8, { Ligature({ lam, meem }, 3301) }), Lookup(4, 8, { Ligature({ 3301, heh }, 3300) }) });
    check("and within the first", again, Text{ kLam, kFatha, kMeem, kFatha, kHeh, kFatha, kKasra },
        "180@0=0+120,-100 178@0=0+100,220 178@0=0+300,210 178@0=0+500,200 3300@0", Way{});
    check("a mark of its own on a glyph that is no ligature",
        Positioning({ onLigature }, { 0 }, { Lookup(1, 0, { Swap({ lam }, { 3300 }) }) }), Text{ kLam, kFatha, kKasra },
        "180@0=0+120,-100 178@0=0+100,220 3300@0", Way{});

    const Bytes onMark = MarkLookup(6, 0, { { fatha, 0, 100, 500 }, { shadda, 1, 110, 480 } }, { fatha, shadda }, 2,
        { { Anchor(120, 700), Anchor(130, 710), Anchor(140, 720), Bytes() } });
    check("marks on marks", Positioning({ onBase(0), onMark }, { 0, 1 }), Text{ kBeh, kShadda, kFatha },
        "178@0=0+180,440 181@0=0+140,220 140@0", Way{});
    check("a mark between them is in the way", Positioning({ onBase(0), onMark }, { 0, 1 }),
        Text{ kBeh, kFatha, kKasra, kHamzaAbove, 0x6D6, kFatha },
        "314@0=0 180@0=0+170,-80 178@0=0+170,400 178@0=0+150,200 184@0=0 140@0", Way{});
    check("unless it is filtered out", Positioning({ onBase(0),
        MarkLookup(6, 0x10, { { fatha, 0, 100, 500 } }, { fatha }, 1, { { Anchor(120, 700) } }, 0) }, { 0, 1 }),
        Text{ kBeh, kFatha, kKasra, kCgj, kFatha }, "178@0=0+170,400 180@0=0+170,-80 178@0=0+150,200 140@0", Way{});
    check("flags that skip marks do not count here", Positioning({ MarkLookup(6, 6, { { fatha, 0, 100, 500 } }, { shadda },
        1, { { Anchor(120, 700) } }) }), Text{ kBeh, kShadda, kFatha }, "178@0=0+20,200 181@0=0 140@0", Way{});
    check("nor those that skip letters", Positioning({ MarkLookup(6, 2, { { fatha, 0, 100, 500 } }, { shadda }, 1,
        { { Anchor(120, 700) } }) }), Text{ kBeh, kShadda, kLam, kFatha }, "178@2=0 168@2 181@0=0 140@0", Way{});
    check("not on a mark of another part", Positioning({ onMark }, { 0 }, { lamMeemHeh }),
        Text{ kLam, kShadda, kMeem, kFatha, kHeh, kShadda, kFatha }, "178@0=0+40,220 181@0=0 178@0=0 181@0=0 3300@0",
        Way{});
    check("not on a letter", Positioning({ MarkLookup(6, 0, { { fatha, 0, 100, 500 } }, { beh }, 1,
        { { Anchor(120, 700) } }) }), Text{ kBeh, kFatha }, "178@0=0 140@0", Way{});
    check("a ligature of marks on a mark of another part",
        Positioning({ MarkLookup(6, 0, { { fatha, 0, 100, 500 } }, { 3400 }, 1, { { Anchor(120, 700) } }) }, { 0 },
        { Lookup(4, 0, { Ligature({ shadda, alef }, 3400) }), lamMeemHeh }), Text{ kBeh, kShadda, kAlef, kFatha },
        "178@0=0+20,200 3400@0=0 140@0", Way{});

    // Pieces of a glyph
    const auto pieces = [&](std::vector<int> bases, int type) {
        std::vector<Items> anchors;
        for (int x = 100; anchors.size() < bases.size(); x += 10) anchors.push_back({ Anchor(x, 700) });
        return Positioning({ MarkLookup(type, 0, { { fatha, 0, 100, 500 } }, bases, 1, anchors) }, { 0 },
            { Lookup(2, 0, { Expand(lam, { 2001, 2002, 2003 }) }) });
    };
    check("on the last piece of a glyph", pieces({ 2001, 2003 }, 4), Text{ kLam, kFatha },
        "178@0=0+10,200 2003@0 2002@0 2001@0", Way{});
    check("on one before it, when that one is covered", pieces({ 2001 }, 4), Text{ kLam, kFatha },
        "178@0=0+1050,200 2003@0 2002@0 2001@0", Way{});
    check("on a piece of a ligature's", pieces({ 2002 }, 5), Text{ kLam, kFatha }, "178@0=0+526,200 2003@0 2002@0 2001@0",
        Way{});
    check("not on the letter before", pieces({ beh }, 4), Text{ kBeh, kLam, kFatha }, "178@1=0 2003@1 2002@1 2001@1 140@0",
        Way{});
    const auto parted = [&](int type) {
        return Positioning({ MarkLookup(type, 0, { { fatha, 0, 100, 500 } }, { 2001 }, 1, { { Anchor(300, 400) } }) },
            { 0 }, { Lookup(2, 0, { Expand(lam, { 2001, 3400, 2002 }) }) });
    };
    check("not on a piece before a mark", parted(4), Text{ kLam, kFatha }, "178@0=0 2002@0 3400@0=0 2001@0", Way{});
    check("but on a ligature's", parted(5), Text{ kLam, kFatha }, "178@0=0+724,-100 2002@0 3400@0=0 2001@0", Way{});
    Font pieced = Positioning({ MarkLookup(4, 0, { { fatha, 0, 100, 500 } }, { 2001 }, 1, { { Anchor(300, 400) } }) },
        { 0 });
    pieced.gsub = Layout("arab", { { "ccmp", { 0, 1 } } },
        { Lookup(2, 0, { Expand(lam, { 2001, 2002 }) }),
        Lookup(4, 0, { Ligature({ 2002, shadda }, 2003), Ligature({ 2002 }, 2004) }) });
    check("a piece that took a mark is one no more", pieced, Text{ kLam, kShadda, kFatha }, "178@0=0 2003@0 2001@0", Way{});
    check("one replaced by a ligature of one is", pieced, Text{ kLam, kFatha }, "178@0=0+728,-100 2004@0 2001@0", Way{});
    pieced = Positioning({ onLigature }, { 0 });
    pieced.gsub = Layout("arab", { { "ccmp", { 0, 1 } } },
        { lamMeemHeh, Lookup(2, 0, { Expand(shadda, { 3400, fatha }) }) });
    check("a piece of a mark stands on no part", pieced, Text{ kLam, kMeem, kHeh, kShadda },
        "178@0=0+100,220 3400@0=0 3300@0", Way{});
    check("a mark among the pieces", Positioning({ MarkLookup(4, 0, { { fatha, 0, 100, 500 }, { 3400, 0, 10, 50 } },
        { 2001 }, 1, { { Anchor(300, 400) } }) }, { 0 }, { Lookup(2, 0, { Expand(lam, { 2001, 3400 }) }) }),
        Text{ kLam, kFatha }, "178@0=0+200,-100 3400@0=0+290,350 2001@0", Way{});

    // Contexts
    const Bytes nudge = Lookup(1, 0, { Pack({ 1, Ranges({ { G(0x600), G(0x6FF), 0 } }), 5, 7, -9 }) });
    check("a context", Positioning({ Lookup(7, 0, { Covers({ Coverage({ lam }), Coverage({ meem }) }, { 1, 1 }) }),
        nudge }), word, "168@4 171@3 169@2=535+7,0 168@1 140@0", Way{});
    check("a chain", Positioning({ Lookup(8, 8, { ChainCovers({ Coverage({ lam }) }, { Coverage({ meem }) },
        { Coverage({ heh }) }, { 0, 1 }) }), nudge }), Text{ kLam, kFatha, kMeem, kFatha, kHeh },
        "171@4 178@2=0 169@2=535+7,0 178@0=0 168@0", Way{});
    check("a chain of classes", Positioning({ Lookup(8, 0,
        { Pack({ 2, Coverage({ meem }), Classes(lam, { 1 }), Classes(meem, { 1 }), Classes(heh, { 1 }), 2, Bytes(),
        Pack({ 1, ChainRule({ 1 }, {}, { 1 }, { 0, 1 }) }) }) }), nudge }), word, "168@4 171@3 169@2=535+7,0 168@1 140@0",
        Way{});
    check("a chain of glyphs", Positioning({ Lookup(8, 0,
        { Pack({ 1, Coverage({ meem }), 1, Pack({ 1, ChainRule({ lam }, { heh }, {}, { 0, 1, 1, 1 }) }) }) }), nudge }),
        word, "168@4 171@3=539+7,0 169@2=535+7,0 168@1 140@0", Way{});
    check("behind an extension", Positioning({ Lookup(9, 0, { Extension(1, Pack({ 1, Coverage({ lam }), 4, 33 })) }) }),
        word, "168@4=575 171@3 169@2 168@1=575 140@0", Way{});
    check("features of substitution have positions too", [&] {
        Font font = Positioning({ nudge });
        font.gpos = Layout("arab", { { "init", { 0 } }, { "liga", { 1 } } },
            { nudge, Lookup(1, 0, { Pack({ 1, Coverage({ lam }), 2, 50 }) }) });
        return font;
    }(), word, "168@4+0,50 171@3 169@2 168@1+0,50 140@0=477+7,0", Way{});
    check("GPOS that knows neither the script nor a general one", [&] {
        Font font = Positioning({ onBase(0) });
        font.gpos = Layout("cyrl", { { "mark", { 0 } } }, { onBase(0) });
        font.boxes = true;
        return font;
    }(), Text{ kBeh, kFatha }, "178@0=0 140@0", Way{});
}

// Where this shaper goes another way than HarfBuzz on purpose; what is expected was worked out by hand.
void ForEachOwnCase(const Visit& check) {
    const int beh = G(kBeh), lam = G(kLam), fatha = G(kFatha);
    const Bytes one = Lookup(1, 0, { Shift(Ranges({ { G(0x600), G(0x6FF), 0 } }), 2000) });
    check("letters set from the left: what is beside the text is turned with it", Formed(), Text{ kBeh }, "2440@0",
        Way{ false, 0, kBeh });
    check("no lookups of alternates", Substituting({ Lookup(3, 0,
        { Pack({ 1, Coverage({ beh }), 1, Pack({ 1, 4, 2001, 1 }) }) }) }), Text{ kBeh }, "140@0", Way{});
    std::vector<Bytes> nested;
    for (int depth = 1; depth <= 9; depth++) {
        nested.push_back(Lookup(5, 0, { Covers({ Coverage({ lam }) }, { 0, depth }) }));
    }
    nested.push_back(one);
    check("contexts nine deep", Substituting(nested), Text{ kLam }, "168@0", Way{});
    Font bare;
    check("a mark without a letter has no width where nothing places it", bare, Text{ kFatha }, "178@0=0", Way{});
    const auto on = [&](int piece, const Bytes& anchor) {
        return Pack({ 1, Coverage({ fatha }), Coverage({ piece }), 1, Pack({ 1, 0, Anchor(100, 500) }),
            Pack({ 1, anchor }) });
    };
    check("each subtable looks for the piece it covers",
        Positioning({ Lookup(4, 0, { on(2002, Bytes()), on(2001, Anchor(300, 400)) }) }, { 0 },
        { Lookup(2, 0, { Expand(lam, { 2001, 2002 }) }) }),
        Text{ kLam, kFatha }, "178@0=0+724,-100 2002@0 2001@0", Way{});
}

void ForEachCase(const Visit& check) {
    JoiningCases(check);
    MarkCases(check);
    PresentationCases(check);
    SubstitutionCases(check);
    StageCases(check);
    PositionCases(check);
}

// Hostile fonts -----------------------------------------------------------------------------------------------------------

// What every caller relies on, whatever the tables say: glyphs the font has, clusters in reading order from the start on.
bool IsSound(const std::vector<ShapedGlyph>& glyphs, size_t size, bool fromRight) {
    if (glyphs.size() > size * 2 * 8 + 4096) return false;
    uint32_t last = 0;
    for (size_t index = 0; index < glyphs.size(); index++) {
        const ShapedGlyph& glyph = glyphs[fromRight ? glyphs.size() - 1 - index : index];
        if (glyph.glyph >= kGlyphs || glyph.cluster < last || glyph.cluster >= size || (index == 0 && glyph.cluster != 0)) return false;
        last = glyph.cluster;
    }
    return true;
}

bool ShapesSoundly(const Font& font, const Text& text, const Way& way) {
    std::vector<ShapedGlyph> out;
    Shaper(FontOf(font)).Shape(text.data(), text.size(), way.before, way.after, way.fromRight, out);
    return IsSound(out, text.size(), way.fromRight);
}

// Every case's tables cut short anywhere, and every number in them one that leads elsewhere.
bool CheckBrokenTables() {
    bool sound = true;
    size_t cases = 0;
    ForEachCase([&](const char* name, const Font& font, const Text& text, const char*, const Way& way) {
        if (cases++ % 8 != 0 || !sound) return;
        for (Bytes Font::* table : { &Font::gsub, &Font::gpos, &Font::gdef }) {
            for (size_t size = 0; size < (font.*table).size(); size += 2) {
                Font broken = font;
                (broken.*table).resize(size + 1);
                sound = sound && ShapesSoundly(broken, text, way);
                static constexpr int kValues[] = { 0xFFFF, 0, 1, 0x7FFF, 0x0100, 6 };
                broken = font;
                PutWord(broken.*table, size, static_cast<size_t>(kValues[size / 2 % std::size(kValues)]));
                sound = sound && ShapesSoundly(broken, text, way);
            }
        }
        if (!sound) std::cerr << "shaping: unsound with broken tables: " << name << std::endl;
    });
    return sound;
}

bool CheckHostile() {
    using parse_limits_tests::Bounded;
    const int beh = G(kBeh), fatha = G(kFatha);
    const Text letters(100000, kBeh);
    Text marks(100000, kFatha), joiners(100000, kZwj);
    marks[0] = joiners[0] = kBeh;
    const auto bounded = [](const char* name, const Font& font, const Text& text, bool fromRight = true) {
        return Bounded(name, 5.0, 256, [&] { return ShapesSoundly(font, text, Way{ fromRight, 0, 0 }); });
    };

    // A context that calls itself 60 times at each of eight depths.
    Items again;
    for (int index = 0; index < 60; index++) again.insert(again.end(), { 0, 0 });
    const Font circle = Substituting({ Lookup(5, 0, { Covers({ Coverage({ beh }) }, again) }) });
    // Each of ten lookups makes 60 letters of each.
    std::vector<Bytes> growing(10, Lookup(2, 0, { Expand(beh, std::vector<int>(60, beh)) }));
    const Font growth = Substituting(growing, { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 });
    const Font eating = Substituting({ Lookup(4, 8, { Ligature({ beh, beh }, beh) }),
        Lookup(5, 0, { Covers({ Coverage({ beh }), Coverage({ beh }) }, { 0, 2, 0, 2, 0, 2 }) }),
        Lookup(4, 8, { Ligature({ beh, beh }, beh) }) }, { 0, 1 });
    // Every mark looks for its letter, and a letter for the next one, past all marks.
    const Font hanging = Positioning({ MarkLookup(4, 0, { { fatha, 0, 1, 2 } }, { beh }, 1, { { Anchor(3, 4) } }),
        Lookup(3, 0, { Pack({ 1, Coverage({ beh, fatha }), 2,
        Anchor(1, 32767), Anchor(-32768, -32768), Anchor(32767, 32767), Anchor(-32768, -32768) }) }),
        Lookup(2, 8, { Pack({ 1, Coverage({ beh }), 4, 0, 1, Pack({ 1, beh, 1 }) }) }) }, { 0, 1, 2 });
    if (!bounded("100,000 letters, contexts in a circle", circle, letters) || !bounded("100,000 letters that grow", growth,
        letters) ||
        !bounded("one letter that grows", growth, Text{ kBeh }) || !bounded("100,000 letters for one ligature", eating,
        letters) ||
        !bounded("100,000 marks on a letter", hanging, marks) || !bounded("100,000 marks, one after the other", hanging,
        Text(100000, kFatha)) ||
        !bounded("100,000 letters that hang on each other", hanging, letters) || !bounded("from the left", hanging, letters,
        false) ||
        !bounded("100,000 joiners", eating, joiners) || !bounded("100,000 joiners from the left", eating, joiners, false)) {
        return false;
    }
    Font boxes;
    boxes.boxes = true;
    if (!bounded("100,000 marks by their boxes", boxes, marks)) return false;

    // 20,000 lookups that are one and the same, its 10,000 subtables too, with a coverage of 10,000 ranges.
    const auto repeated = [](size_t count, int word) {
        Bytes out;
        for (size_t index = 0; index < count; index++) out += Pack({ word });
        return out;
    };
    Bytes lookups = Pack({ 20000 }) + repeated(20000, 40002) + Pack({ 1, 0, 10000 }) + repeated(10000,
        20006) + Pack({ 2, 6, 0, 2, 10000 });
    std::vector<int> all(5000);
    for (int index = 0; index < 10000; index++) {
        lookups += Pack({ index * 3, index * 3 + 1, 0 });
        all[static_cast<size_t>(index) % all.size()] = index;
    }
    Font crowded;
    crowded.gsub = Layout("arab", { { "ccmp", all } }, {});
    crowded.gsub = Pack({ 1, 0, crowded.gsub.substr(10, 20),
        Pack({ 1, "ccmp", Pack({ 0 }, Counted(Items(all.begin(), all.end()))) }), lookups });
    return Bounded("a table of overlapping lookups", 5.0, 256, [&] {
        return ShapesSoundly(crowded, Text(2000, kBeh), Way{});
    });
}

// A real font ---------------------------------------------------------------------------------------------------------------

// A TrueType file as far as shaping needs it: its tables, its characters (cmap format 4), its advances.
struct File {
    Bytes bytes;
    size_t cmap = 0, hmtx = 0, metrics = 0;
    uint16_t glyphs = 0;

    size_t U16(size_t at) const { return at + 2 <= bytes.size() ? size_t(uint8_t(bytes[at]) << 8 | uint8_t(bytes[at + 1])) : 0; }
    size_t U32(size_t at) const { return U16(at) << 16 | U16(at + 2); }
    std::string_view Table(std::string_view tag) const {
        for (size_t record = 12, end = 12 + U16(4) * 16; record < end; record += 16) {
            if (std::string_view(bytes).substr(record, 4) == tag) return std::string_view(bytes).substr(U32(record + 8),
                U32(record + 12));
        }
        return {};
    }
    bool Read() {
        cmap = static_cast<size_t>(Table("cmap").data() - bytes.data());
        for (size_t record = cmap + 4, end = record + U16(cmap + 2) * 8; record < end; record += 8) {
            if (U16(record) != 3 || U16(record + 2) != 1) continue;
            cmap += U32(record + 4);
            hmtx = static_cast<size_t>(Table("hmtx").data() - bytes.data());
            metrics = U16(static_cast<size_t>(Table("hhea").data() - bytes.data()) + 34);
            glyphs = static_cast<uint16_t>(U16(static_cast<size_t>(Table("maxp").data() - bytes.data()) + 4));
            return U16(cmap) == 4;
        }
        return false;
    }
    static uint16_t Glyph(const void* font, uint32_t character) {
        const File& file = *static_cast<const File*>(font);
        const size_t ends = file.cmap + 14, twice = file.U16(file.cmap + 6);
        for (size_t at = 0; at < twice && character <= 0xFFFF; at += 2) {
            if (file.U16(ends + at) < character) continue;
            const size_t first = file.U16(ends + 2 + twice + at), delta = file.U16(ends + 2 + twice * 2 + at);
            const size_t place = ends + 2 + twice * 3 + at, offset = file.U16(place);
            if (first > character) return 0;
            if (offset == 0) return static_cast<uint16_t>(character + delta);
            const size_t glyph = file.U16(place + offset + (character - first) * 2);
            return static_cast<uint16_t>(glyph != 0 ? glyph + delta : 0);
        }
        return 0;
    }
    static uint16_t Advance(const void* font, uint16_t glyph) {
        const File& file = *static_cast<const File*>(font);
        return static_cast<uint16_t>(file.U16(file.hmtx + std::min<size_t>(glyph, file.metrics - 1) * 4));
    }
};

struct Sentences {
    const char* language;
    std::vector<std::u16string_view> runs;
};

// The right-to-left runs of sixty strings: Persian, Arabic and Urdu, Hebrew with and without points, ZWNJ, digits, punctuation,
// brackets that are mirrored.
const std::vector<Sentences>& RealRuns() {
    static const std::vector<Sentences> runs = {
        { "FAR ", {
            u"\u0633\u0644\u0627\u0645 \u062F\u0646\u06CC\u0627", u"\u0645\u06CC\u200C\u062E\u0648\u0627\u0647\u0645",
            u"\u06A9\u062A\u0627\u0628\u200C\u0647\u0627", u"\u062E\u0627\u0646\u0647\u200C\u06CC \u0645\u0627",
            u"\u06AF\u0686 \u067E\u0698", u"\u062A\u0627\u0631\u06CC\u062E ", u"\u0642\u06CC\u0645\u062A ",
            u" \u0631\u06CC\u0627\u0644", u"\u00AB\u0646\u0642\u0644 \u0642\u0648\u0644\u00BB",
            u"\u0645\u062A\u0646 (\u062F\u0627\u062E\u0644 \u067E\u0631\u0627\u0646\u062A\u0632) \u0641\u0627\u0631\u0633\u06CC",
            u" \u062A\u062E\u0641\u06CC\u0641", u"\u062E\u0627\u0646\u0647\u0654 \u0645\u0646",
            u"\u0622\u06CC\u0627\u061F \u0628\u0644\u0647\u060C \u0646\u0647\u061B", u"\u0627\u06CC\u0646 \u06CC\u06A9 ",
            u"\u0627\u0633\u062A", u"\u0646\u0633\u062E\u0647\u200C\u06CC ", u" \u0627\u0632 ",
            u"\u0633\u0627\u06CC\u062A ",
            u"\u0631\u0627", u"\u0648 ", u"\u0632\u0628\u0627\u0646\u200C\u0647\u0627)", u"\u062A\u0644\u0641\u0646 +",
            u" ",
            u"-", u"\u0645\u062A\u0646 \u2068", u"\u067E\u0627\u06CC\u0627\u0646", u"\u062F\u0645\u0627 \u2212", u" \u00B0",
            } },
        { "ARA ", {
            u"\u0627\u0644\u0633\u0644\u0627\u0645 \u0639\u0644\u064A\u0643\u0645", u"\u0644\u0627", u"\u0628\u0644\u0627",
            u"\u0644\u0623 \u0644\u0625 \u0644\u0622", u"\u0628\u0644\u0623 \u0628\u0644\u0625 \u0628\u0644\u0622",
            u"\u0627\u0644\u0625\u0633\u0644\u0627\u0645", u"\u0643\u0650\u062A\u064E\u0627\u0628\u064C",
            u"\u0645\u064F\u062D\u064E\u0645\u064E\u0651\u062F\u064C", u"\u0631\u064E\u0628\u0650\u0651",
            u"\u0631\u064E\u0628\u0651\u0650", u"\u0627\u0644\u0644\u0647", u"\u0643\u0640\u0640\u0640\u062A\u0627\u0628",
            u"\u0647\u200D", u"\u200D\u0647", u"\u0639\u0639 \u0639\u200C\u0639", u"\u0645\u0646 ", u" \u0625\u0644\u0649 ",
            u"\u0644\u064E\u0627", u"\u0644\u0627\u064E", u"\u0633\u064F\u0626\u0650\u0644\u064E",
            u"\u0633\u064F\u064A\u0654\u0650\u0644\u064E", u"\u0627\u0653", u"\u0628", u"\u0627\u0628\u062C ", u" ",
            u"\u05D0\u05D1\u05D2 ", } },
        { "URD ", {
            u"\u0621", } },
        { "IWR ", {
            u"\u05E9\u05DC\u05D5\u05DD \u05E2\u05D5\u05DC\u05DD", u"\u05E9\u05B8\u05C1\u05DC\u05D5\u05B9\u05DD",
            u"\u05D1\u05B0\u05BC\u05E8\u05B5\u05D0\u05E9\u05B4\u05C1\u05D9\u05EA \u05D1\u05B8\u05BC\u05E8\u05B8\u05D0",
            u"\u05D9\u05B0\u05E8\u05D5\u05BC\u05E9\u05B8\u05C1\u05DC\u05B4\u05B7\u05DD",
            u"\u05D1\u05B5\u05BC\u05D9\u05EA\u05BE\u05E1\u05B5\u05E4\u05B6\u05E8", u" \u05E9\u05F4\u05D7",
            u"(\u05E9\u05DC\u05D5\u05DD) [\u05E2\u05D5\u05DC\u05DD]", u"\u05E9\u05DC\u05D5\u05DD", u". \u05D0\u05D7\u05D3",
            u"\u05E9 == ", } },
        { "ENG ", {
            u"\u0633\u0644\u0627\u0645", u"\u0631\u0627\u0647\u0646\u0645\u0627", } },
    };
    return runs;
}

// `shape` appends the glyphs of a run, mirrored already, in a language.
template <typename Shape>
uint64_t RealDigest(const File& file, Shape shape) {
    uint64_t hash = 14695981039346656037ull;
    for (const Sentences& sentences : RealRuns()) {
        for (const std::u16string_view run : sentences.runs) {
            Text text(run.begin(), run.end());
            for (uint32_t& character : text) {
                const uint32_t mirror = TinyPdf::Internal::BidiMirror(character);
                if (File::Glyph(&file, mirror) != 0) character = mirror;
            }
            std::vector<ShapedGlyph> glyphs;
            shape(text, sentences.language, glyphs);
            for (const ShapedGlyph& glyph : glyphs) {
                for (const uint32_t value : { uint32_t(glyph.glyph), glyph.cluster, uint32_t(glyph.advance),
                    uint32_t(glyph.x), uint32_t(glyph.y) }) {
                    hash = (hash ^ value) * 1099511628211ull;
                }
            }
        }
    }
    return hash;
}

// DejaVu Sans 2.37, where the machine has it: glyphs, clusters, advances and offsets of all runs as HarfBuzz 15.2.0 gives them.
bool CheckRealFont() {
    for (const char* path : { "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
             "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf" }) {
        File file;
        std::ifstream in(path, std::ios::binary);
        file.bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        if (RayoMd::PdfSource::Sha256Hex(file.bytes) != "ae7b7855e115a5966d8b1b3f80f254ccc117ec86f9965e202ee2940453837280" || !file.Read()) continue;
        ShapeFont font;
        font.gsub = file.Table("GSUB");
        font.gpos = file.Table("GPOS");
        font.gdef = file.Table("GDEF");
        font.glyphCount = file.glyphs;
        font.unitsPerEm = 2048;
        font.font = &file;
        font.glyph = File::Glyph;
        font.advance = File::Advance;
        const uint64_t digest = RealDigest(file, [&](const Text& text, const char* language,
            std::vector<ShapedGlyph>& out) {
            font.language = TagOf(language);
            Shaper(font).Shape(text.data(), text.size(), 0, 0, true, out);
        });
        if (digest != 0xB6EB9C7A539EBFFAull) {
            std::cerr << "shaping: DejaVu Sans 2.37 gives digest 0x" << std::hex << digest << std::dec << std::endl;
            return false;
        }
        return true;
    }
    return true;
}

// A word of ordinary length in a font of many lookups comes out whole.
bool CheckBudget() {
    std::vector<Bytes> lookups;
    std::vector<int> used;
    for (int index = 0; index < 150; index++) {
        lookups.push_back(Lookup(1, 0, { Swap({ index == 0 ? G(kBeh) : 2000 + index }, { 2001 + index }) }));
        used.push_back(index);
    }
    const Font font = Substituting(lookups, used);
    std::vector<ShapedGlyph> out;
    const Text text(1000, kBeh);
    Shaper(FontOf(font)).Shape(text.data(), text.size(), 0, 0, true, out);
    const bool whole = out.size() == text.size() && std::all_of(out.begin(), out.end(),
        [](const ShapedGlyph& glyph) { return glyph.glyph == 2150; });
    if (!whole) std::cerr << "shaping: a word ran out of steps" << std::endl;
    return whole;
}

bool Check() {
    size_t wrong = 0;
    const Visit compare = [&](const char* name, const Font& font, const Text& text, const char* expected, const Way& way) {
        const std::string got = Shaped(font, text, way);
        // The same from a shaper that has shaped other words, and once more.
        Shaper used(FontOf(font));
        const Text other = { kLam, kFatha, kAlef, 0x5D1, '1' };
        std::vector<ShapedGlyph> before, again;
        used.Shape(other.data(), other.size(), 0, 0, true, before);
        used.Shape(other.data(), other.size(), 0, 0, false, before);
        used.Shape(text.data(), text.size(), way.before, way.after, way.fromRight, again);
        if (got == expected && Describe(again) == got) return;
        std::cerr << "shaping: " << name << "\n  expected " << expected << "\n  got      " << got << "\n  again    " << Describe(again) << std::endl;
        wrong++;
    };
    ForEachCase(compare);
    ForEachOwnCase(compare);
    return wrong == 0 && CheckBudget() && CheckRealFont() && CheckBrokenTables() && CheckHostile();
}

} // namespace shaping_tests
