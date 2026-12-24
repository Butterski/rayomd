// SPDX-License-Identifier: Apache-2.0

// Needs what epub_tests.inc needs, html_checks.h, src/common/base64.h, src/core/html_export.h.
// HTML output (core check 148): base64, the one page of a document and of a book, a site's pages.
// HTML inside Markdown is html_tests.inc's. Included inside the anonymous namespace of
// tests/core_tests.cpp, after epub_tests.inc.

namespace html_export_tests {

using epub_tests::DotPng;
using epub_tests::Occurrences;
using epub_tests::TempFolder;
namespace fs = std::filesystem;

bool Fail(const std::string& what) {
    std::cerr << "HTML: " << what << std::endl;
    return false;
}

bool Has(const std::string& text, std::string_view needle) {
    return text.find(needle) != std::string::npos;
}

// A byte at a time: a digit whenever six bits are there.
std::string ReferenceBase64(std::string_view bytes) {
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    uint32_t bits = 0;
    int held = 0;
    for (const char c : bytes) {
        bits = bits << 8 | static_cast<uint8_t>(c);
        for (held += 8; held >= 6; held -= 6) out += digits[bits >> (held - 6) & 63];
    }
    if (held > 0) out += digits[bits << (6 - held) & 63];
    while (out.size() % 4 != 0) out += '=';
    return out;
}

bool CheckBase64() {
    std::string bytes(4096, '\0');
    uint32_t state = 5;
    for (char& c : bytes) {
        state = state * 1103515245u + 12345u;
        c = static_cast<char>(state >> 16);
    }
    for (size_t at = 0; at < 256; at++) bytes[at] = static_cast<char>(at);   // every byte, so every digit
    for (size_t offset = 0; offset < 32; offset++) {
        for (size_t size = 0; size <= 100; size++) {
            const std::string_view part = std::string_view(bytes).substr(offset * 9, size);
            const std::string expected = ReferenceBase64(part);
            if (RayoMd::Base64Size(size) != expected.size()) return Fail("Base64Size");
            for (char* (*encode)(const uint8_t*, size_t, char*) : { &RayoMd::EncodeBase64, &RayoMd::EncodeBase64Portable }) {
                std::string out(expected.size() + 40, '~');
                const char* const end = encode(reinterpret_cast<const uint8_t*>(part.data()), size, &out[0]);
                if (end != out.data() + expected.size() || out.compare(0, expected.size(), expected) != 0 ||
                    out.find_first_not_of('~', expected.size()) != std::string::npos) {
                    return Fail("base64 of " + std::to_string(size) + " bytes");
                }
            }
        }
    }
    std::string whole(RayoMd::Base64Size(bytes.size()), '\0');
    RayoMd::EncodeBase64(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), &whole[0]);
    return whole == ReferenceBase64(bytes) || Fail("base64 of 4,096 bytes");
}

// The page of `markdown` in `html`, which passes HtmlChecks::Problems.
bool Page(const std::string& markdown, std::string& html, const TinyPdf::PdfOptions& options = TinyPdf::PdfOptions(),
    TinyPdf::BuildResult* result = nullptr) {
    const TinyPdf::BuildResult built = TinyPdf::BuildHtml(markdown, options, html);
    if (result != nullptr) *result = built;
    if (!built.Ok() || built.pages != 1) return Fail("no page of: " + markdown.substr(0, 60));
    const std::string problem = HtmlChecks::Problems(html);
    return problem.empty() || Fail(problem + "\n of: " + markdown.substr(0, 200));
}

bool CheckIds() {
    std::string html;
    // GitHub's anchors, a repeated one numbered; one of no letters takes none from another heading; a
    // link to nothing is text.
    if (!Page("# A b\n\n## Same\n\n## Same\n\n## !!!\n\n## ...\n\n## Section 1\n\n[x](#same-1) [y](#nowhere) [top](#top) [z](#section-1) [w](#)\n", html)) return false;
    if (!Has(html, "<h1 id=\"a-b\">A b</h1>") || !Has(html, "<h2 id=\"same-1\">") || !Has(html, "href=\"#same-1\"") ||
        !Has(html, "<h2 id=\"id.0\">!!!</h2>") || !Has(html, "<h2 id=\"id.1\">...</h2>") || !Has(html, "<h2 id=\"section-1\">Section 1</h2>") ||
        !Has(html, "<a href=\"#section-1\">z</a>") || !Has(html, "<a href=\"#\">w</a>") || Has(html, "nowhere") || !Has(html, "<a href=\"#\">top</a>")) {
        return Fail("headings' anchors and the links to them");
    }
    // An HTML id is document text: a quote stays inside its attribute, and links find it.
    if (!Page("<a id='x\" onclick=\"y&amp;<b>%41'></a>\n\nText [go](#x%22%20onclick=%22y&%3Cb%3E%2541).\n\n"
              "<a id=\"za\xC5\xBC\"></a>\n\nMore [on](#za\xC5\xBC).\n", html)) return false;
    if (!Has(html, "id=\"x&quot; onclick=&quot;y&amp;&lt;b&gt;%41\"") || !Has(html, "href=\"#x%22%20onclick=%22y%26%3Cb%3E%2541\"") ||
        !Has(html, "id=\"za\xC5\xBC\"") || !Has(html, "href=\"#za%C5%BC\"")) {
        return Fail("an HTML id with a quote in it");
    }
    // The page's own ids give way to the document's: a glyph's, a note's; and an id a parser would
    // change is another.
    if (!Page("# fn 1\n\n<a id=\"g.1-120\"></a>\n\n$x$ [a](#g.1-120) [b](#fn-1)[^n]\n\n<a id=\"tab&#9;stop\"></a>\n\n"
              "[c](#tab%09stop)\n\n[^n]: Note.\n", html)) return false;
    if (Occurrences(html, "<a href=\"#") < 3 || !Has(html, "<h1 id=\"fn-1\">") || Has(html, "<span id=\"g.1-120\">") ||
        !Has(html, "<path id=\"g.1-120\"")) {
        return Fail("ids that meet the page's own");
    }
    // Every target's index in its token, those holding a token's first byte too.
    std::string many;
    for (int k = 0; k < 700; k++) many += "## Part " + std::to_string(k) + "\n\n[to it](#part-" + std::to_string(699 - k) + ")\n\n";
    if (!Page(many, html)) return false;
    for (int k = 0; k < 700; k++) {
        if (!Has(html, "href=\"#part-" + std::to_string(k) + "\"")) return Fail("700 links to 700 headings");
    }
    return true;
}

bool CheckBody() {
    std::string html;
    // Notes after the text, each back to its first reference.
    if (!Page("A[^a] b[^b] a[^a].\n\n[^b]: Second[^c].\n[^a]: First.\n\n    More.\n[^c]: Third.\n[^z]: Unused.\n", html)) return false;
    if (Occurrences(html, "role=\"doc-noteref\"") != 4 || Occurrences(html, "id=\"fnref-1\"") != 1 ||
        !Has(html, "<aside role=\"doc-footnote\" id=\"fn-1\">\n<p><a href=\"#fnref-1\">1.</a> First.</p>\n<p>More.</p>\n</aside>") ||
        !Has(html, "id=\"fn-3\"") || Has(html, "epub:")) {
        return Fail("notes after the text");
    }
    // A page break inside the text only; the page stays one.
    if (!Page("\\pagebreak\n\nOne\n\n\\pagebreak\n\nTwo\n\n\\pagebreak\n", html)) return false;
    if (Occurrences(html, "<div class=\"page-break\"></div>") != 1) return Fail("page breaks");
    // Links: relative ones as the source has them, escaped; no script.
    if (!Page("[a](other/file.md#part) [b](x%20y.html?q=1&r=2) [c](javascript:alert(1)) [d](https://e.org/)\n", html)) return false;
    if (!Has(html, "href=\"other/file.md#part\"") || !Has(html, "href=\"x%20y.html?q=1&amp;r=2\"") || Has(html, "javascript") ||
        !Has(html, "href=\"https://e.org/\"")) {
        return Fail("links to other files");
    }
    // Formulas: each glyph defined once, in the text's colour.
    if (!Page("$x^2$ and $x^2$ and $x$\n\n## Bold $x$\n\n$$\\frac{x}{\\mathbb{R}}$$\n", html)) return false;
    if (Occurrences(html, "<path id=\"g.1-120\"") != 1 || Occurrences(html, "href=\"#g.1-120\"") < 4 || !Has(html, "fill=\"currentColor\"") ||
        !Has(html, "role=\"img\" aria-label=\"x^2\"") || !Has(html, "<p class=\"math\"><svg class=\"mi\"")) {
        return Fail("formulas take their glyphs from the page");
    }
    if (!Page("No formula.\n", html) || Has(html, "<defs>")) return Fail("a page without formulas defines glyphs");
    // Diagrams in the text, their source the label; with --no-diagrams code.
    const std::string diagram = "```mermaid\ngraph TD; A[\"x < y\"]-->B\n```\n";
    if (!Page(diagram + "\n" + diagram, html)) return false;
    if (Occurrences(html, "<figure class=\"diagram\" role=\"img\" aria-label=\"graph TD; A[&quot;x &lt; y&quot;]--&gt;B\">\n<svg") != 2) {
        return Fail("a diagram as an <svg>");
    }
    // A style's paint names nothing outside the page, wherever in the value it would.
    if (!Page("```mermaid\ngraph TD; a-->b\nstyle a fill:var(--x,url(//host/a.svg#p)),stroke:URL(//host/b#p)\n"
              "style b fill:hsl(1,2%,3%)\n```\n", html)) {
        return false;
    }
    if (Has(html, "=\"var(") || Occurrences(html, "=\"URL(") != 0 || !Has(html, "fill=\"hsl(1,2%,3%)\"")) {
        return Fail("a diagram's paint that names a file");
    }
    // A wide diagram is not narrowed until its labels cannot be read; a small one has no floor.
    std::string wide = "```mermaid\nflowchart LR\n";
    for (int k = 0; k < 9; k++) wide += "n" + std::to_string(k) + "[A label of some words] --> n" + std::to_string(k + 1) + "\n";
    if (!Page(wide + "```\n", html) || !Has(html, "<svg class=\"wide\" style=\"min-width:") || !Page(diagram, html) || Has(html, "min-width:4") || Has(html, "<svg style=") || Has(html, "<svg class=\"wide")) {
        return Fail("the least width of a diagram");
    }
    // Cells of sentences and with long words have a least width in a table that scrolls, a number and its unit stay
    // together, and a table whose words are wider than the text uses the window: the first three columns never do.
    const std::string longWord(30, 'x');
    if (!Page("| a | b | c |\n|---|--:|--:|\n| " + longWord + " and words that make this cell one of sentences | " +
              "words that make this cell one of sentences, more than sixty bytes | 1,480 KB |\n| " + longWord + "|" + longWord + "|" + longWord +
              " |\n\n> | a | b | c | d |\n> |---|---|---|---|\n> |" + longWord + "|" + longWord + "|" + longWord + "|" + longWord + "|\n", html) ||
        !Has(html, "<td class=\"w p\">") || !Has(html, "<td class=\"p r\">") || !Has(html, "<td class=\"k r\">1,480 KB</td>") ||
        Occurrences(html, "<div class=\"wide") != 1 || !Has(html, "<blockquote>\n<div class=\"wide\" style=\"--t:54.6\">\n<table>") ||
        Occurrences(html, "<th style=\"--w:12.5\">") != 4) {
        return Fail("the classes of tables and cells");
    }
    // A path's lines may end after its slashes: an address's and code's.
    if (!Page("https://example.org/a/long/path/index.html [and/or](x) `src/core/markdown_parser.cpp` `src/core/html.h`\n", html) ||
        !Has(html, ">https://example.org/<wbr/>a/<wbr/>long/<wbr/>path/<wbr/>index.html</a>") || !Has(html, "<a href=\"x\">and/or</a>") ||
        !Has(html, "<code>src/<wbr/>core/<wbr/>markdown_parser.cpp</code> <code class=\"k\">src/core/html.h</code>")) {
        return Fail("the breaks of paths");
    }
    TinyPdf::PdfOptions options;
    options.diagrams = false;
    options.highlightCode = false;
    if (!Page(diagram + "\n```python\ndef f(): pass\n```\n", html, options) || Has(html, "<figure") || Has(html, "<span class=\"t")) {
        return Fail("--no-diagrams, --no-highlight");
    }
    // The table of contents, heading numbers, the metadata; markup in them is text.
    options = TinyPdf::PdfOptions();
    options.toc = true;
    options.numberHeadings = 2;
    if (!Page("---\ntitle: </title><b>\nauthor: \"A \\\"B\\\"\"\ndescription: D\nlang: pl\n---\n# T\n\n## One\n\n## Two\n", html, options)) return false;
    if (!Has(html, "<title>&lt;/title&gt;&lt;b&gt;</title>") || !Has(html, "<html lang=\"pl\">") ||
        !Has(html, "<meta name=\"author\" content=\"A &quot;B&quot;\"/>") || !Has(html, "<meta name=\"description\" content=\"D\"/>") ||
        !Has(html, "<a href=\"#two\">2 Two</a>") || !Has(html, "<h2 id=\"two\"><span class=\"num\">2</span> Two</h2>")) {
        return Fail("the table of contents, numbers and metadata");
    }
    // Text that is no UTF-8, and the bytes tokens are made of.
    if (!Page("Bad \xC3 byte \x01\x01\x01\x01\x01 \x02\x01\x01\x01\x01 here.\n", html) || !Has(html, "Bad \xEF\xBF\xBD byte")) return Fail("bytes");
    return Page("", html) && (Has(html, "<p>Empty document</p>") || Fail("an empty document"));
}

// Text from the right: the way of the document, of a block that runs the other, and of what is in it.
bool CheckWays() {
    using TinyPdf::Internal::TextWay;
    using TinyPdf::Internal::WayOf;
    const std::string alef = "\xD8\xA7", shin = "\xD7\xA9", armenian = "\xD5\xA1", cjk = "\xE4\xBD\xA0", emoji = "\xF0\x9F\x98\x80";
    const struct {
        std::string text;
        TextWay left, right;   // in text from the left, and from the right
    } cases[] = {
        { "", TextWay::None, TextWay::None }, { "1. (2) \xE2\x80\x94 " + emoji, TextWay::None, TextWay::None },
        { "a" + alef, TextWay::Left, TextWay::Right }, { "**" + shin + "** a", TextWay::Right, TextWay::Right },
        { armenian + alef, TextWay::Left, TextWay::Right }, { cjk, TextWay::Left, TextWay::Left },
        { "`code` $x$ <b>&nbsp;" + alef, TextWay::Right, TextWay::Right }, { "$5 and " + shin, TextWay::Left, TextWay::Right },
        { "\xEF\xB7\xB2 a", TextWay::Right, TextWay::Right }, { "\xE0\xA2\xA0", TextWay::Right, TextWay::Right },
        { std::string(256, '1') + alef, TextWay::None, TextWay::None },
    };
    for (const auto& c : cases) {
        if (WayOf(std::string_view(c.text), false) != c.left || WayOf(std::string_view(c.text), true) != c.right) return Fail("the way of \"" + c.text + "\"");
    }
    // The scan for such letters, wherever in a step of 64 bytes they are.
    for (size_t size = 0; size < 200; size++) {
        std::string text(size, 'x');
        if (TinyPdf::Internal::MayRunFromRight(text)) return Fail("Latin letters that run from the right");
        for (size_t at = 0; at + 1 < size; at++) {
            text.replace(at, 2, at % 2 == 0 ? shin : alef);
            const bool found = TinyPdf::Internal::MayRunFromRight(text);
            text.replace(at, 2, cjk, 0, 2);
            if (!found || TinyPdf::Internal::MayRunFromRight(text)) return Fail("a letter that runs from the right at " + std::to_string(at));
            text.replace(at, 2, "xx");
        }
    }
    std::string html;
    if (!Page("# Title\n\n" + alef + " one\n\n- " + shin + "\n  - " + alef + "\n- item\n\n> " + shin + "\n>\n> a\n\n| " + alef + " | b |\n|---|---|\n| 1 | c |\n\n`x`\n", html) ||
        !Has(html, "<html>") || !Has(html, "<p dir=\"rtl\">" + alef + " one</p>") ||
        !Has(html, "<ul dir=\"rtl\">\n<li>" + shin + "\n<ul>\n<li>" + alef + "</li>\n</ul>\n</li>\n<li><bdi dir=\"ltr\">item</bdi></li>") ||
        !Has(html, "<blockquote dir=\"rtl\">\n<p>" + shin + "</p>\n<p dir=\"ltr\">a</p>") ||
        !Has(html, "<table dir=\"rtl\">\n<thead><tr><th>" + alef + "</th><th dir=\"ltr\">b</th></tr></thead>\n<tbody>\n<tr><td>1</td><td dir=\"ltr\">c</td>") ||
        !Has(html, "<p><code>x</code></p>") || !Has(html, "svg { direction: ltr;")) {
        return Fail("blocks from the right in a page from the left");
    }
    // Code runs from the left wherever it is.
    if (!Page(alef + " `a-b`\n\n```\nx\n```\n\nText `c`\n\n# `d` $e$ " + alef + "\n", html) || !Has(html, "<p>" + alef + " <code class=\"k\" dir=\"ltr\">a-b</code></p>") ||
        !Has(html, "<pre class=\"code\" dir=\"ltr\"><code>x") || !Has(html, "<p dir=\"ltr\">Text <code>c</code></p>") ||
        !Page("Text\n\n" + alef + " `a`\n\n`b`\n", html) || !Has(html, "<p dir=\"rtl\">" + alef + " <code dir=\"ltr\">a</code></p>\n<p><code>b</code></p>")) {
        return Fail("code in text from the right");
    }
    // The document's way: its first letter's, but its language's where that runs from the right.
    if (!Page("## RayoMD " + shin + "\n", html) || !Has(html, "<html>") || !Has(html, "<h2 id=\"rayomd-" + shin + "\">") ||
        !Page("---\nlang: he-IL\n---\n## RayoMD " + shin + "\n\nText.\n\n2000. a\n", html) || !Has(html, "<html dir=\"rtl\" lang=\"he-IL\">") ||
        !Has(html, "<h2 id=\"rayomd-" + shin + "\">") || !Has(html, "<p dir=\"ltr\">Text.</p>") ||
        !Has(html, "<ol dir=\"ltr\" start=\"2000\" style=\"padding-left:3.14em\">") ||
        !Page(alef + "\n\n2000. " + alef + "\n", html) || !Has(html, "<html dir=\"rtl\">") || !Has(html, "<ol start=\"2000\" style=\"padding-right:3.14em\">") ||
        !Page("---\nlang: ar\n---\nText\n", html) || !Has(html, "<html dir=\"rtl\" lang=\"ar\">") || !Has(html, "<p dir=\"ltr\">Text</p>") ||
        !Page("Text\n\n> 1\n", html) || Has(html, "direction: ltr") || Has(html, " dir=")) {
        return Fail("the way of a page");
    }
    return true;
}

bool CheckMedia() {
    const fs::path folder = TempFolder();
    const auto put = [&folder](const char* name, const std::string& bytes) {
        fs::create_directories((folder / name).parent_path());
        RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / name).string()), bytes);
    };
    const std::string png = DotPng();
    // An image so large that shown often it passes 1 GiB as text, and once in a site's folder does not.
    std::string large = png;
    large.resize(size_t(30) << 20, 'x');
    put("dot.png", png);
    put("large.png", large);
    put("drawing.svg", "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"9\" height=\"9\"><script>alert(1)</script></svg>");
    put("notes/inner.md", "## Inside\n\n![dot](../dot.png)\n");
    TinyPdf::PdfOptions options;
    options.sourcePath = (folder / "doc.md").string();
    std::string html, embedded, tooLarge = "old";
    TinyPdf::BuildResult result;
    const bool built = Page("![A dot](dot.png)\n\n![again](./dot.png)\n\n![gone](missing.png)\n\n![drawn](drawing.svg)\n\n"
        "<img src=\"dot.png\" width=\"40\" height=\"20\">\n", html, options, &result);
    std::string among, sizes;
    TinyPdf::BuildResult amongResult;
    const bool amongText = Page("See ![a &amp; b](dot.png \"t\"), then.\n\n- ![](dot.png) item\n\n| t |\n|---|\n| ![c](dot.png) cell |\n\n"
        "x [![d](dot.png)](https://e.org/) y\n\nz <a href=\"https://f.org/\">go <img src=\"dot.png\" alt=\"e\" width=\"40\"></a>\n\n"
        "**bold ![f](dot.png) on**\n\nno ![gone](missing.png), no ![way](javascript:x).\n\nand ![gone](other.png)\n\n## Dot ![icon](dot.png)\n",
        among, options, &amongResult);
    put("box.svg", "<?xml version=\"1.0\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100%\" viewBox=\"0,0 200.5 60\"><path d=\"M0 0h9\"/></svg>");
    put("own.svg", "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 9 9' width='30'><path d='M0 0h9'/></svg>");
    const bool sized = Page("![box](box.svg)\n\n![own](own.svg)\n\n<img src=\"box.svg\" alt=\"asked\" width=\"20\">\n", sizes, options);
    std::string shown;
    for (int k = 0; k < 30; k++) shown += "![large](large.png)\n\n";
    const TinyPdf::BuildResult refused = TinyPdf::BuildHtml(shown, options, tooLarge);
    TinyPdf::Book book;
    book.directory = folder.string();
    book.chapters.push_back({ shown, (folder / "a.md").string(), "", 0, false });
    std::vector<TinyPdf::OutputFile> site;
    const TinyPdf::BuildResult siteResult = TinyPdf::BuildBookSite(book, TinyPdf::PdfOptions(), site);
    options.dialect = TinyPdf::MarkdownDialect::Obsidian;
    const bool embeds = Page("# Outer\n\n![[inner]]\n\n==marked== [[inner]]\n", embedded, options);
    // A theme: its colours, its cover with the logo, and its font in the page.
    const fs::path fontPath = fs::path(RAYOMD_TEST_SOURCE_DIR) / "tests" / "fuzz" / "seeds" / "font" / "tiny.ttf";
    TinyPdf::PdfOptions themed;
    themed.theme.fontPath = fontPath.string();
    themed.theme.logoPath = (folder / "dot.png").string();
    themed.theme.headingColor = 0x0B3D91;
    themed.theme.cover = true;
    themed.embedFonts = true;
    std::string cover, black;
    const bool covered = Page("---\ntitle: Report\nauthor: Me\n---\n\n# H\n", cover, themed);
    themed.blackText = true;
    const bool greyed = Page("# H\n\n```mermaid\npie\n \"a\" : 1\n \"b\" : 2\n```\n", black, themed);
    std::string font;
    RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(fontPath.string()), size_t(1) << 20, font);
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    const std::string dot = "<img src=\"data:image/png;base64," + ReferenceBase64(png) + "\"";
    // Among text: in a sentence, a list item, a cell, a link of either kind and with a size; what cannot be shown is its
    // alternative text, as an image in a heading is.
    const std::string small = "<img class=\"t\" src=\"data:image/png;base64," + ReferenceBase64(png) + "\" alt=";
    if (!amongText || amongResult.failedImages != 2 || Occurrences(among, small) != 6 || !Has(among, "<p>See " + small + "\"a &amp; b\"/>, then.</p>") ||
        !Has(among, "<li>" + small + "\"\"/> item</li>") || !Has(among, "<td>" + small + "\"c\"/> cell</td>") ||
        !Has(among, "x <a href=\"https://e.org/\">" + small + "\"d\"/></a> y") ||
        !Has(among, "<a href=\"https://f.org/\">go </a><a href=\"https://f.org/\">" + small + "\"e\" style=\"width:40px;\"/></a>") ||
        !Has(among, "<strong>bold </strong>" + small + "\"f\"/><strong> on</strong>") || !Has(among, "no gone, no way.") ||
        !Has(among, "\">Dot icon</h2>")) {
        return Fail("images among text");
    }
    // An SVG with a viewBox alone has the size the PDF gives it, not the page's.
    if (!sized || Occurrences(sizes, "alt=\"box\" width=\"201\"/>") != 1 || Occurrences(sizes, "alt=\"own\"/>") != 1 || !Has(sizes, "alt=\"asked\" style=\"width:20px;\"/>")) {
        return Fail("the size of an SVG with a viewBox alone");
    }
    if (!built || result.failedImages != 1 || Occurrences(html, dot + " alt=\"A dot\"/>") != 1 || Occurrences(html, dot) != 3 ||
        !Has(html, "<p>gone</p>") || !Has(html, "<img src=\"data:image/svg+xml;base64,") || Has(html, "alert(1)") ||
        !Has(html, "width:40px;aspect-ratio:40/20;")) {
        return Fail("images as data: URIs");
    }
    if (refused.error != TinyPdf::BuildError::OutputTooLarge || !tooLarge.empty() || tooLarge.capacity() > (size_t(1) << 20)) {
        return Fail("a page past 1 GiB is refused before its room is taken");
    }
    if (!siteResult.Ok() || site.size() != 4 || site[3].name != "img/i0.png" || site[3].bytes != large ||
        !HtmlChecks::SiteProblems(site).empty()) {
        return Fail("a site stores an image once");
    }
    if (!embeds || !Has(embedded, "<h2 id=\"inside\">Inside</h2>") || !Has(embedded, dot) || !Has(embedded, "<mark>marked</mark>")) {
        return Fail("Obsidian's syntax and note embeds");
    }
    if (!covered || !Has(cover, "<header class=\"cover\">\n<p>" + dot) || !Has(cover, "<h1>Report</h1>\n<p>Me</p>") || !Has(cover, "#0b3d91") ||
        font.empty() || !Has(cover, "src: url(\"data:font/ttf;base64," + ReferenceBase64(font) + "\")")) {
        return Fail("a theme's cover, colours and font");
    }
    return (greyed && !Has(black, "#0b3d91")) || Fail("--black-text");
}

TinyPdf::BookChapter File(const fs::path& folder, const char* name, const char* markdown, int depth = 0) {
    return { markdown, (folder / name).string(), "", depth, false };
}

bool CheckBooks() {
    const fs::path folder = TempFolder();
    fs::create_directories(folder / "sub");
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "sub" / "dot.png").string()), DotPng());
    TinyPdf::Book book;
    book.title = "The <Book>";
    book.directory = folder.string();
    book.chapters.push_back(File(folder, "README.md", "# One\n\nSee [two](sub/two.md#second), [three](Index.md) and [it](#one)[^1]. "
        "$\\alpha$ [out](LICENSE)\n\n<a id=\"2.second\"></a>\n\nText.\n\n[^1]: Note one.\n"));
    book.chapters.push_back({ "", "", "A part", 0, true });
    book.chapters.push_back(File(folder, "sub/two.md", "# Two\n\n## Second\n\n$\\beta$ [back](../README.md)[^1]\n\n![dot](dot.png)\n\n"
        "[a](config.yaml?x=../y#../z) [b](../LICENSE) [c](./deep/../more/) [d](x/..) [e](%2e%2e/up) [f](../../out) [g](/root) [h](?q)\n"
        "[i](../javascript:alert(1)) [j](..//host/x)\n\n[^1]: Note two.\n", 1));
    book.chapters.push_back(File(folder, "Index.md", "Only text, no heading: $\\gamma$ [home](README.md#gone)\n", 1));
    book.chapters.push_back(File(folder, "sub-two.md", "# Four [x](#four)\n"));
    std::string html;
    std::vector<TinyPdf::OutputFile> site, again;
    const TinyPdf::BuildResult one = TinyPdf::BuildBookHtml(book, TinyPdf::PdfOptions(), html);
    const TinyPdf::BuildResult many = TinyPdf::BuildBookSite(book, TinyPdf::PdfOptions(), site);
    TinyPdf::BuildBookSite(book, TinyPdf::PdfOptions(), again);
    TinyPdf::Book parts;
    parts.chapters.push_back({ "", "", "Alone", 0, true });
    // A book without a title goes by its folder's name, but by its README where that is its first file.
    TinyPdf::Book untitled;
    untitled.directory = folder.string();
    untitled.chapters.push_back(File(folder, "a.md", "# First\n"));
    std::vector<TinyPdf::OutputFile> named, told;
    TinyPdf::BuildBookSite(untitled, TinyPdf::PdfOptions(), named);
    untitled.chapters[0].path = (folder / "ReadMe.md").string();
    TinyPdf::BuildBookSite(untitled, TinyPdf::PdfOptions(), told);
    const bool titles = !named.empty() && !told.empty() && Has(named[0].bytes, "<h1 class=\"title\">" + folder.filename().string() + "</h1>") &&
        Has(told[0].bytes, "<h1 class=\"title\">First</h1>");
    std::string partsPage;
    std::vector<TinyPdf::OutputFile> partsSite;
    const bool alone = TinyPdf::BuildBookHtml(parts, TinyPdf::PdfOptions(), partsPage).Ok() && HtmlChecks::Problems(partsPage).empty() &&
        TinyPdf::BuildBookSite(parts, TinyPdf::PdfOptions(), partsSite).Ok() && HtmlChecks::SiteProblems(partsSite).empty();
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    const std::string problem = HtmlChecks::Problems(html);
    if (!one.Ok() || one.pages != 1 || !problem.empty()) return Fail("a book as one page: " + problem);
    // File N's ids begin with "N.", and a file's top is its section.
    if (!Has(html, "<section class=\"file\" id=\"file.2\">\n<h1 id=\"2.two\">") || !Has(html, "<a href=\"#2.second\">two</a>") ||
        !Has(html, "<h2 id=\"2.second\">") || !Has(html, "<a href=\"#file.3\">three</a>") || !Has(html, "doc-footnote\" id=\"fn-1\">") ||
        !Has(html, "doc-footnote\" id=\"2.fn-1\">") || !Has(html, "<a href=\"LICENSE\">") || !Has(html, "<span>A part</span>") ||
        !Has(html, "<h1 class=\"title\">The &lt;Book&gt;</h1>\n<nav class=\"toc\"")) {
        return Fail("the ids of a book as one page");
    }
    const std::string siteProblem = HtmlChecks::SiteProblems(site);
    if (!many.Ok() || many.pages != 5 || !siteProblem.empty()) return Fail("a site: " + siteProblem);
    const char* const names[] = { "index.html", "README.html", "sub-two.html", "Index-1.html", "sub-two-1.html", "style.css", "img/i0.png" };
    if (site.size() != 7) return Fail("a site's files");
    for (size_t k = 0; k < 7; k++) {
        if (site[k].name != names[k]) return Fail("a site's file is named " + site[k].name + ", not " + names[k]);
        if (again.size() != 7 || again[k].bytes != site[k].bytes) return Fail("two builds of a site differ");
    }
    // Each page defines the glyphs of its own formulas (HtmlChecks finds one missing), links pages by
    // name, and leads on; the page without a heading is in the index by its name.
    if (!Has(site[1].bytes, "<a href=\"sub-two.html#second\">two</a>") || !Has(site[1].bytes, "<a href=\"Index-1.html\">three</a>") ||
        !Has(site[1].bytes, "<a href=\"#one\">it</a>") || Has(site[1].bytes, "rel=\"prev\"") || !Has(site[2].bytes, "<a href=\"README.html\">back</a>") ||
        !Has(site[2].bytes, "<a rel=\"prev\" href=\"README.html\">") || !Has(site[2].bytes, "<a rel=\"next\" href=\"Index-1.html\">Index\xC2\xA0\xE2\x86\x92</a>") ||
        !Has(site[2].bytes, "<defs>") || !Has(site[2].bytes, "<title>Two - The &lt;Book&gt;</title>") || !Has(site[2].bytes, "src=\"img/i0.png\"") ||
        !Has(site[0].bytes, "<a href=\"Index-1.html\">Index</a>") || !Has(site[3].bytes, "<a href=\"README.html\">home</a>")) {
        return Fail("a site's links");
    }
    // A relative link of a file in a subfolder is as from the book's folder, in both; what remains is
    // still a path.
    for (const char* link : { "sub/config.yaml?x=../y#../z\">a", "LICENSE\">b", "sub/more/\">c", "sub/\">d", "up\">e", "../out\">f", "/root\">g", "?q\">h",
                              "./javascript:alert(1)\">i", ".//host/x\">j" }) {
        const std::string anchor = std::string("<a href=\"") + link + "</a>";
        if (!Has(html, anchor) || !Has(site[2].bytes, anchor)) return Fail("a link from a subfolder: " + anchor);
    }
    if (!alone) return Fail("a book of parts alone");
    if (!titles) return Fail("the title of a site without one");
    // Names: letter case, characters a file system refuses, a path outside the folder, a long one.
    std::vector<TinyPdf::Internal::ParsedFile> files(7);
    for (size_t k = 0; k < files.size(); k++) files[k].bookIndex = k;
    const std::vector<std::string> paths = { "book/\xC3\x89t\xC3\xA9.md", "book/\xC3\xA9T\xC3\x89.md", "book/a:b?.md", "other/x.md",
        "book/x.markdown", "book/" + std::string(300, 'n') + ".md", "book/X-1.md" };
    const std::vector<std::string> pages = TinyPdf::Internal::SitePageNames(files, paths, "book");
    return (pages[0] == "\xC3\x89t\xC3\xA9.html" && pages[1] == "\xC3\xA9T\xC3\x89-1.html" && pages[2] == "a-b-.html" && pages[3] == "x.html" &&
               pages[4] == "x-1.html" && pages[5].size() == 205 && pages[6] == "X-1-1.html") || Fail("the names of a site's pages");
}

bool CheckHtmlExport() {
    if (!CheckBase64() || !CheckIds() || !CheckBody() || !CheckWays() || !CheckMedia() || !CheckBooks()) return false;
    std::atomic<bool> cancel{ true };
    TinyPdf::PdfOptions cancelled;
    cancelled.cancel = &cancel;
    std::string html = "old";
    std::vector<TinyPdf::OutputFile> files(1);
    TinyPdf::Book book;
    book.chapters.push_back({ "# A\n", "a.md", "", 0, false });
    if (TinyPdf::BuildHtml("# A\n", cancelled, html).error != TinyPdf::BuildError::Cancelled || !html.empty() ||
        TinyPdf::BuildBookSite(book, cancelled, files).error != TinyPdf::BuildError::Cancelled || !files.empty()) {
        return Fail("a cancelled build gives nothing");
    }
    // The text and the page may be one string.
    std::string both = "# Same\n\nText $x$.\n", apart;
    return (TinyPdf::BuildHtml(both, TinyPdf::PdfOptions(), apart).Ok() && TinyPdf::BuildHtml(both, TinyPdf::PdfOptions(), both).Ok() &&
               both == apart) || Fail("the page written over its source");
}

} // namespace html_export_tests
