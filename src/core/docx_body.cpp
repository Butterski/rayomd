// SPDX-License-Identifier: Apache-2.0

#include "docx_body.h"

#include "book.h"
#include "export_options.h"
#include "highlight.h"
#include "html.h"
#include "inline_markdown.h"
#include "math_parser.h"
#include "omml.h"
#include "table_columns.h"
#include "../common/exact_math.h"
#include "../common/path.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <cstring>

// What only a build for a viewer that edits does (docx.h's BuildDocxEntriesWithSource): it writes
// where the text comes from in the Markdown. The command lines have none of it.
#ifdef RAYOMD_VIEWER
#include "build_session.h"
#include "docx_source.h"
#define RAYOMD_SOURCE(statement) statement
#else
#define RAYOMD_SOURCE(statement)
#endif

// The body of a DOCX and its notes: the blocks of the parse as WordprocessingML paragraphs and
// tables in named styles (docx.cpp's styles.xml), inline runs as w:r, links and bookmarks, lists
// through numbering.xml's instances, pictures as inline drawings. Contract:
// docs/development/native_docx.md.

namespace TinyPdf::Internal::Docx {
namespace {

// Write: the body's room taken once, bytes a byte of Markdown. An essay takes 1.6, tables and code 5; what is not
// written costs nothing, where each growth copied the body to pages not touched before.
constexpr size_t kBodyRoom = 6;
// Without a CPU to spare a body goes to a stream of this thread from here on: one of less is in the caches whole, and
// to turn from writing to deflating and back cost 1 to 2 % more cycles than its pages.
constexpr size_t kHereFrom = size_t(1) << 20;
constexpr size_t kBlockRoom = size_t(224) << 10;   // what a paragraph may add before it is offered
// Word refuses hyperlink targets much longer than a browser's 2,083 characters: longer ones keep
// their text without a link.
constexpr size_t kMaxLinkBytes = 2048;
constexpr double kMaxPagePoints = 1584;   // a page's side, 22 inches: Word opens no larger one
constexpr int kQuoteIndent = 280;      // twips a quote moves its text right (the PDF's 14 points)
constexpr int kQuoteBoxIndent = 75;    // where its bar begins, and a quote's box
constexpr int kNoteIndent = 320;       // twips a note's blocks after its first paragraph stand further right (16 points)
constexpr int kCodeIndent = 100;       // from the edge of a code block's box to its text
constexpr int kTableAfter = 180;       // what is under a table, which has no space of its own
constexpr double kEmuPerPoint = 12700.0;
constexpr size_t kMaxTableColumns = 63;   // of a table Word opens; wider ones are cut into several
// What a build's formulas may take as Office Math; past it they show their TeX.
constexpr size_t kMaxOmmlBytes = size_t(64) << 20;

// `value` in decimal (XmlTail::Int: a multiply a digit below 2^32, one write).
void AppendInt(std::string& out, long long value) {
    XmlTail w(out);
    w.Int(value);
}

#ifdef RAYOMD_VIEWER
// The first tab, LF or CR of `text` from `from` on, else its size.
size_t RunBreak(std::string_view text, size_t from) {
    return std::min(RayoMd::Text::FindAny(text, from, '\t', '\n', '\r'), text.size());
}
#endif

// The styles of a note's text and its number, by where the notes are; of a quote's text, by its alert; and of a table,
// its text and its header row, by its look (kTableLooks).
const char* NoteTextStyle(bool footnotes) {
    return footnotes ? "FootnoteText" : "EndnoteText";
}
const char* NoteReferenceStyle(bool footnotes) {
    return footnotes ? "FootnoteReference" : "EndnoteReference";
}
constexpr char kQuoteStyles[][16] = { "Quote", "AlertNote", "AlertTip", "AlertImportant", "AlertWarning", "AlertCaution", "AlertHint", "AlertCite" };
constexpr char kQuoteBoxStyles[][18] = { "QuoteBox", "AlertNoteBox", "AlertTipBox", "AlertImportantBox", "AlertWarningBox", "AlertCautionBox",
                                         "AlertHintBox", "AlertCiteBox" };
constexpr char kAlertTitleStyles[][20] = { "", "AlertNoteTitle", "AlertTipTitle", "AlertImportantTitle", "AlertWarningTitle", "AlertCautionTitle",
                                           "AlertHintTitle", "AlertCiteTitle" };
constexpr char kTableStyles[][14] = { "Table", "TableSmall", "TableSmallest" };
constexpr char kCellStyles[][18] = { "TableText", "TableTextSmall", "TableTextSmallest" };
constexpr char kHeaderCellStyles[][21] = { "TableHeading", "TableHeadingSmall", "TableHeadingSmallest" };

// The paragraph properties of one paragraph, written in the schema's order.
struct Para {
    const char* style = nullptr;
    bool heading = false;
    bool keepNext = false;
    uint32_t numId = 0;          // a list item's numbering instance, 0 for none
    int level = 0;               // its level
    int edge = 0;                // where its text begins in its container, as the lists around it have it
    int hanging = 0;             // and how far before it the number
    int bar = -1;                // a note's quote: its alert, whose bar its paragraph has (elsewhere the style)
    bool fill = false;           // a shading
    uint32_t fillColor = 0;
    bool box = false;            // a box around (code)
    int indent = -1;             // the left indent in twips, -1 for the style's
    int before = 0;              // the style's space over it, but a heading's without kTextAfter
    int after = -1;              // the style's space under it, -1 for that of text
    int spaceBefore = -1;        // twips, -1 for the style's
    int spaceAfter = -1;
    uint8_t align = 0;           // Block::align: 1 left, 2 centred, 3 right; 0 the style's
};

// A run's properties beyond its paragraph's.
struct RunProps {
    const char* style = nullptr;
    bool bold = false;
    bool italic = false;
    bool strike = false;
    bool underline = false;
    bool mark = false;
    bool mono = false;           // inline code in a link, whose style is Hyperlink: the code's font and fill
    bool code = false;           // code, whose tabs and runs of blanks stay
    uint8_t script = 0;          // 1 superscript, 2 subscript
};

} // namespace

Layout MakeLayout(const PdfOptions& options) {
    PdfPageSize page = ResolvePageSize(options.pageSize);
    page.width = std::min(page.width, kMaxPagePoints);
    page.height = std::min(page.height, kMaxPagePoints);
    const double margin = ResolveMarginPoints(options.margin, page);
    const auto twips = [](double points) { return static_cast<int>(RayoMd::ExactMath::LlRound(points * 20.0)); };
    Layout layout;
    layout.pageWidth = twips(page.width);
    layout.pageHeight = twips(page.height);
    layout.margin = twips(margin);
    layout.textWidth = layout.pageWidth - 2 * layout.margin;
    layout.fitWidth = page.width - margin * 2.0;
    layout.fitHeight = page.height - margin * 2.0;
    layout.bodySize = options.style == PdfStyle::Tech ? 21 : 23;
    return layout;
}

void AppendQuoteBorders(XmlTail& w, uint32_t bar, uint32_t fill) {
    w.Lit("<w:pBdr><w:top w:val=\"single\" w:sz=\"4\" w:space=\"4\" w:color=\"");
    w.Hex(fill);
    w.Lit("\"/><w:left w:val=\"single\" w:sz=\"18\" w:space=\"8\" w:color=\"");
    w.Hex(bar);
    w.Lit("\"/><w:bottom w:val=\"single\" w:sz=\"4\" w:space=\"4\" w:color=\"");
    w.Hex(fill);
    w.Lit("\"/><w:right w:val=\"single\" w:sz=\"4\" w:space=\"8\" w:color=\"");
    w.Hex(fill);
    w.Lit("\"/></w:pBdr>");
}

class Builder::Impl {
public:
    Impl(Builder& owner, const PdfOptions& buildOptions, const Colors& buildColors, const Layout& buildLayout,
        const ExportParse& buildParse)
        : b(owner), options(buildOptions), colors(buildColors), layout(buildLayout), parse(buildParse) {}

    Builder& b;
    const PdfOptions& options;
    const Colors& colors;
    const Layout& layout;
    const ExportParse& parse;
    InlineRuns runs;

    // Every bookmark a link may go to, by the index files keep: its name ("_h3"), whether it was
    // placed, and for a note's first reference its note's bookmark. Headings and HTML ids by their
    // block, notes and their first references.
    std::vector<std::string> targets;
    std::vector<bool> placed;
    std::vector<uint32_t> noteOfReference;
    struct HeadingIndex {
        uint32_t target;              // its bookmark
        int level;                    // its level, 1 to 6
    };
    std::unordered_map<const char*, HeadingIndex> headingIndex;
    std::unordered_map<const Block*, uint32_t> anchorTargets;
    uint32_t headings = 0;
    uint32_t anchorCount = 0;
    uint32_t noteNames = 0;
    uint32_t bookmarks = 0;           // w:id of the next bookmark
    uint32_t referencedNotes = 0;     // the notes all files' text refers to

    // Where writing goes: the body or the notes, with that part's relationships.
    std::string* out = nullptr;
    Relationships* rels = nullptr;
    size_t file = 0;
    bool anyContent = false;          // a block was written: a new file or a page break starts a page
    bool pendingBreak = false;        // the next paragraph starts a page
    std::vector<uint32_t> pending;    // bookmarks for the start of the next paragraph
    bool contentsWritten = false;
    std::string folder;               // a book's: that of the file being written in the book's (LinkFolder)

    // What the body ends with, which says how the next paragraph or table is set off from it; at its start nothing.
    enum class Behind : uint8_t { Nothing, Paragraph, Table, QuoteBox, Quote, Code };

    // The container the blocks being written are in.
    struct Context {
        bool quote = false;           // a quote of paragraphs around
        uint8_t alert = 0;            // and its alert
        int shift = 0;                // twips the quote and the note around move the text
        int listLevel = -1;           // the list item around, -1 for none
        int listEdge = 0;             // where its text begins, from there
        bool note = false;            // a note's text
        bool box = false;             // in a quote's box (WriteQuoteBox)
        bool cell = false;            // in a table's cell
        int inset = 0;                // twips of the text width the boxes around take
    };
    Context ctx;

    // The left indent of a block in the current container, in twips.
    int Indent() const {
        return ctx.shift + (ctx.listLevel >= 0 ? ctx.listEdge : 0);
    }
    // The width a table or box at `indent` may take.
    int AvailableWidth(int indent) const {
        return std::max(720, layout.textWidth - ctx.inset - indent);
    }

    // The notes of the file being written: the label each shows (0 until it has one), the Word note
    // of those the text refers to, written after the file's body in that order (queue), and those
    // appended to the note being written (appended).
    std::vector<uint32_t> labels;
    std::vector<uint32_t> wordIds;
    std::vector<uint8_t> written;     // the note's text is written (or queued to be)
    std::vector<size_t> queue;
    std::vector<size_t> appended;
    uint32_t appendedLabels = 0;      // labels given to notes no Word note holds

    size_t nextOffer = EntryStream::kStreamFromBytes;   // the body's size at which OfferBody runs next
    uint32_t drawings = 0;            // wp:docPr ids, across all parts
    // What the last block was that the next is set off from (Mark), where in `out` it ended, and the space under the last
    // paragraph in twips.
    Behind marked = Behind::Paragraph;
    size_t markedEnd = SIZE_MAX;
    int spaceAfter = 0;
    size_t boxStart = SIZE_MAX;       // and when the last quote's box began
    std::vector<uint8_t> codeClasses;
    std::string codeText;             // a code block's text with CRLF line ends made LF
    MathParseResult mathParse;        // a formula's parse, reused
    std::string displayMath;          // a display formula's OMML before its paragraph is started
    // The paragraph being written: how it began, its properties at [begin, end) of `out`.
    struct {
        Para para;
        bool pageBreak = false;
        size_t begin = 0;
        size_t end = 0;
    } current;
    // What it holds: text (a run or a note's reference), an inline formula. One that holds only formulas
    // gets a U+200B run, as Word shows such a paragraph's formula in display style.
    bool paragraphText = false;
    bool paragraphMath = false;
    bool blank = true;                // the last character was a blank, or none came yet in the line
    bool afterDisplay = false;        // it is a display formula's: its sentence goes on in the next one
    std::string flowing;              // FlowingText's

#ifdef RAYOMD_VIEWER
    // ---- where the text comes from (BuildDocxEntriesWithSource) -----------------------------------
    std::vector<DocxBlock>* openSource = nullptr;   // whose last block is being written
    bool wholeSource = false;                       // the paragraph's range, for the things in it
    size_t wholeBegin = 0;
    size_t wholeEnd = 0;

    void LeaveSource() {
        if (openSource != nullptr) openSource->back().end = out->size();
        openSource = nullptr;
    }

    // ---- what the last build of a session wrote (DocxSession) --------------------------------------
    WrittenBlock step;              // the one being written, or taken
    uint32_t headingsBefore = 0;    // of the document, before it
    size_t lastTaken = 0;           // DocxSession::Kept::written: behind the last one taken from

    void NoteLink(std::string_view target, uint32_t bookmark, uint32_t id) {
        if (b.next == nullptr || ctx.note) return;
        b.next->links.push_back({ std::string(target), bookmark != kNone ? targets[bookmark] : std::string(), id });
    }
    static uint32_t HeadingsIn(const Block& of) {
        uint32_t count = of.type == BlockType::Heading ? 1 : 0;
        for (const Block& child : of.children) count += HeadingsIn(child);
        return count;
    }
    void BeginBlock(size_t at) {
        step = WrittenBlock();
        step.block = static_cast<uint32_t>(at);
        step.source = static_cast<uint32_t>(b.sourceBlocks.body.size());
        step.link = static_cast<uint32_t>(b.next->links.size());
        step.list = static_cast<uint32_t>(b.lists.size());
        step.bookmark = bookmarks;
        step.heading = headingsBefore;
        step.begin = out->size();
        step.omml = b.ommlBytes;
        step.pageBreak = pendingBreak;
        step.behind = static_cast<uint8_t>(LastWritten());
        step.spaceBehind = spaceAfter;
        step.math = b.math;
        step.own = !pending.empty();
        b.math = false;
    }
    void EndBlock(const std::vector<Block>& blocks, size_t next) {
        step.blocks = static_cast<uint32_t>(next) - step.block;
        step.sources = static_cast<uint32_t>(b.sourceBlocks.body.size()) - step.source;
        step.links = static_cast<uint32_t>(b.next->links.size()) - step.link;
        step.lists = static_cast<uint32_t>(b.lists.size()) - step.list;
        step.bookmarks = bookmarks - step.bookmark;
        step.end = out->size();
        step.left = static_cast<uint8_t>(LastWritten());
        step.spaceLeft = spaceAfter;
        step.omml = b.ommlBytes - step.omml;
        step.breakLeft = pendingBreak;
        step.own = step.own || !pending.empty();
        if (step.sources != 0 && !step.own) {
            // What "[^label]" is depends on the notes defined anywhere.
            const size_t from = b.sourceBlocks.body[step.source].source;
            step.own = b.markdown.substr(from, b.sourceBlocks.body.back().sourceEnd - from).find("[^") != std::string_view::npos;
        }
        const bool before = step.math;
        step.math = b.math;
        b.math = b.math || before;
        for (size_t at = step.block; at < next; at++) headingsBefore += HeadingsIn(blocks[at]);
        b.next->written.push_back(step);
    }

    // Whether the blocks from `at` on are those of `was`, the ones after them no part of it, and the
    // document before them has left what it had left then: they are written as they were.
    bool Same(const std::vector<Block>& blocks, size_t at, const WrittenBlock& was) {
        const DocxSession::Kept& last = *b.last;
        const size_t next = at + was.blocks;
        if (was.own || was.sources == 0 || next > blocks.size() || was.pageBreak != pendingBreak ||
            was.behind != static_cast<uint8_t>(LastWritten()) || was.spaceBehind != spaceAfter ||
            (was.lists != 0 && was.list != b.lists.size()) || (was.bookmarks != 0 && was.bookmark != bookmarks) ||
            (was.bookmarks != 0 && (was.heading != headingsBefore || !parse.numbers.empty())) ||
            b.ommlBytes + was.omml >= kMaxOmmlBytes) {
            return false;
        }
        const Block& first = blocks[at];
        if ((first.type == BlockType::Bullet || first.type == BlockType::Numbered) && next < blocks.size() &&
            blocks[next].type == first.type && (blocks[next].task != 0) == (first.task != 0)) {
            return false;   // the list goes on
        }
        size_t begin = 0, end = 0;
        if (!b.source->LinesOf(first, blocks[next - 1], begin, end)) return false;
        const DocxBlock& from = last.sources[was.source];
        const size_t size = last.sources[was.source + was.sources - 1].sourceEnd - from.source;
        if (end - begin != size || std::memcmp(b.markdown.data() + begin, last.markdown.data() + from.source, size) != 0) return false;
        for (size_t k = 0; k < was.blocks; k++) {
            const Block& now = blocks[at + k];
            const Block& then = last.blocks[was.block + k];
            if (now.sourceLines != then.sourceLines ||
                now.sourceLine - first.sourceLine != then.sourceLine - last.blocks[was.block].sourceLine || !SameBlock(now, then)) {
                return false;
            }
        }
        // Its links lead where they led; those new to the document take the next relationships in turn.
        uint32_t made = b.bodyRelationships.count;
        for (uint32_t k = was.link; k < was.link + was.links; k++) {
            const DocxSession::Kept::Link& link = last.links[k];
            if (link.id == 0) {
                const uint32_t target = FragmentTargetOf(file, std::string_view(link.target).substr(1));
                if (link.bookmark != (target != kNone ? std::string_view(targets[target]) : std::string_view())) return false;
                continue;
            }
            const uint32_t known = b.bodyRelationships.LinkGiven(link.target);
            if (known != 0) {
                if (known != link.id) return false;
            } else if (link.id <= made) {
                bool repeated = false;   // one of its own, the second time
                for (uint32_t earlier = was.link; earlier < k && !repeated; earlier++) {
                    repeated = last.links[earlier].id == link.id && last.links[earlier].target == link.target;
                }
                if (!repeated) return false;
            } else if (link.id != ++made) {
                return false;
            }
        }
        return true;
    }

    // Takes the blocks from `at` on from the last build, when it wrote them from the same: the index
    // after them, or 0.
    size_t Take(const std::vector<Block>& blocks, size_t at) {
        if (b.last == nullptr || !pending.empty() || blocks[at].sourceLine == kNoSourceLine || b.source->GoesOn(blocks[at])) return 0;
        const DocxSession::Kept& last = *b.last;
        const std::vector<WrittenBlock>& wrote = last.written;
        const WrittenBlock* was = nullptr;
        size_t index = 0;
        const auto matches = [&](size_t candidate) {
            if (candidate >= wrote.size() || !Same(blocks, at, wrote[candidate])) return false;
            index = candidate;
            was = &wrote[candidate];
            return true;
        };
        // Behind the last one taken; as far from the document's end; or a few further on.
        if (!matches(lastTaken)) {
            const size_t left = blocks.size() - at;
            if (left <= last.blocks.size()) {
                const auto aligned = std::lower_bound(wrote.begin(), wrote.end(), last.blocks.size() - left,
                    [](const WrittenBlock& w, size_t block) { return w.block < block; });
                if (aligned != wrote.end() && aligned->block == last.blocks.size() - left) matches(static_cast<size_t>(aligned - wrote.begin()));
            }
            for (size_t ahead = 1; was == nullptr && ahead <= 8; ahead++) matches(lastTaken + ahead);
            if (was == nullptr) return 0;
        }
        lastTaken = index + 1;
        LeaveSource();
        BeginBlock(at);
        size_t begin = 0, end = 0;
        b.source->LinesOf(blocks[at], blocks[at + was->blocks - 1], begin, end);
        const size_t moved = begin - last.sources[was->source].source, shifted = out->size() - was->begin;
        out->append(*last.body, was->begin, was->end - was->begin);
        for (uint32_t k = was->source; k < was->source + was->sources; k++) {
            DocxBlock of = last.sources[k];
            of.source += moved;
            of.sourceEnd += moved;
            of.begin += shifted;
            of.end += shifted;
            b.sourceBlocks.body.push_back(of);
        }
        for (uint32_t k = was->link; k < was->link + was->links; k++) {
            if (last.links[k].id != 0) rels->Link(last.links[k].target);
            b.next->links.push_back(last.links[k]);
        }
        b.lists.insert(b.lists.end(), last.lists.begin() + was->list, last.lists.begin() + was->list + was->lists);
        bookmarks += was->bookmarks;
        b.ommlBytes += was->omml;
        b.math = was->math;
        b.bullets = b.bullets || was->bullets;
        step.bullets = was->bullets;
        pendingBreak = was->breakLeft;
        anyContent = true;
        Mark(static_cast<Behind>(was->left));
        spaceAfter = was->spaceLeft;
        const size_t next = at + was->blocks;
        EndBlock(blocks, next);
        return next;
    }

    // Top-level block `block`, before `next` if there is one, or without one note `number`, begins at the end of `out`.
    void EnterSource(const Block* block, const Block* next = nullptr, size_t number = 0) {
        if (b.source == nullptr) return;
        if (block != nullptr && block->type == BlockType::Anchor && block->number != 0) return;   // CrossReference's: it writes nothing
        if (block != nullptr && b.source->GoesOn(*block)) {
            // One DocxBlock with those before it, which can be taken from the last build only together.
            openSource = &b.sourceBlocks.body;
            step.own = true;
            if (b.next == nullptr || step.source < b.sourceBlocks.body.size()) return;
            auto first = b.next->written.rbegin();
            while (first->sources == 0) ++first;
            first->own = true;
            return;
        }
        LeaveSource();
        if (!(block != nullptr ? b.source->EnterBlock(*block, next) : b.source->EnterNote(number))) return;
        openSource = out == &b.notes ? &b.sourceBlocks.notes : &b.sourceBlocks.body;
        openSource->push_back({ b.source->Begin(), b.source->End(), out->size(), out->size() });
    }
    void SourceRange(XmlTail& w, size_t begin, size_t end, bool both) const {
        w.Lit(" s=\"");
        w.Unsigned(begin - b.source->Begin());
        w.Byte('"');
        if (!both) return;
        w.Lit(" e=\"");
        w.Unsigned(end - b.source->Begin());
        w.Byte('"');
    }
    // <w:src/> in front of the thing `text` stands for, a formula or a note reference.
    void SourceMark(std::string_view text) {
        if (b.source == nullptr || text.empty()) return;
        b.source->ForEachPiece(text.substr(0, 1), [&](std::string_view, const SourceText::Piece* piece) {
            if (piece != nullptr) SourceMark(piece->from, piece->from + piece->size);
        });
    }
    void SourceMark(size_t begin, size_t end) {
        XmlTail w(*out);
        w.Lit("<w:src");
        SourceRange(w, begin, end, true);
        w.Lit("/>");
    }
    // How many bytes of `text` XmlTail::Text writes as they are, and in `next` how many the one thing
    // after them has that it leaves out or replaces: a control character, a byte that is not UTF-8.
    static size_t WrittenAsIs(std::string_view text, size_t& next) {
        size_t at = 0;
        next = 0;
        while (at < text.size()) {
            const unsigned char c = static_cast<unsigned char>(text[at]);
            if (c >= 0x20 && c < 0x7F) {
                at++;
                continue;
            }
            uint32_t codePoint = 0;
            size_t length = 1;
            const bool whole = c >= 0x80 && RayoMd::Text::DecodeUtf8(text, at, codePoint, length);
            if (!whole || codePoint < 0xA0 || codePoint == 0xFFFE || codePoint == 0xFFFF) {
                next = whole ? length : 1;
                return at;
            }
            at += length;
        }
        return at;
    }
    // A run's text, its pieces each with what it comes from; what is not `code` as FlowingText has it.
    void SourceRunText(XmlTail& w, std::string_view text, bool code) {
        b.source->ForEachPiece(text, [&](std::string_view stretch, const SourceText::Piece* piece) {
            size_t from = 0;
            const auto range = [&]() {
                if (piece == nullptr) return;
                const size_t begin = piece->from + (piece->copied ? from : 0);
                SourceRange(w, begin, piece->from + piece->size, !piece->copied);
            };
            while (from < stretch.size()) {
                if (!code && blank && stretch[from] != '\n' && TextBreak(stretch, from, true) == from) {
                    from++;
                    continue;
                }
                const size_t stop = code ? RunBreak(stretch, from) : TextBreak(stretch, from, blank);
                if (stop > from) blank = stretch[stop - 1] == ' ';
                while (from < stop) {
                    // Copied text byte for byte; what the DOCX leaves out of it, or replaces, as one thing.
                    size_t next = 0;
                    const std::string_view rest = stretch.substr(from, stop - from);
                    const size_t plain = piece == nullptr || !piece->copied ? rest.size() : WrittenAsIs(rest, next);
                    w.Lit("<w:t xml:space=\"preserve\"");
                    if (plain != 0) range();
                    else SourceRange(w, piece->from + from, piece->from + from + next, true);
                    w.Byte('>');
                    w.Text(rest.substr(0, plain != 0 ? plain : next));
                    w.Lit("</w:t>");
                    from += plain != 0 ? plain : next;
                }
                from = stop;
                if (stop < stretch.size()) {
                    if (stretch[stop] == '\n') {
                        w.Lit("<w:br");
                        range();
                        w.Lit("/>");
                        blank = true;
                    } else if (!code) {
                        if (!blank) {
                            w.Lit("<w:t xml:space=\"preserve\"");
                            if (piece != nullptr) {
                                SourceRange(w, piece->from + (piece->copied ? from : 0),
                                            piece->from + (piece->copied ? from + 1 : piece->size), true);
                            }
                            w.Lit("> </w:t>");
                        }
                        blank = true;
                    } else if (stretch[stop] == '\t') {
                        w.Lit("<w:tab");
                        range();
                        w.Lit("/>");
                    }
                    from++;
                }
            }
        });
    }
#endif

    // Whether writing ends: the build was cancelled, or what was written passed kMaxOutputBytes.
    bool Stopped() {
        if (!b.cancelled && CancelSet(options.cancel)) b.cancelled = true;
        if (!b.tooLarge && b.pictures.Bytes() + b.streamedBytes + b.body.size() + b.notes.size() > kMaxOutputBytes) b.tooLarge = true;
        return b.cancelled || b.tooLarge;
    }

    uint32_t NewTarget(std::string name) {
        targets.push_back(std::move(name));
        placed.push_back(false);
        noteOfReference.push_back(kNone);
        return static_cast<uint32_t>(targets.size() - 1);
    }

    // A bookmark's name: '_', its kind and a number ("_h12"), made in one piece.
    static std::string TargetName(char kind, uint64_t number) {
        char buffer[20];
        const std::string_view digits = Decimal(buffer, number);
        std::string name;
        name.reserve(digits.size() + 2);
        name += '_';
        name += kind;
        name += digits;
        return name;
    }

    uint32_t HeadingTarget(const char* text) const {
        const auto found = headingIndex.find(text);
        return found == headingIndex.end() ? kNone : found->second.target;
    }

    // ---- index ----------------------------------------------------------------------------------
    // The bookmarks links to file `index` may name (IndexAnchors, as the EPUB's and the PDF's). Their
    // names are short and unique ("_h12"), far below Word's 40 characters; their leading '_' hides
    // them in Word's list of bookmarks.
    void Index(size_t index) {
        SourceFile& f = b.files[index];
        f.top = NewTarget(TargetName('f', index));
        IndexAnchors(f, [&](char kind, const Block& block, const std::string&) {
            if (kind == 'h') {
                const uint32_t target = NewTarget(TargetName('h', headings++));
                headingIndex.emplace(block.text.data(), HeadingIndex{ target, std::clamp(block.level, 1, 6) });
                return target;
            }
            if (kind == 'a') {
                const uint32_t target = NewTarget(TargetName('a', anchorCount++));
                anchorTargets.emplace(&block, target);
                return target;
            }
            if (kind == 'n') return NewTarget(TargetName('n', ++noteNames));
            const uint32_t reference = NewTarget(TargetName('r', noteNames));
            noteOfReference.back() = f.noteTargets.back();
            return reference;
        });
        if (f.notes != nullptr) referencedNotes += static_cast<uint32_t>(std::min(f.notes->referenced, f.notes->notes.size()));
    }

    // ---- files ----------------------------------------------------------------------------------
    void Write(size_t index) {
        file = index;
        SourceFile& f = b.files[index];
        out = &b.body;
        rels = &b.bodyRelationships;
        ctx = Context();
        if (parse.book != nullptr) {
            b.pictures.SetChapter(f.path);   // as the PDF does, for every file
            folder = parse.LinkFolder(f.bookIndex);
        }
        const size_t notesInFile = f.notes != nullptr ? f.notes->notes.size() : 0;
        labels.assign(notesInFile, 0);
        wordIds.assign(notesInFile, 0);
        written.assign(notesInFile, 0);
        queue.clear();
        std::unique_ptr<FootnoteLabels> footnoteLabels;
        if (notesInFile != 0) footnoteLabels.reset(new FootnoteLabels(f.notes->numbers));
        RAYOMD_SOURCE(if (b.source != nullptr) nextOffer = SIZE_MAX;)   // the viewer takes the body as it is
        // Unless the body already goes to its stream a piece at a time.
        if (!b.stream) b.body.reserve(std::min(b.body.size() + f.sourceBytes * kBodyRoom, std::max(b.body.size(), kHereFrom + kBlockRoom)));
        if (anyContent) pendingBreak = true;   // a book's file begins a page
        pending.push_back(f.top);
        const std::vector<Block>& blocks = *f.blocks;
        b.pictures.FitPhotosAhead(blocks);
        b.pictures.DrawDiagramsAhead(blocks);
        // A page break begins a page where something follows it, after something; blocks that write
        // nothing count as neither.
        bool content = false;
        for (size_t at = 0; at < blocks.size();) {
            if (Stopped()) return;
            if (blocks[at].type == BlockType::PageBreak) {
                if (content) pendingBreak = true;
                at++;
                continue;
            }
            if (!Writes(blocks[at])) {
                at++;
                continue;
            }
            content = true;
#ifdef RAYOMD_VIEWER
            if (b.next != nullptr) {
                if (const size_t next = Take(blocks, at)) {
                    at = next;
                    continue;
                }
                LeaveSource();
                BeginBlock(at);
            }
#endif
            RAYOMD_SOURCE(EnterSource(&blocks[at], at + 1 < blocks.size() ? &blocks[at + 1] : nullptr);)
            at = WriteBlockAt(blocks, at);
            RAYOMD_SOURCE(if (b.next != nullptr) { LeaveSource(); EndBlock(blocks, at); })
        }
        RAYOMD_SOURCE(LeaveSource();)
        if (!pending.empty()) {
            // A file without a block: its top on an empty paragraph.
            StartParagraph(Para());
            EndParagraph();
        }
        // The Word notes of the file, then the notes no written reference placed, after its text
        // each with its number (those only a Word note refers to went with it).
        WriteQueuedNotes();
        ctx = Context();
        ctx.note = true;
        for (size_t number = 1; number <= notesInFile && !Stopped(); number++) {
            if (written[number - 1] != 0) continue;
            WriteNoteParagraphs(number);
            WriteAppended();
        }
        RAYOMD_SOURCE(LeaveSource();)
    }

    // Whether a top-level block writes anything: a table of contents once in the flow, an anchor
    // with its target.
    bool Writes(const Block& block) const {
        if (block.type == BlockType::Contents) {
            return !contentsWritten && !parse.contentsPage && !parse.contents.empty();
        }
        if (block.type == BlockType::Anchor) return anchorTargets.count(&block) != 0;
        return true;
    }

    // A book's part: its heading.
    void IndexPart(const std::string& title) {
        headingIndex.emplace(title.data(), HeadingIndex{ NewTarget(TargetName('h', headings++)), 1 });
    }

    void WriteBlocks(const std::vector<Block>& blocks, size_t from = 0) {
        for (size_t at = from; at < blocks.size() && !Stopped();) at = WriteBlockAt(blocks, at);
    }

    // The block at `at`, or the list its item begins; the index after what it wrote.
    size_t WriteBlockAt(const std::vector<Block>& blocks, size_t at) {
        const Block& block = blocks[at];
        switch (block.type) {
        case BlockType::Bullet:
        case BlockType::Numbered: return WriteList(blocks, at);
        case BlockType::Heading: WriteHeading(block); break;
        case BlockType::Paragraph: WriteParagraph(block.text, block.align); break;
        case BlockType::Quote: WriteQuote(block); break;
        case BlockType::Code: WriteCode(block); break;
        case BlockType::MathBlock: WriteMathBlock(block); break;
        case BlockType::Table: WriteTable(block); break;
        case BlockType::Rule: WriteRule(); break;
        case BlockType::PageBreak: break;
        case BlockType::Image: WriteImage(block); break;
        case BlockType::Contents: WriteContents(); break;
        case BlockType::Anchor: {
            const auto found = anchorTargets.find(&block);
            if (found != anchorTargets.end()) pending.push_back(found->second);
            break;
        }
        }
        return at + 1;
    }

    // ---- paragraphs -----------------------------------------------------------------------------
    // The paragraph style of text in the current container.
    const char* TextStyle() const {
        return ctx.note ? NoteTextStyle(b.footnotes) : ctx.quote ? kQuoteStyles[ctx.alert] : ctx.box ? "QuoteText" : "BodyText";
    }

    // Moves a paragraph into its container: its list item's text edge, the indents of the note and the quote around. A
    // quote's own style has that of a quote alone.
    void Contain(Para& p) const {
        const int indent = p.hanging != 0 ? ctx.shift + p.edge : Indent();
        const bool styled = ctx.quote && !ctx.note;
        if (indent != (styled ? kQuoteIndent : 0)) p.indent = p.box ? indent + kCodeIndent : indent;
        if (!ctx.quote || !ctx.note) return;
        p.bar = ctx.alert;
        p.fill = true;
        p.fillColor = colors.quoteFill;
    }

    // A bookmark's start, its id the next one; BookmarkEnd(id) ends it. Bookmarks nest: a heading's
    // holds the bookmark of a note reference in its text.
    uint32_t BookmarkStart(uint32_t target) {
        placed[target] = true;
        const uint32_t id = bookmarks++;
        RAYOMD_SOURCE(if (noteOfReference[target] != kNone) step.own = true;)
        XmlTail w(*out);
        w.Lit("<w:bookmarkStart w:id=\"");
        w.Unsigned(id);
        w.Lit("\" w:name=\"");
        w.Bytes(targets[target]);
        w.Lit("\"/>");
        return id;
    }
    void BookmarkEnd(uint32_t id) {
        XmlTail w(*out);
        w.Lit("<w:bookmarkEnd w:id=\"");
        w.Unsigned(id);
        w.Lit("\"/>");
    }

    Behind LastWritten() const {
        if (!anyContent) return Behind::Nothing;
        if (out->size() == markedEnd) return marked;
        const bool table = out->size() >= 8 && std::memcmp(out->data() + out->size() - 8, "</w:tbl>", 8) == 0;
        return table ? Behind::Table : Behind::Paragraph;
    }
    void Mark(Behind kind) {
        marked = kind;
        markedEnd = out->size();
    }

    // The space over a paragraph where its style's is not right, else -1: none over the first of a page; below a table, or a
    // quote's box, what a paragraph would have under it; over a heading that and its own.
    int SpaceOver(const Para& p) const {
        const Behind last = LastWritten();
        if (current.pageBreak || last == Behind::Nothing) return p.before != 0 ? 0 : -1;
        const int above = last == Behind::Table ? kTableAfter : last == Behind::QuoteBox ? kTextAfter : spaceAfter;
        if (p.heading) return above == kTextAfter ? -1 : p.before + above;
        return last == Behind::Table || last == Behind::QuoteBox ? above : -1;
    }

    void StartParagraph(const Para& p) {
        current.para = p;
        current.pageBreak = pendingBreak && !ctx.note;
        if (p.spaceBefore < 0) current.para.spaceBefore = SpaceOver(p);
        spaceAfter = p.spaceAfter >= 0 ? p.spaceAfter : p.after >= 0 ? p.after : ctx.note ? 60 : kTextAfter;
        {
            XmlTail w(*out);
#ifdef RAYOMD_VIEWER
            wholeSource = b.source != nullptr && b.source->TakeRange(wholeBegin, wholeEnd);
            if (wholeSource) {
                w.Lit("<w:p");
                SourceRange(w, wholeBegin, wholeEnd, true);
                w.Byte('>');
            } else
#endif
            w.Lit("<w:p>");
            current.begin = w.Size();
            ParagraphProperties(w, current.para, current.pageBreak);
            current.end = w.Size();
        }
        if (current.pageBreak) pendingBreak = false;
        // Bookmarks of the place: HTML ids and a file's top before it.
        for (const uint32_t target : pending) {
            BookmarkEnd(BookmarkStart(target));
        }
        pending.clear();
        anyContent = true;
        BeginText();
    }

    void BeginText() {
        paragraphText = false;
        paragraphMath = false;
        blank = true;
        afterDisplay = false;
    }

    void ParagraphProperties(XmlTail& w, const Para& p, bool pageBreak) const {
        if (p.style == nullptr && !p.keepNext && !pageBreak && p.numId == 0 && p.bar < 0 && !p.fill && p.indent < 0 && p.spaceBefore < 0 &&
            p.spaceAfter < 0 && p.align == 0) {
            return;
        }
        w.Lit("<w:pPr>");
        if (p.style != nullptr) {
            w.Lit("<w:pStyle w:val=\"");
            w.Bytes(p.style, std::strlen(p.style));
            w.Lit("\"/>");
        }
        if (p.keepNext) w.Lit("<w:keepNext/>");
        if (pageBreak) w.Lit("<w:pageBreakBefore/>");
        if (p.numId != 0) {
            w.Lit("<w:numPr><w:ilvl w:val=\"");
            w.Unsigned(static_cast<uint64_t>(p.level));
            w.Lit("\"/><w:numId w:val=\"");
            w.Unsigned(p.numId);
            w.Lit("\"/></w:numPr>");
        }
        if (p.bar >= 0) AppendQuoteBorders(w, p.bar == 0 ? colors.quoteBar : colors.alerts[p.bar], colors.quoteFill);
        if (p.fill) {
            w.Lit("<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"");
            w.Hex(p.fillColor);
            w.Lit("\"/>");
        }
        if (p.spaceBefore >= 0 || p.spaceAfter >= 0) {
            w.Lit("<w:spacing");
            if (p.spaceBefore >= 0) {
                w.Lit(" w:before=\"");
                w.Int(p.spaceBefore);
                w.Byte('"');
            }
            if (p.spaceAfter >= 0) {
                w.Lit(" w:after=\"");
                w.Int(p.spaceAfter);
                w.Byte('"');
            }
            w.Lit("/>");
        }
        if (p.indent >= 0) {
            w.Lit("<w:ind w:left=\"");
            w.Int(p.indent);
            w.Byte('"');
            if (p.hanging > 0) {
                w.Lit(" w:hanging=\"");
                w.Int(p.hanging);
                w.Byte('"');
            }
            w.Lit("/>");
        }
        if (p.align == 2) w.Lit("<w:jc w:val=\"center\"/>");
        else if (p.align == 3) w.Lit("<w:jc w:val=\"right\"/>");
        else if (p.align != 0) w.Lit("<w:jc w:val=\"left\"/>");
        w.Lit("</w:pPr>");
    }

    // A sentence with a display formula in it goes on in another paragraph: the one being written loses
    // the space after it and a line break at its end; the next has its style and place, no list's number.
    RAYOMD_COLD void ContinueSentence() {
        const std::string_view text = std::string_view(*out).substr(current.end);
        const size_t run = text.rfind("<w:r>");
        if (run != std::string_view::npos && text.compare(run, 10, "<w:r><w:br") == 0) out->resize(current.end + run);
        Para next = current.para;
        current.para.spaceAfter = 0;
        std::string properties;
        {
            XmlTail w(properties);
            ParagraphProperties(w, current.para, current.pageBreak);
        }
        out->replace(current.begin, current.end - current.begin, properties);
        EndParagraph();
        if (next.hanging != 0) next.indent = ctx.shift + next.edge;
        next.numId = 0;
        next.hanging = 0;
        next.spaceBefore = -1;
        next.keepNext = false;
        StartParagraph(next);
    }

    // Ends the paragraph with `end`: "</w:p>", what its container ends with after it.
    template <size_t N>
    void EndParagraph(const char (&end)[N]) {
        {
            XmlTail w(*out);
            if (paragraphMath && !paragraphText) w.Lit("<w:r><w:t>\xE2\x80\x8B</w:t></w:r>");
            paragraphMath = false;
            w.Lit(end);
        }
        if (b.body.size() >= nextOffer && out == &b.body) OfferBody();
    }

    void EndParagraph() { EndParagraph("</w:p>"); }

    // A paragraph's end: what the body holds up to here stays as written. From kStreamFromBytes on
    // the body is handed to a stream (EntryStream) a step at a time: its DEFLATE blocks are made on a
    // helper while the rest is written, or here while the bytes are in the cache. A shorter body has too
    // few blocks to pay for either.
    RAYOMD_NOINLINE void OfferBody() {
        if (!b.stream) {
            if (b.body.size() < kHereFrom) b.stream = EntryStream::Start(SourceBytes() * kBodyRoom, options.cancel, b.whole);
            else b.stream = EntryStream::Here(options.cancel, b.whole);
        }
        if (!b.stream) {   // no CPU to spare
            nextOffer = kHereFrom;
            return;
        }
        const size_t before = b.body.size();
        nextOffer = b.stream->Offer(b.body);   // leaves the body its last bytes
        const size_t taken = before - b.body.size();
        b.streamedBytes += taken;   // the output limit counts them (Stopped)
        markedEnd = markedEnd != SIZE_MAX && markedEnd >= taken ? markedEnd - taken : SIZE_MAX;
    }
    size_t SourceBytes() const {
        size_t bytes = 0;
        for (const SourceFile& f : b.files) bytes += f.sourceBytes;
        return bytes;
    }

    void WriteParagraph(std::string_view text, uint8_t align) {
        Para p;
        p.style = TextStyle();
        p.align = align;
        Contain(p);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Text(text);)
        StartParagraph(p);
        WriteInlineText(text, RunProps());
        EndParagraph();
    }

    // `item`: the list item whose first line it is, or null.
    void WriteHeading(const Block& block, const Para* item = nullptr) {
        const int level = std::clamp(block.level, 1, 6);
        static constexpr const char kStyles[][9] = { "Heading1", "Heading2", "Heading3", "Heading4", "Heading5", "Heading6" };
        static constexpr const char kInQuotes[][14] = { "QuoteHeading1", "QuoteHeading2", "QuoteHeading3", "QuoteHeading4",
                                                        "QuoteHeading5", "QuoteHeading6" };
        Para p = item != nullptr ? *item : Para();
        p.heading = true;
        p.style = ctx.box ? kInQuotes[level - 1] : kStyles[level - 1];
        p.before = ctx.box ? kQuoteHeadingBefore : HeadingBefore(level);
        p.after = !ctx.box && level <= 2 ? 160 : 100;
        if (ctx.box && out->size() == boxStart) p.spaceBefore = 0;   // the box's padding is enough
        p.align = block.align;
        if (item == nullptr) Contain(p);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Heading(block);)
        StartParagraph(p);
        const uint32_t target = HeadingTarget(block.text.data());
        const uint32_t id = target != kNone ? BookmarkStart(target) : 0;
        const auto number = parse.numbers.find(block.text.data());
        if (number != parse.numbers.end()) {
            RAYOMD_SOURCE(step.own = true;)
            WriteTextRun(number->second, RunProps());
            WriteTextRun(" ", RunProps());
        }
        if (block.hasMath) WriteMathText(block.text, RunProps());
        else WriteTextRun(block.text, RunProps());
        if (target != kNone) BookmarkEnd(id);
        EndParagraph();
    }

    // A quote of paragraphs as Quote paragraphs, each with the bar; one that holds other blocks
    // (lists, code, tables, quotes) as a box around them, so that the bar stays where it is beside
    // their indents. A GitHub alert or Obsidian callout the same, under its title, in its colour.
    void WriteQuote(const Block& block) {
        const unsigned alert = std::min<unsigned>(block.alert, 7);
        for (const Block& child : block.children) {
            if (child.type != BlockType::Paragraph) {
                WriteQuoteBox(block, alert);
                return;
            }
        }
        KeepApart(Behind::Quote);
        const Context saved = ctx;
        ctx.quote = true;
        ctx.alert = static_cast<uint8_t>(alert);
        ctx.shift += kQuoteIndent;
        WriteQuoteContent(block, alert);
        ctx = saved;
        Mark(Behind::Quote);
    }

    // Word and LibreOffice draw one box around paragraphs with the same borders: two quotes or two code blocks in a
    // row are kept apart.
    void KeepApart(Behind kind) {
        if (LastWritten() == kind && !(pendingBreak && !ctx.note)) WriteHairline(0);
    }

    void WriteQuoteContent(const Block& block, unsigned alert) {
        if (alert != 0) {
            // The title in the alert's colour, bold, on the text and kept with it.
            Para title;
            title.style = TextStyle();
            title.keepNext = true;
            title.spaceAfter = 0;
            Contain(title);
            RAYOMD_SOURCE(if (b.source != nullptr && !block.text.empty()) b.source->Title(block.text);)
            StartParagraph(title);
            RunProps props;
            props.style = kAlertTitleStyles[alert];
            if (block.text.empty()) WriteTextRun(kAlertTitles[alert], props);
            else WriteRuns(block.text, props);   // a callout's title: its emphasis, links and note references
            EndParagraph();
            if (block.text.empty() || CalloutHasBody(block)) WriteBlocks(block.children);
        } else if (block.children.empty()) {
            if (!block.text.empty()) WriteParagraph(block.text, 0);
        } else {
            WriteBlocks(block.children);
        }
    }

    // A one-cell table on the quote's fill, its left border the bar: its blocks inside as they are
    // anywhere, their paragraphs in the quote's text colour (QuoteText).
    void WriteQuoteBox(const Block& block, unsigned alert) {
        BreakBeforeTable();
        const int indent = Indent() + kQuoteBoxIndent;
        const int width = AvailableWidth(indent);
        StartTable(kQuoteBoxStyles[alert], width, indent);
        Lit(*out, "<w:tblLook w:val=\"0600\" w:firstRow=\"0\" w:lastRow=\"0\" w:firstColumn=\"0\" "
                  "w:lastColumn=\"0\" w:noHBand=\"1\" w:noVBand=\"1\"/></w:tblPr><w:tblGrid><w:gridCol w:w=\"");
        AppendInt(*out, width);
        Lit(*out, "\"/></w:tblGrid><w:tr><w:tc><w:tcPr><w:tcW w:w=\"");
        AppendInt(*out, width);
        Lit(*out, "\" w:type=\"dxa\"/></w:tcPr>");
        const Context saved = ctx;
        ctx = Context();
        ctx.note = saved.note;
        ctx.box = true;
        ctx.inset = saved.inset + indent + 375;   // the cell's margins and half the bar
        boxStart = out->size();
        WriteQuoteContent(block, alert);
        EndWithParagraph();
        ctx = saved;
        Lit(*out, "</w:tc></w:tr></w:tbl>");
        Mark(Behind::QuoteBox);
    }

    // "<w:tbl>" and its properties but for the last, w:tblLook; what the tables of a style share is there.
    void StartTable(const char* style, int width, int indent) {
        XmlTail w(*out);
        w.Lit("<w:tbl><w:tblPr><w:tblStyle w:val=\"");
        w.Bytes(style, std::strlen(style));
        w.Lit("\"/><w:tblW w:w=\"");
        w.Int(width);
        w.Lit("\" w:type=\"dxa\"/>");
        if (indent != 0) {
            w.Lit("<w:tblInd w:w=\"");
            w.Int(indent);
            w.Lit("\" w:type=\"dxa\"/>");
        }
        w.Lit("<w:tblLayout w:type=\"fixed\"/>");
    }

    // A table takes no page break of its own: a paragraph before it does. Two tables in a row would
    // be one in Word and LibreOffice: a hairline paragraph keeps them apart, by as much as text would stand below.
    void BreakBeforeTable() {
        const Behind last = LastWritten();
        if (pendingBreak && !ctx.note) WriteHairline(0);
        else if (last == Behind::Table) WriteHairline(kTableAfter - 20);
        else if (last == Behind::QuoteBox) WriteHairline(kTextAfter - 20);
    }

    // A paragraph a point high, `after` twips below it, on a new page where one waits.
    void WriteHairline(int after) {
        XmlTail w(*out);
        w.Lit("<w:p><w:pPr><w:pStyle w:val=\"Gap\"/>");
        if (pendingBreak && !ctx.note) {
            w.Lit("<w:pageBreakBefore/>");
            pendingBreak = false;
        }
        if (after != 0) {
            w.Lit("<w:spacing w:after=\"");
            w.Int(after);
            w.Lit("\"/>");
        }
        w.Lit("</w:pPr></w:p>");
    }

    // A table cell and a note end with a paragraph, as Word requires: after a table in them a hairline.
    void EndWithParagraph() {
        const size_t size = out->size();
        if (size < 6 || out->compare(size - 6, 6, "</w:p>") != 0) WriteHairline(kTextAfter - 20);
    }

    void WriteRule() {
        Para p;
        p.style = "HorizontalRule";
        p.before = 100;
        p.after = 220;
        Contain(p);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Whole(BlockType::Rule);)
        StartParagraph(p);
        EndParagraph();
    }

    // ---- lists ----------------------------------------------------------------------------------
    // The numbering instance (w:numId) of a list of bullets.
    uint32_t Bullets() {
        b.bullets = true;
        RAYOMD_SOURCE(step.bullets = true;)
        return kBulletList;
    }
    // A new one of numbers.
    uint32_t NewList(int level, int start, int edge, int hanging) {
        b.lists.push_back({ level, start, edge, hanging });
        return kBulletList + static_cast<uint32_t>(b.lists.size());
    }
    // How far before its text a list has its numbers: as far as the levels are apart, further where the widest takes more.
    int Hanging(const std::vector<Block>& blocks, size_t begin, size_t end) const {
        return std::max(kListStep, static_cast<int>(NumberRoom(blocks, begin, end, options, layout.bodySize * 10.0)) + 1);
    }

    // Consecutive items of one kind as one list, its items numbered paragraphs at the list's level;
    // an item's other blocks follow it at its text's edge, nested lists a level down. A numbered
    // item whose number does not follow the one before starts an instance at its number. Task
    // items are ☐ and ☑ in the text, without a list marker.
    size_t WriteList(const std::vector<Block>& blocks, size_t begin) {
        const Block& first = blocks[begin];
        const bool task = first.task != 0;
        const bool ordered = first.type == BlockType::Numbered && !task;
        size_t end = begin + 1;
        while (end < blocks.size() && blocks[end].type == first.type && (blocks[end].task != 0) == task) end++;
        const int level = std::min(ctx.listLevel + 1, 8);
        const int hanging = ordered ? Hanging(blocks, begin, end) : kListStep;
        // From the ninth level on they stand on one another.
        const int edge = (ctx.listLevel < 0 ? kListStep : ctx.listLevel < 8 ? ctx.listEdge : ctx.listEdge - kListStep) + hanging;
        uint32_t numId = task ? 0 : ordered ? NewList(level, first.number, edge, hanging) : Bullets();
        long long expected = first.number;
        for (size_t at = begin; at < end && !Stopped(); at++) {
            const Block& item = blocks[at];
            RAYOMD_SOURCE(if (at > begin && item.sourceLine != kNoSourceLine) EnterSource(&item);)
            if (ordered && item.number != expected) numId = NewList(level, item.number, edge, hanging);
            expected = static_cast<long long>(item.number) + 1;
            Para p;
            p.style = ctx.note ? NoteTextStyle(b.footnotes) : ctx.box ? "QuoteText" : "ListParagraph";
            p.numId = numId;
            p.level = level;
            p.edge = edge;
            p.hanging = hanging;
            // The numbering level has the indents of its own, but for a list of bullets in one of wide numbers.
            if (numId == 0 || ctx.shift != 0 || (!ordered && edge != ListTextIndent(level))) Contain(p);
            const Context saved = ctx;
            ctx.listLevel = level;
            ctx.listEdge = edge;
            if (item.text.empty() && !task && !item.children.empty()) {
                // An item that begins with a heading is that heading; the line of its number alone goes with what else comes first.
                if (item.children[0].type == BlockType::Heading) {
                    WriteHeading(item.children[0], &p);
                    WriteBlocks(item.children, 1);
                    ctx = saved;
                    continue;
                }
                p.keepNext = true;
            }
            RAYOMD_SOURCE(if (b.source != nullptr) b.source->Text(item.text);)
            StartParagraph(p);
            if (task) WriteTextRun(item.task == 2 ? "\xE2\x98\x91 " : "\xE2\x98\x90 ", RunProps());
            WriteInlineText(item.text, RunProps());
            EndParagraph();
            WriteBlocks(item.children);
            ctx = saved;
        }
        return end;
    }

    // ---- code -----------------------------------------------------------------------------------
    // A paragraph a line in the code style, so that a diff's added and removed lines take their
    // tint; highlighted code as a run a stretch of one colour, in the token styles.
    void WriteCode(const Block& block) {
        const std::string_view text = CodeText(block, codeText);
        const uint8_t language = block.codeLanguage;
        const bool highlight = language != 0 && language != kMermaidCode && options.highlightCode && !text.empty();
        if (highlight) {
            codeClasses.resize(text.size());
            ClassifyCode(language, text, codeClasses.data());
        }
        if (language == kMermaidCode && options.diagrams && WriteDiagram(text)) return;
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Code(text);)
        WriteCodeLines(text, highlight, "SourceCode");
    }

    // A diagram as an SVG picture with its PNG (PictureStore::Diagram), centred as the PDF draws it,
    // its source the alternative text, as the EPUB's; false, and it is its code, when it cannot be.
    bool WriteDiagram(std::string_view source) {
        RAYOMD_SOURCE(step.own = true;)
        if (Stopped()) return false;
        const uint32_t picture = b.pictures.Diagram(source);
        if (picture == kNone) return false;
        Para p;
        p.style = "Figure";
        p.before = 100;
        p.after = 200;
        Contain(p);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Whole(BlockType::Code);)
        StartParagraph(p);
        RAYOMD_SOURCE(if (wholeSource) SourceMark(wholeBegin, wholeEnd);)
        const double maxW = PictureRoom();
        WriteDrawing(picture, ImageSource(), std::string(source), maxW);
        EndParagraph();
        return true;
    }

    // The runs of the highlighted line text[at, end), a colour each, as WriteTextRun writes them; false, writing
    // nothing, in a build that notes where its text comes from.
    bool WriteCodeRuns(std::string_view text, size_t at, size_t end) {
        RAYOMD_SOURCE(if (b.source != nullptr) return false;)
        paragraphText = true;
        XmlTail w(*out);
        while (at < end) {
            const uint8_t color = kCodeColorOfClass[codeClasses[at] & 15];
            const size_t next = CodeRunEnd(text, codeClasses.data(), at, end);
            if (color == 0) {
                w.Lit("<w:r>");
            } else {
                w.Lit("<w:r><w:rPr><w:rStyle w:val=\"CodeToken");
                w.Byte(static_cast<char>('0' + color));
                w.Lit("\"/></w:rPr>");
            }
            WritePieces(w, text.substr(at, next - at));
            w.Lit("</w:r>");
            at = next;
        }
        return true;
    }

    void WriteCodeLines(std::string_view text, bool highlight, const char* style) {
        KeepApart(Behind::Code);
        size_t line = 0;
        size_t next = text.find('\n');
        for (;;) {
            if (Stopped()) return;
            const bool last = next == std::string_view::npos;
            const size_t lineEnd = last ? text.size() : next;
            if (!last) next = text.find('\n', lineEnd + 1);
            Para p;
            p.style = style;
            p.box = true;
            if (last) p.spaceAfter = 160;
            // No line alone at a page's foot or top.
            else p.keepNext = line == 0 || next == std::string_view::npos;
            if (highlight && lineEnd > line) {
                const uint8_t first = codeClasses[line];
                if (first == kCodeInserted || first == kCodeDeleted) {
                    p.fill = true;
                    p.fillColor = first == kCodeInserted ? colors.inserted : colors.deleted;
                }
            }
            Contain(p);
            RAYOMD_SOURCE(if (b.source != nullptr) b.source->CodeLine(text.substr(line, lineEnd - line));)
            StartParagraph(p);
            RunProps code;
            code.code = true;
            if (!highlight) {
                WriteTextRun(text.substr(line, lineEnd - line), code);
            } else if (!WriteCodeRuns(text, line, lineEnd)) {
                for (size_t at = line; at < lineEnd;) {
                    const uint8_t color = kCodeColorOfClass[codeClasses[at] & 15];
                    const size_t end = CodeRunEnd(text, codeClasses.data(), at, lineEnd);
                    static constexpr const char kTokens[][11] = { "", "CodeToken1", "CodeToken2", "CodeToken3", "CodeToken4",
                                                                  "CodeToken5", "CodeToken6", "CodeToken7", "CodeToken8",
                                                                  "CodeToken9" };
                    code.style = color != 0 ? kTokens[color] : nullptr;
                    WriteTextRun(text.substr(at, end - at), code);
                    at = end;
                }
            }
            EndParagraph();
            if (last) break;
            line = lineEnd + 1;
        }
        Mark(Behind::Code);
    }

    // ---- formulas -------------------------------------------------------------------------------
    // The colour of the paragraph's formulas where they need one (FormulaColor).
    uint32_t MathColor() const {
        if (ctx.cell || ctx.note) return FormulaColor(colors.text);
        if (current.para.heading) return FormulaColor(colors.heading);
        return FormulaColor(ctx.quote || ctx.box ? colors.quoteText : colors.text);
    }
    // `tex` as Office Math (omml.cpp) at the end of `to`; false, and nothing is written, for a formula past
    // the parser's limits, or past the build's kMaxOmmlBytes.
    bool AppendFormula(std::string& to, std::string_view tex, bool display) {
        const size_t before = to.size();
        if (b.ommlBytes >= kMaxOmmlBytes || !AppendOmml(to, tex, display, mathParse, nullptr, MathColor())) return false;
        b.ommlBytes += to.size() - before;
        b.math = true;
        return true;
    }

    // A formula of a sentence: inline in its paragraph; a display formula in one of its own, which cuts the
    // sentence's paragraph in two. One without Office Math shows its TeX.
    void WriteFormula(std::string_view tex, bool display) {
        // The first thing after a list's number stays inline: centred, it would take the number with it.
        if (display && !paragraphText && !paragraphMath && current.para.numId != 0) display = false;
        if (display && !ctx.cell) {
            displayMath.clear();
            if (AppendFormula(displayMath, tex, true)) {
                if (paragraphText || paragraphMath) ContinueSentence();
                RAYOMD_SOURCE(SourceMark(tex);)
                *out += displayMath;
                paragraphText = blank = afterDisplay = true;
                return;
            }
        }
        if (afterDisplay) ContinueSentence();
        RAYOMD_SOURCE(SourceMark(tex);)
        if (AppendFormula(*out, tex, display)) {
            if (!display) paragraphMath = true;
            else paragraphText = true;   // an m:oMathPara is display by itself
            blank = false;
            return;
        }
        // Its TeX, its delimiters kept, as inline code.
        RunProps props;
        props.style = "VerbatimChar";
        props.code = true;
        WriteTextRun(display ? "$$" : "$", props);
        WriteTextRun(tex, props);
        WriteTextRun(display ? "$$" : "$", props);
    }

    // A display formula: a paragraph holding its m:oMathPara, centred; its TeX a paragraph a line
    // in the formula style when it has no Office Math.
    void WriteMathBlock(const Block& block) {
        std::string_view tex = block.text;
        while (!tex.empty() && tex.back() == '\n') tex.remove_suffix(1);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Whole(BlockType::MathBlock, block.text);)
        displayMath.clear();
        current.para = Para();
        if (AppendFormula(displayMath, tex, true)) {
            Para p;
            p.style = TextStyle();
            Contain(p);
            StartParagraph(p);
            RAYOMD_SOURCE(if (wholeSource) SourceMark(wholeBegin, wholeEnd);)
            *out += displayMath;
            paragraphText = true;
            EndParagraph();
            return;
        }
        WriteCodeLines(tex, false, "MathSource");
    }

    // Heading and cell text with formulas (Block::hasMath): plain text, formulas and note marks.
    void WriteMathText(std::string_view text, const RunProps& base) {
        ForEachMathTextSegment(text, [&](std::string_view segment, bool isMath) {
            if (!isMath) {
                WriteTextRun(segment, base);
                return;
            }
            if (segment[0] == kNoteMark) {
                RAYOMD_SOURCE(SourceMark(segment);)
                WriteNoteReference(NoteMarkNumber(segment));
            } else {
                WriteFormula(segment, false);
            }
        });
    }

    // ---- tables ---------------------------------------------------------------------------------
    // Columns as wide as their content wants them (TableColumns); the header row repeats on each page, no
    // row is cut by one; cell alignment by column. The layout is fixed, so w:tblGrid alone gives the
    // widths: a cell that repeated its column's (w:tcW) was a quarter of a table's markup.
    void WriteTable(const Block& block) {
        const size_t columns = block.rows.Columns();
        for (size_t first = 0; first < columns && !Stopped(); first += kMaxTableColumns) {
            WriteTableColumns(block, first, std::min(columns - first, kMaxTableColumns));
        }
    }

    // `columns` columns of a table from column `first` on.
    void WriteTableColumns(const Block& block, size_t first, size_t columns) {
        BreakBeforeTable();
        const int indent = Indent();
        const int width = std::max(static_cast<int>(columns), AvailableWidth(indent));
        const TableColumns::Fitted fitted = TableColumns(block.rows, first, columns).Fit(width);
        const std::vector<int>& ends = fitted.ends;
        StartTable(kTableStyles[fitted.look], width, indent);
        // The style's borders, and its header row.
        Lit(*out, "<w:tblLook w:val=\"0620\" w:firstRow=\"1\" w:lastRow=\"0\" w:firstColumn=\"0\" "
                  "w:lastColumn=\"0\" w:noHBand=\"1\" w:noVBand=\"1\"/></w:tblPr><w:tblGrid>");
        for (size_t k = 0; k < columns; k++) {
            Lit(*out, "<w:gridCol w:w=\"");
            AppendInt(*out, ends[k] - (k == 0 ? 0 : ends[k - 1]));
            Lit(*out, "\"/>");
        }
        Lit(*out, "</w:tblGrid>");
        const Context saved = ctx;
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Table(block);)
        ctx.quote = false;   // cells are no quote's paragraphs
        ctx.shift = 0;
        ctx.listLevel = -1;
        ctx.cell = true;
        // What the other columns and the padding beside a cell take of the text's width.
        std::vector<int> insets(columns);
        for (size_t k = 0; k < columns; k++) {
            insets[k] = layout.textWidth - (ends[k] - (k == 0 ? 0 : ends[k - 1])) + static_cast<int>(40.0 * kTableLooks[fitted.look].padding);
        }
        for (size_t row = 0; row < block.rows.size() && !Stopped(); row++) {
            const bool header = row == 0;
            // LibreOffice takes w:cantSplit from the rows alone, not from their table's style.
            if (header) XmlTail(*out).Lit("<w:tr><w:trPr><w:cantSplit/><w:tblHeader/></w:trPr>");
            else XmlTail(*out).Lit("<w:tr><w:trPr><w:cantSplit/></w:trPr>");
            const TableRows::Row cells = block.rows[row];
            for (size_t c = first; c < first + columns; c++) {
                const int align = block.rows.Align(c);
                RAYOMD_SOURCE(if (b.source != nullptr && c < cells.size()) b.source->Cell(row, c, cells[c], block.hasMath);)
                if (header) {
                    Lit(*out, "<w:tc>");
                    Para p;
                    p.style = kHeaderCellStyles[fitted.look];
                    p.align = align == 0 ? 2 : align == 1 ? 3 : 0;
                    StartParagraph(p);
                } else {
                    StartCell(align, kCellStyles[fitted.look]);
                }
                if (c < cells.size()) {
                    ctx.inset = insets[c - first];
                    if (block.hasMath) WriteMathText(cells[c], RunProps());
                    else WriteInlineText(cells[c], RunProps());
                }
                EndParagraph("</w:p></w:tc>");
            }
            XmlTail(*out).Lit("</w:tr>");
        }
        Lit(*out, "</w:tbl>");
        ctx = saved;
    }

    // A cell below the header row and its paragraph: markup of three kinds, by the column's alignment
    // (TableRows::Align). The header row before it took the bookmarks and the page break that waited.
    void StartCell(int align, const char* style) {
#ifdef RAYOMD_VIEWER
        if (b.source != nullptr) {
            Lit(*out, "<w:tc>");
            Para p;
            p.style = style;
            p.align = align == 0 ? 2 : align == 1 ? 3 : 0;
            StartParagraph(p);
            return;
        }
#endif
        XmlTail w(*out);
        w.Lit("<w:tc><w:p><w:pPr><w:pStyle w:val=\"");
        w.Bytes(style, std::strlen(style));
        w.Lit("\"/>");
        if (align == 0) w.Lit("<w:jc w:val=\"center\"/>");
        else if (align == 1) w.Lit("<w:jc w:val=\"right\"/>");
        w.Lit("</w:pPr>");
        BeginText();
    }

    // ---- table of contents ----------------------------------------------------------------------
    void WriteContents() {
        if (contentsWritten || parse.contentsPage || parse.contents.empty()) return;
        contentsWritten = true;
        RAYOMD_SOURCE(step.own = true;)
        WriteContentsField();
    }

    // Word's table of contents: a TOC field whose result already lists the entries, each a link to
    // its heading's bookmark, marked dirty so that Word offers to update it and adds the page
    // numbers; readers that do not update fields show the entries as they are. Its levels are the
    // headings' from the table's top (b.contentsTop), styled "toc N".
    void WriteContentsField() {
        const std::vector<ContentsEntry>& entries = parse.contents;
        // The table's top: the level of the headings it lists first.
        for (const ContentsEntry& entry : entries) {
            const auto found = headingIndex.find(entry.heading);
            if (found == headingIndex.end()) continue;
            b.contentsTop = std::max(1, found->second.level - entry.level + 1);
            break;
        }
        b.tableOfContents = true;
        const int top = b.contentsTop;
        const int depth = std::clamp(options.tocDepth, 1, 6);
        Lit(*out, "<w:sdt><w:sdtPr><w:docPartObj><w:docPartGallery w:val=\"Table of Contents\"/><w:docPartUnique/>"
                  "</w:docPartObj></w:sdtPr><w:sdtContent>");
        Para heading;
        heading.style = "TOCHeading";
        heading.heading = true;
        heading.before = HeadingBefore(1);
        heading.after = 160;
        StartParagraph(heading);
        WriteTextRun("Contents", RunProps());
        EndParagraph();
        int previous = 0;
        for (size_t index = 0; index < entries.size(); index++) {
            const ContentsEntry& entry = entries[index];
            const int level = std::max(1, std::min(entry.level, previous + 1));
            previous = level;
            static constexpr const char kStyles[][5] = { "TOC1", "TOC2", "TOC3", "TOC4", "TOC5", "TOC6", "TOC7", "TOC8", "TOC9" };
            Para p;
            p.style = kStyles[std::min(top + level - 1, 9) - 1];
            p.after = 60;
            StartParagraph(p);
            if (index == 0) {
                Lit(*out, "<w:r><w:fldChar w:fldCharType=\"begin\" w:dirty=\"true\"/></w:r><w:r><w:instrText "
                          "xml:space=\"preserve\"> TOC \\o \"");
                AppendInt(*out, top);
                *out += '-';
                AppendInt(*out, std::min(top + depth - 1, 9));
                Lit(*out, "\" \\h \\z \\u </w:instrText></w:r><w:r><w:fldChar w:fldCharType=\"separate\"/></w:r>");
            }
            const uint32_t target = HeadingTarget(entry.heading);
            if (target != kNone) {
                Lit(*out, "<w:hyperlink w:anchor=\"");
                *out += targets[target];
                Lit(*out, "\" w:history=\"1\">");
            }
            WriteTextRun(entry.text.empty() ? std::string_view("Untitled") : std::string_view(entry.text), RunProps());
            if (target != kNone) Lit(*out, "</w:hyperlink>");
            if (index + 1 == entries.size()) Lit(*out, "<w:r><w:fldChar w:fldCharType=\"end\"/></w:r>");
            EndParagraph();
        }
        Lit(*out, "</w:sdtContent></w:sdt>");
    }

    // ---- pictures -------------------------------------------------------------------------------
    uint32_t ShowImage(const ImageSource& source) {
        return Stopped() ? kNone : b.pictures.Show(source, RayoMd::File::ParentOf(b.files[file].path));
    }

    // An image block: its pictures side by side, one of a row that cannot be shown as its alt text
    // among them; with none to show, the PDF's fallback paragraph. Each counts in failedImages.
    void WriteImage(const Block& block) {
        RAYOMD_SOURCE(step.own = true;)
        const ImageSource& image = *block.image;
        struct Shown {
            const ImageSource* source;
            const std::string* alt;
            uint32_t media;
        };
        std::vector<Shown> items;
        items.push_back({ &image, &block.text, ShowImage(image) });
        for (const ImageSource& item : image.row) {
            if (Stopped()) return;
            items.push_back({ &item, &item.alt, ShowImage(item) });
        }
        size_t shown = 0;
        for (const Shown& item : items) {
            if (item.media != kNone) shown++;
        }
        if (shown == 0) {
            WriteImageFallback(block);
            return;
        }
        Para p;
        p.style = "Figure";
        p.before = 100;
        p.after = 200;
        // A picture alone is centred, a row of them begins at the left, as in the PDF.
        p.align = block.align == 0 && !image.row.empty() ? 1 : block.align == 2 ? 0 : block.align;
        Contain(p);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Whole(BlockType::Image, block.text);)
        StartParagraph(p);
        const double maxW = PictureRoom();
        bool firstItem = true;
        for (const Shown& item : items) {
            if (!firstItem) WriteTextRun(" ", RunProps());
            firstItem = false;
            const bool linked = !item.source->link.empty() && OpenLink(item.source->link);
            if (item.media == kNone) WriteTextRun(ImageFallbackText(*item.source, *item.alt), RunProps());
            else {
                RAYOMD_SOURCE(if (wholeSource) SourceMark(wholeBegin, wholeEnd);)
                WriteDrawing(item.media, *item.source, *item.alt, maxW);
                blank = false;
            }
            if (linked) Lit(*out, "</w:hyperlink>");
        }
        EndParagraph();
    }

    // An inline picture at the PDF's size: 96 pixels to the inch (an SVG's own size), an <img>'s
    // width and height (PlacePicture), then fitted to the text width and the page's height.
    void WriteDrawing(uint32_t index, const ImageSource& source, const std::string& alt, double maxW) {
        double w = 0, h = 0;
        FitPicture(b.pictures.all[index], source, maxW, layout.fitHeight, w, h);
        const long long cx = std::max(1LL, RayoMd::ExactMath::LlRound(w * kEmuPerPoint));
        const long long cy = std::max(1LL, RayoMd::ExactMath::LlRound(h * kEmuPerPoint));
        AppendPicture(*out, *rels, index, cx, cy, alt);
    }

    // An inline picture of media `index`, `cx` by `cy` EMUs, into `o`, the part whose relationships
    // are `r`; the PNG of an SVG names the SVG in its blip's extension, which Office draws instead.
    void AppendPicture(std::string& o, Relationships& r, uint32_t index, long long cx, long long cy, std::string_view alt) {
        const Picture& picture = b.pictures.all[index];
        const uint32_t relationship = MediaRelationship(r, index);
        const uint32_t vector = picture.svg != kNone ? MediaRelationship(r, picture.svg) : 0;
        const uint32_t id = ++drawings;
        Lit(o, "<w:r><w:drawing><wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\"><wp:extent cx=\"");
        AppendInt(o, cx);
        Lit(o, "\" cy=\"");
        AppendInt(o, cy);
        Lit(o, "\"/><wp:effectExtent l=\"0\" t=\"0\" r=\"0\" b=\"0\"/><wp:docPr id=\"");
        AppendUnsigned(o, id);
        Lit(o, "\" name=\"Picture ");
        AppendUnsigned(o, id);
        Lit(o, "\" descr=\"");
        AppendXmlText(o, alt, true);
        Lit(o, "\"/><wp:cNvGraphicFramePr><a:graphicFrameLocks noChangeAspect=\"1\"/></wp:cNvGraphicFramePr>"
               "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\"><pic:pic>"
               "<pic:nvPicPr><pic:cNvPr id=\"0\" name=\"");
        AppendMediaName(o, index, picture.extension);
        Lit(o, "\" descr=\"");
        AppendXmlText(o, alt, true);
        Lit(o, "\"/><pic:cNvPicPr/></pic:nvPicPr><pic:blipFill>");
        AppendBlip(o, relationship, vector);
        Lit(o, "<a:stretch><a:fillRect/></a:stretch></pic:blipFill><pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/>"
               "<a:ext cx=\"");
        AppendInt(o, cx);
        Lit(o, "\" cy=\"");
        AppendInt(o, cy);
        Lit(o, "\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr></pic:pic></a:graphicData>"
               "</a:graphic></wp:inline></w:drawing></w:r>");
    }

    // What the PDF shows for an image it cannot: its alt text, else its source, as a paragraph;
    // a row's items joined by " · ", linked ones as links.
    void WriteImageFallback(const Block& block) {
        const ImageSource& image = *block.image;
        Para p;
        p.style = TextStyle();
        p.align = block.align;
        Contain(p);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Whole(BlockType::Image, block.text);)
        StartParagraph(p);
        RAYOMD_SOURCE(if (wholeSource) SourceMark(wholeBegin, wholeEnd);)
        if (image.row.empty() && image.link.empty()) {
            std::string fallback = block.text.empty() ? image.src : block.text;
            if (fallback.empty()) fallback = "image";
            WriteInlineText(fallback, RunProps());
        } else {
            const auto item = [&](const ImageSource& source, const std::string& alt, bool first) {
                if (!first) WriteTextRun(" \xC2\xB7 ", RunProps());
                const bool linked = !source.link.empty() && OpenLink(source.link);
                RunProps props;
                if (linked) props.style = "Hyperlink";
                WriteTextRun(ImageFallbackText(source, alt), props);
                if (linked) Lit(*out, "</w:hyperlink>");
            };
            item(image, block.text, true);
            for (const ImageSource& source : image.row) item(source, source.alt, false);
        }
        EndParagraph();
    }

    uint32_t MediaRelationship(Relationships& r, uint32_t index) {
        return r.Media(index, "media/", b.pictures.all[index].extension);
    }

    // ---- inline text ----------------------------------------------------------------------------
    // Paragraph text: inline Markdown, its line feeds line breaks, each line parsed on its own as
    // the PDF's renderers parse it.
    void WriteInlineText(std::string_view text, const RunProps& base) {
        size_t start = 0;
        for (;;) {
            const size_t end = text.find('\n', start);
            WriteRuns(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start), base);
            if (end == std::string_view::npos) return;
            LineBreak(text.substr(end, 1), true);
            start = end + 1;
        }
    }

    // A line break; none after a display formula, whose line has ended. It stands for `from` of the text, a
    // line feed or an element.
    void LineBreak([[maybe_unused]] std::string_view from, [[maybe_unused]] bool lineFeed) {
        if (afterDisplay) return;
#ifdef RAYOMD_VIEWER
        if (b.source != nullptr && lineFeed) {
            const bool wrote = paragraphText;
            WriteTextRun(from, RunProps());
            paragraphText = wrote;
            return;
        }
        if (b.source != nullptr) SourceMark(from);
#endif
        Lit(*out, "<w:r><w:br/></w:r>");
        blank = true;
    }

    // As the EPUB's: a link's runs in one w:hyperlink, its target compared and asked for once a
    // link; a note reference closes the link around it. Runs of one format that follow each other
    // in the text are one w:r: the parser splits text at syntax that turned out to be literal, at a
    // character reference or a link that is dropped.
    void WriteRuns(std::string_view text, const RunProps& base) {
        if (text.empty()) return;
#ifdef RAYOMD_VIEWER
        if (b.source != nullptr) b.source->Parse(text, runs);
        else
#endif
        {
            if (PlainInline(text)) {   // most cells and list items
                if (!Stopped()) WriteTextRun(text, base);
                return;
            }
            ParseInlineRuns(text, runs);
        }
        std::string_view open;
        size_t openBegin = 0, openEnd = 0;
        bool asked = false, linked = false, refused = false;
        for (size_t k = 0; k < runs.runs.size(); k++) {
            if (Stopped()) break;
            InlineRun& run = runs.runs[k];  // read here only: it takes the runs that go on in its format
            if (run.math == InlineMath::None && !run.lineBreak) {
                while (k + 1 < runs.runs.size() && SameFormat(run, runs.runs[k + 1])) run.end = runs.runs[++k].end;
            }
            const std::string_view url = runs.Url(run);
            if (run.math == InlineMath::Picture) {
                if (linked) Lit(*out, "</w:hyperlink>");
                linked = asked = false;
                WritePicture(runs.Text(run), PictureTarget(url), base);
                continue;
            }
            const bool note = run.math == InlineMath::Note;
            const bool same = asked && run.urlBegin == openBegin && run.urlEnd == openEnd;
            if (linked && (note || (!same && url != open))) {
                Lit(*out, "</w:hyperlink>");
                linked = false;
            }
            if (!note && !url.empty() && !same) {
                if (!linked && (!asked || url != open || !refused)) {
                    linked = OpenLink(url);
                    refused = !linked;
                }
                open = url;
                openBegin = run.urlBegin;
                openEnd = run.urlEnd;
                asked = true;
            } else if (!note && same && !linked && !refused) {
                linked = OpenLink(url);   // the link a footnote reference closed
            }
            WriteRun(run, base, linked);
        }
        if (linked) Lit(*out, "</w:hyperlink>");
    }

    // An image among text, in the link around it; one that cannot be shown is its alt text and counts in failedImages.
    void WritePicture(std::string_view alt, const PictureTarget& target, const RunProps& base) {
        RAYOMD_SOURCE(step.own = true;)
        ImageSource image;
        image.src = target.source;
        Html::SetImageSize(image, target.width, target.height);
        bool words = !alt.empty();
        RAYOMD_SOURCE(words = words && alt[0] != kNoWords;)
        const std::string name(words ? alt : std::string_view());
        const uint32_t picture = ShowImage(image);
        if (Stopped()) return;
        if (picture != kNone && afterDisplay) ContinueSentence();
        const bool linked = !target.link.empty() && OpenLink(target.link);
        if (picture == kNone) {
            RunProps props = base;
            if (linked) props.style = "Hyperlink";
            RAYOMD_SOURCE(if (!words) SourceMark(alt);)
            WriteTextRun(words ? alt : ImageFallbackText(image, name), props);   // the parse's text, which a viewer finds
        } else {
            RAYOMD_SOURCE(SourceMark(alt);)
            WriteDrawing(picture, image, name, PictureRoom());
            blank = false;
            paragraphText = true;
        }
        if (linked) Lit(*out, "</w:hyperlink>");
    }
    // The points a picture in the current paragraph may be wide.
    double PictureRoom() const {
        return std::max(ctx.cell ? 6.0 : 36.0, std::min(layout.fitWidth, (layout.textWidth - ctx.inset - Indent()) / 20.0));
    }

    // `next` continues `run`'s text in its format and link.
    static bool SameFormat(const InlineRun& run, const InlineRun& next) {
        return next.Format() == run.Format() && next.begin == run.end && next.math == InlineMath::None && !next.lineBreak &&
            ((next.urlBegin == run.urlBegin && next.urlEnd == run.urlEnd) ||
             (next.urlBegin == next.urlEnd && run.urlBegin == run.urlEnd));
    }

    void WriteRun(const InlineRun& run, const RunProps& base, bool linked) {
        const std::string_view text = runs.Text(run);
        switch (run.math) {
        case InlineMath::Note: {
            RAYOMD_SOURCE(step.own = true;)
            if (const Footnotes* fileNotes = b.files[file].notes) {
                const auto found = fileNotes->numbers.find(NormalizeReferenceLabel(text));
                if (found != fileNotes->numbers.end() && found->second > 0) {
                    if (afterDisplay) ContinueSentence();
                    RAYOMD_SOURCE(SourceMark(text);)
                    WriteNoteReference(static_cast<size_t>(found->second));
                    return;
                }
            }
            RunProps props = base;
            if (linked) props.style = "Hyperlink";
            WriteTextRun("[^", props);
            WriteTextRun(text, props);
            WriteTextRun("]", props);
            return;
        }
        case InlineMath::Inline:
        case InlineMath::Display:
            WriteFormula(text, run.math == InlineMath::Display);
            return;
        default:
            break;
        }
        if (run.lineBreak) {
            LineBreak(text, false);
            return;
        }
        if (text.empty()) return;
        RunProps props = base;
        props.bold = props.bold || run.bold;
        props.italic = props.italic || run.italic;
        props.strike = run.strike;
        props.underline = (run.decor & kDecorUnderline) != 0;
        props.mark = (run.decor & kDecorMark) != 0;
        props.script = run.math == InlineMath::Sup ? 1 : run.math == InlineMath::Sub ? 2 : 0;
        props.code = run.code;
        // Code or a link in an alert's title is as bold as the rest.
        if (base.style != nullptr && (linked || run.code)) props.bold = true;
        if (linked) {
            props.style = "Hyperlink";
            props.mono = run.code;
        } else if (run.code) {
            props.style = "VerbatimChar";
        }
        WriteTextRun(text, props);
    }

    // One w:r of `text` in `props`: a code's tabs as w:tab, other text as FlowingText has it.
    void WriteTextRun(std::string_view text, const RunProps& props) {
        [[maybe_unused]] const bool blankBefore = blank;
        std::string_view shown = text;
        if (props.code) blank = false;
        else shown = FlowingText(text, blank, flowing);
        if (shown.empty()) return;
        if (afterDisplay) {
            const bool blankAfter = blank;
            ContinueSentence();
            blank = blankAfter;
        }
        paragraphText = true;
        XmlTail w(*out);
        w.Lit("<w:r>");
        const bool any = props.style != nullptr || props.bold || props.italic || props.strike || props.underline ||
            props.mark || props.mono || props.script != 0;
        if (any) {
            w.Lit("<w:rPr>");
            if (props.style != nullptr) {
                w.Lit("<w:rStyle w:val=\"");
                w.Bytes(props.style, std::strlen(props.style));
                w.Lit("\"/>");
            }
            if (props.mono) w.Lit("<w:rFonts w:ascii=\"Courier New\" w:hAnsi=\"Courier New\" w:cs=\"Courier New\"/>");
            if (props.bold) w.Lit("<w:b/><w:bCs/>");
            if (props.italic) w.Lit("<w:i/><w:iCs/>");
            if (props.strike) w.Lit("<w:strike/>");
            if (props.mono) w.Lit("<w:noProof/>");
            if (props.underline) w.Lit("<w:u w:val=\"single\"/>");
            if (props.mark || props.mono) {
                w.Lit("<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"");
                w.Hex(props.mark ? colors.mark : colors.codeFill);
                w.Lit("\"/>");
            }
            if (props.script == 1) w.Lit("<w:vertAlign w:val=\"superscript\"/>");
            else if (props.script != 0) w.Lit("<w:vertAlign w:val=\"subscript\"/>");
            w.Lit("</w:rPr>");
        }
#ifdef RAYOMD_VIEWER
        if (b.source != nullptr) {
            blank = blankBefore;
            SourceRunText(w, text, props.code);
            w.Lit("</w:r>");
            return;
        }
#endif
        if (!props.code && shown.data() != flowing.data()) WritePiece(w, shown);   // without a break
        else WritePieces(w, shown);
        w.Lit("</w:r>");
    }

    // A run's text: the pieces between tabs and line breaks, each a w:t. A piece is written as if it
    // were all that is left, which most are, and again where its tag depends on where it ends.
    static RAYOMD_HOT_INLINE void WritePieces(XmlTail& w, std::string_view text) {
        while (!text.empty()) {
            const size_t start = w.Size();
            const bool preserve = text.front() == ' ' || text.back() == ' ';
            if (preserve) w.Lit("<w:t xml:space=\"preserve\">");
            else w.Lit("<w:t>");
            const size_t taken = w.TextToBreak(text);
            if (taken == text.size()) {
                w.Lit("</w:t>");
                return;
            }
            const std::string_view piece = text.substr(0, taken);
            const bool spaces = taken != 0 && (piece.front() == ' ' || piece.back() == ' ');
            if (taken == 0 || spaces != preserve) w.Cut(start);
            if (taken != 0 && spaces != preserve) WritePiece(w, piece);
            else if (taken != 0) w.Lit("</w:t>");
            if (text[taken] == '\t') w.Lit("<w:tab/>");
            else if (text[taken] == '\n') w.Lit("<w:br/>");
            text.remove_prefix(taken + 1);
        }
    }
    static RAYOMD_HOT_INLINE void WritePiece(XmlTail& w, std::string_view piece) {
        if (piece.front() == ' ' || piece.back() == ' ') w.Lit("<w:t xml:space=\"preserve\">");
        else w.Lit("<w:t>");
        w.Text(piece);
        w.Lit("</w:t>");
    }

    // ---- notes ----------------------------------------------------------------------------------
    // A reference to note `number` of the file. The first in the text is Word's note reference,
    // which numbers the note itself; a later one, and one in a note, the note's number raised,
    // linking to it. A note that no reference in the text holds is appended to the note that first
    // refers to it, numbered after all those Word numbers.
    void WriteNoteReference(size_t number) {
        const SourceFile& f = b.files[file];
        if (number == 0 || number > f.noteTargets.size()) return;
        paragraphText = true;
        blank = false;
        const size_t index = number - 1;
        const char* style = NoteReferenceStyle(b.footnotes);
        if (!ctx.note && labels[index] == 0 && index < f.notes->referenced) {
            labels[index] = ++b.noteCount;
            wordIds[index] = b.noteCount;
            written[index] = 1;
            queue.push_back(number);
            const uint32_t id = BookmarkStart(f.referenceTargets[index]);
            {
                XmlTail w(*out);
                w.Lit("<w:r><w:rPr><w:rStyle w:val=\"");
                w.Bytes(style, std::strlen(style));
                if (b.footnotes) w.Lit("\"/></w:rPr><w:footnoteReference w:id=\"");
                else w.Lit("\"/></w:rPr><w:endnoteReference w:id=\"");
                w.Unsigned(wordIds[index]);
                w.Lit("\"/></w:r>");
            }
            BookmarkEnd(id);
            return;
        }
        if (labels[index] == 0) {
            labels[index] = referencedNotes + ++appendedLabels;
            if (written[index] == 0) {
                written[index] = 1;
                appended.push_back(number);
            }
        }
        {
            XmlTail w(*out);
            w.Lit("<w:hyperlink w:anchor=\"");
            w.Bytes(targets[f.noteTargets[index]]);
            w.Lit("\">");
        }
        RunProps props;
        props.style = style;
        char label[20];
        WriteTextRun(Decimal(label, labels[index]), props);
        Lit(*out, "</w:hyperlink>");
    }

    // The Word notes of the file, in the order their references were written, each with the notes
    // only it refers to after its own blocks.
    void WriteQueuedNotes() {
        if (queue.empty()) return;
        out = &b.notes;
        rels = &b.noteRelationships;
        markedEnd = SIZE_MAX;
        ctx = Context();
        ctx.note = true;
        const SourceFile& f = b.files[file];
        const std::string_view element = b.footnotes ? std::string_view("footnote") : std::string_view("endnote");
        const char* const referenceStyle = NoteReferenceStyle(b.footnotes);
        for (size_t at = 0; at < queue.size() && !Stopped(); at++) {
            const size_t number = queue[at];
            const Block& note = f.notes->notes[number - 1];
            RAYOMD_SOURCE(EnterSource(nullptr, nullptr, number);)
            {
                XmlTail w(*out);
                w.Lit("<w:");
                w.Bytes(element);
                w.Lit(" w:id=\"");
                w.Unsigned(wordIds[number - 1]);
                w.Lit("\">");
            }
            Para p;
            p.style = NoteTextStyle(b.footnotes);
            RAYOMD_SOURCE(if (b.source != nullptr) b.source->Text(NoteBody(note, number));)
            StartParagraph(p);
            const uint32_t id = BookmarkStart(f.noteTargets[number - 1]);
            {
                XmlTail w(*out);
                w.Lit("<w:r><w:rPr><w:rStyle w:val=\"");
                w.Bytes(referenceStyle, std::strlen(referenceStyle));
                if (b.footnotes) w.Lit("\"/></w:rPr><w:footnoteRef/></w:r>");
                else w.Lit("\"/></w:rPr><w:endnoteRef/></w:r>");
            }
            BookmarkEnd(id);
            blank = false;
            WriteTextRun(" ", RunProps());
            WriteInlineText(NoteBody(note, number), RunProps());
            EndParagraph();
            WriteNoteBlocks(note);
            WriteAppended();
            EndWithParagraph();
            XmlTail w(*out);
            w.Lit("</w:");
            w.Bytes(element);
            w.Byte('>');
        }
        RAYOMD_SOURCE(LeaveSource();)
        queue.clear();
        out = &b.body;
        markedEnd = SIZE_MAX;
        rels = &b.bodyRelationships;
    }

    // Note `number` as paragraphs where it stands: its number, raised, its text and blocks.
    void WriteNoteParagraphs(size_t number) {
        const SourceFile& f = b.files[file];
        const size_t index = number - 1;
        written[index] = 1;
        if (labels[index] == 0) labels[index] = referencedNotes + ++appendedLabels;
        Para p;
        p.style = NoteTextStyle(b.footnotes);
        RAYOMD_SOURCE(EnterSource(nullptr, nullptr, number);)
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Text(NoteBody(f.notes->notes[index], number));)
        StartParagraph(p);
        const uint32_t id = BookmarkStart(f.noteTargets[index]);
        RunProps props;
        props.style = NoteReferenceStyle(b.footnotes);
        char label[20];
        WriteTextRun(Decimal(label, labels[index]), props);
        BookmarkEnd(id);
        WriteTextRun(" ", RunProps());
        WriteInlineText(NoteBody(f.notes->notes[index], number), RunProps());
        EndParagraph();
        WriteNoteBlocks(f.notes->notes[index]);
    }

    // What a note holds after its first paragraph, set in as in the PDF.
    void WriteNoteBlocks(const Block& note) {
        ctx.shift = kNoteIndent;
        WriteBlocks(note.children);
        ctx.shift = 0;
    }

    // The notes that only the note written refers to, and those that only they do, in the order of
    // their references: a loop, as a document may have a chain of 100,000.
    void WriteAppended() {
        for (size_t at = 0; at < appended.size() && !Stopped(); at++) WriteNoteParagraphs(appended[at]);
        appended.clear();
    }

    // ---- links ----------------------------------------------------------------------------------
    // Writes "<w:hyperlink ...>" and returns true, or nothing when `url` leads nowhere the document has or
    // Word opens. A relative one leads to the file beside the DOCX, as the Markdown's does.
    bool OpenLink(std::string_view url) {
        if (url.empty()) return false;
        uint32_t target = kNone;
        if (url[0] == '#') {
            target = FragmentTargetOf(file, url.substr(1));
        } else if (parse.book != nullptr) {
            const size_t hash = url.find('#');
            const size_t other = BookFileOfLink(parse.book->chapters, parse.bookPaths, b.files[file].bookIndex, url.substr(0, hash));
            if (other != std::string::npos && other < parse.sourceOfBookFile.size() && parse.sourceOfBookFile[other] != kNone) {
                const size_t index = parse.sourceOfBookFile[other];
                target = hash == std::string_view::npos ? b.files[index].top : FragmentTargetOf(index, url.substr(hash + 1));
                if (target == kNone) target = b.files[index].top;
            }
        }
        RAYOMD_SOURCE(if (url[0] == '#') NoteLink(url, target, 0);)
        if (target != kNone) {
            if (afterDisplay) ContinueSentence();
            XmlTail w(*out);
            w.Lit("<w:hyperlink w:anchor=\"");
            w.Bytes(targets[target]);
            w.Lit("\">");
            return true;
        }
        if (url[0] == '#') return false;
        std::string beside;
        if (!HasScheme(url)) url = beside = FileLink(folder, url);
        if (url.empty() || !UsableAuthority(url)) return false;
        // What counts is the target as written, up to three bytes a byte.
        if (url.size() > kMaxLinkBytes || (url.size() > kMaxLinkBytes / 3 && ExternalUrlSize(url) > kMaxLinkBytes)) return false;
        if (afterDisplay) ContinueSentence();
        const uint32_t id = rels->Link(url);
        RAYOMD_SOURCE(NoteLink(url, kNone, id);)
        XmlTail w(*out);
        w.Lit("<w:hyperlink r:id=\"rId");
        w.Unsigned(id);
        w.Lit("\" w:history=\"1\">");
        return true;
    }

    // A fragment's bookmark in file `index`; a note's first reference not written (yet) goes to
    // the note, which every build writes.
    uint32_t FragmentTargetOf(size_t index, std::string_view fragment) {
        const uint32_t target =
            FragmentTarget(b.files[index], &parse.contents, fragment, [this](const char* text) { return HeadingTarget(text); }, kNone);
        if (target == kNone || noteOfReference[target] == kNone || placed[target]) return target;
        return noteOfReference[target];
    }
};

Builder::Builder(const PdfOptions& options, const Colors& colors, const Layout& layout, const ExportParse& parse, bool keepWhole)
    : pictures(options), footnotes(options.footnotes == FootnotePlacement::Page), whole(keepWhole), impl(new Impl(*this, options, colors, layout, parse)) {
    files.reserve(parse.files.size());
    for (const ParsedFile& file : parse.files) {
        files.emplace_back(file);
        impl->Index(files.size() - 1);
    }
    for (const BookPart& part : parse.parts) impl->IndexPart(*part.title);
}

Builder::~Builder() = default;

void Builder::Write(size_t file) {
    if (cancelled || tooLarge) return;
    impl->Write(file);
}

void Builder::WriteTitlePage(std::string_view title) {
    impl->out = &body;
    Para p;
    p.style = "Title";
    impl->StartParagraph(p);
    impl->WriteTextRun(title, RunProps());
    impl->EndParagraph();
}

void Builder::WritePart(const std::string& title) {
    impl->out = &body;
    impl->ctx = Impl::Context();   // the notes of the file before it are written
    if (impl->anyContent) impl->pendingBreak = true;
    Para p;
    p.style = "PartTitle";
    impl->StartParagraph(p);
    const uint32_t id = impl->BookmarkStart(impl->HeadingTarget(title.data()));
    impl->WriteTextRun(title, RunProps());
    impl->BookmarkEnd(id);
    impl->EndParagraph();
}

void Builder::WriteContentsPage() {
    if (impl->parse.contents.empty()) return;
    impl->out = &body;
    if (impl->anyContent) impl->pendingBreak = true;
    impl->WriteContentsField();
}

void Builder::MarkEnd() {
    std::string mark = "<w:bookmarkStart w:id=\"";
    AppendUnsigned(mark, impl->bookmarks);
    Lit(mark, "\" w:name=\"_end\"/><w:bookmarkEnd w:id=\"");
    AppendUnsigned(mark, impl->bookmarks++);
    Lit(mark, "\"/>");
    // At the end of the text, also with endnotes after it: LibreOffice finds no page of a bookmark in one.
    body += mark;
}

void Builder::WritePicture(std::string& out, Relationships& rels, uint32_t picture, double width, double height) {
    const long long cx = std::max(1LL, RayoMd::ExactMath::LlRound(width * kEmuPerPoint));
    const long long cy = std::max(1LL, RayoMd::ExactMath::LlRound(height * kEmuPerPoint));
    impl->AppendPicture(out, rels, picture, cx, cy, std::string_view());
}

} // namespace TinyPdf::Internal::Docx
