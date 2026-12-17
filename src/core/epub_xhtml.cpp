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

#if defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__))
#include <emmintrin.h>
#define RAYOMD_EPUB_SSE2 1
#endif

// The chapters of an EPUB: the blocks of the parse as XHTML, their links as target tokens, and
// the media they show (images, diagrams, formulas). Contract: docs/development/native_epub.md.

namespace TinyPdf::Internal::Epub {
namespace {

// tiny_pdf.cpp's titles of GitHub's alerts and Obsidian's callouts by Block::alert (kAlertTitles).
constexpr char kAlertTitles[][10] = { "", "Note", "Tip", "Important", "Warning", "Caution", "Tip", "Quote" };

// tiny_pdf.cpp's CalloutHasBody: an Obsidian callout (its title in Block::text) has content
// beyond its title.
bool CalloutHasBody(const Block& block) {
    return !block.children.empty() &&
        (block.children.size() > 1 || block.children[0].type != BlockType::Paragraph || !block.children[0].text.empty());
}

// An em of the EPUB's text stands for the PDF's body size; formulas are laid out at the PDF's
// formula size (tiny_pdf.cpp's kMathSizeFactor), so they keep its proportion to the text.
constexpr double kBodySize = 11.5;
constexpr double kMathSize = kBodySize * 1.08;
constexpr size_t kMaxChapters = 10000;
constexpr size_t kMaxAllImageBytes = size_t(256) << 20;
constexpr size_t kMaxFormulaBytes = size_t(64) << 20;
constexpr size_t kMaxDiagramBytes = size_t(64) << 20;
constexpr size_t kReserveFromBytes = size_t(256) << 10;   // Write: a chapter's room taken once

// The length of the UTF-8 character at `p` and its code point, 0 for a byte that starts none.
size_t Utf8At(const unsigned char* p, size_t left, uint32_t& codePoint) {
    const unsigned char lead = p[0];
    size_t length;
    uint32_t least;
    if (lead >= 0xC2 && lead <= 0xDF) {
        length = 2;
        codePoint = lead & 0x1Fu;
        least = 0x80;
    } else if (lead >= 0xE0 && lead <= 0xEF) {
        length = 3;
        codePoint = lead & 0x0Fu;
        least = 0x800;
    } else if (lead >= 0xF0 && lead <= 0xF4) {
        length = 4;
        codePoint = lead & 0x07u;
        least = 0x10000;
    } else {
        return 0;
    }
    if (left < length) return 0;
    for (size_t k = 1; k < length; k++) {
        if ((p[k] & 0xC0) != 0x80) return 0;
        codePoint = (codePoint << 6) | (p[k] & 0x3Fu);
    }
    if (codePoint < least || codePoint > 0x10FFFF || (codePoint >= 0xD800 && codePoint <= 0xDFFF)) return 0;
    return length;
}

void AppendUnsigned(std::string& out, uint64_t value) {
    char buffer[24];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, static_cast<size_t>(result.ptr - buffer));
}

void AppendInt(std::string& out, long long value) {
    char buffer[24];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, static_cast<size_t>(result.ptr - buffer));
}

// Whether a URL names its scheme ("https:", "mailto:"): one that does not is relative, and in an
// EPUB would name a file of the publication.
bool HasScheme(std::string_view url) {
    if (url.empty() || !((url[0] | 0x20) >= 'a' && (url[0] | 0x20) <= 'z')) return false;
    for (size_t at = 1; at < url.size(); at++) {
        const char c = url[at];
        if (c == ':') return true;
        const char lower = static_cast<char>(c | 0x20);
        if (!((lower >= 'a' && lower <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.')) return false;
    }
    return false;
}

bool IsHexDigit(char c) {
    return (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'f');
}

// Where a URL's authority ("https://host:port") ends: at its path, query or fragment; 0 for a URL
// without one ("mailto:", "urn:").
size_t AuthorityEnd(std::string_view url) {
    const size_t colon = url.find(':');
    if (colon == std::string_view::npos || url.compare(colon + 1, 2, "//") != 0) return 0;
    const size_t end = url.find_first_of("/?#", colon + 3);
    return end == std::string_view::npos ? url.size() : end;
}

// Whether a URL's authority is one URL parsers take: a host without the bytes a host may not hold
// (an IPv6 address in brackets), a port of digits. EPUB checkers refuse others
// ("http://localhost:PORT/" is no URL), so such a target stays text.
bool UsableAuthority(std::string_view url) {
    const size_t end = AuthorityEnd(url);
    if (end == 0) return true;
    const size_t start = url.find(':') + 3;
    std::string_view authority = url.substr(start, end - start);
    const size_t user = authority.rfind('@');
    if (user != std::string_view::npos) authority.remove_prefix(user + 1);
    std::string_view port;
    if (!authority.empty() && authority[0] == '[') {
        const size_t close = authority.find(']');
        if (close == std::string_view::npos) return false;
        for (const char c : authority.substr(1, close - 1))
            if (!IsHexDigit(c) && c != ':' && c != '.') return false;
        const std::string_view rest = authority.substr(close + 1);
        if (!rest.empty()) {
            if (rest[0] != ':') return false;
            port = rest.substr(1);
        }
    } else {
        const size_t colon = authority.rfind(':');
        if (colon != std::string_view::npos) port = authority.substr(colon + 1);
        for (const char c : authority.substr(0, colon)) {
            const unsigned char u = static_cast<unsigned char>(c);
            if (u <= 0x20 || u == 0x7F || std::strchr("<>[]\\^|\"`{}", c) != nullptr) return false;
        }
    }
    for (const char c : port)
        if (c < '0' || c > '9') return false;
    return true;
}

// An external URL as an attribute value: what a URL may not hold percent-encoded (white space,
// controls, bytes from 0x80, "<>\^`{|}", brackets after the authority, a '%' that starts no
// escape, a second '#').
void AppendExternalUrl(std::string& out, std::string_view url) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    const size_t authorityEnd = AuthorityEnd(url);
    bool fragment = false;
    for (size_t at = 0; at < url.size(); at++) {
        const unsigned char c = static_cast<unsigned char>(url[at]);
        bool encode = c <= 0x20 || c >= 0x7F || c == '"' || c == '<' || c == '>' || c == '\\' || c == '^' ||
            c == '`' || c == '{' || c == '|' || c == '}' || ((c == '[' || c == ']') && at >= authorityEnd);
        if (c == '%' && !(at + 2 < url.size() && IsHexDigit(url[at + 1]) && IsHexDigit(url[at + 2]))) encode = true;
        if (c == '#') {
            encode = fragment;
            fragment = true;
        }
        if (encode) {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        } else if (c == '&') {
            out += "&amp;";
        } else {
            out += static_cast<char>(c);
        }
    }
}

// The note number of a heading or cell formula that is kNoteMark and digits, 0 for none.
size_t NoteMarkNumber(std::string_view segment) {
    if (segment.size() < 2 || segment.size() > 10 || segment[0] != kNoteMark) return 0;
    size_t number = 0;
    for (size_t at = 1; at < segment.size(); at++) {
        if (segment[at] < '0' || segment[at] > '9') return 0;
        number = number * 10 + static_cast<size_t>(segment[at] - '0');
    }
    return number;
}

// A heading's text as its slug is made of: without footnote marks and formula delimiters.
std::string SlugText(const Block& block) {
    if (!block.hasMath) return block.text;
    std::string visible;
    visible.reserve(block.text.size());
    ForEachMathTextSegment(block.text, [&](std::string_view segment, bool isMath) {
        if (!isMath || segment[0] != kNoteMark) visible.append(segment.data(), segment.size());
    });
    return visible;
}

template <typename Fn>
void Walk(const std::vector<Block>& blocks, const Fn& fn) {
    for (const Block& block : blocks) {
        fn(block);
        Walk(block.children, fn);
    }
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
    bool Cancelled() const override { return cancel != nullptr && cancel->load(std::memory_order_relaxed); }

private:
    const std::atomic<bool>* cancel;
    std::string latin;
};

uint32_t HexValue(const char* digits, size_t count) {
    uint32_t value = 0;
    for (size_t k = 0; k < count; k++) {
        const char c = digits[k];
        value = value * 16 + static_cast<uint32_t>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
    }
    return value;
}

// --black-text: the "#rrggbb" and "#rgb" colours in a diagram's attribute values as greys.
std::string GreySvgColors(const std::string& svg) {
    std::string out;
    out.reserve(svg.size());
    bool inTag = false;
    char quote = 0;
    for (size_t at = 0; at < svg.size(); at++) {
        const char c = svg[at];
        if (quote != 0 && c == '#') {
            size_t digits = 0;
            while (at + 1 + digits < svg.size() && digits < 7 && IsHexDigit(svg[at + 1 + digits])) digits++;
            if (digits == 6 || digits == 3) {
                uint32_t rgb = HexValue(svg.data() + at + 1, digits);
                if (digits == 3) {
                    rgb = ((rgb >> 8) & 15) * 0x110000 + ((rgb >> 4) & 15) * 0x1100 + (rgb & 15) * 0x11;
                }
                AppendColor(out, Grey(rgb));
                at += digits;
                continue;
            }
        }
        out += c;
        if (!inTag) {
            if (c == '<') inTag = true;
        } else if (quote != 0) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            inTag = false;
        }
    }
    return out;
}

#if RAYOMD_EPUB_SSE2
// How many bytes from `p` AppendXmlText may copy as they are, 16 a step: printable ASCII but
// & < > (and " in an attribute). It stops at the step holding another byte, at that byte, or
// before the last bytes that make no full step.
size_t PlainAsciiRun(const unsigned char* p, size_t size, bool attribute) {
    const __m128i space = _mm_set1_epi8(0x20);
    const __m128i del = _mm_set1_epi8(0x7F);
    const __m128i amp = _mm_set1_epi8('&');
    const __m128i lt = _mm_set1_epi8('<');
    const __m128i gt = _mm_set1_epi8('>');
    const __m128i quote = _mm_set1_epi8(attribute ? '"' : '&');
    size_t at = 0;
    for (; at + 16 <= size; at += 16) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + at));
        // Signed: bytes from 0x80 are below the space too.
        const __m128i other = _mm_or_si128(_mm_cmplt_epi8(v, space), _mm_cmpeq_epi8(v, del));
        const __m128i markup = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, amp), _mm_cmpeq_epi8(v, quote)),
                                            _mm_or_si128(_mm_cmpeq_epi8(v, lt), _mm_cmpeq_epi8(v, gt)));
        const unsigned mask = static_cast<unsigned>(_mm_movemask_epi8(_mm_or_si128(other, markup)));
        if (mask != 0) return at + static_cast<size_t>(__builtin_ctz(mask));
    }
    return at;
}
#endif

} // namespace

void AppendXmlText(std::string& out, std::string_view text, bool attribute) {
    const auto* p = reinterpret_cast<const unsigned char*>(text.data());
    const size_t size = text.size();
    size_t copied = 0;
    size_t at = 0;
    while (at < size) {
#if RAYOMD_EPUB_SSE2
        if (size - at >= 16) {
            at += PlainAsciiRun(p + at, size - at, attribute);
            if (at == size) break;
        }
#endif
        const unsigned char c = p[at];
        if (c >= 0x20 && c < 0x7F) {
            if (c == '&' || c == '<' || c == '>' || (attribute && c == '"')) {
                static constexpr char kEntities[][7] = { "&amp;", "&lt;", "&gt;", "&quot;" };
                static constexpr uint8_t kEntityBytes[] = { 5, 4, 4, 6 };
                const int entity = c == '&' ? 0 : c == '<' ? 1 : c == '>' ? 2 : 3;
                out.append(text.data() + copied, at - copied);
                out.append(kEntities[entity], kEntityBytes[entity]);
                copied = ++at;
            } else {
                at++;
            }
            continue;
        }
        if (c == '\t' || c == '\n' || c == '\r') {
            at++;
            continue;
        }
        if (c < 0x80) {   // other controls, DEL
            out.append(text.data() + copied, at - copied);
            copied = ++at;
            continue;
        }
        uint32_t codePoint = 0;
        const size_t length = Utf8At(p + at, size - at, codePoint);
        if (length != 0 && codePoint > 0x9F && codePoint != 0xFFFE && codePoint != 0xFFFF) {
            at += length;
            continue;
        }
        out.append(text.data() + copied, at - copied);
        if (length == 0) {
            out += "\xEF\xBF\xBD";
            at++;
        } else {
            at += length;   // a C1 control or a noncharacter XML forbids
        }
        copied = at;
    }
    out.append(text.data() + copied, size - copied);
}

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

void AppendChapterName(std::string& out, size_t index) {
    char digits[24];
    const auto result = std::to_chars(digits, digits + sizeof(digits), static_cast<uint64_t>(index + 1));
    const size_t length = static_cast<size_t>(result.ptr - digits);
    out += 'c';
    for (size_t pad = length; pad < 4; pad++) out += '0';
    out.append(digits, length);
    out += ".xhtml";
}

const char* ImageType(std::string_view bytes, const char*& extension, bool& stored) {
    stored = true;
    const char* data = bytes.data();
    if (bytes.size() >= 8 && std::memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0) {
        extension = "png";
        return "image/png";
    }
    if (bytes.size() >= 3 && std::memcmp(data, "\xFF\xD8\xFF", 3) == 0) {
        extension = "jpg";
        return "image/jpeg";
    }
    if (bytes.size() >= 6 && (std::memcmp(data, "GIF87a", 6) == 0 || std::memcmp(data, "GIF89a", 6) == 0)) {
        extension = "gif";
        return "image/gif";
    }
    if (bytes.size() >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0) {
        extension = "webp";
        return "image/webp";
    }
    bool svg = false;
    if (XmlWellFormed(bytes, &svg) && svg) {
        extension = "svg";
        stored = false;
        return "image/svg+xml";
    }
    return nullptr;
}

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

    // Media: images by what they were read as (the resolved path or URL), and by source as a
    // document names them (a failed one by an empty name); formulas by TeX, style and colour.
    std::unordered_map<std::string, std::string> imageNames;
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
    // passed kMaxOutputBytes, long before the ZIP would refuse them.
    bool Stopped() {
        if (!b.cancelled && options.cancel != nullptr && options.cancel->load(std::memory_order_relaxed)) b.cancelled = true;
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
        *out += " id=\"";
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
            std::string anchor = HeadingSlug(SlugText(block));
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
        Walk(*f.blocks, heading);
        if (noteBlocks != nullptr) Walk(*noteBlocks, heading);
        Walk(*f.blocks, anchor);
        if (noteBlocks != nullptr) Walk(*noteBlocks, anchor);
        f.noteBase = notes;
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
        *out += "<section class=\"footnotes\" role=\"doc-endnotes\">\n";
        for (size_t at = 0; at < queue.size() && !Stopped(); at++) {
            const size_t number = queue[at];
            const Block& note = f.notes->notes[number - 1];
            *out += "<aside epub:type=\"footnote\" role=\"doc-footnote\"";
            Place(f.noteTargets[number - 1]);
            *out += ">\n";
            WriteParagraph(note.text, 0);
            WriteBlocks(note.children);
            *out += "</aside>\n";
        }
        *out += "</section>\n";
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
        if (!f.path.empty()) policy.SetChapter(f.path);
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
        if (blocks.empty()) *out += "<p>Empty document</p>\n";
        // A page break begins a chapter where something follows it, after something.
        bool content = false;
        bool pendingBreak = false;
        for (size_t at = 0; at < blocks.size();) {
            if (Stopped()) return;
            if (blocks[at].type == BlockType::PageBreak) {
                pendingBreak = content;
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

    // ---- blocks ---------------------------------------------------------------------------------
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
        case BlockType::Rule: *out += "<hr/>\n"; break;
        case BlockType::PageBreak: break;
        case BlockType::Image: WriteImage(block); break;
        case BlockType::Contents: WriteContents(); break;
        case BlockType::Anchor: {
            const auto found = anchorTargets.find(&block);
            if (found == anchorTargets.end()) break;
            *out += "<span";
            Place(found->second);
            *out += "></span>\n";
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
        *out += "<h";
        *out += level;
        const auto target = headingTargets.find(block.text.data());
        if (target != headingTargets.end()) Place(target->second);
        *out += AlignClass(block.align);
        *out += '>';
        const auto number = b.numbers.find(block.text.data());
        if (number != b.numbers.end()) {
            *out += "<span class=\"num\">";
            AppendXmlText(*out, number->second);
            *out += "</span> ";
        }
        if (block.hasMath) WriteMathText(block.text, colors.heading, true);
        else AppendXmlText(*out, block.text);
        *out += "</h";
        *out += level;
        *out += ">\n";
    }

    void WriteParagraph(std::string_view text, uint8_t align) {
        *out += "<p";
        *out += AlignClass(align);
        *out += '>';
        WriteInlineText(text);
        *out += "</p>\n";
    }

    void WriteQuote(const Block& block) {
        if (block.alert == 0) {
            *out += "<blockquote>\n";
            if (block.children.empty()) {
                if (!block.text.empty()) WriteParagraph(block.text, 0);
            } else {
                WriteBlocks(block.children);
            }
            *out += "</blockquote>\n";
            return;
        }
        const unsigned alert = std::min<unsigned>(block.alert, 7);
        *out += "<div class=\"alert a";
        *out += static_cast<char>('0' + alert);
        *out += "\" role=\"note\"><p class=\"alert-title\">";
        if (block.text.empty()) *out += kAlertTitles[alert];
        else WriteRuns(block.text);   // a callout's title: its emphasis, links and note references
        *out += "</p>\n";
        if (block.text.empty() || CalloutHasBody(block)) WriteBlocks(block.children);
        *out += "</div>\n";
    }

    // Consecutive items of one kind as one list; nested lists are an item's children.
    size_t WriteList(const std::vector<Block>& blocks, size_t begin) {
        const Block& first = blocks[begin];
        const bool task = first.task != 0;
        const bool ordered = first.type == BlockType::Numbered && !task;
        size_t end = begin + 1;
        while (end < blocks.size() && blocks[end].type == first.type && (blocks[end].task != 0) == task) end++;
        if (task) {
            *out += "<ul class=\"task\">\n";
        } else if (!ordered) {
            *out += "<ul>\n";
        } else {
            *out += "<ol";
            if (first.number != 1) {
                *out += " start=\"";
                AppendInt(*out, first.number);
                *out += '"';
            }
            *out += ">\n";
        }
        long long expected = first.number;
        for (size_t at = begin; at < end && !Stopped(); at++) {
            const Block& item = blocks[at];
            *out += "<li";
            if (ordered && item.number != expected) {
                *out += " value=\"";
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
            *out += "</li>\n";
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
        *out += "<pre class=\"code\"><code>";
        const uint8_t language = block.codeLanguage;
        if (language != 0 && language != kMermaidCode && options.highlightCode && !text.empty()) {
            WriteHighlighted(text, language);
        } else {
            AppendXmlText(*out, text);
        }
        *out += "</code></pre>\n";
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
    // block is code.
    bool WriteDiagram(std::string_view source) {
        if (Stopped()) return false;
        auto found = diagramNames.find(std::string(source));
        if (found == diagramNames.end()) {
            std::string name, svg;
            DiagramHost host(options.cancel);
            if (Mermaid::ToSvg(source, host, Mermaid::PaletteFor(options.theme, options.blackText), svg) &&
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
        *out += "<figure class=\"diagram\"><img src=\"";
        *out += found->second;
        *out += "\" alt=\"";
        AppendXmlText(*out, source, true);
        *out += "\"/></figure>\n";
        b.visual = true;
        return true;
    }

    void WriteMathBlock(const Block& block) {
        std::string image;
        if (FormulaImage(block.text, true, false, colors.text, image)) {
            *out += "<p class=\"math\">";
            *out += image;
            *out += "</p>\n";
            return;
        }
        *out += "<pre class=\"math-source\"><code>";
        AppendXmlText(*out, block.text);
        *out += "</code></pre>\n";
    }

    void WriteTable(const Block& block) {
        if (block.rows.empty()) return;
        *out += "<table>\n<thead><tr>";
        WriteRow(block, 0, true);
        *out += "</tr></thead>\n";
        if (block.rows.size() > 1) {
            *out += "<tbody>\n";
            for (size_t row = 1; row < block.rows.size() && !Stopped(); row++) {
                *out += "<tr>";
                WriteRow(block, row, false);
                *out += "</tr>\n";
            }
            *out += "</tbody>\n";
        }
        *out += "</table>\n";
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
        *out += "<section class=\"toc\" role=\"doc-toc\"><h2>Contents</h2>\n";
        b.AppendContentsList(*out, *b.contents, false);
        *out += "</section>\n";
    }

    // ---- images ---------------------------------------------------------------------------------
    struct Shown {
        const ImageSource* source = nullptr;
        const std::string* alt = nullptr;
        std::string name;
    };

    // Reads the image of `source` and adds its file, once a source; false when it cannot be shown.
    bool ShowImage(const ImageSource& source, const std::string& alt, std::vector<Shown>& shown) {
        if (Stopped()) return false;
        const uint32_t base = EmbedImageBase(source);
        // A path resolves from its file's folder: in a book the same `src` in another folder is
        // another image.
        std::string sourceKey = std::to_string(base);
        sourceKey += '\0';
        if (!IsHttpUrl(source.src)) sourceKey += RayoMd::File::ParentOf(b.files[file].path);
        sourceKey += '\0';
        sourceKey += source.src;
        const auto known = sourceNames.find(sourceKey);
        if (known != sourceNames.end()) {
            if (known->second.empty()) return false;
            shown.push_back({ &source, &alt, known->second });
            return true;
        }
        std::string key;
        std::vector<uint8_t> bytes;
        std::string name;
        const bool read = ReadImageSource(policy, options, urlBudget, source.src, base, key, bytes);
        if (Stopped()) return false;
        if (read) {
            std::string data(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            std::vector<uint8_t>().swap(bytes);
            if (!b.AddImage(key, std::move(data), name)) name.clear();
        }
        sourceNames.emplace(std::move(sourceKey), name);
        if (name.empty()) return false;
        shown.push_back({ &source, &alt, std::move(name) });
        return true;
    }

    void WriteImage(const Block& block) {
        const ImageSource& image = *block.image;
        std::vector<Shown> shown;
        bool all = ShowImage(image, block.text, shown);
        if (!all) b.failedImages++;
        for (const ImageSource& item : image.row) {
            if (Stopped()) return;
            if (!ShowImage(item, item.alt, shown)) {
                b.failedImages++;
                all = false;
            }
        }
        if (!all) {
            WriteImageFallback(block);
            return;
        }
        b.visual = true;
        *out += "<div class=\"img";
        *out += block.align == 1 ? " l" : block.align == 3 ? " r" : "";
        *out += "\">";
        for (const Shown& item : shown) {
            const bool linked = !item.source->link.empty() && OpenLink(item.source->link);
            *out += "<img src=\"";
            *out += item.name;
            *out += "\" alt=\"";
            AppendXmlText(*out, *item.alt, true);
            *out += '"';
            AppendSizeStyle(*item.source);
            *out += "/>";
            if (linked) *out += "</a>";
        }
        *out += "</div>\n";
    }

    // An <img>'s width and height attributes as the PDF reads them (points, pixels times 0.75), in
    // CSS pixels; a width in percent of the text's.
    void AppendSizeStyle(const ImageSource& source) {
        if (source.widthHint <= 0.0f && source.heightHint <= 0.0f) return;
        *out += " style=\"";
        if (source.widthHint > 0.0f) {
            *out += "width:";
            if (source.widthPercent) {
                AppendDecimal3(*out, std::min(100.0, static_cast<double>(source.widthHint) * 100.0));
                *out += '%';
            } else {
                AppendDecimal3(*out, static_cast<double>(source.widthHint) / 0.75);
                *out += "px";
            }
            *out += ';';
        }
        if (source.heightHint > 0.0f && !source.widthPercent) {
            *out += "height:";
            AppendDecimal3(*out, static_cast<double>(source.heightHint) / 0.75);
            *out += "px;";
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
        *out += "<p";
        *out += AlignClass(block.align);
        *out += '>';
        const auto item = [&](const ImageSource& source, const std::string& alt, bool first) {
            if (!first) *out += " \xC2\xB7 ";
            const std::string& shown = !alt.empty() ? alt : !source.src.empty() ? source.src : std::string();
            const bool linked = !source.link.empty() && OpenLink(source.link);
            AppendXmlText(*out, shown.empty() ? std::string_view("image") : std::string_view(shown));
            if (linked) *out += "</a>";
        };
        item(image, block.text, true);
        for (const ImageSource& source : image.row) item(source, source.alt, false);
        *out += "</p>\n";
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
            *out += "<br/>";
            start = end + 1;
        }
    }

    void WriteRuns(std::string_view text) {
        if (text.empty()) return;
        ParseInlineRuns(text, runs);
        std::string_view open;
        bool linked = false;
        for (const InlineRun& run : runs.runs) {
            if (Stopped()) break;   // a line of formulas grows thirty times its source
            const std::string_view url = runs.Url(run);
            const bool note = run.math == InlineMath::Note;
            if (linked && (note || url != open)) {
                *out += "</a>";
                linked = false;
            }
            if (!linked && !note && !url.empty()) {
                linked = OpenLink(url);
                open = url;
            }
            WriteRun(run);
        }
        if (linked) *out += "</a>";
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
            *out += "[^";
            AppendXmlText(*out, text);
            *out += ']';
            return;
        }
        case InlineMath::Inline:
        case InlineMath::Display: {
            const bool display = run.math == InlineMath::Display;
            if (display) *out += "<span class=\"md\">";
            if (FormulaImage(text, display, false, colors.text, image)) {
                *out += image;
            } else {
                *out += "<code>";
                AppendXmlText(*out, display ? "$$" : "$");
                AppendXmlText(*out, text);
                AppendXmlText(*out, display ? "$$" : "$");
                *out += "</code>";
            }
            if (display) *out += "</span>";
            return;
        }
        default:
            break;
        }
        if (run.lineBreak) {
            *out += "<br/>";
            return;
        }
        if (text.empty()) return;
        const bool script = IsScript(run.math);
        if (run.bold) *out += "<strong>";
        if (run.italic) *out += "<em>";
        if (run.strike) *out += "<del>";
        if (run.decor & kDecorUnderline) *out += "<u>";
        if (run.decor & kDecorMark) *out += "<mark>";
        if (script) *out += run.math == InlineMath::Sup ? "<sup>" : "<sub>";
        if (run.code) *out += "<code>";
        AppendXmlText(*out, text);
        if (run.code) *out += "</code>";
        if (script) *out += run.math == InlineMath::Sup ? "</sup>" : "</sub>";
        if (run.decor & kDecorMark) *out += "</mark>";
        if (run.decor & kDecorUnderline) *out += "</u>";
        if (run.strike) *out += "</del>";
        if (run.italic) *out += "</em>";
        if (run.bold) *out += "</strong>";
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
                *out += "<code>$";
                AppendXmlText(*out, segment);
                *out += "$</code>";
            }
        });
    }

    void WriteNoteReference(size_t number) {
        const SourceFile& f = b.files[file];
        if (number == 0 || number > f.noteTargets.size()) return;
        *out += "<sup><a epub:type=\"noteref\" role=\"doc-noteref\" class=\"fn\" href=\"";
        b.AppendTarget(*out, f.noteTargets[number - 1]);
        *out += '"';
        if (!referenced[number - 1]) {
            referenced[number - 1] = true;
            Place(f.referenceTargets[number - 1]);
        }
        *out += '>';
        AppendUnsigned(*out, number);
        *out += "</a></sup>";
        Enqueue(number);
    }

    // ---- links ----------------------------------------------------------------------------------
    // Writes "<a href=...>" and returns true, or nothing when `url` leads nowhere an EPUB has.
    bool OpenLink(std::string_view url) {
        const size_t mark = out->size();
        *out += "<a href=\"";
        if (!AppendHref(url)) {
            out->resize(mark);
            return false;
        }
        *out += "\">";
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
        const uint32_t target = FragmentTarget(index, written);
        if (target != kNone) {
            b.AppendTarget(*out, target);
            return true;
        }
        if (!fileTop) return false;
        b.AppendTarget(*out, b.files[index].top);
        return true;
    }

    uint32_t FragmentTarget(size_t index, std::string_view written) const {
        const SourceFile& f = b.files[index];
        const std::string fragment = PercentDecoded(written);
        if (!f.noteTargets.empty() && !fragment.empty() && fragment[0] == '^') {
            const bool back = fragment.size() > 1 && fragment[1] == 'r';
            const std::string_view digits = std::string_view(fragment).substr(back ? 2 : 1);
            size_t number = 0;
            for (const char c : digits) {
                if (c < '0' || c > '9' || number > 1000000) return kNone;
                number = number * 10 + static_cast<size_t>(c - '0');
            }
            if (digits.empty() || number == 0 || number > f.noteTargets.size()) return kNone;
            return back ? f.referenceTargets[number - 1] : f.noteTargets[number - 1];
        }
        if (b.contents != nullptr && !fragment.empty() && fragment[0] == '\x01') {
            size_t entry = 0;
            for (size_t at = 1; at < fragment.size() && fragment[at] >= '0' && fragment[at] <= '9' && entry < 100000000; at++) {
                entry = entry * 10 + static_cast<size_t>(fragment[at] - '0');
            }
            return entry < b.contents->size() ? b.HeadingTarget((*b.contents)[entry].heading) : kNone;
        }
        auto found = f.anchors.find(fragment);
        if (found == f.anchors.end()) found = f.anchors.find(HeadingSlug(fragment));
        if (found != f.anchors.end()) return found->second;
        const bool top = fragment.empty() || (fragment.size() == 3 && (fragment[0] | 0x20) == 't' &&
            (fragment[1] | 0x20) == 'o' && (fragment[2] | 0x20) == 'p');
        return top ? f.top : kNone;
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
        image += "<img class=\"mi\" src=\"";
        image += formula.name;
        image += "\" alt=\"";
        AppendXmlText(image, tex, true);
        image += "\" style=\"width:";
        AppendDecimal3(image, formula.width);
        image += "em;height:";
        AppendDecimal3(image, formula.height);
        image += "em;vertical-align:";
        AppendDecimal3(image, -formula.drop);
        image += "em;margin:0 ";
        AppendDecimal3(image, -formula.overhang);
        image += "em\"/>";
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

void Builder::AppendTargetHref(std::string& out, uint32_t index, bool fragment) const {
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
        uint32_t index = 0;
        for (int k = 0; k < 4; k++) index |= static_cast<uint32_t>(static_cast<unsigned char>(text[token + 1 + k])) << (8 * k);
        AppendTargetHref(out, index);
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
        uint32_t index = 0;
        for (int k = 0; k < 4; k++) index |= static_cast<uint32_t>(static_cast<unsigned char>(text[at + 1 + k])) << (8 * k);
        AppendTargetHref(hrefs, index);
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
    out += "<ol>\n";
    int depth = 1;
    for (size_t index = 0; index < items.size(); index++) {
        const NavItem& item = items[index];
        if (item.level > depth) {
            out += "\n<ol>\n";
            depth = item.level;
        } else {
            if (index != 0) out += "</li>\n";
            for (; depth > item.level; depth--) out += "</ol></li>\n";
        }
        out += "<li>";
        if (item.target != kNone) {
            out += "<a href=\"";
            AppendTarget(out, item.target);
            out += "\">";
        } else {
            out += "<span>";
        }
        const size_t before = out.size();
        AppendXmlText(out, *item.text);
        if (out.size() == before) out += "Untitled";
        out += item.target != kNone ? "</a>" : "</span>";
    }
    if (!items.empty()) out += "</li>\n";
    for (; depth > 1; depth--) out += "</ol></li>\n";
    out += "</ol>\n";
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
