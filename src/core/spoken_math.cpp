// SPDX-License-Identifier: Apache-2.0

#include "spoken_math.h"

#include "math_layout.h"
#include "math_parser.h"
#include "math_text.h"
#include "xml_text.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace TinyPdf::Internal {
namespace {

using namespace std::string_view_literals;   // of a literal that is chosen, `const char*` has no length

constexpr uint16_t kThinSpace = 170;   // MathNode::a of \, (167) and less, in thousandths of an em

// By rising character. Read by the compiler alone, which packs it (kWords): in the program it would be a pointer, a
// relocation and padding a word.
struct Name {
    uint16_t cp;
    std::string_view word;
};
constexpr Name kNames[] = {
    { '!', "factorial" }, { '%', "percent" }, { '&', "ampersand" }, { '(', "open paren" }, { ')', "close paren" },
    { '*', "asterisk" }, { '+', "plus" }, { ',', "comma" }, { '-', "minus" }, { '.', "point" }, { '/', "slash" },
    { ':', "colon" }, { ';', "semicolon" }, { '<', "is less than" }, { '=', "equals" }, { '>', "is greater than" },
    { '[', "open bracket" }, { '\\', "backslash" }, { ']', "close bracket" }, { '{', "open brace" },
    { '|', "vertical bar" }, { '}', "close brace" }, { 0xAC, "logical not" }, { 0xB0, "degrees" },
    { 0xB1, "plus or minus" }, { 0xB7, "multiplied by" }, { 0xD7, "times" }, { 0xF7, "divided by" },
    { 0x3B1, "alpha" }, { 0x3B2, "beta" }, { 0x3B3, "gamma" }, { 0x3B4, "delta" }, { 0x3B5, "epsilon" },
    { 0x3B6, "zeta" }, { 0x3B7, "eta" }, { 0x3B8, "theta" }, { 0x3B9, "iota" }, { 0x3BA, "kappa" },
    { 0x3BB, "lambda" }, { 0x3BC, "mu" }, { 0x3BD, "nu" }, { 0x3BE, "xi" }, { 0x3BF, "omicron" }, { 0x3C0, "pi" },
    { 0x3C1, "rho" }, { 0x3C2, "final sigma" }, { 0x3C3, "sigma" }, { 0x3C4, "tau" }, { 0x3C5, "upsilon" },
    { 0x3C6, "variant phi" }, { 0x3C7, "chi" }, { 0x3C8, "psi" }, { 0x3C9, "omega" }, { 0x3D1, "variant theta" },
    { 0x3D5, "phi" }, { 0x3D6, "variant pi" }, { 0x3F5, "lunate epsilon" }, { 0x2016, "double vertical bar" },
    { 0x2026, "dot dot dot" }, { 0x2032, "prime" }, { 0x210F, "reduced Planck constant" }, { 0x2113, "ell" },
    { 0x2190, "left arrow" }, { 0x2192, "right arrow" }, { 0x2194, "left right arrow" }, { 0x21A6, "maps to" },
    { 0x21D0, "is implied by" }, { 0x21D2, "implies" }, { 0x21D4, "if and only if" }, { 0x2200, "for all" },
    { 0x2202, "partial" }, { 0x2203, "there exists" }, { 0x2205, "the empty set" }, { 0x2207, "nabla" },
    { 0x2208, "is in" }, { 0x2209, "is not in" }, { 0x220B, "contains" }, { 0x220F, "the product" },
    { 0x2211, "the sum" }, { 0x2212, "minus" }, { 0x2213, "minus or plus" }, { 0x2217, "asterisk" },
    { 0x2218, "composed with" }, { 0x221D, "is proportional to" }, { 0x221E, "infinity" }, { 0x2220, "angle" },
    { 0x2223, "such that" }, { 0x2225, "is parallel to" }, { 0x2227, "and" }, { 0x2228, "or" },
    { 0x2229, "intersection" }, { 0x222A, "union" }, { 0x222B, "the integral" }, { 0x222C, "the double integral" },
    { 0x222D, "the triple integral" }, { 0x222E, "the contour integral" }, { 0x223C, "is similar to" },
    { 0x2245, "is congruent to" }, { 0x2248, "is approximately" }, { 0x2260, "is not equal to" },
    { 0x2261, "is equivalent to" }, { 0x2264, "is at most" }, { 0x2265, "is at least" }, { 0x2266, "is at most" },
    { 0x2267, "is at least" }, { 0x226A, "is much less than" }, { 0x226B, "is much greater than" },
    { 0x2282, "is a subset of" }, { 0x2283, "is a superset of" }, { 0x2286, "is a subset of or equal to" },
    { 0x2287, "contains or equals" }, { 0x2295, "direct sum" }, { 0x2297, "tensor" },
    { 0x22A5, "is perpendicular to" }, { 0x22C2, "the intersection" }, { 0x22C3, "the union" },
    { 0x22C5, "multiplied by" }, { 0x22EF, "centered dots" }, { 0x2308, "open ceiling" }, { 0x2309, "close ceiling" },
    { 0x230A, "open floor" }, { 0x230B, "close floor" }, { 0x27E8, "open angle bracket" },
    { 0x27E9, "close angle bracket" },
};
constexpr size_t kNameCount = sizeof(kNames) / sizeof(kNames[0]);
constexpr size_t kWordBytes = [] {
    size_t bytes = 0;
    for (const Name& name : kNames) bytes += name.word.size();
    return bytes;
}();
struct Words {
    uint16_t characters[kNameCount];
    uint16_t starts[kNameCount + 1];   // of each one's word in `text`, and the end
    char text[kWordBytes];
};
constexpr Words kWords = [] {
    Words words{};
    size_t at = 0;
    for (size_t index = 0; index < kNameCount; index++) {
        words.characters[index] = kNames[index].cp;
        words.starts[index] = static_cast<uint16_t>(at);
        for (const char letter : kNames[index].word) words.text[at++] = letter;
    }
    words.starts[kNameCount] = static_cast<uint16_t>(at);
    return words;
}();
constexpr char kAccents[][12] = { "hat", "check", "tilde", "acute", "grave", "dot", "double dot", "breve", "bar", "ring", "vector",
    "triple dot", "hat", "tilde" };
static_assert(sizeof(kAccents) / sizeof(kAccents[0]) == kAccentCount);
constexpr char kFunctions[][2][14] = { { "sin", "sine" }, { "cos", "cosine" }, { "tan", "tangent" }, { "ln", "natural log" },
    { "lim", "the limit" }, { "max", "the maximum" }, { "min", "the minimum" }, { "sup", "the supremum" }, { "inf", "the infimum" },
    { "det", "determinant" }, { "gcd", "g c d" } };

std::string_view WordOf(uint32_t cp) {
    const uint16_t* const end = kWords.characters + kNameCount;
    const uint16_t* const at = std::lower_bound(kWords.characters, end, cp);
    if (at == end || *at != cp) return {};
    const size_t index = static_cast<size_t>(at - kWords.characters);
    const size_t start = kWords.starts[index];
    return std::string_view(kWords.text + start, kWords.starts[index + 1] - start);
}

// The listener cannot look, so two formulas that differ must not be said alike. What comes before its operand
// ("the square root of") ends with an end word unless the operand is one symbol or number; what comes after its
// own ("bar", "squared", "sub") has a longer form with a start, "the bar over", "the group", for more than one
// symbol. Commas, semicolons and colons here are pauses only: a formula's own are said ("comma").
class Speaker {
public:
    Speaker(const MathParseResult& parsed, std::string& out) : p_(parsed), out_(out), start_(out.size()) {}

    // Returns where the number of an equation begins in the string, its end for one without.
    size_t Formula() {
        List(p_.root);
        const size_t number = out_.Size();
        Tag(p_.tag);
        return number;
    }

private:
    const MathNode& N(uint16_t index) const { return p_.nodes[index]; }

    // A word after a blank; one that begins with a pause goes to the word before.
    void Say(std::string_view word) {
        const char first = word.empty() ? ' ' : word[0];
        const bool pause = first == ',' || first == ':' || first == ';';
        if (!pause && out_.Size() > start_ && out_.Written().back() != ' ') out_.Byte(' ');
        out_.Bytes(word);
        number_ = false;
    }

    void Character(uint32_t cp) {
        if (cp == 0) cp = 0xFFFD;
        if (approach_ && cp == 0x2192) {
            Say("approaches");
            return;
        }
        if ((IsDigit(cp) || cp == '.') && number_) {   // the next digit of a number
            out_.Byte(static_cast<char>(cp));
            return;
        }
        const bool letter = IsLatin(cp), greek = cp >= 0x391 && cp <= 0x3A9;
        if (letter ? cp < 'a' : greek) Say("capital");
        // Letters and digits have no word; \Phi is the small one that is not "variant phi".
        std::string_view word = letter || IsDigit(cp) ? std::string_view() : WordOf(cp == 0x3A6 ? 0x3D5 : greek ? cp + 32 : cp);
        char bytes[4];
        if (word.empty()) word = std::string_view(bytes, EncodeUtf8(cp, bytes));
        Say(word);
        number_ = IsDigit(cp);
    }

    // The one item of a list, past groups and spaces; 0 where there are more or none.
    uint16_t Skip(uint16_t at) const {
        while (at != 0 && (N(at).kind == MathNodeKind::Space || N(at).kind == MathNodeKind::Style)) at = N(at).next;
        return at;
    }
    uint16_t Only(uint16_t head) const {
        for (;;) {
            head = Skip(head);
            if (head == 0 || Skip(N(head).next) != 0) return 0;
            if (N(head).kind != MathNodeKind::Group || (N(head).flags & kAtomNegated)) return head;
            head = N(head).child[0];
        }
    }
    bool Empty(uint16_t head) const {
        for (head = Skip(head); head != 0; head = Skip(N(head).next)) {
            if (N(head).kind != MathNodeKind::Group || !Empty(N(head).child[0])) return false;
        }
        return true;
    }
    uint32_t CharacterOf(uint16_t only) const {
        if (only == 0) return 0;
        const MathNode& n = N(only);
        return (n.flags & kAtomNegated) != 0 ? 0 : n.kind == MathNodeKind::Glyph ? MathGlyphUnicode(n.aux - 1, n.a)
            : n.kind == MathNodeKind::Composite ? MathCompositeUnicode(n.a) : 0;
    }
    // Whether a list is one symbol, one with a mark on it, a number, or nothing. A sum or a name ("the limit") is
    // not: "over" after one says its range. Nor is a symbol with scripts ("1 over k squared" is two formulas) or
    // one struck out ("not x hat").
    bool Simple(uint16_t head) const {
        const uint16_t only = Only(head);
        if (only != 0) {
            const MathNode& n = N(only);
            if (n.flags & kAtomNegated) return false;
            return ((n.kind == MathNodeKind::Glyph || n.kind == MathNodeKind::Composite) && n.cls != MathClass::Op) ||
                (n.kind == MathNodeKind::Accent && Simple(n.child[0]));
        }
        while ((head = Skip(head)) != 0 && Skip(N(head).next) == 0 && N(head).kind == MathNodeKind::Group) head = N(head).child[0];
        for (uint16_t at = head; at != 0; at = N(at).next) {
            if (N(at).kind != MathNodeKind::Glyph || !IsDigit(MathGlyphUnicode(N(at).aux - 1, N(at).a))) return false;
        }
        return true;
    }
    // Whether what a script is on says itself where it starts and ends.
    bool Closed(uint16_t head) const {
        const uint16_t only = Only(head);
        if (only == 0) return Simple(head);
        const MathNode& n = N(only);
        return Simple(head) || n.kind == MathNodeKind::OpName || n.cls == MathClass::Op ||
            (n.kind == MathNodeKind::LeftRight && n.a != kDelimNone && n.b != kDelimNone) || n.kind == MathNodeKind::Enclose ||
            (n.kind == MathNodeKind::Array && !(n.aux & kArrayAligned)) ||
            ((n.kind == MathNodeKind::Accent || n.kind == MathNodeKind::OverUnder) && !Simple(n.child[0]));
    }

    void List(uint16_t head) {
        bool upright = false;   // the last item was an upright letter
        for (uint16_t at = head; at != 0; at = N(at).next) {
            const uint32_t letter = Upright(at);
            const uint16_t last = letter == 'm' && !upright ? LastOfMod(at) : 0;
            upright = letter != 0;
            if (last != 0) {
                Say("mod");
                at = last;
            } else {
                Item(N(at));
            }
        }
    }
    // An upright Latin letter, 0 for another node.
    uint32_t Upright(uint16_t at) const {
        if (at == 0 || N(at).kind != MathNodeKind::Glyph || N(at).aux != kFontRoman || (N(at).flags & kGlyphOutline) != 0) return 0;
        const uint32_t cp = CharacterOf(at);
        return IsLatin(cp) ? cp : 0;
    }
    // \pmod and \mod are parsed as the letters of their word: the last of them, where `at` is the first and no letter follows.
    uint16_t LastOfMod(uint16_t at) const {
        const uint16_t second = Upright(at) == 'm' ? N(at).next : 0;
        const uint16_t third = Upright(second) == 'o' ? N(second).next : 0;
        return Upright(third) == 'd' && Upright(N(third).next) == 0 ? third : 0;
    }
    void Content(uint16_t head) {
        if (Empty(head)) Say("blank");
        else List(head);
    }
    // A list and, where it is more than a symbol, `end`.
    void Until(uint16_t head, std::string_view end) {
        Content(head);
        if (!Simple(head)) Say(end);
    }

    void Delimiter(unsigned delimiter) {
        const std::string_view text = DelimiterText(delimiter);
        size_t at = 0;
        uint32_t cp = 0;
        if (text.empty()) return;
        if (static_cast<unsigned char>(text[0]) < 0x80) Character(static_cast<unsigned char>(text[0]));
        else if (RayoMd::Text::DecodeUtf8(text, 0, cp, at)) Character(cp);
    }

    void Item(const MathNode& n) {
        // A number goes on from digit to digit of a row, over a thin space (10\,000), and into the digit that has its scripts
        // (12^2), not into or out of anything else: 3\frac{1}{2} is not 31 over 2.
        const bool within = (n.kind == MathNodeKind::Glyph && (n.flags & kAtomNegated) == 0) || n.kind == MathNodeKind::Style ||
            (n.kind == MathNodeKind::Space && (n.flags & kSpaceAbsolute) == 0 && n.a <= kThinSpace) ||
            (n.kind == MathNodeKind::Group && LastOfMod(Skip(n.child[0])) != 0);   // \mod 12, whose argument is the 1
        if (!within && n.kind != MathNodeKind::Scripts) number_ = false;
        Atom(n);
        if (!within) number_ = false;
    }

    void Atom(const MathNode& n) {
        const bool glyph = n.kind == MathNodeKind::Glyph || n.kind == MathNodeKind::Composite;
        if ((n.flags & kAtomNegated) && !glyph) {
            Say("not");
            if (n.kind == MathNodeKind::Group && !Simple(n.child[0])) {
                Say("the group");
                List(n.child[0]);
                Say(", end group");
                return;
            }
        }
        switch (n.kind) {
        case MathNodeKind::Glyph:
        case MathNodeKind::Composite: Symbol(n); break;
        case MathNodeKind::TextRun:
            if (Bytes(n).empty()) break;
            Say("");
            for (const char c : Bytes(n)) {
                const uint32_t cp = MathGlyphUnicode(n.aux - 1, static_cast<unsigned char>(c));
                char bytes[4];
                out_.Bytes(bytes, EncodeUtf8(cp != 0 ? cp : 0xFFFD, bytes));
            }
            break;
        case MathNodeKind::Fallback:
            if (!Bytes(n).empty()) Say(Bytes(n));
            break;
        case MathNodeKind::Group:
        case MathNodeKind::Text: List(n.child[0]); break;
        case MathNodeKind::Enclose:
            Say(n.aux == kEncloseBox ? "the box around"sv : n.aux == kEncloseCancel ? "crossed out"sv : n.aux == kEncloseBCancel
                ? "crossed out backwards"sv : "crossed out twice"sv);
            Content(n.child[0]);
            Say(n.aux == kEncloseBox ? ", end box"sv : ", end crossed out"sv);
            break;
        case MathNodeKind::OpName: Say(SpokenName(OperatorName(n))); break;
        case MathNodeKind::Scripts: Scripts(n); break;
        case MathNodeKind::Fraction: Fraction(n); break;
        case MathNodeKind::Radical:
            if (n.child[1] == 0) {
                Say("the square root of");
            } else if (CharacterOf(Only(n.child[1])) == '3') {
                Say("the cube root of");
            } else {
                Say("the root of order");
                Until(n.child[1], ", end order");
                Say("of");
            }
            Until(n.child[0], ", end root");
            break;
        case MathNodeKind::LeftRight:
            Delimiter(n.a);
            List(n.child[0]);
            Delimiter(n.b);
            break;
        case MathNodeKind::Middle:
        case MathNodeKind::SizedDelim: Delimiter(n.a); break;
        case MathNodeKind::Accent: Mark(n.child[0], kAccents[std::min<unsigned>(n.aux, kAccentCount - 1)], "the ", " over"); break;
        case MathNodeKind::OverUnder:
            if (n.aux == kOverLine) Mark(n.child[0], "bar", "the ", " over");
            else if (n.aux == kUnderLine) Mark(n.child[0], "underline", "the ", " of");
            else Around(n.child[0], n.aux >= kOverBrace ? "brace"sv : n.aux == kOverRightArrow ? "right arrow"sv
                : n.aux == kOverLeftArrow ? "left arrow"sv : "left right arrow"sv, n.aux == kUnderBrace ? " under"sv : " over"sv);
            break;
        case MathNodeKind::Stack:
            Say("the stack");
            if (n.aux == kStackRightArrow) Say("right arrow");
            else if (n.aux == kStackLeftArrow) Say("left arrow");
            else Content(n.child[0]);
            if (n.child[1] != 0) {
                Say(", above it");
                List(n.child[1]);
            }
            if (n.child[2] != 0) {
                Say(", below it");
                List(n.child[2]);
            }
            Say(", end stack");
            break;
        case MathNodeKind::Array: Array(n); break;
        default: break;   // Null, Space, Style, Phantom; Row, Cell and Col only inside an Array
        }
    }

    std::string_view Bytes(const MathNode& n) const {
        return n.a < p_.text.size() ? std::string_view(p_.text).substr(n.a, n.b) : std::string_view();
    }

    void Symbol(const MathNode& n) {
        uint32_t cp = n.kind == MathNodeKind::Composite ? MathCompositeUnicode(n.a) : MathGlyphUnicode(n.aux - 1, n.a);
        if (n.cls == MathClass::Op && cp == 0x222A) cp = 0x22C3;   // \bigcup and \bigcap, drawn as large \cup and \cap
        if (n.cls == MathClass::Op && cp == 0x2229) cp = 0x22C2;
        if (n.flags & kAtomNegated) {
            const uint32_t negated = NegatedRelation(cp);
            if (negated != 0 && !WordOf(negated).empty()) {
                Say(WordOf(negated));
                return;
            }
            Say("not");
        }
        if (n.kind == MathNodeKind::Glyph) {
            if (n.flags & kGlyphOutline) Say(n.aux == kFontBoldItalic ? "script"sv : "double-struck"sv);
            else if (n.aux == kFontBold || n.aux == kFontBoldItalic) Say(IsDigit(cp) && number_ ? ", bold"sv : "bold"sv);
        }
        Character(cp);
    }

    // "x bar", or "the bar over x y, end bar".
    void Mark(uint16_t head, std::string_view mark, std::string_view the, std::string_view over) {
        if (Simple(head)) {
            Content(head);
            Say(mark);
            return;
        }
        Say(the);
        out_.Bytes(mark);
        out_.Bytes(over);
        Content(head);
        Say(", end ");
        out_.Bytes(mark);
    }
    // The same for a mark that has no short form.
    void Around(uint16_t head, std::string_view mark, std::string_view over) {
        Say("the ");
        out_.Bytes(mark);
        out_.Bytes(over);
        Content(head);
        Say(", end ");
        out_.Bytes(mark);
    }

    // The name of an operator as it is typed ("lim"), and as it is said ("the limit").
    std::string OperatorName(const MathNode& n) const {
        std::string name;
        for (uint16_t at = n.child[0]; at != 0; at = N(at).next) {
            const MathNode& part = N(at);
            if (part.kind == MathNodeKind::TextRun) {
                for (const char c : Bytes(part)) AppendUtf8(name, MathGlyphUnicode(part.aux - 1, static_cast<unsigned char>(c)));
            } else if (part.kind == MathNodeKind::Fallback) {
                name += Bytes(part);
            } else if (const uint32_t cp = CharacterOf(at)) {
                AppendUtf8(name, cp);
            } else if (part.kind == MathNodeKind::Space && !name.empty()) {
                name += ' ';
            }
        }
        return name;
    }
    static std::string_view SpokenName(std::string_view name) {
        for (const auto& function : kFunctions) {
            if (name == function[0]) return function[1];
        }
        return name;
    }

    void Fraction(const MathNode& n) {
        if (n.flags & kFractionBar) {
            Delimiter(n.a);
            if (Simple(n.child[0]) && Simple(n.child[1])) {
                Content(n.child[0]);
                Say("over");
                Content(n.child[1]);
            } else {
                Say("the fraction");
                Content(n.child[0]);
                Say(", over");
                Content(n.child[1]);
                Say(", end fraction");
            }
            Delimiter(n.b);
            return;
        }
        const bool binomial = n.a == kDelimLParen && n.b == kDelimRParen;
        if (binomial && Simple(n.child[0]) && Simple(n.child[1])) {
            Content(n.child[0]);
            Say("choose");
            Content(n.child[1]);
            return;
        }
        if (!binomial) Delimiter(n.a);
        Say(binomial ? "the binomial"sv : "the pile"sv);
        Content(n.child[0]);
        Say(binomial ? ", choose"sv : ", above"sv);
        Content(n.child[1]);
        Say(binomial ? ", end binomial"sv : ", end pile"sv);
        if (!binomial) Delimiter(n.b);
    }

    // Whether something an operator applies to comes at `at`.
    bool Operand(uint16_t at) const {
        at = Skip(at);
        return at != 0 && N(at).cls != MathClass::Rel && N(at).cls != MathClass::Bin && N(at).cls != MathClass::Punct &&
            N(at).cls != MathClass::Close;
    }
    bool HasArrow(uint16_t head) const {
        for (uint16_t at = head; at != 0; at = N(at).next) {
            const MathNodeKind kind = N(at).kind;
            const bool holds = kind == MathNodeKind::Group || kind == MathNodeKind::Array || kind == MathNodeKind::Row ||
                kind == MathNodeKind::Cell;   // a \substack of them
            if (CharacterOf(at) == 0x2192 || (holds && HasArrow(N(at).child[0]))) return true;
        }
        return false;
    }

    void Scripts(const MathNode& n) {
        const uint16_t base = Only(n.child[0]);
        const bool named = base != 0 && N(base).kind == MathNodeKind::OpName;
        if (base != 0 && N(base).kind == MathNodeKind::OverUnder && N(base).aux >= kOverBrace) {   // a brace's label
            List(n.child[0]);
            Primes(n.aux);
            if (const uint16_t label = n.child[N(base).aux == kOverBrace ? 2 : 1]) {
                Say(", labelled");
                List(label);
                Say(", end label");
            }
            const uint16_t other = n.child[N(base).aux == kOverBrace ? 1 : 2];
            if (other != 0) Script(other, N(base).aux == kUnderBrace, false);
            return;
        }
        const std::string name = named ? OperatorName(N(base)) : std::string();
        const bool limit = name == "lim" || name == "lim sup" || name == "lim inf";
        const auto sayBase = [&] {
            if (named && (N(base).flags & kAtomNegated) == 0) Say(SpokenName(name));
            else List(n.child[0]);
        };
        if (base != 0 && ((N(base).cls == MathClass::Op && !named) || (limit && n.child[1] != 0))) {
            sayBase();
            Primes(n.aux);
            if (n.child[1] != 0) {
                const bool approach = limit && HasArrow(n.child[1]);
                Say(approach ? "as"sv : n.child[2] != 0 ? "from"sv : "over"sv);
                const bool outer = std::exchange(approach_, approach);
                Content(n.child[1]);
                approach_ = outer;
            }
            if (n.child[2] != 0) {
                Say("to");
                Content(n.child[2]);
            }
            Say(Operand(n.next) ? "of"sv : ", end limits"sv);
            return;
        }
        const bool nothing = Empty(n.child[0]);
        const bool closed = Closed(n.child[0]);
        if (!closed) Say("the group");
        sayBase();
        if (!closed) Say(", end group,");
        Primes(n.aux);
        if (n.child[1] != 0) Script(n.child[1], false, nothing);
        if (n.child[2] != 0) Script(n.child[2], true, nothing);
        if (named && Operand(n.next)) Say("of");
    }

    void Count(size_t count) {
        char digits[20];
        Say(Decimal(digits, count));
    }

    void Primes(unsigned count) {
        if (count == 0) return;
        Say(count == 1 ? "prime"sv : count == 2 ? "double prime"sv : count == 3 ? "triple prime"sv : "with primes"sv);
        if (count > 3) Count(count);
    }

    void Script(uint16_t head, bool raised, bool nothing) {
        if (!raised) {
            Say(nothing ? "subscript"sv : "sub"sv);
            Until(head, ", end sub");
            return;
        }
        const uint32_t power = nothing ? 0 : CharacterOf(Only(head));
        if (approach_ && power == '+') Say("from above");
        else if (approach_ && (power == '-' || power == 0x2212)) Say("from below");
        else if (power == '2' || power == '3') Say(power == '2' ? "squared"sv : "cubed"sv);
        else if (power == 0xB0 || power == 0x2218) Say("degrees");
        else if (power == '*' || power == 0x2217) Say("superscript asterisk");
        else {
            Say(nothing ? "superscript"sv : "to the power"sv);
            Until(head, nothing ? ", end superscript"sv : ", end power"sv);
        }
    }

    void Array(const MathNode& n) {
        size_t rows = 0;
        size_t columns = 0;
        for (uint16_t row = n.child[0]; row != 0; row = N(row).next, rows++) {
            size_t cells = 0;
            for (uint16_t cell = N(row).child[0]; cell != 0; cell = N(cell).next) cells++;
            columns = std::max(columns, cells);
        }
        const unsigned left = n.a & 0xFF;
        const unsigned right = n.a >> 8;
        const bool lines = (n.aux & (kArrayAligned | kArrayRowGap)) != 0;
        std::string_view name = lines ? "lines"sv : (n.aux & kArrayCases) != 0 ? "cases"sv : left == kDelimLParen ? "matrix"sv
            : left == kDelimLBrack ? "bracket matrix"sv : left == kDelimLBrace ? "brace matrix"sv
            : left == kDelimVert ? "determinant"sv : left == kDelimDblVert ? "norm matrix"sv : "array"sv;
        if (lines && rows == 1) {   // one line of an aligned environment: as if it stood alone
            for (uint16_t cell = N(n.child[0]).child[0]; cell != 0; cell = N(cell).next) List(N(cell).child[0]);
            Tag(N(n.child[0]).child[1]);
            return;
        }
        // A \substack, the lines under a sum: a column in the size of scripts, without delimiters.
        if (columns == 1 && left == kDelimNone && right == kDelimNone && (n.aux & kArrayStyleMask) == kArrayStyleScript && !lines &&
            (n.aux & kArrayCases) == 0) {
            if (rows > 1) Say("stacked lines");
            for (uint16_t row = n.child[0]; row != 0; row = N(row).next) {
                Content(N(N(row).child[0]).child[0]);
                Tag(N(row).child[1]);
                if (N(row).next != 0) Say(", next line");
            }
            if (rows > 1) Say(", end lines");
            return;
        }
        if ((n.aux & kArrayCases) != 0 && left == kDelimNone && right != kDelimNone) name = "right cases";
        Say(name);
        if (lines || (n.aux & kArrayCases) != 0) {
            Say(",");
        } else {
            Count(rows);
            Say("by");
            Count(columns);
            Say(",");
        }
        size_t index = 0;
        for (uint16_t row = n.child[0]; row != 0; row = N(row).next) {
            Say(lines ? "line"sv : "row"sv);
            Count(++index);
            Say(":");
            for (uint16_t cell = N(row).child[0]; cell != 0; cell = N(cell).next) {
                if (lines) List(N(cell).child[0]);
                else Content(N(cell).child[0]);
                if (N(cell).next != 0 && !lines) Say(",");
            }
            Tag(N(row).child[1]);
            if (N(row).next != 0) Say(";");
        }
        Say(", end ");
        out_.Bytes(name);
    }
    void Tag(uint16_t head) {
        if (head == 0) return;
        Say(", tagged");
        List(head);
    }

    const MathParseResult& p_;
    XmlTail out_;
    size_t start_;
    bool number_ = false;     // the last character is a number's
    bool approach_ = false;   // under a limit: an arrow is "approaches"
};

} // namespace

bool HasUnknownCommand(const MathParseResult& parsed) {
    return std::any_of(parsed.nodes.begin(), parsed.nodes.end(), [](const MathNode& node) {
        return node.kind == MathNodeKind::OpName && (node.flags & kOpNameUnknown) != 0;
    });
}

bool AppendSpokenMath(std::string& out, const MathParseResult& parsed, size_t& number) {
    const size_t start = out.size();
    number = start;
    if (!parsed.sourceFallback && parsed.root != 0) number = Speaker(parsed, out).Formula();
    return out.size() != start;
}

} // namespace TinyPdf::Internal
