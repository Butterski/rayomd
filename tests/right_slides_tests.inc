// SPDX-License-Identifier: Apache-2.0

// Needs <algorithm>, <cmath>, <filesystem>, <functional>, <string>, <vector>, rayomd/tiny_pdf.h; uses right_text_tests' reader of the
// lines of a PDF, ValidPdf and slides_tests.
// Slides with text from the right (slide_right.cpp, docs/development/native_rtl.md): the order of their lines and the side
// of their blocks, read back from the PDF. They need a font with the letters: DejaVu Sans, where it is installed. Included
// inside the anonymous namespace of tests/core_tests.cpp.

namespace right_slides_tests {

using right_text_tests::Backwards;
using right_text_tests::kDonya;
using right_text_tests::kKetab;
using right_text_tests::kSalam;
using right_text_tests::Line;
using right_text_tests::Lines;
using right_text_tests::Utf8;

bool Fail(const std::string& what) {
    std::cerr << "slides from the right: " << what << std::endl;
    return false;
}

bool At(double a, double b, double slack = 0.05) {
    return std::fabs(a - b) < slack;
}

// Of a slide of Marp's default theme: 78.5 pixels from its edges.
constexpr double kSlideLeft = 58.875, kSlideRight = 901.125;
const std::string kMarp = "---\nmarp: true\n---\n\n";

bool Build(const std::string& markdown, std::string& pdf) {
    TinyPdf::PdfOptions options;
    options.slides = TinyPdf::SlideSyntax::On;
    const TinyPdf::BuildResult result = TinyPdf::BuildPdf(markdown, options, pdf);
    return result.Ok() && result.missingCharacters == 0 && ValidPdf(pdf);
}

struct Rectangle {
    double x, bottom, width, height;
};
// The filled rectangles of a page, and the boxes of its round shapes: a bullet's.
std::vector<Rectangle> Shapes(const std::string& pdf, size_t page) {
    std::vector<Rectangle> shapes;
    const std::string content = slides_tests::Pages(pdf)[page].content;
    for (size_t at = 0; at < content.size();) {
        const size_t end = std::min(content.find('\n', at), content.size());
        const std::string line = content.substr(at, end - at);
        at = end + 1;
        Rectangle shape{};
        if (line.size() > 5 && line.compare(line.size() - 5, 5, " re f") == 0) {
            std::sscanf(line.c_str(), "%lf %lf %lf %lf", &shape.x, &shape.bottom, &shape.width, &shape.height);
            shapes.push_back(shape);
        } else if (line.size() > 4 && line.compare(line.size() - 4, 4, " h f") == 0 && line.find(" c ") != std::string::npos) {
            const std::vector<slides_tests::Point> points = slides_tests::Interpret(line).points;    // where its lines begin and end
            double left = 1e9, right = -1e9, bottom = 1e9, top = -1e9;
            for (const slides_tests::Point& point : points) {
                left = std::min(left, point.x), right = std::max(right, point.x);
                bottom = std::min(bottom, point.y), top = std::max(top, point.y);
            }
            shapes.push_back({ left, bottom, right - left, top - bottom });
        }
    }
    return shapes;
}

// Where `text` begins and ends on `line`.
std::pair<double, double> Place(const Line& line, const std::u32string& text) {
    const size_t at = line.text.find(text);
    const right_text_tests::Shown& last = line.parts[at + text.size() - 1];
    return { line.parts[at].x, last.x + last.width };
}

std::string All(const std::vector<Line>& lines) {
    std::string all;
    for (const Line& line : lines) all += "\n" + std::to_string(line.left) + " " + std::to_string(line.right) + " " + Utf8(line.text);
    return all;
}

// A deck from the right: its title, text, list, quote, code and table.
bool CheckRight() {
    const std::u32string salam = Backwards(kSalam), donya = Backwards(kDonya), ketab = Backwards(kKetab);
    std::string pdf;
    if (!Build("---\nmarp: true\nheader: " + Utf8(kSalam + U" Rayo") + "\n---\n\n# " +
            Utf8(kSalam + U" RayoMD\n\n" + kKetab + U" and `x = 5` [" + kDonya + U" b](https://example.com/).\n\n1. " + kKetab + U"\n2. Book one\n\n- " + kDonya + U"\n  - " + kSalam +
                U" a\n\n> " + kKetab + U" " + kDonya + U"\n\n---\n\n| " + kSalam + U" | b | c |\n|---|---|--:|\n| 1 | " + kKetab + U" | x y z |\n| w " + kDonya +
                U" | 2 | v |\n\n```python\nx = \"" + kSalam + U" " + kDonya + U"\" # " + kKetab + U" b\n```\n\nText $a+b$ " + kSalam + U"\n"), pdf)) {
        return Fail("a deck");
    }
    const std::vector<Line> lines = Lines(pdf);
    const Line* const header = Find(lines, U"Rayo " + salam);
    const Line* const title = Find(lines, U"RayoMD " + salam);
    const Line* const paragraph = Find(lines, U"x = 5");
    const Line* const one = Find(lines, ketab + U".1");
    const Line* const two = Find(lines, U"Book one.2");
    const Line* const inner = Find(lines, U"a " + salam);
    const Line* const quote = Find(lines, donya + U" " + ketab);
    if (header == nullptr || title == nullptr || paragraph == nullptr || one == nullptr || two == nullptr || inner == nullptr || quote == nullptr) return Fail("the lines of a deck:" + All(lines));
    // The link has a letter from the right, so its words go with the text's; the code between runs from the left. No blank is
    // written between text of two styles.
    if (paragraph->text != U".b " + donya + U"x = 5and " + ketab) return Fail("a line with code and a link: " + Utf8(paragraph->text));
    if (header->left > 23.0 || !At(title->right, kSlideRight) || !At(paragraph->right, kSlideRight) || paragraph->left < 400.0) return Fail("where the header, the title and a paragraph stand");

    // The items' text ends in one line, the numbers right of it, what is nested further in; bullets are right of their text.
    const double edge = Place(*one, ketab).second;
    if (!At(edge, Place(*two, U"Book one").second) || Place(*one, U".1").first < edge + 3.0 || one->right > kSlideRight || inner->right > edge - 20.0) return Fail("a list's edge:" + All(lines));
    const std::vector<Rectangle> shapes = Shapes(pdf, 0);
    const auto has = [&shapes](const std::function<bool(const Rectangle&)>& is) { return std::any_of(shapes.begin(), shapes.end(), is); };
    const Line* const outer = &*std::find_if(lines.begin(), lines.end(), [&](const Line& line) { return line.text == donya; });
    if (!has([&](const Rectangle& shape) { return shape.x > outer->right + 3.0 && shape.x + shape.width < kSlideRight && std::fabs(shape.bottom + shape.height * 0.5 - outer->y) < 12.0 && shape.width < 9.0; }) ||
        has([&](const Rectangle& shape) { return shape.width < 9.0 && shape.x + shape.width < outer->left; })) {
        return Fail("a bullet at the right of its text");
    }
    // The quote's bar ends at the column's right edge, its text before that.
    if (!has([&](const Rectangle& shape) { return At(shape.x + shape.width, kSlideRight) && shape.width < 8.0 && shape.bottom < quote->y && shape.bottom + shape.height > quote->y; }) || quote->right > kSlideRight - 10.0) {
        return Fail("a quote's bar");
    }
    // The tile of the code and the link's place are where their letters are.
    const std::pair<double, double> code = Place(*paragraph, U"x = 5"), link = { Place(*paragraph, U"b").first, Place(*paragraph, donya).second };
    if (!has([&](const Rectangle& shape) { return shape.x < code.first && shape.x > code.first - 12.0 && shape.x + shape.width > code.second && shape.x + shape.width < code.second + 12.0; })) return Fail("the tile of code");
    double place[4] = {};
    const size_t annotation = pdf.find("/Rect [");
    if (annotation == std::string::npos || std::sscanf(pdf.c_str() + annotation, "/Rect [%lf %lf %lf %lf", &place[0], &place[1], &place[2], &place[3]) != 4 || !At(place[0], link.first) || !At(place[2], link.second)) {
        return Fail("a link's place: " + std::to_string(place[0]) + " to " + std::to_string(place[2]) + ", not " + std::to_string(link.first) + " to " + std::to_string(link.second));
    }

    // The table: its first column at the right, a cell on the side its text begins on, one of a column aligned right there.
    const Line* const head = Find(lines, U"b" + salam);
    const Line* const row = Find(lines, ketab + U"1");
    const Line* const last = Find(lines, U"2" + donya + U" w");
    if (head == nullptr || row == nullptr || last == nullptr || head->text.front() != U'c') return Fail("a table's columns:" + All(lines));
    const double column = Place(*row, U"x y z").second;
    if (!At(Place(*head, U"c").second, column) || !At(Place(*last, U"v").second, column) || Place(*row, ketab).first < column + 5.0 || Place(*row, U"1").first < Place(*row, ketab).second + 5.0 ||
        head->right > kSlideRight || head->right < kSlideRight - 60.0) {
        return Fail("a table from the right:" + All(lines));
    }
    // Code from the left: its tokens in order, the words of the string and the comment as in any text.
    const Line* const source = Find(lines, U"x = \"" + donya + U" " + salam + U"\"# " + ketab + U" b");
    if (source == nullptr || source->left > kSlideLeft + 20.0) return Fail("code with text from the right:" + All(lines));
    // The formula keeps its place between the words.
    const Line* const formula = Find(lines, U"Text");
    if (formula == nullptr || !At(formula->right, kSlideRight) || formula->text != salam + U"Text" || Place(*formula, U"Text").first - Place(*formula, salam).second < 30.0) return Fail("a line with a formula:" + All(lines));
    return true;
}

// A deck from the left keeps its sides; a block from the right in it stands at the right, columns where they are.
bool CheckLeft() {
    const std::u32string salam = Backwards(kSalam), donya = Backwards(kDonya), ketab = Backwards(kKetab);
    std::string pdf;
    if (!Build(kMarp + "# Title " + Utf8(kSalam + U"\n\nText (" + kDonya + U") b\n\n" + kKetab + U" 12 a\n\n- one\n- " + kSalam + U"\n\n1. " + kDonya + U"\n"), pdf)) return Fail("a deck from the left");
    std::vector<Line> lines = Lines(pdf);
    if (lines.size() != 6 || lines[0].text != U"Title " + salam || !At(lines[0].left, kSlideLeft) || lines[1].text != U"Text (" + donya + U") b" || !At(lines[1].left, kSlideLeft) ||
        lines[2].text != U"a 12 " + ketab || !At(lines[2].right, kSlideRight) || !At(lines[3].left, lines[4].left) || lines[4].text != salam || lines[5].text != donya + U".1" || lines[5].left < 700.0) {
        return Fail("a deck from the left:" + All(lines));
    }
    // Slidev's two columns: text from the right ends where each of them does.
    if (!Build("---\nlayout: two-cols\n---\n\n" + Utf8(kSalam + U" left\n\n::right::\n\n" + kKetab + U" right\n\nabc\n\n---\nlayout: center\nclass: text-center\n---\n\n" + kDonya + U" b\n\n---\nclass: text-left\n---\n\n" + kKetab +
            U" side\n"), pdf)) {
        return Fail("a deck of columns");
    }
    lines = Lines(pdf);
    if (lines.size() != 4 || lines[0].text != U"left " + salam + U"right " + ketab || !At(Place(lines[0], salam).second, 480.0) || !At(lines[0].right, 905.143) ||
        !At(lines[1].left, 480.0)) {
        return Fail("two columns:" + All(lines));
    }
    if (lines[2].text != U"b " + donya || !At(lines[2].left + lines[2].right, 960.0, 0.2) || lines[3].left > 80.0) return Fail("text in the middle, and on the side its slide gives:" + All(lines));
    return true;
}

// A paragraph on several lines: broken as it is read, each line at the right and in its order, also in a list and smaller.
bool CheckBroken() {
    std::u32string longer;
    for (int word = 0; word < 90; word++) longer += (word != 0 ? U" " : U"") + (word % 7 == 0 ? U"word" + std::u32string(1, char32_t(U'a' + word / 7)) : word % 2 == 0 ? kKetab : kSalam);
    for (const bool item : { false, true }) {
        const std::string filler = item ? right_text_tests::Utf8(U"\n\n" + kSalam + U"\n\n" + kSalam + U"\n\n" + kSalam + U"\n\n" + kSalam + U"\n\n" + kSalam + U"\n\n" + kSalam + U"\n") : std::string();
        std::string pdf;
        if (!Build(kMarp + (item ? "- " : "") + Utf8(kDonya + U" " + longer + U" " + kDonya) + filler, pdf)) return Fail("a long paragraph");
        const std::vector<Line> lines = Lines(pdf);
        std::u32string read;
        for (const Line& line : lines) {
            if (line.text == Backwards(kSalam)) break;
            // Sizes are written with two decimals, which over a line adds up.
            if (!At(line.right, lines[0].right, 0.3) || line.left < kSlideLeft - 0.3) return Fail("the lines of a paragraph are flush right:" + All(lines));
            for (size_t end = line.text.size(); end > 0;) {
                const size_t blank = line.text.rfind(U' ', end - 1);
                const size_t begin = blank == std::u32string::npos ? 0 : blank + 1;
                const std::u32string word = line.text.substr(begin, end - begin);
                read += (word[0] < 0x80 ? word : Backwards(word)) + U" ";
                end = blank == std::u32string::npos ? 0 : blank;
            }
        }
        if (lines.size() < 4 || read != kDonya + U" " + longer + U" " + kDonya + U" ") return Fail("the words of a paragraph in the order they are read: " + Utf8(read));
    }
    // A word wider than the slide, and one of many styles, stay on it.
    std::u32string word, styles;
    for (int at = 0; at < 600; at++) word += kSalam, styles += at % 2 == 0 ? U"**\u0633**\u0644" : U"*\u0645*\u0627";
    std::string pdf;
    if (!Build(kMarp + Utf8(word + U"\n\n---\n\n" + styles + U"\n"), pdf)) return Fail("a long word");
    for (const slides_tests::Page& page : slides_tests::Pages(pdf)) {
        if (!slides_tests::Inside("a word from the right wider than its slide", page)) return false;
    }
    return true;
}

// A deck's bytes are its own: not those of what was built before it, with such text or without.
bool CheckHistory() {
    const std::string plain = kMarp + "# \xC5\x81\xC3\xB3" "d\xC5\xBA\n\n- item `x`\n\n```mermaid\nflowchart LR\n  A --> B\n```\n";
    const std::string right = kMarp + Utf8(U"# " + kSalam + U"\n\n$\\text{" + kKetab + U"}$ " + kDonya + U"\n\n```mermaid\nflowchart LR\n  A[" + kKetab + U"] --> B[" + kDonya + U" 2]\n```\n");
    const auto body = [](const std::string& pdf) { return pdf.substr(0, pdf.find("/CreationDate")); };
    std::string first, second, third, again;
    if (!Build(plain, first) || !Build(right, second) || !Build(plain, third) || !Build(right, again)) return Fail("decks one after another");
    if (body(first) != body(third) || body(second) != body(again)) return Fail("a deck depends on the one before it");
    return true;
}

bool Check() {
    return !right_text_tests::HasFont() || (CheckRight() && CheckLeft() && CheckBroken() && CheckHistory());
}

} // namespace right_slides_tests
