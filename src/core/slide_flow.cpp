// SPDX-License-Identifier: Apache-2.0

#include "slide_flow.h"

#include "anchors.h"
#include "footnotes.h"
#include "highlight.h"
#include "inline_markdown.h"
#include "math_plain.h"
#include "markdown_parser.h"
#include "print_colors.h"
#include "word_bounds.h"
#include "../common/compiler.h"
#include "../common/exact_math.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <utility>
#include <cstring>

#if RAYOMD_TEXT_SSE2
#include <emmintrin.h>
#endif

namespace TinyPdf::Internal {

using RayoMd::Text::AppendFixed2;

namespace {

constexpr double kLeastWidth = 2.0;        // of text's room, in points: hostile nesting
constexpr size_t kSummed = size_t(1) << 20;   // the longest text whose units are summed in 32 bits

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

} // namespace

// Behind a hyphen between letters, and before a bracket that opens behind one that closes.
size_t SlideFlow::BreakIn(std::string_view word) {
    const auto letter = [](char ch) { return static_cast<unsigned char>((ch | 0x20) - 'a') < 26 || static_cast<unsigned char>(ch) >= 128; };
    for (size_t at = 1; at + 1 < word.size(); at++) {
        if (word[at] == '-' && letter(word[at - 1]) && letter(word[at + 1])) return at + 1;
        if (word[at] == '(' && (word[at - 1] == ']' || word[at - 1] == ')')) return at;
    }
    return 0;
}

namespace {

// Whether `text` has printable ASCII alone; with `code` also line feeds and tabs.
bool Printable(std::string_view text, bool code = false) {
    const auto odd = [code](char ch) { return static_cast<signed char>(ch) < 32 && !(code && (ch == '\n' || ch == '\t')); };
    size_t at = 0;
#if RAYOMD_TEXT_SSE2
    for (; at + 16 <= text.size(); at += 16) {
        const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text.data() + at));
        int low = _mm_movemask_epi8(_mm_cmplt_epi8(bytes, _mm_set1_epi8(32)));
        if (low != 0 && code) low &= ~_mm_movemask_epi8(_mm_or_si128(_mm_cmpeq_epi8(bytes, _mm_set1_epi8('\n')), _mm_cmpeq_epi8(bytes, _mm_set1_epi8('\t'))));
        if (low != 0) return false;
    }
#endif
    for (; at < text.size(); at++) {
        if (odd(text[at])) return false;
    }
    return true;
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
    SlideFonts& fonts = *static_cast<SlideFonts*>(context);
    return fonts.Width(fonts.LineOf(utf8, 0), 0) * size / kSlideMathSize;
}
void EmitFallback(void* context, std::string& content, std::string_view utf8, double x, double baseline, double size, std::string_view rgb) {
    content += "q ";
    content += rgb;
    content += " rg ";
    SlideFonts& fonts = *static_cast<SlideFonts*>(context);
    fonts.Show(content, 0, fonts.LineOf(utf8, 0), x, baseline, size / kSlideMathSize, 0.0);
    content += "Q\n";
}

} // namespace

MathFallbackFont SlideFonts::TextOfFormulas(const MathFallbackFont& like) {
    return { this, &MeasureFallback, &EmitFallback, like.ascent, like.descent };
}

double SlideFonts::LineWidth(std::string_view text, double size, double letters) {
    text = LineOf(text, 0, letters);
    const double width = Width(text, 0) * size;
    if (letters == 0.0) return width;
    size_t count = 0;
    for (const char ch : text) count += Starts(ch);
    return width + letters * static_cast<double>(count);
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
    pieces_.clear();
    codes_.clear();
    tablePieces_.clear();
    columnWidths_.clear();
    words_.clear();
    runs_.clear();
    codeLines_.clear();
    classes_.clear();
    urls_.clear();
    text.clear();
    levels_.clear();
    signs_.clear();
    tex_.clear();
    tile_ = 0;
    Again(true);
}

void SlideFlow::Again(bool draw) {
    draw_ = draw;
    next_ = nextCode_ = nextTable_ = 0;
    y = 0.0;
    wrapped = false;
    fitRight = 0.0;
    right_ = false;
    held_.clear();
    items.clear();
    links.clear();
    marks.clear();
    pictureRows.clear();
    formulas.clear();
    places.clear();
    tables.clear();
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

// The same as a whole number of 1/1000 em; `wide` for one of other characters than ASCII's.
uint32_t SlideFlow::Units(std::string_view shown, uint8_t face, bool& wide) const {
    const uint16_t* const advances = fonts_.Advances(face);
    uint64_t units = 0;
    for (const char ch : shown) {
        const unsigned code = static_cast<unsigned char>(ch);
        if (code >= 128) {
            wide = true;
            units = static_cast<uint64_t>(fonts_.Width(shown, face) * 1000.0 + 0.5);
            break;
        }
        units += advances[code];
    }
    return static_cast<uint32_t>(std::min<uint64_t>(units, UINT32_MAX));
}

// The room the space at each letter takes.
double SlideFlow::Letters(std::string_view shown, double letters) const {
    if (letters == 0.0) return 0.0;
    return letters * static_cast<double>(std::count_if(shown.begin(), shown.end(), Starts));
}

SlideItem& SlideFlow::Tile(double x, double top, double width, double height, uint32_t rgb, double round) {
    SlideItem& item = NewItem();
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

void SlideFlow::Fit(const Point& from, double right) {
    size_t first = held_.size();
    while (first > 0 && held_[first - 1].from.items >= from.items) first--;
    // In the order they came: what is turned to the other side of a box has its place in that by then.
    for (size_t index = first; index < held_.size(); index++) {
        const Held& held = held_[index];
        for (size_t at = held.from.items; at < held.to.items; at++) held.hold.Apply(right, items[at].x, items[at].width);
        for (size_t at = held.from.links; at < held.to.links; at++) held.hold.Apply(right, links[at].x, links[at].width);
    }
    held_.resize(first);
}

void SlideFlow::HoldLine(const Point& from, uint8_t align, double right, double beside) {
    if (draw_) held_.push_back({ from, Here(), { align == 2 ? FlowHold::Kind::Middle : FlowHold::Kind::Right, right + beside } });
}

void SlideFlow::HoldGround(size_t first, size_t count, double beside) {
    if (draw_) held_.push_back({ { first, 0, 0 }, { first + count, 0, 0 }, { FlowHold::Kind::Stretch, beside } });
}

// ---------------------------------------------------------------------------------------------
// Words

// The words of the text at `key`: those a layout before this one had there, whose formulas alone are laid out anew,
// else what `read` adds. Every layout asks for the same texts in the same order; were one to ask for another, what
// follows is read again.
template <typename Read>
uint32_t SlideFlow::KeepAs(const char* key, size_t size, const Look& look, double width, const Read& read) {
    const size_t index = next_++;
    if (index < pieces_.size()) {
        Piece& kept = pieces_[index];
        if (kept.key == key && kept.size == size) {
            if (!kept.formulas || FormulasAgain(kept, look, width)) {
                kept.strung = kept.strung && !kept.formulas;
                return static_cast<uint32_t>(index);
            }
        } else {
            pieces_.resize(index);
        }
    }
    if (index == pieces_.size()) pieces_.emplace_back();
    Piece piece;
    piece.key = key;
    piece.size = static_cast<uint32_t>(size);
    piece.first = static_cast<uint32_t>(words_.size());
    piece.firstRun = static_cast<uint32_t>(runs_.size());
    const size_t tex = tex_.size();
    broken_ = true;
    blank_ = kNoBlank;
    read();
    piece.last = static_cast<uint32_t>(words_.size());
    piece.lastRun = static_cast<uint32_t>(runs_.size());
    piece.formulas = tex_.size() != tex;
    piece.strung = false;
    // Not where a formula has a line of its own, or letters are to be counted one by one.
    piece.counted = size <= kSummed &&
        (!piece.formulas || std::none_of(runs_.begin() + piece.firstRun, runs_.end(), [](const Run& run) { return run.display; })) &&
        (look.letters == 0.0 || std::none_of(words_.begin() + piece.first, words_.end(), [](const Word& word) { return (word.flags & Word::kWide) != 0; }));
    pieces_[index] = piece;
    if (ofRight_) NotePiece(index);
    return static_cast<uint32_t>(index);
}

uint32_t SlideFlow::Keep(std::string_view shown, const Look& look, double width) {
    return KeepAs(shown.data(), shown.size(), look, width, [&] { Parse(shown, look, width); });
}

// The number of `url`, asked for a run after another of one link.
int SlideFlow::Url(std::string_view url) {
    if (url.empty()) return -1;
    if (!linked) return 0;
    if (urls_.empty() || urls_.back() != url) urls_.emplace_back(url);
    return static_cast<int>(urls_.size()) - 1;
}

// A new run, whose words come next.
uint32_t SlideFlow::AddRun(const Run& run) {
    if (runs_.size() < kMaxRuns) {
        runs_.push_back(run);
        runs_.back().first = runs_.back().last = static_cast<uint32_t>(words_.size());
    }
    return static_cast<uint32_t>(runs_.size() - 1);
}

// How `word`, the next one, follows what is before it.
RAYOMD_HOT_INLINE void SlideFlow::Join(Word& word) {
    word.blank = kNoBlank;
    word.flags = 0;
    if (broken_) {
        word.flags = Word::kBreak;
        broken_ = false;
    } else if (blank_ == kNoBlank) {
        word.flags = Word::kTouches;
    } else if (blank_ != kSplit) {
        word.blank = blank_;
        text += ' ';
    }
    blank_ = kNoBlank;
}

// `shown`, without blanks, as a word of `run`; `whole`: on one line with the word before.
void SlideFlow::AddWord(std::string_view shown, uint32_t run, bool whole) {
    Word word;
    Join(word);
    if (whole) word.flags |= Word::kWhole;
    word.begin = static_cast<uint32_t>(text.size());
    if (std::none_of(shown.begin(), shown.end(), [](char ch) { return static_cast<unsigned char>(ch) < 32; })) {
        text += shown;
    } else {
        for (const char ch : shown) {
            if (static_cast<unsigned char>(ch) >= 32) text += ch;
        }
    }
    word.end = static_cast<uint32_t>(text.size());
    word.run = run;
    bool wide = false;
    word.units = Units(std::string_view(text.data() + word.begin, word.end - word.begin), runs_[run].face, wide);
    if (wide) word.flags |= Word::kWide;
    word.from = 0;
    if (!words_.empty() && words_.back().run == run) {
        const Word& before = words_.back();
        word.from = before.from + before.units + (word.blank != kNoBlank ? fonts_.Advances(runs_[run].face)[static_cast<unsigned char>(' ')] : 0u);
    }
    words_.push_back(word);
    runs_[run].last = static_cast<uint32_t>(words_.size());
}

// The words of `shown`, a run like `like`; the first of a tile has its left edge before it, the last its right one.
void SlideFlow::AddWords(std::string_view shown, const Run& like) {
    const uint32_t run = AddRun(like);
    if (shown.empty()) return;
    const size_t first = words_.size();
    const bool whole = like.tile != 0 && style_->codeWhole;
    const bool plain = shown.size() <= kSummed && Printable(shown);
    const uint16_t* const advances = fonts_.Advances(like.face);
    if (bounds_.size() < shown.size() + 1 + kWordBoundsSlack) {
        bounds_.resize(shown.size() * 2 + 1 + kWordBoundsSlack);
        prefix_.resize(bounds_.size());
    }
    const uint32_t* const bounds = bounds_.data();
    const uint32_t* const prefix = prefix_.data();
    const size_t count = MeasureWords(shown.data(), shown.size(), plain ? shown.size() : 0, advances, prefix_.data(), bounds_.data());
    if (Blank(shown.front()) && blank_ == kNoBlank) blank_ = run;
    if (count == 0) return;
    size_t inner = RayoMd::Text::FindAny(shown, 0, '-', '(');   // where the next word a line may end in could be
    bool even = plain && inner == std::string_view::npos;
    for (size_t at = 2; even && at < count * 2; at += 2) even = bounds[at] - bounds[at - 1] == 1;
    if (even) {
        // One blank between any two: the text as it is.
        Word word;
        Join(word);
        const uint32_t start = bounds[0];
        const uint32_t to = static_cast<uint32_t>(text.size()) - start;
        text.append(shown, start, bounds[count * 2 - 1] - start);
        words_.resize(first + count);
        Word* out = &words_[first];
        const uint32_t flags = whole ? static_cast<uint32_t>(Word::kWhole) : 0u;
        for (size_t at = 0; at < count; at++) {
            const uint32_t begin = bounds[at * 2];
            const uint32_t end = bounds[at * 2 + 1];
            Word& next = out[at];
            next.begin = begin + to;
            next.end = end + to;
            next.from = prefix[begin] - prefix[start];
            next.units = prefix[end] - prefix[begin];
            next.run = run;
            next.blank = run;
            next.flags = flags;
        }
        out->blank = word.blank;
        out->flags = word.flags;
        runs_[run].last = static_cast<uint32_t>(words_.size());
    } else {
        for (size_t at = 0; at < count; at++) {
            if (at > 0) blank_ = run;
            size_t begin = bounds[at * 2];
            const size_t end = bounds[at * 2 + 1];
            if (inner < end) {
                for (size_t part; (part = BreakIn(shown.substr(begin, end - begin))) != 0; begin += part) {
                    AddWord(shown.substr(begin, part), run, whole && words_.size() > first);
                    blank_ = kSplit;
                }
                inner = RayoMd::Text::FindAny(shown, end, '-', '(');
            }
            AddWord(shown.substr(begin, end - begin), run, whole && words_.size() > first);
        }
    }
    if (Blank(shown.back())) blank_ = run;
    if (like.tile == 0) return;
    words_[first].flags |= Word::kLead;
    words_.back().flags |= Word::kTrail;
}

// Lays the formula `tex` out for `run`; false when it is to show its source.
bool SlideFlow::LayFormula(Run& run, std::string_view tex, const Look& look, double width) {
    MathFormula formula;
    if (tex.empty() || tex[0] != kEmojiMark) {
        formula = MathFormula::Layout(tex, look.size * kSlideMathSize, run.display, fonts_.math, width, (look.face & kFaceBold) != 0,
            std::max(cap, look.size));
    } else if (run.display || !formula.TakePicture(tex, look.size)) {
        return false;
    }
    if (formula.Empty() || formula.SourceFallback() || formula.Width() > width) return false;
    run.formula = static_cast<int>(formulas.size());
    run.width = formula.Width();
    if (look.cell && plainMath_ != nullptr) {
        std::string plain;
        plainMath_(plain, tex);
        run.width = std::max(run.width, Measure(plain, look.face) * look.size);
    }
    formulas.push_back(std::move(formula));
    return true;
}

void SlideFlow::AddFormula(std::string_view tex, bool display, const Look& look, double width, int url) {
    Run run;
    run.url = url;
    const uint8_t level = shaped_ ? NextLevel() : static_cast<uint8_t>(0);
    run.level = level;
    run.rgb = look.rgb;
    run.display = display;
    run.tex = static_cast<uint32_t>(tex_.size());
    run.texSize = static_cast<uint32_t>(tex.size());
    tex_ += tex;
    if (LayFormula(run, tex, look, width)) {
        AddWord(std::string_view(), AddRun(run), false);
        if (shaped_) LevelBlank(words_.size() - 1);
        return;
    }
    // One that is not typeset shows its source.
    run.url = -1;
    const std::string mark = display ? "$$" : "$";
    run.display = false;
    run.face = kFaceCode;
    run.size = Run::kCode;
    const std::string source = mark + std::string(tex) + mark;
    if (ofRight_) AddSource(source, run, level);
    else AddWords(source, run);
}

// The formulas of a text at another scale; false when one shows its source now, or no longer.
bool SlideFlow::FormulasAgain(const Piece& piece, const Look& look, double width) {
    for (uint32_t index = piece.firstRun; index < piece.lastRun; index++) {
        Run& run = runs_[index];
        if (run.texSize == 0) continue;
        if (run.formula < 0 || !LayFormula(run, std::string_view(tex_).substr(run.tex, run.texSize), look, width)) return false;
    }
    return true;
}

// The number of note `note`, raised, a link to it; one the document lost as it was written.
void SlideFlow::AddReference(int note, std::string_view label, const Look& look) {
    Run run;
    run.rgb = look.rgb;
    if (note <= 0 || static_cast<size_t>(note) > notes_.notes.size()) {
        run.spaced = true;
        run.face = look.face;
        AddText("[^" + std::string(label) + "]", run);
        return;
    }
    const std::string number = std::to_string(note);
    run.script = Run::kRaised;
    if (!colors_->plainLinks) run.rgb = colors_->roles.link;
    run.note = note;
    run.url = Url("#^" + number);
    blank_ = kNoBlank;
    if (shaped_) AddShaped(run);
    else AddWord(number, AddRun(run), false);
}

void SlideFlow::ParseLine(std::string_view line, const Look& look, double width) {
    Run plain;
    plain.rgb = look.rgb;
    plain.spaced = true;
    plain.face = look.face;
    if (!NeedsInlineParse(line, RayoMd::Text::kByteSymbolLead)) {
        if (!ofRight_) {
            AddWords(line, plain);
            return;
        }
        BeginShapes();
        AddShape(line, plain.face, 0);
        EndShapes();
        AddText(line, plain);
        return;
    }
    ScratchRuns scratch;
    InlineRuns& runs = scratch.Runs();
    ParseInlineRuns(line, runs);
    if (ofRight_) ShapeRuns(runs, 0, look);
    size_t urlBegin = std::string::npos;
    int url = -1;
    for (const InlineRun& found : runs.runs) {
        const std::string_view shown = runs.Text(found);
        if (found.lineBreak) {
            broken_ = true;
            blank_ = kNoBlank;
            if (ofRight_) ShapeRuns(runs, static_cast<size_t>(&found - runs.runs.data()) + 1, look);
            continue;
        }
        switch (found.math) {
        case InlineMath::Inline:
        case InlineMath::Display:
            AddFormula(shown, found.math == InlineMath::Display, look, width, found.urlEnd == found.urlBegin ? -1 : Url(runs.Url(found)));
            continue;
        case InlineMath::Note: {
            const auto number = notes_.numbers.find(NormalizeReferenceLabel(shown));
            AddReference(number != notes_.numbers.end() ? number->second : 0, shown, look);
            continue;
        }
        default: break;
        }
        Run run = plain;
        if (found.urlEnd == found.urlBegin) {
            url = -1;
        } else if (url < 0 || found.urlBegin != urlBegin) {
            url = Url(runs.Url(found));
        }
        urlBegin = found.urlBegin;
        run.url = url;
        run.face = static_cast<uint8_t>(run.face | (found.bold ? kFaceBold : 0) | (found.italic ? kFaceItalic : 0));
        if (found.strike) run.decor |= Run::kStrike;
        if ((found.decor & kDecorUnderline) != 0) run.decor |= Run::kUnderline;
        if ((found.decor & kDecorMark) != 0) run.decor |= Run::kMarked;
        if (IsScript(found.math)) run.script = found.math == InlineMath::Sup ? Run::kRaised : Run::kLowered;
        if (found.code) {
            run.face = kFaceCode;
            run.size = look.heading ? Run::kHeadingCode : Run::kCode;
            run.spaced = false;
            run.rgb = colors_->roles.codeText;
            run.tile = ++tile_;
        }
        if (url >= 0 && !colors_->plainLinks) run.rgb = colors_->roles.link;
        AddText(shown, run);
    }
}

// The words of a text, a line feed in it a line's end.
void SlideFlow::Parse(std::string_view shown, const Look& look, double width) {
    for (size_t at = 0;;) {
        const size_t end = std::min(shown.find('\n', at), shown.size());
        ParseLine(shown.substr(at, end - at), look, width);
        if (end == shown.size()) return;
        broken_ = true;
        blank_ = kNoBlank;
        at = end + 1;
    }
}

// ---------------------------------------------------------------------------------------------
// Lines

void SlideFlow::Text(std::string_view shown, const Look& look, double left, double width) {
    width = std::max(width, kLeastWidth);
    const uint32_t piece = Keep(shown, look, width);
    if (!ofRight_) Lines(pieces_[piece], look, left, width);
    else RightLines(piece, look, left, width);
}

RAYOMD_HOT_INLINE SlideFlow::Sized SlideFlow::SizeOf(const Run& run, const Look& look) const {
    Sized sized;
    sized.size = run.script == Run::kLevel ? look.size : look.size * kSlideScriptSize;
    if (run.size != Run::kText) sized.size *= run.size == Run::kHeadingCode ? style_->headingCode : style_->codeSize;
    sized.letters = run.spaced ? look.letters : 0.0;
    sized.space = fonts_.Advances(run.face)[static_cast<unsigned char>(' ')] * 0.001 * sized.size + sized.letters;
    sized.edge = run.tile != 0 ? (CodePad(look) + style_->codeMargin) * sized.size : 0.0;
    return sized;
}

// The runs of a text at the size of `look`.
void SlideFlow::SizeRuns(const Piece& piece, const Look& look) {
    sizedFrom_ = piece.firstRun;
    sized_.resize(piece.lastRun - piece.firstRun);
    for (uint32_t index = piece.firstRun; index < piece.lastRun; index++) sized_[index - piece.firstRun] = SizeOf(runs_[index], look);
}

RAYOMD_HOT_INLINE SlideFlow::WordExtent SlideFlow::ExtentOf(const Word& word) const {
    const Sized& sized = sized_[word.run - sizedFrom_];
    WordExtent extent;
    extent.space = word.blank < kSplit ? sized_[word.blank - sizedFrom_].space : 0.0;
    extent.lead = (word.flags & Word::kLead) != 0 ? sized.edge : 0.0;
    extent.trail = (word.flags & Word::kTrail) != 0 ? sized.edge : 0.0;
    if (word.end == word.begin) {
        extent.width = runs_[word.run].width;
        return extent;
    }
    double em = static_cast<double>(word.units) * 0.001;
    double letters = 0.0;
    if ((word.flags & Word::kWide) != 0) {
        const std::string_view shown(text.data() + word.begin, word.end - word.begin);
        if (draw_) em = fonts_.Width(shown, runs_[word.run].face);
        letters = Letters(shown, sized.letters);
    } else {
        letters = sized.letters * static_cast<double>(word.end - word.begin);
    }
    extent.width = em * sized.size + letters;
    return extent;
}

// Where the runs of a text stand were it one line, at a size of 1: the same for all layouts, as spaces and edges grow
// with the letters.
RAYOMD_NOINLINE void SlideFlow::StringRuns(Piece& piece, const Look& look) {
    piece.strung = true;
    if (strung_.size() < runs_.size()) strung_.resize(runs_.size());
    const double share = 1.0 / look.size;
    double end = 0.0;
    for (uint32_t index = piece.firstRun; index < piece.lastRun; index++) {
        const Run& run = runs_[index];
        if (run.first == run.last) continue;
        const Word& first = words_[run.first];
        const Word& last = words_[run.last - 1];
        const Sized sized = SizeOf(run, look);
        Strung& at = strung_[index];
        at.start = first.blank < kSplit ? end + SizeOf(runs_[first.blank], look).space * share : end;
        at.unit = 0.001 * sized.size * share;
        at.letters = sized.letters * share;
        at.edge = sized.edge * share;
        end = at.start + 2.0 * at.edge + static_cast<double>(last.from + last.units) * at.unit + static_cast<double>(last.end - first.begin) * at.letters;
        if (run.formula >= 0) end = at.start + run.width * share;
        at.end = end;
    }
}

// The height of a text that is not drawn, from how many lines it takes. False, and nothing done, where words that stay
// together are wider than a line, or one with characters beyond ASCII is.
bool SlideFlow::CountLines(Piece& piece, const Look& look, double width) {
    if (piece.first == piece.last) return false;
    if (!piece.strung) StringRuns(piece, look);
    const Word* const words = words_.data();
    const Run* const runs = runs_.data() + piece.firstRun;
    const Strung* const strung = strung_.data() + piece.firstRun;
    const uint32_t count = piece.lastRun - piece.firstRun;
    const double most = (width + kSame) / look.size;
    const auto joined = [words](uint32_t word) RAYOMD_HOT_LAMBDA { return (words[word].flags & (Word::kTouches | Word::kWhole)) != 0; };
    // Where a word of run `at` begins and ends, without the edges a tile has before and after it.
    const auto beginOf = [&](uint32_t at, uint32_t word) RAYOMD_HOT_LAMBDA {
        const Word& first = words[runs[at].first];
        return strung[at].start + strung[at].edge + static_cast<double>(words[word].from) * strung[at].unit + static_cast<double>(words[word].begin - first.begin) * strung[at].letters;
    };
    const auto endOf = [&](uint32_t at, uint32_t word) RAYOMD_HOT_LAMBDA {
        const Word& first = words[runs[at].first];
        return strung[at].start + strung[at].edge + static_cast<double>(words[word].from + words[word].units) * strung[at].unit + static_cast<double>(words[word].end - first.begin) * strung[at].letters;
    };
    double bottom = y;
    uint32_t top = 0;                 // the run the line begins in
    // Ends the line before word `next`, one of run `at` or the text's end.
    const auto end = [&](uint32_t at, uint32_t next) RAYOMD_HOT_LAMBDA {
        double above = 0.0;
        double below = 0.0;
        if (piece.formulas) {
            for (; top < count && runs[top].first < next; top++) {
                if (runs[top].formula >= 0) RoomFor(runs[top], look, above, below);
            }
        }
        bottom += above + look.line + below;
        top = at;
    };
    uint32_t begin = piece.first;     // the next word to place, one of run `run`
    uint32_t run = 0;
    while (runs[run].first == runs[run].last) run++;
    double origin = strung[run].start;   // where the line begins
    bool open = false;                // it has the end of a word that was cut
    bool full = false;
    uint32_t guess = 0;
    for (;;) {
        const double limit = origin + most;
        // Whole runs first.
        uint32_t at = run;
        uint32_t next = begin;        // the first word that is not on the line
        bool ends = false;
        for (; at < count; at++) {
            const Run& here = runs[at];
            if (here.first == here.last) continue;
            ends = at != run && (words[here.first].flags & Word::kBreak) != 0;
            if (ends || strung[at].end > limit) break;
            next = here.last;
        }
        if (at == count) break;
        if (!ends) {
            // Then words of the run that is not whole on it: about as many as on the line before.
            const uint32_t final = runs[at].last - 1;
            uint32_t last = std::min(std::max(begin + guess, next), final);
            if (last < final && endOf(at, last) <= limit) {
                do last++;
                while (last < final && endOf(at, last) <= limit);
            } else {
                while (last > next && endOf(at, last - 1) > limit) last--;
            }
            next = last;
            while (next > begin && joined(next)) next--;
            if (next == begin && !open) {
                // Wider than a line: cut between characters, but for a formula.
                const Word& word = words[begin];
                if (last != begin || (begin + 1 < piece.last && joined(begin + 1)) || (word.flags & Word::kWide) != 0) return false;
                const uint16_t* const advances = fonts_.Advances(runs[at].face);
                const double unit = strung[at].unit;
                const double letters = strung[at].letters;
                const char* const start = text.data() + word.begin;
                const char* const stop = text.data() + word.end;
                double used = (word.flags & Word::kLead) != 0 ? strung[at].edge : 0.0;
                for (const char* letter = start; letter < stop; letter++) {
                    const double one = static_cast<double>(advances[static_cast<unsigned char>(*letter)]) * unit + letters;
                    if (used + one > most && letter > start) {
                        end(at, begin);
                        full = true;
                        used = 0.0;
                    }
                    used += one;
                }
                origin = endOf(at, begin) - used;
                begin++;
                if (begin == piece.last) break;
                run = at;
                while (begin >= runs[run].last) run++;
                guess = 0;
                open = (words[begin].flags & Word::kBreak) == 0;
                if (open) continue;
                end(run, begin);
                origin = strung[run].start;
                continue;
            }
            full = true;
        }
        guess = next - begin;
        begin = next;
        run = at;
        while (begin < runs[run].first) run--;
        end(run, begin);
        origin = begin == runs[run].first ? strung[run].start : beginOf(run, begin);
        open = false;
    }
    end(count, piece.last);
    y = bottom;
    wrapped = wrapped || full;
    for (uint32_t index = 0; index < count; index++) {
        if (runs[index].note != 0) marks.push_back({ SlideMark::Kind::Reference, runs[index].note, std::string_view(), y });
    }
    return true;
}

// The words of a text in lines no wider than `width`; words that touch stay together where they fit a line.
void SlideFlow::Lines(Piece& piece, const Look& look, double left, double width) {
    if (!draw_ && piece.counted && CountLines(piece, look, width)) return;
    SizeRuns(piece, look);
    line_.clear();
    lineUsed_ = false;
    lineEnd_ = 0.0;
    firstBaseline_ = -1.0;
    const uint32_t last = piece.last;
    bool begun = true;   // the next word begins the line there is
    for (uint32_t at = piece.first; at < last;) {
        const Word& first = words_[at];
        if ((first.flags & Word::kBreak) != 0 && !begun) Flush(look, left, width);
        begun = false;
        WordExtent extent = ExtentOf(first);
        if (runs_[first.run].display) {
            // A line of its own.
            if (lineUsed_) Flush(look, left, width);
            PlaceWord(at++, extent, look, left, width);
            Flush(look, left, width);
            begun = true;
            continue;
        }
        uint32_t end = at + 1;
        double together = extent.Whole();
        while (end < last && (words_[end].flags & (Word::kTouches | Word::kWhole)) != 0 && (words_[end].flags & Word::kBreak) == 0 && !runs_[words_[end].run].display) {
            const WordExtent next = ExtentOf(words_[end]);
            together += next.Whole() + next.space;
            end++;
        }
        if (lineUsed_ && lineEnd_ + extent.space + together > width + kSame) {
            wrapped = true;
            Flush(look, left, width);
        }
        const bool fits = lineEnd_ + together <= width + kSame;
        for (;;) {
            // Wider than a line together, they break where they touch.
            if (!fits && lineUsed_ && lineEnd_ + extent.space + extent.lead + extent.width + extent.trail > width + kSame) Flush(look, left, width);
            PlaceWord(at, extent, look, left, width);
            if (++at == end) break;
            extent = ExtentOf(words_[at]);
        }
    }
    if (lineUsed_ || piece.first == last) Flush(look, left, width);
}

// A word at the line's end.
RAYOMD_HOT_INLINE void SlideFlow::PlaceWord(uint32_t index, const WordExtent& extent, const Look& look, double left, double width) {
    const Word& word = words_[index];
    const Run& run = runs_[word.run];
    if (!draw_ && run.note != 0) marks.push_back({ SlideMark::Kind::Reference, run.note, std::string_view(), y });
    if (run.formula < 0 && extent.width > width - (extent.lead + extent.trail) + kSame) {
        CutWord(index, extent, look, left, width);
        return;
    }
    const double x = lineEnd_ + (lineUsed_ ? extent.space : 0.0) + extent.lead;
    if (draw_ || run.formula >= 0) {
        line_.push_back({ index, word.begin, word.end, (word.flags & Word::kLead) != 0, (word.flags & Word::kTrail) != 0, x, extent.width });
    }
    lineEnd_ = x + extent.width + extent.trail;
    lineUsed_ = true;
}

// One wider than a line, cut between characters.
RAYOMD_NOINLINE void SlideFlow::CutWord(uint32_t index, const WordExtent& extent, const Look& look, double left, double width) {
    const Word word = words_[index];
    const Sized& sized = sized_[word.run - sizedFrom_];
    const uint8_t face = runs_[word.run].face;
    const uint16_t* const advances = fonts_.Advances(face);
    uint32_t from = word.begin;
    double used = 0.0;
    double x = lineEnd_ + (lineUsed_ ? extent.space : 0.0) + extent.lead;
    const auto piece = [&](uint32_t end, bool last) {
        if (draw_) line_.push_back({ index, from, end, from == word.begin && (word.flags & Word::kLead) != 0, last && (word.flags & Word::kTrail) != 0, x, used });
        lineEnd_ = x + used + (last ? extent.trail : 0.0);
        lineUsed_ = true;
    };
    std::string_view all(text.data(), word.end);
    for (uint32_t at = word.begin; at < word.end;) {
        const uint32_t next = static_cast<uint32_t>(NextCharacter(all, at));
        const unsigned char ch = static_cast<unsigned char>(all[at]);
        const double one = (next == at + 1 && ch < 128 ? advances[ch] * 0.001 : Measure(all.substr(at, next - at), face)) * sized.size + sized.letters;
        if (at > from && x + used + one > width + kSame) {
            wrapped = true;
            piece(at, false);
            Flush(look, left, width);
            all = std::string_view(text.data(), word.end);    // OrderLine adds to the text
            from = at;
            used = x = 0.0;
        }
        used += one;
        at = next;
    }
    piece(word.end, true);
}

// What a line needs above and below its height for the formula `run`.
void SlideFlow::RoomFor(const Run& run, const Look& look, double& above, double& below) const {
    // One that leaves the line's box only slightly does not move the lines.
    const double baseline = LineBaseline(look.line, look.size);
    const MathFormula& formula = formulas[static_cast<size_t>(run.formula)];
    const double slack = run.display ? -0.25 * look.size : 0.1 * look.size;
    const double over = formula.Ascent() - baseline;
    const double under = formula.Descent() - (look.line - baseline);
    if (over > slack) above = std::max(above, over + (run.display ? -slack : 0.0));
    if (under > slack) below = std::max(below, under + (run.display ? -slack : 0.0));
}

// The line ends, from `y` down.
void SlideFlow::Flush(const Look& look, double left, double width) {
    double above = 0.0;
    double below = 0.0;
    const double baseline = LineBaseline(look.line, look.size);
    bool centred = false;
    for (const Placed& placed : line_) {
        const Run& run = runs_[words_[placed.word].run];
        if (run.formula < 0) continue;
        RoomFor(run, look, above, below);
        centred = centred || run.display;
    }
    if (draw_) {
        const double at = y + above + baseline;
        if (firstBaseline_ < 0.0) firstBaseline_ = at;
        const uint8_t align = centred ? 2 : look.align;
        const double free = align >= 2 && fitRight == 0.0 ? std::max(width - lineEnd_, 0.0) * (align == 2 ? 0.5 : 1.0) : 0.0;
        const Point from = Here();
        if (!ofRight_) {
            DrawLine(look, left + free, at, y + above);
        } else {
            OrderLine();
            DrawLine(look, left + free, at, y + above);
            if (right_) Mirror(from.items, from.links, left + free, lineEnd_);
        }
        if (align >= 2 && fitRight > 0.0) HoldLine(from, align, left + lineEnd_, Beside(left, width));
    }
    y += above + look.line + below;
    line_.clear();
    lineUsed_ = false;
    lineEnd_ = 0.0;
}

// The line as items, from `start` on.
void SlideFlow::DrawLine(const Look& look, double start, double at, double top) {
    for (size_t index = 0; index < line_.size();) {
        const Placed& first = line_[index];
        const uint32_t number = words_[first.word].run;
        const Run& run = runs_[number];
        const double x = start + first.x;
        if (run.formula >= 0) {
            SlideItem& item = items.emplace_back();
            item.kind = SlideItem::Kind::Formula;
            item.begin = static_cast<uint32_t>(run.formula);
            item.rgb = run.rgb;
            item.x = x;
            item.y = at;
            item.width = first.width;
            if (run.url >= 0) links.push_back({ x, at - item.width, item.width, item.width * 1.2, urls_[static_cast<size_t>(run.url)] });    // an emoji
            index++;
            continue;
        }
        const Sized& sized = sized_[number - sizedFrom_];
        const double size = sized.size;
        const double rise = run.script == Run::kLevel ? 0.0 : run.script == Run::kRaised ? look.size * kSlideScriptRise : -look.size * kSlideScriptDrop;
        const auto runOf = [this](const Placed& placed) -> const Run& { return runs_[words_[placed.word].run]; };
        if (run.tile != 0 && (index == 0 || runOf(line_[index - 1]).tile != run.tile)) {
            // The tile of the code that begins here, or of its part on this line.
            size_t end = index + 1;
            while (end < line_.size() && runOf(line_[end]).tile == run.tile) end++;
            const Placed& final = line_[end - 1];
            const double pad = CodePad(look) * size;
            const double from = x - (first.lead && sized.edge > 0.0 ? pad : 0.0);
            const double to = start + final.x + final.width + (final.trail && sized.edge > 0.0 ? pad : 0.0);
            Tile(from, at - rise - (0.833 + style_->codePadY) * size, to - from, (1.133 + 2.0 * style_->codePadY) * size,
                colors_->roles.codeFill, style_->codeRadius * look.size / style_->text);
        }
        // The words after it that are written as it is, in one piece with the blanks between them.
        size_t end = index + 1;
        for (; end < line_.size(); end++) {
            const Placed& last = line_[end - 1];
            const Placed& next = line_[end];
            const Word& word = words_[next.word];
            if (run.note != 0 || next.begin != last.end + (next.begin == word.begin && word.blank < kSplit ? 1 : 0)) break;
            if (word.run == number) continue;
            const Run& other = runs_[word.run];
            const Sized& there = sized_[word.run - sizedFrom_];
            if (other.formula >= 0 || other.note != 0 || other.face != run.face || there.size != size || other.script != run.script || other.url != run.url ||
                other.rgb != run.rgb || other.tile != run.tile || other.decor != run.decor || (last.trail && sized.edge != 0.0) || (next.lead && there.edge != 0.0)) {
                break;
            }
        }
        const Placed& last = line_[end - 1];
        const double wide = start + last.x + last.width - x;
        if (last.end > first.begin) {
            const double base = at - rise;
            if ((run.decor & Run::kMarked) != 0) Tile(x, base - size * 0.9, wide, size * 1.12, colors_->roles.mark);
            SlideItem& item = items.emplace_back();
            item.face = run.face;
            item.rgb = run.rgb;
            item.begin = first.begin;
            item.end = last.end;
            item.x = x;
            item.y = base;
            item.width = wide;
            item.height = size;
            item.extra = sized.letters;
            const double thick = size * 0.05;
            if ((run.decor & Run::kStrike) != 0) Tile(x, base - size * 0.3, wide, thick, run.rgb);
            if ((run.decor & Run::kUnderline) != 0) Tile(x, base + size * Under(first.begin, last.end, 0.09), wide, thick, run.rgb);
            if (run.url >= 0) {
                if (style_->dashedLinks && colors_->plainLinks && run.note == 0) {
                    const double pixel = look.size / style_->text;
                    SlideItem& dashes = items.emplace_back();
                    dashes.kind = SlideItem::Kind::Dashes;
                    dashes.rgb = run.rgb;
                    dashes.x = x;
                    dashes.y = base + Under(first.begin, last.end, 0.212) * size + 0.5 * pixel;
                    dashes.width = wide;
                    dashes.height = pixel;
                }
                if (linked) links.push_back({ x, base - size * 0.95, wide, size * 1.2, urls_[static_cast<size_t>(run.url)] });
            }
            if (run.note != 0) marks.push_back({ SlideMark::Kind::Reference, run.note, std::string_view(), top });
        }
        index = end;
    }
}

// How wide the lines of a text must be, and are on as few as they may take.
void SlideFlow::WidthsOf(Piece& piece, const Look& look, double& least, double& most) {
    if (!draw_ && piece.counted && !piece.formulas && piece.lastRun == piece.firstRun + 1 && piece.first < piece.last && runs_[piece.firstRun].tile == 0) {
        const Sized run = SizeOf(runs_[piece.firstRun], look);
        const double unit = 0.001 * run.size;
        const Word* const words = words_.data() + piece.first;
        const Word* const end = words_.data() + piece.last;
        if (run.letters == 0.0) {
            uint32_t units = 0;
            for (const Word* word = words; word < end; word++) units = std::max(units, word->units);
            least = static_cast<double>(units) * unit;
        } else {
            for (const Word* word = words; word < end; word++) {
                least = std::max(least, static_cast<double>(word->units) * unit + static_cast<double>(word->end - word->begin) * run.letters);
            }
        }
        most = static_cast<double>(end[-1].from + end[-1].units) * unit + static_cast<double>(end[-1].end - words->begin) * run.letters;
        return;
    }
    SizeRuns(piece, look);
    double line = 0.0;
    double together = 0.0;
    for (uint32_t index = piece.first; index < piece.last; index++) {
        const Word& word = words_[index];
        const WordExtent extent = ExtentOf(word);
        const double wide = extent.Whole();
        if ((word.flags & Word::kBreak) != 0 || runs_[word.run].display) line = 0.0;
        const bool joined = (word.flags & (Word::kTouches | Word::kWhole)) != 0;
        together = joined ? together + extent.space + wide : wide;
        line += (line > 0.0 ? extent.space : 0.0) + wide;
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
    const Block* listEnd = nullptr;
    bool list = false;
    for (const Block& block : blocks) {
        if (before != nullptr) y += SpaceBetween(*style_, *before, block) * box.unit;
        if (!ofRight_) Add(block, box);
        else AddTurned(blocks, block, box, listEnd, list);
        if (block.type != BlockType::Anchor) before = &block;
    }
}

void SlideFlow::Add(const Block& block, const FlowBox& box) {
    FlowBox own = box;
    if (block.align != 0) own.align = AlignOf(block.align);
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
        const bool fitted = frame_->wrap && fitRight > 0.0;
        if (fitted) HoldGround(items.size(), 1, Beside(box.left, box.width));
        Tile(box.left, y, fitted ? 0.0 : box.width, height, colors_->roles.rule);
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
    if (fitRight > 0.0) place.hold = { FlowHold::Kind::Stretch, Beside(box.left, box.width) };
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

double SlideFlow::HeadingWidth(const Block& block, double size, bool bold, uint32_t rgb) {
    Look look;
    look.rgb = rgb;
    look.size = size;
    look.face = bold ? kFaceBold : 0;
    const int level = std::clamp(block.level, 1, 6);
    look.letters = style_->headingLetters[level - 1] * size / style_->headings[level - 1];
    look.heading = true;
    Piece& piece = pieces_[Keep(HeadingMarkdown(block), look, 1e9)];
    next_--;   // it is laid out next
    double least = 0.0;
    double most = 0.0;
    WidthsOf(piece, look, least, most);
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
    FlowBox own = box;
    const Turned turned(*this, SideOfNote(note), own);
    Text(note.text, TextLook(own), box.left, box.width);
    if (note.children.empty()) return;
    FlowBox inner = own;
    inner.left += 16.0 * box.unit * style_->text / 11.5;
    inner.width = std::max(box.left + box.width - inner.left, kLeastWidth);
    const Block* listEnd = nullptr;
    bool list = false;
    for (const Block& child : note.children) {
        y += std::max(SpaceAbove(*style_, child), 0.25 * style_->text) * box.unit;
        if (!ofRight_) Add(child, inner);
        else AddTurned(note.children, child, inner, listEnd, list);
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
    look.align = block.align != 0 ? AlignOf(block.align) : 1;
    const size_t marker = items.size();
    const bool marked = draw_ && style_->indent > 0.0f;
    if (marked) items.resize(marker + (block.task != 0 ? block.task : 1));
    Text(block.text, look, left, width);
    if (marked) DrawMarker(block, look, left, box.unit, depth, marker);
    if (block.children.empty()) return;
    FlowBox inner = box;
    inner.left = left;
    inner.width = width;
    inner.align = 1;
    inner.sided = false;
    inner.depth = static_cast<uint8_t>(std::min(depth + 1, 200));
    const Block& first = block.children.front();
    y += (KindOf(first) == kListKind ? static_cast<double>(style_->nestedGap) : std::max(SpaceAbove(*style_, first), static_cast<double>(style_->below[kTextKind]))) * box.unit;
    Add(block.children, inner);
}

// The marker of an item whose text begins at `left`, as items[at], and a done task's tick after it.
void SlideFlow::DrawMarker(const Block& block, const Look& look, double left, double unit, int depth, size_t at) {
    SlideItem* const mark = &items[at];
    const double size = look.size;
    const double baseline = firstBaseline_;
    const double edge = left - style_->markerGap * unit;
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
        const std::string number = right_ ? '.' + std::to_string(block.number) : std::to_string(block.number) + '.';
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
    if (draw_) items.resize(under + 2);   // what lies under its text: patched below
    FlowBox inner = box;
    inner.left += bar + padX;
    inner.width = std::max(box.width - bar - 2.0 * padX, kLeastWidth);
    inner.unit = unit * style.quoteSize;
    inner.line = box.line > 0.0 ? box.line : style.quoteLine * unit;
    inner.rgb = alert != 0 && style.quote == DeckStyle::Quote::Bar ? roles.text : roles.quoteText;
    // gaia's stand at the left also where text is in the middle.
    if (deck_->theme == DeckTheme::MarpGaia) {
        inner.align = 1;
        inner.sided = false;
    }
    y += padY;
    if (alert != 0) {
        if (ofRight_) SetWay(block.text);
        Look look = TextLook(inner);
        look.rgb = roles.alertTitles[alert];
        look.face = kFaceBold;
        const std::string marked = CurrentPictures() != nullptr ? WithMarksIn(block.text, '$', '$') : std::string();
        Text(block.text.empty() ? std::string_view(kAlertTitles[alert]) : marked.empty() ? std::string_view(block.text) : std::string_view(marked),
            look, inner.left, inner.width);
        if (block.text.empty() || CalloutHasBody(block)) Add(block.children, inner);
    } else if (block.children.empty()) {
        Text(block.text, TextLook(inner), inner.left, inner.width);
    } else {
        Add(block.children, inner);
    }
    y += padY;
    MarkPlace(block, box, index, top);
    if (!draw_) return;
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
            // At these sides of any text.
            mark.x = (end == 0) != right_ ? box.left + place.x * unit : box.left + box.width - (place.x + place.width) * unit;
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
    if (frame_->wrap && fitRight > 0.0) {
        fill.width = std::max(Extent({ under + 2, 0, 0 }), inner.left) + padX - box.left;
        HoldGround(under, 1, Beside(box.left, box.width));
    }
    fill.height = height;
    if (style.quote == DeckStyle::Quote::Box) fill.round = 4.0 * unit;
    items[under] = fill;
    if (roles.quoteFill == colors_->background) items[under].height = 0.0;
    fill.width = std::max(bar, 0.4);
    fill.round = 0.0;
    fill.rgb = alert != 0 ? roles.alerts[alert] : roles.quoteBar;
    if (bar <= 0.0) fill.height = 0.0;
    items[under + 1] = fill;
}

void SlideFlow::Code(const Block& block, const FlowBox& box) {
    const double top = y;
    const size_t index = places.size();
    places.emplace_back();
    const CodeSize size = Source(block.text, highlight_ && block.codeLanguage != kMermaidCode ? block.codeLanguage : 0, box, colors_->roles.codeTile);
    MarkPlace(block, box, index, top);
    // Its tile, which may be narrower than the column.
    places[index].width = size.width;
    places[index].unit = box.unit * size.fit;
}

// `code` and the widths of its lines, read once a slide as texts are (KeepAs).
SlideFlow::CodePiece& SlideFlow::KeepCode(std::string_view code, uint8_t language) {
    const size_t index = nextCode_++;
    if (index < codes_.size()) {
        if (codes_[index].key == code.data() && codes_[index].size == code.size()) return codes_[index];
        codes_.resize(index);
    }
    CodePiece& piece = codes_.emplace_back();
    piece.key = code.data();
    piece.size = static_cast<uint32_t>(code.size());
    piece.language = language;
    piece.first = static_cast<uint32_t>(codeLines_.size());
    piece.begin = kNoBlank;
    piece.classes = 0;
    piece.widest = 0.0;
    const uint16_t* const advances = fonts_.Advances(kFaceCode);
    const bool even = Printable(code, true) && std::all_of(advances + 33, advances + 127, [&](uint16_t advance) { return advance == advances[' ']; });
    if (!even) {
        ShowCode(piece, code);
        if (ofRight_) ShapeCode(piece);
    }
    const std::string_view lines = even ? code : std::string_view(text).substr(piece.begin, text.size() - 1 - piece.begin);
    for (size_t at = 0;;) {
        const size_t end = std::min(lines.find('\n', at), lines.size());
        const double wide = even ? static_cast<double>((end - at) * advances[' ']) * 0.001 : Measure(lines.substr(at, end - at), kFaceCode);
        codeLines_.push_back(wide);
        piece.widest = std::max(piece.widest, wide);
        if (end == lines.size()) break;
        at = end + 1;
    }
    piece.last = static_cast<uint32_t>(codeLines_.size());
    return piece;
}

// The lines of `code` as they are shown, a tab as a blank and without other control characters, each with a line
// feed at its end, and the classes of their characters.
void SlideFlow::ShowCode(CodePiece& piece, std::string_view code) {
    piece.begin = static_cast<uint32_t>(text.size());
    text.reserve(text.size() + code.size() + 1);
    piece.classes = static_cast<uint32_t>(classes_.size());
    if (piece.language != 0) {
        classes_.resize(classes_.size() + code.size() + 1);
        ClassifyCode(piece.language, code, classes_.data() + piece.classes);
    }
    uint8_t* const classes = classes_.data() + piece.classes;
    size_t shown = 0;
    for (size_t at = 0; at < code.size();) {
        const size_t begin = at;
        while (at < code.size() && (static_cast<unsigned char>(code[at]) >= 32 || code[at] == '\n')) at++;
        text.append(code, begin, at - begin);
        if (piece.language != 0 && shown != begin) std::memmove(classes + shown, classes + begin, at - begin);
        shown += at - begin;
        for (; at < code.size() && static_cast<unsigned char>(code[at]) < 32 && code[at] != '\n'; at++) {
            if (code[at] != '\t') continue;
            text += ' ';
            if (piece.language != 0) classes[shown] = classes[at];
            shown++;
        }
    }
    text += '\n';
    if (piece.language == 0) return;
    classes[shown] = static_cast<uint8_t>(kCodePlain);
    classes_.resize(piece.classes + shown + 1);
}

// Lines of code on `tile`. Those too long for the column make it smaller, to half its size at most, as Marp's
// themes do, before they break.
SlideFlow::CodeSize SlideFlow::Source(std::string_view code, uint8_t language, const FlowBox& box, uint32_t tile) {
    const DeckStyle& style = *style_;
    const double unit = box.unit;
    FlowBox own = box;
    const Turned turned(*this, false, own);   // code runs from the left
    const double padX = std::min(style.blockPadX * unit, box.width * 0.2);
    const double padY = style.blockPadY * unit;
    const double room = box.width - 2.0 * padX;
    if (!code.empty() && code.back() == '\n') code.remove_suffix(1);
    CodePiece& piece = KeepCode(code, language);
    double size = style.block * unit;
    const double fit = piece.widest * size > room ? std::max(0.5, room / (piece.widest * size)) : 1.0;
    size *= fit;
    const double line = style.blockLine * unit * fit;
    const double left = box.left;
    double width = box.width;
    if (frame_->wrap) width = std::min(box.width, piece.widest * size + 2.0 * padX);
    const bool fitted = frame_->wrap && fitRight > 0.0;
    const double top = y;
    const size_t under = items.size();
    const size_t grounds = 1 + (style.blockBorder > 0.0f ? 1 : 0);
    if (draw_) items.resize(under + grounds);
    if (fitted) HoldGround(under, grounds, Beside(left, box.width));
    y += padY;
    const double right = left + padX + room;
    if (draw_ && piece.begin == kNoBlank) ShowCode(piece, code);
    uint32_t at = piece.begin;        // of line `reached`, once it is asked for
    uint32_t reached = piece.first;
    for (uint32_t index = piece.first; index < piece.last; index++) {
        if (!draw_ && left + padX + codeLines_[index] * size <= right + kSame) {
            y += line;                // it does not break, wherever its colours change
            continue;
        }
        if (piece.begin == kNoBlank) ShowCode(piece, code);
        if (at == kNoBlank) at = piece.begin;
        for (; reached < index; reached++) at = static_cast<uint32_t>(text.find('\n', at)) + 1;
        const size_t tint = items.size();
        const uint8_t first = language != 0 && text[at] != '\n' ? classes_[piece.classes + at - piece.begin] : static_cast<uint8_t>(kCodePlain);
        const bool tinted = first == kCodeInserted || first == kCodeDeleted;
        if (tinted && fitted) HoldGround(tint, 1, Beside(left, box.width));
        if (tinted) Tile(left, y, width, line, first == kCodeInserted ? colors_->roles.inserted : colors_->roles.deleted);
        const double lineTop = y;
        at = CodeLine(piece, at, left + padX, right, line, size);
        reached = index + 1;
        if (tinted && draw_) items[tint].height = y - lineTop;
    }
    y += padY;
    if (!draw_) return { fit, width };
    SlideItem fill;
    fill.kind = SlideItem::Kind::Fill;
    fill.rgb = tile;
    fill.x = left;
    fill.y = top;
    fill.width = width;
    fill.height = y - top;
    fill.round = style.blockRadius * unit;
    items[under] = fill;
    if (style.blockBorder > 0.0f) {
        fill.kind = SlideItem::Kind::Frame;
        fill.rgb = colors_->blockBorder;
        fill.extra = style.blockBorder * unit;
        items[under + 1] = fill;
    }
    return { fit, width };
}

// A line of code, from text[at] to its line feed, between `left` and `right` on as many lines as it takes; what
// follows it.
uint32_t SlideFlow::CodeLine(const CodePiece& piece, uint32_t at, double left, double right, double line, double size) {
    const uint32_t end = static_cast<uint32_t>(text.find('\n', at));
    if (ofRight_ && HasRightCode(at, end)) return RightCodeLine(piece, at, left, right, line, size);
    const std::string_view shown(text.data(), end);
    const uint8_t* const classes = classes_.data() + piece.classes;
    const uint32_t start = piece.begin;
    double x = left;
    for (uint32_t run = at; run < end;) {
        uint32_t stop = end;
        uint8_t color = 0;
        if (piece.language != 0) {
            color = kCodeColorOfClass[classes[run - start] & 15];
            stop = static_cast<uint32_t>(CodeRunEnd(shown.substr(start), classes, run - start, end - start) + start);
        }
        double wide = Measure(shown.substr(run, stop - run), kFaceCode) * size;
        if (x + wide > right + kSame) {
            // As much of it as the line holds; a character at least.
            uint32_t cut = run;
            wide = 0.0;
            while (cut < stop) {
                const uint32_t next = static_cast<uint32_t>(NextCharacter(shown, cut));
                const double one = Measure(shown.substr(cut, next - cut), kFaceCode) * size;
                if (x + wide + one > right + kSame && (cut > run || x > left)) break;
                wide += one;
                cut = next;
            }
            stop = cut;
        }
        const size_t ink = draw_ ? shown.find_first_not_of(' ', run) : stop;
        if (ink < stop) {
            const double skip = Measure(shown.substr(run, ink - run), kFaceCode) * size;
            SlideItem& item = items.emplace_back();
            item.face = kFaceCode;
            item.rgb = piece.language == 0 ? colors_->roles.plainCode : colors_->roles.tokens[color];
            item.begin = static_cast<uint32_t>(ink);
            item.end = stop;
            item.x = x + skip;
            item.y = y + LineBaseline(line, size);
            item.width = wide - skip;
            item.height = size;
        }
        x += wide;
        run = stop;
        // The next character has no room left on it.
        if (run < end && x + Measure(shown.substr(run, NextCharacter(shown, run) - run), kFaceCode) * size > right + kSame) {
            y += line;
            x = left;
        }
    }
    y += line;
    return end + 1;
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
    const Point from = Here();
    SlideItem& item = NewItem();
    item.kind = SlideItem::Kind::Formula;
    item.begin = static_cast<uint32_t>(formulas.size());
    item.rgb = box.rgb;
    item.x = box.left + (fitRight > 0.0 ? 0.0 : (box.width - formula.Width()) * 0.5);
    item.y = y + pad + formula.Ascent();
    item.width = formula.Width();
    if (fitRight > 0.0) HoldLine(from, 2, box.left + formula.Width(), Beside(box.left, box.width));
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
    const size_t cells = next_;
    const size_t rows = block.rows.size();
    std::vector<double> least(count, look.size), most(count, look.size);
    const size_t number = nextTable_++;
    if (!draw_ && number < tablePieces_.size() && tablePieces_[number].key == &block && tablePieces_[number].cells == cells) {
        // As before, but for the text's size.
        const TablePiece& known = tablePieces_[number];
        next_ += known.count;
        for (size_t column = 0; column < count; column++) {
            least[column] = columnWidths_[known.widths + column] * look.size;
            most[column] = columnWidths_[known.widths + count + column] * look.size;
        }
    } else {
        bool unsettled = false;
        for (size_t row = 0; row < rows; row++) {
            look.face = row == 0 && style.boldHead ? kFaceBold : 0;
            look.rgb = row == 0 ? colors_->headText : box.rgb;
            for (size_t column = 0; column < count; column++) {
                if (ofRight_) SetWay(block.rows[row][column]);
                Piece& piece = pieces_[Keep(block.rows[row][column], look, box.width)];
                double needed = 0.0;
                double wished = 0.0;
                WidthsOf(piece, look, needed, wished);
                least[column] = std::max(least[column], needed);
                most[column] = std::max(most[column], wished);
                piece.most = piece.counted && !piece.formulas && piece.lastRun == piece.firstRun + 1 && runs_[piece.firstRun].note == 0 && !ofRight_ ? wished / look.size : -1.0;
                unsettled = unsettled || piece.formulas;
            }
        }
        if (!unsettled && number <= tablePieces_.size()) {
            tablePieces_.resize(number);
            tablePieces_.push_back({ &block, static_cast<uint32_t>(cells), static_cast<uint32_t>(next_ - cells), static_cast<uint32_t>(columnWidths_.size()) });
            for (const double width : least) columnWidths_.push_back(width / look.size);
            for (const double width : most) columnWidths_.push_back(width / look.size);
        }
    }
    const double edges = (style.grid == DeckStyle::Grid::All ? rule : 0.0) + 2.0 * padX;
    for (size_t column = 0; column < count; column++) {
        least[column] += edges;
        most[column] += edges;
    }
    const double outer = style.grid == DeckStyle::Grid::All ? rule : 0.0;
    const std::vector<double> widths = ColumnWidths(least, most, std::max(box.width - outer, 1.0), style.wideTables && !(frame_->wrap && fitRight > 0.0));
    double width = outer;
    for (const double column : widths) width += column;
    const double free = fitRight > 0.0 ? 0.0 : std::max(box.width - width, 0.0);
    const double left = box.left + (box.align == 2 ? free * 0.5 : box.align == 3 ? free : 0.0);
    const Point from = Here();
    const double columnFit = std::exchange(fitRight, 0.0);   // its own columns have their widths

    size_t cell = cells;
    const double top = y;
    const double half = style.grid == DeckStyle::Grid::All ? rule * 0.5 : 0.0;
    std::vector<double> rooms(count);
    const double usual = look.line;
    for (size_t column = 0; column < count; column++) rooms[column] = std::max(widths[column] - edges, kLeastWidth);
    std::vector<double> lines;   // between the rows
    lines.push_back(top);
    y += outer * 0.5;
    for (size_t row = 0; row < rows; row++) {
        const bool head = row == 0;
        if (ofRight_) look.line = RowLine(cell, count, look.size, usual);
        const double rowTop = y;
        uint32_t fill = head ? colors_->head : colors_->background;
        if (!head && style.stripes != 0 && (row & 1) == (style.stripes & 1)) fill = colors_->stripe;
        const size_t ground = items.size();
        if (fill != colors_->background) Tile(left, rowTop - outer * 0.5, width, 0.0, fill);
        double x = left + outer * 0.5;       // of a cell that is drawn
        double bottom = rowTop + 2.0 * padY + look.line;
        look.face = head && style.boldHead ? kFaceBold : 0;
        look.rgb = head ? colors_->headText : box.rgb;
        const double cellTop = rowTop + padY + half;
        const double single = cellTop + look.line + padY + half;   // below cells of one line
        for (size_t column = 0; column < count; column++, cell++) {
            Piece& piece = pieces_[cell];
            if (!draw_ && piece.most >= 0.0 && piece.most * look.size <= rooms[column]) {
                bottom = std::max(bottom, single);
                continue;
            }
            const int align = block.rows.Align(column);
            look.align = align == 0 ? 2 : align == 1 ? 3 : (head ? style.middleHead : style.middleCells) ? 2 : 1;
            y = cellTop;
            if (!ofRight_) {
                Lines(piece, look, x + edges * 0.5, rooms[column]);
            } else {
                if (look.align != 2) look.align = align == 1 ? AlignOf(3) : rightPieces_[cell].right == right_ ? 1 : 3;
                RightLines(cell, look, x + edges * 0.5, rooms[column]);
            }
            bottom = std::max(bottom, y + padY + half);
            x += widths[column];
        }
        const double below = style.grid == DeckStyle::Grid::All ? 0.0 : head ? style.headLine * unit
            : row + 1 < rows || style.lastLine ? rule : 0.0;
        y = bottom + below;
        if (draw_ && fill != colors_->background) items[ground].height = y - rowTop + outer;
        if (style.grid == DeckStyle::Grid::Rows && below > 0.0) Tile(left, bottom, width, below, colors_->grid);
        lines.push_back(y);
        table.rows.push_back(static_cast<float>(y - rowTop));
    }
    y += outer * 0.5;
    if (draw_ && style.grid == DeckStyle::Grid::All) {
        for (const double line : lines) Tile(left, line - (line == top ? 0.0 : rule * 0.5), width, rule, colors_->grid);
        double x = left;
        for (size_t column = 0; column <= count; column++) {
            Tile(x, top, rule, y - top, colors_->grid);
            if (column < count) x += widths[column];
        }
    }
    for (const double column : widths) table.columns.push_back(static_cast<float>(column));
    MarkPlace(block, box, index, top);
    places[index].x = left;
    places[index].width = width;
    fitRight = columnFit;
    if (box.align >= 2 && fitRight > 0.0) {
        const double beside = Beside(box.left, box.width);
        HoldLine(from, box.align, left + width, beside);
        places[index].hold = { box.align == 2 ? FlowHold::Kind::Middle : FlowHold::Kind::Right, left + width + beside };
    }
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
        const bool held = box.align >= 2 && fitRight > 0.0;
        double x = box.left + (box.align >= 2 && !held ? (box.width - width) * (box.align == 2 ? 0.5 : 1.0) : 0.0);
        const double right = x + width;
        const Point from = Here();
        for (; first < last; first++) {
            const Shown& one = shown[first];
            SlideItem& item = NewItem();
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
            if (held) place.hold = { box.align == 2 ? FlowHold::Kind::Middle : FlowHold::Kind::Right, right + Beside(box.left, box.width) };
            if (draw_ && linked && !one.source->link.empty()) links.push_back({ item.x, item.y, item.width, item.height, SharedUrl(one.source->link) });
            x += one.width + gap;
        }
        if (held) HoldLine(from, box.align, right, Beside(box.left, box.width));
        pictureRows.push_back(height);
        y += height + (last < shown.size() ? gap : 0.0);
    }
}

// What stands for images that cannot all be shown: their texts, else their sources.
void SlideFlow::ImageText(const Block& block, const FlowBox& box) {
    const Look look = TextLook(box);
    const uint32_t piece = KeepAs(reinterpret_cast<const char*>(block.image.get()), 0, look, box.width, [&] {
        const auto textOf = [&](size_t at) {
            const ImageSource& source = at == 0 ? *block.image : block.image->row[at - 1];
            const std::string& alt = at == 0 ? block.text : source.alt;
            return !alt.empty() ? std::string_view(alt) : !source.src.empty() ? std::string_view(source.src) : std::string_view("image");
        };
        constexpr std::string_view kBetween = " \xC2\xB7 ";
        if (ofRight_) {
            SetWay(textOf(0));
            BeginShapes();
            for (size_t at = 0; at <= block.image->row.size(); at++) {
                if (at > 0) AddShape(kBetween, 0, 0);
                AddShape(textOf(at), 0, 0);
            }
            EndShapes();
        }
        for (size_t at = 0; at <= block.image->row.size(); at++) {
            const ImageSource& source = at == 0 ? *block.image : block.image->row[at - 1];
            Run run;
            run.rgb = look.rgb;
            run.spaced = true;
            if (at > 0) AddText(kBetween, run);
            if (!source.link.empty()) {
                run.url = Url(source.link);
                if (!colors_->plainLinks) run.rgb = colors_->roles.link;
            }
            AddText(textOf(at), run);
        }
    });
    const double room = std::max(box.width, kLeastWidth);
    if (!ofRight_) Lines(pieces_[piece], look, box.left, room);
    else RightLines(piece, look, box.left, room);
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
    const Point from = Here();
    SlideItem& item = NewItem();
    item.kind = SlideItem::Kind::Image;
    item.begin = static_cast<uint32_t>(image.index);
    const bool middle = !frame_->wrap || box.align >= 2;
    const bool held = middle && fitRight > 0.0;
    item.x = box.left + (middle && !held ? (box.width - width) * 0.5 : 0.0);
    if (held) HoldLine(from, 2, box.left + width, Beside(box.left, box.width));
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
    places.back().hold = {};
    if (held) places.back().hold = { FlowHold::Kind::Middle, box.left + width + Beside(box.left, box.width) };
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
    const auto widthOf = [&](std::string_view text) { return fonts_.LineWidth(text, line.size, line.letters); };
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
    double letters = line.letters;
    shown = fonts_.LineOf(shown, 0, letters);
    Letters(letters);
    fonts_.Show(out_, 0, shown, line.align == 2 ? line.x - width * 0.5 : line.align == 3 ? line.x - width : line.x, height_ - line.baseline, line.size, letters);
}

} // namespace TinyPdf::Internal
