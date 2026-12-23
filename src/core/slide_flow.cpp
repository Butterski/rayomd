// SPDX-License-Identifier: Apache-2.0

#include "slide_flow.h"

#include "anchors.h"
#include "footnotes.h"
#include "highlight.h"
#include "inline_markdown.h"
#include "markdown_parser.h"
#include "print_colors.h"
#include "../common/compiler.h"
#include "../common/exact_math.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <cstring>

namespace TinyPdf::Internal {

using RayoMd::Text::AppendFixed2;

namespace {

constexpr double kSame = 1e-6;             // sums of the same widths in another order differ by less
constexpr double kLeastWidth = 2.0;        // of text's room, in points: hostile nesting

bool Blank(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
}
bool Starts(char ch) {   // a character's first byte
    return (static_cast<unsigned char>(ch) & 0xC0) != 0x80;
}
size_t NextCharacter(std::string_view text, size_t at) {
    at++;
    while (at < text.size() && !Starts(text[at])) at++;
    return at;
}

// Where a line may end inside of `word`, as in browsers and office programs: behind a hyphen between letters
// and before a bracket that opens behind one that closes; 0 for nowhere.
size_t BreakIn(std::string_view word) {
    const auto letter = [](char ch) { return static_cast<unsigned char>((ch | 0x20) - 'a') < 26 || static_cast<unsigned char>(ch) >= 128; };
    for (size_t at = 1; at + 1 < word.size(); at++) {
        if (word[at] == '-' && letter(word[at - 1]) && letter(word[at + 1])) return at + 1;
        if (word[at] == '(' && (word[at - 1] == ']' || word[at - 1] == ')')) return at;
    }
    return 0;
}

std::string WinAnsi(std::string_view utf8) {
    std::string coded;
    RayoMd::Text::TranscodeToWinAnsiLossy(utf8, coded);
    return coded;
}

bool IsAscii(std::string_view text) {
    return std::none_of(text.begin(), text.end(), [](char ch) { return static_cast<unsigned char>(ch) >= 0x80; });
}

// A formula's letters that its fonts lack, in the text's font (MathFallbackFont).
double MeasureFallback(void* context, std::string_view utf8, double size) {
    return static_cast<SlideFonts*>(context)->Width(utf8, 0) * size / kSlideMathSize;
}
void EmitFallback(void* context, std::string& content, std::string_view utf8, double x, double baseline, double size, std::string_view rgb) {
    content += "q ";
    content += rgb;
    content += " rg ";
    static_cast<SlideFonts*>(context)->Show(content, 0, utf8, x, baseline, size / kSlideMathSize, 0.0);
    content += "Q\n";
}

} // namespace

MathFallbackFont SlideFonts::TextOfFormulas(const MathFallbackFont& like) {
    return { this, &MeasureFallback, &EmitFallback, like.ascent, like.descent };
}

// ---------------------------------------------------------------------------------------------
// The standard fonts

StandardSlideFonts::StandardSlideFonts(bool serif) : serif_(serif) {
    static constexpr std::array<uint16_t, 224> kCourier = [] {
        std::array<uint16_t, 224> widths{};
        for (uint16_t& width : widths) width = 600;
        return widths;
    }();
    for (unsigned face = 0; face < kSlideFaces; face++) {
        widths_[face] = face == kFaceCode ? kCourier.data() : StandardTextWidths(serif, face);
    }
    fallback_ = TextOfFormulas({ nullptr, nullptr, nullptr, 0.718, 0.207 });
    math = &fallback_;
}

const uint16_t* StandardSlideFonts::LoadAdvances(uint8_t face) {
    for (unsigned code = 0; code < 128; code++) ascii_[face][code] = code < 32 ? 0 : widths_[face][code - 32];
    return ascii_[face];
}

double StandardSlideFonts::Width(std::string_view text, uint8_t face) {
    uint64_t units = 0;
    for (const char ch : WinAnsi(text)) {
        const unsigned code = static_cast<unsigned char>(ch);
        if (code >= 32) units += widths_[face][code - 32];
    }
    return static_cast<double>(units) * 0.001;
}

void StandardSlideFonts::Show(std::string& out, uint8_t face, std::string_view text, double x, double baseline, double size, double) {
    used = static_cast<uint8_t>(used | 1u << face);
    static constexpr char kNumbers[kSlideFaces] = { '1', '2', '4', '5', '3' };
    out += serif_ && face != kFaceCode ? "BT /S" : "BT /F";
    out += kNumbers[face];
    out += ' ';
    AppendFixed2(out, size);
    out += " Tf 1 0 0 1 ";
    AppendFixed2(out, x);
    out += ' ';
    AppendFixed2(out, baseline);
    out += " Tm (";
    std::string coded;
    if (!IsAscii(text)) text = coded = WinAnsi(text);
    for (const char ch : text) {
        if (ch == '(' || ch == ')' || ch == '\\') out += '\\';
        out += ch;
    }
    out += ") Tj ET\n";
}

// ---------------------------------------------------------------------------------------------
// The flow

void SlideFlow::Begin(const Deck& deck, const SlideFrame& frame, const DeckColors& colors) {
    deck_ = &deck;
    frame_ = &frame;
    style_ = frame.style;
    colors_ = &colors;
    y = 0.0;
    wrapped = false;
    items.clear();
    links.clear();
    marks.clear();
    pictureRows.clear();
    formulas.clear();
    places.clear();
    tables.clear();
    text.clear();
    urls_.clear();
    words_.clear();
    line_.clear();
    tile_ = 0;
}

// The first text in a face, which loads its advances.
RAYOMD_NOINLINE double SlideFlow::MeasureFirst(std::string_view shown, uint8_t face) const {
    fonts_.Advances(face);
    return Measure(shown, face);
}

double SlideFlow::Measure(std::string_view shown, uint8_t face) const {
    const uint16_t* const advances = fonts_.KnownAdvances(face);
    if (advances == nullptr) return MeasureFirst(shown, face);
    uint64_t units = 0;
    for (const char ch : shown) {
        const unsigned code = static_cast<unsigned char>(ch);
        if (code >= 128) return fonts_.Width(shown, face);
        units += advances[code];
    }
    return static_cast<double>(units) * 0.001;
}

// The room the space at each letter takes.
double SlideFlow::Letters(std::string_view shown, double letters) const {
    if (letters == 0.0) return 0.0;
    return letters * static_cast<double>(std::count_if(shown.begin(), shown.end(), Starts));
}

SlideItem& SlideFlow::Tile(double x, double top, double width, double height, uint32_t rgb, double round) {
    SlideItem& item = items.emplace_back();
    item.kind = SlideItem::Kind::Fill;
    item.rgb = rgb;
    item.x = x;
    item.y = top;
    item.width = width;
    item.height = height;
    item.round = round;
    return item;
}

double SlideFlow::Extent(const Point& from) const {
    double right = 0.0;
    for (size_t at = from.items; at < items.size(); at++) right = std::max(right, items[at].x + items[at].width);
    return right;
}

void SlideFlow::Place(const Point& from, const Point& to, double scale, double dx, double dy) {
    for (size_t at = from.items; at < to.items; at++) {
        SlideItem& item = items[at];
        item.x = item.x * scale + dx;
        item.y = item.y * scale + dy;
        item.width *= scale;
        item.height *= scale;
        item.extra *= scale;
        item.round *= scale;
    }
    for (size_t at = from.links; at < to.links; at++) {
        SlideLink& link = links[at];
        link.x = link.x * scale + dx;
        link.top = link.top * scale + dy;
        link.width *= scale;
        link.height *= scale;
    }
    for (size_t at = from.marks; at < to.marks; at++) marks[at].top = marks[at].top * scale + dy;
}

void SlideFlow::Move(const Point& from, const Point& to, double dx, double dy) {
    Place(from, to, 1.0, dx, dy);
}

void SlideFlow::Stretch(const Point& from, double width) {
    for (size_t at = from.items; at < items.size(); at++) {
        if (items[at].stretch) items[at].width = width;
    }
}

// ---------------------------------------------------------------------------------------------
// Words

// The number of `url`, asked for a run after another of one link.
int SlideFlow::Url(std::string_view url) {
    if (url.empty()) return -1;
    if (urls_.empty() || urls_.back() != url) urls_.emplace_back(url);
    return static_cast<int>(urls_.size()) - 1;
}

// `shown`, without blanks, as a word like `word`, after the blank there was before it.
void SlideFlow::AddWord(std::string_view shown, Word word) {
    if (broken_) {
        word.flags |= Word::kBreak;
        broken_ = false;
    } else if (blank_ < 0.0) {
        word.flags |= Word::kTouches;
    } else {
        word.space = blank_;   // 0 where a line may end without one (BreakIn)
        if (blank_ > 0.0) text += ' ';
    }
    blank_ = -1.0;
    word.begin = static_cast<uint32_t>(text.size());
    const bool clean = std::none_of(shown.begin(), shown.end(), [](char ch) { return static_cast<unsigned char>(ch) < 32; });
    if (clean) {
        text += shown;
    } else {
        for (const char ch : shown) {
            if (static_cast<unsigned char>(ch) >= 32) text += ch;
        }
    }
    word.end = static_cast<uint32_t>(text.size());
    if (word.formula < 0) {
        const std::string_view written(text.data() + word.begin, word.end - word.begin);
        word.width = Measure(written, word.face) * word.size + Letters(written, word.letters);
    }
    words_.push_back(word);
}

// The words of `run`, each like `like`; the first of a tile has its left edge before it, the last its right one.
void SlideFlow::AddWords(std::string_view run, const Word& like) {
    const size_t first = words_.size();
    for (size_t at = 0; at < run.size();) {
        if (Blank(run[at])) {
            if (blank_ < 0.0) blank_ = fonts_.Advances(like.face)[static_cast<unsigned char>(' ')] * 0.001 * like.size + like.letters;
            at++;
            continue;
        }
        size_t end = at + 1;
        while (end < run.size() && !Blank(run[end])) end++;
        Word word = like;
        if (like.tile != 0 && style_->codeWhole && words_.size() > first) word.flags |= Word::kWhole;
        for (size_t part; (part = BreakIn(run.substr(at, end - at))) != 0; at += part) {
            AddWord(run.substr(at, part), word);
            blank_ = 0.0;
            if (like.tile != 0 && style_->codeWhole) word.flags |= Word::kWhole;
        }
        AddWord(run.substr(at, end - at), word);
        at = end;
    }
    if (like.tile == 0 || words_.size() == first) return;
    words_[first].lead = words_.back().trail = (codePad_ + style_->codeMargin) * like.size;
}

void SlideFlow::AddFormula(std::string_view tex, bool display, const Look& look, double width) {
    Word word;
    word.size = look.size;
    word.rgb = look.rgb;
    MathFormula formula = MathFormula::Layout(tex, look.size * kSlideMathSize, display, fonts_.math, width, (look.face & kFaceBold) != 0,
        std::max(cap, look.size));
    if (!formula.Empty() && !formula.SourceFallback() && formula.Width() <= width) {
        word.formula = static_cast<int>(formulas.size());
        word.width = formula.Width();
        if (look.cell && plainMath_ != nullptr) {
            std::string plain;
            plainMath_(plain, tex);
            word.width = std::max(word.width, Measure(plain, look.face) * look.size);
        }
        if (display) word.flags |= Word::kDisplay;
        formulas.push_back(std::move(formula));
        AddWord(std::string_view(), word);
        return;
    }
    // One that is not typeset shows its source.
    const std::string mark = display ? "$$" : "$";
    word.face = kFaceCode;
    word.size = look.size * style_->codeSize;
    AddWords(mark + std::string(tex) + mark, word);
}

// The number of note `note`, raised, a link to it; one the document lost as it was written.
void SlideFlow::AddReference(int note, std::string_view label, const Look& look) {
    Word word;
    word.size = look.size;
    word.rgb = look.rgb;
    word.letters = look.letters;
    word.face = look.face;
    if (note <= 0 || static_cast<size_t>(note) > notes_.notes.size()) {
        AddWords("[^" + std::string(label) + "]", word);
        return;
    }
    const std::string number = std::to_string(note);
    word.size = look.size * kSlideScriptSize;
    word.rise = look.size * kSlideScriptRise;
    word.letters = 0.0;
    word.face = 0;
    if (!colors_->plainLinks) word.rgb = colors_->roles.link;
    word.note = note;
    word.url = Url("#^" + number);
    blank_ = -1.0;
    AddWord(number, word);
}

void SlideFlow::ParseLine(std::string_view line, const Look& look, double width) {
    Word plain;
    plain.size = look.size;
    plain.rgb = look.rgb;
    plain.letters = look.letters;
    plain.face = look.face;
    if (!NeedsInlineParse(line, RayoMd::Text::kByteSymbolLead)) {
        AddWords(line, plain);
        return;
    }
    codePad_ = CodePad(look);
    ScratchRuns scratch;
    InlineRuns& runs = scratch.Runs();
    ParseInlineRuns(line, runs);
    size_t urlBegin = std::string::npos;
    int url = -1;
    for (const InlineRun& run : runs.runs) {
        const std::string_view shown = runs.Text(run);
        if (run.lineBreak) {
            broken_ = true;
            blank_ = -1.0;
            continue;
        }
        switch (run.math) {
        case InlineMath::Inline:
        case InlineMath::Display: AddFormula(shown, run.math == InlineMath::Display, look, width); continue;
        case InlineMath::Note: {
            const auto found = notes_.numbers.find(NormalizeReferenceLabel(shown));
            AddReference(found != notes_.numbers.end() ? found->second : 0, shown, look);
            continue;
        }
        default: break;
        }
        Word word = plain;
        if (run.urlEnd == run.urlBegin) {
            url = -1;
        } else if (url < 0 || run.urlBegin != urlBegin) {
            url = Url(runs.Url(run));
        }
        urlBegin = run.urlBegin;
        word.url = url;
        word.face = static_cast<uint8_t>(word.face | (run.bold ? kFaceBold : 0) | (run.italic ? kFaceItalic : 0));
        if (run.strike) word.flags |= Word::kStrike;
        if ((run.decor & kDecorUnderline) != 0) word.flags |= Word::kUnderline;
        if ((run.decor & kDecorMark) != 0) word.flags |= Word::kMarked;
        if (IsScript(run.math)) {
            word.rise = run.math == InlineMath::Sup ? look.size * kSlideScriptRise : -look.size * kSlideScriptDrop;
            word.size = look.size * kSlideScriptSize;
        }
        if (run.code) {
            word.face = kFaceCode;
            word.size *= look.heading ? style_->headingCode : style_->codeSize;
            word.letters = 0.0;
            word.rgb = colors_->roles.codeText;
            word.tile = ++tile_;
        }
        if (url >= 0 && !colors_->plainLinks) word.rgb = colors_->roles.link;
        AddWords(shown, word);
    }
}

// The words of a text, a line feed in it a line's end.
void SlideFlow::Parse(std::string_view shown, const Look& look, double width) {
    broken_ = true;
    blank_ = -1.0;
    for (size_t at = 0;;) {
        const size_t end = std::min(shown.find('\n', at), shown.size());
        ParseLine(shown.substr(at, end - at), look, width);
        if (end == shown.size()) return;
        broken_ = true;
        blank_ = -1.0;
        at = end + 1;
    }
}

// ---------------------------------------------------------------------------------------------
// Lines

void SlideFlow::Text(std::string_view shown, const Look& look, double left, double width) {
    width = std::max(width, kLeastWidth);
    const size_t first = words_.size();
    Parse(shown, look, width);
    Lines(first, words_.size(), look, left, width);
    words_.resize(first);
}

// Words [first, last) in lines no wider than `width`; words that touch stay together where they fit a line.
void SlideFlow::Lines(size_t first, size_t last, const Look& look, double left, double width) {
    line_.clear();
    lineEnd_ = 0.0;
    firstBaseline_ = -1.0;
    for (size_t at = first; at < last;) {
        const uint8_t flags = words_[at].flags;
        if ((flags & Word::kBreak) != 0 && at > first) Flush(look, left, width);
        if ((flags & Word::kDisplay) != 0) {
            // A line of its own.
            if (!line_.empty()) Flush(look, left, width);
            PlaceWord(at++, look, left, width);
            Flush(look, left, width);
            // What follows begins the next line, which this break is.
            if (at < last) words_[at].flags = static_cast<uint8_t>(words_[at].flags & ~(Word::kBreak | Word::kTouches));
            continue;
        }
        size_t end = at;
        double together = 0.0;
        do {
            const Word& word = words_[end];
            together += word.lead + word.width + word.trail + (end > at ? word.space : 0.0);
            end++;
        } while (end < last && (words_[end].flags & (Word::kTouches | Word::kWhole)) != 0 && (words_[end].flags & (Word::kBreak | Word::kDisplay)) == 0);
        if (!line_.empty() && lineEnd_ + words_[at].space + together > width + kSame) {
            wrapped = true;
            Flush(look, left, width);
        }
        const bool fits = lineEnd_ + together <= width + kSame;
        for (; at < end; at++) {
            const Word& word = words_[at];
            // Wider than a line together, they break where they touch.
            if (!fits && !line_.empty() && lineEnd_ + word.space + word.lead + word.width + word.trail > width + kSame) Flush(look, left, width);
            PlaceWord(at, look, left, width);
        }
    }
    if (!line_.empty() || first == last) Flush(look, left, width);
}

// A word at the line's end; one wider than a line cut between characters.
void SlideFlow::PlaceWord(size_t index, const Look& look, double left, double width) {
    const double before = line_.empty() ? 0.0 : words_[index].space;
    const double room = width - (words_[index].lead + words_[index].trail);
    if (words_[index].formula >= 0 || words_[index].width <= room + kSame) {
        const Word& word = words_[index];
        const double x = lineEnd_ + before + word.lead;
        line_.push_back({ index, x });
        lineEnd_ = x + word.width + word.trail;
        return;
    }
    const Word whole = words_[index];
    size_t from = whole.begin;
    double used = 0.0;
    double x = lineEnd_ + before + whole.lead;
    const auto piece = [&](size_t end, bool last) {
        Word part = whole;
        part.begin = static_cast<uint32_t>(from);
        part.end = static_cast<uint32_t>(end);
        part.width = used;
        part.lead = from == whole.begin ? whole.lead : 0.0;
        part.trail = last ? whole.trail : 0.0;
        words_.push_back(part);
        line_.push_back({ words_.size() - 1, x });
        lineEnd_ = x + used + part.trail;
    };
    const std::string_view all(text.data(), whole.end);
    for (size_t at = whole.begin; at < whole.end;) {
        const size_t next = NextCharacter(all, at);
        const double one = Measure(all.substr(at, next - at), whole.face) * whole.size + whole.letters;
        if (at > from && x + used + one > width + kSame) {
            wrapped = true;
            piece(at, false);
            Flush(look, left, width);
            from = at;
            used = x = 0.0;
        }
        used += one;
        at = next;
    }
    piece(whole.end, true);
}

// The line as items, from `y` down.
void SlideFlow::Flush(const Look& look, double left, double width) {
    double above = 0.0;
    double below = 0.0;
    const double baseline = LineBaseline(look.line, look.size);
    bool centred = false;
    for (const Placed& placed : line_) {
        const Word& word = words_[placed.word];
        if (word.formula < 0) continue;
        // A formula that leaves the line's box only slightly does not move the lines.
        const MathFormula& formula = formulas[static_cast<size_t>(word.formula)];
        const bool display = (word.flags & Word::kDisplay) != 0;
        const double slack = display ? -0.25 * look.size : 0.1 * look.size;
        const double over = formula.Ascent() - baseline;
        const double under = formula.Descent() - (look.line - baseline);
        if (over > slack) above = std::max(above, over + (display ? -slack : 0.0));
        if (under > slack) below = std::max(below, under + (display ? -slack : 0.0));
        centred = centred || display;
    }
    const double at = y + above + baseline;
    if (firstBaseline_ < 0.0) firstBaseline_ = at;
    const uint8_t align = centred ? 2 : look.align;
    const double start = left + (align >= 2 ? std::max(width - lineEnd_, 0.0) * (align == 2 ? 0.5 : 1.0) : 0.0);
    for (size_t index = 0; index < line_.size();) {
        const Word& word = words_[line_[index].word];
        const double x = start + line_[index].x;
        if (word.formula >= 0) {
            SlideItem& item = items.emplace_back();
            item.kind = SlideItem::Kind::Formula;
            item.begin = static_cast<uint32_t>(word.formula);
            item.rgb = word.rgb;
            item.x = x;
            item.y = at;
            item.width = word.width;
            index++;
            continue;
        }
        if (word.tile != 0 && (index == 0 || words_[line_[index - 1].word].tile != word.tile)) {
            // The tile of the code that begins here, or of its part on this line.
            size_t end = index + 1;
            while (end < line_.size() && words_[line_[end].word].tile == word.tile) end++;
            const Word& final = words_[line_[end - 1].word];
            const double pad = CodePad(look) * word.size;
            const double from = x - (word.lead > 0.0 ? pad : 0.0);
            const double to = start + line_[end - 1].x + final.width + (final.trail > 0.0 ? pad : 0.0);
            Tile(from, at - word.rise - (0.833 + style_->codePadY) * word.size, to - from, (1.133 + 2.0 * style_->codePadY) * word.size,
                colors_->roles.codeFill, style_->codeRadius * look.size / style_->text);
        }
        // The words after it that are written as it is, in one piece with the blanks between them.
        size_t end = index + 1;
        for (; end < line_.size(); end++) {
            const Word& last = words_[line_[end - 1].word];
            const Word& next = words_[line_[end].word];
            constexpr uint8_t kShown = Word::kUnderline | Word::kStrike | Word::kMarked;
            if (next.formula >= 0 || next.note != 0 || word.note != 0 || next.face != word.face || next.size != word.size || next.rise != word.rise ||
                next.url != word.url || next.rgb != word.rgb || next.tile != word.tile || ((next.flags ^ word.flags) & kShown) != 0 ||
                last.trail != 0.0 || next.lead != 0.0 || next.begin != last.end + ((next.flags & Word::kTouches) == 0 && next.space > 0.0 ? 1 : 0)) {
                break;
            }
        }
        const Word& last = words_[line_[end - 1].word];
        const double long_ = start + line_[end - 1].x + last.width - x;
        if (last.end > word.begin) {
            const double base = at - word.rise;
            if ((word.flags & Word::kMarked) != 0) Tile(x, base - word.size * 0.9, long_, word.size * 1.12, colors_->roles.mark);
            SlideItem& item = items.emplace_back();
            item.face = word.face;
            item.rgb = word.rgb;
            item.begin = word.begin;
            item.end = last.end;
            item.x = x;
            item.y = base;
            item.width = long_;
            item.height = word.size;
            item.extra = word.letters;
            const double thick = word.size * 0.05;
            if ((word.flags & Word::kStrike) != 0) Tile(x, base - word.size * 0.3, long_, thick, word.rgb);
            if ((word.flags & Word::kUnderline) != 0) Tile(x, base + word.size * 0.09, long_, thick, word.rgb);
            if (word.url >= 0) {
                if (style_->dashedLinks && colors_->plainLinks && word.note == 0) {
                    const double pixel = look.size / style_->text;
                    SlideItem& dashes = items.emplace_back();
                    dashes.kind = SlideItem::Kind::Dashes;
                    dashes.rgb = word.rgb;
                    dashes.x = x;
                    dashes.y = base + 0.212 * word.size + 0.5 * pixel;
                    dashes.width = long_;
                    dashes.height = pixel;
                }
                links.push_back({ x, base - word.size * 0.95, long_, word.size * 1.2, urls_[static_cast<size_t>(word.url)] });
            }
            if (word.note != 0) marks.push_back({ SlideMark::Kind::Reference, word.note, std::string_view(), y + above });
        }
        index = end;
    }
    y += above + look.line + below;
    line_.clear();
    lineEnd_ = 0.0;
}

// How wide words [first, last) must be, and are on as few lines as they may take.
void SlideFlow::WidthsOf(size_t first, size_t last, double& least, double& most) const {
    double line = 0.0;
    double together = 0.0;
    for (size_t index = first; index < last; index++) {
        const Word& word = words_[index];
        const double wide = word.lead + word.width + word.trail;
        if ((word.flags & (Word::kBreak | Word::kDisplay)) != 0) line = 0.0;
        const bool joined = (word.flags & (Word::kTouches | Word::kWhole)) != 0;
        together = joined ? together + word.space + wide : wide;
        line += (line > 0.0 ? word.space : 0.0) + wide;
        least = std::max(least, together);
        most = std::max(most, line);
    }
}

// ---------------------------------------------------------------------------------------------
// Blocks

SlideFlow::Look SlideFlow::TextLook(const FlowBox& box) const {
    Look look;
    look.size = style_->text * box.unit;
    look.line = box.line > 0.0 ? box.line : style_->line * box.unit;
    look.letters = style_->letters * box.unit;
    look.rgb = box.rgb;
    look.align = box.align;
    return look;
}

void SlideFlow::Add(const std::vector<Block>& blocks, const FlowBox& box) {
    const Block* before = nullptr;
    for (const Block& block : blocks) {
        if (before != nullptr) y += SpaceBetween(*style_, *before, block) * box.unit;
        Add(block, box);
        if (block.type != BlockType::Anchor) before = &block;
    }
}

void SlideFlow::Add(const Block& block, const FlowBox& box) {
    FlowBox own = box;
    if (block.align != 0) own.align = block.align;
    switch (block.type) {
    case BlockType::Heading: {
        const int level = std::clamp(block.level, 1, 6);
        const double size = style_->headings[level - 1] * box.unit;
        Heading(block, own, size, style_->headingLines[level - 1] * box.unit, style_->bold, box.rgb);
        break;
    }
    case BlockType::Paragraph: Text(block.text, TextLook(own), box.left, box.width); break;
    case BlockType::Bullet:
    case BlockType::Numbered: Item(block, box); break;
    case BlockType::Quote: Quote(block, box); break;
    case BlockType::Code:
        if (block.codeLanguage != kMermaidCode || !Diagram(block, box)) Code(block, box);
        break;
    case BlockType::MathBlock: Formula(block, box); break;
    case BlockType::Table: Table(block, own); break;
    case BlockType::Rule: {
        const double height = std::max(style_->rule * box.unit, 0.4);
        Tile(box.left, y, box.width, height, colors_->roles.rule).stretch = true;
        y += height;
        break;
    }
    case BlockType::Image: Images(block, own); break;
    case BlockType::Anchor: marks.push_back({ SlideMark::Kind::Anchor, 0, block.text, y }); break;
    default: break;
    }
}

void SlideFlow::MarkPlace(const Block& block, const FlowBox& box, size_t index, double top) {
    FlowPlace& place = places[index];
    place.block = &block;
    place.inside = static_cast<uint32_t>(places.size() - index - 1);
    place.x = box.left;
    place.top = top;
    place.width = box.width;
    place.bottom = y;
    place.unit = place.edge = box.unit;
    place.rgb = box.rgb;
}

void SlideFlow::Heading(const Block& block, const FlowBox& box, double size, double line, bool bold, uint32_t rgb) {
    const int level = std::clamp(block.level, 1, 6);
    Look look;
    look.size = size;
    look.line = line;
    look.letters = style_->headingLetters[level - 1] * size / style_->headings[level - 1];
    look.rgb = rgb;
    look.face = bold ? kFaceBold : 0;
    look.align = box.align;
    look.heading = true;
    if (block.text.empty()) return;
    marks.push_back({ SlideMark::Kind::Heading, level, block.text, y });
    Text(HeadingMarkdown(block), look, box.left, box.width);
}

double SlideFlow::HeadingWidth(const Block& block, double size, bool bold) {
    Look look;
    look.size = size;
    look.face = bold ? kFaceBold : 0;
    const int level = std::clamp(block.level, 1, 6);
    look.letters = style_->headingLetters[level - 1] * size / style_->headings[level - 1];
    look.heading = true;
    const size_t first = words_.size();
    const size_t length = text.size();
    Parse(HeadingMarkdown(block), look, 1e9);
    double least = 0.0;
    double most = 0.0;
    WidthsOf(first, words_.size(), least, most);
    words_.resize(first);
    text.resize(length);
    return most;
}

void SlideFlow::Paragraph(const std::string& shown, const FlowBox& box, double size, double line, bool bold) {
    Look look = TextLook(box);
    look.size = size;
    look.line = line;
    if (bold) look.face = kFaceBold;
    Text(shown, look, box.left, box.width);
}

void SlideFlow::Note(size_t number, const FlowBox& box) {
    const Block& note = notes_.notes[number - 1];
    Text(note.text, TextLook(box), box.left, box.width);
    if (note.children.empty()) return;
    FlowBox inner = box;
    inner.left += 16.0 * box.unit * style_->text / 11.5;
    inner.width = std::max(box.left + box.width - inner.left, kLeastWidth);
    for (const Block& child : note.children) {
        y += std::max(SpaceAbove(*style_, child), 0.25 * style_->text) * box.unit;
        Add(child, inner);
    }
}

// A list item: its marker, its text, and what else it holds below that.
void SlideFlow::Item(const Block& block, const FlowBox& box) {
    const double size = style_->text * box.unit;
    const int depth = box.depth + block.level;
    // So deep in that nothing is left for the text, deeper levels stand no further in.
    const double inset = std::min(style_->indent * box.unit * (block.level + 1), std::max(box.width - 2.0 * size, 0.0));
    const double left = box.left + inset;
    const double width = std::max(box.width - inset, kLeastWidth);
    Look look = TextLook(box);
    look.line = box.line > 0.0 ? box.line : style_->itemLine * box.unit;
    look.align = block.align != 0 ? block.align : 1;
    const size_t marker = items.size();
    const bool marked = style_->indent > 0.0f;
    if (marked) items.resize(marker + (block.task != 0 ? block.task : 1));
    Text(block.text, look, left, width);
    if (marked) {
        SlideItem* const mark = &items[marker];
        const double baseline = firstBaseline_;
        const double edge = left - style_->markerGap * box.unit;
        mark->rgb = look.rgb;
        if (block.task != 0) {
            // Its box in the place of a bullet, so that its text is in line with the others'.
            const double side = 0.72 * size;
            mark->kind = SlideItem::Kind::Frame;
            mark->rgb = colors_->roles.muted;
            mark->x = edge - 0.3 * size - side;
            mark->y = baseline - side + 0.02 * size;
            mark->width = mark->height = side;
            mark->extra = 0.06 * size;
            if (block.task == 2) {
                mark[1] = mark[0];
                mark[1].kind = SlideItem::Kind::Tick;
                mark[1].rgb = look.rgb;
                mark[1].extra = 0.1 * size;
            }
        } else if (block.type == BlockType::Numbered) {
            const std::string number = std::to_string(block.number) + '.';
            const double wide = Measure(number, look.face) * size + Letters(number, look.letters);
            const double space = fonts_.Advances(0)[static_cast<unsigned char>(' ')] * 0.001 * size + look.letters;
            mark->begin = static_cast<uint32_t>(text.size());
            text += number;
            mark->end = static_cast<uint32_t>(text.size());
            mark->x = edge - space - wide;
            mark->y = baseline;
            mark->width = wide;
            mark->height = size;
            mark->extra = look.letters;
        } else {
            // Where and as large as Chromium draws them.
            const double ascent = 0.905 * size;
            const double side = ascent / 3.0;
            mark->kind = style_->squares || depth > 1 ? SlideItem::Kind::Fill : depth == 1 ? SlideItem::Kind::Ring : SlideItem::Kind::Disc;
            mark->x = edge - 2.0 * side - 0.3 * size;
            mark->y = baseline - 0.5 * ascent;
            mark->width = mark->height = side;
        }
    }
    if (block.children.empty()) return;
    FlowBox inner = box;
    inner.left = left;
    inner.width = width;
    inner.align = 1;
    inner.depth = static_cast<uint8_t>(std::min(depth + 1, 200));
    const Block& first = block.children.front();
    y += (KindOf(first) == kListKind ? static_cast<double>(style_->nestedGap) : std::max(SpaceAbove(*style_, first), static_cast<double>(style_->below[kTextKind]))) * box.unit;
    Add(block.children, inner);
}

void SlideFlow::Quote(const Block& block, const FlowBox& box) {
    const DeckStyle& style = *style_;
    const Colors& roles = colors_->roles;
    const unsigned alert = std::min<unsigned>(block.alert, 7);
    const double unit = box.unit;
    const bool atEnds = style.quote == DeckStyle::Quote::Marks;
    const double bar = style.quoteBar * unit;
    const double padX = std::min(style.quotePadX * unit, box.width * 0.2);
    const double padY = (alert != 0 || style.quote == DeckStyle::Quote::Box ? style.quotePadY : 0.0f) * unit;
    const double top = y;
    const size_t index = places.size();
    places.emplace_back();
    const size_t under = items.size();
    items.resize(under + 2);   // what lies under its text: patched below
    FlowBox inner = box;
    inner.left += bar + padX;
    inner.width = std::max(box.width - bar - 2.0 * padX, kLeastWidth);
    inner.unit = unit * style.quoteSize;
    inner.line = box.line > 0.0 ? box.line : style.quoteLine * unit;
    inner.rgb = alert != 0 && style.quote == DeckStyle::Quote::Bar ? roles.text : roles.quoteText;
    // gaia's stand at the left also where text is in the middle.
    if (deck_->theme == DeckTheme::MarpGaia) inner.align = 1;
    y += padY;
    if (alert != 0) {
        Look look = TextLook(inner);
        look.rgb = roles.alertTitles[alert];
        look.face = kFaceBold;
        Text(block.text.empty() ? std::string_view(kAlertTitles[alert]) : std::string_view(block.text), look, inner.left, inner.width);
        if (block.text.empty() || CalloutHasBody(block)) Add(block.children, inner);
    } else if (block.children.empty()) {
        Text(block.text, TextLook(inner), inner.left, inner.width);
    } else {
        Add(block.children, inner);
    }
    y += padY;
    MarkPlace(block, box, index, top);
    const double height = y - top;
    if (atEnds) {
        const SlideRect place = QuoteMarkPlace(deck_->theme);
        for (uint32_t end = 0; end < 2; end++) {
            SlideItem& mark = items[under + end];
            mark.kind = SlideItem::Kind::Mark;
            mark.begin = end;
            mark.rgb = deck_->theme == DeckTheme::MarpGaia ? roles.muted : roles.quoteBar;
            if (alert != 0) mark.rgb = roles.alerts[alert];
            mark.width = place.width * unit;
            mark.height = place.height * unit;
            mark.x = end == 0 ? box.left + place.x * unit : box.left + box.width - (place.x + place.width) * unit;
            mark.y = end == 0 ? top + place.top * unit : y - (place.top + place.height) * unit;
        }
        return;
    }
    SlideItem fill;
    fill.kind = SlideItem::Kind::Fill;
    fill.rgb = roles.quoteFill;
    fill.x = box.left;
    fill.y = top;
    fill.width = box.width;
    fill.height = height;
    fill.stretch = true;
    if (style.quote == DeckStyle::Quote::Box) fill.round = 4.0 * unit;
    items[under] = fill;
    if (roles.quoteFill == colors_->background) items[under].height = 0.0;
    fill.stretch = false;
    fill.width = std::max(bar, 0.4);
    fill.round = 0.0;
    fill.rgb = alert != 0 ? roles.alerts[alert] : roles.quoteBar;
    if (bar <= 0.0) fill.height = 0.0;
    items[under + 1] = fill;
}

void SlideFlow::Code(const Block& block, const FlowBox& box) {
    const double top = y;
    const size_t under = items.size();
    const size_t index = places.size();
    places.emplace_back();
    const double fit = Source(block.text, highlight_ && block.codeLanguage != kMermaidCode ? block.codeLanguage : 0, box, colors_->roles.codeTile);
    MarkPlace(block, box, index, top);
    // Its tile, which may be narrower than the column.
    places[index].x = items[under].x;
    places[index].width = items[under].width;
    places[index].unit = box.unit * fit;
}

// Lines of code on `tile`. Those too long for the column make it smaller, to half its size at most, as Marp's
// themes do, before they break. How much smaller it is.
double SlideFlow::Source(std::string_view code, uint8_t language, const FlowBox& box, uint32_t tile) {
    const DeckStyle& style = *style_;
    const double unit = box.unit;
    const double padX = std::min(style.blockPadX * unit, box.width * 0.2);
    const double padY = style.blockPadY * unit;
    const double room = box.width - 2.0 * padX;
    if (!code.empty() && code.back() == '\n') code.remove_suffix(1);
    // The lines as they are shown: a tab as a blank, no other control characters.
    const uint32_t start = static_cast<uint32_t>(text.size());
    text.reserve(text.size() + code.size());
    if (language != 0) {
        classes_.resize(code.size());
        ClassifyCode(language, code, classes_.data());
        lineClasses_.clear();
    }
    double widest = 0.0;
    size_t from = text.size();
    for (size_t at = 0; at <= code.size(); at++) {
        const char ch = at == code.size() ? '\n' : code[at];
        if (ch != '\n' && ch != '\t' && static_cast<unsigned char>(ch) < 32) continue;
        text += ch == '\t' ? ' ' : ch;
        if (language != 0) lineClasses_.push_back(at == code.size() ? static_cast<uint8_t>(kCodePlain) : classes_[at]);
        if (ch != '\n') continue;
        widest = std::max(widest, Measure(std::string_view(text).substr(from, text.size() - 1 - from), kFaceCode));
        from = text.size();
    }
    double size = style.block * unit;
    const double fit = widest * size > room ? std::max(0.5, room / (widest * size)) : 1.0;
    size *= fit;
    const double line = style.blockLine * unit * fit;
    const double left = box.left;
    double width = box.width;
    if (frame_->wrap) width = std::min(box.width, widest * size + 2.0 * padX);
    const double top = y;
    const size_t under = items.size();
    items.resize(under + 1 + (style.blockBorder > 0.0f ? 1 : 0));
    y += padY;
    const double right = left + padX + room;
    const uint32_t shownEnd = static_cast<uint32_t>(text.size());
    for (uint32_t at = start; at < shownEnd;) {
        const uint32_t end = static_cast<uint32_t>(text.find('\n', at));
        const auto classOf = [&](uint32_t byte) { return lineClasses_[byte - start]; };
        const size_t tint = items.size();
        if (language != 0 && end > at && (classOf(at) == kCodeInserted || classOf(at) == kCodeDeleted)) {
            Tile(left, y, width, line, classOf(at) == kCodeInserted ? colors_->roles.inserted : colors_->roles.deleted).stretch = frame_->wrap;
        }
        double x = left + padX;
        const std::string_view shown(text.data(), end);
        for (uint32_t run = at; run < end;) {
            uint32_t stop = end;
            uint8_t color = 0;
            if (language != 0) {
                color = kCodeColorOfClass[classOf(run) & 15];
                stop = static_cast<uint32_t>(CodeRunEnd(shown.substr(start), lineClasses_.data(), run - start, end - start) + start);
            }
            double wide = Measure(shown.substr(run, stop - run), kFaceCode) * size;
            if (x + wide > right + kSame) {
                // As much of it as the line holds; a character at least.
                uint32_t cut = run;
                wide = 0.0;
                while (cut < stop) {
                    const uint32_t next = static_cast<uint32_t>(NextCharacter(shown, cut));
                    const double one = Measure(shown.substr(cut, next - cut), kFaceCode) * size;
                    if (x + wide + one > right + kSame && (cut > run || x > left + padX)) break;
                    wide += one;
                    cut = next;
                }
                stop = cut;
            }
            const size_t ink = shown.find_first_not_of(' ', run);
            if (ink < stop) {
                const double skip = Measure(shown.substr(run, ink - run), kFaceCode) * size;
                SlideItem& item = items.emplace_back();
                item.face = kFaceCode;
                item.rgb = language == 0 ? colors_->roles.plainCode : colors_->roles.tokens[color];
                item.begin = static_cast<uint32_t>(ink);
                item.end = stop;
                item.x = x + skip;
                item.y = y + LineBaseline(line, size);
                item.width = wide - skip;
                item.height = size;
            }
            x += wide;
            run = stop;
            if (run < end && x + 1e-3 >= right - Measure(shown.substr(run, NextCharacter(shown, run) - run), kFaceCode) * size) {
                y += line;
                x = left + padX;
            }
        }
        y += line;
        if (tint < items.size() && items[tint].kind == SlideItem::Kind::Fill) items[tint].height = y - items[tint].y;
        at = end + 1;
    }
    y += padY;
    SlideItem fill;
    fill.kind = SlideItem::Kind::Fill;
    fill.rgb = tile;
    fill.x = left;
    fill.y = top;
    fill.width = width;
    fill.height = y - top;
    fill.round = style.blockRadius * unit;
    fill.stretch = frame_->wrap;
    items[under] = fill;
    if (style.blockBorder > 0.0f) {
        fill.kind = SlideItem::Kind::Frame;
        fill.rgb = colors_->blockBorder;
        fill.extra = style.blockBorder * unit;
        items[under + 1] = fill;
    }
    return fit;
}

void SlideFlow::Formula(const Block& block, const FlowBox& box) {
    std::string_view tex = block.text;
    while (!tex.empty() && Blank(tex.back())) tex.remove_suffix(1);
    const double size = style_->text * box.unit;
    const double pad = 0.2 * size;
    const double top = y;
    const size_t index = places.size();
    places.emplace_back();
    MathFormula formula = MathFormula::Layout(tex, size * kSlideMathSize, true, fonts_.math, box.width, false, std::max(cap - 2.0 * pad, size));
    if (formula.Empty() || formula.SourceFallback() || formula.Width() > box.width) {
        Source(tex, 0, box, colors_->roles.codeTile);
        MarkPlace(block, box, index, top);
        return;
    }
    SlideItem& item = items.emplace_back();
    item.kind = SlideItem::Kind::Formula;
    item.begin = static_cast<uint32_t>(formulas.size());
    item.rgb = box.rgb;
    item.x = box.left + (box.width - formula.Width()) * 0.5;
    item.y = y + pad + formula.Ascent();
    item.width = formula.Width();
    y += formula.Ascent() + formula.Descent() + 2.0 * pad;
    formulas.push_back(std::move(formula));
    MarkPlace(block, box, index, top);
}

// ---------------------------------------------------------------------------------------------
// Tables

namespace {

// Widths for columns that need `least` and would take `most`, in `room`: what they would take where that fits,
// all of the room with `wide`; else what they need, and of what is left as much more as they lack. Where not even that
// fits, the widest give way down to one width, so that short words stay whole.
std::vector<double> ColumnWidths(const std::vector<double>& least, const std::vector<double>& most, double room, bool wide) {
    double needed = 0.0;
    double wished = 0.0;
    for (const double width : least) needed += width;
    for (const double width : most) wished += width;
    std::vector<double> widths(most);
    if (wished <= room) {
        if (wide && wished > 0.0) {
            for (double& width : widths) width *= room / wished;
        }
        return widths;
    }
    if (needed >= room) {
        std::vector<double> sorted(least);
        std::sort(sorted.begin(), sorted.end());
        double cap = 0.0;
        double left = room;
        for (size_t column = 0; column < sorted.size(); column++) {
            cap = left / static_cast<double>(sorted.size() - column);
            if (sorted[column] >= cap) break;
            left -= sorted[column];
        }
        for (size_t column = 0; column < widths.size(); column++) widths[column] = std::min(least[column], cap);
        return widths;
    }
    for (size_t column = 0; column < widths.size(); column++) {
        widths[column] = least[column] + (most[column] - least[column]) * (room - needed) / (wished - needed);
    }
    return widths;
}

} // namespace

void SlideFlow::Table(const Block& block, const FlowBox& box) {
    const DeckStyle& style = *style_;
    const size_t count = block.rows.Columns();
    if (count == 0) return;
    SlideTable table;
    const size_t index = places.size();
    places.emplace_back();
    const double unit = box.unit;
    const double rule = style.gridLine * unit;
    double padX = style.cellPadX * unit;
    const double padY = style.cellPadY * unit;
    padX = std::min(padX, box.width / static_cast<double>(count) * 0.25);
    Look look = TextLook(box);
    if (box.line <= 0.0 && style.wideTables) look.line = 1.5 * look.size;   // Slidev's cells are no paragraphs
    look.cell = true;

    // The words of all cells, then the columns' widths, then the cells' lines.
    const size_t kept = words_.size();
    std::vector<size_t> ends;
    std::vector<double> least(count, look.size), most(count, look.size);
    for (size_t row = 0; row < block.rows.size(); row++) {
        look.face = row == 0 && style.boldHead ? kFaceBold : 0;
        look.rgb = row == 0 ? colors_->headText : box.rgb;
        for (size_t column = 0; column < block.rows[row].size(); column++) {
            const size_t first = words_.size();
            Parse(block.rows[row][column], look, box.width);
            ends.push_back(words_.size());
            WidthsOf(first, words_.size(), least[column], most[column]);
        }
    }
    const double edges = (style.grid == DeckStyle::Grid::All ? rule : 0.0) + 2.0 * padX;
    for (size_t column = 0; column < count; column++) {
        least[column] += edges;
        most[column] += edges;
    }
    const double outer = style.grid == DeckStyle::Grid::All ? rule : 0.0;
    const std::vector<double> widths = ColumnWidths(least, most, std::max(box.width - outer, 1.0), style.wideTables);
    double width = outer;
    for (const double column : widths) width += column;
    const double free = std::max(box.width - width, 0.0);
    const double left = box.left + (box.align == 2 ? free * 0.5 : box.align == 3 ? free : 0.0);

    size_t cell = 0;
    size_t word = kept;
    const double top = y;
    std::vector<double> lines{ top };   // between the rows
    y += outer * 0.5;
    for (size_t row = 0; row < block.rows.size(); row++) {
        const bool head = row == 0;
        const double rowTop = y;
        uint32_t fill = head ? colors_->head : colors_->background;
        if (!head && style.stripes != 0 && (row & 1) == (style.stripes & 1)) fill = colors_->stripe;
        const size_t ground = items.size();
        if (fill != colors_->background) Tile(left, rowTop - outer * 0.5, width, 0.0, fill);
        double x = left + outer * 0.5;
        double bottom = rowTop + 2.0 * padY + look.line;
        look.face = head && style.boldHead ? kFaceBold : 0;
        look.rgb = head ? colors_->headText : box.rgb;
        for (size_t column = 0; column < block.rows[row].size(); column++, cell++) {
            const int align = block.rows.Align(column);
            look.align = align == 0 ? 2 : align == 1 ? 3 : (head ? style.middleHead : style.middleCells) ? 2 : 1;
            y = rowTop + padY + (style.grid == DeckStyle::Grid::All ? rule * 0.5 : 0.0);
            // Lines may add pieces of words after the others, which go again.
            const size_t all = words_.size();
            Lines(word, ends[cell], look, x + edges * 0.5, std::max(widths[column] - edges, kLeastWidth));
            words_.resize(all);
            word = ends[cell];
            bottom = std::max(bottom, y + padY + (style.grid == DeckStyle::Grid::All ? rule * 0.5 : 0.0));
            x += widths[column];
        }
        const double below = style.grid == DeckStyle::Grid::All ? 0.0 : head ? style.headLine * unit
            : row + 1 < block.rows.size() || style.lastLine ? rule : 0.0;
        y = bottom + below;
        if (fill != colors_->background) items[ground].height = y - rowTop + outer;
        if (style.grid == DeckStyle::Grid::Rows && below > 0.0) Tile(left, bottom, width, below, colors_->grid);
        lines.push_back(y);
        table.rows.push_back(static_cast<float>(y - rowTop));
    }
    y += outer * 0.5;
    if (style.grid == DeckStyle::Grid::All) {
        for (const double line : lines) Tile(left, line - (line == top ? 0.0 : rule * 0.5), width, rule, colors_->grid);
        double x = left;
        for (size_t column = 0; column <= count; column++) {
            Tile(x, top, rule, y - top, colors_->grid);
            if (column < count) x += widths[column];
        }
    }
    for (const double column : widths) table.columns.push_back(static_cast<float>(column));
    words_.resize(kept);
    MarkPlace(block, box, index, top);
    places[index].x = left;
    places[index].width = width;
    places[index].table = static_cast<uint32_t>(tables.size());
    tables.push_back(std::move(table));
}

// ---------------------------------------------------------------------------------------------
// Pictures

// An image, or a row of them side by side on as many lines as they need: as large as their pixels are on the
// slide, no wider than the column and no higher than the cap.
void SlideFlow::Images(const Block& block, const FlowBox& box) {
    struct Shown {
        SlideImage image;
        const ImageSource* source;
        double width, height;
    };
    const double gap = 0.3 * style_->text * box.unit;
    std::vector<Shown> shown;
    for (size_t at = 0; at <= block.image->row.size(); at++) {
        const ImageSource& source = at == 0 ? *block.image : block.image->row[at - 1];
        Shown one{ {}, &source, 0.0, 0.0 };
        if (!pictures_.Image(source, one.image) || one.image.width <= 0 || one.image.height <= 0) {
            ImageText(block, box);
            return;
        }
        // An <img>'s or a Marp image's size: points at 0.75 a pixel.
        const double wide = source.widthPercent ? source.widthHint * box.width : source.widthHint / 0.75 * box.unit;
        const double high = source.heightHint / 0.75 * box.unit;
        const double ratio = static_cast<double>(one.image.height) / one.image.width;
        one.width = wide > 0.0 ? wide : high > 0.0 ? high / ratio : one.image.width * box.unit;
        one.height = high > 0.0 ? high : one.width * ratio;
        const double fit = std::min(1.0, std::min(box.width / one.width, cap / one.height));
        one.width *= fit;
        one.height *= fit;
        shown.push_back(one);
    }
    for (size_t first = 0; first < shown.size();) {
        size_t last = first;
        double width = -gap;
        double height = 0.0;
        while (last < shown.size() && (last == first || width + gap + shown[last].width <= box.width + kSame)) {
            width += gap + shown[last].width;
            height = std::max(height, shown[last].height);
            last++;
        }
        double x = box.left + (box.align >= 2 ? (box.width - width) * (box.align == 2 ? 0.5 : 1.0) : 0.0);
        for (; first < last; first++) {
            const Shown& one = shown[first];
            SlideItem& item = items.emplace_back();
            item.kind = SlideItem::Kind::Image;
            item.begin = static_cast<uint32_t>(one.image.index);
            item.x = x;
            item.y = y + height - one.height;
            item.width = one.width;
            item.height = one.height;
            FlowPlace& place = places.emplace_back();
            place.block = &block;
            place.picture = true;
            place.x = item.x;
            place.top = item.y;
            place.width = item.width;
            place.bottom = item.y + item.height;
            if (!one.source->link.empty()) links.push_back({ item.x, item.y, item.width, item.height, SharedUrl(one.source->link) });
            x += one.width + gap;
        }
        pictureRows.push_back(height);
        y += height + (last < shown.size() ? gap : 0.0);
    }
}

// What stands for images that cannot all be shown: their texts, else their sources.
void SlideFlow::ImageText(const Block& block, const FlowBox& box) {
    const Look look = TextLook(box);
    const size_t first = words_.size();
    broken_ = true;
    blank_ = -1.0;
    for (size_t at = 0; at <= block.image->row.size(); at++) {
        const ImageSource& source = at == 0 ? *block.image : block.image->row[at - 1];
        const std::string& alt = at == 0 ? block.text : source.alt;
        Word word;
        word.size = look.size;
        word.rgb = look.rgb;
        word.letters = look.letters;
        if (at > 0) AddWords(" \xC2\xB7 ", word);
        if (!source.link.empty()) {
            word.url = Url(source.link);
            if (!colors_->plainLinks) word.rgb = colors_->roles.link;
        }
        AddWords(!alt.empty() ? std::string_view(alt) : !source.src.empty() ? std::string_view(source.src) : std::string_view("image"), word);
    }
    Lines(first, words_.size(), look, box.left, std::max(box.width, kLeastWidth));
    words_.resize(first);
}

// A ```mermaid block as its diagram, in the middle, its text as large to the slide's as on a page.
bool SlideFlow::Diagram(const Block& block, const FlowBox& box) {
    SlideImage image;
    if (!pictures_.Diagram(block.text, image) || image.width <= 0 || image.height <= 0) return false;
    const double scale = 0.75 * style_->text / 11.5 * box.unit;
    double width = image.width * scale;
    double height = image.height * scale;
    const double fit = std::min(1.0, std::min(box.width / width, cap / height));
    if (!(fit > 0.0)) return false;
    width *= fit;
    height *= fit;
    SlideItem& item = items.emplace_back();
    item.kind = SlideItem::Kind::Image;
    item.begin = static_cast<uint32_t>(image.index);
    item.x = box.left + (frame_->wrap && box.align < 2 ? 0.0 : (box.width - width) * 0.5);
    item.y = y;
    item.width = width;
    item.height = height;
    pictureRows.push_back(height);
    const double top = y;
    y += height;
    places.emplace_back();
    MarkPlace(block, box, places.size() - 1, top);
    places.back().picture = true;
    places.back().x = item.x;
    places.back().width = item.width;
    return true;
}

// ---------------------------------------------------------------------------------------------
// Painting

void SlidePainter::Number(double value) {
    AppendFixed2(out_, value);
    out_ += ' ';
}

void SlidePainter::Color(uint32_t rgb) {
    if (color_ == rgb) return;
    color_ = rgb;
    char operands[kColorOperandBytes];
    out_.append(operands, WriteColorOperands(operands, rgb));
    out_ += " rg\n";
}

void SlidePainter::StrokeColor(uint32_t rgb) {
    char operands[kColorOperandBytes];
    out_.append(operands, WriteColorOperands(operands, rgb));
    out_ += " RG ";
}

void SlidePainter::Letters(double space) {
    if (space < letters_ + 0.005 && space > letters_ - 0.005) return;
    letters_ = space;
    Number(space);
    out_ += "Tc ";
}

void SlidePainter::Fill(double x, double top, double width, double height, uint32_t rgb) {
    if (!(width > 0.0) || !(height > 0.0)) return;
    Color(rgb);
    Number(x);
    Number(height_ - top - height);
    Number(width);
    Number(height);
    out_ += "re f\n";
}

// The triangle in the bottom right corner of a slide `width` wide.
void SlidePainter::Triangle(double side, double width, uint32_t rgb) {
    Color(rgb);
    Number(width);
    Number(side);
    out_ += "m ";
    Number(width);
    Number(0.0);
    out_ += "l ";
    Number(width - side);
    Number(0.0);
    out_ += "l h f\n";
}

void SlidePainter::Image(int index, double x, double top, double width, double height, const SlideRect* clip) {
    Letters(0.0);
    out_ += "q 0 g ";   // a drawing begins in a page's first colour
    if (clip != nullptr) {
        Number(clip->x);
        Number(height_ - clip->top - clip->height);
        Number(clip->width);
        Number(clip->height);
        out_ += "re W n ";
    }
    Number(width);
    out_ += "0 0 ";
    Number(height);
    Number(x);
    Number(height_ - top - height);
    out_ += "cm /Im";
    out_ += std::to_string(index + 1);
    out_ += " Do Q\n";
}

// A rectangle whose corners are round, as a path.
void SlidePainter::RoundPath(const SlideItem& item, double round) {
    const double r = std::min(round, 0.5 * std::min(item.width, item.height));
    const double left = item.x, right = item.x + item.width;
    const double top = height_ - item.y, bottom = top - item.height;
    if (!(r > 0.05)) {
        Number(left);
        Number(bottom);
        Number(item.width);
        Number(item.height);
        out_ += "re ";
        return;
    }
    const double k = r * 0.4477;   // from the corner to a curve's control points
    const auto point = [this](double x, double y) {
        Number(x);
        Number(y);
    };
    const auto corner = [&](double x1, double y1, double x2, double y2, double x3, double y3) {
        point(x1, y1);
        point(x2, y2);
        point(x3, y3);
        out_ += "c ";
    };
    point(left + r, bottom);
    out_ += "m ";
    point(right - r, bottom);
    out_ += "l ";
    corner(right - k, bottom, right, bottom + k, right, bottom + r);
    point(right, top - r);
    out_ += "l ";
    corner(right, top - k, right - k, top, right - r, top);
    point(left + r, top);
    out_ += "l ";
    corner(left + k, top, left, top - k, left, top - r);
    point(left, bottom + r);
    out_ += "l ";
    corner(left, bottom + k, left + k, bottom, left + r, bottom);
    out_ += "h ";
}

void SlidePainter::Paint(const SlideFlow& flow, DeckTheme theme) {
    using Kind = SlideItem::Kind;
    for (const SlideItem& item : flow.items) {
        switch (item.kind) {
        case Kind::Text: {
            if (!(item.height >= 0.01)) break;
            Color(item.rgb);
            Letters(item.extra);
            fonts_.Show(out_, item.face, std::string_view(flow.text).substr(item.begin, item.end - item.begin), item.x, height_ - item.y, item.height, item.extra);
            break;
        }
        case Kind::Fill:
            if (!(item.width > 0.0) || !(item.height > 0.0)) break;
            Color(item.rgb);
            RoundPath(item, item.round);
            out_ += "f\n";
            break;
        case Kind::Frame:
        case Kind::Tick:
        case Kind::Dashes:
        case Kind::Ring:
            out_ += "q ";
            StrokeColor(item.rgb);
            if (item.kind == Kind::Frame) {
                Number(item.extra);
                out_ += "w ";
                SlideItem inner = item;   // the line within its place
                inner.x += item.extra * 0.5;
                inner.y += item.extra * 0.5;
                inner.width -= item.extra;
                inner.height -= item.extra;
                RoundPath(inner, item.round - item.extra * 0.5);
                out_ += "S Q\n";
            } else if (item.kind == Kind::Tick) {
                Number(item.extra);
                out_ += "w 1 J 1 j ";
                const double bottom = height_ - item.y - item.height;
                Number(item.x + item.width * 0.22);
                Number(bottom + item.height * 0.5);
                out_ += "m ";
                Number(item.x + item.width * 0.43);
                Number(bottom + item.height * 0.28);
                out_ += "l ";
                Number(item.x + item.width * 0.8);
                Number(bottom + item.height * 0.74);
                out_ += "l S Q\n";
            } else if (item.kind == Kind::Dashes) {
                Number(item.height);
                out_ += "w [";
                Number(item.height * 3.0);
                Number(item.height * 2.0);
                out_ += "] 0 d ";
                Number(item.x);
                Number(height_ - item.y);
                out_ += "m ";
                Number(item.x + item.width);
                Number(height_ - item.y);
                out_ += "l S Q\n";
            } else {
                const double thick = item.width * 0.12;
                Number(thick);
                out_ += "w ";
                SlideItem inner = item;
                inner.x += thick * 0.5;
                inner.y += thick * 0.5;
                inner.width = inner.height = item.width - thick;
                RoundPath(inner, item.width);
                out_ += "S Q\n";
            }
            break;
        case Kind::Disc:
            Color(item.rgb);
            RoundPath(item, item.width);
            out_ += "f\n";
            break;
        case Kind::Mark: {
            const QuoteMark& mark = QuoteMarkOf(theme);
            Color(item.rgb);
            const double scaleX = item.width / mark.width;
            const double scaleY = item.height / mark.height;
            const float (*point)[2] = mark.points;
            const auto next = [&] {
                const double x = (*point)[0] * scaleX;
                const double y = (*point)[1] * scaleY;
                point++;
                Number(item.begin == 0 ? item.x + x : item.x + item.width - x);
                Number(item.begin == 0 ? height_ - item.y - y : height_ - item.y - item.height + y);
            };
            for (const char* command = mark.commands; *command != '\0'; command++) {
                switch (*command) {
                case 'M': next(); out_ += "m "; break;
                case 'L': next(); out_ += "l "; break;
                case 'C': next(); next(); next(); out_ += "c "; break;
                default: out_ += "h "; break;
                }
            }
            out_ += "f\n";
            break;
        }
        case Kind::Image: Image(static_cast<int>(item.begin), item.x, item.y, item.width, item.height); break;
        case Kind::Formula: {
            Letters(0.0);
            const MathFormula& formula = flow.formulas[item.begin];
            char operands[kColorOperandBytes];
            const std::string_view rgb(operands, WriteColorOperands(operands, item.rgb));
            const double scale = formula.Width() > 0.0 ? item.width / formula.Width() : 1.0;
            formulas = true;
            if (scale > 0.999) {
                formula.Emit(out_, item.x, height_ - item.y, rgb, glyphs_);
                break;
            }
            // The slide was made smaller as it stood.
            out_ += "q ";
            for (const double value : { scale, 0.0, 0.0, scale, item.x, height_ - item.y }) Number(value);
            out_ += "cm\n";
            formula.Emit(out_, 0.0, 0.0, rgb, glyphs_);
            out_ += "Q\n";
            break;
        }
        }
    }
}

void SlidePainter::Line(const SlideText& line) {
    if (line.text.empty() || line.width <= 0.0) return;
    const auto widthOf = [&](std::string_view shown) {
        return fonts_.Width(shown, 0) * line.size + line.letters * static_cast<double>(std::count_if(shown.begin(), shown.end(), Starts));
    };
    std::string cut;
    std::string_view shown = line.text;
    double width = widthOf(shown);
    if (width > line.width) {
        std::vector<size_t> ends;
        for (size_t at = 0; at < shown.size();) ends.push_back(at = NextCharacter(shown, at));
        const std::string_view ellipsis = fonts_.Ellipsis();
        const double room = line.width - widthOf(ellipsis);
        size_t fits = 0;
        for (size_t high = ends.size(); fits < high;) {
            const size_t middle = (fits + high + 1) / 2;
            if (widthOf(shown.substr(0, ends[middle - 1])) <= room) fits = middle;
            else high = middle - 1;
        }
        if (fits == 0) return;
        cut = shown.substr(0, ends[fits - 1]);
        cut += ellipsis;
        shown = cut;
        width = widthOf(shown);
    }
    Color(line.rgb);
    Letters(line.letters);
    fonts_.Show(out_, 0, shown, line.align == 2 ? line.x - width * 0.5 : line.align == 3 ? line.x - width : line.x, height_ - line.baseline, line.size, line.letters);
}

} // namespace TinyPdf::Internal
