// SPDX-License-Identifier: Apache-2.0

// Needs <fstream>, <string>, <vector>, ../src/core/pptx.h, pptx_checks.h, Build's RAYOMD_TEST_SOURCE_DIR;
// uses epub_tests::ReadZip, deck_tests::Fail, slides_tests::SlideOptions and kUnicode.
// PPTX output: the package of every deck as pptx_checks.h holds it, what each block becomes, the text as
// written, links, numbers, notes, looks, themes and the ZIP. Included inside the anonymous namespace of
// tests/core_tests.cpp.

namespace pptx_tests {

using TinyPdf::Internal::PackageEntry;

bool Fail(const std::string& what) {
    std::cerr << "PPTX: " << what << std::endl;
    return false;
}

struct Package {
    std::vector<PackageEntry> entries;
    TinyPdf::BuildResult result;
    std::string problem;

    explicit Package(const std::string& markdown, const TinyPdf::PdfOptions& options = slides_tests::SlideOptions()) {
        result = TinyPdf::Internal::BuildPptxEntries(markdown, options, entries);
        problem = result.Ok() ? PptxChecks::Problems(entries) : "error " + std::to_string(static_cast<int>(result.error));
    }
    std::string Slide(int number) const { return Entry("ppt/slides/slide" + std::to_string(number) + ".xml"); }
    std::string Entry(const std::string& name) const {
        const std::string* part = DocxChecks::Part(entries, name);
        return part != nullptr ? *part : std::string();
    }
};

bool Has(const std::string& xml, const char* what) {
    return xml.find(what) != std::string::npos;
}

// The text of a part's runs, a line break between its paragraphs.
std::string Text(const std::string& xml) {
    std::string text;
    for (size_t at = xml.find('<'); at != std::string::npos; at = xml.find('<', at + 1)) {
        if (xml.compare(at, 5, "<a:t>") == 0) text += xml.substr(at + 5, xml.find('<', at + 1) - at - 5);
        else if (xml.compare(at, 6, "</a:p>") == 0) text += '\n';
    }
    return text;
}

bool CheckBlocks() {
    const Package deck("---\nmarp: true\npaginate: true\nheader: Top\ntitle: The deck\nauthor: A. Uthor\nlang: pl\n---\n# Title\n\nText with **bold**, *it*, ~~st~~, `code`, <u>u</u>, x<sup>2</sup> and "
        "[a link](https://example.com/a?b=1&c=2), [slide 3](#3), [H](#second)[^n]\n\n- one\n  - two\n- [x] done\n\n0. zero\n1. first\n\n---\n\n## Second\n\n```js\nlet a = 'b' // <c>\n```\n\n"
        "> quoted\n>\n> - item\n\n> [!WARNING]\n> careful\n\n| h | k |\n|:-:|--:|\n| 1 | $x$ |\n\n***\n\n$$\\frac{a}{b}$$\n\nInline $y^2$ here\n\n![logo](assets/branding/rayomd.png)\n\n"
        "```mermaid\ngraph TD; A-->B\n```\n\n[^n]: A note.\n\n<!-- _paginate: false -->\n<!-- say <this> & that -->\n\n---\n<!-- _class: invert -->\n<!-- _backgroundColor: #102030 -->\n\n4. four\n5. five\n\ntext\n\n6. six\n");
    if (!deck.problem.empty()) return Fail(deck.problem);
    if (deck.result.pages != 4 || deck.result.failedImages != 0) return Fail("its slides: " + std::to_string(deck.result.pages));
    const std::string first = deck.Slide(1), second = deck.Slide(2), third = deck.Slide(3), fourth = deck.Slide(4);
    const std::string text = Text(first);
    if (text.find("Title\nText with bold, it, st, code, u, x2 and a link, slide 3, H1\none\ntwo\ndone\n0. zero\nfirst\n1. A note.\nTop\n1\n") != 0) return Fail("the first slide's text:\n" + text);
    if (!Has(first, "<p:ph type=\"title\"/>") || !Has(first, "<p:ph idx=\"1\"/>") || !Has(first, " b=\"1\"") || !Has(first, " i=\"1\"") || !Has(first, " strike=\"sngStrike\"") ||
        !Has(first, " u=\"sng\"") || !Has(first, " baseline=\"30000\"") || !Has(first, "<a:latin typeface=\"Courier New\"/>")) {
        return Fail("runs of the first slide");
    }
    if (!Has(first, "<a:buChar char=\"\xE2\x80\xA2\"/>") || !Has(first, "<a:buChar char=\"\xE2\x97\xA6\"/>") || !Has(first, "<a:buAutoNum type=\"arabicPeriod\"/>") ||
        !Has(first, "<a:buFont typeface=\"Segoe UI Symbol\"/><a:buChar char=\"\xE2\x98\x91\"/>")) {
        return Fail("list markers");
    }
    const std::string relationships = deck.Entry("ppt/slides/_rels/slide1.xml.rels");
    if (!Has(relationships, "Target=\"https://example.com/a?b=1&amp;c=2\" TargetMode=\"External\"") || !Has(relationships, "Target=\"slide3.xml\"") || !Has(relationships, "Target=\"slide2.xml\"") ||
        !Has(first, "action=\"ppaction://hlinksldjump\"")) {
        return Fail("links: " + relationships);
    }
    if (!Has(first, "type=\"slidenum\"") || Has(third, "type=\"slidenum\"") || !Has(fourth, "type=\"slidenum\"")) return Fail("page numbers");
    // The second slide: code, quotes, a table and formulas twice, the notes; the rule parted it.
    const std::string rest = Text(second);
    if (!Has(rest, "let a = 'b' // &lt;c&gt;\n") || !Has(rest, "quoted\n") || !Has(rest, "Warning\ncareful\n") || !Has(second, "<a:tbl>") || !Has(second, "Requires=\"a14\"")) return Fail("the second slide:\n" + rest);
    if (deck.Entry("ppt/notesSlides/notesSlide3.xml").find("say &lt;this&gt; &amp; that") == std::string::npos) return Fail("the notes");
    if (!Has(third, "<m:oMathPara>") || !Has(third, "<p:pic>") || !Has(third, "asvg:svgBlip") || !Has(Text(third), "Inline y\xC2\xB2 here") || !Has(third, "descr=\"logo\"")) return Fail("formulas and pictures");
    // The last: its own background, the dark master, numbers that go on after a paragraph.
    if (!Has(fourth, "<p:bg><p:bgPr><a:solidFill><a:srgbClr val=\"102030\"/>") || !Has(deck.Entry("ppt/slides/_rels/slide4.xml.rels"), "slideLayout3.xml")) return Fail("a slide of another look");
    if (!Has(fourth, "startAt=\"4\"") || !Has(fourth, "startAt=\"5\"") || !Has(fourth, "startAt=\"6\"")) return Fail("numbers of lists that begin elsewhere");
    if (!Has(deck.Entry("docProps/core.xml"), "<dc:title>The deck</dc:title>") || !Has(deck.Entry("ppt/presentation.xml"), "lang=\"pl\"")) return Fail("the metadata");
    if (deck.Entry("ppt/theme/theme2.xml").find("0D1117") == std::string::npos) return Fail("the dark theme");
    return true;
}

// Decks of every kind give packages that hold.
bool CheckPackages() {
    std::vector<std::string> decks;
    for (const char* name : { "/docs/slides_marp.md", "/docs/slides_slidev.md", "/tester.md", "/README.md" }) {
        std::ifstream file(std::string(RAYOMD_TEST_SOURCE_DIR) + name, std::ios::binary);
        decks.emplace_back((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    }
    decks.push_back("");
    decks.push_back("---\nmarp: true\n---\n\n---\n\n---\n");
    decks.push_back("# " + std::string(slides_tests::kUnicode) + "\n\n\xE4\xB8\xAD\xE6\x96\x87 \xE2\x9C\x85 \xF0\x9F\x98\x80\n\n1. a\n1. b\n1. c\n\n<!-- -->\n\n1. d\n\n100000. e\n");
    decks.push_back("---\nlayout: two-cols\naspectRatio: 0.3\nbackground: nowhere.png\n---\n- a [x](javascript:alert(1)) [y](#nowhere) [z](file:///etc/passwd)\n\n::right::\n\n![](missing.png) ![a](https://example.com/a.png)\n");
    decks.push_back("$$\\begin{pmatrix} a & b \\\\ c & d \\end{pmatrix}$$\n\n$$\\text{\xC5\xBC" "a} \\textbf{b}$$\n\n# $x$ and `y` [^1]\n\n[^1]: N $z$[^2]\n[^2]: M\n\n> $$k$$\n> | a |\n> ```\n> c\n> ```\n> ![q](r.png)\n");
    decks.push_back("# A\n\n" + math_markdown_tests::Repeat("- x\n", 300) + "\n\n" + math_markdown_tests::Repeat("| a | b |\n|---|---|\n| c | d |\n\n", 20));
    for (size_t index = 0; index < decks.size(); index++) {
        for (const bool black : { false, true }) {
            TinyPdf::PdfOptions options = slides_tests::SlideOptions();
            options.blackText = black;
            options.pageNumbers = black;
            const Package package(decks[index], options);
            if (!package.problem.empty()) return Fail("deck " + std::to_string(index) + ": " + package.problem);
        }
    }
    // Auto and Off are slides too; the ZIP holds the same parts; the same bytes twice.
    TinyPdf::PdfOptions options = slides_tests::SlideOptions(TinyPdf::SlideSyntax::Off);
    std::string bytes, again;
    if (!TinyPdf::BuildPptx(decks[0], options, bytes).Ok() || !TinyPdf::BuildPptx(decks[0], options, again).Ok() || bytes != again) return Fail("the same deck twice");
    std::vector<epub_tests::ZipEntry> files;
    if (!epub_tests::ReadZip(bytes, files) || files.empty() || files[0].name != "[Content_Types].xml") return Fail("the ZIP");
    // The status symbols as written, letters the standard fonts lack too.
    const std::string slide = Text(Package("Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 \xE2\x9C\x85\n").Slide(1));
    if (slide != "Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 \xE2\x9C\x85\n") return Fail("text as written: " + slide);
    std::atomic<bool> cancel{ true };
    options.cancel = &cancel;
    if (TinyPdf::BuildPptx(decks[0], options, bytes).error != TinyPdf::BuildError::Cancelled) return Fail("a build cancelled");
    return true;
}

// Text that reads otherwise in the encoding it is laid out in, and blocks a slide does not show: the text is all there.
bool CheckOneParse() {
    const std::pair<const char*, const char*> texts[] = {
        { "Prices fell:\n\xE2\x88\x92 5 percent in May\n\xE2\x88\x92 2 percent in June\n", "June" },   // U+2212
        { "\xE2\x80\x90 one\n\xE2\x80\x90 two\n\nend\n", "end" },                                     // U+2010
        { "a\n\xC2\xAD\nb\n\nend\n", "end" },                                                       // U+00AD alone
        { "\xEF\xBB\xBF- a\n\n\xEF\xBB\xBF- b\n\nend\n", "end" },
        { "1.\xE2\x80\xAFone\n2.\xE2\x80\xAFtwo\n\nend\n", "end" },                               // U+202F
        { "a[^\xC5\x82]\n\n[^l]: note\n\nend\n", "end" },
        { "# Status\n\n\xE2\x9C\x85: done\n\nLast paragraph\n", "Last paragraph" },               // U+2705
        { "[TOC]\n\n# A\n\nx\n\n## B\n\nend\n", "end" },
        { "---\nmarp: true\nheadingDivider: 1\n---\n[TOC]\n\n# A\n\nx\n\n# B\n\nend\n", "end" },
    };
    for (const auto& [markdown, last] : texts) {
        const Package deck(markdown);
        if (!deck.problem.empty()) return Fail(std::string(markdown) + ": " + deck.problem);
        if (!Has(Text(deck.Slide(static_cast<int>(deck.result.pages))), last)) return Fail(std::string("lost the end of ") + markdown);
    }
    return true;
}

bool CheckReviewed() {
    // A list in centred text is as wide as its widest item and its text begins at the left of it.
    const Package centred("---\nmarp: true\ntheme: uncover\n---\n# Title\n\ntext\n\n- one\n- a longer item\n\n![](nope.png)\n");
    const std::string list = centred.Slide(1);
    const size_t item = list.find("<a:buChar");
    if (!centred.problem.empty() || item == std::string::npos || list.rfind(" algn=\"l\"", item) < list.rfind("<a:pPr", item)) return Fail("a list in centred text");
    if (centred.result.failedImages != 1 || list.rfind("<a:lvl1pPr algn=\"ctr\">") == std::string::npos || list.rfind("<a:lvl1pPr algn=\"ctr\">") < item) return Fail("an image that cannot be shown");
    // Pictures inside of an item and a quote, with room for them in the text.
    const Package inside("1. Open\n\n   ![logo](assets/branding/rayomd.png)\n\n   then ![x](assets/branding/rayomd.png)\n\n2. next\n\n"
        "> see\n>\n> ```mermaid\n> graph TD; A-->B\n> ```\n>\n> after[^1]\n\n[^1]: a\n\n    ![note](assets/branding/rayomd.png)\n");
    const std::string pictures = inside.Slide(1);
    if (!inside.problem.empty() || CountOccurrences(pictures, "<p:pic>") != 3 || !Has(pictures, "asvg:svgBlip") || !Has(pictures, "descr=\"note\"") ||
        Has(Text(pictures), "graph TD") || !Has(Text(pictures), "next\n") || inside.result.failedImages != 0) {
        return Fail("pictures inside of blocks: " + inside.problem + "\n" + Text(pictures));
    }
    // A formula's picture is as large as the PDF draws the formula: 29 x 0.75 x 1.16 points of text, a sum sign with
    // its limits 2.63 of them high, and a tenth of its size above and below.
    const std::string formula = Package("$$\\sum_{i=1}^n i$$\n").Slide(1);
    const size_t drawn = formula.find("<a:ext cx=", formula.find("<p:pic>"));
    const double high = drawn == std::string::npos ? 0.0 : std::atof(formula.c_str() + formula.find(" cy=\"", drawn) + 5) / 12700.0;
    if (high < 68.0 || high > 75.0) return Fail("the size of a formula's picture: " + std::to_string(high));
    // Slides of few, large pixels.
    for (const char* front : { "canvasWidth: 100", "canvasWidth: 140", "canvasWidth: 316\naspectRatio: 4", "canvasWidth: 100\naspectRatio: 0.3\nlayout: two-cols",
                               "aspectRatio: 0.3\ncanvasWidth: 200\nlayout: image-left\nimage: assets/branding/rayomd.png\nbackgroundSize: contain" }) {
        const Package small("---\n" + std::string(front) + "\n---\n# T\n\n| a | b |\n|---|---|\n| c | d |\n\n- x\n\n::right::\n\ny\n", slides_tests::SlideOptions(TinyPdf::SlideSyntax::Slidev));
        if (!small.problem.empty()) return Fail(std::string(front) + ": " + small.problem);
    }
    // A display formula with a paragraph of its own; a title's formula in its colour; a note that begins with a list.
    const Package formulas("# Energy $E=mc^2$\n\n> $$\\sum_{i=1}^n i$$\n\nsum $$\\sum_i i$$ here[^1]\n\n[^1]:\n    - a\n");
    const std::string shown = formulas.Slide(1);
    if (!formulas.problem.empty() || CountOccurrences(shown, "<m:oMathPara>") != 1 || !Has(shown, "undOvr") || !Has(Text(shown), "\n1. \na\n")) {
        return Fail("formulas and notes: " + formulas.problem + "\n" + Text(shown));
    }
    TinyPdf::PdfOptions options = slides_tests::SlideOptions();
    options.theme.headingColor = 0xC00000;
    const std::string title = Package("# Energy $E$\n", options).Slide(1);
    if (!Has(title, "C00000") || Has(title.substr(0, title.find("mc:Fallback")), "1F2328")) return Fail("a title's formula");
    // Time linear in the text boxes of a slide and in the notes of a deck.
    const std::string boxes = "```\n" + math_markdown_tests::Repeat("let a = b;\n", 4000) + "```\n\n" + math_markdown_tests::Repeat("t\n\n> q\n\n", 8000);
    std::string notes = "---\nmarp: true\n---\n";
    for (int note = 0; note < 20000; note++) notes += (note % 4 == 0 ? "\n---\n\n" : "") + std::string("t[^") + std::to_string(note) + "]\n\n[^" + std::to_string(note) + "]: n\n\n";
    for (const std::string_view markdown : { std::string_view(boxes), std::string_view(notes) }) {
        if (!parse_limits_tests::Bounded("a PPTX of many boxes or notes", 8.0, 1024, [&]() { return Package(std::string(markdown)).result.Ok(); })) return false;
    }
    return true;
}

// A layout for the places alone measures most blocks (SlideCall::Measure): they stand where the PDF, which draws them, has
// them, also on slides laid out several times and beside blocks that have to be drawn.
bool CheckMeasured() {
    const std::string blocks[] = {
        "A paragraph of some length with **bold**, `code` and [a link](https://example.com), which takes more than one line of its slide.\n\n",
        "Plain words only, enough of them that they take more than one line of the slide they are on, whatever its size may be.\n\n",
        "Formulas $x^2$ and\n\n$$\\sum_{i=1}^n i$$\n\nand $$\\frac{a}{b}$$ in text\n\n",
        "- item\n  - below it, with *emphasis*\n    1. deeper\n\n    a paragraph\n- [x] done\n- $\\binom{n}{k}$\n\n",
        "- refers[^a]\n  - to a note\n\n",
        "7. seven\n8. eight, a longer item that has to be broken where its line ends, as every item of such a length has to be\n\n",
        "| a | b |\n|---|:-:|\n| cell | *more* text in a cell than fits on one line of a column, so that it takes two of them or three |\n| | c |\n\n",
        "| $x$ | b |\n|---|---|\n| $\\frac{\\frac{a}{b}}{c}$ | plain text beside a formula that is higher than a line of the table |\n\n",
        "| a[^a] | b |\n|---|---|\n| c | d |\n\n",
        "```cpp\nint main() { return 0; }   // a comment that makes this line longer than the others of the block, and then some more words\n\n\tx();\n```\n\n",
        "> quoted\n>\n> - item\n>   - inner\n>\n> > deeper\n>\n> ```\n> code\n> ```\n\n", "> [!NOTE]\n> careful\n\n", "> [!TIP] A title\n> text\n\n", "> ### Heading\n> text\n\n",
        "line  \nbreak<br>and\nmore\n\n", "<p align=\"center\">centred text</p>\n\n", "H<sup>2</sup>O \xE2\x9C\x85 \xE2\x80\x94 dash\n\n",
    };
    std::vector<std::string> decks;
    for (const char* theme : { "default", "uncover" }) {
        for (const size_t times : { 1, 3 }) {
            std::string deck = "---\nmarp: true\ntheme: " + std::string(theme) + "\n---\n";
            std::string all;
            for (size_t block = 0; block < std::size(blocks); block++) {
                deck += "# T\n\n" + math_markdown_tests::Repeat(blocks[block], times * 4) + blocks[(block + 5) % std::size(blocks)] + "\n---\n\n";
                all += math_markdown_tests::Repeat(blocks[block], times);
            }
            decks.push_back(deck + all + "\n[^a]: note\n");
        }
    }
    for (const std::string& markdown : decks) {
        TinyPdf::PdfOptions options = slides_tests::SlideOptions();
        TinyPdf::Internal::Deck deck;
        TinyPdf::Internal::DeckGeometry geometry;
        std::vector<TinyPdf::SourceBlock> drawn;
        std::string pdf;
        if (!TinyPdf::LayOutDeck(markdown, options, deck, geometry).Ok()) return Fail("a layout for the places");
        options.sourceMap = &drawn;
        if (!TinyPdf::BuildPdf(markdown, options, pdf).Ok()) return Fail("a PDF of the same deck");
        size_t at = 0, compared = 0;
        for (size_t slide = 0; slide < geometry.slides.size(); slide++) {
            for (const TinyPdf::Internal::PlacedBlock& place : geometry.slides[slide]) {
                if (place.nested || place.block >= geometry.blocks.size()) continue;
                if (at == drawn.size() || drawn[at].page != slide) return Fail("the blocks of slide " + std::to_string(slide + 1));
                const TinyPdf::SourceBlock& block = drawn[at++];
                if (geometry.blocks[place.block].type == TinyPdf::Internal::BlockType::Heading) continue;   // its place is its text's
                compared++;
                if (std::abs(block.top - place.top) > 0.01f) return Fail("block " + std::to_string(place.block) + " of slide " + std::to_string(slide + 1) + " at " + std::to_string(place.top) + ", drawn at " + std::to_string(block.top));
            }
        }
        if (compared < 80) return Fail("places compared: " + std::to_string(compared));
    }
    return true;
}

// The slides deflated while others are written (PackAhead) make the package that is deflated once all are there: with
// the helpers free, with all of them at another job, and with parts nobody packed when the build ends.
bool CheckPackAhead() {
    std::string markdown = "---\nmarp: true\n---\n";
    for (int slide = 0; slide < 40; slide++) {
        markdown += "# Slide " + std::to_string(slide) + "\n\n| a | b |\n|---|---|\n";
        for (int row = 0; row < slide; row++) markdown += "| cell " + std::to_string(row * slide) + " | *b* |\n";
        markdown += "\n---\n\n";
    }
    const TinyPdf::PdfOptions options = slides_tests::SlideOptions();
    Package deck(markdown);
    std::string whole, ahead;
    RayoMd::File::Pieces pieces(whole);
    if (!deck.problem.empty() || !TinyPdf::Internal::ZipPackage(deck.result, deck.entries, pieces, nullptr).Ok()) return Fail("a deck of 40 slides");
    if (!TinyPdf::BuildPptx(markdown, options, ahead).Ok() || ahead != whole) return Fail("slides packed while others are written");

    struct Hold final : TinyPdf::Internal::HelperJob {
        std::mutex gate;
        std::condition_variable opened;
        bool open = false;
        std::atomic<unsigned> holding{ 0 };
        void Work() override {
            holding++;
            std::unique_lock<std::mutex> lock(gate);
            opened.wait(lock, [&] { return open; });
        }
    } hold;
    TinyPdf::Internal::RequestHelpers(hold, TinyPdf::Internal::kMaxHelpers);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (hold.holding < TinyPdf::Internal::kMaxHelpers && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    const bool alone = TinyPdf::BuildPptx(markdown, options, ahead).Ok() && ahead == whole;
    {
        std::lock_guard<std::mutex> lock(hold.gate);
        hold.open = true;
    }
    hold.opened.notify_all();
    TinyPdf::Internal::LeaveHelpers(hold);
    if (!alone) return Fail("slides packed without a helper");

    std::atomic<bool> cancel{ false };
    std::vector<PackageEntry> entries;
    {
        TinyPdf::Internal::PackAhead packing(&cancel);
        for (int part = 0; part < 100; part++) {
            entries.emplace_back("part" + std::to_string(part), std::string(5000 + static_cast<size_t>(part), 'x'));
            packing.Take(entries.back());
            if (entries.back().ahead == nullptr || entries.back().Size() != 5000 + static_cast<size_t>(part)) return Fail("a part taken");
        }
        entries.emplace_back("small", "x");
        packing.Take(entries.back());
        if (entries.back().ahead != nullptr || entries.back().data != "x") return Fail("a small part stays");
    }
    TinyPdf::Internal::PackAhead packing(&cancel);
    entries.clear();
    entries.emplace_back("part", std::string(5000, 'x'));
    cancel = true;
    packing.Take(entries.back());
    ahead = "old";
    RayoMd::File::Pieces old(ahead);
    if (TinyPdf::Internal::ZipPackage(TinyPdf::BuildResult(), entries, old, &cancel, &packing).error != TinyPdf::BuildError::Cancelled || !ahead.empty()) {
        return Fail("packing cancelled");
    }
    return true;
}

bool CheckPptx() {
    return CheckBlocks() && CheckPackages() && CheckOneParse() && CheckReviewed() && CheckMeasured() && CheckPackAhead();
}

} // namespace pptx_tests
