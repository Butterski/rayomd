# Native ODT output

RayoMD writes **ODT** (OpenDocument 1.3 text, ISO/IEC 26300 / OASIS ODF 1.3) from the same parse
that its PDF renderers draw and its EPUB and DOCX writers read: the block tree of `ParseMarkdown`,
its footnotes and the inline runs of `ParseInlineRuns`, through `ExportParse`. The reader lays the
text out, so no PDF layout runs: no fonts are measured, no pages are cut, and nothing of
`tiny_pdf.cpp`'s renderers is used. The markup is appended into one buffer in one pass and zipped by
RayoMD's own ZIP writer and DEFLATE encoder: no DOM, no reference document, no external tool.

This file is the engineering contract for the format. Keep it accurate when the writer, the CLI or
the build change. Structure, look and options follow the DOCX ([`native_docx.md`](native_docx.md));
what differs is said here.

## Guarantees

- **The same input and options give the same bytes**, on any number of CPUs. ZIP entries carry the
  fixed time 1980-01-01 00:00; `meta:creation-date` and `dc:date` are the front matter's `date` when
  it reads as a date, else `SOURCE_DATE_EPOCH`, else 2000-01-01T00:00:00Z (`PackageDate`). The PNG of
  a picture with text depends on the font the system offers for it, as in a DOCX.
- **Every ODT is one that ODF 1.3 allows and LibreOffice opens as meant.** The checks of
  `tests/odt_checks.h` hold for every build in the core tests and the fuzz targets: `mimetype` first
  and stored, every XML file well formed, the manifest and the package naming the same files, every
  style, font face, list style, page layout and master page a file names defined, bookmarks unique
  and every link and page reference to one, ids and frame names unique, lists that hold only
  paragraphs, headings and lists, notes numbered as a reader counts them and without tables, each
  formula an object that a frame shows with `<math>` as its root and no backslash in its StarMath.
  ODF Validator 0.13.0 prints nothing for documents without formulas, with two exceptions of its own:
  it throws a `NullPointerException` on every package with an embedded MathML formula, LibreOffice's
  too, and its `language` type takes no digits, so it refuses the language tags that have some
  (`es-419`, `de-CH-1996`), which XML Schema and BCP 47 allow.
- **Hostile input fails closed.** Every limit below either shows a fallback (alt text, TeX source,
  code) or ends the build with an error; time is linear in the input.

## Package

```
mimetype                  application/vnd.oasis.opendocument.text, stored, first, no extra field
content.xml               the font faces, the automatic styles the text names, the text
styles.xml                every named style, the page layouts, the master pages with header and footer
meta.xml
settings.xml              LibreOffice's compatibility settings
FormulaN/content.xml      a formula: MathML with its StarMath annotation
Fonts/N.ttf               with --embed-fonts: a theme's TrueType faces, whole
Pictures/N.ext            the pictures; an SVG as N.svg with the PNG of it after it
META-INF/manifest.xml
```

`styles.xml` of the default options, `settings.xml`, the manifest of a text without formulas, fonts and pictures and what `meta.xml` and
the start of `content.xml` have alike are in the binary deflated already (`packed_parts.inc`) and never written by an export;
styles of other options are deflated once a thread while their bytes stay the same (`PackageEntry::shared`). Pictures are stored, the rest deflated on the helper threads
(`ZipPackage`). The automatic styles stand before the text that names them and are known only after
it, so a text of 128 KiB or more is deflated first, as it is written (`EntryStream`, on a helper thread or in turns with
the writer, which then holds some 350 KB of it at most), and what stands before it goes before its data as DEFLATE
blocks of its own (`DeflateBefore`, `Crc32Combine`). A shorter one is put together and deflated whole. Which of the two
depends on the text alone.

`settings.xml` says what LibreOffice would otherwise take for a document of its early versions: the
space between two paragraphs is that after the one and before the next (as in the PDF), also at a
page's top; tab stops are measured from the indent; endnotes follow the text instead of starting a
page; letters are as far apart as their font has them (`PrinterIndependentLayout`), not rounded to a
printer's 600 dots to the inch; a formula stays on its baseline when it is edited; `EmbedFonts` with `--embed-fonts`.

## Metadata

`title` (else the first heading, else the file name) to `dc:title`, `author` to `dc:creator` and
`meta:initial-creator`, `subject` to `dc:subject`, each keyword to a `meta:keyword`, `lang` to
`dc:language` and to the default paragraph style: language, script and country in the attributes of
its script (Asian for zh, ja and ko, complex for ar, fa, he and ur), and `style:rfc-language-tag`
where those cannot say the tag. A tag is read in any letter case and written in the usual one there
(`ZH-hant-tw` as zh, Hant, TW); a country is two letters or three digits, any other subtag (`zh-yue`)
makes it one they cannot say. Properties without text are left out. `meta:generator` is
"RayoMD/VERSION" (0.0.0 in the core tests).

## Styles

Everything has a **named style**, by LibreOffice's names where it has one: `Text_20_body`,
`Heading_20_1`..`6` (with `style:default-outline-level`), `Title`, `Part_20_Title` (a book's part), `Quotations`,
`Alert_20_Note`, `Tip`, `Important`, `Warning`, `Caution`, `Hint` and `Cite` (the DOCX's), `Quotation_20_Text`,
`List_20_Text`, `Preformatted_20_Text`, `Formula_20_Source`, `Horizontal_20_Line`, `Figure`,
`Quotation_20_Heading_20_1`..`6` (the PDF's smaller sizes, without an outline level),
`Table_20_Contents`, `Table_20_Heading` and both with `_20_Small` and `_20_Smallest` (a crowded table's), `Endnote` or `Footnote`, `Contents_20_Heading`,
`Contents_20_1`..`9`, `Header`, `Footer`, `Gap`; the character styles `Strong_20_Emphasis`,
`Emphasis`, `Strikethrough`, `Underline`, `Highlight`, `Superscript`, `Subscript`,
`Alert_20_Note_20_Title`, ..., `Source_20_Text`, `Source_20_Link`, `Code1`..`Code9`, `Internet_20_link`,
`Visited_20_Internet_20_Link`, `Index_20_Link` and the notes' anchor and symbol; the list styles
`Bullets`, `Numbers` and `Tasks` of ten levels, 18 points apart; the frame styles `Formula`,
`Graphics` and `Frame`. Sizes, colours and spacing are the DOCX's, which are the PDF's
(`MakeColors`); lines are 121 % of Arial's as LibreOffice has them (1.117 times the size), 1.35 times the size, a cell's 113 %.
Code is in no language (`zxx`), so no spelling checker reads it.

East Asian text (`ExportParse::Asian`, as in the DOCX) has a font face of its own, `Asian`: Office's sans serif for it, then macOS's
and Noto's, as LibreOffice took a Korean face for Japanese by itself. Its lines are at least 1.35 times the size
(`style:line-height-at-least`): 16.6 points in LibreOffice at 11.5, where a percentage of the font's gave 20.

An **automatic style** in `content.xml` says only what a named one cannot: a paragraph's alignment, a
page break before it (then without the space over a heading, which LibreOffice drops at a page's top
only where no break is forced) or the document's start, the end of its part of a sentence before a display formula, a diff's tint, the space after a code block and which of its lines
stay together (the first two, the last two), the edge of a filled paragraph in a list item and of what a note holds, no space under an
alert's title, lists whose text stands elsewhere than the named styles' (`L1`: a list of wide numbers, and what is in it, as in
the DOCX; the lists of a note), tables, their columns (a style a width) and cells, the bars and
tab stops of what a note holds, and the frames. Each is noted once, by its facts
(`Builder::Impl::Automatic`), when the text first names it.

## Text

| Markdown | OpenDocument |
|---|---|
| headings | `text:h` in `Heading_20_N` (in a quote `text:p`: no part of the outline, as in the DOCX), a bookmark `_hN` at its start, to which GitHub's slugs resolve |
| paragraphs | `text:p` in `Text_20_body`; a line feed is a `text:line-break` |
| emphasis, code, marks, scripts | a `text:span` for each of a run's formats, nested |
| blanks, tabs | a run of them is one blank, and none at a line's start, as Markdown's readers show it (`FlowingText`); in code they stay: a blank after a blank or at a line's start as `text:s`, which readers would otherwise drop, tabs as `text:tab` |
| lists | `text:list` in `Bullets` or `Numbers`, nested ones inside the item, its other blocks too; an item whose number does not follow the one before it, and the first of a numbered list after another one or a table in the same item, has `text:start-value` |
| task lists | ☐ U+2610 and ☑ U+2611 and a blank before the text, in the list style `Tasks`, which has no label; so are items with a number below 0, which ODF cannot count, or above 32,767, past which LibreOffice reads no `text:start-value` |
| a table or a quote's box in a list item | no list may hold one: the lists around it end, the table stands at the item's text edge, and what follows opens them again, the outermost with `text:continue-list` naming the one before (each has an `xml:id`), the levels down to the item as `text:list-header`, which has no label; an item after it on an inner level says its number |
| quotes, alerts, callouts | as in the DOCX: paragraphs in `Quotations` with the bar as left border, or a one-cell table when the quote holds other blocks, the bar, the text and the space around it at the same places (in a note: see Notes); a box that ends another has no space under it |
| code | a paragraph a line in `Preformatted_20_Text`, whose fills join into one box; tab stops every four characters from the text's edge, the padding and the border counted in, each a twentieth of a point nearer than four characters are wide, so that text that ends at one goes on to the next; highlighted code as spans in `Code1`..`Code9`; two filled blocks in a row are kept apart by a hairline paragraph (`Gap`), as LibreOffice joins paragraphs with the same borders, their space too |
| tables | `table:table` as wide as the text (`table:align="margins"`), columns by their content (`TableColumns`, as in the DOCX; `style:rel-column-width`), collapsing borders, the header row in `table:table-header-rows`, cell alignment on the paragraphs; a cell says no value type, which is text's |
| rules, HTML anchors, page breaks | a paragraph with a bottom border; a bookmark `_aN`; `fo:break-before` on what follows, a paragraph or a table |
| links | `text:a` to `#bookmark`, or to an external URL by the EPUB's rules (`HasScheme`, `UsableAuthority`, `AppendExternalUrl`); a relative one to a file beside the ODT, from within the package as ODF has it (`../docs/a.md`, `FileLink`); others keep their text |

An item that begins with a heading is that heading, a book's part a page with its title, as in the DOCX.

Quotes three deep that hold other blocks are boxes in boxes: where a page ends inside the innermost,
LibreOffice's layout can leave out the rest of it (2 of 247 random documents). The text is in the file.

A book's files begin a page each; its links resolve through `BookFileOfLink`. Obsidian's dialect,
embeds, `--hide-tags`, `--backlinks`, `--number-headings` and `--page-break-before` act in or before
the parse, as for the PDF.

## Math

A formula is an embedded object, `FormulaN/content.xml`, in a frame that stands in the line as a
character. `AppendMathMl` (`mathml.cpp`) writes it from the math parser's node tree (`ParseMath`, the
PDF's parse), the structure of the TeX and not a layout, twice in one walk:

- **MathML**, for every reader. Digits that follow each other are one `mn`; letters `mi` with a
  `mathvariant` where they are not in italics; `\mathbb` and `\mathcal` their Unicode letters (ℝ, 𝒜);
  relations and operators `mo`, negated ones by their own character or U+0338; `\text` and `\tag`
  `mtext`, blanks at its ends no-break spaces; scripts `msub`, `msup`, `msubsup`, limits `munder`,
  `mover`, `munderover`; `mfrac` (`linethickness="0"` for `\binom`), `msqrt`, `mroot`; `\left`,
  `\middle`, `\right` an `mrow` of stretchy fences, `\big`'s delimiters `stretchy="false"`; accents
  `mover accent="true"`; `menclose`, `mphantom`; environments `mtable` with their columns' alignment.
  `\hline` and column rules are left out.
- **StarMath 5.0**, LibreOffice Math's own language, as the `annotation` LibreOffice writes beside its
  MathML and reads in place of it. LibreOffice lays a formula out from that text in any case; what it
  makes of MathML alone loses every accent (`\hat{a}` is shown as *a*), draws a bar in `\binom` and an
  inverted question mark wherever a relation lacks an operand (an aligned "= b"). Here a letter in
  italics stands bare and everything else is quoted text or a group in braces, so no operator can miss
  an operand and no name is taken for a word of the language. A backslash is written ∖ (U+2216): before
  the closing quote StarMath would take it for an escape and the rest of the formula for text. A
  fraction in text style is set at 0.7 of the size, as TeX does; `\cancel` is a line across, `\boxed`
  lines around.

**The frame** (`MathMlBox`). LibreOffice stretches a formula to its frame and puts the frame where
`svg:y` says over the baseline, provided the frame's style is an automatic one of `content.xml`
(`fr1`: `style:vertical-pos="from-top"`, `style:vertical-rel="baseline"`). So the frame must have
the size LibreOffice would give the formula, or it is squeezed and leaves the line. `mathml.cpp`
estimates it while it writes: advances of the formula fonts (Times metrics, which LibreOffice's
Liberation Serif has) and LibreOffice's rules, measured on 26.8 (a line of text 0.895 em above and
0.218 em below the baseline, 0.1 em between terms, scripts at 0.6 of the size and 0.2 em over or
under, a fraction's bar 0.28 em up, rows 0.082 em apart around 0.247 em). On every formula of
`tester.md` and of the math tests, inline and displayed (some 750), the baselines are within half a
point, eight widths in ten within 3 %, and LibreOffice shows no error mark.
The size is that of the text around: the body's, a heading's, a cell's (9.6 points), a note's (0.85 of
the body's). A formula wider than its line or higher than the page is made smaller to half its size;
past that, past the parser's limits and past the build's, its TeX is shown: inline as code, a display
formula a paragraph a line in `Formula_20_Source`. A display formula is a centred paragraph of its
own; one inside a sentence too, before which the sentence's paragraph ends and after which it goes on
in another, without space between them (the first thing in a list item stays inline). Where the text's
colour is not as good as black (a theme's, a quote's) the formula has it: `mathcolor`, and in StarMath
`color rgb`, which LibreOffice 26.8 reads. The frame's `svg:title` is the TeX.

## Notes

The first reference to a note in the text is an ODF note there (`text:note`, class `endnote`, with
`--footnotes=page` `footnote`), which holds the note's paragraphs and numbers itself 1, 2, 3
(`text:notes-configuration`: "1." in the link's colour before the note, as in the PDF), a book's on from file to file; a later reference, and one inside a note,
is the note's number raised, linking to its bookmark. Its blocks after the first paragraph are set in by 16 points, as in the PDF. A note that only notes refer to stands with its
number at the end of the one the text refers to that led there first, numbered after the text's; a note
never referred to follows its file's text. The numbers are those of the parse (`NoteLabel`), so a
single document's are the PDF's, also where a note refers to a later one.

LibreOffice leaves a table in a note out, so a note has none: a table is a paragraph a row, its cells
at tab stops where the columns would begin, the header bold; a quote that holds other blocks is no box,
but each of its paragraphs, items, rows and lines of code has the bar, at one edge.

## Table of contents

`[TOC]`, `[[_TOC_]]` and `--toc` write a `text:table-of-content`: its source the headings down to the
level `--toc-depth` gives (Tools > Update updates it; a title heading, which the table leaves out, is
then listed too, as ODF has no lower end), its body the entries, each a link to its heading and, after
a dotted tab, a `text:bookmark-ref` to its page. LibreOffice fills those in when it lays the document
out, so the numbers are right without an update; a reader that does not shows none. A book's parts are entries too and
link to their pages.

## Pictures

What is read, its size and limits are the DOCX's (`PictureStore`, `FitPicture`). A picture is a
`draw:frame` that stands in the line as a character, its alt text the `svg:title`, a linked one inside
`draw:a`; one in a sentence, a list item or a cell stands there. An SVG (an SVG file, a Mermaid diagram) has two `draw:image`, the SVG and the PNG that
`FormRasterizer` draws of it; a reader takes the first it can show.

## Page layout and themes

- The page size and margins, `style:print-orientation`, and with `--page-numbers` a footer with
  `text:page-number`. A header and a footer reach half a margin into the margins; the text keeps the
  PDF's edges.
- A theme's font is named by its family for all scripts, code keeps Courier New; `--embed-fonts`
  adds its TrueType faces (`ReadThemeFaces`, shared with DOCX) to the font face as `svg:font-face-src`.
- Header and footer fields (`BandPieces`, shared with DOCX) at the left, a centre and a right tab
  stop; `{page}` `text:page-number`, `{pages}` `text:page-count`; the logo as a picture.
- The cover is a page on a master page `Cover` of its own, without header and footer, laid out as the
  DOCX's, the author and the date in a frame at the foot of the text area. It is page 0 and the text
  begins at 1: LibreOffice puts an empty page between two pages with odd numbers. `{pages}` is then a
  reference to the page of a bookmark `_end` where the document, or its last endnote, ends: a count
  of all pages would have the cover in it.

PDF only, ignored for ODT: `--compress`, `--fast-images`, `--pdfa`, `--pdfua`, `--embed-source`.

## What it leaves

Text from the right stands at the left, as in the DOCX: no style has `style:writing-mode`.

Task boxes are characters without a click, and `--number-headings` writes text, not Writer's outline numbering, both as in the DOCX.

## Limits

| Limit | Value | Past it |
|---|---|---|
| source | 128 MiB of Markdown (a book: the sum of its files) | `SourceTooLarge` |
| one image, all images, diagrams, drawing a PNG | the DOCX's | alt text, a diagram its code |
| formulas and media files, together | 50,000 | the TeX as code; alt text, a diagram its code |
| MathML | 64 MiB a build | the TeX as code |
| list levels | 10 have labels and indents of their own, all ODF has | deeper ones stand at the tenth's |
| embedded fonts | 32 MiB | the face is left out |
| output | 1 GiB of text, formulas and pictures, counted as they are written | `OutputTooLarge`, writing stops there |

`PdfOptions::cancel` is asked in the block loop, each inline run, image reads and the notes; a
cancelled build returns `Cancelled` without bytes.

## API and command line

```cpp
BuildResult BuildOdt(const std::string& markdown, const PdfOptions& options, std::string& odtBytes);
BuildResult BuildBookOdt(const Book& book, const PdfOptions& options, std::string& odtBytes);
```

`BuildResult::pages` is 0: the reader decides the pages. `--format=odt`, or an output named `.odt`,
in every mode of both command lines; `--skip-unchanged` as for a DOCX; `--bench --format=odt`.

## Build

`RAYOMD_FORMATS` with `odt` compiles `odt.cpp` and `odt_body.cpp` at `-Os` and `mathml.cpp` with the
math units' small-step options (`RAYOMD_ODT_SOURCES`), the package code all formats without pages
share, and `font_names.cpp`, `math_text.cpp`, `picture_store.cpp` and the rasterizer, which it shares
with DOCX. The core tests and fuzz targets need all formats.

## Validation

- Core check 149 (`tests/odt_tests.inc`): the package, metadata, languages, cancellation; text
  markup and automatic styles; the space between blocks and what the styles say of them, East Asian text (`CheckSpaces`); the numbers of lists around tables, counted as LibreOffice counts them
  (`OdtChecks::ListLabels`); notes, their numbers and what they hold; the table of contents; each
  construct's MathML and StarMath, the frames, formulas past the limits; pictures; page setup,
  `--black-text`; a theme's font, bands and cover; a book; linear time, media files past the limit.
- Fuzz target `buildodt`: BuildPdf's inputs and options through `OdtChecks::Problems`; `buildbook`
  builds each book as an ODT too, `theme` its document with each theme.
- `tests/verify_cli.py` (`verify_odt`): format choice, books, standard input and output, a theme,
  pictures, batches and `--skip-unchanged`, `--serve --json`, `--bench`; with `ODF_VALIDATOR` set
  (`java -jar odfvalidator-0.13.0-jar-with-dependencies.jar`) the validator on documents without
  formulas, with `SOFFICE` LibreOffice's PDF, which must hold every heading, every word of the notes and
  no inverted question mark.
- After a change to `mathml.cpp`, and with a new LibreOffice: compare the frames with the size and
  baseline LibreOffice itself gives each formula (over UNO: an embedded object's
  `getVisualAreaSize(1)` in twips and its model's `BaseLine` in 1/100 mm, at its base size of 12
  points), and look at the pages.
