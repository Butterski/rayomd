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

#if defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__))
#include <emmintrin.h>
#define RAYOMD_EPUB_SSE2 1
#endif

// The chapters of an EPUB: the blocks of the parse as XHTML, their links as target tokens, and
// the media they show (images, diagrams, formulas). Contract: docs/development/native_epub.md.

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

// Whether a URL's scheme is one the URL standard calls special, whose URLs need a host ("file:"
// aside, which no link keeps).
bool SpecialScheme(std::string_view url) {
    const std::string_view scheme = url.substr(0, url.find(':'));
    for (const std::string_view special : { "http", "https", "ftp", "ws", "wss" }) {
        if (scheme.size() != special.size()) continue;
        size_t at = 0;
        while (at < scheme.size() && (scheme[at] | 0x20) == special[at]) at++;
        if (at == scheme.size()) return true;
    }
    return false;
}

// Whether a URL's authority is one URL parsers take: a host without the bytes a host may not hold
// (an IPv6 address in brackets), a port of digits, a host for a special scheme. EPUB checkers
// refuse others ("http://localhost:PORT/" is no URL), so such a target stays text.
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
        if (close == std::string_view::npos || close == 1) return false;
        for (const char c : authority.substr(1, close - 1))
            if (!IsHexDigit(c) && c != ':' && c != '.') return false;
        const std::string_view rest = authority.substr(close + 1);
        if (!rest.empty()) {
            if (rest[0] != ':') return false;
            port = rest.substr(1);
        }
    } else {
        const size_t colon = authority.find(':');
        if (colon != std::string_view::npos) port = authority.substr(colon + 1);
        const std::string_view host = authority.substr(0, colon);
        if (host.empty() && SpecialScheme(url)) return false;
        for (const char c : host) {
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
            Lit(out, "&amp;");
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
    bool Cancelled() const override { return CancelSet(cancel); }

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
        size_t length = 0;
        if (!RayoMd::Text::DecodeUtf8(text, at, codePoint, length)) length = 0;
        if (length != 0 && codePoint > 0x9F && codePoint != 0xFFFE && codePoint != 0xFFFF) {
            at += length;
            continue;
        }
        out.append(text.data() + copied, at - copied);
        if (length == 0) {
            Lit(out, "\xEF\xBF\xBD");
            at++;
        } else {
            at += length;   // a C1 control or a noncharacter XML forbids
        }
        copied = at;
    }
    out.append(text.data() + copied, size - copied);
}

void AppendUnsigned(std::string& out, uint64_t value, int width) {
    char buffer[24];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    const int length = static_cast<int>(result.ptr - buffer);
    for (int pad = length; pad < width; pad++) out += '0';
    out.append(buffer, static_cast<size_t>(length));
}

void AppendChapterName(std::string& out, size_t index) {
    out += 'c';
    AppendUnsigned(out, static_cast<uint64_t>(index + 1), 4);
    Lit(out, ".xhtml");
}

std::string HeadingText(const Block& block) {
    if (!block.hasMath) return block.text;
    std::string visible;
    visible.reserve(block.text.size());
    ForEachMathTextSegment(block.text, [&](std::string_view segment, bool isMath) {
        if (!isMath || segment[0] != kNoteMark) visible.append(segment.data(), segment.size());
    });
    return visible;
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

// The media type and extension of image bytes by their magic bytes (SVG: well-formed XML with an
// <svg> root), or null for none an EPUB can show. `stored`: compressed already.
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
        Walk(*f.blocks, heading);
        if (noteBlocks != nullptr) Walk(*noteBlocks, heading);
        Walk(*f.blocks, anchor);
        if (noteBlocks != nullptr) Walk(*noteBlocks, anchor);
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
                std::vector<uint8_t> bytes;
                const bool read = ReadResolvedImage(resolved, options, urlBudget, source.src, bytes);
                if (Stopped()) return std::string();   // a cancelled read is no failure to keep
                if (read) {
                    std::string data(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                    std::vector<uint8_t>().swap(bytes);
                    if (!b.AddImage(resolved.key, std::move(data), name)) name.clear();
                }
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
                AppendXmlText(*out, FallbackText(*item.source, *item.alt));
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

    // What stands for an image that cannot be shown: its alt text, else its source, else "image".
    static std::string_view FallbackText(const ImageSource& source, const std::string& alt) {
        if (!alt.empty()) return alt;
        if (!source.src.empty()) return source.src;
        return "image";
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
            AppendXmlText(*out, FallbackText(source, alt));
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
