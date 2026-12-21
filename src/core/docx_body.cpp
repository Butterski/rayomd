// SPDX-License-Identifier: Apache-2.0

#include "docx_body.h"

#include "access_policy.h"
#include "anchors.h"
#include "book.h"
#include "embeds.h"
#include "export_options.h"
#include "form_raster.h"
#include "highlight.h"
#include "image_info.h"
#include "image_source.h"
#include "inline_markdown.h"
#include "math_parser.h"
#include "mermaid.h"
#include "omml.h"
#include "svg.h"
#include "xml_check.h"
#include "../common/exact_math.h"
#include "../common/file_io.h"
#include "../common/path.h"

#include <algorithm>
#include <cstring>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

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

constexpr size_t kMaxAllImageBytes = size_t(256) << 20;
constexpr size_t kReserveFromBytes = size_t(256) << 10;   // Write: the body's room taken once
// Word refuses hyperlink targets much longer than a browser's 2,083 characters: longer ones keep
// their text without a link.
constexpr size_t kMaxLinkBytes = 2048;
constexpr int kQuoteIndent = 280;   // twips a quote moves its text right (the PDF's 14 points)
constexpr int kListStep = 360;      // twips a list level moves right (18 points)
constexpr double kEmuPerPoint = 12700.0;
// What a build's formulas may take as Office Math; past it they show their TeX.
constexpr size_t kMaxOmmlBytes = size_t(64) << 20;
// A build's diagrams as SVG, as the EPUB's; past it they are code.
constexpr size_t kMaxDiagramBytes = size_t(64) << 20;
// The PNG beside an SVG picture: two pixels a point.
constexpr double kPixelsPerPoint = 2.0;
// The extension of a blip that names its SVG (MS-ODRAWXML, CT_SVGBlip).
constexpr char kSvgBlip[] = "<a:extLst><a:ext uri=\"{96DAC541-7B7A-43D3-8B79-37D633B846F1}\"><asvg:svgBlip "
                            "xmlns:asvg=\"http://schemas.microsoft.com/office/drawing/2016/SVG/main\" r:embed=\"rId";

// The left edge of the text of a list item of level `level`, its marker `kListStep` before it.
int ListTextIndent(int level) {
    return kListStep * (level + 2);
}

// `value` in decimal (XmlTail::Int: a multiply a digit below 2^32, one write).
void AppendInt(std::string& out, long long value) {
    XmlTail w(out);
    w.Int(value);
}

// `value` in decimal, written into the end of `buffer`: a note's label or number without a string.
std::string_view Decimal(char (&buffer)[20], uint64_t value) {
    char* at = buffer + sizeof(buffer);
    do {
        *--at = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    return std::string_view(at, static_cast<size_t>(buffer + sizeof(buffer) - at));
}

// The first tab, LF or CR of `text` from `from` on, else its size: 16 bytes a step with SSE2, where
// the byte loop took 5 instructions a byte of a run's text.
size_t RunBreak(std::string_view text, size_t from) {
    const char* const p = text.data();
    const size_t size = text.size();
#if defined(__SSE2__)
    const __m128i tab = _mm_set1_epi8('\t'), lf = _mm_set1_epi8('\n'), cr = _mm_set1_epi8('\r');
    for (; from + 16 <= size; from += 16) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + from));
        const __m128i hits = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, tab), _mm_cmpeq_epi8(v, lf)), _mm_cmpeq_epi8(v, cr));
        const unsigned mask = static_cast<unsigned>(_mm_movemask_epi8(hits));
        if (mask != 0) return from + static_cast<size_t>(__builtin_ctz(mask));
    }
#endif
    while (from < size && p[from] != '\t' && p[from] != '\n' && p[from] != '\r') from++;
    return from;
}

// A code block's text as it is written: without a byte order mark, a CR before a LF (a copy into
// `scratch`, only of code that has one) and the last line's LF.
std::string_view CodeText(const Block& block, std::string& scratch) {
    std::string_view text(block.text);
    if (text.size() >= 3 && std::memcmp(text.data(), "\xEF\xBB\xBF", 3) == 0) text.remove_prefix(3);
    size_t crlf = text.find("\r\n");
    if (crlf != std::string_view::npos) {
        scratch.clear();
        size_t from = 0;
        do {
            scratch.append(text.data() + from, crlf - from);
            from = crlf + 1;
            crlf = text.find("\r\n", from);
        } while (crlf != std::string_view::npos);
        scratch.append(text.data() + from, text.size() - from);
        text = scratch;
    }
    if (!text.empty() && text.back() == '\n') text.remove_suffix(1);
    return text;
}

// The style of a note's text and its number, by where the notes are.
const char* NoteTextStyle(bool footnotes) {
    return footnotes ? "FootnoteText" : "EndnoteText";
}
const char* NoteReferenceStyle(bool footnotes) {
    return footnotes ? "FootnoteReference" : "EndnoteReference";
}

// "[N.](#^rN)", in front of note N's first paragraph (footnotes.cpp), which Word's own note number
// stands for: what follows it, a space less.
std::string_view NoteBody(const Block& note, size_t number) {
    char buffer[20];
    const std::string_view digits = Decimal(buffer, number);
    const size_t prefix = digits.size() * 2 + 8;   // "[" N ".](#^r" N ")"
    std::string_view text = note.text;
    if (text.size() < prefix || text[0] != '[' || text.compare(1, digits.size(), digits) != 0 ||
        text.compare(1 + digits.size(), 6, ".](#^r") != 0 || text.compare(7 + digits.size(), digits.size(), digits) != 0 ||
        text[prefix - 1] != ')') {
        return text;
    }
    text.remove_prefix(prefix);
    if (!text.empty() && text[0] == ' ') text.remove_prefix(1);
    return text;
}

// The paragraph properties of one paragraph, written in the schema's order.
struct Para {
    const char* style = nullptr;
    bool keepNext = false;
    uint32_t numId = 0;          // a list item's numbering instance, 0 for none
    int level = 0;               // and its level
    bool bar = false;            // a quote's bar at the left
    uint32_t barColor = 0;
    bool fill = false;           // a shading
    uint32_t fillColor = 0;
    bool box = false;            // a box around (code), not the bar
    int indent = -1;             // the left indent in twips, -1 for the style's
    int hanging = 0;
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
    uint8_t script = 0;          // 1 superscript, 2 subscript
    uint32_t color = kNone;
};

} // namespace

Layout MakeLayout(const PdfOptions& options) {
    const PdfPageSize page = ResolvePageSize(options.pageSize);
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

class Builder::Impl {
public:
    Impl(Builder& owner, const PdfOptions& buildOptions, const Colors& buildColors, const Layout& buildLayout)
        : b(owner), options(buildOptions), colors(buildColors), layout(buildLayout), policy(buildOptions) {}

    Builder& b;
    const PdfOptions& options;
    const Colors& colors;
    const Layout& layout;
    LocalImagePolicy policy;
    UrlFetchBudget urlBudget;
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

    // The container the blocks being written are in.
    struct Context {
        int quotes = 0;               // quotes around, drawn as paragraphs with a bar
        int quoteIndent = 0;          // twips they move the text
        uint32_t bar = 0;             // the innermost quote's bar colour
        int listLevel = -1;           // the list item around, -1 for none
        bool note = false;            // a note's text
        bool box = false;             // in a quote's box (WriteQuoteBox)
        int inset = 0;                // twips of the text width the boxes around take
    };
    Context ctx;

    // The left indent of a block in the current container, in twips.
    int Indent() const {
        return ctx.quoteIndent + (ctx.listLevel >= 0 ? ListTextIndent(ctx.listLevel) : 0);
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

    // Pictures by what they were read as (the resolved path or URL; kNone those that cannot be
    // shown), and by source as a document names them.
    std::unordered_map<std::string, uint32_t> imageIndices;
    std::unordered_map<std::string, uint32_t> sourceIndices;
    size_t imageBytes = 0;
    size_t nextOffer = EntryStream::kStreamFromBytes;   // the body's size at which OfferBody runs next
    uint32_t drawings = 0;            // wp:docPr ids, across all parts
    uint32_t logo = kNone;            // the theme's logo, once read (Builder::Logo)
    bool logoRead = false;
    std::unique_ptr<FormRasterizer> raster;   // the PNGs beside SVG pictures, made on first use
    std::unordered_map<std::string, uint32_t> diagrams;   // a diagram's picture by its source; kNone: code
    std::unordered_map<std::string, std::string> aheadSvgs;   // SVGs drawn ahead (DrawDiagramsAhead) by source
    size_t diagramBytes = 0;
    std::vector<uint8_t> codeClasses;
    std::string codeText;             // a code block's text with CRLF line ends made LF
    std::string linkKey;              // LinkRelationship's look-up key, its room kept
    MathParseResult mathParse;        // a formula's parse, reused
    std::string displayMath;          // a display formula's OMML before its paragraph is started
    // What the paragraph being written holds: text (a run or a note's reference), an inline
    // formula. One that holds only formulas gets a U+200B run, as Word shows such a paragraph's
    // formula in display style.
    bool paragraphText = false;
    bool paragraphMath = false;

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
        step.afterTable = AfterTable();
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
        if (was.own || was.sources == 0 || next > blocks.size() || was.pageBreak != pendingBreak || was.afterTable != AfterTable() ||
            (was.lists != 0 && was.list != b.lists.size()) || (was.bookmarks != 0 && was.bookmark != bookmarks) ||
            (was.bookmarks != 0 && (was.heading != headingsBefore || !b.numbers.empty())) ||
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
            const auto known = b.bodyRelationships.links.find(link.target);
            if (known != b.bodyRelationships.links.end()) {
                if (known->second != link.id) return false;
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
        if (b.last == nullptr || !pending.empty() || blocks[at].sourceLine == kNoSourceLine) return 0;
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
            if (last.links[k].id != 0) LinkRelationship(last.links[k].target);
            b.next->links.push_back(last.links[k]);
        }
        b.lists.insert(b.lists.end(), last.lists.begin() + was->list, last.lists.begin() + was->list + was->lists);
        bookmarks += was->bookmarks;
        b.ommlBytes += was->omml;
        b.math = was->math;
        pendingBreak = was->breakLeft;
        anyContent = true;
        const size_t next = at + was->blocks;
        EndBlock(blocks, next);
        return next;
    }

    // Top-level block `block`, or without one note `number`, begins at the end of `out`.
    void EnterSource(const Block* block, size_t number = 0) {
        if (b.source == nullptr) return;
        LeaveSource();
        if (!(block != nullptr ? b.source->EnterBlock(*block) : b.source->EnterNote(number))) return;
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
    // A run's text, its pieces each with what it comes from.
    void SourceRunText(XmlTail& w, std::string_view text) const {
        b.source->ForEachPiece(text, [&](std::string_view stretch, const SourceText::Piece* piece) {
            size_t from = 0;
            const auto range = [&]() {
                if (piece == nullptr) return;
                const size_t begin = piece->from + (piece->copied ? from : 0);
                SourceRange(w, begin, piece->from + piece->size, !piece->copied);
            };
            while (from < stretch.size()) {
                const size_t stop = RunBreak(stretch, from);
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
                    if (stretch[stop] != '\r') {
                        if (stretch[stop] == '\t') w.Lit("<w:tab");
                        else w.Lit("<w:br");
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
        if (!b.tooLarge && b.writtenBytes + b.body.size() + b.notes.size() > kMaxOutputBytes) b.tooLarge = true;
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
    // Every heading's anchor by GitHub's rules, a repeated one numbered "-1", "-2", ... skipping one
    // another heading has (as the EPUB's and the PDF's); then every HTML id no heading has; then the
    // notes and their first references. Bookmark names are short and unique ("_h12"), far below
    // Word's 40 characters; their leading '_' hides them in Word's list of bookmarks.
    void Index(size_t index) {
        SourceFile& f = b.files[index];
        f.top = NewTarget(TargetName('f', index));
        std::unordered_map<std::string, int> repeats;
        const auto heading = [&](const Block& block) {
            if (block.type != BlockType::Heading) return;
            const uint32_t target = NewTarget(TargetName('h', headings++));
            headingIndex.emplace(block.text.data(), HeadingIndex{ target, std::clamp(block.level, 1, 6) });
            std::string anchor = HeadingSlug(HeadingText(block));
            if (f.anchors.try_emplace(std::move(anchor), target).second) return;   // moves `anchor` only when it takes it
            const std::string base = std::move(anchor);
            int& repeat = repeats[base];
            do {
                anchor = base + '-' + std::to_string(++repeat);
            } while (f.anchors.count(anchor) != 0);
            f.anchors.emplace(std::move(anchor), target);
        };
        const auto anchor = [&](const Block& block) {
            if (block.type != BlockType::Anchor || block.text.empty() || f.anchors.count(block.text) != 0) return;
            const uint32_t target = NewTarget(TargetName('a', anchorCount++));
            anchorTargets.emplace(&block, target);
            f.anchors.emplace(block.text, target);
        };
        const std::vector<Block>* noteBlocks = f.notes != nullptr ? &f.notes->notes : nullptr;
        WalkBlocks(*f.blocks, heading);
        if (noteBlocks != nullptr) WalkBlocks(*noteBlocks, heading);
        WalkBlocks(*f.blocks, anchor);
        if (noteBlocks != nullptr) WalkBlocks(*noteBlocks, anchor);
        const size_t count = noteBlocks != nullptr ? noteBlocks->size() : 0;
        for (size_t number = 1; number <= count; number++) {
            noteNames++;
            f.noteTargets.push_back(NewTarget(TargetName('n', noteNames)));
            f.referenceTargets.push_back(NewTarget(TargetName('r', noteNames)));
            noteOfReference.back() = f.noteTargets.back();
        }
        if (f.notes != nullptr) referencedNotes += static_cast<uint32_t>(std::min(f.notes->referenced, count));
    }

    // ---- files ----------------------------------------------------------------------------------
    void Write(size_t index) {
        file = index;
        SourceFile& f = b.files[index];
        out = &b.body;
        rels = &b.bodyRelationships;
        ctx = Context();
        if (b.book != nullptr) policy.SetChapter(f.path);   // as the PDF does, for every file
        const size_t notesInFile = f.notes != nullptr ? f.notes->notes.size() : 0;
        labels.assign(notesInFile, 0);
        wordIds.assign(notesInFile, 0);
        written.assign(notesInFile, 0);
        queue.clear();
        std::unique_ptr<FootnoteLabels> footnoteLabels;
        if (notesInFile != 0) footnoteLabels.reset(new FootnoteLabels(f.notes->numbers));
        RAYOMD_SOURCE(if (b.source != nullptr) nextOffer = SIZE_MAX;)   // the viewer takes the body as it is
        // WordprocessingML is several times its Markdown: from 256 KiB of it room is taken once,
        // unless the body already goes to its stream a piece at a time.
        if (f.sourceBytes >= kReserveFromBytes && !b.stream) b.body.reserve(b.body.size() + f.sourceBytes * 4);
        if (anyContent) pendingBreak = true;   // a book's file begins a page
        pending.push_back(f.top);
        const std::vector<Block>& blocks = *f.blocks;
        DrawDiagramsAhead(blocks);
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
            RAYOMD_SOURCE(EnterSource(&blocks[at]);)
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
            if (written[number - 1] == 0) WriteNoteParagraphs(number);
        }
        RAYOMD_SOURCE(LeaveSource();)
    }

    // Whether a top-level block writes anything: a table of contents once in the flow, an anchor
    // with its target.
    bool Writes(const Block& block) const {
        if (block.type == BlockType::Contents) {
            return !contentsWritten && !b.contentsPage && b.contents != nullptr && !b.contents->empty();
        }
        if (block.type == BlockType::Anchor) return anchorTargets.count(&block) != 0;
        return true;
    }

    void WriteBlocks(const std::vector<Block>& blocks) {
        for (size_t at = 0; at < blocks.size() && !Stopped();) at = WriteBlockAt(blocks, at);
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
        return ctx.note ? NoteTextStyle(b.footnotes) : ctx.quotes > 0 ? "Quote" : ctx.box ? "QuoteText" : "BodyText";
    }

    // Moves a paragraph into its container: its list item's text edge, the quotes' indent, their
    // bar and fill (not for a code box, which keeps its own). The Quote style has one plain quote's.
    void Contain(Para& p, bool barAllowed) {
        int indent = ctx.quoteIndent + (ctx.listLevel >= 0 ? ListTextIndent(ctx.listLevel) : 0);
        if (p.numId != 0 || p.hanging != 0) indent = ctx.quoteIndent + ListTextIndent(p.level);
        const bool quoteStyle = p.style != nullptr && std::strcmp(p.style, "Quote") == 0;
        if (quoteStyle && ctx.quotes == 1 && ctx.bar == colors.quoteBar && ctx.listLevel < 0 && p.numId == 0 &&
            p.hanging == 0) {
            return;   // the style's own
        }
        if (indent != 0 || quoteStyle) p.indent = indent;
        if (ctx.quotes > 0 && barAllowed && !p.box) {
            p.bar = true;
            p.barColor = ctx.bar;
            if (!p.fill) {
                p.fill = true;
                p.fillColor = colors.quoteFill;
            }
        }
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

    bool AfterTable() const {
        return out->size() >= 8 && std::memcmp(out->data() + out->size() - 8, "</w:tbl>", 8) == 0;
    }

    void StartParagraph(const Para& p) {
        // The PDF's 9 points below a table.
        const int spaceBefore = p.spaceBefore < 0 && AfterTable() ? 180 : p.spaceBefore;
        const bool pageBreak = pendingBreak && !ctx.note;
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
            if (p.style != nullptr || p.keepNext || pageBreak || p.numId != 0 || p.bar || p.box || p.fill ||
                p.indent >= 0 || spaceBefore >= 0 || p.spaceAfter >= 0 || p.align != 0) {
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
                if (p.bar) {
                    w.Lit("<w:pBdr><w:left w:val=\"single\" w:sz=\"18\" w:space=\"8\" w:color=\"");
                    w.Hex(p.barColor);
                    w.Lit("\"/></w:pBdr>");
                }
                if (p.fill) {
                    w.Lit("<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"");
                    w.Hex(p.fillColor);
                    w.Lit("\"/>");
                }
                if (spaceBefore >= 0 || p.spaceAfter >= 0) {
                    w.Lit("<w:spacing");
                    if (spaceBefore >= 0) {
                        w.Lit(" w:before=\"");
                        w.Int(spaceBefore);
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
        }
        if (pageBreak) pendingBreak = false;
        // Bookmarks of the place: HTML ids and a file's top before it.
        for (const uint32_t target : pending) {
            BookmarkEnd(BookmarkStart(target));
        }
        pending.clear();
        anyContent = true;
        paragraphText = false;
        paragraphMath = false;
    }

    void EndParagraph() {
        {
            XmlTail w(*out);
            if (paragraphMath && !paragraphText) w.Lit("<w:r><w:t>\xE2\x80\x8B</w:t></w:r>");
            paragraphMath = false;
            w.Lit("</w:p>");
        }
        if (b.body.size() >= nextOffer && out == &b.body) OfferBody();
    }

    // A paragraph's end: what the body holds up to here stays as written. From kStreamFromBytes on
    // the body is handed to a stream (EntryStream) a step at a time, so that its DEFLATE blocks are
    // made on a helper while the rest is written; a shorter body has too few blocks to pay for the
    // helper.
    RAYOMD_NOINLINE void OfferBody() {
        if (!b.stream) {
            // Room for the body the Markdown suggests (four bytes a byte), at least twice what came.
            size_t source = 0;
            for (const SourceFile& f : b.files) source += f.sourceBytes;
            b.stream = EntryStream::Start(std::max(2 * b.body.size(), 4 * source), options.cancel);
            if (!b.stream) {
                nextOffer = SIZE_MAX;   // no CPU to spare
                return;
            }
        }
        const size_t before = b.body.size();
        b.stream->Offer(b.body);   // leaves the body its last bytes
        b.writtenBytes += before - b.body.size();   // the output limit counts them (Stopped)
        nextOffer = b.body.size() + EntryStream::kOfferStep;
    }

    void WriteParagraph(std::string_view text, uint8_t align) {
        Para p;
        p.style = TextStyle();
        p.align = align;
        Contain(p, true);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Text(text);)
        StartParagraph(p);
        WriteInlineText(text, RunProps());
        EndParagraph();
    }

    void WriteHeading(const Block& block) {
        const int level = std::clamp(block.level, 1, 6);
        static constexpr const char kStyles[][9] = { "Heading1", "Heading2", "Heading3", "Heading4", "Heading5", "Heading6" };
        Para p;
        p.style = kStyles[level - 1];
        p.align = block.align;
        Contain(p, true);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Heading(block);)
        StartParagraph(p);
        const uint32_t target = HeadingTarget(block.text.data());
        const uint32_t id = target != kNone ? BookmarkStart(target) : 0;
        const auto number = b.numbers.find(block.text.data());
        if (number != b.numbers.end()) {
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
        const uint32_t bar = alert == 0 ? colors.quoteBar : colors.alerts[alert];
        for (const Block& child : block.children) {
            if (child.type != BlockType::Paragraph) {
                WriteQuoteBox(block, alert, bar);
                return;
            }
        }
        const Context saved = ctx;
        ctx.quotes++;
        ctx.quoteIndent += kQuoteIndent;
        ctx.bar = bar;
        WriteQuoteContent(block, alert);
        ctx = saved;
    }

    void WriteQuoteContent(const Block& block, unsigned alert) {
        if (alert != 0) {
            // The title in the alert's colour, bold, kept with what follows.
            Para title;
            title.style = TextStyle();
            title.keepNext = true;
            Contain(title, true);
            RAYOMD_SOURCE(if (b.source != nullptr && !block.text.empty()) b.source->Title(block.text);)
            StartParagraph(title);
            RunProps props;
            props.bold = true;
            props.color = colors.alertTitles[alert];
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
    void WriteQuoteBox(const Block& block, unsigned alert, uint32_t bar) {
        BreakBeforeTable();
        const int indent = Indent();
        const int width = AvailableWidth(indent);
        Lit(*out, "<w:tbl><w:tblPr><w:tblW w:w=\"");
        AppendInt(*out, width);
        Lit(*out, "\" w:type=\"dxa\"/>");
        if (indent != 0) {
            Lit(*out, "<w:tblInd w:w=\"");
            AppendInt(*out, indent);
            Lit(*out, "\" w:type=\"dxa\"/>");
        }
        Lit(*out, "<w:tblBorders><w:top w:val=\"nil\"/><w:left w:val=\"single\" w:sz=\"18\" w:space=\"0\" w:color=\"");
        AppendHexColor(*out, bar);
        Lit(*out, "\"/><w:bottom w:val=\"nil\"/><w:right w:val=\"nil\"/><w:insideH w:val=\"nil\"/><w:insideV w:val=\"nil\"/>"
                  "</w:tblBorders><w:tblLayout w:type=\"fixed\"/><w:tblCellMar><w:top w:w=\"80\" w:type=\"dxa\"/>"
                  "<w:left w:w=\"200\" w:type=\"dxa\"/><w:bottom w:w=\"80\" w:type=\"dxa\"/><w:right w:w=\"160\" w:type=\"dxa\"/>"
                  "</w:tblCellMar><w:tblLook w:val=\"0000\" w:firstRow=\"0\" w:lastRow=\"0\" w:firstColumn=\"0\" "
                  "w:lastColumn=\"0\" w:noHBand=\"1\" w:noVBand=\"1\"/></w:tblPr><w:tblGrid><w:gridCol w:w=\"");
        AppendInt(*out, width);
        Lit(*out, "\"/></w:tblGrid><w:tr><w:tc><w:tcPr><w:tcW w:w=\"");
        AppendInt(*out, width);
        Lit(*out, "\" w:type=\"dxa\"/><w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"");
        AppendHexColor(*out, colors.quoteFill);
        Lit(*out, "\"/></w:tcPr>");
        const Context saved = ctx;
        ctx = Context();
        ctx.note = saved.note;
        ctx.box = true;
        ctx.inset = saved.inset + indent + 400;   // the cell's margins and the bar
        WriteQuoteContent(block, alert);
        EndWithParagraph();
        ctx = saved;
        Lit(*out, "</w:tc></w:tr></w:tbl>");
    }

    // A table takes no page break of its own: a paragraph before it does. Two tables in a row would
    // be one in Word and LibreOffice: a hairline paragraph keeps them apart.
    void BreakBeforeTable() {
        if (pendingBreak && !ctx.note) {
            StartParagraph(Para());
            EndParagraph();
        } else if (AfterTable()) {
            Lit(*out, "<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\" w:line=\"20\" w:lineRule=\"exact\"/><w:rPr>"
                      "<w:sz w:val=\"2\"/></w:rPr></w:pPr></w:p>");
        }
    }

    // A table cell, a note and the body end with a paragraph, as Word requires.
    void EndWithParagraph() {
        const size_t size = out->size();
        if ((size >= 6 && out->compare(size - 6, 6, "</w:p>") == 0) || (size >= 6 && out->compare(size - 6, 6, "<w:p/>") == 0))
            return;
        Lit(*out, "<w:p/>");
    }

    void WriteRule() {
        Para p;
        p.style = "HorizontalRule";
        Contain(p, false);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Whole(BlockType::Rule);)
        StartParagraph(p);
        EndParagraph();
    }

    // ---- lists ----------------------------------------------------------------------------------
    // A numbering instance of numbering.xml (w:numId, from 1).
    uint32_t NewList(bool ordered, int level, int start) {
        b.lists.push_back({ ordered, level, start });
        return static_cast<uint32_t>(b.lists.size());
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
        uint32_t numId = task ? 0 : NewList(ordered, level, ordered ? first.number : 1);
        long long expected = first.number;
        for (size_t at = begin; at < end && !Stopped(); at++) {
            const Block& item = blocks[at];
            RAYOMD_SOURCE(if (at > begin && item.sourceLine != kNoSourceLine) EnterSource(&item);)
            if (ordered && item.number != expected) numId = NewList(true, level, item.number);
            expected = static_cast<long long>(item.number) + 1;
            Para p;
            p.style = ctx.note ? NoteTextStyle(b.footnotes) : "ListParagraph";
            p.numId = numId;
            p.level = level;
            p.hanging = kListStep;
            Contain(p, true);
            if (numId != 0 && ctx.quoteIndent == 0) p.indent = -1;   // the numbering level's own
            RAYOMD_SOURCE(if (b.source != nullptr) b.source->Text(item.text);)
            StartParagraph(p);
            if (task) WriteTextRun(item.task == 2 ? "\xE2\x98\x91 " : "\xE2\x98\x90 ", RunProps());
            WriteInlineText(item.text, RunProps());
            EndParagraph();
            if (!item.children.empty()) {
                const int saved = ctx.listLevel;
                ctx.listLevel = level;
                WriteBlocks(item.children);
                ctx.listLevel = saved;
            }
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

    // A diagram as an SVG picture with its PNG (AddSvgPicture), drawn once a source, centred as the
    // PDF draws it, its source the alternative text, as the EPUB's; past kMaxDiagramBytes of SVG,
    // or when it cannot be drawn, its code.
    bool WriteDiagram(std::string_view source) {
        RAYOMD_SOURCE(step.own = true;)
        if (Stopped()) return false;
        auto found = diagrams.find(std::string(source));
        if (found == diagrams.end()) {
            uint32_t picture = kNone;
            std::string svg;
            const auto ahead = aheadSvgs.find(std::string(source));
            const bool made = ahead != aheadSvgs.end();
            if (made) svg = std::move(ahead->second);
            if (diagramBytes < kMaxDiagramBytes && (made || DiagramSvg(source, svg)) &&
                diagramBytes + svg.size() <= kMaxDiagramBytes) {
                diagramBytes += svg.size();
                picture = AddSvgPicture(std::move(svg), true);
            }
            if (Stopped()) return false;   // a cancelled drawing is no failure to keep
            found = diagrams.emplace(std::string(source), picture).first;
        }
        if (found->second == kNone) return false;
        Para p;
        p.style = "Figure";
        Contain(p, false);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Whole(BlockType::Code);)
        StartParagraph(p);
        RAYOMD_SOURCE(if (wholeSource) SourceMark(wholeBegin, wholeEnd);)
        const double maxW = std::max(36.0, std::min(layout.fitWidth, (layout.textWidth - ctx.inset - Indent()) / 20.0));
        WriteDrawing(found->second, ImageSource(), std::string(source), maxW);
        EndParagraph();
        return true;
    }

    FormRasterizer& Raster() {
        if (raster == nullptr) raster.reset(new FormRasterizer(options));
        return *raster;
    }

    // A diagram's SVG as the body draws it: Mermaid's, in the Helvetica of its layout, grey for
    // --black-text, and well-formed XML (else none).
    bool DiagramSvg(std::string_view source, std::string& svg) {
        if (!Mermaid::ToSvg(source, Raster().Host(), Mermaid::PaletteFor(options.theme, options.blackText), svg) ||
            svg.compare(0, 4, "<svg") != 0) {
            return false;
        }
        svg.insert(4, " font-family=\"Helvetica, Arial, sans-serif\"");
        if (options.blackText) svg = GreySvgColors(svg);
        return XmlWellFormed(svg);
    }

    // The file's diagrams drawn ahead on the helper threads (FormRasterizer::DrawAhead) while its
    // body is written: their SVGs made here once, which WriteDiagram then takes, up to the bytes it
    // would draw. Only where the process has a CPU to spare: else the body draws them in turn,
    // without this pass.
    void DrawDiagramsAhead(const std::vector<Block>& blocks) {
        if (!options.diagrams || !FormRasterizer::CanDrawAhead()) return;
        std::vector<std::string_view> svgs;
        std::string scratch;
        size_t bytes = diagramBytes;
        WalkBlocks(blocks, [&](const Block& block) {
            if (block.type != BlockType::Code || block.codeLanguage != kMermaidCode || bytes >= kMaxDiagramBytes) return;
            std::string source(CodeText(block, scratch));
            if (diagrams.count(source) != 0 || aheadSvgs.count(source) != 0) return;
            std::string svg;
            if (!DiagramSvg(source, svg)) return;
            bytes += svg.size();
            svgs.push_back(aheadSvgs.emplace(std::move(source), std::move(svg)).first->second);
        });
        if (!svgs.empty() && !Stopped()) Raster().DrawAhead(svgs, kPixelsPerPoint);
    }

    void WriteCodeLines(std::string_view text, bool highlight, const char* style) {
        size_t line = 0;
        for (;;) {
            if (Stopped()) return;
            size_t lineEnd = text.find('\n', line);
            const bool last = lineEnd == std::string_view::npos;
            if (last) lineEnd = text.size();
            Para p;
            p.style = style;
            p.box = true;
            if (last) p.spaceAfter = 160;
            if (highlight && lineEnd > line) {
                const uint8_t first = codeClasses[line];
                if (first == kCodeInserted || first == kCodeDeleted) {
                    p.fill = true;
                    p.fillColor = first == kCodeInserted ? colors.inserted : colors.deleted;
                }
            }
            Contain(p, false);
            RAYOMD_SOURCE(if (b.source != nullptr) b.source->CodeLine(text.substr(line, lineEnd - line));)
            StartParagraph(p);
            if (!highlight) {
                WriteTextRun(text.substr(line, lineEnd - line), RunProps());
            } else {
                for (size_t at = line; at < lineEnd;) {
                    const uint8_t color = kCodeColorOfClass[codeClasses[at] & 15];
                    size_t end = at + 1;
                    while (end < lineEnd && ((static_cast<unsigned char>(text[end]) & 0xC0) == 0x80 ||
                                             kCodeColorOfClass[codeClasses[end] & 15] == color)) {
                        end++;
                    }
                    static constexpr const char kTokens[][11] = { "", "CodeToken1", "CodeToken2", "CodeToken3", "CodeToken4",
                                                                  "CodeToken5", "CodeToken6", "CodeToken7", "CodeToken8",
                                                                  "CodeToken9" };
                    RunProps props;
                    if (color != 0) props.style = kTokens[color];
                    WriteTextRun(text.substr(at, end - at), props);
                    at = end;
                }
            }
            EndParagraph();
            if (last) return;
            line = lineEnd + 1;
        }
    }

    // ---- formulas -------------------------------------------------------------------------------
    // A formula as Office Math (omml.cpp) where it has a part: inline in its paragraph, a display
    // formula as an m:oMathPara there. A formula past the parser's limits, or past the build's
    // kMaxOmmlBytes, shows its TeX.
    void WriteFormula(std::string_view tex, bool display) {
        if (b.ommlBytes < kMaxOmmlBytes) {
            const size_t before = out->size();
            if (AppendOmml(*out, tex, display, mathParse)) {
                b.ommlBytes += out->size() - before;
                b.math = true;
                if (!display) paragraphMath = true;
                else paragraphText = true;   // an m:oMathPara is display by itself
                return;
            }
        }
        WriteFormulaSource(tex, display);
    }

    // A formula's TeX, its delimiters kept, as inline code.
    void WriteFormulaSource(std::string_view tex, bool display) {
        RunProps props;
        props.style = "VerbatimChar";
        WriteTextRun(display ? "$$" : "$", props);
        WriteTextRun(tex, props);
        WriteTextRun(display ? "$$" : "$", props);
    }

    // A display formula: a paragraph holding its m:oMathPara, centred; its TeX a paragraph a line
    // in the formula style when it has no Office Math.
    void WriteMathBlock(const Block& block) {
        std::string_view tex = block.text;
        while (!tex.empty() && tex.back() == '\n') tex.remove_suffix(1);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Whole(BlockType::MathBlock);)
        displayMath.clear();
        if (b.ommlBytes < kMaxOmmlBytes && AppendOmml(displayMath, tex, true, mathParse)) {
            b.ommlBytes += displayMath.size();
            b.math = true;
            Para p;
            p.style = TextStyle();
            Contain(p, true);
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
            RAYOMD_SOURCE(SourceMark(segment);)
            if (segment[0] == kNoteMark) {
                WriteNoteReference(NoteMarkNumber(segment));
            } else {
                WriteFormula(segment, false);
            }
        });
    }

    // ---- tables ---------------------------------------------------------------------------------
    // Columns of equal width across the text, as the PDF draws them; the header row repeats on each
    // page; cell alignment by column.
    void WriteTable(const Block& block) {
        if (block.rows.empty()) return;
        size_t columns = 0;
        for (const auto& row : block.rows) columns = std::max(columns, row.size());
        if (columns == 0) return;
        BreakBeforeTable();
        const int indent = Indent();
        const int width = std::max(static_cast<int>(columns), AvailableWidth(indent));
        const int column = width / static_cast<int>(columns);
        Lit(*out, "<w:tbl><w:tblPr><w:tblStyle w:val=\"Table\"/><w:tblW w:w=\"");
        AppendInt(*out, column * static_cast<int>(columns));
        Lit(*out, "\" w:type=\"dxa\"/>");
        if (indent != 0) {
            Lit(*out, "<w:tblInd w:w=\"");
            AppendInt(*out, indent);
            Lit(*out, "\" w:type=\"dxa\"/>");
        }
        Lit(*out, "<w:tblBorders>");
        for (const char* side : { "top", "left", "bottom", "right", "insideH", "insideV" }) {
            Lit(*out, "<w:");
            *out += side;
            Lit(*out, " w:val=\"single\" w:sz=\"4\" w:space=\"0\" w:color=\"");
            AppendHexColor(*out, colors.border);
            Lit(*out, "\"/>");
        }
        Lit(*out, "</w:tblBorders><w:tblLayout w:type=\"fixed\"/><w:tblCellMar><w:top w:w=\"60\" w:type=\"dxa\"/>"
                  "<w:left w:w=\"100\" w:type=\"dxa\"/><w:bottom w:w=\"60\" w:type=\"dxa\"/><w:right w:w=\"100\" w:type=\"dxa\"/>"
                  "</w:tblCellMar><w:tblLook w:val=\"0020\" w:firstRow=\"1\" w:lastRow=\"0\" w:firstColumn=\"0\" "
                  "w:lastColumn=\"0\" w:noHBand=\"1\" w:noVBand=\"1\"/></w:tblPr><w:tblGrid>");
        for (size_t k = 0; k < columns; k++) {
            Lit(*out, "<w:gridCol w:w=\"");
            AppendInt(*out, column);
            Lit(*out, "\"/>");
        }
        Lit(*out, "</w:tblGrid>");
        const Context saved = ctx;
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Table(block);)
        ctx.quotes = 0;   // cells are no quote's paragraphs
        ctx.quoteIndent = 0;
        ctx.listLevel = -1;
        for (size_t row = 0; row < block.rows.size() && !Stopped(); row++) {
            const bool header = row == 0;
            if (header) Lit(*out, "<w:tr><w:trPr><w:tblHeader/></w:trPr>");
            else Lit(*out, "<w:tr>");
            const std::vector<std::string>& cells = block.rows[row];
            for (size_t c = 0; c < columns; c++) {
                {
                    XmlTail w(*out);
                    w.Lit("<w:tc><w:tcPr><w:tcW w:w=\"");
                    w.Int(column);
                    w.Lit("\" w:type=\"dxa\"/>");
                    if (header) {
                        w.Lit("<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"");
                        w.Hex(colors.tableFill);
                        w.Lit("\"/>");
                    }
                    w.Lit("</w:tcPr>");
                }
                const int align = c < block.aligns.size() ? block.aligns[c] : -1;
                Para p;
                p.style = header ? "TableHeading" : "TableText";
                p.align = align == 0 ? 2 : align == 1 ? 3 : 0;
                RAYOMD_SOURCE(if (b.source != nullptr && c < cells.size()) b.source->Cell(row, c, cells[c], block.hasMath);)
                StartParagraph(p);
                if (c < cells.size()) {
                    if (block.hasMath) WriteMathText(cells[c], RunProps());
                    else WriteInlineText(cells[c], RunProps());
                }
                EndParagraph();
                XmlTail w(*out);
                w.Lit("</w:tc>");
            }
            Lit(*out, "</w:tr>");
        }
        Lit(*out, "</w:tbl>");
        ctx = saved;
    }

    // ---- table of contents ----------------------------------------------------------------------
    void WriteContents() {
        if (contentsWritten || b.contentsPage || b.contents == nullptr || b.contents->empty()) return;
        contentsWritten = true;
        RAYOMD_SOURCE(step.own = true;)
        WriteContentsField();
    }

    // Word's table of contents: a TOC field whose result already lists the entries, each a link to
    // its heading's bookmark, marked dirty so that Word offers to update it and adds the page
    // numbers; readers that do not update fields show the entries as they are. Its levels are the
    // headings' from the table's top (b.contentsTop), styled "toc N".
    void WriteContentsField() {
        const std::vector<ContentsEntry>& entries = *b.contents;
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
    // The media file of `source`'s image (its index), added the first time; kNone when it cannot be
    // shown. A file is read once a build however its path is spelled, as in the EPUB.
    uint32_t ShowImage(const ImageSource& source) {
        if (Stopped()) return kNone;
        const uint32_t base = EmbedImageBase(source);
        std::string sourceKey = std::to_string(base);
        sourceKey += '\0';
        if (!IsHttpUrl(source.src)) sourceKey += RayoMd::File::ParentOf(b.files[file].path);
        sourceKey += '\0';
        sourceKey += source.src;
        const auto known = sourceIndices.find(sourceKey);
        if (known != sourceIndices.end()) return known->second;
        uint32_t index = kNone;
        ResolvedImage resolved;
        if (ResolveImageSource(policy, options, source.src, base, resolved)) {
            const auto added = imageIndices.find(resolved.key);
            if (added != imageIndices.end()) {
                index = added->second;
            } else {
                std::string bytes;
                const bool read = ReadResolvedImage(resolved, options, urlBudget, source.src, bytes);
                if (Stopped()) return kNone;   // a cancelled read is no failure to keep
                if (read) index = AddPicture(std::move(bytes));
                imageIndices.emplace(resolved.key, index);
            }
        }
        sourceIndices.emplace(std::move(sourceKey), index);
        return index;
    }

    // A PNG, JPEG or GIF of a size its header tells, or an SVG as the PDF takes one (LooksLikeSvg;
    // AddSvgPicture), within the build's 256 MiB of images and the package's media files; its media
    // index, or kNone.
    uint32_t AddPicture(std::string&& bytes) {
        const char* extension = "";
        bool stored = true;
        const char* type = ImageType(bytes, extension, stored);
        if (type == nullptr ? LooksLikeSvg(bytes) : std::strcmp(extension, "svg") == 0)
            return AddSvgPicture(std::move(bytes), type != nullptr);
        uint32_t width = 0, height = 0;
        if (type == nullptr || std::strcmp(extension, "webp") == 0 || !ImagePixelSize(bytes, width, height) ||
            imageBytes + bytes.size() > kMaxAllImageBytes || b.media.size() >= kMaxMediaFiles) {
            return kNone;
        }
        return AddMedia(std::move(bytes), extension, type, width, height);
    }

    uint32_t AddMedia(std::string&& bytes, const char* extension, const char* type, uint32_t width, uint32_t height) {
        const uint32_t index = NewMedia(bytes.size(), extension, type, width, height);
        b.media[index].data = std::move(bytes);
        return index;
    }
    // A media file of `size` bytes, counted in the build's image and output bytes; its bytes are
    // the caller's to give.
    uint32_t NewMedia(size_t size, const char* extension, const char* type, uint32_t width, uint32_t height) {
        imageBytes += size;
        b.writtenBytes += size;
        MediaFile entry;
        entry.name = "media/image" + std::to_string(b.media.size() + 1) + '.' + extension;
        entry.extension = extension;
        entry.type = type;
        entry.width = width;
        entry.height = height;
        b.media.push_back(std::move(entry));
        return static_cast<uint32_t>(b.media.size() - 1);
    }

    // An SVG as a picture: the SVG part, which Word 2019 and later and LibreOffice 24.2 and later
    // draw, and beside it the PNG of the form ConvertSvg makes of it (FormRasterizer), which older
    // readers draw; an SVG that is not XML as the EPUB stores it (`wellFormed`, XmlWellFormed) as
    // its PNG alone. The PNG's media index, or kNone when the SVG cannot be drawn (as in the PDF,
    // which then shows the alt text) or its PNG not made. The PNG's bytes are the rasterizer's, held
    // by the media file without a copy.
    uint32_t AddSvgPicture(std::string&& svg, bool wellFormed) {
        if (Stopped()) return kNone;
        std::shared_ptr<const std::string> png;
        double pointWidth = 0, pointHeight = 0;
        uint32_t width = 0, height = 0;
        if (!Raster().DrawSvg(svg, kPixelsPerPoint, png, pointWidth, pointHeight) || !ImagePixelSize(*png, width, height)) {
            return kNone;
        }
        if (!wellFormed) svg.clear();
        if (imageBytes + svg.size() + png->size() > kMaxAllImageBytes || b.media.size() + 2 > kMaxMediaFiles) return kNone;
        const uint32_t vector = svg.empty() ? kNone : AddMedia(std::move(svg), "svg", "image/svg+xml", 0, 0);
        const uint32_t picture = NewMedia(png->size(), "png", "image/png", width, height);
        MediaFile& drawn = b.media[picture];
        drawn.held = std::move(png);
        drawn.svg = vector;
        drawn.pointWidth = pointWidth;
        drawn.pointHeight = pointHeight;
        return picture;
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
            if (item.media == kNone) b.failedImages++;
            else shown++;
        }
        if (shown == 0) {
            WriteImageFallback(block);
            return;
        }
        Para p;
        p.style = "Figure";
        p.align = block.align == 1 ? 1 : block.align == 3 ? 3 : 0;
        Contain(p, false);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Whole(BlockType::Image);)
        StartParagraph(p);
        const double maxW = std::max(36.0, std::min(layout.fitWidth, (layout.textWidth - ctx.inset - Indent()) / 20.0));
        bool firstItem = true;
        for (const Shown& item : items) {
            if (!firstItem) WriteTextRun(" ", RunProps());
            firstItem = false;
            const bool linked = !item.source->link.empty() && OpenLink(item.source->link);
            if (item.media == kNone) WriteTextRun(ImageFallbackText(*item.source, *item.alt), RunProps());
            else {
                RAYOMD_SOURCE(if (wholeSource) SourceMark(wholeBegin, wholeEnd);)
                WriteDrawing(item.media, *item.source, *item.alt, maxW);
            }
            if (linked) Lit(*out, "</w:hyperlink>");
        }
        EndParagraph();
    }

    // An inline picture at the PDF's size: 96 pixels to the inch (an SVG's own size), an <img>'s
    // width and height (ApplySizeHints), then fitted to the text width and the page's height.
    void WriteDrawing(uint32_t index, const ImageSource& source, const std::string& alt, double maxW) {
        const MediaFile& picture = b.media[index];
        double w = picture.pointWidth > 0.0 ? picture.pointWidth : picture.width * 0.75;
        double h = picture.pointWidth > 0.0 ? picture.pointHeight : picture.height * 0.75;
        const double wantW = source.widthPercent ? source.widthHint * maxW : source.widthHint;
        const double wantH = source.heightHint;
        if (wantW > 0.0 && wantH > 0.0) {
            w = wantW;
            h = wantH;
        } else if (wantW > 0.0) {
            h *= wantW / w;
            w = wantW;
        } else if (wantH > 0.0) {
            w *= wantH / h;
            h = wantH;
        }
        const double scale = std::min(1.0, std::min(maxW / w, layout.fitHeight / h));
        const long long cx = std::max(1LL, RayoMd::ExactMath::LlRound(w * scale * kEmuPerPoint));
        const long long cy = std::max(1LL, RayoMd::ExactMath::LlRound(h * scale * kEmuPerPoint));
        AppendPicture(*out, *rels, index, cx, cy, alt);
    }

    // An inline picture of media `index`, `cx` by `cy` EMUs, into `o`, the part whose relationships
    // are `r`; the PNG of an SVG names the SVG in its blip's extension, which Office draws instead.
    void AppendPicture(std::string& o, Relationships& r, uint32_t index, long long cx, long long cy, std::string_view alt) {
        const MediaFile& picture = b.media[index];
        const uint32_t relationship = MediaRelationship(r, index);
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
        o += picture.name.c_str() + 6;   // "imageN.ext", without "media/"
        Lit(o, "\" descr=\"");
        AppendXmlText(o, alt, true);
        Lit(o, "\"/><pic:cNvPicPr/></pic:nvPicPr><pic:blipFill><a:blip r:embed=\"rId");
        AppendUnsigned(o, relationship);
        if (picture.svg != kNone) {
            Lit(o, "\">");
            Lit(o, kSvgBlip);
            AppendUnsigned(o, MediaRelationship(r, picture.svg));
            Lit(o, "\"/></a:ext></a:extLst></a:blip>");
        } else {
            Lit(o, "\"/>");
        }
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
        Contain(p, true);
        RAYOMD_SOURCE(if (b.source != nullptr) b.source->Whole(BlockType::Image);)
        StartParagraph(p);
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

    // ---- relationships --------------------------------------------------------------------------
    uint32_t MediaRelationship(Relationships& r, uint32_t index) {
        const auto found = r.media.find(index);
        if (found != r.media.end()) return found->second;
        const uint32_t id = ++r.count;
        r.media.emplace(index, id);
        Lit(r.xml, "<Relationship Id=\"rId");
        AppendUnsigned(r.xml, id);
        Lit(r.xml, "\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"");
        r.xml += b.media[index].name;
        Lit(r.xml, "\"/>");
        return id;
    }

    uint32_t LinkRelationship(std::string_view url) {
        linkKey.assign(url.data(), url.size());   // a look-up copies the URL into kept room, not a new string
        const auto found = rels->links.find(linkKey);
        if (found != rels->links.end()) return found->second;
        const uint32_t id = ++rels->count;
        rels->links.emplace(linkKey, id);
        {
            XmlTail w(rels->xml);
            w.Lit("<Relationship Id=\"rId");
            w.Unsigned(id);
            w.Lit("\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink\" Target=\"");
        }
        AppendExternalUrl(rels->xml, url);
        Lit(rels->xml, "\" TargetMode=\"External\"/>");
        return id;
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
#ifdef RAYOMD_VIEWER
            if (b.source != nullptr) {
                const bool wrote = paragraphText;
                WriteTextRun(text.substr(end, 1), RunProps());
                paragraphText = wrote;
            } else
#endif
            Lit(*out, "<w:r><w:br/></w:r>");
            start = end + 1;
        }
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
        ParseInlineRuns(text, runs);
        std::string_view open;
        size_t openBegin = 0, openEnd = 0;
        bool asked = false, linked = false, refused = false;
        for (size_t k = 0; k < runs.runs.size(); k++) {
            if (Stopped()) break;
            InlineRun run = runs.runs[k];
            if (run.math == InlineMath::None && !run.lineBreak) {
                while (k + 1 < runs.runs.size() && SameFormat(run, runs.runs[k + 1])) run.end = runs.runs[++k].end;
            }
            const std::string_view url = runs.Url(run);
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

    // `next` continues `run`'s text in its format and link.
    static bool SameFormat(const InlineRun& run, const InlineRun& next) {
        return next.begin == run.end && next.math == InlineMath::None && !next.lineBreak && next.bold == run.bold &&
            next.italic == run.italic && next.strike == run.strike && next.code == run.code && next.decor == run.decor &&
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
            RAYOMD_SOURCE(SourceMark(text);)
            WriteFormula(text, run.math == InlineMath::Display);
            return;
        default:
            break;
        }
        if (run.lineBreak) {
#ifdef RAYOMD_VIEWER
            if (b.source != nullptr) SourceMark(text);
#endif
            Lit(*out, "<w:r><w:br/></w:r>");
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
        if (linked) {
            props.style = "Hyperlink";
            props.mono = run.code;
            props.color = kNone;
        } else if (run.code) {
            props.style = "VerbatimChar";
        }
        WriteTextRun(text, props);
    }

    // One w:r of `text` in `props`: tabs as w:tab, the edges' spaces kept.
    void WriteTextRun(std::string_view text, const RunProps& props) {
        if (text.empty()) return;
        paragraphText = true;
        XmlTail w(*out);
        w.Lit("<w:r>");
        const bool any = props.style != nullptr || props.bold || props.italic || props.strike || props.underline ||
            props.mark || props.mono || props.script != 0 || props.color != kNone;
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
            if (props.color != kNone) {
                w.Lit("<w:color w:val=\"");
                w.Hex(props.color);
                w.Lit("\"/>");
            }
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
            SourceRunText(w, text);
            w.Lit("</w:r>");
            return;
        }
#endif
        // The pieces between tabs and line breaks (RunBreak), each a w:t.
        size_t from = 0;
        while (from < text.size()) {
            const size_t stop = RunBreak(text, from);
            if (stop > from) {
                const std::string_view piece = text.substr(from, stop - from);
                if (piece.front() == ' ' || piece.back() == ' ') w.Lit("<w:t xml:space=\"preserve\">");
                else w.Lit("<w:t>");
                w.Text(piece);
                w.Lit("</w:t>");
            }
            if (stop < text.size() && text[stop] == '\t') w.Lit("<w:tab/>");
            else if (stop < text.size() && text[stop] == '\n') w.Lit("<w:br/>");
            from = stop + 1;
        }
        w.Lit("</w:r>");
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
        ctx = Context();
        ctx.note = true;
        const SourceFile& f = b.files[file];
        const std::string_view element = b.footnotes ? std::string_view("footnote") : std::string_view("endnote");
        const char* const referenceStyle = NoteReferenceStyle(b.footnotes);
        for (size_t at = 0; at < queue.size() && !Stopped(); at++) {
            const size_t number = queue[at];
            const Block& note = f.notes->notes[number - 1];
            RAYOMD_SOURCE(EnterSource(nullptr, number);)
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
            WriteTextRun(" ", RunProps());
            WriteInlineText(NoteBody(note, number), RunProps());
            EndParagraph();
            WriteBlocks(note.children);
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
        rels = &b.bodyRelationships;
    }

    // Note `number` as paragraphs where it stands: its number, raised, its text and blocks; then
    // the notes only it refers to.
    void WriteNoteParagraphs(size_t number) {
        const SourceFile& f = b.files[file];
        const size_t index = number - 1;
        written[index] = 1;
        if (labels[index] == 0) labels[index] = referencedNotes + ++appendedLabels;
        Para p;
        p.style = NoteTextStyle(b.footnotes);
        RAYOMD_SOURCE(EnterSource(nullptr, number);)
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
        WriteBlocks(f.notes->notes[index].children);
        WriteAppended();
    }

    void WriteAppended() {
        while (!appended.empty() && !Stopped()) {
            const size_t number = appended.front();
            appended.erase(appended.begin());
            WriteNoteParagraphs(number);
        }
    }

    // ---- links ----------------------------------------------------------------------------------
    // Writes "<w:hyperlink ...>" and returns true, or nothing when `url` leads nowhere the document
    // has or Word opens.
    bool OpenLink(std::string_view url) {
        if (url.empty()) return false;
        uint32_t target = kNone;
        if (url[0] == '#') {
            target = FragmentTargetOf(file, url.substr(1));
        } else if (b.book != nullptr) {
            const size_t hash = url.find('#');
            const size_t other = BookFileOfLink(b.book->chapters, b.bookPaths, b.files[file].bookIndex, url.substr(0, hash));
            if (other != std::string::npos && other < b.sourceOfBookFile.size() && b.sourceOfBookFile[other] != kNone) {
                const size_t index = b.sourceOfBookFile[other];
                target = hash == std::string_view::npos ? b.files[index].top : FragmentTargetOf(index, url.substr(hash + 1));
                if (target == kNone) target = b.files[index].top;
            }
        }
        RAYOMD_SOURCE(if (url[0] == '#') NoteLink(url, target, 0);)
        if (target != kNone) {
            XmlTail w(*out);
            w.Lit("<w:hyperlink w:anchor=\"");
            w.Bytes(targets[target]);
            w.Lit("\">");
            return true;
        }
        if (url[0] == '#' || url.size() > kMaxLinkBytes || !HasScheme(url) || !UsableAuthority(url)) return false;
        const uint32_t id = LinkRelationship(url);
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
            FragmentTarget(b.files[index], b.contents, fragment, [this](const char* text) { return HeadingTarget(text); }, kNone);
        if (target == kNone || noteOfReference[target] == kNone || placed[target]) return target;
        return noteOfReference[target];
    }
};

Builder::Builder(const PdfOptions& options, const Colors& colors, const Layout& layout)
    : impl(new Impl(*this, options, colors, layout)) {}

Builder::~Builder() = default;

size_t Builder::AddFile(SourceFile file) {
    files.push_back(std::move(file));
    impl->Index(files.size() - 1);
    return files.size() - 1;
}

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

void Builder::WriteContentsPage() {
    if (contents == nullptr || contents->empty()) return;
    impl->out = &body;
    if (impl->anyContent) impl->pendingBreak = true;
    impl->WriteContentsField();
}

uint32_t Builder::Logo() {
    Impl& i = *impl;
    if (i.logoRead) return i.logo;
    i.logoRead = true;
    const std::string& path = i.options.theme.logoPath;
    if (path.empty()) return kNone;
    std::string bytes;
    bool local = true;
#ifdef _WIN32
    local = IsLocalThemeFile(path);
#endif
    if (local && RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(path), kMaxImageBytes, bytes)) {
        i.logo = i.AddPicture(std::move(bytes));
    }
    if (i.logo == kNone) failedImages++;   // as the PDF counts a logo it cannot show
    return i.logo;
}

void Builder::WritePicture(std::string& out, Relationships& rels, uint32_t picture, double width, double height) {
    const long long cx = std::max(1LL, RayoMd::ExactMath::LlRound(width * kEmuPerPoint));
    const long long cy = std::max(1LL, RayoMd::ExactMath::LlRound(height * kEmuPerPoint));
    impl->AppendPicture(out, rels, picture, cx, cy, std::string_view());
}

} // namespace TinyPdf::Internal::Docx
