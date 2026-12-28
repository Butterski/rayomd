// SPDX-License-Identifier: Apache-2.0

#include "crossref.h"

#include "book.h"
#include "contents.h"
#include "embeds.h"
#include "front_matter.h"
#include "html.h"
#include "inline_markdown.h"
#include "label.h"
#include "math_layout.h"
#include "math_plain.h"
#include "../common/text_utils.h"

// For a viewer that edits (docx.h's BuildDocxEntriesWithSource) the walks note what they made of what; the command lines have
// none of it.
#ifdef RAYOMD_VIEWER
#include "export_shared.h"
#include "reference_trace.h"
#define RAYOMD_TYPED(statement) statement
#else
#define RAYOMD_TYPED(statement)
#endif

#include <algorithm>
#include <iterator>
#include <unordered_map>
#include <utility>

// Two walks over the blocks (Run, at the end): Naming numbers what has a label and collects the names, Referring then
// writes the references, which may stand before what they name.

namespace TinyPdf::Internal {

namespace {

constexpr size_t kNone = std::string_view::npos;
constexpr size_t kMaxFaults = 20;   // names a warning lists

bool IsBlank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
std::string_view Trim(std::string_view s) {
    while (!s.empty() && IsBlank(s.front())) s.remove_prefix(1);
    while (!s.empty() && IsBlank(s.back())) s.remove_suffix(1);
    return s;
}

// The words of captions and references: these, or what the front matter has.
struct Words {
    explicit Words(std::string_view markdown);

    std::string_view titles[Label::None] = { "Figure", "Table", "", "Listing", "" };
    std::string_view delim = ":";
    std::string_view one[Label::None] = { "fig.", "tbl.", "eq.", "lst.", "sec." };
    std::string_view many[Label::None] = { "figs.", "tbls.", "eqns.", "lsts.", "secs." };
    bool chapters = false;

private:
    std::vector<YamlEntry> front;   // whose values the words may be
};

Words::Words(std::string_view markdown) {
    if (markdown.substr(0, 3) == "\xEF\xBB\xBF") markdown.remove_prefix(3);
    if (markdown.substr(0, 3) != "---") return;
    const size_t start = markdown.find('\n');
    const size_t end = start != kNone ? markdown.find("\n---", start) : kNone;
    if (end == kNone) return;
    front = YamlEntries(markdown.substr(start + 1, end - start), false);
    static constexpr char kTitles[Label::None][13] = { "figureTitle", "tableTitle", "", "listingTitle", "" };
    static constexpr char kPrefixes[Label::None][10] = { "figPrefix", "tblPrefix", "eqnPrefix", "lstPrefix", "secPrefix" };
    for (const YamlEntry& entry : front) {
        const std::string_view key = entry.key, value = entry.value;
        if (key == "titleDelim") delim = value;
        else if (key == "chapters") chapters = value == "true";
        for (int kind = 0; kind < Label::None && !key.empty(); kind++) {
            if (key == kTitles[kind]) titles[kind] = value;
            if (key != kPrefixes[kind]) continue;
            // A list's items come joined by ", ": the first is for one, the last for several.
            const size_t comma = entry.list ? value.find(", ") : kNone;
            one[kind] = value.substr(0, comma);
            many[kind] = comma == kNone ? value : value.substr(comma + 2);
        }
    }
}

// A document or a file of a book.
struct File {
    std::vector<Block>& blocks;
    std::vector<Block>& notes;
    std::string_view path{};   // in the book
    int shift = 0;             // the levels its headings move down in the book
};

// What a name stands for.
struct Target {
    Label::Kind kind = Label::None;
    std::string number{};   // as references show it
    bool words = false;     // and that is text: of a heading without a number, or a formula's own \tag
    uint64_t order = 0;     // among those of its kind
    uint64_t step = 0;      // to the order of the number that follows this one
    const File* file = nullptr;
};

// What both walks know.
struct Names {
    const Words words;
    const bool utf8;
    const bool slides;   // whose headings are still Markdown (SlideTextScope)
    ReferenceFaults* faults;
    std::unordered_map<std::string, Target> targets{};

    std::string_view Space() const { return utf8 ? "\xC2\xA0" : "\xA0"; }
    static void Tell(std::vector<std::string>& list, std::string_view name) {
        if (list.size() < kMaxFaults && std::find(list.begin(), list.end(), name) == list.end()) list.emplace_back(name);
    }
};

// The inline parser is asked what stands where: it reads a copy of the text with marks over the stretches in question, each
// of the stretch's length and taken for a word, or, at a group's end, for one and a stop, so that nothing around it is read
// in another way.
constexpr char kMark = '\x7F';   // a byte that URLs run over, as they do over '@'
constexpr size_t kMarkBytes = 4;   // with the number of the stretch, six bits a byte; no stretch is shorter
constexpr size_t kMaxMarks = size_t(1) << 6 * (kMarkBytes - 1);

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

// ---- Naming ----

// Numbers what has a label: an anchor goes before it, a caption beside it, and its name into Names::targets.
class Naming {
public:
    // `shown`: the numbers of --number-headings, null without it; taken before any block moves, as they go by the
    // headings' addresses.
    Naming(Names& names, const std::vector<HeadingNumber>* shown) : names_(names), shown_(shown) {}

    void Number(const File& file) {
        file_ = &file;
        Number(file.blocks);
    }

private:
    using Blocks = std::vector<Block>;

    void Number(Blocks& blocks) {
        Blocks out;
        out.reserve(blocks.size() + 8);
        size_t captioned = 0;   // the size of `out` with a table or code at its end that has its caption
        for (size_t index = 0; index < blocks.size(); index++) {
            Block& block = blocks[index];
            switch (block.type) {
            case BlockType::Heading:
                Heading(block, out);
                break;
            case BlockType::MathBlock:
                if (block.task != 0) Equation(block, out);
                break;
            case BlockType::Paragraph:
                if (Paragraph(blocks, index, out, captioned)) continue;
                break;
            case BlockType::Bullet:
            case BlockType::Numbered:
                Item(block);
                break;
            case BlockType::Anchor:
                if (block.task == 0) break;
                index += Listing(blocks, index, out, captioned);
                continue;
            default:
                break;
            }
            if (!block.children.empty()) Number(block.children);
            out.push_back(std::move(block));
        }
        blocks = std::move(out);
    }

    // A block of the lines and in the way of `like`. Anchors and captions have no lines, so that a
    // source map finds what they stand by, but on slides, which take blocks by their lines.
    Block Made(BlockType type, const Block& like, std::string_view text, bool lines = true) const {
        Block block;
        block.type = type;
        block.text = text;
        block.way = like.way;
        if (names_.slides || lines) {
            block.sourceLine = like.sourceLine;
            block.sourceLines = like.sourceLines;
        }
        return block;
    }

    // The place of `name`, which stands for `target`. The second of a name gets another id, as an id stands for one place;
    // references go to the first.
    void Anchor(std::string_view name, Target&& target, const Block& like, Blocks& out, int kind) {
        target.file = file_;
        Block& anchor = out.emplace_back(Made(BlockType::Anchor, like, name, false));
        anchor.way = 0;
        anchor.number = kind;
        if (names_.targets.try_emplace(anchor.text, std::move(target)).second) return;
        if (names_.faults != nullptr) Names::Tell(names_.faults->repeated, name);
        anchor.text += "--" + std::to_string(++repeats_);
    }

    // The next of a kind.
    Target Numbered(Label::Kind kind) {
        Target target;
        target.kind = kind;
        target.order = static_cast<uint64_t>(++counts_[kind]);
        target.step = 1;
        if (names_.words.chapters && headings_) {
            target.number = std::to_string(sections_[0]) + '.';
            target.order |= static_cast<uint64_t>(sections_[0] + 1) << 32;
        }
        target.number += std::to_string(counts_[kind]);
        return target;
    }

    // The anchor and the caption, "Figure 1: words", with `picture` between them; what else has a caption stands under it.
    // `words` lie in the text of `said`.
    void Caption(std::string_view name, Label::Kind kind, std::string_view words, [[maybe_unused]] const Block& said, const Block& like,
        Blocks& out, Block* picture = nullptr) {
        Target target = Numbered(kind);
        const std::string number = target.number;
        Anchor(name, std::move(target), like, out, kCaptionedAnchor);
        if (picture != nullptr) out.push_back(std::move(*picture));
        Block& caption = out.emplace_back(Made(BlockType::Paragraph, like, names_.words.titles[kind], false));
        caption.text += names_.Space();
        caption.text += number;
        caption.text += names_.words.delim;
        caption.text += ' ';
        words = Trim(words);
        caption.text += words;
        RAYOMD_TYPED(Note(caption.text, words, said, said.type == BlockType::Anchor ? ReferenceTrace::Typed::Listing : ReferenceTrace::Typed::Caption);)
        // On slides a table and code stand where the theme has its text.
        caption.align = names_.slides && kind != Label::Figure ? 0 : 2;
    }

    void Heading(Block& block, Blocks& out) {
        std::string_view shown;
        if (shown_ != nullptr && nextShown_ < shown_->size() && (*shown_)[nextShown_].heading == block.text.data()) shown = (*shown_)[nextShown_++].number;
        const Label label = block.task != 0 ? LabelEnds(block.text) : Label();
        int level = 0;
        if (block.task != kUnnumbered) {
            block.task = 0;
            level = std::min(std::clamp(block.level, 1, kLevels) + file_->shift, kLevels);
            sections_[level - 1]++;
            std::fill(sections_ + level, sections_ + kLevels, 0);
            if ((level == 1 || !headings_) && names_.words.chapters) std::fill(counts_, counts_ + Label::None, 0);
            headings_ = true;
        }
        // One of nothing but its label has no place that a link could show.
        const std::string_view words = Trim(std::string_view(block.text).substr(0, label.begin));
        if (label.kind != Label::Section || words.empty()) return;
        Target target;
        target.kind = Label::Section;
        target.step = 1;
        // Ten bits a level.
        for (int l = 0; l < kLevels; l++) {
            target.order <<= 10;
            if (l >= level) {
                target.step <<= 10;
                continue;
            }
            target.order |= static_cast<uint64_t>(std::min(sections_[l], 1023));
            if (shown_ == nullptr) target.number += (l > 0 ? "." : "") + std::to_string(sections_[l]);
        }
        if (shown_ != nullptr) target.number = shown;
        // A heading without a number goes by its words.
        if (target.number.empty()) {
            target.words = true;
            ForEachMathTextSegment(words, [&](std::string_view part, bool math) {
                if (!math || part[0] != kNoteMark) target.number += part;
            });
        }
        Anchor(label.name, std::move(target), block, out, kNamedAnchor);
        block.text.resize(static_cast<size_t>(words.data() + words.size() - block.text.data()));
    }

    // Whether the paragraph's place is taken: by a figure, by formulas and the text around them, or by its table's or code's
    // caption.
    bool Paragraph(Blocks& blocks, size_t index, Blocks& out, size_t& captioned) {
        const Block& block = blocks[index];
        const std::string_view text = block.text;
        const Label label = LabelEnds(text);
        if (text.find('{') != kNone && FigureOrFormulas(block, label, out)) return true;
        // "Table: caption {#tbl:x}" or ": caption {#tbl:x}" after or before its table, "Listing: caption {#lst:x}" by its code.
        const bool table = label.kind == Label::Table;
        const std::string_view word = text.substr(0, text.find(':'));
        const bool caption = (table && (word == "Table" || word == "table" || word.empty())) ||
            (label.kind == Label::Listing && (word == "Listing" || word.empty()));
        const std::string_view words = caption ? text.substr(word.size() + 1, label.begin - word.size() - 1) : std::string_view();
        const BlockType of = table ? BlockType::Table : BlockType::Code;
        if (caption && !out.empty() && out.back().type == of && captioned != out.size()) {
            Block owner = std::move(out.back());
            out.pop_back();
            Caption(label.name, label.kind, words, block, owner, out);
            out.push_back(std::move(owner));
            captioned = out.size();
            return true;
        }
        if (index + 1 == blocks.size()) return false;
        Block& next = blocks[index + 1];
        if (next.type == BlockType::Anchor && next.task != 0) {
            // A listing with a name of its own takes the words: not those behind it, then.
            const std::string_view given = ListingWords(block);
            if (given.empty()) return false;
            next.text.resize(next.text.find(' ') + 1);
            next.text += given;
            next.task = 2;
            return true;
        }
        if (!caption || next.type != of) return false;
        Caption(label.name, label.kind, words, block, block, out);
        captioned = out.size() + 1;
        return true;
    }

    // ```{#lst:x .python caption="..."}: the parser's anchor before the code (NoteListing), the name, a blank and the caption.
    // As in pandoc-crossref a caption paragraph beside it gives the words instead, all behind the colon, and the listing keeps
    // its name; one with neither has no number. Returns how many blocks after the anchor are done with.
    size_t Listing(Blocks& blocks, size_t index, Blocks& out, size_t& captioned) {
        const Block& noted = blocks[index];
        const std::string_view text = noted.text;
        const size_t blank = text.find(' ');
        const std::string_view after = noted.task == 1 && index + 2 < blocks.size() ? ListingWords(blocks[index + 2]) : std::string_view();
        // Those of the paragraph before it stand in the anchor already (Paragraph).
        const Block& said = !after.empty() ? blocks[index + 2] : noted.task == 2 ? blocks[index - 1] : noted;
        const std::string_view words = !after.empty() ? after : noted.task == 2 ? ListingWords(said) : text.substr(blank + 1);
        if (!words.empty()) Caption(text.substr(0, blank), Label::Listing, words, said, noted, out);
        out.push_back(std::move(blocks[index + 1]));
        if (!words.empty()) captioned = out.size();
        return after.empty() ? 1 : 2;
    }
    // The words of a paragraph "Listing: words" or ": words", unless they name a table.
    static std::string_view ListingWords(const Block& block) {
        const std::string_view text = block.text;
        const size_t colon = text.substr(0, 1) == ":" ? 0 : 7;
        if (block.type != BlockType::Paragraph || (colon != 0 && text.substr(0, 8) != "Listing:")) return {};
        if (colon + 1 >= text.size() || !IsBlank(text[colon + 1]) || LabelEnds(text).kind == Label::Table) return {};
        return Trim(text.substr(colon + 1));
    }

    // An item's first paragraph is its text, not a child: a figure or formula there becomes one.
    void Item(Block& item) {
        Blocks made;
        if (item.text.find('{') == std::string::npos || !FigureOrFormulas(item, LabelEnds(item.text), made)) return;
        auto from = made.begin();
        item.text = from->type == BlockType::Paragraph ? std::move((from++)->text) : std::string();
        item.children.insert(item.children.begin(), std::make_move_iterator(from), std::make_move_iterator(made.end()));
    }

    // The blocks for the text of `block`, a paragraph or an item that ends with `label`, if it is a figure or has formulas with
    // a label.
    bool FigureOrFormulas(const Block& block, const Label& label, Blocks& out) {
        return (label.kind == Label::Figure && Figure(block, label, out)) || Formulas(block, out);
    }

    // "![caption](file){#fig:x width=50%}" alone, or the same in a link.
    bool Figure(const Block& block, const Label& label, Blocks& out) {
        const std::string_view text = block.text;
        std::string alt;
        ImageSource source;
        std::string_view caption;
        if (text[0] == '!') {
            // The caption is Markdown and may hold links, which an image's alt text may not: it goes to the last "](".
            const size_t close = text.rfind("](", label.begin);
            if (close == kNone || close < 2 || text[1] != '[') return false;
            caption = text.substr(2, close - 2);
            std::string image = "![";
            image += text.substr(close, label.begin - close);
            if (!IsOneText(caption) || ParseImageAt(image, 0, alt, source) != image.size()) return false;
            alt = StripInlineMarkdown(WithoutNotes(caption));
        } else {
            if (text[0] != '[' || ParseImageAt(text, 0, alt, source) != label.begin) return false;
            const size_t open = text.find("![") + 2;
            caption = text.substr(open, text.find("](", open) - open);
        }
        Html::SetImageSize(source, label.Value("width"), label.Value("height"), true);
        Block image = Made(BlockType::Image, block, Typed(alt));
        RAYOMD_TYPED(if (!image.text.empty()) Note(image.text, text, block, ReferenceTrace::Typed::Part);)
        image.align = 2;
        image.image = std::make_unique<ImageSource>(std::move(source));
        if (block.type == BlockType::Paragraph) KeepImageBase(*image.image, static_cast<uint32_t>(block.number));
        Caption(label.name, Label::Figure, caption, block, block, out, &image);
        return true;
    }
    // Whether no bracket ends in a caption that did not begin there, as one between two images would.
    static bool IsOneText(std::string_view caption) {
        const std::vector<Span> code = CodeSpans(caption);
        size_t span = 0;
        for (size_t at = 0, depth = 0; at < caption.size(); at++) {
            while (span < code.size() && code[span].end <= at) span++;
            if (span < code.size() && code[span].begin <= at) at = code[span].end - 1;
            else if (caption[at] == '\\') at++;
            else if (caption[at] == '[') depth++;
            else if (caption[at] == ']' && depth-- == 0) return false;
        }
        return true;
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
    // An alternative text with the emoji that were typed: the caption shows them.
    std::string Typed(const std::string& alt) const {
        if (CurrentPictures() == nullptr) return alt;
        if (names_.utf8) return TypedText(alt);
        std::string typed;
        RayoMd::Text::TranscodeToWinAnsiLossy(TypedText(RayoMd::Text::WinAnsiToUtf8(alt)), typed);
        return typed;
    }

    // A formula of a text, from the "$$" at `open` to the "$$" at `close`, and its label.
    struct Formula {
        size_t open, close;
        Label label;
    };
    // The formulas "$$ ... $$ {#eq:x}" of a text, where the inline parser reads a formula there.
    static std::vector<Formula> FormulasOf(std::string_view text) {
        std::vector<Formula> labels, read;
        std::string marked;
        for (size_t at = text.find('{'); at != kNone && labels.size() < kMaxMarks; at = text.find('{', at + 1)) {
            const Label label = LabelAt(text, at);
            if (label.kind != Label::Equation) continue;
            size_t close = at;
            while (close > 0 && IsBlank(text[close - 1])) close--;
            if (close < 4 || text.substr(close - 2, 2) != "$$") continue;
            if (labels.empty()) marked = text;
            WriteMark(marked, label.begin, label.end, labels.size(), 'x');
            labels.push_back({ 0, close - 2, label });
        }
        if (labels.empty() || text.find(kMark) != kNone) return read;
        ScratchRuns scratch;
        InlineRuns& runs = scratch.Runs();
        ParseInlineRuns(marked, runs);
        for (size_t index = 1; index < runs.runs.size(); index++) {
            if (runs.runs[index - 1].math != InlineMath::Display || runs.runs[index].math != InlineMath::None || runs.runs[index].code) continue;
            const std::string_view after = Trim(runs.Text(runs.runs[index]));
            if (after.empty() || after[0] != kMark) continue;
            const size_t which = MarkIndex(after, 0);
            if (which >= labels.size()) continue;
            Formula& formula = labels[which];
            formula.open = text.rfind("$$", formula.close - 2);
            if (formula.open != kNone && (read.empty() || formula.open >= read.back().label.end)) read.push_back(formula);
        }
        return read;
    }
    // Each such formula leaves its text as a display formula.
    bool Formulas(const Block& block, Blocks& out) {
        const std::vector<Formula> formulas = FormulasOf(block.text);
        if (formulas.empty()) return false;
        const std::string_view text = block.text;
        // Each part is noted with the whole text: not those of a paragraph of many.
        RAYOMD_TYPED(const bool noted = formulas.size() <= 16;)
        const auto rest = [&](std::string_view part) {
            part = Trim(part);
            if (part.empty()) return;
            out.emplace_back(Made(BlockType::Paragraph, block, part)).align = block.align;
            RAYOMD_TYPED(if (noted) Note(part, part, block, ReferenceTrace::Typed::Part);)
        };
        size_t done = 0;
        for (const Formula& formula : formulas) {
            rest(text.substr(done, formula.open - done));
            std::string tex(Trim(text.substr(formula.open + 2, formula.close - formula.open - 2)));
            Anchor(formula.label.name, Tagged(tex), block, out, kNamedAnchor);
            out.emplace_back(Made(BlockType::MathBlock, block, tex));
            RAYOMD_TYPED(if (noted) Note(tex, text.substr(formula.open, formula.label.end - formula.open), block, ReferenceTrace::Typed::Part);)
            done = formula.label.end;
        }
        rest(text.substr(done));
        return true;
    }
    // "$$", lines and "$$ {#eq:x}": the label stands behind the TeX (NoteFormula).
    void Equation(Block& block, Blocks& out) {
        block.task = 0;
        const Label label = LabelEnds(block.text);
        std::string tex(Trim(std::string_view(block.text).substr(0, label.begin)));
        Anchor(label.name, Tagged(tex), block, out, kNamedAnchor);
        block.text = std::move(tex);
    }
    // The target of a formula, which gets its number, or has one of its own in a \tag.
    Target Tagged(std::string& tex) {
        size_t own = tex.find("\\tag");
        if (own != std::string::npos) own += tex.compare(own + 4, 1, "*") == 0 ? 5u : 4u;
        if (own < tex.size() && tex[own] == '{') {
            size_t close = own;
            for (int depth = 0; close < tex.size(); close++) {
                if (tex[close] == '\\') close++;
                else if (tex[close] == '{') depth++;
                else if (tex[close] == '}' && --depth == 0) break;
            }
            Target target;
            target.kind = Label::Equation;
            target.number = TagText(tex.substr(own + 1, close - own - 1));
            target.words = true;
            target.order = uint64_t{ 1 } << 62 | names_.targets.size() * 2;   // next to no other
            target.step = 1;
            return target;
        }
        Target target = Numbered(Label::Equation);
        // On a line of its own behind a comment.
        tex += tex.find('%') == std::string::npos ? " \\tag{" : "\n\\tag{";
        tex += target.number + '}';
        return target;
    }
    // What a \tag shows, TeX in text, as text: "\text{A}" and "$x$" as "A" and "x".
    std::string TagText(std::string tex) const {
        if (tex.find_first_of("$\\") == std::string::npos) return tex;
        tex.erase(std::remove(tex.begin(), tex.end(), '$'), tex.end());
        std::string shown;
        AppendPlainMath(shown, tex);
        const bool ascii = std::all_of(shown.begin(), shown.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; });
        return names_.utf8 || ascii ? shown : tex;
    }

#ifdef RAYOMD_VIEWER
    // The block's text `written` shows `words`, a part of the text of `said`, at its end; a formula is not its TeX.
    void Note(std::string_view written, std::string_view words, const Block& said, ReferenceTrace::Typed::Kind kind) const {
        if (trace_ == nullptr) return;
        ReferenceTrace::Typed typed;
        typed.kind = kind;
        typed.text = said.text;
        typed.begin = static_cast<size_t>(words.data() - said.text.data());
        typed.end = typed.begin + words.size();
        if (written.size() >= words.size() && written.substr(written.size() - words.size()) == words && !words.empty()) {
            typed.pieces.push_back({ static_cast<uint32_t>(written.size() - words.size()), static_cast<uint32_t>(words.size()),
                static_cast<uint32_t>(typed.begin), static_cast<uint32_t>(words.size()), true });
        }
        typed.line = said.sourceLine;
        typed.lines = said.sourceLines;
        trace_->Note(written, std::move(typed));
    }
    ReferenceTrace* const trace_ = ReferenceTrace::Current();
#endif

    static constexpr int kLevels = 6;

    Names& names_;
    const std::vector<HeadingNumber>* const shown_;   // in the order of the headings
    size_t nextShown_ = 0;
    const File* file_ = nullptr;
    int counts_[Label::None] = {};
    int sections_[kLevels] = {};
    bool headings_ = false;   // before the first, a chapter's number is left out
    int repeats_ = 0;
};

// ---- Referring ----

// Writes the references. Which '@' stand in the text and not in code, a formula, a tag or a link's target is what the inline
// parser says. The buffers are kept from text to text.
class Referring {
public:
    explicit Referring(const Names& names) : names_(names) {}

    void Write(const File& file) {
        file_ = &file;
        Write(file.blocks);
        Write(file.notes);
        RAYOMD_TYPED(NoteBodies(file.notes);)
    }

#ifdef RAYOMD_VIEWER
    // ReferenceTrace::Write's.
    void Write(std::string& text, std::vector<InlinePiece>& pieces, bool plain) {
        tracing_ = true;
        pieces_.clear();
        Write(text, plain);
        pieces.swap(pieces_);
    }
#endif

private:
    void Write(std::vector<Block>& blocks) {
        for (Block& block : blocks) {
            if (block.type == BlockType::Code || block.type == BlockType::MathBlock || block.type == BlockType::Anchor) continue;
            // Headings, an image's alternative text and cells with formulas are plain text by now.
            Write(block.text, (block.type == BlockType::Heading && !names_.slides) || block.type == BlockType::Image || block.hasMath);
            if (block.type == BlockType::Table) Cells(block);
            Write(block.children);
        }
    }

    void Cells(Block& block) {
        TableRows& rows = block.rows;
        for (size_t row = 0; row < rows.size(); row++) {
            for (size_t column = 0; column < rows.Columns(); column++) {
                if (rows[row][column].find('@') == kNone) continue;
                std::string cell(rows[row][column]);
                Write(cell, block.hasMath && !rows.HoldsMarkdown());
                if (cell != rows[row][column]) rows.Set(row, column, cell);
            }
        }
    }

    // `text`: inline Markdown, or with `plain` text that was made plain, which holds formulas between kMathTextOpen and
    // kMathTextClose.
    void Write(std::string& text, bool plain) {
        if (text.find('@') == std::string::npos || text.find(kMark) != std::string::npos) return;
        in_ = text;
        plain_ = plain;
        SetAside();
        PairBrackets();
        FindMarks();
        if (marks_.empty()) return;
        if (!plain) AskWhatShows();
        Settle();
        std::string written = Written();
        RAYOMD_TYPED(if (trace_ != nullptr) Note(written);)
        text = std::move(written);
    }

    // Code, or the formulas of plain text.
    void SetAside() {
        aside_.clear();
        if (!plain_) {
            aside_ = CodeSpans(in_);
            return;
        }
        for (size_t at = in_.find(kMathTextOpen); at != kNone; at = in_.find(kMathTextOpen, at)) {
            const size_t close = in_.find(kMathTextClose, at);
            aside_.push_back({ at, close == kNone ? in_.size() : close + 1 });
            at = aside_.back().end;
        }
    }
    // The next bracket, '@' or backslash outside of those, from `at` on, or npos. `span`: 0 at first, kept for the next.
    size_t Next(size_t at, size_t& span) const {
        while ((at = RayoMd::Text::FindAny(in_, at, '[', ']', '@', '\\')) != kNone) {
            while (span < aside_.size() && aside_[span].end <= at) span++;
            if (span == aside_.size() || at < aside_[span].begin) break;
            at = aside_[span].end;
        }
        return at;
    }

    // A '[' and where it ends (0: nowhere). It can be a group when an '@' stands in it (`sign`) and in no bracket in it (`inner`),
    // so that no byte is read for two groups.
    struct Bracket {
        size_t begin, end;
        bool sign, inner;
    };
    void PairBrackets() {
        brackets_.clear();
        open_.clear();
        size_t span = 0;
        for (size_t at = Next(0, span); at != kNone; at = Next(at + 1, span)) {
            const char c = in_[at];
            if (c == '\\') {
                if (!plain_) at++;
                continue;
            }
            if (c == '[') {
                open_.push_back(brackets_.size());
                brackets_.push_back({ at, 0, false, false });
            }
            if (open_.empty()) continue;
            Bracket& last = brackets_[open_.back()];
            if (c == '@') last.sign = true;
            else if (c == ']') {
                last.end = at;
                open_.pop_back();
                if (!open_.empty()) brackets_[open_.back()].inner |= last.sign || last.inner;
            }
        }
    }

    // One "@fig:x", alone or in a group.
    struct Reference {
        std::string_view before, after;   // in a group: "see" and ", p. 3"
        std::string_view typed;           // the name
        const std::pair<const std::string, Target>* target = nullptr;   // null for a name that nothing has
        bool bare = false, capital = false;
    };
    // The reference whose '@' stands at text[at], if one does; returns where it ends, else 0. A name that nothing has may be one
    // with more behind it, "@fig:a<br>", "@eq:e&nbsp;" or "_@fig:a_".
    size_t Read(std::string_view text, size_t at, Reference& item) {
        if (!ReferenceAt(text, at, names_.utf8, &item.capital)) return 0;
        const size_t end = NameEnd(text, at + 1, names_.utf8);
        item.typed = text.substr(at + 1, end - at - 1);
        if ((item.target = Find(item)) != nullptr) return end;
        Reference less = item;
        less.typed = less.typed.substr(0, less.typed.find_first_of("<&"));
        while (!less.typed.empty() && less.typed.back() == '_') less.typed.remove_suffix(1);
        if (less.typed.empty() || less.typed.size() == item.typed.size() || (less.target = Find(less)) == nullptr) return end;
        item = less;
        return at + 1 + item.typed.size();
    }
    const std::pair<const std::string, Target>* Find(const Reference& item) {
        name_ = item.typed;
        if (item.capital) name_[0] = static_cast<char>(name_[0] | 0x20);
        const auto found = names_.targets.find(name_);
        return found != names_.targets.end() ? &*found : nullptr;
    }
    // Those of a group, "[see @fig:a; @tbl:b, p. 3]" with its brackets, to references_; false for one that holds other things.
    bool ReadGroup(std::string_view group) {
        const size_t first = references_.size(), close = group.size() - 1;
        for (size_t at = 1; at <= close;) {
            const size_t end = std::min(group.find(';', at), close);
            const std::string_view part = group.substr(at, end - at);
            size_t sign = part.find('@');
            while (sign != kNone && (WordBefore(part, sign, names_.utf8) || (sign > 0 && part[sign - 1] == '\\'))) sign = part.find('@', sign + 1);
            Reference item;
            const size_t nameEnd = sign != kNone ? Read(part, sign, item) : 0;
            if (nameEnd == 0) {
                references_.resize(first);
                return false;
            }
            item.bare = sign > 0 && part[sign - 1] == '-';
            item.before = Trim(part.substr(0, item.bare ? sign - 1 : sign));
            item.after = part.substr(nameEnd);
            while (!item.after.empty() && IsBlank(item.after.back())) item.after.remove_suffix(1);
            references_.push_back(item);
            at = end + 1;
        }
        return references_.size() > first;
    }

    // A stretch of the text to be written anew: a reference, a group of them or "\@fig:x".
    enum class Form : uint8_t { One, Group, Escaped };
    enum class Shown : uint8_t { Not, Plain, Link };
    struct Mark {
        size_t begin, end;
        size_t first, last;   // its references_
        Form form;
        bool inLink;          // in a link's text, where no other link can be
        Shown shown;
    };
    void FindMarks() {
        marks_.clear();
        references_.clear();
        size_t span = 0, bracket = 0, linkEnd = 0;
        // Whether in_[at] of plain text stands in an address, behind a "://" and no blank yet. Asked with growing positions.
        size_t read = 0;
        bool address = false;
        const auto inAddress = [&](size_t at) {
            for (; read < at; read++) address = !IsBlank(in_[read]) && (address || (in_[read] == ':' && in_.compare(read, 3, "://") == 0));
            return address;
        };
        for (size_t at = Next(0, span); at != kNone && marks_.size() < kMaxMarks; at = Next(at, span)) {
            const size_t begin = at++, first = references_.size();
            if (plain_ && inAddress(begin)) continue;
            size_t end = 0;
            Form form = Form::One;
            if (in_[begin] == '\\') {
                bool capital = false;
                if (at < in_.size() && in_[at] == '@' && ReferenceAt(in_, at, names_.utf8, &capital)) {
                    form = Form::Escaped;
                    end = NameEnd(in_, at + 1, names_.utf8);
                } else if (!plain_) at++;
            } else if (in_[begin] == '[') {
                while (brackets_[bracket].begin < begin) bracket++;
                const Bracket& group = brackets_[bracket];
                if (!plain_ && group.end != 0 && in_.substr(group.end + 1, 1) == "(") linkEnd = std::max(linkEnd, group.end);
                else if (group.sign && !group.inner && group.end != 0 && ReadGroup(in_.substr(begin, group.end + 1 - begin))) {
                    form = Form::Group;
                    end = group.end + 1;
                }
            } else if (in_[begin] == '@' && !WordBefore(in_, begin, names_.utf8)) {
                Reference item;
                end = Read(in_, begin, item);
                if (end != 0) references_.push_back(item);
            }
            if (end == 0) continue;
            marks_.push_back({ begin, end, first, references_.size(), form, begin < linkEnd, plain_ ? Shown::Plain : Shown::Not });
            at = end;
        }
    }

    // The inline parser reads the text with a mark over each stretch.
    void AskWhatShows() {
        marked_ = in_;
        for (size_t index = 0; index < marks_.size(); index++) {
            WriteMark(marked_, marks_[index].begin, marks_[index].end, index, marks_[index].form == Form::Group ? '.' : 'x');
        }
        ScratchRuns scratch;
        InlineRuns& runs = scratch.Runs();
        ParseInlineRuns(marked_, runs);
        for (const InlineRun& run : runs.runs) {
            // Not in code or a formula, nor in an address that is its own link.
            if (!HoldsText(run.math) || run.code || (run.math == InlineMath::None && runs.Url(run).find(kMark) != kNone)) continue;
            const std::string_view shown = runs.Text(run);
            for (size_t at = shown.find(kMark); at != kNone; at = shown.find(kMark, at + 1)) {
                const size_t index = MarkIndex(shown, at);
                if (index >= marks_.size()) continue;
                const bool link = run.urlBegin == run.urlEnd && run.math == InlineMath::None && !marks_[index].inLink;
                marks_[index].shown = link ? Shown::Link : Shown::Plain;
            }
        }
    }

    // What is written, and before which '['.
    void Settle() {
        openers_.clear();
        size_t bracket = 0, linked = 0;   // brackets_ before the mark, and before the last link
        for (Mark& mark : marks_) {
            if (mark.shown == Shown::Not || mark.form == Form::Escaped) continue;
            // One unknown among them: all stays as typed, for a citation processor or the reader.
            if (!AreKnown(mark)) mark.shown = Shown::Not;
            if (mark.shown != Shown::Link) continue;
            while (bracket < brackets_.size() && brackets_[bracket].begin < mark.begin) bracket++;
            // The inline parser gives a link's ']' to the first '[' behind the ']' before it: those open here are text.
            size_t opener = bracket;
            while (opener > linked && (brackets_[opener - 1].end == 0 || brackets_[opener - 1].end > mark.begin)) opener--;
            for (; opener < bracket; opener++) openers_.push_back(brackets_[opener].begin);
            linked = bracket;
        }
    }
    bool AreKnown(const Mark& mark) const {
        bool known = true;
        for (const Reference* item = references_.data() + mark.first; item < references_.data() + mark.last; item++) {
            if (item->target != nullptr) continue;
            known = false;
            if (names_.faults == nullptr) continue;
            std::string name(item->typed);
            if (item->capital) name[0] = static_cast<char>(name[0] | 0x20);
            Names::Tell(names_.faults->unknown, name);
        }
        return known;
    }

    std::string Written() {
        std::string out;
        out.reserve(in_.size() + marks_.size() * 24);
        size_t done = 0, opener = 0;
        RAYOMD_TYPED(pieces_.clear();)
        const auto copy = [&](size_t end) {
            RAYOMD_TYPED(Copied(out.size(), done, end - done);)
            out += in_.substr(done, end - done);
            done = end;
        };
        const auto copyText = [&](size_t end) {
            for (; opener < openers_.size() && openers_[opener] < end; opener++) {
                copy(openers_[opener]);
                RAYOMD_TYPED(Thing(out.size(), 5, done, 1);)
                out += "&#91;";
                done++;
            }
            copy(end);
        };
        for (const Mark& mark : marks_) {
            if (mark.shown == Shown::Not) continue;
            copyText(mark.begin);
            RAYOMD_TYPED(const size_t at = out.size();)
            if (mark.form == Form::Escaped) {
                RAYOMD_TYPED(Thing(at, 1, done, 2);)
                out += '@';
                done += 2;
                copy(mark.end);
                continue;
            }
            Append(references_.data() + mark.first, references_.data() + mark.last, mark.shown == Shown::Link, out);
            RAYOMD_TYPED(NoteReference(at, out, mark);)
            done = mark.end;
        }
        copy(in_.size());
        return out;
    }

    // The references of a group. Neighbours of one kind and way are one list.
    void Append(const Reference* first, const Reference* end, bool link, std::string& out) const {
        while (first < end) {
            const Reference* last = first + 1;
            while (last < end && last->target->second.kind == first->target->second.kind && last->bare == first->bare &&
                last->capital == first->capital && last->before == first->before) last++;
            std::string prefix(first->before);
            if (!prefix.empty()) prefix += ' ';
            else if (!first->bare) {
                const Label::Kind kind = first->target->second.kind;
                prefix = last - first > 1 ? names_.words.many[kind] : names_.words.one[kind];
                if (first->capital && !prefix.empty() && prefix[0] >= 'a' && prefix[0] <= 'z') prefix[0] = static_cast<char>(prefix[0] - 32);
                if (!prefix.empty()) prefix += names_.Space();
            }
            if (last - first > 1) {
                out += prefix;
                AppendList(first, last, link, out);
            } else {
                AppendLink(*first, prefix, link, out);
                out += first->after;
            }
            first = last;
            if (first < end) out += ", ";
        }
    }
    // Several of a kind: sorted, without doubles, three in a row a range.
    void AppendList(const Reference* first, const Reference* last, bool link, std::string& out) const {
        std::vector<const Reference*> list;
        for (; first < last; first++) list.push_back(first);
        const auto order = [](const Reference* item) { return item->target->second.order; };
        std::sort(list.begin(), list.end(), [&](const Reference* a, const Reference* b) { return order(a) != order(b) ? order(a) < order(b) : a < b; });
        list.erase(std::unique(list.begin(), list.end(),
            [](const Reference* a, const Reference* b) { return a->target == b->target && a->after == b->after; }), list.end());
        const auto follows = [&](const Reference* a, const Reference* b) {
            const uint64_t step = a->target->second.step;
            return a->after.empty() && b->after.empty() && b->target->second.step == step && order(b) == order(a) + step;
        };
        for (size_t at = 0; at < list.size(); at++) {
            if (at > 0) out += ", ";
            AppendLink(*list[at], {}, link, out);
            out += list[at]->after;
            size_t run = at;
            while (run + 1 < list.size() && follows(list[run], list[run + 1])) run++;
            if (run < at + 2) continue;
            out += '-';
            AppendLink(*list[run], {}, link, out);
            at = run;
        }
    }
    void AppendLink(const Reference& item, std::string_view prefix, bool link, std::string& out) const {
        const Target& target = item.target->second;
        if (!link) {
            out += prefix;
            AppendNumber(target, out);
            return;
        }
        // "!" and a link are an image.
        size_t slashes = 0;
        if (!out.empty() && out.back() == '!') {
            while (slashes + 1 < out.size() && out[out.size() - 2 - slashes] == '\\') slashes++;
            if (slashes % 2 == 0) out.insert(out.size() - 1, 1, '\\');
        }
        out += '[';
        out += prefix;
        AppendNumber(target, out);
        out += "](";
        if (target.file != file_) out += BookLink(file_->path, target.file->path);
        out += '#';
        out += item.target->first;
        out += ')';
    }
    // Words are text and no Markdown, also in the text of another link.
    void AppendNumber(const Target& target, std::string& out) const {
        if (target.words && !plain_) AppendEscaped(target.number, out);
        else out += target.number;
    }
    // Plain text as Markdown; an emoji's mark (emoji.h) is one again.
    static void AppendEscaped(std::string_view text, std::string& out) {
        for (size_t at = 0; at < text.size(); at++) {
            const char c = text[at];
            if (c == kEmojiMark) {
                const size_t end = MarkDigitsEnd(text, at + 1);
                out += '$';
                out += text.substr(at, end - at);
                out += '$';
                at = end - 1;
            } else if (std::string_view("\\`*_[]<>&$~=!@").find(c) == kNone) out += c;
            else out += "&#" + std::to_string(static_cast<int>(c)) + ';';
        }
    }

#ifdef RAYOMD_VIEWER
    // ---- what the text written comes from, for ReferenceTrace ----
    void Copied(size_t at, size_t from, size_t size) {
        if (!tracing_ || size == 0) return;
        const InlinePiece piece = { static_cast<uint32_t>(at), static_cast<uint32_t>(size), static_cast<uint32_t>(from),
            static_cast<uint32_t>(size), true };
        if (!pieces_.empty() && pieces_.back().copied && pieces_.back().from + pieces_.back().size == piece.from) {
            pieces_.back().length += piece.length;
            pieces_.back().size += piece.size;
            return;
        }
        pieces_.push_back(piece);
    }
    void Thing(size_t at, size_t length, size_t from, size_t size) {
        if (tracing_ && length != 0) {
            pieces_.push_back({ static_cast<uint32_t>(at), static_cast<uint32_t>(length), static_cast<uint32_t>(from),
                static_cast<uint32_t>(size), false });
        }
    }
    // The reference or group `mark`, written into `out` from `at` on; a '!' before it may have got a backslash (AppendLink).
    void NoteReference(size_t at, std::string_view out, const Mark& mark) {
        if (at > 0 && in_[mark.begin - 1] == '!' && out[at - 1] == '\\' && !pieces_.empty() && pieces_.back().copied) {
            InlinePiece& before = pieces_.back();
            before.length--;
            before.size--;
            if (before.length == 0) pieces_.pop_back();
            Thing(at - 1, 2, mark.begin - 1, 1);
            at++;
        }
        Thing(at, out.size() - at, mark.begin, mark.end - mark.begin);
    }
    void Note(std::string_view written) {
        if (written == in_) return;
        ReferenceTrace::Typed typed;
        typed.text = in_;
        typed.end = in_.size();
        typed.pieces = pieces_;
        // One of Naming's: through the text it had made.
        if (const std::vector<ReferenceTrace::Typed>* const made = trace_->Find(in_)) {
            for (ReferenceTrace::Typed one : *made) {
                std::vector<InlinePiece> pieces;
                ComposePieces(pieces_, 0, one.pieces, pieces);
                one.pieces.swap(pieces);
                trace_->Note(written, std::move(one));
            }
            return;
        }
        trace_->Note(written, std::move(typed));
    }
    // A note's text is written without the number the parser put before it.
    void NoteBodies(const std::vector<Block>& notes) {
        for (size_t index = 0; index < notes.size() && trace_ != nullptr; index++) {
            const std::string_view text = notes[index].text;
            const std::vector<ReferenceTrace::Typed>* const found = trace_->Find(text);
            const size_t number = text.size() - NoteBody(notes[index], index + 1).size();
            if (found == nullptr || number == 0) continue;
            ReferenceTrace::Typed typed = found->front();
            typed.text.erase(0, number);
            typed.end = typed.text.size();
            // Nothing in it was written anew: the first piece is copied from its beginning on.
            InlinePiece& first = typed.pieces.front();
            const uint32_t cut = static_cast<uint32_t>(number);
            first.length -= cut;
            first.size -= cut;
            for (InlinePiece& piece : typed.pieces) {
                if (&piece == &first) continue;
                piece.at -= cut;
                piece.from -= cut;
            }
            if (first.length == 0) typed.pieces.erase(typed.pieces.begin());
            trace_->Note(text.substr(number), std::move(typed));
        }
    }

    ReferenceTrace* const trace_ = ReferenceTrace::Current();
    bool tracing_ = trace_ != nullptr;
    std::vector<InlinePiece> pieces_;   // of the text just written
#endif

    const Names& names_;
    const File* file_ = nullptr;
    // Of the text being read:
    std::string_view in_;
    bool plain_ = false;
    std::vector<Span> aside_;
    std::vector<Bracket> brackets_;
    std::vector<size_t> open_;   // the brackets_ around the place reached
    std::vector<Reference> references_;
    std::vector<Mark> marks_;
    std::vector<size_t> openers_;   // every '[' that is written as a character reference
    std::string marked_, name_;
};

void Run(Names& names, const std::vector<HeadingNumber>* shown, const std::vector<File>& files) {
    Naming naming(names, shown);
    for (const File& file : files) naming.Number(file);
    Referring referring(names);
    for (const File& file : files) referring.Write(file);
}

void RunDocument(Names& names, std::vector<Block>& blocks, Footnotes& notes, const PdfOptions& options) {
    std::vector<HeadingNumber> shown;
    if (options.numberHeadings > 0) shown = NumberHeadings(blocks, options.numberHeadings);
    Run(names, options.numberHeadings > 0 ? &shown : nullptr, { { blocks, notes.notes } });
}

} // namespace

#ifdef RAYOMD_VIEWER
struct ReferenceTrace::Kept {
    Names names;
};

namespace {
thread_local ReferenceTrace* tTrace = nullptr;
} // namespace

ReferenceTrace::ReferenceTrace() = default;
ReferenceTrace::~ReferenceTrace() = default;
ReferenceTrace::Scope::Scope(ReferenceTrace& trace) : outer_(tTrace) { tTrace = &trace; }
ReferenceTrace::Scope::~Scope() { tTrace = outer_; }
ReferenceTrace* ReferenceTrace::Current() { return tTrace; }

const std::vector<ReferenceTrace::Typed>* ReferenceTrace::Find(std::string_view written) const {
    const auto found = typed_.find(std::string(written));
    return found != typed_.end() ? &found->second : nullptr;
}

void ReferenceTrace::Note(std::string_view written, Typed&& typed) {
    std::vector<Typed>& all = typed_[std::string(written)];
    if (all.size() == kMaxTyped) return;
    for (const Typed& one : all) {
        if (one.line == typed.line && one.kind == typed.kind && one.begin == typed.begin && one.text == typed.text) return;
    }
    all.push_back(std::move(typed));
}

std::string ReferenceTrace::Write(std::string_view markdown, std::vector<InlinePiece>* pieces, bool plain) const {
    std::string text(markdown);
    std::vector<InlinePiece> made;
    if (kept_ != nullptr) Referring(kept_->names).Write(text, made, plain);
    if (pieces != nullptr) {
        pieces->swap(made);
        const uint32_t size = static_cast<uint32_t>(text.size());
        if (pieces->empty() && size != 0) pieces->push_back({ 0, size, 0, size, true });
    }
    return text;
}
#endif

void CrossReference(std::vector<Block>& blocks, Footnotes& notes, std::string_view markdown, bool utf8, const PdfOptions& options) {
    if (!notes.named) return;
#ifdef RAYOMD_VIEWER
    if (ReferenceTrace* const trace = ReferenceTrace::Current()) {
        std::unique_ptr<ReferenceTrace::Kept> kept(new ReferenceTrace::Kept{ { Words(markdown), utf8, false, options.referenceFaults } });
        RunDocument(kept->names, blocks, notes, options);
        // What is only the build's.
        kept->names.faults = nullptr;
        for (auto& target : kept->names.targets) target.second.file = nullptr;
        trace->kept_ = std::move(kept);
        return;
    }
#endif
    Names names{ Words(markdown), utf8, false, options.referenceFaults };
    RunDocument(names, blocks, notes, options);
}

void CrossReferenceSlides(std::vector<Block>& blocks, Footnotes& notes, std::string_view markdown, const PdfOptions& options) {
    if (!notes.named) return;
    Names names{ Words(markdown), true, true, options.referenceFaults };
    Run(names, nullptr, { { blocks, notes.notes } });
}

void CrossReferenceBook(const std::vector<BookChapter>& chapters, const std::vector<std::string>* texts,
    const std::vector<std::string>& titles, std::vector<std::vector<Block>>& blocks, std::vector<Footnotes>& notes, bool utf8,
    const PdfOptions& options) {
    if (std::none_of(notes.begin(), notes.end(), [](const Footnotes& file) { return file.named; })) return;
    std::vector<File> files;
    std::vector<BookContentsFile> listed(chapters.size());
    std::string_view front;
    for (size_t index = 0; index < chapters.size(); index++) {
        const BookChapter& chapter = chapters[index];
        const int shift = std::max(0, chapter.depth);
        listed[index] = { chapter.part ? nullptr : &blocks[index], &titles[index], shift };
        if (chapter.part) continue;
        if (files.empty()) front = texts != nullptr ? (*texts)[index] : chapter.markdown;
        files.push_back({ blocks[index], notes[index].notes, chapter.path, shift });
    }
    Names names{ Words(front), utf8, false, options.referenceFaults };
    std::vector<HeadingNumber> shown;
    if (options.numberHeadings > 0) shown = NumberBookHeadings(listed, options.numberHeadings);
    Run(names, options.numberHeadings > 0 ? &shown : nullptr, files);
}

} // namespace TinyPdf::Internal
