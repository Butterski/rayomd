// SPDX-License-Identifier: Apache-2.0

#include "math_plain.h"

#include "inline_markdown.h"
#include "markdown_parser.h"
#include "math_layout.h"
#include "math_parser.h"
#include "math_text.h"

#include <algorithm>
#include <cstdint>

namespace TinyPdf::Internal {
namespace {

// What Writer puts around the runs of AppendMathRuns: the start of one in italics, raised or lowered, and its end.
constexpr char kItalicRun = '\x11';
constexpr char kRaisedRun = '\x12';
constexpr char kLoweredRun = '\x13';
constexpr char kRunEnd = '\x14';

// The character of `cp` raised or lowered; 0 when Unicode has none.
uint32_t Superscript(uint32_t cp) {
    if (cp >= '0' && cp <= '9') return cp == '1' ? 0xB9 : cp == '2' ? 0xB2 : cp == '3' ? 0xB3 : 0x2070 + (cp - '0');
    switch (cp) {
    case '+': return 0x207A;
    case '-':
    case 0x2212: return 0x207B;
    case '=': return 0x207C;
    case '(': return 0x207D;
    case ')': return 0x207E;
    case 'n': return 0x207F;
    case 'i': return 0x2071;
    case 'T': return 0x1D40;
    case 0x2032: return 0x2032;   // a prime is raised as it is
    default: return 0;
    }
}

uint32_t Subscript(uint32_t cp) {
    if (cp >= '0' && cp <= '9') return 0x2080 + (cp - '0');
    switch (cp) {
    case '+': return 0x208A;
    case '-':
    case 0x2212: return 0x208B;
    case '=': return 0x208C;
    case '(': return 0x208D;
    case ')': return 0x208E;
    case 'a': return 0x2090;
    case 'e': return 0x2091;
    case 'o': return 0x2092;
    case 'x': return 0x2093;
    case 'h': return 0x2095;
    case 'k': return 0x2096;
    case 'l': return 0x2097;
    case 'm': return 0x2098;
    case 'n': return 0x2099;
    case 'p': return 0x209A;
    case 's': return 0x209B;
    case 't': return 0x209C;
    case 'i': return 0x1D62;
    case 'r': return 0x1D63;
    case 'u': return 0x1D64;
    case 'v': return 0x1D65;
    case 'j': return 0x2C7C;
    default: return 0;
    }
}

// \mathbb's letters with a character in the basic plane, which every text font of a system has; 0
// for the others, which stay plain.
uint32_t DoubleStruck(uint32_t cp) {
    switch (cp) {
    case 'C': return 0x2102;
    case 'H': return 0x210D;
    case 'N': return 0x2115;
    case 'P': return 0x2119;
    case 'Q': return 0x211A;
    case 'R': return 0x211D;
    case 'Z': return 0x2124;
    default: return 0;
    }
}

// The character at `at` of valid UTF-8, which moves past it.
uint32_t Next(std::string_view text, size_t& at) {
    const unsigned char lead = static_cast<unsigned char>(text[at++]);
    if (lead < 0x80) return lead;
    const int more = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : 1;
    uint32_t cp = lead & (0x3F >> more);
    for (int k = 0; k < more && at < text.size(); k++) cp = cp << 6 | (static_cast<unsigned char>(text[at++]) & 0x3F);
    return cp;
}

class Writer {
public:
    // With `runs` the marks above are in the text.
    explicit Writer(const MathParseResult& parsed, bool runs = false) : p_(parsed), runs_(runs), italics_(runs) {}

    // `number`: where the \tag begins in the text, with the blank before it, or the text's end.
    std::string Formula(size_t* number = nullptr) {
        std::string text;
        List(p_.root, text);
        if (p_.tag != 0) {
            Blank(text);
            if (number != nullptr) *number = text.size() - (!text.empty() && text.back() == ' ' ? 1 : 0);
            if (p_.tagParens) text += '(';
            List(p_.tag, text);
            if (p_.tagParens) text += ')';
        }
        Trim(text);
        if (p_.tag == 0 && number != nullptr) *number = text.size();
        return text;
    }

private:
    const MathNode& N(uint16_t index) const { return p_.nodes[index]; }

    // One blank, none at the start of a text or after another or an opening bracket.
    static void Blank(std::string& out) {
        if (!out.empty() && out.back() != ' ' && out.back() != '(' && out.back() != '[' && out.back() != '{') out += ' ';
    }

    void List(uint16_t head, std::string& out) {
        bool name = false;   // an operator's name or a fraction wants a blank before what it is applied to
        for (uint16_t at = head; at != 0; at = N(at).next) {
            const MathNode& n = N(at);
            const bool spaced = n.cls == MathClass::Bin || n.cls == MathClass::Rel;
            const bool big = n.cls == MathClass::Op || (n.kind == MathNodeKind::Fraction && n.a == kDelimNone);
            const size_t before = out.size();
            if (spaced || (big && before != 0 && IsWordEnd(out))) Blank(out);
            else if (name && n.cls != MathClass::Open && n.kind != MathNodeKind::LeftRight && n.kind != MathNodeKind::Space) Blank(out);
            const size_t start = out.size();
            Item(n, out);
            if (out.size() == start) {
                out.resize(before);
                continue;
            }
            if (spaced || n.cls == MathClass::Punct) Blank(out);
            name = big;
        }
    }

    // Whether what comes next would run into a word or a closed term.
    static bool IsWordEnd(const std::string& out) {
        size_t at = out.size() - 1;
        while (at > 0 && out[at] == kRunEnd) at--;
        const unsigned char last = static_cast<unsigned char>(out[at]);
        return last >= 0x80 || last == ')' || (last >= '0' && last <= '9') || ((last | 0x20) >= 'a' && (last | 0x20) <= 'z');
    }

    void Item(const MathNode& n, std::string& out) {
        switch (n.kind) {
        case MathNodeKind::Glyph:
        case MathNodeKind::Composite: Symbol(n, out); break;
        case MathNodeKind::TextRun:
            if (italics_ && n.aux == kFontItalic) out += kItalicRun;
            for (const char c : Bytes(n)) {
                const uint32_t cp = MathGlyphUnicode(n.aux - 1, static_cast<unsigned char>(c));
                AppendUtf8(out, cp != 0 ? cp : 0xFFFD);
            }
            if (italics_ && n.aux == kFontItalic) out += kRunEnd;
            break;
        case MathNodeKind::Fallback: out += Bytes(n); break;
        case MathNodeKind::Space:
            if (static_cast<int16_t>(n.a) >= 160) Blank(out);
            break;
        case MathNodeKind::Group:
        case MathNodeKind::OpName:
        case MathNodeKind::Text:
        case MathNodeKind::Enclose:
            List(n.child[0], out);
            Negate(n, out);
            break;
        case MathNodeKind::Scripts:
            List(n.child[0], out);
            Trim(out);
            for (int k = 0; k < n.aux; k++) out += "\xE2\x80\xB2";
            Script(n.child[1], '_', &Subscript, out);
            Script(n.child[2], '^', &Superscript, out);
            break;
        case MathNodeKind::Fraction: {
            const bool delimited = n.a != kDelimNone || n.b != kDelimNone;   // \binom
            out += DelimiterText(n.a);
            Term(n.child[0], true, out);
            out += (n.flags & kFractionBar) ? "/" : delimited ? " over " : " ";
            Term(n.child[1], false, out);
            out += DelimiterText(n.b);
            break;
        }
        case MathNodeKind::Radical: {
            std::string degree;
            List(n.child[1], degree);
            if (degree == "3") out += "\xE2\x88\x9B";
            else if (degree == "4") out += "\xE2\x88\x9C";
            else {
                if (!degree.empty()) Raised(degree, '^', &Superscript, out);
                out += "\xE2\x88\x9A";
            }
            Term(n.child[0], false, out);
            break;
        }
        case MathNodeKind::LeftRight:
            out += DelimiterText(n.a);
            List(n.child[0], out);
            Trim(out);
            out += DelimiterText(n.b);
            break;
        case MathNodeKind::Middle:
        case MathNodeKind::SizedDelim: out += DelimiterText(n.a); break;
        case MathNodeKind::OverUnder: Marked(n.child[0], n.aux == kOverLine ? AccentText(kAccentBar) : "", out); break;
        case MathNodeKind::Accent: Marked(n.child[0], AccentText(n.aux), out); break;
        case MathNodeKind::Stack:
            if (n.aux == kStackRightArrow) out += "\xE2\x86\x92";
            else if (n.aux == kStackLeftArrow) out += "\xE2\x86\x90";
            else List(n.child[0], out);
            Trim(out);
            Script(n.child[2], '_', &Subscript, out);
            Script(n.child[1], '^', &Superscript, out);
            break;
        case MathNodeKind::Array: Array(n, out); break;
        default: break;   // Null, Style, Phantom; Row, Cell and Col only inside an Array
        }
    }

    std::string_view Bytes(const MathNode& n) const {
        return n.a < p_.text.size() ? std::string_view(p_.text).substr(n.a, n.b) : std::string_view();
    }

    static void Negate(const MathNode& n, std::string& out) {
        if (n.flags & kAtomNegated) out += "\xCC\xB8";
    }

    void Symbol(const MathNode& n, std::string& out) const {
        uint32_t cp = n.kind == MathNodeKind::Composite ? MathCompositeUnicode(n.a) : MathGlyphUnicode(n.aux - 1, n.a);
        if (cp == 0) cp = 0xFFFD;
        if (n.kind == MathNodeKind::Glyph && (n.flags & kGlyphOutline) && n.aux == kFontBold && DoubleStruck(cp) != 0) {
            cp = DoubleStruck(cp);
        }
        if (n.flags & kAtomNegated) {
            if (const uint32_t negated = NegatedRelation(cp)) {
                AppendUtf8(out, negated);
                return;
            }
        }
        const bool letter = italics_ && n.kind == MathNodeKind::Glyph && n.aux == kFontItalic &&
            (((cp | 0x20) >= 'a' && (cp | 0x20) <= 'z') || (cp >= 0x3B1 && cp <= 0x3F5));
        if (letter) out += kItalicRun;
        AppendUtf8(out, cp);
        Negate(n, out);
        if (letter) out += kRunEnd;
    }

    static void Trim(std::string& out) {
        while (!out.empty() && out.back() == ' ') out.pop_back();
    }

    // The list at `head` with a combining mark on it if it is one letter: over several the mark
    // would sit on the last alone.
    void Marked(uint16_t head, const char* mark, std::string& out) {
        std::string base;
        const bool italics = italics_;
        italics_ = false;
        List(head, base);
        italics_ = italics;
        size_t end = 0;
        if (!base.empty()) Next(base, end);
        out += base;
        if (end == base.size() && !base.empty()) out += mark;
    }

    // What stands in a fraction or under a root: in brackets if it is a sum or, but for a numerator
    // (`product`), more than one letter or number: "n(n + 1)/2", "1/(2a)".
    void Term(uint16_t head, bool product, std::string& out) {
        std::string term;
        List(head, term);
        Trim(term);
        bool plain = !term.empty();
        int depth = 0;
        size_t atoms = 0;
        bool lastDigit = false;
        for (size_t at = 0; at < term.size();) {
            const uint32_t cp = Next(term, at);
            if (cp == static_cast<unsigned char>(kRaisedRun) || cp == static_cast<unsigned char>(kLoweredRun)) at = std::min(term.find(kRunEnd, at), term.size());
            if (cp >= static_cast<unsigned char>(kItalicRun) && cp <= static_cast<unsigned char>(kRunEnd)) continue;
            if (cp == '(') depth++;
            if (cp == ')') depth--;
            if (cp == ' ' && depth == 0) plain = false;
            const bool digit = (cp >= '0' && cp <= '9') || cp == '.';
            const bool mark = (cp >= 0x300 && cp < 0x370) || (cp >= 0x20D0 && cp < 0x2100) || cp == 0x2032 ||
                Lowered(cp);   // goes with the character before it
            if (!mark && !(digit && atoms > 0 && lastDigit)) atoms++;
            lastDigit = digit;
        }
        const bool differential = (runs_ ? atoms == 2 : term.size() == 2) && term[term[0] == kItalicRun ? 1 : 0] == 'd';   // dx
        if (plain && (product || differential || atoms <= 1)) out += term;
        else out.append(1, '(').append(term).append(1, ')');
    }

    // Whether `cp` is one of Superscript's or Subscript's.
    static bool Lowered(uint32_t cp) {
        return (cp >= 0x2070 && cp <= 0x209C) || (cp >= 0x1D40 && cp <= 0x1D65) || cp == 0xB9 || cp == 0xB2 || cp == 0xB3 || cp == 0x2C7C;
    }

    using Shift = uint32_t (*)(uint32_t);

    void Script(uint16_t head, char mark, Shift shift, std::string& out) {
        if (head == 0) return;
        std::string text;
        const bool runs = runs_;
        const bool italics = italics_;
        runs_ = italics_ = false;
        List(head, text);
        runs_ = runs;
        italics_ = italics;
        Trim(text);
        if (runs && !text.empty()) {
            out += mark == '^' ? kRaisedRun : kLoweredRun;
            out += text;
            out += kRunEnd;
            return;
        }
        Raised(text, mark, shift, out);
    }

    // `text` in raised or lowered characters where each has one ("x²", "n₋₁"), else after `mark`.
    static void Raised(const std::string& text, char mark, Shift shift, std::string& out) {
        if (text.empty()) return;
        std::string raised;
        size_t characters = 0;
        for (size_t at = 0; at < text.size();) {
            const uint32_t cp = Next(text, at);
            characters++;
            if (cp == ' ') continue;
            const uint32_t to = shift(cp);
            if (to == 0) {
                raised.clear();
                break;
            }
            AppendUtf8(raised, to);
        }
        if (!raised.empty()) {
            out += raised;
            return;
        }
        size_t first = 0;
        Next(text, first);
        out += mark;
        if (first == text.size()) out += text;
        else out.append(1, '(').append(text).append(1, ')');
    }

    // Rows after "; ", their cells after ", ".
    void Array(const MathNode& n, std::string& out) {
        out += DelimiterText(n.a & 0xFF);
        for (uint16_t row = n.child[0]; row != 0; row = N(row).next) {
            if (row != n.child[0]) out += "; ";
            for (uint16_t cell = N(row).child[0]; cell != 0; cell = N(cell).next) {
                if (cell != N(row).child[0]) out += (n.aux & kArrayAligned) ? " " : ", ";
                List(N(cell).child[0], out);
                Trim(out);
            }
        }
        out += DelimiterText(n.a >> 8);
    }

    const MathParseResult& p_;
    bool runs_;
    bool italics_;
};

} // namespace

void AppendPlainMath(std::string& out, std::string_view tex) {
    MathParseResult parsed;
    ParseMath(tex, false, true, parsed);
    size_t number = 0;
    AppendPlainMath(out, tex, parsed, number);
}

void AppendPlainMath(std::string& out, std::string_view tex, const MathParseResult& parsed, size_t& number) {
    std::string text;
    size_t tag = 0;
    if (!parsed.sourceFallback && parsed.root != 0) text = Writer(parsed).Formula(&tag);
    number = out.size() + (text.empty() ? tex.size() : std::min(tag, text.size()));
    if (text.empty()) out += tex;
    else out += text;
}

void AppendMathRuns(std::vector<MathRun>& out, std::string_view tex) {
    MathParseResult parsed;
    ParseMath(tex, false, true, parsed);
    std::string text;
    if (!parsed.sourceFallback && parsed.root != 0) text = Writer(parsed, true).Formula();
    if (text.empty()) {
        out.push_back({ std::string(tex) });
        return;
    }
    for (size_t at = 0; at < text.size();) {
        const char mark = text[at];
        MathRun run;
        if (mark == kItalicRun || mark == kRaisedRun || mark == kLoweredRun) {
            run.italic = mark == kItalicRun;
            run.script = mark == kRaisedRun ? 1 : mark == kLoweredRun ? 2 : 0;
            at++;
        }
        const size_t end = std::min(text.find_first_of("\x11\x12\x13\x14", at), text.size());
        run.text = text.substr(at, end - at);
        at = end < text.size() && text[end] == kRunEnd ? end + 1 : end;
        if (run.text.empty()) continue;
        if (!out.empty() && out.back().italic == run.italic && out.back().script == run.script) out.back().text += run.text;
        else out.push_back(std::move(run));
    }
}

std::string PlainText(std::string_view text) {
    std::string plain;
    plain.reserve(text.size());
    ForEachMathTextSegment(text, [&](std::string_view segment, bool isMath) {
        if (!isMath) plain += segment;
        else if (segment[0] == kEmojiMark) plain += TypedText(segment);
        else if (segment[0] != kNoteMark) AppendPlainMath(plain, segment);
    });
    return plain;
}

std::string TypedText(std::string_view text) {
    const InlinePictures* const pictures = CurrentPictures();
    if (pictures == nullptr) return std::string(text);
    std::string typed;
    for (size_t at = 0;;) {
        const size_t mark = std::min(text.find(kEmojiMark, at), text.size());
        // In heading text a mark is between the bytes that hold a formula.
        const bool held = mark > at && mark < text.size() && text[mark - 1] == kMathTextOpen;
        typed += text.substr(at, mark - at - (held ? 1 : 0));
        if (mark == text.size()) return typed;
        at = mark + 1;
        while (at < text.size() && text[at] >= '\x0E' && text[at] <= '\x17') at++;
        typed += pictures->TextOf(text.substr(mark, at - mark));
        if (held && at < text.size() && text[at] == kMathTextClose) at++;
    }
}

std::string WithMarksIn(std::string_view text, char open, char close) {
    std::string out;
    for (size_t at = 0; at < text.size();) {
        size_t end = text[at] == '$' ? EmojiMarkEnd(text, at) : 0;
        if (end != 0) {
            // One of a formula, which is its TeX here.
            out += open;
            out += text.substr(at + 1, end - at - 2);
            out += close;
            at = end;
            continue;
        }
        end = at + 1;
        if (text[at] == kEmojiMark) {
            while (end < text.size() && text[end] >= '\x0E' && text[end] <= '\x17') end++;
            out += open;
            out += text.substr(at, end - at);
            out += close;
        } else {
            out += text[at];
        }
        at = end;
    }
    return out;
}

} // namespace TinyPdf::Internal
