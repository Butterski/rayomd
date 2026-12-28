# Captions And References

Figures, tables, equations, listings and sections with a name, numbered, and references to them: `{#fig:x}` names, `@fig:x`
refers. The syntax is that of [pandoc-crossref](https://lierdakil.github.io/pandoc-crossref/), a Pandoc filter, and its
output is the reference: the same numbers, words, order and ranges. A pass over the parsed blocks (`src/core/crossref.h`) does it,
so every output format has it and no writer or renderer knows of it but for one thing, that a caption stays with its picture.
What a name looks like is told in one place, `src/core/label.h`, which the parser and all others ask.

A document that names nothing keeps its bytes, `@fig:x` in it included.

## Names

| What | Written | Shown |
|---|---|---|
| Figure | `![Caption](file.png){#fig:x width=50%}`, alone in its paragraph; also in a link, `[![Caption](file.png)](url){#fig:x}` | the image centred, "Figure 1: Caption" under it |
| Table | `: Caption {#tbl:x}` or `Table: Caption {#tbl:x}`, a paragraph right after or before the table | "Table 1: Caption" above it |
| Equation | `$$ ... $$ {#eq:x}`, also among text, which it leaves for a line of its own, or over several lines, the last `$$ {#eq:x}` | the formula with "(1)" at its right, or what its own `\tag{A}` says |
| Listing | ```` ```{#lst:x .python caption="Caption"} ````, ```` ```python {#lst:x caption="Caption"} ````, or a paragraph `Listing: Caption {#lst:x}` before or after the block | "Listing 1: Caption" above it |
| Section | `# Heading {#sec:x}` | the heading as it is; `.unnumbered` or `-` in the braces leaves it out of the count, also with `--number-headings`, and references show its words |

- The name may stand anywhere among the attributes: `{.wide #fig:x width=50%}`. Of the others, `width` and `height` count (`px`, `in`, `cm`, `mm`,
  `pt`, a width also in `%`), and a listing's first class, its language.
- A caption is Markdown, with links, formulas and references.
- Each kind counts on its own, in the order of the text, through quotes and lists.
- A caption paragraph, `Listing: Caption` or `: Caption`, right before or after a block with a name in its info string gives the words, instead
  of `caption=` if there is one; the block keeps its name, and a `{#lst:y}` in the paragraph is text. Read from the top, each block takes one.
- A name given twice counts twice; references go to the first. The command line warns.

## References

| Written | Shown |
|---|---|
| `@fig:x`, `@Fig:x` | fig. 1, Fig. 1 |
| `[@fig:a; @fig:b; @fig:c]` | figs. 1-3: of one kind sorted, without doubles, three in a row a range |
| `[@fig:a; @tbl:b]` | fig. 1, tbl. 1 |
| `[-@fig:x]` | 1 |
| `[see @fig:x, p. 3]` | see 1, p. 3 |
| `\@fig:x` | @fig:x |

Each number links to its place. In a heading, an image's alternative text, a table with formulas and inside another link it is
text alone.

What stands in code, a formula, an HTML tag, a link's target or a bare URL is no reference, nor is `me@fig:x`. `crossref.cpp` does not
judge that itself: it asks the inline parser, which reads the text with a mark as long as the reference in its place
(`Referring::AskWhatShows`), so `show $x$, @eq:e holds, $A$` is read as the page shows it. A name ends as Pandoc's citation keys do, at a blank
or at punctuation that no letter follows, in any script.

A reference to a name that nothing has stays as typed, a group of several whole. The command line names it
(`nothing is named "fig:x"`), as `PdfOptions::referenceFaults` does for a program.

## Words

Keys of the front matter, those of pandoc-crossref:

| Key | Default |
|---|---|
| `figureTitle`, `tableTitle`, `listingTitle` | Figure, Table, Listing |
| `titleDelim` | `:` |
| `figPrefix`, `tblPrefix`, `eqnPrefix`, `lstPrefix`, `secPrefix` | `fig.`, `figs.` and so on; one word, or a list of the word for one and the word for several: `[Abb., Abb.]` |
| `chapters: true` | off; numbers with the chapter's, 2.1, which start again at each first-level heading |

With `--number-headings` a section's reference shows the number its heading shows; a heading without one goes by its words.

## Books and slides

A book's files count as one document, and a link leads from file to file: in a PDF to the page, in a folder of HTML pages to
the other page. The keys are those of the first file. On slides names and references work as in a document, in Marp's and Slidev's
Markdown, and a link leads to the slide.

## Pages

In PDF, PNG and on slides a picture, a table's first two rows, or a listing's first lines stand on the page of their caption, in quotes and
lists too, and the heading before them comes along. A picture that would need a page of its own for that is made smaller, by
half at most. Several pages of a PDF file (`plot.pdf#pages=1-3`) go by the first, and an item's marker goes with the figure or formula that begins it.
A link leads to where the picture, caption or heading begins. DOCX and ODT leave pages to their programs.

With `--pdfua` the picture, table or listing and its caption are a `Sect`, the caption a `Caption` in it, first or last as it
stands. It is not in the `Figure`, whose alternative text would hide it, nor in a `Div`, which PDF/UA-2 does not count as a parent.
An equation's number is said with it ("tagged 1").

## Limits

- Only blocks with a name are numbered; an image without one shows as ever, and so does what stands in a footnote.
- No subfigures (`<div id="fig:x">`), lists of figures or tables, prefixes by template, `autoEqnLabels`, or numbers that Word
  renumbers: they are text.
- A document whose only name is on a formula in the middle of a paragraph is taken for one without names. One name elsewhere is enough.
- An info string's braces are read for a name when they end it.
- A caption paragraph between two code blocks belongs to the second when the first has a paragraph before it, else to the first.
- Headings, and cells of a table with formulas, are plain text when the pass sees them: `` `@fig:x` `` in code there is taken for a reference.
- A table's caption needs a blank line before it; without one it is a row of the table, as in GitHub's Markdown.
- A heading's `#anchor` is made of its text without the name in braces, and with references as shown; GitHub's keeps both as typed.
- HTML headings have no names.
- An image's file name that contains `](` ends its caption too early.
- At most 262,144 references a paragraph, 4,096 bytes a label, 20 names a warning.
- In Obsidian's notes put into another (`![[note]]`), a figure that begins an item is looked for in the folder of the note that shows it.

## Bounds

Each text is read a fixed number of times: brackets are paired in one walk, a group holds no bracket with a reference, code
spans are looked up by their length, and the inline parser has bounds of its own. `CheckLimits` in `tests/crossref_tests.inc` holds
this for ten kinds of text that open much and close nothing.

A document without names pays no walk: where the parser makes a paragraph or an item it looks at the text's first and last byte,
and for a label only behind a `}` or a `$` (`NoteText`). `Footnotes::named` says whether there was one.

## Checks

- `tests/crossref_tests.inc` (core check 169): references beside formulas, code, prices, links, tags and quotation marks, names, books,
  sessions, pages, tags, limits. The expected texts are pandoc-crossref 0.3.26's where it reads the text as RayoMD does.
- The fuzz target `crossref`: HTML, PDF and DOCX of any text behind a few names, every link at its target; and text that
  refers to nothing known, which must come out as it went in.
- `tests/verify_cli.py`: the warnings, every format, a book as one page and as a folder, slides; with `VERAPDF` set, tagged captions.
