// SPDX-License-Identifier: Apache-2.0

#pragma once

// What odt.cpp (the build and the package's files) and odt_body.cpp (the text of content.xml and
// its automatic styles) share: the page's measures, the names of the styles and the writer of a
// build. Not part of any interface beyond those two units. Contract: docs/development/native_odt.md.

#include "rayomd/tiny_pdf.h"
#include "contents.h"
#include "export_parse.h"
#include "export_shared.h"
#include "markdown_parser.h"
#include "picture_store.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal::Odt {

constexpr uint32_t kNone = kNoPicture;

constexpr double kListStep = 18.0;       // points a list level moves right
constexpr int kListLevels = 10;          // of a list style, all ODF has
constexpr double kQuoteInset = 14.0;     // a quote's text from the margin, its bar and what stands
constexpr double kQuoteBar = 2.25;       // between them
constexpr double kQuotePadding = 8.0;
constexpr double kQuoteMargin = kQuoteInset - kQuoteBar - kQuotePadding;
constexpr double kQuoteRight = 8.5;      // from its text to the right edge
constexpr double kHeadingSizes[6] = { 26, 22, 18, 15, 13, 12 };
constexpr double kQuoteHeadingSizes[6] = { 18, 16, 14, 13, 12, 11.5 };   // in a quote, the PDF's
constexpr double kNoteFactor = 0.85;     // a note's text to the body's
constexpr double kNoteIndent = 16.0;     // its blocks after the first paragraph from the edge

// What a list's items have for labels: bullets, numbers, or none, where their text shows its own (a task's box).
enum class ListKind : uint8_t { Bullets, Numbers, Tasks };

// The left edge of the text of a list item of level `level`, its label `kListStep` before it.
constexpr double ListTextIndent(int level) {
    return kListStep * (level + 2);
}

// The page and the sizes of a build in points, as the PDF has them.
struct Layout {
    double pageWidth = 0;
    double pageHeight = 0;
    double margin = 0;
    double textWidth = 0;    // the page less both margins
    double textHeight = 0;
    double bodySize = 11.5;  // Tech 10.5
};
Layout MakeLayout(const PdfOptions& options);

// "12.5pt", to a hundredth.
void AppendPoints(XmlTail& w, double points);
void AppendPoints(std::string& out, double points);

// The borders and padding of a quote's paragraphs: its bar, `left` from the text, and at the other sides, in
// the colour of its fill, what makes the fill reach past the text. LibreOffice joins paragraphs in a row
// that have the same into one box.
void AppendQuoteBorders(std::string& out, uint32_t bar, uint32_t fill, double left);

// Level `level`, from 0 on, of a list style: its text `edge` from the margin, its label `hanging` before that.
void AppendListLevel(std::string& out, ListKind kind, int level, double edge, double hanging);

// A Markdown file of a build with the bookmarks links to it may name.
struct SourceFile : ParsedFile {
    explicit SourceFile(const ParsedFile& file) : ParsedFile(file) {}
    uint32_t top = kNone;               // target: the top of the file
    std::unordered_map<std::string, uint32_t> anchors;   // heading slugs and HTML ids
    std::vector<uint32_t> noteTargets;  // note N at [N - 1]
    std::vector<uint32_t> referenceTargets;
};

// How the next paragraph or table begins: in the flow, on a new page, or on the first page of the
// text after a cover (its master page, numbered from 1).
enum class Break : uint8_t { None, Page, Text };

// Writes the text of a build into `body` and the automatic styles it names into `automatic`. Its
// files' headings, HTML ids and notes become bookmarks first, then each file is written in order
// (Write), after a page break.
class Builder {
public:
    // `whole`: the text is read back (a stream keeps it).
    Builder(const PdfOptions& options, const Colors& colors, const Layout& layout, const ExportParse& parse, bool whole);
    ~Builder();
    Builder(const Builder&) = delete;
    Builder& operator=(const Builder&) = delete;

    void Write(size_t file);
    // A book's title page, the next block on a new page.
    void WriteTitlePage(std::string_view title);
    // A part of a book: its title on a page of its own, the next block on a new page.
    void WritePart(const std::string& title);
    // A book's --toc: the table of contents, the next block on a new page.
    void WriteContentsPage();
    // The text that follows a cover begins its own pages.
    void BeginText();
    // The bookmark "_end" where the document ends: its page is the number of the text's pages after
    // a cover, which a count of all pages has too many.
    void MarkEnd();
    // A picture `width` by `height` points as a character of a paragraph of `out` (a header's, the
    // cover's).
    void WritePicture(std::string& out, uint32_t picture, double width, double height, std::string_view alt);

    // What the build made.
    // The content of <office:text>, or, once `stream` has it, what that has not taken yet: a long text is
    // deflated as it is written, what stands before it (the automatic styles among it) after it.
    std::string body;
    std::unique_ptr<EntryStream> stream;
    size_t streamedBytes = 0;
    bool apart = false;                 // the text is long enough for that, stream or not
    std::string automatic;              // the automatic styles `body` names
    std::vector<std::string> formulas;  // Formula1/content.xml, ...
    size_t formulaBytes = 0;
    PictureStore pictures;              // Pictures/N.ext
    std::vector<SourceFile> files;
    uint32_t noteCount = 0;             // the notes the text numbers
    size_t lastNoteEnd = 0;             // in `body`: the end of the last one's text
    bool cancelled = false;
    bool tooLarge = false;              // writing stopped past kMaxOutputBytes
    // The level of the headings the table of contents lists first (a document's title heading,
    // which it leaves out, makes it 2), whose style is not indented.
    bool tableOfContents = false;
    int contentsTop = 1;
    const bool footnotes;               // --footnotes=page: notes at the foot of the page, else endnotes
    const bool whole;

private:
    class Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace TinyPdf::Internal::Odt
