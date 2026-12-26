// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "../common/text_utils.h"
#include "shared_url.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal {

enum class InlineMath : unsigned char {
    None,
    Inline,   // $...$ or \( ... \)
    Display,  // $$...$$ inside paragraph text
    Note,     // a footnote reference, "[^label]", whose text is the label: one box, like a formula
    Sup,      // <sup>: its text, plain, raised and smaller in a box of its own, like a note
    Sub,      // <sub>: the same, lowered
    Picture,  // an image among text (KeepPictures): its alt text, and PictureTarget's bytes for its link
};

// <sup> or <sub>: text in a box, which readers of formulas and notes take as text.
constexpr bool IsScript(InlineMath math) {
    return math == InlineMath::Sup || math == InlineMath::Sub;
}
// A run whose text is shown where nothing but text can be: not a formula or a footnote reference.
constexpr bool HoldsText(InlineMath math) {
    return math == InlineMath::None || math >= InlineMath::Sup;
}

// An emoji of a document whose emoji are shown in colour (emoji.h) is a formula: kEmojiMark and its number.
constexpr char kEmojiMark = '\x04';
// The number in decimal, in ten characters from this one on: none is part of a name, a number or a heading's anchor.
constexpr char kMarkZero = '\x0E';
constexpr bool IsMarkDigit(char c) { return c >= kMarkZero && c < kMarkZero + 10; }
inline size_t MarkDigitsEnd(std::string_view text, size_t at) {
    while (at < text.size() && IsMarkDigit(text[at])) at++;
    return at;
}
// Its dollar signs until the parser reads the text. What runs before it, Obsidian's dialect, the decks and the embedded notes, looks for
// formulas too, to leave them alone, and would pair them with others; so it meets none. ParseMarkdown puts them in (ShowMarks).
constexpr char kMarkSign = '\x05';
std::string ShowMarks(std::string_view text);
// Whether the dollar sign at text[at] ends a mark.
bool EndsEmojiMark(std::string_view text, size_t at);
// The end of "$", such a formula and "$" at source[at], a dollar sign; 0 for anything else.
size_t EmojiMarkEndBehind(std::string_view source, size_t at);
inline size_t EmojiMarkEnd(std::string_view source, size_t at) {
    return RAYOMD_EMOJI && at + 1 < source.size() && source[at + 1] == kEmojiMark ? EmojiMarkEndBehind(source, at + 1) : 0;
}

// InlineRun::decor and InlineSpan::decor bits: HTML's <u> and <ins>, and <mark>.
constexpr uint8_t kDecorUnderline = 1;
constexpr uint8_t kDecorMark = 2;

// Source-size caps for math recognised inside inline text, so one stray '$' can
// never turn a whole paragraph into a single unbreakable box. A complete candidate
// with a longer body is not typeset: it becomes one code span that holds its
// source, delimiters included, byte for byte.
constexpr size_t kMaxInlineMathBytes = 1024;
constexpr size_t kMaxDisplayMathBytes = 8192;

struct InlineSpan {
    std::string text;   // math spans: the TeX source without its delimiters
    SharedUrl url;      // one string for all the spans of a link
    bool bold = false;
    bool italic = false;
    bool strike = false;
    bool code = false;
    bool lineBreak = false;
    uint8_t decor = 0;  // kDecor* bits
    InlineMath math = InlineMath::None;
};

// The spans of one piece of inline text in flat form: the text of every run lies in one
// buffer and the link targets in another. A caller that parses many paragraphs reuses
// one object, so parsing builds no string per span.
struct InlineRun {
    size_t begin = 0;       // InlineRuns::text[begin, end)
    size_t end = 0;
    size_t urlBegin = 0;    // InlineRuns::urls[urlBegin, urlEnd); empty when the run is no link
    size_t urlEnd = 0;
    bool bold = false;
    bool italic = false;
    bool strike = false;
    bool code = false;
    bool lineBreak = false; // <br>: one space, at which the wrappers end the line
    uint8_t decor = 0;      // kDecor* bits
    InlineMath math = InlineMath::None;
    uint8_t unused = 0;     // the last of Format's eight bytes

    // The eight bytes from `bold` on, to compare what two runs look like at once.
    uint64_t Format() const {
        uint64_t format;
        std::memcpy(&format, &bold, sizeof(format));
        return format;
    }
};
static_assert(sizeof(InlineRun) == offsetof(InlineRun, bold) + 8, "InlineRun::Format reads its last eight bytes");

struct InlineRuns {
    std::string text;
    std::string urls;
    std::vector<InlineRun> runs;
    bool scripts = false;   // a run is InlineMath::Sup or Sub, which the paragraph fast paths do not lay out

    std::string_view Text(const InlineRun& run) const {
        return std::string_view(text.data() + run.begin, run.end - run.begin);
    }
    std::string_view Url(const InlineRun& run) const {
        return std::string_view(urls.data() + run.urlBegin, run.urlEnd - run.urlBegin);
    }
};

// Runs kept by the thread from parse to parse, for a caller that is done with them when it
// returns (StripInlineMarkdown, for each table cell and list item): once grown, a parse into them
// allocates nothing. A parse while another holds them gets runs of its own; runs grown past 1 MiB
// go back to the allocator.
class ScratchRuns {
public:
    ScratchRuns();
    ~ScratchRuns();
    ScratchRuns(const ScratchRuns&) = delete;
    ScratchRuns& operator=(const ScratchRuns&) = delete;
    InlineRuns& Runs() { return *runs; }

private:
    InlineRuns own;
    InlineRuns* runs;
};

struct ReferenceDefinition {
    std::string destination;
    std::string title;
};

using ReferenceDefinitions = std::unordered_map<std::string, ReferenceDefinition>;

// The longest destination a link reference definition may have; a line with a longer one is no
// definition but text. Every use of a reference copies its destination.
constexpr size_t kMaxReferenceDestinationBytes = 8192;

// What the parse of one document may add to its text, shared by all its levels and footnotes so
// that nesting cannot multiply it: the destination bytes resolved reference links copy in, at most
// twice the document's size and a mebibyte (a reference past that stays text), and the empty
// cells that complete pipe-table rows shorter than their header and HTML table rows shorter than
// their table's longest, at most 2^19 as in cmark-gfm (a pipe-table row past that ends its table,
// an HTML table past it is read as text). ParseMarkdown keeps one for its thread while it runs;
// text parsed outside one gets those budgets for itself.
class ParseBudget {
public:
    static constexpr size_t kReferenceSlackBytes = size_t(1) << 20;
    static constexpr size_t kPaddedCells = size_t(1) << 19;

    explicit ParseBudget(size_t sourceBytes);
    ~ParseBudget();
    ParseBudget(const ParseBudget&) = delete;
    ParseBudget& operator=(const ParseBudget&) = delete;
    // The budget of the document being parsed on this thread, or null.
    static ParseBudget* Current();

    size_t referenceBytes;      // destination bytes reference links may still copy in
    size_t paddedCells = kPaddedCells;  // empty cells short table rows may still get
    bool countLabels = false;   // labels, "{#fig:x}", name what they stand by (label.h): not in footnotes
    bool hasLabel = false;      // and some block has one

private:
    ParseBudget* previous;
};

std::string NormalizeReferenceLabel(std::string_view label);
// "[text][label]", "[label][]" and "[label]" (also as images) with a defined label as the inline
// links "[text](<destination>)", within the ParseBudget.
std::string ResolveReferenceLinks(std::string_view input, const ReferenceDefinitions& definitions);
// The status symbols U+2705, U+26A0 (with or without the variation selector U+FE0F) and U+274C
// as "[OK]", "[!]" and "[X]", which the standard fonts can show; in one pass.
std::string NormalizeSymbols(std::string text);
// The status symbols kept as written by the parse on this thread while one lives, instead of
// NormalizeSymbols' ASCII: an EPUB's text is shown in the reader's fonts, which have them
// (BuildEpub); the PDF's standard fonts do not. A book's helper threads take the caller's
// (ParseBookFiles).
class KeepSymbolsScope {
public:
    explicit KeepSymbolsScope(bool keep);
    ~KeepSymbolsScope();
    KeepSymbolsScope(const KeepSymbolsScope&) = delete;
    KeepSymbolsScope& operator=(const KeepSymbolsScope&) = delete;

private:
    bool previous;
};
bool KeepSymbols();
// Images in lines of text as pictures (InlineMath::Picture) in the parse on this thread while one lives, instead of
// their alt text behind "image: ": for outputs that set them there (EPUB, HTML). A book's helper threads take the caller's.
class KeepPicturesScope {
public:
    explicit KeepPicturesScope(bool keep);
    ~KeepPicturesScope();
    KeepPicturesScope(const KeepPicturesScope&) = delete;
    KeepPicturesScope& operator=(const KeepPicturesScope&) = delete;

private:
    const bool previous;
};
bool KeepPictures();
// What an InlineMath::Picture's run has for a link: what the link around it leads to, empty without one, the picture's
// source, and its width and height attributes as written.
struct PictureTarget {
    std::string_view link, source, width, height;
    explicit PictureTarget(std::string_view url);
};
// Text for slides (slides.h) on this thread while one lives. The parse keeps the inline Markdown of headings, and of
// a table with formulas or footnotes, which documents show without it: a heading's text is then its Markdown
// (DivideDeck makes it plain and keeps the Markdown), and no table has Block::hasMath.
class SlideTextScope {
public:
    SlideTextScope();
    ~SlideTextScope();
    SlideTextScope(const SlideTextScope&) = delete;
    SlideTextScope& operator=(const SlideTextScope&) = delete;

private:
    const bool previous;
};
bool InSlideText();
// recognizeMath == false keeps every '$' and "\(" literal. It exists for text that has
// already been through the inline parser once and is only being re-read as plain text.
//
// lookaheadBudget is the number of bytes the parser may read while it looks ahead for
// closing delimiters before it answers those lookups from tables instead. The default
// derives it from the input size, so only text with very many unterminated openers gets
// there. The result does not depend on it; tests pass 0 to compare the two ways.
constexpr size_t kDefaultLookaheadBudget = static_cast<size_t>(-1);
std::vector<InlineSpan> ParseInlineSpans(std::string_view input, bool recognizeMath = true,
    size_t lookaheadBudget = kDefaultLookaheadBudget);
// Whether ParseInlineRuns, with KeepSymbols(), makes of `input` itself in one run without a format: no byte of
// it can start inline syntax. A pass over it, where the parse searches it four times and copies it.
bool PlainInline(std::string_view input);
// The same parse into `out`, which is cleared first and must not hold `input`. The runs,
// read in order, cover out.text without a gap. `maySymbols` false: the caller knows `input` has no
// 0xE2 (ParagraphRunsTest), so no status symbol is looked for (as with KeepSymbols()).
void ParseInlineRuns(std::string_view input, InlineRuns& out, bool recognizeMath = true,
    size_t lookaheadBudget = kDefaultLookaheadBudget, bool maySymbols = true);
// StripInlineMarkdown's text (markdown_parser.h) without a copy: a view of `input`, or of
// `scratch.text`.
std::string_view StripInlineMarkdownView(std::string_view input, InlineRuns& scratch, bool recognizeMath);

// The first byte at or after `from` whose kByteClasses entry is not 0, or text.size(): AVX2,
// 32 bytes a step, where the CPU has it and 32 bytes remain, else a byte at a time.
size_t FindClassedByte(std::string_view text, size_t from);

// Whether `text` needs the inline parser: inline syntax (or a byte of `classes`), or the "://"
// or '@' of a bare URL or email address. One pass, which stops at the first inline syntax; only
// text with a ':' or '@' and no syntax is searched again. The classes seen are summed before the
// test: fewer instructions than testing each block first, mostly in short table cells. From 64
// bytes the pass jumps from one byte with a class to the next (FindClassedByte): `seen` is the
// same, as only those bytes add to it. When it returns false, `seenOut` (if given) gets the
// classes of all of `text`.
inline bool NeedsInlineParse(std::string_view text, unsigned char classes = 0, unsigned char* seenOut = nullptr) {
    const unsigned syntax = RayoMd::Text::kByteInlineSyntax | classes;
    const auto& byteClasses = RayoMd::Text::Detail::kByteClasses;
    unsigned char seen = 0;
    if (text.size() >= 64) {
        for (size_t at = FindClassedByte(text, 0); at < text.size(); at = FindClassedByte(text, at + 1)) {
            seen |= byteClasses[static_cast<unsigned char>(text[at])];
            if (seen & syntax) return true;
        }
    } else {
        const unsigned char* at = reinterpret_cast<const unsigned char*>(text.data());
        size_t left = text.size();
        for (; left >= 8; at += 8, left -= 8) {
            seen |= byteClasses[at[0]] | byteClasses[at[1]] | byteClasses[at[2]] | byteClasses[at[3]] |
                byteClasses[at[4]] | byteClasses[at[5]] | byteClasses[at[6]] | byteClasses[at[7]];
            if (seen & syntax) return true;
        }
        for (; left > 0; at++, left--) seen |= byteClasses[*at];
    }
    if (seen & syntax) return true;
    if (seenOut != nullptr) *seenOut = seen;
    return (seen & RayoMd::Text::kByteAutolinkLead) &&
        (text.find("://") != std::string_view::npos || text.find('@') != std::string_view::npos);
}

// Whether a paragraph renderer's run paths take `text`, found in one pass (AVX2 where the CPU has
// it, 32 bytes a step) instead of a search for each: kParagraphGeneral for text with a line feed,
// a '$' or "\(" (or, with `notes`, a "[^"), which takes the general path; else kParagraphSymbol
// when it has the 0xE2 of a status symbol (ParseInlineRuns' `maySymbols`), or 0.
constexpr unsigned kParagraphGeneral = 1;
constexpr unsigned kParagraphSymbol = 2;
unsigned ParagraphRunsTest(std::string_view text, bool notes);

// The character reference ("&amp;", "&#169;", "&#xA9;") at text[at]: its length in bytes, with
// its code point, or 0 when none starts there. The named references are those of HTML 4 and
// "&apos;", "&check;" and "&cross;"; a number that names no character gives U+FFFD.
size_t MatchCharacterReference(std::string_view text, size_t at, uint32_t& codePoint);

// What the character references of a document need of the renderer: none or only ASCII, the
// standard fonts' WinAnsiEncoding, or Unicode text.
enum class ReferenceNeed : unsigned char { Ascii, WinAnsi, Unicode };
ReferenceNeed CharacterReferenceNeed(std::string_view text);
// What the reference at text[at] needs (Ascii also for none), as CharacterReferenceNeed reads it.
ReferenceNeed CharacterReferenceNeedAt(std::string_view text, size_t at);

// The code points of the BMP from U+0080 on that `text` has, as UTF-8 or as character
// references (U+FFFD for a byte that is not UTF-8), ascending, each once.
using CidList = std::vector<uint16_t>;
void NonAsciiCodepoints(std::string_view text, CidList& out);

// While one lives, the inline parser on this thread writes character references as WinAnsi
// codes, the bytes of the standard renderer's text, instead of UTF-8.
class WinAnsiReferences {
public:
    // With `active` false references are UTF-8 while it lives.
    explicit WinAnsiReferences(bool active = true);
    ~WinAnsiReferences();
    WinAnsiReferences(const WinAnsiReferences&) = delete;
    WinAnsiReferences& operator=(const WinAnsiReferences&) = delete;
    // Whether one lives on this thread: what a thread that parses for it takes over (ParseBookFiles).
    static bool Active();

private:
    bool previous;
};

// While one lives, the inline parser on this thread reads "[^label]" as a footnote reference
// (InlineMath::Note) when `numbers` has the label, normalized as a link label is. "[^1](url)"
// stays a link.
class FootnoteLabels {
public:
    explicit FootnoteLabels(const std::unordered_map<std::string, int>& numbers);
    ~FootnoteLabels();
    FootnoteLabels(const FootnoteLabels&) = delete;
    FootnoteLabels& operator=(const FootnoteLabels&) = delete;

private:
    const std::unordered_map<std::string, int>* previous;
    size_t previousBytes;
};

} // namespace TinyPdf::Internal
