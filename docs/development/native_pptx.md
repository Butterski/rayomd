# Native PPTX output

RayoMD writes **PPTX** (Office Open XML PresentationML, ECMA-376 Transitional) from a deck in Marp's or
Slidev's Markdown ([native_slides.md](native_slides.md)), or from any document, whose parts then become
slides. The slides are laid out as those of the PDF, by the same code, and written as editable text,
tables, pictures and formulas in the places that layout gave them: no picture of a slide, no template,
no external tool.

This file is the engineering contract for the format. Keep it accurate when the writer, the CLI or the
build change.

## Guarantees

- **The same input and options give the same bytes.** The dates are the front matter's, else
  `SOURCE_DATE_EPOCH`, else 2000-01-01T00:00:00Z (`PackageDate`). The PNG beside an SVG depends on the
  font the system offers for its text, as a DOCX's does.
- **Every PPTX is one PowerPoint opens.** `tests/pptx_checks.h` holds for every build in the core tests
  and the fuzz target: every part well formed and of a content type, every relationship's target there,
  slide, master and layout ids unique and in their ranges, shape ids unique on their slide, Office Math
  only where an application that reads it is asked for, as many cells a row as columns, every shape on
  its slide. CI runs the Open XML SDK's validator (`tests/docx_validator`, Microsoft 365, zero errors)
  and LibreOffice's conversion on both sample decks and `tester.md`.
- **The PDF of a deck does not change.** `LayOutDeck` runs the layout for its geometry alone.

## Build (`src/core/pptx.cpp`, `pptx_shapes.cpp`)

1. `LayOutDeck` (`slides.h`) reads the deck, parses it, with its status symbols as written, which PowerPoint's
   fonts have, and lays its slides out. `DeckGeometry` has that parse and the place, the scale and the size of
   every block of it, also of the pictures inside of lists, quotes and notes (`PlacedBlock::nested`). The layout
   draws a copy of the parse in its fonts' encoding (`CopyDeck`): a second parse of transcoded text can differ.
   Images are not decoded: their headers tell their sizes (`ImageBytes::Sized`). Text is measured with
   Helvetica's widths, which Arial has; so are letters the standard fonts lack but have without their marks
   (Polish, Czech), and a picture whose path has such letters goes by a name in the copy (`NameImages`). Other
   scripts are measured in the system's font.
   Nothing is drawn that no place depends on: most blocks are measured (`SlideCall::Measure`, `SlideMeasure` in
   `tiny_pdf.cpp`), which moves `y` by the renderer's own steps. Pictures inside of blocks and references to notes
   are found in what the renderer draws; they are drawn, and let go. A slide laid out again, in wider
   columns, wraps no text again that took one line, and the others from their words' widths.
2. `SlideWriter` writes each slide's shapes from the parse; `pptx.cpp` the other parts, then the ZIP
   (`ZipPackage`). A slide's part goes to `PackAhead` as soon as it is whole: a helper deflates it while the
   next is written, or this thread at once where the process has one CPU, and its buffer takes a later slide.
   The package is the same either way (core check 146).

## Text

Text is the theme font's (`+mn-lt`): Arial, or the family of a company theme's font (`--theme`, read from
its file). Code is Courier New. Sizes are the layout's, in hundredths of a point; lines have the layout's
height (`a:spcPts`), those with a formula 117 %. The space above a paragraph is the distance the layout
left there. Boxes shrink their text on overflow (`a:normAutofit`), which takes up what another program's
fonts do differently. A box stands a tenth of its text's size higher than in the PDF, as Office and
LibreOffice set the text of an exact line height lower.

What most text of a box is like stands in its list style (`a:lstStyle`) once: the size, the height of the lines,
code's font and colour. A paragraph or run says only what differs from that, or in a title from the master's: a
size, a weight, a colour. The insets of placeholders are their layout's.

## Shapes

| Block | Slide |
|---|---|
| the first block, when it is a heading | the title placeholder |
| paragraphs, lists and further headings that follow each other | one text box; the first of a slide is the content placeholder |
| bullets | `a:buChar` • ◦ ▪ by depth |
| numbers | `a:buAutoNum`; a list from 1 counts on, the items of another each start at their number, as LibreOffice begins anew at every `startAt`; numbers PowerPoint cannot start at (0, above 32,767) are text |
| tasks | ☐ ☑ as text |
| emphasis, `<u>`, `<mark>`, `<sup>`, `<sub>`, code | `b`, `i`, `strike`, `u`, `a:highlight`, `baseline`, Courier New on the code colour |
| links | `a:hlinkClick`: external URLs by the EPUB's rules, `#heading` and `#3` to their slides |
| code | a box on the code tile, a paragraph a line, tokens in their colours, a diff's lines on `a:highlight`; a tab is a space |
| quote, alert | a box on its fill and a bar; lists, code, table rows and formulas in it are its paragraphs |
| table | `a:tbl` with equal columns; the borders and the header's fill are a table style's, one for each width of line and look |
| image, SVG, diagram | `p:pic` with its alt text and link; an SVG with the PNG drawn of it (`PictureStore`) |
| those inside of an item, a quote or a note | the same over the text box, in which a blank line as high keeps their room (`FlowPictures`) |
| display formula | `mc:AlternateContent`: Office Math (`omml.cpp`) for PowerPoint 2010 and later, else a picture of it as large as the PDF draws it |
| text or a table with inline formulas | the shape twice in `mc:AlternateContent`: with Office Math, and with the formulas' TeX |
| rule; footnotes | a thin rectangle; a text box at the foot of the slide |
| background, pictures behind | `p:bg` where it is not the master's; `p:pic` cut to its part of the slide (`a:srcRect`) |
| header, footer, page number | text boxes; the number a field where it is the slide's place in the deck |
| notes | a notes slide, a paragraph a line |

LibreOffice ignores the Office Math of slides and shows the fallback.

Of a company theme a PPTX takes the font and the colours; its header, footer, logo and cover are the PDF's
alone.

## Package

```
[Content_Types].xml
_rels/.rels
docProps/core.xml, app.xml
ppt/presentation.xml, presProps.xml
ppt/slideMasters/slideMasterN.xml    a look of the deck: its colours, type and placeholders
ppt/slideLayouts/slideLayout2N-1.xml "Title and Content", 2N "Blank", of each master
ppt/theme/themeN.xml                 the look's colours and fonts; one more for the notes' master
ppt/tableStyles.xml                  only with a table
ppt/slides/slideN.xml
ppt/notesSlides/notesSlideN.xml      only of slides with notes; ppt/notesMasters with the first
ppt/media/imageN.png|jpg|gif|svg
```

A master stands for a look (normal, inverted, gaia's `gaia`), so that a slide added in PowerPoint has it.
Masters, layouts, themes, `presProps.xml` and `app.xml` are deflated once a thread (`PackageEntry::shared`);
those of a deck in Marp's default theme with the default options are in the binary deflated already
(`packed_parts.inc`).

## Limits

| Limit | Past it |
|---|---|
| 128 MiB of Markdown | `SourceTooLarge` |
| 1 GiB of parts, 65,000 of them | `OutputTooLarge` |
| 256 MiB of pictures, 64 MiB of diagrams (`PictureStore`) | alt text, a diagram's code |
| 64 MiB of Office Math | the formula's TeX |
| links of 2,048 bytes | text |

The deck's own are native_slides.md's. A PPTX is made of one file: `--book` and `--follow-links` are refused.
WebP images are their alt text.
