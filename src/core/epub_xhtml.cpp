// SPDX-License-Identifier: Apache-2.0

#include "epub_xhtml.h"

#include "access_policy.h"
#include "book.h"
#include "embeds.h"
#include "highlight.h"
#include "html.h"
#include "image_source.h"
#include "inline_markdown.h"
#include "math_layout.h"
#include "mermaid.h"
#include "svg.h"
#include "text_way.h"
#include "xml_check.h"
#include "../common/exact_math.h"
#include "../common/file_io.h"
#include "../common/path.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstring>
#include <optional>
#include <unordered_set>

// The chapters of an EPUB and the pages of HTML output: the blocks of the parse as XHTML, their
// links as target tokens, and the media they show (images, diagrams, formulas). Contracts:
// docs/development/native_epub.md, docs/development/native_html.md.

// Statements that only a viewer's build has (BuildEpubEntriesWithSource).
#ifdef RAYOMD_VIEWER
#define RAYOMD_SOURCE(statement) statement
#else
#define RAYOMD_SOURCE(statement)
#endif

namespace TinyPdf::Internal::Epub {
namespace {

// An em of the EPUB's text stands for the PDF's body size; formulas are laid out at the PDF's
// formula size (tiny_pdf.cpp's kMathSizeFactor), so they keep its proportion to the text.
constexpr double kBodySize = 11.5;
constexpr double kMathSize = kBodySize * 1.08;
constexpr size_t kMaxChapters = 10000;
constexpr size_t kMaxAllImageBytes = size_t(256) << 20;
constexpr size_t kMaxFormulaBytes = size_t(64) << 20;
constexpr size_t kMaxDiagramBytes = size_t(64) << 20;
constexpr size_t kReserveFromBytes = size_t(256) << 10;   // Write: the room of a page of a site or book taken once
constexpr size_t kPageHeadBytes = size_t(12) << 10;       // an HTML page's head and style sheet
constexpr size_t kKeptCode = 24, kReaderKeptCode = 12;   // bytes of code in a line that is not broken at its '-' and '/'
constexpr size_t kJoinedBytes = 12;         // the longest text on each side of a formula that a line keeps with it
constexpr double kSmallPage = 340.0;        // pixels between the margins of a phone's page
constexpr double kTextColumn = 700.0;       // and, about, between those of a window's
constexpr double kWideFormula = 20.0;       // em of a formula that has no room there
// Cells of a table: the letters of a word that may be broken anywhere, the bytes of one of sentences, and those of a
// number with its unit, which stays on its line.
constexpr size_t kLongWord = 24;
constexpr size_t kProseCell = 60;
constexpr size_t kUnitCell = 16, kReaderUnitCell = 8;
constexpr size_t kReaderLongWord = 20;
// What a table needs, in em of its text: its columns' longest words, each counted as at most kWholeWord, and the padding
// of a cell in each. It is a `wide` one when that is more than a browser's column and a sheet of paper have or, in an
// EPUB, a phone's page of large text (290 pixels at 0.9 of 24). With more than kManyColumns its cells stand closer.
constexpr double kWholeWord = 12.5, kReaderWholeWord = 11.0;
constexpr double kPageWidth = 44.0, kReaderPageWidth = 12.5;
constexpr double kCellPadding = 1.15, kCloseCellPadding = 0.45;   // AppendWideTables has them
constexpr size_t kManyColumns = 6;

// Characters the formula fonts lack: measured roughly; a formula's <svg> has them as text of that width in the
// font of the text around it.
double MeasureFallback(void*, std::string_view utf8, double size) {
    std::string latin;
    RayoMd::Text::TranscodeToWinAnsiLossy(utf8, latin);
    return StandardTextWidth(latin, size, StandardTextFont::Regular);
}
const MathFallbackFont kTextFallback{ nullptr, &MeasureFallback, nullptr, 0.75, 0.25 };

// Mermaid's labels measured as the standard renderer's Helvetica measures them; the SVG names
// Helvetica, which the reading system or browser substitutes.
class DiagramHost : public SvgHost {
public:
    explicit DiagramHost(const std::atomic<bool>* cancelFlag) : cancel(cancelFlag) {}
    double TextWidth(std::string_view text, double size, bool bold) override {
        latin.clear();
        RayoMd::Text::TranscodeToWinAnsiLossy(text, latin);
        return StandardTextWidth(latin, size, bold ? StandardTextFont::Bold : StandardTextFont::Regular);
    }
    void AppendText(std::string&, std::string_view, bool, double) override {}
    bool HasBoldFace() const override { return true; }
    int AddImage(std::string_view, int&, int&) override { return -1; }
    bool Cancelled() const override { return CancelSet(cancel); }

private:
    const std::atomic<bool>* cancel;
    std::string latin;
};

} // namespace

static void AppendChapterName(XmlTail& out, size_t index) {
    out.Byte('c');
    out.Unsigned(static_cast<uint64_t>(index + 1), 4);
    out.Lit(".xhtml");
}

void AppendChapterName(std::string& out, size_t index) {
    XmlTail tail(out);
    AppendChapterName(tail, index);
}

namespace {

// A decimal with at most three places: "1.5", "-0.083".
void AppendDecimal3(XmlTail& out, double value) {
    long long thousandths = RayoMd::ExactMath::LlRound(value * 1000.0);
    if (thousandths < 0) {
        out.Byte('-');
        thousandths = -thousandths;
    }
    out.Int(thousandths / 1000);
    const int fraction = static_cast<int>(thousandths % 1000);
    if (fraction == 0) return;
    char digits[3] = { static_cast<char>('0' + fraction / 100), static_cast<char>('0' + fraction / 10 % 10),
                       static_cast<char>('0' + fraction % 10) };
    size_t length = 3;
    while (digits[length - 1] == '0') length--;
    out.Byte('.');
    out.Bytes(digits, length);
}

// A token: `kind`, then the index it stands for.
void AppendToken(XmlTail& out, char kind, uint32_t index) {
    const char token[kTokenBytes] = { kind, static_cast<char>(index & 0xFF), static_cast<char>(index >> 8 & 0xFF),
                                      static_cast<char>(index >> 16 & 0xFF), static_cast<char>(index >> 24) };
    out.Bytes(token, kTokenBytes);
}

// Whether `id` can stand in an id attribute as it is: characters AppendXmlText keeps, none of them
// one an HTML parser changes or an id may not hold (tab, line feed, carriage return).
bool WritableId(std::string_view id) {
    for (size_t at = 0; at < id.size();) {
        const unsigned char c = static_cast<unsigned char>(id[at]);
        if (c < 0x80) {
            if (c < 0x20 || c == 0x7F) return false;
            at++;
            continue;
        }
        uint32_t codePoint = 0;
        size_t length = 1;
        if (!RayoMd::Text::DecodeUtf8(id, at, codePoint, length) || codePoint < 0xA0 || codePoint == 0xFFFE || codePoint == 0xFFFF) {
            return false;
        }
        at += length;
    }
    return true;
}

// Whether `id` begins as the ids an HTML page makes for itself do: "g.0-65" a glyph's, "file.2" a
// book file's, "id.3" one standing for an id it cannot write and, in a book as one page
// (`numbered`), "2." every id of its second file. No heading's anchor has a '.'.
bool ReservedId(std::string_view id, bool numbered) {
    size_t at = 0;
    for (const std::string_view own : { "g.", "file.", "id." }) {
        if (id.compare(0, own.size(), own) == 0) at = own.size();
    }
    const size_t digits = at;
    while (at < id.size() && id[at] >= '0' && id[at] <= '9') at++;
    if (at == digits) return false;
    return digits != 0 || (numbered && at < id.size() && id[at] == '.');
}

// `text`, a fragment or a file name, as part of an href: what an attribute or a URL may not hold
// there percent-encoded, as a browser decodes it to find the id.
void AppendUrlPart(std::string& out, std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (const char ch : text) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c > 0x20 && c < 0x7F && c != '%' && c != '#' && c != '&' && c != '"' && c != '<' && c != '>') {
            out += ch;
            continue;
        }
        const char escaped[3] = { '%', kHex[c >> 4], kHex[c & 15] };
        out.append(escaped, 3);
    }
}

// The width in pixels at which the PDF draws an SVG image that has a viewBox but no size: a browser makes it as wide as
// the page. 0 for any other.
unsigned ViewBoxWidth(std::string_view svg) {
    constexpr std::string_view kBlank = " \t\r\n";
    unsigned width = 0;
    size_t at = svg.find("<svg");
    if (at == std::string_view::npos) return 0;
    for (at = svg.find_first_of(kBlank, at); at != std::string_view::npos;) {
        at = svg.find_first_not_of(kBlank, at);
        if (at == std::string_view::npos || svg[at] == '>' || svg[at] == '/') break;
        const size_t equals = svg.find('=', at), quote = svg.find_first_of("\"'", at);
        if (equals == std::string_view::npos || quote == std::string_view::npos) break;
        const size_t end = svg.find(svg[quote], quote + 1);
        if (end == std::string_view::npos) break;
        const std::string_view name = svg.substr(at, std::min(equals, svg.find_first_of(kBlank, at)) - at);
        std::string_view value = svg.substr(quote + 1, end - quote - 1);
        at = end + 1;
        if ((name == "width" || name == "height") && value.find('%') == std::string_view::npos && value != "auto") return 0;
        if (name != "viewBox") continue;
        for (int skipped = 0; skipped < 2; skipped++) {   // x and y
            value.remove_prefix(std::min(value.find_first_not_of(" \t\r\n,"), value.size()));
            value.remove_prefix(std::min(value.find_first_of(" \t\r\n,"), value.size()));
        }
        value.remove_prefix(std::min(value.find_first_not_of(" \t\r\n,"), value.size()));
        size_t digit = 0;
        for (; digit < value.size() && digit < 5 && value[digit] >= '0' && value[digit] <= '9'; digit++) {
            width = width * 10 + static_cast<unsigned>(value[digit] - '0');
        }
        if (digit + 1 < value.size() && value[digit] == '.' && value[digit + 1] >= '5' && value[digit + 1] <= '9') width++;
    }
    return width;
}

} // namespace

class Builder::Impl {
public:
    Impl(Builder& owner, const PdfOptions& buildOptions, const ExportParse& buildParse)
        : b(owner), options(buildOptions), parse(buildParse), policy(buildOptions), fromRight(buildParse.fromRight) {}

    Builder& b;
    const PdfOptions& options;
    const ExportParse& parse;
    LocalImagePolicy policy;
    std::string folder;   // ExportParse::LinkFolder of the file being written
    UrlFetchBudget urlBudget;
    InlineRuns runs;

    std::unordered_map<const char*, uint32_t> headingTargets;
    std::unordered_map<const Block*, uint32_t> anchorTargets;
    uint32_t headings = 0;
    uint32_t anchors = 0;
    uint32_t notes = 0;
    uint32_t madeIds = 0;   // IndexPage's "id.N"
    uint32_t nextChapter = 0;   // Index: the chapter the next file begins, kNone after a file with page breaks

    // The file and chapter being written, and the notes the chapter refers to first, which it ends
    // with.
    size_t file = 0;
    uint32_t chapter = kNone;
    std::optional<XmlTail> tail;   // writes the chapter's body
    XmlTail* out = nullptr;        // `tail` once there is a chapter
    std::vector<size_t> queue;
    std::vector<bool> queued;
    std::vector<bool> referenced;
    bool contentsWritten = false;
    bool fromRight;   // the way of what is around the element being written

    // Media: images by what they were read as (the resolved path or URL; failedKeys those that
    // cannot be shown), and by source as a document names them (a failed one by an empty name), as
    // MediaReference names them; formulas by TeX and style.
    std::unordered_map<std::string, std::string> imageNames;
    std::unordered_set<std::string> failedKeys;
    std::unordered_map<std::string, std::string> sourceNames;
    std::unordered_map<std::string, unsigned> viewBoxWidths;   // by name, those that have one (ViewBoxWidth)
    size_t imageBytes = 0;
    uint32_t imageCount = 0;
    uint32_t diagramCount = 0;
    // By source; empty: shown as code. In an HTML page the diagram's SVG itself.
    std::unordered_map<std::string, std::string> diagramNames;
    size_t diagramBytes = 0;
    struct Formula {
        std::string element;   // <svg ...>; empty: shown as its source
        uint32_t glyphs = 0;   // an HTML page's: in formulaGlyphs
    };
    std::unordered_map<std::string, Formula> formulas;
    std::vector<MathGlyphUse> formulaGlyphs;
    size_t formulaBytes = 0;
    std::vector<uint8_t> codeClasses;
    std::string codeText;   // a code block's text with CRLF line ends made LF
    std::vector<double> columnWidths;   // a wide table's: em of each column's longest word

    // Whether writing ends: the build was cancelled, or the chapters and media written so far
    // passed kMaxOutputBytes, long before the ZIP would refuse them. Notes which in the builder's
    // `cancelled` and `tooLarge`, which the build reports.
    bool Stopped() {
        if (!b.cancelled && CancelSet(options.cancel)) b.cancelled = true;
        if (!b.tooLarge && b.writtenBytes + (out != nullptr ? out->Size() : 0) > kMaxOutputBytes) b.tooLarge = true;
        return b.cancelled || b.tooLarge;
    }

    uint32_t NewTarget(std::string id, size_t owner, uint32_t inChapter = kNone) {
        b.targets.push_back({ std::move(id), inChapter, static_cast<uint32_t>(owner) });
        return static_cast<uint32_t>(b.targets.size() - 1);
    }

    bool Html() const { return b.flavour != Flavour::Epub; }

    // Writes `target`'s id attribute, the element being written in the current chapter.
    void Place(uint32_t target) {
        Target& placed = b.targets[target];
        assert(Html() || placed.chapter == kNone || placed.chapter == chapter);   // links to it name that one
        placed.chapter = chapter;
        out->Lit(" id=\"");
        if (Html()) out->Text(placed.id, true);   // an HTML id is the document's text
        else out->Bytes(placed.id);
        out->Byte('"');
    }

    // ---- index ----------------------------------------------------------------------------------
    // The targets links to file `index` may name (IndexAnchors).
    void Index(size_t index) {
        SourceFile& f = b.files[index];
        if (Html()) {
            IndexPage(index);
            return;
        }
        // The chapter of the file and, without a page break in it, of all its headings and anchors, each
        // of which is written (a callout without a body holds none). Notes go where they are referred to.
        const uint32_t first = nextChapter;
        const bool whole = std::none_of(f.blocks->begin(), f.blocks->end(),
            [](const Block& block) { return block.type == BlockType::PageBreak; });
        const uint32_t only = whole ? first : kNone;
        nextChapter = whole && first != kNone ? std::min<uint32_t>(first + 1, kMaxChapters - 1) : kNone;
        f.top = NewTarget({}, index, first);
        IndexAnchors(f, [&](char kind, const Block& block, const std::string&) {
            if (kind == 'h') {
                const uint32_t target = NewTarget("h" + std::to_string(headings++), index, only);
                headingTargets.emplace(block.text.data(), target);
                return target;
            }
            if (kind == 'a') {
                const uint32_t target = NewTarget("a" + std::to_string(anchors++), index, only);
                anchorTargets.emplace(&block, target);
                return target;
            }
            if (kind == 'n') notes++;
            return NewTarget(kind + std::to_string(notes), index);
        });
    }

    // The same for an HTML page, whose ids are the anchors other pages link to: a heading's as GitHub
    // gives it, an HTML id as written, "fn-N" and "fnref-N". In a book as one page the ids of its
    // file N > 1 begin with "N.". Every id is the page's only one.
    void IndexPage(size_t index) {
        SourceFile& f = b.files[index];
        const bool numbered = b.flavour == Flavour::Html && parse.book != nullptr;
        const std::string prefix = numbered && index > 0 ? std::to_string(index + 1) + '.' : std::string();
        const auto target = [&](std::string_view anchor, bool usable) {
            std::string id = prefix;
            if (usable) id += anchor;
            else id += "id." + std::to_string(madeIds++);
            return NewTarget(std::move(id), index);
        };
        f.top = NewTarget(numbered ? "file." + std::to_string(index + 1) : std::string(), index);
        // A site's index lists a file without headings by the address of its blocks.
        headingTargets.emplace(PageKey(f), f.top);
        size_t number = 0;
        IndexAnchors(f, [&](char kind, const Block& block, const std::string& anchor) {
            if (kind == 'h' || kind == 'a') {
                const uint32_t made = target(anchor, WritableId(anchor) && !ReservedId(anchor, numbered));
                if (kind == 'h') headingTargets.emplace(block.text.data(), made);
                else anchorTargets.emplace(&block, made);
                return made;
            }
            if (kind == 'n') number++;
            const std::string note = (kind == 'n' ? "fn-" : "fnref-") + std::to_string(number);
            return target(note, f.anchors.count(note) == 0);   // a heading "fn 1" keeps its anchor
        }, "\x02");   // a heading of no letters or digits: an anchor no link names and no id holds ("id.N")
    }

    // ---- chapters -------------------------------------------------------------------------------
    // Begins a chapter with `room` for its text. Past kMaxChapters a file of a book goes on in the last one.
    void NewChapter(size_t room = 0) {
        const bool full = !Html() && b.chapters.size() >= kMaxChapters;
        if (full && out != nullptr) return;
        EndChapter();
        if (full) {
            b.writtenBytes -= b.chapters.back().size();
        } else {
            if (b.ahead != nullptr && !b.chapters.empty()) b.PackChapter(b.chapters.size() - 1);
            b.chapters.push_back(b.ahead != nullptr ? b.ahead->Buffer() : std::string());
            if (Html()) b.glyphs.emplace_back();
            chapter = static_cast<uint32_t>(b.chapters.size() - 1);
            b.chapters.back().reserve(room);
            b.chapters.back() += b.chapterStart;
        }
        out = &tail.emplace(b.chapters.back());
    }

    // The chapter's body becomes its string's: nothing may read the string before, nor move it.
    void EndChapter() {
        if (out == nullptr) return;
        b.writtenBytes += out->Size();
        out = nullptr;
        tail.reset();
    }

    // The notes the chapter referred to first, after its text, and those they refer to.
    void FinishChapter() {
        if (queue.empty()) return;
        const SourceFile& f = b.files[file];
        out->Lit("<section class=\"footnotes\" role=\"doc-endnotes\">\n");
        for (size_t at = 0; at < queue.size() && !Stopped(); at++) {
            const size_t number = queue[at];
            const Block& note = f.notes->notes[number - 1];
            if (Html()) out->Lit("<aside role=\"doc-footnote\"");
            else out->Lit("<aside epub:type=\"footnote\" role=\"doc-footnote\"");
            Place(f.noteTargets[number - 1]);
            out->Lit(">\n");
            WriteParagraph(note.text, 0);
            WriteBlocks(note.children);
            out->Lit("</aside>\n");
        }
        out->Lit("</section>\n");
        queue.clear();
    }

    void Enqueue(size_t number) {
        if (queued[number - 1]) return;
        queued[number - 1] = true;
        queue.push_back(number);
        b.targets[b.files[file].noteTargets[number - 1]].chapter = chapter;   // which FinishChapter ends with it
    }

    void Write(size_t index) {
        file = index;
        SourceFile& f = b.files[index];
        if (parse.book != nullptr) policy.SetChapter(f.path);   // as the PDF does, for every file
        if (parse.book != nullptr && Html()) folder = parse.LinkFolder(f.bookIndex);
        const size_t noteCount = f.notes != nullptr ? f.notes->notes.size() : 0;
        queued.assign(noteCount, false);
        referenced.assign(noteCount, false);
        std::unique_ptr<FootnoteLabels> labels;
        if (noteCount != 0) labels.reset(new FootnoteLabels(f.notes->numbers));
        // A chapter's XHTML is mostly 1.1 to 1.7 times its Markdown, more with formulas. An EPUB's takes its
        // room once: what is not written is not touched, while each doubling of the text would hold the old one and the new. A
        // document's one page becomes the output where it lies (html_export.cpp's WriteInPlace), with room
        // for its head.
        NewChapter(Html() ? 0 : (size_t(64) << 10) + 2 * f.sourceBytes);
        if (Html() && parse.book == nullptr) out->Reserve(f.sourceBytes + f.sourceBytes / 2 + kPageHeadBytes);
        else if (Html() && f.sourceBytes >= kReserveFromBytes) out->Reserve(f.sourceBytes + f.sourceBytes / 2);
        f.firstChapter = chapter;
        b.targets[f.top].chapter = chapter;
        const std::vector<Block>& blocks = *f.blocks;
        if (blocks.empty()) out->Bytes(kEmptyDocument);
        // A page break begins a chapter where something follows it, after something: blocks that
        // write nothing (Writes) count as neither. An HTML page breaks there when it is printed.
        bool content = false;
        bool pendingBreak = false;
        for (size_t at = 0; at < blocks.size();) {
            if (Stopped()) break;
            if (blocks[at].type == BlockType::PageBreak) {
                pendingBreak = content;
                at++;
                continue;
            }
            if (!Writes(blocks[at])) {
                at++;
                continue;
            }
            if (pendingBreak && Html()) {
                out->Lit("<div class=\"page-break\"></div>\n");
            } else if (pendingBreak && b.chapters.size() < kMaxChapters) {
                FinishChapter();
                NewChapter();
            }
            pendingBreak = false;
            content = true;
            at = WriteBlockAt(blocks, at);
        }
        // Notes no written reference placed: at the end of the file's last chapter.
        for (size_t number = 1; number <= noteCount; number++) Enqueue(number);
        FinishChapter();
        EndChapter();
    }

#ifdef RAYOMD_VIEWER
    // Notes the markup written while it lives as `block`'s: a top-level block's, as only those have
    // lines.
    class SourceNote {
    public:
        SourceNote(Impl& owner, const Block* block)
            : impl(owner), noted(owner.b.sourceBlocks != nullptr && block != nullptr && block->sourceLine != kNoSourceLine) {
            if (!noted) return;
            index = impl.b.sourceBlocks->size();
            impl.b.sourceBlocks->push_back({ block->sourceLine, block->sourceLines, impl.chapter, impl.out->Size(), 0 });
        }
        ~SourceNote() {
            if (noted) (*impl.b.sourceBlocks)[index].end = impl.out->Size();
        }
        SourceNote(const SourceNote&) = delete;
        SourceNote& operator=(const SourceNote&) = delete;

    private:
        Impl& impl;
        const bool noted;
        size_t index = 0;
    };
#endif

    // ---- blocks ---------------------------------------------------------------------------------
    void WriteBlocks(const std::vector<Block>& blocks) {
        for (size_t at = 0; at < blocks.size() && !Stopped();) at = WriteBlockAt(blocks, at);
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

    // The block at `at`, or the list its item begins; the index after what it wrote.
    size_t WriteBlockAt(const std::vector<Block>& blocks, size_t at) {
        const Block& block = blocks[at];
        RAYOMD_SOURCE(const bool list = block.type == BlockType::Bullet || block.type == BlockType::Numbered;)
        RAYOMD_SOURCE(const SourceNote note(*this, list ? nullptr : &block);)
        switch (block.type) {
        case BlockType::Bullet:
        case BlockType::Numbered: return WriteList(blocks, at);
        case BlockType::Heading: WriteHeading(block); break;
        case BlockType::Paragraph: WriteParagraph(block.text, block.align); break;
        case BlockType::Quote: WriteQuote(block); break;
        case BlockType::Code: WriteCode(block); break;
        case BlockType::MathBlock: WriteMathBlock(block); break;
        case BlockType::Table: WriteTable(block); break;
        case BlockType::Rule: out->Lit("<hr/>\n"); break;
        case BlockType::PageBreak: break;
        case BlockType::Image: WriteImage(block); break;
        case BlockType::Contents: WriteContents(); break;
        case BlockType::Anchor: {
            const auto found = anchorTargets.find(&block);
            if (found == anchorTargets.end()) break;
            out->Lit("<span");
            Place(found->second);
            out->Lit("></span>\n");
            break;
        }
        }
        return at + 1;
    }

    static const char* AlignClass(uint8_t align) {
        return align == 2 ? " class=\"c\"" : align == 3 ? " class=\"r\"" : "";
    }

    // The way of an element whose text's is `way`, as its dir attribute where what is around it runs the other: what is
    // in it then runs so (fromRight).
    bool Direct(TextWay way) {
        if (way == TextWay::None || (way == TextWay::Right) == fromRight) return fromRight;
        b.turned = true;
        out->Bytes(way == TextWay::Right ? " dir=\"rtl\"" : " dir=\"ltr\"");
        return way == TextWay::Right;
    }
    void Direct(std::string_view text) {
        if (parse.rightLetters) Direct(WayOf(text, fromRight));
    }

    void WriteHeading(const Block& block) {
        const char level = static_cast<char>('0' + std::clamp(block.level, 1, 6));
        out->Lit("<h");
        out->Byte(level);
        const auto target = headingTargets.find(block.text.data());
        if (target != headingTargets.end()) Place(target->second);
        out->Bytes(AlignClass(block.align));
        Direct(block.text);
        out->Byte('>');
        const auto number = parse.numbers.find(block.text.data());
        if (number != parse.numbers.end()) {
            out->Lit("<span class=\"num\">");
            out->Text(number->second);
            out->Lit("</span> ");
        }
        if (block.hasMath) WriteMathText(block.text, true);
        else out->Text(block.text);
        out->Lit("</h");
        out->Byte(level);
        out->Lit(">\n");
    }

    void WriteParagraph(std::string_view text, uint8_t align) {
        out->Lit("<p");
        out->Bytes(AlignClass(align));
        Direct(text);
        out->Byte('>');
        WriteInlineText(text);
        out->Lit("</p>\n");
    }

    void WriteQuote(const Block& block) {
        const bool around = fromRight;
        const TextWay way = !parse.rightLetters ? TextWay::None
            : block.alert == 0 && block.children.empty() ? WayOf(std::string_view(block.text), fromRight) : WayOf(block.children, fromRight);
        if (block.alert == 0) {
            out->Lit("<blockquote");
            fromRight = Direct(way);
            out->Lit(">\n");
            if (block.children.empty()) {
                if (!block.text.empty()) WriteParagraph(block.text, 0);
            } else {
                WriteBlocks(block.children);
            }
            out->Lit("</blockquote>\n");
            fromRight = around;
            return;
        }
        const unsigned alert = std::min<unsigned>(block.alert, 7);
        out->Lit("<div class=\"alert a");
        out->Byte(static_cast<char>('0' + alert));
        out->Byte('"');
        fromRight = Direct(way);
        out->Lit(" role=\"note\"><p class=\"alert-title\">");
        if (block.text.empty()) out->Bytes(kAlertTitles[alert]);
        else WriteRuns(block.text);   // a callout's title: its emphasis, links and note references
        out->Lit("</p>\n");
        if (block.text.empty() || CalloutHasBody(block)) WriteBlocks(block.children);
        out->Lit("</div>\n");
        fromRight = around;
    }

    // Consecutive items of one kind as one list, tasks among bullets; nested lists are an item's children.
    size_t WriteList(const std::vector<Block>& blocks, size_t begin) {
        const Block& first = blocks[begin];
        const auto numbered = [](const Block& item) { return item.type == BlockType::Numbered && item.task == 0; };
        const bool ordered = numbered(first);
        size_t end = begin + 1;
        while (end < blocks.size() && blocks[end].type == first.type && numbered(blocks[end]) == ordered) end++;
        const bool around = fromRight;
        const TextWay way = parse.rightLetters ? WayOf(first, fromRight) : TextWay::None;
        if (!ordered) {
            out->Lit("<ul");
            fromRight = Direct(way);
            out->Lit(">\n");
        } else {
            out->Lit("<ol");
            fromRight = Direct(way);
            if (first.number != 1) {
                out->Lit(" start=\"");
                out->Int(first.number);
                out->Byte('"');
            }
            // The numbers stand in the indent: four digits and more need a larger one.
            int digits = 1;
            for (long long number = std::max(first.number, blocks[end - 1].number); number >= 10; number /= 10) digits++;
            if (digits > 3) {
                out->Bytes(fromRight ? " style=\"padding-right:" : " style=\"padding-left:");
                AppendDecimal3(*out, 0.9 + 0.56 * digits);
                out->Lit("em\"");
            }
            out->Lit(">\n");
        }
        long long expected = first.number;
        for (size_t at = begin; at < end && !Stopped(); at++) {
            const Block& item = blocks[at];
            RAYOMD_SOURCE(const SourceNote note(*this, &item);)
            if (item.task != 0) out->Lit("<li class=\"task\"");
            else out->Lit("<li");
            if (ordered && item.number != expected) {
                out->Lit(" value=\"");
                out->Int(item.number);
                out->Byte('"');
            }
            const bool list = fromRight;
            if (parse.rightLetters && at != begin) fromRight = Direct(WayOf(item, fromRight));
            out->Byte('>');
            expected = static_cast<long long>(item.number) + 1;
            // The box hangs where a bullet stands.
            if (item.task == 2) out->Lit("<span class=\"box\">\xE2\x98\x91 </span>");
            else if (item.task != 0) out->Lit("<span class=\"box\">\xE2\x98\x90 </span>");
            WriteInlineText(item.text);
            if (!item.children.empty()) {
                out->Byte('\n');
                WriteBlocks(item.children);
            }
            out->Lit("</li>\n");
            fromRight = list;
        }
        out->Bytes(ordered ? "</ol>\n" : "</ul>\n");
        fromRight = around;
        return end;
    }

    void WriteCode(const Block& block) {
        const std::string_view text = CodeText(block, codeText);
        if (block.codeLanguage == kMermaidCode && options.diagrams && WriteDiagram(text)) return;
        out->Lit("<pre class=\"code\"><code>");
        const uint8_t language = block.codeLanguage;
        if (language != 0 && language != kMermaidCode && options.highlightCode && !text.empty()) {
            WriteHighlighted(text, language);
        } else {
            out->Text(text);
        }
        out->Lit("</code></pre>\n");
    }

    // Each run of one colour a <span class="tN">, a UTF-8 character in the colour of its first
    // byte; a diff's added and removed lines tinted.
    void WriteHighlighted(std::string_view text, uint8_t language) {
        static constexpr size_t kSpanBytes = 17;   // <span class="t1">, <span class="li">
        codeClasses.resize(text.size());
        ClassifyCode(language, text, codeClasses.data());
        size_t line = 0;
        while (line < text.size()) {
            if (Stopped()) return;
            size_t lineEnd = text.find('\n', line);
            lineEnd = lineEnd == std::string_view::npos ? text.size() : lineEnd + 1;
            const uint8_t first = codeClasses[line];
            const bool tinted = first == kCodeInserted || first == kCodeDeleted;
            if (tinted) out->Bytes(first == kCodeInserted ? "<span class=\"li\">" : "<span class=\"ld\">", kSpanBytes);
            for (size_t at = line; at < lineEnd;) {
                const uint8_t color = kCodeColorOfClass[codeClasses[at] & 15];
                const size_t end = CodeRunEnd(text, codeClasses.data(), at, lineEnd);
                if (color != 0) {
                    char open[] = "<span class=\"t0\">";
                    open[14] = static_cast<char>('0' + color);
                    out->Bytes(open, kSpanBytes);
                }
                out->Text(text.substr(at, end - at));
                if (color != 0) out->Bytes("</span>", 7);
                at = end;
            }
            if (tinted) out->Bytes("</span>", 7);
            line = lineEnd;
        }
    }

    // A diagram file a source, drawn once; past kMaxDiagramBytes of them, or of media files, the
    // block is code, without drawing it. An HTML page has the SVG in the text.
    bool WriteDiagram(std::string_view source) {
        if (Stopped()) return false;
        auto found = diagramNames.find(std::string(source));
        if (found == diagramNames.end()) {
            std::string name, svg;
            DiagramHost host(options.cancel);
            if (diagramBytes < kMaxDiagramBytes && b.media.size() < kMaxMediaFiles &&
                Mermaid::ToSvg(source, host, Mermaid::PaletteFor(options.theme, options.blackText), svg) &&
                svg.compare(0, 4, "<svg") == 0) {
                svg.insert(4, " font-family=\"Helvetica, Arial, sans-serif\"");
                if (options.blackText) svg = GreySvgColors(svg);
                assert(XmlWellFormed(svg));   // its source is XML text (Mermaid's IsXmlText) and its labels escaped
                if (diagramBytes + svg.size() <= kMaxDiagramBytes) {
                    diagramBytes += svg.size();
                    if (Html()) {
                        KeepReadable(svg);
                        name = std::move(svg);
                    } else {
                        name = "img/d" + std::to_string(diagramCount++) + ".svg";
                        if (!b.AddMedia({ name, std::move(svg), "image/svg+xml", false })) name.clear();
                    }
                }
            }
            found = diagramNames.emplace(std::string(source), std::move(name)).first;
        }
        if (found->second.empty()) return false;
        if (Html()) {
            out->Lit("<figure class=\"diagram\" role=\"img\" aria-label=\"");
            out->Text(source, true);
            out->Lit("\">\n");
            out->Bytes(found->second);
            out->Lit("</figure>\n");
        } else {
            out->Lit("<figure class=\"diagram\"><img src=\"");
            out->Bytes(found->second);
            out->Lit("\" alt=\"");
            out->Text(source, true);
            out->Lit("\"/></figure>\n");
        }
        b.visual = true;
        return true;
    }

    // A page narrows a diagram to itself, but not below 0.85 of its size, where its labels are 10 to 12 pixels high:
    // from there on it scrolls.
    static void KeepReadable(std::string& svg) {
        const size_t at = svg.find(" width=\"");
        double width = 0.0;
        for (size_t digit = at == std::string::npos ? svg.size() : at + 8; digit < svg.size() && svg[digit] >= '0' && svg[digit] <= '9'; digit++) {
            width = width * 10.0 + (svg[digit] - '0');
        }
        if (width * 0.85 <= kSmallPage) return;
        std::string style = width > kTextColumn ? " class=\"wide\" style=\"min-width:" : " style=\"min-width:";   // wide: wider than the text where the window is
        style += std::to_string(static_cast<int>(width * 0.85));
        style += "px\"";
        svg.insert(4, style);
    }

    void WriteMathBlock(const Block& block) {
        if (WriteFormula("<p class=\"math\">", block.text, true, false)) {
            out->Lit("</p>\n");
            return;
        }
        out->Lit("<pre class=\"math-source\"><code>");
        out->Text(block.text);
        out->Lit("</code></pre>\n");
    }

    void WriteTable(const Block& block) {
        if (block.rows.empty()) return;
        // Words stay whole while they fit a page side by side. A table that needs more takes the room beside the text
        // from a browser's window, and scrolls; on paper and in a reading system it gets smaller letters, and long words
        // break in columns that have room for a part of them.
        const double width = TableWidth(block.rows);
        const bool wide = width > (Html() ? kPageWidth : kReaderPageWidth);
        if (wide) {
            out->Bytes(block.rows[0].size() > kManyColumns ? "<div class=\"wide many\" style=\"--t:" : "<div class=\"wide\" style=\"--t:");
            AppendDecimal3(*out, width);
            out->Lit("\">\n");
        }
        const bool around = fromRight;
        out->Lit("<table");
        if (parse.rightLetters) fromRight = Direct(WayOf(block, fromRight));
        out->Lit(">\n<thead><tr>");
        WriteRow(block, 0, wide ? columnWidths.data() : nullptr);
        out->Lit("</tr></thead>\n");
        if (block.rows.size() > 1) {
            out->Lit("<tbody>\n");
            for (size_t row = 1; row < block.rows.size() && !Stopped(); row++) {
                out->Lit("<tr>");
                WriteRow(block, row, nullptr);
                out->Lit("</tr>\n");
            }
            out->Lit("</tbody>\n");
        }
        out->Lit("</table>\n");
        fromRight = around;
        if (wide) out->Lit("</div>\n");
    }

    // `widths`: of a wide table's header, the em its columns need.
    void WriteRow(const Block& block, size_t row, const double* widths) {
        const TableRows::Row cells = block.rows[row];
        const char kind = row == 0 ? 'h' : 'd';
        for (size_t column = 0; column < cells.size(); column++) {
            const int align = block.rows.Align(column);
            out->Lit("<t");
            out->Byte(kind);
            // w: one with a word its column must not be as wide as; p: one of more text than a narrow column should hold;
            // k: a number and its unit.
            const std::string_view cell = cells[column];
            size_t letters = kLongWord - 1;
            const bool longWord = cell.size() >= kLongWord && !LongestWord(cell, letters, kLongWord).empty();
            const bool prose = Html() && cell.size() >= kProseCell;
            if (longWord || prose || align == 0 || align == 1) {
                out->Lit(" class=\"");
                if (longWord) out->Lit("w ");
                if (prose) out->Lit("p ");
                if (align == 1 && NumberWithUnit(cell)) out->Lit("k ");
                if (align == 0) out->Byte('c');
                else if (align == 1) out->Byte('r');
                else out->Cut(out->Size() - 1);
                out->Byte('"');
            }
            if (widths != nullptr) {
                out->Lit(" style=\"--w:");
                AppendDecimal3(*out, widths[column]);
                out->Byte('"');
            }
            Direct(cell);
            out->Byte('>');
            if (block.hasMath) WriteMathText(cell, row == 0);
            else WriteInlineText(cell);
            out->Lit("</t");
            out->Byte(kind);
            out->Byte('>');
        }
    }

    // Whether a right-aligned cell is short, with a digit and a blank ("1 480 KB").
    bool NumberWithUnit(std::string_view cell) const {
        if (cell.size() > (Html() ? kUnitCell : kReaderUnitCell)) return false;
        bool digit = false, blank = false;
        for (const char c : cell) {
            digit = digit || (c >= '0' && c <= '9');
            blank = blank || c == ' ';
        }
        return digit && blank;
    }

    // The cell's longest word if it has more letters than `most`, which then has them, `enough` at most; else empty.
    // Looks at one byte in so many and from there back to the blank before it, so at a few in a cell of short words.
    static std::string_view LongestWord(std::string_view cell, size_t& most, size_t enough) {
        std::string_view longest;
        for (size_t start = 0; most < enough && start + most < cell.size();) {
            size_t at = start + most;
            while (at > start && cell[at] != ' ') at--;
            if (cell[at] == ' ') {
                start = at + 1;
                continue;
            }
            const size_t end = std::min(cell.find(' ', start + most), cell.size());
            const std::string_view word = cell.substr(start, end - start);
            const size_t letters = LettersOf(word, enough);
            if (letters > most) {
                most = letters;
                longest = word;
            }
            start = end + 1;
        }
        return longest;
    }
    // Where what begins at word[at] and does not show ends, a link's target or an HTML tag; `at` where nothing does.
    static size_t HiddenEnd(std::string_view word, size_t at) {
        const char c = word[at], next = at + 1 < word.size() ? word[at + 1] : '\0';
        if (c == ']' && next == '(') return std::min(word.find(')', at), word.size());
        if (c != '<' || !(next == '/' || ((next | 0x20) >= 'a' && (next | 0x20) <= 'z'))) return at;
        const size_t close = word.find('>', at);
        return close == std::string_view::npos ? at : close;
    }
    // The letters of a word, `enough` at most: the most of them in a row that no line may end between. Ideographs part
    // at any place.
    static size_t LettersOf(std::string_view word, size_t enough) {
        size_t most = 0, letters = 0;
        for (size_t at = 0; at < word.size() && most < enough; at++) {
            const unsigned char c = static_cast<unsigned char>(word[at]);
            const size_t end = c == ']' || c == '<' ? HiddenEnd(word, at) : at;
            if (end != at) {
                at = end;
                if (c == ']') letters = 0;
            } else if (c >= 0xE3 && c < 0xEE) {
                letters = 0;
            } else if ((c & 0xC0) != 0x80) {
                most = std::max(most, ++letters);
            }
        }
        return most;
    }
    // The em they are wide in Helvetica, and a little for wider fonts.
    static double WidthOf(std::string_view word, bool bold) {
        const uint16_t* const advances = StandardTextWidths(false, bold ? 1 : 0);
        unsigned most = 0, width = 0;
        bool code = false;
        for (size_t at = 0; at < word.size(); at++) {
            const unsigned char c = static_cast<unsigned char>(word[at]);
            const size_t end = HiddenEnd(word, at);
            if (end != at) {
                at = end;
                if (c == ']') width = 0;
                continue;
            }
            if (c >= 0xE3 && c < 0xEE) width = 0;
            else if (c == '`') width += 135;   // its padding
            else if (c >= 0xC0) width += 560;
            else if (c >= ' ' && c < 0x7F && (code || c != '*')) width += code ? 540 : advances[c - ' '];
            code = code != (c == '`');
            most = std::max(most, width);
        }
        return most * 0.00106 + 0.1;
    }

    // The em a table needs (kPageWidth), those of its columns in columnWidths; 0 where so few columns always fit.
    double TableWidth(const TableRows& rows) {
        const size_t columns = rows[0].size(), enough = Html() ? kLongWord : kReaderLongWord;
        const double whole = Html() ? kWholeWord : kReaderWholeWord, padding = columns > kManyColumns ? kCloseCellPadding : kCellPadding;
        double width = static_cast<double>(columns) * padding;
        if (static_cast<double>(columns) * whole + width <= (Html() ? kPageWidth : kReaderPageWidth)) return 0.0;
        columnWidths.clear();
        for (size_t column = 0; column < columns; column++) {
            const bool units = rows.Align(column) == 1;
            size_t most = 0;
            std::string_view word = LongestWord(rows[0][column], most, enough), unit;
            double needed = word.empty() ? 0.0 : WidthOf(word, true);
            word = {};
            for (size_t row = 1; row < rows.size() && most < enough; row++) {
                if (column >= rows[row].size()) continue;
                const std::string_view cell = rows[row][column];
                if (cell.size() <= most) continue;
                const std::string_view longer = LongestWord(cell, most, enough);
                if (!longer.empty()) word = longer;
                if (cell.size() >= kProseCell) needed = std::max(needed, Html() ? 10.0 : 8.0);   // the first .p's
                else if (units && cell.size() > unit.size() && NumberWithUnit(cell)) unit = cell;
            }
            for (const std::string_view text : { word, unit }) {
                if (!text.empty()) needed = std::max(needed, WidthOf(text, false));
            }
            columnWidths.push_back(std::min(static_cast<int>(needed * 10.0 + 0.999) / 10.0, whole));
            width += columnWidths.back();
        }
        return width;
    }

    void WriteContents() {
        if (contentsWritten || parse.contentsPage || parse.contents.empty()) return;
        contentsWritten = true;
        out->Lit("<section class=\"toc\" role=\"doc-toc\"><h2>Contents</h2>\n");
        std::string list;
        b.AppendContentsList(list, parse.contents, false);
        out->Bytes(list);
        out->Lit("</section>\n");
    }

    // ---- images ---------------------------------------------------------------------------------
    struct Shown {
        const ImageSource* source = nullptr;
        const std::string* alt = nullptr;
        std::string name;   // its media file; empty when it cannot be shown
    };

    // The media file of `source`'s image, added the first time; empty when it cannot be shown. A
    // file is read once a build however its path is spelled ("a.png", "./a.png"): what was added
    // or failed is kept by the key its path resolves to (imageNames, failedKeys), and by the
    // source as written (sourceNames), which spares resolving it again.
    std::string ShowImage(const ImageSource& source) {
        if (Stopped()) return std::string();
        const uint32_t base = EmbedImageBase(source);
        // A path resolves from its file's folder: in a book the same `src` in another folder is
        // another image.
        std::string sourceKey = std::to_string(base);
        sourceKey += '\0';
        if (!IsHttpUrl(source.src)) sourceKey += RayoMd::File::ParentOf(b.files[file].path);
        sourceKey += '\0';
        sourceKey += source.src;
        const auto known = sourceNames.find(sourceKey);
        if (known != sourceNames.end()) return known->second;
        std::string name;
        ResolvedImage resolved;
        if (ResolveImageSource(policy, options, source.src, base, resolved) && failedKeys.count(resolved.key) == 0) {
            const auto added = imageNames.find(resolved.key);
            if (added != imageNames.end()) {
                name = added->second;
            } else {
                std::string data;
                auto kept = b.keepFiles ? KeepResolvedImage(resolved, options, [&data](std::string_view head) {
                    const char* extension = "";
                    bool stored = false;   // not of an SVG, whose end is looked at too
                    if (ImageType(head, extension, stored) == nullptr || !stored) return false;
                    data = head;
                    return true;
                }) : nullptr;
                const bool read = kept != nullptr || ReadResolvedImage(resolved, options, urlBudget, source.src, data);
                if (Stopped()) return std::string();   // a cancelled read is no failure to keep
                if (read && !b.AddImage(resolved.key, std::move(data), name, std::move(kept))) name.clear();
                if (name.empty()) failedKeys.insert(resolved.key);
            }
        }
        sourceNames.emplace(std::move(sourceKey), name);
        return name;
    }

    // An image block: its images side by side, one of a row that cannot be shown as its alt text
    // among them; with none to show, the PDF's fallback paragraph. Each counts in failedImages.
    void WriteImage(const Block& block) {
        const ImageSource& image = *block.image;
        std::vector<Shown> items;
        items.push_back({ &image, &block.text, ShowImage(image) });
        for (const ImageSource& item : image.row) {
            if (Stopped()) return;
            items.push_back({ &item, &item.alt, ShowImage(item) });
        }
        size_t shown = 0;
        for (const Shown& item : items) {
            if (item.name.empty()) b.failedImages++;
            else shown++;
        }
        if (shown == 0) {
            WriteImageFallback(block);
            return;
        }
        b.visual = true;
        out->Lit("<div class=\"img");
        if (items.size() > 1) out->Lit(" row");
        out->Bytes(block.align == 1 ? " l" : block.align == 3 ? " r" : "");
        out->Lit("\">");
        for (const Shown& item : items) {
            const bool linked = !item.source->link.empty() && OpenLink(item.source->link);
            if (item.name.empty()) {
                out->Text(ImageFallbackText(*item.source, *item.alt));
            } else {
                out->Lit("<img src=\"");
                out->Bytes(item.name);
                out->Lit("\" alt=\"");
                out->Text(*item.alt, true);
                out->Byte('"');
                AppendSize(*item.source, item.name);
                out->Lit("/>");
            }
            if (linked) out->Lit("</a>");
        }
        out->Lit("</div>\n");
    }

    // An <img>'s width and height attributes as the PDF reads them (points, pixels times 0.75), in
    // CSS pixels; a width in percent of the text's. An image narrowed to the page keeps the shape it was
    // given. One without them has its file's size.
    void AppendSize(const ImageSource& source, const std::string& name) {
        if (source.widthHint <= 0.0f && source.heightHint <= 0.0f) {
            const auto width = viewBoxWidths.find(name);
            if (width == viewBoxWidths.end()) return;
            out->Lit(" width=\"");
            out->Unsigned(width->second);
            out->Byte('"');
            return;
        }
        out->Lit(" style=\"");
        if (source.widthHint > 0.0f) {
            out->Lit("width:");
            if (source.widthPercent) {
                AppendDecimal3(*out, std::min(100.0, static_cast<double>(source.widthHint) * 100.0));
                out->Byte('%');
            } else {
                AppendDecimal3(*out, static_cast<double>(source.widthHint) / 0.75);
                out->Lit("px");
            }
            out->Byte(';');
        }
        if (source.heightHint > 0.0f && !source.widthPercent) {
            const double height = static_cast<double>(source.heightHint) / 0.75;
            if (source.widthHint > 0.0f) {
                out->Lit("aspect-ratio:");
                AppendDecimal3(*out, static_cast<double>(source.widthHint) / 0.75);
                out->Byte('/');
                AppendDecimal3(*out, height);
                out->Byte(';');
            } else {
                out->Lit("height:");
                AppendDecimal3(*out, height);
                out->Lit("px;object-fit:contain;");
            }
        }
        out->Byte('"');
    }

    // What the PDF shows for an image it cannot: its alt text, else its source, as a paragraph;
    // a row's items joined by " · ", linked ones as links.
    void WriteImageFallback(const Block& block) {
        const ImageSource& image = *block.image;
        if (image.row.empty() && image.link.empty()) {
            std::string fallback = block.text.empty() ? image.src : block.text;
            if (fallback.empty()) fallback = "image";
            WriteParagraph(fallback, block.align);
            return;
        }
        out->Lit("<p");
        out->Bytes(AlignClass(block.align));
        out->Byte('>');
        const auto item = [&](const ImageSource& source, const std::string& alt, bool first) {
            if (!first) out->Lit(" \xC2\xB7 ");
            const bool linked = !source.link.empty() && OpenLink(source.link);
            out->Text(ImageFallbackText(source, alt));
            if (linked) out->Lit("</a>");
        };
        item(image, block.text, true);
        for (const ImageSource& source : image.row) item(source, source.alt, false);
        out->Lit("</p>\n");
    }

    // ---- inline text ----------------------------------------------------------------------------
    // Paragraph text: inline Markdown, its line feeds explicit line breaks, each line parsed on its
    // own as the PDF's renderers parse it.
    void WriteInlineText(std::string_view text) {
        size_t start = 0;
        for (;;) {
            const size_t end = text.find('\n', start);
            WriteRuns(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
            if (end == std::string_view::npos) return;
            out->Lit("<br/>");
            start = end + 1;
        }
    }

    void WriteRuns(std::string_view text) {
        if (text.empty()) return;
        text.remove_prefix(out->PlainText(text));
        if (text.empty()) return;
        ParseInlineRuns(text, runs);
        // The target last asked for: its range in runs.urls, which the runs of one link share, so
        // the bytes of two targets are compared, and OpenLink asked, once a link, not once a run
        // (a label of 100,000 runs before a 1 MB target).
        std::string_view open;
        size_t openBegin = 0, openEnd = 0;
        bool asked = false, linked = false, refused = false;
        size_t written = 0;   // of the run's text, with the formula before it
        for (size_t index = 0; index < runs.runs.size(); index++) {
            const InlineRun& run = runs.runs[index];
            if (Stopped()) break;   // a line of formulas grows thirty times its source
            const std::string_view url = runs.Url(run);
            if (run.math == InlineMath::Picture) {
                if (linked) out->Lit("</a>");
                linked = asked = false;
                WritePicture(runs.Text(run), PictureTarget(url));
                continue;
            }
            const bool note = run.math == InlineMath::Note;
            const bool same = asked && run.urlBegin == openBegin && run.urlEnd == openEnd;
            if (linked && (note || (!same && url != open))) {
                out->Lit("</a>");
                linked = false;
            }
            if (!note && !url.empty() && !same) {
                // Another link of the same target goes on in the open one, as a refused one
                // is refused again.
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
            if (run.math == InlineMath::Inline) {
                const InlineRun* const next = index + 1 < runs.runs.size() ? &runs.runs[index + 1] : nullptr;
                const bool plain = next != nullptr && next->math == InlineMath::None && !next->lineBreak && !next->bold && !next->italic &&
                    !next->strike && !next->code && next->decor == 0 && next->urlBegin == run.urlBegin && next->urlEnd == run.urlEnd;
                written = WriteJoined(plain ? runs.Text(*next) : std::string_view(), [&] { WriteRun(run, 0); });
                continue;
            }
            WriteRun(run, written);
            written = 0;
        }
        if (linked) out->Lit("</a>");
    }

    // An image among text, in the link around it.
    void WritePicture(std::string_view alt, const PictureTarget& target) {
        ImageSource image;
        image.src = target.source;
        Html::SetImageSize(image, target.width, target.height);
        const std::string name = ShowImage(image);
        const bool linked = !target.link.empty() && OpenLink(target.link);
        if (name.empty()) {
            b.failedImages++;
            out->Text(ImageFallbackText(image, std::string(alt)));
        } else {
            b.visual = true;
            out->Lit("<img class=\"t\" src=\"");
            out->Bytes(name);
            out->Lit("\" alt=\"");
            out->Text(alt, true);
            out->Byte('"');
            AppendSize(image, name);
            out->Lit("/>");
        }
        if (linked) out->Lit("</a>");
    }

    // A line may end on either side of a formula's <svg>. What touches it, "(x", "n-th" or the comma after it,
    // stays with it in one element: writes that from the text before, the formula and the start of `after`, whose bytes
    // it returns.
    template <typename Write>
    size_t WriteJoined(std::string_view after, const Write& formula) {
        const auto letter = [](char c) { return c > ' ' && c < 0x7F && c != '>'; };
        const std::string_view before = out->Written();
        size_t behind = 0, ahead = 0;
        while (behind < before.size() && behind <= kJoinedBytes && letter(before[before.size() - 1 - behind])) behind++;
        if (behind > kJoinedBytes) {
            for (behind = 0; std::strchr("([{", before[before.size() - 1 - behind]) != nullptr;) behind++;
        }
        while (ahead < after.size() && ahead <= kJoinedBytes && letter(after[ahead])) ahead++;
        if (ahead > kJoinedBytes || (ahead < after.size() && after[ahead] != ' ')) {
            for (ahead = 0; ahead < after.size() && ahead < kJoinedBytes && std::strchr(")]},.;:!?%", after[ahead]) != nullptr;) ahead++;
        }
        if (behind + ahead != 0) out->Insert(behind, "<span class=\"k\">");
        formula();
        if (behind + ahead == 0) return 0;
        out->Text(after.substr(0, ahead));
        out->Lit("</span>");
        return ahead;
    }

    // The run's text from `from` on.
    void WriteRun(const InlineRun& run, size_t from) {
        const std::string_view text = runs.Text(run).substr(from);
        switch (run.math) {
        case InlineMath::Note: {
            if (const Footnotes* footnotes = b.files[file].notes) {
                const auto found = footnotes->numbers.find(NormalizeReferenceLabel(text));
                if (found != footnotes->numbers.end() && found->second > 0) {
                    WriteNoteReference(static_cast<size_t>(found->second));
                    return;
                }
            }
            out->Lit("[^");
            out->Text(text);
            out->Byte(']');
            return;
        }
        case InlineMath::Inline:
        case InlineMath::Display: {
            const bool display = run.math == InlineMath::Display;
            if (display) out->Lit("<span class=\"md\">");
            if (!WriteFormula("", text, display, false)) {
                out->Lit("<code>");
                out->Text(display ? "$$" : "$");
                out->Text(text);
                out->Text(display ? "$$" : "$");
                out->Lit("</code>");
            }
            if (display) out->Lit("</span>");
            return;
        }
        default:
            break;
        }
        if (run.lineBreak) {
            out->Lit("<br/>");
            return;
        }
        if (text.empty()) return;
        const bool script = IsScript(run.math);
        if (run.bold) out->Lit("<strong>");
        if (run.italic) out->Lit("<em>");
        if (run.strike) out->Lit("<del>");
        if (run.decor & kDecorUnderline) out->Lit("<u>");
        if (run.decor & kDecorMark) out->Lit("<mark>");
        if (script) out->Bytes(run.math == InlineMath::Sup ? "<sup>" : "<sub>");
        if (run.code) {
            const size_t most = Html() ? kKeptCode : kReaderKeptCode;
            if (text.size() > most) WriteLongCode(text, most);
            else {
                if (text.find_first_of("-/") != std::string_view::npos) out->Lit("<code class=\"k\">");
                else out->Lit("<code>");
                out->Text(text);
            }
            out->Lit("</code>");
        } else if (text.size() > kKeptCode && run.urlEnd != run.urlBegin && text.find(' ') == std::string_view::npos) {
            WritePath(text);
        } else {
            out->Text(text);
        }
        if (script) out->Bytes(run.math == InlineMath::Sup ? "</sup>" : "</sub>");
        if (run.decor & kDecorMark) out->Lit("</mark>");
        if (run.decor & kDecorUnderline) out->Lit("</u>");
        if (run.strike) out->Lit("</del>");
        if (run.italic) out->Lit("</em>");
        if (run.bold) out->Lit("</strong>");
    }

    // An address or a path, whose lines may end after its slashes: browsers would cut it anywhere.
    void WritePath(std::string_view text) {
        size_t written = 0;
        for (size_t at = text.find('/', 1); at != std::string_view::npos && at + 1 < text.size(); at = text.find('/', at + 1)) {
            if (text[at - 1] == '/' || text[at + 1] == '/' || text[at + 1] == ' ') continue;
            out->Text(text.substr(written, at + 1 - written));
            out->Lit("<wbr/>");
            written = at + 1;
        }
        out->Text(text.substr(written));
    }

    // Code that lines may break, but not after the dashes of its options ("--page-size=A5").
    void WriteLongCode(std::string_view text, size_t most) {
        out->Lit("<code>");
        size_t written = 0;
        for (size_t at = 0; at < text.size();) {   // where a word begins
            const size_t end = std::min(text.find(' ', at), text.size());
            if (text[at] == '-' && end - at > 2 && end - at <= most) {
                WritePath(text.substr(written, at - written));
                out->Lit("<span class=\"k\">");
                out->Text(text.substr(at, end - at));
                out->Lit("</span>");
                written = end;
            }
            at = end + 1;
        }
        WritePath(text.substr(written));
    }

    // Heading and cell text with formulas (Block::hasMath): plain text, formulas and note marks.
    void WriteMathText(std::string_view text, bool bold) {
        size_t written = 0;   // of the segment, with the formula before it
        ForEachMathTextSegment(text, [&](std::string_view segment, bool isMath) {
            if (!isMath) {
                out->Text(segment.substr(written));
                written = 0;
                return;
            }
            if (segment[0] == kNoteMark) {
                WriteNoteReference(NoteMarkNumber(segment));
                return;
            }
            const auto formula = [&] {
                if (WriteFormula("", segment, false, bold)) return;
                out->Lit("<code>$");
                out->Text(segment);
                out->Lit("$</code>");
            };
            const std::string_view rest = text.substr(static_cast<size_t>(segment.data() + segment.size() - text.data()) + 1);
            written = WriteJoined(rest.substr(0, rest.find(kMathTextOpen)), formula);
        });
    }

    void WriteNoteReference(size_t number) {
        const SourceFile& f = b.files[file];
        if (number == 0 || number > f.noteTargets.size()) return;
        Enqueue(number);
        if (Html()) out->Lit("<sup><a role=\"doc-noteref\" href=\"");
        else out->Lit("<sup><a epub:type=\"noteref\" role=\"doc-noteref\" class=\"fn\" href=\"");
        b.AppendTarget(*out, f.noteTargets[number - 1]);
        out->Byte('"');
        if (!referenced[number - 1]) {
            referenced[number - 1] = true;
            Place(f.referenceTargets[number - 1]);
        }
        out->Byte('>');
        out->Unsigned(number);
        out->Lit("</a></sup>");
    }

    // ---- links ----------------------------------------------------------------------------------
    // Writes "<a href=...>" and returns true, or nothing when `url` leads nowhere the output has.
    bool OpenLink(std::string_view url) {
        const size_t mark = out->Size();
        out->Lit("<a href=\"");
        if (!AppendHref(url)) {
            out->Cut(mark);
            return false;
        }
        out->Lit("\">");
        return true;
    }

    bool AppendHref(std::string_view url) {
        if (url.empty()) return false;
        if (url[0] == '#') return AppendFragment(file, url.substr(1), false);
        if (parse.book != nullptr) {
            const size_t hash = url.find('#');
            const size_t target = BookFileOfLink(parse.book->chapters, parse.bookPaths, b.files[file].bookIndex, url.substr(0, hash));
            if (target != std::string::npos && target < parse.sourceOfBookFile.size() && parse.sourceOfBookFile[target] != kNone) {
                const std::string_view fragment = hash == std::string_view::npos ? std::string_view() : url.substr(hash + 1);
                return AppendFragment(parse.sourceOfBookFile[target], fragment, true);
            }
        }
        // A relative target the book has no file for: an EPUB holds no other files, an HTML page
        // lies among them, a book's in its folder.
        const bool relative = !HasScheme(url);
        if (relative ? !Html() : !UsableAuthority(url)) return false;
        if (relative && !folder.empty() && url[0] != '/' && url[0] != '?') AppendExternalUrl(*out, UrlAboveFolder(folder, url));
        else AppendExternalUrl(*out, url);
        return true;
    }

    // "#fragment" of file `index` by the PDF's rules (HeadingTargets::ReserveFragment); with
    // `fileTop`, one it does not have goes to the file's top.
    bool AppendFragment(size_t index, std::string_view written, bool fileTop) {
        const uint32_t target =
            FragmentTarget(b.files[index], &parse.contents, written, [this](const char* text) { return b.HeadingTarget(text); }, kNone);
        if (target != kNone) {
            b.AppendTarget(*out, target);
            return true;
        }
        if (!fileTop) return false;
        b.AppendTarget(*out, b.files[index].top);
        return true;
    }

    // ---- formulas -------------------------------------------------------------------------------
    // Writes `before` and the <svg> element of a formula, made once for the same TeX and style, in the text's
    // colour; false, with nothing written, when it shows its source instead (a math limit, the build's 64 MiB
    // of formulas spent). An EPUB's has its glyphs' outlines in
    // itself, each time it is shown, and counts each time: readers that draw an <svg> on its own
    // (KOReader's crengine) find no outlines defined elsewhere in the chapter. In an HTML page its glyphs
    // are <use> elements.
    bool WriteFormula(std::string_view before, std::string_view tex, bool display, bool bold) {
        if (Stopped()) return false;
        std::string key(tex);
        key += '\0';
        key += display ? 'd' : 't';
        key += bold ? 'b' : 'r';
        auto found = formulas.find(key);
        if (found == formulas.end()) {
            Formula entry;
            if (formulaBytes < kMaxFormulaBytes) {
                const MathFormula formula = MathFormula::Layout(tex, kMathSize, display, &kTextFallback, 0.0, bold, 0.0);
                std::string svg;
                MathGlyphUse glyphs;
                if (!formula.Empty() && !formula.SourceFallback() &&
                    (Html() ? formula.EmitSvgUses(svg, glyphs) : formula.EmitSvgElement(svg)) &&
                    formulaBytes + svg.size() <= kMaxFormulaBytes) {
                    const bool wide = AppendInlineFormula(entry.element, formula, tex, svg);
                    if (wide && !display) b.wideFormula = true;
                    if (Html()) {
                        formulaBytes += svg.size();
                        entry.glyphs = static_cast<uint32_t>(formulaGlyphs.size());
                        formulaGlyphs.push_back(glyphs);
                    }
                }
            }
            found = formulas.emplace(std::move(key), std::move(entry)).first;
        }
        const Formula& formula = found->second;
        if (formula.element.empty()) return false;
        if (Html()) {
            MathGlyphUse& page = b.glyphs[chapter];
            const MathGlyphUse& own = formulaGlyphs[formula.glyphs];
            for (int face = 0; face < kMathFontCount; face++) {
                for (int word = 0; word < 4; word++) page.bits[face][word] |= own.bits[face][word];
            }
        } else {
            if (formulaBytes + formula.element.size() > kMaxFormulaBytes) return false;
            formulaBytes += formula.element.size();
            b.svgChapters.resize(b.chapters.size());
            b.svgChapters[chapter] = 1;
        }
        b.visual = true;
        out->Bytes(before);
        out->Bytes(formula.element);
        return true;
    }

    // `svg` ("<svg ...", EmitSvgElement, EmitSvgUses) of `formula` with its label, and its size and place
    // on the line in em of the text. Whether it is wider than a phone's page.
    static bool AppendInlineFormula(std::string& to, const MathFormula& formula, std::string_view tex, std::string_view svg) {
        constexpr size_t kElement = 4;   // "<svg"
        const double pad = formula.SvgPad(), overhang = formula.SvgOverhang();
        to.reserve(svg.size() + 2 * tex.size() + 120);
        XmlTail element(to);
        const double width = (formula.Width() + 2.0 * overhang) / kBodySize;
        element.Lit("<svg class=\"mi");
        if (width > kWideFormula) element.Lit(" w");
        element.Lit("\" role=\"img\" aria-label=\"");
        element.Text(tex, true);
        element.Lit("\" style=\"width:");
        AppendDecimal3(element, width);
        element.Lit("em;height:");
        AppendDecimal3(element, (formula.Ascent() + formula.Descent() + 2.0 * pad) / kBodySize);
        element.Lit("em;vertical-align:");
        AppendDecimal3(element, -((formula.Descent() + pad) / kBodySize));
        element.Lit("em;margin:0 ");
        AppendDecimal3(element, -(overhang / kBodySize));
        element.Lit("em\"");
        element.Bytes(svg.substr(kElement));
        return width > kWideFormula;
    }
};

const char* PageKey(const SourceFile& file) {
    return reinterpret_cast<const char*>(file.blocks);
}

Builder::Builder(const PdfOptions& options, const ExportParse& parse, Flavour outputFlavour)
    : flavour(outputFlavour), impl(new Impl(*this, options, parse)) {
    turned = parse.fromRight;
    files.reserve(parse.files.size());
    for (const ParsedFile& file : parse.files) {
        files.emplace_back(file);
        impl->Index(files.size() - 1);
    }
}

Builder::~Builder() = default;

void Builder::Write(size_t file) {
    if (!cancelled && !tooLarge) impl->Write(file);
}

uint32_t Builder::HeadingTarget(const char* text) const {
    const auto found = impl->headingTargets.find(text);
    return found == impl->headingTargets.end() ? kNone : found->second;
}

void Builder::AppendTarget(XmlTail& out, uint32_t target) const {
    if (flavour == Flavour::Epub && targets[target].chapter != kNone) AppendTargetHref(out, target);
    else AppendToken(out, kTargetToken, target);
}

void Builder::AppendTarget(std::string& out, uint32_t target) const {
    XmlTail tail(out);
    AppendTarget(tail, target);
}

void Builder::AppendTargetHref(std::string& out, uint32_t index, bool fragment) const {
    XmlTail tail(out);
    AppendTargetHref(tail, index, fragment);
}

void Builder::AppendTargetHref(XmlTail& out, uint32_t index, bool fragment) const {
    // Every writer of document text drops the token's byte, so only AppendTarget makes one; were
    // that ever broken, a stray token still names a chapter.
    assert(index < targets.size());
    if (index >= targets.size()) {
        AppendChapterName(out, 0);
        return;
    }
    const Target& target = targets[index];
    uint32_t chapter = target.chapter;
    if (chapter == kNone) {
        // Never written (a reference only text the EPUB leaves out held): the top of its file.
        chapter = files[target.file].firstChapter;
        fragment = false;
    }
    AppendChapterName(out, chapter == kNone ? 0 : chapter);
    if (fragment && !target.id.empty()) {
        out.Byte('#');
        out.Bytes(target.id);
    }
}

void Builder::AppendPageHref(std::string& out, uint32_t index, uint32_t page) const {
    assert(index < targets.size());
    if (index >= targets.size()) {   // as AppendTargetHref
        out += '#';
        return;
    }
    const Target* target = &targets[index];
    if (target->chapter == kNone) target = &targets[files[target->file].top];
    const bool other = flavour == Flavour::Site && target->chapter != page && target->chapter < pageNames.size();
    if (other) AppendUrlPart(out, pageNames[target->chapter]);
    if (other && target->id.empty()) return;
    out += '#';   // alone: the top of the page
    AppendUrlPart(out, target->id);
}

void Builder::Resolve(std::string& text) const {
    // Each token's place and its href, all hrefs in one string.
    std::vector<size_t> tokens, hrefEnds;
    std::string hrefs;
    for (size_t at = text.find(kTargetToken); at != std::string::npos && at + kTokenBytes <= text.size();
         at = text.find(kTargetToken, at + kTokenBytes)) {
        AppendTargetHref(hrefs, TokenIndex(text, at));
        assert(hrefs.size() - (hrefEnds.empty() ? 0 : hrefEnds.back()) >= kTokenBytes);
        tokens.push_back(at);
        hrefEnds.push_back(hrefs.size());
    }
    if (tokens.empty()) return;
    // Every href is longer than its token ("c0001.xhtml" at least), so the text only moves right:
    // from its end back, each piece lands at or after where it was, never on text not yet moved.
    size_t from = text.size();   // text before here is not moved yet
    size_t to = from - kTokenBytes * tokens.size() + hrefs.size();
    text.resize(to);
    char* const p = &text[0];
    for (size_t k = tokens.size(); k-- > 0;) {
        const size_t after = tokens[k] + kTokenBytes;
        to -= from - after;
        std::memmove(p + to, p + after, from - after);
        const size_t href = k == 0 ? 0 : hrefEnds[k - 1];
        to -= hrefEnds[k] - href;
        std::memcpy(p + to, hrefs.data() + href, hrefEnds[k] - href);
        from = tokens[k];
    }
    assert(to == from);
}

void Builder::PackChapter(size_t index) {
    std::string& text = chapters[index];
    if (text.find(kTargetToken) != std::string::npos) return;   // a link to what is not written yet
    text += chapterEnd;
    PackageEntry entry({}, std::move(text));
    if (pageStart != 0) entry.StartsWith(KnownPart::EpubPage, pageStart);
    ahead->Take(entry);
    ended.resize(index + 1);
    ended[index] = { true, entry.ahead };
    text = std::move(entry.data);   // a short one stays
}

PackageEntry Builder::TakeChapter(size_t index, std::string name) {
    PackageEntry entry(std::move(name), std::move(chapters[index]));
    if (index < ended.size() && ended[index].whole) {
        entry.ahead = ended[index].ahead;
    } else {
        Resolve(entry.data);
        entry.data += chapterEnd;
    }
    if (pageStart != 0 && entry.ahead == nullptr) entry.StartsWith(KnownPart::EpubPage, pageStart);
    return entry;
}

#ifdef RAYOMD_VIEWER
size_t Builder::PlaceSource(size_t first, size_t index, std::string_view text, size_t entry) const {
    size_t token = text.find(kTargetToken);
    size_t grown = 0;   // what Resolve adds before the place looked at
    std::string href;
    const auto place = [&](size_t& at) {
        for (; token < at; token = text.find(kTargetToken, token + kTokenBytes)) {
            href.clear();
            AppendTargetHref(href, TokenIndex(text, token));
            grown += href.size() - kTokenBytes;
        }
        at += grown;
    };
    for (; first < sourceBlocks->size() && (*sourceBlocks)[first].entry == index; first++) {
        EpubBlock& block = (*sourceBlocks)[first];
        place(block.begin);
        place(block.end);
        block.entry = static_cast<uint32_t>(entry);
    }
    return first;
}
#endif

std::vector<Builder::NavItem> Builder::NavItems(const std::vector<ContentsEntry>& entries, bool nav) const {
    std::vector<NavItem> items;
    items.reserve(entries.size());
    int previous = 0;
    for (size_t index = 0; index < entries.size(); index++) {
        const ContentsEntry& entry = entries[index];
        const uint32_t target = HeadingTarget(entry.heading);
        const int level = std::max(1, std::min(entry.level, previous + 1));
        if (target == kNone && nav &&
            (index + 1 >= entries.size() || std::min(entries[index + 1].level, level + 1) <= level)) {
            continue;
        }
        items.push_back({ level, target, &entry.text });
        previous = level;
    }
    return items;
}

size_t Builder::AppendContentsList(std::string& out, const std::vector<ContentsEntry>& entries, bool nav) const {
    const std::vector<NavItem> items = NavItems(entries, nav);
    Lit(out, "<ol>\n");
    int depth = 1;
    for (size_t index = 0; index < items.size(); index++) {
        const NavItem& item = items[index];
        if (item.level > depth) {
            Lit(out, "\n<ol>\n");
            depth = item.level;
        } else {
            if (index != 0) Lit(out, "</li>\n");
            for (; depth > item.level; depth--) Lit(out, "</ol></li>\n");
        }
        Lit(out, "<li>");
        if (item.target != kNone) {
            Lit(out, "<a href=\"");
            AppendTarget(out, item.target);
            Lit(out, "\">");
        } else {
            Lit(out, "<span>");
        }
        const size_t before = out.size();
        AppendXmlText(out, *item.text);
        if (out.size() == before) Lit(out, "Untitled");
        out += item.target != kNone ? "</a>" : "</span>";
    }
    if (!items.empty()) Lit(out, "</li>\n");
    for (; depth > 1; depth--) Lit(out, "</ol></li>\n");
    Lit(out, "</ol>\n");
    return items.size();
}

bool Builder::AddImage(const std::string& key, std::string&& bytes, std::string& name,
    std::shared_ptr<const RayoMd::File::KeptFile> file) {
    const auto found = impl->imageNames.find(key);
    if (found != impl->imageNames.end()) {
        name = found->second;
        return true;
    }
    const char* extension = "";
    bool stored = true;
    const char* type = ImageType(bytes, extension, stored);
    MediaFile image{ {}, {}, type, stored, nullptr, std::move(file) };
    const unsigned width = type != nullptr && !stored ? ViewBoxWidth(bytes) : 0;
    if (!image.file) image.data = std::move(bytes);
    if (type == nullptr || impl->imageBytes + image.Size() > kMaxAllImageBytes || media.size() >= kMaxMediaFiles)
        return false;
    impl->imageBytes += image.Size();
    image.name = "img/i" + std::to_string(impl->imageCount++) + '.' + extension;
    AddMedia(std::move(image));
    name = MediaReference(media.size() - 1);
    if (width != 0) impl->viewBoxWidths.emplace(name, width);
    impl->imageNames.emplace(key, name);
    return true;
}

bool Builder::AddMedia(MediaFile file) {
    if (media.size() >= kMaxMediaFiles) return false;
    writtenBytes += file.Size();
    // Without helpers an SVG packed between two paragraphs only pushes the writer's code and data out of
    // the caches: +3.5 % user cycles on tester.md.
    if (ahead != nullptr && ahead->HasHelpers() && !file.stored) {
        PackageEntry entry({}, std::move(file.data));
        ahead->Take(entry);
        file.data = std::move(entry.data);
        file.ahead = entry.ahead;
    }
    media.push_back(std::move(file));
    return true;
}

std::string Builder::MediaReference(size_t index) const {
    if (flavour != Flavour::Html) return media[index].name;
    std::string token;
    {
        XmlTail tail(token);
        AppendToken(tail, kMediaToken, static_cast<uint32_t>(index));
    }
    return token;
}

namespace {

// `rgb` as light as a night theme's black shows at 4.5:1 or more: its luminance, with squares for WCAG's curve, past what
// the curve gives there.
uint32_t OnBlack(uint32_t rgb) {
    const uint32_t from[3] = { rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255 };
    uint32_t to[3] = { from[0], from[1], from[2] };
    for (uint32_t step = 1; step <= 16 && 2126 * to[0] * to[0] + 7152 * to[1] * to[1] + 722 * to[2] * to[2] < 2200u * 255 * 255; step++) {
        for (int channel = 0; channel < 3; channel++) to[channel] = from[channel] + (255 - from[channel]) * step / 16;
    }
    return to[0] << 16 | to[1] << 8 | to[2];
}

// "#RRGGBBAA": what shows as `rgb` on white and hides as little as can be of what is under it.
void AppendClearColor(std::string& css, uint32_t rgb) {
    const uint32_t channels[3] = { rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255 };
    const uint32_t least = std::min({ channels[0], channels[1], channels[2] }), alpha = 255 - least;
    uint32_t clear = 0;
    for (const uint32_t channel : channels) clear = clear << 8 | (alpha == 0 ? 0 : ((channel - least) * 255 + alpha / 2) / alpha);
    AppendColor(css, clear);
    static constexpr char kHex[] = "0123456789ABCDEF";
    css += kHex[alpha >> 4];
    css += kHex[alpha & 15];
}

} // namespace

void AppendWideTables(std::string& css) {
    Lit(css, ".wide { --pad: 1.15; } .many { --pad: 0.45; } .many th, .many td { padding: 0.3em 0.2em; }\n"
             ".wide > table { font-size: max(0.5em, min(0.9em, calc(var(--page) / var(--t)))); }\n"
             ".wide th, .wide td { overflow-wrap: anywhere; min-width: 0; } .wide .k { white-space: normal; }\n"
             ".wide th { min-width: min(calc(1em * var(--w)), "
             "calc(var(--page) * (var(--w) + var(--pad)) / var(--t) - 1em * var(--pad))); }\n");
}

void AppendStyleSheet(std::string& css, const Colors& c, const std::string& fontFaces, bool reader, bool turned) {
    css += fontFaces;
    const auto color = [&css](const char* before, uint32_t rgb, const char* after) {
        css += before;
        AppendColor(css, rgb);
        css += after;
    };
    // A word wider than the line is cut, as the PDF cuts it.
    // Between blocks of text is half a line of it, around the others two thirds.
    Lit(css, "body { font-family: ");
    if (!fontFaces.empty()) Lit(css, "\"RayoTheme\", ");
    // A reading system's night theme recolours what has no colour of its own: text and headings that
    // are a black say nothing of it to an EPUB's reader.
    const auto black = [reader](uint32_t rgb) { return reader && rgb >> 16 == (rgb & 0xFF) && (rgb >> 8 & 0xFF) == (rgb & 0xFF); };
    Lit(css, "sans-serif; ");
    if (!black(c.text)) color("color: ", c.text, "; ");
    Lit(css, "line-height: 1.35; overflow-wrap: break-word; }\nh1, h2, h3, h4, h5, h6 { ");
    if (!black(c.heading)) color("color: ", c.heading, "; ");
    css += "font-weight: bold; line-height: 1.2; margin: 1.1em 0 0.45em; page-break-after: avoid; break-after: avoid; }\n";
    css += "h1 { font-size: 2.26em; } h2 { font-size: 1.91em; } h3 { font-size: 1.57em; } h4 { font-size: 1.3em; } "
           "h5 { font-size: 1.13em; } h6 { font-size: 1.04em; }\n"
           "@media (max-width: 40em) { h1 { font-size: 1.8em; } h2 { font-size: 1.55em; } h3 { font-size: 1.35em; } "
           "h4 { font-size: 1.2em; } }\n"
           "p, ul, ol { margin: 0 0 0.75em; } ul, ol { padding-left: 2.5em; } li + li { margin-top: 0.2em; }\n"
           "li > ul, li > ol { margin: 0.2em 0 0; } li > p { margin: 0.5em 0; }\n"
           "th { text-align: left; } .c { text-align: center; } .r { text-align: right; }\n"
           "sup, sub { font-size: 0.7em; line-height: 0; } sup + sup { margin-left: 0.25em; }\n";
    // Links are underlined in text, where colour alone would not tell them (WCAG 1.4.1); the
    // navigation and tables of contents are lists of links only.
    if (black(c.link)) Lit(css, "a { color: inherit; }\n");
    else color("a { color: ", c.link, "; }\n");
    Lit(css, "section.toc a, nav a { text-decoration: none; }\n");
    // "monospace, monospace": a lone "monospace" makes web engines size code from 13 px, not the
    // text's 16 (code a fifth smaller than the PDF draws it).
    color("code { font-family: monospace, monospace; color: ", c.codeText, "; ");
    color("background: ", c.codeFill, "; padding: 0 0.15em; font-size: 0.9em; line-height: 1; } .k { white-space: nowrap; }\n");
    color("pre.code, pre.math-source { font-family: monospace, monospace; background: ", c.codeTile,
          "; margin: 1.2em 0; padding: 0.6em 0.8em; white-space: pre-wrap; overflow-wrap: break-word; tab-size: 4; "
          "font-size: 0.83em; line-height: 1.35; }\na code { color: inherit; }\n");
    color("pre.math-source { background: ", c.mathTile, "; }\n");
    color("pre code { background: none; padding: 0; font-size: 1em; line-height: inherit; color: ", c.plainCode, "; }\n");
    for (int index = 1; index <= 9; index++) {
        Lit(css, ".t");
        css += static_cast<char>('0' + index);
        color(" { color: ", c.tokens[index], "; }\n");
    }
    Lit(css, ".li, .ld { display: block; margin: 0 -0.8em; padding: 0 0.8em; }");
    color(" .li { background: ", c.inserted, "; }");
    color(" .ld { background: ", c.deleted, "; }\n");
    color("blockquote, .alert { margin: 1em 0; padding: 0.6em 0.9em; border: 0 solid ", c.quoteBar, "; border-left-width: 0.26em; ");
    color("background: ", c.quoteFill, "; ");
    color("color: ", c.quoteText, "; }\n");
    css += "blockquote > :first-child, .alert > :first-child { margin-top: 0; } "
           "blockquote > :last-child, .alert > :last-child, aside > :last-child { margin-bottom: 0; }\n"
           ".alert-title { font-weight: bold; margin: 0 0 0.3em; } .alert > .alert-title + * { margin-top: 0.3em; }\n";
    for (int index = 1; index <= 7; index++) {
        const char digit = static_cast<char>('0' + index);
        Lit(css, ".a");
        css += digit;
        color(" { border-color: ", c.alerts[index], "; }");
        Lit(css, " .a");
        css += digit;
        color(" .alert-title { color: ", c.alertTitles[index], "; }\n");
    }
    Lit(css, "table { border-collapse: collapse; margin: 1.1em 0; font-size: 0.9em; }\n");
    color("th, td { border: 0.04em solid ", c.border,
          "; padding: 0.3em 0.55em; vertical-align: top; overflow-wrap: break-word; }\n"
          ".w { max-width: 24em; overflow-wrap: anywhere; min-width: ");
    if (reader) {
        // Two pages stand side by side in a wide window.
        Lit(css, "min(7em, 40vw); }\n.wide { --page: min(88vw, 40rem); } @media (min-width: 60em) { .wide { --page: min(42vw, 40rem); } }\n");
        AppendWideTables(css);
    } else {
        Lit(css, "12em; }\n");
    }
    // A colour with each fill: a night theme changes the text around them. A browser shows by a shadow under the cells
    // that a table goes on.
    Lit(css, "th { background: ");
    if (reader) AppendColor(css, c.tableFill);
    else AppendClearColor(css, c.tableFill);
    color("; color: ", c.text, "; font-weight: bold; }\n");
    color("hr { border: none; border-top: 0.07em solid ", c.rule, "; margin: 1.5em 0; } hr + h1, hr + h2, hr + h3, hr + h4, hr + h5, "
          "hr + h6 { margin-top: 0; }\n");
    Lit(css, "li.task { list-style: none; } .box { display: inline-block; width: 1.3em; margin-left: -1.3em; }\n");
    color("mark { background: ", c.mark, "; ");
    color("color: ", c.text, "; }\n");
    css += "img { max-width: 100%; height: auto; } img:not([style]) { max-height: 95vh; }\n"
           ".img { text-align: center; margin: 1em 0; } .img.l { text-align: left; } .img.r { text-align: right; } "
           ".img img { vertical-align: bottom; } img.t { vertical-align: middle; }\n"
           ".row { display: flex; flex-wrap: wrap; gap: 0.5em; justify-content: center; align-items: flex-end; } "
           ".row.l { justify-content: flex-start; } .row.r { justify-content: flex-end; } .row > * { max-width: 100%; }\n"
           "figure.diagram { margin: 1em 0; text-align: center; }\n"
           "p.math { text-align: center; margin: 0.9em 0; }\n"
           "span.md { display: block; text-align: center; margin: 0.6em 0; }\n"
           // A formula's drawing is wider than its room on the line by what its letters may reach past it.
           "svg.mi { max-width: calc(100% + 0.44em); }\n"
           ".num { font-weight: bold; }\n";
    color("section.footnotes { font-size: 0.85em; border-top: 0.04em solid ", c.rule,
          "; margin-top: 1.5em; padding-top: 0.5em; } aside + aside { margin-top: 0.5em; }\n");
    css += "section.toc ol, nav ol { list-style: none; padding-left: 0; } "
           "section.toc ol ol, nav ol ol { padding-left: 1.5em; } "
           "section.toc li, nav li { padding-left: 1.2em; text-indent: -1.2em; }\n"
           ".cover, h1.title { text-align: center; } .cover { margin-top: 30%; }\n";
    if (reader) {
        // On a night theme's black: what is dark on a clear ground has its white, a theme's headings and links are
        // lighter. A link on a fill has the PDF's blue: its own is one for both white and black.
        Lit(css, "img { background: #fff; }\n");
        const bool own = c.link == kReaderLinkColor;
        color("blockquote a, .alert a, th a, mark a, a code { color: ", own ? kStyleColors.link : c.link, "; }\n");
        if (!black(c.heading) || (!own && !black(c.link))) {
            Lit(css, "@media (prefers-color-scheme: dark) {");
            if (!black(c.heading)) color(" h1, h2, h3, h4, h5, h6 { color: ", OnBlack(c.heading), "; }");
            if (!own) color(" :not(blockquote):not(.alert) > * > a, section.toc a, nav a { color: ", OnBlack(c.link), "; }");
            Lit(css, " }\n");
        }
    }
    if (turned) {
        // The sides turn with text that runs from the right, but not in code and drawings.
        css += "pre, code, svg { direction: ltr; unicode-bidi: isolate; } pre { text-align: left; } th { text-align: start; }\n"
               "blockquote, .alert { border-width: 0; border-inline-start-width: 0.26em; }\n"
               "ul, ol { padding-left: 0; padding-inline-start: 2.5em; } .box { margin-left: 0; margin-inline-start: -1.3em; }\n"
               "section.toc ol, nav ol { padding-inline-start: 0; } "
               "section.toc ol ol, nav ol ol { padding-left: 0; padding-inline-start: 1.5em; }\n"
               "section.toc li, nav li { padding-left: 0; padding-inline-start: 1.2em; } "
               "sup + sup { margin-left: 0; margin-inline-start: 0.25em; }\n"
               ".row.l { justify-content: left; } .row.r { justify-content: right; } "
               "table[dir=\"rtl\"] { margin-left: auto; } table[dir=\"ltr\"] { margin-right: auto; }\n";
    }
}

// --embed-fonts: the theme's font files whole, at most 32 MiB in all, as @font-face rules; none
// when the regular face cannot be embedded, as the family would then set all text in another.
std::string EmbedFonts(const PdfOptions& options, Builder& builder) {
    std::string faces;
    if (!options.embedFonts || options.theme.fontPath.empty()) return faces;
    struct Face {
        const std::string* path;
        const char* weight;
        const char* style;
    };
    const Face list[] = { { &options.theme.fontPath, "normal", "normal" },
                          { &options.theme.fontBoldPath, "bold", "normal" },
                          { &options.theme.fontItalicPath, "normal", "italic" },
                          { &options.theme.fontBoldItalicPath, "bold", "italic" } };
    size_t total = 0;
    int count = 0;
    for (const Face& face : list) {
        if (face.path->empty()) continue;
        std::string bytes;
        const char* extension = nullptr;
        const char* type = nullptr;
        bool local = true;
#ifdef _WIN32
        local = IsLocalThemeFile(*face.path);
#endif
        if (local && RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(*face.path), kMaxFontBytes - total, bytes) &&
            bytes.size() >= 4) {
            if (std::memcmp(bytes.data(), "\0\1\0\0", 4) == 0 || std::memcmp(bytes.data(), "true", 4) == 0) {
                extension = ".ttf";
                type = "font/ttf";
            } else if (std::memcmp(bytes.data(), "OTTO", 4) == 0) {
                extension = ".otf";
                type = "font/otf";
            }
        }
        if (type == nullptr) {
            if (face.path == list[0].path) return faces;
            continue;
        }
        const size_t size = bytes.size();
        if (!builder.AddMedia({ "fonts/f" + std::to_string(count) + extension, std::move(bytes), type, true })) break;
        total += size;
        count++;
        Lit(faces, "@font-face { font-family: \"RayoTheme\"; font-weight: ");
        faces += face.weight;
        Lit(faces, "; font-style: ");
        faces += face.style;
        Lit(faces, "; src: url(\"");
        faces += builder.MediaReference(builder.media.size() - 1);
        Lit(faces, "\"); }\n");
    }
    return faces;
}

void AppendCover(std::string& body, const std::string& logo, const std::string& title, const DocumentMetadata& front,
    Builder& builder) {
    std::string bytes;
    std::string name;
    bool local = !logo.empty();
#ifdef _WIN32
    local = local && IsLocalThemeFile(logo);
#endif
    if (local && RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(logo), kMaxImageBytes, bytes) &&
        builder.AddImage("logo:" + logo, std::move(bytes), name)) {
        Lit(body, "<p><img src=\"");
        body += name;
        Lit(body, "\" alt=\"\"/></p>\n");
        builder.visual = true;
    } else if (!logo.empty()) {
        builder.failedImages++;   // as the PDF counts a logo it cannot show
    }
    Lit(body, "<h1>");
    AppendXmlText(body, title);
    Lit(body, "</h1>\n");
    for (const std::string* line : { &front.subject, &front.author, &front.date }) {
        if (line->empty()) continue;
        Lit(body, "<p>");
        AppendXmlText(body, *line);
        Lit(body, "</p>\n");
    }
}

} // namespace TinyPdf::Internal::Epub
