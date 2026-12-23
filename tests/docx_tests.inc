// SPDX-License-Identifier: Apache-2.0

// Needs what epub_tests.inc needs, epub_tests itself (ReadZip, DotPng, TempFolder, WriteSized,
// SetEnvironment, OnlyGreys), tests/docx_checks.h and src/core/docx.h.
// DOCX output: the package and its parts (core check 141), and the writer's blocks, notes, links,
// pictures, page setup, books and limits (core check 142). Included inside the anonymous namespace
// of tests/core_tests.cpp.

bool Inflates(std::string_view packed, const std::string& expected);   // core_tests.cpp

namespace docx_tests {

namespace fs = std::filesystem;
using TinyPdf::Internal::PackageEntry;

bool Fail(const std::string& what) {
    std::cerr << "DOCX: " << what << std::endl;
    return false;
}

TinyPdf::BuildResult Entries(const std::string& markdown, std::vector<PackageEntry>& entries,
                             const TinyPdf::PdfOptions& options = TinyPdf::PdfOptions()) {
    return TinyPdf::Internal::BuildDocxEntries(markdown, options, entries);
}

const std::string& Part(const std::vector<PackageEntry>& entries, std::string_view name) {
    static const std::string none;
    const std::string* part = DocxChecks::Part(entries, name);
    return part != nullptr ? *part : none;
}

bool Has(const std::string& text, std::string_view needle) {
    return text.find(needle) != std::string::npos;
}

// A build that must succeed and give a DOCX as docx_checks.h holds it.
bool Built(const std::string& markdown, std::vector<PackageEntry>& entries, const char* what,
           const TinyPdf::PdfOptions& options = TinyPdf::PdfOptions()) {
    const TinyPdf::BuildResult result = Entries(markdown, entries, options);
    if (!result.Ok()) return Fail(std::string(what) + ": build failed, error " + std::to_string(static_cast<int>(result.error)));
    const std::string problems = DocxChecks::Problems(entries);
    return problems.empty() || Fail(std::string(what) + ": " + problems);
}

// The style `id` of styles.xml.
std::string Style(const std::string& styles, const std::string& id) {
    const size_t at = styles.find("w:styleId=\"" + id + "\"");
    return at == std::string::npos ? std::string() : styles.substr(at, styles.find("</w:style>", at) - at);
}

// ---- the package --------------------------------------------------------------------------------
bool CheckDocxPackage() {
    std::vector<PackageEntry> entries;
    // The parts a plain document has, in order, and no others.
    if (!Built("# A\n\n[x](#a)\n", entries, "heading link")) return false;
    const char* const parts[] = { "[Content_Types].xml", "_rels/.rels", "word/document.xml", "word/_rels/document.xml.rels",
                                  "word/styles.xml", "word/settings.xml", "docProps/core.xml", "docProps/app.xml" };
    if (entries.size() != sizeof(parts) / sizeof(parts[0])) return Fail("the parts of a plain document");
    for (size_t k = 0; k < entries.size(); k++)
        if (entries[k].name != parts[k]) return Fail("part order: " + entries[k].name);
    const std::string& document = Part(entries, "word/document.xml");
    if (!Has(document, "<w:pStyle w:val=\"Heading1\"/><w:spacing w:before=\"0\"/></w:pPr><w:bookmarkStart w:id=\"0\" w:name=\"_f0\"/>") ||
        !Has(document, "<w:bookmarkStart w:id=\"1\" w:name=\"_h0\"/><w:r><w:t>A</w:t></w:r><w:bookmarkEnd w:id=\"1\"/>") ||
        !Has(document, "<w:hyperlink w:anchor=\"_h0\">"))
        return Fail("a #slug link goes to the heading's bookmark");
    // Settings: Word 2013's compatibility mode; the section: the PDF's A4 and normal margins.
    if (!Has(Part(entries, "word/settings.xml"), "w:name=\"compatibilityMode\" w:uri=\"http://schemas.microsoft.com/office/word\" "
                                                 "w:val=\"15\"") ||
        !Has(document, "<w:pgSz w:w=\"11900\" w:h=\"16840\"/><w:pgMar w:top=\"1080\" w:right=\"1080\" w:bottom=\"1080\" "
                       "w:left=\"1080\""))
        return Fail("settings and the section");
    // The app's version (none in the core tests).
    if (!Has(Part(entries, "docProps/app.xml"), "<Application>RayoMD 0.0.0</Application>")) return Fail("app.xml");

    // Metadata from the front matter; the dates: the front matter's, else SOURCE_DATE_EPOCH, else 2000.
    const char* const epochSet = std::getenv("SOURCE_DATE_EPOCH");
    const std::string epochSaved = epochSet != nullptr ? epochSet : "";
    epub_tests::SetEnvironment("SOURCE_DATE_EPOCH", "");
    const std::string front = "---\ntitle: T & U\nauthor: A; B\nsubject: S\nkeywords: k1, k2\nlang: pl\ndate: 2024-02-29\n---\n# H\n";
    const bool dated = Built(front, entries, "metadata");
    const std::string core = Part(entries, "docProps/core.xml");
    const std::string styles = Part(entries, "word/styles.xml");
    const bool undated = Built("Text\n", entries, "undated");
    const std::string plainCore = Part(entries, "docProps/core.xml");
    epub_tests::SetEnvironment("SOURCE_DATE_EPOCH", "86400");
    const bool epoch = Built("Text\n", entries, "epoch");
    const std::string epochCore = Part(entries, "docProps/core.xml");
    epub_tests::SetEnvironment("SOURCE_DATE_EPOCH", epochSaved);
    if (!dated || !undated || !epoch) return false;
    for (const char* value : { "<dc:title>T &amp; U</dc:title>", "<dc:subject>S</dc:subject>", "<dc:creator>A; B</dc:creator>",
                               "<cp:keywords>k1, k2</cp:keywords>", "<dc:language>pl</dc:language>",
                               "<dcterms:created xsi:type=\"dcterms:W3CDTF\">2024-02-29T00:00:00Z</dcterms:created>" }) {
        if (!Has(core, value)) return Fail(std::string("core properties: ") + value);
    }
    if (!Has(styles, "<w:lang w:val=\"pl\"/>") || !Has(plainCore, ">2000-01-01T00:00:00Z<") ||
        !Has(epochCore, ">1970-01-02T00:00:00Z<") || Has(plainCore, "<dc:creator>"))
        return Fail("the language, the dates without a front matter, no empty properties");
    // The first heading is the title without one.
    if (!Built("Intro\n\n## First *one*\n", entries, "fallback title") ||
        !Has(Part(entries, "docProps/core.xml"), "<dc:title>First one</dc:title>"))
        return Fail("the first heading as the title");

    // The same input gives the same bytes, a ZIP readers take: [Content_Types].xml first, text
    // parts deflated, pictures stored.
    const fs::path folder = epub_tests::TempFolder();
    const std::string png = epub_tests::DotPng();
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "dot.png").string()), png);
    TinyPdf::PdfOptions local;
    local.sourcePath = (folder / "doc.md").string();
    const std::string sample = "# Doc\n\nText[^1] with **more**.\n\n![dot](dot.png)\n\n- a\n- b\n\n[^1]: Note.\n";
    std::string first, again, other;
    const bool zipped = TinyPdf::BuildDocx(sample, local, first).Ok() && TinyPdf::BuildDocx(sample, local, again).Ok() &&
        TinyPdf::BuildDocx(sample + "More.\n", local, other).Ok();
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    std::vector<epub_tests::ZipEntry> zip;
    if (!zipped || first != again || first == other || !epub_tests::ReadZip(first, zip)) return Fail("BuildDocx");
    if (zip[0].name != "[Content_Types].xml" || epub_tests::FindZipped(zip, "word/media/image1.png") == nullptr ||
        epub_tests::FindZipped(zip, "word/media/image1.png")->method != 0 ||
        epub_tests::FindZipped(zip, "word/media/image1.png")->data != png ||
        epub_tests::FindZipped(zip, "word/document.xml")->method != 8)
        return Fail("BuildDocx's ZIP");
    std::vector<PackageEntry> unzipped;
    for (const epub_tests::ZipEntry& entry : zip) unzipped.push_back({ entry.name, entry.data, true, false });
    const std::string problems = DocxChecks::Problems(unzipped);
    if (!problems.empty()) return Fail("the zipped DOCX: " + problems);
    if (!Has(Part(unzipped, "[Content_Types].xml"), "<Default Extension=\"png\" ContentType=\"image/png\"/>") ||
        !Has(Part(unzipped, "[Content_Types].xml"), "/word/numbering.xml") ||
        !Has(Part(unzipped, "[Content_Types].xml"), "/word/endnotes.xml"))
        return Fail("content types of pictures, numbering and notes");

    // Cancelled: no bytes. Past 128 MiB of Markdown: SourceTooLarge.
    std::atomic<bool> cancel{ true };
    TinyPdf::PdfOptions cancelled;
    cancelled.cancel = &cancel;
    std::string bytes = "old";
    if (TinyPdf::BuildDocx("# A\n", cancelled, bytes).error != TinyPdf::BuildError::Cancelled || !bytes.empty())
        return Fail("a cancelled build gives no DOCX");
    bytes = "old";
    if (TinyPdf::BuildDocx(std::string((size_t(128) << 20) + 1, 'a'), TinyPdf::PdfOptions(), bytes).error !=
            TinyPdf::BuildError::SourceTooLarge ||
        !bytes.empty())
        return Fail("128 MiB of Markdown at most");
    // An empty document is a paragraph, which holds its top's bookmark.
    if (!Built("", entries, "empty") ||
        !Has(Part(entries, "word/document.xml"),
             "<w:body><w:p><w:bookmarkStart w:id=\"0\" w:name=\"_f0\"/><w:bookmarkEnd w:id=\"0\"/></w:p><w:sectPr>"))
        return Fail("an empty document");
    return true;
}

// ---- the writer ---------------------------------------------------------------------------------
bool CheckDocxBlocks() {
    std::vector<PackageEntry> entries;
    if (!Built("<p align=\"center\">Centred</p>\n\n3. three\n4. four\n9. nine\n\n- [ ] open\n- [x] done\n\n> quoted\n\n"
               "| L | C | R |\n|:--|:-:|--:|\n| a<sup>2</sup> | H<sub>2</sub>O | c |\n\n---\n\n<a id=\"here\"></a>\n\n"
               "**b** *i* ~~s~~ <u>u</u> <mark>m</mark> `c` line<br>break [to here](#here) [away](other.md) "
               "[web](https://example.com/a?b=1&c=2).\n",
               entries, "blocks"))
        return false;
    const std::string& blocks = Part(entries, "word/document.xml");
    const std::string& numbering = Part(entries, "word/numbering.xml");
    for (const char* markup :
         { "<w:pStyle w:val=\"BodyText\"/><w:jc w:val=\"center\"/></w:pPr><w:bookmarkStart w:id=\"0\" w:name=\"_f0\"/>"
           "<w:bookmarkEnd w:id=\"0\"/><w:r><w:t>Centred</w:t>",
           "<w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"2\"/></w:numPr></w:pPr><w:r><w:t>three</w:t>",
           "<w:numId w:val=\"3\"/></w:numPr></w:pPr><w:r><w:t>nine</w:t>",
           "<w:t xml:space=\"preserve\">\xE2\x98\x90 </w:t></w:r><w:r><w:t>open</w:t>", "\xE2\x98\x91 ",
           "<w:pStyle w:val=\"Quote\"/></w:pPr><w:r><w:t>quoted</w:t>", "<w:tr><w:trPr><w:cantSplit/><w:tblHeader/></w:trPr>",
           "<w:pStyle w:val=\"TableHeading\"/><w:jc w:val=\"center\"/></w:pPr><w:r><w:t>C</w:t>",
           "<w:vertAlign w:val=\"superscript\"/></w:rPr><w:t>2</w:t>", "<w:vertAlign w:val=\"subscript\"/></w:rPr><w:t>2</w:t>",
           "<w:pStyle w:val=\"HorizontalRule\"/>", "<w:bookmarkStart w:id=\"1\" w:name=\"_a0\"/>",
           "<w:rPr><w:b/><w:bCs/></w:rPr><w:t>b</w:t>", "<w:rPr><w:i/><w:iCs/></w:rPr><w:t>i</w:t>",
           "<w:rPr><w:strike/></w:rPr><w:t>s</w:t>", "<w:rPr><w:u w:val=\"single\"/></w:rPr><w:t>u</w:t>",
           "<w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"FFF8C5\"/></w:rPr><w:t>m</w:t>",
           "<w:rStyle w:val=\"VerbatimChar\"/></w:rPr><w:t>c</w:t>",
           "<w:t xml:space=\"preserve\"> line</w:t></w:r><w:r><w:br/></w:r><w:r><w:t xml:space=\"preserve\">break </w:t>",
           "<w:hyperlink w:anchor=\"_a0\"><w:r><w:rPr><w:rStyle w:val=\"Hyperlink\"/></w:rPr><w:t>to here</w:t>",
           "<w:hyperlink r:id=\"rId1\" w:history=\"1\"><w:r><w:rPr><w:rStyle w:val=\"Hyperlink\"/></w:rPr><w:t>away</w:t>",
           "<w:hyperlink r:id=\"rId2\" w:history=\"1\">" }) {
        if (!Has(blocks, markup)) return Fail(std::string("block markup: ") + markup);
    }
    if (!Has(numbering, "<w:num w:numId=\"2\"><w:abstractNumId w:val=\"1\"/><w:lvlOverride w:ilvl=\"0\"><w:startOverride "
                        "w:val=\"3\"/></w:lvlOverride></w:num>") ||
        !Has(numbering, "<w:startOverride w:val=\"9\"/>") ||
        !Has(Part(entries, "word/_rels/document.xml.rels"), "Target=\"https://example.com/a?b=1&amp;c=2\" TargetMode=\"External\""))
        return Fail("numbering instances and the link's relationship");

    // A quote of more than paragraphs is a box, its bar the alert's; two tables in a row stay two.
    if (!Built("> [!WARNING]\n> Careful:\n> - one\n>   - two\n\n> [!TIP]\n> - three\n", entries, "boxes")) return false;
    const std::string& boxes = Part(entries, "word/document.xml");
    const std::string& boxStyles = Part(entries, "word/styles.xml");
    if (!Has(boxes, "<w:tblStyle w:val=\"AlertWarningBox\"/>") || Has(boxes, "<w:tblBorders>") || Has(boxes, "<w:shd ") ||
        !Has(boxStyles, "<w:name w:val=\"Alert Warning Box\"/><w:basedOn w:val=\"QuoteBox\"/><w:tblPr><w:tblBorders><w:left w:val=\"single\" "
                        "w:sz=\"18\" w:space=\"0\" w:color=\"996600\"/>") ||
        !Has(boxes, "<w:pStyle w:val=\"QuoteText\"/><w:keepNext/><w:spacing w:after=\"0\"/></w:pPr><w:r><w:rPr><w:rStyle "
                    "w:val=\"AlertTipTitle\"/></w:rPr><w:t>Tip</w:t>") ||
        !Has(boxes, "</w:tbl><w:p><w:pPr><w:pStyle w:val=\"Gap\"/><w:spacing w:after=\"80\"/></w:pPr></w:p><w:tbl>"))
        return Fail("a quote of a list as a box, two boxes apart");

    // Code: a paragraph a line, highlighted runs, tabs, a diff's tinted lines; --no-highlight plain.
    if (!Built("```python\ndef f():\n\treturn \"s\"\n```\n\n```diff\n+ in\n- out\n```\n", entries, "code")) return false;
    const std::string& code = Part(entries, "word/document.xml");
    if (!Has(code, "<w:rStyle w:val=\"CodeToken4\"/></w:rPr><w:t>def</w:t>") ||
        !Has(code, "<w:r><w:tab/></w:r><w:r><w:rPr><w:rStyle w:val=\"CodeToken4\"/></w:rPr><w:t>return</w:t>") ||
        !Has(code, "<w:pStyle w:val=\"SourceCode\"/><w:keepNext/><w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"DAFBE1\"/>") ||
        !Has(code, "w:fill=\"FFEBE9\""))
        return Fail("highlighted code");
    TinyPdf::PdfOptions plain;
    plain.highlightCode = false;
    plain.diagrams = false;
    if (!Built("```python\ndef f(): pass\n```\n\n```mermaid\ngraph TD; A-->B\n```\n", entries, "plain code", plain) ||
        Has(Part(entries, "word/document.xml"), "CodeToken") ||
        !Has(Part(entries, "word/document.xml"), "<w:t>graph TD; A--&gt;B</w:t>"))
        return Fail("--no-highlight and --no-diagrams: one colour");

    // A table of more columns than Word opens (63): tables of at most as many, a hairline paragraph between them.
    std::string wide = "|", rule = "|", cells = "|";
    for (int column = 1; column <= 130; column++) {
        wide += "h" + std::to_string(column) + "|";
        rule += column == 64 ? "---:|" : "---|";
        cells += "c" + std::to_string(column) + "|";
    }
    if (!Built(wide + "\n" + rule + "\n" + cells + "\n", entries, "a wide table")) return false;
    const std::string& tables = Part(entries, "word/document.xml");
    if (epub_tests::Occurrences(tables, "<w:tbl>") != 3 || epub_tests::Occurrences(tables, "<w:gridCol ") != 130 ||
        epub_tests::Occurrences(tables, "</w:tbl><w:p><w:pPr><w:pStyle w:val=\"Gap\"/><w:spacing w:after=\"160\"/></w:pPr></w:p><w:tbl>") != 2 ||
        !Has(tables, "<w:tr><w:trPr><w:cantSplit/></w:trPr><w:tc><w:p><w:pPr><w:pStyle w:val=\"TableTextSmallest\"/><w:jc w:val=\"right\"/></w:pPr><w:r>"
                     "<w:t>c64</w:t>"))
        return Fail("a table of more than 63 columns");

    // Page breaks start pages where something follows them, after something.
    if (!Built("\\pagebreak\n\nOne\n\n\\pagebreak\n\nTwo\n\n\\newpage\n", entries, "page breaks") ||
        epub_tests::Occurrences(Part(entries, "word/document.xml"), "<w:pageBreakBefore/>") != 1 ||
        !Has(Part(entries, "word/document.xml"), "<w:pageBreakBefore/></w:pPr><w:r><w:t>Two</w:t>"))
        return Fail("page breaks");

    // Text XML cannot hold: a byte that is no UTF-8 becomes U+FFFD, controls go; spaces at the
    // edges of a run are kept.
    if (!Built("Bad \xC3 byte \x01\x02\x03\x07 here \xEF\xBF\xBE.\n", entries, "bytes") ||
        !Has(Part(entries, "word/document.xml"), "<w:t>Bad \xEF\xBF\xBD byte  here .</w:t>"))
        return Fail("bytes XML cannot hold");
    return true;
}

bool CheckDocxNotes() {
    std::vector<PackageEntry> entries;
    // Endnotes by default: Word's reference at the first reference, the note's number linking to it
    // at the others; a note only a note refers to goes with that note, numbered after Word's.
    const std::string text = "One[^a] two[^b] again[^a].\n\n[^a]: Note A with **bold**.\n[^b]: Note B[^c].\n[^c]: Note C.\n";
    if (!Built(text, entries, "endnotes")) return false;
    const std::string& body = Part(entries, "word/document.xml");
    const std::string& endnotes = Part(entries, "word/endnotes.xml");
    if (Part(entries, "word/footnotes.xml") != "" || epub_tests::Occurrences(body, "<w:endnoteReference ") != 2 ||
        !Has(body, "<w:endnoteReference w:id=\"1\"/>") || !Has(body, "<w:endnoteReference w:id=\"2\"/>") ||
        !Has(body, "<w:hyperlink w:anchor=\"_n1\"><w:r><w:rPr><w:rStyle w:val=\"EndnoteReference\"/></w:rPr><w:t>1</w:t>") ||
        !Has(endnotes, "<w:endnote w:type=\"separator\" w:id=\"-1\">") ||
        !Has(endnotes, "<w:endnote w:type=\"continuationSeparator\" w:id=\"0\">") ||
        !Has(endnotes, "<w:endnoteRef/></w:r><w:bookmarkEnd w:id=\"") ||
        !Has(endnotes, "<w:t>Note B</w:t></w:r><w:hyperlink w:anchor=\"_n3\"><w:r><w:rPr><w:rStyle w:val=\"EndnoteReference\"/>"
                       "</w:rPr><w:t>3</w:t>") ||
        !Has(endnotes, "w:name=\"_n3\"/><w:r><w:rPr><w:rStyle w:val=\"EndnoteReference\"/></w:rPr>"
                       "<w:t>3</w:t>") ||
        Has(body, "Note C") ||
        !Has(Part(entries, "word/settings.xml"),
             "<w:endnotePr><w:numFmt w:val=\"decimal\"/><w:endnote w:id=\"-1\"/><w:endnote w:id=\"0\"/></w:endnotePr>"))
        return Fail("endnotes");
    // --footnotes=page: footnotes.
    TinyPdf::PdfOptions page;
    page.footnotes = TinyPdf::FootnotePlacement::Page;
    if (!Built(text, entries, "footnotes", page) || Part(entries, "word/endnotes.xml") != "" ||
        !Has(Part(entries, "word/document.xml"), "<w:rStyle w:val=\"FootnoteReference\"/></w:rPr><w:footnoteReference w:id=\"1\"/>") ||
        !Has(Part(entries, "word/footnotes.xml"), "<w:pStyle w:val=\"FootnoteText\"/>") ||
        !Has(Part(entries, "word/settings.xml"), "<w:footnotePr><w:footnote w:id=\"-1\"/><w:footnote w:id=\"0\"/></w:footnotePr>"))
        return Fail("--footnotes=page");
    // A link in a note has its relationship in the notes' part; a note's list keeps its numbering.
    if (!Built("Text[^1].\n\n[^1]: See [it](https://note.example).\n\n    - item\n", entries, "a note's link") ||
        !Has(Part(entries, "word/_rels/endnotes.xml.rels"), "Target=\"https://note.example\"") ||
        Has(Part(entries, "word/_rels/document.xml.rels"), "note.example"))
        return Fail("a link in a note");
    // Notes each of which only the one before refers to: 60,000 ended the process, a call deep each.
    std::string chain = "Text[^0].\n\n";
    const int links = 60000;
    for (int note = 0; note < links; note++) {
        chain += "[^" + std::to_string(note) + "]: n" + std::to_string(note) + "[^" + std::to_string(note + 1) + "]\n\n";
    }
    if (!Built(chain, entries, "a chain of notes") ||
        epub_tests::Occurrences(Part(entries, "word/endnotes.xml"), "<w:pStyle w:val=\"EndnoteText\"/>") != links)
        return Fail("a chain of notes");
    return true;
}

bool CheckDocxContents() {
    std::vector<PackageEntry> entries;
    // [TOC]: a dirty TOC field from the levels it lists, its result the entries linking to their
    // headings; --number-headings in the headings and the table alike.
    TinyPdf::PdfOptions numbered;
    numbered.tocDepth = 2;
    numbered.numberHeadings = 3;
    if (!Built("# A\n\n[TOC]\n\n## B\n\n### C\n\n## D\n", entries, "contents", numbered)) return false;
    const std::string& toc = Part(entries, "word/document.xml");
    if (!Has(toc, "<w:docPartGallery w:val=\"Table of Contents\"/>") ||
        !Has(toc, "<w:fldChar w:fldCharType=\"begin\" w:dirty=\"true\"/></w:r><w:r><w:instrText xml:space=\"preserve\"> TOC \\o "
                  "\"2-3\" \\h \\z \\u </w:instrText>") ||
        !Has(toc, "<w:pStyle w:val=\"TOC2\"/></w:pPr><w:r><w:fldChar") ||
        !Has(toc, "<w:hyperlink w:anchor=\"_h1\" w:history=\"1\"><w:r><w:t>1 B</w:t></w:r></w:hyperlink>") ||
        !Has(toc, "<w:t>2 D</w:t></w:r></w:hyperlink><w:r><w:fldChar w:fldCharType=\"end\"/>") ||
        !Has(toc, "<w:r><w:t>1.1</w:t></w:r><w:r><w:t xml:space=\"preserve\"> </w:t></w:r><w:r><w:t>C</w:t>") ||
        !Has(Part(entries, "word/styles.xml"), "<w:style w:type=\"paragraph\" w:styleId=\"TOC3\"><w:name w:val=\"toc 3\"/>"
                                               "<w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/><w:pPr><w:spacing "
                                               "w:after=\"60\"/><w:ind w:left=\"220\"/>"))
        return Fail("the table of contents");
    TinyPdf::PdfOptions toc2;
    toc2.toc = true;
    if (!Built("# A\n\nText\n\n## B\n", entries, "--toc", toc2) ||
        !Has(Part(entries, "word/document.xml"), "<w:bookmarkEnd w:id=\"1\"/></w:p><w:sdt>"))
        return Fail("--toc after the title heading");
    return true;
}

bool CheckDocxPictures() {
    std::vector<PackageEntry> entries;
    const fs::path folder = epub_tests::TempFolder();
    const std::string png = epub_tests::DotPng();
    const std::string jpeg("\xFF\xD8\xFF\xE0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00"
                           "\xFF\xC0\x00\x11\x08\x00\x02\x00\x03\x03\x01\x22\x00\x02\x11\x01\x03\x11\x01\xFF\xD9", 41);
    const std::string webp = std::string("RIFF\x10\0\0\0WEBPVP8 ", 16);
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "dot.png").string()), png);
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "photo.jpg").string()), jpeg);
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "pic.webp").string()), webp);
    TinyPdf::PdfOptions local;
    local.sourcePath = (folder / "doc.md").string();
    std::vector<PackageEntry> pictures;
    const bool built = Built("![A dot](dot.png)\n\n![again](./dot.png)\n\n![photo](photo.jpg)\n\n![w](pic.webp)\n\n"
                             "![gone](missing.png)\n\n<img src=\"dot.png\" width=\"40\" alt=\"wide\">\n\n"
                             "[![linked](dot.png)](https://example.com)\n\n![u](https://example.com/u.png)\n",
                             pictures, "pictures", local);
    const TinyPdf::BuildResult counted = Entries("![A dot](dot.png)\n\n![w](pic.webp)\n\n![gone](missing.png)\n", entries, local);
    // Among text too: in a sentence, linked, in a heading its words, in a cell no wider than that.
    std::string wide = epub_tests::DotPng();
    wide.replace(16, 8, std::string("\0\0\x10\0\0\0\x01\0", 8));   // 4096 by 256 pixels, by its header
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "wide.png").string()), wide);
    std::vector<PackageEntry> among;
    const bool inText = Built("## Dot ![icon](dot.png)\n\nSee ![a](dot.png), [![l](dot.png)](https://e.org) and ![gone](missing.png).\n\n- ![](dot.png) b\n\n"
                              "| a | b |\n|---|---|\n| ![w](wide.png) | ![<c>](dot.png) d |\n", among, "pictures among text", local);
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    if (!built || !counted.Ok() || counted.failedImages != 2) return Fail("pictures: failures counted");
    const std::string& line = Part(among, "word/document.xml");
    // Half of the A4 page's text less the cell's padding: 241.89 points.
    const size_t cell = line.find("descr=\"w\"");
    const size_t extent = line.rfind("<wp:extent cx=\"", cell);
    if (!inText || epub_tests::Occurrences(line, "<w:drawing>") != 5 || !Has(line, "<w:t xml:space=\"preserve\">See </w:t></w:r><w:r><w:drawing>") ||
        !Has(line, "<w:hyperlink r:id=\"") || !Has(line, "<w:t>gone</w:t>") || !Has(line, "descr=\"&lt;c&gt;\"") ||
        cell == std::string::npos || std::abs(std::atof(line.c_str() + extent + 15) / 12700.0 - 230.0) > 12.0) {
        return Fail("pictures among text");
    }
    const std::string& document = Part(pictures, "word/document.xml");
    // 1 pixel is 0.75 points, 9,525 EMU; a JPEG 3 by 2 pixels; width="40" 30 points.
    if (Part(pictures, "word/media/image1.png") != png || Part(pictures, "word/media/image2.jpg") != jpeg ||
        DocxChecks::Part(pictures, "word/media/image3.png") != nullptr ||
        epub_tests::Occurrences(document, "r:embed=\"rId1\"") != 4 ||
        !Has(document, "<wp:extent cx=\"9525\" cy=\"9525\"/>") || !Has(document, "<wp:extent cx=\"28575\" cy=\"19050\"/>") ||
        !Has(document, "<wp:extent cx=\"381000\" cy=\"381000\"/>") ||
        !Has(document, "<wp:docPr id=\"1\" name=\"Picture 1\" descr=\"A dot\"/>") ||
        !Has(document, "<w:pStyle w:val=\"BodyText\"/></w:pPr><w:r><w:t>w</w:t>") ||
        !Has(document, "<w:pStyle w:val=\"BodyText\"/></w:pPr><w:r><w:t>gone</w:t>") ||
        !Has(document, "<w:hyperlink r:id=\"rId3\" w:history=\"1\"><w:r><w:drawing>") ||
        !Has(Part(pictures, "[Content_Types].xml"), "<Default Extension=\"jpg\" ContentType=\"image/jpeg\"/>"))
        return Fail("pictures stored as they are, sized as the PDF sizes them");
    return true;
}

bool CheckDocxPages() {
    std::vector<PackageEntry> entries;
    // The page: letter landscape, wide margins, the Tech style's size; --page-numbers a footer.
    TinyPdf::PdfOptions options;
    options.pageSize = TinyPdf::PdfPageSize::Letter();
    std::swap(options.pageSize.width, options.pageSize.height);
    options.margin = TinyPdf::PdfMargin::Wide();
    options.style = TinyPdf::PdfStyle::Tech;
    options.pageNumbers = true;
    if (!Built("Text\n", entries, "page setup", options)) return false;
    if (!Has(Part(entries, "word/document.xml"), "<w:footerReference w:type=\"default\" r:id=\"rIdFooter\"/><w:pgSz w:w=\"15840\" "
                                                 "w:h=\"12240\" w:orient=\"landscape\"/><w:pgMar w:top=\"1440\"") ||
        !Has(Part(entries, "word/footer1.xml"), "<w:instrText xml:space=\"preserve\"> PAGE </w:instrText>") ||
        !Has(Part(entries, "word/styles.xml"), "<w:sz w:val=\"21\"/><w:szCs w:val=\"21\"/>"))
        return Fail("page size, margins, style and page numbers");
    // Word opens no page of more than 22 inches a side, and no link whose target, percent-encoded, is past 2,083
    // characters: 600 of three bytes each are 5,400.
    TinyPdf::PdfOptions poster;
    poster.pageSize = { 7200.0, 9000.0 };
    std::string distant, close;
    for (int k = 0; k < 600; k++) (k < 200 ? close : distant) += "\xE6\x97\xA5";
    if (!Built("[a](https://e.org/" + distant + ") [b](https://e.org/" + close + ")\n", entries, "a poster", poster) ||
        !Has(Part(entries, "word/document.xml"), "<w:pgSz w:w=\"31680\" w:h=\"31680\"/>") ||
        epub_tests::Occurrences(Part(entries, "word/_rels/document.xml.rels"), "TargetMode=\"External\"") != 1)
        return Fail("a page and a link past what Word opens");
    // A long page takes the nominal height, width times the square root of 2.
    TinyPdf::PdfOptions longPage;
    longPage.pageSize.autoHeight = true;
    if (!Built("Text\n", entries, "long page", longPage) ||
        !Has(Part(entries, "word/document.xml"), "<w:pgSz w:w=\"11900\" w:h=\"16829\"/>"))
        return Fail("a long page's nominal height");

    // Options of the PDF alone change nothing.
    const std::string sample = "# T\n\nText[^1] $x$.\n\n[^1]: Note.\n";
    std::vector<PackageEntry> pdfOnly;
    TinyPdf::PdfOptions pdf;
    pdf.compress = pdf.fastImages = pdf.pdfa = pdf.pdfua = pdf.embedSource = true;
    if (!Built(sample, entries, "defaults") || !Built(sample, pdfOnly, "PDF options", pdf) || entries.size() != pdfOnly.size())
        return Fail("options of the PDF alone");
    for (size_t k = 0; k < entries.size(); k++) {
        if (entries[k].name != pdfOnly[k].name || entries[k].Bytes() != pdfOnly[k].Bytes())
            return Fail("options of the PDF alone changed " + entries[k].name);
    }
    // --black-text: the styles' colours greys.
    TinyPdf::PdfOptions black;
    black.blackText = true;
    black.theme.linkColor = 0x123456;
    if (!Built("Text\n", entries, "black text", black)) return false;
    std::string colors;
    const std::string& styles = Part(entries, "word/styles.xml");
    for (size_t at = styles.find("w:color=\""); at != std::string::npos; at = styles.find("w:color=\"", at + 1)) {
        if (styles.compare(at + 9, 4, "auto") != 0) colors += '#' + styles.substr(at + 9, 6) + ' ';
    }
    for (size_t at = styles.find("w:fill=\""); at != std::string::npos; at = styles.find("w:fill=\"", at + 1))
        colors += '#' + styles.substr(at + 8, 6) + ' ';
    if (colors.empty() || !epub_tests::OnlyGreys(colors)) return Fail("--black-text: greys");
    return true;
}

bool CheckDocxBook() {
    std::vector<PackageEntry> entries;
    const fs::path folder = epub_tests::TempFolder();
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "dot.png").string()), epub_tests::DotPng());
    TinyPdf::Book book;
    book.title = "The Book";
    book.directory = folder.string();
    book.chapters.push_back({ "# One\n\nSee [two](b.md#second) and [three](c.md)[^1].\n\n[^1]: First file's note.\n",
                              (folder / "a.md").string(), "", 0, false });
    book.chapters.push_back({ "# Two\n\n## Second\n\n[back](a.md)[^1]\n\n[^1]: Second file's note.\n",
                              (folder / "b.md").string(), "", 0, false });
    book.chapters.push_back({ "# Three\n\n![dot](dot.png)\n", (folder / "c.md").string(), "", 0, false });
    book.chapters.insert(book.chapters.begin() + 1, { "", "", "Part & Two", 0, true });
    TinyPdf::PdfOptions toc;
    toc.toc = true;
    const TinyPdf::BuildResult result = TinyPdf::Internal::BuildBookDocxEntries(book, toc, entries);
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    if (!result.Ok()) return Fail("the book");
    const std::string problems = DocxChecks::Problems(entries);
    if (!problems.empty()) return Fail("the book: " + problems);
    const std::string& document = Part(entries, "word/document.xml");
    // The title page, the table on a page of its own, each file from a new page; links between the
    // files to their bookmarks; the notes of both files numbered as Word numbers them.
    if (!Has(document, "<w:pStyle w:val=\"Title\"/></w:pPr><w:r><w:t>The Book</w:t>") ||
        !Has(document, "<w:pStyle w:val=\"TOCHeading\"/><w:pageBreakBefore/>") ||
        epub_tests::Occurrences(document, "<w:pageBreakBefore/>") != 5 ||
        // A part is a page with its title, a heading that the table links to.
        !Has(document, "<w:pStyle w:val=\"PartTitle\"/><w:pageBreakBefore/></w:pPr><w:bookmarkStart w:id=\"") ||
        !Has(document, "w:name=\"_h4\"/><w:r><w:t>Part &amp; Two</w:t></w:r>") ||
        !Has(document, "<w:hyperlink w:anchor=\"_h4\" w:history=\"1\"><w:r><w:t>Part &amp; Two</w:t>") ||
        !Has(Style(Part(entries, "word/styles.xml"), "PartTitle"), "<w:basedOn w:val=\"Heading1\"/>") ||
        !Has(document, "<w:hyperlink w:anchor=\"_h2\"><w:r><w:rPr><w:rStyle w:val=\"Hyperlink\"/></w:rPr><w:t>two</w:t>") ||
        !Has(document, "<w:hyperlink w:anchor=\"_f2\">") || !Has(document, "<w:hyperlink w:anchor=\"_f0\">") ||
        !Has(document, "<w:endnoteReference w:id=\"2\"/>") || DocxChecks::Part(entries, "word/media/image1.png") == nullptr)
        return Fail("a book's title, table, files and links");
    return true;
}

// The findings of hostile input: link targets Word refuses stay text, a long link is one link.
bool CheckDocxLimits() {
    std::vector<PackageEntry> entries;
    const std::string target(3000, 'y');
    if (!Built("[long](https://x.org/" + target + ") [p](http://localhost:PORT/) [ok](https://ok.example)\n", entries, "targets") ||
        epub_tests::Occurrences(Part(entries, "word/document.xml"), "<w:hyperlink ") != 1)
        return Fail("targets Word refuses stay text");
    std::string label;
    for (int k = 0; k < 50000; k++) label += "*a* b ";
    if (!parse_limits_tests::Bounded("a link of 100,000 runs to a 1 MB fragment", 3.0, 512, [&]() {
            const std::string fragment(1 << 20, 'z');
            if (!Built("[" + label + "](#" + fragment + ")\n\n[" + label + "](https://x.org/)\n", entries, "long links")) return false;
            const std::string& links = Part(entries, "word/document.xml");
            return epub_tests::Occurrences(links, "<w:hyperlink ") == 1 && epub_tests::Occurrences(links, "<w:i/>") == 100000;
        }))
        return false;
    // Obsidian's syntax, as for the PDF.
    TinyPdf::PdfOptions obsidian;
    obsidian.dialect = TinyPdf::MarkdownDialect::Obsidian;
    obsidian.hideTags = true;
    if (!Built("# Head\n\n==m== %%gone%% [[#Head]] #tag\n\n> [!tip] Title\n> body\n", entries, "obsidian", obsidian)) return false;
    const std::string& vault = Part(entries, "word/document.xml");
    if (!Has(vault, "w:fill=\"FFF8C5\"/></w:rPr><w:t>m</w:t>") || Has(vault, "gone") || Has(vault, "#tag") ||
        !Has(vault, "<w:hyperlink w:anchor=\"_h0\">") || !Has(vault, "<w:t>Title</w:t>"))
        return Fail("Obsidian's syntax");
    // Every option profile on this thread's warm state gives a fresh build's bytes.
    const std::string sample = "# A\n\n- x\n\nText[^1] ![i](none.png)\n\n| a |\n|---|\n| b |\n\n[^1]: N.\n";
    std::string warm, fresh;
    if (!TinyPdf::BuildDocx(sample, TinyPdf::PdfOptions(), warm).Ok()) return Fail("warm build");
    std::thread([&]() { TinyPdf::BuildDocx(sample, TinyPdf::PdfOptions(), fresh); }).join();
    return warm == fresh || Fail("a warm thread's DOCX differs from a fresh one's");
}

// Formulas as Office Math: the structure of the TeX, characters in their styles, n-ary operators
// and functions with their arguments, matrices, the U+200B rules, and the TeX past a limit.
bool CheckDocxMath() {
    std::vector<PackageEntry> entries;
    const auto body = [&](const std::string& markdown, const char* what) -> std::string {
        if (!Built(markdown, entries, what)) return std::string();
        return Part(entries, "word/document.xml");
    };
    struct Case {
        const char* markdown;
        const char* markup;
    };
    const Case cases[] = {
        {"$x^2$ text\n", "<m:oMath><m:sSup><m:e><m:r><m:t>x</m:t></m:r></m:e><m:sup><m:r><m:t>2</m:t></m:r></m:sup></m:sSup>"
                         "</m:oMath><w:r><w:t xml:space=\"preserve\"> text</w:t></w:r></w:p>"},
        // A paragraph of only formulas gets U+200B, or Word sets it in display style.
        {"$x$\n", "<m:oMath><m:r><m:t>x</m:t></m:r></m:oMath><w:r><w:t>\xE2\x80\x8B</w:t></w:r></w:p>"},
        {"$$\\sum_{i=1}^n i$$\n", "<m:oMathPara><m:oMathParaPr><m:jc m:val=\"center\"/></m:oMathParaPr><m:oMath><m:nary>"
                                  "<m:naryPr><m:chr m:val=\"\xE2\x88\x91\"/><m:limLoc m:val=\"undOvr\"/></m:naryPr><m:sub>"
                                  "<m:r><m:t>i=1</m:t></m:r></m:sub><m:sup><m:r><m:t>n</m:t></m:r></m:sup><m:e><m:r><m:t>i"
                                  "</m:t></m:r></m:e></m:nary></m:oMath></m:oMathPara>"},
        {"A $\\sum_{i}^{n} a_i$ and $\\int_0^1 f$.\n", "<m:limLoc m:val=\"subSup\"/></m:naryPr><m:sub><m:r><m:t>i</m:t>"},
        {"A $\\int f$.\n", "<m:oMath><m:r><m:t>\xE2\x88\xAB" "f</m:t></m:r></m:oMath>"},
        {"A $\\sin x$.\n", "<m:func><m:fName><m:r><m:rPr><m:sty m:val=\"p\"/></m:rPr><m:t>sin</m:t></m:r></m:fName><m:e>"
                           "<m:r><m:t>x</m:t></m:r></m:e></m:func>"},
        {"$$\\lim_{x \\to 0} y$$\n", "<m:func><m:fName><m:limLow><m:e><m:r><m:rPr><m:sty m:val=\"p\"/></m:rPr><m:t>lim"
                                    "</m:t></m:r></m:e><m:lim><m:r><m:t>x\xE2\x86\x92" "0</m:t></m:r></m:lim></m:limLow>"},
        {"A $a \\mp b \\ll c \\not\\leq d \\not\\in e$.\n", "<m:t>a\xE2\x88\x93" "b\xE2\x89\xAA" "c\xE2\x89\xB0"
                                                        "d\xE2\x88\x89" "e</m:t>"},
        {"A $\\mathbb{R} \\mathcal{L} \\mathbf{v} \\Gamma \\alpha$.\n",
         "<m:r><m:rPr><m:scr m:val=\"double-struck\"/><m:sty m:val=\"p\"/></m:rPr><m:t>R</m:t></m:r><m:r><m:rPr>"
         "<m:scr m:val=\"script\"/><m:sty m:val=\"p\"/></m:rPr><m:t>L</m:t></m:r><m:r><m:rPr><m:sty m:val=\"b\"/></m:rPr>"
         "<m:t>v</m:t></m:r><m:r><m:rPr><m:sty m:val=\"p\"/></m:rPr><m:t>\xCE\x93</m:t></m:r><m:r><m:t>\xCE\xB1</m:t>"},
        {"A $\\text{if } x$.\n", "<m:r><m:rPr><m:nor/></m:rPr><m:t xml:space=\"preserve\">if </m:t></m:r>"},
        {"A $\\frac{}{x}$.\n", "<m:f><m:num><m:r><m:t xml:space=\"preserve\">\xE2\x80\x8B</m:t></m:r></m:num>"},
        {"A $\\binom{n}{k}$.\n", "<m:d><m:dPr><m:begChr m:val=\"(\"/><m:endChr m:val=\")\"/></m:dPr><m:e><m:f><m:fPr>"
                                 "<m:type m:val=\"noBar\"/></m:fPr>"},
        {"A $\\sqrt{x} \\sqrt[3]{y}$.\n", "<m:rad><m:radPr><m:degHide m:val=\"1\"/></m:radPr><m:deg/><m:e><m:r><m:t>x"
                                          "</m:t></m:r></m:e></m:rad><m:rad><m:deg><m:r><m:t>3</m:t></m:r></m:deg>"},
        {"A $\\left( a \\middle| b \\right]$.\n", "<m:d><m:dPr><m:begChr m:val=\"(\"/><m:sepChr m:val=\"|\"/><m:endChr "
                                                  "m:val=\"]\"/></m:dPr><m:e><m:r><m:t>a</m:t></m:r></m:e><m:e>"},
        {"A $\\hat{a} \\overline{b} \\overbrace{c}^{n}$.\n",
         "<m:acc><m:accPr><m:chr m:val=\"\xCC\x82\"/></m:accPr><m:e><m:r><m:t>a</m:t></m:r></m:e></m:acc><m:bar><m:barPr>"
         "<m:pos m:val=\"top\"/></m:barPr><m:e><m:r><m:t>b</m:t></m:r></m:e></m:bar><m:limUpp><m:e><m:groupChr>"},
        {"A $\\begin{pmatrix} 1 & 2 \\\\ 3 \\end{pmatrix}$.\n",
         "<m:mr><m:e><m:r><m:t>3</m:t></m:r></m:e><m:e><m:r><m:t xml:space=\"preserve\">\xE2\x80\x8B</m:t></m:r></m:e></m:mr>"},
        {"A $\\begin{aligned} a &= b \\\\ c &= d \\end{aligned}$.\n",
         "<m:m><m:mPr><m:cGpRule m:val=\"3\"/><m:cGp m:val=\"0\"/><m:mcs><m:mc><m:mcPr><m:count m:val=\"1\"/><m:mcJc "
         "m:val=\"right\"/></m:mcPr></m:mc><m:mc><m:mcPr><m:count m:val=\"1\"/><m:mcJc m:val=\"left\"/></m:mcPr></m:mc>"},
        {"$$\\begin{gathered} a \\\\ b \\end{gathered}$$\n", "<m:eqArr><m:e><m:r><m:t>a</m:t></m:r></m:e><m:e>"},
        {"$$x = 1 \\tag{2}$$\n", "<m:r><m:t xml:space=\"preserve\">x=1\xE2\x80\x81\xE2\x80\x81</m:t></m:r><m:r><m:rPr><m:nor/>"
                                 "</m:rPr><m:t>(2)"},
        {"# Head $x$\n", "<m:oMath><m:r><m:t>x</m:t></m:r></m:oMath><w:bookmarkEnd"},
        {"| A | B |\n|---|---|\n| $y$ | z |\n",
         "<m:oMath><m:r><m:t>y</m:t></m:r></m:oMath><w:r><w:t>\xE2\x80\x8B</w:t></w:r></w:p>"},
        // Bars in pairs are delimiters (LibreOffice reads a lone | as "or"); \mid is the divides bar.
        {"A $|x| + \\|v\\|$ and $\\{a \\mid b\\}$.\n",
         "<m:d><m:dPr><m:begChr m:val=\"|\"/><m:endChr m:val=\"|\"/></m:dPr><m:e><m:r><m:t>x</m:t></m:r></m:e></m:d><m:r>"
         "<m:t>+</m:t></m:r><m:d><m:dPr><m:begChr m:val=\"\xE2\x80\x96\"/><m:endChr m:val=\"\xE2\x80\x96\"/></m:dPr><m:e>"
         "<m:r><m:t>v</m:t></m:r></m:e></m:d></m:oMath><w:r><w:t xml:space=\"preserve\"> and </w:t></w:r><m:oMath><m:r><m:t>"
         "{a\xE2\x88\xA3" "b}</m:t>"},
    };
    for (const Case& test : cases) {
        const std::string document = body(test.markdown, test.markdown);
        if (!Has(document, test.markup)) return Fail(std::string("formula ") + test.markdown + ": " + test.markup);
        if (!Has(Part(entries, "word/settings.xml"), "<m:mathPr><m:mathFont m:val=\"Cambria Math\"/></m:mathPr>"))
            return Fail("settings without m:mathPr");
    }
    // A formula past the parser's limits shows its TeX (nodes: \pmod{} makes eight).
    std::string over = "```math\n";
    for (int k = 0; k < 1200; k++) over += "\\pmod{}";
    over += "\n```\n";
    const std::string fallback = body(over, "past the limits");
    if (Has(fallback, "<m:oMath") || !Has(fallback, "<w:pStyle w:val=\"MathSource\"/>") ||
        Has(Part(entries, "word/settings.xml"), "m:mathPr"))
        return Fail("a formula past the limits shows its TeX");
    // Operators in a row take their arguments only so deep; every formula of tester.md is OMML.
    std::string chain = "$$";
    for (int k = 0; k < 600; k++) chain += "\\sum_i \\sin ";
    chain += "x$$\n";
    if (!Has(body(chain, "a chain of operators"), "<m:nary>")) return Fail("a chain of operators");
    std::ifstream file(std::string(RAYOMD_TEST_SOURCE_DIR) + "/tester.md", std::ios::binary);
    const std::string tester((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const std::string all = body(tester, "tester.md");
    if (tester.empty() || epub_tests::Occurrences(all, "<m:oMath>") < 20 ||
        Has(all, "<w:rStyle w:val=\"VerbatimChar\"/></w:rPr><w:t>$"))
        return Fail("tester.md's formulas as Office Math");
    return true;
}

// ---- themes -------------------------------------------------------------------------------------
// A font of a table directory and a name table only, what a family is read from: `family` in the
// Windows Unicode record (US English), "Mac" in a Macintosh Roman one before it, padded past the
// 32 bytes an embedded font has obfuscated.
std::string NameOnlyFont(std::string_view version, std::u16string_view family) {
    const auto be16 = [](std::string& out, size_t value) {
        out += static_cast<char>(value >> 8 & 0xFF);
        out += static_cast<char>(value & 0xFF);
    };
    std::string utf16;
    for (const char16_t unit : family) be16(utf16, unit);
    std::string name;
    for (const size_t value : { size_t(0), size_t(2), size_t(6 + 2 * 12), size_t(1), size_t(0), size_t(0), size_t(1),
                                size_t(3), size_t(0), size_t(3), size_t(1), size_t(0x409), size_t(1), utf16.size(), size_t(3) }) {
        be16(name, value);
    }
    name += "Mac" + utf16;
    std::string font(version);
    for (const size_t value : { size_t(1), size_t(16), size_t(0), size_t(0) }) be16(font, value);
    font += "name";
    for (const size_t value : { size_t(0), size_t(0), size_t(0), size_t(28), size_t(0), name.size() }) be16(font, value);
    return font + name + std::string(64, '\0');
}

// An embedded font as ECMA-376 obfuscates it, undone: the GUID's 16 bytes in reverse order XOR the
// first 32 bytes.
std::string Deobfuscated(std::string font, const std::string& key) {
    std::string digits;
    for (const char ch : key) {
        if (std::isxdigit(static_cast<unsigned char>(ch))) digits += ch;
    }
    if (digits.size() != 32 || font.size() < 32) return std::string();
    for (size_t k = 0; k < 32; k++) {
        const size_t pair = 15 - k % 16;
        font[k] = static_cast<char>(font[k] ^ std::stoi(digits.substr(pair * 2, 2), nullptr, 16));
    }
    return font;
}

bool CheckDocxTheme() {
    std::vector<PackageEntry> entries;
    const fs::path folder = epub_tests::TempFolder();
    const std::string regular = NameOnlyFont(std::string_view("\0\1\0\0", 4), u"Rayo T\u00E9st");
    const std::string bold = NameOnlyFont("true", u"Rayo T\u00E9st");
    const auto write = [&folder](const char* name, const std::string& bytes) {
        RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / name).string()), bytes);
        return (folder / name).string();
    };
    TinyPdf::PdfOptions fonts;
    fonts.theme.fontPath = write("regular.ttf", regular);
    fonts.theme.fontBoldPath = write("bold.ttf", bold);
    fonts.theme.fontItalicPath = write("italic.otf", NameOnlyFont("OTTO", u"Rayo T\u00E9st"));   // no TrueType
    fonts.theme.fontBoldItalicPath = write("other.ttf", NameOnlyFont("true", u"Other"));          // another family
    fonts.embedFonts = true;
    const std::string family = "Rayo T\xC3\xA9st";
    bool fontsOk = Built("Text\n", entries, "embedded fonts", fonts);
    const std::string& table = Part(entries, "word/fontTable.xml");
    const size_t key = table.find("w:fontKey=\"");
    fontsOk = fontsOk &&
        Has(Part(entries, "word/styles.xml"), "<w:rFonts w:ascii=\"" + family + "\" w:hAnsi=\"" + family + "\" w:eastAsia=\"" +
            family + "\" w:cs=\"" + family + "\"/>") &&
        Has(table, "<w:font w:name=\"" + family + "\"><w:embedRegular r:id=\"rIdFont1\" w:fontKey=\"{") &&
        Has(table, "<w:embedBold r:id=\"rIdFont2\"") && !Has(table, "embedItalic") && !Has(table, "embedBoldItalic") &&
        key != std::string::npos && Deobfuscated(Part(entries, "word/fonts/font1.odttf"), table.substr(key + 11, 38)) == regular &&
        Part(entries, "word/fonts/font1.odttf") != regular && DocxChecks::Part(entries, "word/fonts/font3.odttf") == nullptr &&
        Has(Part(entries, "word/settings.xml"), "<w:embedTrueTypeFonts/><w:defaultTabStop") &&
        Has(Part(entries, "[Content_Types].xml"), "<Default Extension=\"odttf\" ContentType=\"application/vnd.openxmlformats-"
                                                  "officedocument.obfuscatedFont\"/>");
    // Without --embed-fonts the family alone; a file that is no font leaves Arial.
    fonts.embedFonts = false;
    fontsOk = fontsOk && Built("Text\n", entries, "theme font", fonts) && DocxChecks::Part(entries, "word/fontTable.xml") == nullptr &&
        Has(Part(entries, "word/styles.xml"), "<w:rFonts w:ascii=\"" + family + "\"");
    fonts.theme.fontPath = write("text.ttf", "not a font at all, but long enough to be read as one");
    fonts.embedFonts = true;
    fontsOk = fontsOk && Built("Text\n", entries, "no font", fonts) && DocxChecks::Part(entries, "word/fontTable.xml") == nullptr &&
        Has(Part(entries, "word/styles.xml"), "<w:rFonts w:ascii=\"Arial\"");
    if (!fontsOk) return Fail("a theme's font: its family, its TrueType faces embedded and obfuscated");

    // Header and footer fields, the logo; --page-numbers' {page} where the footer's centre is empty.
    const std::string front = "---\ntitle: The <Title>\nauthor: Ann\ndate: 2025-10-01\nsubject: Sub\n---\n# H\n\nText\n";
    TinyPdf::PdfOptions banded;
    banded.theme.headerLeft = "{title} by {author}";
    banded.theme.headerRight = "{logo}";
    banded.theme.footerCenter = "{page} / {pages} {unknown}";
    banded.theme.logoPath = write("logo.png", epub_tests::DotPng());
    banded.theme.palette.muted = 0x336699;
    TinyPdf::BuildResult result = Entries(front, entries, banded);
    const std::string& header = Part(entries, "word/header1.xml");
    const std::string& footer = Part(entries, "word/footer1.xml");
    bool bandsOk = result.Ok() && result.failedImages == 0 && DocxChecks::Problems(entries).empty() &&
        Has(header, "<w:pStyle w:val=\"Header\"/></w:pPr><w:r><w:t xml:space=\"preserve\">The &lt;Title&gt; by Ann</w:t></w:r>"
                    "<w:r><w:tab/></w:r><w:r><w:tab/></w:r><w:r><w:drawing>") &&
        Has(Part(entries, "word/_rels/header1.xml.rels"), "Target=\"media/image1.png\"") &&
        Has(footer, "<w:r><w:tab/></w:r><w:fldSimple w:instr=\" PAGE \"><w:r><w:t>1</w:t></w:r></w:fldSimple><w:r><w:t "
                    "xml:space=\"preserve\"> / </w:t></w:r><w:fldSimple w:instr=\" NUMPAGES \">") &&
        Has(footer, "{unknown}</w:t>") &&
        Has(Part(entries, "word/document.xml"), "<w:sectPr><w:headerReference w:type=\"default\" r:id=\"rIdHeader\"/>"
                                                "<w:footerReference w:type=\"default\" r:id=\"rIdFooter\"/><w:pgSz") &&
        Has(Part(entries, "word/styles.xml"), "<w:tab w:val=\"center\" w:pos=\"4870\"/><w:tab w:val=\"right\" w:pos=\"9740\"/>"
                                              "</w:tabs></w:pPr><w:rPr><w:color w:val=\"336699\"/>");
    banded.theme.footerCenter.clear();
    banded.theme.headerRight = "{logo}";
    banded.pageNumbers = true;
    bandsOk = bandsOk && Built(front, entries, "page numbers in a band", banded) &&
        Has(Part(entries, "word/footer1.xml"), "<w:pStyle w:val=\"Footer\"/></w:pPr><w:r><w:tab/></w:r><w:fldSimple w:instr=\" PAGE \">");
    // A field's text stops where the PDF's line would: thousands of {title} under a long title.
    TinyPdf::PdfOptions flood;
    for (int k = 0; k < 10000; k++) flood.theme.headerCenter += "{title}{page}";
    bandsOk = bandsOk && Built("# " + std::string(1000, 'x') + "\n", entries, "a field's limit", flood) &&
        Part(entries, "word/header1.xml").size() < 20000;
    if (!bandsOk) return Fail("a theme's header and footer");

    // The cover: its own section before the text, pages numbered after it; a logo that cannot be
    // read counts as a failed image, as in the PDF.
    TinyPdf::PdfOptions covered = banded;
    covered.theme.cover = true;
    covered.theme.footerCenter = "{page} of {pages}";
    bool coverOk = Built(front, entries, "cover", covered);
    const std::string& document = Part(entries, "word/document.xml");
    const size_t coverSection = document.find("<w:sectPr><w:pgSz");
    coverOk = coverOk && epub_tests::Occurrences(document, "<w:sectPr>") == 2 && coverSection != std::string::npos &&
        coverSection < document.find("<w:t>H</w:t>") && document.find("<w:pStyle w:val=\"Title\"/>") < coverSection &&
        Has(document, "The &lt;Title&gt;</w:t>") && Has(document, ">Sub</w:t>") && Has(document, "<w:framePr w:w=\"9740\"") &&
        Has(document, "<w:pgNumType w:start=\"1\"/></w:sectPr></w:body>") &&
        // LibreOffice shows the result of a field it does not compute: one that it does.
        Has(Part(entries, "word/footer1.xml"), "<w:fldSimple w:instr=\" SECTIONPAGES \"><w:fldSimple w:instr=\" PAGEREF _end \">") &&
        Has(document, "<w:bookmarkEnd w:id=\"2\"/><w:sectPr>") &&
        epub_tests::Occurrences(document, "<w:drawing>") == 1;
    covered.theme.logoPath = (folder / "no such logo.png").string();
    result = Entries(front, entries, covered);
    coverOk = coverOk && result.Ok() && result.failedImages == 1 && DocxChecks::Problems(entries).empty() &&
        !Has(Part(entries, "word/document.xml"), "<w:drawing>") && !Has(Part(entries, "word/header1.xml"), "<w:drawing>");
    // A book's cover holds its title: no title page besides it.
    TinyPdf::Book book;
    book.title = "Book";
    book.chapters.push_back({ "a.md", "A", "# A\n\nText\n", 0, false });
    TinyPdf::PdfOptions bookCover;
    bookCover.theme.cover = true;
    coverOk = coverOk && TinyPdf::Internal::BuildBookDocxEntries(book, bookCover, entries).Ok() && DocxChecks::Problems(entries).empty() &&
        epub_tests::Occurrences(Part(entries, "word/document.xml"), "<w:pStyle w:val=\"Title\"/>") == 1;
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    if (!coverOk) return Fail("a theme's cover");
    return true;
}

// ---- SVG pictures -------------------------------------------------------------------------------
// A PNG of the given rows (each its filter byte, then its samples), chunks in order.
std::string MakePng(uint32_t width, uint32_t height, uint8_t depth, uint8_t color, const std::string& rows,
                    const std::string& palette = std::string(), const std::string& alpha = std::string(),
                    uint8_t interlace = 0) {
    const auto be32 = [](std::string& out, uint32_t value) {
        for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>(value >> shift & 0xFF);
    };
    const auto chunk = [&](std::string& png, const char* type, const std::string& data) {
        be32(png, static_cast<uint32_t>(data.size()));
        const std::string body = std::string(type, 4) + data;
        png += body;
        be32(png, RayoMd::Crc32(reinterpret_cast<const uint8_t*>(body.data()), body.size()));
    };
    std::string header;
    be32(header, width);
    be32(header, height);
    header += static_cast<char>(depth);
    header += static_cast<char>(color);
    header += std::string(2, '\0');
    header += static_cast<char>(interlace);
    RayoMd::Flate::Scratch scratch;
    std::string zlib(RayoMd::Flate::ZlibBound(rows.size()), '\0');
    zlib.resize(RayoMd::Flate::ZlibCompress(rows, reinterpret_cast<uint8_t*>(&zlib[0]), scratch));
    std::string png("\x89PNG\r\n\x1A\n", 8);
    chunk(png, "IHDR", header);
    if (!palette.empty()) chunk(png, "PLTE", palette);
    if (!alpha.empty()) chunk(png, "tRNS", alpha);
    chunk(png, "IDAT", zlib);
    chunk(png, "IEND", std::string());
    return png;
}

bool CheckPngCodec() {
    using RayoMd::Raster::Image;
    // The writer and the decoder: opaque pixels as RGB, translucent ones as RGBA, both back as they
    // were (premultiplied).
    Image image;
    image.width = 3;
    image.height = 2;
    image.pixels = { 0xFFFF0000u, 0xFF00FF00u, 0xFF0000FFu, 0xFFFFFFFFu, 0xFF000000u, 0xFF808080u };
    std::string png;
    Image back;
    uint64_t budget = 100;
    bool ok = TinyPdf::Internal::EncodePngPixels(image, png) && png[25] == 2 &&
        TinyPdf::Internal::DecodePngPixels(png, back, budget) && back.pixels == image.pixels && budget == 94 && back.opaque;
    image.pixels[1] = 0x80800000u;   // red at half opacity
    image.pixels[2] = 0;
    ok = ok && TinyPdf::Internal::EncodePngPixels(image, png) && png[25] == 6 &&
        TinyPdf::Internal::DecodePngPixels(png, back, budget) && back.pixels == image.pixels && !back.opaque;
    if (!ok) return Fail("PNG writer and decoder: a round trip");
    // Clear rows and rows that repeat the one above skip the filter heuristic, and clear 16-pixel
    // chunks of other rows are left out of it: the stream must hold the rows the heuristic writes,
    // from pixels unpremultiplied by division.
    {
        constexpr size_t width = 70;
        std::vector<uint32_t> clear(width, 0), first(width), second(width), edges(width), sparse(width, 0),
            shifted(width, 0);
        for (size_t k = 0; k < width; k++) {
            first[k] = k % 5 == 0 ? 0u : k % 5 == 1 ? 0xFF123456u : k % 5 == 2 ? 0x80402010u : 0xFFFFFFFFu;
            const uint32_t alpha = 1 + static_cast<uint32_t>(k * 7 % 254);
            edges[k] = alpha << 24 | (alpha / 2) << 16 | (alpha / 3) << 8 | alpha;
        }
        for (size_t k = 0; k < width; k++) second[k] = first[(k + 1) % width];
        // Pixels in a few runs, whose ends fall inside, at and just past chunk bounds.
        for (size_t k : { 0, 1, 2, 15, 16, 17, 31, 47, 48, 66, 69 }) sparse[k] = edges[k];
        for (size_t k = 30; k < 40; k++) shifted[k] = first[k] | 0x01000000u;
        const std::vector<const std::vector<uint32_t>*> order = { &clear, &clear, &first, &first, &clear, &first,
            &second, &second, &second, &clear, &clear, &edges, &edges, &first, &sparse, &shifted, &sparse, &clear,
            &shifted, &sparse, &sparse, &edges };
        image.width = static_cast<int>(width);
        image.height = static_cast<int>(order.size());
        image.pixels.clear();
        for (const auto* row : order) image.pixels.insert(image.pixels.end(), row->begin(), row->end());
        std::string expected;
        std::vector<uint8_t> up(width * 4, 0), row(width * 4), line(width * 4);
        for (const auto* source : order) {
            for (size_t k = 0; k < width; k++) {
                const uint32_t pixel = (*source)[k], alpha = pixel >> 24;
                for (int channel = 0; channel < 3; channel++) {
                    const uint32_t value = pixel >> (16 - 8 * channel) & 0xFF;
                    row[4 * k + channel] = static_cast<uint8_t>(
                        alpha == 0 || alpha == 255 ? value : std::min<uint32_t>(255, (value * 255 + alpha / 2) / alpha));
                }
                row[4 * k + 3] = static_cast<uint8_t>(alpha);
            }
            const int filter = TinyPdf::Internal::ChoosePngFilterScalar(row.data(), up.data(), row.size(), 4);
            TinyPdf::Internal::FilterPngRowScalar(filter, row.data(), up.data(), row.size(), 4, line.data());
            expected += static_cast<char>(filter);
            expected.append(reinterpret_cast<const char*>(line.data()), line.size());
            up = row;
        }
        const char* const what = "PNG writer: clear and repeated rows as the filter heuristic writes them";
        if (!TinyPdf::Internal::EncodePngPixels(image, png) || png.size() < 45 || png.compare(37, 4, "IDAT") != 0)
            return Fail(what);
        const auto* const bytes = reinterpret_cast<const uint8_t*>(png.data());
        const size_t length = size_t(bytes[33]) << 24 | size_t(bytes[34]) << 16 | size_t(bytes[35]) << 8 | bytes[36];
        if (!Inflates(std::string_view(png).substr(41, length), expected)) return Fail(what);
    }
    // Palettes of 1 bit with transparency, 16-bit grey with a transparent key, 16-bit RGBA.
    const std::string palette("\xFF\x00\x00\x00\x00\xFF", 6);
    const std::string bits = MakePng(3, 1, 1, 3, std::string("\x00\xA0", 2), palette, std::string("\xFF\x00", 2));
    budget = 100;
    ok = TinyPdf::Internal::DecodePngPixels(bits, back, budget) && back.width == 3 &&
        back.pixels == RayoMd::Raster::PixelVector{ 0u, 0xFFFF0000u, 0u };
    const std::string grey16 = MakePng(2, 1, 16, 0, std::string("\x00\x12\x34\xFF\xFF", 5), std::string(), std::string("\x12\x34", 2));
    ok = ok && TinyPdf::Internal::DecodePngPixels(grey16, back, budget) && back.pixels == RayoMd::Raster::PixelVector{ 0u, 0xFFFFFFFFu };
    const std::string rgba16 = MakePng(1, 1, 16, 6, std::string("\x00\xFF\x00\x80\x00\x00\x00\xFF\xFF", 9));
    ok = ok && TinyPdf::Internal::DecodePngPixels(rgba16, back, budget) && back.pixels == RayoMd::Raster::PixelVector{ 0xFFFF8000u };
    if (!ok) return Fail("PNG decoder: palettes, 16-bit grey with a key, 16-bit RGBA");
    // Refused: interlacing, a palette index past the palette, a stream cut short, past the budget.
    budget = 100;
    ok = !TinyPdf::Internal::DecodePngPixels(MakePng(1, 1, 8, 2, std::string(4, '\0'), std::string(), std::string(), 1), back, budget) &&
        !TinyPdf::Internal::DecodePngPixels(MakePng(1, 1, 8, 3, std::string("\x00\x05", 2), palette), back, budget) &&
        !TinyPdf::Internal::DecodePngPixels(MakePng(2, 2, 8, 2, std::string(7, '\0')), back, budget);
    uint64_t small = 3;
    ok = ok && !TinyPdf::Internal::DecodePngPixels(MakePng(2, 2, 8, 2, std::string(14, '\0')), back, small) && small == 3;
    if (!ok) return Fail("PNG decoder: what it refuses");
    return true;
}

// The pixel (x, y) of a PNG, premultiplied; 0 when it does not decode.
uint32_t PngPixel(const std::string& png, int x, int y, int* width = nullptr, int* height = nullptr) {
    RayoMd::Raster::Image image;
    uint64_t budget = uint64_t(1) << 26;
    if (!TinyPdf::Internal::DecodePngPixels(png, image, budget) || x >= image.width || y >= image.height) return 0;
    if (width != nullptr) *width = image.width;
    if (height != nullptr) *height = image.height;
    return image.pixels[static_cast<size_t>(y) * image.width + x];
}

// The vector kernels against the references, on random bytes and cells (their arithmetic wraps
// alike for any value), at every length to 70 and four alignments.
bool CheckRasterKernels() {
    const RayoMd::Raster::Kernels& vector = RayoMd::Raster::ActiveKernels();
    const RayoMd::Raster::Kernels& scalar = RayoMd::Raster::ScalarKernels();
    uint64_t state = 0x9E3779B97F4A7C15ull;
    const auto next = [&state] {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<uint32_t>(state >> 32);
    };
    const auto coverage = [&next](uint8_t* out, size_t n) {
        for (size_t i = 0; i < n; i++) {
            const uint32_t pick = next();
            out[i] = (pick & 3) == 0 ? 0 : (pick & 3) == 1 ? 255 : static_cast<uint8_t>(pick >> 8);
        }
        if (n >= 8 && (next() & 1)) std::fill(out, out + 8, uint8_t(0));   // a step of no coverage
    };
    std::vector<uint32_t> a(80), b(80), src(80);
    std::vector<uint8_t> cov(80), alphaA(80), alphaB(80);
    std::vector<int32_t> cellsA(160), cellsB(160);
    for (size_t n = 0; n <= 70; n++) {
        for (size_t offset = 0; offset < 4; offset++) {
            for (uint32_t& p : a) p = next();
            b = a;
            for (uint32_t& p : src) p = next();
            coverage(cov.data() + offset, n);
            const uint32_t color = next();
            vector.blendSolid(a.data() + offset, cov.data() + offset, n, color);
            scalar.blendSolid(b.data() + offset, cov.data() + offset, n, color);
            if (a != b) return Fail(std::string("raster kernels: ") + vector.isa + " blendSolid");
            vector.blendSpan(a.data() + offset, src.data() + offset, cov.data() + offset, n);
            scalar.blendSpan(b.data() + offset, src.data() + offset, cov.data() + offset, n);
            if (a != b) return Fail(std::string("raster kernels: ") + vector.isa + " blendSpan");
            const size_t w = n / 4, h = 4;   // a 4-row mask with rows w apart, over rows 9 pixels apart
            vector.blendMask(a.data() + offset, 9, cov.data(), w, w, h, color);
            scalar.blendMask(b.data() + offset, 9, cov.data(), w, w, h, color);
            if (a != b) return Fail(std::string("raster kernels: ") + vector.isa + " blendMask");
            std::vector<int32_t> xs(n);
            std::vector<uint32_t> ws(n);
            for (size_t i = 0; i < n; i++) {
                const uint32_t w1 = next() % 257;
                xs[i] = static_cast<int32_t>(next() % 79);
                ws[i] = (256 - w1) | w1 << 16;
            }
            const uint32_t wy1 = next() & 255;
            std::vector<uint32_t> sampledA(n + 1, 5), sampledB(n + 1, 5);
            vector.bilinearRow(a.data(), src.data(), wy1, xs.data(), ws.data(), n, sampledA.data());
            scalar.bilinearRow(a.data(), src.data(), wy1, xs.data(), ws.data(), n, sampledB.data());
            if (sampledA != sampledB) return Fail(std::string("raster kernels: ") + vector.isa + " bilinearRow");
            for (uint32_t evenOdd = 0; evenOdd < 2; evenOdd++) {
                // Covers and areas as a path makes them, and any 32-bit value.
                const bool wide = next() & 1;
                for (int32_t& cell : cellsA) {
                    const uint32_t value = next();
                    cell = wide ? static_cast<int32_t>(value) : static_cast<int32_t>(value % 262145) - 131072;
                }
                cellsB = cellsA;
                alphaA.assign(80, 7);
                alphaB.assign(80, 7);
                const uint32_t anyA = vector.accumulateRow(cellsA.data() + 2 * offset, alphaA.data() + offset, n, evenOdd);
                const uint32_t anyB = scalar.accumulateRow(cellsB.data() + 2 * offset, alphaB.data() + offset, n, evenOdd);
                if ((anyA != 0) != (anyB != 0) || alphaA != alphaB || cellsA != cellsB)
                    return Fail(std::string("raster kernels: ") + vector.isa + " accumulateRow");
            }
        }
    }
    return true;
}

bool CheckFormRaster() {
    if (!CheckRasterKernels()) return false;
    // A form drawn at two pixels a point: fills, a clip, an opacity, a dashed stroke, a gradient.
    TinyPdf::PdfOptions options;
    TinyPdf::Internal::FormRasterizer rasterizer(options);
    rasterizer.Host();
    TinyPdf::Internal::SvgForm form;
    form.width = 10;
    form.height = 10;
    form.content = "1 0 0 rg\n0 0 10 10 re\nf\nq\n0 0 5 10 re\nW n\n0 0 1 rg\n/GS1 gs\n0 0 10 10 re\nf\nQ\n";
    form.extGStates = "/GS1 << /ca 0.5 >>\n";
    std::string png;
    int width = 0, height = 0;
    if (!rasterizer.Draw(form, 2.0, png) || PngPixel(png, 2, 10, &width, &height) != 0xFF7F0080u || width != 20 ||
        height != 20 || PngPixel(png, 15, 10) != 0xFFFF0000u) {
        return Fail("a form's fill, clip and opacity at two pixels a point");
    }
    // An axial gradient from red to blue across the form, through a clip of its top half.
    form.content = "q\n0 5 10 5 re\nW n\n1 0 0 1 0 0 cm\n/Sh1 sh\nQ\n";
    form.shadings = "/Sh1 << /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 10 0] /Extend [true true] /Function "
                    "<< /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >>\n";
    form.extGStates.clear();
    if (!rasterizer.Draw(form, 2.0, png)) return Fail("a gradient");
    const uint32_t left = PngPixel(png, 0, 2), right = PngPixel(png, 19, 2);
    if ((left >> 16 & 0xFF) < 0xE0 || (left & 0xFF) > 0x20 || (right & 0xFF) < 0xE0 || (right >> 16 & 0xFF) > 0x20 ||
        PngPixel(png, 10, 15) != 0) {
        return Fail("a gradient: red to blue, the clip's bottom half left transparent");
    }
    // A picture wider than 16,384 pixels is drawn smaller.
    form.content = "0 0 0 rg\n0 0 10 10 re\nf\n";
    form.width = 100000;
    form.height = 1;
    if (!rasterizer.Draw(form, 2.0, png) || (PngPixel(png, 0, 0, &width, &height), width != 16384 || height != 1))
        return Fail("a picture past 16,384 pixels wide drawn smaller");
    // Drawn whole or not at all: a form of 2^21 operators, the limit, is no picture.
    form.width = form.height = 10;
    form.content.clear();
    for (int k = 0; k < (1 << 21) - 1; k++) form.content += "n\n";
    const bool below = rasterizer.Draw(form, 1.0, png);
    form.content += "n\n";
    if (!below || rasterizer.Draw(form, 1.0, png)) return Fail("a form of 2^21 operators is no picture");
    return true;
}

bool CheckDocxSvg() {
    std::vector<PackageEntry> entries;
    // A diagram: its SVG and the PNG beside it, which the blip names; one pair for the same source.
    const std::string diagram = "```mermaid\nflowchart LR\n  A[One] --> B[Two]\n```\n";
    if (!Built(diagram + "\n" + diagram, entries, "diagrams")) return false;
    const std::string& document = Part(entries, "word/document.xml");
    const std::string& svg = Part(entries, "word/media/image1.svg");
    const std::string& png = Part(entries, "word/media/image2.png");
    int width = 0;
    PngPixel(png, 0, 0, &width);
    const size_t extent = document.find("<wp:extent cx=\"");
    const long long cx = extent == std::string::npos ? 0 : std::stoll(document.substr(extent + 15));
    if (svg.rfind("<svg font-family=\"Helvetica, Arial, sans-serif\"", 0) != 0 ||
        DocxChecks::Part(entries, "word/media/image3.svg") != nullptr || width < 10 ||
        std::llabs(static_cast<long long>(width) * 12700 / 2 - cx) > 12700 ||
        epub_tests::Occurrences(document, "<asvg:svgBlip xmlns:asvg=\"http://schemas.microsoft.com/office/drawing/2016/SVG/main\" "
                                          "r:embed=\"rId2\"/>") != 2 ||
        !Has(document, "B[Two]\"") ||
        !Has(Part(entries, "[Content_Types].xml"), "<Default Extension=\"svg\" ContentType=\"image/svg+xml\"/>"))
        return Fail("a diagram as an SVG with its PNG");
    // Built again in the process: the kept picture, the same package, nothing drawn.
    const std::string firstPng = png, firstDocument = document;
    const uint64_t drawn = TinyPdf::Internal::FormRasterizer::DrawnPictures();
    if (!Built(diagram + "\n" + diagram, entries, "diagrams again")) return false;
    if (Part(entries, "word/media/image2.png") != firstPng || Part(entries, "word/document.xml") != firstDocument ||
        TinyPdf::Internal::FormRasterizer::DrawnPictures() != drawn) {
        return Fail("a diagram built again: the kept picture, nothing drawn");
    }
    // --black-text: every pixel of the PNG grey; a diagram that cannot be drawn is code.
    TinyPdf::PdfOptions black;
    black.blackText = true;
    if (!Built("```mermaid\npie title T\n  \"A\" : 2\n  \"B\" : 1\n```\n\n```mermaid\nnot a diagram\n```\n", entries, "black", black))
        return false;
    RayoMd::Raster::Image pixels;
    uint64_t budget = uint64_t(1) << 26;
    if (!TinyPdf::Internal::DecodePngPixels(Part(entries, "word/media/image2.png"), pixels, budget)) return Fail("black: PNG");
    for (const uint32_t pixel : pixels.pixels) {
        if ((pixel >> 16 & 0xFF) != (pixel & 0xFF) || (pixel >> 8 & 0xFF) != (pixel & 0xFF)) return Fail("--black-text: a PNG of greys");
    }
    if (!Has(Part(entries, "word/document.xml"), ">not a diagram</w:t>")) return Fail("a diagram that cannot be drawn is code");

    // SVG images: drawn with their data: images; one the converter refuses is its alt text.
    const fs::path folder = epub_tests::TempFolder();
    TinyPdf::PdfOptions local;
    local.sourcePath = (folder / "doc.md").string();
    std::string red = MakePng(1, 1, 8, 2, std::string("\x00\xFF\x00\x00", 4));
    std::string base64;
    static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t at = 0; at < red.size(); at += 3) {
        const uint32_t chunk = static_cast<uint8_t>(red[at]) << 16 | (at + 1 < red.size() ? static_cast<uint8_t>(red[at + 1]) << 8 : 0) |
                               (at + 2 < red.size() ? static_cast<uint8_t>(red[at + 2]) : 0);
        base64 += kDigits[chunk >> 18 & 63];
        base64 += kDigits[chunk >> 12 & 63];
        base64 += at + 1 < red.size() ? kDigits[chunk >> 6 & 63] : '=';
        base64 += at + 2 < red.size() ? kDigits[chunk & 63] : '=';
    }
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "pic.svg").string()),
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"20\"><rect width=\"20\" height=\"20\" fill=\"#0000ff\"/>"
        "<image x=\"20\" width=\"20\" height=\"20\" href=\"data:image/png;base64," + base64 + "\"/></svg>");
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "script.svg").string()),
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10\" height=\"10\"><script>alert(1)</script></svg>");
    // Drawn as the PDF draws it, its prefix bound to no namespace: its PNG alone.
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "loose.svg").string()),
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10\" height=\"10\"><x:meta/><rect width=\"10\" height=\"10\"/></svg>");
    const TinyPdf::BuildResult result = Entries("![pic](pic.svg)\n\n![refused](script.svg)\n\n![loose](loose.svg)\n", entries, local);
    const std::string& picture = Part(entries, "word/media/image2.png");
    const bool imagesOk = result.Ok() && result.failedImages == 1 && DocxChecks::Problems(entries).empty() &&
        PngPixel(picture, 10, 20) == 0xFF0000FFu && PngPixel(picture, 45, 20) == 0xFFFF0000u &&
        Has(Part(entries, "word/document.xml"), "<wp:extent cx=\"381000\" cy=\"190500\"/>") &&
        Has(Part(entries, "word/document.xml"), "<w:t>refused</w:t>") &&
        PngPixel(Part(entries, "word/media/image3.png"), 5, 5) == 0xFF000000u &&
        DocxChecks::Part(entries, "word/media/image4.svg") == nullptr &&
        epub_tests::Occurrences(Part(entries, "word/document.xml"), "<asvg:svgBlip") == 1;
    // An SVG logo in the header: the header's relationships name both parts.
    TinyPdf::PdfOptions logo;
    logo.theme.logoPath = (folder / "pic.svg").string();
    logo.theme.headerLeft = "{logo}";
    const bool logoOk = Built("Text\n", entries, "SVG logo", logo) && Has(Part(entries, "word/header1.xml"), "<asvg:svgBlip") &&
        epub_tests::Occurrences(Part(entries, "word/_rels/header1.xml.rels"), "<Relationship ") == 2;
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    if (!imagesOk) return Fail("an SVG image: its PNG with its data: image; a refused one its alt text");
    if (!logoOk) return Fail("an SVG logo");
    return true;
}

// A large document's body deflated while it is written (EntryStream, on a helper where the process
// has a second CPU, else on its own thread) zips to the bytes the plain packing gives; so does one no helper took, packed
// when the package asks for it; an abandoned stream lets its helper go.
bool CheckDocxStream() {
    std::string markdown;
    for (int k = 0; k < 3000; k++) {
        markdown += "## Part " + std::to_string(k) + "\n\nText with a [link](https://example.org/" + std::to_string(k % 50) +
                    ") and *style* " + std::string(static_cast<size_t>(k % 7), 'x') + ".\n\n";
    }
    const auto zipped = [](std::vector<PackageEntry>& entries, std::string& zip) {
        RayoMd::File::Pieces whole(zip);
        return TinyPdf::Internal::ZipPackage(TinyPdf::BuildResult(), entries, whole, nullptr).Ok();
    };
    std::vector<PackageEntry> entries;
    if (!Built(markdown, entries, "a body deflated while written")) return false;
    if (entries[2].stream == nullptr) return Fail("a large body's stream");
    std::vector<PackageEntry> plain;
    for (const PackageEntry& entry : entries) {
        plain.emplace_back(entry.name, entry.Bytes(), entry.deflate, entry.shared);
        plain.back().known = entry.known;
    }
    std::string streamedZip, plainZip;
    if (!zipped(entries, streamedZip) || !zipped(plain, plainZip) || streamedZip != plainZip)
        return Fail("a body deflated while written differs from one deflated after");
    if (!TinyPdf::BuildDocx(markdown, TinyPdf::PdfOptions(), streamedZip).Ok() || streamedZip != plainZip)
        return Fail("a body deflated and forgotten while written");
    if (RayoMd::Thread::UsableCpus() < 2) return true;

    // Every helper busy: the stream waits in the queue, and the package packs it itself.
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
    bool held = Built(markdown, entries, "a stream no helper took") && entries[2].stream != nullptr;
    std::string queuedZip;
    held = held && zipped(entries, queuedZip) && queuedZip == plainZip;
    {
        std::lock_guard<std::mutex> lock(hold.gate);
        hold.open = true;
    }
    hold.opened.notify_all();
    TinyPdf::Internal::LeaveHelpers(hold);
    if (!held) return Fail("a stream no helper took");

    // Abandoned half-way, with its helper waiting for more; what an offer leaves the builder.
    std::unique_ptr<TinyPdf::Internal::EntryStream> abandoned = TinyPdf::Internal::EntryStream::Start(size_t(1) << 20, nullptr, false);
    if (!abandoned) return Fail("a second stream");
    std::string written(size_t(100) << 10, 'a');
    written += "0123456789abcdef";
    abandoned->Offer(written);
    if (written != "0123456789abcdef" || abandoned->Size() != (size_t(100) << 10)) return Fail("an offer keeps the last bytes");
    abandoned.reset();
    return true;
}

// ---- looks --------------------------------------------------------------------------------------
// The paragraphs of `document` that hold text, each its properties and, after a '|', its text, a formula as "#".
std::vector<std::string> Paragraphs(const std::string& document) {
    std::vector<std::string> paragraphs;
    for (size_t at = document.find("<w:p>"); at != std::string::npos; at = document.find("<w:p>", at + 1)) {
        const std::string whole = document.substr(at + 5, document.find("</w:p>", at) - at - 5);
        const size_t end = whole.find("</w:pPr>");
        std::string text = end == std::string::npos ? "|" : whole.substr(0, end) + "|";
        for (size_t tag = 0; (tag = whole.find('<', tag)) != std::string::npos; tag++) {
            const size_t close = whole.find('>', tag);
            if (whole.compare(tag, 5, "<w:t>") == 0 || whole.compare(tag, 5, "<w:t ") == 0)
                text += whole.substr(close + 1, whole.find('<', close) - close - 1);
            else if (whole.compare(tag, 5, "<w:br") == 0) text += "/";
            else if (whole.compare(tag, 9, "<m:oMath>") == 0) text += "#";
        }
        paragraphs.push_back(text);
    }
    return paragraphs;
}
// The texts of those paragraphs, one after the other.
std::string Texts(const std::string& document) {
    std::string texts;
    for (const std::string& paragraph : Paragraphs(document)) texts += paragraph.substr(paragraph.find('|')) ;
    return texts;
}
// The numbers of `attribute` on the elements `element`.
std::vector<int> Numbers(const std::string& xml, std::string_view element, std::string_view attribute) {
    std::vector<int> numbers;
    for (const std::string& value : DocxChecks::ElementValues(xml, element, attribute)) numbers.push_back(std::atoi(value.c_str()));
    return numbers;
}

bool CheckDocxLooks() {
    std::vector<PackageEntry> entries;
    // Columns by their content, no row cut by a page; a quote's box may be.
    if (!Built("| Name | What it does | Size |\n|---|---|---|\n| a | A sentence that goes on for so long that no line of the table has room "
               "for it, whatever it takes from the others, and on | 1,480 KB |\n\n> - item\n",
               entries, "columns"))
        return false;
    const std::string table = Part(entries, "word/document.xml");
    const std::vector<int> columns = Numbers(table, "w:gridCol", "w:w");
    if (columns.size() != 4 || columns[1] < 3 * columns[0] || columns[1] < 3 * columns[2] || columns[2] < 980 ||
        epub_tests::Occurrences(table, "<w:cantSplit/>") != 2 || epub_tests::Occurrences(table, "<w:tr>") != 3)
        return Fail("columns by their content, rows on one page");

    // A display formula in a sentence has a paragraph of its own, without space around it; what follows it in
    // an item has no number, and nothing follows one at the end.
    if (!Built("Before $$x$$ after\nit.<br>$$y$$\n\n3. item $$z$$ and $$w$$ m\n4. $$v$$ first\n", entries, "sentences"))
        return false;
    const std::vector<std::string> cut = Paragraphs(Part(entries, "word/document.xml"));
    const char* const pieces[] = { "|Before ", "|#", "|after it.", "|#", "|item ", "|#", "|and ", "|#", "|m", "|# first" };
    if (cut.size() != 10) return Fail("the paragraphs of a sentence with display formulas: " + Texts(Part(entries, "word/document.xml")));
    for (size_t k = 0; k < cut.size(); k++) {
        const bool goesOn = k != 3 && k != 8 && k != 9, numbered = k == 4 || k == 9;
        if (!Has(cut[k], pieces[k]) || Has(cut[k], "<w:spacing w:after=\"0\"/>") != goesOn || Has(cut[k], "<w:numPr>") != numbered ||
            Has(cut[k], "<w:ind w:left=\"720\"/>") != (k > 4 && k < 9))
            return Fail("a sentence with a display formula: " + cut[k]);
    }

    // White space as Markdown's readers show it: one blank, none at a line's start; code keeps its own.
    if (!Built("a\tb   c **d**  e&#32;&#32;f `g  h`<br>  i\n\n| j   k | x |\n|---|---|\n\n# l\t m\n\n```\nn\to  p\n```\n", entries, "white space") ||
        Texts(Part(entries, "word/document.xml")) != "|a b c d e f g  h/i|j k|x|l m|no  p" ||
        epub_tests::Occurrences(Part(entries, "word/document.xml"), "<w:tab/>") != 1)
        return Fail("white space in text: " + Texts(Part(entries, "word/document.xml")));

    // A quote of paragraphs and one in a box: the bar and the text at the same places, padding at the top.
    if (!Built("> one\n\n> two\n\n> # three\n>\n> - four\n\nfive\n", entries, "quotes")) return false;
    const std::string quotes = Part(entries, "word/document.xml"), styles = Part(entries, "word/styles.xml");
    const std::string quote = Style(styles, "Quote");
    const int left = Numbers(quote, "w:ind", "w:left").at(0);
    const std::vector<int> spaces = Numbers(quote.substr(0, quote.find("</w:pBdr>")), "w:left", "w:space");
    const std::string box = quotes.substr(quotes.find("<w:tbl>"));
    const int indent = Numbers(box, "w:tblInd", "w:w").at(0), margin = Numbers(Style(styles, "QuoteBox"), "w:left", "w:w").at(0);
    if (spaces.empty() || indent != left - spaces[0] * 20 - 45 || indent + margin + 22 != left || !Has(quote, "<w:top w:val=\"single\"") ||
        !Has(quote, "<w:bottom w:val=\"single\""))
        return Fail("a quote's bar and text in both its forms");
    if (!Has(quotes, "<w:t>one</w:t></w:r></w:p><w:p><w:pPr><w:pStyle w:val=\"Gap\"/></w:pPr></w:p>") ||
        !Has(quotes, "<w:pStyle w:val=\"QuoteHeading1\"/><w:spacing w:before=\"0\"/>") ||
        !Has(styles, "<w:basedOn w:val=\"Heading1\"/><w:next w:val=\"QuoteText\"/><w:pPr><w:spacing w:before=\"200\" w:after=\"100\"/><w:outlineLvl "
                     "w:val=\"9\"/></w:pPr><w:rPr><w:sz w:val=\"36\"/>") ||
        !Has(quotes, "</w:tbl><w:p><w:pPr><w:pStyle w:val=\"BodyText\"/><w:spacing w:before=\"100\"/>"))
        return Fail("two quotes in a row, a heading in one, what follows one");

    // Formulas in the text's colour where that is not as good as black.
    TinyPdf::PdfOptions theme;
    const std::string formulas = "$a$ b\n\n# $c$\n\n> $d$ e\n\n| $f$ | g |\n|---|---|\n";
    if (!Built(formulas, entries, "formulas' colours") ||
        DocxChecks::ElementValues(Part(entries, "word/document.xml"), "w:color", "w:val") != std::vector<std::string>{ "2E383F" })
        return Fail("only a quote's formula is not black");
    theme.theme.palette.fg = 0x1F2A37;
    theme.theme.headingColor = 0x0B3D91;
    if (!Built(formulas, entries, "formulas' colours", theme) || DocxChecks::ElementValues(Part(entries, "word/document.xml"), "w:color", "w:val") !=
            std::vector<std::string>{ "1F2A37", "0B3D91", "2E383F", "1F2A37" } ||
        !Has(Part(entries, "word/document.xml"), "<m:r><w:rPr><w:color w:val=\"1F2A37\"/></w:rPr><m:t>a</m:t></m:r>"))
        return Fail("formulas in a theme's colours");

    // Relative links lead to the files beside the DOCX, a book's from their own folder; the network's do not.
    if (!Built("[a](notes/a%20b.md#part) [b](../b.pdf) [c](//host/share) [d](?q) [e](x&y:z)\n", entries, "relative links") ||
        DocxChecks::ElementValues(Part(entries, "word/_rels/document.xml.rels"), "Relationship", "Target") !=
            std::vector<std::string>{ "styles.xml", "settings.xml", "notes/a%20b.md#part", "../b.pdf", "./x&amp;y:z" } ||
        epub_tests::Occurrences(Part(entries, "word/_rels/document.xml.rels"), "TargetMode=\"External\"") != 3)
        return Fail("relative links");
    TinyPdf::Book book;
    book.directory = "/b";
    book.chapters.push_back({ "# One\n\n[a](a.txt) [b](../c.txt)\n", "/b/sub/one.md", "", 0, false });
    if (!TinyPdf::Internal::BuildBookDocxEntries(book, TinyPdf::PdfOptions(), entries).Ok() || !DocxChecks::Problems(entries).empty() ||
        !Has(Part(entries, "word/_rels/document.xml.rels"), "Target=\"sub/a.txt\"") ||
        !Has(Part(entries, "word/_rels/document.xml.rels"), "Target=\"c.txt\""))
        return Fail("a book's relative links");

    // The page that a cover's {pages} counts to is that of the text's end: LibreOffice finds no bookmark in an endnote.
    theme.theme.cover = true;
    theme.theme.footerRight = "{pages}";
    return (Built("Text[^1].\n\n[^1]: Note.\n", entries, "the end of the notes", theme) &&
            Has(Part(entries, "word/document.xml"), "</w:p><w:bookmarkStart w:id=\"3\" w:name=\"_end\"/><w:bookmarkEnd w:id=\"3\"/><w:sectPr>") &&
            !Has(Part(entries, "word/endnotes.xml"), "w:name=\"_end\"/>")) ||
        Fail("the end of a document with notes");
}

// What keeps blocks apart and together, and what of it styles say.
bool CheckDocxSpaces() {
    std::vector<PackageEntry> entries;
    const auto body = [&](const std::string& markdown, const char* what, const TinyPdf::PdfOptions& options = TinyPdf::PdfOptions()) {
        return Built(markdown, entries, what, options) ? Part(entries, "word/document.xml") : std::string();
    };
    // The paragraph with `text`: its properties.
    const auto properties = [](const std::string& document, const std::string& text) {
        for (const std::string& paragraph : Paragraphs(document)) {
            const size_t bar = paragraph.find('|');
            if (paragraph.substr(bar + 1) == text) return paragraph.substr(0, bar);
        }
        return std::string("none");
    };
    // The space over a heading and that under what is above it, of which Word takes the larger; none at a page's top.
    const std::string headings = body("# a\n\n## b\n\n### c\n\n#### d\n\ntext\n\n### e\n\n```\nf\n```\n\n### g\n\n| h |\n|---|\n\n## i\n\n\\pagebreak\n\n## j\n",
                                      "headings");
    const std::pair<const char*, int> over[] = { { "a", 0 }, { "b", 400 }, { "c", 320 }, { "d", -1 }, { "e", -1 }, { "g", 320 }, { "i", 420 }, { "j", 0 } };
    for (const auto& [text, space] : over) {
        const std::string of = properties(headings, text);
        if (of == "none" || Has(of, "w:before=") != (space >= 0) || (space >= 0 && !Has(of, "w:before=\"" + std::to_string(space) + "\"")))
            return Fail(std::string("the space over heading ") + text + ": " + of);
    }
    const std::string styles = Part(entries, "word/styles.xml");
    if (!Has(Style(styles, "Heading2"), "w:before=\"340\" w:after=\"160\"") || !Has(Style(styles, "Heading3"), "w:before=\"260\" w:after=\"100\""))
        return Fail("the headings' spaces");
    // Two code blocks are two boxes; no line of one stands alone at a page's foot or top; no word is spelled.
    const std::string code = body("```\n1\n2\n3\n4\n```\n\n```\n5\n```\n\n[`l`](#x) `m`\n\n# x\n", "code blocks");
    if (!Has(code, "<w:t>4</w:t></w:r></w:p><w:p><w:pPr><w:pStyle w:val=\"Gap\"/></w:pPr></w:p><w:p>") || !Has(properties(code, "1"), "<w:keepNext/>") ||
        Has(properties(code, "2"), "<w:keepNext/>") || !Has(properties(code, "3"), "<w:keepNext/>") || Has(properties(code, "4"), "<w:keepNext/>") ||
        Has(properties(code, "5"), "<w:keepNext/>") || !Has(Style(styles, "SourceCode"), "<w:noProof/>") ||
        !Has(Style(styles, "VerbatimChar"), "<w:noProof/>") || !Has(code, "<w:noProof/><w:shd "))
        return Fail("code blocks in a row, their lines, no spelling");
    // A table that begins a page does so under a hairline, not a line of text.
    if (!Has(body("a\n\n\\pagebreak\n\n| b |\n|---|\n", "a table at a page's top"),
             "<w:p><w:pPr><w:pStyle w:val=\"Gap\"/><w:pageBreakBefore/></w:pPr></w:p><w:tbl>"))
        return Fail("a table at a page's top");
    // The borders and the header's fill are the style's; a crowded table has smaller text by its styles.
    std::string wide = "|", rule = "|", cells = "|";
    for (int column = 0; column < 12; column++) {
        wide += "September|";
        rule += "--:|";
        cells += "11,204.50|";
    }
    const std::string table = body("| a |\n|---|\n| b |\n\n" + wide + "\n" + rule + "\n" + cells + "\n", "a crowded table");
    if (Has(table, "<w:tblBorders>") || Has(table, "<w:tblCellMar>") || Has(table, "<w:shd ") || !Has(table, "<w:tblStyle w:val=\"Table\"/>") ||
        !Has(table, "<w:tblStyle w:val=\"TableSmallest\"/>") || !Has(table, "<w:pStyle w:val=\"TableHeadingSmallest\"/>") ||
        !Has(table, "<w:pStyle w:val=\"TableTextSmallest\"/>") ||
        !Has(Style(styles, "Table"), "<w:tblStylePr w:type=\"firstRow\"><w:tcPr><w:shd w:val=\"clear\" w:color=\"auto\" w:fill=\"E8EDF2\"/>") ||
        !Has(Style(styles, "TableTextSmallest"), "<w:sz w:val=\"14\"/>"))
        return Fail("tables by their styles");
    // An alert of paragraphs: its style, its title on its text.
    const std::string alert = body("> [!NOTE]\n> a\n", "an alert");
    if (!Has(properties(alert, "Note"), "<w:pStyle w:val=\"AlertNote\"/><w:keepNext/><w:spacing w:after=\"0\"/>") ||
        properties(alert, "a") != "<w:pPr><w:pStyle w:val=\"AlertNote\"/>" || !Has(alert, "<w:rStyle w:val=\"AlertNoteTitle\"/>") ||
        !Has(Style(styles, "AlertNote"), "<w:basedOn w:val=\"Quote\"/>") || !Has(Style(styles, "AlertNote"), "w:sz=\"18\" w:space=\"8\" w:color=\"0A69D9\""))
        return Fail("an alert by its style: " + properties(alert, "a"));
    // Lists: numbers of three digits with their blank, what is in them beside their text; code's box at the text's edge.
    const std::string lists = body("99. a\n100. b\n\n     - c\n\n     d\n\ntext\n\n1. e\n\n   ```\n   f\n   ```\n", "lists");
    const std::string numbering = Part(entries, "word/numbering.xml");
    const std::vector<int> hanging = Numbers(numbering.substr(numbering.find("<w:num ")), "w:ind", "w:hanging");
    const std::vector<int> left = Numbers(numbering.substr(numbering.find("<w:num ")), "w:ind", "w:left");
    if (hanging.size() != 1 || hanging[0] < 512 || hanging[0] > 515 || left[0] != 360 + hanging[0] ||
        !Has(properties(lists, "c"), "<w:ind w:left=\"" + std::to_string(left[0] + 360) + "\" w:hanging=\"360\"/>") ||
        !Has(properties(lists, "d"), "<w:ind w:left=\"" + std::to_string(left[0]) + "\"/>") || Has(properties(lists, "a"), "<w:ind ") ||
        !Has(properties(lists, "f"), "<w:ind w:left=\"820\"/>"))
        return Fail("a list of wide numbers, a code block in a list");
    // An item that begins with a heading is one; what else it begins with goes with its bullet.
    const std::string firsts = body("- # a\n- ```\n  b\n  ```\n- > c\n", "items without text");
    const std::string heading = properties(firsts, "a");
    size_t kept = 0;
    for (const std::string& paragraph : Paragraphs(firsts)) kept += Has(paragraph, "<w:keepNext/><w:numPr>") && paragraph.back() == '|';
    if (!Has(heading, "<w:pStyle w:val=\"Heading1\"/><w:numPr>") || kept != 2) return Fail("items that begin with other blocks");
    // Notes: the blocks after the first paragraph are set in.
    body("x[^1]\n\n[^1]: a\n\n    b\n\n    - c\n", "a note's blocks");
    const std::string notes = Part(entries, "word/endnotes.xml");
    return (!Has(notes, "<w:ind w:left=\"320\"/></w:pPr><w:bookmarkStart") && Has(properties(notes, "b"), "<w:ind w:left=\"320\"/>") &&
            Has(properties(notes, "c"), "<w:ind w:left=\"1040\" w:hanging=\"360\"/>")) || Fail("the blocks of a note");
}

// East Asian text by the front matter's language, else by its letters.
bool CheckDocxAsian() {
    const std::tuple<const char*, const char*, const char*> cases[] = {
        { "---\nlang: ja\n---\nx\n", "Yu Gothic", "<w:lang w:eastAsia=\"ja\"/>" },
        { "---\nlang: zh-Hant-HK\n---\nx\n", "Microsoft JhengHei", "<w:lang w:eastAsia=\"zh-Hant-HK\"/>" },
        { "---\nlang: en\n---\n\xE6\xBC\xA2\xE5\xAD\x97\n", "Microsoft YaHei", "<w:lang w:val=\"en\" w:eastAsia=\"zh-CN\"/>" },
        { "\xE6\xBC\xA2\xE3\x81\x8B\n", "Yu Gothic", "<w:lang w:eastAsia=\"ja-JP\"/>" },
        { "A long text before it, longer than the 32 bytes read at once \xED\x95\x9C\xEA\xB5\xAD\n", "Malgun Gothic", "<w:lang w:eastAsia=\"ko-KR\"/>" },
        { "Za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 \xE2\x80\x94 \xF0\x9F\x98\x80\n", "", "" },
    };
    for (const auto& [markdown, font, language] : cases) {
        std::vector<PackageEntry> entries;
        if (!Built(markdown, entries, "East Asian text")) return false;
        const std::string& styles = Part(entries, "word/styles.xml");
        const bool asian = *font != 0;
        if (Has(styles, " w:eastAsia=\"" + std::string(font) + "\" w:cs=\"Arial\"/>") != asian || !Has(styles, language) ||
            Has(styles, "w:line=\"311\" w:lineRule=\"atLeast\"") != asian || Has(styles, "w:line=\"282\" w:lineRule=\"auto\"") == asian)
            return Fail(std::string("the font and lines of ") + markdown);
    }
    return true;
}

bool CheckDocx() {
    return CheckDocxBlocks() && CheckDocxLooks() && CheckDocxSpaces() && CheckDocxAsian() && CheckDocxNotes() && CheckDocxContents() && CheckDocxPictures() && CheckDocxPages() &&
        CheckDocxBook() && CheckDocxLimits() && CheckDocxMath() && CheckDocxTheme() && CheckPngCodec() && CheckFormRaster() &&
        CheckDocxSvg() && CheckDocxStream();
}

} // namespace docx_tests
