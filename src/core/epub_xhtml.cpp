// SPDX-License-Identifier: Apache-2.0

#include "epub_xhtml.h"

#include "access_policy.h"
#include "book.h"
#include "embeds.h"
#include "highlight.h"
#include "image_source.h"
#include "inline_markdown.h"
#include "math_layout.h"
#include "mermaid.h"
#include "svg.h"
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
constexpr size_t kKeptCode = 24;            // bytes of code in a line that is not broken at its '-' and '/'
constexpr size_t kJoinedBytes = 12;         // the longest text on each side of a formula that a line keeps with it
constexpr double kSmallPage = 340.0;        // pixels between the margins of a phone's page
// Cells of a table: the letters of a word that may be broken anywhere, and the bytes of one of sentences.
constexpr size_t kLongWord = 28;
constexpr size_t kProseCell = 60;
// A table of more columns than kWholeWordColumns whose longest words, each counted as at most kWholeWord letters,
// have more than kNarrowPage together does not fit a phone: 350 pixels at 0.9 of 16, less the cells' padding.
constexpr size_t kWholeWordColumns = 3;
constexpr size_t kWholeWord = 14;
constexpr size_t kNarrowPage = 35;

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
    void AppendText(std::string&, std::string_view, bool) override {}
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

// The dots of a URL's path segment that is no name: 1 for ".", 2 for "..", each also as "%2e"; 0 for
// any other.
int DotSegment(std::string_view segment) {
    int dots = 0;
    for (size_t at = 0; at < segment.size(); dots++) {
        if (segment[at] == '.') at++;
        else if (segment.size() - at >= 3 && segment[at] == '%' && segment[at + 1] == '2' && (segment[at + 2] | 0x20) == 'e') at += 3;
        else return 0;
    }
    return dots <= 2 ? dots : 0;
}

// `url`, a relative one of a file in `folder`, a URL's path without dots but in front, as it is from
// where that path begins. What would then read as more than a path ("x:y", "//x") begins with "./".
std::string UrlAboveFolder(std::string_view folder, std::string_view url) {
    const std::string_view path = url.substr(0, url.find_first_of("?#"));
    std::vector<std::string_view> segments;
    for (size_t at = 0; at <= folder.size();) {
        const size_t end = std::min(folder.find('/', at), folder.size());
        segments.push_back(folder.substr(at, end - at));
        at = end + 1;
    }
    for (size_t at = 0; at <= path.size();) {
        const size_t end = std::min(path.find('/', at), path.size());
        const std::string_view segment = path.substr(at, end - at);
        const int dots = DotSegment(segment);
        if (dots == 2 && !segments.empty() && DotSegment(segments.back()) != 2) segments.pop_back();
        else if (dots != 1) segments.push_back(segment);
        if (dots != 0 && end == path.size()) segments.push_back({});   // a folder: "x/.." is "./"
        at = end + 1;
    }
    std::string joined;
    joined.reserve(folder.size() + url.size() + 3);
    if (segments[0].empty() || segments[0].find(':') != std::string_view::npos) joined = "./";
    for (size_t k = 0; k < segments.size(); k++) {
        if (k > 0) joined += '/';
        joined += segments[k];
    }
    joined += url.substr(path.size());
    return joined;
}

} // namespace

std::string PathInBook(const std::string& path, const std::string& directory) {
    std::string root = directory.empty() ? "." : directory;
    RayoMd::File::Normalize(root);
    RayoMd::File::Path absolute;
    if (!RayoMd::File::IsAbsolute(std::string_view(root)) || RayoMd::File::IsAbsolute(std::string_view(path)) ||
        !RayoMd::File::Absolute(RayoMd::File::PathFromUtf8(path), absolute)) {
        return RayoMd::File::RelativePath(path, root);
    }
    std::string whole = RayoMd::File::PathToUtf8(absolute);
    RayoMd::File::Normalize(whole);
    return RayoMd::File::RelativePath(whole, root);
}

class Builder::Impl {
public:
    Impl(Builder& owner, const PdfOptions& buildOptions, const ExportParse& buildParse)
        : b(owner), options(buildOptions), parse(buildParse), policy(buildOptions) {}

    Builder& b;
    const PdfOptions& options;
    const ExportParse& parse;
    LocalImagePolicy policy;
    std::string folder;   // LinkFolder of the file being written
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

    // Media: images by what they were read as (the resolved path or URL; failedKeys those that
    // cannot be shown), and by source as a document names them (a failed one by an empty name), as
    // MediaReference names them; formulas by TeX and style.
    std::unordered_map<std::string, std::string> imageNames;
    std::unordered_set<std::string> failedKeys;
    std::unordered_map<std::string, std::string> sourceNames;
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
        if (parse.book != nullptr && Html()) folder = LinkFolder(f);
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

    void WriteHeading(const Block& block) {
        const char level = static_cast<char>('0' + std::clamp(block.level, 1, 6));
        out->Lit("<h");
        out->Byte(level);
        const auto target = headingTargets.find(block.text.data());
        if (target != headingTargets.end()) Place(target->second);
        out->Bytes(AlignClass(block.align));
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
        out->Byte('>');
        WriteInlineText(text);
        out->Lit("</p>\n");
    }

    void WriteQuote(const Block& block) {
        if (block.alert == 0) {
            out->Lit("<blockquote>\n");
            if (block.children.empty()) {
                if (!block.text.empty()) WriteParagraph(block.text, 0);
            } else {
                WriteBlocks(block.children);
            }
            out->Lit("</blockquote>\n");
            return;
        }
        const unsigned alert = std::min<unsigned>(block.alert, 7);
        out->Lit("<div class=\"alert a");
        out->Byte(static_cast<char>('0' + alert));
        out->Lit("\" role=\"note\"><p class=\"alert-title\">");
        if (block.text.empty()) out->Bytes(kAlertTitles[alert]);
        else WriteRuns(block.text);   // a callout's title: its emphasis, links and note references
        out->Lit("</p>\n");
        if (block.text.empty() || CalloutHasBody(block)) WriteBlocks(block.children);
        out->Lit("</div>\n");
    }

    // Consecutive items of one kind as one list, tasks among bullets; nested lists are an item's children.
    size_t WriteList(const std::vector<Block>& blocks, size_t begin) {
        const Block& first = blocks[begin];
        const auto numbered = [](const Block& item) { return item.type == BlockType::Numbered && item.task == 0; };
        const bool ordered = numbered(first);
        size_t end = begin + 1;
        while (end < blocks.size() && blocks[end].type == first.type && numbered(blocks[end]) == ordered) end++;
        if (!ordered) {
            out->Lit("<ul>\n");
        } else {
            out->Lit("<ol");
            if (first.number != 1) {
                out->Lit(" start=\"");
                out->Int(first.number);
                out->Byte('"');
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
            out->Byte('>');
            expected = static_cast<long long>(item.number) + 1;
            // The box hangs where a bullet stands.
            if (item.task == 2) out->Lit("<span class=\"box\">\xE2\x98\x91</span> ");
            else if (item.task != 0) out->Lit("<span class=\"box\">\xE2\x98\x90</span> ");
            WriteInlineText(item.text);
            if (!item.children.empty()) {
                out->Byte('\n');
                WriteBlocks(item.children);
            }
            out->Lit("</li>\n");
        }
        out->Bytes(ordered ? "</ol>\n" : "</ul>\n");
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

    // A page narrows a diagram to itself, but not below 0.7 of its size, where its labels are 11 pixels high: from
    // there on it scrolls.
    static void KeepReadable(std::string& svg) {
        const size_t at = svg.find(" width=\"");
        double width = 0.0;
        for (size_t digit = at == std::string::npos ? svg.size() : at + 8; digit < svg.size() && svg[digit] >= '0' && svg[digit] <= '9'; digit++) {
            width = width * 10.0 + (svg[digit] - '0');
        }
        if (width * 0.7 <= kSmallPage) return;
        std::string style = " style=\"min-width:";
        style += std::to_string(static_cast<int>(width * 0.7));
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
        // Words stay whole while they fit a small screen side by side, of three columns always; in a table with too
        // many, which a reading system would cut at the page's edge, they may break. A browser scrolls it instead.
        if (!Html() && WideWords(block.rows)) out->Lit("<table class=\"wide\">\n<thead><tr>");
        else out->Lit("<table>\n<thead><tr>");
        WriteRow(block, 0, true);
        out->Lit("</tr></thead>\n");
        if (block.rows.size() > 1) {
            out->Lit("<tbody>\n");
            for (size_t row = 1; row < block.rows.size() && !Stopped(); row++) {
                out->Lit("<tr>");
                WriteRow(block, row, false);
                out->Lit("</tr>\n");
            }
            out->Lit("</tbody>\n");
        }
        out->Lit("</table>\n");
    }

    void WriteRow(const Block& block, size_t row, bool header) {
        const std::vector<std::string>& cells = block.rows[row];
        for (size_t column = 0; column < cells.size(); column++) {
            const int align = column < block.aligns.size() ? block.aligns[column] : -1;
            const char kind = header ? 'h' : 'd';
            out->Lit("<t");
            out->Byte(kind);
            // w: one with a word its column must not be as wide as; p: one of more text than a narrow column should hold.
            const std::string& cell = cells[column];
            const bool longWord = cell.size() >= kLongWord && LongestWord(cell, kLongWord - 1, kLongWord) == kLongWord;
            const bool prose = Html() && cell.size() >= kProseCell;
            if (longWord || prose || align == 0 || align == 1) {
                out->Lit(" class=\"");
                if (longWord) out->Lit("w ");
                if (prose) out->Lit("p ");
                if (align == 0) out->Byte('c');
                else if (align == 1) out->Byte('r');
                else out->Cut(out->Size() - 1);
                out->Byte('"');
            }
            out->Byte('>');
            if (block.hasMath) WriteMathText(cell, header);
            else WriteInlineText(cell);
            out->Lit("</t");
            out->Byte(kind);
            out->Byte('>');
        }
    }

    // The letters of the cell's longest word, `enough` at most, if they are more than `most`, else `most`. Looks at one
    // byte in so many and from there back to the blank before it, so at a few in a cell of short words.
    static size_t LongestWord(std::string_view cell, size_t most, size_t enough) {
        for (size_t start = 0; most < enough && start + most < cell.size();) {
            size_t at = start + most;
            while (at > start && cell[at] != ' ') at--;
            if (cell[at] == ' ') {
                start = at + 1;
                continue;
            }
            const size_t end = std::min(cell.find(' ', start + most), cell.size());
            most = std::max(most, LettersOf(cell.substr(start, end - start), enough));
            start = end + 1;
        }
        return most;
    }
    // The letters of a word, `enough` at most: the most of them in a row that no line may end between. A link's target
    // does not show, and ideographs part at any place.
    static size_t LettersOf(std::string_view word, size_t enough) {
        size_t most = 0, letters = 0;
        for (size_t at = 0; at < word.size() && most < enough; at++) {
            const unsigned char c = static_cast<unsigned char>(word[at]);
            const bool target = c == ']' && at + 1 < word.size() && word[at + 1] == '(';
            if (target) at = std::min(word.find(')', at), word.size());
            if (target || (c >= 0xE3 && c < 0xEE)) letters = 0;
            else if ((c & 0xC0) != 0x80) most = std::max(most, ++letters);
        }
        return most;
    }
    static bool WideWords(const std::vector<std::vector<std::string>>& rows) {
        const size_t columns = rows[0].size();
        if (columns <= kWholeWordColumns) return false;
        size_t together = 0;
        for (size_t column = 0; column < columns && together <= kNarrowPage; column++) {
            size_t most = 1;
            for (size_t row = 0; row < rows.size() && most < kWholeWord; row++) {
                if (column < rows[row].size()) most = LongestWord(rows[row][column], most, kWholeWord);
            }
            together += most;
        }
        return together > kNarrowPage;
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
                const bool read = ReadResolvedImage(resolved, options, urlBudget, source.src, data);
                if (Stopped()) return std::string();   // a cancelled read is no failure to keep
                if (read && !b.AddImage(resolved.key, std::move(data), name)) name.clear();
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
                AppendSizeStyle(*item.source);
                out->Lit("/>");
            }
            if (linked) out->Lit("</a>");
        }
        out->Lit("</div>\n");
    }

    // An <img>'s width and height attributes as the PDF reads them (points, pixels times 0.75), in
    // CSS pixels; a width in percent of the text's. In an HTML page an image narrowed to the page
    // keeps the shape it was given.
    void AppendSizeStyle(const ImageSource& source) {
        if (source.widthHint <= 0.0f && source.heightHint <= 0.0f) return;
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
            if (Html() && source.widthHint > 0.0f) {
                out->Lit("aspect-ratio:");
                AppendDecimal3(*out, static_cast<double>(source.widthHint) / 0.75);
                out->Byte('/');
                AppendDecimal3(*out, height);
                out->Byte(';');
            } else {
                out->Lit("height:");
                AppendDecimal3(*out, height);
                out->Lit("px;");
                if (Html()) out->Lit("object-fit:contain;");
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
            if (!WriteFormula({}, text, display, false)) {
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
            const bool kept = text.size() <= kKeptCode && text.find_first_of("-/") != std::string_view::npos;
            if (kept) out->Lit("<code class=\"k\">");
            else out->Lit("<code>");
        }
        out->Text(text);
        if (run.code) out->Lit("</code>");
        if (script) out->Bytes(run.math == InlineMath::Sup ? "</sup>" : "</sub>");
        if (run.decor & kDecorMark) out->Lit("</mark>");
        if (run.decor & kDecorUnderline) out->Lit("</u>");
        if (run.strike) out->Lit("</del>");
        if (run.italic) out->Lit("</em>");
        if (run.bold) out->Lit("</strong>");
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
                if (WriteFormula({}, segment, false, bold)) return;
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

    // The folder of a book's file `f` in the book's, as a URL's path; empty for one right in it.
    std::string LinkFolder(const SourceFile& f) const {
        const std::string path = PathInBook(parse.bookPaths[f.bookIndex], parse.book->directory);
        std::string url;
        for (const char c : RayoMd::File::ParentOf(std::string_view(path))) {
            if (c == '%') Lit(url, "%25");
            else if (c == '?') Lit(url, "%3F");
            else if (c == '#') Lit(url, "%23");
#ifdef _WIN32
            else if (c == '\\') url += '/';
#endif
            else url += c;
        }
        return url;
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
                    AppendInlineFormula(entry.element, formula, tex, svg);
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
    // on the line in em of the text.
    static void AppendInlineFormula(std::string& to, const MathFormula& formula, std::string_view tex, std::string_view svg) {
        constexpr size_t kElement = 4;   // "<svg"
        const double pad = formula.SvgPad(), overhang = formula.SvgOverhang();
        to.reserve(svg.size() + 2 * tex.size() + 120);
        XmlTail element(to);
        element.Lit("<svg class=\"mi\" role=\"img\" aria-label=\"");
        element.Text(tex, true);
        element.Lit("\" style=\"width:");
        AppendDecimal3(element, (formula.Width() + 2.0 * overhang) / kBodySize);
        element.Lit("em;height:");
        AppendDecimal3(element, (formula.Ascent() + formula.Descent() + 2.0 * pad) / kBodySize);
        element.Lit("em;vertical-align:");
        AppendDecimal3(element, -((formula.Descent() + pad) / kBodySize));
        element.Lit("em;margin:0 ");
        AppendDecimal3(element, -(overhang / kBodySize));
        element.Lit("em\"");
        element.Bytes(svg.substr(kElement));
    }
};

const char* PageKey(const SourceFile& file) {
    return reinterpret_cast<const char*>(file.blocks);
}

Builder::Builder(const PdfOptions& options, const ExportParse& parse, Flavour outputFlavour)
    : flavour(outputFlavour), impl(new Impl(*this, options, parse)) {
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
    ahead->Take(entry);
    ended.resize(index + 1);
    ended[index] = { true, entry.ahead };
    text = std::move(entry.data);   // a short one stays
}

PackageEntry Builder::TakeChapter(size_t index, std::string name) {
    PackageEntry entry(std::move(name), std::move(chapters[index]));
    if (index < ended.size() && ended[index].whole) {
        entry.ahead = ended[index].ahead;
        return entry;
    }
    Resolve(entry.data);
    entry.data += chapterEnd;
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

bool Builder::AddImage(const std::string& key, std::string&& bytes, std::string& name) {
    const auto found = impl->imageNames.find(key);
    if (found != impl->imageNames.end()) {
        name = found->second;
        return true;
    }
    const char* extension = "";
    bool stored = true;
    const char* type = ImageType(bytes, extension, stored);
    if (type == nullptr || impl->imageBytes + bytes.size() > kMaxAllImageBytes || media.size() >= kMaxMediaFiles)
        return false;
    impl->imageBytes += bytes.size();
    AddMedia({ "img/i" + std::to_string(impl->imageCount++) + '.' + extension, std::move(bytes), type, stored });
    name = MediaReference(media.size() - 1);
    impl->imageNames.emplace(key, name);
    return true;
}

bool Builder::AddMedia(MediaFile file) {
    if (media.size() >= kMaxMediaFiles) return false;
    writtenBytes += file.data.size();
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

void AppendStyleSheet(std::string& css, const Colors& c, const std::string& fontFaces, bool reader) {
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
           "p, ul, ol { margin: 0 0 0.75em; } li + li { margin-top: 0.2em; }\n"
           "li > ul, li > ol { margin: 0.2em 0 0; } li > p { margin: 0.5em 0; }\n"
           "th { text-align: left; } .c { text-align: center; } .r { text-align: right; }\n"
           "sup, sub { font-size: 0.7em; line-height: 0; }\n";
    // Links are underlined in text, where colour alone would not tell them (WCAG 1.4.1); the
    // navigation and tables of contents are lists of links only.
    color("a { color: ", c.link, "; }\nsection.toc a, nav a { text-decoration: none; }\n");
    // "monospace, monospace": a lone "monospace" makes web engines size code from 13 px, not the
    // text's 16 (code a fifth smaller than the PDF draws it).
    color("code { font-family: monospace, monospace; color: ", c.codeText, "; ");
    color("background: ", c.codeFill, "; padding: 0 0.15em; font-size: 0.9em; line-height: 1; } .k { white-space: nowrap; }\n");
    color("pre.code, pre.math-source { font-family: monospace, monospace; background: ", c.codeTile,
          "; margin: 1.2em 0; padding: 0.6em 0.8em; white-space: pre-wrap; overflow-wrap: break-word; tab-size: 4; "
          "font-size: 0.83em; line-height: 1.35; }\n");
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
    color("blockquote, .alert { margin: 1em 0; padding: 0.6em 0.9em; border-left: 0.26em solid ", c.quoteBar, "; ");
    color("background: ", c.quoteFill, "; ");
    color("color: ", c.quoteText, "; }\n");
    css += "blockquote > :first-child, .alert > :first-child { margin-top: 0; } "
           "blockquote > :last-child, .alert > :last-child, aside > :last-child { margin-bottom: 0; }\n"
           ".alert-title { font-weight: bold; margin: 0 0 0.3em; }\n";
    for (int index = 1; index <= 7; index++) {
        const char digit = static_cast<char>('0' + index);
        Lit(css, ".a");
        css += digit;
        color(" { border-left-color: ", c.alerts[index], "; }");
        Lit(css, " .a");
        css += digit;
        color(" .alert-title { color: ", c.alertTitles[index], "; }\n");
    }
    Lit(css, "table { border-collapse: collapse; margin: 1.1em 0; font-size: 0.9em; }\n");
    color("th, td { border: 0.04em solid ", c.border,
          "; padding: 0.3em 0.55em; vertical-align: top; overflow-wrap: break-word; }\n"
          ".w { max-width: 24em; overflow-wrap: anywhere; } .wide th, .wide td { overflow-wrap: anywhere; }\n");
    color("th { background: ", c.tableFill, "; font-weight: bold; }\n");
    color("hr { border: none; border-top: 0.07em solid ", c.rule, "; margin: 1.5em 0; }\n");
    Lit(css, "li.task { list-style: none; } .box { display: inline-block; width: 1.3em; margin-left: -1.3em; }\n");
    color("mark { background: ", c.mark, "; color: inherit; }\n");
    css += "img { max-width: 100%; } img:not([style]) { max-height: 95vh; }\n"
           ".img { text-align: center; margin: 1em 0; } .img.l { text-align: left; } .img.r { text-align: right; }\n"
           ".img img { vertical-align: bottom; } .img > * + * { margin-left: 0.5em; }\n"
           "figure.diagram { margin: 1em 0; text-align: center; }\n"
           "p.math { text-align: center; margin: 0.9em 0; }\n"
           "span.md { display: block; text-align: center; margin: 0.6em 0; }\n"
           ".num { font-weight: bold; }\n";
    color("section.footnotes { font-size: 0.85em; border-top: 0.04em solid ", c.rule,
          "; margin-top: 1.5em; padding-top: 0.5em; }\n");
    css += "section.toc ol, nav ol { list-style: none; padding-left: 0; } "
           "section.toc ol ol, nav ol ol { padding-left: 1.5em; }\n"
           ".cover, h1.title { text-align: center; } .cover { margin-top: 30%; }\n";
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
