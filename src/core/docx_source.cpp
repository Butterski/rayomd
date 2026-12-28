// SPDX-License-Identifier: Apache-2.0

#include "docx_source.h"

#include "dialect.h"
#include "embeds.h"
#include "label.h"

#include <algorithm>
#include <cstring>

namespace TinyPdf::Internal::Docx {
namespace {

constexpr size_t kNone = std::string_view::npos;

bool IsBlank(char c) {
    return c == ' ' || c == '\t';
}

bool IsDigit(char c) {
    return c >= '0' && c <= '9';
}

bool StartsWith(std::string_view text, std::string_view start) {
    return text.compare(0, start.size(), start) == 0;
}

std::string_view TrimEnd(std::string_view line) {
    while (!line.empty() && (IsBlank(line.back()) || line.back() == '\r')) line.remove_suffix(1);
    return line;
}

// The bytes `a` and `b` begin with alike.
size_t CommonStart(std::string_view a, std::string_view b) {
    const size_t limit = std::min(a.size(), b.size());
    size_t n = 0;
    while (n + 16 <= limit && std::memcmp(a.data() + n, b.data() + n, 16) == 0) n += 16;
    while (n < limit && a[n] == b[n]) n++;
    return n;
}

// Where each line of `text` starts, after a byte order mark, and as an end the offset after the
// line feed its last line lacks.
void LineStarts(std::string_view text, std::vector<uint32_t>& lines) {
    lines.clear();
    lines.reserve(text.size() / 40 + 2);
    size_t at = StartsWith(text, "\xEF\xBB\xBF") ? 3 : 0;
    lines.push_back(static_cast<uint32_t>(at));
    while (at < text.size()) {
        const void* const feed = std::memchr(text.data() + at, '\n', text.size() - at);
        if (feed == nullptr) break;
        at = static_cast<size_t>(static_cast<const char*>(feed) - text.data()) + 1;
        lines.push_back(static_cast<uint32_t>(at));
    }
    lines.push_back(static_cast<uint32_t>(text.size() + 1));
}

InlinePiece Copied(size_t at, size_t from, size_t length) {
    return { static_cast<uint32_t>(at), static_cast<uint32_t>(length), static_cast<uint32_t>(from),
             static_cast<uint32_t>(length), true };
}

InlinePiece Thing(size_t at, size_t length, size_t from, size_t size) {
    return { static_cast<uint32_t>(at), static_cast<uint32_t>(length), static_cast<uint32_t>(from),
             static_cast<uint32_t>(size), false };
}

// Whether only the characters of a table's separator line, and of the markers before it, are there.
bool IsSeparatorLine(std::string_view line) {
    bool dash = false;
    for (const char c : line) {
        if (c == '-') dash = true;
        else if (c != '|' && c != ':' && c != '>' && !IsBlank(c)) return false;
    }
    return dash;
}

bool IsFence(std::string_view text) {
    return StartsWith(text, "```") || StartsWith(text, "~~~");
}

// Whether that fence is a formula's: "math" stands behind it alone, in any letter case.
bool IsMathFence(std::string_view text) {
    const std::string_view word = "math";
    const size_t at = std::min(text.find_first_not_of("`~ \t"), text.size());
    text = IsFence(text) ? TrimEnd(text.substr(at)) : std::string_view();
    return std::equal(text.begin(), text.end(), word.begin(), word.end(), [](char a, char b) { return static_cast<char>(a | 0x20) == b; });
}

// Where a resolved reference link's "(<destination>)", which the parser put after "[text]" in place
// of "[label]", ends at text[at], and where `line` goes on after the label it stands for; false when
// none is there.
bool SkipReference(std::string_view text, size_t& at, std::string_view line, size_t& i) {
    if (at == 0 || i == 0 || text[at - 1] != ']' || line[i - 1] != ']' || text.compare(at, 2, "(<") != 0) return false;
    const size_t end = text.find(">)", at + 2);
    if (end == kNone) return false;
    size_t label = i;
    while (label < line.size() && IsBlank(line[label])) label++;
    if (label < line.size() && line[label] == '[') {
        const size_t close = line.find(']', label + 1);
        if (close == kNone) return false;
        i = close + 1;
    }
    at = end + 2;
    return true;
}

// The byte of a text's source that byte `offset` of the text is or, with `end`, where the source of the one before it ends.
// The pieces cover the text.
size_t PlaceOf(const std::vector<InlinePiece>& pieces, size_t offset, bool end) {
    for (const InlinePiece& piece : pieces) {
        const size_t stop = static_cast<size_t>(piece.at) + piece.length;
        if (end ? offset > stop : offset >= stop) continue;
        if (piece.copied) return piece.from + (offset - piece.at);
        return end ? static_cast<size_t>(piece.from) + piece.size : piece.from;
    }
    return pieces.empty() ? 0 : static_cast<size_t>(pieces.back().from) + pieces.back().size;
}

} // namespace

SourceText::SourceText(const std::string& markdown, const Footnotes& notes)
    : original_(markdown), text_(markdown), notes_(notes), references_(ReferenceTrace::Current()) {
    if (references_ != nullptr && !references_->Named()) references_ = nullptr;
    if (ObsidianDialect() && RewriteDocument(markdown, rewritten_)) text_ = rewritten_;
    LineStarts(text_, lines_);
    if (text_.data() != original_.data()) LineStarts(original_, originalLines_);
}

std::string_view SourceText::Line(size_t line) const {
    std::string_view view = text_.substr(lines_[line], lines_[line + 1] - 1 - lines_[line]);
    if (!view.empty() && view.back() == '\r') view.remove_suffix(1);
    return view;
}

size_t SourceText::LineAt(size_t offset) const {
    const auto after = std::upper_bound(lines_.begin(), lines_.end() - 1, static_cast<uint32_t>(offset));
    return after == lines_.begin() ? 0 : static_cast<size_t>(after - lines_.begin()) - 1;
}

size_t SourceText::First(const Traced& traced, size_t offset) {
    const auto found = std::upper_bound(traced.pieces.begin(), traced.pieces.end(), offset,
        [](size_t at, const InlinePiece& piece) { return at < static_cast<size_t>(piece.at) + piece.length; });
    return static_cast<size_t>(found - traced.pieces.begin());
}

// ---- where the writer is ------------------------------------------------------------------------

const SourceText::Typed* SourceText::CaptionOf(const std::vector<Typed>* typed) {
    if (typed == nullptr) return nullptr;
    const auto found = std::find_if(typed->begin(), typed->end(), [](const Typed& one) { return one.kind >= Typed::Caption; });
    return found != typed->end() ? &*found : nullptr;
}

bool SourceText::GoesOn(const Block& block) const {
    if (references_ == nullptr) return false;
    size_t line = block.sourceLine;
    if (block.sourceLine == kNoSourceLine) {
        const Typed* const caption = CaptionOf(TypedAs(block.text));
        if (caption == nullptr) return false;
        line = caption->line;
    }
    return line >= first_ && line < end_;
}

bool SourceText::EnterBlock(const Block& block, const Block* next) {
    block_.Clear();
    runs_.Clear();
    ranged_ = false;
    tableLine_ = kNoLine;
    part_ = nullptr;
    size_t line = block.sourceLine, stop = line + std::max<size_t>(1, block.sourceLines);
    if (block.sourceLine == kNoSourceLine) {
        const Typed* const caption = CaptionOf(TypedAs(block.text));
        if (caption != nullptr && caption->line != kNoSourceLine && next != nullptr && next->sourceLine != kNoSourceLine) {
            line = std::min(caption->line, next->sourceLine);
            stop = std::max(caption->line + std::max(1u, caption->lines), next->sourceLine + std::max<uint32_t>(1, next->sourceLines));
        }
    }
    if (line == kNoSourceLine || line + 1 >= lines_.size()) {
        first_ = cursor_ = caption_ = end_ = budget_ = 0;
        return false;
    }
    first_ = cursor_ = caption_ = line;
    end_ = std::min(lines_.size() - 1, stop);
    budget_ = 4 * (end_ - cursor_) + 64;
    base_ = Original(lines_[cursor_], false);
    baseEnd_ = end_ + 1 == lines_.size() ? original_.size() : Original(lines_[end_], false);
    return true;
}

bool SourceText::LinesOf(const Block& first, const Block& last, size_t& begin, size_t& end) const {
    if (first.sourceLine == kNoSourceLine || last.sourceLine == kNoSourceLine || last.sourceLine < first.sourceLine ||
        last.sourceLine + size_t(1) >= lines_.size()) {
        return false;
    }
    const size_t stop = std::min(lines_.size() - 1, last.sourceLine + std::max<size_t>(1, last.sourceLines));
    begin = Original(lines_[first.sourceLine], false);
    end = stop + 1 == lines_.size() ? original_.size() : Original(lines_[stop], false);
    return begin <= end;
}

bool SourceText::EnterNote(size_t number) {
    block_.Clear();
    runs_.Clear();
    ranged_ = false;
    tableLine_ = kNoLine;
    part_ = nullptr;
    first_ = cursor_ = caption_ = end_ = budget_ = 0;
    if (!noteLinesFound_) {
        noteLinesFound_ = true;
        noteLines_.assign(notes_.notes.size(), kNoSourceLine);
        for (size_t line = 0; line + 1 < lines_.size(); line++) {
            std::string_view text = Line(line);
            while (!text.empty() && (IsBlank(text[0]) || text[0] == '>')) text.remove_prefix(1);
            if (!StartsWith(text, "[^")) continue;
            const size_t close = text.find(']');
            if (close == kNone || close + 1 >= text.size() || text[close + 1] != ':') continue;
            const auto found = notes_.numbers.find(NormalizeReferenceLabel(text.substr(2, close - 2)));
            if (found == notes_.numbers.end() || found->second <= 0) continue;
            const size_t index = static_cast<size_t>(found->second) - 1;
            if (index < noteLines_.size() && noteLines_[index] == kNoSourceLine) noteLines_[index] = static_cast<uint32_t>(line);
        }
    }
    if (number == 0 || number > noteLines_.size() || noteLines_[number - 1] == kNoSourceLine) return false;
    // The definition's lines, as ReadFootnoteDefinition takes them: indented ones, also after blank
    // lines, and text that goes on without indentation.
    first_ = cursor_ = caption_ = noteLines_[number - 1];
    end_ = cursor_ + 1;
    const auto indented = [&](size_t line) {
        const std::string_view text = Line(line);
        return StartsWith(text, "    ") || text.substr(0, 4).find('\t') != kNone;
    };
    while (end_ + 1 < lines_.size()) {
        if (TrimEnd(Line(end_)).empty()) {
            size_t next = end_ + 1;
            while (next + 1 < lines_.size() && TrimEnd(Line(next)).empty()) next++;
            if (next + 1 >= lines_.size() || !indented(next)) break;
            end_ = next;
        }
        if (!indented(end_) && StartsWith(Line(end_), "[^")) break;
        end_++;
    }
    budget_ = 4 * (end_ - cursor_) + 64;
    base_ = Original(lines_[cursor_], false);
    baseEnd_ = end_ + 1 == lines_.size() ? original_.size() : Original(lines_[end_], false);
    return true;
}

bool SourceText::TakeRange(size_t& begin, size_t& end) {
    if (!ranged_) return false;
    ranged_ = false;
    begin = rangeBegin_;
    end = rangeEnd_;
    return true;
}

void SourceText::SetRange(size_t begin, size_t end) {
    ranged_ = begin >= base_ && end >= begin;
    rangeBegin_ = begin;
    rangeEnd_ = end;
}

// ---- lines ----------------------------------------------------------------------------------------

// Where the content of `line` may start: at its start, and after each marker of the containers it may
// be in (white space, '>', a list marker, a task box, a footnote's or a callout's label) and each comment
// before it.
void SourceText::Starts(std::string_view line, std::vector<uint32_t>& starts) const {
    starts.clear();
    starts.push_back(0);
    const auto add = [&](size_t at) {
        if (at > starts.back()) starts.push_back(static_cast<uint32_t>(at));
    };
    size_t at = 0;
    for (int tokens = 0; tokens < 64; tokens++) {
        while (at < line.size() && IsBlank(line[at])) at++;
        add(at);
        if (at >= line.size()) return;
        const auto ends = [&](size_t after) { return after >= line.size() || IsBlank(line[after]); };
        const auto blank = [&](size_t after) { return after < line.size() && IsBlank(line[after]); };   // as a list marker needs
        const char c = line[at];
        size_t after = 0;
        if (c == '>') {
            after = at + 1;
        } else if (c == '-' || c == '*' || c == '+') {
            if (blank(at + 1)) after = at + 1;
        } else if (IsDigit(c)) {
            size_t digits = at;
            while (digits < line.size() && IsDigit(line[digits])) digits++;
            if (digits < line.size() && (line[digits] == '.' || line[digits] == ')') && blank(digits + 1)) after = digits + 1;
        } else if (line.compare(at, 4, "<!--") == 0) {
            if (const size_t close = line.find("-->", at + 4); close != kNone) after = close + 3;
        } else if (c == '[' && at + 2 < line.size()) {
            const char next = line[at + 1];
            const size_t close = line.find(']', at);
            if (line[at + 2] == ']' && (next == ' ' || next == 'x' || next == 'X') && ends(at + 3)) {
                after = at + 3;
            } else if (next == '^' && close != kNone && close + 1 < line.size() && line[close + 1] == ':') {
                after = close + 2;
            } else if (next == '!' && line[at + 2] != '[' && close != kNone) {   // no picture in a link
                after = close + 1;
                if (after < line.size() && (line[after] == '+' || line[after] == '-')) after++;
            }
        }
        if (after == 0) return;
        at = std::min(after, line.size());
        add(at);
    }
}

// `text` from `at` on against the content of `line` from `start` to its end: the offset in `text`
// behind it, with what each byte comes from in `pieces`, or kNone. A line of a block's text ends at a
// space or line feed, or with the text.
size_t SourceText::MatchLine(std::string_view text, size_t at, size_t line, size_t start,
    std::vector<InlinePiece>& pieces) const {
    const std::string_view content = TrimEnd(Line(line));
    if (start >= content.size() || at >= text.size()) return kNone;
    // Blanks that are left of the ones before a paragraph with a line end in it.
    size_t blanks = 0;
    while (blanks < start && at + blanks < text.size() && text[at + blanks] == ' ' && content[start - blanks - 1] == ' ') blanks++;
    const size_t kept = pieces.size();
    size_t i = content[start] == ' ' ? start : start - blanks;
    for (;;) {
        const size_t same = CommonStart(content.substr(i), text.substr(at));
        if (same != 0) pieces.push_back(Copied(at, lines_[line] + i, same));
        i += same;
        at += same;
        const size_t reference = at, label = i;
        if (at < text.size() && SkipReference(text, at, content, i)) {
            pieces.push_back(Thing(reference, at - reference, lines_[line] + label, i - label));
            continue;
        }
        if (i == content.size() && (at == text.size() || text[at] == ' ' || text[at] == '\n')) return at;
        pieces.resize(kept);
        return kNone;
    }
}

// The whole of `text`, lines joined by spaces and line feeds, from `line` on: `last` its last line.
bool SourceText::MatchText(std::string_view text, size_t line, std::vector<InlinePiece>& pieces, size_t& last) {
    std::vector<uint32_t> starts;
    Starts(Line(line), starts_);
    starts.swap(starts_);
    // Markers without text; a box is some.
    if (const std::string_view content = TrimEnd(Line(line)); content.empty() || (starts.size() > 1 && starts.back() == Line(line).size() && content.back() != ']')) return false;
    for (const uint32_t start : starts) {
        pieces.clear();
        size_t at = MatchLine(text, 0, line, start, pieces);
        size_t here = line;
        while (at != kNone && at < text.size()) {
            // The line end, with the markers of the next line, is the space or line feed between them.
            const size_t end = lines_[here] + TrimEnd(Line(here)).size();
            const size_t join = pieces.size();
            pieces.push_back(Thing(at, 1, end, 0));
            size_t next = kNone;
            for (size_t candidate = here + 1; candidate < end_; candidate++) {
                const std::string_view content = Line(candidate);
                Starts(content, starts_);
                for (size_t k = 0; k < starts_.size() && next == kNone; k++) {
                    next = MatchLine(text, at + 1, candidate, starts_[k], pieces);
                }
                here = candidate;
                // A definition among an item's lines is not in its text.
                if (next != kNone || content.find("]:") == kNone) break;
            }
            if (next != kNone) pieces[join].size = pieces[join + 1].from - pieces[join].from;
            at = next;
        }
        if (at != kNone) {
            last = here;
            return true;
        }
    }
    return false;
}

void SourceText::SetBlock(std::string_view text, std::vector<InlinePiece>& pieces) {
    if (!pieces.empty()) {
        const InlinePiece& last = pieces.back();
        SetRange(Original(pieces.front().from, false), Original(static_cast<size_t>(last.from) + last.size, true));
    }
    ToOriginal(pieces);
    block_.data = text.data();
    block_.size = text.size();
    block_.pieces.swap(pieces);
}

// `text` written of `typed`, whose own bytes come from where typed_ says.
void SourceText::SetTyped(std::string_view text, const Typed& typed) {
    pieces_.clear();
    ComposePieces(typed.pieces, 0, typed_, pieces_);
    const size_t begin = PlaceOf(typed_, typed.begin, false), end = PlaceOf(typed_, typed.end, true);
    SetBlock(text, pieces_);
    SetRange(Original(begin, false), Original(std::max(begin, end), true));
}

// A caption, or a part of a paragraph in pieces, by the whole paragraph it stands in.
bool SourceText::FindPart(std::string_view text, const Typed& typed) {
    if (typed.line != kNoSourceLine && (typed.line < first_ || typed.line >= end_)) return false;
    const bool caption = typed.kind == Typed::Caption;
    // The next part of the paragraph found last, or of another one like it.
    const bool same = !caption && part_ != nullptr && part_->text == typed.text && typed.begin >= part_->end;
    for (size_t line = caption ? caption_ : same ? partLine_ : cursor_; line < end_ && budget_ > 0; line++, budget_--) {
        size_t last = 0;
        if (!MatchText(typed.text, line, typed_, last)) continue;
        if (caption) {
            caption_ = last + 1;
        } else {
            part_ = &typed;
            partLine_ = line;
            cursor_ = std::max(cursor_, last + 1);
        }
        SetTyped(text, typed);
        return true;
    }
    return false;
}

// A caption in the info string of its listing's fence: ```{#lst:x .python caption="words"}.
bool SourceText::FindListing(std::string_view text, const Typed& typed) {
    const std::string_view name = std::string_view(typed.text).substr(0, typed.text.find(' '));
    const std::string_view words = std::string_view(typed.text).substr(typed.begin, typed.end - typed.begin);
    for (size_t line = caption_; line < end_ && budget_ > 0; line++, budget_--) {
        const std::string_view content = TrimEnd(Line(line));
        Starts(content, starts_);
        const size_t fence = starts_.back();
        if (!IsFence(content.substr(std::min(fence, content.size())))) continue;
        const Label label = LabelAt(content, content.find('{', fence));
        const std::string_view value = label.Value("caption");
        const size_t at = value.find(words);
        if (label.kind != Label::Listing || label.name != name || at == kNone) continue;
        caption_ = line + 1;
        typed_.assign(1, Copied(typed.begin, lines_[line] + static_cast<size_t>(value.data() - content.data()) + at, words.size()));
        SetTyped(text, typed);
        return true;
    }
    return false;
}

// Whether `text` stands in a line that is not passed yet and lies above `typed`: a paragraph with the
// words of a picture below it.
bool SourceText::StandsBefore(std::string_view text, const Typed& typed) {
    if (part_ != nullptr && part_->text == typed.text) return false;   // the next part
    size_t last = 0;
    for (size_t line = cursor_; line < std::min<size_t>(typed.line, end_) && budget_ > 0; line++, budget_--) {
        if (typed.kind == Typed::Listing ? Line(line).find("caption=") != kNone : MatchText(typed.text, line, pieces_, last)) return false;
        if (MatchText(text, line, pieces_, last)) return true;
    }
    return false;
}

void SourceText::Text(std::string_view text) {
    block_.Clear();
    runs_.Clear();
    ranged_ = false;
    const std::vector<Typed>* const typed = text.empty() ? nullptr : TypedAs(text);
    for (size_t k = 0; typed != nullptr && k < typed->size(); k++) {
        const Typed& one = (*typed)[k];
        if (one.kind == Typed::Text || StandsBefore(text, one)) continue;
        if (one.kind == Typed::Listing ? FindListing(text, one) : FindPart(text, one)) return;
    }
    for (size_t line = cursor_; line < end_ && budget_ > 0; line++, budget_--) {
        if (text.empty()) {
            // An item without text: the end of the markers of a line that has nothing else, below the blank lines of a quote
            // and an alert's label.
            const std::string_view content = Line(line);
            const size_t marker = content.find_first_not_of("> \t\r");
            if (marker == kNone) continue;
            Starts(content, starts_);
            if (starts_.back() < content.size() || starts_.size() < 2) return;
            if (content.compare(marker, 2, "[!") == 0) continue;
            cursor_ = line + 1;
            const size_t at = Original(lines_[line] + content.size(), true);
            SetRange(at, at);
            return;
        }
        size_t last = 0;
        if (MatchText(text, line, pieces_, last)) {
            cursor_ = last + 1;
            SetBlock(text, pieces_);
            return;
        }
        for (size_t k = 0; typed != nullptr && k < typed->size(); k++) {
            if ((*typed)[k].kind != Typed::Text || !MatchText((*typed)[k].text, line, typed_, last)) continue;
            cursor_ = last + 1;
            SetTyped(text, (*typed)[k]);
            return;
        }
    }
}

// ---- headings and cells ---------------------------------------------------------------------------

// `visible`, text the parser made of the inline Markdown `raw` (StripInlineMarkdownKeepMath), whose
// bytes `rawPieces` place in the source, against the traced parse of `raw`. `special`: formulas and
// note references are in it, between kMathTextOpen and kMathTextClose.
bool SourceText::MatchVisible(std::string_view raw, std::vector<InlinePiece>& rawPieces, std::string_view visible,
    bool special, std::vector<InlinePiece>& pieces) {
    TraceInlineRuns(raw, scratch_, trace_, &notes_.numbers);
    pieces.clear();
    if (scratch_.text.find(kNoWords) != std::string::npos) DropWordless(scratch_, trace_);
    if (!special) {
        size_t lead = 0;
        while (lead < scratch_.text.size() && (IsBlank(scratch_.text[lead]) || scratch_.text[lead] == '\n')) lead++;
        if (scratch_.text.compare(lead, visible.size(), visible) != 0 ||
            !TrimEnd(std::string_view(scratch_.text).substr(lead + visible.size())).empty()) {
            return false;
        }
        for (InlinePiece& piece : trace_) {
            const size_t end = static_cast<size_t>(piece.at) + piece.length;
            const size_t cut = piece.at < lead ? std::min<size_t>(lead - piece.at, piece.length) : 0;
            const size_t over = end > lead + visible.size() ? std::min<size_t>(end - lead - visible.size(), piece.length - cut) : 0;
            piece.at = static_cast<uint32_t>(piece.at + cut - std::min<size_t>(lead, piece.at + cut));
            if (piece.copied) {
                piece.from += static_cast<uint32_t>(cut);
                piece.size -= static_cast<uint32_t>(cut + over);
            }
            piece.length -= static_cast<uint32_t>(cut + over);
        }
        trace_.erase(std::remove_if(trace_.begin(), trace_.end(), [](const InlinePiece& p) { return p.length == 0; }), trace_.end());
        ComposePieces(trace_, 0, rawPieces, pieces);
        return true;
    }
    if (scratch_.text.find_first_of("\x01\x02") != std::string::npos) return false;
    std::string built;
    std::vector<InlinePiece> inner;
    size_t index = 0;
    for (const InlineRun& run : scratch_.runs) {
        while (index < trace_.size() && static_cast<size_t>(trace_[index].at) + trace_[index].length <= run.begin) index++;
        const std::string_view text = scratch_.Text(run);
        if (run.math == InlineMath::None || IsScript(run.math)) {
            for (size_t k = index; k < trace_.size() && trace_[k].at < run.end; k++) {
                InlinePiece piece = trace_[k];
                const size_t begin = std::max<size_t>(piece.at, run.begin);
                const size_t end = std::min<size_t>(static_cast<size_t>(piece.at) + piece.length, run.end);
                if (piece.copied) {
                    piece.from += static_cast<uint32_t>(begin - piece.at);
                    piece.size = static_cast<uint32_t>(end - begin);
                }
                piece.at = static_cast<uint32_t>(built.size() + begin - run.begin);
                piece.length = static_cast<uint32_t>(end - begin);
                inner.push_back(piece);
            }
            built.append(text.data(), text.size());
            continue;
        }
        const size_t at = built.size();
        built += kMathTextOpen;
        if (run.math == InlineMath::Note) {
            const auto found = notes_.numbers.find(NormalizeReferenceLabel(text));
            built += kNoteMark;
            built += std::to_string(found == notes_.numbers.end() ? 0 : found->second);
        } else {
            built.append(text.data(), text.size());
        }
        built += kMathTextClose;
        if (index < trace_.size()) inner.push_back(Thing(at, built.size() - at, trace_[index].from, trace_[index].size));
    }
    if (TrimEnd(built) != visible) return false;
    ComposePieces(inner, 0, rawPieces, pieces);
    return true;
}

// `text`, or what it was typed as, by matches(text, pieces): pieces_ says where its bytes come from.
template <typename Matches>
bool SourceText::MatchTyped(std::string_view text, const Matches& matches) {
    if (matches(text, pieces_)) return true;
    if (const std::vector<Typed>* const typed = TypedAs(text)) {
        for (const Typed& one : *typed) {
            if (one.kind != Typed::Text || !matches(one.text, typed_)) continue;
            pieces_.clear();
            ComposePieces(one.pieces, 0, typed_, pieces_);
            return true;
        }
    }
    return false;
}

// A callout's title is what its first line shows after "[!type]" (TakeCallout).
void SourceText::Title(std::string_view text) {
    block_.Clear();
    runs_.Clear();
    ranged_ = false;
    for (size_t line = cursor_; line < end_ && budget_ > 0; line++, budget_--) {
        const std::string_view content = TrimEnd(Line(line));
        Starts(content, starts_);
        if (content.empty()) continue;
        const size_t start = starts_.back();
        if (content.substr(0, start).find("[!") == kNone) return;
        cursor_ = line + 1;
        if (start == content.size()) return;   // the title is the type's name
        rawPieces_.assign(1, Copied(0, lines_[line] + start, content.size() - start));
        if (!MatchVisible(content.substr(start), rawPieces_, text, false, pieces_)) return;
        SetBlock(text, pieces_);
        SetRange(Original(lines_[line] + start, false), Original(lines_[line] + content.size(), true));
        return;
    }
}

void SourceText::Heading(const Block& block) {
    block_.Clear();
    runs_.Clear();
    ranged_ = false;
    for (size_t line = cursor_; line < end_ && budget_ > 0; line++, budget_--) {
        const std::string_view content = TrimEnd(Line(line));
        if (content.empty()) continue;
        const bool underlined = line + 1 < end_ && !TrimEnd(Line(line + 1)).empty() &&
            Line(line + 1).find_first_not_of("=- \t>") == kNone && Line(line + 1).find_first_of("=-") != kNone;
        Starts(content, starts_);
        const std::vector<uint32_t> starts = starts_;
        for (const uint32_t start : starts) {
            size_t begin = start, end = content.size();
            size_t hashes = 0;
            while (begin + hashes < end && content[begin + hashes] == '#') hashes++;
            const bool atx = hashes >= 1 && hashes <= 6 && (begin + hashes == end || IsBlank(content[begin + hashes]));
            if (atx) {
                begin += hashes;
                while (begin < end && IsBlank(content[begin])) begin++;
                size_t closing = end;
                while (closing > begin && content[closing - 1] == '#') closing--;
                if (closing < end && (closing == begin || IsBlank(content[closing - 1]))) end = closing;
                while (end > begin && IsBlank(content[end - 1])) end--;
            } else if (!underlined) {
                continue;
            }
            std::string_view raw = content.substr(begin, end - begin);
            const size_t from = lines_[line] + begin;
            if (raw.empty()) {
                if (!block.text.empty()) continue;
                cursor_ = line + 1;
                const size_t at = Original(lines_[line] + std::min(Line(line).size(), start + hashes + 1), true);
                SetRange(at, at);
                return;
            }
            const auto matches = [&](std::string_view heading, std::vector<InlinePiece>& pieces) {
                rawPieces_.assign(1, Copied(0, from, raw.size()));
                return MatchVisible(raw, rawPieces_, heading, block.hasMath, pieces);
            };
            if (!MatchTyped(block.text, matches)) {
                // Without its label, "{#sec:x}".
                const size_t label = references_ != nullptr ? SectionLabel(raw) : kNone;
                if (label == kNone || label == 0) continue;
                raw = TrimEnd(raw.substr(0, label));
                if (!MatchTyped(block.text, matches)) continue;
            }
            cursor_ = line + (atx ? 1 : 2);
            SetBlock(block.text, pieces_);
            SetRange(Original(from, false), Original(from + raw.size(), true));
            return;
        }
    }
}

namespace {

// The cells of a table row, `line` from `start` on, as the parser splits it (TableRowBody,
// TableRows::AddLine): the bytes between the pipes, their white space included.
void SplitRow(std::string_view line, size_t start, std::vector<std::pair<size_t, size_t>>& cells) {
    cells.clear();
    size_t end = line.size();
    while (start < end && IsBlank(line[start])) start++;
    while (end > start && IsBlank(line[end - 1])) end--;
    if (start < end && line[start] == '|') start++;
    if (end > start && line[end - 1] == '|') end--;
    size_t cell = start;
    for (size_t at = start; at < end; at++) {
        if (line[at] == '\\') {
            at++;
        } else if (line[at] == '|') {
            cells.push_back({ cell, at });
            cell = at + 1;
        }
    }
    cells.push_back({ cell, end });
}

} // namespace

void SourceText::Table(const Block& block) {
    tableLine_ = kNoLine;
    std::vector<std::pair<size_t, size_t>> cells;
    for (size_t line = cursor_; line + 1 < end_ && budget_ > 0; line++, budget_--) {
        const std::string_view content = TrimEnd(Line(line));
        if (content.find('|') == kNone || !IsSeparatorLine(Line(line + 1))) continue;
        Starts(content, starts_);
        for (const uint32_t start : starts_) {
            SplitRow(content, start, cells);
            if (cells.size() != block.rows.Columns()) continue;
            tableLine_ = line;
            cursor_ = std::min(end_, line + 1 + block.rows.size());
            return;
        }
    }
}

void SourceText::Cell(size_t row, size_t column, std::string_view text, bool visible) {
    block_.Clear();
    runs_.Clear();
    ranged_ = false;
    const size_t line = tableLine_ + (row == 0 ? 0 : row + 1);
    if (tableLine_ == kNoLine || line >= end_) return;
    const std::string_view content = TrimEnd(Line(line));
    // The row starts after the markers of the containers around it: a '>' before it is no cell.
    size_t start = 0;
    while (start < content.size() && (IsBlank(content[start]) || content[start] == '>')) start++;
    if (row == 0) {
        Starts(content, starts_);
        if (starts_.back() > start && starts_.back() < content.size()) start = starts_.back();   // "- | a | b |"
    }
    std::vector<std::pair<size_t, size_t>> cells;
    SplitRow(content, start, cells);
    if (column >= cells.size()) return;
    auto [begin, end] = cells[column];
    const size_t cellBegin = begin, cellEnd = end;
    while (begin < end && IsBlank(content[begin])) begin++;
    while (end > begin && IsBlank(content[end - 1])) end--;
    if (begin == end) {
        if (!text.empty()) return;
        const size_t at = Original(lines_[line] + std::min(cellBegin + 1, cellEnd), true);
        SetRange(at, at);
        return;
    }
    // The cell's Markdown: the backslash of an escaped pipe goes.
    raw_.clear();
    rawPieces_.clear();
    for (size_t at = begin; at < end;) {
        const size_t pipe = content.find("\\|", at);
        const size_t stop = pipe == kNone || pipe + 2 > end ? end : pipe;
        if (stop > at) {
            rawPieces_.push_back(Copied(raw_.size(), lines_[line] + at, stop - at));
            raw_.append(content.data() + at, stop - at);
        }
        at = stop;
        if (stop < end) {
            rawPieces_.push_back(Thing(raw_.size(), 1, lines_[line] + at, 2));
            raw_ += '|';
            at += 2;
        }
    }
    // As in MatchLine, with the parser's references resolved in the cell.
    const auto matches = [&](std::string_view cell, std::vector<InlinePiece>& pieces) {
        if (visible) return MatchVisible(raw_, rawPieces_, cell, cell.find(kMathTextOpen) != kNone, pieces);
        std::vector<InlinePiece> same;
        size_t i = 0, at = 0;
        for (;;) {
            const size_t alike = CommonStart(std::string_view(raw_).substr(i), cell.substr(at));
            if (alike != 0) same.push_back(Copied(at, i, alike));
            i += alike;
            at += alike;
            const size_t reference = at, label = i;
            if (at >= cell.size() || !SkipReference(cell, at, raw_, i)) break;
            same.push_back(Thing(reference, at - reference, label, i - label));
        }
        pieces.clear();
        if (i != raw_.size() || at != cell.size()) return false;
        ComposePieces(same, 0, rawPieces_, pieces);
        return true;
    };
    if (!MatchTyped(text, matches)) return;
    SetBlock(text, pieces_);
    SetRange(Original(lines_[line] + begin, false), Original(lines_[line] + end, true));
}

// ---- code and whole blocks -------------------------------------------------------------------------

void SourceText::Code(std::string_view text) {
    block_.Clear();
    runs_.Clear();
    ranged_ = false;
    const auto blank = [&](size_t line) {
        return Line(line).find_first_not_of(" \t>") == kNone;
    };
    for (size_t line = cursor_; line < end_ && budget_ > 0; line++, budget_--) {
        const std::string_view content = Line(line);
        Starts(content, starts_);
        const bool fence = IsFence(content.substr(std::min<size_t>(starts_.back(), content.size())));
        size_t here = line + (fence ? 1 : 0);
        if (!fence && (text.find_first_not_of('\n') == kNone || blank(line))) continue;   // a caption stands before it
        pieces_.clear();
        size_t before = here < end_ ? lines_[here] : lines_[end_] - 1;   // where the line before ends
        bool found = true;
        for (size_t at = 0; found;) {
            size_t stop = text.find('\n', at);
            if (stop == kNone) stop = text.size();
            const std::string_view code = text.substr(at, stop - at);
            size_t begin = before;
            if (code.empty()) {
                if (here < end_ && blank(here)) {
                    begin = lines_[here] + Line(here).size();
                    here++;
                }
            } else {
                // The line itself, which may be of quote marks alone, or the next one that is not blank.
                const auto is = [&](size_t candidate) {
                    const std::string_view source = Line(candidate);
                    const size_t markers = source.size() - std::min(source.size(), code.size());
                    return source.substr(markers) == code && source.substr(0, markers).find_first_not_of(" \t>") == kNone &&
                        (fence || markers > 0);
                };
                if (code.find_first_not_of(" \t") != kNone) {
                    while (here < end_ && blank(here) && !is(here)) here++;
                }
                found = here < end_ && is(here);
                begin = found ? lines_[here] + Line(here).size() - code.size() : before;
                here++;
            }
            if (!found) break;
            if (at != 0) pieces_.push_back(Thing(at - 1, 1, before, begin - before));
            if (!code.empty()) pieces_.push_back(Copied(at, begin, code.size()));
            before = begin + code.size();
            if (stop == text.size()) break;
            at = stop + 1;
        }
        if (!found) continue;
        cursor_ = here;
        if (fence && here < end_ && IsFence(Line(here).substr(std::min(Line(here).size(), Line(here).find_first_not_of(" \t>"))))) {
            cursor_++;
        }
        SetBlock(text, pieces_);
        if (text.empty()) SetRange(Original(before, false), Original(before, false));
        return;
    }
}

void SourceText::CodeLine(std::string_view line) {
    if (block_.data == nullptr || !Holds(block_, line)) return;
    if (block_.pieces.empty()) return;   // no text: Code left its range
    const size_t offset = static_cast<size_t>(line.data() - block_.data);
    size_t begin = block_.pieces.front().from;
    if (offset > 0) {
        const InlinePiece& before = block_.pieces[First(block_, offset - 1)];   // the line feed before it
        begin = static_cast<size_t>(before.from) + before.size;
    }
    size_t end = begin;
    if (!line.empty()) {
        const InlinePiece& last = block_.pieces[First(block_, offset + line.size() - 1)];
        end = last.copied ? last.from + (offset + line.size() - last.at) : static_cast<size_t>(last.from) + last.size;
    }
    SetRange(begin, end);
}

size_t SourceText::FindLine(BlockType type) const {
    std::vector<uint32_t> starts;
    for (size_t line = cursor_; line < end_; line++) {
        const std::string_view content = TrimEnd(Line(line));
        Starts(content, starts);
        for (const uint32_t start : starts) {
            const std::string_view text = content.substr(std::min<size_t>(start, content.size()));
            bool here = false;
            if (type == BlockType::MathBlock) here = StartsWith(text, "$$") || StartsWith(text, "\\[") || IsMathFence(text);
            else if (type == BlockType::Code) here = IsFence(text);
            else if (type == BlockType::Image) here = StartsWith(text, "![") || StartsWith(text, "[![") || StartsWith(text, "<");
            else here = text.size() >= 3 && text.find_first_not_of("-*_ \t") == kNone;
            if (here) return line;
        }
    }
    return kNoLine;
}

void SourceText::Whole(BlockType type, std::string_view written) {
    block_.Clear();
    runs_.Clear();
    ranged_ = false;
    const std::vector<Typed>* const typed = written.empty() ? nullptr : TypedAs(written);
    for (size_t k = 0; typed != nullptr && k < typed->size(); k++) {
        if ((*typed)[k].kind != Typed::Part || !FindPart(written, (*typed)[k])) continue;
        block_.Clear();   // a thing of its own, no text
        return;
    }
    const size_t line = FindLine(type);
    if (line == kNoLine) return;
    const std::string_view content = TrimEnd(Line(line));
    size_t start = content.find_first_not_of(" \t>");
    Starts(content, starts_);
    if (type != BlockType::Rule && starts_.back() < content.size()) start = starts_.back();
    const std::string_view text = content.substr(start);
    size_t last = line;
    if (type == BlockType::MathBlock || type == BlockType::Code) {
        const bool fence = IsFence(text);
        const std::string_view close = fence ? text.substr(0, 3) : text[0] == '$' ? std::string_view("$$") : std::string_view("\\]");
        if (fence || text.find(close, 2) == kNone) {
            last = line + 1;
            while (last + 1 < end_ && Line(last).find(close) == kNone) last++;
            if (last >= end_) last = line;
        } else {
            // One with text behind it is a sentence's, whose place was not found: another's would be wrong.
            const size_t behind = text.find_first_not_of(" \t", text.find(close, 2) + close.size());
            if (behind != kNone && LabelAt(text, behind).end != text.size()) return;
        }
    }
    cursor_ = last + 1;
    SetRange(Original(lines_[line] + start, false), Original(lines_[last] + TrimEnd(Line(last)).size(), true));
}

// ---- runs -----------------------------------------------------------------------------------------

void SourceText::Parse(std::string_view part, InlineRuns& runs) {
    TraceInlineRuns(part, runs, trace_, &notes_.numbers);
    runs_.Clear();
    runs_.data = runs.text.data();
    runs_.size = runs.text.size();
    if (Holds(block_, part)) ComposePieces(trace_, static_cast<size_t>(part.data() - block_.data), block_.pieces, runs_.pieces);
}

// ---- Obsidian's dialect ---------------------------------------------------------------------------

// What the bytes of rewritten line `line` come from in the document's line: the syntax
// ObsidianToCommonMark turns into others is one thing, all else is as it was written.
void SourceText::MapLine(size_t line, std::vector<InlinePiece>& pieces) const {
    pieces.clear();
    const std::string_view made = Line(line);
    std::string_view source = std::string_view(original_).substr(originalLines_[line], originalLines_[line + 1] - 1 - originalLines_[line]);
    if (!source.empty() && source.back() == '\r') source.remove_suffix(1);
    size_t i = 0, at = 0;
    while (at < made.size() && i <= source.size()) {
        const std::string_view from = source.substr(i), to = made.substr(at);
        if (StartsWith(from, "==") && (StartsWith(to, "<mark>") || StartsWith(to, "</mark>"))) {
            const size_t length = to[1] == '/' ? 7 : 6;
            pieces.push_back(Thing(at, length, i, 2));
            i += 2;
            at += length;
            continue;
        }
        if (StartsWith(from, "%%") && !StartsWith(to, "%%")) {
            const size_t close = source.find("%%", i + 2);
            i = close == kNone ? source.size() : close + 2;
            continue;
        }
        const bool embed = StartsWith(from, "![[");
        if ((embed && !StartsWith(to, "![[")) || (StartsWith(from, "[[") && !StartsWith(to, "[["))) {
            const size_t open = i + (embed ? 3 : 2);
            const size_t close = source.find("]]", open);
            if (close == kNone) return;
            const size_t label = StartsWith(to, "![") ? kNone : to[0] == '[' ? 1 : 0;
            size_t end = to[0] == '<' ? to.find('>') : to.find(">)");
            if (end != kNone) end += to[0] == '<' ? 1 : 2;
            else if (label != 0) return;
            const size_t shownEnd = label == 1 ? to.find("](<") : kNone;
            if (label == 1 && shownEnd != kNone) {
                // The text shown: what follows the '|', else the note's name.
                const size_t bar = source.substr(0, close).find('|', open);
                size_t shown = bar == kNone ? open : bar + 1;
                while (shown < close && IsBlank(source[shown])) shown++;
                pieces.push_back(Thing(at, 1, i, shown - i));
                size_t k = 1, s = shown;
                const size_t kept = pieces.size();
                while (k < shownEnd && s < close) {
                    if (to[k] == source[s]) {
                        // One piece: a run of its text ends with it, and no letter may lie in two.
                        if (pieces.size() > kept && pieces.back().copied) {
                            pieces.back().length++;
                            pieces.back().size++;
                        } else {
                            pieces.push_back(Copied(at + k, s, 1));
                        }
                        k++;
                        s++;
                    } else if (to[k] == '\\' && k + 1 < shownEnd && to[k + 1] == source[s]) {
                        pieces.push_back(Thing(at + k, 2, s, 1));
                        k += 2;
                        s++;
                    } else {
                        break;
                    }
                }
                if (k < shownEnd) {
                    // "note > heading": the link as one thing.
                    pieces.resize(kept - 1);
                    pieces.push_back(Thing(at, end, i, close + 2 - i));
                }
            } else {
                if (label == 0) {
                    // Only its text, escaped: up to what follows the link, the line's end at worst.
                    const std::string_view rest = source.substr(close + 2);
                    end = to.size() >= rest.size() && to.substr(to.size() - rest.size()) == rest ? to.size() - rest.size() : to.size();
                }
                pieces.push_back(Thing(at, end, i, close + 2 - i));
            }
            i = close + 2;
            at += end;
            continue;
        }
        const size_t same = CommonStart(from, to);
        // As much of it as holds none of the syntax above.
        size_t length = 0;
        while (length < same) {
            const std::string_view rest = from.substr(length);
            if (length != 0 && (StartsWith(rest, "==") || StartsWith(rest, "%%") || StartsWith(rest, "[[") || StartsWith(rest, "![["))) break;
            length++;
        }
        if (length != 0) {
            pieces.push_back(Copied(at, i, length));
            i += length;
            at += length;
            continue;
        }
        // A tag taken out (HideTags), with the space next to it.
        if (i < source.size() && (source[i] == '#' || (IsBlank(source[i]) && i + 1 < source.size() && source[i + 1] == '#'))) {
            i++;
            while (i < source.size() && !IsBlank(source[i])) i++;
            continue;
        }
        if (i < source.size() && IsBlank(source[i])) {
            i++;
            continue;
        }
        return;
    }
}

// The document's offset of `offset` in the parsed text: where the byte there comes from or, with
// `end`, where the one before it ends.
size_t SourceText::Original(size_t offset, bool end) const {
    if (originalLines_.empty()) return offset;
    const size_t line = LineAt(offset);
    const size_t start = originalLines_[line];
    const size_t rel = offset - lines_[line];
    const size_t size = originalLines_[line + 1] - 1 - start;
    const std::string_view made = text_.substr(lines_[line], lines_[line + 1] - 1 - lines_[line]);
    if (made.size() == size && std::memcmp(made.data(), original_.data() + start, size) == 0) return start + std::min(rel, size);
    if (rel >= TrimEnd(made).size()) return start + TrimEnd(std::string_view(original_).substr(start, size)).size();
    std::vector<InlinePiece> pieces;
    MapLine(line, pieces);
    size_t before = 0;
    for (const InlinePiece& piece : pieces) {
        const size_t stop = static_cast<size_t>(piece.at) + piece.length;
        if (end ? rel <= stop : rel < stop) {
            if (rel <= piece.at && !(end && rel == piece.at && piece.at != 0)) return start + (rel == piece.at ? piece.from : before);
            if (piece.copied) return start + piece.from + (rel - piece.at);
            return start + (end ? static_cast<size_t>(piece.from) + piece.size : piece.from);
        }
        before = static_cast<size_t>(piece.from) + piece.size;
    }
    return start + size;
}

void SourceText::ToOriginal(std::vector<InlinePiece>& pieces) const {
    if (originalLines_.empty() || pieces.empty()) return;
    std::vector<InlinePiece> mapped, line;
    size_t mappedLine = kNoLine;
    for (const InlinePiece& piece : pieces) {
        const size_t index = LineAt(piece.from);
        if (!piece.copied) {
            const size_t begin = Original(piece.from, false), end = Original(static_cast<size_t>(piece.from) + piece.size, true);
            mapped.push_back(Thing(piece.at, piece.length, begin, end > begin ? end - begin : 0));
            continue;
        }
        const size_t start = originalLines_[index], size = originalLines_[index + 1] - 1 - start;
        const size_t rel = piece.from - lines_[index];
        const std::string_view made = text_.substr(lines_[index], lines_[index + 1] - 1 - lines_[index]);
        if (made.size() == size && std::memcmp(made.data(), original_.data() + start, size) == 0) {
            mapped.push_back(Copied(piece.at, start + rel, piece.length));
            continue;
        }
        if (mappedLine != index) MapLine(index, line);
        mappedLine = index;
        InlinePiece part = Copied(piece.at, rel, piece.length);
        const size_t from = mapped.size();
        ComposePieces({ part }, 0, line, mapped);
        for (size_t k = from; k < mapped.size(); k++) mapped[k].from += static_cast<uint32_t>(start);
    }
    pieces.swap(mapped);
}

} // namespace TinyPdf::Internal::Docx
