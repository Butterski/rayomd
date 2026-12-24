// SPDX-License-Identifier: Apache-2.0

#include "mathml.h"

#include "math_layout.h"
#include "math_parser.h"
#include "math_text.h"
#include "xml_text.h"
#include "../common/exact_math.h"

#include <algorithm>
#include <cstdint>

namespace TinyPdf::Internal {
namespace {

using namespace std::string_view_literals;   // of a literal that is chosen, `const char*` has no length

// How LibreOffice Math 26.8 lays out what this unit writes, in em (its default format: Liberation
// Serif, 0.1 em between the terms of a row, scripts and limits at 0.6 of the size), measured on the
// size and the baseline it gives a formula object.
constexpr double kTextUp = 0.895, kTextDown = 0.218;       // a line of its text font
constexpr double kTextTop = 0.75, kTextBottom = 0.09;      // where scripts align with it
constexpr double kTextAxis = (kTextUp - kTextDown) / 2;    // its middle
constexpr double kGap = 0.1;                               // between terms
constexpr double kScript = 0.6, kScriptShift = 0.2;
constexpr double kAxis = 0.28, kHalfBar = 0.0725;          // a fraction's bar
constexpr double kSmallFraction = 0.7;                     // a fraction in text style, written so
constexpr double kTableAxis = 0.247, kRowGap = 0.082, kColumnGap = 0.9;
// The room a letter in italics takes, A to Z and a to z, in hundredths of an em: the advance and
// what leans out of it. Other characters take a little more than their advance.
constexpr uint8_t kItalicWidths[52] = {
    78, 69, 73, 82, 71, 73, 76, 89, 48, 57, 83, 63, 100, 83, 75, 70, 76, 71, 58, 67, 83, 76, 97, 78, 70, 66,
    54, 54, 51, 58, 50, 49, 57, 53, 30, 47, 54, 31, 75, 53, 55, 64, 55, 46, 46, 36, 52, 54, 75, 55, 64, 50};
constexpr double kLetterRoom = 0.06, kSymbolRoom = 0.025;

// The box of what was written: its width, its extent above and below the baseline, the lines
// scripts align with, how high its ink reaches (an accent stands over it) and its middle, without
// the scripts.
struct Box {
    double width = 0, up = 0, down = 0, top = kTextTop, bottom = kTextBottom, ink = 0, axis = kTextAxis;
};

Box TextBox(double width) {
    return { width, kTextUp, kTextDown, kTextTop, kTextBottom, 0.68, kTextAxis };
}

Box Scaled(Box box, double by) {
    for (double* side : { &box.width, &box.up, &box.down, &box.top, &box.bottom, &box.ink, &box.axis }) *side *= by;
    return box;
}

// \mathbb and \mathcal as Unicode's letters: the double-struck and script alphabets, whose holes
// are older characters of the BMP. Others stay what they are.
uint32_t StyledLetter(uint32_t cp, bool script) {
    static constexpr uint32_t kHoles[][3] = {   // letter, double-struck, script (0: in the alphabet)
        {'B', 0, 0x212C}, {'C', 0x2102, 0}, {'E', 0, 0x2130}, {'F', 0, 0x2131}, {'H', 0x210D, 0x210B},
        {'I', 0, 0x2110}, {'L', 0, 0x2112}, {'M', 0, 0x2133}, {'N', 0x2115, 0}, {'P', 0x2119, 0},
        {'Q', 0x211A, 0}, {'R', 0x211D, 0x211B}, {'Z', 0x2124, 0}, {'e', 0, 0x212F}, {'g', 0, 0x210A},
        {'o', 0, 0x2134}};
    for (const auto& hole : kHoles) {
        if (hole[0] == cp && hole[script ? 2 : 1] != 0) return hole[script ? 2 : 1];
    }
    if (cp >= 'A' && cp <= 'Z') return cp - 'A' + (script ? 0x1D49C : 0x1D538);
    if (cp >= 'a' && cp <= 'z') return cp - 'a' + (script ? 0x1D4B6 : 0x1D552);
    if (IsDigit(cp) && !script) return cp - '0' + 0x1D7D8;
    return cp;
}

// A symbol that stands for a thing (∞, ∅, ∂, ∇, ℏ, %, ...), an identifier in MathML; others are
// operators, which it spaces.
bool IsIdentifier(uint32_t cp) {
    return IsMathLetter(cp) || (cp >= 0x2100 && cp <= 0x214F) || (cp >= 0x25A0 && cp <= 0x26FF) || cp == 0x2202 ||
        cp == 0x2205 || cp == 0x2207 || cp == 0x221E || cp == 0x2220 || cp == '#' || cp == '$' || cp == '%' ||
        cp == '&' || cp == '@' || cp == '?' || cp == 0xB0 || cp == 0xFFFD;
}

// An operator TeX sets large, in StarMath with its advance; null for one it has no word for, which
// is written half as large again.
struct BigOperator {
    uint16_t cp;
    const char* star;
    double width, up, down, top, bottom;
};
constexpr BigOperator kBigOperators[] = {
    {0x2211, "sum {}", 1.354, 1.025, 0.354, 0.95, 0.185},   {0x220F, "prod {}", 1.488, 1.037, 0.342, 0.95, 0.185},
    {0x2210, "coprod {}", 1.504, 1.025, 0.354, 0.95, 0.185}, {0x222B, "int {}", 0.971, 1.096, 0.421, 0.95, 0.185},
    {0x222C, "iint {}", 1.371, 1.096, 0.421, 0.95, 0.185},  {0x222D, "iiint {}", 1.779, 1.096, 0.421, 0.95, 0.185},
    {0x222E, "lint {}", 1.021, 1.096, 0.421, 0.95, 0.185},  {0x222F, "llint {}", 1.4, 1.096, 0.421, 0.95, 0.185},
    {0x2230, "lllint {}", 1.8, 1.096, 0.421, 0.95, 0.185}};

// The large form Unicode has of an operator TeX sets large (⋃ of ∪).
uint32_t LargeForm(uint32_t cp) {
    static constexpr uint32_t kPairs[][2] = {{0x222A, 0x22C3}, {0x2229, 0x22C2}, {0x2228, 0x22C1}, {0x2227, 0x22C0},
        {0x2295, 0x2A01}, {0x2297, 0x2A02}, {0x2299, 0x2A00}, {0x228E, 0x2A04}, {0x2294, 0x2A06}};
    for (const auto& pair : kPairs) {
        if (pair[0] == cp) return pair[1];
    }
    return cp;
}

// A MathDelimiter after StarMath's "left" and "right", null for one it does not stretch.
constexpr const char* kStarDelimiters[kDelimCount] = {
    "none", "(", ")", "[", "]", "lbrace", "rbrace", "lline", "ldline", "langle", "rangle", "lfloor", "rfloor", "lceil",
    "rceil", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};

// A MathAccent: its StarMath attribute and the spacing character MathML's dictionary knows as an
// accent.
struct Accent {
    const char* star;
    const char* mark;
};
constexpr Accent kAccents[kAccentCount] = {
    {"hat", "^"}, {"check", "\xCB\x87"}, {"tilde", "\xCB\x9C"}, {"acute", "\xC2\xB4"}, {"grave", "`"},
    {"dot", "\xCB\x99"}, {"ddot", "\xC2\xA8"}, {"breve", "\xCB\x98"}, {"bar", "\xC2\xAF"}, {"circle", "\xCB\x9A"},
    {"vec", "\xE2\x86\x92"}, {"dddot", "\xE2\x83\x9B"}, {"widehat", "^"}, {"widetilde", "\xCB\x9C"}};

// The StarMath of a formula, or nothing where only its MathML is asked for.
class StarText {
public:
    explicit StarText(std::string* text) : text_(text) {}
    explicit operator bool() const { return text_ != nullptr; }
    void operator+=(char c) {
        if (text_ != nullptr) *text_ += c;
    }
    void operator+=(std::string_view text) {
        if (text_ != nullptr) text_->append(text);
    }
    size_t Size() const { return text_ != nullptr ? text_->size() : 0; }
    void Insert(size_t at, std::string_view text) {
        if (text_ != nullptr) text_->insert(at, text);
    }
    void Cut(size_t size) {
        if (text_ != nullptr) text_->resize(size);
    }
    // What was written from `second` on, before what was from `first` on.
    void Rotate(size_t first, size_t second) {
        if (text_ == nullptr) return;
        const auto at = [this](size_t offset) { return text_->begin() + static_cast<std::ptrdiff_t>(offset); };
        std::rotate(at(first), at(second), text_->end());
    }

private:
    std::string* const text_;
};

// One formula: the nodes of its parse in order, each written as MathML and as StarMath, with the
// box LibreOffice gives it. In StarMath a letter in italics stands bare; everything else is quoted
// text or a group in braces, so that no operator misses an operand (LibreOffice shows an inverted
// question mark there) and no name is taken for a word of its language.
class Writer {
public:
    // Without `star`, for a tagged PDF (AppendPlainMathMl).
    Writer(const MathParseResult& parsed, std::string& out, std::string* star) : p_(parsed), out_(out), star_(star) {}

    Box Formula(bool display) {
        const size_t mark = out_.Size();
        Box box = List(p_.root, display);
        if (p_.tag != 0) Join(box, Tag(p_.tag, p_.tagParens));
        Wrap(mark, 0);
        return box;
    }

private:
    const MathNode& N(uint16_t index) const { return p_.nodes[index]; }
    std::string_view Bytes(const MathNode& n) const {
        return n.a < p_.text.size() ? std::string_view(p_.text).substr(n.a, n.b) : std::string_view();
    }

    // ---- output -------------------------------------------------------------------------------
    // Each start tag goes through Open, which counts it among the elements of its parent.
    void Open(std::string_view tag) {
        elements_++;
        out_.Bytes(tag);
    }
    void Put(uint32_t cp) {
        char bytes[4];
        out_.Bytes(bytes, EncodeUtf8(cp, bytes));
    }
    // What a function writes while one lives is one element of its parent.
    struct Element {
        explicit Element(Writer& writer) : elements(writer.elements_), before(writer.elements_) {}
        ~Element() { elements = before + 1; }
        int& elements;
        const int before;
    };
    // The elements since `mark` as one: an <mrow> around them unless there is exactly one. The
    // parent then has `before` and this.
    void Wrap(size_t mark, int before) {
        if (elements_ != 1) {
            out_.Insert(out_.Size() - mark, "<mrow>");
            out_.Lit("</mrow>");
        }
        elements_ = before + 1;
    }

    // `text` as StarMath's quoted text, which has no escape for its quote and takes one after a
    // backslash for text: that is the set difference's sign, ∖.
    void Quote(std::string_view text) {
        if (!star_) return;
        star_ += '"';
        for (const char c : text) {
            if (c == '"') star_ += "\xE2\x80\x9D";
            else if (c == '\\') star_ += "\xE2\x88\x96";
            else star_ += c;
        }
        star_ += "\" ";
    }
    void QuoteChar(uint32_t cp) {
        char bytes[4];
        Quote(std::string_view(bytes, EncodeUtf8(cp, bytes)));
    }

    // `next` after `box` in a row, LibreOffice's gap between them.
    static void Join(Box& box, const Box& next) {
        if (next.up == 0 && next.width == 0) return;
        if (box.up == 0 && box.width == 0) {
            box = next;
            return;
        }
        box.width += kGap + next.width;
        if (next.up > box.up) box.axis = next.axis;
        box.up = std::max(box.up, next.up);
        box.down = std::max(box.down, next.down);
        box.ink = std::max(box.ink, next.ink);
    }

    // Braces that hold nothing are as high as a line.
    static Box Shown(const Box& box) { return box.up == 0 && box.width == 0 ? TextBox(0) : box; }

    // The list at `head` as one element, its StarMath in braces with a blank after them.
    Box Fill(uint16_t head, bool display) {
        const size_t mark = out_.Size();
        const int before = elements_;
        elements_ = 0;
        star_ += '{';
        const Box box = Shown(List(head, display));
        star_ += "} ";
        Wrap(mark, before);
        return box;
    }

    // ---- lists --------------------------------------------------------------------------------
    // A list's items in order, up to a \middle where the caller takes those (`parts`), which `head`
    // is then moved to. Digits that follow each other are one number, a single one with scripts
    // after them included ("12^2"), and upright letters one word (\mathrm{kg}).
    Box List(uint16_t head, bool display) { return Part(head, display, false); }

    Box Part(uint16_t& head, bool display, bool parts) {
        Box box;
        while (head != 0) {
            const MathNode& n = N(head);
            if (parts && n.kind == MathNodeKind::Middle) break;
            if (Joins(n, head)) {
                head = n.next;
                continue;
            }
            Join(box, Item(n, display));
            head = n.next;
        }
        return box;
    }

    // Whether `n` waits in run_ for what follows it: a digit, or an upright letter, before another
    // of its face (or before a digit that has scripts).
    bool Joins(const MathNode& n, uint16_t at) {
        const uint32_t cp = RunChar(n);
        if (cp == 0) return false;
        uint16_t next = N(at).next;
        if (next == 0) return false;
        const bool number = !IsLatin(cp);
        const bool scripts = number && N(next).kind == MathNodeKind::Scripts;
        if (scripts) {
            next = N(next).child[0];
            if (next == 0 || N(next).next != 0) return false;
        }
        const MathNode& after = N(next);
        const uint32_t nextChar = RunChar(after);
        if (nextChar == 0 || IsLatin(nextChar) == number || after.aux != n.aux) return false;
        if (scripts && !IsDigit(nextChar)) return false;
        // A full stop belongs to a number between two digits.
        if (cp == '.' && (run_.empty() || !IsDigit(nextChar))) return false;
        if (nextChar == '.' && (after.next == 0 || !IsDigit(RunChar(N(after.next))) || N(after.next).aux != n.aux)) return false;
        AppendUtf8(run_, cp);
        runWidth_ += MathGlyphAdvance(n.aux - 1, n.a) * 0.001;
        return true;
    }

    // The character of a glyph a run may hold: an ASCII digit or full stop, a Latin letter not in
    // italics; 0 for any other node.
    uint32_t RunChar(const MathNode& n) const {
        if (n.kind != MathNodeKind::Glyph || (n.aux != 1 && n.aux != kFontBold) ||
            (n.flags & (kGlyphOutline | kGlyphHeavy | kGlyphSlant | kAtomNegated)) != 0) {
            return 0;
        }
        const uint32_t cp = MathGlyphUnicode(n.aux - 1, n.a);
        return IsDigit(cp) || cp == '.' || IsLatin(cp) ? cp : 0;
    }

    // An atom; for a tagged PDF one struck out by \not is enclosed in its stroke, but for a relation or another operator,
    // which has a character of its own or the stroke in it (Operator), and a group, which Bare encloses.
    Box Item(const MathNode& n, bool& display) {
        if (star_ || (n.flags & kAtomNegated) == 0 || n.kind == MathNodeKind::Group || IsOperator(n)) return Bare(n, display);
        const Element one(*this);
        const size_t mark = out_.Size();
        MathNode clear = n;
        clear.flags &= static_cast<uint8_t>(~kAtomNegated);
        const Box box = Bare(clear, display);
        out_.Insert(out_.Size() - mark, "<menclose notation=\"updiagonalstrike\">");
        out_.Lit("</menclose>");
        return box;
    }
    // Whether a symbol is no letter, digit or identifier.
    static bool IsOperator(const MathNode& n) {
        if ((n.kind != MathNodeKind::Glyph && n.kind != MathNodeKind::Composite) || (n.flags & kGlyphOutline) != 0) return false;
        const uint32_t cp = n.kind == MathNodeKind::Glyph ? MathGlyphUnicode(n.aux - 1, n.a) : MathCompositeUnicode(n.a);
        return !IsMathLetter(cp) && !IsDigit(cp) && !IsIdentifier(cp);
    }

    Box Bare(const MathNode& n, bool& display) {
        switch (n.kind) {
        case MathNodeKind::Glyph:
        case MathNodeKind::Composite: return Symbol(n);
        case MathNodeKind::TextRun: {
            std::string text;
            const double width = RunText(n, text);
            return Word(text, width, n.aux == kFontBold || n.aux == kFontBoldItalic);
        }
        case MathNodeKind::Fallback: return Word(Bytes(n), FallbackWidth(Bytes(n)), false);
        case MathNodeKind::Space: return Space(n);
        case MathNodeKind::Style: display = n.aux == 0; return Box();
        case MathNodeKind::Group: {
            const Element one(*this);
            const size_t mark = out_.Size();
            const size_t star = star_.Size();
            const Box box = Fill(n.child[0], display);
            if (n.flags & kAtomNegated) {
                out_.Insert(out_.Size() - mark, "<menclose notation=\"updiagonalstrike\">");
                out_.Lit("</menclose>");
                star_.Insert(star, "overstrike ");
            }
            return box;
        }
        case MathNodeKind::Scripts: return ScriptsOf(n, display);
        case MathNodeKind::OpName: return List(n.child[0], display);
        case MathNodeKind::Fraction: return Fraction(n, display);
        case MathNodeKind::Radical: return Radical(n, display);
        case MathNodeKind::LeftRight: return Delimited(n, display);
        case MathNodeKind::Middle:
        case MathNodeKind::SizedDelim: return Delimiter(n.a);
        case MathNodeKind::Accent: {
            const Element one(*this);
            const Accent& accent = kAccents[n.aux < kAccentCount ? n.aux : 0];
            Open("<mover accent=\"true\">");
            star_ += accent.star;
            star_ += ' ';
            Box box = Fill(n.child[0], display);
            out_.Lit("<mo>");
            out_.Bytes(accent.mark);
            out_.Lit("</mo></mover>");
            const bool dots = n.aux == kAccentDot || n.aux == kAccentDdot || n.aux == kAccentDddot || n.aux == kAccentBar;
            box.ink += dots ? 0.26 : 0.35;
            box.up = std::max(box.up, box.ink);
            if (n.aux == kAccentTilde || n.aux == kAccentWideTilde) box.width += 0.24;   // the room its sign takes
            return box;
        }
        case MathNodeKind::OverUnder: return OverUnder(n, display, false);
        case MathNodeKind::Stack: return Stack(n, display);
        case MathNodeKind::Enclose: return Enclose(n, display);
        case MathNodeKind::Phantom: return Phantom(n, display);
        case MathNodeKind::Text: return TextList(n.child[0], display);
        case MathNodeKind::Array: return Array(n, display);
        default: return Box();   // Null; Row, Cell and Col only inside an Array
        }
    }

    // ---- characters ---------------------------------------------------------------------------
    // A glyph's or a composite's character: a number, an identifier or an operator.
    Box Symbol(const MathNode& n) {
        const bool composite = n.kind == MathNodeKind::Composite;
        uint32_t cp = composite ? MathCompositeUnicode(n.a) : MathGlyphUnicode(n.aux - 1, n.a);
        if (cp == 0) cp = 0xFFFD;
        const double width = composite ? 0.65 : MathGlyphAdvance(n.aux - 1, n.a) * 0.001;
        if (RunChar(n) != 0) {
            AppendUtf8(run_, cp);
            const bool word = IsLatin(cp);
            const Box box = word ? Word(run_, runWidth_ + width, n.aux == kFontBold)
                          : cp == '.' ? Operator(n, cp, width)
                                      : Number(run_, runWidth_ + width, n.aux == kFontBold);
            run_.clear();
            runWidth_ = 0;
            return box;
        }
        if (n.flags & kGlyphOutline) {   // \mathbb: outlined Bold, \mathcal: outlined BoldItalic
            const bool script = n.aux == kFontBoldItalic;
            char bytes[4];
            return Word(std::string_view(bytes, EncodeUtf8(StyledLetter(cp, script), bytes)), script ? width + 0.2 : width, false);
        }
        const bool bold = (!composite && (n.aux == kFontBold || n.aux == kFontBoldItalic)) || (n.flags & kGlyphHeavy) != 0;
        const bool italic = !composite && (n.aux == kFontItalic || n.aux == kFontBoldItalic ||
            (n.aux == kFontSymbol && (n.flags & kGlyphSlant) != 0));
        if (IsMathLetter(cp) && italic) {
            Open(bold ? "<mi mathvariant=\"bold-italic\">"sv : "<mi>"sv);
            Put(cp);
            out_.Lit("</mi>");
            if (bold) star_ += "{bold ";
            char bytes[4];
            star_ += std::string_view(bytes, EncodeUtf8(cp, bytes));
            if (bold) star_ += '}';
            star_ += ' ';
            Box box = TextBox(IsLatin(cp) ? kItalicWidths[(cp & 31) - 1 + (cp >= 'a' ? 26 : 0)] * 0.01 : width + 0.02);
            if (cp == 'a' || cp == 'c' || cp == 'e' || (cp >= 'm' && cp <= 's') || (cp >= 'u' && cp <= 'z')) box.ink = 0.45;
            return box;
        }
        if (IsMathLetter(cp) || (IsIdentifier(cp) && (n.flags & kAtomNegated) == 0)) {
            char bytes[4];
            return Word(std::string_view(bytes, EncodeUtf8(cp, bytes)), width, bold);
        }
        return Operator(n, cp, width);
    }

    Box Operator(const MathNode& n, uint32_t cp, double width) {
        const bool negated = (n.flags & kAtomNegated) != 0;
        const uint32_t negatedForm = negated ? NegatedRelation(cp) : 0;
        if (negatedForm != 0) cp = negatedForm;
        if (n.cls == MathClass::Op && !negated) {
            for (const BigOperator& big : kBigOperators) {
                if (big.cp != cp) continue;
                Open("<mo>");
                Put(cp);
                out_.Lit("</mo>");
                star_ += big.star;
                star_ += ' ';
                return { big.width, big.up, big.down, big.top, big.bottom, big.up, (big.up - big.down) / 2 };
            }
            if (cp > 0x7F) {
                Open("<mo>");
                Put(LargeForm(cp));
                out_.Lit("</mo>");
                star_ += "{size *1.5 {";
                QuoteChar(cp);
                star_ += "}} ";
                return Scaled(TextBox(0.67), 1.5);
            }
        }
        const bool fence = n.cls == MathClass::Open || n.cls == MathClass::Close || cp == '|' || cp == 0x2016;
        Open(fence ? "<mo stretchy=\"false\">"sv : "<mo>"sv);
        if (cp == '|' && n.cls == MathClass::Rel) cp = 0x2223;   // \mid: the divides bar, a relation
        std::string text;
        AppendUtf8(text, cp);
        if (negated && negatedForm == 0) Lit(text, "\xCC\xB8");
        out_.Text(text);
        out_.Lit("</mo>");
        Quote(text);
        return TextBox(width + kSymbolRoom);
    }

    Box Number(std::string_view text, double width, bool bold) {
        Open(bold ? "<mn mathvariant=\"bold\">"sv : "<mn>"sv);
        out_.Bytes(text);
        out_.Lit("</mn>");
        if (bold) star_ += "{bold ";
        star_ += text;
        if (bold) star_ += '}';
        star_ += ' ';
        return TextBox(width);
    }

    // Whether a reader sets `text` in italics as an identifier: one Latin or Greek letter.
    static bool SetInItalics(std::string_view text) {
        if (text.size() == 1) return IsLatin(static_cast<unsigned char>(text[0]));
        return text.size() == 2 && (text[0] == '\xCE' || text[0] == '\xCF');
    }

    // Upright letters: a name, a word of \mathrm, a symbol.
    Box Word(std::string_view text, double width, bool bold) {
        Open(bold ? "<mi mathvariant=\"bold\">"sv : !star_ && !SetInItalics(text) ? "<mi>"sv : "<mi mathvariant=\"normal\">"sv);
        out_.Text(text);
        out_.Lit("</mi>");
        if (bold) star_ += "{bold ";
        Quote(text);
        if (bold) star_ += "} ";
        return TextBox(width + kLetterRoom);
    }

    // The characters of a TextRun (its bytes are its face's codes) appended to `text`; their width.
    double RunText(const MathNode& n, std::string& text) const {
        double width = 0;
        for (const char c : Bytes(n)) {
            const unsigned code = static_cast<unsigned char>(c);
            const uint32_t cp = MathGlyphUnicode(n.aux - 1, code);
            AppendUtf8(text, cp != 0 ? cp : 0xFFFD);
            width += MathGlyphAdvance(n.aux - 1, code) * 0.001;
        }
        return width;
    }

    // About the width of characters the formula fonts lack: less than half an em, one from U+1000 on.
    static double FallbackWidth(std::string_view text) {
        double width = 0;
        for (const char c : text) {
            const unsigned char byte = static_cast<unsigned char>(c);
            if ((byte & 0xC0) != 0x80) width += byte >= 0xE1 ? 1.0 : 0.45;
        }
        return width;
    }

    // TeX's spaces, 1/1000 em (or 1/100 point, about the same at the text's size); in StarMath of
    // its blanks of 0.5 and 0.2 em.
    Box Space(const MathNode& n) {
        int width = static_cast<int16_t>(n.a);
        Open("<mspace width=\"");
        if (width < 0) out_.Byte('-');
        const int size = width < 0 ? -width : width;
        out_.Unsigned(static_cast<uint64_t>(size / 1000));
        out_.Byte('.');
        out_.Unsigned(static_cast<uint64_t>(size % 1000), 3);
        out_.Lit("em\"/>");
        Box box;
        if (width < 100) return box;
        box = TextBox(0);
        for (; width >= 400; width -= 500) {
            star_ += '~';
            box.width += 0.5;
        }
        for (; width >= 100; width -= 200) {
            star_ += '`';
            box.width += 0.2;
        }
        box.width -= kGap;   // no gap besides
        star_ += ' ';
        return box;
    }

    // \text and \tag: text in the text font; math in it ($..$ inside \text) as math. Blanks at an
    // <mtext>'s ends, which MathML drops, are no-break spaces.
    Box TextList(uint16_t head, bool display) {
        Box box;
        std::string text;
        double width = 0;
        bool bold = false, italic = false;
        const auto flush = [&]() {
            if (text.empty()) return;
            Open(bold ? italic ? "<mtext mathvariant=\"bold-italic\">"sv : "<mtext mathvariant=\"bold\">"sv
                      : italic ? "<mtext mathvariant=\"italic\">"sv : "<mtext>"sv);
            const bool before = text.front() == ' ', after = text.size() > 1 && text.back() == ' ';
            if (before) out_.Lit("\xC2\xA0");
            out_.Text(std::string_view(text).substr(before, text.size() - before - after));
            if (after) out_.Lit("\xC2\xA0");
            out_.Lit("</mtext>");
            if (bold) star_ += "{bold ";
            if (italic) star_ += "{ital ";
            Quote(text);
            if (italic) star_ += "} ";
            if (bold) star_ += "} ";
            Join(box, TextBox(width + kLetterRoom));
            text.clear();
            width = 0;
        };
        for (uint16_t at = head; at != 0; at = N(at).next) {
            const MathNode& n = N(at);
            if (n.kind == MathNodeKind::TextRun) {
                const bool runBold = n.aux == kFontBold || n.aux == kFontBoldItalic;
                const bool runItalic = n.aux == kFontItalic || n.aux == kFontBoldItalic;
                if (runBold != bold || runItalic != italic) flush();
                bold = runBold;
                italic = runItalic;
                width += RunText(n, text);
            } else if (n.kind == MathNodeKind::Fallback) {
                text += Bytes(n);
                width += FallbackWidth(Bytes(n));
            } else if (n.kind == MathNodeKind::Space) {
                text += ' ';
                width += 0.25;
            } else {
                flush();
                Join(box, Item(n, display));
            }
        }
        flush();
        return box;
    }

    // The formula's \tag two em after it, in parentheses unless \tag*.
    Box Tag(uint16_t head, bool parens) {
        Open("<mspace width=\"2em\"/>");
        star_ += "~~~~ ";
        Box box = TextBox(2.0);
        if (parens) Join(box, TagParen("("));
        Join(box, TextList(head, false));
        if (parens) Join(box, TagParen(")"));
        return box;
    }
    Box TagParen(const char* paren) {
        Open("<mtext>");
        out_.Bytes(paren);
        out_.Lit("</mtext>");
        Quote(paren);
        return TextBox(0.367);
    }

    // ---- scripts ------------------------------------------------------------------------------
    // Limits above and below: TeX's \limits, or display style for an operator that has them there.
    static bool Limits(const MathNode& n, bool display) {
        return n.a == kLimitsOn || (n.a == kLimitsDefault && (n.flags & kOpDisplayLimits) != 0 && display);
    }

    Box ScriptsOf(const MathNode& n, bool display) {
        const uint16_t base = n.child[0], sub = n.child[1], sup = n.child[2];
        const int primes = n.aux;
        if (sub == 0 && sup == 0 && primes == 0) return Fill(base, display);
        const Element one(*this);
        const bool limits = Limits(n, display) && primes == 0;
        const bool super = sup != 0 || primes > 0;
        static constexpr const char* kNames[] = { "msup>", "msub>", "msubsup>", "mover>", "munder>", "munderover>" };
        const char* const name = kNames[(limits ? 3 : 0) + (sub == 0 ? 0 : super ? 2 : 1)];
        out_.Byte('<');
        out_.Bytes(name);
        // A brace takes its label itself: StarMath sets one without a label over an empty line.
        const MathNode& only = N(base);
        const bool brace = limits && base != 0 && only.next == 0 && only.kind == MathNodeKind::OverUnder &&
            ((only.aux == kUnderBrace && sub != 0 && !super) || (only.aux == kOverBrace && sub == 0 && super));
        Box box = brace ? OverUnder(only, display, true) : Fill(base, display);
        Box below, above;
        if (sub) {
            if (!brace) star_ += limits ? "csub " : "_ ";
            below = Scaled(Fill(sub, false), kScript);
        }
        if (super) {
            if (!brace) star_ += limits ? "csup " : "^ ";
            const size_t mark = out_.Size();
            const int before = elements_;
            elements_ = 0;
            star_ += '{';
            for (int k = 0; k < primes; k++) {
                Open("<mo>\xE2\x80\xB2</mo>");
                Quote("\xE2\x80\xB2");
                Join(above, TextBox(0.229));
            }
            Join(above, List(sup, false));
            star_ += "} ";
            Wrap(mark, before);
            above = Scaled(above, kScript);
        }
        out_.Lit("</");
        out_.Bytes(name);
        if (limits) {
            box.width = std::max(box.width, std::max(below.width, above.width));
            box.down += below.up + below.down;
            box.up += above.up + above.down;
            box.ink = box.up;
            return box;
        }
        const double divide = 0.4 * box.top;   // no script reaches past it
        if (super) {
            const double shift = std::max(box.top + kScriptShift - above.top, divide + above.down);
            box.up = std::max(box.up, shift + above.up);
            box.ink = std::max(box.ink, shift + above.ink);
        }
        if (sub) {
            const double shift = std::max(box.bottom + kScriptShift - below.bottom, below.up - divide);
            box.down = std::max(box.down, shift + below.down);
        }
        box.width += std::max(below.width, above.width);
        return box;
    }

    // ---- structures ---------------------------------------------------------------------------
    // Two parts one above the other, a bar between them or none (\binom).
    Box Fraction(const MathNode& n, bool display) {
        const Element one(*this);
        const bool bar = (n.flags & kFractionBar) != 0;
        const bool delimited = n.a != kDelimNone || n.b != kDelimNone;   // \binom
        const bool full = small_ || ((n.flags & kFractionText) == 0 && (display || (n.flags & kFractionDisplay) != 0));
        if (delimited) OpenDelimiters(n.a);
        Open(bar ? "<mfrac>"sv : "<mfrac linethickness=\"0\">"sv);
        const bool inner = display && (n.flags & kFractionDisplay) != 0;
        const bool wasSmall = small_;
        small_ = small_ || !full;
        const char* const size = full ? "" : "size *0.7 ";
        star_ += bar ? "{" : "binom ";
        star_ += size;
        const Box over = Scaled(Fill(n.child[0], inner), full ? 1.0 : kSmallFraction);
        if (bar) star_ += "over ";
        star_ += size;
        const Box under = Scaled(Fill(n.child[1], inner), full ? 1.0 : kSmallFraction);
        if (bar) star_ += "} ";
        small_ = wasSmall;
        out_.Lit("</mfrac>");
        Box box;
        box.width = std::max(over.width, under.width) + (bar ? 0.2 : 0.0);
        if (bar) {
            box.axis = kAxis;
            const double raise = kAxis + kHalfBar + over.down, lower = under.up + kHalfBar - kAxis;
            box.up = raise + over.up;
            box.down = lower + under.down;
            box.top = raise + over.top;
            box.bottom = lower + under.bottom;
        } else {
            const double half = (over.up + over.down + under.up + under.down + 0.05) / 2;
            box.axis = full ? 0.175 : 0.205;
            box.up = box.top = half + box.axis;
            box.down = box.bottom = half - box.axis;
        }
        box.ink = box.up;
        return delimited ? CloseDelimiters(n.b, box) : box;
    }

    Box Radical(const MathNode& n, bool display) {
        const Element one(*this);
        const bool index = n.child[1] != 0;
        Open(index ? "<mroot>"sv : "<msqrt>"sv);
        star_ += index ? "nroot " : "sqrt ";
        // StarMath has the index first.
        const size_t mark = star_.Size();
        Box box = Fill(n.child[0], display);
        if (index) {
            const size_t second = star_.Size();
            Fill(n.child[1], false);
            star_.Rotate(mark, second);
            out_.Lit("</mroot>");
        } else {
            out_.Lit("</msqrt>");
        }
        box.up += 0.086 * (box.up + box.down) + (index ? 0.1 : 0.0);
        box.ink = box.up;
        box.width += 0.62;
        return box;
    }

    void Fence(unsigned delimiter, const char* form) {
        const char* const text = DelimiterText(delimiter);
        if (*text == 0) return;
        Open("<mo fence=\"true\" form=\"");
        out_.Bytes(form);
        out_.Lit("\" stretchy=\"true\">");
        out_.Bytes(text);
        out_.Lit("</mo>");
    }
    // StarMath's "left (" or "right )"; one it does not stretch as text inside of "none".
    void StarFence(bool right, unsigned delimiter) {
        const char* name = delimiter < kDelimCount ? kStarDelimiters[delimiter] : nullptr;
        const bool text = name == nullptr;
        if (text) name = "none";
        else if (right && delimiter == kDelimVert) name = "rline";
        else if (right && delimiter == kDelimDblVert) name = "rdline";
        if (text && right) Quote(DelimiterText(delimiter));
        star_ += right ? "right " : "left ";
        star_ += name;
        star_ += ' ';
        if (text && !right) Quote(DelimiterText(delimiter));
    }

    // An <mrow> of the pair of delimiters and what stands between OpenDelimiters and
    // CloseDelimiters, which gives the box of all of it.
    void OpenDelimiters(unsigned left) {
        Open("<mrow>");
        Fence(left, "prefix");
        StarFence(false, left);
    }
    Box CloseDelimiters(unsigned right, Box box) {
        Fence(right, "postfix");
        out_.Lit("</mrow>");
        StarFence(true, right);
        const double height = box.up + box.down;
        const double reach = std::max(0.06, 0.051 * height);
        box.up += reach;
        box.down += reach;
        box.ink = box.up;
        box.width += 0.52 + 0.21 * std::max(0.0, height - 1.2);
        return box;
    }

    // \left ... \middle ... \right.
    Box Delimited(const MathNode& n, bool display) {
        const Element one(*this);
        OpenDelimiters(n.a);
        Box box;
        for (uint16_t at = n.child[0];;) {
            star_ += '{';
            Join(box, Shown(Part(at, display, true)));
            star_ += "} ";
            if (at == 0) break;
            const unsigned middle = N(at).a;
            Fence(middle, "infix");
            if (middle == kDelimVert) star_ += "mline ";
            else Quote(DelimiterText(middle));
            Join(box, TextBox(0.3));
            at = N(at).next;
        }
        return CloseDelimiters(n.b, box);
    }

    // \big's delimiters, and a \middle outside of \left.
    Box Delimiter(unsigned delimiter) {
        const char* const text = DelimiterText(delimiter);
        if (*text == 0) return Box();
        Open("<mo stretchy=\"false\">");
        out_.Bytes(text);
        out_.Lit("</mo>");
        Quote(text);
        return TextBox(delimiter == kDelimVert ? 0.2 : delimiter == kDelimDblVert ? 0.28 : 0.367);
    }

    // `labelled`: a brace whose label the caller writes next.
    Box OverUnder(const MathNode& n, bool display, bool labelled) {
        const Element one(*this);
        const bool under = n.aux == kUnderLine || n.aux == kUnderBrace;
        Open(under ? "<munder accentunder=\"true\">"sv : "<mover accent=\"true\">"sv);
        const char* mark = "\xC2\xAF";
        const char* after = nullptr;
        switch (n.aux) {
        case kOverLine: star_ += "overline "; break;
        case kUnderLine: star_ += "underline ", mark = "_"; break;
        case kOverRightArrow: star_ += "widevec ", mark = "\xE2\x86\x92"; break;
        case kOverLeftArrow: after = "csup \"\xE2\x86\x90\" ", mark = "\xE2\x86\x90"; break;
        case kOverLeftRightArrow: after = "csup \"\xE2\x86\x94\" ", mark = "\xE2\x86\x94"; break;
        case kOverBrace: after = labelled ? "overbrace " : "overbrace {} ", mark = "\xE2\x8F\x9E"; break;
        default: after = labelled ? "underbrace " : "underbrace {} ", mark = "\xE2\x8F\x9F"; break;   // kUnderBrace
        }
        Box box = Fill(n.child[0], display);
        if (after != nullptr) star_ += after;
        out_.Lit("<mo stretchy=\"true\">");
        out_.Bytes(mark);
        out_.Bytes(under ? "</mo></munder>"sv : "</mo></mover>"sv);
        const double label = labelled ? 0.0 : kScript * (kTextUp + kTextDown);
        if (n.aux == kUnderBrace) box.down += 0.452 + label;
        else if (n.aux == kOverBrace) box.up += 0.452 + label;
        else if (n.aux == kOverRightArrow) box.up = std::max(box.up, box.ink + 0.37);
        else if (after != nullptr) box.up += label;
        box.ink = box.up;
        return box;
    }

    // \overset, \underset, \stackrel, \xrightarrow: the base (or the arrow) with limits.
    Box Stack(const MathNode& n, bool display) {
        const Element one(*this);
        const uint16_t over = n.child[1], under = n.child[2];
        Open(over && under ? "<munderover>"sv : under ? "<munder>"sv : "<mover>"sv);
        Box box;
        if (n.aux == kStackRightArrow || n.aux == kStackLeftArrow) {
            const char* const arrow = n.aux == kStackRightArrow ? "\xE2\x86\x92" : "\xE2\x86\x90";
            out_.Lit("<mo stretchy=\"true\">");
            out_.Bytes(arrow);
            out_.Lit("</mo>");
            star_ += '{';
            Quote(arrow);
            star_ += "} ";
            box = TextBox(1.0);
        } else {
            box = Fill(n.child[0], display);
        }
        double width = box.width;
        if (under) {
            star_ += "csub ";
            const Box limit = Scaled(Fill(under, false), kScript);
            box.down += limit.up + limit.down;
            width = std::max(width, limit.width);
        }
        if (over || !under) {
            star_ += "csup ";
            const Box limit = Scaled(Fill(over, false), kScript);
            box.up += limit.up + limit.down;
            width = std::max(width, limit.width);
        }
        out_.Bytes(over && under ? "</munderover>"sv : under ? "</munder>"sv : "</mover>"sv);
        box.width = width;
        box.ink = box.up;
        return box;
    }

    // \boxed and the cancels; StarMath draws the box of bars and lines, a cancel as a line across.
    Box Enclose(const MathNode& n, bool display) {
        static constexpr const char* kNotations[] = { "box", "updiagonalstrike", "downdiagonalstrike",
                                                      "updiagonalstrike downdiagonalstrike" };
        const Element one(*this);
        Open("<menclose notation=\"");
        out_.Bytes(kNotations[n.aux <= kEncloseXCancel ? n.aux : 0]);
        out_.Lit("\">");
        const bool boxed = n.aux == kEncloseBox;
        star_ += boxed ? "{underline {overline {left lline " : "overstrike ";
        Box box = Fill(n.child[0], display);
        if (boxed) {
            star_ += "right rline}}} ";
            box.up += 0.19;
            box.down += 0.05;
            box.width += 0.6;
        }
        out_.Lit("</menclose>");
        return box;
    }

    Box Phantom(const MathNode& n, bool display) {
        const Element one(*this);
        Open(n.aux == kPhantomHeight  ? "<mpadded width=\"0\"><mphantom>"sv
             : n.aux == kPhantomWidth ? "<mpadded height=\"0\" depth=\"0\"><mphantom>"sv
                                      : "<mphantom>"sv);
        const size_t mark = star_.Size();
        star_ += "phantom ";
        Box box = Fill(n.child[0], display);
        out_.Lit("</mphantom>");
        if (n.aux != kPhantomBoth) out_.Lit("</mpadded>");
        if (n.aux == kPhantomHeight) {   // StarMath hides nothing without its width
            star_.Cut(mark);
            box = Box();
        }
        return box;
    }

    // Environments: rows of cells in their columns' alignment, delimiters around them.
    Box Array(const MathNode& n, bool display) {
        const unsigned left = n.a & 0xFF, right = n.a >> 8;
        const bool delimited = left != kDelimNone || right != kDelimNone;
        const bool cellDisplay = display && (n.aux & kArrayStyleMask) == 0;
        const bool pairs = (n.aux & kArrayAligned) != 0;
        const Element one(*this);
        if (delimited) OpenDelimiters(left);
        uint8_t aligns[kMathMaxColumns];
        double widths[kMathMaxColumns] = {};
        int columns = 0;
        Open("<mtable columnalign=\"");
        for (uint16_t column = n.child[1]; column != 0 && columns < kMathMaxColumns; column = N(column).next) {
            const uint8_t align = N(column).aux;
            if (columns > 0) out_.Byte(' ');
            out_.Bytes(align == kColumnLeft ? "left" : align == kColumnRight ? "right" : "center");
            aligns[columns++] = align;
        }
        if (columns == 0) {
            out_.Lit("center");
            aligns[columns++] = kColumnCentre;
        }
        if (pairs) {   // aligned's pairs (right, left) join, two em between them
            out_.Lit("\" columnspacing=\"");
            for (int column = 0; column + 1 < columns || column == 0; column++) {
                if (column > 0) out_.Byte(' ');
                out_.Bytes(column % 2 == 0 ? "0em" : "2em");
            }
        }
        if (cellDisplay) out_.Lit("\" displaystyle=\"true");
        out_.Lit("\">");
        star_ += "{matrix{";
        double height = 0, above = 0, below = 0, middle = 0;
        int rows = 0;
        for (uint16_t row = n.child[0]; row != 0 || rows == 0; row = N(row).next) {
            if (rows++ > 0) {
                star_ += "## ";
                height += kRowGap;
            }
            out_.Lit("<mtr>");
            double up = kTextUp, down = kTextDown, axis = kTextAxis;
            const uint16_t tag = row != 0 ? N(row).child[1] : 0;
            uint16_t cell = row != 0 ? N(row).child[0] : 0;
            for (int column = 0; column < columns; column++) {
                if (column > 0) star_ += "# ";
                if (aligns[column] != kColumnCentre) star_ += aligns[column] == kColumnLeft ? "alignl {" : "alignr {";
                else star_ += '{';
                out_.Lit("<mtd>");
                const bool last = column + 1 == columns || cell == 0 || N(cell).next == 0;
                Box box;
                if (cell != 0) {
                    box = List(N(cell).child[0], cellDisplay);
                    if (tag != 0 && last) Join(box, Tag(tag, !(N(row).flags & kRowTagNoParens)));
                    cell = N(cell).next;
                }
                out_.Lit("</mtd>");
                star_ += "} ";
                widths[column] = std::max(widths[column], box.width);
                if (box.up > up) axis = box.axis;
                up = std::max(up, box.up);
                down = std::max(down, box.down);
            }
            out_.Lit("</mtr>");
            height += up + down;
            // How far the scripts of the first row reach over its middle, and those of the last under it.
            if (rows == 1) above = std::max(0.0, up - down - 2 * axis);
            below = std::max(0.0, down - up + 2 * axis);
            middle = (up - down) / 2;
            if (row == 0) break;
        }
        out_.Lit("</mtable>");
        star_ += "}} ";
        Box box;
        for (int column = 0; column < columns; column++) box.width += widths[column] + (column > 0 ? kColumnGap : 0.0);
        box.axis = rows == 1 ? middle : kTableAxis + (above - below) / 2;   // one row keeps its baseline
        box.up = box.top = box.ink = height / 2 + box.axis;
        box.down = box.bottom = height / 2 - box.axis;
        return delimited ? CloseDelimiters(right, box) : box;
    }

    const MathParseResult& p_;
    XmlTail out_;
    StarText star_;
    int elements_ = 0;        // written into the element open: Wrap makes one of them
    std::string run_;         // digits or upright letters waiting for the last of theirs (Joins)
    double runWidth_ = 0;
    bool small_ = false;      // inside a fraction set small, whose own are not set smaller again
};

} // namespace

// A parsed formula as a <math> element, without its end; false, and nothing appended, for one the parser shows as its source
// or of which nothing shows. With `star` its StarMath too, in a <semantics> that waits for the annotation, and its colour.
static bool BeginMath(std::string& out, const MathParseResult& parsed, bool display, std::string* star, uint32_t rgb, Box& shown) {
    if (parsed.sourceFallback || parsed.root == 0) return false;
    const size_t start = out.size();
    Lit(out, "<math xmlns=\"http://www.w3.org/1998/Math/MathML\"");
    if (display) Lit(out, " display=\"block\"");
    if (rgb != 0) {
        Lit(out, " mathcolor=\"#");
        XmlTail(out).Hex(rgb);
        Lit(out, "\"");
    }
    Lit(out, ">");
    if (star != nullptr) {
        Lit(out, "<semantics>");
        star->clear();
    }
    shown = Writer(parsed, out, star).Formula(display);
    if (shown.width > 0 && shown.up > 0) return true;
    out.resize(start);
    return false;
}

bool AppendMathMl(std::string& out, std::string_view tex, bool display, MathParseResult& parsed, std::string& star,
    MathMlBox& box, uint32_t rgb) {
    ParseMath(tex, display, true, parsed);
    Box shown;
    if (!BeginMath(out, parsed, display, &star, rgb, shown)) return false;
    while (!star.empty() && star.back() == ' ') star.pop_back();
    Lit(out, "<annotation encoding=\"StarMath 5.0\">");
    if (rgb != 0) {
        Lit(out, "color rgb ");
        for (int shift = 16; shift >= 0; shift -= 8) {
            AppendUnsigned(out, rgb >> shift & 255);
            out += ' ';
        }
        out += '{';
    }
    AppendXmlText(out, star);
    if (rgb != 0) out += '}';
    Lit(out, "</annotation></semantics></math>");
    box.width = shown.width;
    box.ascent = shown.up;
    box.descent = shown.down;
    return true;
}

bool AppendPlainMathMl(std::string& out, const MathParseResult& parsed, bool display) {
    Box shown;
    if (!BeginMath(out, parsed, display, nullptr, 0, shown)) return false;
    Lit(out, "</math>");
    return true;
}

} // namespace TinyPdf::Internal
