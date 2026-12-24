// SPDX-License-Identifier: Apache-2.0

// Needs <filesystem>, <iostream>, <string>, <vector>, rayomd/tiny_pdf.h, src/common/file_io.h, src/common/file_pieces.h,
// src/common/text_utils.h, src/core/export_pieces.h, src/core/text_string.h and tests/tagged_checks.h.
// PDF/UA-2 (PdfOptions::pdfua2): every link, bookmark and entry of the contents names the structure element it goes
// to, notes and references name each other, and the file's cross-reference table is right, also with images a build
// would leave to be copied while the file is written. Included inside the anonymous namespace of tests/core_tests.cpp.

namespace tagged_two_tests {

namespace fs = std::filesystem;
using TaggedChecks::npos;
using TaggedChecks::Objects;
using TaggedChecks::References;

bool Fail(const std::string& what) {
    std::cerr << "PDF/UA-2: " << what << "\n";
    return false;
}

// The elements of a type in the order they were opened, which is that of the document but for notes at the foot.
std::vector<int> Elements(const std::vector<std::string>& objects, const std::string& type) {
    std::vector<int> found;
    for (size_t id = 1; id < objects.size(); id++) {
        if (objects[id].rfind("<< /S /" + type + " ", 0) == 0) found.push_back(static_cast<int>(id));
    }
    return found;
}

// The element each link annotation (or bookmark, `key` " /Title ") goes to, in the order of the file.
std::vector<int> Targets(const std::vector<std::string>& objects, const std::string& key) {
    std::vector<int> found;
    for (const std::string& body : objects) {
        if (body.find(key) == npos || body.find("/S /GoTo") == npos) continue;
        const std::vector<int> target = References(body, " /SD ");
        found.push_back(target.empty() ? 0 : target[0]);
    }
    return found;
}

using Ids = std::vector<int>;

Ids RefsOf(const std::vector<std::string>& objects, int element) {
    return References(objects[static_cast<size_t>(element)], " /Ref ");
}

std::string Lines(int count) {
    std::string text;
    for (int line = 0; line < count; line++) text += "line  \n";
    return text;
}

bool CheckTargets() {
    // Two headings of one name and an id on one page, a note referenced twice, each linked to; the contents first.
    const std::string document = "[TOC]\n\n# Top\n\n## Same\n\n## Same\n\n[a](#same-1) [b](#same) [c](#spot) [d](#top)\n\n"
        "One[^n], two[^n].\n\n<a id=\"spot\"></a>\n\n> Quoted\n\n[^n]: The note.\n";
    TinyPdf::PdfOptions options;
    options.pdfua = options.pdfua2 = true;
    for (const bool foot : { false, true }) {
        options.footnotes = foot ? TinyPdf::FootnotePlacement::Page : TinyPdf::FootnotePlacement::End;
        std::string pdf;
        const TinyPdf::BuildResult result = TinyPdf::BuildPdf(document, options, pdf);
        if (result.error == TinyPdf::BuildError::PdfaFontUnavailable) return true;
        const std::vector<std::string> objects = Objects(pdf);
        if (!result.Ok() || objects.empty()) return Fail("a document's objects");
        const Ids h1 = Elements(objects, "H1"), h2 = Elements(objects, "H2"), quotes = Elements(objects, "BlockQuote"),
            notes = Elements(objects, "FENote"), references = Elements(objects, "Reference"), entries = Elements(objects, "TOCI");
        // The contents leave out the only level 1 heading, a title, and have a Reference an entry; the others are the note's.
        if (h1.size() != 1 || h2.size() != 2 || quotes.size() != 1 || notes.size() != 1 || references.size() != 4 ||
            entries.size() != 2) {
            return Fail("a document's elements");
        }
        const Ids headings = { h1[0], h2[0], h2[1] };
        if (Targets(objects, " /Title ") != headings) return Fail("a bookmark's element");
        for (size_t index = 0; index < 2; index++) {
            if (RefsOf(objects, entries[index]) != Ids{ h2[index] }) return Fail("an entry's /Ref");
        }
        const Ids links = Targets(objects, "/Subtype /Link");
        const Ids expected = { h2[0], h2[1], h2[1], h2[0], quotes[0], h1[0], notes[0], notes[0], references[2] };
        if (links != expected) return Fail(foot ? "a link's element, notes at the foot" : "a link's element");
        if (pdf.find(" /Dest [") != npos) return Fail("a destination without an element");
        const Ids both = { references[2], references[3] };
        if (RefsOf(objects, notes[0]) != both || RefsOf(objects, both[0]) != notes || RefsOf(objects, both[1]) != notes) {
            return Fail("a note's /Ref");
        }
        if (const std::string problem = TaggedChecks::Problems(pdf); !problem.empty()) return Fail(problem);
        if (pdf.find("pdfuaid:part=\"2\"") == npos || pdf.rfind("%PDF-2.0\n", 0) != 0) return Fail("the file's claim");
    }
    // An id at the foot of a page, whose block is on the next one.
    options.footnotes = TinyPdf::FootnotePlacement::End;
    for (int lines = 30; lines < 60; lines++) {
        std::string pdf;
        if (!TinyPdf::BuildPdf("[to](#low)\n\n" + Lines(lines) + "\n<a id=\"low\"></a>\n\n## Below\n", options, pdf).Ok()) {
            return Fail("an id at the foot of a page");
        }
        if (const std::string problem = TaggedChecks::Problems(pdf); !problem.empty()) return Fail(problem);
    }
    // A book whose files have the same headings and note numbers.
    TinyPdf::Book book;
    book.title = "Book";
    for (const char* const name : { "one.md", "two.md" }) {
        TinyPdf::BookChapter chapter;
        chapter.path = name;
        chapter.markdown = std::string("# Name\n\n## Part\n\n[x](") + (name[0] == 'o' ? "two.md" : "one.md") +
            "#part) [y](#part) [z](two.md) and[^1].\n\n[^1]: Note.\n";
        book.chapters.push_back(chapter);
    }
    std::string pdf;
    if (!TinyPdf::BuildBookPdf(book, options, pdf).Ok()) return Fail("a book");
    const std::vector<std::string> objects = Objects(pdf);
    const Ids h2 = Elements(objects, "H2"), h1 = Elements(objects, "H1"), notes = Elements(objects, "FENote"),
        references = Elements(objects, "Reference");
    if (h2.size() != 2 || h1.size() != 3 || notes.size() != 2 || references.size() != 2) return Fail("a book's elements");
    const Ids expected = { h2[1], h2[0], h1[2], notes[0], references[0], h2[0], h2[1], h1[2], notes[1], references[1] };
    if (Targets(objects, "/Subtype /Link") != expected) return Fail("a link's element in a book");
    // PDF/UA-1 has none of it.
    options.pdfua2 = false;
    if (!TinyPdf::BuildPdf(document, options, pdf).Ok() || pdf.find("/SD [") != npos || pdf.find(" /Ref [") != npos ||
        pdf.find("/Namespaces") != npos || pdf.find("/FENote") != npos || Objects(pdf).empty()) {
        return Fail("PDF/UA-1 has parts of PDF/UA-2");
    }
    return true;
}

// What is painted between a place and what stands there: the notes at the foot of a page, which have headings, ids and
// references of their own, and the end of a file of a book; and what a header row drawn again must leave out.
bool CheckPlaces() {
    TinyPdf::PdfOptions options;
    options.pdfua = options.pdfua2 = true;
    options.footnotes = TinyPdf::FootnotePlacement::Page;
    std::string pdf;
    const auto build = [&](const std::string& markdown, const char* what) {
        const TinyPdf::BuildResult result = TinyPdf::BuildPdf(markdown, options, pdf);
        if (!result.Ok()) return Fail(what);
        const std::string problem = TaggedChecks::Problems(pdf);
        return problem.empty() || Fail(std::string(what) + ": " + problem);
    };
    if (TinyPdf::BuildPdf("a\n", options, pdf).error == TinyPdf::BuildError::PdfaFontUnavailable) return true;
    const auto type = [&](const std::vector<std::string>& objects, int element) {
        return element == 0 ? std::string("none") : TaggedChecks::Type(objects[static_cast<size_t>(element)]);
    };
    // The number of note 2 goes back to its reference in the text, not to the one that note 1 has on the page before.
    if (!build("A[^1] x\n\n<div class=\"page-break\"></div>\n\nB[^2]\n\n[^1]: See [^2].\n\n[^2]: Two.\n", "a note that names another")) {
        return false;
    }
    for (int lines = 25; lines < 50; lines++) {
        // An id whose block begins on the next page, with a note of this one, with an id of its own, painted before it.
        if (!build("[go](#spot) and a note[^n].\n\n" + Lines(lines) +
                "\n<a id=\"spot\"></a>\n\n## Target\n\nText.\n\n[^n]: The note.\n\n    <a id=\"inner\"></a>\n", "an id before notes")) {
            return false;
        }
        std::vector<std::string> objects = Objects(pdf);
        Ids to = Targets(objects, "/Subtype /Link");
        if (to.empty() || type(objects, to[0]) != "H1") return Fail("an id takes a note for its block");
        // A heading whose own note moves it to the next page, after a note with a heading, which PDF/UA-2 has as a P.
        if (!build("First[^a].\n\n" + Lines(lines) + "\n## Flow[^b]\n\nAfter.\n\n[^a]: Note a.\n\n    # In note a\n\n"
                "[^b]: Note b.\n\n    more\n\n    more\n", "a heading before a note's")) {
            return false;
        }
        objects = Objects(pdf);
        for (const std::string& body : objects) {
            if (body.compare(0, 10, "<< /Title ") != 0) continue;
            const Ids element = References(body, " /SD ");
            const bool flow = body.compare(0, 16, "<< /Title (Flow)") == 0;
            if (element.empty() || type(objects, element[0]) != (flow ? "H1" : "P")) return Fail("bookmarks that changed places");
        }
        // A table whose header row is empty, on the next page.
        if (!build("[go](#t)\n\n" + Lines(lines) + "\n<a id=\"t\"></a>\n\n| | |\n|-|-|\n| a | b |\n", "an id before an empty row")) {
            return false;
        }
    }
    // A reference in a table's header, which is drawn again on the next pages without one, in both parts.
    std::string table = "| $a$ | b[^n] |\n|---|---|\n";
    for (int row = 0; row < 100; row++) table += "| x | y |\n";
    for (const bool two : { false, true }) {
        options.pdfua2 = two;
        if (!build(table + "\n[^n]: Note\n", "a reference in a header drawn again")) return false;
        if (Elements(Objects(pdf), "Reference").size() != 1) return Fail("a reference in a header drawn again, twice");
        // An entry of the contents with a formula has its link, which the formula is in.
        options.toc = true;
        if (!build("# Title\n\n## Area $x^2$ of a square\n\n## $y$\n\n## Plain\n", "contents with formulas")) return false;
        options.toc = false;
        const std::vector<std::string> objects = Objects(pdf);
        const Ids links = Elements(objects, "Link");
        if (links.size() != 3 || CountOccurrences(pdf, "/Subtype /Link") != 3) return Fail("an entry of the contents without its link");
        for (const int link : links) {
            if (objects[static_cast<size_t>(link)].find("/OBJR") == npos) return Fail("an entry's link without an annotation");
        }
        if (two && (pdf.find("/Contents (Area x squared of a square)") == npos || pdf.find("/Contents (y)") == npos)) {
            return Fail("what an entry with a formula says");
        }
    }
    // An id at the end of a text whose notes follow it stays in the text.
    options.footnotes = TinyPdf::FootnotePlacement::End;
    if (!build("[go](#end) and[^n].\n\nLast.\n\n<a id=\"end\"></a>\n\n[^n]: The note.\n", "an id before the notes")) return false;
    const std::vector<std::string> before = Objects(pdf);
    if (type(before, Targets(before, "/Subtype /Link")[0]) != "P") return Fail("an id before the notes takes one");
    // An id at the end of a file stays there; one alone in a file, which makes no page, is the next file's first heading, and
    // one alone in the last file, whose page is blank, the Document.
    TinyPdf::Book book;
    for (const char* const text : { "# A\n\n[own](#end) [c](c.md#only) [e](e.md#last)\n\nText.\n\n<a id=\"end\"></a>\n", "# B\n",
             "<a id=\"only\"></a>\n", "# D\n", "<a id=\"last\"></a>\n" }) {
        TinyPdf::BookChapter chapter;
        chapter.path = std::string(1, static_cast<char>('a' + book.chapters.size())) + ".md";
        chapter.markdown = text;
        book.chapters.push_back(chapter);
    }
    if (!TinyPdf::BuildBookPdf(book, options, pdf).Ok()) return Fail("a book with ids at its files' ends");
    if (const std::string problem = TaggedChecks::Problems(pdf); !problem.empty()) return Fail(problem);
    const std::vector<std::string> objects = Objects(pdf);
    const Ids to = Targets(objects, "/Subtype /Link");
    if (to.size() != 3 || type(objects, to[0]) != "P" || type(objects, to[1]) != "H1" || type(objects, to[2]) != "Document") {
        return Fail("an id at the end of a file");
    }
    return true;
}

// What a link of the contents says and the words of a formula have an end, but keep an equation's number; and the headings of
// notes, which are none in PDF/UA-2, do not count for the levels of those after them.
// `text` as AppendTextString writes what is not ASCII, without what begins and ends it.
std::string HexUnits(std::u16string_view text) {
    std::string hex;
    for (const char16_t unit : text) {
        for (int shift = 12; shift >= 0; shift -= 4) hex += "0123456789ABCDEF"[(unit >> shift) & 15];
    }
    return hex;
}

// What is read or written sixteen bytes a step gives what a byte at a time does, at every length and place.
bool CheckSteps() {
    for (size_t size = 0; size <= 40; size++) {
        std::string text(size, 'x');
        if (RayoMd::Text::HasLiteralSpecial(text) || !RayoMd::Text::IsPlainLiteral(text)) return Fail("letters as they are");
        for (size_t place = 0; place < size; place++) {
            for (int value = 0; value < 256; value++) {
                text[place] = static_cast<char>(value);
                const bool special = value < 0x20 || value == 0x7F || value == '(' || value == ')' || value == '\\';
                if (RayoMd::Text::HasLiteralSpecial(text) != special || RayoMd::Text::IsPlainLiteral(text) != (!special && value < 0x80)) {
                    return Fail("byte " + std::to_string(value) + " at " + std::to_string(place) + " of " + std::to_string(size));
                }
            }
            text[place] = 'x';
        }
    }
    std::u16string units;
    for (uint32_t unit = 0; unit < 0x10000; unit += 0x35) units += static_cast<char16_t>(unit ^ 0x8000);
    for (size_t size = 1; size <= units.size(); size += size < 40 ? 1 : 97) {
        std::string written = "before";
        TinyPdf::Internal::AppendTextString(written, std::u16string_view(units).substr(0, size));
        if (written != "before<FEFF" + HexUnits(units.substr(0, size)) + ">") return Fail("a text string of " + std::to_string(size));
    }
    std::string written = "before";
    TinyPdf::Internal::AppendTextString(written, u"a (b\\) c");
    if (written != "before(a \\(b\\\\\\) c)") return Fail("a text string of ASCII: " + written);
    return true;
}

bool CheckLimits() {
    TinyPdf::PdfOptions options;
    options.pdfua = options.pdfua2 = true;
    std::string pdf;
    size_t bytes[2] = {};
    for (int size = 0; size < 2; size++) {
        std::string document = "[TOC]\n\n# T\n\n## \xC3\xA9 ";
        for (int count = 1000 << size; count > 0; count--) document += "$\\iiint$ ";
        const TinyPdf::BuildResult result = TinyPdf::BuildPdf(document + "\n\ntext\n", options, pdf);
        if (result.error == TinyPdf::BuildError::PdfaFontUnavailable) return true;
        if (!result.Ok()) return Fail("a long heading of formulas");
        bytes[size] = pdf.size();
    }
    if (bytes[1] * 2 > bytes[0] * 5) return Fail("a heading twice as long makes a file more than 2.5 times the size");

    std::string sum = "$$";
    for (int index = 0; index < 40; index++) sum += "\\frac{a_{" + std::to_string(index) + "}}{b_{" + std::to_string(index) + "}} + ";
    if (!TinyPdf::BuildPdf(sum + "x \\tag{7}$$\n", options, pdf).Ok()) return Fail("a long equation");
    const size_t alt = pdf.find("/Alt (the fraction a sub 0, over b sub 0, end fraction plus ");
    const size_t end = alt == npos ? npos : pdf.find(')', alt);
    if (end == npos || end - alt > 1010 || pdf.compare(end - 10, 10, ", tagged 7") != 0) return Fail("a long equation without its number");

    // The same in another language, whose /Alt is a line of text: the whole number, whatever is in it.
    std::string line = "---\nlang: de\n---\n\n$$";
    for (int index = 0; index < 200; index++) line += "a_{" + std::to_string(index) + "} + ";
    const std::pair<const char*, const char16_t*> numbers[] = {
        { "\\tag{7 (b)}", u" (7 (b))" }, { "\\tag*{Eq. 7}", u" Eq. 7" }, { "\\tag{7}", u" (7)" } };
    for (const auto& [tag, shown] : numbers) {
        if (!TinyPdf::BuildPdf(line + "x " + tag + "$$\n", options, pdf).Ok()) return Fail("a long equation in German");
        const size_t begin = pdf.find("/Alt <FEFF0061");
        const size_t close = begin == npos ? npos : pdf.find('>', begin);
        const std::string number = HexUnits(shown) + ">";
        if (close == npos || close - begin > 4 * 1000 + 10 || pdf.compare(close + 1 - number.size(), number.size(), number) != 0) {
            return Fail(std::string("a long equation in German without its number, ") + tag);
        }
    }

    TinyPdf::Book book;
    for (const char* const text : { "# A\n\nt[^1]\n\n[^1]: Note.\n\n    # x\n\n    ## y\n\n    ### z\n", "#### B\n" }) {
        TinyPdf::BookChapter chapter;
        chapter.path = std::string(1, static_cast<char>('a' + book.chapters.size())) + ".md";
        chapter.markdown = text;
        book.chapters.push_back(chapter);
    }
    for (const auto notes : { TinyPdf::FootnotePlacement::End, TinyPdf::FootnotePlacement::Page }) {
        options.footnotes = notes;
        if (!TinyPdf::BuildBookPdf(book, options, pdf).Ok()) return Fail("a book with headings in a note");
        const std::vector<std::string> objects = Objects(pdf);
        if (Elements(objects, "H1").size() != 1 || Elements(objects, "H2").size() != 1 || Elements(objects, "H4").size() != 0) {
            return Fail("the level of a heading after a note with headings");
        }
    }
    return true;
}

// Formulas of one TeX share a MathML file; another has its own; a tagged PDF names them, in both parts.
bool CheckFormulas() {
    TinyPdf::PdfOptions options;
    options.pdfua = true;
    for (const bool two : { false, true }) {
        options.pdfua2 = two;
        std::string pdf;
        const TinyPdf::BuildResult result = TinyPdf::BuildPdf("# $x^2$\n\n$x^2$ and $\\alpha$\n\n$$x^2$$\n", options, pdf);
        if (result.error == TinyPdf::BuildError::PdfaFontUnavailable) return true;
        const std::vector<std::string> objects = Objects(pdf);
        const Ids formulas = Elements(objects, "Formula");
        if (!result.Ok() || formulas.size() != 4) return Fail("a document's formulas");
        Ids files;
        for (const int id : formulas) {
            const Ids file = References(objects[static_cast<size_t>(id)], " /AF ");
            if (file.size() != 1) return Fail("a formula's file");
            const Ids stream = References(objects[static_cast<size_t>(file[0])], "/EF << /F ");
            if (objects[static_cast<size_t>(file[0])].find("/AFRelationship /Supplement") == npos || stream.size() != 1 ||
                objects[static_cast<size_t>(stream[0])].find("<math xmlns=") == npos) {
                return Fail("a formula's MathML");
            }
            files.push_back(file[0]);
        }
        if (files[0] != files[1] || files[2] == files[0] || files[3] == files[0]) return Fail("formulas that share a file");
        if (objects[static_cast<size_t>(formulas[0])].find("/Alt (x squared)") == npos) return Fail("a formula's words");
    }
    // A command the parser does not know is no word: the formula's TeX, and no MathML.
    std::string pdf;
    if (!TinyPdf::BuildPdf("# F\n\n$\\ce{H2O}$ and $\\alpha$\n", options, pdf).Ok() || pdf.find("/Alt (\\\\ce{H2O})") == npos ||
        pdf.find("/Alt (alpha)") == npos || CountOccurrences(pdf, "<math ") != 1) {
        return Fail("a formula with an unknown command");
    }
    // The lines of its source are one, with blanks between them.
    if (!TinyPdf::BuildPdf("$$\n\\ce{H2O}\n+ \\alpha\nx\n$$\n", options, pdf).Ok() ||
        pdf.find("/Alt (\\\\ce{H2O} + \\\\alpha x)") == npos) {
        return Fail("the lines of a formula with an unknown command");
    }
    // A letter struck out keeps its stroke.
    if (!TinyPdf::BuildPdf("$\\not{a}$\n", options, pdf).Ok() || pdf.find("/Alt (not a)") == npos ||
        pdf.find("<menclose notation=\"updiagonalstrike\"><mi>a</mi></menclose>") == npos) {
        return Fail("a letter struck out");
    }
    // In another language than English a line of text, not words.
    if (!TinyPdf::BuildPdf("---\nlang: de\n---\n\n$\\frac{a+b}{2}$\n", options, pdf).Ok() ||
        pdf.find("/Alt (\\(a + b\\)/2)") == npos) {
        return Fail("a formula in a German document");
    }
    return true;
}

// A JPEG that a build leaves unread, to be copied while its file is written: the output is the same as one string, and
// its table is right, with each claim. A file identifier, which needs all of the bytes, does not go with that.
bool CheckLateImages() {
#ifndef _WIN32
    const fs::path folder = fs::temp_directory_path() / ("rayomd-tagged-" + std::to_string(::getpid()));
    fs::create_directories(folder);
    struct Remove {
        const fs::path& path;
        ~Remove() {
            std::error_code ignored;
            fs::remove_all(path, ignored);
        }
    } remove{ folder };
    std::string jpeg("\xFF\xD8\xFF\xC0\x00\x11\x08\x01\x00\x01\x00\x03\x01\x11\x00\x02\x11\x01\x03\x11\x01\xFF\xDA\x00\x0C", 25);
    jpeg.append(400000, 'j');
    jpeg += "\xFF\xD9";
    if (!RayoMd::File::WriteAll((folder / "late.jpg").string(), jpeg)) return Fail("a JPEG to write");
    const std::string document = "# Late\n\n![late](late.jpg)\n\n[up](#late) $x$\n";
    bool late = false;
    for (int mode = 0; mode < 6; mode++) {
        TinyPdf::PdfOptions options;
        options.sourcePath = (folder / "doc.md").string();
        options.pdfua = mode >= 1 && mode != 4;
        options.pdfua2 = mode == 2 || mode == 3 || mode == 5;
        options.pdfa = mode >= 3;
        options.embedSource = mode == 5;
        std::string whole, own, read;
        const TinyPdf::BuildResult result = TinyPdf::BuildPdf(document, options, whole);
        if (result.error == TinyPdf::BuildError::PdfaFontUnavailable) return true;
        RayoMd::File::Pieces pieces(own, true, true);
        const std::string output = (folder / "out.pdf").string();
        if (!result.Ok() || !TinyPdf::BuildPdf(document, options, pieces).Ok() ||
            RayoMd::File::WriteAll(output, pieces) != RayoMd::File::Written::Yes ||
            !RayoMd::File::ReadAll(output, SIZE_MAX, read)) {
            return Fail("a document with a late image");
        }
        late = late || !pieces.pieces.empty();
        if (whole.find(jpeg) == npos || Objects(whole).empty()) return Fail("a file with a JPEG, claim " + std::to_string(mode));
        if (Objects(read).empty()) return Fail("a file written in pieces, claim " + std::to_string(mode));
        if (read != whole) return Fail("a file written in pieces is another, claim " + std::to_string(mode));
    }
    if (!late) return Fail("no image was left to be copied late");
#endif
    return true;
}

bool Check() {
    return CheckSteps() && CheckTargets() && CheckPlaces() && CheckLimits() && CheckFormulas() && CheckLateImages();
}

} // namespace tagged_two_tests
