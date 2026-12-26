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
  deflate the parts. The PNG of a picture with text depends on the font the system offers for it
  (see [SVG pictures](#svg-pictures)), as the PDF's Unicode text does.
- **The PDF and the EPUB do not change.** DOCX touches no file of the PDF renderers; what the
  formats share is in units of its own (`export_parse.cpp`, `export_shared.cpp`, `xml_text.cpp`,
  `style_colors.cpp`; with PPTX and ODT `picture_store.cpp`, `form_raster.cpp`, `font_names.cpp`,
  with PPTX `omml.cpp` and `opc.cpp`), moved there with every format's corpus byte-identical.
- **Every DOCX is one Word opens.** The checks of `tests/docx_checks.h` hold for every build in
  the core tests and the fuzz target: every part well formed and of a content type, every internal
  relationship's target in the package, bookmark names valid (a letter or `_` first, at most 40
  characters) and unique with every `w:bookmarkStart` ended, every `w:anchor` and page number (`PAGEREF`) naming a
  bookmark, tables as wide as their columns,
  `wp:docPr` ids unique from 1, every style, `w:numId` and note id defined, every `r:id` and `r:embed`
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
word/settings.xml             compatibilityMode 15, the notes' separators, Office Math's settings, embedded fonts
word/numbering.xml            only with a list
word/endnotes.xml             only with notes; footnotes.xml with --footnotes=page; their .rels with links
word/header1.xml              only with a theme's header fields; its .rels with the logo
word/footer1.xml              only with a theme's footer fields or --page-numbers; its .rels with the logo
word/fontTable.xml            only with --embed-fonts and a theme's TrueType font; its .rels
word/fonts/fontN.odttf        the embedded faces, obfuscated
docProps/core.xml, app.xml
word/media/imageN.png|jpg|gif the pictures; an SVG as imageN.svg with the PNG of it after it
```

Only the parts a document uses are written; relationship ids of the fixed parts are names
(`rIdStyles`, `rIdNumbering`, ...), those of links and pictures `rId1`, `rId2`, ... in order. The
XML and relationship parts are deflated by `Flate::DeflatePart` (stored when that is not
smaller), on the helper threads as the EPUB's entries (`ZipPackage`); pictures are stored. The parts
that the default options always give are in the binary deflated already, by zopfli
(`packed_parts.inc`), and so are the pieces that every document has alike: the starts of `[Content_Types].xml`,
`document.xml`, `document.xml.rels`, `numbering.xml` (all of it but the numbered lists' instances), `endnotes.xml`, `core.xml`
and `app.xml`, and the ends of the first two lists of parts and of `core.xml`. An export never writes those (`PartWriter`), only what
stands between them. From 128 KiB of body, where the process has a CPU to spare, `document.xml` is
deflated on a helper while it is written (`EntryStream`): the writer hands its buffer over at paragraph
ends, and each DEFLATE block is compressed once its bytes and a few after them have come
(`Flate::PartStream`), the blocks `DeflatePart` makes of the whole part. The bytes are the same either way. On four CPUs (Ryzen 5 PRO 4650GE,
2026-12-21) fresh exports of bodies from 470 KB to 2.3 MB took 7 to 26 % less time; bodies of
about 220 KB that compress 20 to 37 times took up to 10 % more.

## Metadata

From the front matter, as the PDF's `/Info` reads it (`FrontMatterMetadata`): `title` (else the
first heading, else the file name) to `dc:title`, `author` to `dc:creator` (several joined by
"; "), `subject` to `dc:subject`, `description` to `dc:description`, `keywords` to `cp:keywords`,
`lang` (a well-formed RFC 5646 tag, `IsLanguageTag`) to `dc:language` and to the document's
default `w:lang`, in the attribute of its script (East Asian for zh, ja and ko, complex for ar,
fa, he and ur). A text with East Asian letters under another tag or none has their language as `w:eastAsia` too
(`ExportParse::Asian`: kana is Japanese, hangul Korean, ideographs alone Chinese). Properties that would write no text are left out. `app.xml` names
"RayoMD VERSION" (0.0.0 in the core tests).

## Body

| Markdown | WordprocessingML |
|---|---|
| headings | styles `Heading1`..`Heading6` (Word's "heading N", `w:outlineLvl` N−1, the PDF's sizes and spacing, see [Style](#style); a book's part `PartTitle`, a page of its own with the title in a heading of the first level); a bookmark `_hN` around the text, to which GitHub's slugs (`HeadingSlug`) resolve |
| paragraphs | style `BodyText`; centred and right alignment as `w:jc` |
| lists | `numbering.xml`: one definition of bullets (•, ◦, ▪ by depth, in the text font) and one of numbers; all lists of bullets share an instance (`w:num` 1), a numbered list has its own with `w:startOverride` at its first number; a numbered item whose number does not follow the one before starts an instance at its number, so every item shows the number the PDF shows; nine levels, 18 points apart; a list whose widest number takes more with its full stop and a blank has its text that far from its numbers (`NumberRoom`, a `w:lvl` in its instance), and what is in it follows; an item's other blocks at its text's edge, a code block's box too; an item that begins with a heading is that heading, numbered; one that begins with another block keeps its number's line with it |
| task lists | ☐ U+2610 and ☑ U+2611 and a space before the text, in the text font, without a list marker |
| quotes | a quote of paragraphs as paragraphs in style `Quote`: the bar a left border, borders in the fill's colour at the other sides, by which the fill reaches past the text, and Word and LibreOffice make one box of paragraphs with the same borders, so two quotes in a row have a hairline paragraph between them; a quote that holds other blocks (lists, code, tables, quotes, headings) as a one-cell table whose left border is the bar, so the bar stays beside the indents, its paragraphs in `QuoteText`, its headings in `QuoteHeading1`..`6`, the PDF's smaller sizes, outline level 9 (body text): the document's outline and an updated table of contents have the text's headings only. The box is a table style, `QuoteBox`. In both the bar begins 3.75 points from the text's edge, the text 14, with as much space above, below and at the right (measured in LibreOffice) |
| GitHub alerts, Obsidian callouts | the same in the alert's colour, a style a kind (`AlertNote`, `Tip`, `Important`, `Warning`, `Caution`, `Hint` and `Cite` for the callouts' tip and quote; based on `Quote`; `AlertNoteBox`, ... based on `QuoteBox`), under its title in `AlertNoteTitle`, ... (bold, right on the text and kept with it) |
| code | style `SourceCode`, a paragraph a line (so a diff's added and removed lines take their tints), the code's fill as a box around the block, two blocks in a row kept apart as quotes are; its first two lines on one page and its last two (`w:keepNext`); no word of it for the spelling checker (`w:noProof`, inline code too); tabs as `w:tab` on stops every four columns; highlighted code as a run a stretch of one colour in nine character styles (`CodeToken1`..`9`, GitHub's light theme by `kCodeColorOfClass`); `--no-highlight` and unknown languages plain |
| Mermaid | a picture (see [SVG pictures](#svg-pictures)): the EPUB's SVG of the diagram (`Mermaid::ToSvg`, labels on Helvetica's metrics, the theme's palette, greys with `--black-text`) with its PNG, centred in `Figure` as the PDF draws it, its source the alt text; a source is drawn once a build. `--no-diagrams`, a diagram the module refuses and one past the limits are the code block |
| math | Office Math, see [Math](#math) |
| tables | `w:tbl` in style `Table`, as wide as the text, its columns by their content (`TableColumns`: every word whole while they fit side by side, and lines of up to ten em if they do too; words parted at their hyphens before that; where words do not fit, the table is set smaller first, `TableSmall` and then `TableSmallest`, `kTableLooks`: text of 8.5 and 7 points for 9.5, 3 and 2 points beside it for 5; where they do not fit in that, those longer than six tenths of the table are cut, then those of more than a dozen em, then any, and a number only when no word is left to cut; what is left in proportion to what a cell still takes on one line, equally where all are short; a fixed layout with its `w:tblGrid`, as LibreOffice and Google Docs lay no columns out; no cell repeats its width, as in Pandoc's), at most 63 a table, more in further tables, as Word opens no table of more, the header row (`w:tblHeader`) repeated on each page and filled, no row cut by a page (`w:cantSplit`, on each row: LibreOffice does not take it from the table's style), cell alignment as `w:jc`; two tables in a row stay two, as far apart as text is below one (a paragraph of 1 point, style `Gap`, between them, as Word and LibreOffice would otherwise join them); the borders, the header's fill and the cells' margins are the style's alone, so a table design chosen in Word replaces them |
| rules | an empty paragraph with a bottom border (`HorizontalRule`) |
| images | see [Images](#images) |
| HTML anchors | a bookmark `_aN` where the next block starts |
| page breaks | `w:pageBreakBefore` on the next paragraph, where something follows the break and something came before it (the PDF's rule), before a table on a `Gap`; `--page-break-before=hN` the same |
| `[TOC]`, `--toc` | see [Table of contents](#table-of-contents) |
| `--number-headings` | the number as text before the heading's text, in the table of contents too |
| inline | `w:b`, `w:i`, `w:strike`, `w:u`, `<mark>` as a fill, `w:vertAlign` for `<sup>`/`<sub>`, inline code in `VerbatimChar`, `<br>` and the text's line feeds as `w:br`; runs of one format that follow each other are one `w:r`; a run of blanks and tabs is one blank, and none at a line's start, as Markdown's readers show it (`FlowingText`), but in code |
| status symbols | U+2705, U+26A0 and U+274C as written (`KeepSymbolsScope`), as in the EPUB |

Bookmark names are generated, short and hidden (a leading `_`): `_fN` a file's top, `_hN`
headings, `_aN` HTML ids, `_nN` notes, `_rN` a note's first reference.

## Links

External targets are those the EPUB links: every one has passed `Html::SafeUrl` and has an authority
URL parsers take (`UsableAuthority`, `AppendExternalUrl`), written as a relationship with
`TargetMode="External"` of the part that holds the link (the notes have their own). Targets longer
than 2,048 bytes keep their text without a link: Word refuses hyperlink targets much longer than a
browser's 2,083 characters. A `#fragment` resolves by the PDF's rules (headings, HTML ids, notes) to
`w:anchor`; one that resolves to nothing keeps its text without a link. A book's links between files
resolve through `BookFileOfLink` to the file's heading, or to its top. Any other relative link
(`docs/a.md#part`, `../b.pdf`) stays one, as in the PDF and in HTML: an external relationship with
the relative target, which Word resolves from the DOCX's folder, a book's file's from where the book
is (`FileLink`); `?query` alone and `//host/path`, which Windows takes for a network share, keep
their text. Obsidian's dialect, embeds, `--hide-tags` and `--backlinks` work as for the PDF: they
act in or before the parse.

## Math

A formula is written as Office Math (OMML) from the math parser's node tree (`ParseMath`, the PDF's
parse, `omml.cpp`): the structure of the TeX, not a layout, so Word lays it out in its math font
(`m:mathFont` Cambria Math in `settings.xml`) and the formula stays editable. An inline formula is
an `m:oMath` in its paragraph; a display formula (`$$`, `\[`, a `math` fence) a paragraph holding
one `m:oMathPara`, centred. One inside a sentence has such a paragraph too: the sentence's ends
before it and goes on after it in another without space between them, in a list without a number
(the first thing in a numbered item stays inline, as its number would be centred with it). Its runs
name a colour (`w:color`) where the text's is not as good as black (a theme's, a quote's); Word
takes the style's in any case, LibreOffice shows every formula black. A paragraph, heading or cell
that holds only inline formulas ends with a U+200B run, as Word sets the formula of a paragraph of
nothing else in display style.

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
Word writes them, and `settings.xml` lists them. The first reference to a note in the text is Word's
note reference (its number Word's); a later reference, and one inside a note, is the note's number
raised, linking to the note. The number in front of a note is Word's own (`w:endnoteRef`), raised
and without the PDF's full stop: LibreOffice gives it the look of the reference in the text whatever
its run says, and would show a full stop beside a raised number. A note that only notes refer to
follows the first note that does, numbered after the notes Word numbers; a note never referred to
follows its file's text. A link in a note, a list or a table inside it works as in the text. The blocks of a note after its
first paragraph are set in by 16 points, as in the PDF (LibreOffice leaves a table there at the margin).

## Table of contents

`[TOC]`, `[[_TOC_]]` and `--toc` (first, or after a title heading) write Word's table: a `w:sdt`
gallery "Table of Contents" around a TOC field (`TOC \o "A-B" \h \z \u`, its levels those of the
headings it lists, `--toc-depth` of them from the table's top level) whose result already holds
the entries, each a link to its heading's bookmark in style `TOCn`, and which is marked dirty:
Word offers to update it and adds page numbers; LibreOffice and other readers that do not update
fields show the entries as written, without page numbers (`PAGEREF` fields with their stored text would not help: LibreOffice
shows that text). A book's parts are entries like its files' headings and link to their pages; an update lists a file's
headings at their own level, not under their part. A book's `--toc` puts it on a page of its own after the title
page, as the PDF does.

## Images

- Local images resolve and are confined by the PDF's rules (`LocalImagePolicy`, shared), a
  book's and an embed's from their own folders; URL images only with `--allow-url-images`, under
  the same address filters and deadlines, and are always embedded.
- PNG, JPEG and GIF are stored as they are, their type from their magic bytes, their pixel size
  from their headers (`ImagePixelSize`); only a JPEG that is to be turned (EXIF) or reduced (`--image-dpi`) is written anew
  ([native_photos.md](native_photos.md)). A picture is sized as the PDF
  sizes it: 96 pixels to the inch (the file's resolution is not read, as in
  the PDF), an `<img>`'s width and height (`PlacePicture`), then fitted to the text width and
  the page's height. It is an inline `wp:inline` drawing (no floating objects), its alt text the
  `descr`, centred (`Figure`); a linked image inside `w:hyperlink`; image rows side by side in one
  paragraph, at the left as in the PDF. One among text, in a sentence, a list item or a cell, stands there
  (`KeepPicturesScope`, `InlineMath::Picture`; the PDF has `image: ALT`), in a cell no wider than its column; in a
  heading, whose text the contents repeat, it is its alt text.
- An SVG file, as the PDF takes one (`LooksLikeSvg`), is a picture at its own size in points (see
  [SVG pictures](#svg-pictures)). WebP files, a picture that cannot be read, decoded or reached, an
  SVG the converter refuses, and one past the limits show their alt text, as the PDF does, and count
  in `failedImages`.
- A file is read once a build however its path is spelled; the same file is one media part.

## SVG pictures

An SVG is written twice: as `word/media/imageN.svg`, which the blip names in Office 2016's
drawing extension (`asvg:svgBlip`) and Word 2019 and later and LibreOffice 24.2 and later draw,
and as the PNG after it, the blip's own picture, which older readers draw. An SVG file that the
converter draws but that is not XML as the EPUB stores it (`XmlWellFormed`: an unbound prefix, a
declared encoding other than UTF-8) is its PNG alone.

RayoMD draws the PNG itself, at two pixels a point of the picture's own size (144 dpi when it is
not made smaller): `ConvertSvg` makes of the SVG the form XObject the PDF draws, and
`FormRasterizer` (`form_raster.cpp`) draws that form's operators (paths, fills and strokes
with dashes, clips, opacity, axial gradients, `data:` PNG images, text) with `ContentPainter`
(`content_painter.cpp`), which also draws PNG pages, on `src/raster/`'s anti-aliased scanline
rasterizer, rayomd-gui's. Text is set in a TrueType face with Helvetica's
metrics, each run stretched to its Helvetica width where the SVG's layout put it: the theme's
font and its bold face, `RAYOMD_FONT`, else the first of Liberation Sans, Arial (macOS), DejaVu
Sans, Noto Sans, FreeSans and Roboto that the system has (Arial, Segoe UI or Tahoma on Windows);
without one a picture is drawn without its text. A diagram's labels are measured on Helvetica's
metrics, as in the EPUB, and its SVG names `font-family="Helvetica, Arial, sans-serif"`, so
Word's drawing of the SVG and the PNG show one layout. `data:` JPEG images and OpenType fonts
with PostScript outlines are left out of the PNG.

The PNG is a byte a pixel in a palette of at most 256 colours, with their opacity (`Raster::Palette`,
`IndexedPngEncoder`): a diagram has a few, and its edges mix them in 32 steps of coverage. The form's drawing
calls are kept (`Raster::DisplayList`) and drawn and encoded 128 KB of rows at a time, as a page of PNG output. A form with
an image, a gradient or more colours is drawn in pixels instead and its PNG is RGBA, or RGB when all
are opaque: they are unpremultiplied (four a step with SSE2 where they are clear or opaque, an
edge pixel by a reciprocal, not a division), each row under the image encoder's filter heuristic
(a clear row, and one that repeats the row above, takes its filter without the heuristic's sums;
an RGBA row is scored and filtered over its span of pixels that are not clear: the same bytes),
and deflated in the encoder's fast mode through `ImagePlanesEncoder`: from 2^18 pixels the helper
threads deflate its segments while the building thread filters. The canvas, the pixels and the
rows are kept for the thread from picture to picture (`Kept`; what passes 8 MiB is let go after
the picture), the encoder's buffers too (`KeptMemory`), on 2 MB pages from 512 KB on Linux
(`common/large_room.h`). Letters are masks kept for the drawer (`Raster::GlyphCache`), stretched as
their text is.

A picture drawn is kept for the process (32 MiB in all, 8 MiB a picture) by the faces' files, the
scale and the SVG, with what its drawing took of the build's pixels and decode budget: a later
build takes it where its budgets would allow the drawing and charges them the same, so its DOCX is
the one an uncached build writes; a picture whose `data:` image could not be decoded is not kept.
Its PNG is shared with the package, not copied. With `PdfOptions::imageCacheDirectory` (both
command lines' user cache directory unless `--no-image-cache`) a picture of 32,768 pixels or more
is kept there too, as an entry of the image cache (`*.pic.rimg`, `LoadCachedPicture`) named by the
SHA-256 of that key, with the same facts: a later process takes it as a build takes a kept
picture. Raise `kPictureMagic`'s generation in `image_cache.cpp` with any change to the pixels or
the PNG a picture gets. Where the process has more than one CPU, a file's diagrams are drawn ahead
on the helper threads while its body is written, each as the first picture of a build, and taken
the same way: the build draws one that no helper took yet, and the next waiting one while a helper
draws its own. A document of 16 diagrams (Ryzen 5 PRO 4650GE, 2026-12-21): a fresh export 60 ms
on one CPU and 27 ms on four (75 ms on either before this work), 5.8 ms once its pictures are in
the cache directory (its first export 2 ms more for writing them), and 1.5 ms built again in the
same process, as the GUI's second export of it.

## Style

`styles.xml` defines every style the body names, by Word's names so that Word takes its built-in
styles' roles (headings, "Quote", "Hyperlink", "toc N", "endnote text"): Arial for text and Courier
New for code (Helvetica's and Courier's metrics, which the PDF's standard fonts have; LibreOffice
takes Liberation Sans and Mono), the style's body size (11.5 points, 10.5 for `tech`), the PDF's
heading sizes, line height 1.35, the colours of the PDF and the EPUB (`MakeColors`:
heading, link, accent and the Rayo palette where a theme sets them). `--black-text` writes greys,
as the PDF does. `--page-size` (a long page, `WIDTHxauto`, takes its nominal height, width × √2),
`--margin` and landscape sizes set the section (`w:pgSz`, `w:orient`, `w:pgMar`);
`--page-numbers` a footer with a centred `PAGE` field.

**Space.** Of the space under a paragraph and that over the next Word takes the larger (since Word 2000; the option that adds
them, `doNotUseHTMLParagraphAutoSpacing`, is not among those of compatibility mode 15), LibreOffice the same for a DOCX,
where the PDF adds them. So a heading's style has the PDF's space over it and the 5 points under most text together, and one
that stands under something else (another heading, a code block, a table) says its own `w:before`. A table has no space of
its own: what follows it says 9 points, what follows a quote's box 5. The first paragraph of the document and of a page after a
break has no space over it, as on every other page.

**East Asian text** (by `lang`, else by its letters) is in Office's sans serif for it, `w:eastAsia` Yu Gothic, Microsoft YaHei or
JhengHei, Malgun Gothic, not in the serif Word takes without one; a theme's font keeps it. Those fonts' own lines are
half as high again as Arial's, so lines are at least 1.35 times the size (`w:lineRule="atLeast"`) and not a multiple of
the font's: 21 points in LibreOffice at 11.5, where the multiple gave 25.

PDF only, ignored for DOCX (so one set of batch flags serves all formats): `--compress`,
`--fast-images`, `--pdfa`, `--pdfua`, `--embed-source`.

## Themes

- **Font.** The family of the theme's font (name ID 1 of its name table, the Windows record in US
  English first; a collection's first face; at most 31 characters) is the text's font for all
  scripts (`w:rFonts` ascii, hAnsi, eastAsia, cs); code keeps Courier New and formulas Cambria
  Math. Word and LibreOffice take a family by its name: a reader without the font installed shows
  another, unless `--embed-fonts` embeds it. A file that is no TrueType or OpenType font leaves
  Arial (the PDF refuses it).
- **`--embed-fonts`.** The theme's TrueType faces whose family is the regular face's, whole, at
  most 32 MiB in all, as `word/fonts/fontN.odttf` named in `fontTable.xml` (`embedRegular`,
  `embedBold`, `embedItalic`, `embedBoldItalic`) and `w:embedTrueTypeFonts` in `settings.xml`.
  Each is obfuscated as ECMA-376 part 1, 17.8.1 says: its first 32 bytes XOR the bytes of its
  key, a GUID of its SHA-256, taken from the GUID's text pair by pair from the last (as Word and
  LibreOffice's `FontTable.cxx` read it). OpenType fonts with PostScript outlines are not embedded
  (Word embeds TrueType only), nor is anything when the regular face cannot be.
- **Header and footer.** `header1.xml` and `footer1.xml` (`Header`, `Footer` styles: 9 points in
  the palette's muted colour, a centre and a right tab stop): the left, centre and right fields
  separated by tabs; `{title}`, `{author}`, `{subject}` and `{date}` the document's, `{page}`
  Word's `PAGE` field, `{pages}` `NUMPAGES`, a field that is just `{logo}` the logo (half the
  margin high, at most 24 points, no wider than its third of the line), unknown placeholders as
  written. A field's text stops at the PDF's bytes for its line. Text too long for its slot
  wraps in Word; the PDF cuts it with an ellipsis. With `--page-numbers` an empty footer centre is
  `{page}`.
- **Cover.** A section of its own before the text, without header and footer: the logo a fifth
  of the page down, the title (28 points, the heading colour) 38 % down over a 120-point rule in
  the accent colour, the subject, and the author and the date in a frame at the foot of the text
  area. The text's section numbers its pages from 1 and `{pages}` is `SECTIONPAGES`, the PDF's
  count, which leaves the cover out. LibreOffice does not compute `SECTIONPAGES` and shows the
  field's result, so that is a field it does compute: `PAGEREF _end`, the number of the page on which
  the text ends (LibreOffice finds no page of a bookmark in an endnote, so notes that run on to further pages are not counted there; Word counts them). A book's cover holds its title: no title page follows it.
- **Logo.** PNG, JPEG, GIF or SVG, read once a build; one that cannot be read or drawn counts as
  a failed image, as in the PDF.

## What it leaves

- Text from the right (Persian, Arabic, Hebrew): Word joins the letters and orders the words, but no paragraph, list or table is
  marked as running from there (`w:bidi`, `w:bidiVisual`), so they stand at the left. The PNG of a picture draws such letters one by one.
- LibreOffice sets every formula of a DOCX at 12 points, also in a heading, a cell or a note; Word at the size of the text around
  it. Nothing in the file changes that (`w:sz` in the formula's runs does not).
- The table of contents has no page numbers until Word updates it, and never in LibreOffice.
- Task boxes are characters (☐, ☑), not content controls (`w14:checkbox`): a click changes nothing.
- `--number-headings` writes the numbers as text, not as Word's outline numbering: a heading put in later renumbers nothing.

## Limits

| Limit | Value | Past it |
|---|---|---|
| source | 128 MiB of Markdown (as the PDF; a book: the sum of its files) | `SourceTooLarge` |
| one image | 32 MiB (`kMaxImageBytes`) | alt text |
| all images | 256 MiB | alt text |
| media files | 50,000 | alt text |
| link target | 2,048 characters, percent-encoded | text without a link |
| page side | 22 inches, the most Word opens | that size |
| columns of a table | 63, the most Word opens | the others in further tables |
| output | 1 GiB of body and notes, counted as they are written | `OutputTooLarge` (`BuildError` 10, exit 20), writing stops there |
| Office Math | 64 MiB a build | the formula's TeX as code |
| diagrams | 64 MiB of SVG a build | the code |
| one picture's PNG | 2^24 pixels and 16,384 a side | drawn smaller |
| PNGs drawn | 2^28 pixels a build | alt text, a diagram its code |
| drawing one | 2^21 operators, 2^18 glyphs, 2^22 path segments, painting 64 times its pixels and 16 Mi more, 2^18 dash pieces | alt text, a diagram its code: a picture is drawn whole or not at all |
| `data:` images in an SVG | 2^30 pixels decoded a build, as the PDF's budget | left out of the PNG |

`PdfOptions::cancel` is asked in the block loop, each inline run, image reads and the notes; a
cancelled build returns `Cancelled` without bytes.

## API

```cpp
BuildResult BuildDocx(const std::string& markdown, const PdfOptions& options, std::string& docxBytes);
BuildResult BuildBookDocx(const Book& book, const PdfOptions& options, std::string& docxBytes);
```

`PdfOptions` stays the one options type; `BuildResult::pages` is 0: Word decides the pages.

### For a viewer that edits

The engine library (`rayomd::engine`, compiled with `RAYOMD_VIEWER`; the command lines carry none of
it) has what rayomd-gui's DOCX view needs, in internal headers:

- `BuildDocxEntriesWithSource` (`docx.h`): the parts of `BuildDocxEntries`, uncompressed, with where
  the text of `document.xml` and the notes comes from in the Markdown, and a `DocxBlock` for each
  top-level block of it: its lines and its markup. `s` and `e` on `w:p` are its content's range, on
  `w:t`, `w:tab` and `w:br` what the text is copied from (`s` alone, byte for byte) or stands for
  (both: an escape, a character reference, a line end inside a paragraph, a tab shown as a blank); `<w:src/>` tells it of the
  formula, picture or note reference after it. Offsets count from the block's `source`, so the markup
  of a block an edit did not touch stays the same. These parts are for the viewer, never for a file.
- Where a text comes from is found again after the parse (`docx_source.cpp`): each line of a
  block's text is the end of a line of the block's lines, after the markers in front of it; a
  reference link's destination and Obsidian's syntax are followed through what the parser made of
  them; the inline parse says which bytes its text stands for (`inline_trace.cpp`, `inline_markdown.cpp`
  compiled a second time with notes in it). Text is marked only where its bytes are the source's:
  over 7,000 test documents, in both dialects, no mark was wrong, and of the text of the real ones
  among them 0.1 % had none (HTML blocks, alt texts, generated text).
- What `CrossReference` wrote is found as it was typed ([native_crossref.md](native_crossref.md)): it notes in a `ReferenceTrace`
  (`reference_trace.h`) the text each block had before, and `SourceText` looks for that one. A reference or a group of
  them is one thing over all its `w:t` and links, the source `@fig:x` or `[@fig:a; @tbl:b]`. A caption's paragraph has the range of its
  words, in the picture's brackets, in a paragraph of their own or in a fence's `caption="..."`, and the "Figure 1: " before
  them no source. A figure's picture and a formula with a label have the whole Markdown of theirs, a heading's
  range ends before its label. A caption and what it belongs to are one `DocxBlock` with the lines of both, as are the parts of a
  paragraph cut in pieces by such formulas; a session always writes them anew.
- `DocxSource::references` keeps the names of the build: `ReferenceTrace::Write` gives a paragraph's Markdown with its references as the
  document shows them, so that a viewer can tell what an edit will show before it makes it. Null for a document
  without names, whose builds are as they were.
- `DocxSession` keeps a build for the next one of the same document: a top-level block takes its markup
  from it when its lines are byte for byte the same and parsed to the same block, its links lead where
  they led (those new to the document get the relationship ids they had), and what is counted over the
  document stands where it stood before it (list instances, bookmark ids, headings). Blocks with notes, pictures,
  diagrams, numbered headings or a table of contents are always written. The parts are byte for byte those of
  a build without a session. One character typed into 364 KB of `tester.md` copies: 4.6 ms instead of 13.4
  (AMD Zen 2, one thread, of which the parse is 1.7).
- `FormRasterizer::DrawPixels` draws an SVG's form at the size a viewer shows it; `MathFormula::Paint`
  hands a formula's glyphs, rules and shapes to a viewer that draws glyphs itself.

Core check 143 (`tests/viewer_tests.inc`) holds the traced parse to `ParseInlineRuns` on 20,000
random texts, the marks, those of captions and references too, to the Markdown's bytes and the text shown to the DOCX's, a session's builds of
documents edited at random to builds without one, and the pixels to the PNG's.

## Command line

- `--format=docx`. Without it an output named `.docx` (any case) decides. `--format=X` with an output
  named with another format's extension is exit 2. Default outputs, folders and batches take the
  format's extension.
- `--stdin`, `--stdin-batch`, `--batch`, `--serve`, `--serve --json` (a request's `args` may hold
  `--format`) and `--book` take the format. `--skip-unchanged` takes a DOCX as up to date when it
  is newer than its Markdown and ends in the ZIP end-of-central-directory record.
- `--bench --format=docx` measures DOCX builds; `--doctor` prints `formats=`.

## Build

`RAYOMD_FORMATS` (CMake list, default every format) compiles a format's sources only when it is
listed and defines `RAYOMD_FORMAT_DOCX` to 0 or 1; `docx.cpp` and `docx_body.cpp` are built at `-Os`.
With them come the lists of what formats share: the parse, XML and ZIP (`RAYOMD_PACKAGE_SOURCES`),
relationships and Office Math (`RAYOMD_OPC_SOURCES`, with PPTX; `omml.cpp` with the math units' small-step
options), pictures and font names (`RAYOMD_OFFICE_SOURCES`, with PPTX and ODT) and the rasterizer
(`RAYOMD_RASTER_SOURCES`, with PNG too): `form_raster.cpp`, `content_painter.cpp`, `raster.cpp`,
`canvas.cpp` and the kernels at `-O2` (diagrams 11 % faster for 17 KB), the stroker, flattener and
glyph readers at `-Os` (at `-O2` 1 % faster for 11 KB more). A build with DOCX and no format made of
pages (PDF, PPTX, PNG) compiles of the page layout's units only those drawing needs (`svg.cpp`,
`png_filter.cpp`, `inflate.cpp`, ...: `RAYOMD_RASTER_CORE_SOURCES`). The core tests and fuzz targets
need every format. CI builds the default and each format alone.

## Validation

- Core checks 141 and 142 (`tests/docx_tests.inc`): the package, metadata, dates, determinism,
  limits and cancellation; blocks, notes, the table of contents, pictures, page setup, books,
  hostile links, Obsidian's syntax, a warm thread against a fresh one; the space between blocks and what the styles say of them
  (`CheckDocxSpaces`), East Asian text (`CheckDocxAsian`); Office Math (`CheckDocxMath`:
  each construct's markup, the U+200B rules, a formula past the limits, every formula of
  `tester.md`); themes (`CheckDocxTheme`: the family from a name table, the faces embedded and
  their obfuscation undone independently, header and footer fields and their limit, the cover's
  section, a logo that cannot be read, a book's cover); SVG pictures (`CheckPngCodec`: the PNG
  writer and decoder of pixels, palettes, 16-bit samples, what the decoder refuses, clear, repeated and
  sparse rows against the full filter heuristic; `CheckRasterKernels`: the SSE2 and AVX2 kernels
  against the C++ references; `CheckFormRaster`: fills, a clip, opacity, a gradient, a picture
  drawn smaller, the operator limit; `CheckDocxSvg`: diagrams, a document of diagrams built again
  (the same package, nothing drawn), `--black-text`'s greys, SVG files with a `data:` image, one
  refused and one stored as its PNG alone, an SVG logo).
- Fuzz target `builddocx` (`tests/fuzz/fuzz_public.cpp`): BuildPdf's inputs and options as a DOCX
  through `DocxChecks::Problems`; `buildbook` builds each book as a DOCX too, `theme` its document
  with each theme as a DOCX; `svg` draws each converted form with `FormRasterizer`, `image` takes
  each PNG through `DecodePngPixels` and back through `EncodePngPixels`.
- `tests/verify_cli.py`: format choice, books, standard input and output, batches and
  `--skip-unchanged`, `--serve --json`, `--bench`, a theme, a diagram and an SVG image; with
  `DOCX_VALIDATOR` and `SOFFICE` set, the Open XML SDK's validator and LibreOffice on `tester.md`,
  a book, the themed DOCX and the pictures'.
- By hand before a release: Word 365 (Windows, Mac), Word 2016, LibreOffice and Google Docs open
  the test documents without a repair prompt; LibreOffice's PDF of a DOCX that embeds a font no
  system has (DejaVu Serif renamed) names that font, and a fallback without `--embed-fonts` (its
  user profile cleared between the two, as it keeps the fonts of documents it opened).
