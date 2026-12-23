// SPDX-License-Identifier: Apache-2.0

// How the parts of a document look on its pages, in both renderers: tabs, the last line's end and long
// lines in code. Uses Build of tests/core_tests.cpp, inside its anonymous namespace.

namespace page_look_tests {

const std::string kUnicode = "Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87\n\n";

// What a page draws, in order: text at its baseline (the bytes of a standard font's string, else its CIDs in
// hexadecimal) and filled rectangles.
struct Mark {
    size_t page = 0;
    bool text = false;
    std::string shown;   // the text, or the rectangle's colour
    std::string font;
    double x = 0.0, y = 0.0, size = 0.0;   // y: the baseline, or the rectangle's bottom
    double width = 0.0, height = 0.0;
    double Top() const { return y + height; }
};

// The operators of the pages' content, whose streams are the only ones with "\nq " or "Q\n" that
// the default build leaves uncompressed.
std::vector<Mark> Marks(const std::string& pdf) {
    std::vector<Mark> marks;
    size_t page = 0;
    for (size_t at = pdf.find("stream\n"); at != std::string::npos; at = pdf.find("stream\n", at)) {
        at += 7;
        const size_t end = pdf.find("endstream", at);
        if (end == std::string::npos) break;
        const std::string content = pdf.substr(at, end - at);
        at = end + 9;
        if (content.rfind("q ", 0) != 0 || content.find("Q\n") == std::string::npos) continue;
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
    std::string pdf;   // the rows of the document's own font, by where they begin
    if (!Build(kUnicode + "```\n        " + solid + " " + solid + "\n```\n", pdf)) return false;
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

bool Check() {
    return CheckCodeTabs() && CheckCodeEnd() && CheckLongCode();
}

} // namespace page_look_tests
