# Tagged PDF: PDF/UA-1, PDF/UA-2 and formulas

`--pdfua` writes PDF/UA-1 (ISO 14289-1) in a PDF 1.7 file, `--pdfua=2` PDF/UA-2 (ISO 14289-2) and WTPDF 1.0 (accessibility
and reuse) in a PDF 2.0 file: `PdfOptions::pdfua` and, with it, `PdfOptions::pdfua2`. `--pdfa` beside them claims PDF/A too:
A-3b with UA-1; with UA-2 A-4f where a file is attached (a formula's MathML, `--embed-source`), else A-4.
Untagged documents pay one test of `tags` where a formula is painted.

## Structure

`StructTree` (`src/core/tagged.h`) is filled as the Unicode renderer paints. PDF/UA-2 adds, all in `StructTree::Write`:

- the PDF 2.0 namespace for the `Document` and for a note, an `FENote`, which holds no heading (one in it is a `P`);
- `/Ref` between a note and each of its references, and from each `TOCI` to its heading;
- `/ListNumbering /Unordered` for a task list, whose items have labels;
- the text of the link of a contents entry or a note's number in its `/Contents`.

A caption (`native_crossref.md`) and what it captions are a `Sect`, the caption its first or last element.

**Destinations.** Each link into the document, bookmark and entry of the contents is a `GoTo` action with `/D`, the page and
the height, and `/SD`, the element there. `StructTree` keeps the element of each heading, HTML id, note and reference as it is
begun; `InternalLink::target` says which of them a link means, by its number and in a book its file. A place on the page is
never looked up, but for a link to the top of a page, which goes to the first of the `Document`'s own elements on it. An HTML id
at the foot of a page whose block begins on the next one is a place at the top of that page; one at the end of a file, or of a
text that its notes follow, is on the last content before it. What the notes at the foot of a page hold, which are painted in
between, changes none of this: a heading is counted when the renderer marks it (`MarkHeading`), and ids that wait for a block are
set aside (`BeginUnder`). The number of a note links back to the reference the renderer marks, not to one in another note.

A table's header row drawn again on a later page is an artifact: a note's number in it has no element and no annotation.

## Formulas

A formula is typeset and is a `Formula` with

- `/Alt`: the formula in words (`spoken_math.cpp`), from the parser's tree. In a document whose `lang` is not English it is
  a line of Unicode text (`math_plain.cpp`), whose symbols the reader names in its own language;
- `/AF`: its MathML (`AppendPlainMathMl`), a file `Supplement`ing it. Formulas of the same TeX share one file. The files are
  FlateDecode streams with `--compress` only.

A formula past the parser's limits stays its TeX source as text. One with a command the parser does not know, which the page
shows as an upright word (`\ce{H2O}` as "ceH2O"), has its TeX as `/Alt`, on one line, and no MathML: the word would mean nothing.
A formula in an entry of the contents is in the entry's `Link`.

**Two formulas that differ are not said alike.** What stands before its operand ends with an end word unless the operand is one
symbol or number ("the square root of x", "the square root of x plus 1, end root"); what follows its operand has a longer form
with a start ("B bar", "the bar over A B, end bar"; "x squared", "the group a b, end group, squared"). A number ends where its row of digits does: `3\frac{1}{2}` is "3 1 over 2",
not "31 over 2". Capitals are said. Commas,
semicolons and colons in `/Alt` are pauses; the formula's own are words. Not said: spacing, size, colour, upright against
italic letters, rules between a table's rows and columns, and the difference between `\text{pi}` and `\pi`. A name
of upright letters is said as its letters, but for `mod`; one of `\operatorname` as a word. An `/Alt` is cut
at a blank before 1,000 UTF-16 units, but for the number of an equation at its end, which stays; the MathML is whole.

## Limits and price

| Limit | Value | Past it |
|---|---|---|
| MathML of a document | 64 MiB | the words alone |
| `/Alt`, what a link says | 1,000 UTF-16 units | cut |

A formula costs its MathML and words, made of the parse its layout made, and three objects; one of a TeX that was there before, an
element. One export each, GCC 13, DejaVu Sans, instructions and file size:

| | typeset, untagged (`--pdfa`) | `--pdfua=2` | with `--compress` |
|---|---|---|---|
| 2,000 formulas, all different | 90 M, 1.74 MB | 152 M, 3.91 MB | 303 M, 2.17 MB |
| the same, `lang: de` | 90 M, 1.74 MB | 159 M, 3.89 MB | 310 M, 2.15 MB |
| 2,000 formulas of 20 kinds | 97 M, 1.91 MB | 107 M, 2.67 MB | 170 M, 1.08 MB |
| `tester.md`, 22 formulas | 81 M, 334 KB | 81 M, 368 KB | 87 M, 321 KB |

Not tagged: slides. Not written: MathML as structure elements. A tagged build is laid out whole in a `BuildSession`, and one
of PDF/UA-2 is not written in pieces: its file identifier is made of all of its bytes.

## What was tested, and what was not

- veraPDF 1.30.4: `ua1`, `ua2`, `wt1a`, `wt1r`, `3b`, `4`, `4f`.
- pdf.js 6.5, the PDF reader of Firefox, run by itself, returns the MathML of every `Formula` (`getStructTree`).
- Core check 165: a list of formulas that must be said differently, and every formula of a set of forms nested three deep, those said
  alike compared by their structure; fuzz target `math`. Core check 166: the element of every kind of link, in a document and a book, with
  what notes at the foot, the ends of files and header rows drawn again put in between, `/Ref`, shared MathML files, and the cross-reference table of files with a JPEG that is copied late.
- **No screen reader was tested.** No claim is made about NVDA, JAWS, VoiceOver or Acrobat.
