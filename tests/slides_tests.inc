// SPDX-License-Identifier: Apache-2.0

// Needs <algorithm>, <array>, <atomic>, <cmath>, <string>, <vector>, ../src/core/deck.h, deck_looks.h,
// slides.h and Build's RAYOMD_TEST_SOURCE_DIR; uses ValidPdf and CountOccurrences of tests/core_tests.cpp,
// math_markdown_tests::Repeat and deck_tests::Fail.
// Decks as PDF slides (slides.h, tiny_pdf.cpp's BuildDeck): a page a slide of the deck's size, nothing
// drawn outside it however much a slide holds, links, notes and marks where their text is, every colour
// one of the slide's, in both renderers; and that other documents and sessions are as they were.
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace slides_tests {

using deck_tests::Fail;

struct Point {
    double x;
    double y;
};

// A page as a reader sees it: its box, the content of all of its streams, its annotations.
struct Page {
    double width = 0.0;
    double height = 0.0;
    std::string content;
    std::string object;
};

std::string ObjectText(const std::string& pdf, int id) {
    const std::string head = "\n" + std::to_string(id) + " 0 obj";
    const size_t at = pdf.find(head);
    if (at == std::string::npos) return std::string();
    const size_t stream = pdf.find("stream\n", at);
    const size_t end = pdf.find("endobj", at);
    if (stream != std::string::npos && stream < end) return pdf.substr(at, pdf.find("endstream", stream) - at);
    return pdf.substr(at, end - at);
}

std::vector<int> References(const std::string& text) {
    std::vector<int> ids;
    for (size_t at = text.find(" 0 R"); at != std::string::npos; at = text.find(" 0 R", at + 1)) {
        size_t begin = at;
        while (begin > 0 && std::isdigit((unsigned char)text[begin - 1])) begin--;
        ids.push_back(std::atoi(text.c_str() + begin));
    }
    return ids;
}

// The value of `key` in a dictionary: up to the end of its array, or of the dictionary's entry.
std::string Value(const std::string& dictionary, const std::string& key) {
    const size_t at = dictionary.find(key + " ");
    if (at == std::string::npos) return std::string();
    const size_t begin = at + key.size() + 1;
    const char close = dictionary[begin] == '[' ? ']' : '/';
    return dictionary.substr(begin, dictionary.find(close, begin) - begin + (close == ']'));
}

std::vector<Page> Pages(const std::string& pdf) {
    std::vector<Page> pages;
    const size_t kids = pdf.find("/Kids [");
    if (kids == std::string::npos) return pages;
    for (const int id : References(pdf.substr(kids, pdf.find(']', kids) - kids))) {
        Page page;
        page.object = ObjectText(pdf, id);
        std::sscanf(Value(page.object, "/MediaBox").c_str(), "[0 0 %lf %lf", &page.width, &page.height);
        for (const int stream : References(Value(page.object, "/Contents"))) {
            const std::string text = ObjectText(pdf, stream);
            page.content += text.substr(std::min(text.find("stream\n") + 7, text.size()));
        }
        pages.push_back(std::move(page));
    }
    return pages;
}

// What a page paints: the corners of its rectangles, lines and images and the origins of its text, on
// the page, and its colours.
struct Painted {
    std::vector<Point> points;
    std::vector<std::array<double, 3>> colors;
    int images = 0;
};

Painted Interpret(const std::string& content) {
    Painted painted;
    using Matrix = std::array<double, 6>;
    std::vector<Matrix> stack;
    Matrix now = { 1, 0, 0, 1, 0, 0 };
    std::vector<double> numbers;
    const auto add = [&](double x, double y) { painted.points.push_back({ now[0] * x + now[2] * y + now[4], now[1] * x + now[3] * y + now[5] }); };
    for (size_t at = 0; at < content.size();) {
        const char ch = content[at];
        if (std::isspace((unsigned char)ch)) {
            at++;
            continue;
        }
        if (ch == '(') {
            for (int depth = 0; at < content.size(); at++) {
                if (content[at] == '\\') at++;
                else if (content[at] == '(') depth++;
                else if (content[at] == ')' && --depth == 0) break;
            }
            at++;
            numbers.clear();
            continue;
        }
        if (ch == '<') {
            at = content.find('>', at) + 1;
            numbers.clear();
            continue;
        }
        size_t end = at + 1;
        while (end < content.size() && !std::isspace((unsigned char)content[end]) && content[end] != '(' && content[end] != '<' && content[end] != '/') end++;
        const std::string token = content.substr(at, end - at);
        at = end;
        if (token.find_first_not_of("0123456789.-+") == std::string::npos) {
            numbers.push_back(std::strtod(token.c_str(), nullptr));
            continue;
        }
        const size_t n = numbers.size();
        if (token == "q") stack.push_back(now);
        else if (token == "Q" && !stack.empty()) {
            now = stack.back();
            stack.pop_back();
        } else if (token == "cm" && n >= 6) {
            const double* m = &numbers[n - 6];
            now = { now[0] * m[0] + now[2] * m[1], now[1] * m[0] + now[3] * m[1], now[0] * m[2] + now[2] * m[3], now[1] * m[2] + now[3] * m[3],
                now[0] * m[4] + now[2] * m[5] + now[4], now[1] * m[4] + now[3] * m[5] + now[5] };
        } else if (token == "re" && n >= 4) {
            add(numbers[n - 4], numbers[n - 3]);
            add(numbers[n - 4] + numbers[n - 2], numbers[n - 3] + numbers[n - 1]);
        } else if ((token == "m" || token == "l") && n >= 2) {
            add(numbers[n - 2], numbers[n - 1]);
        } else if (token == "Tm" && n >= 6) {
            add(numbers[n - 2], numbers[n - 1]);
        } else if (token == "Do") {
            painted.images++;
            add(0.0, 0.0);
            add(1.0, 1.0);
        } else if ((token == "rg" || token == "RG") && n >= 3) {
            painted.colors.push_back({ numbers[n - 3], numbers[n - 2], numbers[n - 1] });
        } else if ((token == "g" || token == "G") && n >= 1) {
            painted.colors.push_back({ numbers[n - 1], numbers[n - 1], numbers[n - 1] });
        }
        numbers.clear();
    }
    return painted;
}

bool Inside(const char* what, const Page& page, double slack = 3.0) {
    for (const Point& point : Interpret(page.content).points) {
        if (point.x < -slack || point.y < -slack || point.x > page.width + slack || point.y > page.height + slack) {
            return Fail(std::string(what) + ": painted at " + std::to_string(point.x) + ", " + std::to_string(point.y));
        }
    }
    return true;
}

TinyPdf::PdfOptions SlideOptions(TinyPdf::SlideSyntax syntax = TinyPdf::SlideSyntax::On) {
    TinyPdf::PdfOptions options;
    options.slides = syntax;
    options.sourcePath = std::string(RAYOMD_TEST_SOURCE_DIR) + "/docs/deck.md";
    return options;
}

// A word no standard font can show sends a deck to the Unicode renderer.
constexpr const char* kUnicode = "\xE2\x84\x96\xCE\xA9";

bool CheckPages(const std::string& word) {
    const std::string bullets = math_markdown_tests::Repeat("- an item of the list " + word + "\n", 60);
    const std::string deck = "---\nmarp: true\npaginate: true\nheader: Top " + word + "\n---\n# One " + word + "\n\n---\n\n---\n\n## Sixty\n\n" + bullets +
        "\n---\n\n## A tall picture\n\n![h:4000](assets/branding/rayomd.png)\n\n---\n\n- before\n\n  <div style=\"page-break-after: always\"></div>\n\n  after\n\n"
        "> quoted\n\n---\n\n" + math_markdown_tests::Repeat("Lorem ipsum dolor sit amet, consectetur adipiscing elit " + word + ". ", 60) + "\n\n---\n\n# <!-- fit --> Fit\n\n---\n\n" +
        "| a | b |\n|---|---|\n" + math_markdown_tests::Repeat("| 1 | two " + word + " |\n", 40);
    std::string pdf;
    const TinyPdf::BuildResult result = TinyPdf::BuildPdf(deck, SlideOptions(TinyPdf::SlideSyntax::Auto), pdf);
    const std::vector<Page> pages = Pages(pdf);
    if (!result.Ok() || !ValidPdf(pdf) || result.pages != 8 || pages.size() != 8) return Fail("a page a slide: " + std::to_string(result.pages));
    for (const Page& page : pages) {
        if (page.width != 960.0 || page.height != 540.0) return Fail("a slide of 960 x 540");
        if (!Inside("a slide with more than fits", page)) return false;
    }
    // The blank slide has its background, header and number, and nothing else.
    if (CountOccurrences(pages[1].content, " Tj") != 2) return Fail("a blank slide");
    // "Fit" as wide as the content box, 842 points: its text is larger than any other's.
    double largest = 0.0;
    for (size_t at = pages[6].content.find("/F"); at != std::string::npos; at = pages[6].content.find("/F", at + 1)) {
        largest = std::max(largest, std::strtod(pages[6].content.c_str() + at + 4, nullptr));
    }
    if (largest < 100.0) return Fail("a heading as wide as its slide");
    // The picture gave way, not the heading: it keeps its 37.7 pixels.
    if (pages[3].content.find(" 28.28 Tf") == std::string::npos || Interpret(pages[3].content).images != 1) return Fail("a tall picture is made lower");
    return true;
}

// Code whose lines are too long for the column gets smaller before they break, to half its size: where the
// layout puts its block says so, in both fonts.
bool CheckLongCode(const std::string& word) {
    double sizes[3] = {};
    double lines[3] = {};
    for (int length = 0; length < 3; length++) {
        const std::string line(length == 0 ? 20 : length == 1 ? 110 : 600, 'x');
        TinyPdf::Internal::Deck deck;
        TinyPdf::Internal::DeckGeometry geometry;
        if (!TinyPdf::LayOutDeck("Text " + word + "\n\n```\n" + line + "\n" + line + "\n```\n\nafter\n", SlideOptions(), deck, geometry).Ok() || geometry.slides.size() != 1 ||
            geometry.slides[0].size() != 3) {
            return Fail("the layout of a slide with code");
        }
        const TinyPdf::Internal::PlacedBlock& text = geometry.slides[0][0];
        const TinyPdf::Internal::PlacedBlock& code = geometry.slides[0][1];
        if (code.width != text.width || code.x != text.x || geometry.slides[0][2].top < code.bottom - 0.1f) return Fail("code out of its column");
        sizes[length] = code.scale / text.scale;
        lines[length] = (code.bottom - code.top - 2 * 16.0 * text.scale) / code.scale / 28.35;
    }
    if (sizes[0] != 1.0 || sizes[1] < 0.5 || sizes[1] > 0.95 || std::abs(sizes[2] - 0.5) > 1e-3) {
        return Fail("long code's size: " + std::to_string(sizes[1]) + ", " + std::to_string(sizes[2]));
    }
    if (std::abs(lines[1] - lines[0]) > 0.1 || lines[2] < lines[0] + 2.0) return Fail("long code's lines: " + std::to_string(lines[1]) + ", " + std::to_string(lines[2]));
    return true;
}

// The page of the first link annotation's destination on page `page`, or -1.
int LinkedPage(const std::string& pdf, const std::vector<Page>& pages, size_t page, size_t link) {
    const std::vector<int> annotations = References(Value(pages[page].object, "/Annots"));
    if (link >= annotations.size()) return -1;
    const std::vector<int> target = References(Value(ObjectText(pdf, annotations[link]), "/Dest"));
    const size_t kids = pdf.find("/Kids [");
    const std::vector<int> ids = References(pdf.substr(kids, pdf.find(']', kids) - kids));
    if (target.empty()) return -1;
    const auto found = std::find(ids.begin(), ids.end(), target[0]);
    return found == ids.end() ? -1 : static_cast<int>(found - ids.begin());
}

bool CheckLinks(const std::string& word) {
    const std::string deck = "# One " + word + "\n\n[a](#3) [b](#\xC3\x9C" "berblick) [c](#top)\n\n---\n\n## \xC3\x9C" "berblick\n\nA note[^n] and [out](https://example.com)\n\n---\n\n"
        "## 3rd\n\nAgain[^n], another[^m]\n\n[^n]: The first " + word + "[^o].\n[^m]: The second.\n[^o]: The third.\n\n---\n\n[x](#1)\n";
    std::string pdf;
    const TinyPdf::BuildResult result = TinyPdf::BuildPdf(deck, SlideOptions(), pdf);
    const std::vector<Page> pages = Pages(pdf);
    if (!result.Ok() || !ValidPdf(pdf) || pages.size() != 4) return Fail("a deck with links");
    if (LinkedPage(pdf, pages, 0, 0) != 2 || LinkedPage(pdf, pages, 0, 1) != 1 || LinkedPage(pdf, pages, 0, 2) != 0) return Fail("links to slides and headings");
    if (LinkedPage(pdf, pages, 3, 0) != 0) return Fail("a link to slide 1");
    // Slide 2 has its note and the one that note refers to, slide 3 only its own; each links back.
    if (References(Value(pages[1].object, "/Annots")).size() != 5) return Fail("the notes of the second slide");
    if (References(Value(pages[2].object, "/Annots")).size() != 3) return Fail("the notes of the third slide");
    if (LinkedPage(pdf, pages, 2, 0) != 1 || LinkedPage(pdf, pages, 2, 1) != 2) return Fail("a repeated reference goes to its note");
    // Every link rectangle lies on the slide.
    for (const Page& page : pages) {
        for (const int id : References(Value(page.object, "/Annots"))) {
            double x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            const std::string annotation = ObjectText(pdf, id);
            if (std::sscanf(Value(annotation, "/Rect").c_str(), "[%lf %lf %lf %lf", &x1, &y1, &x2, &y2) != 4 || x1 < 0.0 || y1 < 0.0 || x2 > 960.0 || y2 > 540.0 || x2 - x1 < 3.0) {
                return Fail("a link's rectangle: " + annotation);
            }
        }
    }
    return true;
}

// Every colour painted is one the slide has.
bool CheckColors(const std::string& word) {
    using namespace TinyPdf::Internal;
    const std::string body = "# T " + word + "\n\n## H\n\nText `code` <mark>marked</mark> <u>under</u> ~~struck~~ [link](https://e.com) x<sup>2</sup> $y$ note[^1]\n\n- a\n  - b\n    - c\n- [ ] t\n- [x] d\n\n"
        "1. n\n\n> quoted `code` $z$ [l](https://e.com)\n>\n> ## Quoted heading\n>\n> $$q$$\n\n---x\n\n| h `c` | k |\n|---|---|\n| 1 `c` | [l](https://e.com) |\n\n| m | $k$ |\n|---|---|\n| `1` | 2 |\n\n"
        "$$\\frac{a}{b}$$\n\n$$\\nosuch{" + std::string(9000, 'x') + "}$$\n\n[^1]: Note.\n\n![missing](none.png)\n\n<hr>\n\n";
    std::string code;
    for (const char* language : { "cpp\n// c\nint f(const char* s) { return \"a\"[1]; } #define X", "diff\n+ a\n- b\n@@ 1 @@", "html\n<a href=\"x\">&amp;</a>", "\nplain", "sh\n$ echo $HOME \"$X\" # c" }) {
        code += "```" + std::string(language) + "\n```\n\n";
    }
    std::string alerts;
    for (const char* alert : { "NOTE", "TIP", "IMPORTANT", "WARNING", "CAUTION" }) alerts += "> [!" + std::string(alert) + "]\n> text\n\n";
    for (const char* front : { "marp: true\nclass: invert", "marp: true\ntheme: gaia\nclass: gaia", "marp: true\ntheme: uncover", "theme: seriph\ncolorSchema: dark\nlayout: default" }) {
        std::string deck = "---\n" + std::string(front) + "\n---\n" + body + "\n\n---\n\n" + code + "\n\n---\n\n" + alerts;
        TinyPdf::PdfOptions options = SlideOptions();
        std::string pdf;
        if (!TinyPdf::BuildPdf(deck, options, pdf).Ok() || !ValidPdf(pdf)) return Fail("a deck of every block");
        Deck read;
        ReadDeck(deck, options, read);
        Footnotes notes;
        std::vector<Block> blocks = ParseMarkdown(read.text, &notes);
        DivideDeck(read, blocks, notes);
        const DeckColors colors = ColorsOf(read, read.slides[0], options);
        std::vector<uint32_t> known = { 0x000000, colors.background, colors.title, colors.number, colors.small, colors.lead, colors.corner, colors.head, colors.headText,
            colors.stripe, colors.grid, colors.blockBorder };
        const auto* roles = reinterpret_cast<const uint32_t*>(&colors.roles);
        known.insert(known.end(), roles, roles + sizeof(colors.roles) / sizeof(uint32_t));
        for (const Page& page : Pages(pdf)) {
            if (!Inside("every block", page)) return false;
            for (const std::array<double, 3>& color : Interpret(page.content).colors) {
                const bool found = std::any_of(known.begin(), known.end(), [&](uint32_t rgb) {
                    return std::fabs(color[0] - (rgb >> 16) / 255.0) < 0.051 && std::fabs(color[1] - (rgb >> 8 & 255) / 255.0) < 0.051 &&
                        std::fabs(color[2] - (rgb & 255) / 255.0) < 0.051;
                });
                if (!found) return Fail(std::string(front) + ": a colour of no slide: " + std::to_string(color[0]) + " " + std::to_string(color[1]) + " " + std::to_string(color[2]));
            }
        }
        options.blackText = true;
        if (!TinyPdf::BuildPdf(deck, options, pdf).Ok()) return Fail("a deck in black");
        for (const Page& page : Pages(pdf)) {
            for (const std::array<double, 3>& color : Interpret(page.content).colors) {
                if (color[0] != color[1] || color[1] != color[2]) return Fail("--black-text on slides");
            }
        }
    }
    return true;
}

bool CheckOptions() {
    // The sample decks, and everything else that a page can have.
    const std::string root = RAYOMD_TEST_SOURCE_DIR;
    for (const char* name : { "/docs/slides_marp.md", "/docs/slides_slidev.md" }) {
        std::ifstream file(root + name, std::ios::binary);
        const std::string deck((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        TinyPdf::PdfOptions options = SlideOptions();
        options.sourcePath = root + name;
        std::string pdf, compressed, again;
        const TinyPdf::BuildResult result = TinyPdf::BuildPdf(deck, options, pdf);
        const size_t slides = name[13] == 'm' ? 10 : 16;
        if (!result.Ok() || result.pages != slides || result.failedImages != 0 || Pages(pdf).size() != slides) return Fail(std::string(name) + ": its slides");
        for (const Page& page : Pages(pdf)) {
            if (page.width != 960.0 || page.height != 540.0 || !Inside(name, page, 420.0)) return Fail(name);   // a cover's picture reaches past its slide, clipped
        }
        if (!TinyPdf::BuildPdf(deck, options, again).Ok() || again != pdf) return Fail("the same deck twice");
        options.compress = true;
        if (!TinyPdf::BuildPdf(deck, options, compressed).Ok() || compressed.size() >= pdf.size() || !ValidPdf(compressed)) return Fail("--compress");
        options.compress = false;
        options.theme.cover = true;
        options.theme.footerRight = "{page} / {pages}";
        options.theme.linkColor = 0x112233;
        options.embedSource = true;
        std::vector<TinyPdf::SourceBlock> map;
        options.sourceMap = &map;
        const TinyPdf::BuildResult themed = TinyPdf::BuildPdf(deck, options, pdf);
        // The deck has a title of its own: no cover before it.
        if (!themed.Ok() || themed.pages != slides || map.empty()) return Fail("a theme's cover and footer");
        const auto inspected = RayoMd::PdfSource::Inspect(pdf, true);
        if (inspected.source != deck) return Fail("the source of a deck embedded");
        uint32_t line = 0;
        for (const TinyPdf::SourceBlock& entry : map) {
            if (entry.page >= slides || entry.page != entry.endPage || entry.top > entry.bottom + 0.01f || entry.firstLine < line || entry.endLine <= entry.firstLine) {
                return Fail("the source map of a deck");
            }
            line = entry.firstLine;
        }
    }
    // Without slides a deck is the document it was, and PDF/UA has none.
    const std::string deck = "---\nmarp: true\n---\n# A\n\n---\n\nb\n";
    std::string other = deck;
    other.replace(other.find("marp"), 4, "xarp");
    std::string pdf, wanted, tagged;
    TinyPdf::PdfOptions options;
    options.slides = TinyPdf::SlideSyntax::Off;
    if (!TinyPdf::BuildPdf(other, TinyPdf::PdfOptions(), wanted).Ok() || !TinyPdf::BuildPdf(deck, options, pdf).Ok() || pdf != wanted) return Fail("--no-slides");
    options = TinyPdf::PdfOptions();
    options.pdfua = true;
    const TinyPdf::BuildResult ua = TinyPdf::BuildPdf(deck, options, tagged);
    if (ua.Ok() && ua.pages != 1) return Fail("a deck with --pdfua is a document");
    options.pdfua = false;
    options.pdfa = true;
    const TinyPdf::BuildResult archival = TinyPdf::BuildPdf(deck, options, tagged);
    if (archival.Ok() && (archival.pages != 2 || tagged.find("/OutputIntent") == std::string::npos)) return Fail("a deck as PDF/A");
    std::atomic<bool> cancel{ true };
    options = SlideOptions();
    options.cancel = &cancel;
    if (TinyPdf::BuildPdf(deck, options, pdf).error != TinyPdf::BuildError::Cancelled) return Fail("a deck cancelled");
    return true;
}

// What reviewers' slides lost (2026-12-22): notes with page breaks, the widths of centred columns, sizes of pictures.
bool CheckReviewed() {
    using namespace TinyPdf::Internal;
    using TinyPdf::SlideSyntax;
    const auto build = [](const char* what, SlideSyntax syntax, const std::string& deck, uint32_t count) {
        std::string pdf;
        if (TinyPdf::BuildPdf(deck, SlideOptions(syntax), pdf).pages != count || !ValidPdf(pdf)) return Fail(what);
        for (const Page& page : Pages(pdf)) {
            if (!Inside(what, page)) return false;
        }
        return true;
    };
    const std::string note = "x[^1]\n\n[^1]: y\n\n    \\pagebreak\n\n    z\n";
    if (!build("a page break in a footnote", SlideSyntax::Slidev, "---\nlayout: two-cols\n---\n\n" + math_markdown_tests::Repeat("[0](#1)\n\n", 200) + "::right::\n\n" + note, 1) ||
        !build("and in a full slide", SlideSyntax::Marp, math_markdown_tests::Repeat("text\n\n", 90) + "---\n\n" + math_markdown_tests::Repeat("text\n\n", 90) + note, 2)) {
        return false;
    }
    const auto lay = [](SlideSyntax syntax, const std::string& markdown) {
        std::pair<Deck, DeckGeometry> made;
        if (!TinyPdf::LayOutDeck(markdown, SlideOptions(syntax), made.first, made.second).Ok() || made.second.slides.empty()) made.second.slides.assign(1, {});
        return made.second.slides[0];
    };
    // Every block of a centred column on one line, whatever its text and list; each list in the middle.
    const auto one = [&](const char* what, SlideSyntax syntax, const std::string& markdown, size_t blocks) {
        const std::vector<PlacedBlock> placed = lay(syntax, markdown);
        if (placed.size() != blocks) return Fail(std::string(what) + ": " + std::to_string(placed.size()) + " blocks");
        for (const PlacedBlock& block : placed) {
            if (block.bottom - block.top > block.scale * 56.5) return Fail(std::string(what) + ": more than a line");
        }
        return std::abs(placed[0].x * 2.0 + placed[0].width - 960.0) < 1.0 ? true : Fail(std::string(what) + ": not in the middle");
    };
    const std::string uncover = "---\nmarp: true\ntheme: uncover\n---\n";
    const std::string center = "---\nlayout: center\n---\n\n";
    for (const std::string& word : { std::string(), " " + std::string(kUnicode) }) {
        if (!one("two lists", SlideSyntax::Marp, uncover + "- one" + word + "\n- two\n\n1. A longer item that needs its room\n2. Second\n", 4) ||
            !one("code", SlideSyntax::Slidev, center + "Run `npm install --save-dev @slidev/cli` now or `never`" + word + "\n", 1) ||
            !one("a list with code", SlideSyntax::Marp, uncover + "- `npm install`" + word + " *or* `yarn`\n- **a** `b c`\n", 2) ||
            !one("a formula", SlideSyntax::Slidev, center + "The terms $x_i + y$ of all" + word + "\n", 1)) {
            return false;
        }
        const std::vector<PlacedBlock> picture = lay(SlideSyntax::Slidev, center + "<img src=\"assets/branding/rayomd.png\" width=\"200\">\n\nText" + word + "\n");
        if (picture.size() != 2 || !picture[0].picture || std::abs(picture[0].x * 2.0 + picture[0].width - 960.0) > 2.0 || picture[0].width < 100.0f) return Fail("a picture in the middle");
        // 200 pixels are 150 points, also in an item.
        const std::vector<PlacedBlock> nested = lay(SlideSyntax::Marp, "- x" + word + "\n\n  ![w:200](assets/branding/rayomd.png)\n\n![w:200](assets/branding/rayomd.png)\n");
        if (nested.size() != 3 || !nested[1].nested || std::abs(nested[1].width - 150.0) > 0.1 || std::abs(nested[2].width - 150.0) > 0.1) return Fail("the size of a picture in an item");
        // In a list in centred text, and in a quote on a slide of few, large pixels.
        const std::vector<PlacedBlock> list = lay(SlideSyntax::Marp, uncover + "- x" + word + "\n\n  ![w:200](assets/branding/rayomd.png)\n\n- y\n");
        if (list.size() != 3 || !list[1].nested || std::abs(list[1].width - 150.0) > 0.1 || std::abs(list[1].bottom - list[1].top - 150.0) > 0.1) return Fail("a picture in a list in the middle");
        const std::vector<PlacedBlock> large = lay(SlideSyntax::Slidev, "---\ncanvasWidth: 100\n---\n\n> - x" + word + "\n>\n>   ![x](assets/branding/rayomd.png)\n");
        if (large.size() != 2 || large[1].width < 20.0f || large[1].bottom <= large[1].top || large[1].bottom > 540.0f) return Fail("a picture on a slide of large pixels");
        const std::vector<PlacedBlock> fit = lay(SlideSyntax::Marp, "# <!-- fit --> A $x$ b" + word + "\n");
        if (fit.size() != 1 || fit[0].size < 60.0f || fit[0].bottom - fit[0].top > 540.0f) return Fail("a heading with a formula as wide as its slide");
    }
    // An image with a size within a paragraph is its alt text, as any image there.
    std::string sized;
    if (!TinyPdf::BuildPdf("---\nmarp: true\n---\ntext ![w:20 icon](assets/branding/rayomd.png) ![w:2em](a.png) more\n", SlideOptions(), sized).Ok() ||
        sized.find("(text image: icon image: more) Tj") == std::string::npos) {
        return Fail("a sized image within text");
    }
    // A layout in Helvetica's widths of text with letters it has not finds the pictures whose paths have them.
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "rayomd-test-slides";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder);
    std::filesystem::copy_file(std::filesystem::path(RAYOMD_TEST_SOURCE_DIR) / "docs/assets/branding/rayomd.png", folder / std::filesystem::u8path("zdj\xC4\x99" "cie.png"));
    TinyPdf::PdfOptions options = SlideOptions(SlideSyntax::Marp);
    options.sourcePath = RayoMd::File::PathToUtf8((folder / "deck.md").native());
    const std::string picture = "![w:80](zdj\xC4\x99" "cie.png)";
    Deck deck;
    DeckGeometry geometry;
    const TinyPdf::BuildResult laid = TinyPdf::LayOutDeck("- \xC5\xBB\n\n  " + picture + "\n\n" + picture + "\n\n> " + picture + "\n\n- ![x](nie-\xC4\x99.png)\n", options, deck, geometry);
    std::filesystem::remove_all(folder);
    size_t pictures = 0;
    for (const PlacedBlock& block : geometry.slides[0]) pictures += block.picture && std::abs(block.width - 60.0) < 0.1;
    if (!laid.Ok() || pictures != 3) return Fail("pictures with letters outside of WinAnsi: " + std::to_string(pictures));
    return true;
}

// A session between a document and a deck gives what BuildPdf gives.
bool CheckSessions() {
    const std::string document = "# A\n\nText of a document.\n\n- one\n- two\n";
    const std::string deck = "---\nmarp: true\n---\n" + document + "\n---\n\n## B\n";
    TinyPdf::BuildSession session;
    std::string built;
    for (const std::string& text : { document, deck, deck, document, document + "\nMore.\n" }) {
        std::string wanted;
        const TinyPdf::BuildResult result = TinyPdf::BuildPdf(text, TinyPdf::PdfOptions(), wanted);
        if (!session.Build(text, TinyPdf::PdfOptions(), built).Ok() || !result.Ok() || built != wanted) return Fail("a session with a deck in it");
    }
    return true;
}

bool CheckGeometry() {
    // Slides of 10,000 blocks and hostile text end, and in little time.
    std::string many;
    for (int slide = 0; slide < 3000; slide++) many += "# S\n\ntext\n\n---\n\n";
    if (!parse_limits_tests::Bounded("3,000 slides", 6.0, 1024, [&]() {
            std::string pdf;
            return TinyPdf::BuildPdf(many, SlideOptions(TinyPdf::SlideSyntax::Marp), pdf).pages == 3001;
        })) {
        return false;
    }
    return parse_limits_tests::Bounded("a slide of a megabyte", 20.0, 1536, [&]() {
        std::string pdf;
        const std::string text = "# " + std::string(1 << 18, 'x') + "\n\n" + math_markdown_tests::Repeat("word ", 1 << 16) + "\n\n" + math_markdown_tests::Repeat("- a\n", 1 << 15);
        return TinyPdf::BuildPdf(text, SlideOptions(TinyPdf::SlideSyntax::Marp), pdf).pages == 1;
    });
}

class NoPictures final : public TinyPdf::Internal::SlidePictures {
public:
    bool Image(const TinyPdf::Internal::ImageSource&, TinyPdf::Internal::SlideImage&) override { return false; }
    bool Diagram(std::string_view, TinyPdf::Internal::SlideImage&) override { return false; }
};

// A slide's texts are read once for all of its layouts, and one that is not drawn only counts lines: at every scale
// and width that gives what a flow gives that reads them anew and draws.
bool CheckFlow() {
    using namespace TinyPdf::Internal;
    static constexpr const char* kPieces[] = { "word ", "a ", "hyphen-ated ", "typo\xE2\x80\x94graphy ", "**bold** ", "*it*al ", "`code` ", "`two words` ", "H~~2~~O ",
        "$x^2$ ", "$\\frac{a}{\\frac{b}{c}}$, ", "[a link](https://example.org) ", "f(x)[1](2) ", "note[^1] ", "longlonglonglonglonglonglonglonglonglonglonglonglong ", "wide", "x<br>y ",
        "**touch**`ing`*words*-together, ", "\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 ", "  ", "<sup>up</sup> ", "<mark>marked words</mark> ", "$$\\sum_i i$$ ", "\\\n" };
    uint32_t seed = 1;
    const auto random = [&seed](uint32_t below) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 16) % below;
    };
    const auto some = [&](uint32_t most) {
        std::string text = "t";
        for (uint32_t count = random(most); count > 0; count--) text += kPieces[random(std::size(kPieces))];
        return text;
    };
    for (int round = 0; round < 60; round++) {
        std::string markdown = "# " + some(6) + "\n\n" + some(60) + "\n\n- " + some(20) + "\n  - " + some(9) + "\n\n> " + some(20) + "\n\n|a|" + some(4) + "|\n|-|:-:|\n";
        for (int row = 0; row < 4; row++) markdown += "|" + some(5) + "|" + some(12) + "|\n";
        markdown += "\n```c\nint a = " + std::string(random(120), '1') + ";\n\tb();\n```\n\n[^1]: " + some(9) + "\n";
        for (const char* theme : { "default", "gaia", "uncover" }) {
            Deck deck;
            const TinyPdf::PdfOptions options = SlideOptions(TinyPdf::SlideSyntax::Marp);
            if (!ReadDeck("---\nmarp: true\ntheme: " + std::string(theme) + "\n---\n\n" + markdown, options, deck)) return Fail("a deck for the flow");
            const SlideTextScope slideText;
            Footnotes notes;
            std::vector<Block> blocks = ParseMarkdown(deck.text, &notes);
            DivideDeck(deck, blocks, notes);
            const DeckColors colors = ColorsOf(deck, deck.slides[0], options);
            const SlideFrame frame = FrameOf(deck, deck.slides[0], colors);
            StandardSlideFonts fonts(false);
            NoPictures pictures;
            SlideFlow kept(fonts, pictures, notes, options, nullptr);
            kept.Begin(deck, frame, colors);
            for (int layout = 0; layout < 6; layout++) {
                FlowBox box;
                box.width = 60.0 + random(900);
                box.unit = 0.05 + 0.01 * random(100);
                SlideFlow anew(fonts, pictures, notes, options, nullptr);
                anew.Begin(deck, frame, colors);
                kept.Again(layout % 3 == 2);
                for (SlideFlow* flow : { &anew, &kept }) {
                    flow->cap = 500.0;
                    flow->Add(blocks, box);
                    if (!notes.notes.empty()) flow->Note(1, box);
                }
                const auto fail = [&](const char* what) { return Fail(std::string(what) + " of a flow laid out again, theme " + theme + ", width " + std::to_string(box.width) + ", unit " + std::to_string(box.unit) + ":\n" + markdown); };
                if (kept.y != anew.y || kept.wrapped != anew.wrapped) return fail("the height");
                const auto numbers = [](const SlideFlow& flow) {
                    std::vector<int> found;
                    for (const SlideMark& mark : flow.marks) {
                        if (mark.kind == SlideMark::Kind::Reference) found.push_back(mark.number);
                    }
                    return found;
                };
                if (numbers(kept) != numbers(anew)) return fail("the notes");
                const auto same = [](double a, double b) { return std::abs(a - b) < 1e-9 * (1.0 + std::abs(a)); };
                if (!std::equal(kept.places.begin(), kept.places.end(), anew.places.begin(), anew.places.end(), [&](const FlowPlace& a, const FlowPlace& b) {
                        return a.block == b.block && a.inside == b.inside && a.top == b.top && a.bottom == b.bottom && same(a.x, b.x) && same(a.width, b.width);
                    })) {
                    return fail("the places");
                }
                if (kept.Drawing() && !std::equal(kept.items.begin(), kept.items.end(), anew.items.begin(), anew.items.end(), [&](const SlideItem& a, const SlideItem& b) {
                        return a.kind == b.kind && a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height && a.rgb == b.rgb && a.face == b.face &&
                            (a.kind != SlideItem::Kind::Text || kept.text.substr(a.begin, a.end - a.begin) == anew.text.substr(b.begin, b.end - b.begin));
                    })) {
                    return fail("the items");
                }
            }
        }
    }
    return true;
}

bool CheckSlides() {
    for (const std::string& word : { std::string(), std::string("Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87"), std::string("\xC3\xA9t\xC3\xA9"), std::string(kUnicode) }) {
        if (!CheckPages(word) || !CheckLongCode(word) || !CheckLinks(word) || !CheckColors(word)) {
            std::cerr << "slides: with \"" << word << "\"" << std::endl;
            return false;
        }
    }
    return CheckFlow() && CheckOptions() && CheckReviewed() && CheckSessions() && CheckGeometry();
}

} // namespace slides_tests
