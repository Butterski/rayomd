// SPDX-License-Identifier: Apache-2.0

#include "omml.h"

#include "math_layout.h"
#include "math_parser.h"
#include "xml_text.h"

#include <cstdint>

namespace TinyPdf::Internal {
namespace {

constexpr uint8_t kFontItalic = 2;
constexpr uint8_t kFontBold = 3;
constexpr uint8_t kFontBoldItalic = 4;
constexpr uint8_t kFontSymbol = 5;

// U+200B: what an argument that holds nothing gets, so that Word draws no dashed box and
// LibreOffice no "<?>"; kept with xml:space, as LibreOffice trims U+2000 to U+200B otherwise.
constexpr char kZeroWidthSpace[] = "\xE2\x80\x8B";
constexpr char kEmptyArgument[] = "<m:r><m:t xml:space=\"preserve\">\xE2\x80\x8B</m:t></m:r>";

// MathDelimiter as text; kDelimNone empty.
constexpr const char* kDelimiterText[kDelimCount] = {
    "", "(", ")", "[", "]", "{", "}", "|", "\xE2\x80\x96", "\xE2\x9F\xA8", "\xE2\x9F\xA9", "\xE2\x8C\x8A",
    "\xE2\x8C\x8B", "\xE2\x8C\x88", "\xE2\x8C\x89", "/", "\\", "\xE2\x86\x91", "\xE2\x86\x93", "\xE2\x86\x95",
    "\xE2\x87\x91", "\xE2\x87\x93", "\xE2\x87\x95"};

// MathAccent as the combining characters LibreOffice's import knows (hat, check, tilde, acute,
// grave, dot, two dots, breve, bar, ring, vector, three dots, wide hat, wide tilde).
constexpr const char* kAccentText[kAccentCount] = {
    "\xCC\x82", "\xCC\x8C", "\xCC\x83", "\xCC\x81", "\xCC\x80", "\xCC\x87", "\xCC\x88",
    "\xCC\x86", "\xCC\x85", "\xCC\x8A", "\xE2\x83\x97", "\xE2\x83\x9B", "\xCC\x82", "\xCC\x83"};

const char* DelimiterText(unsigned delimiter) {
    return delimiter < kDelimCount ? kDelimiterText[delimiter] : "";
}

// `cp` as UTF-8 into `bytes`; returns its length.
size_t EncodeUtf8(uint32_t cp, char* bytes) {
    if (cp < 0x80) {
        bytes[0] = static_cast<char>(cp);
        return 1;
    }
    if (cp < 0x800) {
        bytes[0] = static_cast<char>(0xC0 | (cp >> 6));
        bytes[1] = static_cast<char>(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        bytes[0] = static_cast<char>(0xE0 | (cp >> 12));
        bytes[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        bytes[2] = static_cast<char>(0x80 | (cp & 0x3F));
        return 3;
    }
    bytes[0] = static_cast<char>(0xF0 | (cp >> 18));
    bytes[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    bytes[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    bytes[3] = static_cast<char>(0x80 | (cp & 0x3F));
    return 4;
}

void AppendUtf8(std::string& out, uint32_t cp) {
    char bytes[4];
    out.append(bytes, EncodeUtf8(cp, bytes));
}

// A Latin or Greek letter: Office Math sets them in italic unless a run says otherwise.
bool IsLetter(uint32_t cp) {
    return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= 0x391 && cp <= 0x3A9) ||
        (cp >= 0x3B1 && cp <= 0x3C9) || cp == 0x3D1 || cp == 0x3D5 || cp == 0x3D6 || cp == 0x3F0 || cp == 0x3F1 ||
        cp == 0x3F5;
}

// The n-ary operators LibreOffice reads as such: ∫ ∬ ∭ ∮ ∯ ∰ ∏ ∐ ∑. Others keep their scripts.
bool IsNary(uint32_t cp) {
    return (cp >= 0x222B && cp <= 0x2230) || cp == 0x220F || cp == 0x2210 || cp == 0x2211;
}

// How a run is set: m:scr and m:sty in math, or m:nor (text in the text font) with bold and italic.
enum : uint8_t { kStyDefault, kStyPlain, kStyBold, kStyBoldItalic };
enum : uint8_t { kScrNone, kScrDoubleStruck, kScrScript };

struct RunStyle {
    uint8_t sty = kStyDefault;
    uint8_t scr = kScrNone;
    bool normal = false;
    bool bold = false;
    bool italic = false;

    bool operator==(const RunStyle& other) const {
        return sty == other.sty && scr == other.scr && normal == other.normal && bold == other.bold &&
            italic == other.italic;
    }
};

RunStyle Normal(bool bold = false, bool italic = false) {
    RunStyle style;
    style.normal = true;
    style.bold = bold;
    style.italic = italic;
    return style;
}

// One formula's OMML: the nodes of its parse in order, characters of one style in one m:r.
class Writer {
public:
    Writer(const MathParseResult& parsed, std::string& out) : p_(parsed), out_(out) {}

    void Formula(bool display) {
        List(p_.root, display);
        if (p_.tag) Tag(p_.tag, p_.tagParens);
        Flush();
    }

private:
    const MathNode& N(uint16_t index) const { return p_.nodes[index]; }
    std::string_view Bytes(const MathNode& n) const {
        return n.a < p_.text.size() ? std::string_view(p_.text).substr(n.a, n.b) : std::string_view();
    }

    // ---- runs ---------------------------------------------------------------------------------
    void Text(std::string_view utf8, const RunStyle& style) {
        if (utf8.empty()) return;
        if (!open_ || !(style == style_)) {
            Flush();
            open_ = true;
            style_ = style;
        }
        text_.append(utf8.data(), utf8.size());
    }

    void Char(uint32_t cp, const RunStyle& style) {
        char bytes[4];
        Text(std::string_view(bytes, EncodeUtf8(cp, bytes)), style);
    }

    void Flush() {
        if (!open_) return;
        open_ = false;
        Lit(out_, "<m:r>");
        if (style_.normal) {
            Lit(out_, "<m:rPr><m:nor/></m:rPr>");
            if (style_.bold || style_.italic) {
                Lit(out_, "<w:rPr>");
                if (style_.bold) Lit(out_, "<w:b/>");
                if (style_.italic) Lit(out_, "<w:i/>");
                Lit(out_, "</w:rPr>");
            }
        } else if (style_.sty != kStyDefault || style_.scr != kScrNone) {
            Lit(out_, "<m:rPr>");
            if (style_.scr == kScrDoubleStruck) Lit(out_, "<m:scr m:val=\"double-struck\"/>");
            else if (style_.scr == kScrScript) Lit(out_, "<m:scr m:val=\"script\"/>");
            if (style_.sty == kStyPlain) Lit(out_, "<m:sty m:val=\"p\"/>");
            else if (style_.sty == kStyBold) Lit(out_, "<m:sty m:val=\"b\"/>");
            else if (style_.sty == kStyBoldItalic) Lit(out_, "<m:sty m:val=\"bi\"/>");
            Lit(out_, "</m:rPr>");
        }
        // Spaces kept: ASCII ones of text, and U+2000 to U+203F (the spaces and U+200B), which
        // LibreOffice trims as white space otherwise.
        if (text_.find(' ') != std::string::npos || text_.find("\xE2\x80") != std::string::npos) {
            Lit(out_, "<m:t xml:space=\"preserve\">");
        } else {
            Lit(out_, "<m:t>");
        }
        AppendXmlText(out_, text_);
        Lit(out_, "</m:t></m:r>");
        text_.clear();
    }

    // Markup: what a run held so far goes first.
    template <size_t Size>
    void Put(const char (&literal)[Size]) {
        Flush();
        Lit(out_, literal);
    }

    // The list at `head` into an element already open; U+200B when it writes nothing.
    void Fill(uint16_t head, bool display) {
        Flush();
        const size_t mark = out_.size();
        List(head, display);
        Flush();
        if (out_.size() == mark) Lit(out_, kEmptyArgument);
    }

    template <size_t Open, size_t Close>
    void Arg(const char (&open)[Open], uint16_t head, bool display, const char (&close)[Close]) {
        Put(open);
        Fill(head, display);
        Lit(out_, close);
    }

    // An m:e of nothing: a matrix cell a row lacks, an equation array without rows.
    void EmptyCell() {
        Lit(out_, "<m:e>");
        Lit(out_, kEmptyArgument);
        Lit(out_, "</m:e>");
    }

    // ---- lists --------------------------------------------------------------------------------
    // A list's items in order, up to stop_ (the closing bar of the pair being written). A bar
    // (| or ‖, an ordinary or opening one) and the next bar of the same kind in the list are an
    // m:d: TeX's |x| is two bars, which LibreOffice would read as its "or" without operands.
    void List(uint16_t head, bool display) {
        for (uint16_t at = head; at != 0 && at != stop_;) {
            const uint32_t bar = BarChar(at);
            if (bar != 0 && (N(at).cls == MathClass::Ord || N(at).cls == MathClass::Open)) {
                uint16_t close = N(at).next;
                while (close != 0 && close != stop_ &&
                       !(BarChar(close) == bar && (N(close).cls == MathClass::Ord || N(close).cls == MathClass::Close))) {
                    close = N(close).next;
                }
                if (close != 0 && close != stop_) {
                    const char* text = bar == '|' ? "|" : "\xE2\x80\x96";
                    OpenDelimiterChars(text, text);
                    Lit(out_, "<m:e>");
                    const size_t mark = out_.size();
                    const uint16_t saved = stop_;
                    stop_ = close;
                    List(N(at).next, display);
                    stop_ = saved;
                    Flush();
                    if (out_.size() == mark) Lit(out_, kEmptyArgument);
                    Lit(out_, "</m:e></m:d>");
                    at = N(close).next;
                    continue;
                }
            }
            at = Item(at, display);
        }
    }

    // The character of a bar (| or ‖: a glyph, or a delimiter used bare or \big), else 0.
    uint32_t BarChar(uint16_t at) const {
        const MathNode& n = N(at);
        if (n.flags & kAtomNegated) return 0;
        if (n.kind == MathNodeKind::SizedDelim) return n.a == kDelimVert ? '|' : n.a == kDelimDblVert ? 0x2016 : 0;
        if (n.kind != MathNodeKind::Glyph) return 0;
        const uint32_t cp = MathGlyphUnicode(n.aux - 1, n.a);
        return cp == '|' || cp == 0x2016 ? cp : 0;
    }

    // Writes the item at `at`; returns the sibling after it and after what it took as its argument
    // (an n-ary operator's or a function's). A style switch changes `display` for those after it.
    uint16_t Item(uint16_t at, bool& display) {
        const MathNode& n = N(at);
        switch (n.kind) {
        case MathNodeKind::Glyph:
        case MathNodeKind::Composite:
            Symbol(n);
            break;
        case MathNodeKind::TextRun:
            RunText(n, PlainStyle(n.aux));
            break;
        case MathNodeKind::Fallback:
            Text(Bytes(n), RunStyle());
            break;
        case MathNodeKind::Space:
            Space(n);
            break;
        case MathNodeKind::Style:
            display = n.aux == 0;
            break;
        case MathNodeKind::Group:
            // An empty group is TeX's empty atom ({}=, {}^2): U+200B, an operand LibreOffice keeps.
            if (n.child[0] == 0) Text(kZeroWidthSpace, RunStyle());
            else List(n.child[0], display);
            Negation(n);
            break;
        case MathNodeKind::Scripts: {
            const uint32_t op = NaryChar(n.child[0]);
            if (op != 0 && n.aux == 0) return Nary(at, op, display);
            if (n.child[0] != 0 && N(n.child[0]).kind == MathNodeKind::OpName) return Function(at, display);
            ScriptsOf(n, display);
            break;
        }
        case MathNodeKind::OpName:
            return Function(at, display);
        case MathNodeKind::Fraction:
            Fraction(n, display);
            break;
        case MathNodeKind::Radical:
            Put("<m:rad>");
            if (n.child[1] == 0) Put("<m:radPr><m:degHide m:val=\"1\"/></m:radPr><m:deg/>");
            else Arg("<m:deg>", n.child[1], false, "</m:deg>");
            Arg("<m:e>", n.child[0], display, "</m:e></m:rad>");
            break;
        case MathNodeKind::LeftRight:
            Delimited(n, display);
            break;
        case MathNodeKind::Middle:
        case MathNodeKind::SizedDelim:
            Text(DelimiterText(n.a), RunStyle());
            break;
        case MathNodeKind::Accent:
            Put("<m:acc><m:accPr><m:chr m:val=\"");
            out_ += kAccentText[n.aux < kAccentCount ? n.aux : 0];
            Lit(out_, "\"/></m:accPr>");
            Arg("<m:e>", n.child[0], display, "</m:e></m:acc>");
            break;
        case MathNodeKind::OverUnder:
            OverUnder(n, display);
            break;
        case MathNodeKind::Stack:
            Stack(n, display);
            break;
        case MathNodeKind::Enclose:
            Enclose(n, display);
            break;
        case MathNodeKind::Phantom:
            Put("<m:phant><m:phantPr><m:show m:val=\"0\"/>");
            if (n.aux == kPhantomHeight) Lit(out_, "<m:zeroWid m:val=\"1\"/>");
            else if (n.aux == kPhantomWidth) Lit(out_, "<m:zeroAsc m:val=\"1\"/><m:zeroDesc m:val=\"1\"/>");
            Lit(out_, "</m:phantPr>");
            Arg("<m:e>", n.child[0], display, "</m:e></m:phant>");
            break;
        case MathNodeKind::Text:
            TextList(n.child[0], display);
            break;
        case MathNodeKind::Array:
            Array(n, display);
            break;
        default:   // Null; Row, Cell and Col only inside an Array
            break;
        }
        return n.next;
    }

    // ---- characters ---------------------------------------------------------------------------
    // A glyph's or a composite's character in the style its face, variant and flags give.
    void Symbol(const MathNode& n) {
        uint32_t cp = n.kind == MathNodeKind::Composite ? MathCompositeUnicode(n.a) : MathGlyphUnicode(n.aux - 1, n.a);
        if (cp == 0) cp = 0xFFFD;
        RunStyle style;
        if (n.kind == MathNodeKind::Composite) {
            if (n.flags & kGlyphHeavy) style.sty = kStyBold;
        } else if (n.flags & kGlyphOutline) {   // \mathbb: outlined Bold, \mathcal: outlined BoldItalic
            style.scr = n.aux == kFontBoldItalic ? kScrScript : kScrDoubleStruck;
            style.sty = kStyPlain;
        } else {
            const bool bold = n.aux == kFontBold || n.aux == kFontBoldItalic || (n.flags & kGlyphHeavy) != 0;
            const bool italic = n.aux == kFontItalic || n.aux == kFontBoldItalic ||
                (n.aux == kFontSymbol && (n.flags & kGlyphSlant) != 0);
            if (IsLetter(cp)) style.sty = italic ? (bold ? kStyBoldItalic : kStyDefault) : (bold ? kStyBold : kStyPlain);
            else if (bold) style.sty = kStyBold;
        }
        if ((n.flags & kAtomNegated) && Negated(cp) != 0) {
            Char(Negated(cp), style);
            return;
        }
        if (cp == '|' && n.cls == MathClass::Rel) cp = 0x2223;   // \mid: the divides bar, a relation
        Char(cp, style);
        Negation(n);
    }

    // The negated form Unicode has of a relation (≰ of ≤), 0 for none.
    static uint32_t Negated(uint32_t cp) {
        static constexpr uint32_t kPairs[][2] = {
            {'<', 0x226E}, {'=', 0x2260}, {'>', 0x226F}, {0x2203, 0x2204}, {0x2208, 0x2209}, {0x220B, 0x220C},
            {0x2223, 0x2224}, {0x2225, 0x2226}, {0x223C, 0x2241}, {0x2243, 0x2244}, {0x2245, 0x2247},
            {0x2248, 0x2249}, {0x2261, 0x2262}, {0x2264, 0x2270}, {0x2265, 0x2271}, {0x2272, 0x2274},
            {0x2273, 0x2275}, {0x227A, 0x2280}, {0x227B, 0x2281}, {0x2282, 0x2284}, {0x2283, 0x2285},
            {0x2286, 0x2288}, {0x2287, 0x2289}, {0x22A2, 0x22AC}, {0x22A8, 0x22AD}};
        for (const auto& pair : kPairs)
            if (pair[0] == cp) return pair[1];
        return 0;
    }

    // \not over what has no negated character: a long solidus over what came before.
    void Negation(const MathNode& n) {
        if (!(n.flags & kAtomNegated)) return;
        if (open_) text_ += "\xCC\xB8";
        else Text("\xCC\xB8", RunStyle());
    }

    // Operator names and text of a face (TextRun bytes are its codes).
    static RunStyle PlainStyle(uint8_t font) {
        RunStyle style;
        style.sty = font == kFontBold || font == kFontBoldItalic ? kStyBold : kStyPlain;
        return style;
    }

    void RunText(const MathNode& n, const RunStyle& style) {
        for (const char c : Bytes(n)) {
            const uint32_t cp = MathGlyphUnicode(n.aux - 1, static_cast<unsigned char>(c));
            Char(cp != 0 ? cp : 0xFFFD, style);
        }
    }

    // TeX's spaces (1/1000 em, or 1/100 point, about the same at the text's size) as the Unicode
    // spaces Office Math keeps: em quads, then an en, three-per-em, four-per-em or thin space.
    void Space(const MathNode& n) {
        int width = static_cast<int16_t>(n.a);
        for (; width >= 875; width -= 1000) Text("\xE2\x80\x81", RunStyle());
        if (width >= 375) Text("\xE2\x80\x82", RunStyle());
        else if (width >= 250) Text("\xE2\x80\x84", RunStyle());
        else if (width >= 195) Text("\xE2\x80\x85", RunStyle());
        else if (width >= 60) Text("\xE2\x80\x89", RunStyle());
    }

    // \text and \tag: text in the text font; math in it ($..$ inside \text) as math.
    void TextList(uint16_t head, bool display) {
        for (uint16_t at = head; at != 0;) {
            const MathNode& n = N(at);
            if (n.kind == MathNodeKind::TextRun) {
                RunText(n, Normal(n.aux == kFontBold || n.aux == kFontBoldItalic,
                                  n.aux == kFontItalic || n.aux == kFontBoldItalic));
            } else if (n.kind == MathNodeKind::Fallback) {
                Text(Bytes(n), Normal());
            } else if (n.kind == MathNodeKind::Space) {
                Text(" ", Normal());
            } else {
                at = Item(at, display);
                continue;
            }
            at = n.next;
        }
    }

    // The formula's \tag after two em quads, in parentheses unless \tag*.
    void Tag(uint16_t head, bool parens) {
        Text("\xE2\x80\x81\xE2\x80\x81", RunStyle());
        if (parens) Text("(", Normal());
        TextList(head, false);
        if (parens) Text(")", Normal());
    }

    // ---- scripts, n-ary operators, functions ------------------------------------------------
    // The n-ary character of a Scripts node's base: a glyph or composite LibreOffice reads as one.
    uint32_t NaryChar(uint16_t base) const {
        if (base == 0) return 0;
        const MathNode& n = N(base);
        uint32_t cp = 0;
        if (n.kind == MathNodeKind::Glyph) cp = MathGlyphUnicode(n.aux - 1, n.a);
        else if (n.kind == MathNodeKind::Composite) cp = MathCompositeUnicode(n.a);
        return IsNary(cp) ? cp : 0;
    }

    // Whether the item at `at` can be an operator's argument (m:e): no relation, binary operator,
    // punctuation, closing delimiter or space.
    bool TakesArgument(uint16_t at) const {
        if (at == 0 || at == stop_) return false;
        const MathNode& n = N(at);
        if (n.kind == MathNodeKind::Space || n.kind == MathNodeKind::Style || n.kind == MathNodeKind::Middle ||
            n.kind == MathNodeKind::Null) {
            return false;
        }
        return n.cls != MathClass::Bin && n.cls != MathClass::Rel && n.cls != MathClass::Punct &&
            n.cls != MathClass::Close && n.cls != MathClass::None;
    }

    // Limits above and below: TeX's \limits, or display style for an operator that has them there.
    bool Limits(const MathNode& n, bool display) const {
        return n.a == kLimitsOn || (n.a == kLimitsDefault && (n.flags & kOpDisplayLimits) != 0 && display);
    }

    // A Scripts node: limits as m:limLow and m:limUpp, else m:sSub, m:sSup, m:sSubSup; primes
    // first in the superscript.
    void ScriptsOf(const MathNode& n, bool display) {
        const uint16_t base = n.child[0], sub = n.child[1], sup = n.child[2];
        const int primes = n.aux;
        if (sub == 0 && sup == 0 && primes == 0) {
            List(base, display);
            return;
        }
        if (Limits(n, display) && primes == 0) {
            if (sup) Put("<m:limUpp><m:e>");
            if (sub) Put("<m:limLow><m:e>");
            Fill(base, display);
            if (sub) {
                Lit(out_, "</m:e>");
                Arg("<m:lim>", sub, false, "</m:lim></m:limLow>");
            }
            if (sup) {
                Lit(out_, "</m:e>");
                Arg("<m:lim>", sup, false, "</m:lim></m:limUpp>");
            }
            return;
        }
        const bool super = sup != 0 || primes > 0;
        if (sub && super) Put("<m:sSubSup><m:e>");
        else if (sub) Put("<m:sSub><m:e>");
        else Put("<m:sSup><m:e>");
        Fill(base, display);
        Lit(out_, "</m:e>");
        if (sub) Arg("<m:sub>", sub, false, "</m:sub>");
        if (super) {
            Put("<m:sup>");
            for (int k = 0; k < primes; k++) Text("\xE2\x80\xB2", RunStyle());
            Fill(sup, false);
            Lit(out_, "</m:sup>");
        }
        out_ += sub && super ? "</m:sSubSup>" : sub ? "</m:sSub>" : "</m:sSup>";
    }

    // ∑ ∫ ... with scripts: m:nary, its argument the next item, as Pandoc writes it.
    uint16_t Nary(uint16_t at, uint32_t op, bool display) {
        const MathNode& n = N(at);
        Put("<m:nary><m:naryPr><m:chr m:val=\"");
        AppendUtf8(out_, op);
        Lit(out_, Limits(n, display) ? "\"/><m:limLoc m:val=\"undOvr\"/>" : "\"/><m:limLoc m:val=\"subSup\"/>");
        if (n.child[1] == 0) Lit(out_, "<m:subHide m:val=\"1\"/>");
        if (n.child[2] == 0) Lit(out_, "<m:supHide m:val=\"1\"/>");
        Lit(out_, "</m:naryPr>");
        if (n.child[1] != 0) Arg("<m:sub>", n.child[1], false, "</m:sub>");
        else Lit(out_, "<m:sub/>");
        if (n.child[2] != 0) Arg("<m:sup>", n.child[2], false, "</m:sup>");
        else Lit(out_, "<m:sup/>");
        return Argument(n.next, display, "</m:nary>");
    }

    // An operator name (or one with scripts) and the item after it as m:func; without an item it
    // can take, the name alone.
    uint16_t Function(uint16_t at, bool display) {
        const MathNode& n = N(at);
        const bool func = TakesArgument(n.next) && taken_ < kMaxTaken;
        if (func) Put("<m:func><m:fName>");
        if (n.kind == MathNodeKind::Scripts) {
            ScriptsOf(n, display);
        } else {
            List(n.child[0], display);
            Negation(n);
        }
        if (!func) return n.next;
        Flush();
        if (EndsWith("<m:fName>")) Lit(out_, kEmptyArgument);
        Lit(out_, "</m:fName>");
        return Argument(n.next, display, "</m:func>");
    }

    // m:e of the item at `next` (U+200B when it cannot take it) and `close`; the sibling after.
    // Arguments nest (∑∑∑, \sin\sin x) only kMaxTaken deep, so the writer's depth stays bounded
    // by the parser's nesting, not by a list's length.
    template <size_t Size>
    uint16_t Argument(uint16_t next, bool display, const char (&close)[Size]) {
        Put("<m:e>");
        const size_t mark = out_.size();
        if (TakesArgument(next) && taken_ < kMaxTaken) {
            taken_++;
            next = Item(next, display);
            taken_--;
        }
        Flush();
        if (out_.size() == mark) Lit(out_, kEmptyArgument);
        Lit(out_, "</m:e>");
        Lit(out_, close);
        return next;
    }

    bool EndsWith(std::string_view tail) const {
        return out_.size() >= tail.size() && std::string_view(out_).substr(out_.size() - tail.size()) == tail;
    }

    // ---- structures ---------------------------------------------------------------------------
    // m:d's start: its delimiters (empty for none), and its separator when it has one.
    void OpenDelimiters(unsigned left, unsigned right, const char* separator = nullptr) {
        OpenDelimiterChars(DelimiterText(left), DelimiterText(right), separator);
    }

    void OpenDelimiterChars(const char* left, const char* right, const char* separator = nullptr) {
        Put("<m:d><m:dPr><m:begChr m:val=\"");
        out_ += left;
        Lit(out_, "\"/>");
        if (separator != nullptr) {
            Lit(out_, "<m:sepChr m:val=\"");
            out_ += separator;
            Lit(out_, "\"/>");
        }
        Lit(out_, "<m:endChr m:val=\"");
        out_ += right;
        Lit(out_, "\"/></m:dPr>");
    }

    void Fraction(const MathNode& n, bool display) {
        const bool delimited = n.a != kDelimNone || n.b != kDelimNone;   // \binom
        if (delimited) {
            OpenDelimiters(n.a, n.b);
            Lit(out_, "<m:e>");
        }
        Put("<m:f>");
        if (!(n.flags & kFractionBar)) Lit(out_, "<m:fPr><m:type m:val=\"noBar\"/></m:fPr>");
        const bool inner = display && (n.flags & kFractionDisplay) != 0;
        Arg("<m:num>", n.child[0], inner, "</m:num>");
        Arg("<m:den>", n.child[1], inner, "</m:den></m:f>");
        if (delimited) Lit(out_, "</m:e></m:d>");
    }

    // \left ... \middle ... \right: m:d, the parts between \middle an m:e each when all \middle
    // delimiters are one (m:sepChr); mixed ones stay characters (m:d has one separator).
    void Delimited(const MathNode& n, bool display) {
        int middle = -1;
        bool mixed = false;
        for (uint16_t at = n.child[0]; at != 0; at = N(at).next) {
            if (N(at).kind != MathNodeKind::Middle) continue;
            if (middle < 0) middle = N(at).a;
            else if (middle != N(at).a) mixed = true;
        }
        if (middle < 0 || mixed) {
            OpenDelimiters(n.a, n.b);
            Arg("<m:e>", n.child[0], display, "</m:e></m:d>");
            return;
        }
        OpenDelimiters(n.a, n.b, DelimiterText(static_cast<unsigned>(middle)));
        for (uint16_t at = n.child[0];;) {
            Lit(out_, "<m:e>");
            const size_t mark = out_.size();
            bool partDisplay = display;
            while (at != 0 && N(at).kind != MathNodeKind::Middle) at = Item(at, partDisplay);
            Flush();
            if (out_.size() == mark) Lit(out_, kEmptyArgument);
            Lit(out_, "</m:e>");
            if (at == 0) break;
            at = N(at).next;
        }
        Lit(out_, "</m:d>");
    }

    void OverUnder(const MathNode& n, bool display) {
        switch (n.aux) {
        case kOverLine:
        case kUnderLine:
            Put(n.aux == kOverLine ? "<m:bar><m:barPr><m:pos m:val=\"top\"/></m:barPr>"
                                   : "<m:bar><m:barPr><m:pos m:val=\"bot\"/></m:barPr>");
            Arg("<m:e>", n.child[0], display, "</m:e></m:bar>");
            return;
        case kOverRightArrow:
        case kOverLeftArrow:
        case kOverLeftRightArrow:
            Put("<m:acc><m:accPr><m:chr m:val=\"");
            Lit(out_, n.aux == kOverRightArrow ? "\xE2\x86\x92" : n.aux == kOverLeftArrow ? "\xE2\x86\x90" : "\xE2\x86\x94");
            Lit(out_, "\"/></m:accPr>");
            Arg("<m:e>", n.child[0], display, "</m:e></m:acc>");
            return;
        case kOverBrace:
            Put("<m:groupChr><m:groupChrPr><m:chr m:val=\"\xE2\x8F\x9E\"/><m:pos m:val=\"top\"/>"
                "<m:vertJc m:val=\"bot\"/></m:groupChrPr>");
            Arg("<m:e>", n.child[0], display, "</m:e></m:groupChr>");
            return;
        default:   // kUnderBrace
            Put("<m:groupChr><m:groupChrPr><m:chr m:val=\"\xE2\x8F\x9F\"/></m:groupChrPr>");
            Arg("<m:e>", n.child[0], display, "</m:e></m:groupChr>");
            return;
        }
    }

    // \overset, \underset, \stackrel, \xrightarrow: the base (or the arrow) with limits.
    void Stack(const MathNode& n, bool display) {
        const uint16_t over = n.child[1], under = n.child[2];
        if (over) Put("<m:limUpp><m:e>");
        if (under) Put("<m:limLow><m:e>");
        if (n.aux == kStackRightArrow || n.aux == kStackLeftArrow) {
            Text(n.aux == kStackRightArrow ? "\xE2\x86\x92" : "\xE2\x86\x90", RunStyle());
            Flush();
        } else {
            Fill(n.child[0], display);
        }
        if (under) {
            Lit(out_, "</m:e>");
            Arg("<m:lim>", under, false, "</m:lim></m:limLow>");
        }
        if (over) {
            Lit(out_, "</m:e>");
            Arg("<m:lim>", over, false, "</m:lim></m:limUpp>");
        }
    }

    // \boxed: m:borderBox; the cancels: a box without its sides, struck through.
    void Enclose(const MathNode& n, bool display) {
        if (n.aux == kEncloseBox) {
            Put("<m:borderBox>");
        } else {
            Put("<m:borderBox><m:borderBoxPr><m:hideTop m:val=\"1\"/><m:hideBot m:val=\"1\"/><m:hideLeft m:val=\"1\"/>"
                "<m:hideRight m:val=\"1\"/>");
            if (n.aux != kEncloseBCancel) Lit(out_, "<m:strikeBLTR m:val=\"1\"/>");
            if (n.aux != kEncloseCancel) Lit(out_, "<m:strikeTLBR m:val=\"1\"/>");
            Lit(out_, "</m:borderBoxPr>");
        }
        Arg("<m:e>", n.child[0], display, "</m:e></m:borderBox>");
    }

    // Environments: rows of one cell (gather, equation, multline, \substack's lines) as an equation
    // array (m:eqArr); rows of several (aligned, cases, matrices, arrays) as m:m with their columns'
    // alignment, as TeX's & would be Office Math's alignment mark in an equation array, which
    // LibreOffice shows as "∧" and an error. Delimiters around either as m:d.
    void Array(const MathNode& n, bool display) {
        const unsigned left = n.a & 0xFF, right = n.a >> 8;
        const bool delimited = left != kDelimNone || right != kDelimNone;
        const bool cellDisplay = display && (n.aux & kArrayStyleMask) == 0;
        bool single = (n.aux & (kArrayAligned | kArrayRowGap | kArrayCases)) != 0;
        for (uint16_t row = n.child[0]; row != 0 && single; row = N(row).next) {
            const uint16_t cell = N(row).child[0];
            single = cell == 0 || N(cell).next == 0;
        }
        if (delimited) {
            OpenDelimiters(left, right);
            Lit(out_, "<m:e>");
        }
        if (single) EquationArray(n, cellDisplay);
        else Matrix(n, cellDisplay);
        if (delimited) Lit(out_, "</m:e></m:d>");
    }

    void EquationArray(const MathNode& n, bool display) {
        Put("<m:eqArr>");
        bool any = false;
        for (uint16_t row = n.child[0]; row != 0; row = N(row).next) {
            any = true;
            Lit(out_, "<m:e>");
            const size_t mark = out_.size();
            if (N(row).child[0] != 0) List(N(N(row).child[0]).child[0], display);
            if (N(row).child[1] != 0) Tag(N(row).child[1], !(N(row).flags & kRowTagNoParens));
            Flush();
            if (out_.size() == mark) Lit(out_, kEmptyArgument);
            Lit(out_, "</m:e>");
        }
        if (!any) EmptyCell();
        Lit(out_, "</m:eqArr>");
    }

    // aligned's column pairs (right, left) join without a gap, the pairs two em quads apart; a
    // row's \tag goes into its last cell.
    void Matrix(const MathNode& n, bool display) {
        const bool pairs = (n.aux & kArrayAligned) != 0;
        int columns = 0;
        if (pairs) Put("<m:m><m:mPr><m:cGpRule m:val=\"3\"/><m:cGp m:val=\"0\"/><m:mcs>");
        else Put("<m:m><m:mPr><m:mcs>");
        for (uint16_t column = n.child[1]; column != 0; column = N(column).next) {
            columns++;
            Lit(out_, "<m:mc><m:mcPr><m:count m:val=\"1\"/><m:mcJc m:val=\"");
            out_ += N(column).aux == kColumnLeft ? "left" : N(column).aux == kColumnRight ? "right" : "center";
            Lit(out_, "\"/></m:mcPr></m:mc>");
        }
        if (columns == 0) {
            columns = 1;
            Lit(out_, "<m:mc><m:mcPr><m:count m:val=\"1\"/><m:mcJc m:val=\"center\"/></m:mcPr></m:mc>");
        }
        Lit(out_, "</m:mcs></m:mPr>");
        bool any = false;
        for (uint16_t row = n.child[0]; row != 0; row = N(row).next) {
            any = true;
            Lit(out_, "<m:mr>");
            const uint16_t tag = N(row).child[1];
            int written = 0;
            for (uint16_t cell = N(row).child[0]; cell != 0 && written < columns; cell = N(cell).next, written++) {
                Lit(out_, "<m:e>");
                const size_t mark = out_.size();
                if (pairs && written >= 2 && written % 2 == 0) Text("\xE2\x80\x81\xE2\x80\x81", RunStyle());
                List(N(cell).child[0], display);
                if (tag != 0 && (N(cell).next == 0 || written + 1 == columns)) Tag(tag, !(N(row).flags & kRowTagNoParens));
                Flush();
                if (out_.size() == mark) Lit(out_, kEmptyArgument);
                Lit(out_, "</m:e>");
            }
            for (; written < columns; written++) EmptyCell();
            Lit(out_, "</m:mr>");
        }
        if (!any) {
            Lit(out_, "<m:mr>");
            for (int k = 0; k < columns; k++) EmptyCell();
            Lit(out_, "</m:mr>");
        }
        Lit(out_, "</m:m>");
    }

    const MathParseResult& p_;
    std::string& out_;
    std::string text_;   // the open run's characters
    RunStyle style_;     // and its style
    bool open_ = false;
    static constexpr int kMaxTaken = 8;
    int taken_ = 0;        // arguments open around what is being written
    uint16_t stop_ = 0;    // the closing bar of the |...| being written: lists and arguments end there
};

} // namespace

bool AppendOmml(std::string& out, std::string_view tex, bool display, MathParseResult& parsed) {
    ParseMath(tex, display, true, parsed);
    if (parsed.sourceFallback || parsed.root == 0) return false;
    const size_t start = out.size();
    if (display) Lit(out, "<m:oMathPara><m:oMathParaPr><m:jc m:val=\"center\"/></m:oMathParaPr>");
    Lit(out, "<m:oMath>");
    const size_t body = out.size();
    Writer(parsed, out).Formula(display);
    if (out.size() == body) {
        out.resize(start);
        return false;
    }
    Lit(out, "</m:oMath>");
    if (display) Lit(out, "</m:oMathPara>");
    return true;
}

} // namespace TinyPdf::Internal
