# Native DOCX output

RayoMD writes **DOCX** (Office Open XML WordprocessingML, ECMA-376 Transitional) from the same
parse that its PDF renderers draw and its EPUB writer reads: the block tree of `ParseMarkdown`, its
footnotes and the inline runs of `ParseInlineRuns`. Word lays the text out, so no PDF layout runs:
no fonts are measured, no pages are cut, and nothing of `tiny_pdf.cpp`'s renderers is used. The
markup is appended into buffers in one pass and zipped by RayoMD's own ZIP writer and DEFLATE
encoder: no DOM, no reference document, no external tool.

This file is the engineering contract for the format. Keep it accurate when the writer, the CLI or
the build change.

## Guarantees

- **The same input and options give the same bytes.** ZIP entries carry the fixed time
  1980-01-01 00:00. `dcterms:created` and `dcterms:modified` are the front matter's `date` when it
  reads as a date, else `SOURCE_DATE_EPOCH`, else 2000-01-01T00:00:00Z (`PackageDate`, as the
  EPUB's). No clock and no file time enters a DOCX; the bytes do not depend on how many CPUs
  deflate the parts.
- **The PDF and the EPUB do not change.** DOCX touches no file of the PDF renderers; what it
  shares with EPUB (`xml_text.cpp`, `export_shared.cpp`) moved there with the EPUB corpus
  byte-identical and EPUB timings within noise.
- **Every DOCX is one Word opens.** The checks of `tests/docx_checks.h` hold for every build in
  the core tests and the fuzz target: every part well formed and of a content type, every internal
  relationship's target in the package, bookmark names valid (a letter or `_` first, at most 40
  characters) and unique with every `w:bookmarkStart` ended, every `w:anchor` naming a bookmark,
  `wp:docPr` ids unique from 1, every `w:numId` and note id defined, every `r:id` and `r:embed`
  a relationship of its part, Office Math only inside paragraphs and never nested. Characters XML
  1.0 forbids and the parser's sentinels are never written (`AppendXmlText`, as the EPUB's). CI
  runs the Open XML SDK's validator (`tests/docx_validator`, `FileFormatVersions.Microsoft365`,
  zero errors) and LibreOffice's `--convert-to pdf` on the test documents.
- **Hostile input fails closed.** Every limit below either shows a fallback (alt text, TeX source,
  code) or ends the build with an error; nothing crashes, hangs or grows without bound.

## Package

```
[Content_Types].xml           Default by extension (rels, xml, each picture type), Override by part
_rels/.rels                   the document, core and app properties
word/document.xml             the body and the section
word/_rels/document.xml.rels
word/styles.xml               every style the body names
word/settings.xml             compatibilityMode 15, the notes' separators, Office Math's settings
word/numbering.xml            only with a list
word/endnotes.xml             only with notes; footnotes.xml with --footnotes=page; their .rels with links
word/footer1.xml              only with --page-numbers
docProps/core.xml, app.xml
word/media/imageN.png|jpg|gif
```

Only the parts a document uses are written; relationship ids of the fixed parts are names
(`rIdStyles`, `rIdNumbering`, ...), those of links and pictures `rId1`, `rId2`, ... in order. The
XML and relationship parts are deflated by `Flate::ZlibCompress` (stored when that is not
smaller), on the helper threads as the EPUB's entries (`ZipPackage`); pictures are stored.

## Metadata

From the front matter, as the PDF's `/Info` reads it (`FrontMatterMetadata`): `title` (else the
first heading, else the file name) to `dc:title`, `author` to `dc:creator` (several joined by
"; "), `subject` to `dc:subject`, `description` to `dc:description`, `keywords` to `cp:keywords`,
`lang` (a well-formed RFC 5646 tag, `IsLanguageTag`) to `dc:language` and to the document's
default `w:lang`, in the attribute of its script (East Asian for zh, ja and ko, complex for ar,
fa, he and ur). Properties that would write no text are left out. `app.xml` names
"RayoMD VERSION" (0.0.0 in the core tests).

## Body

| Markdown | WordprocessingML |
|---|---|
| headings | styles `Heading1`..`Heading6` (Word's "heading N", `w:outlineLvl` N−1, the PDF's sizes and spacing); a bookmark `_hN` around the text, to which GitHub's slugs (`HeadingSlug`) resolve |
| paragraphs | style `BodyText`; centred and right alignment as `w:jc` |
| lists | `numbering.xml`: one definition of bullets (•, ◦, ▪ by depth, in the text font) and one of numbers, an instance (`w:num`) a list with `w:startOverride` at its first number; a numbered item whose number does not follow the one before starts an instance at its number, so every item shows the number the PDF shows; nine levels; an item's other blocks at its text's edge |
| task lists | ☐ U+2610 and ☑ U+2611 and a space before the text, in the text font, without a list marker |
| quotes | a quote of paragraphs as paragraphs in style `Quote`, the bar a left border on the quote's fill; a quote that holds other blocks (lists, code, tables, quotes) as a one-cell table whose left border is the bar, its paragraphs in `QuoteText`, so the bar stays beside the indents |
| GitHub alerts, Obsidian callouts | the same in the alert's colour, under its title in bold (kept with what follows) |
| code | style `SourceCode`, a paragraph a line (so a diff's added and removed lines take their tints), the code's fill as a box around the block; tabs as `w:tab` on stops every four columns; highlighted code as a run a stretch of one colour in nine character styles (`CodeToken1`..`9`, GitHub's light theme by `kCodeColorOfClass`); `--no-highlight` and unknown languages plain |
| Mermaid | the code block (SVG pictures need a PNG beside them, not written yet) |
| math | Office Math, see [Math](#math) |
| tables | `w:tbl` in style `Table`, columns of equal width across the text as the PDF draws them, the header row (`w:tblHeader`) repeated on each page and filled, cell alignment as `w:jc`; two tables in a row stay two (a hairline paragraph between them, which Word and LibreOffice would otherwise join) |
| rules | an empty paragraph with a bottom border (`HorizontalRule`) |
| images | see [Images](#images) |
| HTML anchors | a bookmark `_aN` where the next block starts |
| page breaks | `w:pageBreakBefore` on the next paragraph, where something follows the break and something came before it (the PDF's rule); `--page-break-before=hN` the same |
| `[TOC]`, `--toc` | see [Table of contents](#table-of-contents) |
| `--number-headings` | the number as text before the heading's text, in the table of contents too |
| inline | `w:b`, `w:i`, `w:strike`, `w:u`, `<mark>` as a fill, `w:vertAlign` for `<sup>`/`<sub>`, inline code in `VerbatimChar`, `<br>` and the text's line feeds as `w:br`; runs of one format that follow each other are one `w:r` |
| status symbols | U+2705, U+26A0 and U+274C as written (`KeepSymbolsScope`), as in the EPUB |

Bookmark names are generated, short and hidden (a leading `_`): `_fN` a file's top, `_hN`
headings, `_aN` HTML ids, `_nN` notes, `_rN` a note's first reference.

## Links

External targets are those the EPUB links: every one has passed `Html::SafeUrl`, names its scheme
and has an authority URL parsers take (`UsableAuthority`, `AppendExternalUrl`), written as a
relationship with `TargetMode="External"` of the part that holds the link (the notes have their
own). Targets longer than 2,048 bytes keep their text without a link: Word refuses hyperlink
targets much longer than a browser's 2,083 characters. A `#fragment` resolves by the PDF's rules
(headings, HTML ids, notes) to `w:anchor`; one that resolves to nothing, and a relative link that
names no file of the book, keep their text without a link. A book's links between files resolve
through `BookFileOfLink` to the file's heading, or to its top. Obsidian's dialect, embeds,
`--hide-tags` and `--backlinks` work as for the PDF: they act in or before the parse.

## Math

A formula is written as Office Math (OMML) from the math parser's node tree (`ParseMath`, the
PDF's parse, `omml.cpp`): the structure of the TeX, not a layout, so Word lays it out in its math
font (`m:mathFont` Cambria Math in `settings.xml`) and the formula stays editable. An inline
formula is an `m:oMath` in its paragraph; a display formula (`$$`, `\[`, a `math` fence) a
paragraph holding one `m:oMathPara`, centred; one inside a sentence an `m:oMathPara` there. A
paragraph, heading or cell that holds only inline formulas ends with a U+200B run, as Word sets
the formula of a paragraph of nothing else in display style.

| TeX | OMML |
|---|---|
| letters, digits, symbols | `m:r`, each glyph's character (`MathGlyphUnicode`: what its ToUnicode CMap maps it to; composites such as `\mp`, `\ll`, `\mapsto` by `kMathCompositeUnicode`, generated); runs of one style joined; italic letters plain, upright ones `m:sty p`, bold `b` or `bi`; `\mathbb` and `\mathcal` as `m:scr` double-struck and script |
| `\not`, negated relations | the negated character where Unicode has one (≰, ∉, ⊄), else U+0338 after the character |
| spaces | U+2001 em quads, then an en, three-per-em, four-per-em or thin space by width |
| `^`, `_`, primes | `m:sSup`, `m:sSub`, `m:sSubSup`, primes (′) first in the superscript; limits above and below (display style, `\limits`) as `m:limUpp` and `m:limLow` |
| ∫ ∬ ∭ ∮ ∯ ∰ ∏ ∐ ∑ with scripts | `m:nary` (`undOvr` with limits, else `subSup`), its argument the next item; other big operators keep their scripts, as LibreOffice reads `m:nary` of these nine only |
| `\sin`, `\lim`, `\operatorname` | `m:func`, the name upright (and its limits) in `m:fName`, the next item its argument |
| `\frac`, `\binom`, `\over`, `\choose` | `m:f` (`noBar` without a bar), a binomial in `m:d` |
| `\sqrt`, `\sqrt[n]` | `m:rad` (`degHide` without an index) |
| `\left`, `\middle`, `\right`; bars in pairs | `m:d` with its delimiters (empty for `.`), the parts between `\middle` delimiters of one kind an `m:e` each (`m:sepChr`); `|x|` and `\|v\|` as `m:d` too, as LibreOffice reads a lone `|` as "or"; `\mid` the divides bar U+2223 |
| `\big` delimiters | the delimiter's character |
| accents | `m:acc` with the combining character (hat, check, tilde, acute, grave, dot, two dots, breve, bar U+0305, ring, vector U+20D7, three dots) |
| `\overline`, `\underline`; `\overrightarrow` and kin; braces | `m:bar`; `m:acc` with the arrow; `m:groupChr` ⏞ or ⏟, their scripts limits |
| `\overset`, `\underset`, `\stackrel`, `\xrightarrow` | `m:limUpp`, `m:limLow` (the arrow its base) |
| `\boxed`; `\cancel`, `\bcancel`, `\xcancel` | `m:borderBox`; one with its sides hidden and struck through |
| `\phantom`, `\hphantom`, `\vphantom` | `m:phant` hidden (LibreOffice leaves it out) |
| `\text` | `m:r` with `m:nor` (text in the text font), bold and italic as `w:b`, `w:i` |
| environments | rows of one cell (`gather`, `equation`, `multline`) as `m:eqArr`; rows of several (`aligned`, `cases`, matrices, `array`) as `m:m` with their columns' alignment, aligned pairs without a gap between their columns; their delimiters as `m:d`. TeX's `&` is not Office Math's alignment mark in `m:eqArr`, which LibreOffice shows as "∧" and an error |
| `\tag` | two em quads and "(n)" after the formula or its row (how Word stores its own equation numbers in OMML is not documented) |

No argument is empty: an empty one, and TeX's empty group (`{}=`), is U+200B, kept with
`xml:space="preserve"` (LibreOffice trims U+2000 to U+200B as white space and shows an empty
argument as a placeholder). An `m:oMath` is never inside another. Operators in a row (∑∑∑,
`\sin\sin x`) take their arguments only eight deep, so the writer's depth stays bounded by the
parser's nesting. A formula past the parser's limits (its source fallback), and those past the
build's 64 MiB of Office Math, show their TeX as code: inline in `VerbatimChar`, a display formula
a paragraph a line in `MathSource`.

## Notes

`--footnotes=end` (the default) writes Word endnotes (`endnotes.xml`, numbered 1, 2, 3 as the PDF
numbers them), `--footnotes=page` footnotes (`footnotes.xml`). The separators have ids −1 and 0, as
Word writes them, and `settings.xml` lists them. The first reference to a note in the text is
Word's note reference (its number Word's); a later reference, and one inside a note, is the note's
number raised, linking to the note. A note that only notes refer to follows the first note that
does, numbered after the notes Word numbers; a note never referred to follows its file's text. A
link in a note, a list or a table inside it works as in the text.

## Table of contents

`[TOC]`, `[[_TOC_]]` and `--toc` (first, or after a title heading) write Word's table: a `w:sdt`
gallery "Table of Contents" around a TOC field (`TOC \o "A-B" \h \z \u`, its levels those of the
headings it lists, `--toc-depth` of them from the table's top level) whose result already holds
the entries, each a link to its heading's bookmark in style `TOCn`, and which is marked dirty:
Word offers to update it and adds page numbers; LibreOffice and other readers that do not update
fields show the entries as written. A book's `--toc` puts it on a page of its own after the title
page, as the PDF does.

## Images

- Local images resolve and are confined by the PDF's rules (`LocalImagePolicy`, shared), a
  book's and an embed's from their own folders; URL images only with `--allow-url-images`, under
  the same address filters and deadlines, and are always embedded.
- PNG, JPEG and GIF are stored as they are, their type from their magic bytes, their pixel size
  from their headers (`ImagePixelSize`); pixels are never decoded. A picture is sized as the PDF
  sizes it: 96 pixels to the inch (the file's resolution and EXIF orientation are not read, as in
  the PDF), an `<img>`'s width and height (`ApplySizeHints`), then fitted to the text width and
  the page's height. It is an inline `wp:inline` drawing (no floating objects), its alt text the
  `descr`, centred (`Figure`); a linked image inside `w:hyperlink`; image rows side by side in one
  paragraph.
- WebP and SVG files (not yet), a picture that cannot be read, decoded or reached, and one past
  the limits show their alt text, as the PDF does, and count in `failedImages`.
- A file is read once a build however its path is spelled; the same file is one media part.

## Style

`styles.xml` defines every style the body names, by Word's names so that Word takes its built-in
styles' roles (headings, "Quote", "Hyperlink", "toc N", "endnote text"): Arial for text and Courier
New for code (Helvetica's and Courier's metrics, which the PDF's standard fonts have; LibreOffice
takes Liberation Sans and Mono), the style's body size (11.5 points, 10.5 for `tech`), the PDF's
heading sizes and spacing, line height 1.35, the colours of the PDF and the EPUB (`MakeColors`:
heading, link, accent and the Rayo palette where a theme sets them). `--black-text` writes greys,
as the PDF does. `--page-size` (a long page, `WIDTHxauto`, takes its nominal height, width × √2),
`--margin` and landscape sizes set the section (`w:pgSz`, `w:orient`, `w:pgMar`);
`--page-numbers` a footer with a centred `PAGE` field.

PDF only, ignored for DOCX (so one set of batch flags serves all formats): `--compress`,
`--fast-images`, `--pdfa`, `--pdfua`, `--embed-source`; a theme's fonts, header and footer bands,
logo and cover are not written yet.

## Limits

| Limit | Value | Past it |
|---|---|---|
| source | 128 MiB of Markdown (as the PDF; a book: the sum of its files) | `SourceTooLarge` |
| one image | 32 MiB (`kMaxImageBytes`) | alt text |
| all images | 256 MiB | alt text |
| media files | 50,000 | alt text |
| link target | 2,048 bytes | text without a link |
| output | 1 GiB of body and notes, counted as they are written | `OutputTooLarge` (`BuildError` 10, exit 20), writing stops there |
| Office Math | 64 MiB a build | the formula's TeX as code |

`PdfOptions::cancel` is asked in the block loop, each inline run, image reads and the notes; a
cancelled build returns `Cancelled` without bytes.

## API

```cpp
BuildResult BuildDocx(const std::string& markdown, const PdfOptions& options, std::string& docxBytes);
BuildResult BuildBookDocx(const Book& book, const PdfOptions& options, std::string& docxBytes);
```

`PdfOptions` stays the one options type; `BuildResult::pages` is 0: Word decides the pages.

## Command line

- `--format=pdf|epub|docx`. Without it an output named `.pdf`, `.epub` or `.docx` (any case)
  decides, else the build's first format (PDF, else EPUB, else DOCX). `--format=X` with an output
  named with another format's extension is exit 2. Default outputs, folders and batches take the
  format's extension.
- `--stdin`, `--stdin-batch`, `--batch`, `--serve`, `--serve --json` (a request's `args` may hold
  `--format`) and `--book` take the format. `--skip-unchanged` takes a DOCX as up to date when it
  is newer than its Markdown and ends in the ZIP end-of-central-directory record.
- `--bench --format=docx` measures DOCX builds; `--doctor` prints `formats=`.

## Build

`RAYOMD_FORMATS` (CMake list, default `pdf;epub;docx`) compiles a format's sources only when it is
listed and defines `RAYOMD_FORMAT_DOCX` to 0 or 1; `docx.cpp`, `docx_body.cpp` and `image_info.cpp`
are built at `-Os`, `omml.cpp` with the math units' small-step options, with the EPUB's package
code (`export_shared.cpp`, `xml_text.cpp`, `zip_writer.cpp`) when either format is built. The core
tests and fuzz targets need all three formats. CI builds the default and each format alone.

## Validation

- Core checks 141 and 142 (`tests/docx_tests.inc`): the package, metadata, dates, determinism,
  limits and cancellation; blocks, notes, the table of contents, pictures, page setup, books,
  hostile links, Obsidian's syntax, a warm thread against a fresh one; Office Math (`CheckDocxMath`:
  each construct's markup, the U+200B rules, a formula past the limits, every formula of
  `tester.md`).
- Fuzz target `builddocx` (`tests/fuzz/fuzz_public.cpp`): BuildPdf's inputs and options as a DOCX
  through `DocxChecks::Problems`; `buildbook` builds each book as a DOCX too.
- `tests/verify_cli.py`: format choice, books, standard input and output, batches and
  `--skip-unchanged`, `--serve --json`, `--bench`; with `DOCX_VALIDATOR` and `SOFFICE` set, the
  Open XML SDK's validator and LibreOffice on `tester.md` and a book.
- By hand before a release: Word 365 (Windows, Mac), Word 2016, LibreOffice and Google Docs open
  the test documents without a repair prompt.
