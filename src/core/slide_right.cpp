// SPDX-License-Identifier: Apache-2.0

// SlideFlow's text from the right (docs/development/native_rtl.md): the sides of blocks, a text's words as the codes that
// RightText makes, with the levels of those beside them, and each line, once it is broken, in the order it is seen in.
// Nothing here runs for a deck without such text. Built at -Os.

#include "slide_flow.h"

#include "bidi.h"
#include "footnotes.h"
#include "highlight.h"
#include "inline_markdown.h"
#include "markdown_parser.h"
#include "math_text.h"
#include "right_text.h"
#include "text_way.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <string>
#include <utility>

namespace TinyPdf::Internal {
namespace {

constexpr uint32_t kObject = 0xFFFC;    // what a formula counts as on its line

bool IsItem(const Block& block) {
    return block.type == BlockType::Bullet || block.type == BlockType::Numbered;
}

// The bytes of the character that begins with `lead`.
uint32_t BytesOf(char lead) {
    const unsigned char first = static_cast<unsigned char>(lead);
    return first < 0xC0 ? 1 : first < 0xE0 ? 2 : first < 0xF0 ? 3 : 4;
}

// `text` as RightText reads it, in units of UTF-16, without control characters that are no blanks.
std::wstring WideOf(std::string_view text) {
    std::wstring wide;
    wide.reserve(text.size());
    for (size_t at = 0; at < text.size();) {
        uint32_t c = static_cast<unsigned char>(text[at]);
        size_t length = 1;
        if (c >= 0x80 && !RayoMd::Text::DecodeUtf8(text, at, c, length)) {
            c = 0xFFFD;
            length = 1;
        }
        at += length;
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') continue;
        if (c > 0xFFFF) {
            wide += static_cast<wchar_t>(0xD800 + ((c - 0x10000) >> 10));
            c = 0xDC00 + (c & 0x3FF);
        }
        wide += static_cast<wchar_t>(c);
    }
    return wide;
}

// Appends codes as UTF-8 and, with `levels`, the level of each to `byteLevels`, one a byte.
void AppendCodes(std::string& out, std::wstring_view codes, const uint8_t* levels, std::vector<uint8_t>* byteLevels) {
    for (size_t at = 0; at < codes.size(); at++) {
        uint32_t c = static_cast<uint16_t>(codes[at]);
        const uint8_t level = levels != nullptr ? levels[at] : static_cast<uint8_t>(0);
        if ((c & 0xFC00) == 0xD800 && at + 1 < codes.size() && (codes[at + 1] & 0xFC00) == 0xDC00) {
            c = 0x10000 + ((c - 0xD800) << 10) + (static_cast<uint16_t>(codes[++at]) - 0xDC00u);
        }
        AppendUtf8(out, c);
        if (byteLevels != nullptr) byteLevels->resize(out.size(), level);
    }
}

} // namespace

std::string_view SlideFonts::RightLine(std::string_view text, uint8_t face, double& letters) {
    const std::wstring wide = WideOf(text);
    const std::wstring line = right->Line(wide, RightFace(face), Bidi::kAuto);
    if (line == wide) return text;
    letters = 0.0;
    line_.clear();
    AppendCodes(line_, line, nullptr, nullptr);
    return line_;
}

// ---------------------------------------------------------------------------------------------
// Sides

// What runs its own way within text from the right does so in a box of its own; code turns its own (Source).
bool SlideFlow::ChooseSide(const Block& block) {
    const TextWay way = WayOf(block, right_);
    textRight_ = way == TextWay::None ? right_ : way == TextWay::Right;
    switch (block.type) {
    case BlockType::Heading:
    case BlockType::Paragraph:
    case BlockType::Quote:
    case BlockType::Table: return textRight_;
    default: return right_;
    }
}

bool SlideFlow::ChooseList(const Block* first, const Block* end) const {
    const TextWay way = WayOfList(first, end, right_);
    return way == TextWay::None ? right_ : way == TextWay::Right;
}

// The way of a text that is no block, such as a table's cell.
void SlideFlow::SetWay(std::string_view shown) {
    const TextWay way = WayOf(shown, right_);
    textRight_ = way == TextWay::None ? right_ : way == TextWay::Right;
}

void SlideFlow::Turn(FlowBox& box, Turned& turned) {
    turned.items_ = items.size();
    turned.links_ = links.size();
    turned.left_ = box.left;
    turned.width_ = box.width;
    right_ = !right_;
    if (box.sided && (box.align & 1) != 0) box.align = static_cast<uint8_t>(4 - box.align);
}

void SlideFlow::TurnBack(Turned& turned) {
    turned.turned_ = false;
    right_ = !right_;
    if (!draw_) return;
    const Point from{ turned.items_, turned.links_, marks.size() };
    if (fitRight > 0.0) held_.push_back({ from, Here(), { FlowHold::Kind::Mirror, Beside(turned.left_, turned.width_) - turned.left_ } });
    else Mirror(turned.items_, turned.links_, turned.left_, turned.width_);
}

// What was laid out since those, to the other side of a box.
void SlideFlow::Mirror(size_t firstItem, size_t firstLink, double left, double width) {
    const double sum = 2.0 * left + width;
    for (size_t at = firstItem; at < items.size(); at++) items[at].x = sum - items[at].x - items[at].width;
    for (size_t at = firstLink; at < links.size(); at++) links[at].x = sum - links[at].x - links[at].width;
}

// `block`, one of `blocks`, on its side: the items of a list, up to `listEnd`, all on that of the list.
void SlideFlow::AddTurned(const std::vector<Block>& blocks, const Block& block, const FlowBox& box, const Block*& listEnd, bool& list) {
    const bool item = IsItem(block);
    if (item && (listEnd == nullptr || &block >= listEnd)) {
        const Block* const end = blocks.data() + blocks.size();
        listEnd = &block + 1;
        while (listEnd != end && IsItem(*listEnd) && (listEnd->type == block.type || listEnd->level > 0)) listEnd++;
        list = ChooseList(&block, listEnd);
    }
    FlowBox own = box;
    const Turned turned(*this, item ? list : ChooseSide(block), own);
    if (item) ChooseSide(block);
    Add(block, own);
}

// ---------------------------------------------------------------------------------------------
// Words

void SlideFlow::BeginShapes() {
    shapes_.clear();
    nextShape_ = 0;
    shapedText_.clear();
    shapedLevels_.clear();
    shapedSigns_.clear();
    nextSign_ = 0;
    shaped_ = textRight_;
    fonts_.right->Begin(textRight_);
}

void SlideFlow::AddShape(std::string_view shown, uint8_t face, uint8_t kind) {
    const std::wstring wide = WideOf(shown);
    shaped_ = shaped_ || !fonts_.right->Plain(wide);
    fonts_.right->Add(wide, fonts_.RightFace(face), kind);
    shapes_.push_back({ 0, false });
}

// The codes are copied: a formula among them may have text that is shaped before the last of them is asked for.
void SlideFlow::EndShapes() {
    if (!shaped_) return;     // the words as they are
    RightText& right = *fonts_.right;
    right.Resolve();
    // Lines as far apart as the letters need, as with vowel signs or in Nastaliq.
    if (right.Height() > 0) high_ = std::max(high_, static_cast<uint16_t>(std::min(right.Height() + 100, 4000)));
    const std::vector<RightText::Sign>& signs = right.Signs();
    size_t sign = 0;
    for (size_t index = 0; index < shapes_.size(); index++) {
        const std::wstring_view codes = right.Codes(index);
        Shape& shape = shapes_[index];
        shape.letters = right.ShowsFromRight(codes);
        size_t done = 0;
        const auto append = [&](size_t end) {
            AppendCodes(shapedText_, codes.substr(done, end - done), right.Levels(index) + done, &shapedLevels_);
            done = end;
        };
        for (; sign < signs.size() && signs[sign].before <= right.CodesBefore(index) + codes.size(); sign++) {
            append(signs[sign].before - right.CodesBefore(index));
            shapedSigns_.push_back({ static_cast<uint32_t>(shapedText_.size()), signs[sign].level });
        }
        append(codes.size());
        shape.end = static_cast<uint32_t>(shapedText_.size());
    }
}

// The pieces of the line that begins with runs.runs[first], up to a line break: one for each run.
void SlideFlow::ShapeRuns(const InlineRuns& runs, size_t first, const Look& look) {
    BeginShapes();
    size_t link = std::string::npos;
    for (size_t index = first; index < runs.runs.size() && !runs.runs[index].lineBreak; index++) {
        const InlineRun& found = runs.runs[index];
        std::string_view shown = runs.Text(found);
        const size_t before = link;
        link = std::string::npos;
        if (found.math == InlineMath::Inline || found.math == InlineMath::Display) {
            fonts_.right->AddBox(kObject);
            shapes_.push_back({ 0, false });
            continue;
        }
        if (found.math == InlineMath::Note) {
            // What AddReference shows of it.
            const auto number = notes_.numbers.find(NormalizeReferenceLabel(shown));
            const bool known = number != notes_.numbers.end() && number->second > 0 && static_cast<size_t>(number->second) <= notes_.notes.size();
            AddShape(known ? std::to_string(number->second) : "[^" + std::string(shown) + "]", known ? static_cast<uint8_t>(0) : look.face, 0);
            continue;
        }
        uint8_t kind = 0;
        if (found.urlEnd != found.urlBegin) {
            link = found.urlBegin;
            kind = link == before ? RightText::kGoesOn : RightText::kLink;
        }
        if (found.code) kind |= RightText::kCode;
        const unsigned style = look.face | (found.bold ? kFaceBold : 0u) | (found.italic ? kFaceItalic : 0u);
        AddShape(shown, found.code ? kFaceCode : static_cast<uint8_t>(style), kind);
    }
    EndShapes();
}

// The level of the formula that is the next piece.
uint8_t SlideFlow::NextLevel() {
    const uint32_t end = shapes_[nextShape_++].end;
    NoteSigns(end - 1, static_cast<uint32_t>(text.size()));
    return shapedLevels_[end - 1];
}

// The signs up to byte `begin` of the shaped text, whose place in the slide's is `place`: behind a blank there those that
// are, the others where the word before it ends.
void SlideFlow::NoteSigns(uint32_t begin, uint32_t place) {
    for (; nextSign_ < shapedSigns_.size() && shapedSigns_[nextSign_].before <= begin; nextSign_++) {
        const uint32_t blanks = std::min<uint32_t>(begin - shapedSigns_[nextSign_].before, place > 0 && text[place - 1] == ' ' ? 1 : 0);
        signs_.push_back({ place - blanks, shapedSigns_[nextSign_].level });
    }
}

// The level of the blank before word `index`, the one whose blank was `blank_`.
void SlideFlow::LevelBlank(size_t index) {
    levels_.resize(text.size());
    const Word& word = words_[index];
    if (word.blank < kSplit) levels_[word.begin - 1] = blankLevel_;
}

// AddWords for the codes of the next piece.
void SlideFlow::AddShaped(const Run& like) {
    const uint32_t begin = nextShape_ == 0 ? 0 : shapes_[nextShape_ - 1].end;
    const Shape shape = shapes_[nextShape_++];
    const uint32_t run = AddRun(like);
    if (shape.letters) runs_[run].spaced = false;    // letters that join have no space between them
    const size_t first = words_.size();
    const bool whole = like.tile != 0 && style_->codeWhole;
    uint32_t wordEnd = begin;
    for (uint32_t at = begin; at < shape.end;) {
        if (shapedText_[at] == ' ') {
            if (blank_ == kNoBlank) {
                blank_ = run;
                blankLevel_ = shapedLevels_[at];
            }
            at++;
            continue;
        }
        if (at >= wordEnd) wordEnd = static_cast<uint32_t>(std::min<size_t>(shapedText_.find(' ', at), shape.end));
        const std::string_view word = std::string_view(shapedText_).substr(at, wordEnd - at);
        const size_t part = BreakIn(word);
        const uint32_t end = part != 0 ? at + static_cast<uint32_t>(part) : wordEnd;
        AddWord(word.substr(0, end - at), run, whole && words_.size() > first);
        LevelBlank(words_.size() - 1);
        const uint32_t place = words_.back().begin;
        NoteSigns(at, place);
        for (; nextSign_ < shapedSigns_.size() && shapedSigns_[nextSign_].before < end; nextSign_++) {
            signs_.push_back({ place + (shapedSigns_[nextSign_].before - at), shapedSigns_[nextSign_].level });
        }
        std::copy(shapedLevels_.begin() + at, shapedLevels_.begin() + end, levels_.end() - (end - at));
        if (part != 0) blank_ = kSplit;
        at = end;
    }
    if (like.tile == 0 || words_.size() == first) return;
    words_[first].flags |= Word::kLead;
    words_.back().flags |= Word::kTrail;
}

// The source of a formula of level `level` that is not typeset: from the left, in the order it is seen in.
void SlideFlow::AddSource(std::string_view source, const Run& run, uint8_t level) {
    const size_t first = words_.size();
    AddWords(fonts_.LineOf(source, kFaceCode), run);
    if (words_.size() == first) return;
    LevelBlank(first);
    std::fill(levels_.begin() + words_[first].begin, levels_.end(), static_cast<uint8_t>((level + 1) & ~1));
}

// ---------------------------------------------------------------------------------------------
// Lines

// After the words of text `index` have been read.
void SlideFlow::NotePiece(size_t index) {
    rightPieces_.resize(std::max(rightPieces_.size(), index + 1));
    rightPieces_[index] = { textRight_, std::exchange(high_, static_cast<uint16_t>(0)) };
}

void SlideFlow::RightLines(size_t piece, Look look, double left, double width) {
    look.line = std::max(look.line, rightPieces_[piece].high * 0.001 * look.size);
    Lines(pieces_[piece], look, left, width);
}

double SlideFlow::RowLine(size_t first, size_t count, double size, double line) const {
    for (size_t piece = first; piece < first + count; piece++) line = std::max(line, rightPieces_[piece].high * 0.001 * size);
    return line;
}

// The line in the order it is seen in: for its words the stretches of it that are of one run, whose text, from the left,
// is added to that of the slide. A line that runs from the left alone stays as it is.
void SlideFlow::OrderLine() {
    cells_.clear();
    cellLevels_.clear();
    uint8_t levels = 0;
    const auto add = [&](const Cell& cell, uint8_t level) {
        cells_.push_back(cell);
        cellLevels_.push_back(level);
        levels |= level;
    };
    const auto levelAt = [this](uint32_t at) { return at < levels_.size() ? levels_[at] : static_cast<uint8_t>(0); };
    auto sign = signs_.begin();
    if (!signs_.empty() && !line_.empty()) {
        sign = std::upper_bound(signs_.begin(), signs_.end(), line_.front().begin, [](uint32_t at, const Sign& other) { return at < other.before; });
    }
    const auto addSigns = [&](uint32_t at, uint32_t index) {
        for (; sign != signs_.end() && sign->before <= at; ++sign) add({ at, 0, index, kNoBlank }, sign->level);
    };
    for (uint32_t index = 0; index < line_.size(); index++) {
        const Placed& placed = line_[index];
        const Word& word = words_[placed.word];
        if (index > 0 && placed.begin == word.begin && word.blank < kSplit) {
            addSigns(word.begin - 1, index);
            add({ word.begin - 1, 1, index, word.blank }, levelAt(word.begin - 1));
        }
        if (runs_[word.run].formula >= 0) {
            addSigns(word.begin, index);
            add({ word.begin, 0, index, word.run }, runs_[word.run].level);
            continue;
        }
        for (uint32_t at = placed.begin; at < placed.end;) {
            addSigns(at, index);
            const uint32_t bytes = BytesOf(text[at]);
            add({ at, bytes, index, word.run }, levelAt(at));
            at += bytes;
        }
    }
    if ((levels & 1) == 0) return;
    Bidi::Order(cellLevels_.data(), cellLevels_.size(), order_);
    ordered_.clear();
    orderedText_.clear();
    const uint32_t base = static_cast<uint32_t>(text.size());
    const auto cellAt = [this](size_t place) -> const Cell& { return cells_[order_[place]]; };
    const auto between = [&](size_t place) { return cellAt(place).at < line_[cellAt(place).placed].begin; };   // a blank before a word
    double x = 0.0;
    for (size_t place = 0; place < order_.size();) {
        const Cell& first = cellAt(place);
        if (first.run == kNoBlank) {    // a sign
            place++;
            continue;
        }
        const Run& run = runs_[first.run];
        if (first.bytes == 0) {
            Placed formula = line_[first.placed];
            formula.x = x;
            x += formula.width;
            ordered_.push_back(formula);
            place++;
            continue;
        }
        const Sized& sized = sized_[first.run - sizedFrom_];
        size_t end = place;
        while (end < order_.size() && cellAt(end).run == first.run && cellAt(end).bytes != 0) end++;
        // Blanks at its ends show nothing but where it has a line or a tile.
        size_t from = place, to = end;
        const auto trim = [&] {
            while (from < to && between(from)) from++;
            while (from < to && between(to - 1)) to--;
        };
        const bool plain = run.decor == 0 && run.url < 0 && run.tile == 0;
        if (plain || std::all_of(order_.begin() + static_cast<std::ptrdiff_t>(from), order_.begin() + static_cast<std::ptrdiff_t>(to),
                [this](uint32_t cell) { return cells_[cell].at < line_[cells_[cell].placed].begin; })) {
            trim();
        }
        orderedText_.append(from - place, ' ');
        x += static_cast<double>(from - place) * sized.space;
        if (from < to) {
            Placed piece{};
            const size_t start = orderedText_.size();
            for (size_t at = from; at < to; at++) {
                const Cell& cell = cellAt(at);
                const Placed& placed = line_[cell.placed];
                orderedText_.append(text, cell.at, cell.bytes);
                if (between(at)) continue;
                piece.word = placed.word;
                piece.lead = piece.lead || (placed.lead && cell.at == placed.begin);
                piece.trail = piece.trail || (placed.trail && cell.at + cell.bytes == placed.end);
            }
            const std::string_view shown = std::string_view(orderedText_).substr(start);
            piece.begin = base + static_cast<uint32_t>(start);
            piece.end = base + static_cast<uint32_t>(orderedText_.size());
            piece.width = Measure(shown, run.face) * sized.size + Letters(shown, sized.letters);
            piece.x = x + (piece.lead ? sized.edge : 0.0);
            x = piece.x + piece.width + (piece.trail ? sized.edge : 0.0);
            ordered_.push_back(piece);
        }
        orderedText_.append(end - to, ' ');
        x += static_cast<double>(end - to) * sized.space;
        place = end;
    }
    text += orderedText_;
    line_.swap(ordered_);
}

double SlideFlow::Depth(uint32_t begin, uint32_t end) const {
    const int depth = fonts_.right->Depth(WideOf(std::string_view(text).substr(begin, end - begin)));
    return depth > 0 ? depth * 0.001 + 0.05 : 0.0;
}

// ---------------------------------------------------------------------------------------------
// Code

// The lines of `piece` in codes. Tokens follow each other from the left whatever letters they have (rule HL4 of the
// algorithm), but the words of a comment or a string as in any text; where no token is known the whole line is such text.
void SlideFlow::ShapeCode(CodePiece& piece) {
    RightText& right = *fonts_.right;
    const std::string shown = text.substr(piece.begin);
    if (right.Plain(WideOf(shown))) return;
    text.resize(piece.begin);
    levels_.resize(piece.begin);
    std::vector<uint8_t> kinds;
    if (piece.language != 0) {
        kinds.assign(classes_.begin() + piece.classes, classes_.end());
        classes_.resize(piece.classes);
    }
    const uint8_t face = fonts_.RightFace(kFaceCode);
    const auto letter = [](char ch) { return static_cast<unsigned char>(ch) >= 0x80 || ch == '_' || (ch >= '0' && ch <= '9') || ((ch | 0x20) >= 'a' && (ch | 0x20) <= 'z'); };
    std::vector<size_t> ends;
    for (size_t at = 0; at < shown.size(); at++) {
        const size_t end = shown.find('\n', at);
        right.Begin(false);
        ends.clear();
        for (size_t from = at; from < end;) {
            size_t to = end;
            if (piece.language != 0) {
                const uint8_t kind = kinds[from];
                const bool words = kind == kCodeComment || kind == kCodeString;
                to = from + 1;
                while (to < end && kinds[to] == kind && (words || letter(shown[to]) == letter(shown[from]))) to++;
            }
            right.Add(WideOf(std::string_view(shown).substr(from, to - from)), face, piece.language != 0 ? RightText::kCode : 0);
            ends.push_back(to);
            from = to;
        }
        right.Resolve();
        for (size_t index = 0; index < ends.size(); index++) {
            AppendCodes(text, right.Codes(index), right.Levels(index), &levels_);
            if (piece.language != 0) classes_.resize(piece.classes + text.size() - piece.begin, kinds[ends[index] - 1]);
        }
        text += '\n';
        levels_.push_back(0);
        if (piece.language != 0) classes_.push_back(kinds[end]);
        at = end;
    }
}

// Whether text[begin, end), a line of code, has something that runs from the right.
bool SlideFlow::HasRightCode(uint32_t begin, uint32_t end) const {
    end = static_cast<uint32_t>(std::min<size_t>(end, levels_.size()));
    return begin < end && std::any_of(levels_.begin() + begin, levels_.begin() + end, [](uint8_t level) { return (level & 1) != 0; });
}

// CodeLine for such a line: on the same lines, each in its order.
uint32_t SlideFlow::RightCodeLine(const CodePiece& piece, uint32_t at, double left, double right, double line, double size) {
    const uint32_t end = static_cast<uint32_t>(text.find('\n', at));
    while (at < end) {
        cells_.clear();
        cellLevels_.clear();
        double x = left;
        while (at < end) {
            const uint32_t bytes = BytesOf(text[at]);
            const double wide = Measure(std::string_view(text).substr(at, bytes), kFaceCode) * size;
            if (x + wide > right + kSame && !cells_.empty()) break;
            const uint8_t color = piece.language != 0 ? kCodeColorOfClass[classes_[piece.classes + at - piece.begin] & 15] : static_cast<uint8_t>(0);
            cells_.push_back({ at, bytes, 0, color });
            cellLevels_.push_back(levels_[at]);
            x += wide;
            at += bytes;
        }
        if (draw_) {
            Bidi::Order(cellLevels_.data(), cellLevels_.size(), order_);
            x = left;
            for (size_t place = 0; place < order_.size();) {
                const uint32_t color = cells_[order_[place]].run;
                const uint32_t begin = static_cast<uint32_t>(text.size());
                for (; place < order_.size() && cells_[order_[place]].run == color; place++) {
                    const Cell& cell = cells_[order_[place]];
                    text.append(text, cell.at, cell.bytes);
                }
                const std::string_view shown = std::string_view(text).substr(begin);
                const size_t ink = std::min(shown.find_first_not_of(' '), shown.size());
                const double skip = Measure(shown.substr(0, ink), kFaceCode) * size;
                const double wide = Measure(shown.substr(ink), kFaceCode) * size;
                if (ink < shown.size()) {
                    SlideItem& item = items.emplace_back();
                    item.face = kFaceCode;
                    item.rgb = piece.language == 0 ? colors_->roles.plainCode : colors_->roles.tokens[color];
                    item.begin = begin + static_cast<uint32_t>(ink);
                    item.end = static_cast<uint32_t>(text.size());
                    item.x = x + skip;
                    item.y = y + LineBaseline(line, size);
                    item.width = wide;
                    item.height = size;
                }
                x += skip + wide;
            }
        }
        y += line;
    }
    return end + 1;
}

} // namespace TinyPdf::Internal
