// SPDX-License-Identifier: Apache-2.0

// Needs what docx_tests.inc needs, docx_tests and epub_tests themselves (NameOnlyFont, DotPng,
// TempFolder, SetEnvironment, OnlyGreys, Occurrences), tests/odt_checks.h and src/core/odt.h.
// ODT output: the package, the text and its automatic styles, lists around
// tables, notes, formulas with their annotation and box, pictures, themes, books and limits (core
// check 149). Included inside the anonymous namespace of tests/core_tests.cpp.

namespace odt_tests {

namespace fs = std::filesystem;
using TinyPdf::Internal::PackageEntry;

bool Fail(const std::string& what) {
    std::cerr << "ODT: " << what << std::endl;
    return false;
}

const std::string& File(const std::vector<PackageEntry>& entries, std::string_view name) {
    static const std::string none;
    const std::string* file = OdtChecks::Part(entries, name);
    return file != nullptr ? *file : none;
}

bool Has(const std::string& text, std::string_view needle) {
    return text.find(needle) != std::string::npos;
}

// A build that must succeed and give an ODT as odt_checks.h holds it.
bool Built(const std::string& markdown, std::vector<PackageEntry>& entries, const char* what,
           const TinyPdf::PdfOptions& options = TinyPdf::PdfOptions()) {
    const TinyPdf::BuildResult result = TinyPdf::Internal::BuildOdtEntries(markdown, options, entries);
    if (!result.Ok()) return Fail(std::string(what) + ": build failed, error " + std::to_string(static_cast<int>(result.error)));
    const std::string problems = OdtChecks::Problems(entries);
    return problems.empty() || Fail(std::string(what) + ": " + problems);
}

// The definition of the automatic style `name` of content.xml.
std::string Automatic(const std::string& content, const std::string& name) {
    const size_t start = content.find("<style:style style:name=\"" + name + "\"");
    return start == std::string::npos ? std::string() : content.substr(start, content.find("</style:style>", start) - start);
}
// The style of the paragraph whose text begins with `text`.
std::string StyleOf(const std::string& content, const std::string& text) {
    const size_t at = content.find('>' + text);
    if (at == std::string::npos) return std::string();
    const size_t name = content.find("text:style-name=\"", std::max(content.rfind("<text:p ", at) + 1, content.rfind("<text:h ", at) + 1)) + 17;
    return content.substr(name, content.find('"', name) - name);
}

std::string Named(const std::string& styles, const std::string& name) {
    const size_t start = styles.find("<style:style style:name=\"" + name + "\"");
    return start == std::string::npos ? std::string() : styles.substr(start, styles.find("</style:style>", start) - start);
}

bool CheckPackage() {
    std::vector<PackageEntry> entries;
    if (!Built("# A\n\n[x](#a)\n", entries, "a plain document")) return false;
    const char* const files[] = { "mimetype", "content.xml", "styles.xml", "meta.xml", "settings.xml", "META-INF/manifest.xml" };
    if (entries.size() != sizeof(files) / sizeof(files[0])) return Fail("the files of a plain document");
    for (size_t k = 0; k < entries.size(); k++)
        if (entries[k].name != files[k]) return Fail("file order: " + entries[k].name);
    const std::string& content = File(entries, "content.xml");
    if (!Has(content, "office:version=\"1.3\"") ||
        !Has(content, "\" text:outline-level=\"1\"><text:bookmark text:name=\"_f0\"/><text:bookmark text:name=\"_h0\"/>A</text:h>") ||
        // No space over the document's first line.
        !Has(Automatic(content, StyleOf(content, "<text:bookmark text:name=\"_f0\"/>")),
             "style:parent-style-name=\"Heading_20_1\"><style:paragraph-properties fo:margin-top=\"0pt\" fo:margin-bottom=\"8pt\"/>") ||
        !Has(content, "<text:a xlink:type=\"simple\" xlink:href=\"#_h0\" text:style-name=\"Internet_20_link\""))
        return Fail("a #slug link goes to the heading's bookmark");
    // The ZIP begins with mimetype, stored and without an extra field, by which file(1) and readers
    // know an ODT.
    std::string zip;
    if (!TinyPdf::BuildOdt("# A\n", TinyPdf::PdfOptions(), zip).Ok() ||
        zip.compare(26, 51, std::string("\x08\0\0\0mimetype", 12) + "application/vnd.oasis.opendocument.text") != 0)
        return Fail("mimetype at the start of the ZIP");

    // Metadata; the front matter's date, SOURCE_DATE_EPOCH, 2000.
    const char* const epochSet = std::getenv("SOURCE_DATE_EPOCH");
    const std::string epochSaved = epochSet != nullptr ? epochSet : "";
    epub_tests::SetEnvironment("SOURCE_DATE_EPOCH", "");
    const bool dated = Built("---\ntitle: T & U\nauthor: A; B\nsubject: S\nkeywords: [k1, k2]\nlang: pl-PL\ndate: 2024-02-29\n---\n# H\n",
                             entries, "metadata");
    const std::string meta = File(entries, "meta.xml"), styles = File(entries, "styles.xml");
    const bool undated = Built("Text\n", entries, "undated");
    const std::string plain = File(entries, "meta.xml");
    epub_tests::SetEnvironment("SOURCE_DATE_EPOCH", epochSaved);
    if (!dated || !undated) return false;
    for (const char* value : { "<meta:generator>RayoMD/0.0.0</meta:generator>", "<dc:title>T &amp; U</dc:title>", "<dc:subject>S</dc:subject>",
                               "<dc:creator>A; B</dc:creator>", "<meta:keyword>k1</meta:keyword><meta:keyword>k2</meta:keyword>",
                               "<dc:language>pl-PL</dc:language>", "<meta:creation-date>2024-02-29T00:00:00Z</meta:creation-date>" }) {
        if (!Has(meta, value)) return Fail(std::string("metadata: ") + value);
    }
    if (!Has(styles, " fo:language=\"pl\" fo:country=\"PL\"") || !Has(plain, ">2000-01-01T00:00:00Z<") || Has(plain, "<dc:creator>"))
        return Fail("the language, the date without a front matter, no empty properties");
    // A script and a tag ODF's language and country cannot say.
    if (!Built("---\nlang: zh-Hant-TW\n---\nx\n", entries, "an Asian language") ||
        !Has(File(entries, "styles.xml"), " style:language-asian=\"zh\" style:country-asian=\"TW\" style:script-asian=\"Hant\"") ||
        !Built("---\nlang: de-1996\n---\nx\n", entries, "a language with a variant") ||
        !Has(File(entries, "styles.xml"), " style:rfc-language-tag=\"de-1996\""))
        return Fail("language tags");
    // In any letter case, a region of two letters or three digits, no other subtag for one.
    const std::pair<const char*, const char*> tags[] = {
        { "ZH-hant-tw", " style:language-asian=\"zh\" style:country-asian=\"TW\" style:script-asian=\"Hant\"" },
        { "JA", " style:language-asian=\"ja\" style:country-asian=\"none\"" },
        { "es-419", " fo:language=\"es\" fo:country=\"419\"" },
        { "zh-yue", " style:rfc-language-tag-asian=\"zh-yue\"" },
        { "x-ab", " style:rfc-language-tag=\"x-ab\"" } };
    for (const auto& [tag, attributes] : tags) {
        if (!Built(std::string("---\nlang: ") + tag + "\n---\nx\n", entries, tag) || !Has(File(entries, "styles.xml"), attributes))
            return Fail(std::string("the language tag ") + tag);
    }

    // Cancelled and past 128 MiB: an error and no bytes.
    std::atomic<bool> cancel{ true };
    TinyPdf::PdfOptions cancelled;
    cancelled.cancel = &cancel;
    std::string bytes = "old";
    if (TinyPdf::BuildOdt("# A\n", cancelled, bytes).error != TinyPdf::BuildError::Cancelled || !bytes.empty()) return Fail("a cancelled build");
    bytes = "old";
    if (TinyPdf::BuildOdt(std::string((size_t(128) << 20) + 1, 'a'), TinyPdf::PdfOptions(), bytes).error !=
            TinyPdf::BuildError::SourceTooLarge || !bytes.empty())
        return Fail("128 MiB of Markdown at most");
    return Built("", entries, "an empty document") &&
        (Has(File(entries, "content.xml"), "<office:text><text:p text:style-name=\"Text_20_body\"><text:bookmark text:name=\"_f0\"/></text:p>") ||
         Fail("an empty document"));
}

bool CheckText() {
    std::vector<PackageEntry> entries;
    if (!Built("<p align=\"center\">Centred</p>\n\n**b** *i* ***bi*** ~~s~~ <u>u</u> <mark>m</mark> `c  d` H<sub>2</sub>O line<br>break "
               "[to here](#here) [away](other.md) [web](https://example.com/a?b=1&c=2) [`k`](#here).\n\n<a id=\"here\"></a>\n\n---\n\n"
               "```diff\n+ in\n- out\n```\n\n```python\n\tif x:\n        y = 1\n```\n",
               entries, "text"))
        return false;
    const std::string& text = File(entries, "content.xml");
    for (const char* markup :
         { "<text:span text:style-name=\"Strong_20_Emphasis\">b</text:span> <text:span text:style-name=\"Emphasis\">i</text:span> "
           "<text:span text:style-name=\"Strong_20_Emphasis\"><text:span text:style-name=\"Emphasis\">bi</text:span></text:span>",
           "<text:span text:style-name=\"Strikethrough\">s</text:span>", "<text:span text:style-name=\"Underline\">u</text:span>",
           "<text:span text:style-name=\"Highlight\">m</text:span>", "<text:span text:style-name=\"Subscript\">2</text:span>",
           // A second blank in a row is an element: XML's readers drop it.
           "<text:span text:style-name=\"Source_20_Text\">c <text:s/>d</text:span>", "line<text:line-break/>break ",
           "xlink:href=\"#_a0\"", "xlink:href=\"../other.md\" text:style-name=\"Internet_20_link\" text:visited-style-name=\"Visited_20_Internet_20_Link\">away</text:a> <text:a ", "xlink:href=\"https://example.com/a?b=1&amp;c=2\"",
           "<text:span text:style-name=\"Source_20_Link\">k</text:span>", "<text:p text:style-name=\"Horizontal_20_Line\">",
           "<text:tab/><text:span text:style-name=\"Code4\">if</text:span>", "<text:s text:c=\"8\"/>y" }) {
        if (!Has(text, markup)) return Fail(std::string("text markup: ") + markup);
    }
    if (!Has(Automatic(text, StyleOf(text, "Centred")), "fo:text-align=\"center\"") ||
        !Has(Automatic(text, StyleOf(text, "+ in")), "fo:background-color=\"#dafbe1\"") ||
        !Has(Automatic(text, StyleOf(text, "- out")), "fo:background-color=\"#ffebe9\"") ||
        !Has(Automatic(text, StyleOf(text, "- out")), "fo:margin-bottom=\"8pt\""))
        return Fail("alignment, a diff's tints, the space after code");
    // The code's fills: none shared between two blocks in a row.
    if (!Has(text, "</text:p><text:p text:style-name=\"Gap\"></text:p><text:p text:style-name=\"" + StyleOf(text, "<text:tab/>") + "\"><text:tab/>"))
        return Fail("two code blocks in a row stay two");

    // Quotes of paragraphs, alerts in their colours, a quote of other blocks as a box.
    if (!Built("> quoted\n\n> [!WARNING]\n> Careful\n\n> [!TIP]\n> - one\n", entries, "quotes")) return false;
    const std::string& quotes = File(entries, "content.xml");
    const std::string named = File(entries, "styles.xml"), warning = Named(named, "Alert_20_Warning");
    if (StyleOf(quotes, "quoted") != "Quotations" || StyleOf(quotes, "Careful") != "Alert_20_Warning" ||
        !Has(warning, "style:parent-style-name=\"Quotations\"") || !Has(warning, "fo:border-left=\"2.25pt solid #996600\"") ||
        !Has(warning, "fo:padding-left=\"8pt\"") || !Has(Named(named, "Alert_20_Warning_20_Title"), "fo:color=\"#946300\"/>") ||
        !Has(Automatic(quotes, StyleOf(quotes, "<text:span text:style-name=\"Alert_20_Warning_20_Title\">Warning")),
             "fo:keep-with-next=\"always\" fo:margin-bottom=\"0pt\"") ||
        !Has(quotes, "fo:border-left=\"2.25pt solid #1a8038\"/></style:style>") ||
        !Has(quotes, "<text:p text:style-name=\"Quotation_20_Text\">one</text:p></text:list-item></text:list></table:table-cell>"))
        return Fail("quotes and alerts");

    // Page breaks before what follows them, a table too.
    if (!Built("One\n\n\\pagebreak\n\nTwo\n\n\\pagebreak\n\n| a |b|\n|---|---|\n| c |d|\n\n\\newpage\n", entries, "page breaks")) return false;
    const std::string& breaks = File(entries, "content.xml");
    const size_t table = breaks.find("table:style-name=\"Table");
    const size_t name = table + 18;
    if (epub_tests::Occurrences(breaks, "fo:break-before=\"page\"") != 2 ||
        !Has(Automatic(breaks, StyleOf(breaks, "Two")), "fo:break-before=\"page\"") || table == std::string::npos ||
        !Has(Automatic(breaks, breaks.substr(name, breaks.find('"', name) - name)), "fo:break-before=\"page\"") ||
        !Has(breaks, "<table:table-header-rows>"))
        return Fail("page breaks");
    return Built("Bad \xC3 byte \x01\x02\x03\x07 here \xEF\xBF\xBE.\n", entries, "bytes") &&
        (Has(File(entries, "content.xml"), "Bad \xEF\xBF\xBD byte") || Fail("bytes XML cannot hold"));
}

// A list goes on after what no list may hold: the numbers an ODF reader counts are the Markdown's.
bool CheckLists() {
    std::vector<PackageEntry> entries;
    const std::string table = "| a | b |\n|---|---|\n| c | d |\n";
    const auto indent = [](std::string text, const std::string& by) {
        std::string out;
        for (size_t at = 0; at < text.size();) {
            const size_t end = text.find('\n', at) + 1;
            out += by + text.substr(at, end - at);
            at = end;
        }
        return out;
    };
    const std::string markdown = "1. one\n2. two\n\n" + indent(table, "   ") + "\n   after\n3. three\n   1. sub one\n   2. sub two\n\n" +
        indent(table, "      ") + "\n   3. sub three\n\n   text\n\n   1. again\n4. four\n\n   > - boxed\n5. five\n\ntext\n\n1. new\n5. five\n\n"
        "text\n\n0. zero\n";
    if (!Built(markdown, entries, "lists around tables")) return false;
    const std::string& lists = File(entries, "content.xml");
    const std::vector<std::string> expected = { "1", "2", "3", "  1", "  2", "  3", "  1", "4", "5", "1", "5", "0" };
    if (OdtChecks::ListLabels(lists) != expected) {
        std::string labels;
        for (const std::string& label : OdtChecks::ListLabels(lists)) labels += label + ",";
        return Fail("a list's numbers after a table in it: " + labels);
    }
    // The table stands at the item's text, 36 points in; what follows it in the item has no label.
    if (!Has(lists, "fo:margin-left=\"36pt\"") || !Has(lists, "fo:margin-left=\"54pt\"") ||
        !Has(lists, "text:continue-list=\"list1\" xml:id=\"list2\"><text:list-header><text:p text:style-name=\"Text_20_body\">after</text:p>"
                    "</text:list-header><text:list-item>"))
        return Fail("a table in a list");
    // Tasks and a number below zero show themselves, in a list without labels; code in an item has
    // its own indent.
    if (!Built("- [ ] open\n- [x] done\n\n<ol start=\"-3\"><li>minus</li></ol>\n\n- item\n\n  ```\n  code\n  ```\n", entries, "tasks") ||
        !Has(File(entries, "content.xml"), "<text:list text:style-name=\"Tasks\" xml:id=\"list1\"><text:list-item>") ||
        !Has(File(entries, "content.xml"), "\xE2\x98\x90 open</text:p>") ||
        !Has(File(entries, "content.xml"), ">\xE2\x98\x91 done<") || !Has(File(entries, "content.xml"), "<text:list-item><text:p "
                                           "text:style-name=\"List_20_Text\">-3. minus") ||
        !Has(Automatic(File(entries, "content.xml"), StyleOf(File(entries, "content.xml"), "code")), "fo:margin-left=\"36pt\" fo:text-indent=\"0pt\""))
        return Fail("task items, a negative number, code in an item");
    // A numbered list after a table in its item starts over, whatever lists came before it there.
    if (!Built("- a\n\n  - x\n  - y\n\n" + indent(table, "  ") + "\n  1. first\n  2. second\n\n- b\n\n  1. third\n", entries, "a list after a table") ||
        OdtChecks::ListLabels(File(entries, "content.xml")) != std::vector<std::string>{ "  1", "  2", "  1" })
        return Fail("a numbered list after a bullet list and a table in one item");
    // Numbers past those LibreOffice reads are text.
    if (!Built("32767. last\n32768. past\n\n- a\n\n  40000. far\n", entries, "high numbers") ||
        !Has(File(entries, "content.xml"), "<text:list-item text:start-value=\"32767\"><text:p ") ||
        !Has(File(entries, "content.xml"), "<text:list text:style-name=\"Tasks\" xml:id=\"list2\"><text:list-item><text:p "
                                           "text:style-name=\"List_20_Text\">32768. past") ||
        !Has(File(entries, "content.xml"), ">40000. far</text:p>"))
        return Fail("list numbers past 32767");
    return true;
}

bool CheckNotes() {
    std::vector<PackageEntry> entries;
    // The note where it is first referred to, its number a link at the others; a note only a note
    // refers to in that note, numbered after the text's.
    const std::string text = "One[^a] two[^b] again[^a].\n\n[^a]: Note A with **bold**.\n\n    1. item\n[^b]: Note B[^c].\n[^c]: Note C.\n";
    if (!Built("1. first\n2. " + text, entries, "endnotes")) return false;
    const std::string& body = File(entries, "content.xml");
    if (epub_tests::Occurrences(body, "<text:note ") != 2 ||
        !Has(body, "One<text:bookmark text:name=\"_r1\"/><text:note text:id=\"note1\" text:note-class=\"endnote\"><text:note-citation>1"
                   "</text:note-citation><text:note-body><text:p text:style-name=\"Endnote\"><text:bookmark text:name=\"_n1\"/>Note A with ") ||
        !Has(body, "again<text:a xlink:type=\"simple\" xlink:href=\"#_n1\" text:style-name=\"Endnote_20_anchor\"") ||
        !Has(body, "Note B<text:a xlink:type=\"simple\" xlink:href=\"#_n3\"") ||
        !Has(body, "<text:bookmark text:name=\"_n3\"/><text:span text:style-name=\"Endnote_20_Symbol\">3.</text:span> Note C.</text:p></text:note-body>") ||
        !Has(File(entries, "styles.xml"), "text:note-class=\"endnote\" text:default-style-name=\"Endnote\""))
        return Fail("endnotes");
    // --footnotes=page; a reference in a heading, a cell and a callout's title.
    TinyPdf::PdfOptions page;
    page.footnotes = TinyPdf::FootnotePlacement::Page;
    page.dialect = TinyPdf::MarkdownDialect::Obsidian;
    if (!Built("# H[^h]\n\n| a[^c] |b|\n|---|---|\n| c |d|\n\n> [!note] T[^t] *i*\n> body\n\n[^h]: In h.\n[^c]: In c.\n[^t]: In t.\n", entries,
               "footnotes", page) ||
        epub_tests::Occurrences(File(entries, "content.xml"), "text:note-class=\"footnote\"") != 3 ||
        !Has(File(entries, "content.xml"), "</text:note></text:h>"))
        return Fail("--footnotes=page");
    // A note that a note before it refers to stands where the text does, and has the PDF's number; in a
    // book too, whose notes count on from file to file.
    if (!Built("Alpha[^a] beta[^b] gamma[^c].\n\n[^a]: See [^b] and [^x].\n[^b]: Second.\n[^c]: Third[^y].\n[^x]: Not in the text.\n[^y]: Nor this.\n",
               entries, "a note that refers to a later one"))
        return false;
    const std::string& forward = File(entries, "content.xml");
    if (!Has(forward, "beta<text:bookmark text:name=\"_r2\"/><text:note text:id=\"note2\"") ||
        !Has(forward, "See <text:a xlink:type=\"simple\" xlink:href=\"#_n2\" text:style-name=\"Endnote_20_anchor\" "
                      "text:visited-style-name=\"Endnote_20_anchor\">2</text:a> and ") ||
        !Has(forward, "<text:bookmark text:name=\"_n4\"/><text:span text:style-name=\"Endnote_20_Symbol\">4.</text:span> Not in the text.") ||
        !Has(forward, "<text:bookmark text:name=\"_n5\"/><text:span text:style-name=\"Endnote_20_Symbol\">5.</text:span> Nor this."))
        return Fail("the numbers of notes that notes refer to");
    TinyPdf::Book book;
    for (const char* name : { "/b/a.md", "/b/b.md" }) {
        book.chapters.push_back({ "One[^a] two[^b].\n\n[^a]: See [^b], [^x].\n[^b]: B.\n[^x]: X.\n", name, "", 0, false });
    }
    if (!TinyPdf::Internal::BuildBookOdtEntries(book, TinyPdf::PdfOptions(), entries).Ok()) return Fail("a book's notes");
    const std::string problems = OdtChecks::Problems(entries), numbers = File(entries, "content.xml");
    if (!problems.empty() || !Has(numbers, "anchor\">4</text:a>, ") || !Has(numbers, "Symbol\">5.</text:span> X.") ||
        !Has(numbers, "Symbol\">6.</text:span> X."))
        return Fail("the numbers of a book's notes: " + problems);
    // What LibreOffice leaves out of a note: tables, and so the boxes of quotes. A row is a paragraph,
    // its cells at tab stops, and what a quote holds has the bar. A cover's page count ends in one shown.
    TinyPdf::PdfOptions cover;
    cover.theme.cover = true;
    cover.theme.footerCenter = "{pages}";
    if (!Built("Text[^1].\n\n[^1]: Before\n\n    | h1 | h2 |\n    |---|---|\n    | **c1** | c2 |\n\n    > quoted\n    >\n    > - item\n    >\n"
               "    > | q1 | q2 |\n    > |---|---|\n    > | q3 | last |\n",
               entries, "tables and quotes in a note", cover))
        return false;
    const std::string& note = File(entries, "content.xml");
    const std::string item = Automatic(note, StyleOf(note, "item")), row = Automatic(note, StyleOf(note, "q3"));
    if (Has(note, "<table:table ") || !Has(note, "\">h1</text:span><text:tab/><text:span text:style-name=\"Strong_20_Emphasis\">h2</text:span></text:p>") ||
        !Has(note, "c1</text:span><text:tab/>c2</text:p>") || !Has(note, "q3<text:tab/>last<text:bookmark text:name=\"_end\"/></text:p>") ||
        !Has(Automatic(note, StyleOf(note, "quoted")), "fo:border-left=\"2.25pt solid ") || !Has(item, "fo:border-left=\"2.25pt solid ") ||
        !Has(item, "fo:margin-left=\"37.75pt\"") || !Has(row, "fo:margin-left=\"19.75pt\"") || !Has(row, "<style:tab-stops><style:tab-stop "))
        return Fail("a table and a quote with a list in a note");
    return true;
}

bool CheckContents() {
    std::vector<PackageEntry> entries;
    TinyPdf::PdfOptions options;
    options.tocDepth = 2;
    options.numberHeadings = 3;
    if (!Built("# A\n\n[TOC]\n\n## B\n\n### C\n\n#### Deep\n\n## D\n", entries, "contents", options)) return false;
    const std::string& toc = File(entries, "content.xml");
    if (!Has(toc, "<text:table-of-content-source text:outline-level=\"3\">") ||
        !Has(toc, "<text:p text:style-name=\"Contents_20_2\"><text:a xlink:type=\"simple\" xlink:href=\"#_h1\" text:style-name=\"Index_20_Link\" "
                  "text:visited-style-name=\"Index_20_Link\">1 B<text:tab/><text:bookmark-ref text:reference-format=\"page\" text:ref-name=\"_h1\"/>"
                  "</text:a></text:p><text:p text:style-name=\"Contents_20_3\">") ||
        Has(toc, "Deep<text:tab/>") || !Has(toc, "<text:bookmark text:name=\"_h2\"/>1.1 C</text:h>"))
        return Fail("the table of contents");
    return true;
}

// Formulas: the MathML of TeX's structure and, beside it, LibreOffice's own words for it, in which
// every operator is text and every letter its own.
bool CheckMath() {
    std::vector<PackageEntry> entries;
    struct Case {
        const char* tex;
        const char* mathml;
        const char* star;
    };
    const Case cases[] = {
        {"x^2", "<msup><mi>x</mi><mn>2</mn></msup>", "{x } ^ {2 }"},
        {"12^2 + 3.14", "<mrow><msup><mn>12</mn><mn>2</mn></msup><mo>+</mo><mn>3.14</mn></mrow>", "{12 } ^ {2 } \"+\" 3.14"},
        {"\\frac{a}{b}", "<mfrac><mi>a</mi><mi>b</mi></mfrac>", "{size *0.7 {a } over size *0.7 {b } }"},
        {"\\dfrac{a}{b}", "<mfrac><mi>a</mi><mi>b</mi></mfrac>", "{{a } over {b } }"},
        {"\\binom{n}{k}", "<mfrac linethickness=\"0\"><mi>n</mi><mi>k</mi></mfrac><mo fence=\"true\" form=\"postfix\" stretchy=\"true\">)</mo>",
         "left ( binom size *0.7 {n } size *0.7 {k } right )"},
        {"\\sqrt[3]{x}", "<mroot><mi>x</mi><mn>3</mn></mroot>", "nroot {3 } {x }"},
        {"\\hat{a}", "<mover accent=\"true\"><mi>a</mi><mo>^</mo></mover>", "hat {a }"},
        {"\\sum_{i}^{n} i", "<msubsup><mo>\xE2\x88\x91</mo><mi>i</mi><mi>n</mi></msubsup><mi>i</mi>", "{sum {} } _ {i } ^ {n } i"},
        {"\\mathbb{R} \\mathcal{L}", "<mi mathvariant=\"normal\">\xE2\x84\x9D</mi><mi mathvariant=\"normal\">\xE2\x84\x92</mi>",
         "{\"\xE2\x84\x9D\" } {\"\xE2\x84\x92\" }"},
        {"\\mathrm{over} = \\sin x", "<mi mathvariant=\"normal\">over</mi><mo>=</mo><mi mathvariant=\"normal\">sin</mi><mi>x</mi>",
         "{\"over\" } \"=\" \"sin\" x"},
        {"= b |x", "<mo>=</mo><mi>b</mi><mo stretchy=\"false\">|</mo><mi>x</mi>", "\"=\" b \"|\" x"},
        {"\\text{if } x", "<mtext>if\xC2\xA0</mtext><mi>x</mi>", "\"if \" x"},
        {"\\left( a \\middle| b \\right]", "<mo fence=\"true\" form=\"infix\" stretchy=\"true\">|</mo><mi>b</mi><mo fence=\"true\" "
         "form=\"postfix\" stretchy=\"true\">]</mo></mrow>", "left ( {a } mline {b } right ]"},
        {"\\underbrace{a+b}_{n}", "<munder><munder accentunder=\"true\"><mrow><mi>a</mi><mo>+</mo><mi>b</mi></mrow><mo stretchy=\"true\">"
         "\xE2\x8F\x9F</mo></munder><mi>n</mi></munder>", "{a \"+\" b } underbrace {n }"},
        {"a \\not\\leq b", "<mo>\xE2\x89\xB0</mo>", "a \"\xE2\x89\xB0\" b"},
        {"\\begin{pmatrix} 1 & 2 \\\\ 3 \\end{pmatrix}", "<mtable columnalign=\"center center\"><mtr><mtd><mn>1</mn></mtd><mtd><mn>2</mn></mtd>"
         "</mtr><mtr><mtd><mn>3</mn></mtd><mtd></mtd></mtr></mtable>", "left ( {matrix{{1 } # {2 } ## {3 } # {} }} right )"},
        // A backslash would take the quote after it for text.
        {"A \\setminus B", "<mi>A</mi><mo>\\</mo><mi>B</mi>", "A \"\xE2\x88\x96\" B"},
        {"\\left\\backslash a \\right.", "stretchy=\"true\">\\</mo>", "left none \"\xE2\x88\x96\" {a } right none"},
    };
    for (const Case& test : cases) {
        if (!Built(std::string("A $") + test.tex + "$ z.\n", entries, test.tex)) return false;
        std::string star;
        TinyPdf::Internal::AppendXmlText(star, test.star);
        const std::string& formula = File(entries, "Formula1/content.xml");
        if (!Has(formula, test.mathml) || !Has(formula, "<annotation encoding=\"StarMath 5.0\">" + star + "</annotation>"))
            return Fail(std::string("formula ") + test.tex + ": " + formula);
    }
    // The frame stands on the text's baseline: its top the ascent over it, at the size of the text
    // around; x² at 11.5 points is 0.895 em high, its exponent 1.04.
    if (!Built("A $x$ and $x^2$\n\n# $x$\n\n$$y$$\n", entries, "frames")) return false;
    const std::string& frames = File(entries, "content.xml");
    if (!Has(frames, "svg:height=\"12.8pt\" svg:y=\"-10.29pt\" draw:z-index=\"0\"><draw:object xlink:href=\"./Formula1\"") ||
        !Has(frames, "svg:height=\"14.43pt\" svg:y=\"-11.93pt\"") || !Has(frames, "svg:height=\"28.94pt\" svg:y=\"-23.27pt\"") ||
        !Has(Automatic(frames, "fr1"), "style:vertical-pos=\"from-top\" style:vertical-rel=\"baseline\"") ||
        !Has(File(entries, "Formula4/content.xml"), "<math xmlns=\"http://www.w3.org/1998/Math/MathML\" display=\"block\">"))
        return Fail("the frames of formulas");
    // Past the parser's limits, and too wide for half its size on the line, a formula is its TeX.
    std::string wide = "$$";
    for (int k = 0; k < 120; k++) wide += "x + ";
    wide += "y$$\n";
    std::string over = "```math\n";
    for (int k = 0; k < 1200; k++) over += "\\pmod{}";
    over += "\n```\n";
    for (const std::string& markdown : { wide, over }) {
        if (!Built(markdown, entries, "a formula past the limits") || !Has(File(entries, "content.xml"), "Formula_20_Source") ||
            !File(entries, "Formula1/content.xml").empty())
            return Fail("a formula past the limits shows its TeX");
    }
    std::ifstream file(std::string(RAYOMD_TEST_SOURCE_DIR) + "/tester.md", std::ios::binary);
    const std::string tester((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (tester.empty() || !Built(tester, entries, "tester.md") ||
        epub_tests::Occurrences(File(entries, "content.xml"), "<draw:object ") < 20 || Has(File(entries, "content.xml"), "Source_20_Text\">$"))
        return Fail("tester.md's formulas as MathML");
    return true;
}

bool CheckPictures() {
    std::vector<PackageEntry> entries;
    const fs::path folder = epub_tests::TempFolder();
    const std::string png = epub_tests::DotPng();
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "dot.png").string()), png);
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "pic.svg").string()),
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"20\"><rect width=\"40\" height=\"20\" fill=\"#0000ff\"/></svg>");
    TinyPdf::PdfOptions local;
    local.sourcePath = (folder / "doc.md").string();
    const TinyPdf::BuildResult result = TinyPdf::Internal::BuildOdtEntries("![A \"dot\"](dot.png)\n\n![](./dot.png)\n\n[![svg](pic.svg)]"
        "(https://example.com)\n\n![gone](missing.png)\n\n```mermaid\nflowchart LR\n  A --> B\n```\n", local, entries);
    // Among text too, linked, in a cell; one that is missing is its words.
    std::vector<PackageEntry> among;
    const TinyPdf::BuildResult inText = TinyPdf::Internal::BuildOdtEntries("See ![a](dot.png), x [![l](dot.png)](https://e.org) and ![gone](missing.png).\n\n"
        "| a |\n|---|\n| ![<c>](dot.png) d |\n", local, among);
    const std::string line = File(among, "content.xml");
    if (!inText.Ok() || inText.failedImages != 1 || !OdtChecks::Problems(among).empty() || epub_tests::Occurrences(line, "<draw:frame ") != 3 ||
        !Has(line, ">See <draw:frame ") || !Has(line, "x <draw:a xlink:type=\"simple\" xlink:href=\"https://e.org\"><draw:frame ") || !Has(line, "</draw:a> and gone.") ||
        !Has(line, "<svg:title>&lt;c&gt;</svg:title></draw:frame> d</text:p>")) {
        return Fail("pictures among text");
    }
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    const std::string problems = OdtChecks::Problems(entries);
    if (!result.Ok() || result.failedImages != 1 || !problems.empty()) return Fail("pictures: " + problems);
    const std::string& content = File(entries, "content.xml");
    // 40 pixels are 30 points; the SVG first and the PNG of it after it; a file is stored once.
    if (File(entries, "Pictures/1.png") != png || epub_tests::Occurrences(content, "xlink:href=\"Pictures/1.png\"") != 2 ||
        !Has(content, "svg:width=\"0.75pt\" svg:height=\"0.75pt\"") || !Has(content, "<svg:title>A \"dot\"</svg:title>") ||
        !Has(content, "<draw:a xlink:type=\"simple\" xlink:href=\"https://example.com\"><draw:frame ") ||
        !Has(content, "svg:width=\"30pt\" svg:height=\"15pt\" draw:z-index=\"0\"><draw:image xlink:href=\"Pictures/2.svg\" xlink:type=\"simple\" "
                      "xlink:show=\"embed\" xlink:actuate=\"onLoad\" draw:mime-type=\"image/svg+xml\"/><draw:image xlink:href=\"Pictures/3.png\"") ||
        !Has(content, "<text:p text:style-name=\"Text_20_body\">gone</text:p>") || !Has(content, "<svg:title>flowchart LR"))
        return Fail("pictures as frames in the line");
    return true;
}

bool CheckPages() {
    std::vector<PackageEntry> entries;
    TinyPdf::PdfOptions options;
    options.pageSize = TinyPdf::PdfPageSize::Letter();
    std::swap(options.pageSize.width, options.pageSize.height);
    options.margin = TinyPdf::PdfMargin::Wide();
    options.style = TinyPdf::PdfStyle::Tech;
    options.pageNumbers = true;
    if (!Built("Text\n", entries, "page setup", options)) return false;
    const std::string& page = File(entries, "styles.xml");
    // The footer half a margin from the edge: the text still ends a margin above it.
    if (!Has(page, "fo:page-width=\"792pt\" fo:page-height=\"612pt\" style:print-orientation=\"landscape\" fo:margin-top=\"72pt\" "
                   "fo:margin-bottom=\"36pt\"") ||
        !Has(page, "<style:footer-style><style:header-footer-properties fo:min-height=\"36pt\"") || !Has(page, "fo:font-size=\"10.5pt\"") ||
        !Has(page, "<style:footer><text:p text:style-name=\"Footer\"><text:tab/><text:page-number text:select-page=\"current\">"))
        return Fail("page size, margins, style and page numbers");
    // Options of the PDF alone change nothing; --black-text: greys.
    const std::string sample = "# T\n\nText[^1] $x$.\n\n> [!NOTE]\n> n\n\n```diff\n+ a\n```\n\n[^1]: Note.\n";
    std::vector<PackageEntry> other;
    TinyPdf::PdfOptions pdf, black;
    pdf.compress = pdf.fastImages = pdf.pdfa = pdf.pdfua = pdf.embedSource = true;
    black.blackText = true;
    black.theme.linkColor = 0x123456;
    if (!Built(sample, entries, "defaults") || !Built(sample, other, "PDF options", pdf) || entries.size() != other.size()) return false;
    for (size_t k = 0; k < entries.size(); k++)
        if (entries[k].Bytes() != other[k].Bytes()) return Fail("options of the PDF alone changed " + entries[k].name);
    if (epub_tests::OnlyGreys(File(entries, "styles.xml")) || !Built(sample, entries, "black text", black) ||
        !epub_tests::OnlyGreys(File(entries, "styles.xml")) || !epub_tests::OnlyGreys(File(entries, "content.xml")))
        return Fail("--black-text: greys");
    return true;
}

bool CheckTheme() {
    std::vector<PackageEntry> entries;
    const fs::path folder = epub_tests::TempFolder();
    const auto write = [&folder](const char* name, const std::string& bytes) {
        RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / name).string()), bytes);
        return (folder / name).string();
    };
    const std::string regular = docx_tests::NameOnlyFont(std::string_view("\0\1\0\0", 4), u"Rayo T\u00E9st");
    TinyPdf::PdfOptions theme;
    theme.theme.fontPath = write("regular.ttf", regular);
    theme.theme.logoPath = write("logo.png", epub_tests::DotPng());
    theme.theme.headerLeft = "{title} by {author}";
    theme.theme.headerRight = "{logo}";
    theme.theme.footerCenter = "{page} / {pages} {unknown}";
    theme.theme.cover = true;
    theme.embedFonts = true;
    const std::string front = "---\ntitle: The <Title>\nauthor: Ann\ndate: 2025-10-01\nsubject: Sub\n---\n# H\n\nText[^1]\n\n| a | b |\n|---|---|\n| c | d |\n\n[^1]: N.\n";
    const bool built = Built(front, entries, "a theme", theme);
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    if (!built) return false;
    const std::string& styles = File(entries, "styles.xml");
    const std::string& content = File(entries, "content.xml");
    if (!Has(styles, "svg:font-family=\"'Rayo T\xC3\xA9st'\" style:font-pitch=\"variable\"><svg:font-face-src><svg:font-face-uri "
                     "xlink:href=\"Fonts/1.ttf\"") ||
        File(entries, "Fonts/1.ttf") != regular ||
        !Has(styles, "<style:header><text:p text:style-name=\"Header\">The &lt;Title&gt; by Ann<text:tab/><text:tab/><draw:frame ") ||
        !Has(styles, " / <text:bookmark-ref text:reference-format=\"page\" text:ref-name=\"_end\">1</text:bookmark-ref> {unknown}</text:p>"))
        return Fail("a theme's font, header and footer");
    // The cover is page 0 on a master page of its own; the text begins at 1, and its last page is
    // where the notes end.
    if (!Has(content, "style:master-page-name=\"Cover\"><style:paragraph-properties style:page-number=\"0\"") ||
        !Has(Automatic(content, StyleOf(content, "<text:bookmark text:name=\"_f0\"/><text:bookmark text:name=\"_h0\"/>H")),
             "style:master-page-name=\"Standard\"><style:paragraph-properties style:page-number=\"1\"") ||
        !Has(content, "N.<text:bookmark text:name=\"_end\"/></text:p></text:note-body>") || !Has(content, ">Ann</text:p>") ||
        !Has(content, ">Sub</text:p>"))
        return Fail("a theme's cover");
    return true;
}

bool CheckBook() {
    std::vector<PackageEntry> entries;
    TinyPdf::Book book;
    book.title = "The Book";
    book.chapters.push_back({ "# One\n\nSee [two](b.md#second) and [three](c.md)[^1].\n\n[^1]: First file's note.\n", "/b/a.md", "", 0, false });
    book.chapters.push_back({ "# Two\n\n## Second\n\n[back](a.md)[^1]\n\n[^1]: Second file's note.\n", "/b/b.md", "", 0, false });
    book.chapters.push_back({ "| t | u |\n|---|---|\n| v | w |\n", "/b/c.md", "", 0, false });
    book.chapters.insert(book.chapters.begin() + 1, { "", "", "Part & Two", 0, true });
    TinyPdf::PdfOptions toc;
    toc.toc = true;
    if (!TinyPdf::Internal::BuildBookOdtEntries(book, toc, entries).Ok()) return Fail("the book");
    const std::string problems = OdtChecks::Problems(entries);
    if (!problems.empty()) return Fail("the book: " + problems);
    const std::string& content = File(entries, "content.xml");
    // The title page, the table and each file from a new page (one table's style is another's); links
    // between the files; the notes of both numbered on.
    if (!Has(content, "<text:p text:style-name=\"Title\">The Book</text:p><text:table-of-content ") ||
        epub_tests::Occurrences(content, "fo:break-before=\"page\"") != 4 ||
        // A part is a page with its title, a heading that the table links to.
        !Has(content, " text:outline-level=\"1\"><text:bookmark text:name=\"_h3\"/>Part &amp; Two</text:h>") ||
        !Has(content, "xlink:href=\"#_h3\" text:style-name=\"Index_20_Link\"") ||
        !Has(Automatic(content, StyleOf(content, "<text:bookmark text:name=\"_h3\"/>")), "style:parent-style-name=\"Part_20_Title\"") || !Has(content, "xlink:href=\"#_h2\" text:style-name=\"Internet") ||
        !Has(content, "xlink:href=\"#_f2\"") || !Has(content, "text:id=\"note2\""))
        return Fail("a book's title, table, files and links");
    return true;
}

bool CheckLimits() {
    // Time stays linear: a list of tables, whose list opens again after each; a long link of runs.
    std::string tables;
    for (int k = 0; k < 20000; k++) tables += "1. x\n\n   |a|b|\n   |-|-|\n   |c|d|\n\n";
    if (!parse_limits_tests::Bounded("an ODT list of 20,000 tables", 3.0, 1024, [&]() {
            std::string odt;
            return TinyPdf::BuildOdt(tables, TinyPdf::PdfOptions(), odt).Ok();
        })) {
        return false;
    }
    // Notes only notes refer to, each in the one before it or all in one, are written by one loop.
    std::string chain = "Text[^0]\n\n", fan = "Text[^a]\n\n[^a]: ", each;
    for (int k = 0; k < 100000; k++) {
        chain += "[^" + std::to_string(k) + "]: x[^" + std::to_string(k + 1) + "]\n";
        fan += "[^" + std::to_string(k) + "]";
        each += "[^" + std::to_string(k) + "]: x\n";
    }
    for (const std::string& notes : { chain, fan + "\n" + each }) {
        if (!parse_limits_tests::Bounded("an ODT of 100,000 notes in notes", 3.0, 1024, [&]() {
                std::string odt;
                return TinyPdf::BuildOdt(notes, TinyPdf::PdfOptions(), odt).Ok();
            })) {
            return false;
        }
    }
    std::string brackets = "$$";
    for (int k = 0; k < 8000; k++) brackets += "(|";
    brackets += "$$\n";
    std::vector<PackageEntry> entries;
    // Formulas and pictures share the package's media files: a diagram past them is its code.
    std::string full;
    for (int k = 0; k < 49999; k++) full += "$x$\n\n";
    if (!TinyPdf::Internal::BuildOdtEntries(full + "```mermaid\npie\n \"a\" : 1\n```\n", TinyPdf::PdfOptions(), entries).Ok() ||
        entries.size() != 49999 + 6 || !Has(File(entries, "content.xml"), "\">pie</text:p>"))
        return Fail("50,000 media files with the formulas");
    if (!Built(brackets, entries, "open brackets")) return false;
    // A long text is deflated as it is written, on a helper or here, to the same data, and what stands before it after it.
    std::string text;
    for (int k = 0; text.size() < 700000; k++) {
        text += "Paragraph " + std::to_string(k * 7919) + " with *emphasis* and\n\n```\ncode " + std::to_string(k) + "\n```\n\n> quote\n\n";
        if (k % 500 == 0) text += "|a|b|\n|:-:|-|\n|c|d|\n\n";
    }
    std::string zip;
    std::vector<epub_tests::ZipEntry> files;
    if (!Built(text, entries, "a long text")) return false;
    if (!TinyPdf::BuildOdt(text, TinyPdf::PdfOptions(), zip).Ok() || !epub_tests::ReadZip(zip, files) || files.size() < 2 ||
        files[1].name != "content.xml" || files[1].data != File(entries, "content.xml"))
        return Fail("a long text's content.xml");
    using TinyPdf::Internal::EntryStream;
    TinyPdf::Internal::ZipPacked packed[3];
    for (int way = 0; way < 3; way++) {
        std::unique_ptr<EntryStream> stream = way == 0 ? EntryStream::Start(1000, nullptr, false) : EntryStream::Here(nullptr, way == 1);
        if (stream == nullptr) stream = EntryStream::Here(nullptr, false);
        std::string piece;
        for (size_t at = 0, step = 50000; at < text.size(); at += step, step = step * 3 % 90001) {
            piece.append(text, at, step);
            stream->Offer(piece);
            if (way == 2 && piece.size() > 260000) return Fail("a stream that keeps what it need not");
        }
        stream->Complete(piece, "<head/>");
        if (way == 1 && stream->Whole() != "<head/>" + text) return Fail("a stream's whole");
        if (stream->Size() != text.size() + 7 || !stream->Packed(packed[way])) return Fail("a stream's size");
        if (packed[way].bytes != packed[0].bytes || packed[way].crc != packed[0].crc || packed[way].size != packed[0].size)
            return Fail("streams on a helper and here differ");
    }
    // A warm thread's bytes are a fresh one's.
    const std::string sample = "# A\n\n- x\n\nText[^1] ![i](none.png) $x$\n\n| a |b|\n|---|---|\n| b |c|\n\n[^1]: N.\n";
    std::string warm, fresh;
    if (!TinyPdf::BuildOdt(sample, TinyPdf::PdfOptions(), warm).Ok()) return Fail("warm build");
    std::thread([&]() { TinyPdf::BuildOdt(sample, TinyPdf::PdfOptions(), fresh); }).join();
    return warm == fresh || Fail("a warm thread's ODT differs from a fresh one's");
}

// The styles of the paragraphs of `content`'s text, each after a '|' with its text, a formula as "#", a blank and a
// tab element as "_" and "^".
std::vector<std::pair<std::string, std::string>> Paragraphs(const std::string& content) {
    std::vector<std::pair<std::string, std::string>> paragraphs;
    int skipped = 0;   // in a frame, whose title is no text
    for (size_t at = content.find("<office:text>") + 13; at < content.size();) {
        if (content[at] != '<') {
            const size_t end = content.find('<', at);
            if (skipped == 0 && !paragraphs.empty()) paragraphs.back().second += content.substr(at, end - at);
            at = end;
            continue;
        }
        const size_t end = content.find('>', at) + 1;
        const std::string tag = content.substr(at, end - at);
        if (tag.compare(0, 8, "<text:p ") == 0 || tag.compare(0, 8, "<text:h ") == 0) {
            const size_t name = tag.find("text:style-name=\"") + 17;
            paragraphs.push_back({ tag.substr(name, tag.find('"', name) - name), std::string() });
        } else if (tag.compare(0, 11, "<draw:frame") == 0) {
            skipped++;
            paragraphs.back().second += '#';
        } else if (tag == "</draw:frame>") {
            skipped--;
        } else if (tag.compare(0, 7, "<text:s") == 0 && tag.compare(0, 8, "<text:sp") != 0) {
            paragraphs.back().second += '_';
        } else if (tag == "<text:tab/>") {
            paragraphs.back().second += '^';
        } else if (tag == "<text:line-break/>") {
            paragraphs.back().second += '/';
        }
        at = end;
    }
    return paragraphs;
}
std::string Texts(const std::string& content) {
    std::string texts;
    for (const auto& paragraph : Paragraphs(content)) texts += '|' + paragraph.second;
    return texts;
}
// The value of `attribute` in `xml` as a number.
double Number(const std::string& xml, const std::string& attribute) {
    const size_t at = xml.find(attribute + "=\"");
    return at == std::string::npos ? -1e9 : std::atof(xml.c_str() + at + attribute.size() + 2);
}

bool CheckLooks() {
    std::vector<PackageEntry> entries;
    // Columns by their content, a style a width; in a note the tab stops.
    const std::string table = "| Name | What it does | Size |\n|---|---|---|\n| a | A sentence that goes on for so long that no line of the table "
                              "has room for it, whatever it takes from the others, and on | 1,480 KB |\n";
    std::string noted;
    for (size_t at = 0; at < table.size(); at = table.find('\n', at) + 1) noted += "    " + table.substr(at, table.find('\n', at) + 1 - at);
    if (!Built(table + "\n| a | b |\n|---|---|\n| c | d |\n\n" + table + "\nx[^1]\n\n[^1]: Note.\n\n" + noted, entries, "columns")) return false;
    const std::string columns = File(entries, "content.xml");
    const std::vector<std::string> names = OdtChecks::ElementValues(columns, "table:table-column", "table:style-name");
    if (names.size() < 7 || std::set<std::string>(names.begin(), names.end()).size() > 5) return Fail("a style a width of columns");
    double widths[3];
    for (int k = 0; k < 3; k++) widths[k] = Number(Automatic(columns, names[static_cast<size_t>(k)]), "style:rel-column-width");
    if (widths[1] < 3 * widths[0] || widths[1] < 3 * widths[2] || widths[2] < 980) return Fail("columns by their content");
    const std::string row = Automatic(columns, Paragraphs(columns).back().first);
    const size_t second = row.rfind("style:position");
    if (Number(row.substr(second), "style:position") < 3 * Number(row, "style:position")) return Fail("a note's table by its content");

    // A display formula in a sentence, as in the DOCX; its paragraphs' styles say how they are aligned.
    if (!Built("Before $$x$$ after\nit.<br>$$y$$\n\n3. item $$z$$ and $$w$$ m\n4. $$v$$ first\n\n$$u$$ alone[^1] $$t$$\n\n[^1]: In $$s$$ it.\n",
               entries, "sentences"))
        return false;
    const std::string sentences = File(entries, "content.xml");
    const auto cut = Paragraphs(sentences);
    if (Texts(sentences) != "|Before |#|after it.|#|item |#|and |#|m|# first|#|alone1|In |#|it. |#")
        return Fail("the paragraphs of a sentence with display formulas: " + Texts(sentences));
    for (size_t k = 0; k < cut.size(); k++) {
        const std::string style = Automatic(sentences, cut[k].first);
        const bool goesOn = k != 3 && k != 8 && k != 9 && k != 14 && k != 15;
        if (Has(style, "fo:text-align=\"center\"") != (cut[k].second == "#") || Has(style, "fo:margin-bottom=\"0pt\"") != goesOn)
            return Fail("a sentence with a display formula: " + cut[k].second + " in " + style);
    }

    // White space as Markdown's readers show it; a code's as it is, its blanks past the first as elements.
    if (!Built("a\tb   c **d**  e&#32;&#32;f `g  h`<br>  i\n\n| j   k | x |\n|---|---|\n\n# l\t m\n\n```\nn\to  p\n```\n\nq [^1] r\n\n[^1]: s\n", entries, "white space") ||
        Texts(File(entries, "content.xml")) != "|a b c d e f g _h/i|j k|x|l m|n^o _p|q 1|s_r")
        return Fail("white space in text: " + Texts(File(entries, "content.xml")));

    // A tab in code goes on to the next stop from every place in a line, however a reader rounds the letters' widths.
    const std::string styles = File(entries, "styles.xml");
    const std::string code = Named(styles, "Preformatted_20_Text");
    const double edge = Number(code, "fo:padding") + Number(code, "fo:border");
    std::vector<double> stops;
    for (size_t at = 0; (at = code.find("style:position", at)) != std::string::npos; at++) stops.push_back(Number(code.substr(at), "style:position") - edge);
    if (stops.size() < 20) return Fail("tab stops in code");
    for (const double letter : { 5.688, 5.7, 5.701 }) {
        for (size_t from = 0; from < 20; from++) {
            for (int letters = 1; letters <= 4; letters++) {
                const double end = (from == 0 ? 0.0 : stops[from - 1]) + letters * letter;
                const size_t next = static_cast<size_t>(std::upper_bound(stops.begin(), stops.end(), end) - stops.begin());
                if (next != from + (letters == 4) || stops[next] - end < 5.0) return Fail("words that run together at a tab stop");
            }
        }
    }

    // A quote of paragraphs and one in a box: the bar and the text at the same places.
    if (!Built("> one\n\n> # two\n>\n> - three\n\n\\pagebreak\n\n# four\n\n## five\n", entries, "quotes")) return false;
    const std::string quotes = File(entries, "content.xml");
    const std::string quote = Named(styles, "Quotations"), box = quotes.substr(quotes.find("style:name=\"Quote"));
    const double bar = Number(quote, "fo:border-left"), margin = Number(quote, "fo:margin-left");
    const double frame = Number(quotes.substr(quotes.find("style:family=\"table\"")), "fo:margin-left");
    if (std::abs(frame - bar / 2 - margin) > 0.011 || std::abs(frame + Number(box, "fo:padding-left") - margin - bar - Number(quote, "fo:padding-left")) > 0.011 ||
        Number(quote, "fo:padding-top") < 4 || Number(quote, "fo:padding-bottom") < 4)
        return Fail("a quote's bar and text in both its forms");
    if (Number(Named(styles, "Quotation_20_Heading_20_1"), "fo:font-size") != 18 ||
        !Has(Automatic(quotes, StyleOf(quotes, "<text:bookmark text:name=\"_h0\"/>two")), "style:parent-style-name=\"Quotation_20_Heading_20_1\""))
        return Fail("a heading in a quote");
    // A forced break leaves no space over a heading, as none is there at another page's top, and what is under it.
    const std::string top = Automatic(quotes, StyleOf(quotes, "<text:bookmark text:name=\"_h1\"/>four"));
    if (Number(top, "fo:margin-top") != 0 || Number(top, "fo:margin-bottom") != Number(Named(styles, "Heading_20_1"), "fo:margin-bottom") ||
        StyleOf(quotes, "<text:bookmark text:name=\"_h2\"/>five") != "Heading_20_2")
        return Fail("a heading after a page break");

    // Formulas in the text's colour where that is not as good as black.
    TinyPdf::PdfOptions theme;
    const std::string formulas = "$a$ b\n\n# $c$\n\n> $d$ e\n\n| $f$ | g |\n|---|---|\n";
    const auto colors = [&entries]() {
        std::string all;
        for (int k = 1; k <= 4; k++) {
            const std::string& formula = File(entries, "Formula" + std::to_string(k) + "/content.xml");
            const size_t at = formula.find(" mathcolor=\"");
            all += at == std::string::npos ? "-" : formula.substr(at + 12, 7);
            if ((at == std::string::npos) == Has(formula, "color rgb ")) all += "?";
        }
        return all;
    };
    if (!Built(formulas, entries, "formulas' colours") || colors() != "--#2E383F-") return Fail("only a quote's formula is not black");
    theme.theme.palette.fg = 0x1F2A37;
    theme.theme.headingColor = 0x0B3D91;
    if (!Built(formulas, entries, "formulas' colours", theme) || colors() != "#1F2A37#0B3D91#2E383F#1F2A37" ||
        !Has(File(entries, "Formula1/content.xml"), "<annotation encoding=\"StarMath 5.0\">color rgb 31 42 55 {a}</annotation>"))
        return Fail("formulas in a theme's colours");

    // Relative links lead from the package, as if it were a folder, to the files beside the ODT.
    if (!Built("[a](notes/a%20b.md#part) [b](../b.pdf) [c](//host/share) [d](?q) [e](/root)\n", entries, "relative links") ||
        OdtChecks::ElementValues(File(entries, "content.xml"), "text:a", "xlink:href") !=
            std::vector<std::string>{ "../notes/a%20b.md#part", "../../b.pdf", "/root" })
        return Fail("relative links");
    TinyPdf::Book book;
    book.directory = "/b";
    book.chapters.push_back({ "# One\n\n[a](a.txt) [b](../c.txt)\n", "/b/sub/one.md", "", 0, false });
    return (TinyPdf::Internal::BuildBookOdtEntries(book, TinyPdf::PdfOptions(), entries).Ok() && OdtChecks::Problems(entries).empty() &&
            OdtChecks::ElementValues(File(entries, "content.xml"), "text:a", "xlink:href") == std::vector<std::string>{ "../sub/a.txt", "../c.txt" }) ||
        Fail("a book's relative links");
}

// What keeps blocks apart and together, and what of it styles say.
bool CheckSpaces() {
    std::vector<PackageEntry> entries;
    std::string styles;
    const auto text = [&](const std::string& markdown, const char* what) {
        if (!Built(markdown, entries, what)) return std::string();
        styles = File(entries, "styles.xml");
        return File(entries, "content.xml");
    };
    // The style of the paragraph that begins with `begin`, its own and, where that is an automatic one, what it says.
    const auto of = [](const std::string& content, const std::string& begin) {
        const std::string name = StyleOf(content, begin), own = Automatic(content, name);
        return own.empty() ? name : own;
    };
    // Lines 1.35 times the size; code in no language; no line of code alone at a page's foot or top.
    const std::string code = text("```\n1\n2\n3\n4\n```\n\n```\n5\n```\n", "code");
    if (!Has(styles, "fo:line-height=\"121%\"") || !Has(Named(styles, "Gap"), "fo:line-height=\"1pt\"") ||
        !Has(Named(styles, "Preformatted_20_Text"), "fo:language=\"zxx\"") || !Has(Named(styles, "Source_20_Text"), "fo:language=\"zxx\"") ||
        !Has(of(code, "1<"), "fo:keep-with-next") || Has(of(code, "2<"), "fo:keep-with-next") || !Has(of(code, "3<"), "fo:keep-with-next") ||
        Has(of(code, "4<"), "fo:keep-with-next") || Has(of(code, "5<"), "fo:keep-with-next"))
        return Fail("lines of code");
    // A quote's headings are none of the outline's; a box that ends another has no space under it.
    const std::string quotes = text("> # a\n>\n> > - b\n\nc\n", "nested boxes");
    const std::vector<std::string> tables = OdtChecks::ElementValues(quotes, "table:table", "table:style-name");
    if (Has(quotes, "<text:h ") || !Has(quotes, "\"/>a</text:p>") || Has(Named(styles, "Quotation_20_Heading_20_1"), "outline-level") ||
        !Has(Named(styles, "Quotation_20_Heading_20_1"), "style:parent-style-name=\"Heading\"") || tables.size() != 2 ||
        !Has(Automatic(quotes, tables[0]), "fo:margin-bottom=\"5pt\"") || !Has(Automatic(quotes, tables[1]), "fo:margin-bottom=\"0pt\""))
        return Fail("a quote's heading, a box in a box");
    // A crowded table is in smaller text by its styles.
    std::string wide = "|", rule = "|", cells = "|";
    for (int column = 0; column < 12; column++) {
        wide += "September|";
        rule += "--:|";
        cells += "11,204.50|";
    }
    const std::string table = text(wide + "\n" + rule + "\n" + cells + "\n", "a crowded table");
    if (!Has(table, "table:style-name=\"HeaderCellSmallest\"") || !Has(table, "table:style-name=\"CellSmallest\"") ||
        !Has(of(table, "11,204"), "style:parent-style-name=\"Table_20_Contents_20_Smallest\"") ||
        Number(Named(styles, "Table_20_Contents_20_Smallest"), "fo:font-size") != 7)
        return Fail("a crowded table");
    // Lists of wide numbers and those in them have styles of their own; one that begins with a heading is that heading.
    const std::string lists = text("99. a\n100. b\n\n     - c\n\n     ```\n     d\n     ```\n\ntext\n\n- # e\n- > f\n", "lists");
    const std::vector<std::string> names = OdtChecks::ElementValues(lists, "text:list", "text:style-name");
    const auto level = [&lists](const std::string& name) {
        const size_t at = lists.find("<text:list-style style:name=\"" + name + "\">");
        return at == std::string::npos ? std::string() : lists.substr(at, lists.find("</text:list-style>", at) - at);
    };
    if (names.size() < 3 || names.back() != "Bullets") return Fail("the styles of lists");
    const double edge = Number(level(names[0]), "fo:margin-left");
    if (edge < 43.5 || edge > 43.8 || std::abs(edge + Number(level(names[0]), "fo:text-indent") - 18) > 0.011 ||
        !Has(level(names[1]), "text:level=\"2\"") || std::abs(Number(level(names[1]), "fo:margin-left") - edge - 18) > 0.011 ||
        std::abs(Number(of(lists, "d<"), "fo:margin-left") - edge) > 0.011 || !Has(lists, "<text:list-item><text:h ") ||
        epub_tests::Occurrences(lists, "fo:keep-with-next=\"always\"") != 1)
        return Fail("lists of wide numbers, items that begin with other blocks");
    // Notes: the blocks after the first paragraph are set in, their lists too.
    const std::string note = text("x[^1]\n\n[^1]: a\n\n    b\n\n    - c\n", "a note's blocks");
    const std::vector<std::string> inNote = OdtChecks::ElementValues(note, "text:list", "text:style-name");
    const size_t style = inNote.empty() ? std::string::npos : note.find("<text:list-style style:name=\"" + inNote[0] + "\">");
    if (Number(of(note, "b<"), "fo:margin-left") != 16 || style == std::string::npos || Number(note.substr(style), "fo:margin-left") != 52)
        return Fail("the blocks of a note");
    // East Asian text by the front matter's language, else by its letters: a font of its own, lines at least as high as the PDF's.
    const std::tuple<const char*, const char*, const char*> cases[] = {
        { "---\nlang: ja\n---\nx\n", "'Yu Gothic', ", " style:language-asian=\"ja\" style:country-asian=\"none\"" },
        { "---\nlang: en\n---\n\xE6\xBC\xA2\xE5\xAD\x97\n", "'Microsoft YaHei', ", " style:language-asian=\"zh\" style:country-asian=\"CN\" fo:language=\"en\"" },
        { "\xED\x95\x9C\xEA\xB5\xAD\n", "'Malgun Gothic', ", " style:language-asian=\"ko\" style:country-asian=\"KR\"" },
    };
    for (const auto& [markdown, font, language] : cases) {
        const std::string content = text(markdown, "East Asian text");
        const std::string face = std::string("<style:font-face style:name=\"Asian\" svg:font-family=\"") + font;
        if (!Has(content, face) || !Has(styles, face) || !Has(styles, " style:font-name-asian=\"Asian\"") || !Has(styles, language) ||
            Has(styles, "fo:line-height=\"121%\"") || !Has(styles, "style:line-height-at-least=\"15.53pt\"") ||
            !Has(Named(styles, "Heading_20_1"), "style:line-height-at-least=\"35.1pt\""))
            return Fail(std::string("the font and lines of ") + markdown);
    }
    return true;
}

bool CheckOdt() {
    return CheckPackage() && CheckText() && CheckLooks() && CheckSpaces() && CheckLists() && CheckNotes() && CheckContents() && CheckMath() && CheckPictures() &&
        CheckPages() && CheckTheme() && CheckBook() && CheckLimits();
}

} // namespace odt_tests
