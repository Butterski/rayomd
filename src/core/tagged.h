// SPDX-License-Identifier: Apache-2.0

#pragma once

// Tagged PDF for PDF/UA-1 (PdfOptions::pdfua) and PDF/UA-2 (pdfua2): the structure tree the Unicode renderer builds as
// it paints, and the marked content that ties what it paints to the tree. Every text, path and
// image of a page is either in a marked-content sequence of an element ("/P <</MCID 3>> BDC ...
// EMC") or an artifact ("/Artifact BMC ... EMC"), and the two never nest: the renderer says
// before each paint whether it draws content or decoration, and the tree opens and closes the
// sequences, one for each run of content of one element on one page. Built at -Os: only tagged
// documents use it. Its elements hold no heap memory of their own, and the tree is written into
// one buffer, which the PDF's objects view.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "formula_texts.h"

namespace TinyPdf::Internal {

// The standard structure types of PDF 1.7 (ISO 32000-1, 14.8.4) that Markdown needs.
enum class StructType : uint8_t {
    Document, P, H1, H2, H3, H4, H5, H6, L, LI, Lbl, LBody, BlockQuote, Div, Code, Table, THead,
    TBody, TR, TH, TD, Figure, Formula, Link, Reference, Note, TOC, TOCI, Caption, Sect,
};

// The kind of a list, for its /ListNumbering.
enum class ListKind : uint8_t { Bullet, Ordered, Task };

// A place in the document that a link or a bookmark goes to, by what is there: the first content of a
// page, heading or HTML id `index` in the order they are drawn, note `index` (from 0) of file `file` of
// a book (0 in a document), or that note's first reference.
struct StructTarget {
    enum Kind : uint8_t { Page, Heading, Id, Note, Reference } kind = Page;
    uint32_t file = 0;
    size_t index = 0;
};

class StructTree {
public:
    // `content` is the renderer's output, whose tail is the page being painted.
    explicit StructTree(std::string& content);
    ~StructTree();

    // Opens an element as the last child of the open one, and returns its index.
    int Begin(StructType type);
    // A heading of Markdown `level`: H1 to H6, one level below the previous heading at most, as
    // PDF/UA asks; the first heading is H1. In a note of PDF/UA-2 a P, as those hold none.
    int BeginHeading(int level);
    // The open heading is the next of the renderer's marks, for bookmarks and links (StructTarget::Heading): called as it
    // makes the mark, as the notes of a page that ends before the heading's first line may have headings too.
    void MarkHeading();
    // A paragraph: a P, but the first one of a list item's body is that body's own content, as
    // ISO 32000-1 allows, which saves an element per item. -1 when no P is opened.
    int BeginParagraph();
    // Opens `element` again (a table cell drawn in slices on several pages), for End to close.
    void Resume(int element);
    // Closes `element` and the elements open in it, and their marked content.
    void End(int element);
    // An element as the last child of `parent` (0, the Document), opened over the elements open
    // now, which stay open: a footnote set at the foot of a page while a paragraph, a list item or
    // a table row goes on (PdfOptions::footnotes). The flow's state (Flow) waits until EndUnder closes it
    // and what opened in it.
    int BeginUnder(int parent, StructType type);
    void EndUnder(int element);

    // /Alt of a figure, /ActualText, the Layout attributes of a figure's box on its page, a table
    // header cell's scope, a code block's placement, and a note's /ID, which the IDTree lists.
    void SetAlt(int element, std::string_view utf8);
    void SetActualText(int element, std::u16string_view text);
    void SetBox(int element, double left, double bottom, double right, double top);
    void SetColumnScope(int element);
    void SetBlockPlacement(int element);
    // The way the text of `element` runs where it is not that of what holds it (WritingMode); SetWay for the paragraphs,
    // headings and tables from here on: 1 from the left, 2 from the right, 0 as the document.
    void SetWritingMode(int element, bool fromRight);
    void SetWay(uint8_t value) { way = value; }
    // `note`: the note's number in its file, from 1.
    void MarkNote(int element, int note);
    // Note `note` after the text, a Note in the flow: an id that waits for the next element is at the end of the text.
    int BeginNote(int note);
    // A reference to note `note`, the Reference `element`, and whether it is where the renderer has the note's number link
    // back to (`first`: one of them is); an HTML id where the next element of the flow begins, or the note that it is in, or
    // with none, on the last content before it; and the file of a book that begins, whose notes are numbered from 1 again.
    void MarkReference(int element, int note, bool first);
    void MarkId();
    void BeginFile(size_t index);

    // A Formula, opened, with what is said of `tex` (FormulaTexts), whose parse is `parsed`. For the formulas of a text,
    // which are laid out before the first is painted, KeepFormula notes formula `index`, and BeginFormula opens it.
    int BeginFormula(std::string_view tex, bool display, const MathParseResult& parsed);
    void KeepFormula(int index, std::string_view tex, bool display, const MathParseResult& parsed);
    int BeginFormula(int index);
    void SetEnglish(bool english) { formulaTexts.SetEnglish(english); }

    // PDF/UA-2: the PDF 2.0 namespace, FENote for Note, and /Ref between notes and their references and
    // from a table of contents' entries to their headings (`contents`: the heading of each entry).
    void SetPart2() { part2 = true; }
    bool Part2() const { return part2; }
    void SetContents(const std::vector<size_t>* entries) { contents = entries; }
    // The element `target` names, `page` that of a Page; and after Write the object of an element.
    int ElementOf(const StructTarget& target, size_t page) const;
    int ObjectOf(int element) const { return root + 1 + element; }
    // After Write, the page `element` begins on; -1 for one without content.
    int PageOf(int element) const { return begins[static_cast<size_t>(element)]; }
    // The formulas' files, of which the first one's specification will be object `first`, written.
    const FormulaTexts& WriteFormulaFiles(int first) {
        firstFile = first;
        formulaTexts.WriteSpecifications(first);
        return formulaTexts;
    }

    // Marked content. Content() comes before painting what belongs to the open element (`text`,
    // where it is text, gives a link its /Contents); Artifact() before painting decoration.
    // While artifacts are on (a table header repeated on a new page, an image without alt text),
    // content is painted as artifacts.
    void Content(std::wstring_view text = {});
    void Artifact();
    void SetArtifacts(bool on) { now.artifacts = on; }
    bool Artifacts() const { return now.artifacts; }
    // Around content whose codes are written backwards, from the left where it is read from the right (ReversedChars). It has a
    // sequence of its own in there: a reader that knows no nested one takes the end of another for the end of the content.
    void BeginReversed();
    void EndReversed();
    // The page ends: the open sequence closes in it, and MCIDs count from 0 on the next.
    void PageBreak();

    // Lists, from the blocks the renderer draws: EnterBlocks and LeaveBlocks around a sequence
    // of blocks, Block before each. A list item opens its L when its list starts, its LI, an Lbl
    // and an LBody, which stays open for the item's text and the items and blocks nested in it;
    // any other block closes the lists of its sequence.
    void EnterBlocks();
    void LeaveBlocks();
    // `depth` is the list nesting of the item's marker, for a bullet list's /ListNumbering.
    void Block(bool listItem, ListKind kind, int level, int depth);
    // A picture, table or listing and its caption, the two blocks after BeginCaptioned in either order, are a Sect, in which
    // the caption is a Caption: not in the Figure, whose alternative text stands for all that is in it, nor in a Div,
    // which PDF/UA-2 looks through. Captioned before each block of a sequence, `caption` for a paragraph.
    void BeginCaptioned();
    void Captioned(bool caption);
    // The next `characters` of text painted are the open list item's label ("2. "), which the
    // renderer paints after LabelContent(); TakeLabel returns and clears the count. A bullet's
    // marker and a task's checkbox, drawn as paths, are the label's content, with the character
    // they stand for (the box's state) as `actualText`.
    void Label(size_t characters) { now.labelCharacters = characters; }
    size_t TakeLabel();
    void LabelContent(std::u16string_view actualText = {});

    // A link run of a paragraph: opens a Link for `url` unless the open one is for it; an empty
    // `url` closes an open Link.
    void LinkRun(std::string_view url);
    // Before a formula or an emoji outside of a link: closes a run's Link, but not that of an entry of the contents, which has
    // no address.
    void EndLinkRun();
    // A link rectangle the renderer added to the current page (its page's PageLinks), with the
    // Link it belongs to.
    void LinkRect();
    // A Link's text for its annotations, where it encloses no text (a linked image).
    void SetText(int element, std::string_view utf8);

    // Tables: a Table, under THead its header row and under TBody the others when it has both
    // (`rows` > 1); a TR per row with its TH (scope Column) or TD cells, made before the row is
    // drawn and opened again for each slice of the row a page holds. A header row repeated on a
    // later page is an artifact.
    void TableBegin(size_t rows);
    void TableRow(size_t row, size_t columns, bool repeated);
    void TableCell(size_t column, bool open);
    void TableRowEnd();
    void TableEnd();

    // Closes everything: after the last page is painted.
    void Finish();

    // What the builder needs once the pages exist.
    // The Link elements of each page's link rectangles, -1 for one outside a Link.
    const std::vector<std::vector<int>>& LinkRects() const { return linkRects; }
    // A link annotation of `element`, object `objectId`, in increasing object order; then
    // AnnotationEntries gives its " /StructParent ... /Contents ..." entries.
    void AddAnnotation(int element, int objectId);
    std::string AnnotationEntries(int objectId) const;

    // The structure tree's objects: the StructTreeRoot as object `rootId`, the elements, the
    // ParentTree and an IDTree as the objects after it, ObjectCount() of them in all, written by
    // Write; Object(i) is the body of object rootId + i, valid as long as the tree.
    size_t ObjectCount() const;
    void Write(int rootId, const std::vector<int>& pageIds);
    std::string_view Object(size_t index) const;

private:
    struct Kid {
        enum Kind : uint8_t { Element, Mcid, Annotation };
        Kind kind;
        int value;     // element index, MCID, or annotation object id
        int page;      // the page of an MCID
        int next;      // the element's next kid, or -1
    };
    struct Element {
        StructType type = StructType::Document;
        bool note = false;      // a footnote, with an /ID
        int parent = -1;
        int page = -1;          // the page of its first MCID
        int firstKid = -1;      // in `kids`
        int lastKid = -1;
        uint32_t attributes = 0;    // its dictionary entries, [attributes, attributesEnd) of `pool`
        uint32_t attributesEnd = 0;
        int link = -1;          // a Link's entry in `links`
        int file = -1;          // a Formula's MathML among the files of `formulaTexts`
    };
    struct NoteElements {
        int note = -1;
        int first = -1;         // the reference its number links back to
        std::vector<int> references;
    };
    struct Link {
        std::u16string text;    // for its annotations' /Contents
        std::string url;
    };
    struct OpenList {
        int scope;     // the EnterBlocks depth it opened in
        int level;
        ListKind kind;
        int list;      // the L
        int item;      // its open LI, or -1
    };

    // What belongs to the place in the text that is painted: that of the flow is kept while an element opened by
    // BeginUnder is open.
    struct Flow {
        size_t labelCharacters = 0;
        int label = -1;             // the open list item's Lbl, until its content is painted
        bool artifacts = false;
        // The table being drawn: its Table, THead or TBody, the row's TR (-1 for a repeated header
        // row) and cells, and whether it has a THead.
        int table = -1;
        int tableSection = -1;
        int tableRow = -1;
        bool tableHead = false;
        std::vector<int> tableCells;
        // BeginCaptioned's Sect, the Caption open in it, and how many of its two blocks are to come.
        struct Group {
            int sect = -1;
            int caption = -1;
            int blocks = 0;
        } group;
        std::vector<FormulaTexts::Text*> formulas;   // KeepFormula
        std::vector<size_t> waitingIds;              // of `idElements`, those that the next element is given to
    };

    int BeginBlock(StructType type);
    int OpenFormula(FormulaTexts::Text& text);
    void AddKid(int element, Kid::Kind kind, int value, int page);
    void AppendAttributes(int element, std::string_view entries);
    bool CanHoldContent(StructType type) const;
    StructType TypeOf(int element) const;
    void Open(int element);
    void Close();
    // Ends the line the content stream is on, so that an operator starts a line of its own.
    void NewLine() {
        if (!out.empty() && out.back() != '\n') out += '\n';
    }
    // Ends the lists of the current block sequence nested deeper than `level` (all for -1).
    void CloseLists(int level);
    void EndCaptioned();
    void AppendLinkContents(std::string& entries, int element) const;
    // The entry in `links` of a link that notes what it says; -1 for another element.
    int LinkTextOf(int element);
    NoteElements& NoteOf(int number);
    bool InNote(int element) const;
    void PlaceIds(int element);
    void FindPages();

    std::string& out;
    std::vector<Element> elements;
    std::vector<Kid> kids;
    std::vector<Link> links;
    std::string pool;                              // the elements' attributes
    std::vector<int> stack;                        // the open elements, the Document first
    std::vector<std::vector<int>> parentTree;      // each page's elements by MCID
    std::vector<std::vector<int>> linkRects;       // each page's link rectangles' Links
    std::vector<int> annotations;                  // by /StructParent key minus the page count
    std::vector<int> annotationObjects;            // the same annotations' object ids, increasing
    std::vector<OpenList> lists;
    std::string written;                           // Write's objects, one after another
    std::vector<size_t> objectEnds;                // where each of them ends in `written`
    Flow now, kept;
    bool notes = false;         // an element has an /ID
    int scope = 0;
    int heading = 0;            // the level of the last heading tagged
    int open = -1;              // the element whose marked content is open
    bool artifactOpen = false;
    uint8_t way = 0;            // SetWay
    FormulaTexts formulaTexts;
    int firstFile = 0;          // the object of the first file specification
    int root = 0;               // Write's `rootId`

    // PDF/UA-2 alone: what links, bookmarks and /Ref name.
    bool part2 = false;
    std::vector<int> headingElements;
    std::vector<int> idElements;
    std::vector<std::vector<NoteElements>> noteElements;   // each file's by number
    uint32_t file = 0;
    const std::vector<size_t>* contents = nullptr;
    std::vector<int> begins;    // the page each element begins on
};

} // namespace TinyPdf::Internal
