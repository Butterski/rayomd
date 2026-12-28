// SPDX-License-Identifier: Apache-2.0

// How the parts of a document look on its pages, in both renderers: tabs, the last line's end and long
// lines in code; quotes as one panel; the edges of lists; pages that begin in nested blocks; headings
// and what follows them. Uses Build of tests/core_tests.cpp, inside its anonymous namespace.

namespace page_look_tests {

const std::string kUnicode = "Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87\n\n";

// What a page draws, in order: text at its baseline (the bytes of its string, two a character
// in the document's own font) and filled rectangles.
struct Mark {
    size_t page = 0;
    bool text = false;
    std::string shown;   // the text, or the rectangle's colour
    std::string font;
    double x = 0.0, y = 0.0, size = 0.0;   // y: the baseline, or the rectangle's bottom
    double width = 0.0, height = 0.0;
    double Top() const { return y + height; }
};

// The operators of the pages' content, whose streams, tagged or not, are the only ones that begin so and have
// a "Q\n": the default build leaves them uncompressed.
std::vector<Mark> Marks(const std::string& pdf) {
    std::vector<Mark> marks;
    size_t page = 0;
    for (size_t at = pdf.find("stream\n"); at != std::string::npos; at = pdf.find("stream\n", at)) {
        at += 7;
        const size_t end = pdf.find("endstream", at);
        if (end == std::string::npos) break;
        const std::string content = pdf.substr(at, end - at);
        at = end + 9;
        if ((content[0] != 'q' && content[0] != '/') || content.find("Q\n") == std::string::npos) continue;
        std::vector<std::string> operands;
        Mark mark;
        mark.page = page++;
        std::string rgb;
        for (size_t c = 0; c < content.size();) {
            if (std::isspace(static_cast<unsigned char>(content[c]))) {
                c++;
                continue;
            }
            std::string token;
            if (content[c] == '(') {
                for (c++; c < content.size() && content[c] != ')'; c++) {
                    if (content[c] == '\\') c++;
                    token += content[c];
                }
                c++;
            } else {
                while (c < content.size() && !std::isspace(static_cast<unsigned char>(content[c]))) token += content[c++];
            }
            const auto number = [&](size_t back) { return std::atof(operands[operands.size() - back].c_str()); };
            if (token == "rg" && operands.size() >= 3) {
                rgb = operands[operands.size() - 3] + ' ' + operands[operands.size() - 2] + ' ' + operands.back();
            } else if (token == "RG") {
                rgb.clear();   // what is stroked has no colour here
            } else if (token == "Tf" && operands.size() >= 2) {
                mark.font = operands[operands.size() - 2];
                mark.size = number(1);
            } else if (token == "Tm" && operands.size() >= 6) {
                mark.x = number(2);
                mark.y = number(1);
            } else if (token == "Tj" && !operands.empty()) {
                Mark shown = mark;
                shown.text = true;
                shown.shown = operands.back();
                marks.push_back(shown);
            } else if (token == "re" && operands.size() >= 4) {
                Mark box;
                box.page = mark.page;
                box.shown = rgb;
                box.x = number(4);
                box.y = number(3);
                box.width = number(2);
                box.height = number(1);
                marks.push_back(box);
            } else {
                operands.push_back(token);
                continue;
            }
            operands.clear();
        }
    }
    return marks;
}

bool Fail(const char* what) {
    std::cerr << "page look mismatch: " << what << std::endl;
    return false;
}

bool Near(double a, double b) { return std::fabs(a - b) < 0.02; }

// The first text that begins with `text`, or null.
const Mark* Find(const std::vector<Mark>& marks, const std::string& text) {
    for (const Mark& mark : marks) {
        if (mark.text && mark.shown.rfind(text, 0) == 0) return &mark;
    }
    return nullptr;
}

// Text of a page of the standard fonts as it is, or of the document's own font through a word it has.
bool Same(const std::string& a, const std::string& b) {
    std::string first, second;
    return Build(a, first) && Build(b, second) && first == second;
}

// A tab goes to the next stop of four characters, whatever stands before it, with and without colours.
bool CheckCodeTabs() {
    const std::string tabs = "\tif ok {\n\t\tgo()\nname\tsize\nabc\tx\ty\nabcd\tz\n";
    const std::string blanks = "    if ok {\n        go()\nname    size\nabc x   y\nabcd    z\n";
    for (const std::string& before : { std::string("Code\n\n"), kUnicode, std::string("caf\xC3\xA9\n\n") }) {
        for (const char* const language : { "", "go" }) {
            const std::string fence = before + "```" + language + "\n";
            if (!Same(fence + tabs + "```\n", fence + blanks + "```\n")) return Fail("tabs in code");
        }
    }
    // A letter of more than a byte is one character.
    if (!Same(kUnicode + "```\n\xC5\xBC\tx\n```\n", kUnicode + "```\n\xC5\xBC   x\n```\n") ||
        !Same("caf\xC3\xA9\n\n```\n\xC3\xA9\tx\n```\n", "caf\xC3\xA9\n\n```\n\xC3\xA9   x\n```\n")) {
        return Fail("a tab after a letter outside ASCII");
    }
    // Courier shows the letters of a Latin document in code too.
    std::string pdf;
    if (!Build("caf\xC3\xA9\n\n```\ncaf\xC3\xA9\n```\n\n```c\ncaf\xC3\xA9();\n```\n", pdf)) return false;
    size_t shown = 0;
    for (const Mark& mark : Marks(pdf)) shown += mark.text && mark.font == "/F3" && mark.shown.rfind("caf\xE9", 0) == 0;
    return shown == 2 || Fail("a Latin letter in code");
}

// The tint ends as far below the last line's baseline as it begins above the first line's letters: no
// empty line. An empty block keeps one.
bool CheckCodeEnd() {
    for (const std::string& before : { std::string("Code\n\n"), kUnicode }) {
        for (const char* const language : { "", "c" }) {
            std::string pdf;
            if (!Build(before + "```" + language + "\nint a;\nint b;\n```\n\nText\n", pdf)) return false;
            double bottom = 1e9, top = 0.0, first = 0.0, last = 0.0;
            size_t tiles = 0;
            for (const Mark& mark : Marks(pdf)) {
                if (!mark.text && mark.shown == "0.95 0.95 0.93") {
                    bottom = std::min(bottom, mark.y);
                    top = std::max(top, mark.Top());
                    tiles++;
                } else if (mark.text && mark.size == 9.5) {
                    if (first == 0.0) first = mark.y;
                    last = mark.y;
                }
            }
            const double above = top - (first + 9.5 * 0.76), below = last - bottom;
            if (tiles != 2 || std::fabs(above - below) > 0.5) return Fail("the room above and below code");
        }
    }
    std::string pdf;
    if (!Build("```\n```\n\nText\n", pdf)) return false;
    size_t tiles = 0;
    for (const Mark& mark : Marks(pdf)) tiles += !mark.text && mark.shown == "0.95 0.95 0.93";
    return tiles == 1 || Fail("an empty code block");
}

// A line too long for the block ends at a blank, or behind a slash or a hyphen, and goes on under its
// own first character; one without any is cut where the block ends.
bool CheckLongCode() {
    const std::string solid(100, 'x');
    for (const char* const language : { "", "sh" }) {
        std::string pdf;
        if (!Build(std::string("```") + language + "\n"
                "    curl -LO https://example.com/releases/latest/download/some-rather-long-name-x64-static.tar.gz and more\n"
                "echo one two three four five six seven eight nine ten eleven twelve thirteen fourteen\n" + solid + "\n```\n", pdf)) {
            return false;
        }
        std::vector<std::string> rows;
        double baseline = 0.0;
        for (const Mark& mark : Marks(pdf)) {
            if (!mark.text) continue;
            if (mark.y != baseline) rows.emplace_back();
            baseline = mark.y;
            rows.back() += mark.shown;
        }
        const std::vector<std::string> expected = {
            "    curl -LO https://example.com/releases/latest/download/some-rather-long-name-",
            "    x64-static.tar.gz and more", "echo one two three four five six seven eight nine ten eleven twelve thirteen",
            "fourteen", std::string(82, 'x'), std::string(18, 'x') };
        if (rows != expected) {
            for (const std::string& row : rows) std::cerr << row << std::endl;
            return Fail("long lines of code");
        }
    }
    // The rows of the document's own font, by where they begin: each word is wider than a row in the narrowest of them.
    std::string pdf;
    const std::string wide(250, 'x');
    if (!Build(kUnicode + "```\n        " + wide + " " + wide + "\n```\n", pdf)) return false;
    const std::vector<Mark> marks = Marks(pdf);
    size_t rows = 0;
    std::string blanks;
    for (const Mark& mark : marks) {
        if (!mark.text || mark.size != 9.5) continue;
        if (blanks.empty()) blanks = mark.shown.substr(0, 1 + 8 * 4);
        if (mark.shown.rfind(blanks, 0) != 0) return Fail("the indent of a long line's rows");
        rows++;
    }
    return rows > 2 || Fail("the rows of a long line");
}

const std::string kTint = "0.94 0.95 0.96";
const std::string kPlainBar = "0.45 0.62 0.72";

std::string Repeat(const std::string& text, size_t count) {
    std::string out;
    for (size_t index = 0; index < count; index++) out += text;
    return out;
}

TinyPdf::PdfOptions Options() {
    TinyPdf::PdfOptions options;
    options.style = TinyPdf::PdfStyle::Modern;
    options.sourcePath = std::string(RAYOMD_TEST_SOURCE_DIR) + "/tester.md";
    options.allowUnsafeLocalImages = true;
    return options;
}

// A quote is one panel on each of its pages, behind all of its text, with one bar as high; a quote in it has
// a bar of its own on it, and its lists have the markers of other lists.
bool CheckQuotePanel() {
    const std::string quote = "> First paragraph.\n>\n> ## Heading\n>\n> Second.\n>\n> - bullet\n>   - nested\n> - [x] task\n>\n>   more\n>\n"
        "> 1. one\n> 2. two\n>\n> > inner\n> >\n> > inner two\n>\n> ```\n> code\n> ```\n>\n> | a | b |\n> |---|---|\n> | 1 | 2 |\n>\n> last\n";
    for (const std::string& before : { std::string("Text\n\n"), kUnicode }) {
        std::string pdf;
        if (!Build(before + quote + "\n> [!NOTE]\n> alert\n", pdf)) return false;
        std::vector<Mark> tints, bars, texts;
        for (const Mark& mark : Marks(pdf)) {
            if (mark.text) texts.push_back(mark);
            else if (mark.shown == kTint) tints.push_back(mark);
            else if (mark.width == 3.0) bars.push_back(mark);
        }
        if (tints.size() != 2 || bars.size() != 3) return Fail("the panels of quotes");
        const Mark& panel = tints[0];
        const Mark& inner = bars[1];
        if (!Near(bars[0].y, panel.y) || !Near(bars[0].height, panel.height) || !Near(bars[0].x, panel.x) || panel.width != 487.0) {
            return Fail("a quote's bar");
        }
        if (inner.x < panel.x + 10.0 || inner.y < panel.y || inner.Top() > panel.Top() || inner.shown != kPlainBar) {
            return Fail("a quote in a quote");
        }
        size_t quoted = 0;
        for (const Mark& text : texts) quoted += text.y > panel.y + 2.0 && text.y + text.size * 0.7 < panel.Top() && text.x >= panel.x + 14.0;
        if (quoted < 19 || tints[1].Top() > panel.y - 3.0) return Fail("the text of a quote");
        if (CountOccurrences(pdf, " cm 0.08 g ") != 1 || CountOccurrences(pdf, " cm 0.08 G ") != 1 || CountOccurrences(pdf, " 1 J 1 j ") != 1) {
            return Fail("the markers of a list in a quote");
        }
    }
    return true;
}

// A quote over pages has a panel on each, from the top of the text to its bottom, and none where it has no
// text: a picture that does not fit the page takes the quote with it. Page footnotes are not quoted. Tagged
// pages keep their marks.
bool CheckQuotePages() {
    std::string pdf;
    for (const std::string& before : { std::string("Text\n\n"), kUnicode }) {
        if (!Build(before + Repeat("> A paragraph of the quote.\n>\n", 100), pdf)) return false;
        std::vector<Mark> tints;
        std::vector<double> lowest(8, 1e9), highest(8, 0.0);
        for (const Mark& mark : Marks(pdf)) {
            if (!mark.text && mark.shown == kTint) tints.push_back(mark);
            if (mark.text && mark.page < 8) {
                lowest[mark.page] = std::min(lowest[mark.page], mark.y);
                highest[mark.page] = std::max(highest[mark.page], mark.y);
            }
        }
        if (tints.size() != 3) return Fail("a quote's pages");
        for (size_t page = 0; page < 3; page++) {
            const double below = lowest[page] - tints[page].y;
            if (tints[page].page != page || below < 3.0 || below > 14.0 || tints[page].y < 51.0 ||
                (page > 0 && (tints[page].Top() < highest[page] + 11.5 || tints[page].Top() > 792.1))) {
                return Fail("a quote's panel on a page");
            }
        }
    }
    const std::string picture = "docs/assets/branding/rayomd.png";
    for (const bool tagged : { false, true }) {
        for (size_t lines = 20; lines < 36; lines++) {
            TinyPdf::PdfOptions options = Options();
            options.pdfua = tagged;
            const std::string text = Repeat("Line.\n\n", lines) + "> ![x](" + picture + ")\n>\n> After.\n";
            if (!TinyPdf::BuildPdf(text, options, pdf).Ok()) return false;
            size_t panels = 0;
            for (const Mark& mark : Marks(pdf)) panels += !mark.text && mark.shown == kTint;
            if (panels != 1) return Fail("the panel of a quote that begins on the next page");
        }
    }
    // Notes at the foot of a page a quote goes over, one with a quote of its own.
    for (const bool tagged : { false, true }) {
        TinyPdf::PdfOptions options = Options();
        options.footnotes = TinyPdf::FootnotePlacement::Page;
        options.pdfua = tagged;
        const std::string text = "> Quoted[^a] and[^b].\n>\n" + Repeat("> A paragraph of the quote.\n>\n", 60) +
            "\n[^a]: The note.\n\n    # In it\n[^b]: Another.\n\n    > Its quote.\n";
        if (!TinyPdf::BuildPdf(text, options, pdf).Ok() ||
            CountOccurrences(pdf, "BDC\n") + CountOccurrences(pdf, "BMC\n") != CountOccurrences(pdf, "EMC\n")) {
            return Fail("a quote over a page's footnotes");
        }
        if (tagged) continue;
        std::vector<Mark> tints;
        const std::vector<Mark> marks = Marks(pdf);
        for (const Mark& mark : marks) {
            if (!mark.text && mark.shown == kTint) tints.push_back(mark);
        }
        const Mark* const heading = Find(marks, "In it");
        if (tints.size() != 3 || heading == nullptr || heading->size != 26.0 || heading->x != 54.0 + 16.0 ||
            pdf.find("q 0.08 0.08 0.08 rg BT /F1 9.78 Tf") == std::string::npos) {
            return Fail("a footnote below a quote");
        }
    }
    return true;
}

// Everything in an item stands on one edge: a wrapped line and a later paragraph under the first line's text,
// whatever the marker, which stands before it.
bool CheckListEdges() {
    const std::string longText = Repeat("words of an item ", 12);
    const std::string list = "- " + longText + "\n\n  second\n\n- [ ] " + longText + "\n\n  second\n\nText.\n\n1. " + longText +
        "\n\n   second\n\n2. two\n\nText.\n\n10. " + longText + "\n\n    second\n\n11. x\n";
    for (const std::string& before : { std::string("Text\n\n"), kUnicode }) {
        std::string pdf;
        if (!Build(before + list, pdf)) return false;
        std::map<double, size_t> edges;
        size_t left = 0;
        for (const Mark& mark : Marks(pdf)) {
            if (mark.text && mark.x > 78.0) edges[mark.x]++;
            else if (mark.text && mark.x > 54.0) left++;
        }
        if (edges.size() != 1 || edges.begin()->second < 14 || left != 4) return Fail("the edge of a list's text");
    }
    // Nested ones too, their numbers right against it.
    std::string pdf;
    if (!Build("- a\n\n  1. one\n  2. two\n\n     more\n\n  - b\n", pdf)) return false;
    const std::vector<Mark> marks = Marks(pdf);
    const Mark* const one = Find(marks, "one");
    const Mark* const more = Find(marks, "more");
    const Mark* const b = Find(marks, "b");
    return (one != nullptr && more != nullptr && b != nullptr && one->x == more->x && one->x == b->x) || Fail("a nested list's edge");
}

// A new page inside of nested lists and quotes has its text from the page's top to its bottom, at full width.
bool CheckNestedPages() {
    const auto extents = [](const std::string& markdown, double& top, double& bottom) {
        std::string pdf;
        if (!Build(markdown, pdf)) return false;
        top = 0.0;
        bottom = 1e9;
        for (const Mark& mark : Marks(pdf)) {
            if (mark.text && mark.page == 1) {
                top = std::max(top, mark.y);
                bottom = std::min(bottom, mark.y);
            }
        }
        return true;
    };
    for (const std::string& before : { std::string("Text\n\n"), kUnicode }) {
        double flatTop = 0.0, flatBottom = 0.0, top = 0.0, bottom = 0.0;
        if (!extents(before + Repeat("- item\n", 120), flatTop, flatBottom)) return false;
        const std::string nested[] = { "- a\n  - b\n    - c\n" + Repeat("      - item\n", 120), "> > > " + Repeat("- item\n> > > ", 120) + "end\n",
            "- a\n\n  > - b\n" + Repeat("  >   - item\n", 120) };
        for (const std::string& text : nested) {
            if (!extents(before + text, top, bottom)) return false;
            if (!Near(top, flatTop) || std::fabs(bottom - flatBottom) > 22.6) return Fail("a page inside of nested blocks");
        }
    }
    return true;
}

// A heading is on the page of what follows it: an image, a diagram, a table's head and first row, code, a
// formula and a quote's first line; so is a heading in a quote, whatever is above them.
bool CheckHeadingKeep() {
    struct Case {
        const char* name;
        std::string text;
        bool (*follows)(const Mark& mark);
    };
    const auto text = [](const Mark& mark) { return mark.text && (mark.shown == "next" || mark.shown == "next row"); };
    const std::string picture = "![x](docs/assets/branding/rayomd.png)\n";
    const Case cases[] = {
        { "an image", "## Head\n\n" + picture, nullptr },
        { "an image in a quote", "## Head\n\n> " + picture, nullptr },
        { "a diagram", "## Head\n\n```mermaid\nflowchart TD\n a --> b --> c --> d\n```\n", nullptr },
        { "a table", "## Head\n\n| a | b |\n|---|---|\n| " + Repeat("long cell ", 40) + "| next row |\n| x | y |\n", text },
        { "a quote", "## Head\n\n> next\n>\n> more\n", text },
        { "an alert", "## Head\n\n> [!TIP]\n> next\n", text },
        { "a quote's text", "> ## Head\n>\n> next\n", text },
        { "text", "## Head\n\nnext\n", text },
    };
    for (const Case& kept : cases) {
        for (size_t lines = 14; lines < 36; lines++) {
            std::string pdf;
            if (!TinyPdf::BuildPdf(Repeat("Line.\n\n", lines) + kept.text, Options(), pdf).Ok()) return false;
            const std::vector<Mark> marks = Marks(pdf);
            const Mark* const head = Find(marks, "Head");
            if (head == nullptr) return Fail(kept.name);
            if (kept.follows != nullptr) {
                const auto next = std::find_if(marks.begin(), marks.end(), kept.follows);
                if (next == marks.end() || next->page != head->page) {
                    std::cerr << "after " << lines << " lines" << std::endl;
                    return Fail(kept.name);
                }
                continue;
            }
            // The page of the picture's " Do".
            size_t page = 0;
            const size_t shown = pdf.find("/Im1 Do");
            for (size_t at = pdf.find("stream\nq "); at < shown; at = pdf.find("stream\nq ", at + 1)) page++;
            if (page != head->page + 1) {
                std::cerr << "after " << lines << " lines" << std::endl;
                return Fail(kept.name);
            }
        }
    }
    // An image as high as a page is made smaller for its heading, and one at the top of a page leaves none empty.
    for (const char* const before : { "", "# Head\n\n", "> " }) {
        std::string pdf;
        const TinyPdf::BuildResult result = TinyPdf::BuildPdf(std::string(before) + "<img src=\"docs/assets/branding/rayomd.png\" width=\"450\" height=\"900\">\n",
            Options(), pdf);
        if (!result.Ok() || result.pages != 1) return Fail("an image as high as a page");
    }
    return true;
}

// A formula in a heading is typeset in the table of contents as in the heading, and text in the bookmarks and the
// title; a tagged document's table has it as text.
bool CheckContentsFormulas() {
    const std::string body = "[TOC]\n\n## Energy $x^2$ here\n\nText.\n\n### Deeper $\\alpha$[^n]\n\nText.\n\n[^n]: Note.\n";
    for (const std::string& before : { std::string(), std::string("Latin caf\xC3\xA9\n\n"), kUnicode }) {
        std::string pdf;
        if (!Build(before + body, pdf)) return false;
        // Twice each formula: in the table and in the heading, the table's first and at the size of the text.
        std::vector<Mark> squares;
        for (const Mark& mark : Marks(pdf)) {
            if (mark.text && (mark.font == "/M2" || mark.font == "/M4") && mark.shown == "x") squares.push_back(mark);
        }
        if (squares.size() != 2 || squares[0].size > 13.0 || squares[1].size < 20.0 || pdf.find("x^2") != std::string::npos ||
            pdf.find("\\alpha") != std::string::npos) {
            return Fail("a formula in the table of contents");
        }
        // "Energy x\u00B2 here" and "Deeper \u03B1".
        if (CountOccurrences(pdf, "<FEFF0045006E00650072006700790020007800B200200068006500720065>") != 2) {
            return Fail("a formula in a bookmark or the title");
        }
        if (pdf.find("<FEFF004400650065007000650072002003B1>") == std::string::npos) return Fail("a Greek letter in a bookmark");
    }
    TinyPdf::PdfOptions options = Options();
    options.pdfua = true;
    std::string pdf;
    if (!TinyPdf::BuildPdf(kUnicode + body, options, pdf).Ok()) return false;
    size_t squares = 0;   // typeset in the table and in the heading, each a Formula
    for (const Mark& mark : Marks(pdf)) squares += mark.text && (mark.font == "/M2" || mark.font == "/M4") && mark.shown == "x";
    return (squares == 2 && CountOccurrences(pdf, "/Formula <</MCID") == 4) || Fail("a formula in a tagged table of contents");
}

// Columns as wide as their content wants: no word is cut while all fit side by side, and the columns fill the
// width; those of a table whose cells have a line in equal columns are equal. The head and the first row stay
// together.
bool CheckTableColumns() {
    const std::string word = "rayomd-6.1.1-linux-x64.tar.gz";
    const std::string latin = "\xC3\xA9t\xC3\xA9-\xC3\xA0-l\xE2\x80\x99\xC3\xA9l\xC3\xA9vation-\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9";
    const std::string wide = "| File | Size | What it is for |\n|---|---:|---|\n| " + word + " | 1,480 KB | " +
        Repeat("the build most people want ", 8) + "|\n| " + latin + " | 1 KB | x |\n";
    for (const std::string& before : { std::string("Text\n\n"), kUnicode }) {
        for (const char* const math : { "", "| $x$ | 2 | y |\n" }) {
            std::string pdf;
            if (!Build(before + wide + math, pdf)) return false;
            std::vector<Mark> cells;
            for (const Mark& mark : Marks(pdf)) {
                if (!mark.text && mark.shown.empty()) cells.push_back(mark);
            }
            if (cells.size() < 9 || !Near(cells[0].x, 54.0) || !Near(cells[0].x + cells[0].width, cells[1].x) ||
                !Near(cells[1].x + cells[1].width, cells[2].x) || !Near(cells[2].x + cells[2].width, 541.0)) {
                return Fail("the columns of a table");
            }
            if (cells[2].width < cells[0].width || cells[1].width > 80.0) return Fail("columns by their content");
            // The file's name is on one line: the rows are as high as the last column's text, and that of the
            // other name a line.
            if (cells[6].height > 22.7) return Fail("a word cut in a table");
        }
        std::string pdf;
        if (!Build(before + "| a | bb | ccc |\n|---|---|---|\n| 1 | 22 | three words here |\n", pdf)) return false;
        for (const Mark& mark : Marks(pdf)) {
            if (!mark.text && mark.shown.empty() && !Near(mark.width, 487.0 / 3.0)) return Fail("equal columns");
        }
    }
    return true;
}

// A word wider than its line is cut behind a slash or a hyphen near the line's end, plain, styled and in a
// table; one without them where the line is full.
bool CheckWideWords() {
    const std::string url = "https://example.com/a-rather-long-path/with/many/parts/that/go/on/and/on/until/the/line/is/full/and/then/some/more/"
        "and-again/until/there/is/no/room/for/it/in/a/narrow/font/either/not/by/far/and/more";
    for (const std::string& text : { url, "**b** " + url, "| a | b |\n|---|---|\n| " + url + " | " + url + " |" }) {
        for (const std::string& before : { std::string("Text\n\n"), kUnicode }) {
            std::string pdf;
            if (!Build(before + text + "\n", pdf)) return false;
            std::string shown;
            size_t rows = 0;
            for (const Mark& mark : Marks(pdf)) {
                std::string row;
                for (const char ch : mark.shown) row += ch != 0 ? std::string(1, ch) : std::string();
                if (!mark.text || row.size() < 8 || row.find('/') == std::string::npos) continue;
                shown += row;
                rows++;
                if (row.back() != '/' && row.back() != '-' && row.compare(row.size() - 4, 4, "more") != 0) return Fail("where a wide word is cut");
            }
            if (rows < 2 || shown.find(url) != 0) return Fail("a wide word's parts");
        }
    }
    std::string pdf;
    if (!Build(std::string(200, 'n'), pdf)) return false;
    const std::vector<Mark> marks = Marks(pdf);
    return (marks.size() == 3 && marks[0].shown.size() == marks[1].shown.size()) || Fail("a word without a place to cut it");
}

bool Check() {
    return CheckCodeTabs() && CheckCodeEnd() && CheckLongCode() && CheckQuotePanel() && CheckQuotePages() && CheckListEdges() &&
        CheckNestedPages() && CheckHeadingKeep() && CheckContentsFormulas() && CheckTableColumns() && CheckWideWords();
}

} // namespace page_look_tests
