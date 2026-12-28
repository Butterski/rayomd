// SPDX-License-Identifier: Apache-2.0

#include "odt_body.h"

#include "book.h"
#include "export_options.h"
#include "highlight.h"
#include "html.h"
#include "inline_markdown.h"
#include "math_parser.h"
#include "mathml.h"
#include "table_columns.h"
#include "../common/compiler.h"
#include "../common/exact_math.h"
#include "../common/path.h"

#include <algorithm>
#include <cstring>

// The text of an ODT: the blocks of the parse as OpenDocument paragraphs, headings, lists and
// tables in named styles (odt.cpp's styles.xml), inline runs as nested text:span, links and
// bookmarks, notes where they are referred to, pictures and formulas as frames in the line. What a
// named style cannot say (an alignment, a page break, a quote's colour) is an automatic style, noted
// once as the body names it. Contract: docs/development/native_odt.md.

namespace TinyPdf::Internal::Odt {
namespace {

// Write takes the body's room at once, so that it never moves: what is not written costs nothing. The markup is up
// to eight times its Markdown, and past what a stream begins with it is handed on.
constexpr size_t kMarkupFactor = 8;
constexpr size_t kMinBodyRoom = size_t(16) << 10;
// What a build's formulas may take as MathML; past it they show their TeX.
constexpr size_t kMaxFormulaBytes = size_t(64) << 20;
// A formula wider than its line is made smaller to this part of its size, as the PDF's; past it,
// its TeX is shown.
constexpr double kMinFormulaScale = 0.5;
// The highest number a list item can say it has: LibreOffice reads text:start-value to there.
constexpr long long kMaxListNumber = 32767;

// The named paragraph styles of styles.xml. A note's is one of two, by where the notes are; an alert's by its kind; a
// cell's by its table's look (kTableLooks).
enum class Style : uint8_t {
    Body, Heading1, Heading2, Heading3, Heading4, Heading5, Heading6, QuoteHeading1, QuoteHeading2, QuoteHeading3,
    QuoteHeading4, QuoteHeading5, QuoteHeading6, Quote, AlertNote, AlertTip, AlertImportant, AlertWarning, AlertCaution, AlertHint,
    AlertCite, QuoteText, List, Code, MathSource, Rule, Gap, Figure, Cell, HeaderCell, CellSmall, HeaderCellSmall, CellSmallest,
    HeaderCellSmallest, Endnote, Footnote, Title, PartTitle, ContentsHeading, Contents1, Contents2, Contents3, Contents4, Contents5,
    Contents6, Contents7, Contents8, Contents9
};
constexpr const char* kStyleNames[] = {
    "Text_20_body", "Heading_20_1", "Heading_20_2", "Heading_20_3", "Heading_20_4", "Heading_20_5", "Heading_20_6",
    "Quotation_20_Heading_20_1", "Quotation_20_Heading_20_2", "Quotation_20_Heading_20_3", "Quotation_20_Heading_20_4",
    "Quotation_20_Heading_20_5", "Quotation_20_Heading_20_6", "Quotations", "Alert_20_Note", "Alert_20_Tip", "Alert_20_Important",
    "Alert_20_Warning", "Alert_20_Caution", "Alert_20_Hint", "Alert_20_Cite", "Quotation_20_Text", "List_20_Text",
    "Preformatted_20_Text", "Formula_20_Source", "Horizontal_20_Line", "Gap", "Figure", "Table_20_Contents",
    "Table_20_Heading", "Table_20_Contents_20_Small", "Table_20_Heading_20_Small", "Table_20_Contents_20_Smallest",
    "Table_20_Heading_20_Smallest", "Endnote", "Footnote", "Title", "Part_20_Title", "Contents_20_Heading", "Contents_20_1",
    "Contents_20_2", "Contents_20_3", "Contents_20_4", "Contents_20_5", "Contents_20_6", "Contents_20_7", "Contents_20_8",
    "Contents_20_9"};

constexpr Style Later(Style first, int by) {
    return static_cast<Style>(static_cast<int>(first) + by);
}

// One paragraph: its style and what it has beyond it.
struct Para {
    Style style = Style::Body;
    uint8_t align = 0;           // Block::align: 1 left, 2 centred, 3 right; 0 the style's
    bool keepNext = false;
    uint8_t bar = 0;             // a quote's bar at the left: 1 a plain quote's, 1 + Block::alert an alert's
    uint8_t fill = 0;            // 1 a diff's added line, 2 a removed one
    bool last = false;           // of a code block: the space after it
    bool cut = false;            // goes on after a display formula, or is an alert's title: no space after it
    bool top = false;            // the first of a page or in a quote's box: no space before it
    bool labelled = false;       // a list item's own: its bar begins at the label, not at the text
    uint32_t stops = 0;          // a row of a table in a note: its tab stops, noteStops[stops - 1]
    int level = 0;               // the outline level of a heading
};

// A run's formats, each a span of a named style around the text.
struct RunProps {
    bool bold = false;
    bool italic = false;
    bool strike = false;
    bool underline = false;
    bool mark = false;
    bool code = false;
    bool plainCode = false;      // a code block's text, whose paragraph says that it is code
    bool linked = false;         // in a link, whose colour code keeps
    uint8_t script = 0;          // 1 superscript, 2 subscript
    uint8_t token = 0;           // highlighted code: kCodeColorOfClass
    uint8_t alert = 0;           // an alert's title: bold, in its colour
};

} // namespace

void AppendPoints(XmlTail& w, double points) {
    const long long hundredths = RayoMd::ExactMath::LlRound(points * 100.0);
    if (hundredths < 0) w.Byte('-');
    const unsigned long long size = static_cast<unsigned long long>(hundredths < 0 ? -hundredths : hundredths);
    w.Unsigned(size / 100);
    if (size % 100 != 0) {
        w.Byte('.');
        if (size % 10 == 0) w.Unsigned(size % 100 / 10);
        else w.Unsigned(size % 100, 2);
    }
    w.Lit("pt");
}

void AppendPoints(std::string& out, double points) {
    XmlTail w(out);
    AppendPoints(w, points);
}

void AppendQuoteBorders(std::string& s, uint32_t bar, uint32_t fill, double left) {
    Lit(s, " fo:padding-top=\"4pt\" fo:padding-bottom=\"4pt\" fo:padding-right=\"8pt\" fo:padding-left=\"");
    AppendPoints(s, left);
    for (const char* side : { "top", "bottom", "right" }) {
        Lit(s, "\" fo:border-");
        s += side;
        Lit(s, "=\"0.5pt solid ");
        AppendColor(s, fill);
    }
    Lit(s, "\" fo:border-left=\"");
    AppendPoints(s, kQuoteBar);
    Lit(s, " solid ");
    AppendColor(s, bar);
    s += '"';
}

void AppendListLevel(std::string& s, ListKind kind, int level, double edge, double hanging) {
    static constexpr const char* kBullets[] = { "\xE2\x80\xA2", "\xE2\x97\xA6", "\xE2\x96\xAA" };
    const bool bullets = kind == ListKind::Bullets;
    s += bullets ? "<text:list-level-style-bullet text:level=\"" : "<text:list-level-style-number text:level=\"";
    AppendUnsigned(s, static_cast<uint64_t>(level) + 1);
    if (bullets) {
        Lit(s, "\" text:bullet-char=\"");
        s += kBullets[level % 3];
    } else {
        s += kind == ListKind::Numbers ? "\" style:num-suffix=\".\" style:num-format=\"1" : "\" style:num-format=\"";
    }
    Lit(s, "\"><style:list-level-properties text:list-level-position-and-space-mode=\"label-alignment\">"
           "<style:list-level-label-alignment text:label-followed-by=\"");
    if (kind == ListKind::Tasks) {
        Lit(s, "nothing");
    } else {
        Lit(s, "listtab\" text:list-tab-stop-position=\"");
        AppendPoints(s, edge);
    }
    Lit(s, "\" fo:text-indent=\"");
    AppendPoints(s, -hanging);
    Lit(s, "\" fo:margin-left=\"");
    AppendPoints(s, edge);
    Lit(s, "\"/></style:list-level-properties>");
    if (bullets) Lit(s, "<style:text-properties style:font-name=\"Text\"/></text:list-level-style-bullet>");
    else Lit(s, "</text:list-level-style-number>");
}

Layout MakeLayout(const PdfOptions& options) {
    const PdfPageSize page = ResolvePageSize(options.pageSize);
    Layout layout;
    layout.pageWidth = page.width;
    layout.pageHeight = page.height;
    layout.margin = ResolveMarginPoints(options.margin, page);
    layout.textWidth = page.width - 2.0 * layout.margin;
    layout.textHeight = page.height - 2.0 * layout.margin;
    layout.bodySize = options.style == PdfStyle::Tech ? 10.5 : 11.5;
    return layout;
}

class Builder::Impl {
public:
    Impl(Builder& owner, const PdfOptions& buildOptions, const Colors& buildColors, const Layout& buildLayout,
        const ExportParse& buildParse)
        : b(owner), options(buildOptions), colors(buildColors), layout(buildLayout), parse(buildParse), out(&owner.body) {}

    Builder& b;
    const PdfOptions& options;
    const Colors& colors;
    const Layout& layout;
    const ExportParse& parse;
    InlineRuns runs[2];               // the text's, and a note's written in the midst of them

    // Every bookmark a link may go to, by the index files keep: its name ("_h3"), whether it was
    // placed, and for a note's first reference its note's bookmark.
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
    uint32_t referencedNotes = 0;     // the notes all files' text refers to

    std::string* const out;           // the body
    size_t file = 0;
    bool anyContent = false;          // a block was written: a new file or a page break starts a page
    Break pendingBreak = Break::None; // how the next paragraph or table of the text begins
    std::vector<uint32_t> pending;    // bookmarks for the start of the next paragraph
    bool contentsWritten = false;
    size_t filledEnd = 0;             // where in `body` the last quote or code block of paragraphs ended
    size_t boxStart = SIZE_MAX;       // and where the last quote's box began
    std::string folder;               // a book's: that of the file being written in the book's (LinkFolder)
    size_t nextOffer = EntryStream::kStreamFromBytes;   // the body's size at which OfferBody runs next

    // The automatic styles written so far, by what they are (AutoStyle).
    std::unordered_map<uint64_t, uint32_t> styles;
    uint32_t tables = 0;              // names of tables, pictures and lists, which each want one
    uint32_t drawings = 0;
    uint32_t listNames = 0;

    // The lists around what is being written, outermost first, in the container (the text, a
    // table's cell, a note) that has them. The first `openLists` are open in the markup, each with an
    // item open but the innermost while it begins one: a table, which no list may hold, closes them
    // all, and what follows it in the item opens them again (OpenItem).
    struct OpenList {
        ListKind kind;
        bool header = false;          // what is open is a text:list-header: no label, no number
        bool item = false;            // an item is open
        bool numbers = false;         // the item has had a numbered list: the next one starts over
        bool resumed = false;         // closed for a table: the next item says its number
        uint32_t name = 0;            // the outermost: its xml:id
        uint32_t style = 0;           // its automatic style, 0 for the named one of its kind
        int edge = 0;                 // twips from the container's edge to its items' text
        int hanging = 0;              // and from there back to its labels
    };
    std::vector<OpenList> lists;
    size_t openLists = 0;

    // The container the blocks being written are in.
    struct Context {
        uint8_t bar = 0;              // a quote of paragraphs around: Para::bar
        int barEdge = 0;              // where that quote stands, in twips: its bar is there also beside lists in it
        int shift = 0;                // twips the blocks of a note after its first paragraph are set in
        bool note = false;            // a note's text
        bool box = false;             // in a quote's box (WriteQuoteBox)
        double inset = 0;             // of the text width, what the boxes and cells around take
        const Block* last = nullptr;  // the block that ends the box
    };
    Context ctx;

    // The paragraph being written: what it is, its tag at [begin, end) of `body`.
    struct Written {
        Para para;
        Break start = Break::None;
        size_t begin = 0;
        size_t end = 0;
    };
    Written current;
    Style textStyle = Style::Body;    // of the text being written, a cell's too, which its formulas take
    bool blank = true;                // the last character written was a blank, or none came yet: XML drops another
    bool gap = true;                  // a blank stands before what follows, or a line begins (FlowingText)
    bool shown = false;               // it holds something
    bool afterDisplay = false;        // it is a display formula's: its sentence goes on in the next one
    uint8_t sentenceAlign = 0;        // as its other paragraphs are aligned
    bool inNote = false;              // a note stands in it, which is being written: its tag may yet change
    std::string flowing;              // FlowingText's
    std::vector<std::vector<int>> noteStops;   // where the columns of the tables in notes end, in twentieths of a point

    // The notes of the file being written: whether each one's text is written or waits in
    // `appended`, in turn, for the end of the note being written. The notes of the files before it:
    // those their text refers to, and those only their notes do.
    std::vector<uint8_t> written;
    std::vector<size_t> appended;
    uint32_t textNotes = 0;
    uint32_t otherNotes = 0;

    std::vector<uint8_t> codeClasses;
    std::string codeText;             // a code block's text with CRLF line ends made LF
    MathParseResult mathParse;        // a formula's parse and its annotation, reused
    std::string star;

    // Whether writing ends: the build was cancelled, or what was written passed kMaxOutputBytes.
    bool Stopped() {
        if (!b.cancelled && CancelSet(options.cancel)) b.cancelled = true;
        if (!b.tooLarge && b.pictures.Bytes() + b.formulaBytes + b.streamedBytes + b.body.size() > kMaxOutputBytes) b.tooLarge = true;
        return b.cancelled || b.tooLarge;
    }

    uint32_t NewTarget(char kind, uint64_t number) {
        std::string name{ '_', kind };
        AppendUnsigned(name, number);
        targets.push_back(std::move(name));
        placed.push_back(false);
        noteOfReference.push_back(kNone);
        return static_cast<uint32_t>(targets.size() - 1);
    }

    uint32_t HeadingTarget(const char* text) const {
        const auto found = headingIndex.find(text);
        return found == headingIndex.end() ? kNone : found->second.target;
    }

    // ---- index ----------------------------------------------------------------------------------
    // The bookmarks links to file `index` may name (IndexAnchors, as the DOCX's).
    void Index(size_t index) {
        SourceFile& f = b.files[index];
        f.top = NewTarget('f', index);
        IndexAnchors(f, [&](char kind, const Block& block, const std::string&) {
            if (kind == 'h') {
                const uint32_t target = NewTarget('h', headings++);
                headingIndex.emplace(block.text.data(), HeadingIndex{ target, std::clamp(block.level, 1, 6) });
                return target;
            }
            if (kind == 'a') {
                const uint32_t target = NewTarget('a', anchorCount++);
                anchorTargets.emplace(&block, target);
                return target;
            }
            if (kind == 'n') return NewTarget('n', ++noteNames);
            const uint32_t reference = NewTarget('r', noteNames);
            noteOfReference.back() = f.noteTargets.back();
            return reference;
        });
        if (f.notes != nullptr) referencedNotes += static_cast<uint32_t>(std::min(f.notes->referenced, f.notes->notes.size()));
    }
    // A book's part: its heading.
    void IndexPart(const std::string& title) {
        headingIndex.emplace(title.data(), HeadingIndex{ NewTarget('h', headings++), 1 });
    }

    // ---- files ----------------------------------------------------------------------------------
    void Write(size_t index) {
        file = index;
        const SourceFile& f = b.files[index];
        ctx = Context();
        if (parse.book != nullptr) b.pictures.SetChapter(f.path);   // as the PDF does, for every file
        if (parse.book != nullptr) folder = parse.LinkFolder(f.bookIndex);
        const size_t notesInFile = f.notes != nullptr ? f.notes->notes.size() : 0;
        written.assign(notesInFile, 0);
        std::unique_ptr<FootnoteLabels> footnoteLabels;
        if (notesInFile != 0) footnoteLabels.reset(new FootnoteLabels(f.notes->numbers));
        if (!b.stream) out->reserve(std::min(out->size() + kMinBodyRoom + f.sourceBytes * kMarkupFactor, EntryStream::kBuilderRoom));
        if (anyContent) pendingBreak = Break::Page;   // a book's file begins a page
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
                if (content) pendingBreak = Break::Page;
                at++;
                continue;
            }
            if (!Writes(blocks[at])) {
                at++;
                continue;
            }
            content = true;
            at = WriteBlockAt(blocks, at);
        }
        if (!pending.empty()) {
            // A file without a block: its top on an empty paragraph.
            StartParagraph(Para());
            EndParagraph();
        }
        // The notes no written reference placed, after the file's text each with its number.
        ctx = Context();
        ctx.note = true;
        for (size_t number = 1; number <= notesInFile && !Stopped(); number++) {
            if (written[number - 1] == 0) WriteNotes(number, true);
        }
        if (notesInFile != 0) {
            textNotes += static_cast<uint32_t>(f.notes->referenced);
            otherNotes += static_cast<uint32_t>(notesInFile - f.notes->referenced);
        }
    }

    // Whether a top-level block writes anything: a table of contents once in the flow, an anchor
    // with its target.
    bool Writes(const Block& block) const {
        if (block.type == BlockType::Contents) return !contentsWritten && !parse.contentsPage && !parse.contents.empty();
        if (block.type == BlockType::Anchor) return anchorTargets.count(&block) != 0;
        return true;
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
        case BlockType::Contents:
            if (Writes(block)) WriteContents();
            break;
        case BlockType::Anchor: {
            const auto found = anchorTargets.find(&block);
            if (found != anchorTargets.end()) pending.push_back(found->second);
            break;
        }
        }
        return at + 1;
    }

    // ---- automatic styles -----------------------------------------------------------------------
    // The number N of an automatic style ("P3", "T1", ...) of the facts `key` tells, and whether it
    // is new: its caller then writes it. The key's top four bits are the kind.
    enum class AutoStyle : uint8_t { Paragraph = 1, Table, Column, Cell, BoxCell, Frame, List };
    std::pair<uint32_t, bool> Automatic(AutoStyle kind, uint64_t facts) {
        const auto added = styles.emplace(static_cast<uint64_t>(kind) << 60 | facts, static_cast<uint32_t>(styles.size() + 1));
        return { added.first->second, added.second };
    }

    static void BreakAttributes(std::string& s, Break kind) {
        if (kind == Break::Page) Lit(s, " fo:break-before=\"page\"");
        else if (kind == Break::Text) Lit(s, " style:page-number=\"1\"");
    }

    uint32_t BarColor(uint8_t bar) const {
        return bar == 1 ? colors.quoteBar : colors.alerts[bar - 1];
    }

    // The automatic style of a paragraph that has more than its named style, 0 for none.
    uint32_t ParagraphStyle(const Para& p, Break start) {
        // A border or a fill in a list item begins at the item's text: with the list's own indents
        // LibreOffice begins it at the label.
        const bool boxed = p.bar != 0 || p.style == Style::Code || p.style == Style::MathSource || p.style == Style::Rule;
        // An alert's and a quote's own style have the bar, but in a note.
        const bool ownBar = p.bar != 0 && !InQuote(p.style);
        const int edge = Edge();
        const bool indented = ownBar || ((boxed || lists.empty()) && edge != 0);
        if (p.align == 0 && !p.keepNext && !indented && p.fill == 0 && !p.last && !p.cut && !p.top && p.stops == 0 && start == Break::None) {
            return 0;
        }
        const uint64_t place = p.stops != 0 ? p.stops
            : (indented ? static_cast<uint64_t>(edge) : 0) | static_cast<uint64_t>(ownBar ? ctx.barEdge : 0) << 14;
        const uint64_t facts = static_cast<uint64_t>(p.style) | static_cast<uint64_t>(p.align) << 8 |
            static_cast<uint64_t>(p.keepNext) << 10 | static_cast<uint64_t>(p.last) << 11 |
            static_cast<uint64_t>(start) << 12 | static_cast<uint64_t>(p.fill) << 14 | static_cast<uint64_t>(p.bar) << 16 |
            static_cast<uint64_t>(p.cut) << 20 | static_cast<uint64_t>(p.top) << 21 | static_cast<uint64_t>(p.labelled && ownBar) << 22 |
            static_cast<uint64_t>(p.stops != 0) << 23 | (place & 0xFFFFFFF) << 24;
        const auto style = Automatic(AutoStyle::Paragraph, facts);
        if (!style.second) return style.first;
        std::string& s = b.automatic;
        Lit(s, "<style:style style:name=\"P");
        AppendUnsigned(s, style.first);
        Lit(s, "\" style:family=\"paragraph\" style:parent-style-name=\"");
        s += kStyleNames[static_cast<size_t>(p.style)];
        if (start == Break::Text) Lit(s, "\" style:master-page-name=\"Standard");
        Lit(s, "\"><style:paragraph-properties");
        BreakAttributes(s, start);
        if (p.align != 0) {
            Lit(s, " fo:text-align=\"");
            s += p.align == 1 ? "left" : p.align == 2 ? "center" : "right";
            s += '"';
        }
        if (p.keepNext) Lit(s, " fo:keep-with-next=\"always\"");
        // Both sides of the paragraph together: of a style that has one LibreOffice takes the other as 0.
        if (p.top) {
            Lit(s, " fo:margin-top=\"0pt\" fo:margin-bottom=\"");
            AppendPoints(s, SpaceAfter(p.style));
            s += '"';
        } else if (p.last) {
            Lit(s, " fo:margin-bottom=\"8pt\"");
        } else if (p.cut) {
            Lit(s, " fo:margin-bottom=\"0pt\"");
        }
        if (p.fill != 0) {
            Lit(s, " fo:background-color=\"");
            AppendColor(s, p.fill == 1 ? colors.inserted : colors.deleted);
            s += '"';
        }
        // A bar stands at the quote's edge however deep in lists the paragraph is, `lead` before the
        // text. LibreOffice begins an item's bar at the label, which the list's indent sets before the
        // margin; the text beside the label goes to a tab stop.
        double left = edge / 20.0, lead = 0.0;
        if (p.bar != 0) {
            left = ctx.barEdge / 20.0 + kQuoteMargin;
            lead = edge / 20.0 + kQuoteInset - left;
            if (p.labelled) {
                left += lists.back().hanging / 20.0;
                lead -= lists.back().hanging / 20.0;
            }
        }
        if (indented) {
            Lit(s, " fo:margin-left=\"");
            AppendPoints(s, left);
            s += '"';
            if (!p.labelled) Lit(s, " fo:text-indent=\"0pt\"");
        }
        if (ownBar) {   // whole, as LibreOffice takes the named style's padding only with its borders
            Lit(s, " fo:padding-top=\"0pt\" fo:padding-bottom=\"0pt\" fo:padding-right=\"0pt\" fo:padding-left=\"");
            AppendPoints(s, lead - kQuoteBar);
            Lit(s, "\" fo:border-top=\"none\" fo:border-bottom=\"none\" fo:border-right=\"none\" fo:border-left=\"");
            AppendPoints(s, kQuoteBar);
            Lit(s, " solid ");
            AppendColor(s, BarColor(p.bar));
            s += '"';
        }
        const bool stop = p.labelled && p.bar != 0;
        if (!stop && p.stops == 0) {
            Lit(s, "/></style:style>");
            return style.first;
        }
        Lit(s, "><style:tab-stops>");
        const auto tabStop = [&s](double position) {
            Lit(s, "<style:tab-stop style:position=\"");
            AppendPoints(s, position);
            Lit(s, "\"/>");
        };
        if (stop) {
            tabStop(lead);
        } else {
            const std::vector<int>& ends = noteStops[p.stops - 1];
            for (size_t column = 0; column + 1 < ends.size(); column++) tabStop(lead + ends[column] / 20.0);
        }
        Lit(s, "</style:tab-stops></style:paragraph-properties></style:style>");
        return style.first;
    }

    static bool InQuote(Style style) { return style >= Style::Quote && style <= Style::AlertCite; }

    // The styles with space before them, and that after them (odt.cpp's NamedStyles).
    static bool HasSpaceBefore(Style style) {
        return (style >= Style::Heading1 && style <= Style::QuoteHeading6) || style == Style::Rule || style == Style::Figure ||
            style == Style::ContentsHeading;
    }
    static double SpaceAfter(Style style) {
        if (style == Style::Rule) return 11.0;
        if (style == Style::Figure) return 10.0;
        return style == Style::Heading1 || style == Style::Heading2 || style == Style::ContentsHeading ? 8.0 : 5.0;
    }

    // A frame in the line: a formula, whose place over the baseline its frame says, or a picture,
    // which stands on it. LibreOffice reads the place only from an automatic style.
    static constexpr const char* kFormulaFrame =
        "<style:style style:name=\"fr1\" style:family=\"graphic\" style:parent-style-name=\"Formula\"><style:graphic-properties "
        "style:vertical-pos=\"from-top\" style:vertical-rel=\"baseline\" draw:ole-draw-aspect=\"1\"/></style:style>";
    static constexpr const char* kPictureFrame =
        "<style:style style:name=\"fr2\" style:family=\"graphic\" style:parent-style-name=\"Graphics\"><style:graphic-properties "
        "style:vertical-pos=\"top\" style:vertical-rel=\"baseline\"/></style:style>";
    void FrameStyle(bool formula) {
        if (Automatic(AutoStyle::Frame, formula).second) b.automatic += formula ? kFormulaFrame : kPictureFrame;
    }

    // ---- lists ----------------------------------------------------------------------------------
    // The left edge of what stands in the current list item, outside of lists of the container's blocks, in twips and points.
    int Edge() const { return lists.empty() ? ctx.shift : lists.back().edge; }
    double Indent() const { return Edge() / 20.0; }
    // The width a table, a picture or a formula in the current container may take.
    double AvailableWidth() const {
        const double quote = ctx.bar != 0 ? kQuoteInset + kQuoteRight : 0.0;
        return std::max(36.0, layout.textWidth - ctx.inset - Indent() - quote);
    }

    void CloseItem(OpenList& list) {
        if (!list.item) return;
        if (list.header) Lit(*out, "</text:list-header>");
        else Lit(*out, "</text:list-item>");
        list.item = false;
    }

    // Closes the lists of the container but the `keep` outermost in the markup.
    void CloseLists(size_t keep) {
        while (openLists > keep) {
            CloseItem(lists[openLists - 1]);
            Lit(*out, "</text:list>");
            openLists--;
        }
    }

    // Opens list `openLists` of the container: the outermost under its name, or going on with it
    // where a table closed it.
    void OpenListTag() {
        OpenList& list = lists[openLists];
        static constexpr const char* kStyles[] = { "Bullets", "Numbers", "Tasks" };
        Lit(*out, "<text:list text:style-name=\"");
        if (list.style == 0) {
            *out += kStyles[static_cast<size_t>(list.kind)];
        } else {
            *out += 'L';
            AppendUnsigned(*out, list.style);
        }
        if (openLists == 0) {
            if (list.name != 0) {
                Lit(*out, "\" text:continue-list=\"list");
                AppendUnsigned(*out, list.name);
            }
            list.name = ++listNames;
            Lit(*out, "\" xml:id=\"list");
            AppendUnsigned(*out, list.name);
        }
        Lit(*out, "\">");
        openLists++;
    }

    // Has the lists open to the item what follows belongs to: after a table in it, again, without
    // labels.
    void OpenItem(size_t levels) {
        while (openLists < levels) {
            OpenListTag();
            OpenList& list = lists[openLists - 1];
            list.header = list.item = true;
            Lit(*out, "<text:list-header>");
        }
    }

    // The list `level` deep of the items [begin, end): its labels as far before its text as the levels are apart, further
    // where the widest number takes more. Where that, or a list or note around it, moves its text from where the named
    // style of its kind has it, it has a style of its own.
    OpenList NewList(ListKind kind, size_t level, const std::vector<Block>& blocks, size_t begin, size_t end) {
        constexpr int kStep = static_cast<int>(kListStep * 20.0);
        OpenList list{ kind };
        list.hanging = kStep;
        if (kind == ListKind::Numbers) {
            list.hanging = std::max(kStep, static_cast<int>(NumberRoom(blocks, begin, end, options, layout.bodySize * 20.0)) + 1);
        }
        // From the tenth level on they stand on one another.
        const int last = kListLevels - 1, at = static_cast<int>(std::min<size_t>(level, static_cast<size_t>(last)));
        list.edge = (level == 0 ? ctx.shift + kStep : level <= static_cast<size_t>(last) ? lists.back().edge : lists.back().edge - kStep) + list.hanging;
        if (list.hanging == kStep && list.edge == kStep * (at + 2)) return list;
        const auto style = Automatic(AutoStyle::List, static_cast<uint64_t>(kind) | static_cast<uint64_t>(at) << 4 |
            static_cast<uint64_t>(list.hanging) << 8 | static_cast<uint64_t>(list.edge) << 24);
        list.style = style.first;
        if (style.second) {
            Lit(b.automatic, "<text:list-style style:name=\"L");
            AppendUnsigned(b.automatic, style.first);
            Lit(b.automatic, "\">");
            AppendListLevel(b.automatic, kind, at, list.edge / 20.0, list.hanging / 20.0);
            Lit(b.automatic, "</text:list-style>");
        }
        return list;
    }

    // Consecutive items of one kind as one text:list, an item's other blocks and nested lists inside
    // it. A numbered item whose number does not follow the one before says it. Task items are ☐ and
    // ☑ in the text, in a list without labels; so is a number no list counts to: one below 0 or past
    // kMaxListNumber.
    size_t WriteList(const std::vector<Block>& blocks, size_t begin) {
        const Block& first = blocks[begin];
        const auto kindOf = [](const Block& item) {
            if (item.task != 0) return ListKind::Tasks;
            if (item.type != BlockType::Numbered) return ListKind::Bullets;
            return item.number < 0 || item.number > kMaxListNumber ? ListKind::Tasks : ListKind::Numbers;
        };
        const ListKind kind = kindOf(first);
        size_t end = begin + 1;
        while (end < blocks.size() && blocks[end].type == first.type && kindOf(blocks[end]) == kind) end++;
        const size_t level = lists.size();
        bool startsOver = false;
        if (level != 0) {
            // After a table in the item LibreOffice counts on from the lists before it.
            OpenItem(level);
            startsOver = kind == ListKind::Numbers && (lists.back().numbers || lists.back().resumed);
            lists.back().numbers = lists.back().numbers || kind == ListKind::Numbers;
        }
        lists.push_back(NewList(kind, level, blocks, begin, end));
        long long expected = startsOver ? -1 : 1;
        for (size_t at = begin; at < end && !Stopped(); at++) {
            const Block& item = blocks[at];
            if (openLists > level) {
                CloseItem(lists[level]);
            } else {
                OpenItem(level);
                OpenListTag();
            }
            OpenList& list = lists[level];
            if (kind == ListKind::Numbers && (item.number != expected || (list.resumed && level != 0))) {
                Lit(*out, "<text:list-item text:start-value=\"");
                AppendUnsigned(*out, static_cast<uint64_t>(item.number));
                Lit(*out, "\">");
            } else {
                Lit(*out, "<text:list-item>");
            }
            expected = static_cast<long long>(item.number) + 1;
            list.item = true;
            list.header = list.numbers = list.resumed = false;
            Para p;
            p.style = ctx.note ? NoteStyle() : ctx.box ? Style::QuoteText : Style::List;
            p.bar = ctx.bar;
            p.labelled = true;
            if (item.text.empty() && item.task == 0 && kind != ListKind::Tasks && !item.children.empty()) {
                // An item that begins with a heading is that heading; the line of its label alone goes with what else comes first.
                if (item.children[0].type == BlockType::Heading) {
                    WriteHeading(item.children[0], true);
                    WriteBlocks(item.children, 1);
                    continue;
                }
                p.keepNext = true;
            }
            StartParagraph(p);
            if (item.task != 0) {
                WriteTextRun(item.task == 2 ? "\xE2\x98\x91 " : "\xE2\x98\x90 ", RunProps());
            } else if (kind == ListKind::Tasks) {
                const long long value = item.number;
                std::string number = value < 0 ? "-" : "";
                AppendUnsigned(number, static_cast<uint64_t>(value < 0 ? -value : value));
                Lit(number, ". ");
                WriteTextRun(number, RunProps());
            }
            WriteInlineText(item.text, RunProps());
            EndParagraph();
            WriteBlocks(item.children);
        }
        CloseLists(level);
        lists.pop_back();
        return end;
    }

    // A container of its own (a table's cell, a note) while one lives: what it holds is in no list
    // around it.
    struct Container {
        explicit Container(Impl& owner) : impl(owner), context(owner.ctx), open(owner.openLists) {
            lists.swap(impl.lists);
            impl.openLists = 0;
        }
        ~Container() {
            lists.swap(impl.lists);
            impl.openLists = open;
            impl.ctx = context;
        }
        Impl& impl;
        const Context context;
        const size_t open;
        std::vector<OpenList> lists;
    };

    // ---- paragraphs -----------------------------------------------------------------------------
    Style NoteStyle() const {
        return b.footnotes ? Style::Footnote : Style::Endnote;
    }
    // The paragraph style of text in the current container.
    Style TextStyle() const {
        return ctx.note ? NoteStyle() : ctx.bar != 0 ? Later(Style::Quote, ctx.bar - 1) : ctx.box ? Style::QuoteText : Style::Body;
    }
    double SizeOf(Style style) const {
        const int heading = static_cast<int>(style) - static_cast<int>(Style::Heading1);
        if (heading >= 0 && heading < 6) return kHeadingSizes[heading];
        if (heading >= 6 && heading < 12) return kQuoteHeadingSizes[heading - 6];
        if (style >= Style::Cell && style <= Style::HeaderCellSmallest) return kTableLooks[(static_cast<int>(style) - static_cast<int>(Style::Cell)) / 2].size;
        if (style == Style::Endnote || style == Style::Footnote) return layout.bodySize * kNoteFactor;
        return layout.bodySize;
    }
    uint32_t ColorOf(Style style) const {
        if (style >= Style::Heading1 && style <= Style::QuoteHeading6) return colors.heading;
        return InQuote(style) || style == Style::QuoteText ? colors.quoteText : colors.text;
    }

    void Bookmark(uint32_t target) {
        placed[target] = true;
        XmlTail w(*out);
        w.Lit("<text:bookmark text:name=\"");
        w.Bytes(targets[target]);
        w.Lit("\"/>");
    }

    Break TakeBreak() {
        if (ctx.note) return Break::None;
        const Break start = pendingBreak;
        pendingBreak = Break::None;
        return start;
    }

    void StartParagraph(const Para& p) {
        if (!lists.empty()) OpenItem(lists.size());
        current.para = p;
        current.start = TakeBreak();
        // LibreOffice drops the space before what comes to stand at a page's top, but not after a forced break, nor at the
        // document's start.
        if ((current.start != Break::None || !anyContent) && HasSpaceBefore(p.style)) current.para.top = true;
        current.begin = out->size();
        ParagraphTag(*out, current.para, current.start);
        current.end = out->size();
        // Bookmarks of the place: HTML ids and a file's top before it.
        for (const uint32_t target : pending) Bookmark(target);
        pending.clear();
        anyContent = true;
        BeginText(p.style);
    }

    // Writes the tag of the paragraph being written again, for what `current.para` has become.
    void ChangeParagraph() {
        std::string tag;
        ParagraphTag(tag, current.para, current.start);
        out->replace(current.begin, current.end - current.begin, tag);
        if (b.lastNoteEnd > current.begin) b.lastNoteEnd = b.lastNoteEnd + tag.size() - (current.end - current.begin);
        current.end = current.begin + tag.size();
    }

    // A sentence with a display formula in it goes on in another paragraph, aligned `align`: the one being
    // written loses the space after it and a line break at its end; the next has its style and place.
    RAYOMD_COLD void ContinueSentence(uint8_t align) {
        constexpr std::string_view kBreak = "<text:line-break/>";
        if (out->size() >= kBreak.size() && out->compare(out->size() - kBreak.size(), kBreak.size(), kBreak) == 0) {
            out->resize(out->size() - kBreak.size());
        }
        Para next = current.para;
        current.para.cut = true;
        ChangeParagraph();
        EndParagraph();
        next.align = align;
        next.keepNext = next.labelled = false;
        StartParagraph(next);
    }

    // "<text:p ...>" or "<text:h ...>".
    void ParagraphTag(std::string& to, const Para& p, Break start) {
        const uint32_t own = ParagraphStyle(p, start);
        XmlTail w(to);
        if (p.level != 0) w.Lit("<text:h text:style-name=\"");
        else w.Lit("<text:p text:style-name=\"");
        if (own != 0) {
            w.Byte('P');
            w.Unsigned(own);
        } else {
            const char* const name = kStyleNames[static_cast<size_t>(p.style)];
            w.Bytes(name, std::strlen(name));
        }
        if (p.level != 0) {
            w.Lit("\" text:outline-level=\"");
            w.Unsigned(static_cast<uint64_t>(p.level));
        }
        w.Lit("\">");
    }

    // The text of a paragraph of `style` begins.
    void BeginText(Style style) {
        textStyle = style;
        blank = gap = true;
        shown = afterDisplay = false;
    }

    void EndParagraph(bool heading = false) {
        if (heading) Lit(*out, "</text:h>");
        else Lit(*out, "</text:p>");
        if (out->size() >= nextOffer && !inNote) OfferBody();
    }

    // The body from kStreamFromBytes on goes to a stream a step at a time: its DEFLATE blocks are made on a
    // helper while the rest is written, or here while the bytes are in the cache.
    RAYOMD_COLD void OfferBody() {
        b.apart = true;
        if (!b.stream) {
            if (out->size() < EntryStream::kHereStep) b.stream = EntryStream::Start(kMarkupFactor * SourceBytes(), options.cancel, b.whole);
            else b.stream = EntryStream::Here(options.cancel, b.whole);
        }
        if (!b.stream) {   // no CPU to spare
            nextOffer = EntryStream::kHereStep;
            return;
        }
        const size_t before = out->size();
        nextOffer = b.stream->Offer(*out);   // leaves the body its last bytes
        const size_t taken = before - out->size();
        b.streamedBytes += taken;
        filledEnd -= std::min(filledEnd, taken);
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
        p.bar = ctx.bar;
        StartParagraph(p);
        WriteInlineText(text, RunProps());
        EndParagraph();
    }

    // `labelled`: the first line of a list's item. One in a quote is no part of the outline, so a paragraph.
    void WriteHeading(const Block& block, bool labelled = false) {
        Para p;
        const int level = std::clamp(block.level, 1, 6);
        const bool quoted = ctx.box || ctx.bar != 0;
        p.style = Later(quoted ? Style::QuoteHeading1 : Style::Heading1, level - 1);
        if (!quoted) p.level = level;
        p.top = ctx.box && out->size() == boxStart;   // the box's padding is enough
        p.align = block.align;
        p.bar = ctx.bar;
        p.labelled = labelled;
        StartParagraph(p);
        const uint32_t target = HeadingTarget(block.text.data());
        if (target != kNone) Bookmark(target);
        const auto number = parse.numbers.find(block.text.data());
        if (number != parse.numbers.end()) {
            WriteTextRun(number->second, RunProps());
            WriteTextRun(" ", RunProps());
        }
        if (block.hasMath) WriteMathText(block.text, RunProps());
        else WriteTextRun(block.text, RunProps());
        EndParagraph(!quoted);
    }

    // A quote of paragraphs as Quotations, each with the bar; one that holds other blocks (lists,
    // code, tables, quotes) as a box around them, so that the bar stays where it is beside their
    // indents. A GitHub alert or Obsidian callout the same, under its title, in its colour. In a note,
    // where LibreOffice shows no table, each paragraph in the quote has the bar whatever its block.
    void WriteQuote(const Block& block) {
        KeepApart();
        const uint8_t alert = std::min<uint8_t>(block.alert, 7);
        const auto paragraph = [](const Block& child) { return child.type == BlockType::Paragraph; };
        if (!ctx.note && !std::all_of(block.children.begin(), block.children.end(), paragraph)) {
            WriteQuoteBox(block, alert);
            return;
        }
        const Context saved = ctx;
        ctx.bar = static_cast<uint8_t>(1 + alert);
        ctx.barEdge = Edge();
        WriteQuoteContent(block, alert);
        ctx = saved;
        filledEnd = out->size();
    }

    // Two quotes or code blocks in a row would share one fill: LibreOffice joins paragraphs whose
    // borders are alike, their space between them too. A hairline paragraph keeps them apart.
    void KeepApart() {
        if (filledEnd != out->size() || filledEnd == 0 || (pendingBreak != Break::None && !ctx.note)) return;
        WriteGap();
    }
    void WriteGap() {
        Para p;
        p.style = Style::Gap;
        StartParagraph(p);
        EndParagraph();
    }

    void WriteQuoteContent(const Block& block, uint8_t alert) {
        if (alert != 0) {
            // The title in the alert's colour, bold, on the text and kept with it.
            Para title;
            title.style = TextStyle();
            title.keepNext = true;
            title.cut = true;
            title.bar = ctx.bar;
            StartParagraph(title);
            RunProps props;
            props.alert = alert;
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

    void WriteRule() {
        Para p;
        p.style = Style::Rule;
        StartParagraph(p);
        EndParagraph();
    }

    // ---- tables ---------------------------------------------------------------------------------
    enum class TableSpace : uint8_t { Table, Box, LastBox };   // what is over and under one: a table's, a quote's
    // "<table:table ...>" with its columns, which end at `ends`, `margin` points from the container's edge. A
    // list holds no table: the lists around it end here.
    void StartTable(const std::vector<int>& ends, double margin, TableSpace space) {
        CloseLists(0);
        for (OpenList& list : lists) list.resumed = true;
        const Break start = TakeBreak();
        const auto style = Automatic(AutoStyle::Table, static_cast<uint64_t>(space) << 40 | static_cast<uint64_t>(margin * 40.0) << 2 |
            static_cast<uint64_t>(start));
        std::string& s = b.automatic;
        if (style.second) {
            Lit(s, "<style:style style:name=\"Table");
            AppendUnsigned(s, style.first);
            Lit(s, "\" style:family=\"table\"");
            if (start == Break::Text) Lit(s, " style:master-page-name=\"Standard\"");
            Lit(s, "><style:table-properties table:align=\"margins\" table:border-model=\"collapsing\" fo:margin-left=\"");
            AppendPoints(s, margin);
            // The space over and below a quote is the same whether it is paragraphs or a box: LibreOffice puts what makes
            // a line higher than its font over the first one's border, but not over a cell. A box that ends another ends with it.
            Lit(s, "\" fo:margin-right=\"0pt\" fo:margin-top=\"");
            AppendPoints(s, space == TableSpace::Table ? 0.0 : layout.bodySize * 0.23);
            Lit(s, "\" fo:margin-bottom=\"");
            s += space == TableSpace::Table ? "9pt\"" : space == TableSpace::Box ? "5pt\"" : "0pt\"";
            BreakAttributes(s, start);
            Lit(s, "/></style:style>");
        }
        anyContent = true;
        Lit(*out, "<table:table table:name=\"Table");
        AppendUnsigned(*out, ++tables);
        Lit(*out, "\" table:style-name=\"Table");
        AppendUnsigned(*out, style.first);
        Lit(*out, "\">");
        // A style a width; columns in a row of the same one as one element.
        for (size_t c = 0; c < ends.size();) {
            const int width = ends[c] - (c == 0 ? 0 : ends[c - 1]);
            size_t next = c + 1;
            while (next < ends.size() && ends[next] - ends[next - 1] == width) next++;
            const auto column = Automatic(AutoStyle::Column, static_cast<uint64_t>(width));
            if (column.second) {
                Lit(s, "<style:style style:name=\"Column");
                AppendUnsigned(s, column.first);
                Lit(s, "\" style:family=\"table-column\"><style:table-column-properties style:rel-column-width=\"");
                AppendUnsigned(s, static_cast<uint64_t>(width));
                Lit(s, "*\"/></style:style>");
            }
            Lit(*out, "<table:table-column table:style-name=\"Column");
            AppendUnsigned(*out, column.first);
            if (next - c > 1) {
                Lit(*out, "\" table:number-columns-repeated=\"");
                AppendUnsigned(*out, next - c);
            }
            Lit(*out, "\"/>");
            c = next;
        }
    }

    // A one-cell table on the quote's fill, its left border the bar: its blocks inside as they are
    // anywhere, their paragraphs in the quote's text colour. Not in a note (WriteQuote).
    void WriteQuoteBox(const Block& block, uint8_t alert) {
        const double inset = ctx.inset + Indent() + kQuoteInset + kQuoteRight;
        StartTable({ 1 }, Indent() + kQuoteMargin + kQuoteBar / 2, &block == ctx.last ? TableSpace::LastBox : TableSpace::Box);
        const auto style = Automatic(AutoStyle::BoxCell, alert);
        if (style.second) {
            std::string& s = b.automatic;
            Lit(s, "<style:style style:name=\"Quote");
            AppendUnsigned(s, style.first);
            Lit(s, "\" style:family=\"table-cell\"><style:table-cell-properties fo:background-color=\"");
            AppendColor(s, colors.quoteFill);
            // The table's edge is the middle of the bar. No padding at the bottom: the 5 points after the last
            // paragraph stand in the cell.
            Lit(s, "\" fo:padding-top=\"4.5pt\" fo:padding-bottom=\"0pt\" fo:padding-left=\"");
            AppendPoints(s, kQuoteInset - kQuoteMargin - kQuoteBar / 2);
            Lit(s, "\" fo:padding-right=\"");
            AppendPoints(s, kQuoteRight);
            Lit(s, "\" fo:border-top=\"none\" fo:border-bottom=\"none\" fo:border-right=\"none\" fo:border-left=\"");
            AppendPoints(s, kQuoteBar);
            Lit(s, " solid ");
            AppendColor(s, BarColor(static_cast<uint8_t>(1 + alert)));
            Lit(s, "\"/></style:style>");
        }
        Lit(*out, "<table:table-row><table:table-cell table:style-name=\"Quote");
        AppendUnsigned(*out, style.first);
        Lit(*out, "\">");
        {
            const Container cell(*this);
            ctx = Context();
            ctx.box = true;
            ctx.inset = inset;
            boxStart = out->size();
            if (!block.children.empty()) ctx.last = &block.children.back();
            WriteQuoteContent(block, alert);
        }
        Lit(*out, "</table:table-cell></table:table-row></table:table>");
    }

    // Columns as wide as their content wants them (TableColumns); the header row repeats on each page;
    // cell alignment by column.
    void WriteTable(const Block& block) {
        if (block.rows.empty()) return;
        const size_t columns = block.rows.Columns();
        if (ctx.note) {
            WriteNoteTable(block, columns);
            return;
        }
        const double width = AvailableWidth();
        const TableColumns::Fitted fitted = TableColumns(block.rows, 0, columns).Fit(std::max(static_cast<int>(width * 20.0), static_cast<int>(columns)));
        const std::vector<int>& ends = fitted.ends;
        const TableLook& look = kTableLooks[fitted.look];
        const char* const size = kTableSizes[fitted.look];   // what the names of its styles end with
        // What a formula in a cell of column `c` may not take of the text's width: the other columns, the padding.
        const auto insetOf = [&](size_t c) {
            return layout.textWidth - (ends[c] - (c == 0 ? 0 : ends[c - 1])) / 20.0 + 2.0 * look.padding + 1.0;
        };
        StartTable(ends, Indent(), TableSpace::Table);
        if (Automatic(AutoStyle::Cell, fitted.look).second) {
            std::string& s = b.automatic;
            for (const char* name : { "Cell", "HeaderCell" }) {
                Lit(s, "<style:style style:name=\"");
                s += name;
                s += size;
                Lit(s, "\" style:family=\"table-cell\"><style:table-cell-properties");
                const std::pair<const char*, double> sides[] = { { "top", look.above }, { "bottom", look.above }, { "left", look.padding },
                                                                 { "right", look.padding } };
                for (const auto& side : sides) {
                    Lit(s, " fo:padding-");
                    s += side.first;
                    Lit(s, "=\"");
                    AppendPoints(s, side.second);
                    s += '"';
                }
                Lit(s, " fo:border=\"0.5pt solid ");
                AppendColor(s, colors.border);
                if (name[0] == 'H') {
                    Lit(s, "\" fo:background-color=\"");
                    AppendColor(s, colors.tableFill);
                }
                Lit(s, "\"/></style:style>");
            }
        }
        const Container cells(*this);
        const auto paragraph = [&](size_t column, Style style) {
            const int align = block.rows.Align(column);
            Para p;
            p.style = Later(style, 2 * static_cast<int>(fitted.look));
            p.align = align == 0 ? 2 : align == 1 ? 3 : 0;
            return p;
        };
        const TableRows::Row titles = block.rows[0];
        Lit(*out, "<table:table-header-rows><table:table-row>");
        for (size_t c = 0; c < columns; c++) {
            Lit(*out, "<table:table-cell table:style-name=\"HeaderCell");
            *out += size;
            Lit(*out, "\">");
            StartParagraph(paragraph(c, Style::HeaderCell));
            ctx.inset = insetOf(c);
            if (c < titles.size()) WriteCellText(block, titles[c], RunProps());
            EndParagraph();
            Lit(*out, "</table:table-cell>");
        }
        Lit(*out, "</table:table-row></table:table-header-rows>");
        // What each column's cells begin with, their paragraph too: no bookmark, break or list is left for one after the
        // header.
        std::vector<std::string> starts(block.rows.size() > 1 ? columns : 0);
        for (size_t c = 0; c < starts.size(); c++) {
            Lit(starts[c], "<table:table-cell table:style-name=\"Cell");
            starts[c] += size;
            Lit(starts[c], "\">");
            ParagraphTag(starts[c], paragraph(c, Style::Cell), Break::None);
        }
        for (size_t row = 1; row < block.rows.size() && !Stopped(); row++) {
            const TableRows::Row texts = block.rows[row];
            Lit(*out, "<table:table-row>");
            for (size_t c = 0; c < columns; c++) {
                XmlTail(*out).Bytes(starts[c]);
                BeginText(Later(Style::Cell, 2 * static_cast<int>(fitted.look)));
                if (block.hasMath) ctx.inset = insetOf(c);
                if (c < texts.size()) WriteCellText(block, texts[c], RunProps());
                Lit(*out, "</text:p></table:table-cell>");
            }
            Lit(*out, "</table:table-row>");
            if (out->size() >= nextOffer) OfferBody();
        }
        Lit(*out, "</table:table>");
    }

    void WriteCellText(const Block& block, std::string_view text, const RunProps& base) {
        if (block.hasMath) WriteMathText(text, base);
        else WriteInlineText(text, base);
    }

    // A table in a note, where LibreOffice shows none: a paragraph a row, its cells at tab stops where the
    // columns would begin, the header bold.
    void WriteNoteTable(const Block& block, size_t columns) {
        noteStops.push_back(TableColumns(block.rows, 0, columns).Ends(
            std::max(static_cast<int>(AvailableWidth() * 20.0), static_cast<int>(columns)), SizeOf(NoteStyle()) * 20.0, 60.0));
        for (size_t row = 0; row < block.rows.size() && !Stopped(); row++) {
            Para p;
            p.style = NoteStyle();
            p.keepNext = row == 0;
            p.bar = ctx.bar;
            p.stops = static_cast<uint32_t>(noteStops.size());
            StartParagraph(p);
            RunProps props;
            props.bold = row == 0;
            const TableRows::Row texts = block.rows[row];
            for (size_t c = 0; c < texts.size(); c++) {
                if (c > 0) {
                    Lit(*out, "<text:tab/>");
                    shown = gap = true;
                    blank = false;
                }
                WriteCellText(block, texts[c], props);
            }
            EndParagraph();
        }
    }

    // ---- code -----------------------------------------------------------------------------------
    // A paragraph a line in the code style, so that a diff's added and removed lines take their
    // tint; highlighted code as a span a stretch of one colour, in the styles Code1 to Code9.
    void WriteCode(const Block& block) {
        const std::string_view text = CodeText(block, codeText);
        const uint8_t language = block.codeLanguage;
        const bool highlight = language != 0 && language != kMermaidCode && options.highlightCode && !text.empty();
        if (highlight) {
            codeClasses.resize(text.size());
            ClassifyCode(language, text, codeClasses.data());
        }
        if (language == kMermaidCode && options.diagrams && WriteDiagram(text)) return;
        WriteCodeLines(text, highlight, Style::Code);
    }

    void WriteCodeLines(std::string_view text, bool highlight, Style style) {
        KeepApart();
        size_t line = 0;
        size_t next = text.find('\n');
        for (;;) {
            if (Stopped()) return;
            Para p;
            p.style = style;
            p.bar = ctx.bar;
            p.last = next == std::string_view::npos;
            const size_t lineEnd = p.last ? text.size() : next;
            if (!p.last) {   // no line alone at a page's foot or top
                next = text.find('\n', lineEnd + 1);
                p.keepNext = line == 0 || next == std::string_view::npos;
            }
            if (highlight && lineEnd > line) {
                const uint8_t first = codeClasses[line];
                p.fill = first == kCodeInserted ? 1 : first == kCodeDeleted ? 2 : 0;
            }
            StartParagraph(p);
            RunProps props;
            props.plainCode = true;
            if (!highlight) {
                WriteTextRun(text.substr(line, lineEnd - line), props);
            } else {
                for (size_t at = line; at < lineEnd;) {
                    props.token = kCodeColorOfClass[codeClasses[at] & 15];
                    const size_t end = CodeRunEnd(text, codeClasses.data(), at, lineEnd);
                    WriteTextRun(text.substr(at, end - at), props);
                    at = end;
                }
            }
            EndParagraph();
            if (p.last) break;
            line = lineEnd + 1;
        }
        filledEnd = out->size();
    }

    // ---- formulas -------------------------------------------------------------------------------
    // A formula as an embedded object of MathML (mathml.cpp), its frame the box LibreOffice lays it
    // out in, in text of `style`: made before what holds it is begun, as one past the parser's
    // limits, the build's or half the line's width has none (false).
    struct FormulaFrame {
        double width = 0, height = 0, ascent = 0;
    };
    bool MakeFormula(std::string_view tex, bool display, Style style, FormulaFrame& frame) {
        if (b.formulaBytes >= kMaxFormulaBytes || !b.pictures.Room(1)) return false;
        const double size = SizeOf(style);
        std::string xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
        MathMlBox box;
        if (!AppendMathMl(xml, tex, display, mathParse, star, box, FormulaColor(ColorOf(style)))) return false;
        const double height = box.ascent + box.descent;
        const double scale = std::min(1.0, std::min(AvailableWidth() / (box.width * size), layout.textHeight / (height * size)));
        if (scale < kMinFormulaScale) return false;
        frame = { box.width * size * scale, height * size * scale, box.ascent * size * scale };
        FrameStyle(true);
        b.formulaBytes += xml.size();
        b.formulas.push_back(std::move(xml));
        b.pictures.otherFiles++;
        return true;
    }

    // The frame of the formula made last.
    void WriteFormulaFrame(std::string_view tex, const FormulaFrame& frame) {
        XmlTail w(*out);
        w.Lit("<draw:frame draw:style-name=\"fr1\" draw:name=\"Formula");
        w.Unsigned(b.formulas.size());
        w.Lit("\" text:anchor-type=\"as-char\" svg:width=\"");
        AppendPoints(w, frame.width);
        w.Lit("\" svg:height=\"");
        AppendPoints(w, frame.height);
        w.Lit("\" svg:y=\"");
        AppendPoints(w, -frame.ascent);
        w.Lit("\" draw:z-index=\"0\"><draw:object xlink:href=\"./Formula");
        w.Unsigned(b.formulas.size());
        w.Lit("\" xlink:type=\"simple\" xlink:show=\"embed\" xlink:actuate=\"onLoad\"/><svg:title>");
        w.Text(tex);
        w.Lit("</svg:title></draw:frame>");
    }

    // A formula of a sentence: inline in its paragraph; a display formula in a centred one of its own, which
    // cuts the sentence's paragraph in two. One without a frame shows its TeX, its delimiters kept, as inline
    // code.
    void WriteFormula(std::string_view tex, bool display) {
        // The first thing after a list's label stays inline: the label stands at its line's start.
        if (display && !shown && current.para.labelled) display = false;
        GoOn();
        FormulaFrame frame;
        if (!MakeFormula(tex, display, textStyle, frame)) {
            std::string source = display ? "$$" : "$";
            source += tex;
            source += display ? "$$" : "$";
            RunProps props;
            props.code = true;
            WriteTextRun(source, props);
            return;
        }
        if (display) {
            sentenceAlign = current.para.align;
            if (shown) {
                ContinueSentence(2);
            } else {
                current.para.align = 2;
                ChangeParagraph();
            }
        }
        WriteFormulaFrame(tex, frame);
        shown = true;
        afterDisplay = gap = display;
        blank = false;
    }

    // After a display formula in a sentence what follows it stands in a paragraph of its own.
    void GoOn() {
        if (afterDisplay) ContinueSentence(sentenceAlign);
    }

    // A display formula: a centred paragraph of its frame; its TeX a paragraph a line when it has
    // none.
    void WriteMathBlock(const Block& block) {
        std::string_view tex = block.text;
        while (!tex.empty() && tex.back() == '\n') tex.remove_suffix(1);
        Para p;
        p.style = TextStyle();
        p.align = 2;
        p.bar = ctx.bar;
        FormulaFrame frame;
        if (!MakeFormula(tex, true, p.style, frame)) {
            WriteCodeLines(tex, false, Style::MathSource);
            return;
        }
        StartParagraph(p);
        WriteFormulaFrame(tex, frame);
        EndParagraph();
    }

    // Heading and cell text with formulas (Block::hasMath): plain text, formulas and note marks.
    void WriteMathText(std::string_view text, const RunProps& base) {
        ForEachMathTextSegment(text, [&](std::string_view segment, bool isMath) {
            if (!isMath) WriteTextRun(segment, base);
            else if (segment[0] == kNoteMark) WriteNoteReference(NoteMarkNumber(segment));
            else WriteFormula(segment, false);
        });
    }

    // ---- table of contents ----------------------------------------------------------------------
    // An index of the headings from the table's top level on, `--toc-depth` of them, its body the
    // entries, each a link to its heading with a reference to its page: a reader updates the index
    // from its source.
    void WriteContents() {
        contentsWritten = true;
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
        const int deepest = std::min(top + std::clamp(options.tocDepth, 1, 6) - 1, 9);
        Lit(*out, "<text:table-of-content text:name=\"Contents\"><text:table-of-content-source text:outline-level=\"");
        AppendUnsigned(*out, static_cast<uint64_t>(deepest));
        Lit(*out, "\"><text:index-title-template text:style-name=\"Contents_20_Heading\">Contents</text:index-title-template>");
        for (int level = 1; level <= deepest; level++) {
            Lit(*out, "<text:table-of-content-entry-template text:outline-level=\"");
            AppendUnsigned(*out, static_cast<uint64_t>(level));
            Lit(*out, "\" text:style-name=\"Contents_20_");
            AppendUnsigned(*out, static_cast<uint64_t>(level));
            Lit(*out, "\"><text:index-entry-link-start text:style-name=\"Index_20_Link\"/><text:index-entry-text/>"
                      "<text:index-entry-tab-stop style:type=\"right\" style:leader-char=\".\"/><text:index-entry-page-number/>"
                      "<text:index-entry-link-end/></text:table-of-content-entry-template>");
        }
        Lit(*out, "</text:table-of-content-source><text:index-body><text:index-title text:name=\"Contents_Head\">");
        Para p;
        p.style = Style::ContentsHeading;
        StartParagraph(p);
        WriteTextRun("Contents", RunProps());
        EndParagraph();
        Lit(*out, "</text:index-title>");
        int previous = 0;
        for (const ContentsEntry& entry : entries) {
            const int level = std::max(1, std::min(entry.level, previous + 1));
            previous = level;
            p.style = Later(Style::Contents1, std::min(top + level - 1, 9) - 1);
            StartParagraph(p);
            const uint32_t target = HeadingTarget(entry.heading);
            if (target != kNone) {
                Lit(*out, "<text:a xlink:type=\"simple\" xlink:href=\"#");
                *out += targets[target];
                Lit(*out, "\" text:style-name=\"Index_20_Link\" text:visited-style-name=\"Index_20_Link\">");
            }
            WriteTextRun(entry.text.empty() ? std::string_view("Untitled") : std::string_view(entry.text), RunProps());
            if (target != kNone) {
                // The page of the heading, which only the reader knows.
                Lit(*out, "<text:tab/><text:bookmark-ref text:reference-format=\"page\" text:ref-name=\"");
                *out += targets[target];
                Lit(*out, "\"/></text:a>");
            }
            EndParagraph();
        }
        Lit(*out, "</text:index-body></text:table-of-content>");
    }

    // ---- pictures -------------------------------------------------------------------------------
    uint32_t ShowImage(const ImageSource& source) {
        return Stopped() ? kNone : b.pictures.Show(source, RayoMd::File::ParentOf(b.files[file].path));
    }

    // An image block: its pictures side by side, one of a row that cannot be shown as its alt text
    // among them; with none to show, the PDF's fallback paragraph. Each counts in failedImages.
    void WriteImage(const Block& block) {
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
        const bool any = std::any_of(items.begin(), items.end(), [](const Shown& item) { return item.media != kNone; });
        if (!any) {
            WriteImageFallback(block);
            return;
        }
        Para p;
        p.style = Style::Figure;
        // A picture alone is centred, a row of them begins at the left, as in the PDF.
        p.align = block.align == 0 && !image.row.empty() ? 1 : block.align == 2 ? 0 : block.align;
        p.bar = ctx.bar;
        StartParagraph(p);
        const double maxW = AvailableWidth();
        for (const Shown& item : items) {
            if (&item != items.data()) WriteTextRun(" ", RunProps());
            if (item.media == kNone) {
                WriteLinkedText(*item.source, *item.alt);
                continue;
            }
            const bool linked = !item.source->link.empty() && OpenLink(item.source->link, true);
            double width = 0, height = 0;
            FitPicture(b.pictures.all[item.media], *item.source, maxW, layout.textHeight, width, height);
            WriteDrawing(*out, item.media, width, height, *item.alt);
            blank = gap = false;
            if (linked) Lit(*out, "</draw:a>");
        }
        EndParagraph();
    }

    // A diagram as an SVG picture with its PNG (PictureStore::Diagram), centred as the PDF draws it,
    // its source the alternative text; false, and it is its code, when it cannot be.
    bool WriteDiagram(std::string_view source) {
        if (Stopped()) return false;
        const uint32_t picture = b.pictures.Diagram(source);
        if (picture == kNone) return false;
        Para p;
        p.style = Style::Figure;
        p.bar = ctx.bar;
        StartParagraph(p);
        double width = 0, height = 0;
        FitPicture(b.pictures.all[picture], ImageSource(), AvailableWidth(), layout.textHeight, width, height);
        WriteDrawing(*out, picture, width, height, source);
        EndParagraph();
        return true;
    }

    // Picture `index` as a character of its line; the PNG of an SVG after the SVG, which a reader
    // that draws no SVG takes.
    void WriteDrawing(std::string& o, uint32_t index, double width, double height, std::string_view alt) {
        FrameStyle(false);
        const Picture& picture = b.pictures.all[index];
        XmlTail w(o);
        w.Lit("<draw:frame draw:style-name=\"fr2\" draw:name=\"Picture");
        w.Unsigned(++drawings);
        w.Lit("\" text:anchor-type=\"as-char\" svg:width=\"");
        AppendPoints(w, width);
        w.Lit("\" svg:height=\"");
        AppendPoints(w, height);
        w.Lit("\" draw:z-index=\"0\">");
        for (const uint32_t stored : { picture.svg, index }) {
            if (stored == kNone) continue;
            const char* const extension = b.pictures.all[stored].extension;
            const char* const type = b.pictures.all[stored].type;
            w.Lit("<draw:image xlink:href=\"Pictures/");
            w.Unsigned(uint64_t(stored) + 1);
            w.Byte('.');
            w.Bytes(extension, std::strlen(extension));
            w.Lit("\" xlink:type=\"simple\" xlink:show=\"embed\" xlink:actuate=\"onLoad\" draw:mime-type=\"");
            w.Bytes(type, std::strlen(type));
            w.Lit("\"/>");
        }
        if (!alt.empty()) {
            w.Lit("<svg:title>");
            w.Text(alt);
            w.Lit("</svg:title>");
        }
        w.Lit("</draw:frame>");
    }

    // What the PDF shows for an image it cannot: its alt text, else its source, as a paragraph;
    // a row's items joined by " · ", linked ones as links.
    void WriteImageFallback(const Block& block) {
        const ImageSource& image = *block.image;
        Para p;
        p.style = TextStyle();
        p.align = block.align;
        p.bar = ctx.bar;
        StartParagraph(p);
        if (image.row.empty() && image.link.empty()) {
            WriteInlineText(ImageFallbackText(image, block.text), RunProps());
        } else {
            WriteLinkedText(image, block.text);
            for (const ImageSource& source : image.row) {
                WriteTextRun(" \xC2\xB7 ", RunProps());
                WriteLinkedText(source, source.alt);
            }
        }
        EndParagraph();
    }
    void WriteLinkedText(const ImageSource& source, const std::string& alt) {
        const bool linked = !source.link.empty() && OpenLink(source.link, false);
        WriteTextRun(ImageFallbackText(source, alt), RunProps());
        if (linked) Lit(*out, "</text:a>");
    }

    // ---- inline text ----------------------------------------------------------------------------
    // Paragraph text: inline Markdown, its line feeds line breaks, each line parsed on its own as
    // the PDF's renderers parse it.
    void WriteInlineText(std::string_view text, const RunProps& base) {
        for (size_t start = 0;;) {
            const size_t end = text.find('\n', start);
            WriteRuns(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start), base);
            if (end == std::string_view::npos) return;
            LineBreak();
            start = end + 1;
        }
    }

    // A line break; none after a display formula, whose line has ended.
    void LineBreak() {
        if (afterDisplay) return;
        Lit(*out, "<text:line-break/>");
        blank = gap = true;
    }

    // A link's runs in one text:a, its target asked for once a link; a note reference closes the
    // link around it. Runs of one format that follow each other in the text are one.
    void WriteRuns(std::string_view text, const RunProps& base) {
        if (text.empty()) return;
        InlineRuns& all = runs[ctx.note];
        ParseInlineRuns(text, all);
        std::string_view open;
        size_t openBegin = 0, openEnd = 0;
        bool asked = false, linked = false, refused = false;
        for (size_t k = 0; k < all.runs.size(); k++) {
            if (Stopped()) break;
            InlineRun run = all.runs[k];
            if (run.math == InlineMath::None && !run.lineBreak) {
                while (k + 1 < all.runs.size() && SameFormat(run, all.runs[k + 1])) run.end = all.runs[++k].end;
            }
            const std::string_view url = all.Url(run);
            if (run.math == InlineMath::Picture) {
                if (linked) Lit(*out, "</text:a>");
                linked = asked = false;
                WritePicture(all.Text(run), PictureTarget(url), base);
                continue;
            }
            const bool note = run.math == InlineMath::Note;
            const bool same = asked && run.urlBegin == openBegin && run.urlEnd == openEnd;
            if (linked && (note || (!same && url != open))) {
                Lit(*out, "</text:a>");
                linked = false;
            }
            if (!note && !url.empty() && !same) {
                if (!linked && (!asked || url != open || !refused)) {
                    linked = OpenLink(url, false);
                    refused = !linked;
                }
                open = url;
                openBegin = run.urlBegin;
                openEnd = run.urlEnd;
                asked = true;
            } else if (!note && same && !linked && !refused) {
                linked = OpenLink(url, false);   // the link a footnote reference closed
            }
            WriteRun(all, run, base, linked);
        }
        if (linked) Lit(*out, "</text:a>");
    }

    // An image among text, in the link around it; one that cannot be shown is its alt text and counts in failedImages.
    void WritePicture(std::string_view alt, const PictureTarget& target, const RunProps& base) {
        ImageSource image;
        image.src = target.source;
        Html::SetImageSize(image, target.width, target.height);
        const std::string name(alt);
        const uint32_t picture = ShowImage(image);
        if (Stopped()) return;
        if (picture != kNone) GoOn();
        const bool linked = !target.link.empty() && OpenLink(target.link, picture != kNone);
        if (picture == kNone) {
            RunProps props = base;
            props.linked = linked;
            WriteTextRun(ImageFallbackText(image, name), props);
            if (linked) Lit(*out, "</text:a>");
            return;
        }
        double width = 0, height = 0;
        FitPicture(b.pictures.all[picture], image, AvailableWidth(), layout.textHeight, width, height);
        WriteDrawing(*out, picture, width, height, name);
        blank = gap = false;
        shown = true;
        if (linked) Lit(*out, "</draw:a>");
    }

    // `next` continues `run`'s text in its format and link.
    static bool SameFormat(const InlineRun& run, const InlineRun& next) {
        return next.begin == run.end && next.math == InlineMath::None && !next.lineBreak && next.bold == run.bold &&
            next.italic == run.italic && next.strike == run.strike && next.code == run.code && next.decor == run.decor &&
            ((next.urlBegin == run.urlBegin && next.urlEnd == run.urlEnd) ||
             (next.urlBegin == next.urlEnd && run.urlBegin == run.urlEnd));
    }

    void WriteRun(const InlineRuns& all, const InlineRun& run, const RunProps& base, bool linked) {
        const std::string_view text = all.Text(run);
        RunProps props = base;
        props.linked = linked;
        switch (run.math) {
        case InlineMath::Note: {
            if (const Footnotes* fileNotes = b.files[file].notes) {
                const auto found = fileNotes->numbers.find(NormalizeReferenceLabel(text));
                if (found != fileNotes->numbers.end() && found->second > 0) {
                    WriteNoteReference(static_cast<size_t>(found->second));
                    return;
                }
            }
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
            LineBreak();
            return;
        }
        props.bold = props.bold || run.bold;
        props.italic = props.italic || run.italic;
        props.strike = run.strike;
        props.underline = (run.decor & kDecorUnderline) != 0;
        props.mark = (run.decor & kDecorMark) != 0;
        props.script = run.math == InlineMath::Sup ? 1 : run.math == InlineMath::Sub ? 2 : 0;
        props.code = run.code;
        WriteTextRun(text, props);
    }

    // `text` in a span for each of its formats: a code's tabs, line breaks and blanks XML would drop as
    // elements, other text as FlowingText has it.
    void WriteTextRun(std::string_view text, const RunProps& props) {
        const bool code = props.code || props.plainCode;
        if (code) gap = false;
        else text = FlowingText(text, gap, flowing);
        if (text.empty()) return;
        if (afterDisplay) {
            const bool gapAfter = gap;
            GoOn();
            gap = gapAfter;
        }
        shown = true;
        XmlTail w(*out);
        int spans = 0;
        const auto span = [&](const auto& name) {
            w.Lit("<text:span text:style-name=\"");
            w.Lit(name);
            w.Lit("\">");
            spans++;
        };
        if (props.alert != 0) {
            w.Lit("<text:span text:style-name=\"Alert_20_");
            w.Bytes(kAlertStyles[props.alert], std::strlen(kAlertStyles[props.alert]));
            w.Lit("_20_Title\">");
            spans++;
        }
        if (props.bold) span("Strong_20_Emphasis");
        if (props.italic) span("Emphasis");
        if (props.strike) span("Strikethrough");
        if (props.underline) span("Underline");
        if (props.mark) span("Highlight");
        if (props.script == 1) span("Superscript");
        else if (props.script != 0) span("Subscript");
        if (props.code) {
            if (props.linked) span("Source_20_Link");
            else span("Source_20_Text");
        }
        if (props.token != 0) {
            w.Lit("<text:span text:style-name=\"Code");
            w.Unsigned(props.token);
            w.Lit("\">");
            spans++;
        }
        if (!code && text.data() != flowing.data() && !(blank && text.front() == ' ')) {   // nothing to look for
            w.Text(text);
            blank = text.back() == ' ';
            text = std::string_view();
        }
        for (size_t from = 0; from < text.size();) {
            const size_t stop = TextBreak(text, from, blank);
            if (stop > from) {
                w.Text(text.substr(from, stop - from));
                blank = text[stop - 1] == ' ';
                from = stop;
                continue;
            }
            if (text[from] == ' ') {
                size_t end = from + 1;
                while (end < text.size() && text[end] == ' ') end++;
                w.Lit("<text:s");
                if (end - from > 1) {
                    w.Lit(" text:c=\"");
                    w.Unsigned(end - from);
                    w.Byte('"');
                }
                w.Lit("/>");
                from = end;
                continue;
            }
            if (text[from] == '\t') w.Lit("<text:tab/>");
            else if (text[from] == '\n') w.Lit("<text:line-break/>");
            if (text[from] != '\r') blank = false;
            from++;
        }
        for (; spans > 0; spans--) w.Lit("</text:span>");
    }

    // ---- notes ----------------------------------------------------------------------------------
    // A reference to note `number` of the file. The first in the text is an ODF note, which holds
    // its text where it stands and numbers itself; a later one, and one in a note, the note's number
    // raised, linking to it. A note that no reference in the text holds is appended to the note that
    // first refers to it, numbered after all those ODF numbers.
    void WriteNoteReference(size_t number) {
        const SourceFile& f = b.files[file];
        if (number == 0 || number > f.noteTargets.size()) return;
        GoOn();
        shown = true;
        const size_t index = number - 1;
        const uint32_t label = NoteLabel(number);
        if (!ctx.note && written[index] == 0) {
            written[index] = 1;
            Bookmark(f.referenceTargets[index]);
            Lit(*out, "<text:note text:id=\"note");
            AppendUnsigned(*out, ++b.noteCount);
            if (b.footnotes) Lit(*out, "\" text:note-class=\"footnote\"><text:note-citation>");
            else Lit(*out, "\" text:note-class=\"endnote\"><text:note-citation>");
            AppendUnsigned(*out, label);
            Lit(*out, "</text:note-citation><text:note-body>");
            const Written paragraph = current;
            const Style style = textStyle;
            const bool blankBefore = blank;
            {
                const Container body(*this);
                ctx = Context();
                ctx.note = true;
                inNote = true;
                WriteNotes(number, false);
                inNote = false;
            }
            b.lastNoteEnd = out->size();
            Lit(*out, "</text:note-body></text:note>");
            current = paragraph;
            textStyle = style;
            blank = blankBefore;
            gap = false;
            shown = true;
            afterDisplay = false;
            return;
        }
        if (ctx.note && written[index] == 0 && index >= f.notes->referenced) {
            written[index] = 1;
            appended.push_back(number);
        }
        const char* const anchor = b.footnotes ? "Footnote_20_anchor" : "Endnote_20_anchor";
        XmlTail w(*out);
        w.Lit("<text:a xlink:type=\"simple\" xlink:href=\"#");
        w.Bytes(targets[f.noteTargets[index]]);
        w.Lit("\" text:style-name=\"");
        w.Bytes(anchor, std::strlen(anchor));
        w.Lit("\" text:visited-style-name=\"");
        w.Bytes(anchor, std::strlen(anchor));
        w.Lit("\">");
        w.Unsigned(label);
        w.Lit("</text:a>");
        blank = gap = false;
    }

    // The number note `number` of the file shows: ODF numbers the notes that stand in the text, one
    // file's after the other's; those only notes refer to follow them all.
    uint32_t NoteLabel(size_t number) const {
        const size_t referenced = b.files[file].notes->referenced;
        return static_cast<uint32_t>(number <= referenced ? textNotes + number : referencedNotes + otherNotes + number - referenced);
    }

    // Note `number` where it stands, then the notes that only it and those after it refer to, each
    // once in the order they come up.
    void WriteNotes(size_t number, bool numbered) {
        written[number - 1] = 1;
        WriteNote(number, numbered);
        for (size_t at = 0; at < appended.size() && !Stopped(); at++) WriteNote(appended[at], true);
        appended.clear();
    }

    // The paragraphs and blocks of note `number`, with its number before them where ODF does not
    // set it, as it looks where it does (notes-configuration in styles.xml).
    void WriteNote(size_t number, bool numbered) {
        const SourceFile& f = b.files[file];
        const Block& note = f.notes->notes[number - 1];
        Para p;
        p.style = NoteStyle();
        StartParagraph(p);
        Bookmark(f.noteTargets[number - 1]);
        if (numbered) {
            if (b.footnotes) Lit(*out, "<text:span text:style-name=\"Footnote_20_Symbol\">");
            else Lit(*out, "<text:span text:style-name=\"Endnote_20_Symbol\">");
            AppendUnsigned(*out, NoteLabel(number));
            Lit(*out, ".</text:span> ");
            blank = gap = true;
            shown = true;
        }
        WriteInlineText(NoteBody(note, number), RunProps());
        EndParagraph();
        ctx.shift = static_cast<int>(kNoteIndent * 20.0);   // set in, as in the PDF
        WriteBlocks(note.children);
        ctx.shift = 0;
    }

    // ---- links ----------------------------------------------------------------------------------
    // Writes the start of a link, "<text:a ...>" (around a picture "<draw:a ...>"), and returns true,
    // or nothing when `url` leads nowhere the document has or a reader opens. A relative one leads to the
    // file beside the ODT, as the Markdown's does.
    bool OpenLink(std::string_view url, bool picture) {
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
        std::string beside;
        if (target == kNone) {
            if (url[0] == '#') return false;
            if (!HasScheme(url)) url = beside = FileLink(folder, url);
            if (url.empty() || !UsableAuthority(url)) return false;
        }
        GoOn();
        if (picture) Lit(*out, "<draw:a xlink:type=\"simple\" xlink:href=\"");
        else Lit(*out, "<text:a xlink:type=\"simple\" xlink:href=\"");
        if (target != kNone) {
            *out += '#';
            *out += targets[target];
        } else {
            // A path is one from within the package, as in a folder.
            if (!beside.empty() && beside[0] != '/') Lit(*out, "../");
            AppendExternalUrl(*out, url);
        }
        if (picture) Lit(*out, "\">");
        else Lit(*out, "\" text:style-name=\"Internet_20_link\" text:visited-style-name=\"Visited_20_Internet_20_Link\">");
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
    Para p;
    p.style = Style::Title;
    impl->StartParagraph(p);
    impl->WriteTextRun(title, RunProps());
    impl->EndParagraph();
}

void Builder::WritePart(const std::string& title) {
    impl->ctx = Impl::Context();   // the notes of the file before it are written
    if (impl->anyContent) impl->pendingBreak = Break::Page;
    Para p;
    p.style = Style::PartTitle;
    p.level = 1;
    impl->StartParagraph(p);
    impl->Bookmark(impl->HeadingTarget(title.data()));
    impl->WriteTextRun(title, RunProps());
    impl->EndParagraph(true);
}

void Builder::WriteContentsPage() {
    if (impl->parse.contents.empty()) return;
    if (impl->anyContent) impl->pendingBreak = Break::Page;
    impl->WriteContents();
}

void Builder::BeginText() {
    impl->pendingBreak = Break::Text;
    impl->nextOffer = SIZE_MAX;   // MarkEnd writes into the body
}

void Builder::MarkEnd() {
    // Endnotes stand after the text, the last of them last.
    size_t at = noteCount != 0 && !footnotes ? lastNoteEnd : body.size();
    const size_t paragraph = body.rfind("</text:p>", at), heading = body.rfind("</text:h>", at);
    if (paragraph == std::string::npos && heading == std::string::npos) return;
    at = paragraph == std::string::npos ? heading : heading == std::string::npos ? paragraph : std::max(paragraph, heading);
    body.insert(at, "<text:bookmark text:name=\"_end\"/>");
}

void Builder::WritePicture(std::string& out, uint32_t picture, double width, double height, std::string_view alt) {
    impl->WriteDrawing(out, picture, width, height, alt);
}

} // namespace TinyPdf::Internal::Odt
