// SPDX-License-Identifier: Apache-2.0

// ParseInlineRuns with the notes of inline_trace.h: inline_markdown.cpp compiled a second time, in
// the engine library and the core tests only. The functions and classes of the copy that other
// files could see are renamed, so that they do not clash with inline_markdown.cpp's; only
// TraceInlineRuns is used.

#define RAYOMD_INLINE_TRACE 1
#define ScratchRuns TracedScratchRuns
#define ParseBudget TracedParseBudget
#define NormalizeReferenceLabel TracedNormalizeReferenceLabel
#define ResolveReferenceLinks TracedResolveReferenceLinks
#define NormalizeSymbols TracedNormalizeSymbols
#define KeepSymbolsScope TracedKeepSymbolsScope
#define KeepSymbols TracedKeepSymbols
#define KeepPicturesScope TracedKeepPicturesScope
#define KeepPictures TracedKeepPictures
#define PictureTarget TracedPictureTarget
#define SlideTextScope TracedSlideTextScope
#define InSlideText TracedInSlideText
#define ParseInlineSpans TracedParseInlineSpans
#define PlainInline TracedPlainInline
#define ParseInlineRuns TracedParseInlineRuns
#define StripInlineMarkdownView TracedStripInlineMarkdownView
#define FindClassedByte TracedFindClassedByte
#define NeedsInlineParse TracedNeedsInlineParse
#define ParagraphRunsTest TracedParagraphRunsTest
#define MatchCharacterReference TracedMatchCharacterReference
#define ReferenceNeed TracedReferenceNeed
#define CharacterReferenceNeed TracedCharacterReferenceNeed
#define CharacterReferenceNeedAt TracedCharacterReferenceNeedAt
#define NonAsciiCodepoints TracedNonAsciiCodepoints
#define WinAnsiReferences TracedWinAnsiReferences
#define FootnoteLabels TracedFootnoteLabels
#define EmojiMarkEndBehind TracedEmojiMarkEndBehind
#define ShowMarks TracedShowMarks
#define EndsEmojiMark TracedEndsEmojiMark
#include "inline_markdown.cpp"

namespace TinyPdf::Internal {
namespace {

thread_local InlineTrace* tTrace = nullptr;

// The pieces of the parse that ended last.
std::vector<InlinePiece>& LastPieces() {
    RAYOMD_THREAD_OBJECT(std::vector<InlinePiece>, pieces);
    return pieces;
}

} // namespace

InlineTrace::InlineTrace(std::string_view input, const std::string& text) : input_(input), text_(text), outer_(tTrace) {
    tTrace = this;
}

InlineTrace::~InlineTrace() {
    tTrace = outer_;
    LastPieces().swap(pieces_);
}

InlineTrace& InlineTrace::Current() {
    return *tTrace;
}

void InlineTrace::Add(InlinePiece piece) {
    if (piece.length == 0) return;
    if (piece.copied && !pieces_.empty()) {
        InlinePiece& last = pieces_.back();
        if (last.copied && last.at + last.length == piece.at && last.from + last.size == piece.from) {
            last.length += piece.length;
            last.size += piece.size;
            return;
        }
    }
    pieces_.push_back(piece);
}

void InlineTrace::Step(size_t from) {
    if (!noted_ && text_.size() > at_) {
        const size_t length = text_.size() - at_;
        const size_t size = from - from_;
        const bool copied = length == size && std::memcmp(text_.data() + at_, input_.data() + from_, size) == 0;
        Add({ static_cast<uint32_t>(at_), static_cast<uint32_t>(length), static_cast<uint32_t>(from_),
              static_cast<uint32_t>(size), copied });
    }
    at_ = text_.size();
    from_ = from;
    noted_ = false;
}

void InlineTrace::Copied(size_t from, size_t length) {
    noted_ = true;
    Add({ static_cast<uint32_t>(text_.size() - length), static_cast<uint32_t>(length), static_cast<uint32_t>(from),
          static_cast<uint32_t>(length), true });
}

void InlineTrace::Thing(size_t from, size_t size, size_t at) {
    noted_ = true;
    Add({ static_cast<uint32_t>(at), static_cast<uint32_t>(text_.size() - at), static_cast<uint32_t>(from),
          static_cast<uint32_t>(size), false });
}

void InlineTrace::Nested(std::string_view label) {
    noted_ = true;
    std::vector<InlinePiece>& inner = LastPieces();
    if (inner.empty()) return;
    const uint32_t from = static_cast<uint32_t>(label.data() - input_.data());
    const uint32_t at = static_cast<uint32_t>(text_.size()) - (inner.back().at + inner.back().length);
    for (InlinePiece piece : inner) {
        piece.at += at;
        piece.from += from;
        Add(piece);
    }
    inner.clear();
}

void TraceInlineRuns(std::string_view input, InlineRuns& out, std::vector<InlinePiece>& pieces,
    const std::unordered_map<std::string, int>* notes) {
    const TracedKeepSymbolsScope symbols(true);
    const TracedKeepPicturesScope pictures(true);
    std::unique_ptr<TracedFootnoteLabels> labels;
    if (notes != nullptr && input.find("[^") != std::string_view::npos) labels.reset(new TracedFootnoteLabels(*notes));
    TracedParseInlineRuns(input, out);
    pieces.clear();
    pieces.swap(LastPieces());
}

void DropWordless(InlineRuns& shown, std::vector<InlinePiece>& pieces) {
    std::string text;
    text.reserve(shown.text.size());
    std::vector<size_t> gone;    // their places, in order
    size_t kept = 0;
    for (InlinePiece piece : pieces) {
        if (!piece.copied && piece.length == 1 && shown.text[piece.at] == kNoWords) {
            gone.push_back(piece.at);
            continue;
        }
        text.append(shown.text, piece.at, piece.length);
        piece.at -= static_cast<uint32_t>(gone.size());
        pieces[kept++] = piece;
    }
    pieces.resize(kept);
    for (InlineRun& run : shown.runs) {
        for (size_t* const offset : { &run.begin, &run.end }) *offset -= std::lower_bound(gone.begin(), gone.end(), *offset) - gone.begin();
    }
    shown.text.swap(text);
}

void ComposePieces(const std::vector<InlinePiece>& inner, size_t shift, const std::vector<InlinePiece>& outer,
    std::vector<InlinePiece>& out) {
    const auto add = [&out](size_t at, size_t length, size_t from, size_t size, bool copied) {
        out.push_back({ static_cast<uint32_t>(at), static_cast<uint32_t>(length), static_cast<uint32_t>(from), static_cast<uint32_t>(size), copied });
    };
    size_t index = 0;
    const auto end = [&](size_t k) { return static_cast<size_t>(outer[k].at) + outer[k].length; };
    for (const InlinePiece& piece : inner) {
        const size_t from = piece.from + shift, to = from + piece.size;
        while (index < outer.size() && end(index) <= from) index++;
        if (piece.copied) {
            for (size_t k = index; k < outer.size() && outer[k].at < to; k++) {
                const size_t begin = std::max<size_t>(outer[k].at, from), stop = std::min(end(k), to);
                const size_t at = piece.at + (begin - from);
                const bool copied = outer[k].copied;
                add(at, stop - begin, outer[k].from + (copied ? begin - outer[k].at : 0), copied ? stop - begin : outer[k].size, copied);
            }
            continue;
        }
        if (index >= outer.size() || outer[index].at > from) continue;
        size_t last = index;
        while (last < outer.size() && end(last) < to) last++;
        if (last >= outer.size() || outer[last].at >= to) continue;
        const size_t begin = outer[index].copied ? outer[index].from + (from - outer[index].at) : outer[index].from;
        const size_t stop = outer[last].copied ? outer[last].from + (to - outer[last].at)
                                               : static_cast<size_t>(outer[last].from) + outer[last].size;
        if (stop >= begin) add(piece.at, piece.length, begin, stop - begin, false);
    }
}

} // namespace TinyPdf::Internal
