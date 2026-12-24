// SPDX-License-Identifier: Apache-2.0

#include "markdown_parser.h"
#include "crossref.h"
#include "dialect.h"
#include "embeds.h"
#include "footnotes.h"
#include "highlight.h"
#include "html.h"
#include "inline_markdown.h"
#include "../common/text_utils.h"
#include "../common/compiler.h"
#include "../common/string_growth.h"
#include "../common/thread_object.h"
#ifdef RAYOMD_BUILD_SESSION
#include "session_parse.h"
#endif

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_IX86)
#include <emmintrin.h>
#define FAST_MD_SSE2 1
#endif

namespace TinyPdf::Internal {
static bool IsSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// The trims are always inlined: every line the parser classifies is trimmed, and left to GCC
// these calls moved out of line whenever unrelated code in this file changed (+0.4 to 0.9 %
// instructions on small documents).
static RAYOMD_HOT_INLINE std::string_view LTrimView(std::string_view s) {
    size_t i = 0;
    while (i < s.size() && IsSpace(s[i])) i++;
    return s.substr(i);
}

static RAYOMD_HOT_INLINE std::string_view RTrimView(std::string_view s) {
    while (!s.empty() && IsSpace(s.back())) s.remove_suffix(1);
    return s;
}

static RAYOMD_HOT_INLINE std::string_view TrimView(std::string_view s) {
    return RTrimView(LTrimView(s));
}

static bool StartsWith(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

static std::string ToString(std::string_view s) {
    return std::string(s.data(), s.size());
}

static std::string Trim(std::string s) {
    std::string_view v = TrimView(s);
    return ToString(v);
}

// The lines of `text` into `lines`, which it empties first. Line feeds are found 64 bytes a step
// (16 a step for the rest), each by a bit scan of the step's mask.
static void SplitLineViews(const std::string& text, std::vector<std::string_view>& lines) {
    lines.clear();
    const size_t start = StartsWith(std::string_view(text), std::string_view("\xEF\xBB\xBF", 3)) ? 3 : 0;
    lines.reserve(std::max<size_t>(8, text.size() / 48));

    const char* const base = text.data();
    const size_t size = text.size();
    size_t lineStart = start;
    const auto addLine = [&](size_t pos) RAYOMD_HOT_LAMBDA {
        size_t lineEnd = pos;
        if (lineEnd > lineStart && base[lineEnd - 1] == '\r') lineEnd--;
        lines.emplace_back(base + lineStart, lineEnd - lineStart);
        lineStart = pos + 1;
    };
    size_t at = start;

#ifdef FAST_MD_SSE2
    const __m128i nl = _mm_set1_epi8('\n');
    const auto feeds = [&](size_t from) RAYOMD_HOT_LAMBDA {
        return static_cast<uint32_t>(_mm_movemask_epi8(
            _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(base + from)), nl)));
    };
    for (; at + 64 <= size; at += 64) {
        uint64_t mask = feeds(at) | static_cast<uint64_t>(feeds(at + 16)) << 16 |
            static_cast<uint64_t>(feeds(at + 32)) << 32 | static_cast<uint64_t>(feeds(at + 48)) << 48;
        for (; mask != 0; mask &= mask - 1) addLine(at + RayoMd::Text::Detail::LowestBit64(mask));
    }
    for (; at + 16 <= size; at += 16) {
        for (uint32_t mask = feeds(at); mask != 0; mask &= mask - 1) addLine(at + RayoMd::Text::Detail::LowestBit(mask));
    }
#endif

    for (; at < size; at++) {
        if (base[at] == '\n') addLine(at);
    }

    size_t lineEnd = size;
    if (lineEnd > lineStart && base[lineEnd - 1] == '\r') lineEnd--;
    lines.emplace_back(base + lineStart, lineEnd - lineStart);
}

std::vector<std::string> SplitLines(const std::string& text) {
    std::vector<std::string_view> views;
    SplitLineViews(text, views);
    std::vector<std::string> lines;
    lines.reserve(views.size());
    for (std::string_view v : views) lines.emplace_back(v.data(), v.size());
    return lines;
}

static bool IsRuleLine(std::string_view line) {
    size_t i = 0;
    int indent = 0;
    while (i < line.size()) {
        if (line[i] == ' ') {
            indent++;
            i++;
        } else if (line[i] == '\t') {
            indent += 4 - (indent % 4);
            i++;
        } else {
            break;
        }
        if (indent > 3) return false;
    }

    char rule = 0;
    int count = 0;
    for (; i < line.size(); i++) {
        char c = line[i];
        if (c == ' ' || c == '\t') continue;
        if (rule == 0) {
            if (c != '-' && c != '*' && c != '_') return false;
            rule = c;
        } else if (c != rule) {
            return false;
        }
        count++;
    }
    return count >= 3;
}

static bool EqualsAsciiInsensitive(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        unsigned char ac = (unsigned char)a[i];
        unsigned char bc = (unsigned char)b[i];
        if (std::tolower(ac) != std::tolower(bc)) return false;
    }
    return true;
}

static bool IsPageBreakLine(std::string_view trimmed) {
    if (trimmed.empty()) return false;
    if (trimmed[0] == '\\') return trimmed == "\\pagebreak" || trimmed == "\\newpage";
    if (trimmed[0] != '<') return false;
    if (trimmed == "<!-- pagebreak -->" || trimmed == "<!--pagebreak-->" ||
        trimmed == "<!-- page-break -->" || trimmed == "<!-- page break -->") {
        return true;
    }

    constexpr std::string_view open = "<!--";
    constexpr std::string_view close = "-->";
    if (!StartsWith(trimmed, open) || trimmed.size() < open.size() + close.size()) return false;
    if (trimmed.substr(trimmed.size() - close.size()) != close) return false;

    std::string_view marker = TrimView(trimmed.substr(open.size(), trimmed.size() - open.size() - close.size()));
    return EqualsAsciiInsensitive(marker, "pagebreak") ||
        EqualsAsciiInsensitive(marker, "page break") ||
        EqualsAsciiInsensitive(marker, "page-break");
}

static std::string_view TrimHeadingClosingSequence(std::string_view view) {
    view = RTrimView(view);
    size_t hashStart = view.size();
    while (hashStart > 0 && view[hashStart - 1] == '#') hashStart--;
    if (hashStart == view.size()) return view;
    if (hashStart == 0 || !IsSpace(view[hashStart - 1])) return view;
    return RTrimView(view.substr(0, hashStart));
}

static bool ParseHeadingView(std::string_view line, int& level, std::string_view& text) {
    std::string_view s = LTrimView(line);
    int count = 0;
    while (count < (int)s.size() && s[count] == '#') count++;
    if (count < 1 || count > 6) return false;
    if ((int)s.size() > count && !IsSpace(s[count])) return false;
    level = count;
    text = TrimHeadingClosingSequence(TrimView(s.substr(count)));
    return true;
}

static int CountIndent(std::string_view line) {
    int indent = 0;
    for (char c : line) {
        if (c == ' ') indent++;
        else if (c == '\t') indent += 4;
        else break;
    }
    return indent;
}

static bool ParseBulletView(std::string_view line, int& level, std::string_view& text) {
    std::string_view s = LTrimView(line);
    if (s.size() < 2) return false;
    if ((s[0] == '-' || s[0] == '*' || s[0] == '+') && IsSpace(s[1])) {
        level = std::min(4, CountIndent(line) / 4);
        text = TrimView(s.substr(2));
        return true;
    }
    return false;
}

static bool ParseNumberedView(std::string_view line, int& level, int& number, std::string_view& text) {
    std::string_view s = LTrimView(line);
    size_t i = 0;
    while (i < s.size() && std::isdigit((unsigned char)s[i])) i++;
    if (i == 0 || i >= s.size()) return false;
    if ((s[i] != '.' && s[i] != ')') || i + 1 >= s.size() || !IsSpace(s[i + 1])) return false;
    level = std::min(4, CountIndent(line) / 4);
    number = 0;
    // More digits than an int holds (CommonMark allows nine) saturate instead of overflowing.
    for (size_t j = 0; j < i; j++) {
        const int digit = s[j] - '0';
        number = number > (std::numeric_limits<int>::max() - digit) / 10 ? std::numeric_limits<int>::max()
                                                                          : number * 10 + digit;
    }
    text = TrimView(s.substr(i + 2));
    return true;
}

// The text between the outer pipes of a table row.
static std::string_view TableRowBody(std::string_view line) {
    std::string_view s = TrimView(line);
    if (!s.empty() && s.front() == '|') s.remove_prefix(1);
    if (!s.empty() && s.back() == '|') s.remove_suffix(1);
    return s;
}

// Cells of a row body that holds no backslash: every pipe separates two cells, so
// each cell is a trimmed piece of the line and fn(cell) can read it in place. It stops after
// `maxCells` cells, whose last then ends at the next pipe, as it would without the limit.
template <typename Fn>
static void ForEachPlainTableCell(std::string_view body, Fn fn, size_t maxCells = SIZE_MAX) {
    for (size_t cells = 1;; cells++) {
        size_t bar = body.find('|');
        if (bar == std::string_view::npos || cells == maxCells) {
            fn(TrimView(body.substr(0, bar)));
            return;
        }
        fn(TrimView(body.substr(0, bar)));
        body.remove_prefix(bar + 1);
    }
}

// Cells of a row body with a backslash in it: a backslash escapes the byte after it, which the
// cell gets without the backslash. fn(cell) reads each cell in a buffer that the next one reuses.
template <typename Fn>
static void ForEachEscapedTableCell(std::string_view body, Fn fn) {
    std::string cell;
    bool escaped = false;
    for (char c : body) {
        if (escaped) {
            cell.push_back(c);
            escaped = false;
            continue;
        }
        if (c == '\\') {
            escaped = true;
            continue;
        }
        if (c == '|') {
            fn(TrimView(cell));
            cell.clear();
        } else {
            cell.push_back(c);
        }
    }
    fn(TrimView(cell));
}

// The number of cells of this line as a table's row, without a limit (TableRows::AddLine).
static size_t CountTableCells(std::string_view line) {
    std::string_view s = TableRowBody(line);
    size_t cells = 1;
    bool escaped = false;
    for (char c : s) {
        if (escaped) escaped = false;
        else if (c == '\\') escaped = true;
        else if (c == '|') cells++;
    }
    return cells;
}

static bool IsTableSeparatorCell(std::string_view cell, int& align) {
    std::string_view s = TrimView(cell);
    if (s.empty()) return false;

    bool left = s.front() == ':';
    bool right = s.back() == ':';
    size_t start = left ? 1 : 0;
    size_t end = right ? s.size() - 1 : s.size();
    if (end <= start) return false;

    for (size_t i = start; i < end; i++) {
        if (s[i] != '-') return false;
    }

    align = left && right ? 0 : (right ? 1 : -1);
    return true;
}

// `brief`: a cell has less than three bytes ("-", ":-").
static bool ParseTableSeparator(std::string_view line, std::vector<int>& aligns, bool& brief) {
    std::vector<int> parsed;
    bool valid = true;
    auto check = [&](std::string_view cell) {
        int align = -1;
        valid = valid && IsTableSeparatorCell(cell, align);
        brief = brief || cell.size() < 3;
        if (valid) parsed.push_back(align);
    };
    if (line.find('\\') == std::string_view::npos) ForEachPlainTableCell(TableRowBody(line), check);
    else ForEachEscapedTableCell(TableRowBody(line), check);
    if (!valid) return false;

    aligns = std::move(parsed);
    return true;
}

// The most columns a pipe table may have; a longer header line is text. Every row gets the
// header's cells, so a header of 100,000 cells made each one-word line after it 100,000 cells.
constexpr size_t kMaxTableColumns = 1000;

// True when lines[i] is a table header followed by its separator line. `aligns`, when
// given, receives the column alignments of a table that starts here.
static bool IsTableStart(const std::vector<std::string_view>& lines, size_t i, std::vector<int>* aligns = nullptr) {
    if (i + 1 >= lines.size()) return false;
    // A separator line's first cell starts with '-' or ':', after a '|' or not: most lines after a
    // paragraph's line fail on that, and its line is not searched.
    const std::string_view separator = LTrimView(lines[i + 1]);
    if (separator.empty() || (separator[0] != '|' && separator[0] != '-' && separator[0] != ':')) return false;
    if (separator.find('|') == std::string_view::npos || separator.find('-') == std::string_view::npos ||
        lines[i].find('|') == std::string_view::npos) {
        return false;
    }
    if (lines[i].size() > TableRows::kMaxTextBytes) return false;
    const size_t cells = CountTableCells(lines[i]);
    // A table of one column begins both lines with a '|'.
    if (cells > kMaxTableColumns || (cells < 2 && (separator[0] != '|' || LTrimView(lines[i])[0] != '|'))) return false;
    std::vector<int> parsed;
    bool brief = false;
    if (!ParseTableSeparator(lines[i + 1], parsed, brief)) return false;
    // One column or a cell of one or two bytes must be meant, as GitHub reads them: as many cells as the
    // header, and no list item ("- |").
    if ((brief || cells < 2) && (parsed.size() != cells || (separator[0] == '-' && IsSpace(separator[1])))) return false;
    if (aligns) *aligns = std::move(parsed);
    return true;
}

struct MarkdownInlineLink {
    std::string_view label;
    std::string_view target;
    size_t end = std::string_view::npos;
};

static size_t FindInlineDestinationEnd(std::string_view source, size_t openParen) {
    if (openParen >= source.size() || source[openParen] != '(') return std::string_view::npos;

    int parenDepth = 0;
    bool escaped = false;
    bool inAngleDestination = false;
    for (size_t i = openParen + 1; i < source.size(); i++) {
        char ch = source[i];
        if (escaped) {
            escaped = false;
            continue;
        }
        if (ch == '\\') {
            escaped = true;
            continue;
        }
        if (inAngleDestination) {
            if (ch == '>') inAngleDestination = false;
            continue;
        }
        if (ch == '<') {
            inAngleDestination = true;
            continue;
        }
        if (ch == '(') {
            parenDepth++;
            continue;
        }
        if (ch == ')') {
            if (parenDepth == 0) return i;
            parenDepth--;
        }
    }
    return std::string_view::npos;
}

static bool ParseInlineLinkSyntaxAt(std::string_view source, size_t start, size_t labelOffset,
    MarkdownInlineLink& link) {
    if (start + labelOffset >= source.size()) return false;
    size_t close = source.find("](", start + labelOffset);
    if (close == std::string_view::npos) return false;
    size_t openParen = close + 1;
    size_t end = FindInlineDestinationEnd(source, openParen);
    if (end == std::string_view::npos) return false;

    link.label = source.substr(start + labelOffset, close - (start + labelOffset));
    link.target = source.substr(openParen + 1, end - (openParen + 1));
    link.end = end + 1;
    return true;
}

static bool ExtractMarkdownDestination(std::string_view target, std::string& dest);

std::string StripInlineMarkdown(std::string_view input, bool recognizeMath) {
    if (!RayoMd::Text::ContainsByteClass(input, RayoMd::Text::kByteInlineSyntax | RayoMd::Text::kByteSymbolLead)) {
        return ToString(TrimView(input));
    }
    // The parsed runs cover the text they were written to without a gap: it is the visible text.
    ScratchRuns scratch;
    ParseInlineRuns(input, scratch.Runs(), recognizeMath);
    return ToString(TrimView(scratch.Runs().text));
}

static bool MayContainMath(std::string_view text) {
    return text.find('$') != std::string_view::npos || text.find("\\(") != std::string_view::npos;
}

static void AppendWithoutMathTextBytes(std::string& out, std::string_view text) {
    for (char ch : text) {
        if (ch != kMathTextOpen && ch != kMathTextClose) out.push_back(ch);
    }
}

std::string StripInlineMarkdownKeepMath(std::string_view input, bool& hasMath) {
    hasMath = false;
    if (InSlideText()) return ToString(TrimView(input));   // a heading of a slide keeps its Markdown
    if (!MayContainMath(input)) return StripInlineMarkdown(input);
    ScratchRuns scratch;
    const InlineRuns& runs = scratch.Runs();
    ParseInlineRuns(input, scratch.Runs());
    // A script (<sup>, <sub>) is text here; a formula or note keeps its bytes around it.
    for (const InlineRun& run : runs.runs) hasMath = hasMath || !HoldsText(run.math);
    if (!hasMath) return ToString(TrimView(runs.text));
    std::string visible;
    visible.reserve(input.size() + 8);
    for (const InlineRun& run : runs.runs) {
        if (HoldsText(run.math)) {
            AppendWithoutMathTextBytes(visible, runs.Text(run));
            continue;
        }
        visible.push_back(kMathTextOpen);
        AppendWithoutMathTextBytes(visible, runs.Text(run));
        visible.push_back(kMathTextClose);
    }
    return Trim(std::move(visible));
}

struct ImageSyntax {
    std::string alt;
    ImageSource source;
};

static std::string UnescapeMarkdownDestination(std::string_view dest) {
    std::string out;
    out.reserve(dest.size());
    for (size_t i = 0; i < dest.size(); i++) {
        if (dest[i] == '\\' && i + 1 < dest.size() && std::ispunct((unsigned char)dest[i + 1])) {
            out.push_back(dest[i + 1]);
            i++;
            continue;
        }
        out.push_back(dest[i]);
    }
    return out;
}

static bool ExtractMarkdownDestination(std::string_view target, std::string& dest) {
    target = TrimView(target);
    if (target.empty()) return false;

    std::string_view view;
    if (target.front() == '<') {
        size_t end = target.find('>');
        if (end == std::string_view::npos || end == 1) return false;
        view = target.substr(1, end - 1);
    } else {
        size_t end = 0;
        while (end < target.size() && !IsSpace(target[end])) end++;
        view = target.substr(0, end);
    }

    view = TrimView(view);
    dest = UnescapeMarkdownDestination(view);
    return !dest.empty();
}

// A line that is one image, "![alt](src)", or one linked image, "[![alt](src)](target)".
static bool ParseStandaloneImage(std::string_view line, ImageSyntax* image) {
    std::string_view s = TrimView(line);
    const size_t start = s.size() >= 3 && s[0] == '[' && s[1] == '!' && s[2] == '[' ? 1 : 0;
    if (s.size() < start + 5 || s[start] != '!' || s[start + 1] != '[') return false;

    MarkdownInlineLink link;
    if (!ParseInlineLinkSyntaxAt(s, start, 2, link)) return false;
    size_t end = link.end;
    std::string target;
    if (start == 1) {
        if (end + 1 >= s.size() || s[end] != ']' || s[end + 1] != '(') return false;
        const size_t targetEnd = FindInlineDestinationEnd(s, end + 1);
        if (targetEnd == std::string_view::npos ||
            !ExtractMarkdownDestination(s.substr(end + 2, targetEnd - (end + 2)), target)) {
            return false;
        }
        end = targetEnd + 1;
    }
    if (!TrimView(s.substr(end)).empty()) return false;

    std::string src;
    if (!ExtractMarkdownDestination(link.target, src)) return false;

    if (image) {
        image->alt = StripInlineMarkdown(link.label);
        image->source.src = std::move(src);
        // A target SafeUrl refuses leaves the image unlinked.
        image->source.link = Html::SafeUrl(target) ? std::move(target) : std::string();
    }
    return true;
}

// For HTML's rows of images (html.cpp): ParseStandaloneImage at a position, without the rest
// of the line. Out of line, apart from the line classifier's use.
RAYOMD_NOINLINE size_t ParseImageAt(std::string_view s, size_t at, std::string& alt, ImageSource& source) {
    const size_t start = at + 2 < s.size() && s[at] == '[' && s[at + 1] == '!' && s[at + 2] == '[' ? at + 1 : at;
    if (s.size() < start + 5 || s[start] != '!' || s[start + 1] != '[') return 0;
    MarkdownInlineLink link;
    if (!ParseInlineLinkSyntaxAt(s, start, 2, link)) return 0;
    size_t end = link.end;
    std::string target;
    if (start != at) {
        if (end + 1 >= s.size() || s[end] != ']' || s[end + 1] != '(') return 0;
        const size_t targetEnd = FindInlineDestinationEnd(s, end + 1);
        if (targetEnd == std::string_view::npos ||
            !ExtractMarkdownDestination(s.substr(end + 2, targetEnd - (end + 2)), target)) {
            return 0;
        }
        end = targetEnd + 1;
    }
    std::string src;
    if (!ExtractMarkdownDestination(link.target, src)) return 0;
    alt = StripInlineMarkdown(link.label);
    source.src = std::move(src);
    source.link = Html::SafeUrl(target) ? std::move(target) : std::string();
    return end;
}

static Block ImageBlock(ImageSyntax&& image) {
    Block block;
    block.type = BlockType::Image;
    block.text = std::move(image.alt);
    block.image = std::make_unique<ImageSource>(std::move(image.source));
    return block;
}

static int LeadingColumns(std::string_view line, size_t* bytes = nullptr) {
    int columns = 0;
    size_t i = 0;
    while (i < line.size()) {
        if (line[i] == ' ') {
            columns++;
            i++;
        } else if (line[i] == '\t') {
            columns += 4 - (columns % 4);
            i++;
        } else {
            break;
        }
    }
    if (bytes) *bytes = i;
    return columns;
}

// Column at which the content of the list item on `line` starts (CommonMark): the marker's
// column, the marker, and the one to four spaces after it. With no content or five and more
// spaces, the content starts one column after the marker. Lines indented this far belong to
// the item, so "- a\n  - b" and "1. a\n   1. b" nest like four-space indentation does.
static int ListItemContentColumn(std::string_view line, bool bullet) {
    size_t at = 0;
    int column = LeadingColumns(line, &at);
    if (!bullet) {
        while (at < line.size() && line[at] >= '0' && line[at] <= '9') {
            at++;
            column++;
        }
    }
    at++;           // the bullet, or the '.' or ')' after the digits
    column++;
    const int markerEnd = column;
    while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) {
        column += line[at] == '\t' ? 4 - column % 4 : 1;
        at++;
    }
    return at >= line.size() || column - markerEnd > 4 ? markerEnd + 1 : column;
}

static bool RemoveIndentLevel(std::string_view line, std::string_view& content) {
    int columns = 0;
    size_t i = 0;
    while (i < line.size() && columns < 4) {
        if (line[i] == ' ') {
            columns++;
            i++;
        } else if (line[i] == '\t') {
            columns = 4;
            i++;
        } else {
            break;
        }
    }
    if (columns < 4) return false;
    content = line.substr(i);
    return true;
}

static bool ParseSetextUnderline(std::string_view line, int& level) {
    size_t indentBytes = 0;
    if (LeadingColumns(line, &indentBytes) > 3) return false;
    std::string_view marker = TrimView(line.substr(indentBytes));
    if (marker.empty()) return false;
    char ch = marker.front();
    if (ch != '=' && ch != '-') return false;
    for (char value : marker) if (value != ch) return false;
    level = ch == '=' ? 1 : 2;
    return true;
}

static bool HasHardLineBreak(std::string_view line) {
    return line.size() >= 2 && line[line.size() - 1] == ' ' && line[line.size() - 2] == ' ';
}

static std::string_view StripQuoteMarker(std::string_view line) {
    std::string_view value = LTrimView(line);
    if (value.empty() || value.front() != '>') return line;
    value.remove_prefix(1);
    if (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    return value;
}

// The GitHub alert that the first line of a top-level quote names alone: 1 to 5 for "[!NOTE]",
// "[!TIP]", "[!IMPORTANT]", "[!WARNING]" and "[!CAUTION]", in any case, with the line taken
// out of `quote`. 0 for any other quote, and for a marker with no text after it, which stays a
// plain quote as on GitHub. Out of line: inlined, it grew ParseMarkdownImpl past what GCC
// inlines into it, and a string constructor there became a call.
static RAYOMD_NOINLINE uint8_t TakeAlertMarker(std::vector<std::string_view>& quote) {
    const std::string_view line = TrimView(quote.front());
    if (line.size() < 5 || line[0] != '[' || line[1] != '!' || line.back() != ']') return 0;
    size_t text = 1;
    while (text < quote.size() && TrimView(quote[text]).empty()) text++;
    if (text == quote.size()) return 0;
    static constexpr std::string_view kAlerts[] = { "NOTE", "TIP", "IMPORTANT", "WARNING", "CAUTION" };
    const std::string_view name = line.substr(2, line.size() - 3);
    for (size_t kind = 0; kind < 5; kind++) {
        if (!EqualsAsciiInsensitive(name, kAlerts[kind])) continue;
        quote.erase(quote.begin());
        return (uint8_t)(kind + 1);
    }
    return 0;
}

static std::string_view StripLeadingColumns(std::string_view line, int columnsToRemove) {
    int columns = 0;
    size_t index = 0;
    while (index < line.size() && columns < columnsToRemove) {
        if (line[index] == ' ') {
            columns++;
            index++;
        } else if (line[index] == '\t') {
            columns += 4 - (columns % 4);
            index++;
        } else {
            break;
        }
    }
    return line.substr(index);
}

static bool ParseReferenceTitle(std::string_view value, std::string& title) {
    value = TrimView(value);
    if (value.size() < 2) return false;
    char open = value.front();
    char close = open == '(' ? ')' : open;
    if (open != '\'' && open != '"' && open != '(') return false;
    if (value.back() != close) return false;
    title = ToString(value.substr(1, value.size() - 2));
    return true;
}

static bool ParseReferenceDefinition(const std::vector<std::string_view>& lines, size_t index,
    std::string& label, ReferenceDefinition& definition, size_t& consumed) {
    consumed = 0;
    std::string_view line = lines[index];
    size_t indentBytes = 0;
    if (LeadingColumns(line, &indentBytes) > 3) return false;
    std::string_view value = line.substr(indentBytes);
    if (value.empty() || value.front() != '[') return false;
    // "[^label]:" starts a footnote definition (GitHub Flavored Markdown), never a link
    // definition: without footnotes (ParseMarkdown's) the line stays visible text.
    if (value.size() > 1 && value[1] == '^') return false;
    size_t close = value.find(']');
    if (close == std::string_view::npos || close == 1 || close + 1 >= value.size() || value[close + 1] != ':') {
        return false;
    }
    label = NormalizeReferenceLabel(value.substr(1, close - 1));
    if (label.empty()) return false;
    std::string_view rest = LTrimView(value.substr(close + 2));
    if (rest.empty()) return false;

    std::string_view destination;
    size_t cursor = 0;
    if (rest.front() == '<') {
        size_t end = rest.find('>');
        if (end == std::string_view::npos || end == 1) return false;
        destination = rest.substr(1, end - 1);
        cursor = end + 1;
    } else {
        while (cursor < rest.size() && !IsSpace(rest[cursor])) cursor++;
        destination = rest.substr(0, cursor);
    }
    if (destination.empty() || destination.size() > kMaxReferenceDestinationBytes) return false;
    definition.destination = UnescapeMarkdownDestination(destination);
    definition.title.clear();
    std::string_view trailing = TrimView(rest.substr(cursor));
    if (!trailing.empty() && !ParseReferenceTitle(trailing, definition.title)) return false;
    consumed = 1;
    if (trailing.empty() && index + 1 < lines.size()) {
        std::string nextTitle;
        if (LeadingColumns(lines[index + 1]) >= 1 && ParseReferenceTitle(lines[index + 1], nextTitle)) {
            definition.title = std::move(nextTitle);
            consumed = 2;
        }
    }
    return true;
}

enum class LineKind {
    Plain,
    Empty,
    Fence,
    Math,      // a complete one-line display formula; LineInfo::text is the TeX
    MathOpen,  // "$$" or "\[" that needs a closing line; LineInfo::level is a MathFence
    Rule,
    Heading,
    Bullet,
    Numbered,
    Quote,
    PageBreak,
    Image,
    HtmlComment,    // starts with "<!--": not shown, up to the line with "-->"
    HtmlBlock       // starts an HTML block; LineInfo::level is its start condition (1-7)
};

struct LineInfo {
    std::string_view trimmed;
    std::string_view text;
    LineKind kind = LineKind::Plain;
    int level = 0;
    int number = 0;
};

static std::string_view ParseFenceMarker(std::string_view trimmed) {
    if (trimmed.empty()) return {};
    char marker = trimmed[0];
    if (marker != '`' && marker != '~') return {};
    size_t count = 0;
    while (count < trimmed.size() && trimmed[count] == marker) count++;
    if (count < 3) return {};
    return trimmed.substr(0, count);
}

static bool IsMatchingClosingFence(const LineInfo& info, std::string_view openingFence) {
    if (info.kind != LineKind::Fence || openingFence.empty() || info.text.empty()) return false;
    if (info.text[0] != openingFence[0] || info.text.size() < openingFence.size()) return false;
    return info.trimmed.size() == info.text.size();
}

enum MathFence : int { kDollarFence = 0, kBracketFence = 1 };

static bool IsEscapedAt(std::string_view text, size_t position) {
    size_t slashes = 0;
    while (position > slashes && text[position - slashes - 1] == '\\') slashes++;
    return (slashes & 1) != 0;
}

// First "$$" in text that is not preceded by an odd number of backslashes, nor an emoji's.
static size_t FindDisplayClose(std::string_view text) {
    for (size_t position = text.find("$$"); position != std::string_view::npos;
         position = text.find("$$", position + 1)) {
        // Of a dollar sign and an emoji's mark, or of two marks. As two tests: GCC then inlines the rest of this file as before.
        if (position + 2 < text.size() && text[position + 2] == kEmojiMark) continue;
        if (EndsEmojiMark(text, position)) continue;
        if (!IsEscapedAt(text, position)) return position;
    }
    return std::string_view::npos;
}

// True when text ends with an unescaped "\]".
static bool EndsWithBracketClose(std::string_view text) {
    return text.size() >= 2 && text[text.size() - 1] == ']' && text[text.size() - 2] == '\\' &&
        !IsEscapedAt(text, text.size() - 2);
}

static bool IsBlankChar(char ch) {
    return ch == ' ' || ch == '\t';
}

// Block-level display math. A line that starts with "$$" or "\[" is one of:
//   Math      "$$ tex $$" or "\[ tex \]" complete on this line;
//   MathOpen  an opening delimiter whose closing line is looked up later;
//   (false)   neither: the line is classified like any other text.
static bool ClassifyMathLine(LineInfo& info) {
    std::string_view trimmed = info.trimmed;
    if (StartsWith(trimmed, "$$") && (trimmed.size() == 2 || trimmed[2] != kEmojiMark)) {
        std::string_view rest = trimmed.substr(2);
        size_t close = FindDisplayClose(rest);
        if (close == std::string_view::npos) {
            info.kind = LineKind::MathOpen;
            info.level = kDollarFence;
            info.text = TrimView(rest);
            return true;
        }
        std::string_view content = TrimView(rest.substr(0, close));
        if (content.empty() || !TrimView(rest.substr(close + 2)).empty()) return false;
        info.kind = LineKind::Math;
        info.text = content;
        return true;
    }
    if (!StartsWith(trimmed, "\\[")) return false;
    if (trimmed.size() == 2) {
        info.kind = LineKind::MathOpen;
        info.level = kBracketFence;
        info.text = {};
        return true;
    }
    // One-line "\[ tex \]" needs the padded form: "\[Illustration\]" and
    // "\[citation needed\]" are ordinary escaped brackets.
    if (trimmed.size() < 7 || !EndsWithBracketClose(trimmed) || !IsBlankChar(trimmed[2]) ||
        !IsBlankChar(trimmed[trimmed.size() - 3])) {
        return false;
    }
    std::string_view content = TrimView(trimmed.substr(2, trimmed.size() - 4));
    if (content.empty()) return false;
    info.kind = LineKind::Math;
    info.text = content;
    return true;
}

// A line that begins with '<': an HTML comment, or the start of an HTML block (CommonMark's start
// condition, after at most three columns of indentation) in `info`; false for neither. Out of
// line: ClassifyLine reads every line of every document, and this little of them.
static RAYOMD_NOINLINE bool ClassifyHtmlLine(std::string_view line, LineInfo& info) {
    const std::string_view trimmed = info.trimmed;
    if (trimmed.size() >= 4 && trimmed[1] == '!' && trimmed[2] == '-' && trimmed[3] == '-') {
        info.kind = LineKind::HtmlComment;
        return true;
    }
    const int condition = LeadingColumns(line) > 3 ? 0 : Html::HtmlBlockStart(trimmed);
    if (condition == 0) return false;
    info.kind = LineKind::HtmlBlock;
    info.level = condition;
    return true;
}

// Classifies `line` into `info`, which holds a default LineInfo: the caller's slot, so that the
// lines' classes are written where they stay instead of copied there.
static void ClassifyLine(std::string_view line, LineInfo& info) {
    info.trimmed = TrimView(line);
    if (info.trimmed.empty()) {
        info.kind = LineKind::Empty;
        return;
    }
    // Each block marker starts with its own bytes (after the indent), so only the checks of the
    // line's first byte run, in the order that decides between them ("---" is a rule, "- x" an
    // item). Anything else is paragraph text. A line that starts with '[' is a block only as a
    // linked image, "[![".
    switch (info.trimmed[0]) {
    case '`':
    case '~': {
        const std::string_view fence = ParseFenceMarker(info.trimmed);
        if (!fence.empty()) {
            info.kind = LineKind::Fence;
            info.text = fence;
        }
        return;
    }
    case '$':
    case '\\':
        if (ClassifyMathLine(info)) return;
        if (IsPageBreakLine(info.trimmed)) info.kind = LineKind::PageBreak;
        return;
    case '<':
        if (IsPageBreakLine(info.trimmed)) {
            info.kind = LineKind::PageBreak;
            return;
        }
        ClassifyHtmlLine(line, info);
        return;
    case '!':
    case '[':
        if (ParseStandaloneImage(info.trimmed, nullptr)) info.kind = LineKind::Image;
        return;
    case '-':
    case '*':
    case '_':
        if (IsRuleLine(line)) {
            info.kind = LineKind::Rule;
            return;
        }
        if (ParseBulletView(line, info.level, info.text)) info.kind = LineKind::Bullet;
        return;
    case '+':
        if (ParseBulletView(line, info.level, info.text)) info.kind = LineKind::Bullet;
        return;
    case '#':
        if (ParseHeadingView(line, info.level, info.text)) info.kind = LineKind::Heading;
        return;
    case '>': {
        info.kind = LineKind::Quote;
        std::string_view text = info.trimmed.substr(1);
        if (!text.empty() && text[0] == ' ') text.remove_prefix(1);
        info.text = TrimView(text);
        return;
    }
    default:
        if (info.trimmed[0] >= '0' && info.trimmed[0] <= '9' && ParseNumberedView(line, info.level, info.number, info.text)) {
            info.kind = LineKind::Numbered;
        }
        return;
    }
}

// A line that interrupts a paragraph. An HTML block of start condition 7 (any other complete tag
// alone on its line) does not.
static bool IsBlockStart(const LineInfo& info) {
    return info.kind != LineKind::Plain && (info.kind != LineKind::HtmlBlock || info.level != 7);
}

// True when ParseMarkdownImpl would turn `text` into exactly one paragraph whose text is
// `text` itself: a single trimmed line that starts no block and cannot be a reference
// definition. List items and quotes are mostly such lines and skip the nested parse.
static bool IsSingleParagraphLine(std::string_view text) {
    if (text.empty() || IsSpace(text.front()) || IsSpace(text.back())) return false;
    if (text.find('\n') != std::string_view::npos || text.find("]:") != std::string_view::npos) return false;
    if (StartsWith(text, std::string_view("\xEF\xBB\xBF", 3))) return false;
    LineInfo info;
    ClassifyLine(text, info);
    return info.kind == LineKind::Plain;
}

// The lines of a list item or quote are read as views of the text around it, without its markers and
// indentation: a level of its own without a copy of the text. JoinLines is that copy, for what
// rewrites it (reference links, a callout's marker) or reads it as text.
static RAYOMD_NOINLINE std::string JoinLines(const std::vector<std::string_view>& lines) {
    size_t size = 0;
    for (const std::string_view line : lines) size += line.size() + 1;
    std::string text;
    text.reserve(size);
    for (size_t index = 0; index < lines.size(); index++) {
        if (index != 0) text.push_back('\n');
        text.append(lines[index].data(), lines[index].size());
    }
    return text;
}

static RAYOMD_NOINLINE bool AnyLineHas(const std::vector<std::string_view>& lines, std::string_view wanted) {
    for (const std::string_view line : lines) {
        if (line.find(wanted) != std::string_view::npos) return true;
    }
    return false;
}

// Whether SplitLineViews would find other lines in JoinLines' text than `lines`: it takes off a byte
// order mark and a '\r' at a line's end, which only a line that ended in "\r\r\n" still has.
static RAYOMD_NOINLINE bool SplitsOtherwise(const std::vector<std::string_view>& lines) {
    if (StartsWith(lines.front(), std::string_view("\xEF\xBB\xBF", 3))) return true;
    for (const std::string_view line : lines) {
        if (!line.empty() && line.back() == '\r') return true;
    }
    return false;
}

// A paragraph's lines [first, end) as one text into `text`, without the blanks around each line:
// a space between two, or a line feed after a line that ends in two spaces. The lines lie in one
// text, whose bytes from the first line to the last are room enough.
static RAYOMD_NOINLINE void JoinParagraph(const std::vector<std::string_view>& lines, const std::vector<LineInfo>& infos,
    size_t first, size_t end, std::string& text) {
    if (end - first == 1 && !HasHardLineBreak(lines[first])) {
        text.assign(infos[first].trimmed.data(), infos[first].trimmed.size());
        return;
    }
    const std::string_view last = lines[end - 1];
    ResizeForOverwrite(text, static_cast<size_t>(last.data() + last.size() - lines[first].data()));
    char* const begin = &text[0];
    char* out = begin;
    bool hardBreak = false;
    for (size_t index = first; index < end; index++) {
        if (out != begin) *out++ = hardBreak ? '\n' : ' ';
        hardBreak = HasHardLineBreak(lines[index]);
        const std::string_view line = hardBreak ? RTrimView(lines[index]) : infos[index].trimmed;
        memcpy(out, line.data(), line.size());
        out += line.size();
    }
    text.resize(static_cast<size_t>(out - begin));
}

static Block& AppendBlock(std::vector<Block>& blocks, BlockType type) {
    blocks.emplace_back();
    blocks.back().type = type;
    return blocks.back();
}

// Looks for the line that closes the MathOpen line at `open`. The search ends at
// the first line that holds the closing delimiter, a blank line, a code fence, or
// another opener of the same kind, so every line is visited at most twice per
// document no matter how many unterminated openers it contains. On success
// `lastContent` receives the text that precedes the delimiter on the closing line.
static size_t FindMathBlockClose(const std::vector<LineInfo>& infos, size_t open, std::string_view& lastContent) {
    const bool bracket = infos[open].level == kBracketFence;
    bool hasContent = !infos[open].text.empty();
    for (size_t index = open + 1; index < infos.size(); index++) {
        const LineInfo& info = infos[index];
        if (info.kind == LineKind::Empty || info.kind == LineKind::Fence) break;
        std::string_view trimmed = info.trimmed;
        if (bracket) {
            if (trimmed == "\\[") break;
            if (EndsWithBracketClose(trimmed)) {
                lastContent = TrimView(trimmed.substr(0, trimmed.size() - 2));
                return hasContent || !lastContent.empty() ? index : std::string_view::npos;
            }
        } else {
            size_t close = FindDisplayClose(trimmed);
            if (close != std::string_view::npos) {
                const std::string_view rest = TrimView(trimmed.substr(close + 2));
                // Its name, "$$ {#eq:x}" (crossref.h), or text, and then no display formula.
                if (!rest.empty()) {
                    const size_t name = rest.find("#eq:");
                    if (rest.front() != '{' || rest.back() != '}' || name == std::string_view::npos ||
                        (name > 1 && rest[name - 1] != ' ' && rest[name - 1] != '\t')) break;
                }
                lastContent = TrimView(trimmed.substr(0, close));
                return hasContent || !lastContent.empty() ? index : std::string_view::npos;
            }
        }
        hasContent = true;
    }
    return std::string_view::npos;
}

// Turns every MathOpen line that has no closing line back into ordinary text, so
// an unterminated "$$" can neither swallow the rest of the document nor interrupt
// the paragraph it belongs to.
static void ResolveMathOpeners(const std::vector<std::string_view>& lines, std::vector<LineInfo>& infos) {
    std::string_view activeFence;
    for (size_t index = 0; index < infos.size(); index++) {
        LineInfo& info = infos[index];
        if (info.kind == LineKind::Fence) {
            if (activeFence.empty()) activeFence = info.text;
            else if (IsMatchingClosingFence(info, activeFence)) activeFence = {};
            continue;
        }
        if (!activeFence.empty() || info.kind != LineKind::MathOpen) continue;
        std::string_view ignored;
        if (RemoveIndentLevel(lines[index], ignored)) continue;
        size_t close = FindMathBlockClose(infos, index, ignored);
        if (close == std::string_view::npos) {
            info.kind = LineKind::Plain;
            info.level = 0;
            info.text = {};
        } else {
            index = close;
        }
    }
}

static bool IsMathFenceInfo(std::string_view infoString) {
    return EqualsAsciiInsensitive(TrimView(infoString), "math");
}

// TeX source of a display block: trimmed lines [first, end) joined by '\n', with
// leading and trailing blank lines dropped.
static std::string JoinTrimmedLines(const std::vector<LineInfo>& infos, size_t first, size_t end) {
    while (first < end && infos[first].trimmed.empty()) first++;
    while (end > first && infos[end - 1].trimmed.empty()) end--;
    std::string text;
    for (size_t index = first; index < end; index++) {
        if (index > first) text.push_back('\n');
        text.append(infos[index].trimmed.data(), infos[index].trimmed.size());
    }
    return text;
}

// Parks the formula cells of a table's row `row`, its Markdown `line`, in `special`, as visible text
// with their formulas. Only a line with '$' or "\(" can hold one.
static void FindTableMath(std::string_view line, size_t row, const TableRows& rows, std::vector<TableRows::Special>& special) {
    if (!MayContainMath(line) || InSlideText()) return;
    const TableRows::Row cells = rows[row];
    for (size_t column = 0; column < cells.size(); column++) {
        bool hasMath = false;
        std::string text = StripInlineMarkdownKeepMath(cells[column], hasMath);
        if (hasMath) special.push_back({ row, column, std::move(text) });
    }
}

// Whether line `line` of a level is paragraph text, for ReadFootnoteDefinition's lazy lines.
static bool IsTextLine(const void* infos, size_t line) {
    return (*static_cast<const std::vector<LineInfo>*>(infos))[line].kind == LineKind::Plain;
}

// Whether a line of a table has a "[^", so that a cell may refer to a footnote.
static RAYOMD_NOINLINE bool LineMayReferToNote(std::string_view line) {
    return line.find("[^") != std::string_view::npos;
}

// FindTableMath for each row of the table at lines[start] once all are read: its header there,
// its separator on the next line and its data rows on the lines after that.
static RAYOMD_NOINLINE void FindTableMathAfterRows(const std::vector<std::string_view>& lines, size_t start,
    const TableRows& rows, std::vector<TableRows::Special>& special) {
    for (size_t row = 0; row < rows.size(); row++) {
        FindTableMath(lines[row == 0 ? start : start + 1 + row], row, rows, special);
    }
}

// The line classes of a nested level (list items, quotes, footnotes) and the lines of the item or
// quote being read for a level of its own, kept by each thread from one parse of that depth to the
// next, also of later documents, so that items do not allocate them each time. A level parsed while
// another of its depth holds them gets empty ones; those a large item grew go back to the
// allocator. The document's own level is not kept: a one-shot export would hold its classes to the
// end, and later allocations would take new pages.
class LevelLines {
public:
    explicit LevelLines(int depth) : slot(depth >= 1 && depth < kLevels ? &Slots()[depth] : nullptr) {
        if (slot == nullptr) return;
        infos.swap(slot->infos);
        nested.swap(slot->nested);
    }
    ~LevelLines() {
        if (slot == nullptr) return;
        if (infos.capacity() * sizeof(infos[0]) + nested.capacity() * sizeof(nested[0]) > kKeptBytes) return;
        infos.swap(slot->infos);
        nested.swap(slot->nested);
    }
    LevelLines(const LevelLines&) = delete;
    LevelLines& operator=(const LevelLines&) = delete;

    std::vector<LineInfo> infos;
    std::vector<std::string_view> nested;

private:
    static constexpr int kLevels = 9;               // depth 0 to 8: nested parses stop at 8
    static constexpr size_t kKeptBytes = 1u << 20;
    struct Slot {
        std::vector<LineInfo> infos;
        std::vector<std::string_view> nested;
    };
    static Slot* Slots() {
        RAYOMD_THREAD_OBJECT(Slot[kLevels], slots);
        return slots;
    }
    Slot* const slot;
};

// Gives blocks [from, blocks.size()) the source lines [first, end): what one pass of
// ParseMarkdownImpl's loop read for them. `from` moves past them.
RAYOMD_NOINLINE static void StampSourceLines(std::vector<Block>& blocks, size_t& from, size_t first, size_t end) {
    const uint32_t line = static_cast<uint32_t>(std::min<size_t>(first, kNoSourceLine - 1));
    const uint16_t count = static_cast<uint16_t>(std::min<size_t>(end - first, 0xFFFF));
    for (; from < blocks.size(); from++) {
        blocks[from].sourceLine = line;
        blocks[from].sourceLines = count;
    }
}

// The text of a fenced block's lines [first, end) into `text`, each followed by '\n' but the last
// of `lines`: one copy of the source where the lines lie in it as they are (no '\r' was taken off
// their ends), else an append a line. Out of line, as ParseMarkdownImpl's growth moves GCC's inlining.
static RAYOMD_NOINLINE void FenceText(const std::vector<std::string_view>& lines, size_t first, size_t end,
    std::string& text) {
    if (first == end) return;
    const char* const begin = lines[first].data();
    const char* next = begin;
    for (size_t index = first; index < end && next != nullptr; index++) {
        next = lines[index].data() == next ? lines[index].data() + lines[index].size() + 1 : nullptr;
    }
    if (next != nullptr && (end == lines.size() || lines[end].data() == next)) {
        text.assign(begin, static_cast<size_t>(next - begin) - (end == lines.size() ? 1 : 0));
        return;
    }
    for (size_t index = first; index < end; index++) {
        text.append(lines[index].data(), lines[index].size());
        if (index + 1 < lines.size()) text += "\n";
    }
}

static std::vector<Block> ParseMarkdownText(const std::string& markdown, int depth, FootnoteParse* notes);

// `lines` are views of one text, in order. `definitionSyntax`: one of them has "]:", which every link
// or footnote definition has; a document without it can refer to no note.
static std::vector<Block> ParseMarkdownImpl(const std::vector<std::string_view>& lines, bool definitionSyntax, int depth,
    FootnoteParse* notes) {
#define RAYOMD_SESSION_LEVEL 0
#include "markdown_parser_level.inc"
#undef RAYOMD_SESSION_LEVEL
}

static std::vector<Block> ParseMarkdownText(const std::string& markdown, int depth, FootnoteParse* notes) {
    std::vector<std::string_view> lines;
    SplitLineViews(markdown, lines);
    return ParseMarkdownImpl(lines, markdown.find("]:") != std::string::npos, depth, notes);
}

std::vector<Block> ParseMarkdownLevel(const std::string& markdown, int depth, FootnoteParse* notes) {
#ifdef RAYOMD_BUILD_SESSION
    if (depth == 0 && notes != nullptr && SessionDocumentSet()) return ParseSessionDocument(markdown, depth, notes);
#endif
    return ParseMarkdownText(markdown, depth, notes);
}

// Obsidian's dialect, and any of a build whose emoji are marks: turned into RayoMD's syntax first (RewriteDocument, RewriteObsidian with
// a build's embed lines taken out), out of line; a document without any is parsed as it is. The
// rewrite fills a string of this frame, no assignment: a move-assignment here changed what GCC
// inlined into ParseMarkdownImpl (+0.36 % instructions on notes.md, a string destructor no longer
// inlined), and so did a test for embeds here (+0.35 %).
static RAYOMD_NOINLINE std::vector<Block> ParseRewritten(const std::string& markdown, Footnotes* footnotes) {
    std::string converted;
    const std::string& text = RewriteDocument(markdown, converted) ? converted : markdown;
    const ParseBudget budget(text.size());
    return footnotes == nullptr ? ParseMarkdownText(text, 0, nullptr) : ParseWithFootnotes(text, *footnotes);
}

std::vector<Block> ParseMarkdown(const std::string& markdown, Footnotes* footnotes) {
#ifdef RAYOMD_BUILD_SESSION
    if (footnotes != nullptr && SessionParses()) return ParseInSession(markdown, *footnotes);
#endif
    if (RewritesDocument()) return ParseRewritten(markdown, footnotes);
    const ParseBudget budget(markdown.size());
    return footnotes == nullptr ? ParseMarkdownText(markdown, 0, nullptr) : ParseWithFootnotes(markdown, *footnotes);
}



} // namespace TinyPdf::Internal
