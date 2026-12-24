// SPDX-License-Identifier: Apache-2.0

#include "label.h"

#include "highlight.h"
#include "inline_markdown.h"
#include "markdown_parser.h"
#include "../common/compiler.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace TinyPdf::Internal {

namespace {

// By Label::Kind.
constexpr struct {
    char text[5];
    uint8_t size;
} kKinds[Label::None] = { { "fig:", 4 }, { "tbl:", 4 }, { "eq:", 3 }, { "lst:", 4 }, { "sec:", 4 } };
constexpr size_t kMaxLabelBytes = 4096;
constexpr size_t kNone = std::string_view::npos;

RAYOMD_HOT_INLINE bool IsBlank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// Whether a code point past ASCII is part of a word: all but punctuation, blanks and symbols, so that a name
// ends at a closing quote, a dash or a full-width stop, and may begin after one.
bool IsWordPast(uint32_t c) {
    static constexpr struct { uint16_t first, last; } kNoWords[] = {
        { 0x80, 0xA9 }, { 0xAB, 0xB1 }, { 0xB4, 0xB4 }, { 0xB6, 0xB8 }, { 0xBB, 0xBB }, { 0xBF, 0xBF }, { 0xD7, 0xD7 }, { 0xF7, 0xF7 },
        { 0x2000, 0x206F }, { 0x20A0, 0x20CF }, { 0x2190, 0x245F }, { 0x2500, 0x2BFF }, { 0x2E00, 0x2E7F }, { 0x3000, 0x3004 },
        { 0x3008, 0x3020 }, { 0x3030, 0x3030 }, { 0x30FB, 0x30FB }, { 0xE000, 0xF8FF }, { 0xFE00, 0xFE1F }, { 0xFE30, 0xFE6F },
        { 0xFF00, 0xFF0F }, { 0xFF1A, 0xFF20 }, { 0xFF3B, 0xFF40 }, { 0xFF5B, 0xFF65 },
    };
    if (c >= 0x1F000 && c <= 0x1FAFF) return false;   // emoji
    for (const auto& range : kNoWords) {
        if (c <= range.last) return c < range.first;
    }
    return true;
}

// The bytes of the word character that begins at `at`, or 0 for any other.
size_t WordAt(std::string_view text, size_t at, bool utf8) {
    if (at >= text.size()) return 0;
    const unsigned char lead = static_cast<unsigned char>(text[at]);
    if (lead < 0x80) return (lead >= '0' && lead <= '9') || (lead >= 'a' && lead <= 'z') || (lead >= 'A' && lead <= 'Z') || lead == '_' ? 1 : 0;
    if (!utf8) {
        // WinAnsi's bytes from 0x80 to 0x9F are letters at eight places.
        const bool letter = lead == 0x83 || lead == 0x8A || lead == 0x8C || lead == 0x8E || lead == 0x9A || lead == 0x9C || lead == 0x9E || lead == 0x9F;
        return letter || (lead >= 0xA0 && IsWordPast(lead)) ? 1 : 0;
    }
    const size_t size = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
    if (lead < 0xC0 || size > text.size() - at) return 0;
    uint32_t c = lead & (0x7Fu >> size);
    for (size_t k = 1; k < size; k++) c = c << 6 | (static_cast<unsigned char>(text[at + k]) & 0x3Fu);
    return IsWordPast(c) ? size : 0;
}

// The document being parsed, where names count in it.
ParseBudget* Naming() {
    ParseBudget* const budget = ParseBudget::Current();
    return budget != nullptr && budget->names ? budget : nullptr;
}

} // namespace

std::string_view Label::Value(std::string_view key) const {
    for (size_t at = attributes.find(key); at != kNone; at = attributes.find(key, at + 1)) {
        const size_t after = at + key.size();
        if ((at > 0 && !IsBlank(attributes[at - 1])) || after >= attributes.size() || attributes[after] != '=') continue;
        const std::string_view value = attributes.substr(after + 1);
        if (!value.empty() && (value[0] == '"' || value[0] == '\'')) return value.substr(1, value.find(value[0], 1) - 1);
        return value.substr(0, value.find_first_of(" \t}"));
    }
    return {};
}

std::string_view Label::Starting(std::string_view start) const {
    for (size_t at = attributes.find(start); at != kNone; at = attributes.find(start, at + 1)) {
        if (at == 0 || IsBlank(attributes[at - 1])) return attributes.substr(at, attributes.substr(at).find_first_of(" \t"));
    }
    return {};
}

Label::Kind KindAt(std::string_view text, size_t at, bool* capital) {
    if (at >= text.size()) return Label::None;
    for (int kind = 0; kind < Label::None; kind++) {
        const std::string_view word(kKinds[kind].text, kKinds[kind].size);
        if ((text[at] | 0x20) != word[0]) continue;   // no two begin with one letter
        if (text.compare(at + 1, word.size() - 1, word.substr(1)) != 0) break;
        if (text[at] != word[0]) {
            if (capital == nullptr) break;
            *capital = true;
        }
        return static_cast<Label::Kind>(kind);
    }
    return Label::None;
}

Label LabelAt(std::string_view text, size_t open) {
    Label label;
    if (open >= text.size() || text[open] != '{') return {};
    const std::string_view rest = text.substr(open + 1, kMaxLabelBytes);
    size_t name = 0, nameEnd = 0;
    for (size_t at = 0; at < rest.size(); at++) {
        const char c = rest[at];
        if (c == '{') return {};
        if (label.kind != Label::None && nameEnd == 0 && (c == '}' || c == '"' || IsBlank(c))) nameEnd = at;
        if (c == '}') {
            if (label.kind == Label::None) return {};
            label.name = rest.substr(name, nameEnd - name);
            label.attributes = rest.substr(0, at);
            label.begin = open;
            label.end = open + at + 2;
            return label;
        }
        if (c == '"') {
            if (const size_t quote = rest.find('"', at + 1); quote != kNone) at = quote;
        } else if (c == '#' && label.kind == Label::None && (at == 0 || IsBlank(rest[at - 1]))) {
            label.kind = KindAt(rest, at + 1);
            name = at + 1;
        }
    }
    return {};
}

Label LabelEnds(std::string_view text) {
    while (!text.empty() && IsBlank(text.back())) text.remove_suffix(1);
    if (text.empty() || text.back() != '}') return {};
    const Label label = LabelAt(text, text.rfind('{'));
    return label.end == text.size() ? label : Label();
}

bool ReferenceAt(std::string_view text, size_t at, bool utf8, bool* capital) {
    const Label::Kind kind = KindAt(text, at + 1, capital);
    return kind != Label::None && WordAt(text, at + 1 + kKinds[kind].size, utf8) != 0;
}

size_t NameEnd(std::string_view text, size_t at, bool utf8) {
    constexpr std::string_view kInner = ":.#$%&-+?<>~/";
    while (at < text.size()) {
        if (const size_t word = WordAt(text, at, utf8); word != 0) at += word;
        else if (kInner.find(text[at]) != kNone && WordAt(text, at + 1, utf8) != 0) at++;
        else break;
    }
    return at;
}

bool WordBefore(std::string_view text, size_t at, bool utf8) {
    while (at > 0 && text[at - 1] == '_') at--;
    if (at == 0) return false;
    size_t start = at - 1;
    while (utf8 && start > 0 && at - start < 4 && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) start--;
    return WordAt(text, start, utf8) != 0;
}

std::vector<Span> CodeSpans(std::string_view text) {
    std::vector<Span> spans;
    // The runs of backticks, by their length and where they begin.
    struct Run {
        size_t size, begin;
        bool operator<(const Run& other) const { return size != other.size ? size < other.size : begin < other.begin; }
    };
    std::vector<Run> runs;
    for (size_t at = text.find('`'); at != kNone; at = text.find('`', at)) {
        const size_t begin = at;
        while (at < text.size() && text[at] == '`') at++;
        runs.push_back({ at - begin, begin });
    }
    if (runs.empty()) return spans;
    std::sort(runs.begin(), runs.end());
    // A run of backticks to the next as long, or, where there is none, the same of the run less its first backtick.
    for (size_t at = text.find('`'); at != kNone; at = text.find('`', at)) {
        size_t end = at, slashes = 0;
        while (end < text.size() && text[end] == '`') end++;
        while (slashes < at && text[at - 1 - slashes] == '\\') slashes++;
        size_t next = end;
        for (size_t begin = at + slashes % 2; begin < end; begin++) {
            const auto close = std::lower_bound(runs.begin(), runs.end(), Run{ end - begin, end });
            if (close == runs.end() || close->size != end - begin) continue;
            next = close->begin + close->size;
            spans.push_back({ begin, next });
            break;
        }
        at = next;
    }
    return spans;
}

size_t SectionLabel(std::string_view markdown) {
    const Label label = LabelEnds(markdown);
    if (label.kind != Label::Section || (label.begin > 0 && markdown[label.begin - 1] == '\\')) return kNone;
    for (const Span code : CodeSpans(markdown)) {
        if (code.begin <= label.begin && label.begin < code.end) return kNone;
    }
    return label.begin;
}

RAYOMD_COLD void NoteLabels(std::string_view text) {
    ParseBudget* const budget = Naming();
    if (budget == nullptr || budget->named) return;
    if (text.back() != '}' && EmojiMarkEnd(text, 0) != 0) return;   // the '$' is an emoji's mark, not typed
    for (size_t at = text.find('{'); at != kNone && !budget->named; at = text.find('{', at + 1)) {
        budget->named = LabelAt(text, at).kind != Label::None;
    }
}

RAYOMD_COLD void NoteHeading(Block& heading, std::string_view markdown) {
    ParseBudget* const budget = Naming();
    if (budget == nullptr || SectionLabel(markdown) == kNone) return;
    const Label label = LabelEnds(markdown);
    heading.task = label.Starting(".unnumbered").empty() && label.Starting("-").empty() ? 1 : kUnnumbered;
    budget->named = true;
}

RAYOMD_COLD void NoteFormula(Block& formula, std::string_view lastLine) {
    ParseBudget* const budget = Naming();
    if (budget == nullptr) return;
    formula.text += lastLine.substr(LabelEnds(lastLine).begin);
    formula.task = 1;
    budget->named = true;
}

RAYOMD_COLD void NoteListing(std::vector<Block>& blocks, std::string_view info) {
    const Label label = LabelAt(info, info.find('{'));
    if (label.kind != Label::Listing) return;
    if (const std::string_view language = label.Starting("."); !language.empty()) blocks.back().codeLanguage = FenceLanguage(language);
    ParseBudget* const budget = Naming();
    if (budget == nullptr) return;
    budget->named = true;
    const std::string_view caption = label.Value("caption");
    if (caption.empty()) return;
    Block anchor;
    anchor.type = BlockType::Anchor;
    anchor.task = 1;
    anchor.text = label.name;
    anchor.text += ' ';
    anchor.text += caption;
    blocks.insert(std::prev(blocks.end()), std::move(anchor));
}

} // namespace TinyPdf::Internal
