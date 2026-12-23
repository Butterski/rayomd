// SPDX-License-Identifier: Apache-2.0

// Needs <cmath>, <map>, <string>, <vector>, ../src/core/deck_looks.h, slides.h, font_families.h; uses
// slides_tests::Pages and SlideOptions, pptx_tests::Package, CountOccurrences.
// Decks look like the themes they name: type, spaces, tables, quotes and lists measured from the operators of
// the PDF against the tools' own style sheets, in CSS pixels of the slide, and the PPTX that says the same.
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace deck_looks_tests {

using slides_tests::Pages;
using slides_tests::SlideOptions;

bool Fail(const std::string& what) {
    std::cerr << "deck looks: " << what << std::endl;
    return false;
}

// A piece of text on a slide of 960 by 540 points: its font, size, space at each letter and colour, and where it
// begins, from the slide's top left, all in pixels, `pixel` points each.
struct Run {
    std::string font, text, color;
    double size, letters, x, baseline;
};

std::vector<Run> Runs(const std::string& content, double pixel) {
    std::vector<Run> runs;
    std::string color;
    std::vector<std::pair<double, std::string>> saved;
    double letters = 0.0;
    for (size_t at = 0; at < content.size();) {
        const size_t end = std::min(content.find('\n', at), content.size());
        std::string line = content.substr(at, end - at);
        at = end + 1;
        if (line.size() > 3 && line.compare(line.size() - 3, 3, " rg") == 0) color = line.substr(0, line.size() - 3);
        const size_t spaced = line.find("Tc ");
        if (spaced != std::string::npos) letters = std::strtod(line.c_str(), nullptr);
        const size_t text = line.find("BT /");
        if (text == std::string::npos) continue;
        Run run;
        run.color = color;
        run.letters = letters / pixel;
        char font[8] = {};
        double x = 0, y = 0;
        if (std::sscanf(line.c_str() + text, "BT /%7s %lf Tf 1 0 0 1 %lf %lf Tm", font, &run.size, &x, &y) != 4) continue;
        run.font = font;
        run.size /= pixel;
        run.x = x / pixel;
        run.baseline = (540.0 - y) / pixel;
        const size_t open = line.find("Tm (", text);
        if (open != std::string::npos) run.text = line.substr(open + 4, line.find(") Tj", open) - open - 4);
        runs.push_back(run);
    }
    return runs;
}

struct Slides {
    std::string pdf;
    std::vector<slides_tests::Page> pages;
    double pixel;

    Slides(const std::string& deck, double pixelPoints, const TinyPdf::PdfOptions& options = SlideOptions()) : pixel(pixelPoints) {
        if (TinyPdf::BuildPdf(deck, options, pdf).Ok()) pages = Pages(pdf);
    }
    std::vector<Run> Of(size_t slide) const { return slide < pages.size() ? Runs(pages[slide].content, pixel) : std::vector<Run>(); }
    // The run of a slide that is `text`; an empty one for none.
    Run Find(size_t slide, const std::string& text) const {
        for (const Run& run : Of(slide)) {
            if (run.text == text) return run;
        }
        return Run{ "", "", "", 0, 0, -1, -1 };
    }
};

bool Near(double a, double b, double by = 0.6) {
    return std::fabs(a - b) <= by;
}

std::string Marp(const std::string& theme, const std::string& body, const std::string& more = {}) {
    return "---\nmarp: true\ntheme: " + theme + "\n" + more + "---\n" + body;
}

// Type, lists and headings as the tools' style sheets have them: what a browser gives for the same Markdown.
bool CheckType() {
    struct Theme {
        const char* name;
        double text, letters, heading, headingLetters, item, nested, under, code, left;
    };
    // Items 1.5, 1.35 and 1.4 of the text high and 0.25em, 0.3em and nothing apart; `under`: from a heading's
    // baseline to that of the text below it.
    const Theme themes[] = {
        { "default", 29.0, 0.0, 37.7, 0.0, 50.75, 43.5, 23.56 - 13.06 + 16.0 + 21.75 + 10.05, 24.65, 78.5 },
        { "gaia", 35.0, 1.25, 52.5, 1.25, 57.75, 57.75, 35.44 - 18.19 + 35.0 + 23.63 + 12.13, 28.0, 70.0 },
        { "uncover", 40.0, 3.0, 68.0, 3.0, 56.0, 56.0, 47.6 - 23.56 + 30.0 + 28.0 + 13.86, 40.0, -1.0 },
    };
    for (const Theme& theme : themes) {
        const std::string named = std::string(theme.name) + ": ";
        const Slides deck(Marp(theme.name, "## Heading\n\nbody\n\n- one\n- two\n  - deep\n- [x] done\n- with `code`, more\n"), 0.75);
        const Run heading = deck.Find(0, "Heading"), body = deck.Find(0, "body");
        const Run one = deck.Find(0, "one"), two = deck.Find(0, "two"), deep = deck.Find(0, "deep"), done = deck.Find(0, "done");
        if (!Near(heading.size, theme.heading, 0.02) || heading.font != "F2" || !Near(heading.letters, theme.headingLetters, 0.02)) return Fail(named + "a heading's type");
        if (!Near(body.size, theme.text, 0.02) || body.font != "F1" || !Near(body.letters, theme.letters, 0.02)) return Fail(named + "the text's type");
        if (!Near(body.baseline - heading.baseline, theme.under)) return Fail(named + "the space below a heading: " + std::to_string(body.baseline - heading.baseline));
        if (!Near(two.baseline - one.baseline, theme.item) || !Near(deep.baseline - two.baseline, theme.nested) || !Near(done.baseline - deep.baseline, theme.item)) {
            return Fail(named + "the space between items: " + std::to_string(two.baseline - one.baseline));
        }
        if (one.x != two.x || done.x != one.x || !Near(deep.x - one.x, theme.left == 78.5 ? 58.0 : 40.0)) return Fail(named + "items and tasks in line");
        if (theme.left > 0.0 && (!Near(body.x, theme.left) || !Near(one.x - body.x, deep.x - one.x))) return Fail(named + "where text begins");
        const Run code = deck.Find(0, "code"), before = deck.Find(0, "with"), after = deck.Find(0, ", more");
        if (code.font != "F3" || !Near(code.size, theme.code, 0.02) || code.letters != 0.0) return Fail(named + "code in text");
        // The blank before code is the text's, not Courier's 0.6 em; its tile has the same room at both ends.
        const double with = (0.722 + 0.222 + 0.278 + 0.556) * theme.text + 4.0 * theme.letters;
        const double blank = 0.278 * theme.text + theme.letters;
        const double edge = code.x - (before.x + with + blank);
        const double behind = after.x - (code.x + 4.0 * 0.6 * theme.code);
        if (edge < 0.0 || !Near(edge, behind)) return Fail(named + "the blanks around code: " + std::to_string(edge) + " and " + std::to_string(behind));
    }
    // Slidev's: the paragraph after a title muted, statements and facts bold, links the text's colour over dashes.
    const Slides deck("---\nlayout: default\n---\n# Title\n\nlead\n\nbody with [a link](https://example.com)\n\n- item\n\n---\nlayout: statement\n---\n# Said\n\n---\nlayout: fact\n---\n# 9\n\nout of ten\n\n"
        "---\nlayout: none\n---\n# Bare\n", 960.0 / 980.0, SlideOptions(TinyPdf::SlideSyntax::Slidev));
    const Run title = deck.Find(0, "Title"), lead = deck.Find(0, "lead"), body = deck.Find(0, "body with"), link = deck.Find(0, "a link");
    if (title.font != "F1" || !Near(title.size, 36.0, 0.05) || !Near(lead.size, 17.6, 0.05)) return Fail("Slidev's type");
    if (title.color != "0 0 0" || lead.color == title.color || body.color != title.color || link.color != title.color) return Fail("Slidev's colours: " + lead.color);
    if (deck.pages[0].content.find("] 0 d") == std::string::npos) return Fail("a link's dashes");
    if (deck.Find(1, "Said").font != "F2" || !Near(deck.Find(1, "Said").size, 60.0, 0.05)) return Fail("a statement");
    if (deck.Find(2, "9").font != "F2" || !Near(deck.Find(2, "9").size, 96.0, 0.05) || deck.Find(2, "out of ten").font != "F2" || !Near(deck.Find(2, "out of ten").size, 24.0, 0.05)) return Fail("a fact");
    if (!Near(deck.Find(3, "Bare").size, 16.0, 0.05) || !Near(deck.Find(3, "Bare").x, 0.0)) return Fail("the layout none has a style");
    return true;
}

// The rectangles of a page, as "re" writes them.
struct Rect {
    std::string color;
    double x, top, width, height;
};
std::vector<Rect> Rects(const std::string& content, double pixel) {
    std::vector<Rect> rects;
    std::string color;
    for (size_t at = 0; at < content.size();) {
        const size_t end = std::min(content.find('\n', at), content.size());
        const std::string line = content.substr(at, end - at);
        at = end + 1;
        double x, y, w, h;
        char op[4] = {};
        if (line.size() > 3 && line.compare(line.size() - 3, 3, " rg") == 0) color = line.substr(0, line.size() - 3);
        else if (std::sscanf(line.c_str(), "%lf %lf %lf %lf %3s", &x, &y, &w, &h, op) == 5 && std::string(op) == "re") rects.push_back({ color, x / pixel, (540.0 - y - h) / pixel, w / pixel, h / pixel });
    }
    return rects;
}

// Tables in the text's size, as wide as their cells, each theme's in its own lines and fills.
bool CheckTables() {
    const std::string table = "| Name | Size |\n|------|-----:|\n| a | small |\n| b | big |\n| c | 1 |\n";
    // Wide enough for "Name" and "small" with their padding, and no wider.
    const Slides plain(Marp("default", table), 0.75);
    const Run cell = plain.Find(0, "small"), head = plain.Find(0, "Name");
    const double name = (0.722 + 0.556 + 0.889 + 0.556) * 29.0, smallest = (0.5 + 0.833 + 0.556 + 2 * 0.222) * 29.0;
    double right = 0.0;
    size_t stripes = 0;
    for (const Rect& rect : Rects(plain.pages[0].content, 0.75)) {
        if (rect.width < 1200.0) right = std::max(right, rect.x + rect.width);
        stripes += rect.color == ".965 .973 .98" && rect.height > 20.0;
    }
    if (!Near(cell.size, 29.0, 0.02) || head.font != "F2") return Fail("a table's type");
    if (!Near(right - 78.5, name + smallest + 4 * 13.0 + 3.0, 1.5)) return Fail("a table's width: " + std::to_string(right - 78.5));
    if (stripes != 1) return Fail("the default theme's stripes");
    if (!Near(plain.Find(0, "b").baseline - plain.Find(0, "a").baseline, 56.5)) return Fail("a table's rows");
    // gaia: a solid head with light text, the first and third row striped.
    const Slides gaia(Marp("gaia", table), 0.75);
    size_t heads = 0;
    stripes = 0;
    for (const Rect& rect : Rects(gaia.pages[0].content, 0.75)) {
        heads += rect.color == ".271 .353 .392" && rect.height > 40.0 && rect.width > 100.0;
        stripes += rect.color == ".925 .91 .835" && rect.height > 40.0;
    }
    if (heads != 1 || stripes != 2 || gaia.Find(0, "Name").color != "1 .973 .882" || gaia.Find(0, "a").color != ".271 .353 .392") return Fail("gaia's table");
    // uncover: in the middle, cells too, three pixels below the head, one between rows, no other lines.
    const Slides uncover(Marp("uncover", table), 0.75);
    std::vector<double> lines;
    double left = 1280.0;
    right = 0.0;
    for (const Rect& rect : Rects(uncover.pages[0].content, 0.75)) {
        if (rect.width > 1200.0) continue;
        lines.push_back(rect.height);
        left = std::min(left, rect.x);
        right = std::max(right, rect.x + rect.width);
        if (rect.width < 50.0) return Fail("uncover's table has lines between its columns");
    }
    if (lines.size() != 3 || !Near(lines[0], 3.0, 0.02) || !Near(lines[1], 1.0, 0.02) || !Near(left + right, 1280.0, 1.0)) return Fail("uncover's table");
    if (!Near(uncover.Find(0, "a").x + 0.278 * 40.0, uncover.Find(0, "b").x + 0.278 * 40.0, 0.6) || uncover.Find(0, "a").x < left + 30.0) return Fail("uncover's cells in the middle");
    // Slidev: rules between rows only, a regular head.
    const Slides slidev("---\nlayout: default\n---\n" + table, 960.0 / 980.0, SlideOptions(TinyPdf::SlideSyntax::Slidev));
    lines.clear();
    for (const Rect& rect : Rects(slidev.pages[0].content, 960.0 / 980.0)) {
        if (rect.width < 970.0) lines.push_back(rect.height);
    }
    if (lines.size() != 4 || slidev.Find(0, "Name").font != "F1" || !Near(slidev.Find(0, "b").baseline - slidev.Find(0, "a").baseline, 51.4)) return Fail("Slidev's table");
    // A table too wide for its slide has the widths its cells need, and none past the slide.
    const Slides wide(Marp("default", "| a | b |\n|---|---|\n| x | " + math_markdown_tests::Repeat("word ", 60) + "|\n"), 0.75);
    if (!slides_tests::Inside("a wide table", wide.pages[0], 0.5)) return false;
    return true;
}

// Quotes: marks at both ends without a bar in gaia and uncover, there in the middle.
bool CheckQuotes() {
    for (const char* theme : { "gaia", "uncover" }) {
        const Slides deck(Marp(theme, "> quoted\n\n> [!TIP]\n> tip\n"), 0.75);
        const std::string& content = deck.pages[0].content;
        const Run quoted = deck.Find(0, "quoted");
        if (CountOccurrences(content, "h f\n") != 4) return Fail(std::string(theme) + ": the quotes' marks");
        for (const Rect& rect : Rects(content, 0.75)) {
            if (rect.width < 1000.0) return Fail(std::string(theme) + ": a bar beside a quote");
        }
        const double middle = quoted.x + ((0.556 * 5 + 0.278) * quoted.size + 6 * quoted.letters) * 0.5;
        if (std::string(theme) == "gaia" ? !Near(quoted.x, 105.0) : !Near(middle, 640.0, 1.5) || !Near(quoted.size, 36.0, 0.02)) return Fail(std::string(theme) + ": where quoted text is");
    }
    const Slides plain(Marp("default", "> quoted\n"), 0.75);
    size_t bars = 0;
    for (const Rect& rect : Rects(plain.pages[0].content, 0.75)) bars += Near(rect.width, 7.25, 0.05) && Near(rect.height, 43.5, 0.05);
    return bars == 1 && Near(plain.Find(0, "quoted").x, 78.5 + 7.25 + 29.0) ? true : Fail("the default theme's bar");
}

// Slides that fit in the tool are set at its size; a list much too long in columns, under a title that keeps its
// size down to a floor.
bool CheckSizes() {
    using namespace TinyPdf::Internal;
    std::ifstream file(std::string(RAYOMD_TEST_SOURCE_DIR) + "/docs/slides_marp.md", std::ios::binary);
    const std::string sample((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    for (const char* theme : { "default", "gaia", "uncover" }) {
        std::string markdown = sample;
        markdown.replace(markdown.find("theme: default"), 14, "theme: " + std::string(theme));
        Deck deck;
        DeckGeometry geometry;
        TinyPdf::PdfOptions options = SlideOptions();
        if (!TinyPdf::LayOutDeck(markdown, options, deck, geometry).Ok() || geometry.slides.size() != 10) return Fail("the sample deck");
        for (size_t slide = 0; slide < 10; slide++) {
            std::set<long> columns;
            for (const PlacedBlock& place : geometry.slides[slide]) {
                if (geometry.blocks[place.block].type == BlockType::Code) continue;
                if (slide != 7 && std::fabs(place.scale - 0.75f) > 1e-4f) return Fail(std::string(theme) + ": slide " + std::to_string(slide + 1) + " is made smaller: " + std::to_string(place.scale / 0.75f));
                if (slide == 7 && geometry.blocks[place.block].type == BlockType::Bullet) {
                    if (place.scale < 0.75f * 0.5f) return Fail(std::string(theme) + ": thirty items at " + std::to_string(place.scale / 0.75f));
                    columns.insert(std::lround(place.x));
                }
                if (slide == 7 && geometry.blocks[place.block].type == BlockType::Heading && place.size < 0.69f * 0.75f * DeckTextPixels(deck.theme)) return Fail("a full slide's title");
            }
            if (slide == 7 && (columns.size() < 2 || columns.size() > 3)) return Fail(std::string(theme) + ": columns of a long list: " + std::to_string(columns.size()));
        }
    }
    // Items of one level that hold others stay together; numbers go on in the next column.
    std::string list = Marp("default", "# T\n\n");
    for (int item = 1; item <= 24; item++) list += std::to_string(item) + ". item\n    - below\n";
    const Slides deck(list, 0.75);
    const Run first = deck.Find(0, "1."), last = deck.Find(0, "24.");
    if (first.x < 0.0 || last.x < first.x + 300.0 || last.baseline > 720.0) return Fail("a numbered list in columns");
    if (!slides_tests::Inside("a long list", deck.pages[0])) return false;
    // On a slide that is as wide as its content each column has its own: a box ends where the next one begins, and so does
    // the ground of what stands in an item.
    std::string middle = "---\ntheme: default\nlayout: center\n---\n\n# In the middle\n\n- first\n\n  ```\n  a\n  ```\n- second\n\n  > a quote\n";
    for (int item = 3; item <= 26; item++) middle += "- item " + std::to_string(item) + "\n";
    middle += "- the last one\n";
    const pptx_tests::Package slides(middle);
    if (!slides.problem.empty()) return Fail("a list in columns on a slide as wide as its content: " + slides.problem);
    std::vector<std::pair<double, double>> boxes;   // from and to, of the list's
    const std::string slide = slides.Slide(1);
    for (size_t shape = slide.find("<p:sp>"); shape != std::string::npos; shape = slide.find("<p:sp>", shape + 1)) {
        const std::string text = slide.substr(shape, slide.find("</p:sp>", shape) - shape);
        if (text.find(">first<") == std::string::npos && text.find(">the last one<") == std::string::npos) continue;
        const double from = std::atof(text.c_str() + text.find("<a:off x=\"") + 10), wide = std::atof(text.c_str() + text.find("<a:ext cx=\"") + 11);
        boxes.emplace_back(from / 12700.0, (from + wide) / 12700.0);
    }
    // A box has a little room beside its text, more than the gap.
    if (boxes.size() != 2 || boxes[1].first < boxes[0].first + 100.0 || boxes[0].second > boxes[1].first + 15.0) return Fail("the boxes of a list's columns");
    const Slides drawn(middle, 1.0);
    const double beside = drawn.Find(0, "the last one").x;
    size_t grounds = 0;   // with round corners: "x y m x y l ... f"
    std::istringstream content(drawn.pages[0].content);
    for (std::string line; std::getline(content, line);) {
        if (line.find(" m ") == std::string::npos || line.find(" c ") == std::string::npos) continue;
        std::istringstream words(line);
        std::vector<double> numbers;
        double right = 0.0;
        for (std::string word; words >> word;) {
            if ((word[0] < '0' || word[0] > '9') && word[0] != '.') numbers.clear();
            else numbers.push_back(std::atof(word.c_str()));
            if (numbers.size() % 2 == 1) right = std::max(right, numbers.back());
        }
        grounds++;
        if (right > beside) return Fail("the ground of an item's code or quote under the next column: to " + std::to_string(right));
    }
    return grounds >= 2 && beside > 400.0 ? true : Fail("the grounds of code and a quote in a list: " + std::to_string(grounds));
}

// The blocks of a slide that is as wide as its content, against where Slidev 53.5.2 has them in Chromium.
bool CheckFitted() {
    using namespace TinyPdf::Internal;
    const std::string markdown = "---\nlayout: center\n---\n\n# Energy\n\n$$E = mc^2$$\n\n---\nlayout: center\n---\n\n# A quote\n\n> Short words\n\n---\nlayout: center\n---\n\n"
        "# A rule\n\n***\n\nText below\n\n---\nlayout: center\n---\n\n# In a list\n\n- an item\n\n  $$E = mc^2$$\n\n- another\n\n  > quoted\n\n---\nclass: text-center\n---\n\n"
        "# Centred text\n\n- an item\n\n  $$E = mc^2$$\n\n---\nlayout: center\n---\n\n| a | b |\n|---|---|\n| c | d |\n\n<p align=\"center\">x</p>\n\nA line that is the widest\n";
    Deck deck;
    DeckGeometry geometry;
    if (!TinyPdf::LayOutDeck(markdown, SlideOptions(), deck, geometry).Ok() || geometry.slides.size() != 6) return Fail("slides as wide as their content");
    const double pixel = 960.0 / 980.0;
    // Of the slide's block of a type, or of one inside of its items: from, to, in Slidev's pixels.
    const auto at = [&](size_t slide, BlockType type) {
        std::pair<double, double> found(-1.0, -1.0);
        for (const PlacedBlock& place : geometry.slides[slide]) {
            const BlockType kind = place.inner != nullptr ? place.inner->type : geometry.blocks[place.block].type;
            if (kind == type) found = { place.x / pixel, (place.x + place.width) / pixel };
        }
        return found;
    };
    const struct {
        size_t slide;
        BlockType type;
        double from, to;     // Slidev's
    } cases[] = {
        { 0, BlockType::MathBlock, 434.5, 545.5 }, { 1, BlockType::Quote, 426.8, 553.1 }, { 2, BlockType::Rule, 441.8, 538.2 },
        { 3, BlockType::MathBlock, 455.8, 547.1 }, { 3, BlockType::Quote, 455.8, 547.1 },
    };
    for (const auto& c : cases) {
        const std::pair<double, double> place = at(c.slide, c.type);
        // Its letters are Avenir's or Nunito's, and as wide as Helvetica's to a few pixels.
        if (!Near(place.first, c.from, 4.0) || !Near(place.second, c.to, 4.0) || !Near(place.first + place.second, c.from + c.to, 3.0)) {
            return Fail("slide " + std::to_string(c.slide + 1) + " as wide as its content: from " + std::to_string(place.first) + " to " + std::to_string(place.second));
        }
    }
    // The formula of a list in centred text is in its middle, and a table no wider than its cells.
    const std::pair<double, double> centred = at(4, BlockType::MathBlock), table = at(5, BlockType::Table), line = at(5, BlockType::Paragraph);
    if (!Near((centred.first + centred.second) * 0.5, 501.4, 1.0) || centred.second > 560.0) return Fail("a formula in a list in centred text");
    if (table.second - table.first > 80.0 || !Near(table.first, line.first, 0.1) || !Near((line.first + line.second) * 0.5, 490.0, 0.5)) return Fail("a table on a slide as wide as its content");
    const Slides drawn(markdown, pixel);
    const Run x = drawn.Find(5, "x");
    if (!Near(x.x + 0.25 * 17.6, 490.0, 1.0)) return Fail("a centred line on a slide as wide as its content: " + std::to_string(x.x));
    const pptx_tests::Package slides(markdown);
    return slides.problem.empty() ? true : Fail(slides.problem);
}

// A deck's own header, footer and number instead of a company theme's; neither on its title; the theme's cover only
// before a deck without a title of its own.
bool CheckEdges() {
    TinyPdf::PdfOptions options = SlideOptions();
    options.theme.headerLeft = "Company";
    options.theme.footerLeft = "{author}";
    options.theme.footerRight = "{page} of {pages}";
    options.theme.cover = true;
    const auto has = [](const Slides& deck, size_t slide, const std::string& text) { return deck.Find(slide, text).x >= 0.0; };
    const Slides own(Marp("default", "# T\n\nsub\n\n---\n\n<!-- header: Own -->\n<!-- paginate: true -->\n## A\n\ntext\n\n---\n\n<!-- _paginate: skip -->\n<!-- _header: '' -->\n## B\n\n---\n\n<!-- paginate: false -->\n<!-- header: '' -->\n## C\n", "author: Me\n"), 0.75, options);
    if (own.pages.size() != 4) return Fail("a cover before a deck with a title: " + std::to_string(own.pages.size()));
    if (has(own, 0, "Company") || has(own, 0, "Me")) return Fail("a theme's header on the title slide");
    if (!has(own, 1, "Own") || has(own, 1, "Company") || has(own, 1, "Me") || has(own, 1, "2 of 4") || !has(own, 1, "2")) return Fail("a deck's own header, footer and number");
    if (has(own, 2, "Company") || has(own, 2, "Me")) return Fail("a theme's header on a slide that is skipped");
    if (!has(own, 3, "Company") || !has(own, 3, "Me") || !has(own, 3, "4 of 4")) return Fail("a theme's header and footer where the deck has none");
    const pptx_tests::Package package(Marp("default", "# T\n\n---\n\n## C\n", "author: Me\n"), options);
    if (!package.problem.empty() || pptx_tests::Text(package.Slide(2)) != "C\nCompany\nMe\n2 of 2\n" || pptx_tests::Text(package.Slide(1)) != "T\n") return Fail("a theme's header and footer in a PPTX: " + pptx_tests::Text(package.Slide(2)));
    const Slides untitled(Marp("default", "## A\n\n- x\n\n---\n\n## B\n"), 0.75, options);
    return untitled.pages.size() == 3 ? true : Fail("a cover before a deck without a title");
}

// seriph is set in Times, in the standard fonts and in a PPTX, else in a serif of the system's.
bool CheckSerif() {
    const std::string deck = "---\ntheme: seriph\n---\n# Title\n\ntext *it* **bold** `code`\n";
    const TinyPdf::PdfOptions options = SlideOptions(TinyPdf::SlideSyntax::Slidev);
    const Slides slides(deck, 960.0 / 980.0, options);
    if (slides.Find(0, "Title").font != "S1" || slides.Find(0, "bold").font != "S2" || slides.Find(0, "it").font != "S4" || slides.Find(0, "code").font != "F3") return Fail("seriph's faces");
    for (const char* face : { "/BaseFont /Times-Roman ", "/BaseFont /Times-Bold ", "/BaseFont /Times-Italic " }) {
        if (slides.pdf.find(face) == std::string::npos) return Fail(std::string("no ") + face);
    }
    // "text" and the blank after it in Times' widths.
    if (!Near(slides.Find(0, "it").x - slides.Find(0, "text").x, (0.278 + 0.444 + 0.5 + 0.278 + 0.25) * 17.6, 0.1)) return Fail("Times' widths");
    if (pptx_tests::Package(deck, options).Entry("ppt/theme/theme1.xml").find("<a:latin typeface=\"Times New Roman\"/>") == std::string::npos) return Fail("a serif in the PPTX");
    std::string paths[TinyPdf::Internal::kFaceStyles];
    if (!TinyPdf::Internal::FindSystemFamily(TinyPdf::Internal::FontKind::Serif, paths)) return true;
    std::string pdf;
    if (!TinyPdf::BuildPdf("---\ntheme: seriph\n---\n# Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87\n", options, pdf).Ok()) return Fail("a serif deck in Polish");
    return pdf.find("Serif") != std::string::npos || pdf.find("Times") != std::string::npos ? true : Fail("a serif of the system's");
}

double Luminance(uint32_t rgb) {
    double sum = 0.0;
    const double weights[3] = { 0.2126, 0.7152, 0.0722 };
    for (int channel = 0; channel < 3; channel++) {
        const double value = (rgb >> (16 - 8 * channel) & 255) / 255.0;
        sum += weights[channel] * (value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4));
    }
    return sum;
}
double Contrast(uint32_t a, uint32_t b) {
    const double x = Luminance(a), y = Luminance(b);
    return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

// Code and the titles of alerts can be read on every ground of gaia's, and diagrams are drawn for a dark one.
bool CheckColors() {
    using namespace TinyPdf::Internal;
    for (const char* look : { "", "class: invert\n", "class: gaia\n" }) {
        Deck deck;
        const TinyPdf::PdfOptions options = SlideOptions();
        ReadDeck(Marp("gaia", "x\n", look), options, deck);
        Footnotes notes;
        std::vector<Block> blocks = ParseMarkdown(deck.text, &notes);
        DivideDeck(deck, blocks, notes);
        const DeckColors colors = ColorsOf(deck, deck.slides[0], options);
        for (int token = 0; token < 10; token++) {
            const uint32_t ground = token == 7 ? colors.roles.inserted : token == 8 ? colors.roles.deleted : colors.roles.codeTile;
            if (Contrast(colors.roles.tokens[token], ground) < 4.5 && std::string(look) != "class: gaia\n") return Fail(std::string("gaia's code ") + look + std::to_string(token));
        }
        for (int alert = 1; alert <= 7; alert++) {
            // Nothing light has 4.5 on gaia's blue: its text's colour, the best there is.
            const bool blue = std::string(look) == "class: gaia\n";
            if (blue ? colors.roles.alertTitles[alert] != colors.roles.text : Contrast(colors.roles.alertTitles[alert], colors.background) < 4.5) return Fail(std::string("gaia's alerts ") + look + std::to_string(alert));
        }
        TinyPdf::PdfTheme::Palette palette;
        DiagramPalette(colors, palette);
        if ((palette.surfaceAlt == static_cast<int32_t>(colors.background)) != colors.dark) return Fail("a diagram's colours");
    }
    // No ground of another look under the diagram of a single dark slide.
    const Slides dark(Marp("default", "a\n\n---\n<!-- _class: invert -->\n```mermaid\ngraph LR; A-->B\n```\n"), 0.75);
    if (Rects(dark.pages[1].content, 0.75).size() != 1 || CountOccurrences(dark.pages[1].content, " Do Q") != 1) return Fail("a diagram on a dark slide");
    // A drawing's own black is no colour of the slide's.
    if (dark.pages[1].content.find("\nq 0 g ") == std::string::npos) return Fail("the colour a drawing begins in");
    return true;
}

// The PPTX says the same: spaces between letters, tables by the layout's rows, boxes with room, formulas as text.
bool CheckPptxLooks() {
    const pptx_tests::Package deck(Marp("uncover", "# T\n\n1. an item\n2. another part\n\nThe roots of $ax^2 + bx + c = 0$ are\n\n---\n\n| Name | Text on them |\n|---|---|\n| a | an image a page |\n\n> quoted\n"));
    if (!deck.problem.empty()) return Fail(deck.problem);
    const std::string first = deck.Slide(1), second = deck.Slide(2), master = deck.Entry("ppt/slideMasters/slideMaster1.xml");
    if (master.find(" spc=\"225\"") == std::string::npos) return Fail("uncover's letters in a PPTX");
    const std::string fallback = first.substr(first.find("<mc:Fallback>"));
    if (pptx_tests::Text(fallback).find("ax2 + bx + c = 0") == std::string::npos || fallback.find(" baseline=\"30000\"") == std::string::npos || fallback.find("Courier") != std::string::npos) return Fail("a formula as text");
    // The list's box is wider than its widest line, and stands on the slide.
    const size_t item = first.find("<a:buAutoNum");
    const size_t shape = first.rfind("<p:sp>", item);
    const double width = std::atof(first.c_str() + first.find("<a:ext cx=\"", shape) + 11) / 12700.0;
    const double widest = 40.0 + (0.556 * 5 + 0.5 + 0.278 + 0.333 + 0.278 + 0.556 * 2 + 0.333 + 0.278) * 40.0 + 12 * 3.0;
    if (width < widest * 0.75 + 20.0) return Fail("room beside a list: " + std::to_string(width));
    // Both rows one line high, though "an image a page" is long.
    std::vector<long> heights;
    for (size_t at = second.find("<a:tr h=\""); at != std::string::npos; at = second.find("<a:tr h=\"", at + 1)) heights.push_back(std::atol(second.c_str() + at + 9));
    if (heights.size() != 2 || std::labs(heights[1] - std::lround(68.0 * 0.75 * 12700)) > 12700 || heights[0] < heights[1]) return Fail("a table's rows in a PPTX");
    const std::string styles = deck.Entry("ppt/tableStyles.xml");
    if (styles.find("<a:insideV>") != std::string::npos || styles.find("<a:firstRow>") == std::string::npos) return Fail("uncover's table style");
    if (CountOccurrences(second, "<a:custGeom>") != 2) return Fail("a quote's marks in a PPTX");
    const std::string gaia = pptx_tests::Package(Marp("gaia", "| a | b |\n|---|---|\n| c | d |\n")).Entry("ppt/tableStyles.xml");
    if (gaia.find("<a:band1H>") == std::string::npos || gaia.find("455A64") == std::string::npos) return Fail("gaia's table style");
    return true;
}

// Whether the page shows text in the font it names `font`.
bool ShownIn(const Slides& slides, size_t page, const char* font) {
    return slides.pages[page].content.find(std::string("BT ") + font + " ") != std::string::npos;
}

// Headings and tables with formulas show the marks their text has, and links that work; a heading's name shows none.
bool CheckMarks() {
    const std::string deck = "# A `code` *it* [link](https://example.com/h) ~~gone~~ $x^2$[^n]\n\n| a | b |\n|---|---|\n| $y$ | **bold** `mono` [cell](https://example.com/c) |\n\n"
        "- ### In *an* item\n\n[to it](#a-code-it-link-gone-x2)\n\n[^n]: Note.\n";
    const Slides slides(Marp("default", deck), 0.75);
    if (slides.Find(0, "code").font != "F3" || slides.Find(0, "it").font != "F5" || slides.Find(0, "an").font != "F5" || slides.Find(0, "link").color == slides.Find(0, "A").color) return Fail("a heading's marks");
    if (!Near(slides.Find(0, "code").size, slides.Find(0, "A").size, 0.05)) return Fail("the size of a heading's code");
    if (slides.Find(0, "bold").font != "F2" || slides.Find(0, "mono").font != "F3") return Fail("the marks of a table with a formula");
    for (const char* url : { "/URI (https://example.com/h)", "/URI (https://example.com/c)" }) {
        if (slides.pdf.find(url) == std::string::npos) return Fail(std::string("no ") + url);
    }
    if (slides.pdf.find("/Title (A code it link gone") == std::string::npos) return Fail("a heading's bookmark");
    const pptx_tests::Package package(Marp("default", deck));
    if (!package.problem.empty()) return Fail(package.problem);
    const std::string slide = package.Slide(1), title = slide.substr(0, slide.find("</p:sp>"));
    if (title.find(" strike=\"sngStrike\"") == std::string::npos || title.find(" i=\"1\"") == std::string::npos || title.find("<a:hlinkClick") == std::string::npos || title.find("Courier New") == std::string::npos) return Fail("a title's marks in a PPTX");
    const std::string table = slide.substr(slide.find("<a:tbl>"));
    return table.find("<a:hlinkClick") != std::string::npos && table.find("Courier New") != std::string::npos ? true : Fail("a cell's marks in a PPTX");
}

// Text the standard fonts lack takes a family's own faces and a monospaced one, whatever one character needs.
bool CheckFaces() {
    std::string paths[TinyPdf::Internal::kFaceStyles], mono[TinyPdf::Internal::kFaceStyles];
    if (std::getenv("RAYOMD_FONT") != nullptr || !TinyPdf::Internal::FindSystemFamily(TinyPdf::Internal::FontKind::Sans, paths) ||
        !TinyPdf::Internal::FindSystemFamily(TinyPdf::Internal::FontKind::Mono, mono)) {
        return true;
    }
    const std::string text = "# Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87\n\ntext `code`";
    const Slides slides(Marp("default", text + "\n"), 0.75);
    if (!ShownIn(slides, 0, "/F1") || !ShownIn(slides, 0, "/F3") || ShownIn(slides, 0, "/F4")) return Fail("the faces of a Polish deck");
    if (!paths[TinyPdf::Internal::kBoldFace].empty() && !ShownIn(slides, 0, "/F2")) return Fail("the bold face of a Polish deck");
    if (CountOccurrences(slides.pdf, "/FontFile2") != 3) return Fail("fonts of a Polish deck: " + std::to_string(CountOccurrences(slides.pdf, "/FontFile2")));
    // Code of narrow and wide letters is as wide.
    const Slides code(Marp("default", "\xC5\xBC `iiii`x `WWWW`x\n"), 0.75);
    if (code.pages.size() != 1 || code.pdf.find("/FlateDecode") != std::string::npos) return Fail("a deck of code");
    // Code made smaller until its longest line fits has it on one, where that ends in a token of one character too.
    const Slides fitted(Marp("default", "```js\nlet x = " + std::string(110, 'a') + ";\nlet y;\n```\n"), 0.75);
    std::map<int, int> lines;   // by baseline
    for (const Run& run : fitted.Of(0)) lines[static_cast<int>(run.baseline + 0.5)]++;
    if (lines.size() != 2) return Fail("code made smaller to fit: " + std::to_string(lines.size()) + " lines for 2");
    // PNG pages draw the same fonts.
    struct Pages final : TinyPdf::PngPages {
        bool Page(size_t, size_t, const std::string& png) override { return !(bytes = png).empty(); }
        std::string bytes;
    } pages;
    return TinyPdf::BuildPng(Marp("default", text + "\n"), SlideOptions(), pages).Ok() && !pages.bytes.empty() ? true : Fail("a Polish deck as a PNG");
}

// What a deck's front matter tells of its syntax.
bool CheckSyntax() {
    using TinyPdf::SlideSyntax;
    const std::pair<const char*, SlideSyntax> heads[] = {
        { "theme: seriph", SlideSyntax::Slidev }, { "theme: '@slidev/theme-default'", SlideSyntax::Slidev }, { "theme: default\nclass: text-center", SlideSyntax::Slidev },
        { "background: a.png", SlideSyntax::Slidev }, { "info: |\n  A deck", SlideSyntax::Slidev }, { "highlighter: shiki", SlideSyntax::Slidev },
        { "theme: default", SlideSyntax::Marp }, { "theme: gaia\nclass: lead", SlideSyntax::Marp }, { "class: invert", SlideSyntax::Marp }, { "marp: true\ntheme: seriph", SlideSyntax::Marp },
        { "paginate: true\nbackground: x", SlideSyntax::Marp }, { "title: x", SlideSyntax::Marp },
    };
    for (const auto& [head, syntax] : heads) {
        TinyPdf::Internal::Deck deck;
        TinyPdf::Internal::ReadDeck(std::string("---\n") + head + "\n---\n\n# T\n", SlideOptions(), deck);
        if (deck.syntax != syntax) return Fail(std::string("the syntax of ") + head);
    }
    return true;
}

// Code, quotes, tables and formulas in items and quotes stand on their tiles and with their marks in a PPTX too.
bool CheckInlays() {
    const pptx_tests::Package deck(Marp("gaia", "- item\n\n  ```js\n  let a = 1;\n  ```\n\n  > quoted\n\n  | a | b |\n  |---|---|\n  | c | d |\n\n  $$x^2$$\n\n> Outer\n>\n> > Inner\n> >\n> > ```\n> > deep\n> > ```\n"));
    if (!deck.problem.empty()) return Fail(deck.problem);
    const std::string slide = deck.Slide(1);
    const size_t code = slide.find("let"), tile = slide.rfind("<p:sp>", code);
    if (code == std::string::npos || slide.substr(tile, code - tile).find("<a:srgbClr val=\"455A64\"/></a:solidFill></p:spPr>") == std::string::npos) return Fail("the tile of an item's code");
    if (CountOccurrences(slide, "<a:custGeom>") != 6 || CountOccurrences(slide, "<a:tbl>") != 1 || CountOccurrences(slide, "<m:oMathPara>") != 1) return Fail("quotes, a table and a formula in an item");
    for (const char* text : { "let", "quoted", "Outer", "Inner", "deep" }) {
        if (CountOccurrences(slide, text) != 1) return Fail(std::string("written twice or not: ") + text);
    }
    return true;
}

// Columns: the widest gives way alone, a list of uncover's stands at the left, its header between its margins.
bool CheckRoom() {
    const Slides table(Marp("uncover", "| One | Two | Three | Four |\n|---|---|---|---|\n| some | words | here | averyveryveryverylongwordthatcannotbreakanywhere |\n"), 0.75);
    for (const char* word : { "Three", "words", "some" }) {
        bool whole = false;
        for (const Run& run : Runs(table.pages[0].content, 0.75)) whole = whole || run.text == word;
        if (!whole) return Fail(std::string("a short word cut: ") + word);
    }
    const Slides list(Marp("uncover", "# T\n\n- one\n", "header: " + std::string("long words ") + std::string(12, 'x') + " of a header that goes on and on, well past the end of its first line, to a second and a third one, and even then it is not done\n"), 0.75);
    if (!Near(list.Find(0, "one").x, 110.0, 0.5)) return Fail("where a list of uncover's stands");
    size_t lines = 0;
    for (const Run& run : Runs(list.pages[0].content, 0.75)) {
        if (!Near(run.size, 18.0, 0.05)) continue;
        lines++;
        if (run.x < 69.5) return Fail("a header past its margin");
    }
    return lines == 2 ? true : Fail("a header's lines: " + std::to_string(lines));
}

bool CheckLooksOfThemes() {
    return CheckType() && CheckTables() && CheckQuotes() && CheckSizes() && CheckFitted() && CheckEdges() && CheckSerif() && CheckColors() && CheckPptxLooks();
}

bool CheckLooks() {
    return CheckMarks() && CheckFaces() && CheckSyntax() && CheckInlays() && CheckRoom() && CheckLooksOfThemes();
}

} // namespace deck_looks_tests
