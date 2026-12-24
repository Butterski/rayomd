// SPDX-License-Identifier: Apache-2.0

#include "crossref.h"

#include "contents.h"
#include "embeds.h"
#include "front_matter.h"
#include "highlight.h"
#include "inline_markdown.h"
#include "math_layout.h"
#include "math_plain.h"
#include "../common/path.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <utility>

namespace TinyPdf::Internal {

namespace {

enum Kind : uint8_t { kFigure, kTable, kEquation, kListing, kSection, kKinds };
constexpr char kKindNames[kKinds][4] = { "fig", "tbl", "eq", "lst", "sec" };
constexpr size_t kMaxNesting = 64;
constexpr size_t kMaxLabelBytes = 4096;
constexpr size_t kMaxFaults = 20;   // names a warning lists

#ifdef _WIN32
constexpr bool kBackslash = true;
#else
constexpr bool kBackslash = false;
#endif

bool IsBlank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool IsWordAscii(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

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

// The bytes of the word character that starts at `at`, or 0 for any other.
size_t WordAt(std::string_view text, size_t at, bool utf8) {
    if (at >= text.size()) return 0;
    const unsigned char lead = static_cast<unsigned char>(text[at]);
    if (lead < 0x80) return IsWordAscii(text[at]) ? 1 : 0;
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
// Whether a word ends before `at`, past the underscores that may begin an emphasis there.
bool WordBefore(std::string_view text, size_t at, bool utf8) {
    while (at > 0 && text[at - 1] == '_') at--;
    if (at == 0) return false;
    size_t start = at - 1;
    while (utf8 && start > 0 && at - start < 4 && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) start--;
    return WordAt(text, start, utf8) != 0;
}

std::string_view Trim(std::string_view s) {
    while (!s.empty() && IsBlank(s.front())) s.remove_prefix(1);
    while (!s.empty() && IsBlank(s.back())) s.remove_suffix(1);
    return s;
}

// The kind whose "fig:" stands at text[at], or kKinds. A capital first letter counts with `capital`.
int KindAt(std::string_view text, size_t at, bool* capital = nullptr) {
    for (int kind = 0; kind < kKinds; kind++) {
        const std::string_view name = kKindNames[kind];
        if (text.size() - at <= name.size() || text[at + name.size()] != ':') continue;
        if (text.compare(at + 1, name.size() - 1, name.substr(1)) != 0) continue;
        if (text[at] == name[0]) return kind;
        if (capital != nullptr && text[at] == name[0] - 32) {
            *capital = true;
            return kind;
        }
    }
    return kKinds;
}

// Where a name that starts at `at` ends, as Pandoc reads a citation's key: word characters, and single punctuation
// between them.
size_t KeyEnd(std::string_view text, size_t at, bool utf8) {
    constexpr std::string_view kInner = ":.#$%&-+?<>~/";
    while (at < text.size()) {
        if (const size_t word = WordAt(text, at, utf8); word != 0) at += word;
        else if (kInner.find(text[at]) != std::string_view::npos && WordAt(text, at + 1, utf8) != 0) at++;
        else break;
    }
    return at;
}

// Whether "@fig:x" stands at text[at], an '@'.
bool ReferenceAt(std::string_view text, size_t at, bool utf8, bool* capital) {
    const int kind = at + 1 < text.size() ? KindAt(text, at + 1, capital) : kKinds;
    return kind != kKinds && WordAt(text, at + 2 + std::strlen(kKindNames[kind]), utf8) != 0;
}

// "{#kind:name ...}", the name anywhere among the attributes: its kind and name, and the attributes.
struct Label {
    int kind = kKinds;
    std::string_view id, attributes;
    size_t start = 0;   // of the brace
};
// The label whose brace stands at text[open], and `end` behind it. Reads to the next brace outside quotes and no
// more than kMaxLabelBytes, so that a million open braces are read once each.
bool LabelAt(std::string_view text, size_t open, Label& label, size_t& end) {
    if (open >= text.size() || text[open] != '{') return false;
    const std::string_view rest = text.substr(open + 1, kMaxLabelBytes);
    size_t close = 0;
    while (close < rest.size() && rest[close] != '}') {
        if (rest[close] == '{') return false;
        const size_t quote = rest[close] == '"' ? rest.find('"', close + 1) : std::string_view::npos;
        close = quote == std::string_view::npos ? close + 1 : quote + 1;
    }
    if (close >= rest.size()) return false;
    const std::string_view inside = rest.substr(0, close);
    for (size_t hash = inside.find('#'); hash != std::string_view::npos; hash = inside.find('#', hash + 1)) {
        if (hash > 0 && !IsBlank(inside[hash - 1])) continue;
        const int kind = KindAt(inside, hash + 1);
        if (kind == kKinds) continue;
        size_t stop = hash + 1;
        while (stop < inside.size() && !IsBlank(inside[stop])) stop++;
        label = { kind, inside.substr(hash + 1, stop - hash - 1), inside, open };
        end = open + close + 2;
        return true;
    }
    return false;
}
bool LabelEnds(std::string_view text, int kind, Label& label) {
    const std::string_view cut = Trim(text);
    if (cut.empty() || cut.back() != '}') return false;
    const size_t open = cut.rfind('{');
    size_t end = 0;
    if (open == std::string_view::npos || !LabelAt(cut, open, label, end) || label.kind != kind || end != cut.size()) return false;
    label.start = static_cast<size_t>(cut.data() - text.data()) + open;
    return true;
}

// The first of the attributes, blanks between them, that begins with `start`.
std::string_view AttributeFrom(std::string_view attributes, std::string_view start) {
    for (size_t at = attributes.find(start); at != std::string_view::npos; at = attributes.find(start, at + 1)) {
        if (at == 0 || IsBlank(attributes[at - 1])) return attributes.substr(at, attributes.substr(at).find_first_of(" \t"));
    }
    return {};
}

// Whether a label stands anywhere in the text.
RAYOMD_NOINLINE bool HoldsLabel(std::string_view text) {
    size_t end = 0;
    Label label;
    for (size_t at = text.find('{'); at != std::string_view::npos; at = text.find('{', at + 1)) {
        if (LabelAt(text, at, label, end)) return true;
    }
    return false;
}

// key=value or key="value" among attributes.
std::string_view Attribute(std::string_view attributes, std::string_view key) {
    for (size_t at = attributes.find(key); at != std::string_view::npos; at = attributes.find(key, at + 1)) {
        const size_t after = at + key.size();
        if ((at > 0 && !IsBlank(attributes[at - 1])) || after >= attributes.size() || attributes[after] != '=') continue;
        std::string_view value = attributes.substr(after + 1);
        if (!value.empty() && (value[0] == '"' || value[0] == '\'')) return value.substr(1, value.find(value[0], 1) - 1);
        return value.substr(0, value.find_first_of(" \t}"));
    }
    return {};
}

using Pairs = std::vector<std::pair<uint64_t, uint64_t>>;

// The code spans of a text as the inline parser reads them: a run of backticks to the next run as long, or, where
// there is none, the same of the run less its first backtick.
Pairs CodeSpans(std::string_view text) {
    Pairs spans, runs;   // the runs by their length and where they begin
    for (size_t at = text.find('`'); at != std::string_view::npos; at = text.find('`', at)) {
        const size_t begin = at;
        while (at < text.size() && text[at] == '`') at++;
        runs.emplace_back(at - begin, begin);
    }
    std::sort(runs.begin(), runs.end());
    for (size_t at = text.find('`'); at != std::string_view::npos; at = text.find('`', at)) {
        size_t end = at, slashes = 0;
        while (end < text.size() && text[end] == '`') end++;
        while (slashes < at && text[at - 1 - slashes] == '\\') slashes++;
        size_t next = end;
        for (size_t begin = at + slashes % 2; begin < end; begin++) {
            const auto close = std::lower_bound(runs.begin(), runs.end(), Pairs::value_type(end - begin, end));
            if (close == runs.end() || close->first != end - begin) continue;
            next = static_cast<size_t>(close->second) + (end - begin);
            spans.emplace_back(begin, next);
            break;
        }
        at = next;
    }
    return spans;
}

// The words of captions and references: these, or what the front matter has.
struct Names {
    std::string_view titles[kKinds] = { "Figure", "Table", "", "Listing", "" };
    std::string_view delim = ":";
    std::string_view one[kKinds] = { "fig.", "tbl.", "eq.", "lst.", "sec." };
    std::string_view many[kKinds] = { "figs.", "tbls.", "eqns.", "lsts.", "secs." };
    bool chapters = false;
};

class Pass {
public:
    // `front`: the text whose front matter has the words, the book's first file's.
    Pass(std::string_view front, bool utf8, ReferenceFaults* faults)
        : markdown_(front), space_(utf8 ? "\xC2\xA0" : "\xA0"), utf8_(utf8), faults_(faults) { ReadNames(); }

    // Marks a heading whose name leaves it out of the count.
    static void Uncount(Block& block) {
        Label label;
        if (block.type != BlockType::Heading || block.task == 0 || !LabelEnds(block.text, kSection, label)) return;
        if (!AttributeFrom(label.attributes, ".unnumbered").empty() || !AttributeFrom(label.attributes, "-").empty()) block.task = kUnnumbered;
    }

    // --number-headings: what the headings show, before any block moves.
    void Show(std::vector<HeadingNumber>&& numbers) {
        shows_ = true;
        shown_ = std::move(numbers);
    }

    // A deck's text, whose headings are still Markdown (SlideTextScope).
    void Slides(std::string_view text) {
        slides_ = true;
        Begin(text, 0, 0, {});
    }

    // The file that Name or Refer reads next: its text, its place in the book, its headings' shift, its path.
    void Begin(std::string_view markdown, size_t file, int shift, std::string_view path) {
        markdown_ = markdown;
        file_ = file;
        shift_ = shift;
        path_ = path;
        offset_ = 0;
        line_ = 0;
        captioned_ = {};
    }

    void Name(std::vector<Block>& blocks, size_t depth) {
        std::vector<Block> out;
        out.reserve(blocks.size() + 8);
        const Spot outer = std::exchange(captioned_, Spot{});
        for (size_t index = 0; index < blocks.size(); index++) {
            Block& block = blocks[index];
            if (block.type == BlockType::Heading) Heading(block, out);
            else if (block.type == BlockType::MathBlock) Equation(block, out);
            else if (block.type == BlockType::Paragraph && HoldsLabel(block.text)) {
                if (Picture(block, out) || Formula(block, out) || Caption(blocks, index, out)) continue;
            } else if (block.type == BlockType::Code) {
                if (block.codeLanguage == kNamedCode) block.codeLanguage = 0;
                if (block.sourceLine != kNoSourceLine) Fence(block, out);
            }
            if ((block.type == BlockType::Bullet || block.type == BlockType::Numbered) && HoldsLabel(block.text)) Item(block);
            if (!block.children.empty() && depth < kMaxNesting) Name(block.children, depth + 1);
            out.push_back(std::move(block));
        }
        blocks = std::move(out);
        captioned_ = outer;
    }

    void Refer(std::vector<Block>& blocks, size_t depth) {
        for (Block& block : blocks) {
            if (block.type == BlockType::MathBlock) TakeName(block.text);   // in a footnote, where it does not count
            if (block.type == BlockType::Code || block.type == BlockType::MathBlock || block.type == BlockType::Anchor) continue;
            // Headings, an image's alt text and cells with formulas are plain text by now.
            Refer(block.text, (block.type == BlockType::Heading && !slides_) || block.type == BlockType::Image || block.hasMath);
            if (block.type == BlockType::Table) Cells(block);
            if (depth < kMaxNesting) Refer(block.children, depth + 1);
        }
    }

private:
    void ReadNames() {
        if (markdown_.substr(0, 3) == "\xEF\xBB\xBF") markdown_.remove_prefix(3);
        if (markdown_.substr(0, 3) != "---") return;
        const size_t start = markdown_.find('\n');
        if (start == std::string_view::npos) return;
        size_t end = markdown_.find("\n---", start);
        if (end == std::string_view::npos) return;
        front_ = YamlEntries(markdown_.substr(start + 1, end - start), false);
        for (const YamlEntry& entry : front_) {
            const std::string_view key = entry.key, value = entry.value;
            if (key == "figureTitle") names_.titles[kFigure] = value;
            else if (key == "tableTitle") names_.titles[kTable] = value;
            else if (key == "listingTitle") names_.titles[kListing] = value;
            else if (key == "titleDelim") names_.delim = value;
            else if (key == "chapters") names_.chapters = value == "true";
            else {
                static constexpr char kPrefixes[kKinds][10] = { "figPrefix", "tblPrefix", "eqnPrefix", "lstPrefix", "secPrefix" };
                for (int kind = 0; kind < kKinds; kind++) {
                    if (key != kPrefixes[kind]) continue;
                    // A list's items come joined by ", ": the first is for one, the last for several.
                    const size_t comma = entry.list ? value.find(", ") : std::string_view::npos;
                    names_.one[kind] = value.substr(0, comma);
                    names_.many[kind] = comma == std::string_view::npos ? value : value.substr(comma + 2);
                }
            }
        }
    }

    // The next number of a kind, under the label.
    std::string Number(int kind, std::string_view id) {
        std::string number;
        if (names_.chapters && headings_) number = std::to_string(sections_[0]) + '.';
        const int count = ++counts_[kind];
        number += std::to_string(count);
        Target target;
        target.kind = kind;
        target.number = number;
        target.order = (names_.chapters ? static_cast<uint64_t>(sections_[0] + headings_) << 32 : 0) | static_cast<uint64_t>(count);
        target.step = 1;
        Keep(id, std::move(target));
        return number;
    }
    struct Target {
        int kind = kKinds;
        std::string number{};
        bool words = false;  // a heading's plain text in place of a number
        uint64_t order = 0;
        uint64_t step = 0;   // to the order of the number that follows this one
        size_t file = 0;
        std::string_view path{};  // of its file in the book
    };
    void Keep(std::string_view id, Target&& target) {
        target.file = file_;
        target.path = path_;
        targets_.emplace(std::string(id), std::move(target));
    }
    static void Tell(std::vector<std::string>& names, std::string_view id) {
        if (names.size() < kMaxFaults && std::find(names.begin(), names.end(), id) == names.end()) names.emplace_back(id);
    }
    void Miss(std::string_view id) const {
        if (faults_ != nullptr) Tell(faults_->unknown, id);
    }

    // A block of the lines and in the way of `like`, at the end of `out`. Anchors and captions have no lines, so that a
    // source map finds what they stand by, but on slides, which take blocks by their lines.
    Block& Add(std::vector<Block>& out, BlockType type, const Block& like, std::string_view text, bool lines = true) const {
        Block& block = out.emplace_back();
        block.type = type;
        block.text = text;
        block.way = like.way;
        if (slides_ || lines) {
            block.sourceLine = like.sourceLine;
            block.sourceLines = like.sourceLines;
        }
        return block;
    }

    // The second of a name gets another id, as an id stands for one place; references go to the first.
    void Anchor(std::string_view id, const Block& like, std::vector<Block>& out, bool captioned = true) {
        Block& anchor = Add(out, BlockType::Anchor, like, id, false);
        anchor.way = 0;
        if (!claimed_.emplace(anchor.text, Target{}).second) {
            if (faults_ != nullptr) Tell(faults_->repeated, id);
            anchor.text += "--" + std::to_string(++repeats_);
        }
        anchor.number = captioned ? kCaptionedAnchor : kNamedAnchor;
    }
    void Caption(int kind, std::string_view id, std::string_view text, const Block& like, std::vector<Block>& out) {
        Block& caption = Add(out, BlockType::Paragraph, like, {}, false);
        caption.text = names_.titles[kind];
        caption.text += space_;
        caption.text += Number(kind, id);
        caption.text += names_.delim;
        caption.text += ' ';
        caption.text += Trim(text);
        // On slides a table and code stand where the theme has its text.
        caption.align = slides_ && kind != kFigure ? 0 : 2;
    }

    // Plain text as Markdown; an emoji's mark (emoji.h) is one again.
    static std::string Escaped(std::string_view text) {
        std::string out;
        for (size_t at = 0; at < text.size(); at++) {
            const char c = text[at];
            if (c == kEmojiMark) {
                size_t end = at + 1;
                while (end < text.size() && text[end] >= '\x0E' && text[end] <= '\x17') end++;
                out += '$';
                out += text.substr(at, end - at);
                out += '$';
                at = end - 1;
            } else if (std::string_view("\\`*_[]<>&$~=!@").find(c) == std::string_view::npos) out += c;
            else out += "&#" + std::to_string(static_cast<int>(c)) + ';';
        }
        return out;
    }

    static std::string Shown(const Target& target, bool plain) {
        return target.words && !plain ? Escaped(target.number) : target.number;
    }

    void Heading(Block& block, std::vector<Block>& out) {
        Label label;
        // A heading of nothing but its name has no place that a link could show.
        const bool named = block.task != 0 && LabelEnds(block.text, kSection, label) &&
            !Trim(std::string_view(block.text).substr(0, label.start)).empty();
        Uncount(block);
        const bool numbered = block.task != kUnnumbered;
        if (numbered) block.task = 0;
        std::string_view shown;
        if (nextShown_ < shown_.size() && shown_[nextShown_].heading == block.text.data()) shown = shown_[nextShown_++].number;
        if (numbered) {
            const int level = std::min(std::clamp(block.level, 1, 6) + shift_, 6);
            sections_[level - 1]++;
            std::fill(sections_ + level, sections_ + 6, 0);
            if ((level == 1 || !headings_) && names_.chapters) std::fill(counts_, counts_ + kKinds, 0);
            headings_ = true;
        }
        if (!named) return;
        Target target;
        target.kind = kSection;
        const int level = numbered ? std::min(std::clamp(block.level, 1, 6) + shift_, 6) : 0;
        for (int l = 0; l < level && !shows_; l++) target.number += (l > 0 ? "." : "") + std::to_string(sections_[l]);
        target.step = 1;
        for (int l = 0; l < 6; l++) {
            target.order = target.order * 1021 + (l < level ? static_cast<uint64_t>(std::min(sections_[l], 1020)) : 0);
            if (l >= level) target.step *= 1021;
        }
        if (shows_) target.number = shown;
        // A heading without a number goes by its words.
        if (target.number.empty()) {
            target.words = true;
            ForEachMathTextSegment(Trim(std::string_view(block.text).substr(0, label.start)), [&](std::string_view part, bool math) {
                if (!math || part[0] != kNoteMark) target.number += part;
            });
        }
        Keep(label.id, std::move(target));
        Anchor(label.id, block, out, false);
        block.text.erase(label.start);
        while (!block.text.empty() && IsBlank(block.text.back())) block.text.pop_back();
    }

    // An alternate text with the emoji that were typed: the caption shows them.
    std::string Typed(const std::string& alt) const {
        if (CurrentPictures() == nullptr) return alt;
        if (utf8_) return TypedText(alt);
        std::string typed;
        RayoMd::Text::TranscodeToWinAnsiLossy(TypedText(RayoMd::Text::WinAnsiToUtf8(alt)), typed);
        return typed;
    }

    // A caption for the alternative text: without its footnote references.
    static std::string WithoutNotes(std::string_view caption) {
        std::string out(caption);
        for (size_t at = out.find("[^"); at != std::string::npos; at = out.find("[^", at)) {
            const size_t close = out.find(']', at);
            if (close == std::string::npos) break;
            out.erase(at, close + 1 - at);
        }
        return out;
    }

    // "![caption](file){#fig:x width=50%}" alone in a paragraph, or the same in a link.
    bool Picture(Block& block, std::vector<Block>& out) {
        const std::string_view text = Trim(block.text);
        Label label;
        if (!LabelEnds(text, kFigure, label)) return false;
        std::string alt;
        ImageSource source;
        std::string_view caption;
        if (text[0] == '!') {
            // The caption is Markdown and may hold links, which an image's alt text may not: it goes to the last "](",
            // and no bracket ends in it that did not begin there, as one between two images would.
            const size_t close = text.rfind("](", label.start);
            if (close == std::string_view::npos || close < 2 || text[1] != '[') return false;
            caption = text.substr(2, close - 2);
            int depth = 0;
            const Pairs code = CodeSpans(caption);
            size_t span = 0;
            for (size_t at = 0; at < caption.size() && depth >= 0; at++) {
                while (span < code.size() && code[span].second <= at) span++;
                if (span < code.size() && code[span].first <= at) at = static_cast<size_t>(code[span].second) - 1;
                else if (caption[at] == '\\') at++;
                else if (caption[at] == '[') depth++;
                else if (caption[at] == ']') depth--;
            }
            std::string image = "![";
            image += text.substr(close, label.start - close);
            if (depth < 0 || ParseImageAt(image, 0, alt, source) != image.size()) return false;
            alt = StripInlineMarkdown(WithoutNotes(caption));
        } else {
            if (text[0] != '[' || ParseImageAt(text, 0, alt, source) != label.start) return false;
            const size_t open = text.find("![") + 2;
            caption = text.substr(open, text.find("](", open) - open);
        }
        Size(Attribute(label.attributes, "width"), source.widthHint, &source.widthPercent);
        Size(Attribute(label.attributes, "height"), source.heightHint, nullptr);
        Anchor(label.id, block, out);
        Block& image = Add(out, BlockType::Image, block, Typed(alt));
        image.image = std::make_unique<ImageSource>(std::move(source));
        KeepImageBase(*image.image, static_cast<uint32_t>(block.number));
        image.align = 2;
        Caption(kFigure, label.id, caption, block, out);
        return true;
    }
    static void Size(std::string_view value, float& points, bool* percent) {
        double number = 0.0, unit = 1.0;
        size_t at = 0;
        for (; at < value.size() && at < 8 && ((value[at] >= '0' && value[at] <= '9') || value[at] == '.'); at++) {
            if (value[at] == '.') { if (unit != 1.0) return; unit = 0.1; continue; }
            if (unit == 1.0) number = number * 10.0 + (value[at] - '0');
            else { number += (value[at] - '0') * unit; unit *= 0.1; }
        }
        const std::string_view name = value.substr(at);
        if (number <= 0.0) return;
        if (name == "%") {
            if (percent == nullptr) return;
            *percent = true;
            points = static_cast<float>(std::min(number, 100.0) / 100.0);
            return;
        }
        const double scale = name == "in" ? 72.0 : name == "cm" ? 72.0 / 2.54 : name == "mm" ? 72.0 / 25.4 : name == "pt" ? 1.0
            : name.empty() || name == "px" ? 0.75 : 0.0;
        points = static_cast<float>(number * scale);
    }

    // Paragraphs with "$$ ... $$ {#eq:x}": each such formula leaves its paragraph as a display formula.
    bool Formula(Block& block, std::vector<Block>& out) {
        const std::string text = std::move(block.text);
        size_t done = 0;
        const std::vector<Named> formulas = NamedFormulas(text);
        if (formulas.empty()) {
            block.text = text;
            return false;
        }
        const auto rest = [&](std::string_view part) {
            part = Trim(part);
            if (!part.empty()) Add(out, BlockType::Paragraph, block, part).align = block.align;
        };
        for (const Named& named : formulas) {
            rest(std::string_view(text).substr(done, named.open - done));
            Anchor(named.label.id, block, out, false);
            const std::string_view tex = Trim(std::string_view(text).substr(named.open + 2, named.close - named.open - 2));
            Block& formula = Add(out, BlockType::MathBlock, block, tex);
            Tag(formula.text, named.label.id);
            done = named.end;
        }
        rest(std::string_view(text).substr(done));
        return true;
    }
    // What a \tag shows, TeX in text, as text: "\text{A}" and "$x$" as "A" and "x".
    std::string OwnTag(std::string tex) const {
        if (tex.find_first_of("$\\") == std::string::npos) return tex;
        tex.erase(std::remove(tex.begin(), tex.end(), '$'), tex.end());
        std::string shown;
        AppendPlainMath(shown, tex);
        const bool ascii = std::all_of(shown.begin(), shown.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; });
        return utf8_ || ascii ? shown : tex;
    }

    // A formula's number, or the one its own \tag gives it.
    void Tag(std::string& tex, std::string_view id) {
        size_t own = tex.find("\\tag");
        if (own != std::string::npos) own += tex.compare(own + 4, 1, "*") == 0 ? 5 : 4;
        if (own != std::string::npos && own < tex.size() && tex[own] == '{') {
            size_t close = own;
            for (int depth = 0; close < tex.size(); close++) {
                if (tex[close] == '\\') close++;
                else if (tex[close] == '{') depth++;
                else if (tex[close] == '}' && --depth == 0) break;
            }
            Target target;
            target.kind = kEquation;
            target.number = OwnTag(tex.substr(own + 1, close - own - 1));
            target.words = true;
            target.order = uint64_t{ 1 } << 62 | targets_.size() * 2;   // next to no other
            target.step = 1;
            Keep(id, std::move(target));
            return;
        }
        // On a line of its own behind a comment.
        tex += tex.find('%') == std::string::npos ? " \\tag{" : "\n\\tag{";
        tex += Number(kEquation, id) + '}';
    }
    // "$$", lines and "$$ {#eq:x}": the parse left the name at the end, as a comment.
    static std::string TakeName(std::string& tex) {
        Label label;
        if (!LabelEnds(tex, kEquation, label)) return std::string();
        const std::string id(label.id);
        const size_t comment = label.start > 0 && tex[label.start - 1] == '%' ? 1 : 0;
        tex = std::string(Trim(std::string_view(tex).substr(0, label.start - comment)));
        return id;
    }
    void Equation(Block& block, std::vector<Block>& out) {
        Label label;
        if (!LabelEnds(block.text, kEquation, label)) return;
        Anchor(label.id, block, out, false);
        const std::string id = TakeName(block.text);
        Tag(block.text, id);
    }
    // An item's first paragraph is its text, not a child: a figure or formula there becomes one.
    void Item(Block& item) {
        Block first;
        first.type = BlockType::Paragraph;
        first.text = std::move(item.text);
        first.way = item.way;
        first.sourceLine = item.sourceLine;
        first.sourceLines = item.sourceLines;
        item.text.clear();
        std::vector<Block> made;
        if (!Picture(first, made) && !Formula(first, made)) {
            item.text = std::move(first.text);
            return;
        }
        auto from = made.begin();
        if (from->type == BlockType::Paragraph) item.text = std::move((from++)->text);
        item.children.insert(item.children.begin(), std::make_move_iterator(from), std::make_move_iterator(made.end()));
    }
    // A formula between text[open], "$$", and text[close], "$$", whose label ends at `end`.
    struct Named {
        size_t open, close, end;
        Label label;
    };
    static std::vector<Named> NamedFormulas(std::string_view text);

    // "Table: caption {#tbl:x}" or ": caption {#tbl:x}" after or before its table, "Listing: caption {#lst:x}" by its code.
    bool Caption(std::vector<Block>& blocks, size_t index, std::vector<Block>& out) {
        Block& block = blocks[index];
        std::string_view text = block.text;
        Label label;
        BlockType of = BlockType::Table;
        size_t skip = 0;
        if (text[0] == ':' || text.substr(0, 6) == "Table:" || text.substr(0, 6) == "table:") {
            skip = text[0] == ':' ? 1 : 6;
            if (!LabelEnds(text, kTable, label)) {
                if (skip != 1 || !LabelEnds(text, kListing, label)) return false;
                of = BlockType::Code;
            }
        } else if (text.substr(0, 8) == "Listing:") {
            if (!LabelEnds(text, kListing, label)) return false;
            skip = 8;
            of = BlockType::Code;
        } else return false;
        const std::string_view words = text.substr(skip, label.start - skip);
        if (!out.empty() && out.back().type == of && captioned_ != Place(out)) {
            Block owner = std::move(out.back());
            out.pop_back();
            Anchor(label.id, owner, out);
            Caption(label.kind, label.id, words, owner, out);
            out.push_back(std::move(owner));
        } else if (index + 1 < blocks.size() && blocks[index + 1].type == of) {
            Anchor(label.id, block, out);
            Caption(label.kind, label.id, words, block, out);
            // The next block has its caption: one behind it is another's.
            captioned_ = { &out, out.size() + 1 };
            return true;
        } else return false;
        captioned_ = Place(out);
        return true;
    }
    using Spot = std::pair<const void*, size_t>;
    static Spot Place(const std::vector<Block>& out) { return { &out, out.size() }; }

    // ```{#lst:x .python caption="..."}: the parse kept no more of the info string than its line.
    void Fence(Block& block, std::vector<Block>& out) {
        while (line_ < block.sourceLine && offset_ < markdown_.size()) {
            const size_t feed = markdown_.find('\n', offset_);
            offset_ = feed == std::string_view::npos ? markdown_.size() : feed + 1;
            line_++;
        }
        if (line_ != block.sourceLine) return;
        std::string_view line = markdown_.substr(offset_, markdown_.find('\n', offset_) - offset_);
        const size_t indent = line.find_first_not_of(' ');
        if (indent > 3) return;   // code that shows a fence, or an empty line
        line = Trim(line);
        Label label;
        size_t end = 0;
        const size_t open = line.find('{');
        if (line.empty() || (line[0] != '`' && line[0] != '~') || open == std::string_view::npos || !LabelAt(line, open, label, end) ||
            label.kind != kListing) return;
        // ```{#lst:x .python} or ```python {#lst:x}.
        const std::string_view name = AttributeFrom(label.attributes, ".");
        if (!name.empty()) block.codeLanguage = FenceLanguage(name);
        const std::string_view words = Attribute(label.attributes, "caption");
        if (words.empty()) return;
        Anchor(label.id, block, out);
        Caption(kListing, label.id, CurrentPictures() != nullptr ? ShowMarks(words) : std::string(words), block, out);
        captioned_ = { &out, out.size() + 1 };
    }

    void Cells(Block& block);
    void Refer(std::string& text, bool plain);
    struct Reference {
        std::string_view before, id, after;
        std::string key;
        const Target* target;   // null for a name that nothing has
        bool bare, capital;
    };
    const Target* Find(std::string_view text, size_t at, size_t& end, std::string& key, bool& capital) const;
    bool Items(std::string_view group, std::vector<Reference>& items) const;
    void Write(const std::vector<Reference>& items, bool plain, std::string& out) const;
    void Link(std::string& out, std::string_view id, const Target& target, std::string_view shown, bool plain) const {
        if (plain) {
            out += shown;
            return;
        }
        // "!" and a link are an image.
        size_t slashes = 0;
        if (!out.empty() && out.back() == '!') {
            while (slashes + 1 < out.size() && out[out.size() - 2 - slashes] == '\\') slashes++;
            if (slashes % 2 == 0) out.insert(out.size() - 1, 1, '\\');
        }
        out += '[';
        out += shown;
        out += "](";
        if (target.file != file_) {
            // From this file's folder, percent-encoded as BookFileOfLink reads it.
            static constexpr char kHex[] = "0123456789ABCDEF";
            const std::string_view folder = RayoMd::File::ParentOf(path_);
            std::string base(folder.empty() ? std::string_view(".") : folder), to(target.path);
            RayoMd::File::Normalize(base);
            RayoMd::File::Normalize(to);
            for (char c : RayoMd::File::RelativePath(to, base)) {
                if (c == '\\' && kBackslash) c = '/';
                if (IsWordAscii(c) || c == '.' || c == '-' || c == '/') out += c;
                else {
                    out += '%';
                    out += kHex[static_cast<unsigned char>(c) >> 4];
                    out += kHex[static_cast<unsigned char>(c) & 15];
                }
            }
        }
        out += '#';
        out += id;
        out += ')';
    }

    std::string_view markdown_;
    std::string_view space_;
    bool utf8_;
    bool slides_ = false;
    std::string_view path_;
    size_t file_ = 0;
    int shift_ = 0;
    bool shows_ = false;
    std::vector<HeadingNumber> shown_;   // in the order of the headings
    size_t nextShown_ = 0;
    ReferenceFaults* faults_;
    int repeats_ = 0;
    Names names_;
    std::vector<YamlEntry> front_;   // whose text `names_` may view
    int counts_[kKinds] = {};
    int sections_[6] = {};
    bool headings_ = false;   // before the first, a chapter's number is left out
    size_t offset_ = 0;
    uint32_t line_ = 0;
    Spot captioned_{ nullptr, 0 };
    using Targets = std::unordered_map<std::string, Target>;
    Targets targets_;
    Targets claimed_;   // the ids of the anchors, without targets
};

void Pass::Cells(Block& block) {
    TableRows& rows = block.rows;
    bool any = false;
    for (const TableRows::Row row : rows) {
        for (const std::string_view cell : row) any = any || cell.find('@') != std::string_view::npos;
    }
    if (!any) return;
    for (size_t row = 0; row < rows.size(); row++) {
        for (size_t column = 0; column < rows.Columns(); column++) {
            std::string cell(rows[row][column]);
            if (cell.find('@') == std::string::npos) continue;
            Refer(cell, block.hasMath && !rows.HoldsMarkdown());
            if (cell != rows[row][column]) rows.Set(row, column, cell);
        }
    }
}

// A stretch of a text that the inline parser is asked about: written over with a mark it takes for a word or, at
// the end of a group, for a stop, of the same length, so that nothing around it is read in another way.
constexpr char kMark = '\x7F';   // a byte that URLs run over, as they do over '@'
constexpr size_t kMarkBytes = 4;
constexpr size_t kMaxMarks = size_t(1) << 18;

void WriteMark(std::string& text, size_t begin, size_t end, size_t index, char last) {
    std::fill(text.begin() + static_cast<ptrdiff_t>(begin), text.begin() + static_cast<ptrdiff_t>(end), 'x');
    text[begin] = kMark;
    for (size_t k = 1; k < kMarkBytes; k++, index >>= 6) text[begin + k] = static_cast<char>('0' + (index & 63));
    text[end - 1] = last;
}
size_t MarkIndex(std::string_view text, size_t at) {
    size_t index = 0;
    for (size_t k = kMarkBytes; k-- > 1;) index = index << 6 | (at + k < text.size() ? static_cast<size_t>(text[at + k] - '0') & 63 : 0);
    return index;
}

// The formulas "$$ ... $$ {#eq:x}" of a paragraph, where the inline parser reads a formula there.
std::vector<Pass::Named> Pass::NamedFormulas(std::string_view text) {
    std::vector<Named> named;
    if (text.find("$$") == std::string_view::npos || text.find(kMark) != std::string_view::npos) return named;
    std::string marked(text);
    for (size_t at = text.find('{'); at != std::string_view::npos && named.size() < kMaxMarks; at = text.find('{', at + 1)) {
        Label label;
        size_t end = 0;
        if (!LabelAt(text, at, label, end) || label.kind != kEquation) continue;
        size_t close = at;
        while (close > 0 && IsBlank(text[close - 1])) close--;
        if (close < 4 || text.substr(close - 2, 2) != "$$") continue;
        WriteMark(marked, at, end, named.size(), 'x');
        named.push_back({ 0, close - 2, end, label });
    }
    if (named.empty()) return named;
    InlineRuns runs;
    ParseInlineRuns(marked, runs);
    std::vector<Named> read;
    for (size_t index = 1; index < runs.runs.size(); index++) {
        if (runs.runs[index - 1].math != InlineMath::Display || runs.runs[index].math != InlineMath::None || runs.runs[index].code) continue;
        const std::string_view after = Trim(runs.Text(runs.runs[index]));
        if (after.empty() || after[0] != kMark) continue;
        const size_t which = MarkIndex(after, 0);
        if (which >= named.size()) continue;
        Named& formula = named[which];
        formula.open = text.rfind("$$", formula.close - 2);
        if (formula.open != std::string_view::npos && (read.empty() || formula.open >= read.back().end)) read.push_back(formula);
    }
    return read;
}

// What the name after the '@' at text[at] stands for, with `end` behind it, or null. A name that nothing has may
// be one with more behind it, "@fig:a<br>", "@eq:e&nbsp;" or "_@fig:a_".
const Pass::Target* Pass::Find(std::string_view text, size_t at, size_t& end, std::string& key, bool& capital) const {
    end = KeyEnd(text, at + 1, utf8_);
    const auto find = [&](size_t stop) -> const Target* {
        key.assign(text.substr(at + 1, stop - at - 1));
        if (capital) key[0] = static_cast<char>(key[0] + 32);
        const auto found = targets_.find(key);
        return found != targets_.end() ? &found->second : nullptr;
    };
    if (const Target* const target = find(end)) return target;
    size_t less = at + 1 + std::min(text.substr(at + 1, end - at - 1).find_first_of("<&"), end - at - 1);
    while (less > at + 1 && text[less - 1] == '_') less--;
    if (less < end) {
        if (const Target* const target = find(less)) {
            end = less;
            return target;
        }
        find(end);   // its name again, for the warning
    }
    return nullptr;
}

// The references of a group, "[see @fig:a; @tbl:b, p. 3]" with its brackets; false for one that holds other things.
bool Pass::Items(std::string_view group, std::vector<Reference>& items) const {
    const size_t close = group.size() - 1;
    for (size_t at = 1; at <= close;) {
        const size_t end = std::min(group.find(';', at), close);
        const std::string_view part = group.substr(at, end - at);
        size_t sign = part.find('@');
        while (sign != std::string_view::npos && (WordBefore(part, sign, utf8_) || (sign > 0 && part[sign - 1] == '\\'))) sign = part.find('@', sign + 1);
        if (sign == std::string_view::npos) return false;
        Reference item{};
        if (!ReferenceAt(part, sign, utf8_, &item.capital)) return false;
        size_t keyEnd = 0;
        item.target = Find(part, sign, keyEnd, item.key, item.capital);
        item.bare = sign > 0 && part[sign - 1] == '-';
        item.before = Trim(part.substr(0, item.bare ? sign - 1 : sign));
        item.after = part.substr(keyEnd);
        while (!item.after.empty() && IsBlank(item.after.back())) item.after.remove_suffix(1);
        items.push_back(std::move(item));
        at = end + 1;
    }
    return !items.empty();
}

// The references of a group as text. Neighbours of one kind and way are one list: sorted, without doubles, three in a
// row a range.
void Pass::Write(const std::vector<Reference>& items, bool plain, std::string& out) const {
    for (size_t first = 0; first < items.size();) {
        size_t last = first + 1;
        const Reference& lead = items[first];
        const int kind = lead.target->kind;
        while (last < items.size() && items[last].target->kind == kind && items[last].bare == lead.bare &&
            items[last].capital == lead.capital && items[last].before == lead.before) last++;
        if (first > 0) out += ", ";
        const bool several = last - first > 1;
        std::string prefix;
        if (!lead.before.empty()) prefix = lead.before;
        else if (!lead.bare) {
            prefix = several ? names_.many[kind] : names_.one[kind];
            if (lead.capital && !prefix.empty() && prefix[0] >= 'a' && prefix[0] <= 'z') prefix[0] = static_cast<char>(prefix[0] - 32);
        }
        if (!prefix.empty()) prefix += lead.before.empty() ? space_ : std::string_view(" ");
        if (!several) {
            Link(out, lead.key, *lead.target, prefix + Shown(*lead.target, plain), plain);
            out += lead.after;
        } else {
            out += prefix;
            Pairs order;
            for (size_t at = first; at < last; at++) order.emplace_back(items[at].target->order, at);
            std::sort(order.begin(), order.end());
            std::vector<const Reference*> list;
            for (const auto& [number, at] : order) {
                const Reference& item = items[static_cast<size_t>(at)];
                if (list.empty() || list.back()->target != item.target || list.back()->after != item.after) list.push_back(&item);
            }
            for (size_t at = 0; at < list.size();) {
                size_t run = at;
                while (run + 1 < list.size() && list[run]->after.empty() && list[run + 1]->after.empty() &&
                    list[run + 1]->target->step == list[run]->target->step &&
                    list[run + 1]->target->order == list[run]->target->order + list[run]->target->step) run++;
                if (at > 0) out += ", ";
                Link(out, list[at]->key, *list[at]->target, Shown(*list[at]->target, plain), plain);
                out += list[at]->after;
                at++;
                if (run > at) {
                    out += '-';
                    Link(out, list[run]->key, *list[run]->target, Shown(*list[run]->target, plain), plain);
                    at = run + 1;
                }
            }
        }
        first = last;
    }
}

// Writes the references in `text`, inline Markdown, or with `plain` text that was made plain, which holds formulas
// between kMathTextOpen and kMathTextClose. Which '@' stand in the text and not in code, a formula, a tag or a link's
// target is what the inline parser says: it reads the text with a mark over each reference.
void Pass::Refer(std::string& text, bool plain) {
    if (text.find('@') == std::string::npos || text.find(kMark) != std::string::npos) return;
    const std::string_view in = text;
    Pairs aside;   // code, or formulas of plain text
    if (!plain) aside = CodeSpans(in);
    else {
        for (size_t at = in.find(kMathTextOpen); at != std::string_view::npos; at = in.find(kMathTextOpen, at)) {
            const size_t close = in.find(kMathTextClose, at);
            aside.emplace_back(at, close == std::string_view::npos ? in.size() : close + 1);
            at = static_cast<size_t>(aside.back().second);
        }
    }
    // Calls visit(at) at each place outside of those, which returns how many bytes it took.
    const auto walk = [&](const auto& visit) {
        size_t span = 0;
        for (size_t at = 0; at < in.size();) {
            while (span < aside.size() && aside[span].second <= at) span++;
            at = span < aside.size() && aside[span].first <= at ? static_cast<size_t>(aside[span].second) : at + visit(at);
        }
    };
    // Where each '[' ends, in one walk, and whether it can be a group: an '@' stands in it, and in no bracket in it,
    // so that no byte is read for two groups.
    struct Bracket {
        size_t begin, end;   // end 0: none
        bool sign, inner;
    };
    std::vector<Bracket> brackets;
    std::vector<size_t> open;
    walk([&](size_t at) -> size_t {
        const char c = in[at];
        if (c == '\\' && !plain) return 2;
        if (c == '[') {
            open.push_back(brackets.size());
            brackets.push_back({ at, 0, false, false });
        }
        if (open.empty()) return 1;
        Bracket& last = brackets[open.back()];
        if (c == '@') last.sign = true;
        else if (c == ']') {
            last.end = at;
            open.pop_back();
            if (!open.empty()) brackets[open.back()].inner |= last.sign || last.inner;
        }
        return 1;
    });

    enum Shown : uint8_t { kNot, kPlain, kLink };
    enum Form : uint8_t { kOne, kGroup, kEscaped };
    struct Mark {
        size_t begin, end;
        Form form;
        bool inLink;
        Shown shown;
    };
    std::vector<Mark> marks;
    size_t bracket = 0, linkEnd = 0;
    bool address = false;   // in plain text, behind a "://" and no blank yet
    walk([&](size_t at) -> size_t {
        const char c = in[at];
        if (marks.size() >= kMaxMarks) return in.size() - at;
        if (plain) address = !IsBlank(c) && (address || in.compare(at, 3, "://") == 0);
        if (address) return 1;
        const auto add = [&](size_t end, Form form) {
            marks.push_back({ at, end, form, at < linkEnd, plain ? kPlain : kNot });
            return end - at;
        };
        bool capital = false;
        if (c == '\\') {
            if (at + 1 < in.size() && in[at + 1] == '@' && ReferenceAt(in, at + 1, utf8_, &capital)) return add(KeyEnd(in, at + 2, utf8_), kEscaped);
            return plain ? 1 : 2;
        }
        if (c == '[') {
            while (bracket + 1 < brackets.size() && brackets[bracket].begin < at) bracket++;
            const auto [begin, close, sign, inner] = brackets[bracket];
            if (begin != at || close == 0) return 1;
            if (!plain && close + 1 < in.size() && in[close + 1] == '(') {
                linkEnd = std::max(linkEnd, close);
                return 1;
            }
            std::vector<Reference> items;
            return sign && !inner && Items(in.substr(begin, close + 1 - begin), items) ? add(close + 1, kGroup) : 1;
        }
        if (c != '@' || WordBefore(in, at, utf8_) || !ReferenceAt(in, at, utf8_, &capital)) return 1;
        std::string key;
        size_t end = 0;
        Find(in, at, end, key, capital);
        return add(end, kOne);
    });
    if (marks.empty()) return;
    if (!plain) {
        std::string marked = text;
        for (size_t index = 0; index < marks.size(); index++) {
            WriteMark(marked, marks[index].begin, marks[index].end, index, marks[index].form == kGroup ? '.' : 'x');
        }
        InlineRuns runs;
        ParseInlineRuns(marked, runs);
        for (const InlineRun& run : runs.runs) {
            // Not in code or a formula, nor in an address that is its own link.
            if (!HoldsText(run.math) || run.code || (run.math == InlineMath::None && runs.Url(run).find(kMark) != std::string_view::npos)) continue;
            const std::string_view shown = runs.Text(run);
            for (size_t at = shown.find(kMark); at != std::string_view::npos; at = shown.find(kMark, at + 1)) {
                const size_t index = MarkIndex(shown, at);
                if (index < marks.size()) {
                    marks[index].shown = run.urlBegin == run.urlEnd && run.math == InlineMath::None && !marks[index].inLink ? kLink : kPlain;
                }
            }
        }
    }
    std::string out;
    out.reserve(in.size() + marks.size() * 24);
    size_t done = 0;
    for (const Mark& mark : marks) {
        if (mark.shown == kNot) continue;
        const std::string_view typed = in.substr(mark.begin, mark.end - mark.begin);
        out += in.substr(done, mark.begin - done);
        done = mark.end;
        if (mark.form == kEscaped) {
            out += typed.substr(1);
            continue;
        }
        std::vector<Reference> items;
        if (mark.form == kGroup) Items(typed, items);
        else {
            Reference item{};
            size_t end = 0;
            KindAt(typed, 1, &item.capital);
            item.target = Find(typed, 0, end, item.key, item.capital);
            items.push_back(std::move(item));
        }
        // One unknown among them: all stays as typed, for a citation processor or the reader.
        bool known = true;
        for (const Reference& item : items) {
            if (item.target != nullptr) continue;
            Miss(item.key);
            known = false;
        }
        if (known) Write(items, mark.shown == kPlain, out);
        else out += typed;
    }
    out += in.substr(done);
    text = std::move(out);
}

// Whether a text ends as "![a](b){#fig:x}" does, or starts with a formula that may have a name behind it.
RAYOMD_HOT_INLINE bool MayHoldLabel(const std::string& text) {
    const size_t size = text.size();
    const char* const bytes = text.data();   // ends with a 0 byte
    return bytes[size - (size != 0)] == '}' || bytes[0] == '$';
}

// Whether a text that may hold a label does. With kMarks, of a build whose emoji are marks (emoji.h), one that starts with an emoji
// starts with no formula.
template <bool kMarks>
RAYOMD_HOT_INLINE bool Holds(const std::string& text) {
    if (kMarks && text.back() != '}' && EmojiMarkEnd(text, 0) != 0) return false;
    return HoldsLabel(text);
}

// Whether a block has a name. Every document pays for this: a few instructions a block.
template <bool kMarks>
bool HasLabel(const Block* block, const Block* end, size_t depth) {
    for (; block != end; block++) {
        if (block->type == BlockType::Paragraph) {   // these have no children
            if (MayHoldLabel(block->text) && Holds<kMarks>(block->text)) return true;
        } else if (block->type == BlockType::Heading) {
            if (block->task != 0) return true;
        } else if (block->type == BlockType::Code) {
            if (block->codeLanguage == kNamedCode) return true;
        } else if (block->type == BlockType::MathBlock) {
            Label label;
            if (LabelEnds(block->text, kEquation, label)) return true;
        } else {
            if (MayHoldLabel(block->text) && block->type <= BlockType::Numbered && Holds<kMarks>(block->text)) return true;
            if (!block->children.empty() && depth < kMaxNesting &&
                HasLabel<kMarks>(block->children.data(), block->children.data() + block->children.size(), depth + 1)) return true;
        }
    }
    return false;
}

} // namespace

bool NamesCrossReferences(const std::vector<Block>& blocks, std::string_view markdown) {
    // Of a short note, a look for a brace costs less than one at each block; one it embeds may have it.
    if (markdown.size() < 4096 && std::memchr(markdown.data(), '}', markdown.size()) == nullptr && !EmbedsActive()) return false;
    return (CurrentPictures() != nullptr ? HasLabel<true> : HasLabel<false>)(blocks.data(), blocks.data() + blocks.size(), 0);
}

size_t SectionName(std::string_view markdown) {
    Label label;
    if (!LabelEnds(markdown, kSection, label) || (label.start > 0 && markdown[label.start - 1] == '\\')) return std::string_view::npos;
    for (const auto& [begin, end] : CodeSpans(markdown)) {
        if (begin <= label.start && label.start < end) return std::string_view::npos;
    }
    return label.start;
}

void CrossReference(std::vector<Block>& blocks, Footnotes& notes, std::string_view markdown, bool utf8, const PdfOptions& options) {
    Pass pass(markdown, utf8, options.referenceFaults);
    if (options.numberHeadings > 0) {
        for (Block& block : blocks) Pass::Uncount(block);
        pass.Show(NumberHeadings(blocks, options.numberHeadings));
    }
    pass.Name(blocks, 0);
    pass.Refer(blocks, 0);
    pass.Refer(notes.notes, 0);
}

void CrossReferenceSlides(std::vector<Block>& blocks, Footnotes& notes, std::string_view text, std::string_view markdown,
    const PdfOptions& options) {
    if (!NamesCrossReferences(blocks, text)) return;
    Pass pass(markdown, true, options.referenceFaults);
    pass.Slides(text);
    pass.Name(blocks, 0);
    pass.Refer(blocks, 0);
    pass.Refer(notes.notes, 0);
}

void CrossReferenceBook(const std::vector<BookChapter>& chapters, const std::vector<std::string>* texts,
    const std::vector<std::string>& titles, std::vector<std::vector<Block>>& blocks, std::vector<Footnotes>& notes, bool utf8,
    const PdfOptions& options) {
    const auto text = [&](size_t file) -> const std::string& { return texts != nullptr ? (*texts)[file] : chapters[file].markdown; };
    size_t first = chapters.size();
    bool names = false;
    for (size_t file = chapters.size(); file-- > 0;) {
        if (chapters[file].part) continue;
        first = file;
        names = names || NamesCrossReferences(blocks[file], text(file));
    }
    if (!names) return;
    Pass pass(text(first), utf8, options.referenceFaults);
    if (options.numberHeadings > 0) {
        std::vector<BookContentsFile> listed(chapters.size());
        for (size_t file = 0; file < chapters.size(); file++) {
            for (Block& block : blocks[file]) Pass::Uncount(block);
            listed[file] = { chapters[file].part ? nullptr : &blocks[file], &titles[file], std::max(0, chapters[file].depth) };
        }
        pass.Show(NumberBookHeadings(listed, options.numberHeadings));
    }
    // Every file's names, then the references, which may stand before what they name.
    for (const bool refers : { false, true }) {
        for (size_t file = 0; file < chapters.size(); file++) {
            if (chapters[file].part) continue;
            pass.Begin(text(file), file, std::max(0, chapters[file].depth), chapters[file].path);
            if (!refers) {
                pass.Name(blocks[file], 0);
                continue;
            }
            pass.Refer(blocks[file], 0);
            pass.Refer(notes[file].notes, 0);
        }
    }
}

} // namespace TinyPdf::Internal
