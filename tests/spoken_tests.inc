// SPDX-License-Identifier: Apache-2.0

// Needs <iostream>, <map>, <string>, <vector>, src/core/math_parser.h, src/core/mathml.h and src/core/spoken_math.h.
// Formulas in words (AppendSpokenMath), the /Alt of a tagged PDF's formulas: what is said, and that no two formulas
// that differ are said alike. Included inside the anonymous namespace of tests/core_tests.cpp.

namespace spoken_tests {

bool Fail(const std::string& what) {
    std::cerr << "spoken formula: " << what << "\n";
    return false;
}

TinyPdf::Internal::MathParseResult parsed;

std::string Words(const std::string& tex) {
    TinyPdf::Internal::ParseMath(tex, true, true, parsed);
    std::string words;
    size_t number = 0;
    TinyPdf::Internal::AppendSpokenMath(words, parsed, number);
    return words;
}

// The structure of `tex`: its MathML without the <mrow>s that group nothing for a reader.
std::string Structure(const std::string& tex) {
    TinyPdf::Internal::ParseMath(tex, true, true, parsed);
    std::string xml, out;
    TinyPdf::Internal::AppendPlainMathMl(xml, parsed, true);
    std::vector<std::string> open;
    std::vector<bool> kept;
    for (size_t at = 0; at < xml.size();) {
        const size_t end = xml[at] == '<' ? xml.find('>', at) + 1 : std::min(xml.find('<', at), xml.size());
        const std::string part = xml.substr(at, end - at);
        at = end;
        if (part[0] != '<' || part[part.size() - 2] == '/') {
            out += part;
        } else if (part[1] == '/') {
            if (kept.back()) out += part;
            kept.pop_back();
            open.pop_back();
        } else {
            const std::string name = part.substr(1, part.find_first_of(" >") - 1);
            const std::string parent = open.empty() ? "" : open.back();
            const bool keep = name != "mrow" || !(parent == "math" || parent == "mrow" || parent == "mtd" || parent == "msqrt" ||
                parent == "menclose");
            if (keep) out += part;
            kept.push_back(keep);
            open.push_back(name);
        }
    }
    return out;
}

bool Check() {
    static const char* const kSaid[][2] = {
        { "x = \\frac{-b \\pm \\sqrt{b^2-4ac}}{2a}", "x equals the fraction minus b plus or minus the square root of b squared "
            "minus 4 a c, end root, over 2 a, end fraction" },
        { "\\lim_{x\\to 0} \\frac{\\sin x}{x}", "the limit as x approaches 0 of the fraction sine x, over x, end fraction" },
        { "\\lim_{x\\to 0^+} f", "the limit as x approaches 0 from above of f" },
        { "\\lim_{n\\to\\infty}", "the limit as n approaches infinity, end limits" },
        { "A\\overline{B}", "capital A capital B bar" },
        { "\\overline{AB}", "the bar over capital A capital B, end bar" },
        { "\\hat{x}", "x hat" },
        { "\\widehat{xy}", "the hat over x y, end hat" },
        { "\\sum_{i=1}^{n} i^2", "the sum from i equals 1 to n of i squared" },
        { "\\begin{pmatrix} a & b \\\\ c & d \\end{pmatrix}", "matrix 2 by 2, row 1: a, b; row 2: c, d, end matrix" },
        { "\\underbrace{a+b}_{c}", "the brace under a plus b, end brace, labelled c, end label" },
        { "\\sin^2 x", "sine squared of x" },
        { "12.5 \\times 10^{-3}", "12.5 times 10 to the power minus 3, end power" },
        { "a \\equiv b \\pmod{n}", "a is equivalent to b open paren mod n close paren" },
        { "a \\bmod n", "a mod n" },
        { "a \\mod 12", "a mod 12" },
        { "\\mathrm{model}", "m o d e l" },
        { "\\sum_{\\substack{i<n\\\\j<m}} x",
            "the sum over stacked lines i is less than n, next line j is less than m, end lines of x" },
        { "\\lim_{\\substack{x\\to 0\\\\y\\to 0}} f",
            "the limit as stacked lines x approaches 0, next line y approaches 0, end lines of f" },
        { "\\operatorname{rank} A", "rank capital A" },
        { "\\operatorname*{argmax}_x f", "argmax sub x of f" },
        // A number ends where its row does.
        { "3\\frac{1}{2}", "3 1 over 2" },
        { "\\binom{10}{3} 0.2^3 0.8^7", "10 choose 3 0.2 cubed 0.8 to the power 7" },
        { "C_1 2^n + C_2 3^n", "capital C sub 1 2 to the power n plus capital C sub 2 3 to the power n" },
        { "\\sqrt{2} 10", "the square root of 2 10" },
        { "0.1\\overline{6}", "0.1 6 bar" },
        { "1 \\quad 2", "1 2" },
        { "10\\,000 \\cdot 12^2", "10000 multiplied by 12 squared" },
    };
    for (const auto& said : kSaid) {
        if (Words(said[0]) != said[1]) return Fail(std::string(said[0]) + ": " + Words(said[0]));
    }
    // Pairs that differ and were, or could be, said alike.
    static const char* const kPairs[][2] = {
        { "3\\frac{1}{2}", "\\frac{31}{2}" }, { "\\frac{1}{2}3", "\\frac{1}{23}" }, { "1\\binom{0}{5}", "\\binom{10}{5}" },
        { "a \\pmod{n}", "a \\bmod n" }, { "\\bmod n", "mod n" }, { "\\substack{a\\\\b}", "ab" },
        { "\\substack{a\\\\b}c", "\\substack{a\\\\bc}" }, { "\\substack{a\\\\b}", "\\begin{pmatrix} a \\\\ b \\end{pmatrix}" },
        { "x_1 2", "x_{12}" }, { "x^1 2", "x^{12}" }, { "\\not{1}2", "\\not{12}" }, { "\\hat{1}2", "\\hat{12}" },
        { "A\\overline{B}", "\\overline{AB}" }, { "a\\hat{b}", "\\widehat{ab}" },
        { "a\\vec{b}", "\\overrightarrow{ab}" }, { "x\\overline{ab}", "\\frac{\\bar{x}}{ab}" },
        { "a\\underline{b}", "\\underline{ab}" }, { "\\hat{x}_i", "\\hat{x_i}" },
        { "\\frac{1}{k}^2", "\\frac{1}{k^2}" }, { "\\left(\\frac{1}{k}\\right)^2", "\\frac{1}{k^2}" },
        { "ab^2", "{ab}^2" }, { "x_i^2", "{x_i}^2" }, { "x_{i^2}", "x_i^2" }, { "x^{ab}", "x^a b" },
        { "x_{ab}", "x_a b" }, { "\\sqrt{x}y", "\\sqrt{xy}" }, { "\\sqrt{x}^2", "\\sqrt{x^2}" },
        { "\\sqrt[n]{x}y", "\\sqrt[n]{xy}" }, { "x\\frac{a}{b}", "\\frac{xa}{b}" },
        { "\\frac{a}{b}c", "\\frac{a}{bc}" }, { "\\frac{\\frac{a}{b}}{c}", "\\frac{a}{\\frac{b}{c}}" },
        { "a\\binom{b}{c}", "\\binom{ab}{c}" }, { "\\binom{n}{k}", "{n \\atop k}" },
        { "\\binom{n}{k}", "\\frac{n}{k}" }, { "\\sum_C", "\\frac{\\sum}{C}" }, { "\\sum_{a}^{b}c", "\\sum_{a}^{bc}" },
        { "\\int_a b", "\\int_{ab}" }, { "\\lim_{x} y", "\\lim_{xy}" }, { "\\sin^2 x", "\\sin x^2" },
        { "\\log_2 x", "\\log_{2x}" }, { "a \\cdot b", "\\dot{a} b" }, { "a \\cdot b", "a \\times b" },
        { "\\hbar", "\\bar{h}" }, { "\\subset", "\\subseteq" }, { "\\theta", "\\vartheta" }, { "\\phi", "\\varphi" },
        { "\\sigma", "\\varsigma" }, { "\\pi", "\\varpi" }, { "\\pi", "pi" }, { "n", "N" }, { "\\delta", "\\Delta" },
        { "x^*", "x*" }, { "x'", "x^1" }, { "\\sum'_a b", "\\sum_a b" }, { "\\not{ab}", "\\not{a}b" },
        { "\\hat{\\not{a}}", "\\not{\\hat{a}}" }, { "b^{\\not2}", "b^2" },
        { "\\underbrace{a}'_b", "\\underbrace{a}_b" }, { "f'^2", "f^{2'}" }, { "\\neg =", "\\neq" }, { "\\mathbf{x}", "x" },
        { "\\mathbb{R}", "R" }, { "\\mathcal{L}", "L" }, { "\\boxed{x}", "x" }, { "\\boxed{a}b", "\\boxed{ab}" },
        { "\\cancel{x}", "x" }, { "\\overset{a}{b}", "\\underset{a}{b}" }, { "\\overset{a}{b}", "b^a" },
        { "\\xrightarrow{f}", "\\to f" }, { "\\underbrace{ab}_{c}", "\\underbrace{ab_c}" },
        { "\\underbrace{ab}", "\\overbrace{ab}" }, { "{}^{14}C", "14C" },
        { "\\begin{pmatrix} a, b \\end{pmatrix}", "\\begin{pmatrix} a & b \\end{pmatrix}" },
        { "\\begin{pmatrix} a & b \\end{pmatrix}", "\\begin{pmatrix} a \\\\ b \\end{pmatrix}" },
        { "\\begin{pmatrix} a \\end{pmatrix}", "\\begin{bmatrix} a \\end{bmatrix}" },
        { "\\begin{pmatrix} a \\end{pmatrix}", "\\begin{vmatrix} a \\end{vmatrix}" },
        { "\\begin{cases} a \\\\ b \\end{cases}", "\\begin{matrix} a \\\\ b \\end{matrix}" },
        { "\\begin{pmatrix} a \\end{pmatrix}b", "\\begin{pmatrix} ab \\end{pmatrix}" }, { "x \\tag{1}", "x 1" },
    };
    size_t alike = 0;
    for (const auto& pair : kPairs) {
        if (Words(pair[0]) != Words(pair[1])) continue;
        alike++;
        Fail(std::string(pair[0]) + " and " + pair[1] + " are both: " + Words(pair[0]));
    }
    // Every formula of up to three levels of these forms: one that is said as another has its structure.
    const std::vector<std::string> atoms = { "a", "B", "2", "\\alpha", "22" };
    static const char* const kForms[] = {
        "\\hat{1}", "\\overline{1}", "\\underline{1}", "\\vec{1}", "\\overrightarrow{1}", "\\overbrace{1}", "\\sqrt{1}",
        "{1}^2", "{1}'", "\\left(1\\right)", "\\boxed{1}", "\\sum_{1}", "\\lim_{1}", "\\sin 1",
        "\\begin{pmatrix}1\\end{pmatrix}", "-1", "{1} {2}", "{1}+{2}", "{1},{2}", "\\frac{1}{2}", "\\binom{1}{2}",
        "{1}^{2}", "{1}_{2}", "\\sqrt[1]{2}", "\\sum_{1}{2}", "\\int_{1}^{2}", "\\overset{1}{2}", "\\underbrace{1}_{2}",
        "\\lim_{1\\to 2}", "\\begin{pmatrix}1&2\\end{pmatrix}", "\\begin{cases}1\\\\2\\end{cases}", "\\sin^{1}{2}",
        "{1 \\atop 2}", "\\pmod{1}", "{1}\\bmod{2}", "\\substack{1\\\\2}", "\\sum_{\\substack{1\\\\2}}",
    };
    std::map<std::string, std::pair<std::string, std::string>> said;
    std::vector<std::string> made;
    const auto add = [&](const char* form, const std::string& first, const std::string& second) {
        std::string tex;
        for (const char* at = form; *at != '\0'; at++) {
            const bool power = *at == '2' && at != form && at[-1] == '^';   // {1}^2
            if (*at == '1') tex += first;
            else if (*at == '2' && !power) tex += second;
            else tex += *at;
        }
        const auto found = said.try_emplace(Words(tex), tex, Structure(tex));
        if (!found.second && found.first->second.second != Structure(tex)) {
            if (alike++ < 20) Fail(found.first->second.first + " and " + tex + " are both: " + found.first->first);
        }
        if (made.size() < 4096) made.push_back(tex);
    };
    for (const char* form : kForms) {
        for (const std::string& first : atoms) {
            const std::string_view shape(form);
            const bool two = shape.find("2}") != std::string_view::npos || shape.find("\\\\2") != std::string_view::npos;
            for (const std::string& second : atoms) {
                add(form, first, second);
                if (!two) break;
            }
        }
    }
    const std::vector<std::string> level = std::move(made);
    made = std::vector<std::string>();
    for (const char* form : kForms) {
        for (const std::string& part : level) {
            add(form, part, atoms[0]);
            add(form, atoms[1], part);
            // A number beside each, to join with one it should not.
            add(form, part, atoms[2]);
            add(form, atoms[2], part);
        }
    }
    if (said.size() < 9000) return Fail("too few formulas compared: " + std::to_string(said.size()));
    return alike == 0;
}

} // namespace spoken_tests
