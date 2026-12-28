// SPDX-License-Identifier: Apache-2.0

// Numbered figures, tables, equations, listings and sections and the references to them (crossref.cpp).
// The expected texts are pandoc-crossref 0.3.26's. Included inside the anonymous namespace of
// tests/core_tests.cpp, after parse_limits_tests.inc.

namespace crossref_tests {

// The Markdown of the references' paragraph, the first of the document, no-break spaces as "~".
std::string Shown(const std::string& references, std::string_view front = {}, int numberHeadings = 0,
    TinyPdf::ReferenceFaults* faults = nullptr) {
    const std::string markdown = std::string(front) + references +
        "\n\n# One {#sec:one}\n\n![A *cat*](a.png){#fig:a}\n\n![B](b.png){#fig:b}\n\n## Sub {#sec:sub}\n\n![C](c.png){#fig:c}\n\n"
        "| a |\n|---|\n| 1 |\n\n: Runs {#tbl:t}\n\n$$ x $$ {#eq:e}\n\n```{#lst:l .python caption=\"Code\"}\nx = \"@fig:a\"\n```\n";
    TinyPdf::PdfOptions options;
    options.numberHeadings = numberHeadings;
    options.referenceFaults = faults;
    TinyPdf::Internal::Footnotes notes;
    auto blocks = TinyPdf::Internal::ParseMarkdown(markdown, &notes);
    if (!notes.named) return "no names";
    TinyPdf::Internal::CrossReference(blocks, notes, markdown, true, options);
    std::string text = blocks.empty() ? std::string() : blocks[0].text;
    for (size_t at = 0; (at = text.find("\xC2\xA0", at)) != std::string::npos;) text.replace(at, 2, "~");
    return text;
}

bool Same(const std::string& got, std::string_view expected) {
    if (got == expected) return true;
    std::cerr << "cross-references: \"" << got << "\", not \"" << expected << "\"" << std::endl;
    return false;
}

bool CheckReferences() {
    // A brace that nothing opens.
    TinyPdf::Internal::Footnotes notes;
    TinyPdf::Internal::ParseMarkdown("a }", &notes);
    if (notes.named) return false;
    static constexpr const char* kCases[][2] = {
        { "@fig:a, @Tbl:t. [-@fig:b] @sec:sub", "[fig.~1](#fig:a), [Tbl.~1](#tbl:t). [2](#fig:b) [sec.~1.1](#sec:sub)" },
        { "[@fig:c; @fig:a; @fig:b] [@fig:a; @fig:c; @eq:e]",
            "figs.~[1](#fig:a)-[3](#fig:c) figs.~[1](#fig:a), [3](#fig:c), [eq.~1](#eq:e)" },
        { "[see @fig:a, p. 3; @lst:l]", "[see 1](#fig:a), p. 3, [lst.~1](#lst:l)" },
        // Between and beside formulas, code and prices, as the inline parser reads them.
        { "show $x$, @eq:e holds, $A$.", "show $x$, [eq.~1](#eq:e) holds, $A$." },
        { "`a` @eq:e `b` $5 @fig:a $6 $y$ [@fig:b] $z$",
            "`a` [eq.~1](#eq:e) `b` $5 [fig.~1](#fig:a) $6 $y$ [fig.~2](#fig:b) $z$" },
        { "``a` @fig:a`` $a @fig:a b$ \\( @fig:a \\) $$ @fig:a $$", "``a` @fig:a`` $a @fig:a b$ \\( @fig:a \\) $$ @fig:a $$" },
        { "\\`a @fig:a and ``b @fig:a` [@fig:b] `c", "\\`a [fig.~1](#fig:a) and ``b @fig:a` [fig.~2](#fig:b) `c" },
        // What is no reference: inside a word, an address, a tag. In a link's text there is no other link.
        { "me@fig:a [x](u#@fig:a) <b title=\"@fig:a\">@fig:b</b> https://x.org/@fig:a",
            "me@fig:a [x](u#@fig:a) <b title=\"@fig:a\">[fig.~2](#fig:b)</b> https://x.org/@fig:a" },
        { "[see @fig:a and [@fig:b]](u) <a href=\"u\">@fig:a</a>", "[see fig.~1 and fig.~2](u) <a href=\"u\">fig.~1</a>" },
        { "\\@fig:a \\\\@fig:b `\\@fig:a`", "@fig:a \\\\[fig.~2](#fig:b) `\\@fig:a`" },
        // A name ends at punctuation, of any script, and at a tag.
        { "\xE2\x80\x9C@fig:a\xE2\x80\x9D @fig:b\xE3\x80\x82 @fig:a<br>@fig:b&amp; _@fig:a_",
            "\xE2\x80\x9C[fig.~1](#fig:a)\xE2\x80\x9D [fig.~2](#fig:b)\xE3\x80\x82 [fig.~1](#fig:a)<br>[fig.~2](#fig:b)&amp; _[fig.~1](#fig:a)_" },
        { "Look![@fig:a] wow!@fig:b \\!@fig:a", "Look\\![fig.~1](#fig:a) wow\\![fig.~2](#fig:b) \\![fig.~1](#fig:a)" },
        { "*@fig:a* **[@fig:b]** @fig: x", "*[fig.~1](#fig:a)* **[fig.~2](#fig:b)** @fig: x" },
        // A '[' that is open before a link would be the link's: it is written as text.
        { "[[@fig:a]] ![M @fig:a [and] [x](u) [\\@fig:b @fig:b", "&#91;[fig.~1](#fig:a)] !&#91;M [fig.~1](#fig:a) [and] [x](u) &#91;@fig:b [fig.~2](#fig:b)" },
        { "[a [b @fig:a; c] @fig:b [x] [c @fig:nope `[` @fig:a [d", "&#91;a &#91;b [fig.~1](#fig:a); c] [fig.~2](#fig:b) [x] &#91;c @fig:nope `[` [fig.~1](#fig:a) [d" },
    };
    for (const auto& [typed, shown] : kCases) {
        if (!Same(Shown(typed), shown)) return false;
    }
    if (!Same(Shown("@fig:a @fig:b", "---\nchapters: true\nfigPrefix: [Abb., Abb.]\n---\n\n"),
            "[Abb.~1.1](#fig:a) [Abb.~1.2](#fig:b)")) return false;
    // The name that is missing, once, and not the group's others.
    TinyPdf::ReferenceFaults faults;
    if (!Same(Shown("[@eq:e; @fig:nope] @fig:nope `@fig:code`", {}, 0, &faults), "[@eq:e; @fig:nope] @fig:nope `@fig:code`") ||
        faults.unknown != std::vector<std::string>{ "fig:nope" } || !faults.repeated.empty()) return false;
    // A name given twice stands for the first; the second's anchor is another, as an id is one place.
    faults = {};
    const std::string twice = "![A](a.png){#fig:a}\n\n![B](b.png){.wide #fig:a width=50%}\n\n@fig:a\n";
    TinyPdf::PdfOptions options;
    options.referenceFaults = &faults;
    auto blocks = TinyPdf::Internal::ParseMarkdown(twice, &notes);
    TinyPdf::Internal::CrossReference(blocks, notes, twice, true, options);
    if (blocks.size() != 7 || blocks[0].text != "fig:a" || blocks[3].text == "fig:a" || !blocks[4].image->widthPercent ||
        !Same(blocks[6].text, "[fig.\xC2\xA0" "1](#fig:a)") || faults.repeated != std::vector<std::string>{ "fig:a" }) return false;
    // --number-headings leaves the title without a number: a reference shows what its heading does.
    return Same(Shown("@sec:sub", {}, 3), "[sec.~1](#sec:sub)");
}

// Images that are figures and that are not, and what their captions hold.
bool CheckFigures() {
    const std::string text = "![A [q](u) `]` $x_1$ @fig:b[^n]](a.png \"t\"){.wide #fig:a width=2in}\n\n[![B](<b 1.png>)](u){#fig:b}\n\n"
        "![C](c.png) ![D](d.png){#fig:d}\n\n![E](e.png){#fig:e} text\n";
    TinyPdf::Internal::Footnotes notes;
    auto blocks = TinyPdf::Internal::ParseMarkdown(text, &notes);
    TinyPdf::Internal::CrossReference(blocks, notes, text, true, TinyPdf::PdfOptions());
    if (blocks.size() != 8 || !blocks[1].image || blocks[1].image->src != "a.png" || blocks[1].image->widthHint != 144.0f ||
        !blocks[4].image || blocks[4].image->src != "b 1.png" || blocks[4].image->link != "u") {
        std::cerr << "cross-references: " << blocks.size() << " blocks of figures" << std::endl;
        return false;
    }
    return Same(blocks[1].text, "A q ] x_1 fig.\xC2\xA0" "2") &&
        Same(blocks[2].text, "Figure\xC2\xA0" "1: A [q](u) `]` $x_1$ [fig.\xC2\xA0" "2](#fig:b)[^n]") &&
        Same(blocks[5].text, "Figure\xC2\xA0" "2: B");
}

// A heading that shows a name in code or escapes it has none; one without a number goes by its words.
bool CheckHeadings() {
    TinyPdf::Internal::Footnotes notes;
    for (const std::string text : { "## Syntax: `{#sec:a}`\n", "# A {\\#sec:a}\n", "# A {&#35;sec:a}\n", "A \\{#sec:a}\n===\n",
             "    ```{#lst:a}\n    x\n    ```\n", "```{caption=\"see #lst:y\"}\nx\n```\n", "[^1]\n\n[^1]: $$ x $$ {#eq:n}\n\n    ```{#lst:n caption=\"C\"}\n    x\n    ```\n" }) {
        TinyPdf::Internal::ParseMarkdown(text, &notes);
        if (notes.named) {
            std::cerr << "cross-references: a name in " << text << std::endl;
            return false;
        }
    }
    // An unnumbered heading has no number with --number-headings and does not count, as with pandoc -N; its contents go on.
    const std::string counted = "# Pre {#sec:p .unnumbered}\n\n## Sub\n\n# One {#sec:o}\n\n# Mid {#sec:m -}\n\n## B {#sec:b}\n\n@sec:p @sec:o @sec:m @sec:b\n";
    TinyPdf::PdfOptions options;
    options.numberHeadings = 3;
    auto headings = TinyPdf::Internal::ParseMarkdown(counted, &notes);
    TinyPdf::Internal::CrossReference(headings, notes, counted, true, options);
    std::string numbers;
    for (const auto& number : TinyPdf::Internal::NumberHeadings(headings, 3)) numbers += number.number + ' ';
    if (!Same(numbers, "0.1 1 1.1 ") ||
        !Same(headings.back().text, "[sec.\xC2\xA0Pre](#sec:p) [sec.\xC2\xA0" "1](#sec:o) [sec.\xC2\xA0Mid](#sec:m) [sec.\xC2\xA0" "1.1](#sec:b)")) return false;
    // A heading of nothing but a name has none.
    const std::string empty = "# <b></b> {#sec:t}\n";
    auto bare = TinyPdf::Internal::ParseMarkdown(empty, &notes);
    TinyPdf::Internal::CrossReference(bare, notes, empty, true, options);
    if (bare.size() != 1) return false;
    // Beside a name, an indented block that shows a listing's fence stays code.
    const std::string shows = "```{#lst:b}\ny\n```\n\nText\n\n    ```{#lst:a caption=\"C\"}\n    x\n    ```\n";
    auto listed = TinyPdf::Internal::ParseMarkdown(shows, &notes);
    TinyPdf::Internal::CrossReference(listed, notes, shows, true, TinyPdf::PdfOptions());
    if (listed.size() != 3) {
        std::cerr << "cross-references: a listing of an indented block" << std::endl;
        return false;
    }
    const std::string text = "# One *two*[^1] {#sec:a .unnumbered}\n\nB {#sec:b}\n---\n\n# https://x.org/@sec:b @sec:b\n\n@sec:a @sec:b\n\n[^1]: Note.\n";
    auto blocks = TinyPdf::Internal::ParseMarkdown(text, &notes);
    TinyPdf::Internal::CrossReference(blocks, notes, text, true, TinyPdf::PdfOptions());
    // Its words are no Markdown in the text of a link either.
    const std::string words = "# A\\] \\*b* {#sec:x .unnumbered}\n\n[see @sec:x](u) @sec:x\n";
    auto linked = TinyPdf::Internal::ParseMarkdown(words, &notes);
    TinyPdf::Internal::CrossReference(linked, notes, words, true, TinyPdf::PdfOptions());
    if (!Same(linked.back().text, "[see sec.\xC2\xA0" "A&#93; &#42;b&#42;](u) [sec.\xC2\xA0" "A&#93; &#42;b&#42;](#sec:x)")) return false;
    // The only name on a heading that waits for its footnote.
    TinyPdf::Internal::ParseMarkdown("# One[^1] {#sec:a}\n\n[^1]: Note.\n", &notes);
    if (!notes.named) return false;
    return Same(blocks[4].text, "https://x.org/@sec:b sec.\xC2\xA0" "0.1") &&
        Same(blocks[5].text, "[sec.\xC2\xA0One two](#sec:a) [sec.\xC2\xA0" "0.1](#sec:b)");
}

// Formulas with names among others, and what only looks like one.
bool CheckFormulas() {
    // A name behind the last of several lines, which are TeX and no list, quote or table.
    const std::string lines = "$$\nf(x) = a\n+ b % %\n- c\n> d \\\\\n$$ {.x #eq:l}\n\n1. Force: $$ F $$ {#eq:f}\n2. ![R](r.png){#fig:r}\n\n$$ z \\tag{A*} $$ {#eq:o}\n\n@eq:l @eq:f @fig:r @eq:o\n";
    {
        TinyPdf::Internal::Footnotes none;
        auto blocks = TinyPdf::Internal::ParseMarkdown(lines, &none);
        TinyPdf::Internal::CrossReference(blocks, none, lines, true, TinyPdf::PdfOptions());
        std::string shown;
        for (const auto& block : blocks) {
            shown += block.text + '|';
            for (const auto& child : block.children) shown += child.text + ';';
        }
        if (!Same(shown, "eq:l|f(x) = a\n+ b % %\n- c\n> d \\\\\n\\tag{1}|Force:|eq:f;F \\tag{2};|fig:r;R;Figure\xC2\xA0" "1: R;eq:o|z \\tag{A*}|"
                "[eq.\xC2\xA0" "1](#eq:l) [eq.\xC2\xA0" "2](#eq:f) [fig.\xC2\xA0" "1](#fig:r) [eq.\xC2\xA0" "A&#42;](#eq:o)|")) return false;
    }
    // A formula's own \\tag is what it shows, and in a footnote, where names do not count, a name is no part of the formula.
    const std::string own = "$$ a \\tag{\\text{A}} $$ {#eq:a}\n\n$$ b \\tag{$x$} $$ {#eq:b}\n\n$$ c \\tag*{B} $$ {#eq:c}\n\n@eq:a @eq:b @eq:c [^n]\n\n"
        "[^n]: Note\n\n    $$\n    p\n    $$ {#eq:n}\n\n    $$\n    q\n    $$ {a#eq:x}\n";
    {
        TinyPdf::Internal::Footnotes note;
        auto blocks = TinyPdf::Internal::ParseMarkdown(own, &note);
        TinyPdf::Internal::CrossReference(blocks, note, own, true, TinyPdf::PdfOptions());
        if (!Same(blocks.back().text, "[eq.\xC2\xA0" "A](#eq:a) [eq.\xC2\xA0x](#eq:b) [eq.\xC2\xA0" "B](#eq:c) [^n]")) return false;
        std::string formula, plain;
        if (note.notes.empty()) return false;
        for (const auto& child : note.notes[0].children) {
            if (child.type == TinyPdf::Internal::BlockType::MathBlock) formula = child.text;
        }
        TinyPdf::Internal::AppendPlainMath(plain, formula);
        if (!Same(plain, "p") || !Same(formula, "p")) return false;
    }
    const std::string text = "Let `$$` be, $$ a $$ and $$ b $$ {#eq:b} with $$c$$ {.x #eq:c}.\n\n`$$ d $$ {#eq:d}` $$ e $$ {#eq:e}\n";
    TinyPdf::Internal::Footnotes notes;
    auto blocks = TinyPdf::Internal::ParseMarkdown(text, &notes);
    TinyPdf::Internal::CrossReference(blocks, notes, text, true, TinyPdf::PdfOptions());
    std::string shown;
    for (const auto& block : blocks) shown += block.text + '|';
    if (!Same(shown, "Let `$$` be, $$ a $$ and|eq:b|b \\tag{1}|with|eq:c|c \\tag{2}|.|`$$ d $$ {#eq:d}`|eq:e|e \\tag{3}|")) return false;
    // More behind the label of a formula over several lines: text, as before the formula.
    const std::string more = "$$\nx + y\n$$ {#eq:a} and {b}\n";
    blocks = TinyPdf::Internal::ParseMarkdown(more, &notes);
    TinyPdf::Internal::CrossReference(blocks, notes, more, true, TinyPdf::PdfOptions());
    return blocks.size() == 3 && Same(blocks[1].text, "x + y \\tag{1}") && Same(blocks[2].text, "and {b}");
}

// Wherever the page ends, a caption is on the page of its table or listing, in a quote and a list too, and so is the
// heading before it.
bool CheckPages() {
    for (const char* kept : { "## Headword\n\n: Capword {#tbl:t}\n\n| Cellword |\n|---|\n| 1 |\n",
             "> Listing: Capword {#lst:l}\n>\n> ```\n> Cellword\n> ```\n", "- Item\n\n  : Capword {#tbl:t}\n\n  | Cellword |\n  |---|\n  | 1 |\n" }) {
        for (int lines = 30; lines < 60; lines++) {
            std::string text, pdf;
            for (int line = 0; line < lines; line++) text += "line<br>";
            if (!Build(text + "\n\n" + kept, pdf)) return false;
            const size_t caption = pdf.find("Capword"), cell = pdf.find("Cellword"), heading = pdf.find("Headword");
            const auto stream = [&](size_t at) { return pdf.rfind("\nstream", at); };
            if (caption == std::string::npos || cell == std::string::npos || stream(caption) != stream(cell) ||
                (kept[0] == '#' && stream(heading) != stream(caption))) {
                std::cerr << "cross-references: a caption without its block after " << lines << " lines: " << kept << std::endl;
                return false;
            }
        }
    }
    return true;
}

// Tagged, a table or listing and its caption are one Sect, and an equation's number is said once.
bool CheckTagged() {
    const std::string text = "- item\n\n: Cells {#tbl:t}\n\n| a |\n|---|\n| 1 |\n\n$$ x $$ {#eq:e}\n\n> Listing: Code {#lst:l}\n>\n> ```\n> y\n> ```\n\n@tbl:t\n";
    for (const bool part2 : { false, true }) {
        TinyPdf::PdfOptions options;
        options.pdfua = true;
        options.pdfua2 = part2;
        std::string pdf;
        const TinyPdf::BuildResult result = TinyPdf::BuildPdf(text, options, pdf);
        if (result.error == TinyPdf::BuildError::PdfaFontUnavailable) return true;
        const std::vector<std::string> objects = TaggedChecks::Objects(pdf);
        size_t captions = 0, tags = 0;
        for (const std::string& object : objects) {
            tags += object.find("/Alt (x, tagged 1)") != std::string::npos;
            if (object.rfind("<< /S /Caption ", 0) != 0) continue;
            const std::string& group = objects[static_cast<size_t>(TaggedChecks::References(object, " /P ")[0])];
            const std::vector<int> held = TaggedChecks::References(group, " /K ");
            captions += group.rfind("<< /S /Sect ", 0) == 0 && held.size() == 2 && &objects[static_cast<size_t>(held[0])] == &object;
        }
        if (!result.Ok() || captions != 2 || tags != 1) {
            std::cerr << "cross-references: tagged, " << captions << " captions in place, " << tags << " numbers" << std::endl;
            return false;
        }
    }
    return true;
}

// An item's marker is on the page of the formula that begins it.
bool CheckMarkers() {
    for (int lines = 30; lines < 60; lines++) {
        std::string text, pdf;
        for (int line = 0; line < lines; line++) text += "line<br>";
        if (!Build(text + "\n\n7. $$ \\frac{\\frac{a}{b}}{\\frac{c}{d}} $$ {#eq:x}\n", pdf)) return false;
        const size_t marker = pdf.find("(7.)"), end = pdf.find("endstream", marker);
        if (marker == std::string::npos || pdf.substr(marker, end - marker).find("/M") == std::string::npos) {
            std::cerr << "cross-references: a marker without its formula after " << lines << " lines" << std::endl;
            return false;
        }
    }
    return true;
}

// Text that opens much and closes nothing takes time in proportion to its length.
bool CheckLimits() {
    const std::string names = "![A](a.png){#fig:a}\n\n";
    for (const char* unit : { "[", "[@fig:a;", "{#eq:", "{\"", "`", "$", "\\@fig:a", "[@fig:a [", "$$x$$ {#eq:a} ", "<b @fig:a" }) {
        std::string text = names;
        while (text.size() < 400000) text += unit;
        if (!parse_limits_tests::Bounded(unit, 5.0, 256, [&] {
                TinyPdf::Internal::Footnotes notes;
                auto blocks = TinyPdf::Internal::ParseMarkdown(text, &notes);
                TinyPdf::Internal::CrossReference(blocks, notes, text, true, TinyPdf::PdfOptions());
                return true;
            })) return false;
    }
    return true;
}

// A book's files are one document, and a link names the file from the one it stands in.
bool CheckBook() {
    TinyPdf::Book book;
    const auto add = [&](const char* path, const char* markdown) {
        TinyPdf::BookChapter chapter;
        chapter.path = path;
        chapter.markdown = markdown;
        book.chapters.push_back(std::move(chapter));
    };
    add("b/one.md", "# One\n\nAs @fig:far shows.\n\n![Near](a.png){#fig:near}\n");
    add("b/x/two (2).md", "# Two\n\n![Far](a.png){#fig:far}\n\nLike @fig:near.\n");
    TinyPdf::Internal::BookFiles files;
    const std::vector<std::string> titles(2);
    TinyPdf::Internal::ParseBookFiles(book.chapters, nullptr, titles, TinyPdf::PdfOptions(), files);
    return Same(files.blocks[0][1].text, "As [fig.\xC2\xA0" "2](x/two%20%282%29.md#fig:far) shows.") &&
        Same(files.blocks[1].back().text, "Like [fig.\xC2\xA0" "1](../one.md#fig:near).");
}

// A session's builds of a document with names, and after it of one without, are BuildPdf's.
bool CheckSession() {
    const std::string plain = "# Title\n\nText.\n\n![B](b.png)\n", named = "@fig:b\n\n" + plain + "\n![B](b.png){#fig:b}\n";
    const std::string code = "# One `{#sec:one}`\n\n" + plain, escaped = "# One {\\#sec:one}\n\n" + plain;
    TinyPdf::BuildSession session;
    for (const std::string& markdown : { plain, named, named + "x\n", plain, "# S {#sec:s}\n\n" + plain, code, escaped, plain + "y\n" }) {
        std::string pdf, expected;
        if (!session.Build(markdown, TinyPdf::PdfOptions(), pdf) || !TinyPdf::BuildPdf(markdown, TinyPdf::PdfOptions(), expected) ||
            pdf != expected) {
            std::cerr << "cross-references: a session's PDF is another" << std::endl;
            return false;
        }
    }
    return true;
}

// The texts of a document's blocks and notes with its references written, code of a known language behind "python:".
std::string Listed(const std::string& text) {
    TinyPdf::Internal::Footnotes notes;
    auto blocks = TinyPdf::Internal::ParseMarkdown(text, &notes);
    TinyPdf::Internal::CrossReference(blocks, notes, text, true, TinyPdf::PdfOptions());
    std::string shown;
    const auto show = [&](const auto& list, const auto& self) -> void {
        for (const auto& block : list) {
            shown += (block.codeLanguage != 0 ? "python:" : "") + block.text + '|';
            self(block.children, self);
        }
    };
    show(blocks, show);
    show(notes.notes, show);
    for (size_t at = 0; (at = shown.find("\xC2\xA0", at)) != std::string::npos;) shown.replace(at, 2, "~");
    return shown;
}

bool CheckListings() {
    // A name in an info string counts wherever the block stands, but for a footnote, and the language is known in all.
    if (!Same(Listed("[^n]: Note\n\n    ```{#lst:e .python caption=\"Five\"}\n    v\n    ```\n\n"
            "```{#lst:a .python caption=\"One {b} *c*\"}\nx\n```\n\nText.\n\n: Two {#lst:b}\n\n```\ny\n```\n\n- ```python {#lst:c caption=Three}\n  z\n  ```\n\n"
            "> ```{#lst:d caption=\"Four\"}\n> w\n> ```\n\n[@lst:a; @lst:b; @lst:c; @lst:d] [^n]\n"),
        "lst:a|Listing~1: One {b} *c*|python:x\n|Text.|lst:b|Listing~2: Two|y\n||lst:c|Listing~3: Three|python:z\n||lst:d|Listing~4: Four|w\n|"
        "lsts.~[1](#lst:a)-[4](#lst:d) [^n]|[1.](#^r1) Note|python:v\n|")) return false;
    // A caption paragraph beside such a block gives the words, a block takes one, and one without words has no number.
    return Same(Listed("```{#lst:a caption=A}\na\n```\n\n: Behind {#lst:x}\n\nListing: Before\n\n```{#lst:b caption=B}\nb\n```\n\n: More {#lst:y}\n\n"
            "```{#lst:c}\nc\n```\n\nText.\n\n```{#lst:d}\nd\n```\n\n:+1: text\n\n@lst:a @lst:b @lst:c @lst:d\n"),
        "lst:a|Listing~1: Behind {#lst:x}|a\n|lst:b|Listing~2: Before|b\n|lst:c|Listing~3: More {#lst:y}|c\n|Text.|d\n|:+1: text|"
        "[lst.~1](#lst:a) [lst.~2](#lst:b) [lst.~3](#lst:c) @lst:d|");
}

bool Check() { return CheckReferences() && CheckFigures() && CheckHeadings() && CheckFormulas() && CheckListings() && CheckBook() && CheckSession() && CheckPages() && CheckMarkers() && CheckTagged() &&
        CheckLimits(); }

} // namespace crossref_tests
