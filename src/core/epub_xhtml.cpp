// SPDX-License-Identifier: Apache-2.0

#include "epub_xhtml.h"

#include "anchors.h"
#include "book.h"
#include "embeds.h"
#include "highlight.h"
#include "math_layout.h"
#include "mermaid.h"
#include "svg.h"
#include "xml_check.h"
#include "../common/exact_math.h"
#include "../common/path.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <charconv>
#include <cstring>
#include <unordered_set>

// The chapters of an EPUB: the blocks of the parse as XHTML, their links as target tokens, and
// the media they show (images, diagrams, formulas). Contract: docs/development/native_epub.md.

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
constexpr size_t kReserveFromBytes = size_t(256) << 10;   // Write: a chapter's room taken once

void AppendInt(std::string& out, long long value) {
    char buffer[24];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, static_cast<size_t>(result.ptr - buffer));
}

// Characters the formula fonts lack: measured roughly, never painted, so that such a formula shows
// its TeX source (EmitSvg declines formulas with fallback text) instead of question marks.
double MeasureFallback(void*, std::string_view utf8, double size) {
    std::string latin;
    RayoMd::Text::TranscodeToWinAnsiLossy(utf8, latin);
    return StandardTextWidth(latin, size, StandardTextFont::Regular);
}
const MathFallbackFont kSourceOnlyFallback{ nullptr, &MeasureFallback, nullptr, 0.75, 0.25 };

// Mermaid's labels measured as the standard renderer's Helvetica measures them; the SVG names
// Helvetica, which the reading system substitutes.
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

void AppendChapterName(std::string& out, size_t index) {
    out += 'c';
    AppendUnsigned(out, static_cast<uint64_t>(index + 1), 4);
    Lit(out, ".xhtml");
}

namespace {

// A decimal with at most three places: "1.5", "-0.083".
void AppendDecimal3(std::string& out, double value) {
    long long thousandths = RayoMd::ExactMath::LlRound(value * 1000.0);
    if (thousandths < 0) {
        out += '-';
        thousandths = -thousandths;
    }
    AppendInt(out, thousandths / 1000);
    const int fraction = static_cast<int>(thousandths % 1000);
    if (fraction == 0) return;
    char digits[3] = { static_cast<char>('0' + fraction / 100), static_cast<char>('0' + fraction / 10 % 10),
                       static_cast<char>('0' + fraction % 10) };
    size_t length = 3;
    while (digits[length - 1] == '0') length--;
    out += '.';
    out.append(digits, length);
}

} // namespace

class Builder::Impl {
public:
    Impl(Builder& owner, const PdfOptions& buildOptions, const Colors& buildColors)
        : b(owner), options(buildOptions), colors(buildColors), policy(buildOptions) {}

    Builder& b;
    const PdfOptions& options;
    const Colors& colors;
    LocalImagePolicy policy;
    UrlFetchBudget urlBudget;
    InlineRuns runs;

    std::unordered_map<const char*, uint32_t> headingTargets;
    std::unordered_map<const Block*, uint32_t> anchorTargets;
    uint32_t headings = 0;
    uint32_t anchors = 0;
    uint32_t notes = 0;

    // The file and chapter being written, and the notes the chapter refers to first, which it ends
    // with.
    size_t file = 0;
    uint32_t chapter = kNone;
    std::string* out = nullptr;
    std::vector<size_t> queue;
    std::vector<bool> queued;
    std::vector<bool> referenced;
    bool contentsWritten = false;

    // Media: images by what they were read as (the resolved path or URL; failedKeys those that
    // cannot be shown), and by source as a document names them (a failed one by an empty name);
    // formulas by TeX, style and colour.
    std::unordered_map<std::string, std::string> imageNames;
    std::unordered_set<std::string> failedKeys;
    std::unordered_map<std::string, std::string> sourceNames;
    size_t imageBytes = 0;
    uint32_t imageCount = 0;
    uint32_t diagramCount = 0;
    std::unordered_map<std::string, std::string> diagramNames;   // by source; empty: shown as code
    size_t diagramBytes = 0;
    struct Formula {
        std::string name;   // empty: shown as its source
        double width = 0.0, height = 0.0, drop = 0.0, overhang = 0.0;   // em
    };
    std::unordered_map<std::string, Formula> formulas;
    size_t formulaBytes = 0;
    uint32_t formulaCount = 0;
    std::vector<uint8_t> codeClasses;
    std::string codeText;   // a code block's text with CRLF line ends made LF

    // Whether writing ends: the build was cancelled, or the chapters and media written so far
    // passed kMaxOutputBytes, long before the ZIP would refuse them. Notes which in the builder's
    // `cancelled` and `tooLarge`, which the build reports.
    bool Stopped() {
        if (!b.cancelled && CancelSet(options.cancel)) b.cancelled = true;
        if (!b.tooLarge && b.writtenBytes + (out != nullptr ? out->size() : 0) > kMaxOutputBytes) b.tooLarge = true;
        return b.cancelled || b.tooLarge;
    }

    uint32_t NewTarget(std::string id, size_t owner) {
        b.targets.push_back({ std::move(id), kNone, static_cast<uint32_t>(owner) });
        return static_cast<uint32_t>(b.targets.size() - 1);
    }

    // Writes `target`'s id attribute, the element being written in the current chapter.
    void Place(uint32_t target) {
        Target& placed = b.targets[target];
        placed.chapter = chapter;
        Lit(*out, " id=\"");
        *out += placed.id;
        *out += '"';
    }

    // ---- index ----------------------------------------------------------------------------------
    // Every heading's anchor by GitHub's rules, a repeated one numbered "-1", "-2", ... skipping one
    // another heading has (tiny_pdf.cpp's HeadingTargets::Index); then every HTML id no heading has;
    // then the notes and their first references.
    void Index(size_t index) {
        SourceFile& f = b.files[index];
        f.top = NewTarget({}, index);
        std::unordered_map<std::string, int> repeats;
        const auto heading = [&](const Block& block) {
            if (block.type != BlockType::Heading) return;
            const uint32_t target = NewTarget("h" + std::to_string(headings++), index);
            headingTargets.emplace(block.text.data(), target);
            std::string anchor = HeadingSlug(HeadingText(block));
            if (f.anchors.count(anchor) != 0) {
                const std::string base = std::move(anchor);
                int& repeat = repeats[base];
                do {
                    anchor = base + '-' + std::to_string(++repeat);
                } while (f.anchors.count(anchor) != 0);
            }
            f.anchors.emplace(std::move(anchor), target);
        };
        const auto anchor = [&](const Block& block) {
            if (block.type != BlockType::Anchor || block.text.empty() || f.anchors.count(block.text) != 0) return;
            const uint32_t target = NewTarget("a" + std::to_string(anchors++), index);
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
            f.noteTargets.push_back(NewTarget("n" + std::to_string(notes + number), index));
            f.referenceTargets.push_back(NewTarget("r" + std::to_string(notes + number), index));
        }
        notes += static_cast<uint32_t>(count);
    }

    // ---- chapters -------------------------------------------------------------------------------
    void NewChapter() {
        if (!b.chapters.empty() && b.chapters.size() >= kMaxChapters) return;
        if (out != nullptr) b.writtenBytes += out->size();
        b.chapters.emplace_back();
        chapter = static_cast<uint32_t>(b.chapters.size() - 1);
        out = &b.chapters.back();
    }

    // The notes the chapter referred to first, after its text, and those they refer to.
    void FinishChapter() {
        if (queue.empty()) return;
        const SourceFile& f = b.files[file];
        Lit(*out, "<section class=\"footnotes\" role=\"doc-endnotes\">\n");
        for (size_t at = 0; at < queue.size() && !Stopped(); at++) {
            const size_t number = queue[at];
            const Block& note = f.notes->notes[number - 1];
            Lit(*out, "<aside epub:type=\"footnote\" role=\"doc-footnote\"");
            Place(f.noteTargets[number - 1]);
            Lit(*out, ">\n");
            WriteParagraph(note.text, 0);
            WriteBlocks(note.children);
            Lit(*out, "</aside>\n");
        }
        Lit(*out, "</section>\n");
        queue.clear();
    }

    void Enqueue(size_t number) {
        if (queued[number - 1]) return;
        queued[number - 1] = true;
        queue.push_back(number);
    }

    void Write(size_t index) {
        file = index;
        SourceFile& f = b.files[index];
        if (b.book != nullptr) policy.SetChapter(f.path);   // as the PDF does, for every file
        const size_t noteCount = f.notes != nullptr ? f.notes->notes.size() : 0;
        queued.assign(noteCount, false);
        referenced.assign(noteCount, false);
        std::unique_ptr<FootnoteLabels> labels;
        if (noteCount != 0) labels.reset(new FootnoteLabels(f.notes->numbers));
        NewChapter();
        // A chapter's XHTML is mostly 1.1 to 1.7 times its Markdown. From 256 KiB of Markdown room is
        // taken once (mapped, so what is not written is not touched) instead of doubling the text
        // again and again, each doubling holding the old text and the new at once; below, the
        // doublings cost less than the room taken.
        if (f.sourceBytes >= kReserveFromBytes) out->reserve(f.sourceBytes + f.sourceBytes / 2);
        f.firstChapter = chapter;
        b.targets[f.top].chapter = chapter;
        const std::vector<Block>& blocks = *f.blocks;
        if (blocks.empty()) *out += kEmptyDocument;
        // A page break begins a chapter where something follows it, after something: blocks that
        // write nothing (Writes) count as neither.
        bool content = false;
        bool pendingBreak = false;
        for (size_t at = 0; at < blocks.size();) {
            if (Stopped()) return;
            if (blocks[at].type == BlockType::PageBreak) {
                pendingBreak = content;
                at++;
                continue;
            }
            if (!Writes(blocks[at])) {
                at++;
                continue;
            }
            if (pendingBreak && b.chapters.size() < kMaxChapters) {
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
            impl.b.sourceBlocks->push_back({ block->sourceLine, block->sourceLines, impl.chapter, impl.out->size(), 0 });
        }
        ~SourceNote() {
            if (noted) (*impl.b.sourceBlocks)[index].end = impl.out->size();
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
            return !contentsWritten && !b.contentsPage && b.contents != nullptr && !b.contents->empty();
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
        case BlockType::Rule: Lit(*out, "<hr/>\n"); break;
        case BlockType::PageBreak: break;
        case BlockType::Image: WriteImage(block); break;
        case BlockType::Contents: WriteContents(); break;
        case BlockType::Anchor: {
            const auto found = anchorTargets.find(&block);
            if (found == anchorTargets.end()) break;
            Lit(*out, "<span");
            Place(found->second);
            Lit(*out, "></span>\n");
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
        Lit(*out, "<h");
        *out += level;
        const auto target = headingTargets.find(block.text.data());
        if (target != headingTargets.end()) Place(target->second);
        *out += AlignClass(block.align);
        *out += '>';
        const auto number = b.numbers.find(block.text.data());
        if (number != b.numbers.end()) {
            Lit(*out, "<span class=\"num\">");
            AppendXmlText(*out, number->second);
            Lit(*out, "</span> ");
        }
        if (block.hasMath) WriteMathText(block.text, colors.heading, true);
        else AppendXmlText(*out, block.text);
        Lit(*out, "</h");
        *out += level;
        Lit(*out, ">\n");
    }

    void WriteParagraph(std::string_view text, uint8_t align) {
        Lit(*out, "<p");
        *out += AlignClass(align);
        *out += '>';
        WriteInlineText(text);
        Lit(*out, "</p>\n");
    }

    void WriteQuote(const Block& block) {
        if (block.alert == 0) {
            Lit(*out, "<blockquote>\n");
            if (block.children.empty()) {
                if (!block.text.empty()) WriteParagraph(block.text, 0);
            } else {
                WriteBlocks(block.children);
            }
            Lit(*out, "</blockquote>\n");
            return;
        }
        const unsigned alert = std::min<unsigned>(block.alert, 7);
        Lit(*out, "<div class=\"alert a");
        *out += static_cast<char>('0' + alert);
        Lit(*out, "\" role=\"note\"><p class=\"alert-title\">");
        if (block.text.empty()) *out += kAlertTitles[alert];
        else WriteRuns(block.text);   // a callout's title: its emphasis, links and note references
        Lit(*out, "</p>\n");
        if (block.text.empty() || CalloutHasBody(block)) WriteBlocks(block.children);
        Lit(*out, "</div>\n");
    }

    // Consecutive items of one kind as one list; nested lists are an item's children.
    size_t WriteList(const std::vector<Block>& blocks, size_t begin) {
        const Block& first = blocks[begin];
        const bool task = first.task != 0;
        const bool ordered = first.type == BlockType::Numbered && !task;
        size_t end = begin + 1;
        while (end < blocks.size() && blocks[end].type == first.type && (blocks[end].task != 0) == task) end++;
        if (task) {
            Lit(*out, "<ul class=\"task\">\n");
        } else if (!ordered) {
            Lit(*out, "<ul>\n");
        } else {
            Lit(*out, "<ol");
            if (first.number != 1) {
                Lit(*out, " start=\"");
                AppendInt(*out, first.number);
                *out += '"';
            }
            Lit(*out, ">\n");
        }
        long long expected = first.number;
        for (size_t at = begin; at < end && !Stopped(); at++) {
            const Block& item = blocks[at];
            RAYOMD_SOURCE(const SourceNote note(*this, &item);)
            Lit(*out, "<li");
            if (ordered && item.number != expected) {
                Lit(*out, " value=\"");
                AppendInt(*out, item.number);
                *out += '"';
            }
            *out += '>';
            expected = static_cast<long long>(item.number) + 1;
            if (task) *out += item.task == 2 ? "\xE2\x98\x91 " : "\xE2\x98\x90 ";
            WriteInlineText(item.text);
            if (!item.children.empty()) {
                *out += '\n';
                WriteBlocks(item.children);
            }
            Lit(*out, "</li>\n");
        }
        *out += task || !ordered ? "</ul>\n" : "</ol>\n";
        return end;
    }

    void WriteCode(const Block& block) {
        std::string_view text(block.text);
        if (text.size() >= 3 && std::memcmp(text.data(), "\xEF\xBB\xBF", 3) == 0) text.remove_prefix(3);
        // A CR before a LF goes: a copy, a line at a time, only of code that has one.
        size_t crlf = text.find("\r\n");
        if (crlf != std::string_view::npos) {
            codeText.clear();
            size_t from = 0;
            do {
                codeText.append(text.data() + from, crlf - from);
                from = crlf + 1;
                crlf = text.find("\r\n", from);
            } while (crlf != std::string_view::npos);
            codeText.append(text.data() + from, text.size() - from);
            text = codeText;
        }
        // The line end of the last line: in <pre> it would only end the block.
        if (!text.empty() && text.back() == '\n') text.remove_suffix(1);
        if (block.codeLanguage == kMermaidCode && options.diagrams && WriteDiagram(text)) return;
        Lit(*out, "<pre class=\"code\"><code>");
        const uint8_t language = block.codeLanguage;
        if (language != 0 && language != kMermaidCode && options.highlightCode && !text.empty()) {
            WriteHighlighted(text, language);
        } else {
            AppendXmlText(*out, text);
        }
        Lit(*out, "</code></pre>\n");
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
            if (tinted) out->append(first == kCodeInserted ? "<span class=\"li\">" : "<span class=\"ld\">", kSpanBytes);
            for (size_t at = line; at < lineEnd;) {
                const uint8_t color = kCodeColorOfClass[codeClasses[at] & 15];
                size_t end = at + 1;
                while (end < lineEnd && ((static_cast<unsigned char>(text[end]) & 0xC0) == 0x80 ||
                                         kCodeColorOfClass[codeClasses[end] & 15] == color)) {
                    end++;
                }
                if (color != 0) {
                    char open[] = "<span class=\"t0\">";
                    open[14] = static_cast<char>('0' + color);
                    out->append(open, kSpanBytes);
                }
                AppendXmlText(*out, text.substr(at, end - at));
                if (color != 0) out->append("</span>", 7);
                at = end;
            }
            if (tinted) out->append("</span>", 7);
            line = lineEnd;
        }
    }

    // A diagram file a source, drawn once; past kMaxDiagramBytes of them, or of media files, the
    // block is code, without drawing it.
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
                if (XmlWellFormed(svg) && diagramBytes + svg.size() <= kMaxDiagramBytes) {
                    diagramBytes += svg.size();
                    name = "img/d" + std::to_string(diagramCount++) + ".svg";
                    if (!b.AddMedia({ name, std::move(svg), "image/svg+xml", false })) name.clear();
                }
            }
            found = diagramNames.emplace(std::string(source), std::move(name)).first;
        }
        if (found->second.empty()) return false;
        Lit(*out, "<figure class=\"diagram\"><img src=\"");
        *out += found->second;
        Lit(*out, "\" alt=\"");
        AppendXmlText(*out, source, true);
        Lit(*out, "\"/></figure>\n");
        b.visual = true;
        return true;
    }

    void WriteMathBlock(const Block& block) {
        std::string image;
        if (FormulaImage(block.text, true, false, colors.text, image)) {
            Lit(*out, "<p class=\"math\">");
            *out += image;
            Lit(*out, "</p>\n");
            return;
        }
        Lit(*out, "<pre class=\"math-source\"><code>");
        AppendXmlText(*out, block.text);
        Lit(*out, "</code></pre>\n");
    }

    void WriteTable(const Block& block) {
        if (block.rows.empty()) return;
        Lit(*out, "<table>\n<thead><tr>");
        WriteRow(block, 0, true);
        Lit(*out, "</tr></thead>\n");
        if (block.rows.size() > 1) {
            Lit(*out, "<tbody>\n");
            for (size_t row = 1; row < block.rows.size() && !Stopped(); row++) {
                Lit(*out, "<tr>");
                WriteRow(block, row, false);
                Lit(*out, "</tr>\n");
            }
            Lit(*out, "</tbody>\n");
        }
        Lit(*out, "</table>\n");
    }

    void WriteRow(const Block& block, size_t row, bool header) {
        const std::vector<std::string>& cells = block.rows[row];
        for (size_t column = 0; column < cells.size(); column++) {
            const int align = column < block.aligns.size() ? block.aligns[column] : -1;
            *out += header ? "<th" : "<td";
            *out += align == 0 ? " class=\"c\"" : align == 1 ? " class=\"r\"" : "";
            *out += '>';
            if (block.hasMath) WriteMathText(cells[column], colors.text, header);
            else WriteInlineText(cells[column]);
            *out += header ? "</th>" : "</td>";
        }
    }

    void WriteContents() {
        if (contentsWritten || b.contentsPage || b.contents == nullptr || b.contents->empty()) return;
        contentsWritten = true;
        Lit(*out, "<section class=\"toc\" role=\"doc-toc\"><h2>Contents</h2>\n");
        b.AppendContentsList(*out, *b.contents, false);
        Lit(*out, "</section>\n");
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
        Lit(*out, "<div class=\"img");
        *out += block.align == 1 ? " l" : block.align == 3 ? " r" : "";
        Lit(*out, "\">");
        for (const Shown& item : items) {
            const bool linked = !item.source->link.empty() && OpenLink(item.source->link);
            if (item.name.empty()) {
                AppendXmlText(*out, ImageFallbackText(*item.source, *item.alt));
            } else {
                Lit(*out, "<img src=\"");
                *out += item.name;
                Lit(*out, "\" alt=\"");
                AppendXmlText(*out, *item.alt, true);
                *out += '"';
                AppendSizeStyle(*item.source);
                Lit(*out, "/>");
            }
            if (linked) Lit(*out, "</a>");
        }
        Lit(*out, "</div>\n");
    }

    // An <img>'s width and height attributes as the PDF reads them (points, pixels times 0.75), in
    // CSS pixels; a width in percent of the text's.
    void AppendSizeStyle(const ImageSource& source) {
        if (source.widthHint <= 0.0f && source.heightHint <= 0.0f) return;
        Lit(*out, " style=\"");
        if (source.widthHint > 0.0f) {
            Lit(*out, "width:");
            if (source.widthPercent) {
                AppendDecimal3(*out, std::min(100.0, static_cast<double>(source.widthHint) * 100.0));
                *out += '%';
            } else {
                AppendDecimal3(*out, static_cast<double>(source.widthHint) / 0.75);
                Lit(*out, "px");
            }
            *out += ';';
        }
        if (source.heightHint > 0.0f && !source.widthPercent) {
            Lit(*out, "height:");
            AppendDecimal3(*out, static_cast<double>(source.heightHint) / 0.75);
            Lit(*out, "px;");
        }
        *out += '"';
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
        Lit(*out, "<p");
        *out += AlignClass(block.align);
        *out += '>';
        const auto item = [&](const ImageSource& source, const std::string& alt, bool first) {
            if (!first) Lit(*out, " \xC2\xB7 ");
            const bool linked = !source.link.empty() && OpenLink(source.link);
            AppendXmlText(*out, ImageFallbackText(source, alt));
            if (linked) Lit(*out, "</a>");
        };
        item(image, block.text, true);
        for (const ImageSource& source : image.row) item(source, source.alt, false);
        Lit(*out, "</p>\n");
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
            Lit(*out, "<br/>");
            start = end + 1;
        }
    }

    void WriteRuns(std::string_view text) {
        if (text.empty()) return;
        ParseInlineRuns(text, runs);
        // The target last asked for: its range in runs.urls, which the runs of one link share, so
        // the bytes of two targets are compared, and OpenLink asked, once a link, not once a run
        // (a label of 100,000 runs before a 1 MB target).
        std::string_view open;
        size_t openBegin = 0, openEnd = 0;
        bool asked = false, linked = false, refused = false;
        for (const InlineRun& run : runs.runs) {
            if (Stopped()) break;   // a line of formulas grows thirty times its source
            const std::string_view url = runs.Url(run);
            const bool note = run.math == InlineMath::Note;
            const bool same = asked && run.urlBegin == openBegin && run.urlEnd == openEnd;
            if (linked && (note || (!same && url != open))) {
                Lit(*out, "</a>");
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
            WriteRun(run);
        }
        if (linked) Lit(*out, "</a>");
    }

    void WriteRun(const InlineRun& run) {
        const std::string_view text = runs.Text(run);
        std::string image;
        switch (run.math) {
        case InlineMath::Note: {
            if (const Footnotes* footnotes = b.files[file].notes) {
                const auto found = footnotes->numbers.find(NormalizeReferenceLabel(text));
                if (found != footnotes->numbers.end() && found->second > 0) {
                    WriteNoteReference(static_cast<size_t>(found->second));
                    return;
                }
            }
            Lit(*out, "[^");
            AppendXmlText(*out, text);
            *out += ']';
            return;
        }
        case InlineMath::Inline:
        case InlineMath::Display: {
            const bool display = run.math == InlineMath::Display;
            if (display) Lit(*out, "<span class=\"md\">");
            if (FormulaImage(text, display, false, colors.text, image)) {
                *out += image;
            } else {
                Lit(*out, "<code>");
                AppendXmlText(*out, display ? "$$" : "$");
                AppendXmlText(*out, text);
                AppendXmlText(*out, display ? "$$" : "$");
                Lit(*out, "</code>");
            }
            if (display) Lit(*out, "</span>");
            return;
        }
        default:
            break;
        }
        if (run.lineBreak) {
            Lit(*out, "<br/>");
            return;
        }
        if (text.empty()) return;
        const bool script = IsScript(run.math);
        if (run.bold) Lit(*out, "<strong>");
        if (run.italic) Lit(*out, "<em>");
        if (run.strike) Lit(*out, "<del>");
        if (run.decor & kDecorUnderline) Lit(*out, "<u>");
        if (run.decor & kDecorMark) Lit(*out, "<mark>");
        if (script) *out += run.math == InlineMath::Sup ? "<sup>" : "<sub>";
        if (run.code) Lit(*out, "<code>");
        AppendXmlText(*out, text);
        if (run.code) Lit(*out, "</code>");
        if (script) *out += run.math == InlineMath::Sup ? "</sup>" : "</sub>";
        if (run.decor & kDecorMark) Lit(*out, "</mark>");
        if (run.decor & kDecorUnderline) Lit(*out, "</u>");
        if (run.strike) Lit(*out, "</del>");
        if (run.italic) Lit(*out, "</em>");
        if (run.bold) Lit(*out, "</strong>");
    }

    // Heading and cell text with formulas (Block::hasMath): plain text, formulas and note marks.
    void WriteMathText(std::string_view text, uint32_t rgb, bool bold) {
        ForEachMathTextSegment(text, [&](std::string_view segment, bool isMath) {
            if (!isMath) {
                AppendXmlText(*out, segment);
                return;
            }
            if (segment[0] == kNoteMark) {
                WriteNoteReference(NoteMarkNumber(segment));
                return;
            }
            std::string image;
            if (FormulaImage(segment, false, bold, rgb, image)) {
                *out += image;
            } else {
                Lit(*out, "<code>$");
                AppendXmlText(*out, segment);
                Lit(*out, "$</code>");
            }
        });
    }

    void WriteNoteReference(size_t number) {
        const SourceFile& f = b.files[file];
        if (number == 0 || number > f.noteTargets.size()) return;
        Lit(*out, "<sup><a epub:type=\"noteref\" role=\"doc-noteref\" class=\"fn\" href=\"");
        b.AppendTarget(*out, f.noteTargets[number - 1]);
        *out += '"';
        if (!referenced[number - 1]) {
            referenced[number - 1] = true;
            Place(f.referenceTargets[number - 1]);
        }
        *out += '>';
        AppendUnsigned(*out, number);
        Lit(*out, "</a></sup>");
        Enqueue(number);
    }

    // ---- links ----------------------------------------------------------------------------------
    // Writes "<a href=...>" and returns true, or nothing when `url` leads nowhere an EPUB has.
    bool OpenLink(std::string_view url) {
        const size_t mark = out->size();
        Lit(*out, "<a href=\"");
        if (!AppendHref(url)) {
            out->resize(mark);
            return false;
        }
        Lit(*out, "\">");
        return true;
    }

    bool AppendHref(std::string_view url) {
        if (url.empty()) return false;
        if (url[0] == '#') return AppendFragment(file, url.substr(1), false);
        if (b.book != nullptr) {
            const size_t hash = url.find('#');
            const size_t target = BookFileOfLink(b.book->chapters, b.bookPaths, b.files[file].bookIndex, url.substr(0, hash));
            if (target != std::string::npos && target < b.sourceOfBookFile.size() && b.sourceOfBookFile[target] != kNone) {
                const std::string_view fragment = hash == std::string_view::npos ? std::string_view() : url.substr(hash + 1);
                return AppendFragment(b.sourceOfBookFile[target], fragment, true);
            }
        }
        if (!HasScheme(url) || !UsableAuthority(url)) return false;
        AppendExternalUrl(*out, url);
        return true;
    }

    // "#fragment" of file `index` by the PDF's rules (HeadingTargets::ReserveFragment); with
    // `fileTop`, one it does not have goes to the file's top.
    bool AppendFragment(size_t index, std::string_view written, bool fileTop) {
        const uint32_t target =
            FragmentTarget(b.files[index], b.contents, written, [this](const char* text) { return b.HeadingTarget(text); }, kNone);
        if (target != kNone) {
            b.AppendTarget(*out, target);
            return true;
        }
        if (!fileTop) return false;
        b.AppendTarget(*out, b.files[index].top);
        return true;
    }

    // ---- formulas -------------------------------------------------------------------------------
    // The <img> of a formula's SVG, its file shared by every formula of the same TeX, style and
    // colour; false when it shows its source instead (a math limit, characters the formula fonts
    // lack, the build's 64 MiB of formulas spent).
    bool FormulaImage(std::string_view tex, bool display, bool bold, uint32_t rgb, std::string& image) {
        if (Stopped()) return false;
        std::string key(tex);
        key += '\0';
        key += display ? 'd' : 't';
        key += bold ? 'b' : 'r';
        AppendColor(key, rgb);
        auto found = formulas.find(key);
        if (found == formulas.end()) {
            Formula entry;
            std::string svg;
            if (formulaBytes < kMaxFormulaBytes && b.media.size() < kMaxMediaFiles) {
                const MathFormula formula = MathFormula::Layout(tex, kMathSize, display, &kSourceOnlyFallback, 0.0, bold, 0.0);
                if (!formula.Empty() && !formula.SourceFallback() && formula.EmitSvg(svg, rgb) &&
                    formulaBytes + svg.size() <= kMaxFormulaBytes) {
                    formulaBytes += svg.size();
                    const double pad = formula.SvgPad(), overhang = formula.SvgOverhang();
                    entry.name = "math/m" + std::to_string(formulaCount++) + ".svg";
                    entry.width = (formula.Width() + 2.0 * overhang) / kBodySize;
                    entry.height = (formula.Ascent() + formula.Descent() + 2.0 * pad) / kBodySize;
                    entry.drop = (formula.Descent() + pad) / kBodySize;
                    entry.overhang = overhang / kBodySize;
                    if (!b.AddMedia({ entry.name, std::move(svg), "image/svg+xml", false })) entry.name.clear();
                }
            }
            found = formulas.emplace(std::move(key), std::move(entry)).first;
        }
        const Formula& formula = found->second;
        if (formula.name.empty()) return false;
        b.visual = true;
        Lit(image, "<img class=\"mi\" src=\"");
        image += formula.name;
        Lit(image, "\" alt=\"");
        AppendXmlText(image, tex, true);
        Lit(image, "\" style=\"width:");
        AppendDecimal3(image, formula.width);
        Lit(image, "em;height:");
        AppendDecimal3(image, formula.height);
        Lit(image, "em;vertical-align:");
        AppendDecimal3(image, -formula.drop);
        Lit(image, "em;margin:0 ");
        AppendDecimal3(image, -formula.overhang);
        Lit(image, "em\"/>");
        return true;
    }
};

Builder::Builder(const PdfOptions& options, const Colors& colors) : impl(new Impl(*this, options, colors)) {}

Builder::~Builder() = default;

size_t Builder::AddFile(SourceFile file) {
    files.push_back(std::move(file));
    impl->Index(files.size() - 1);
    return files.size() - 1;
}

void Builder::Write(size_t file) {
    if (!cancelled && !tooLarge) impl->Write(file);
}

uint32_t Builder::HeadingTarget(const char* text) const {
    const auto found = impl->headingTargets.find(text);
    return found == impl->headingTargets.end() ? kNone : found->second;
}

void Builder::AppendTarget(std::string& out, uint32_t target) const {
    out += kTargetToken;
    for (int shift = 0; shift < 32; shift += 8) out += static_cast<char>((target >> shift) & 0xFF);
}

// The target index of the token at `token` (AppendTarget's four bytes after kTargetToken).
static uint32_t TokenTarget(std::string_view text, size_t token) {
    uint32_t index = 0;
    for (int k = 0; k < 4; k++) index |= static_cast<uint32_t>(static_cast<unsigned char>(text[token + 1 + k])) << (8 * k);
    return index;
}

void Builder::AppendTargetHref(std::string& out, uint32_t index, bool fragment) const {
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
        out += '#';
        out += target.id;
    }
}

void Builder::AppendResolved(std::string& out, std::string_view text) const {
    size_t at = 0;
    for (;;) {
        const size_t token = text.find(kTargetToken, at);
        if (token == std::string_view::npos || token + 5 > text.size()) break;
        out.append(text.data() + at, token - at);
        AppendTargetHref(out, TokenTarget(text, token));
        at = token + 5;
    }
    out.append(text.data() + at, text.size() - at);
}

void Builder::Resolve(std::string& text, std::string_view start, std::string_view end) const {
    // Each token's place and its href, all hrefs in one string.
    std::vector<size_t> tokens, hrefEnds;
    std::string hrefs;
    for (size_t at = text.find(kTargetToken); at != std::string::npos && at + 5 <= text.size();
         at = text.find(kTargetToken, at + 5)) {
        AppendTargetHref(hrefs, TokenTarget(text, at));
        assert(hrefs.size() - (hrefEnds.empty() ? 0 : hrefEnds.back()) >= 5);
        tokens.push_back(at);
        hrefEnds.push_back(hrefs.size());
    }
    // Every href is longer than its token ("c0001.xhtml" at least), so the text only moves right:
    // from its end back, each piece lands at or after where it was, never on text not yet moved.
    const size_t size = text.size();
    const size_t total = start.size() + size - 5 * tokens.size() + hrefs.size() + end.size();
    text.resize(total);
    char* const p = &text[0];
    size_t to = total - end.size();
    std::memcpy(p + to, end.data(), end.size());
    size_t from = size;   // text before here is not moved yet
    for (size_t k = tokens.size(); k-- > 0;) {
        const size_t after = tokens[k] + 5;
        to -= from - after;
        std::memmove(p + to, p + after, from - after);
        const size_t href = k == 0 ? 0 : hrefEnds[k - 1];
        to -= hrefEnds[k] - href;
        std::memcpy(p + to, hrefs.data() + href, hrefEnds[k] - href);
        from = tokens[k];
    }
    assert(to == start.size() + from);
    std::memmove(p + start.size(), p, from);
    std::memcpy(p, start.data(), start.size());
}

#ifdef RAYOMD_VIEWER
size_t Builder::PlaceSource(size_t first, size_t index, std::string_view body, size_t start, size_t entry) const {
    size_t token = body.find(kTargetToken);
    size_t grown = start;   // what Resolve adds before the place looked at
    std::string href;
    const auto place = [&](size_t& at) {
        for (; token < at; token = body.find(kTargetToken, token + 5)) {
            href.clear();
            AppendTargetHref(href, TokenTarget(body, token));
            grown += href.size() - 5;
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
    name = "img/i" + std::to_string(impl->imageCount++) + '.' + extension;
    impl->imageNames.emplace(key, name);
    AddMedia({ name, std::move(bytes), type, stored });
    return true;
}

bool Builder::AddMedia(MediaFile file) {
    if (media.size() >= kMaxMediaFiles) return false;
    writtenBytes += file.data.size();
    media.push_back(std::move(file));
    return true;
}

} // namespace TinyPdf::Internal::Epub
