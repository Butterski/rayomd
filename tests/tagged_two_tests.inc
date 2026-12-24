// SPDX-License-Identifier: Apache-2.0

// Needs <filesystem>, <iostream>, <string>, <vector>, rayomd/tiny_pdf.h, src/common/file_io.h, src/common/file_pieces.h,
// src/core/export_pieces.h and tests/tagged_checks.h.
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
        std::string text = "[to](#low)\n\n";
        for (int line = 0; line < lines; line++) text += "line  \n";
        std::string pdf;
        if (!TinyPdf::BuildPdf(text + "\n<a id=\"low\"></a>\n\n## Below\n", options, pdf).Ok()) return Fail("an id at the foot of a page");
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
    return CheckTargets() && CheckFormulas() && CheckLateImages();
}

} // namespace tagged_two_tests
