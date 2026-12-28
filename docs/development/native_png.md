# Native PNG pages

RayoMD draws the pages of a document, or the slides of a deck ([native_slides.md](native_slides.md)), as
**PNG** images: those a PDF of the same options has, one file each. The renderers that write a PDF's
content write it here too, into memory; a rasterizer draws those operators. No PDF is assembled or read
back, and there is no browser, no Cairo and no FreeType.

This file is the engineering contract. Keep it accurate when the layout hooks, the rasterizer or the
options change.

## Guarantees

- **A page is the PDF's page**: the same layout, line and page breaks, colours, pictures, page numbers,
  bands, cover and table of contents. One thing is not: a page of a PDF file shown as an image
  ([`pdf_pages.md`](pdf_pages.md)) is its alt text here. `tests/verify_cli.py` compares every page of `tester.md` and of the
  sample deck with poppler's picture of the PDF: the means of 4 x 4 pixel squares differ by at most 3 of
  255 on average, and at most 0.5 % of them by more than 48 (2026-12-22, embedded font: 0.5 and none).
- **The files do not depend on the machine's load**: the same input, options, fonts and build give the
  same bytes on one CPU or many, whatever the process drew before.
- **Every page is given once, the first one last**, so a first page newer than its Markdown stands for a
  whole export (`--skip-unchanged`).
- **A picture that cannot be drawn is left out** and counts in `failedImages`; it never fails the build.
- **PDF, EPUB and DOCX do not change**: a build of those asks one pointer more.

## API

```cpp
class PngPages {
public:
    virtual ~PngPages() = default;
    virtual bool Page(size_t index, size_t pages, const std::string& png) = 0;
};
BuildResult BuildPng(const std::string& markdown, const PdfOptions& options, PngPages& pages);
BuildResult BuildBookPng(const Book& book, const PdfOptions& options, PngPages& pages);
```

`Page` is called from several threads at once, for each page once, in any order but the first page last;
`png` is the builder's and changes after the call. False ends the build, which returns `Cancelled`.
`PdfOptions::dpi` (36 to 600, 144) is the pixels an inch takes. `BuildResult::pages` holds the pages.
PDF/A, PDF/UA, compression, the embedded source, `imageDpi` and the source map do not apply; everything else that
changes a PDF's pages changes these.

## Size

A page of `w` x `h` points is `round(w * dpi / 72)` x `round(h * dpi / 72)` pixels and fills its image: the
two scales differ by what the rounding did. A slide of 960 x 540 points is 1920 x 1080 at 144. A page past
32,767 pixels a side or 2^26 in all is drawn smaller; the file states the resolution it got (`pHYs`). A long
page (`--page-size=WIDTHxauto`) is as high as what stands on it.

## How a page is drawn

1. **The scene** (`src/core/page_scene.h`). `DrawPages` in `tiny_pdf.cpp` lays the document out as `BuildPdf`
   does, with `BuildExtras::pages` set. Where a builder would assemble the PDF, `FinishWithoutPdf` makes what
   a PDF puts on the pages after the layout (bands, cover, page numbers, those of a table of contents,
   `--black-text`) and hands a `PageScene` over: for each page up to three streams of operators and its box,
   the images as their files' bytes (`ImageBytes::Drawable`) or SVG forms, and the TrueType fonts. The core
   names nothing of the PNG units.
2. **The operators** (`content_painter.h`). `ContentPainter` reads the operators the engine writes, for these
   pages and for the pictures of DOCX, PPTX and ODT (`form_raster.cpp`): `q Q cm`, paths, fills, strokes and
   clips, colours, line styles, `gs`, `sh`, text and `Do`. Text and `Do` go to a host. A clip to a rectangle on
   whole pixels, as every picture behind a slide has, needs no mask.
   On a page, not in a picture's form, upright boxes and straight rules stand on whole pixels (`SnapBoxes`), as in
   poppler: a filled box's edges at the nearest, a border or a rule at least one pixel thick, as thick wherever it
   stands and in its full colour, and an edge that two boxes share, written a hundredth of a point apart, on one.
3. **Text** (`page_text.h`). A letter up to 256 pixels an em is a mask (`raster/glyph_masks.h`), at the nearest quarter
   of a pixel along the line and whole pixels across it, leaning ones too; larger, turned and outlined letters
   are paths. Masks are kept for the process (32 MiB), so a document's second page, and a batch's second
   file, blend what the first drew. The pen moves by the advances the PDF gives a viewer.
4. **Pictures** (`PageImages` in `page_raster.cpp`). A picture is read at the level its place asks for: halved as
   often as it stays at least as large as drawn, each pixel the mean of a square, a PNG while it is read
   (`DecodePng`), a JPEG in its blocks (`raster/jpeg.h`). The first page that asks decodes it, the others wait;
   256 MiB of them are kept, the longest unused let go. An SVG's form is drawn where it stands, with the work
   budget of a picture its size.
5. **Bands.** What a page draws is kept first, its fills, strokes, letters, clips and images in order
   (`Canvas::Record` into a `raster/display_list.h`), then drawn on 128 KB of rows at a time (256 KB in pixels),
   which are encoded and forgotten before the next: they stay in the second-level cache, whatever the page's size
   and however many threads draw pages. A page that shows an SVG's form is drawn whole, as the form's work budget
   would pay for each band.
6. **A palette.** A page of text, tables and rules has a few colours, and the edges of its letters mix them. It is
   drawn a byte a pixel in a palette of at most 256 colours (`raster/palette.h`), an edge's coverage in 32 steps
   for 256: a pixel differs by at most 17 of 255 from the exact mix, which no eye sees, and the page takes a
   quarter of the memory and of the encoder's work. Colours asked for by name (text, fills) are exact. Which entry
   a colour gets depends on what the page asked before alone.
7. **The file in a palette** (`indexed_png.h`). A row's runs and what it shares with the row above are read off as
   bits, 64 pixels a word; a row that repeats is PNG's filter Up, blank rows cost their tokens. What is left is
   letters: the kept page knows how many bytes before a letter the same one was drawn last (`LetterRepeats`), and
   the encoder matches it there; without a list (a page with a form, a DOCX's picture) it looks up the first four
   pixels. The zlib stream is written into the file behind room for the palette, which is known last.
8. **The file in pixels** (`page_png.h`), for a page with images or gradients or of more colours. Most rows repeat
   the row above or differ from it in a part. The canvas notes the span of each row it draws on
   (`Canvas::TrackRows`), and rows are compared within them only. A row that repeats is 23 tokens of DEFLATE
   (`Flate::SparseDeflater`), written without looking at its bytes; of another, only the part that differs is
   filtered (Up or Paeth, whichever leaves less) and searched for matches, a pixel a step. A page without a
   colour is grey, a third of the bytes.

Pages are taken one after another by the building thread and up to three helper threads (`helper_pool.h`),
within a build's share of the CPUs. The files do not depend on where bands end.

### Fonts

A document in TrueType fonts (a theme's, or one whose text the standard fonts lack) is drawn with the fonts a
PDF embeds, TrueType or PostScript outlines, formulas with RayoMD's own. The standard fonts a PDF only names are
drawn in the system's faces that look like them: the first of Liberation Sans, Arial, DejaVu Sans, Noto Sans,
FreeSans and Roboto (Windows: Arial, Segoe UI, Tahoma), and Liberation Mono, Courier New, DejaVu Sans Mono, Noto
Sans Mono or FreeMono for code (`font_families.cpp`). A family whose small letters are wider or narrower than
Helvetica's is drawn smaller or larger by that ratio, as the lines are measured with Helvetica. Without a bold
file bold text is drawn twice, 0.28 pt apart; without an italic one it leans; without a monospaced one code is
set in the sans face, each letter in the middle of its cell. A system with none of them is asked for the font a
Unicode document would take (`RAYOMD_FONT` first); without one the build is `FontUnavailable` (exit 11), unless
its pages have no text.

## Limits

| Limit | Past it |
|---|---|
| 2^26 pixels a page, 32,767 a side | drawn smaller |
| memory for a page's pixels | `OutputTooLarge` (exit 20) |
| 2^30 pixels of pictures a build (`DecodeBudget`), of a JPEG those past 32 a byte | alt text |
| 256 MiB of decoded pictures kept | decoded again |
| a form's work: 2^21 operators, 2^22 segments, 2^27 rows they cross, 64 times its pixels and 2^24, 2^18 dashes; of more than eight forms on a build's pages each its share of eight times that (`FormLimits`) | what was drawn until then; counts in `failedImages` |
| a JPEG of 2^28 pixels, 512 MiB of planes, 1,000 scans | left out |

A picture that a PDF shows is drawn (`IsDrawable`), a JPEG cut short as far as it goes; but for JPEGs of arithmetic
coding or 12 bits, which are left out. Interlaced PNGs, GIF and WebP are their alt text, as in a PDF on Linux. `--no-image-cache` and `--fast-images` change nothing:
nothing is kept between processes.

## Command line

```sh
rayomd --export notes.md notes.png            # one page: notes.png; more: notes-001.png, notes-002.png, ...
rayomd --export deck.md deck.png --slides     # a slide each, 1920 x 1080
rayomd --export notes.md notes.png --dpi=300
```

The files of a longer earlier export stay. Standard output (`-`) takes a document of one page; for more the export
ends with exit 2. In a batch's report and a `--serve --json` answer `output` is the first page's file and `bytes` the
sum of all; for a document `--skip-unchanged` left as it is, of the pages that follow the first and are no older than
its Markdown. `--bench` counts the pages' bytes and writes none.

In a batch the name of a page can be that of another document's output: `deck-002.png` is page 2 of `deck.md` and the
one page of `deck-002.md`. A document that has such a page is refused with the error of two inputs for one output
(exit 12) before it writes any; with fewer pages both are written. As such a file may be either's, `--skip-unchanged`
always draws the document named as a page again, and looks for the other's one page alone (`PageNames`,
`CheckedOutput`).

## Checking a change

- Core check 147 (`tests/png_tests.inc`): the JPEG kernels against their C++ forms, JPEGs against libjpeg-turbo's pixels,
  random pages through `EncodePagePng` and back, whole and in bands, documents, decks and books, one picture on many
  pages in ten runs, cancelled builds. Core check 141 holds the raster kernels to theirs.
- Core check 150 (`tests/palette_tests.inc`): a palette's entries, its kernels against their C++ forms, drawings in
  entries against the same in pixels, a kept drawing on a band against the drawing, the encoder's files decoded,
  whole, in random bands and with known letters.
- `tests/verify_cli.py`: poppler, one CPU against all, names and reports, a batch of documents named as pages.
- Fuzz targets `buildpng` (BuildPdf's inputs at 36 pixels an inch) and `jpeg`.
- Speed: `rayomd --bench FILE OUT 20 modern normal --format=png` on one CPU and on four, and `freshstat.py` (skill
  `fresh-start`). The ten slides of `docs/slides_marp.md` took 32 ms in a fresh process on one CPU and 23 ms on four
  (two cores), 22 and 13 ms warm (2026-12-22, Ryzen 5 PRO 4650GE).
