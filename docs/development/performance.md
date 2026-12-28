# Performance development

Correctness and performance are intentionally separate. Build RayoMD first,
run `tests/verify_cli.py` for behavior, and use `tools/benchmark.py` only when
timing or release evidence is needed. Raw reports belong under ignored
`benchmark-output/`.

This file holds what a change needs: how to measure, how to prove the PDF bytes
did not move, the rules of the hot paths, where performance stands, and what was
measured and left. The dated notes on what every change since 2.6.0 gained, with
their tables, are in the wiki's
[Performance History](https://github.com/Butterski/rayomd/wiki/Performance-History).

## Where it stands (4.3.1)

Measured on 2026-10-13: Linux x86-64, g++ 13.3, Docker, one pinned CPU unless
said; a fresh export is a new `rayomd --export` process, start to exit.

- **Fresh text exports** are mostly the kernel's: starting the process, faulting
  pages in, the dynamic loader (the static edition avoids most of it) and, when
  the output file exists, the writeback ext4 forces when a truncated file is
  closed. A short ASCII note costs 0.64 ms of CPU; the same note in Polish 0.88 ms
  (1.00 before 4.3.1), the difference being the TrueType font found, read,
  subset and written. 4.3.1 reads `hmtx` and `loca` with one bounds test a table,
  keeps the glyph table in memory that starts zeroed, plans the subset and writes
  it once into its stream: 1,143,000 → 662,000 user instructions and 187 → 156
  page faults for the Polish note; `tester.md` without images 1.46 → 1.33 ms.
- **Unicode text** (4.3.0) is written as literal strings of two bytes a CID
  instead of four hex digits: text bytes about halve (this file's 2,000-line
  4.3.0 version 711,291 → 526,833 bytes), and plain code blocks are drawn
  without a vector of strings per line (35 KB of C++ in code blocks 350 → 202 µs
  warm).
- **Images** (4.1 and 4.2): RayoMD's own row-at-a-time inflater, its own encoder
  in an image mode, SSE2/AVX2 filters, Paeth unfiltered in pairs, and segments
  compressed by up to three helper threads. The mascot (1024x1024 RGBA) exports
  fresh in about 11 ms on one CPU and 7 ms on two or four (4.0.0: 27 ms), 2.2 ms
  from the persistent image cache. A new image needs more memory than in 4.0.0,
  which kept only the alpha plane whole: peak RSS 8.8 MiB for the mascot on one
  CPU (4.0.0: 5.3, 4.1.0: 11.2), 3.7 MiB once the image is cached.
- **Warm builds** (`--bench`) are 16 % faster than 3.2.0 over the watch fixtures
  (4.0: digit-pair numbers, one-lookup widths, formulas without a string per
  word, the static runtime).

## The five features of 6.3.0 together (2026-12-26)

Tagged formulas and PDF/UA-2, photos turned and reduced, pages of PDF files, numbered references and emoji in colour, against 6.2.1
(g++ 13.3, Docker, Ryzen 5 PRO 4650GE that others used too).

**A document that uses none of them** keeps its bytes: 464 exports of the documentation in seven formats and five sets of options. A
warm build of nine documents takes -0.26 to +0.16 % instructions as a PDF, -0.22 to +0.14 % as a DOCX, -0.47 to +0.24 % as HTML. A fresh export
of a note takes +0.2 % processor time as a PDF, -1.2 % as a DOCX, +0.9 % as HTML, +2.0 % as an EPUB, -2.2 % as a PNG; a Polish note as a PDF
+2.9 %, 0.045 ms.

**What each takes**: user and system time of fresh processes on one core, the lower quartile of 21.

| | 6.2.1 | Now, without it | With it |
|---|---:|---:|---:|
| Ten photos of 12 megapixels in a PDF, 25 MB; `--image-dpi`, 1.3 MB | 10.3 ms | 10.4 ms | 246 ms |
| The same in a DOCX, one of them turned without loss | 12.2 ms | | 51 ms |
| One page of a PDF file of 67 pages; all of them | | | 2.0 ms; 4.4 ms |
| 200 sections, each with a named figure, table and equation and references to them, as a PDF | 2.3 ms | 2.3 ms | 5.1 ms |
| The same as a DOCX | 2.9 ms | 2.9 ms | 5.5 ms |
| 1,500 formulas as a PDF; `--pdfua`, in 6.2.1 as TeX | 5.5 ms; 4.2 ms | 5.5 ms | 12.3 ms |
| 60 emoji in a PDF, `--emoji` with Noto Color Emoji | 1.0 ms | 1.0 ms | 5.9 ms |
| The same as PNG pages | 2.9 ms | 2.8 ms | 10.2 ms |

**Size**: `rayomd` has 2,887,272 bytes, 307,304 more. `RAYOMD_EMOJI=OFF` leaves out 76 KB; an edition of one format takes 1.1 to 2.5 MB.

## Captions and references (2026-12-24)

What names (`{#fig:x}`, [native_crossref.md](native_crossref.md)) and references cost, in instructions (callgrind). The papers have figures, tables,
equations, listings and sections with names, and references in half of their paragraphs.

| | Without names | With names, first form | Now |
|---|---:|---:|---:|
| Paper of 12 KB as HTML, one process | 1,147,174 | 2,867,165 | 2,217,727 |
| Paper of 376 KB as HTML, one process | 20,643,569 | 74,486,529 | 53,415,917 |
| A letter typed into that paper, `BuildSession` | 5,353,006 | 85,775,166 | 45,926,039 |

- **A document without names** paid for a walk over its blocks that asked each for a name: 0.1 to 0.2 % of a warm PDF, 0.3 % of an essay as HTML, and
  3 % of an edit in a session, whose builds asked twice. The parser notes it instead where it has just written a paragraph, about
  three instructions each. A `memchr` for `}` over the source costs as much as the walk (2,400 for README.md), and so does a test of
  each line's last byte, which code sets off besides.
- **References** were found a byte at a time; `FindAny` jumps from one `[`, `]`, `@` or `\` to the next: −12 to −16 % of the export. Each is looked up
  once and kept, not once to find its end and again to write it: −5 %. A label is parsed once a paragraph, not once for each kind: −4 %.
- **A session's edit** of a document with names parsed it twice, the first time to learn that it has them. It remembers that now.
- The inline parser is asked about every text with an `@`, a tenth of the pass. A test for texts without markup would be
  a second judge of what is code, so there is none.

## Emoji in colour (2026-12-24)

Emoji in PDFs, PNGs and slides ([native_emoji.md](native_emoji.md)), measured against 6.2.1 with g++ 13.3 in Docker on a Ryzen 5
PRO 4650GE that others used too: instructions (callgrind), and times as the lower quartile of 31 runs, start to exit.

**Without `--emoji`** a build asks once whether colour is wanted. 300 READMEs with emoji, as PDF, PDF with `--toc`, slides and PNG, are the
bytes of 6.2.1, and warm PDFs take its instructions but for what the other features of the release cost:

| Document | 6.2.1 | Now | Built with `RAYOMD_EMOJI=OFF` |
|---|---:|---:|---:|
| code-heavy.md, an emoji in it | 8,812,112 | 8,814,446 | 8,811,955 |
| table-heavy.md, four | 26,101,250 | 26,034,442 | 26,023,328 |
| README.md | 3,083,595 | 3,081,730 | 3,080,786 |
| essay.md | 2,089,507 | 2,092,180 | 2,092,446 |
| tester.md without images | 1,174,972 | 1,179,416 | 1,178,467 |
| polish.md | 130,993 | 131,327 | 131,257 |

What the parser and the renderers ask for the marks' sake is at most 0.08 % of these. Some things cost more than that while it was made:

- The new units built at `-Os` stood first in the link order, and the linker kept their copies of inline functions that all units
  share (`WriteFixed2`): +0.8 to +6 %. They stand last.
- A call with eight arguments in `PaintMathCellLine`'s cold branch made every cell of a table save registers: +0.14 % of table-heavy.md.
  It is in a function of its own.
- One more condition in `ParseMarkdownImpl` had GCC no longer inline the end of its strings: +0.1 % of README.md. The table knows whether
  its cells are Markdown (`TableRows::HoldsMarkdown`).
- `crossref.cpp` has the first copy of `string_view::find_first_of`, and a `find_first_not_of` in it took the search in that copy out of
  line: +0.6 % of formulas as HTML, which has nothing to do with either.
- A second assignment of a `MathFormula` in `LayoutMathToFit` took both out of line, and a second flag in `WrapMathWords` a register.

**With `--emoji`**, 17 different ones in a paragraph:

| Font | PDF | PNG | First build | Later ones |
|---|---:|---:|---:|---:|
| none (`?`) | 1.1 ms | 1.8 ms | | |
| layers (Twemoji) | 1.8 ms | 3.7 ms | 5.4 M instructions | 0.53 M |
| paint graphs (Noto) | 3.6 ms | 4.5 ms | 15.9 M | 0.68 M |
| pictures (Noto) | 2.6 ms | 4.4 ms | 8.6 M | 0.65 M |

What brought these down, with 60 different emoji (instructions of a fresh process):

| Font | PDF | PNG, 144 dpi |
|---|---:|---:|
| layers | 22.1 to 16.9 M | 46.8 to 41.8 M |
| paint graphs | 65.4 to 47.9 M | 64.8 to 56.0 M |
| pictures | 95.4 to 28.0 M | 188.4 to 66.7 M |

- A strike is a PNG in a palette's colours, inflated once: its indexes are kept (`ReadPngIndexes`). A PDF takes the rows as they are and makes
  its mask of the indexes, sixteen a step; a page makes its pixels of them, from colours premultiplied once.
- The means of a reduced picture are shifts where the square is whole, not four divisions a pixel.
- The numbers of an outline are written straight into the string: 142 instructions each before, a sixth of a PDF with painted emoji.
- A page with an emoji was drawn in a palette's colours up to the first one, then again in pixels. The recorded page tells before.
- Points of outlines as whole numbers: 12 % fewer bytes. poppler's cairo backend shows 0.2 % of a page's bytes otherwise, by 2 of 255 in the mean.
- Layers of a tile are cleared and blended where they were painted, their colours put on by SSE2 and AVX2 (AVX2 is 1.2 to 2.5 % of a page).

The pass that writes the marks skips plain bytes by a table: table-heavy.md takes 30.2 M instructions with its four emoji in colour, 42.4 M when
each byte was asked for all that may begin there.

A glyph becomes PDF objects once a process. A strike's palette and rows go into the PDF as they lie in the font; only its mask is
compressed.

**Size**: `rayomd` has 2,850,408 bytes, 2,772,584 with `RAYOMD_EMOJI=OFF` (76 KB less).

## Photos turned and reduced (2026-12-26)

`--image-dpi` and upright photos ([native_photos.md](native_photos.md)): ten photos of 12 megapixels, 25 MB, two of them from
phones, to 150 pixels an inch; g++ 13.3, Ryzen 5 PRO 4650GE that others used too. User and system time of whole processes on one
core, the lower quartile of 5, and core cycles of the work alone, that of 7, all variants in turn over the ten:

| | First form | Now | libjpeg-turbo 2.1.5 |
|---|---:|---:|---:|
| Reduced, baseline files | 556 ms, 1,715 M | 373 ms, 1,062 M | 505 ms, 1,389 M |
| Reduced, progressive | 1,732 ms, 4,744 M | 888 ms, 2,654 M | 1,564 ms, 4,169 M |
| Turned without loss, as a DOCX | 1,874 ms, 4,988 M | 825 ms, 2,252 M | 2,178 ms, 3,188 M |

libjpeg-turbo's are `djpeg -scale 1/4 | cjpeg -quality 85 -optimize`, which does not meet the size, and `jpegtran -rotate 90 -optimize`;
its cycles are of the library's calls, without RGB between them (progressive: with it, which is faster) and turned without
`-optimize`. The bytes are those of the
first form. What brought it:

- **The bit register in registers.** Its address was taken, so GCC stored it after each coefficient. A function gets it by value, or
  is inlined. The bytes come without their stuffing (SSE2, 16 at a time), a window that has the next MCU: a refill has no branch.
- **Two coefficients and the end of a block in one look** of 10 bits: 11 % of the whole over one, in tables as large. 11 bits: 2 %
  slower, 12 bits 7 %, as the tables leave no room in the first cache.
- **The scaler sums frequencies**, down the picture first, so that a row of pixels is worked out along it once: 95 to 51 M
  instructions a photo. Coefficients lie two rows side by side from the decoder on, and four pixels' weights too: no shuffles.
- **Progressive files**: 64 bits a block say which coefficients are there; the DCs lie apart, one bit each in their second scan;
  what is not there is never cleared nor read; 36 MB on large pages.
- **The turn** keeps its symbols, four bytes each, where it read all levels twice, and asks for blocks before it comes to them.
  `jpeg_encode.cpp` at `-O2`: 8 to 13 % of a turn for 3.5 KB; reducing takes what it took at `-Os`.
- **The encoder** divides by two multiplications of 16 bits instead of floating point, and moves only levels that are not 0.
- **One photo on several threads** by its restart markers: a PDF of one of the phones' photos takes 43 instead of 62 ms, of the other 35
  instead of 56, on a machine with little to spare.
- **A picture that stays whole** is not read for its size but for its first 4 KB, as without the option.

Kept from the first form: the coefficients go straight to the reduced picture (the decoder of PNG pages to RGB and means of it took three
times as long).

**Small JPEGs.** The tables are filled a code at a time, what follows a first coefficient made once for all; a scan of fewer than 500
blocks takes tables of one coefficient a look, which it is read sooner with than two are made. Asking for each of the 1,024 entries by
itself took 0.86 M instructions a file, which made pages of icons up to nine times as dear to decode. Measure a change of the tables
here, not on photos alone. Thousands of instructions for decoding one file, with a sum over its pixels:

| | 16 x 16 | 32 x 32 | 64 x 64 | 128 x 128 | 256 x 256 | 32 x 32, progressive | 64 x 64 | 128 x 128 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| First form | 54 | 136 | 436 | 1,586 | 5,962 | 218 | 695 | 2,533 |
| Now | 51 | 116 | 362 | 1,323 | 4,886 | 190 | 550 | 1,911 |

**All other documents** keep their bytes, and their time where they have no JPEG. One of 200 different icons, M instructions of a whole export, 6.2.1 and now:

| | PDF | PNG | DOCX | ODT | PPTX | EPUB | HTML |
|---|---:|---:|---:|---:|---:|---:|---:|
| 32 x 32 | 6.17, 6.20 | 166.9, 164.4 | 7.92, 7.96 | 6.29, 6.31 | 13.82, 13.93 | 6.11, 6.12 | 5.23, 5.24 |
| 64 x 64 | 6.46, 6.49 | 468.2, 456.9 | 8.22, 8.25 | 6.56, 6.58 | 14.30, 14.41 | 6.37, 6.38 | 5.40, 5.41 |

What is left, 50 to 550 instructions a picture, is what each picture is asked since 6.2.1: its orientation, the option, whether its
name asks for a page of a PDF file. The header is walked once for it, a second time in a PDF only behind an APP1 segment.

**Size**: the five files of `src/raster/` that read and write JPEGs have 69.7 KB of code, 41.3 in the first form: 18 of the 28 KB more
are `jpeg.cpp`, whose loop over a scan's blocks is compiled for each kind of scan.

Tried, and lost:

- BMI2's shifts for the decoder: 0.6 %, for a second copy of it.
- Skipping rows of a block that are empty, or a path for blocks of a DC alone: within noise, as the branch is not foreseen.
- Clearing a block by eight stores instead of GCC's `rep stos`: nothing.
- Decoding at half the size first, as PNG pages do for small pictures, then the means: 0.1 to 2.5 dB worse and slower.

## Text from the right (2026-12-23)

Persian, Arabic, Hebrew and Urdu in PDFs, PNGs and slides ([native_rtl.md](native_rtl.md)), measured against 6.2.1: g++ 13.3, Docker,
Ryzen 5 PRO 4650GE, one pinned CPU, `--no-image-cache`.

**All other documents** keep their bytes, 2,110 pairs of a document and options over the seven formats, and their time: a warm PDF
takes 0 to 0.6 % more instructions (about 1,000 a build, which shows in the smallest documents only), fresh exports of four
documents in three formats −1.3 to +1.0 % cycles and no more page faults. What such text needs is asked for in
one byte the paint calls tested before for PDF/UA (`Renderer::special`), in one test a block, a table's row and a paragraph, and in the
CID set's word for characters met, which `StopRender` read anyway.

**Documents from the right**, start to exit:

| Document | DejaVu Sans | Noto Naskh Arabic | Vazirmatn | Noto Nastaliq Urdu |
|---|---:|---:|---:|---:|
| A page and a half of Persian, 2.9 KB | 2.0 ms | 2.5 ms | 2.0 ms | 5.9 ms |
| 1 MB of Persian | 49 ms | 57 ms | 49 ms | 59 ms |
| 1 MB of Arabic with all vowel signs | 31 ms | 37 ms | 31 ms | 39 ms |
| 1 MB of random words that are all different | 165 ms | 288 ms | 201 ms | 2.8 s |
| 1 MB of English in a TrueType font | 12 ms | 12 ms | 12 ms | 12 ms |

A word is shaped once a build and then found by its letters and what it joins to (`KeyIndex`, open addressing over one
vector of keys: a third of the time that `std::unordered_map` of strings took). Making a `Shaper` costs 7 to 250 µs
(Noto Nastaliq), a word 0.7 µs in DejaVu Sans and 15 in Noto Nastaliq, both a little less than HarfBuzz 15.2.0 in the
same process. A font without Latin letters shows the words and the text's own font the blanks between them; the blanks
are now codes of the first, as wide: one text object a line where there were two a word (1 MB of Persian in Noto Naskh
Arabic 18.9 → 4.4 MB of PDF).

**Size**: `rayomd` 2,456,960 → 2,579,968 bytes (+5 %), the packed download 1.38 → 1.45 MB. By unit: `tiny_pdf.cpp` 42
KB, `right_text.cpp` 21, `shaping.cpp` 20, `slide_right.cpp` 16, `unicode_props.cpp` 10, `bidi.cpp` 6,
`font_families.cpp` 4, the slides 4. Measured and not taken: `bidi.cpp` and `right_text.cpp` at `-O2` (2 to 10 % of a
build for 9 KB), `shaping.cpp` at `-O2` (a word 30 % faster for 9 KB). `rayomd.exe` took in all of libstdc++'s
`wstring-inst.o` for one `std::wstring::insert` (14 KB); the link map tells.

## EPUB, DOCX, PPTX, ODT, HTML and PNG made faster (2026-12-22 and 23)

Measured against 6.1.0 in fresh processes: g++ 13.3, Docker, Ryzen 5 PRO 4650GE, both binaries on
ext4, `--no-image-cache`, one pinned CPU unless said. This work left every PDF of a document 6.1.1's byte for byte
(760 pairs of a document and options; tables with separators of a dash or two and items without text, which the parser
reads now, aside); their [new look](#how-the-pages-of-a-pdf-look-2026-12-23) came after it. The other outputs also look
otherwise than 6.1.0's, tables above all: what that takes is in these numbers.

Milliseconds of a fresh export, medians of 60, 6.1.0 and 6.2.0:

| Document | EPUB | DOCX | PPTX | ODT | HTML | PNG |
|---|---:|---:|---:|---:|---:|---:|
| Short note | 0.84 → 0.68 | 1.01 → 0.72 | 1.36 → 0.95 | 1.14 → 0.74 | 0.69 → 0.65 | 6.58 → 2.94 |
| Essay, 10,000 words | 1.55 → 1.11 | 1.63 → 1.15 | 4.26 → 2.22 | 1.60 → 1.12 | 1.01 → 0.89 | 107.5 → 27.7 |
| `tester.md` without images | 2.02 → 1.38 | 1.37 → 0.98 | 4.09 → 3.09 | 1.56 → 1.09 | 1.13 → 1.07 | 17.1 → 6.7 |
| `tester.md` with its PNG | 2.49 → 1.67 | 1.89 → 1.29 | 4.93 → 3.41 | 2.11 → 1.39 | 2.02 → 1.73 | 33.9 → 21.5 |
| README.md, four diagrams | 2.51 → 1.73 | 15.4 → 4.8 | 18.8 → 6.6 | 15.2 → 4.8 | 1.91 → 1.56 | 72.1 → 27.3 |
| `docs/slides_marp.md` | 1.74 → 1.27 | 3.77 → 1.94 | 5.72 → 2.91 | 3.82 → 1.99 | 1.47 → 1.21 | 32.9 → 18.3 |
| 160 KB of tables | 5.15 → 3.53 | 6.05 → 4.17 | 25.0 → 12.4 | 6.31 → 4.29 | 3.30 → 2.65 | 483.4 → 114.8 |
| Essay, four cores | 1.49 → 1.10 | 1.62 → 1.15 | 3.90 → 2.14 | 1.57 → 1.09 | 0.98 → 0.85 | 52.1 → 12.6 |
| README.md, four cores | 2.47 → 1.78 | 11.7 → 4.3 | 14.7 → 5.9 | 11.4 → 4.2 | 1.88 → 1.52 | 39.4 → 18.5 |
| 160 KB of tables, four cores | 4.85 → 3.51 | 5.49 → 3.48 | 22.5 → 10.9 | 6.07 → 3.59 | 3.27 → 2.62 | 218.9 → 48.0 |

In a running process (`--bench`, `tester.md` without images): EPUB 0.41 → 0.27 ms, DOCX 0.26 → 0.16, PPTX 1.15 → 0.75, ODT
0.42 → 0.25, HTML 0.16 → 0.13, PNG 5.9 → 1.7. A batch of 240 documents on four cores: DOCX 106 → 57 ms, EPUB 78 → 45, ODT
103 → 57, HTML 40 → 32, PPTX 327 → 148, PNG 6,690 → 1,460 (3,360 pages). Peak memory: 2.0 MiB for a note in any of them
(2.4 to 2.9; as PNG 3.5 for 12.3), README.md as DOCX or ODT 4.5 for 11.5, pages of text as PNG 4 to 7 for 13 to 16. PNG
files are 2.5 to 3.2 times smaller (a page of the essay 426 → 157 KB), a DOCX 19 %, an ODT 17 and a PPTX 14, an EPUB 1.5 %
larger (six documents together). `rayomd` grew from 2,116,928 to 2,452,864 bytes. An export of ten photos is
[further down](#from-the-finished-parts-to-the-file-2026-12-23).

What it took, the largest first:

- **PNG pages in a palette.** Four bytes a pixel, filtered, packed and searched, became one: a page has a few colours and
  their edges, 32 steps each (`raster/palette.h`). The rows a canvas draws are DEFLATE's window as they stand, and what a
  row shares with the one above is a compare of 64 pixels. Letters' coverage is summed as their lines come, without cells.
- **A band of rows at a time.** With whole pages, four threads took 20 % more cycles for the same pages than one: each
  page of 2.2 MB, filled with `rep stosb`, pushed the others out of the third-level cache. Drawn into 128 KB from a list
  of the page's calls, they take what one thread takes. To draw the page anew for each band (its operators read again)
  cost 77 %; the list costs nothing that shows.
- **Letters known to repeat.** A list of what is drawn knows where the same letter stood before. The encoder compares
  there, finds the whole letter, and needs no table: smaller files in less time. A letter's outline is read, flattened and
  turned once for its four places in a pixel, and its mask found by its code.
- **Boxes, not shapes.** The borders of a table were a third of its pages' cycles, cut into cells as any outline is. An upright
  box is a few rows that are alike: they are worked out once.
- **An encoder for packages.** The PDF's DEFLATE has two tables, 320 KB, for streams of megabytes; a package's parts are
  a few KB of XML each. One table of 16-bit places, several rated at once for each position, blocks written with no branch
  on what a token is. The next section has its figures.
- **What never changes** is in the binary, deflated by zopfli, whole parts and pieces of others, and is not even written: a
  note as DOCX, ODT, PPTX and EPUB took 17 to 30 % fewer instructions than when it was written and then recognised.
- **A slide laid out, not drawn.** A PPTX asked the PDF's renderer where things stand on a slide, up to four times a full
  one, and threw the drawing away. Now a slide's texts are read once, as words and their widths, and each layout breaks them
  at its scale, counting lines (`slide_flow.h`); only one that is drawn makes a list of what to draw.
- **What a cell, a run or a slide says once.** A quarter of a DOCX table's markup said nothing, half of a PPTX table's was four
  identical borders: styles, and the start of a column's cells made once for all its rows.
- **The process.** The parse of an export that ends its process is not freed, the locale is not asked for, the output is not
  flushed before it is written, headers, code and constants are one mapping, and each format's code lies in the fewest
  windows of 64 KB (`src/hot.ld`): six windows for a note in each format instead of up to 15.
- **Page faults.** One costs 6,500 cycles, the page it clears with it. Buffers from 512 KB lie on 2 MB pages, decoded images
  are not cleared first, a long body is deflated and forgotten as it is written, and the command line keeps what an export
  frees (`mallopt`): a warm DOCX of 150 KB of tables faulted 430 pages a build, now none.
- **`find_first_of` calls memchr for each byte of the text.** Three loops of the deck reader and the PPTX writer did it,
  up to a quarter of a deck's instructions.

Learned on the way:

- A mispredicted branch costs until it is known, not 15 cycles: here the loads and compares it waits for. GCC turns
  `a & b & c` of compares into three branches; `min(x, 2 * y) >= 4` stays one. With one branch in place of three the
  encoder's step took 6 % less time at 5 % more instructions; with none 10 % more, as every choice was then computed.
- Two rows encoded side by side, to overlap their chains of loads, gained nothing: a misprediction in one throws the
  other's work away too.
- Hints keyed by the address of a letter's mask made a page depend on the thread that drew it. `verify_cli.py` compares
  one CPU with four and found it; keys come from what the letter is.
- A distance to an earlier letter can lead before the first row, for a letter partly above the page. A decoder refuses
  such a file, and only a buffer that happens to look right hides it.
- A fixed DEFLATE block's three header bits and two long tokens are more than the 64 bits the writer held: one byte in some
  thousand parts was wrong, and no test of random text had met it. The writer's bits are now summed up and checked in the
  tests at the widest codes there are.
- Compare the cycles of all threads, not the time: `perf stat` on one and on four CPUs showed the 20 % that the
  bands took away. And a binary just written lies in the page cache otherwise than one that was copied: 4 to 5 % of a note.
- What a process does not do is the floor. An empty C program takes 46 % of the cycles of a note's DOCX, the dynamic loader a
  quarter. The static edition takes 25 to 41 % fewer cycles for a note than the dynamic one and is 0.9 MB larger.

Lost:

- **Whole PNG pages as lists, without their pixels**: each letter's rows made once as DEFLATE's tokens and laid out in the
  order of the page. An essay 1 to 6 % fewer cycles, code 14 % more, notes 3: a letter is used 1.7 to 5 times on most pages, not often
  enough to be made first, and the tokens' bits take a fifth of the time either way. For lines of text alone an
  essay took 18 % less, with files 6 % larger and 24 KB of code.
- **The table's columns of an HTML page read byte for byte** for what words take side by side: a page of tables 16 % more
  instructions. A bit a byte for blanks, 64 at a time, and a look at the words longer than any before: 6 %.

## The package parts' DEFLATE, second round (2026-12-23)

Cycles a byte and size in % of the input, warm, the best of 60 rounds a part, on the parts of 13 documents in four formats:

| Parts | Before | Now | libdeflate 1 | igzip 1 (AVX2) |
|---|---:|---:|---:|---:|
| Tables: `document.xml`, `content.xml`, chapter | 7.3 (15.00) | 6.2 (15.17) | 9.2 (15.56) | 4.0 (16.24) |
| Code | 6.7 (12.83) | 5.7 (13.08) | 9.2 (13.13) | 3.8 (13.96) |
| Prose | 7.4 (14.58) | 6.1 (14.68) | 9.5 (15.45) | 4.1 (16.15) |
| README.md, `tester.md` | 9.9 (19.78) | 7.7 (19.96) | 11.7 (20.08) | 5.5 (21.24) |
| Slides of decks | 11.9 (21.19) | 9.3 (21.52) | 13.4 (21.35) | 7.7 (22.70) |
| 70 parts of 4 to 20 KB | 10.5 (19.10) | 8.1 (19.28) | 12.0 (19.48) | 6.5 (20.28) |
| 70 parts of 1 to 4 KB | 18.5 (28.69) | 14.8 (29.05) | 20.7 (28.62) | 12.7 (29.51) |

igzip looks at one place a position; with one our parts are 4 % larger too. What was learned about them:

- A match comes every 25 bytes, and seven of ten start where the last one ended. So where a step starts hangs on the
  one before, through a load, a hash, the table, the compare and the choice: some 40 cycles which nothing overlaps. What
  need not be in that chain (the byte before a match, its literals, its tokens) must be computed beside it.
- With its branches known (a part of 60 KB packed again and again) the encoder takes 5.4 cycles a byte instead of 6.3:
  mispredictions, down from 57 to 38 a KB, are no longer what costs most.
- `target` functions do not inline through a template without a target: `flatten` on the outer one does it (GCC 13).

## From the finished parts to the file (2026-12-23)

An image was read into fresh pages, copied into the package (a JPEG in a PDF twice) and written. A page fault with the page
it clears costs 6,500 cycles, 4 KB copied 400: a document of photos was page faults. Now an output is written in pieces
(`file_pieces.h`), and an image file of 32 KB or more is read when it is written, 64 KB at a time through one buffer.

Fresh processes on one CPU, medians of 9, user and kernel cycles in millions, faults and peak memory:

| Document | | PDF | DOCX | ODT | EPUB | PPTX | HTML |
|---|---|---:|---:|---:|---:|---:|---:|
| Ten photos of 300 KB | cycles | 38 → 15 | 32 → 14 | 32 → 13 | 30 → 12 | 53 → 17 | 34 → 13 |
| | faults | 2390 → 312 | 1639 → 145 | 1639 → 137 | 1625 → 123 | 3184 → 160 | 1874 → 126 |
| Ten photos of 3 MB | cycles | 326 → 58 | 249 → 67 | 244 → 60 | 244 → 60 | 436 → 63 | 277 → 79 |
| | MiB | | 35.9 → 3.1 | 36.1 → 3.2 | 35.7 → 3.1 | 92.3 → 3.6 | 71.9 → 2.9 |
| `tester.md` with its PNG | cycles | -2 % | -17 % | -16 % | -11 % | -15 % | -21 % |

Text without images runs the code it ran: +0.0 to +0.4 % instructions (1,700 on a note, two system calls' symbols among
them), none to three faults. A copy of ten files of 3 MB through one buffer of 64 KB, without a line of RayoMD's, took 57
of those 60 to 67.

- **A file read later may have changed.** Its device, inode, size and times are compared when it is opened again, and the
  output is made again with the images in memory if they differ. A mapping would be as fast (a window of 64 KB costs what
  a fault does), but a file cut short under it ends the process with SIGBUS, and one written to between the checksum
  and the write makes a ZIP that says it is broken.
- **A helper for every worker's document** cost a batch 4 to 6 % of its CPU time where each CPU had a worker already.

## Reading Markdown (2026-12-23)

The parse every format begins with, and how the writers read it: fresh exports before and after, user
instructions on one CPU, 41 runs each; 35 to 70 page faults fewer on the two large documents, whose cycles follow
(-8 to -19 %). Those of the small ones are within the noise of 2 %.

| Document | HTML | DOCX | PDF |
|---|---:|---:|---:|
| Short note | -1.0 % | -0.5 % | -1.1 % |
| Essay | -1.3 % | -1.1 % | -0.5 % |
| README.md | -3.5 % | -0.5 % | -0.1 % |
| 95 KB of code | -0.7 % | -4.0 % | -0.4 % |
| 160 KB of tables | -21.8 % | -10.8 % | -11.0 % |
| 300 KB of mixed text | -16.8 % | -9.8 % | -7.4 % |

- **A table is one string.** Cells were a `std::string` each in a vector a row; now their lines are copied into one text
  and a cell is a place in it (`TableRows`), split 16 bytes a step where a row took a `memchr` a cell.
- **Nested levels read the document's lines.** An item's or quote's text was joined into a string, which its own level
  split again, once a level it was deep. Its lines are now views of the document. A paragraph's lines are
  joined in one allocation of the right size.
- **Fewer passes over inline text.** One search answers three questions of a short text (a status symbol, `$`, `\(`),
  the marker that closes an emphasis is looked for 16 bytes a step, and pieces are appended without a call.
- **A line of code in a DOCX read once.** The search for its tabs and line breaks and the escaping are one pass
  (`XmlTail::TextToBreak`).
- Lost: the notes of a paragraph numbered by a scan from one byte of inline syntax to the next, without its parse. It must
  give up at a link, a tag, a formula or a URL, and saved nothing measurable. Styles of a DOCX as views, without
  their `strlen`: even.

## How the pages of a PDF look (2026-12-23)

Columns as wide as their content wants, one panel behind a quote, tabs in code, headings that stay with what follows them:
PDFs changed on purpose. Fresh exports, one CPU, medians of 60, before and after:

| Document | ms | |
|---|---:|---:|
| Short note | 0.65 → 0.65 | -0.4 % |
| Essay | 1.07 → 1.09 | +1.7 % |
| README.md | 10.92 → 10.94 | +0.2 % |
| 300 KB of mixed text | 10.18 → 10.37 | +1.9 % |
| 95 KB of code | 2.84 → 2.94 | +3.4 % |
| 160 KB of tables | 5.93 → 6.40 | +8.0 % |

Three fifths of what tables take is `TableColumns`, which reads every cell for its longest word and its longest number. A table
whose cells all have one line in equal columns keeps those, which the cells' sizes tell without reading them. Against 6.1.0 the
faster parser ([Reading Markdown](#reading-markdown-2026-12-23)) wins it back: a PDF of the seven documents of the first table
takes 4.1 % less to 0.1 % more, and of nine documents 7.6 % less to 3.3 % more than with 6.0.0.

## Slides, PPTX, PNG, HTML and ODT (2026-12-22)

6.1.0's four outputs and slide decks, measured against 6.0.0: g++ 13.3, Docker, Ryzen 5 PRO 4650GE, both
binaries on ext4 and read into the page cache alike. Every PDF, EPUB and DOCX of the warm corpus, the contracts and
`tester.md` is 6.0.0's byte for byte (150 pairs, with and without a table of contents and a TrueType font).

- **What the old formats pay.** Warm instructions over the eight warm documents: PDF +0.05 % (at most +0.19 %),
  EPUB -0.17 %, DOCX +0.16 % (at most +0.28 %). Fresh exports on one CPU: a short note -3.8 % (83 page faults,
  88 before), `tester.md` without images 0.0 %, the essay -0.7 %, its EPUB -2.2 %, README.md as a DOCX +1.1 %, with
  an A/A noise of 1 to 4 %. A build has one pointer more to test (`BuildExtras`) and one byte (`BuildsDeck`).
- **The order of the code** (`src/hot.ld`) was what a fresh export felt. Sorted by how many exports of all formats
  ran a function, seven formats put what they share (SVG, diagrams, DEFLATE) between the parts of a note's path: 91
  page faults and +3.9 %. `hot_sections.py` now counts a format's own exports, short notes first, with an image
  cache as real exports have one. Compare binaries on one file system: with the new one on tmpfs and 6.0.0's on ext4
  the same +3.9 % read as +13 %.
- **`tiny_pdf.cpp` again**: 55 cold lines that copy a parse for the PPTX's layout (`CopyDeck`) left
  `StandardRenderer::Text` out of line in headings, +0.32 % on notes.md. In `slides.cpp` they cost nothing (+0.15 %).
- **Sizes.** Linux 1,731,840 to 2,116,928 bytes, static 3,023,280, `rayomd.exe` 2,417,152. By edition: PDF
  1,539,136, EPUB 879,648, DOCX 1,047,712, ODT 1,059,936, HTML 855,072, PNG 1,682,432, PPTX 1,768,512 (it has the
  PDF's layout). `string_instances.cpp` needed `insert(pos, n, ch)` and `rfind(s, pos, n)`: without them 15 KB of
  `rayomd.exe` were libstdc++'s whole `string-inst.o`.

Fresh processes, medians of 40 on four CPUs, on one where it differs:

| Document | PDF | PPTX | PNG | HTML | ODT |
|---|---:|---:|---:|---:|---:|
| Short note | 0.75 ms | 1.40 ms | 6.59 ms (2 pages) | 0.77 ms | 1.17 ms |
| Essay, 10,000 words | 1.06 ms | 3.79 / 4.17 ms | 51.8 / 105.8 ms (19 pages) | 0.97 ms | 1.57 ms |
| `tester.md` without images | 1.19 ms | 4.15 ms | 14.1 / 17.0 ms (5 pages) | 1.06 ms | 1.56 ms |
| `docs/slides_marp.md`, 10 slides | 6.99 / 10.5 ms | 5.01 / 5.69 ms | 23.0 / 32.9 ms | – | – |
| the same with the image cache, its default | 1.99 ms | 3.33 ms | 23 ms | – | – |

Where it goes, in instructions of one fresh export of `tester.md` without images:

- **HTML** 2.0 M, 58 % of it formulas: 32 % the outlines of their glyphs, once a page (`AppendMathGlyphDefs`), 26 %
  laying them out and placing the glyphs. Writing them through `OpWriter` in place of a `std::string::append` a piece
  took 2,608,539 to 2,035,994.
- **ODT** 4.3 M, 68 % of it DEFLATE, 16 % the text, 8 % MathML and StarMath. `content.xml` cannot stream as a DOCX's
  body does: its automatic styles, known at the end, stand before the text.
- **PPTX** 18.4 M: 41 % drawing and encoding four pictures, the display formulas for readers without Office Math and
  the diagram, 28 % laying the slides out, 19 % DEFLATE. The sample deck's 22.8 M: 57 % its two such pictures, 26 %
  the DEFLATE of 53 parts, 10 % reading the deck and laying it out.
- **PNG** 115.7 M, 23 M a page of 1190x1684: 57 % `EncodePagePng` (matches, codes, filters), 39 % drawing the
  operators, most of it text. Rows that repeat the one above cost next to nothing, and most of a page is those.

Goals set before (four CPUs): ten PNGs of the sample deck in 25 ms, 60 on one CPU, `tester.md` as HTML in 1.5 and as
ODT in 1.8 ms are met. The deck as PDF in 1.3 ms is met without its picture (1.17); with it, from the image cache, it
takes 1.99, as 260 KB are read, hashed and written out. Its PPTX in 3 ms is met without the picture too (2.41); with it
3.33 with the image cache, which keeps the drawn formula and diagram, 5.01 without. What is left in that one: those two
go through the encoder of a DOCX's (`EncodePng`), whose bytes are pinned, not through the pages' (`EncodePagePng`),
which skips what repeats; the image file is read twice, for its size and to store it; each small part builds DEFLATE
codes of its own (5 % of the instructions).

## Diagrams: the SVG writer, the layered layout and the converter (2026-12-01)

A Mermaid fence is drawn in two stages: `Mermaid::ToSvg` lays it out and writes an SVG, which
`ConvertSvg` parses into a form. In a document of 31 typical diagrams (the `mermaid` fuzz seeds,
22 of them drawn) the converter took 56 % of a fresh export's instructions, layout and SVG writing
39 %, the rest of the build 5 %. Warm `--bench` replays diagrams from the process's cache after its
first build, so diagrams are measured in fresh exports: callgrind of one `--export`, and the
median wall time of 40 runs on one pinned CPU.

- Each SVG element (`Rect`, `Circle`, `TextLine`, `Line`, `CubicTo`, the number and colour
  attributes) is written into a buffer on the stack and appended once, its numbers by
  `WriteFixed2` (its "-0" written "0"); before, an append a piece and `push_back` a byte.
- The layered layout counts crossings without copying each node's links into a vector, copies two
  sorted runs that are in order at their seam instead of merging them, and fills the sweeps' keys
  and targets in place.
- The converter finds the end of an attribute value 16 bytes a step (SSE2) and a property by its
  name without lowering a copy first.

Every SVG and PDF is the same: 11,700 SVGs (seeds, generated, fuzz-grown; three palettes),
`ConvertSvg` of 4,600 SVGs, the 2,875-PDF corpus and 260 diagram PDFs (default, theme, print,
PDF/UA). GCC 13.3, Ryzen 5 PRO 4650GE:

| Document | instructions before | after | change | ms before | ms after |
|---|---:|---:|---:|---:|---:|
| 31 seeds (22 drawn) | 16,513,637 | 13,997,712 | -15.2 % | 3.35 | 3.04 |
| one of each type (the watcher's) | 3,995,078 | 3,425,765 | -14.2 % | 1.50 | 1.40 |
| flowchart, 200 nodes | 128,613,155 | 106,126,614 | -17.5 % | 18.38 | 15.69 |
| XY chart, 10 series of 1,000 | 76,934,923 | 61,715,143 | -19.8 % | 12.18 | 10.40 |
| git graph, 2,000 commits | 61,201,770 | 53,476,386 | -12.6 % | 10.44 | 9.48 |

`mermaid.o` 154,592 -> 155,684 bytes, `svg.o` 78,045 -> 78,146. The slowest diagrams found within
the limits (2,000 commits on 64 branches; 1,000 flowchart nodes with 2,000 short edges) export in
19 to 23 ms, at most 16 MB resident. Measured, not taken:

- `mermaid.cpp` and `svg.cpp` at the math units' `small_step_options`: -4 to -9 % instructions for
  26 KB more `mermaid.o` and 14 KB more `svg.o` (19.6 KB of binary); their vector loops alone -0.5
  to -1.1 % for 8 KB.
- Digit pairs in place of `std::to_chars` in `WriteFixed2Wide`, with Mermaid's numbers of 10,000
  px and more through it: +2 to +3 % on the widest diagrams (the helper's copies of a variable
  size are calls).
- `EdgePath` reading an edge's points in place instead of copying them: +0.3 to +0.6 % on the
  layered types; a lookup a segment costs more than the allocation saved.
- Crossings recounted only between layers whose order changed: +0.5 to +0.7 % on flow-200,
  state-300 and class-200; layers rarely keep their order from one sweep to the next.

## Object numbers and cross-reference offsets in digit pairs (2026-11-17)

`PdfObjects::WriteTail` wrote each cross-reference entry's ten offset digits with ten divisions by
10; it now writes five pairs from `kDigitPairs`. `BuildInto` writes each object's number with
`WriteDigitsBackward` (pairs, ending at the given place) instead of `std::to_chars`. A page is two
objects (page and content), three with `--page-numbers`, so the savings follow the page count.
Every PDF is byte for byte the same: 16 documents in 10 option sets
and 2 books (`same=162 diff=0`).

`--bench`, GCC 13.3, Ryzen 5 PRO 4650GE pinned to one core, files on tmpfs, medians of 11 runs:

| Document | before (instructions / ms) | after | Change |
|---|---:|---:|---:|
| pages2000.md (2,000 pages) | 14,867,668 / 1.34 | 14,610,971 / 1.29 | -1.73 % |
| pages2000.md, a4-landscape `--page-numbers` | 16,767,378 / 1.66 | 16,392,748 / 1.62 | -2.23 % |
| essay.md, a4-landscape `--page-numbers` | 21,793,408 / 1.94 | 21,739,651 / 1.85 | -0.25 % |
| readme10.md | 37,114,794 / 4.43 | 37,033,322 / 4.40 | -0.22 % |
| README.md | 3,758,940 / 0.50 | 3,751,036 / 0.49 | -0.21 % |
| tester.md | 1,265,039 / 0.21 | 1,262,100 / 0.21 | -0.23 % |
| polish.md | 11,496,428 / 0.91 | 11,488,692 / 0.89 | -0.07 % |

A fresh `--export --page-size=a4-landscape --page-numbers` (perf stat -r 200): README.md
5,108,281 → 5,099,090 instructions, polish.md 11,553,289 → 11,542,659, license.txt 591,940 →
591,255. Text -432 bytes.

## The inline parse test 32 bytes a step (2026-11-17)

`NeedsInlineParse`, which every paragraph, heading and table cell asks first, summed the class of
each byte, eight table lookups a step (9.7 % of polish.md's profile). From 64 bytes it now jumps
from one byte with a class to the next (`FindClassedByte`): AVX2 nibble tables of every class
below 0x80 (`kClassNibbles`, exact by a static_assert; their high nibbles 0 to 7 take the 8 bits)
and a compare for 0xE2, the one byte from 0x80 with a class; without AVX2 a byte at a time. Only
bytes with a class add to `seen`, so the answer and `seenOut` are the same. Shorter text keeps the
eight-byte loop. Every PDF is byte for byte the same: 16 documents in 10 option sets (`margin=1.5cm`
among them) and 2 books (`same=162 diff=0`).

`--bench`, GCC 13.3, Ryzen 5 PRO 4650GE pinned to one core, files on tmpfs, medians of 11 runs:

| Document | before (instructions / ms) | after | Change |
|---|---:|---:|---:|
| essay.md | 25,262,324 / 2.24 | 22,570,121 / 1.93 | -10.66 % |
| essay.md, a4-landscape `--page-numbers` | 24,485,612 / 2.16 | 21,793,408 / 1.84 | -11.00 % |
| polish.md | 12,092,188 / 0.95 | 11,496,435 / 0.88 | -4.93 % |
| polish.md, a4-landscape `--page-numbers` | 11,741,851 / 0.92 | 11,146,095 / 0.84 | -5.07 % |
| readme10.md | 37,180,850 / 4.20 | 37,114,797 / 4.15 | -0.18 % |
| README.md | 3,765,380 / 0.46 | 3,758,930 / 0.46 | -0.17 % |
| tester.md | 1,266,437 / 0.20 | 1,265,048 / 0.20 | -0.11 % |
| pages2000.md | 14,869,701 / 1.24 | 14,867,667 / 1.26 | -0.01 % |

A fresh `--export --page-size=a4-landscape --page-numbers` (perf stat -r 200): polish.md
12,139,331 → 11,553,324 instructions (-4.8 %, 2.30 → 2.18 ms), license.txt 610,563 → 591,942,
README.md 5,114,761 → 5,108,287. Text +2,736 bytes.

## UTF-8 to UTF-16 without starting over (2026-11-17)

`WriteUtf8Wide` widened a text's bytes 16 a step until a step held a byte from 0x80, then decoded
the whole text again from its start a byte at a time (`WriteUtf8Units`). It now goes on where that
step starts, and `WriteUtf8Units` widens ASCII runs 16 bytes a step (`WidenAscii16`, the old
lambda) and decodes two-byte sequences in place, the rest through `DecodeUtf8` as before. Windows
keeps `MultiByteToWideChar` from the start. Same units for every input: 223,520 strings (random
bytes and pieces of ASCII, Polish, CJK, emoji, truncated, out-of-range and surrogate sequences, and a
non-ASCII byte at every position of 16 to 64 bytes) against the old function, also under ASan. Every
PDF is byte for byte the same: 16 documents in 9 option sets and 2 books (`same=146 diff=0`).

`--bench`, GCC 13.3, Ryzen 5 PRO 4650GE pinned to one core, files on tmpfs, medians of 11 runs;
polish.md is 400 paragraphs of a Polish pangram, readme10.md README.md ten times:

| Document | before (instructions / ms) | after | Change |
|---|---:|---:|---:|
| polish.md | 12,266,284 / 0.95 | 12,092,186 / 0.94 | -1.42 % |
| polish.md, a4-landscape `--page-numbers` | 11,915,948 / 0.93 | 11,741,856 / 0.92 | -1.46 % |
| README.md | 3,770,636 / 0.46 | 3,765,332 / 0.46 | -0.14 % |
| readme10.md | 37,233,118 / 4.13 | 37,180,921 / 4.18 | -0.14 % |
| tester.md | 1,267,535 / 0.20 | 1,266,435 / 0.20 | -0.09 % |
| essay.md, pages2000.md (ASCII) | | | 0.00 % |

A fresh `--export --page-size=a4-landscape --page-numbers` (perf stat -r 200): polish.md
12,310,604 → 12,139,346 instructions (-1.39 %), README.md 5,120,050 → 5,114,762; license.txt
unchanged. Text +784 bytes.

## Page numbers without the total (#38, #39, 2026-11-17)

`--page-numbers` writes "N" instead of "N / M" (a theme's `footer-center = {page} / {pages}` keeps
"N / M"). The number stays a stream of its own after the page's, but `AddPageNumber`, a
`std::string` a page grown by appends, two `AppendFixed2` and a `StandardTextWidth`, then copied by
`PdfObjects::AddStream` into a second string, is gone: `WritePageNumbers` (`page_numbers.cpp`, at
`-Os`) writes every page's whole object into one buffer kept for the thread, which `AddView` views
until `BuildInto`. The object's text before the number is formatted once for each count of digits
on pages of a fixed size (Helvetica's digits are all 556 units wide; Debug builds assert it), once
a page on long pages, and the label counts up in place. A theme's bands, PDF/A's and PDF/UA's
numbers among them, are viewed (`AddStreamView`) instead of copied. Every PDF is byte for byte what
the per-page strings wrote: 87 documents and option sets (`--compress`, `--black-text`, a theme,
`210mmxauto`, letter landscape, `--pdfa`, `--pdfua`, `--toc`, `--embed-source`, books; plain,
Unicode and 2,000-page documents) and a 10,050-page document in five sets.

`--bench`, GCC 13.3, Ryzen 5 PRO 4650GE pinned to one core, files on tmpfs, medians of 11 runs.
pages2000.md is 2,000 one-line pages between `\pagebreak`s, essay.md 1,500 paragraphs of Lorem
ipsum; "fix" is the label change alone, "now" with the writer:

| Document | fix (instructions / ms) | now | Change |
|---|---:|---:|---:|
| pages2000.md (2,000 pages) `--page-numbers` | 22,265,067 / 2.25 | 16,764,859 / 1.64 | -24.7 % / -27 % |
| same, `--black-text` | 24,023,034 / 2.49 | 17,023,594 / 1.61 | -29.1 % / -35 % |
| same, `--page-size=210mmxauto` | 22,526,274 / 2.33 | 18,272,330 / 1.81 | -18.9 % / -22 % |
| same, a theme's bands | 29,493,909 / 3.23 | 28,807,435 / 3.01 | -2.3 % |
| same, `--pdfa` | 32,004,621 / 3.32 | 31,291,108 / 3.16 | -2.2 % |
| essay.md (301 pages) `--page-numbers` | 26,358,013 / 2.53 | 25,544,408 / 2.42 | -3.1 % |
| README.md x20 (260 pages) `--page-numbers` | 73,048,971 | 72,320,254 | -1.0 % |
| tester.md `--page-numbers` | 1,291,121 | 1,278,882 | -0.9 % |

What a page number costs, over the same document without them: 3,924 instructions a page with "N /
M" (5.3.0), 3,700 with "N", 950 now; most of the rest is the object itself (its entry in
`BuildInto`, the cross-reference table and the page's `/Contents` array). Documents without page
numbers run the same instructions (within 0.006 %); peak memory of one export of pages2000.md is
5.3 to 5.5 MB in all three. Text +2,336 bytes (`WritePageNumbers` 1.7 KB).

## Round 6: the GUI's preview against the engine harness (opt6/gap, 2026-10-20)

rayomd-gui's worker took 49 ms a keystroke at the title of 700 copies of `tester.md` (lab
`lab.session`, worker median; total 51), the session harness `keys` about 26. Separated by building
the harness against the engine's own library (GCC 13) and the GUI's (GCC 16, its hardening flags),
with an options mode giving what `BuildWorker` passes (Elegant, normal margins, A4, the image cache
directory, a source map), and by a copy of the worker timing each step. Where the 23 ms went:

| Factor | Share | How it was measured |
|---|---:|---|
| `tester.md`'s images missing in the GUI lab's temporary folder: `realpath` of each failed image, 2,100 a build (a `readlink` a path component, then a `stat`; 50 % of the worker's cycles were kernel) | +12.2 ms | harness 25.9 (corpus with `docs/assets`) -> 38.1 ms (no `docs/`) |
| the same at the GUI lab's deeper path (more components a walk) | +6.8 ms | harness at the lab document's path 44.9 ms |
| the GUI's options (Elegant, image cache, source map) | +0.4 ms | harness GUI=1 against Modern; no font subset, CMap or width table is redone (callgrind: `SubsetFontName` 22 K instructions a build) |
| compiler and flags (GCC 16 with `_FORTIFY_SOURCE=3`, PIE, canaries, clash, CET) | +0.6 ms | harness against the GUI's `librayomd_engine.a` 45.5 ms |
| the worker thread, its recycled output, the render threads | +1.1 ms | worker's build 46.6 ms; render threads 3 % of the samples |
| GUI post-build work | +3.2 ms | `PdfFile::Parse` 2.2, `SourceMap::FromEngine` 0.6, `ComputeStats` 0.4 |

Kept:

- **A failed image source fails at once for the rest of its build** (`ImageRegistry::FailSource`:
  index -1 under its `source:` key; not a decode-budget refusal or a cancel). Harness at the lab's
  path: 44.9 -> 17.7 ms; kernel 80.6 -> 5.4 Mcycles a keystroke. GUI worker 49 -> 21 ms.
- **The formula fonts and images of a page's resources written once a build** (both builders: two
  strings before the page loop, empty without formulas or images; the page reserved for them):
  `AppendMathFontResources` was 7.3 M instructions a build of 4,200 pages. Harness (perf stat, CPU
  7, medians of 7/5): title of t700 without images 73.5 -> 71.9 Mcycles (90.7 -> 83.2 M
  instructions), middle of t700 with images 78.8 -> 74.8 (95.7 -> 84.2 M).

GUI, base (`53734af`) / now, medians of three interleaved runs (lab worker, `lab.session`; total
in brackets): 700 copies title 48.9 (51.0) / 20.9 (23.6) ms, middle 50.8 (53.5) / 20.7 (23.4);
70 copies title 5.1 (7.5) / 2.2 (4.0), middle 5.1 (7.9) / 2.2 (4.7). `bench.preview_latency`
p50 / p99: 700 copies 50.8 / 73.3 -> 23.6 / 45.0, 70 copies 7.3 / 8.7 -> 4.1 / 6.0, 8 copies
2.5 / 3.8 -> 2.0 / 2.9. Session3's conditions (t700 in the corpus with images, a letter in the
middle): 25.9 -> 17.7 ms.

Gates: ab.sh `--instructions` against `53734af`, the CLI -0.69 to +0.08 %, the CLI built as the
engine library -0.68 to +0.08 % on every fixture; the 2,875 / 5,936 / 6,044 byte gates identical;
session harness 2,800 random runs (7 files, with and without images) and 800 with the GUI's options,
no mismatch; ctest and `verify_cli.py` (GCC 13), GCC 11 static ctest, ASan/UBSan core tests;
MinGW `rayomd.exe` 1,472,000 -> 1,474,048 bytes.

Hardening flags, each removed from the GUI's set (GCC 16, a letter at the title of t700, session,
Mcycles / M instructions, medians of 7): all 73.0 / 85.3; without `-fcf-protection` 72.7 / 85.0,
`-fstack-clash-protection` 72.5 / 85.3, `-fstack-protector-strong` 72.1 / 84.4, PIE 72.2 / 84.9,
`_FORTIFY_SOURCE=3` 69.7 / 84.9 (-4.5 %), none 69.3 / 83.4. Two thirds of fortify's cost is
`AddOutline` (394 against 125 samples), which calls no `__*_chk` function in either build: a
difference in its code generation, cause not established. GCC 11, the release builds' compiler
(where `=3` acts as `=2`): all 72.2 / 87.0,
none 71.5 / 85.0. GCC 13 with Ubuntu's defaults (the same flags) 74.3 / 90.7. Nothing removed.

Rejected: one string holding each page's head and resources (`PageDictionaryParts`): -10.5 M
instructions a build of t700 but polish.md +0.95 %, notes.md +0.42 % (three strings for a one-page
document). glibc's `mmap_threshold`/`trim_threshold` raised in the GUI (`GLIBC_TUNABLES`): faults
a keystroke 860 -> 490, time within the noise of a loaded host (about 0.3 ms by the kernel cycles):
not worth retaining freed memory process-wide.

Open: replaying image blocks in a session (their registry answer now a hash lookup when it fails;
t700 without its image lines is 2 ms faster, 17.6 -> 15.7), `TouchesImages` over every block each
build (3.5 % of the worker), why fortify slows `AddOutline` in GCC 16 builds, the first keystroke
after a full build (p99 45 ms at 700 copies).

## Round 6: package size (opt6/size, 2026-10-20; measured, not taken)

Against `53734af` (5.2.5 with round 5), GCC 13.3 unless named; instructions by `ab.sh
--instructions` on the eight warm fixtures (callgrind), time its paired medians (A/A in brackets).
Not taken at integration: on the merged tree (with opt6/gap), two paired `ab.sh` runs against the
same tree without it gave time +0.38 % and +0.13 % geomean, README +0.53/+0.47 %, tester-noimg
+0.40/+0.57 %, code-heavy +0.40/+0.39 %: 8 KB is not worth it. The table and the curve below stay
as the record of what size costs in `tiny_pdf.cpp`.

| | 53734af | opt6/size | |
|---|---:|---:|---:|
| Linux dynamic, GCC 13 | 1,272,472 | 1,264,280 | -8,192 |
| Linux dynamic, GCC 11 | 1,284,696 | 1,280,600 | -4,096 |
| Linux static, GCC 13 | 2,182,928 | 2,178,832 | -4,096 |
| Linux static, GCC 11 | 2,275,440 | 2,271,344 | -4,096 |
| `rayomd.exe` (MinGW GCC 13) | 1,472,000 | 1,466,880 | -5,120 |
| `linux-x64.tar.gz` (`pigz -11`) | 702,526 | 700,438 | -2,088 |
| `linux-x64-static.tar.gz` | 1,087,725 | 1,085,587 | -2,138 |
| `windows-x64.zip` (7-Zip, as `release.yml`) | 789,814 | 787,207 | -2,607 |

- **`tiny_pdf.cpp` with an inlining budget of 38 and no loop unswitching** (`CMakeLists.txt`,
  GCC Release; `RAYOMD_UNSWITCH_LOOPS` keeps unswitching in `RenderMathTable`, whose formula-table
  loop cost table-heavy.md +0.47 % instructions without it). Text -5.6 KB. Instructions: notes
  +0.18 %, polish +0.16 %, essay +0.10 %, native_math +0.05 %, table-heavy +0.05 %, the others
  +0.02 %; time geomean -0.04 % (A/A +0.00 %). Byte check 2,875, `oncmp.py` 5,936 and `compare.py`
  6,044: 0 differ. Fresh exports (`fresh.sh`, 128 runs) +0.08 %, +0.78 %, +0.20 % (+2 to +22 µs,
  B faster in 52 to 61 of 128 pairs). ctest and `verify_cli.py` (GCC 13), ctest of the GCC 11
  static build.

The size and speed curve (dynamic GCC 13 binary; instructions per fixture, the largest named):

| `tiny_pdf.cpp` built with | Binary | Text | Instructions, largest | Geomean |
|---|---:|---:|---|---:|
| `--param=inline-unit-growth=38` | -4,096 | -2.9 KB | notes +0.19 %, polish +0.16 % | +0.07 % |
| 36 | -8,192 | -6.1 KB | essay +0.38 %, notes +0.33 %, native_math +0.30 % | +0.15 % |
| 34 | -12,288 | -10.1 KB | essay +0.39 %, notes +0.37 %, native_math +0.31 % | +0.18 % |
| 32 | -12,288 | -12.3 KB | essay +1.36 %, native_math +1.13 %, notes +0.54 % | +0.46 % |
| 30 | -16,384 | -15.5 KB | essay +1.39 %, native_math +1.22 %, notes +0.60 % | +0.52 % |
| 25 | -28,672 | -27.3 KB | essay +2.03 %, notes +1.66 %, native_math +1.39 % | +0.87 % |
| 20 | -40,960 | -39.2 KB | essay +2.92 %, notes +2.62 %, native_math +1.84 % | +1.29 % |
| `-fno-unswitch-loops` | -4,096 | -4.7 KB | table-heavy +0.49 % | +0.07 % |
| `-fno-split-paths` | -4,096 | -2.6 KB | code-heavy +1.23 %, README +0.42 % | +0.28 % |
| `-O3` without its loop passes (unswitch, split loops and paths, peel, distribution, ...) | -8,192 | -7.4 KB | code-heavy +1.28 %, table-heavy +0.63 % | +0.31 % |
| `-O2` | -24,576 | -25.3 KB | code-heavy +5.45 %, notes +3.38 %, essay +2.74 % | +2.29 % |
| `-O2` with `-O3`'s inlining parameters | -16,384 | -17.5 KB | code-heavy +5.25 %, notes +2.64 % | +1.91 % |
| `-O2`, the 24 hottest functions `optimize("O3")` | -16,384 | -14.0 KB | notes +2.21 %, essay +1.61 % | +1.13 % |

Time moved with the instructions (budget 20: geomean +1.95 %, `-O2` +2.57 %, the last row +1.90 %).
The other loop passes of `-O3` alone (`-fno-peel-loops`, `-fno-predictive-commoning`,
`-fno-tree-loop-distribution`, `-fno-loop-interchange`, `-fno-loop-unroll-and-jam`,
`-fno-version-loops-for-strides`, `-fno-split-loops`, `-fno-gcse-after-reload`,
`-fno-tree-partial-pre`) change no page. Under the gate (+0.3 % on every fixture) budget 38 and
no unswitching are all there is: 8 KB. Each further page costs instructions on the small and the
ASCII documents.

Measured and not taken:

- **Cold functions of `tiny_pdf.cpp` moved into an `-Os` unit** (`tiny_pdf_cold.cpp`, which
  included `tiny_pdf.cpp` for its types and helpers, so the functions moved unchanged; the state
  both share, `g_cancel` and `g_lastError`, defined in one, and the external functions fenced).
  Linked text against 53734af: the SVG and diagram glue (`ConvertSvgImage`, `ConvertSvgFile`,
  `TakeConvertedSvg`, `AddDiagram`, the SVG hosts) -561 bytes, no page; with the renderers'
  destructors -4.4 KB, but polish.md +0.46 % and notes.md +0.23 % instructions (a build's
  destructor at `-Os`: its members' destructors and `KeptBuffer::Give` become calls); with 35
  never-run members of both renderers (contents, callouts, title pages, theme faces, tagged paint,
  long pages, page-note hooks) +10.5 KB; the theme glue (`ThemeFont`, `LayOutTheme`, the theme
  texts, `AddCoverPage`, `AddPageNumber`) +1.5 KB more. Three causes: `RAYOMD_COLD` functions are
  compiled for size already (all of `tiny_pdf.cpp` at `-Os` takes about 10 KB off the code the
  fixtures never run, 105 KB off what they run); the inlining budget a moved function took GCC
  spends on others (`BuildUnicodePdfBytes` and `BuildStandardPdfBytes` +1.7 KB each, the image
  registry's paths); and the `-Os` unit compiles its own copies of the inline members and static
  helpers the moved code calls (`BreakWideWords`, `WrapText`, `ChooseFallbackFont` with its cache,
  the renderer's constructor out of line), and of their state, which must not happen at all.
- **The budget re-calibrated after such moves** (object only): with the glue and destructors
  moved, budget 38 left the hot functions as they were but for the two builders (+1.7 KB each);
  not linked, as the destructors' move failed the gate.

## Round 6: session builds of long prose (opt6/prose, 2026-10-20)

Against master `53734af`'s `BuildSession`, g++ 13.3 Release, the engine library linked into the lab
harness (`session_check bench FILE KIND WHERE`); `perf stat -e cycles:u,instructions:u` on CPU 4,
alternating A/B, medians of 3 rounds of 20 builds. e50 is 50 copies of `essay.md` (2.9 MB, 9,500
blocks, 925 pages, WinAnsi text); its edits all resync at once (99.4 to 100 % replayed): what a letter
cost was the per-build work over the whole document, not the layout.

Where a letter in e50 went before (perf, 20 Mcycles): the replayed content's copy 15 %, the text's
passes 30 % (WinAnsi transcoding 9 %, `find("]:")` and `CharacterReferenceNeed` 7 %, the parse
record's copy of the text 6 %, comparing it with the last 6 %, shifting the lines 2 %), the session's
per-block bookkeeping 15 % (marks, source map, image tests, mark places), the PDF's assembly 20 %
(outline titles, link annotations, page objects, `BuildInto`).

- **Lean bookkeeping** (`build_session.cpp`): whether a block reads images is kept per block in the
  tape (`LayoutTape::images`), runs are compared lazily (a kept range of blocks in one `memchr` over
  those bits), a replay copies the marks and source map entries in bulk and moves them in place (a
  kept block's lines shifted, not read), mark places are noted as blocks are laid out or replayed
  (Commit no longer walks the blocks), a kept block's heading marks are not relocated where it did
  not move. e50 letter in the middle 19.9 -> 18.0 Mcycles (instructions 18.9 -> 16.5 M), t700
  85.5 -> 79.0.
- **The text kept in place** (`SessionText`, `KeptText`): the session keeps the markdown and its
  WinAnsi text and changes them in place where the next text differs (one comparison of the raw
  text a build); the parse record views the kept text instead of copying it and gets the change
  instead of comparing; the font choice comes from counts kept up to date (bytes from 0x80,
  references by need, `CharacterReferenceNeedAt`), the WinAnsi text is transcoded only around the
  change (checkpoints map the markdown to it; the status-symbol bytes are checked around the
  change); "]:" is counted, not searched. A cancelled build puts both texts back. Both steps
  against master, quiet run: e50 a letter at the start / middle / end 20.5 / 20.4 / 20.3 -> 16.5 /
  15.2 / 14.0 Mcycles (x1.24 / x1.34 / x1.44, instructions x1.23 to x1.34), a line deleted 23.6 ->
  18.8 (x1.25), a paragraph inserted 21.1 -> 16.2 (x1.30), e10 x1.25, t700 85.7 -> 77.2 (x1.11),
  t70 x1.10. The start costs more than the end: the in-place change moves the text after it.
- **A source map bug in master**: `SameBlock` ignored whether a block has source lines, so a table
  of contents inserted by `--toc` and one at a "[TOC]" paragraph counted as equal and the replay
  left out the paragraph's map entry (harness, `mermaid.md` seed 1001 with `WINANSI=1`).
- First build of a new session (cleared each time), e50: master 118.9 M instructions, now 121.8
  (+2.4 %; the kept text's copy and counts, the image bits and mark places); against `BuildPdf`
  109.5 M (+11 %; cycles +22 % on a busy host, with the freed memory faulted in again). Not reached:
  the +1 % goal (see open items).
- Checks: harness (`session_check`, extra snippets for Latin text, references, status symbols and
  broken UTF-8; `WINANSI=1` keeps documents Latin): 3,000+ random sequences of 20 to 40 edits over
  the warm fixtures, generated and wiki pages, media and parse-heavy documents, t70 and e10, Hebrew
  with a fallback font, ten option profiles and cancelled builds: all identical to `BuildPdf`.
- Rejected: `build_session.cpp` at `-O2` (e50 letter -4 % instructions, t700 -3.4 %) for now: more
  code in the GUI for what the steps above took more of.
- Open after this step (see the continuation below): shifting the parse lines in place, image blocks
  replayed when the registry gives the same answer (opt6/gap makes a failed source a lookup), long
  prose without headings (no e50 edit failed to resync).

Continued (opt6/prose, second part). The command line is byte-identical to master again: the
`OptionsTakeTrueType` helper shared by `ChooseFonts` and `SessionFonts` moved GCC's inlining of
`ChooseFonts` into `BuildDocument` (symdiff: `ChooseFonts` and its `.cold` split out, `.text` +608
bytes); `SessionFonts` now repeats the options' test. Paired, CPU 1 (CCX0, nothing else on it),
alternating, medians of 5 rounds of 10 builds, against `ca1f336`:

| case | ca1f336 Mcycles | now Mcycles | cycles | instructions |
|---|---:|---:|---:|---:|
| e50, letter at start / middle / end | 16.19 / 15.07 / 13.70 | 13.32 / 10.95 / 8.6 | x1.22 / x1.38 / x1.59 | x1.37 to x1.45 |
| e50, line deleted / paragraph inserted (middle) | 18.58 / 15.93 | 14.22 / 11.98 | x1.31 / x1.33 | x1.33 / x1.35 |
| e10 / t70 / t700, letter in the middle | 2.75 / 7.46 / 77.4 | 1.78 / 6.04 / 61.2 | x1.55 / x1.24 / x1.27 | x1.40 to x1.45 |
| e50, first build of a new session (BuildPdf 50.0) | 61.4 (with the assembly tape; master's 62.2) | 58.4 | x1.05 | x1.01 |

(e50 end and the first build are the commit before the streaming copy; it changed neither. Master's
20.4 Mcycles for e50 a letter in the middle is Prose's measure on CPU 4.)

- **The assembly taken from the last build** (`AssemblyTape`, build_session.h; the session's code in
  tiny_pdf.cpp is behind `RAYOMD_BUILD_SESSION`): an external link annotation is the last build's
  bytes where the link is the one the last build had at its index on the page its content was
  replayed from (`LayoutSession::PageOrigin`; rectangle and the target text's address, which a
  replay shares, compared); an outline entry where its title, the objects it names and its top are
  the same; the page dictionaries after the first are the first's text before `/Contents` and their
  own objects, one after another in one buffer. All are views (`Reserve` + `SetView` once a buffer
  no longer grows): no string an object, so `~PdfObjects` frees nothing. e50 letter 15.6 -> 11.7 M
  instructions (callgrind), 15.73 -> 13.64 Mcycles.
- **Replayed pages left in place**: when the caller gives back the PDF the session's last build
  wrote (the same string and size, and no layout began since: `HoldsLastOutput`), the replays before
  the first laid-out block find their content where BuildInto put it (`LayoutTape::pageFile`, from
  its gaps) and copy only the byte the string's terminator overwrote. After a laid-out block nothing
  is taken in place: a renderer writes past its end (TailWriter's fixed-width numbers). Only the
  first layout of a Build may (a fallback font's second layout wrote the buffer). e50 letter at the
  end 13.7 -> 9.0 Mcycles, middle -2.2; the start gains nothing (its tail is shifted).
- **A long replay copied with streaming stores** (from 1 MB a run, SSE2): -4 % at the start, -2.7 %
  in the middle.
- Smaller: `PlaceContents` skipped where the session's parse keeps its record (it holds no marker
  then, `SessionParseUnmarked`); `CountReferences` searches the change alone (it read the rest of
  the text); the first tape reserved by blocks and copied in one piece with its page gaps;
  `CountHigh` 64 bytes a step.
- Where an e50 letter's 11 Mcycles go now (perf): comparing the caller's text with the kept one
  19 % (two 2.9 MB streams from memory; only a change range from the caller could avoid it), the
  replayed content's copy after the edit ~20 % at the start, the marks' copy 5 %, `BuildInto` 5 %,
  shifting the parse lines 4.5 %.
- First build of a new session, e50: +17 % cycles, +9 % instructions over `BuildPdf` (was +22 /
  +10 %). What is left is mostly inherent to keeping a tape: the tape's copy of the 7.2 MB content
  (3.3 %), the kept text's copy (2 %), the per-block marks and loop (about 3 %), the parse record
  (2 %). The +3 % goal is not reached.
- Rejected: copying and moving the marks in one pass (`push_back` per mark): +0.9 M instructions,
  +4 % cycles; an append-mode WinAnsi transcoder (a template in text_utils.cpp) for the first
  build: the command line's code moved (same size, other addresses) and the copy it saves is from
  L2.
- Pre-existing, not of this branch: the harness' `latin-007.md` seed 4006 (footnotes at the foot of
  the page, A5) runs out of memory in master's session and `BuildPdf` alike.
- Checks: harness (cancelled builds now half of the time into the output the next build gets)
  over the small set, `WINANSI=1`, Hebrew with a fallback font and t70/e10, about 2,600 sequences
  of 20 to 30 edits: identical (one run per set is the seed above); ctest and `verify_cli.py`
  (GCC 13); `rayomd` byte-identical to master's (cmp), so check.sh, oncmp, compare.py, fresh.sh
  and the command line's ab.sh have nothing to compare.

## Round 5: package size (opt5/size, 2026-10-19)

Against 5.2.5 (`ac59556`), GCC 13.3 unless named; the Linux archives of the GCC 11 builds, as the
release runners make them. Every build keeps the 2,875 PDFs of the byte check and the 5,936 and
6,044 feature-on exports; ctest and `verify_cli.py` (GCC 13), ctest of the GCC 11 static build.

| | 5.2.5 | opt5/size | |
|---|---:|---:|---:|
| Linux dynamic, GCC 13 | 1,268,376 | 1,251,992 | -16,384 |
| Linux dynamic, GCC 11 | 1,280,600 | 1,264,216 | -16,384 |
| Linux static, GCC 13 | 2,285,824 | 2,162,448 | -123,376 |
| Linux static, GCC 11 | 2,378,336 | 2,254,960 | -123,376 |
| `rayomd.exe` (MinGW GCC 13) | 1,473,536 | 1,457,152 | -16,384 |
| `linux-x64.tar.gz` | 727,256 | 692,879 | -34,377 |
| `linux-x64-static.tar.gz` | 1,178,766 | 1,078,377 | -100,389 |
| `windows-x64.zip` (5.2.5: zlib level 6 standing for Compress-Archive) | 820,313 | 782,953 | -37,360 |

- **No padding before jump targets** (`-falign-jumps=1`, GCC release builds): GCC pads a target
  only jumps reach to 16 bytes, up to 10 bytes of no-ops after an unconditional jump, which never
  run. Code -15.1 KB (`.text.hot` -9.1 KB, `.text` -6.0 KB), every binary above one 4 KB page
  or more (-16,384). Instructions (callgrind, `ab.sh`) +0.00 to +0.02 % on the eight fixtures.
  Cycles (`perf stat -e cycles:u`, CPU 5, alternating pairs; A/A on that host: medians within
  ±0.7 %, notes 1.7 %): 31 pairs 5.2.5 -> candidate geomean +0.41 % (A/A +0.35 %), 41 pairs
  the other way -0.02 %, notes.md +1.3 and +1.8 % in both; with functions and loops pinned
  (`-falign-functions=64 -falign-loops=32` on both) geomean -0.12 % and notes.md -0.42 %: the
  release build's notes.md difference is placement. Fresh exports (`fresh.sh`, 128 runs) -0.01 %.
- **Release archives at zopfli strength** (`release.yml`): `tar | pigz -11` instead of `tar -z`
  (gzip -6) and 7-Zip's `-tzip -mx=9 -mfb=258 -mpass=15` instead of `Compress-Archive`; the same
  formats. 5.2.5's binaries: `linux-x64.tar.gz` -29,404, the static archive -52,109, the zip
  -32,498 (against zlib level 6). `pigz` is installed with the build dependencies; 7-Zip is part
  of the Windows runner image.
- **No unwinder in the static build either** (`no_unwind.cpp` for static Release builds too, with
  `no_unwind.ld`): glibc's libc.a calls three more unwinder entry points, C's personality routine
  for stdio's cleanup regions and `_Unwind_ForcedUnwind`/`_Unwind_GetCFA` for a thread's exit or
  cancellation, which RayoMD never does; defined there (they abort), libgcc_eh.a is not linked,
  and the unwind tables of libc.a and libstdc++ go: static GCC 13 2,269,440 -> 2,162,448, GCC 11
  2,361,952 -> 2,254,960 (-106,992 each). `static_frames.cpp`, which kept GCC 13's unwinder from
  sorting the FDEs at start, is gone with the unwinder. Static byte check 2,875: 0 differ; ctest
  and `verify_cli.py` pass; fresh exports (`fresh.sh`, 128 runs, against the static build of the
  step before) geomean -1.26 %.

Measured and not taken:

- **Cold whole functions of `tiny_pdf.cpp` at `-Os`** (`__attribute__((cold, noinline,
  optimize("Os")))`, the form agreed in round 4): larger, not smaller. GCC inlines into a function
  of lower optimization level only the callees whose call costs more than their body (the
  "optimization mismatch" rule), so what `-O3` had inlined into the cold function, mostly
  single-caller templates and statics (`AddLinkAnnotationObjects<BookTargets>` 1.8 KB,
  `BuildInTrueType<…>` 1.1 KB, `make_shared<PdfImage>` 2 KB, the copy of `PdfOptions`, the
  destructors of `BookTargets` and `FootBuffers`), now stands out of line at `-O3`, beside its
  inlined copies in the hot callers. Those functions are cold already, and GCC optimizes cold
  functions for size, so `-Os` takes little more off their own bodies. The 70 `RAYOMD_COLD`
  functions of books, embeds, themes, image cache, font folder scan, PDF/A, PDF/UA, page notes,
  long pages and SVG host glue: object +8,539, linked GCC 13 binary +8,320 bytes (GCC 11 object
  +3,886); with the 30 more of contents, numbering, aligned blocks, CFF and page numbers, and
  attributes on 16 never-run functions that had none (116 functions): +8,320 too. Singly, 20 of
  117 made the object smaller, -8,430 together, -5,898 of it `ImageRegistry::Decode` (below);
  the 9 that left the code of the functions the fixtures run as it was, by 265 bytes together.
  The attribute kept `-fno-exceptions`, no unwind tables (no `.eh_frame`), the stack protector
  (`%fs:0x28` canaries and `__stack_chk_fail` calls) and `endbr64` (checked on
  `StandardThemeText::Emit`). A plain `cold` attribute on the never-run functions without one
  behaved the same; `ImageRegistry::Decode` cold is -8 KB, but `DecodeImageBytes`, which GCC
  then treats as called from cold code only, holds the per-pixel PNG paths.
- `-falign-loops=1` on top: 4 KB more and -0.10 to -0.25 % instructions, but cycles +0.64 %
  (code-heavy), +1.10 % (essay), +1.01 % (native_math), +0.57 % (tester-noimg), 41 pairs.
- `-fvect-cost-model=very-cheap` for the `-O3` units: -8,192, code-heavy +4.83 % instructions.
- `-Oz` for the `-Os` units (GCC 13): -4,096; GCC 11 has no `-Oz`. `-fno-inline-small-functions`,
  `-fno-ipa-cp`, `-fno-partial-inlining` or smaller inlining parameters for them: no page less.
- `-fno-plt` and `-fno-ipa-cp-clone`: +4,096 each. `-z noseparate-code`: no page less.
- Profile feedback (`-fprofile-use` trained on the warm fixtures, the fresh documents and 60
  generated ones): +16,384; with `-fprofile-partial-training` +126,976.
- The formula fonts' glyph programs compressed: `kMathGlyphBytes` (46 KB) deflates to 40 KB.
- The static build's libc: `strerror` links gettext (28 KB), but glibc's `dlopen`, `malloc`'s
  messages and the resolver's configuration link it as well.
- For scale: all of `tiny_pdf.cpp` at `-O2` -24,576, at `-Os` -151,296 bytes.

## Round 5: images, SVGs and diagrams in the preview (opt5/media, 2026-10-19)

Against 5.2.5 (`ac59556`). The GUI builds its preview on every key, on one worker thread, through
`BuildSession`. A lab loop (`media_loop`, not in the repository) builds one document on a warm
thread, 3 builds and then 10 measured ones, a letter typed at the end of the title each time,
through `BuildPdf` or one `BuildSession`; each document is a few paragraphs around its media:
four copies of an opaque 640x400 PNG (720 KB, its stream passed through), of a 480x320 PNG with
transparency (re-encoded, kept by the process), of a JPEG (46 KB); two 2560x1600 screenshots
(2 MB each, with and without transparency); eight SVG files (4 to 11 KB, shapes, gradients and
text); three copies of an SVG with a 250 KB `data:` PNG; nine Mermaid diagrams; `native_math.md`.

What a warm build did again for each kind in 5.2.5 (callgrind instructions a build, the standard
fonts; kernel work from `perf stat`):

| Document | BuildPdf | Session | Repeated each build |
|---|---:|---:|---|
| png-opaque | 1,567,660 | 818,885 | copying the 720 KB stream into the output; in BuildPdf once more, when the first page outgrew the gap left for the objects before it |
| png-alpha | 500,932 | 286,187 | the same (192 KB); `realpath` (7 `readlink`) and a `stat` an image: 44 K kernel instructions |
| jpeg | 178,391 | 152,338 | resolving the path, the stream copy |
| shot | 1,096,731 | 594,995 | the stream copy (4.3 MB), twice in BuildPdf |
| svg | 7,480,472 | 7,355,598 | reading and converting all eight files (95 %); 64 `readlink` a build, 0.8 M kernel instructions |
| svg + `data:` | 39,316,744 | 39,163,688 | converting the SVGs: base64 by `push_back` a byte (18 %), SHA-256 of each image (46 % in callgrind's portable code; SHA-NI on the hosts) |
| mermaid | 194,643 | 174,169 | nothing: diagrams are kept since 5.2 (their key and glyph replay, 10 K) |
| math | 1,065,415 | 477,120 | in BuildPdf the formulas' layout; a session replays them |

No decode, re-encode or font subsetting repeated: decoded PNGs and their failures were kept by
file stamp already, the subset is cached by its CIDs. Kept steps:

- **SVG forms kept for the process** (`ConvertSvgFile`, `TakeConvertedSvg`, `diagram_cache.cpp`'s
  `ConvertedSvg`): by the file's key and stamp, the renderer's fonts and the index of its first
  `data:` image; a hit registers its images again (charged to the decode budget) and replays its
  text into the glyph sets as a kept diagram does. Not kept when the budget refused an image or the
  build was cancelled. With it, **PrepareOutput reserves the first page's gap** (`PageGapBefore(0)`):
  every image stream was copied once more per BuildPdf. BuildPdf svg 7.48 M -> 0.39 M, svg + `data:`
  39.3 M -> 0.24 M, png-opaque 1.57 M -> 0.84 M, png-alpha 0.50 M -> 0.31 M, shot 1.10 M -> 0.61 M;
  sessions svg 7.36 M -> 0.36 M, svg + `data:` 39.2 M -> 0.22 M.
- **Known image paths resolved with one `stat`** (`KeptImagePath` in `vault.cpp`, POSIX): the
  resolution inside the root is kept with the stamp of the file found, and the joined path is
  taken again while it names a file of that stamp; the stamp then serves the image caches. A theme's
  logo the same way (no root). Kernel instructions a build: svg 310 K -> 61 K, png-alpha 44 K ->
  12 K, a theme logo 51 K -> 20 K.
- **base64 decoded a group at a time** (`DecodeBase64`): a first conversion of svg + `data:`
  60.3 M -> 49.3 M instructions.

After them (callgrind a build; BuildPdf / session, the standard fonts and DejaVu Sans as theme):

| Document | Standard 5.2.5 | Standard now | DejaVu 5.2.5 | DejaVu now |
|---|---:|---:|---:|---:|
| png-opaque | 1,567,660 / 818,885 | 839,462 / 813,657 | 1,747,609 / 918,141 | 992,693 / 913,044 |
| png-alpha | 500,932 / 286,187 | 307,101 / 281,061 | 464,295 / 382,906 | 459,241 / 377,878 |
| jpeg | 178,391 / 152,338 | 172,507 / 147,164 | 299,674 / 218,563 | 294,410 / 213,278 |
| shot | 1,096,731 / 594,995 | 604,243 / 535,833 | 1,286,233 / 740,491 | 791,022 / 729,881 |
| svg | 7,480,472 / 7,355,598 | 345,478 / 315,639 | 7,547,677 / 7,458,184 | 548,346 / 458,467 |
| svg + `data:` | 39,316,744 / 39,163,688 | 239,632 / 214,930 | 39,336,274 / 39,260,634 | 387,338 / 311,661 |
| mermaid | 194,643 / 174,169 | 195,292 / 175,099 | 360,101 / 291,346 | 360,753 / 292,148 |
| math | 1,065,415 / 477,120 | 1,065,424 / 477,228 | 1,448,531 / 740,100 | 1,448,503 / 740,127 |

Wall time a build (CPU 5 of a busy host, medians of three runs of 200; ms, BuildPdf / session,
standard fonts): svg 2.16 / 2.04 -> 0.085 / 0.109, svg + `data:` 4.31 / 4.31 -> 0.029 / 0.028,
png-opaque 0.086 / 0.067 -> 0.054 / 0.047, png-alpha 0.053 / 0.044 -> 0.032 / 0.033, jpeg 0.044 /
0.041 -> 0.030 / 0.029, shot 1.18 / 0.76 -> 0.79 / 0.79; mermaid and math unchanged. DejaVu Sans:
svg 2.01 / 2.03 -> 0.119 / 0.106, svg + `data:` 4.34 / 4.33 -> 0.049 / 0.042. The command lines'
single exports are unchanged (byte gates, warm ab within +0.09 % instructions).

Measured and not done:

- **Replaying image and diagram blocks in a session** (an image resolving to the same registry
  entry at the same index): the registry must still be asked for every image, in order, for the
  XObjects and the decode budget, and that call is now most of such a block: in a session build
  of svg an image block is 8.0 K instructions of which `ResolveSource` 6.8 K (the `stat`, keys and
  lookups), a diagram block 2.3 K of which `AddDiagram` 1.1 K (DejaVu: 5.2 K and 4.0 K, the glyph
  replay). A replay would save at most 3 to 5 % of such a build; `build_session.cpp` keeps laying
  them out.
- **The output buffer reused between builds**: no change at 0.7 and 4.3 MB of output (glibc
  reuses the freed blocks). What is left of an image document's warm build is mostly copying its
  streams into the PDF (png-opaque 727 K of 814 K instructions in a session, shot 510 K of 536 K).
- A formula cache: a session lays formulas out only in the blocks an edit touched.
- Windows: `TryOpenDirect` opens each local image every build (a handle, its final path, the
  folders below the root); not changed here, as it needs MinGW and Wine runs.

## Round 5: incremental builds, parse reuse (opt5/session, 2026-10-19)

Against 5.2.5's `BuildSession` (`ac59556`), g++ 13.3 Release, the engine library linked into the lab
harness; `perf stat -e cycles:u,instructions:u` on CPU 4 of a shared host, session builds alternating
the text before and after the edit (the GUI's case), medians of 3 paired rounds. Design and rules:
`incremental_builds.md` ("Parse reuse").

- **The parse goes on from the last build's** (`ParseInSession`, `session_parse.h`): every line is
  still split and classified, then the block loop starts at the last pass before the edit that the
  last parse began at an Empty line with no HTML element open, and stops at the first pass after it
  that the last parse began on the same line of the unchanged end in the same state; the blocks
  before and after are the last build's, kept in place (`SessionBlocks`). A letter typed in the
  middle: t700 273 -> 176 Mcycles (x1.55, instructions 262 -> 144 M), t70 27.4 -> 15.9 (x1.73),
  e50 45.9 -> 34.8 (x1.32). The parse of t700 went from 149 M to 52 M instructions (callgrind), of
  which classifying every line is now most.
- **Page gaps in session builds** (`LeaveGaps` no longer off; `Replay` copies page by page, each new
  page after `StartPageContent`'s gap, `LayoutTape::pageGaps`): `BuildInto` moves nothing on a
  replayed layout. On top of the parse step: t700 x1.11 cycles, t70 x1.09, e50 x1.04, instructions
  even (callgrind counted the move as 24 M a build of t700).
- **The session's parse in a copy of the parser compiled apart** (`session_parse.cpp` compiles
  `markdown_parser.cpp` a second time, its external functions renamed; the level parse is
  `markdown_parser_level.inc`, included as `ParseMarkdownImpl` without hooks and as
  `ParseSessionDocument` with them). With the hooks in `ParseMarkdownImpl`, ordinary `BuildPdf`
  builds in the engine library measured +0.41 to +0.78 % instructions on notes, README and
  tester-noimg (GCC no longer inlined a string destructor there); a second copy in the same unit,
  +1.3 to 2.1 % (single-caller helpers no longer inlined). Tried first without effect: keeping NRVO
  of `blocks`, a thread-local tested at each hook instead of a local, the definition marks passed as
  a pointer. Now `ab.sh --instructions` of the CLI compiled as the engine library (with
  `RAYOMD_BUILD_SESSION`, the session sources linked in) against 5.2.5 the same way: -0.00 to
  +0.03 % on every fixture. The command line's `.text` is byte-identical to 5.2.5's. The copy costs
  session builds of t700 3 % more instructions (its inline-markdown calls are not inlined).
- All steps, a quiet re-run (7 paired rounds, ranges within 2 %): t700 a letter or a line deleted
  in the middle 183 -> 108 Mcycles (x1.67 to x1.69, instructions x1.77); t70 x1.61 (x1.78); e50
  a letter at the start, middle or end x1.29 to x1.30 (instructions x1.45 to x1.52), a line deleted
  x1.14 (x1.38), a paragraph inserted x1.27 (x1.41). e50 stays under x1.4 in cycles: what is left
  is classifying every line (now its largest part), the comparisons and the copies.
- First keystrokes (lab harness, t700, a new session, letters typed one after another, a new output
  string each build, quiet host): the full build 183 ms, then 59, 53, 41, and 32 from the fourth
  on. Three unchanged builds first take 59, 43, 32; the two edits after them still 42 and 41, so
  part of the warm-up is the session's (an edit's buffers), part the process's. With glibc's
  `MALLOC_MMAP_THRESHOLD_` and `MALLOC_TRIM_THRESHOLD_` raised, the first three keystrokes are 51
  ms each and the rest 32: large buffers handed to and taken back from the kernel each build cost
  much of it (in a loaded run, 65 -> 33 ms steady). Not fixed here; the GUI could keep its output
  buffer or set those thresholds.
- **Only the changed lines classified** (`ClassifyInSession`, `session_parse.cpp`; incremental_builds.md
  "Line classes"): the lines and classes are the last parse's, shifted; the passes that carry a
  state (`ResolveMathOpeners`, the definitions') run again between blank lines with no fence open.
  Measured first, as the shift is still a pass over every line: about 24 instructions a line
  against about 300 for splitting, classifying and the passes. A letter in the middle, against
  `e37f9af` (CPU 7, 3 paired rounds): t700 109.1 -> 90.5 Mcycles (x1.21, instructions 147.7 -> 98.2
  M), t70 x1.19 (x1.51), e50 x1.10 (x1.17); the parse of t700 57 -> 6.5 M instructions a build.
- **The tape's content in pieces** (`LayoutTape::pieces`): what a build replayed stays in the
  buffer the last tape had it in, what it laid out goes into one of its own; one buffer again when
  they pass twice the content. On the step before (5 rounds): t700 88.7 -> 83.1 Mcycles (x1.07),
  t70 x1.16, e50 x1.12, instructions even; dropping the copy outright (a lab build) measured 81.8 on
  t700, so the pieces cost about 1.3 Mcycles.
- **The first keystrokes**: the builders reserve the output for the text's length and no more, so
  a recycled output (the GUI keeps it now) moved to a new buffer of twice its size when the text grew
  by a letter: 7,300 page faults (28 MB of new pages) at the first edit. `BuildSession::Build`
  leaves room for a text a sixteenth longer, the parse record's text the same, and a session's
  first tape and records are reserved from the last's. Lab harness `keys` (t700, letters typed one
  after another in the middle, CPU 7, output kept, ms, the range of three runs; the whole build was
  already slower at `e37f9af`, not measured further):

  | build | 5.2.5 | `e37f9af` | now |
  |---|---:|---:|---:|
  | the whole document | 175-180 | 183-189 | 182-187 |
  | keystroke 1 | 81-83 | 61-62 | 35-37 |
  | keystroke 2 | 63-64 | 47-49 | 26.5-28 |
  | keystroke 3 | 63-65 | 43-45 | 26-28 |
  | keystroke 4 | 50-53 | 32-34 | 26-27 |
  | keystroke 5 | 50-52 | 32-34 | 26-28 |

  With a new output string each build: now 43-45, 26.5-27.5, 27-29, 26.5-27.5, 32-34 (the last the
  process's: glibc hands a freed 30 MB string back). After three unchanged builds, edits take 26 ms
  from the first (`e37f9af`: 44, 44, 33). What is left of the first keystroke: 5,550 page faults (the
  new parse record and tape, the PDF's object table).
- All of round 5 against 5.2.5's `BuildSession` (paired, CPU 7, 5 rounds, ranges within 2 %): t700
  a letter at the start, middle or end, a line deleted or a paragraph inserted in the middle 182-186
  -> 84-87 Mcycles (x2.14 to x2.18, instructions x2.52 to x2.69); t70 17.7-18.3 -> 8.1-8.9 (x2.01 to
  x2.20); e50 a letter 30 -> 20 (x1.50 to x1.53, instructions x1.72 to x1.80), a line deleted x1.29
  (x1.60), a paragraph inserted x1.47 (x1.65). Against `e37f9af` (a busier run, ranges to 10 %):
  t700 x1.26 to x1.40 (instructions x1.47 to x1.50), t70 x1.27 to x1.33, e50 x1.20 to x1.25.
- Gates: `ab.sh --instructions` of the command line against 5.2.5 and of the command line built as
  the engine library against `e37f9af`: +0.00 % on every fixture (the command line's `.text` and the
  engine's `markdown_parser.o` and `tiny_pdf.o` code are those of `e37f9af`); the byte check's 2,875
  PDFs, `oncmp` 5,936 and the embeds' 6,044 exports identical; MinGW's `rayomd.exe` the size of
  5.2.5's.
- Not done: footnote documents (replay the body when the numbers are equal), the worst case's
  measure, the first keystroke's new memory (the session's records could be made at the whole
  build, which would move the cost there).

## Round 4: package size (opt4/size2, 2026-10-19)

Against 5.2.4 (`27cf8f0`): the dynamic Linux binary of GCC 13 (GCC 11, the release runners', in
brackets) and MinGW's `rayomd.exe` (GCC 13, as the cross image builds it). Every step keeps the
2,875 PDFs of the byte check, the 5,936 and 6,044 feature-on exports, and under Wine the 359
documents in eight option sets of the MinGW build; `ab.sh --instructions` within +0.3 % on every
fixture.

- **libstdc++'s throws abort where they are made** (`src/cli/std_throws.cpp`): its one archive
  member of `std::__throw_*` linked the exception classes, their copy-on-write strings and
  `std::system_error`'s categories; the MinGW CLI also takes `no_unwind.cpp` (no SEH unwinder or
  personality routine). Linux -12,312 (-8,216), `rayomd.exe` -51,712.
- **MinGW's string members one by one** (`src/win32/string_instances.cpp`): GNU ld keeps every PE
  function that has SEH unwind data (its scripts `KEEP` `.pdata`, binutils 2.47 too), so
  `--gc-sections` drops no function of an object once one of its members is linked: the first
  `std::string` member called linked all of `string-inst.o` and `wstring-inst.o`. Explicit
  instantiations of the members the program calls: `rayomd.exe` -31,744. With a gc that drops
  unreferenced functions with their unwind data, `rayomd.exe` would hold 30 KB less code, nearly
  all of it those members (measured with `.pdata` and `.xdata` discarded).
- **No printf on MinGW**: libstdc++ makes MinGW's `snprintf` and `swprintf` libmingwex's own
  (`__mingw_pformat`, with gdtoa for `%f`); the batch report's numbers (an exact `%.3f`,
  `AppendThousandths`, the same text as glibc's and MinGW's printf on 6.6 million doubles), the
  temporary file's name and a URL's port are written by hand. `rayomd.exe` -30,208.
- **The icon's PNG images recompressed** (zopflipng, the same pixels): `rayomd.exe` -7,168.

Against 5.2.4: the dynamic Linux binary 1,276,592 -> 1,264,280 (GCC 11 1,280,624 -> 1,272,408),
`rayomd.exe` 1,588,224 -> 1,467,392.

## Round 4 against 5.2.4: hot paths (opt4/hot4, 2026-10-19)

Measured against 5.2.4 (`27cf8f0`), g++ 13.3 Release, Docker; instructions by `ab.sh
--instructions` (callgrind, which counts each byte a `rep movsb` copies), cycles by `perf stat -e
cycles:u` in alternating runs of builds with `-falign-functions=64 -falign-loops=32` (a busy host).
Every step keeps the 2,875 PDFs of the byte check and the 5,936 and 6,044 feature-on exports.

- **Page content rendered where it ends up** (`PdfObjects::LeaveGaps`, `StartPageContent`): each
  page's content starts after the bytes the thread's last build put before it (the header and the
  objects before the first page; between pages the page's objects and the next stream's head),
  and `BuildInto` moves a payload only when its gap was wrong, towards either end (those towards
  the front first, from the first). Builds of an unchanged layout move nothing. Callgrind
  instructions code-heavy -5.4 %, table-heavy -5.3 %, README -4.1 %, tester-noimg -2.1 %, others
  -0.1 to -0.5 %; perf (no byte counting): -0.1 to -0.5 %; aligned cycles table-heavy -2.6 to
  -3.5 %, code-heavy -2.1 to -2.3 %, essay -1.3 %, native_math -0.7 %, others even. A first export
  pays for keeping the gaps: +0.8 K instructions on a 200-byte note, +3 K on 15 to 33 KB. A first
  try that added a parameter to `BuildInto` renamed it out of `src/hot.ld`'s list: notes and polish
  +0.7 to +1.2 % cycles, L1i misses +25 %, at fewer instructions.
- **Math control words looked up without a `strlen` a step** (`FindCommand`, math_parser.cpp): the
  binary search compared the word with each entry through `string_view::compare(const char*)`, a
  `strlen` and a `memcmp` at each of its nine steps (3 % of the cycles of a 1.4 MB build of
  `tester.md` without images, the GUI's case); the entry is now read once up to the first
  difference, and a static_assert checks the table's order. tester-noimg -2.0 % instructions,
  -1.4 % cycles; others unchanged.
- **Reference links resolved in runs** (`ResolveReferenceLinks`): in a document with link
  definitions every paragraph with a '[' was copied a `push_back` a byte; the bytes up to the next
  one that may be syntax (`FindByteClass`) are now appended at once. tester-noimg -1.4 %
  instructions, -1.2 % time; others unchanged.

## Round 5 against 5.2.5: hot paths (opt5/hot, 2026-10-19)

Measured against 5.2.5 (`ac59556`), g++ 13.3 Release, Docker; instructions by `ab.sh --instructions`
and callgrind, cycles by `perf stat -e cycles:u` in paired round-robin runs on one CPU of a busy
host (15 rounds unless said). Besides the eight `ab.sh` fixtures: `tester.md` without its images
700 times (3.4 MB, the GUI's case, 2 builds a run) and two CJK documents of the CJK matrix
(`cjkmany.md`, 15 KB of CJK, and `essay-cjk.md`) with Noto Sans CJK as the fallback font. Every
step keeps the 2,875 PDFs of the byte check and the 5,936 and 6,044 feature-on exports (the CFF
and fallback steps also the 470 exports of the CJK matrix).

- **Math parser: no zeroed environment names, a brace table written at braces, a kept arena.** A
  `Parser` (one a formula) zeroed 32 `string_view`s (512 bytes, `rep stos` at `-Os`) and filled its
  brace table over the whole formula; `MathFormula::Layout` allocated a parse arena a formula (now
  the thread's). tester x700 -1.2 % cycles; tester-noimg -0.70 % instructions.
- **The math units at `-Os` with vector string operations and small inlining.** At `-Os` GCC copies
  and zeroes the layout's 64-byte `Box` with `rep movs`/`rep stos` (half of `LayoutNode`'s cycles,
  89 % of `Layouter::Open`'s: tens of cycles to start each) and calls every one-line helper. With
  `-mstringop-strategy=vector_loop --param=max-inline-insns-size=12` (GCC only;
  `CMakeLists.txt`'s `small_step_options`) the size/speed curve on tester x700, cycles against the
  step before:

  | Math units | Text | Cycles |
  | --- | ---: | ---: |
  | `-mstringop-strategy=libcall` | +0.4 KB | -2.9 % |
  | `vector_loop` | +2.0 KB | -4.1 % |
  | `vector_loop`, inline size 10, parser only | +4.3 KB | -7.9 % |
  | `vector_loop`, inline size 10, layout only | +6.8 KB | -6.7 % |
  | `vector_loop`, inline size 8 | +7.3 KB | -8.9 % |
  | `vector_loop`, inline size 12 (kept) | +9.0 KB | -10.8 % |
  | `-O2` | +52.2 KB | -15.7 % |

  `ab.sh`: tester-noimg -12.6 % time, -5.71 % instructions; table-heavy -0.42 %; others 0. What
  `-O2` adds beyond: `FindCommand` inlined into `Peek`, `WriteFixed2` into `OpWriter::Number`, the
  `EmitText` loop (about 1 % each).
- **`UsedCidSet::Values` read off the bits** from 256 CIDs on: sorting 5,000 CIDs of a page of CJK
  took 1.4 M instructions a build (`std::sort` fell back to heapsort). cjkmany warm -19 % cycles,
  -25 % instructions; the fixtures within 0.02 %.
- **`cff.cpp` in the same group**: a fresh export of cjkmany -13 % cycles (task-clock 24.0 ->
  21.7 ms) for 2.2 KB; warm builds reuse the cached subset.
- **`ChooseFallbackFont` counts a candidate's missing characters a word at a time** (bit arrays
  instead of a lambda call a character in a cold function): cjkmany warm -5.6 % instructions.

Rejected or left in this round:

- `-mmemcpy-strategy=`/`-mmemset-strategy=` tables: ignored at `-Os` (GCC takes only
  `-mstringop-strategy` when optimizing for size). `-O2` without alignment (`-falign-*=1`): +48 KB.
- Per-build allocations (DHAT with a build that keeps unwind tables): README about 1,000 blocks a
  build, table-heavy 7,200 (4,200 of them `SplitTableCells`' rows and cell strings), tester-noimg
  530; malloc and free are 7 to 9 % of the cycles of README, table-heavy and tester x700. Most are
  structural: the parser's block strings, `Block::rows` as vectors of strings, `PdfObjects`' one
  string an object, and the cold formula-paragraph path (`WrapMathWords`: a vector of lines of
  spans, a `wstring` a span). Small ones left: `SplitTableCells` reserves 4 cells (a realloc for
  wider rows; the header's count is known), `IsTableStart`'s alignment vector grows from empty,
  `HeadingTargets::Index` does not reserve its map.
- table-heavy's `memchr` (7.6 % of cycles): `SplitTableCells` 1.9 %, `WrapMathCell`'s one search a
  cell for `kMathTextOpen` 1.8 %, the parser's `MayContainMath` and `EraseMathTextBytes` 2.2 %,
  `ParseInlineRuns` 1.0 %; the parser knows which cells hold formulas, but the block has no place
  for it.
- Callgrind runs `Sha256BlocksPortable` (valgrind hides SHA-NI): the 11 % it shows for cjkmany is
  not there natively.

## Round 4: incremental builds for the preview (opt4/incremental, 2026-10-19)

`TinyPdf::BuildSession` (design, breakdown and numbers: `incremental_builds.md`): consecutive builds
of an edited document take the layout of unchanged top-level blocks from the last build, byte for
byte what `BuildPdf` gives. A letter typed in 700 copies of `tester.md`: 920 M -> 278 M instructions
a build, cycles 2.7x fewer (perf, near the start, middle and end alike); a line deleted or a
paragraph inserted: 2.6x; 50 copies of the essay: 3.3x fewer instructions, 1.4 to 1.6x fewer cycles
(the parse, a third of what is left, and three memory-bound passes over the page content: replay,
the tape's copy, `BuildInto`'s move). Ordinary builds: within +0.06 % instructions on every fixture
with the session compiled in; the command lines, built without it, +80 bytes of code. Tried and
replaced on the way:

- The session's block loop called directly by the builders: +4.7 KB in the command lines, which
  never make a session; behind `SessionCalls`, which only `BuildSession` fetches, +0.6 KB on Linux,
  but +24 KB in rayomd.exe (MinGW's linker kept the unused functions); now compiled only into the
  engine library and the tests (`RAYOMD_BUILD_SESSION`).
- Heading and anchor marks moved to the new blocks by finding their text in the old blocks: a cache
  miss a heading on the old (cold) blocks, 3 % of an essay's session build; the tape now notes each
  mark's block and offset while the blocks are warm.
- All blocks after an edit compared up front: an edit that moves flowing text for the rest of the
  document (never in step again) cost 6.4 % more instructions than `BuildPdf`; compared only where
  the layout is in step, 4 %.

## Round 4: the multi-document modes (opt4/batch, 2026-10-19)

Measured against 5.2.4 (`27cf8f0`), g++ 13.3 Release, Docker on all 12 CPUs (Ryzen 5 PRO 4650GE,
6 cores in two CCX of 3), outputs on ext4, inputs in tmpfs; a busy host, so medians of 7 to 9
alternating runs. Corpora: the harness corpus (359 documents), 2,000 small notes in 40 folders,
200 large documents (60 to 330 KB) in 10 folders, and both (2,200).

Where a batch's time went before (perf, 2,000 notes): 16 ms on one thread before the first build
(three stats a file: its PDF's folder made for every file, its size for the worker limits), the
kernel 42 % of the cycles at any worker count (creating and writing the PDFs: `openat` 14 %,
`write` 17 %, the page cache's zeroing), and, from one to six workers, user cycles +13 % at equal
instructions (malloc and memmove, +31 to +129 % each: the two 4 MB L3s shared by three workers)
and kernel cycles +42 %. Per-document CLI work is about 8 K instructions (read, options, write),
1.5 to 5 % of a small note. The order of the jobs costs little: simulated from each document's
time, largest first would save at most 1.5 % at six workers on the corpus, nothing on the others.

- **Batch setup** (`RunJobs`, `batch_report.cpp`): each output folder made once a run of its files
  instead of once a file, and the inputs' sizes taken by the workers between them before they
  build, not at all with one worker. Time to the first build 16 -> 4.5 ms; 2,000 notes +23 %
  documents/s at 6 workers, +30 % at 12; mixed +8 %.
- **The automatic worker count from the affinity mask** (`RayoMd::Thread::UsableCpus`, shared
  with the PNG decoder): six workers no longer share one or two CPUs of a container. Two CPUs:
  -6 % time, max RSS 40 -> 21 MiB; one CPU 38 -> 17 MiB.
- **A book's files parsed on several threads** (`ParseBookFiles`, from 256 KiB): parsing was 19 %
  of a book's instructions. 2.5 MB book -11 %, 17 MB book -14 % wall time.

Not taken (measured):
- Files created as `O_TMPFILE` and linked into place (`linkat`), as twelve workers creating PDFs
  in one folder spin on its lock (`osq_lock` and `rwsem_spin_on_owner` 37 % of the cycles of a
  flat folder of 2,000 notes at 12 workers, 12 % at 6): a C prototype writing 2,000 files of 60 KB
  was 68 -> 50 ms at 12 threads but 77 -> 82 ms at 6, the automatic count's maximum.
- glibc tunables in batches (`trim_threshold`, `mmap_threshold`, `tcache_count=1024`): tcache
  -3 % instructions, cycles within the host's noise (±7 %); not settable by `mallopt` anyway.
- Largest documents first: see above; it would also reorder a one-worker report.

Open: the per-document font subset (`SetTextFontObjects`, 20 % of a batch of small Unicode notes:
`SubsetGlyphList::Get`, zero-filled strings) and malloc's share in batches (11 % of cycles on the
mixed corpus, against about 2 % in a warm `--bench` of one document), both in `tiny_pdf.cpp`.

## Round 3 against 5.2.3: parsing and layout (opt3/parse, 2026-10-19)

Measured against 5.2.3 (`f28d74b`), g++ 13.3 Release, Docker; instructions by `ab.sh
--instructions`, cycles by `perf stat -e cycles:u` in alternating runs on CPU 3 (a busy host: where
release builds disagree with callgrind, builds with `-falign-functions=64 -falign-loops=32` decide).
Every step keeps the 2,875 PDFs of the byte check, the 5,936 and 6,044 feature-on exports, and
4,480 exports of 140 generated documents (code blocks in 29 fence languages with wide, narrow,
control, tab, CR and non-ASCII units; tables with and without formulas and Unicode cells).

- **Highlighted code lines bounded by the widest ASCII advance** (`Renderer::codeWidest`): an
  ASCII block's line of n units is at most n times the widest of the 128 ASCII widths, so a line
  under the width by that bound is drawn whole without summing its units. code-heavy -3.6 %
  instructions, cycles -1.5 %. A first try that decided every piece in integer units in one pass
  (`WrapUnits`, no pre-pass) cost code-heavy +1.7 % instructions: the pre-pass loop was cheaper.
- **WinAnsi transcoding 32 bytes a step** (`AsciiRunLength`, SSE2): the essay, a Latin document,
  is transcoded whole on every build. essay -1.4 % instructions, -1.1 % cycles.
- **The inline parser's stops in AVX2** (`FindStopsAvx2`, inline_markdown.cpp): the twelve bytes
  that may start syntax or an autolink looked up by nibble in two `vpshufb` tables (each high nibble
  of a stop owns a bit; a static_assert checks the tables against `kByteClasses`), where SSE2 took
  a compare and an OR per byte. essay -3.9 %, native_math -1.3 %, README -0.7 % instructions;
  cycles essay -2.1 % (aligned -2.6 %), README and tester-noimg even in the aligned builds.
- **Link destinations, image labels, HTML attributes decoded in runs** (`AppendDestination`,
  `AppendDecoded`, `DecodeAscii`): appends up to each '&' or backslash instead of a `push_back` a
  byte. README -2.4 %, table-heavy -0.8 % instructions; README cycles -1.4 % aligned.
- **UTF-8 to wide text in one SSE2 pass, out of line** (`WriteUtf8Wide`): ASCII tested and widened
  16 bytes a step. table-heavy -0.8 %, README -0.7 % instructions, table-heavy cycles -1.7 %;
  1.7 KB less code.

Against 5.2.3: the binary 1,333,944 -> 1,329,848 bytes.

## Round 3, continued: copies, searches and allocations (opt3/next, 2026-10-19)

Measured against integ3 (5.2.3 with the round-three parse and emit steps), as above. Every step
keeps the 2,875 PDFs of the byte check and the 5,936 and 6,044 feature-on exports identical.

- **Line classes written in their slot** (`ClassifyLine(line, info)`): the `LineInfo` was returned
  through a stack temporary and copied by `push_back`; the slot is now emplaced and filled.
  -0.02 to -0.13 % instructions, cycles -0.0 to -0.7 %.
- **A paragraph's run tests in one AVX2 pass** (`ParagraphRunsTest`, inline_markdown.cpp): '\n',
  '$', "\(", "[^" and 0xE2 were five `memchr` passes; the bits of six bytes are now ORed 32 bytes a
  step from two `vpshufb` nibble tables (a byte loop under 32 bytes), a pair searched for only when
  both of its bytes are there, and the parser told a paragraph has no 0xE2 (`maySymbols`). essay
  -1.3 %, native_math -1.1 %, README -0.4 % instructions; essay cycles -1.4 to -2.0 %.
- **Colours copied as two 8-byte moves** (`TailWriter::Short`): a colour's operands (8 to 16
  bytes) went through `memcpy` via the PLT, 1.5 to 5.8 K calls a build. code-heavy -0.9 %, essay
  -0.7 %, table-heavy -0.5 % instructions; cycles -0.1 to -1.3 %.
- **`StripInlineMarkdown` into runs the thread keeps** (`ScratchRuns`): every table cell with
  formulas, list item and quote allocated a text buffer and a growing runs vector. table-heavy
  -2.1 % instructions, -2.3 to -2.9 % cycles.
- **A fence's text in one copy** (`FenceText`): the lines of a fenced block are views of the
  parsed text; where they lie there as they are (no '\r' taken off), the block's text is that span,
  else the lines are joined as before. code-heavy -2.6 % instructions, -3.5 % cycles, -5.4 % time.

Against integ3, callgrind instructions: code-heavy -3.7 %, table-heavy -2.5 %, native_math
-2.4 %, essay -2.1 %, README -1.3 %, notes -1.1 %, tester-noimg -0.7 %, polish -0.5 %; perf
cycles (15 alternating runs): code-heavy -6.3 %, native_math -5.0 %, essay -3.7 %, table-heavy
-3.1 %, polish -2.7 %, README -1.9 %, tester-noimg -1.0 %, notes -0.8 %. Text +2.8 KB.

## Round 2 against 5.2.2: layout and parsing (2026-10-19)

Measured against 5.2.2 (`e4bdc54`), g++ 13.3 Release, Docker; instructions by `ab.sh
--instructions` (callgrind, one warm build) and perf, time by `ab.sh` (11 rounds, CPU 3, a host
shared with other jobs). Every step keeps the 2,875 PDFs of the byte check and the 11,980
feature-on exports (`--black-text`, `--hide-tags`, `--footnotes=page`, PDF/UA, embeds and
linked notes) identical.

- **Words measured in vectors** (`word_bounds.cpp`, `MeasureWords`): the standard renderer's
  wrapping no longer finds a word's end by a byte loop that mispredicts at every word. One pass
  marks the white space of 64 bytes, takes the edges of those bits and writes them as positions a
  mask byte at a time from a table (eight instructions a byte, no branch on the text); another
  sums the AFM advances into prefix sums, so a word's width is one subtraction, the same integer the
  byte loop summed (first gathered eight at a time in AVX2; see the gate exception below). `BreakAsciiWords` (one copy for every `WrapAsciiWords`,
  which then only hands its lines out) and `WrapAsciiInline` read the words from there;
  `WrapAsciiInline` also joins the words that follow in its segment one space apart to its run and
  the pending text without a call each. Texts under 16 bytes keep the byte loop: a table cell
  costs more to measure apart than to read. Instructions: essay -19.1 %, native_math -4.4 %,
  notes -0.0 %, others +0.07 to +0.15 % (README +0.15 %, `tiny_pdf.cpp`'s inlining of a
  `push_back`); time: essay -13.9 %, native_math -4.9 %. Text +6.0 KB.
- **The advance sums a byte at a time again: a deliberate exception to the instruction gate.**
  `MeasureWords` gathered the advances with AVX2's `vpgatherdd`, microcoded on Zen 2 (and slow on
  many other cores): perf showed about 15 % of the essay's cycles stalled on it. The scalar prefix
  sum (two loads, an add and a store a byte) against the gather, perf `cycles:u` in 11 to 15
  alternating runs: essay -6.6 to -8.5 % cycles at +7.2 % instructions, notes -6.5 % cycles at
  +0.4 %, table-heavy -1.7 % at 0.0 %, native_math -0.8 to +0.2 % (noise) at +2.0 %. A third
  variant, the advances of ASCII bytes looked up in registers (eight `vpshufb` a byte plane on
  XOR-chained nibble tables, no gather): essay +5.9 % instructions and about the scalar loop's
  cycles, for 256 bytes of tables a font and more code; not taken. The integrator accepted the
  instruction increase: cycles and time are what users get. The Unicode renderer's gather of
  widths from the font's 64K-entry cache stays: without it (its scalar path) README +4.9 % cycles,
  table-heavy +2.8 %.
- **Line feeds by bit scans** (`SplitLineViews`): 64 bytes a step and a bit scan a line feed,
  where a loop stepped over the mask's bits one at a time: -0.2 to -1.2 % instructions everywhere.
- **Lines classified by their first byte** (`ClassifyLine`): each block marker starts with bytes
  of its own, so a switch on the line's first byte runs only that marker's checks, where every
  line that might start a block took the whole chain (fence, math, page break, HTML, image, rule,
  heading, item, number, quote): notes -3.6 %, README, tester-noimg, native_math -1.1 to -1.2 %,
  others -0.4 to -0.7 %, table-heavy +0.02 % instructions.
- **The Unicode renderer's wrapping in integer units** (`WrapUnits`, `MeasureWideWords`): its
  line breaks came from double sums, a character's units times the scale added in text order, a
  chain of dependent additions. The sums are now integer AFM units, and every comparison with a
  width is decided where the units are farther from it than the double sums' rounding can reach
  (at most 3n + 4 roundings of 2^-53, all terms positive; `WrapUnits::Above`), which is the double
  path's decision; a closer one (equal widths, or nearly) lays the paragraph out again in doubles,
  the old code kept as `PlaceStyledWords<true>` and `BreakWideWordsIn<true>`, as does a word wider
  than a line in styled text and a theme's faces. The units of a paragraph come from
  `MeasureWideWords` (word_bounds.cpp): eight code units a step, their white space as bits and
  their widths gathered from the font's width cache (one entry more, 65,537, for the gather), a
  step with a surrogate or a width not cached yet a unit at a time through the font; the word
  bounds as `MeasureWords` writes them. `PlaceStyledWords<false>` joins the words that follow in
  a run one space apart, as `WrapAsciiInline` does. Instructions: README -4.3 %, polish -3.2 %,
  table-heavy -2.3 %, tester-noimg -1.1 %, code-heavy -0.5 %; perf cycles README -2.3 %,
  table-heavy -2.4 %. Text +12 KB. Checked also with the rounding margin raised to 5 % (most
  paragraphs laid out twice, README +5 % instructions) and on 3,800 generated Unicode documents
  (scripts, surrogate pairs, combining marks, spaces of every kind, inline styles, narrow tables,
  page sizes; DejaVu Sans, Serif and Sans Mono): identical PDFs.
  Then every comparison of a text is with one limit, the line's width, so `WrapUnits` works out
  once which units are certainly below it and which certainly above (a division each, two units
  farther out than its rounding reaches) and compares the units with those; only the units in
  between take the comparison in doubles. Instructions table-heavy -1.6 %, README -0.9 %, polish
  -0.5 %, tester-noimg and code-heavy -0.2 %; perf cycles table-heavy -1.3 %, README -0.3 %.
  A third of the generated documents had carried options the CLI no longer has (`--style`,
  `--margin`), so both binaries failed on them and they compared nothing; with those replaced by
  themes (colours and headers; DejaVu Serif faces), `--number-headings`, `--toc`, `--black-text`
  and `--page-size=a5`, all 5,800 (d1 to d8) and 3,200 of them in DejaVu Serif and Sans Mono give
  the bytes 5.2.2 gives, every one a PDF.
- **A table start ruled out by the next line** (`IsTableStart`): every paragraph line was searched
  for '|' before the line after it was looked at; a separator line starts with '|', '-' or ':'
  after its indent, so most next lines rule the table out by one byte. Instructions essay -0.6 %,
  others -0.2 to +0.2 %; time essay -2.4 %, notes and native_math -2.0 %.
- **Colour runs of highlighted code sixteen characters a step** (`SplitColorRuns`,
  word_bounds.cpp): `SplitCodeRuns` looked at each character, a branch on its colour that
  mispredicts at every token. AVX2 now looks up sixteen classes' colours with one `pshufb`, carries
  the colour over spaces by a doubling scan (lanes 1, 2, 4, 8 back, then the colour from the step
  before), and writes a run for each bit where a character's colour differs from the one before;
  the vector of runs is sized once and the painters take a count. Instructions code-heavy -1.3 %,
  others 0.0 to -0.2 %; perf cycles code-heavy -4.1 to -4.8 %, README -1.6 to -1.9 % (3 runs);
  ab time code-heavy -4.4 %, README -1.5 %. 400 generated documents of code blocks (27 fence
  languages, deep indents, blank-filled lines, tabs, non-ASCII, `--black-text`, `--pdfua`,
  `--no-highlight`) identical. Core check 134 compares it with the loop. Text +4 KB.
  Then the last step of a line overlaps the one before instead of ending a character at a time,
  and the colours of the 16 classes are one table (`kCodeColorOfClass`, 16 entries), not copied
  each call: code-heavy -1.5 % instructions, perf cycles -2.4 to -3.1 %, ab time -3.5 %.
- **A code block's line feeds found in its bytes** (`RenderHighlightedCode`): `wmemchr` over the
  wide text read four bytes a unit; the lexer's bytes (the block, or a byte a unit for non-ASCII
  text) have the line feeds at the same indices. code-heavy -0.8 % instructions, perf cycles -0.6
  to -0.8 %, ab time -1.1 %.
- **Tables with formulas** (`RenderMathTable`): every cell's math text bytes were looked for with
  `std::string::find`, libstdc++'s out-of-line copy that then calls `memchr` (now `memchr`
  itself: table-heavy -0.9 % instructions); every line of every cell was measured for its
  placement, which only a centred or right-aligned column uses (now only there, as `RenderTable`
  does: table-heavy -2.6 % instructions, perf cycles -1.3 %). The Unicode renderer's
  `WrapMathCell`, which runs for every cell of such a table, is no longer cold (optimized for
  size): table-heavy -1.9 % instructions, cycles -2.4 %, ab time -2.2 %, its code +0.7 KB.
  `RenderMathTable` itself, likewise: table-heavy -1.4 % instructions, cycles -0.4 %, ab time
  -0.5 %, others +0.01 to +0.08 % (layout), text +4 KB.
- **The lexer's words end by a bit scan** (`Text::WordEnd`, highlight.cpp): `CodeLexer::Run`'s and
  `Word`'s loops over word bytes ended at a branch that mispredicts at every word; SSE2 now tests
  sixteen bytes (letters, digits, '_', bytes from 0x80) and takes the first other one, while the
  load ends inside the text. code-heavy -0.3 % instructions, perf cycles -3.0 to -3.1 %, ab time
  -3.2 %; README +0.05 % instructions, cycles -0.2 %. The same in the lexer's rarer word loops
  (variables, heredocs, attributes, line starts) cost code-heavy +0.12 % instructions; not taken.

## After 4.6.1: formula fonts, tables, fallback fonts, images, code, static start

Measured together on 2026-10-14 against 4.6.1, both built with g++ 13.3 (Release), CPU 3,
Docker. The 2,875 PDFs of the byte check are identical for the dynamic and the static build, and
so are those of a CJK matrix (24 documents under five option sets with Noto Sans CJK and with
WenQuanYi Micro Hei as the fallback font, exported singly, as a batch and as a book).

Warm `--bench` (`tools/benchmark.py ab`, 11 rounds), instructions and time against 4.6.1:

| Fixture | Instructions | Time |
| --- | ---: | ---: |
| `tester.md` without images | -15.0 % | -10.8 % |
| Tables, most with formulas or notes (table-heavy) | -34.2 % | -28.2 % |
| 500 plain table rows | -3.5 % | -1.4 % |
| Highlighted code (code-heavy) | -12.2 % | -8.4 % |
| The same in the Unicode renderer | -12.1 % | -6.8 % |
| README, essay, notes, polish, native math | -0.7 to +0.3 % | -0.1 to +3.2 % |

The time of the last row is mostly code placement: against the same code with the old
`src/hot.ld`, warm builds take 0.5 % longer (geometric mean; notes +1.6 %, README +1.4 %) while
fresh exports gain up to 3 %. `cjkmany.md` (CJK text the system font lacks), warm with Noto Sans
CJK: 0.48 → 0.35 ms (-28 %).

Fresh `--export` (`perfstat.sh`, 100 runs), task-clock and page faults:

| Document | Dynamic 4.6.1 | Dynamic now | Static 4.6.1 | Static now |
| --- | ---: | ---: | ---: | ---: |
| Short ASCII note | 0.52 ms, 89 | 0.53 ms, 91 | 0.35 ms, 57 | **0.32 ms**, 56 |
| Short Polish note | 0.61 ms, 116 | **0.57 ms**, 112 | 0.44 ms, 84 | **0.38 ms**, 76 |
| Essay, 10,000 words | 1.04 ms, 175 | **0.99 ms**, 173 | 0.82 ms, 143 | **0.77 ms**, 137 |
| `tester.md`, no images | 1.03 ms, 157 | **0.99 ms**, 154 | 0.83 ms, 124 | **0.78 ms**, 119 |
| One 1024x1024 PNG, no cache | 10.35 ms, 722 | **10.02 ms**, 704 | 9.93 ms, 687 | **9.78 ms**, 667 |
| The same PNG from the image cache | 1.55 ms, 445 | **1.22 ms**, 305 | 1.37 ms, 411 | **0.98 ms**, 268 |
| `cjkmany.md`, Noto Sans CJK | 17.36 ms | **14.23 ms** | 16.23 ms | **13.87 ms** |

What changed:

- **Formula fonts** (the 4.5/4.6 regression of `tester.md`): `BuildMathFaceFont` appends with
  `to_chars` into reserved strings, and each embedded face's objects, which depend only on the
  face, its codes and `--compress`, are kept between exports (`CachedMathFace`, 32 entries) and
  added as stream views.
- **Tables**: plain cells are wrapped into one buffer per column (`AsciiLines`, kept between
  exports like `tableCells`), the stripped text a view (`StripInlineMarkdownView`); a table with
  formulas keeps its cells per column (`MathTableCell`) instead of a vector of lines of spans per
  row, a plain line measured and painted with the same arithmetic.
- **Fallback fonts**: CFF glyphs are flattened into one raw buffer (fresh `cjkmany.md` -24 %
  instructions); and a layout in the system font that comes to a character of the BMP the font
  lacks probes for a fallback font from the source (`ProbeFallback`, `GuessFallbackFont`): when
  one is picked, the layout stops and the document is laid out in it. That build checks its guess
  (`NeedsRebuild`): only when the system font's choice for the characters painted is that font and
  could not differ for the characters the system font's layout paints (`kLayoutChars`,
  `FallbackChoice::stable`), no formula was laid out and no SVG converted, does it stand;
  otherwise the document is built as before. Not with a theme's bands or cover, PDF/A or PDF/UA
  page numbers, or URL images.
- **PNG from the cache**: IDAT is joined only for the stream that uses it, and a cache entry is
  read straight into the colour and alpha streams.
- **Highlighted code**: `CodeColor` returns a `string_view`; the Unicode renderer widens a block
  into a kept buffer (an ASCII block in one loop, lexed as it is), and draws a line whose integer
  width fits whole, without the floating-point wrap loop (exact: each of that loop's sums is at
  most the exact one times 1 + 1e-9 for lines under a million characters). Both changes to the
  Unicode renderer also made the standard renderer's code-heavy build 10 % cheaper through GCC's
  inlining of `tiny_pdf.cpp`.
- **`--fast-images`** (`PdfOptions::fastImages`): the image encoder's fast mode, one candidate a
  position and incompressible data skipped after half as many literals. On one CPU without the
  cache, the mascot 10.33 → 9.31 ms, a 3570x1444 RGBA screenshot 34.1 → 30.4 ms; the image
  streams of seven RGBA screenshots 0.6 to 2.6 % larger, the pixels the same. Its streams are
  cached under keys and `.fast.rimg` files of their own.
- **Static start**: GCC 13's libgcc sorts every FDE at startup when crtbeginT.o registers
  `.eh_frame`. `RAYOMD_STATIC` builds with GCC 13 or newer link with `--eh-frame-hdr` and wrap the
  registration into no-ops (`src/cli/static_frames.cpp`): 0.42 M fewer user instructions a
  process, 40-50 µs. The release's static asset, built by GCC 11, registers lazily. `rayomd-bin`
  on Arch now installs the static asset.
- **Static edition position-independent** (2026-10-17): `RAYOMD_STATIC` links `-static-pie`
  instead of `-static`, so the static asset gets the address randomisation the dynamic build has
  (its plain `-static` was an ET_EXEC at 0x400000). Fresh exports, 64 runs each against the same
  code linked `-static`: 4 to 6 more page faults (glibc relocates 2,164 pointers at start), +0.02
  to +0.04 ms on a 205-byte document and within noise on the 15 and 33 KB ones; 57 KB larger. It
  stays 0.25 to 0.35 ms (13 %) faster to start than the dynamic build. Its crtbeginS.o registers
  no frames, so the wrap above does not run there. Checked with GCC 11 (the release's) and 13.

## Phases 1 and 2 against 4.3.1

All of the work below, measured together on 2026-10-13: the 4.3.1 code and the final code
built side by side with g++ 13.3 (Release, as CI), CPU 3, every binary re-read into the page
cache first. The 2,875 PDFs of the byte check (359 documents under eight option sets, a book
and two batches) are identical, for the dynamic and the static build.

Fresh `--export`, `perf stat` of 300 runs, output on tmpfs:

| Document | Dynamic 4.3.1 | Dynamic now | Static 4.3.1 | Static now | Faults, dynamic |
| --- | ---: | ---: | ---: | ---: | ---: |
| Short ASCII note | 0.60 ms | **0.49 ms** (-18 %) | 0.33 ms | **0.30 ms** (-9 %) | 98 → 83 |
| Short Polish note | 0.77 ms | **0.56 ms** (-27 %) | 0.52 ms | **0.38 ms** (-27 %) | 154 → 113 |
| Essay, 10,000 words | 1.24 ms | **0.98 ms** (-21 %) | 0.95 ms | **0.78 ms** (-18 %) | 187 → 172 |
| `tester.md`, no images | 1.17 ms | **0.92 ms** (-21 %) | 0.88 ms | **0.71 ms** (-19 %) | 189 → 146 |
| README (Unicode, 28 KB) | 1.71 ms | **1.32 ms** (-23 %) | 1.41 ms | **1.09 ms** (-23 %) | 258 → 216 |
| One 1024x1024 PNG | 10.53 ms | 10.27 ms (-2 %) | 10.19 ms | 9.86 ms (-3 %) | 729 → 715 |

Overwriting an existing PDF on ext4 (interleaved `perf stat`, 300 runs), CPU and wall time:
the short ASCII note 700 → 497 µs and 1,095 → 852 µs, the Polish note 863 → 567 µs and
1,285 → 942 µs, the README 1,763 → 1,296 µs and 2,240 → 1,729 µs.

Warm builds (`tools/benchmark.py ab`, 11 rounds, A/A within 0.8 %):

| Fixture | Time | Instructions |
| --- | ---: | ---: |
| README (Unicode) | -19.6 % | -23.2 % |
| Polish note | -22.5 % | -20.1 % |
| Essay | -17.5 % | -15.5 % |
| Short ASCII note | -11.3 % | -11.2 % |
| `native_math.md` | -10.1 % | -8.7 % |
| `tester.md`, no images | -9.7 % | -9.8 % |
| Code-heavy (31 languages) | -8.1 % | -15.6 % |
| Table-heavy | -4.1 % | -8.9 % |
| Geometric mean | **-13.1 %** | **-14.3 %** |

The dynamic binary grew from 1,293,160 to 1,321,904 bytes (exact rounding, the SSE2 scans,
the kept buffers) and no longer needs `libm.so`; the static one from 2,174,600 to 2,199,216.

## Fresh exports, Phase 1

Measured on 2026-10-13 (g++ 13.3, glibc 2.39, CPU 3, `perf stat` of 200 `--export` runs of each
binary after its file was re-read into the page cache; output on tmpfs unless said). Four
changes, each keeping every PDF byte:

- **The PDF is written in place** (`RayoMd::File::WriteAll`, POSIX): `open` without `O_TRUNC`,
  one write loop, `ftruncate` only for a regular file that was longer. Truncating an existing
  ext4 file to zero freed its blocks and made `close` start writeback (`auto_da_alloc`); without
  it an export onto an existing PDF is 0.12 to 0.19 ms faster. Tradeoff: no such flush, so a
  crash can leave old and new bytes mixed, as any in-place overwrite can.
- **TrueType one-shot work**: `post` copies its 32-byte header only, `hmtx` and `loca` are read
  in place, `TtfFont`'s scalars lie before its 128 KB arrays, and a subset not cached yet is
  written by `BuildInto` straight into the file (`PdfObjects::SetStreamWriter`): polish -28
  faults, -60 µs.
- **No `libm.so`** in the dynamic build (`exact_math.h`; SVG loads glibc's trigonometry with
  `dlopen` on first use): -10 faults, -0.07 ms for every export; a document with SVG transforms
  or arcs pays 0.04 ms for the `dlopen`.
- **Function ordering** (`src/hot.ld`, `scripts/hot_sections.py`): 3 to 4 fewer faults, 7 to
  19 µs.

| document | 4.3.1 dynamic | now dynamic | 4.3.1 static | now static |
| --- | ---: | ---: | ---: | ---: |
| notes.md | 0.60 ms, 98 faults | 0.49 ms, 85 | 0.33 ms, 52 | 0.31 ms, 52 |
| polish.md | 0.76 ms, 154 | 0.57 ms, 109 | 0.51 ms, 110 | 0.39 ms, 76 |
| essay.md | 1.24 ms, 187 | 1.06 ms, 171 | 0.95 ms, 140 | 0.85 ms, 137 |
| tester-noimg.md | 1.18 ms, 189 | 0.95 ms, 143 | 0.88 ms, 143 | 0.74 ms, 111 |
| README.md | 1.69 ms, 257 | 1.43 ms, 213 | 1.40 ms, 216 | 1.20 ms, 185 |
| image.md | 10.47 ms, 729 | 10.36 ms, 716 | 10.14 ms, 682 | 9.98 ms, 680 |
| notes.md, existing ext4 output | 0.69 ms | 0.50 ms | 0.45 ms | 0.34 ms |
| README.md, existing ext4 output | 1.75 ms | 1.42 ms | 1.49 ms | 1.24 ms |

Warm builds (`ab --instructions`) stay within their spread: instructions -0.5 % (the libm
change; `WriteFixed2` converts numbers from 2^52 directly instead of calling `llround`).
Not done: the lazy cmap (see *Tried and rejected*: `HasGlyph` runs per painted character and
would need a test and atomics for shared fonts), and `-no-pie` (see *Tried and rejected*).
Open decisions measured in the Phase 1 breakdown: the static binary as the default asset, and
skipping libgcc's frame registration in GCC 13 static builds (30 µs).

Later trims of the one-shot CLI (dynamic, `perf stat` in 40 to 60 interleaved rounds of 50
exports onto an existing tmpfs or ext4 PDF, against an identical copy as control):

- **The input is read with `read()`** into the string instead of mapped, copied and unmapped:
  one fault, two syscalls and 15 K kernel instructions less; notes, polish and README 4 to 6 µs
  less CPU (control ±2), 3 to 9 µs less wall time.
- **`--export` and `--stdin` end with `_Exit`** after flushing stdout (`ExitOneShot`), so the
  1 MB output buffer, the font mapping, the document and every static are left to the kernel;
  batch, serve and the library free theirs as before. notes, polish and README 7 to 45 µs less
  CPU and 8 to 19 µs less wall time (control within ±5), about one fault and 15 to 130 K kernel
  instructions less.

## Warm text, Phase 2

Measured on 2026-10-13 (g++ 13.3, CPU 3; `ab --instructions` over the warm fixtures, 11
rounds, and alignment-pinned builds of both sides; whole-PDF identity over the harness corpus
and a differential fuzzer of 5,000 to 6,000 random inline paragraphs per change, three option
sets each plus batches). Four changes to the standard-font paragraph path, each keeping every
PDF byte:

- **Run text copied a line at a time** (`AppendAsciiRunText`): a word that follows the pending
  bytes in the parsed text joins them, so a line is one `memcpy` instead of one per word.
- **`TailWriter` without zero-fill** (see *Buffers and the content stream*).
- **One escape test per paragraph** (`HasLiteralSpecial`): runs of a paragraph without ( ) \ or
  control bytes skip `WriteEscapedLiteral`'s per-byte class test (essay: 4.0 M of 73 M
  instructions over 21 builds → 0.16 M).
- **The run buffer only grows**: no zero-fill of twice each paragraph.

| fixture | time | time, aligned | instructions |
| --- | ---: | ---: | ---: |
| essay.md | -9.6 % | -7.8 % | -6.7 % |
| native_math.md | -1.7 % | -1.2 % | -2.1 % |
| notes.md | -2.9 % | -0.4 % | -1.9 % |
| README.md (Unicode) | -0.6 % | -0.5 % | -1.4 % |
| table-heavy.md | +0.3 % | -0.7 % | -1.4 % |
| code-heavy.md | +0.6 % | -0.1 % | -1.1 % |
| polish.md, tester-noimg.md | +0.7 %, +0.1 % | -1.8 %, -0.1 % | -0.5 %, -0.6 % |
| geometric mean | -1.7 % | -1.6 % | -2.0 % |

A/A spread up to 1.5 % unaligned, 1.2 % aligned. Fresh exports (perfstat, 300 runs): essay
1.06 → 1.03 ms, 3.717 → 3.480 M instructions; notes 0.49 ms, 0.439 → 0.435 M. Measured and
not kept: SIMD word ends and branch-free word sums, an operand cache (*Tried and rejected*);
the word loop's mispredictions remain (*Measured opportunities*).

Then four changes to the Unicode renderer's text path (measured the same way, plus a 100 KB
generated Unicode document and a differential fuzzer of 6,000 Unicode documents per change:
Polish, Greek, Cyrillic, CJK, emoji, combining marks, characters DejaVu Sans lacks, NBSP and
other spaces, surrogate-range code points, invalid UTF-8, CIDs whose bytes need escaping; each
exported plain, `--pdfa`, `--pdfua`, with a theme and a random page width, plus batches):

- **Plain CIDs copied as they are** (`UsedCidSet::IsPlain`): a code unit the font has a glyph
  for, already recorded, no high surrogate and no byte to escape is one bit test and a store in
  `WriteCidText`; everything else goes to `WriteNewCid` (README: 29 → 10 instructions a
  character). 8 KB more per renderer (2 to 3 more page faults on a fresh export).
- **Unicode run text copied a line at a time** (`PendingWide`, `QueueWide`), as the ASCII path.
- **A word measured while its end is found** (`ScanWideWord`): one pass, the same sum in the
  same order as `TextWidth`, no call per word.
- **A paragraph decoded in one pass** (`WriteUtf8Wide`): the wide buffer is sized once and keeps
  its size; `basic_string::append(first, last)` had made a temporary string, a malloc and a free,
  for most spans.

| fixture (against Phase 2a) | time | time, aligned | instructions |
| --- | ---: | ---: | ---: |
| README.md (Unicode) | -13.2 % | -11.5 % | -17.6 % |
| polish.md | -7.6 % | -7.0 % | -7.9 % |
| tester-noimg.md | -4.5 % | -3.8 % | -5.5 % |
| 100 KB generated Unicode | -4.5 % | -3.6 % | -7.0 % |
| code-heavy.md, table-heavy.md | -7.9 %, -5.8 % | -6.1 %, -2.3 % | -13.3 %, -6.6 % |
| essay, native_math, notes (ASCII) | +0.1, -0.6, -0.9 % | +1.7, +1.5, +1.3 % | 0.0, -0.1, 0.0 % |
| geometric mean | -5.1 % | -3.4 % | -6.6 % |

A/A spread up to 1.5 %; the ASCII fixtures keep their instructions, so their aligned change is
placement. Fresh exports (perfstat, 300 runs): README 1.44 → 1.37 ms, 5.48 → 4.59 M
instructions; polish 0.58 ms both, 0.688 → 0.671 M, 110 → 113 faults; notes and essay unchanged.

Then the allocations every export made (callgrind call counts of `operator new` by call chain;
polish.md made 101 a warm build, notes.md 174), in two changes:

- **Buffers kept by each thread from one export to the next** (`KeptBuffer`, `KeptLocal`): the
  renderers' page, link and heading tables, paragraph and table-cell runs, the object table,
  `BuildInto`'s offsets, the outline's buffers and storage, the WinAnsi transcoding and the line
  tables of nested parser levels (`LevelLines`) are swapped in when an export starts and back
  when it ends; one grown past 1 MiB goes back to the allocator, which bounds a batch worker's
  memory. The Unicode renderer's CID set is kept and cleared by the words of the CIDs it
  recorded (`KeptCidSet`), not zeroed (16 KB) per export. The document's own parser level is
  not kept: a one-shot export would hold its lines to the end and later allocations take new
  pages (README +12 faults). Local image paths are parsed at the first image only.
- **Small objects assembled without strlen** (`AppendLit`): `out += "..."` reached
  `basic_string::append(const char*)` out of line, a strlen per piece; the info dictionary is
  reserved once and the font cache key written without `push_back`.

Allocations a warm build: polish 101 → about 50, notes 174 → about 115.

| fixture | against Phase 2b, time | instructions | against Phase 1, time | instructions |
| --- | ---: | ---: | ---: | ---: |
| polish.md | -16.1 % | -11.4 % | -23.6 % | -18.8 % |
| notes.md | -9.8 % | -8.3 % | -11.4 % | -10.0 % |
| README.md | -6.4 % | -3.7 % | -19.3 % | -21.7 % |
| native_math.md | -5.5 % | -3.4 % | -7.5 % | -5.6 % |
| tester-noimg.md | -4.1 % | -3.3 % | -8.2 % | -9.1 % |
| essay.md | -3.8 % | -2.0 % | -12.6 % | -8.5 % |
| code-heavy.md | -0.8 % | -0.9 % | -8.4 % | -15.0 % |
| table-heavy.md | +0.1 % | -0.5 % | -5.8 % | -8.4 % |
| geometric mean | -5.9 % | -4.2 % | -12.3 % | -12.3 % |

A/A within 1.1 %; alignment-pinned builds of the first change -5.1 % (unpinned -5.2 %). Fresh
exports (perfstat, 300 runs) stay within 10 µs and 3 faults. `--batch` on one CPU: the generated
corpus (305 documents) -2.1 %, peak RSS 17.4 → 18.2 MiB with one worker and 36.3 → 39.1 MiB with
the automatic count; 200 copies of polish.md -4.4 %, 12.8 MiB both.

Then the byte-class scans (*Byte classes scanned a byte at a time*), measured the same way, in
three changes:

- **The parser's ordinary-byte runs found 16 bytes at a time** (`FindByteClass`): SSE2 compares
  against the twelve bytes that stop a run (inline syntax, ':' and '@'), the last step over the
  text's last 16 bytes again; text under 16 bytes keeps the byte loop. The loop in
  `ParseInlineRuns` took 9.2 % of the essay's instructions (about 5 a byte), now 0.65 %.
- **A plain paragraph wrapped without a second syntax test**: `NeedsInlineParse` has read every
  byte of a paragraph without inline syntax, so the standard `RenderParagraph` calls
  `WrapAsciiWords` directly unless the paragraph holds 0xE2 (`ForEachWrappedAsciiLine`'s
  `ContainsByteClass` read it again: 1.4 % of the essay).
- **No second math search**: `WrapAsciiRuns` and `WrapStyledRuns` have looked for '$' and "\("
  already and pass `recognizeMath` false, which spares `ParseInlineRuns` the same two searches;
  `WrapStyledInline` takes 0xE2 from `NeedsInlineParse`'s classes instead of a `find`.

| fixture (against Phase 2c) | time | time, aligned | instructions |
| --- | ---: | ---: | ---: |
| essay.md | -5.2 % | -5.1 % | -7.2 % |
| native_math.md | 0.0 % | -1.5 % | -2.6 % |
| README.md | -0.8 % | -0.7 % | -1.4 % |
| polish.md | -0.4 % | -0.9 % | -1.2 % |
| notes.md | -0.2 % | -0.3 % | -0.9 % |
| tester-noimg.md | 0.0 % | -0.9 % | -0.2 % |
| code-heavy.md | -0.3 % | -0.2 % | -0.2 % |
| table-heavy.md | +1.3 % | -1.1 % | 0.0 % |
| geometric mean | -0.7 % | -1.3 % | -1.7 % |

A/A up to 1.6 % unaligned (table-heavy), 0.6 % aligned. Fresh exports (perfstat, 200 runs):
essay 1.02 → 0.99 ms, 3.455 → 3.223 M instructions; the others within 10 µs and their faults.

## Maintained workflows

```sh
python tools/benchmark.py run -- --binary build/windows/rayomd.exe --platform windows --suite watch --label local
python3 tools/benchmark.py run -- --binary build/linux/rayomd --platform linux-native-ext4 --suite watch --label local
python3 tools/benchmark.py ab -- --baseline build/before/rayomd --candidate build/linux/rayomd --cpu 3 --instructions
python3 tools/benchmark.py fresh -- --baseline build/before/rayomd --candidate build/linux/rayomd --corpus CORPUS --root benchmark-output/fresh
python tools/benchmark.py reversible -- --binary build/windows/rayomd.exe --platform windows --suite full --samples 5
python tools/benchmark.py competitors -- --rayomd build/windows/rayomd.exe --node-modules path/to/node_modules --root benchmark-output/competitors
python3 tools/benchmark.py competitors-epub -- --rayomd build/linux/rayomd --root benchmark-output/competitors-epub
python3 tools/benchmark.py competitors-docx -- --rayomd build/linux/rayomd --root benchmark-output/competitors-docx
python3 tools/benchmark.py competitors-slides -- --rayomd build/linux/rayomd --runs 20 --root benchmark-output/competitors-slides
```

The standard `run` workflow covers cold export, warm `--bench`, folder batch,
stdin batch, warm serve, ASCII, Unicode, tables, explicit rules/page breaks,
comments, and optional local images. Use it to protect the default fast path.
It also exports a document with one diagram of each native Mermaid type in fresh
processes (`diagrams_cold_ms_median`; warm `--bench` would replay the diagrams
from the process's cache), and `diagrams_drawn` counts the diagrams the binary
drew, as earlier versions show the newer types as code.

The `ab` workflow measures what one engine change costs. It runs `--bench` for
the baseline, an identical copy of the baseline, and the candidate in rotated
order on the same fixtures (by default the watch suite's documents and
`tester.md`). It reports the median of the paired per-round changes, so drift
of the machine cancels, and the copy's change is the noise floor. It also says
whether the two binaries write the same PDF bytes. `--instructions` adds the
callgrind instruction count of one warm build (Linux, valgrind). That count
does not move with code placement, which release-build timings do by about a
percent; see [Code placement](#code-placement). It does move with the size of
large copies: valgrind counts every byte of a `rep movsb`, which glibc's
`memmove` uses for large copies that do not overlap, so a change that only moves
page contents further in `BuildInto` can add instructions without adding time.

The `fresh` workflow (`scripts/fresh_process_ab.py`) times one-shot `--export`
processes of two binaries in pairs whose order alternates and whose cases
rotate, after uncounted preflights, and checks that both write one and the same
PDF per case. See its `--help` for the pinned inputs and acceptance limits.

The `competitors` workflow includes the three deterministic synthetic cases plus
John Gruber's authentic `Markdown: Syntax` source and deterministic 1 MiB and
5 MiB whole-document repetitions. It caches the download under ignored
`benchmark-output/`, records the source URL and SHA-256, and reports per-case,
overall, and large-document speedups against the fastest competitor. Use
`--offline` to reuse the cache. The source contains inline/block HTML and
Markdown features outside RayoMD's focused native subset, so timings must be
published with the compatibility caveat and not as rendering-equivalence claims.

Pandoc runs with XeLaTeX and, when `typst` is installed, with Typst; `--node-modules`
adds md-to-pdf (Node 22 or later for md-to-pdf 5; set `MD_TO_PDF_CHROME_ARGS=--no-sandbox`
inside a container) and `--glu` adds glu. A tool that is missing is skipped, and each
command starts in the document's folder. `--document FILE` measures that file instead of
the corpus; `--pandoc-from` and `--pandoc-mainfont`/`--pandoc-monofont` set Pandoc's input
format and fonts. RayoMD runs with `--no-image-cache` where it has that flag, so every run
re-encodes its PNGs as the other tools do; `--rayomd-image-cache` measures it with its
persistent image cache instead. The README's comparison on `tester.md` was taken this way:

```sh
python3 tools/benchmark.py competitors -- --rayomd build/linux/rayomd --node-modules /opt/node/node_modules \
  --glu /opt/glu/glu --document tester-local.md --pandoc-from markdown+tex_math_single_backslash-raw_tex \
  --runs 20 --timeout 120 --preflight-timeout 120 --root benchmark-output/competitors-tester
```

`competitors-epub` measures Pandoc, Calibre and mdBook with mdbook-epub, `competitors-docx` Pandoc and
Calibre, `competitors-slides` Marp CLI, Slidev and Pandoc on the two sample decks of `docs/`
(`slides_marp.md`, `slides_slidev.md`), each as PDF, PPTX and PNG images; `--rss-runs` adds the peak
memory. Marp CLI and Slidev need Node.js and Chromium; Slidev writes a `node_modules` beside its deck,
so give it a copy. The README's slides table was taken this way on 2026-12-22 in the container the
wiki's [comparison](https://github.com/Butterski/rayomd/wiki/Slides-HTML-and-ODT-Comparison-2026-12-22)
describes.

`tester-local.md` is `tester.md` without the lines that test fallbacks (the remote and
missing images and the paragraph with an unknown TeX command): with them XeLaTeX and glu
stop with an error and Pandoc waits on the network. `tester-noimg.md` also drops every other
line that starts with an image and the `[logo-ref]` definition, so it holds no image at all.

Each tool first gets a 15-second tiny-document preflight; a failure disables it
for the rest of the run. Measured invocations have a 60-second default timeout,
and scaled cases use one run without a warm-up. A timeout is recorded as a DNF
and disables that tool for the remaining cases instead of aborting the report.
The fastest competitor that actually completed remains the score baseline.
Override these controls with `--preflight-timeout`, `--large-runs`, and
`--large-timeout` for deliberate longer campaigns.

The `reversible` workflow covers all source-recovery work in one reproducible
run:

- ordinary versus embedded output at 0 B, 10 KiB, 1 MiB, and the 10 MiB cap;
- ASCII, Unicode, links, local image, failed/remote fallback, table/list,
  multipage, and source-only/private-content documents;
- folder batch, stdin batch, and warm serve, embedding both off and on;
- inspect and byte-exact recovery p50/p95;
- not-reversible, unsupported-profile, integrity, truncation, and source-limit
  rejection latency;
- output size, optional psutil peak RSS, raw-versus-Flate fixtures, qpdf and
  Poppler availability, and optional allocation deltas from a profiling build.

`quick` omits the 10 MiB scale case. `full` includes it. Both retain feature,
workflow, rejection, and storage coverage. Use at least five samples for a
publishable p95; the harness caps the maximum-size case at three runs.
Each child command is terminated after 120 seconds by default so a broken CLI
route cannot leave the benchmark apparently idle for an hour. Override this
only for deliberately slow environments with `--timeout-seconds N`.

To collect allocation deltas without changing the release binary:

```sh
cmake -S . -B build/profile -DCMAKE_BUILD_TYPE=Release -DRAYOMD_ENABLE_PROFILING=ON
cmake --build build/profile --config Release
python tools/benchmark.py reversible -- \
  --binary build/windows/rayomd.exe \
  --profile-binary build/profile/rayomd.exe \
  --platform windows --suite full --samples 5
```

### How the published numbers are taken

- **Pin the CPU.** Run timings on one pinned core (for example `taskset -c 3` or
  `docker run --cpuset-cpus=3`), or on two or four pinned cores when threads are
  what is measured, with nothing else on those cores. Every published number was
  taken this way.
- **Warm builds**: `tools/benchmark.py ab`, seven to nine rounds, reported against
  its A/A change. A difference within the A/A spread is noise.
- **Fresh processes**: `tools/benchmark.py fresh`, or medians of 40 or more
  `rayomd --export` runs per binary in alternating order with the input on tmpfs.
  `perf stat -r 100` gives CPU time, page faults and user instructions of a fresh
  export; CPU time and wall time can disagree (work the kernel does at exit).
- **Instructions**: `valgrind --tool=callgrind` of one warm build (`ab
  --instructions`) or of a whole fresh process; `callgrind_annotate` shows which
  function moved. `--cache-sim=yes` (cachegrind) counts D1 misses, and
  `--branch-sim=yes` mispredictions.
- **Profiles**: `perf record` on a warm `--bench` loop or on repeated fresh
  exports shows where the time goes; confirm a finding with callgrind's counts.
- **Images**: in process (`DecodeImageBytes` on the PNG's bytes, the image cache
  bypassed, 1,000 iterations, p50 and p95) and as fresh exports with
  `--no-image-cache`; peak RSS with `/usr/bin/time -v`.

### Comparing whole PDFs

A performance change must keep every PDF byte unless changing them is its stated
purpose. Before and after, export the same documents with both binaries and
compare the files byte for byte (`cmp`, or their SHA-256): the repository's
Markdown, the watch fixtures and `tester.md`, each plain and with the options the
change can reach (`--compress`, `--page-numbers`, `--toc`, `--pdfa`, `--pdfua`,
`--embed-source`, a theme, letter pages, the three styles). `ab` and `fresh`
already report whether the two binaries agree on their fixtures.

A change that can reach the fallback fonts (font loading, the Unicode renderer's layout, what it
paints besides the text) needs CJK documents too, where the system font lacks characters: with
`fonts-noto-cjk` and `fonts-wqy-microhei` installed, export documents with CJK text early, late,
only in a comment or link, beside a formula, `[TOC]`, an SVG (also one named `.png`) and
footnotes, and a `--book` folder of CJK files, singly, as a `--batch` (its report's
`missing_characters` too) and as a book; each plain and with `--toc`, `--pdfa --page-numbers`,
`--pdfua --page-numbers` and `--compress`, once as the system finds the fallback font (Noto Sans
CJK, a CFF font) and once with `RAYOMD_FALLBACK_FONT` set to WenQuanYi Micro Hei (TrueType).

Where bytes change on purpose, show what did not change: the PDFs differ only in
the objects the change names (a dictionary entry, image streams), `qpdf --check`
passes, and Poppler or MuPDF give the same text (`pdftotext`, `mutool draw -F
txt`) and the same pixels (`pdftoppm`, `mutool draw` at 40 to 300 dpi) as before.
For a re-encoded image, decode its streams back and compare every pixel with the
source.

The core tests carry golden digests (`CheckNoMathGolden`,
`CheckOutputBufferReuse`, `CheckInlineLookahead`). Line breaks and coordinates
come from floating-point sums, so a reordered addition is enough to move a line;
for a rewrite of wrapping, parsing or emission, differential fuzzing of the old
against the new engine (two source trees compiled side by side, not part of the
repository; generated whole documents, block trees and inline spans, with
deliberate bugs to prove the generators notice) is how the October 2026 engine pass
was kept byte-exact, also under AddressSanitizer and UBSan.

## Regression and size gate

Record the baseline before changing performance-sensitive code. Compare an
identically configured candidate with the explicit record, not a local-history
guess:

```sh
python tools/benchmark.py run -- \
  --binary build/before/rayomd.exe --platform windows --suite watch --label before

python tools/benchmark.py run -- \
  --binary build/after/rayomd.exe --platform windows --suite watch --label after \
  --baseline-record benchmark-output/perf-watch/windows/<before-run>/record.json \
  --fail-on-slower-pct 5
```

The gate judges medians and totals. p95 values from two to a few dozen samples
are close to their maximum: on identical binaries `serve_reported_ms_p95` moved
by +5.6 % and `cold_export_ms_p95` (over eight runs) by +5.5 %. They are reported, not gated. Warm
averages come from `total_ms / iterations`, so a 0.22 ms feature case is no
longer read in 0.01 ms (4.5 %) steps, and the watch suite takes 24 cold
exports. With these rules, eight A/A runs of the 2026-10-08 binary against its
own record all passed; the largest gated change was +2.4 %
(`sized_unicode_warm_ms_median`).

Also compare executable/package byte size. A change that improves a tiny case
but regresses larger documents, batch/serve throughput, memory, or package size
must be fixed, isolated behind an opt-in/separate package, or documented as a
deliberate tradeoff.

Where the bytes go: relink without `-s` and with `-Wl,-Map,FILE`, then sum the input sections
of the map per object (archive members show which runtime pieces a symbol pulled in, and why:
"Archive member included to satisfy reference by file (symbol)"); `symdiff.py` for functions.
The 2026-10-19 cuts, dynamic Linux binary with GCC 13 (GCC 11, the release runners' compiler,
in brackets): 1,740,064 (1,727,720) bytes in 5.2.2; no exceptions, RTTI or unwind tables
-221,176; libstdc++'s terminate handler (the demangler) -61,440; `__builtin_cpu_supports`
(libgcc's cpuinfo) -4,096; the command lines at `-Os` and the batch sorted as indices -61,440;
tag names and Mermaid tables without relocations -4,096; the PNG filters' scalar ends -36,864;
no unwinder (`src/cli/no_unwind.cpp`, `no_unwind.ld`) -57,976: 1,292,976 (1,297,008). MinGW: no
`-fdata-sections` (zero statics written as data) -316 KB, no string streams in the CLI -65 KB.

MinGW's `src/win32/string_instances.cpp` lists the `std::string` and `std::wstring` members the
program calls out of line. After code changes, or with another GCC, list them and compare (a
member missing there links libstdc++'s whole `string-inst.o` again, 15 to 18 KB, without an
error; the link map then shows it under "Archive member included"):

```sh
for f in $(find build/mingw/CMakeFiles/rayomd.dir -name '*.obj' ! -name 'string_instances*'); do
  x86_64-w64-mingw32-nm -u -C "$f"; done | grep -E 'U std::__cxx11::basic_string<(char|wchar_t),[^(]*>::' | sort -u
```

Keep the candidate comparable to its baseline: same suite, seed, style, margin,
image mode, worker count, compiler, build type, and storage. Linux release
claims should use native/ext4 storage. Label WSL `/mnt/*` results explicitly.

## Native math

Native math (see `native_math.md`) must cost nothing for documents without
formulas, and those documents must keep their PDF bytes. Gate formula-free
documents with the usual 5 % rule. Report documents with formulas separately:
they do real typesetting work that 2.6.0 did not do, and the watch corpus
contains display formulas.

Measured on 2026-10-08, Windows 11, MinGW g++ 15.2 `-O2`, an engine-only warm
loop pinned to one core, best of nine order-rotated rounds against 2.6.0:

- 1 MiB ASCII and 1 MiB Unicode fixtures without math syntax: +1.4 % each, with
  identical output bytes. Run-to-run noise on that machine is about 1–2 %.
- One formula costs 0.4 µs (`$x$`) to 4.3 µs (the quadratic formula) for layout
  plus emission, with two heap allocations.
- A 1.0 MiB document with 1,500 display formulas: 22.2 ms to 25.5 ms. A 740 KiB
  document with 11,200 formulas (five per paragraph): 24.5 ms to 46.2 ms, about
  1.9 µs per formula including line layout.
- Executable size: Windows 2,820,608 to 2,952,704 bytes (+132 kB); Linux x64 CLI
  (g++ 13.3, `-O3`) 432,688 to 571,952 bytes (+139 kB). Both math translation
  units are built with `-Os`.

Formula-bearing text takes its own wrap and paint functions and must not share
the small span helpers or vector code of the plain text path: extra call sites
there stop the compiler from inlining them into the hot wrap functions.

## Hot paths

### The inlining budget of `tiny_pdf.cpp`

`tiny_pdf.cpp` sits at GCC's `-O3` `inline-unit-growth` limit: inlining grows the
unit by about a quarter and then stops, in an order set by the whole file. Any
edit can therefore move which calls are inlined, also far from the edit: removing
a style check from `WrapStyledRuns` changed the out-of-line `WriteFixed2` calls of
a build from 10,472 to 3,590. Check `--instructions` per function after every
edit there. Countermeasures that held up:

- `RAYOMD_HOT_INLINE` for hot helpers and `RAYOMD_HOT_LAMBDA` for hot lambdas;
  `TailWriter::Lit`, `TailWriter::Bytes`, `ContainsByteClass` and `ReadU32` are
  forced inline because edits elsewhere pushed them out of line (an out-of-line
  `Lit<2>` cost a call per separator; forcing it gave the watch fixtures -1.6 %).
- Rare paths in `RAYOMD_COLD` functions that do not call small hot helpers
  directly; drawing code shared by several callers in `RAYOMD_SHARED` (out of
  line, not cold: `PaintAsciiRuns`, `PaintStyledRuns`, `CodeTile`, highlighted
  code), one copy instead of a clone per caller.
- Cold features in translation units of their own built at `-Os`
  (`CMakeLists.txt` lists them: themes, PDF/A, footnotes, contents, books, SVG,
  tagging, the image cache, export options, math). Each one, written into
  `tiny_pdf.cpp` or `markdown_parser.cpp`, cost 0.85 to 2.9 % instructions on
  documents that never use it. The encoder, the inflater and the highlighter are
  at `-O2`.
- Values that a `char*` write could alias (buffer starts, run state) passed by
  value into hot helpers, so they are not reloaded per word.
- Byte compares instead of `string_view::compare` (a `memcmp` call) in the parser;
  string concatenations such as `"- " + text` spelled out, as GCC outlines them.

Forcing more calls inline was not kept: under the limit it only moves the loss to
other calls. See *A larger inlining budget* below for raising the limit.

### Code placement

Release-build timings move by about a percent with where the hot functions land,
which any edit to `tiny_pdf.cpp` changes. Read a release-build difference of that
size as placement until two other measurements agree with it: a build of both
binaries with `-falign-functions=64 -falign-loops=32` ("alignment pinned", noise
up to about 0.7 %) and the callgrind instruction count. Pinned alignment does not
fix which instruction-cache sets the functions fall into; code added before them
still moves them (see *Hot functions grouped in `.text.hot`*).

### Buffers and the content stream

- Page content is rendered straight into the caller's output buffer and the file
  is assembled in place around it in `BuildInto`: no string per page and no second
  copy (7 to 15 % of a warm build on Windows when it was one). Each page's content is
  rendered after the gap the thread's last build had before it (`LeaveGaps`), so a build
  whose objects between the pages come out as long as last time (a preview being edited,
  `--bench`, a batch of one layout) moves no content; otherwise the pages move as they all
  did before, towards either end.
- Operators are written through `TailWriter` straight into the end of the string: room
  for the operation's upper bound is reserved (one capacity test), the bytes are written
  through a pointer and the destructor sets the size. A std::string grows without filling
  through `ResizeForOverwrite` (libstdc++'s `_M_set_length`, reached by an explicit
  instantiation; other libraries `resize`), which `BuildInto` also uses for the file's
  growth. Until 5.2.2 an operation wrote into a 1 KB thread-local buffer and appended it
  (`_M_append` and a `memcpy` an operation), and Windows zero-filled the bound; writing
  directly saved 1.2 to 3.4 % of a warm build's instructions and 0.8 to 4.2 % of its cycles
  (perf stat; callgrind, which counts every byte of a fill, 3.2 to 18 %). Nothing
  else may change the string while a writer is open on it. Numbers are formatted from
  digit-pair tables (`WriteFixed2`), not library calls. Outline entries go through a
  scratch buffer that stays in L1. Colour operands travel as `std::string_view` (the palette,
  `RunColors`, `CodeColor`, `CodeLineTile`, the paint functions' parameters), so no paint runs
  `strlen` on its colour or font name (-0.1 to -1.0 % instructions; `strlen` had 1.8 % of README's
  cycles).
- Formulas (`MathFormula::Emit`, `math_layout.cpp`) write their operators through `OpWriter`, a
  2 KB stack buffer appended when full and at the end, never piece by piece (`push_back` a glyph
  byte, `operator+=` with a `strlen` a literal: 15.7 % of tester-noimg's instructions, now 7.9 %).
  Its small members are always inlined even at `-Os` (-1.5 % more on tester-noimg, 850 bytes).
- `WriteFixed2` (2026-10-19): one range test (`< 999999.5` hundredths; the rest, NaN and
  infinities in the cold `WriteFixed2Wide`, the code it had), an `int` conversion instead of the
  unsigned 64-bit one (no sign fix-up), `-` written always and the pointer advanced by the sign
  bit, and ".dd" always written with its length computed (0, 2 or 3 bytes). Identical on 32 M
  test values (every hundredth to ±20,000 and its neighbours, the half-way points, random bit
  patterns); in the engine -0.35 to -2.08 % instructions and -0.1 to -2.2 % time on every
  fixture. A fully branch-free integer part (four digits shifted by their leading zeros) took as
  many instructions as the branches and more time (scratch benchmark on 191,870 logged inputs).
- Operands that repeat are formatted once (round three, 2026-10-19; `Fixed2Text`, the
  operand's `kFixed2MaxChars` bytes copied in two moves with `WriteFixed2`'s room): the font size
  while it stays the same (`SizeMemo`, compared by its bits), a code block's tile edges, width and
  heights and its text's left edge (`CodeBlockText`; `PaintCodeLine` writes a line of one colour
  as `PaintText`/`Text` did), a table row's border bottom and height and the table's column width
  (`CellBorderText`, `AppendCellBorder`), and the border's colour and 0.45 width as literals.
  Against 5.2.3, callgrind instructions: code-heavy -4.2 %, table-heavy -3.0 %, essay -1.3 %,
  native_math -1.6 %, README -1.6 %, notes -1.3 %, polish -0.3 %, tester-noimg -0.5 %.
- A paragraph is asked once whether its text needs escaping in a PDF literal
  (`HasLiteralSpecial`, SSE2; the plain-text path reuses the classes
  `NeedsInlineParse` summed); its runs are then copied as they are.
- Unicode text: `WriteCidText` copies a plain CID (`UsedCidSet::IsPlain`) without a lookup;
  anything that changes which CID, escape or missing count a code unit gets belongs in
  `WriteNewCid`, which decides when a unit becomes plain. Word widths come from `ScanWideWord`,
  which must keep `TextWidth`'s sum and order.
- Paragraphs are parsed and wrapped as flat runs: one reused text buffer per
  paragraph, plain lines as views into the source. Table cell and link-text
  buffers are reused from row to row and table to table.
- `Block` size and layout matter: every block is moved when the vector grows.
  Rare fields go behind a pointer (`Block::image`) or into existing padding
  (`task`, `alert`); a byte after `hasMath` instead changed how GCC copies the
  tail (+0.47 % instructions).
- Code and emphasis share one style byte in `AsciiRun` and `AsciiSegment`, so
  placing a word compares one byte; `StyleAdvances` reads advances through a
  table of pointers, not a computed index.
- Large temporaries meet glibc's dynamic mmap threshold; see *glibc's mmap
  threshold* below before changing a reservation.
- Containers that every export fills are kept by the thread between exports (`KeptBuffer`,
  `KeptLocal`, `KeptCidSet`, the parser's `LevelLines`), each up to 1 MiB. A new per-export
  container should be one of them; keep the document's top parser level out (fresh faults).

### Bounded scans

Every inline look-ahead (closing emphasis, code spans, link destinations,
autolinks, comments, reference labels, footnote labels) is either bounded per
opener or answered from tables once a paragraph has read eight times its own
size in look-ahead. `CheckInlineLookahead` holds up to a megabyte of
unterminated openers; a new scan must keep such text linear (each quadratic
case found so far took seconds for 40,000 to 200,000 openers).

## Measured opportunities

Findings that could make RayoMD faster later, with the evidence and the reason
they were not taken yet. Add to this list when a change turns one up.

**Never-run functions of `tiny_pdf.cpp` (size).** Of the unit's 425 KB of code (GCC 13, the
object), about 125 KB run in none of the eight warm fixtures (callgrind, default options): some
65 KB of it cold already (`RAYOMD_COLD` functions and the `.cold` parts GCC splits off), which GCC
compiles for size, and some 60 KB not (image decoding and the image registry about 22 KB of it,
`BuildBookPdf`, the themes' text, math cells). Moved into an `-Os` unit they do not get smaller
(round 6 above): the cold ones are size-optimized already, GCC spends their inlining budget
elsewhere, and the other unit copies the helpers they call. What `-Os` would save is in the code
the fixtures run (about 105 KB of the 151 KB), which the instruction gate keeps at `-O3`.

**`std::filesystem` out of the build (size).** MinGW's libstdc++.a has no per-function
sections, and its `fs_path.o` and `fs_ops.o` pull the codecvt facets, the locale's
initialisation and with it every facet, `fstream`, `istream` and `ostream` (`copy_file` uses a
`filebuf`): a MinGW program of one `std::wstring` is 214 KB, with one `std::filesystem::path`
operation 1,247 KB, with one `file_size` 1,310 KB (GCC 13, `-O2 -static -Wl,--gc-sections`,
2026-10-19). In `rayomd.exe` (2.32 MB) about 650 to 700 KB are that code. On Linux the same
members are 69 KB (`fs_path.o` 35 KB, `fs_ops.o` 19.5 KB, `fs_dir.o` 14 KB). Taking it out
means a small path and folder layer in `RayoMd::File` for every user of `std::filesystem`
(`tiny_pdf.cpp`, `book.cpp`, `vault.*`, `file_io.*`, `batch_report.*`, `image_cache.cpp`, both
command lines).

**RayoMD's encoder against ISA-L.** Compressing the colour is the longest stage
of a new image: 4.2 ms of the mascot's 8.7 on one CPU, where ISA-L's level 1
(hand-written assembly over one hash probe) takes 2.5 ms for streams 16 % larger.
A C version of its parse would have to keep RayoMD's sizes. Cheap ways lose size:
one probe instead of two, 12.8 % faster, illustration +19 %; skipping sooner,
6.7 % faster, soft shadows +10 %. Flushing the bit writer only when full (+15 %
time), one table for literals and lengths (+6.9 %), three literals a flush,
prefetching, 16-byte match compares and early second-probe rejection (each within
0.4 %) lost. Helper threads now hide much of it on more than one CPU (2026-10-13).

**The inflater on literals.** 20 % slower than libdeflate on the opaque photo and
soft shadows, 9 % on the noisy photo, 2.7 % over all test images (`-O2`). A BMI2
build and libdeflate's `bitsleft` trick gained nothing (2026-10-13).

**`-O2` on Windows.** Windows release builds use `-O2`, Linux `-O3`; on Linux the
same source at `-O2` is 5.8 % slower (96 KiB Unicode +14.6 %) for 44 KB less code
(2026-10-08). Next: `-O3` for the engine units only (`tiny_pdf.cpp`,
`inline_markdown.cpp`, `markdown_parser.cpp`) with MinGW on Windows hardware,
weighed against size.

**Latin PDF/A on the standard renderer.** `--pdfa` sends ASCII and Latin documents
to the Unicode renderer: `baseline.md` +59 % time and +57 % size, `ascii_96kb.md`
+26 % and +25 % (2026-10-13). Writing one byte a glyph (a simple WinAnsi TrueType
font) gained only 0.6 to 1.3 % and 9 to 11 % size, so it was not taken. The cost is
wide-string wrapping and a glyph lookup per character; the fix is the standard
renderer on embedded TrueType faces with their own advances, which changes how
`--pdfa` documents look and must not slow the default path.

**A larger inlining budget for `tiny_pdf.cpp`.** Against `-O3` at the default
(597,840 bytes of code):

| `--param=inline-unit-growth` | Code | Time | Instructions | ASCII 96 KiB | Unicode 96 KiB |
| --- | ---: | ---: | ---: | ---: | ---: |
| 60 | +32 KB | -0.9 % | -0.6 % | -3.5 % | -0.0 % |
| 100 | +93 KB | -1.9 % | -2.2 % | -4.6 % | -2.0 % |
| 200 | +242 KB | -2.9 % | -3.2 % | -5.1 % | -3.6 % |

Not adopted: +5 to +40 % of the executable for 1 to 3 %, and the cliff only moves.

The two renderers in translation units of their own do not help either (prototyped
2026-10-13): `StandardRenderer` with its ASCII wrapping, theme text and builder (2,290 lines) and
the Unicode `Renderer` with the subset fonts, fallback fonts, tagged hooks and builder (3,080),
the rest — `TtfFont`, `TailWriter`, `PdfObjects`, images and SVG hosts, math, links, headings,
the `RenderBlocks`/`RenderWithFootnotes`/`RenderBook` templates, theme, cover, contents and
page-number helpers, 5,500 lines — in a header of `static` functions that each unit compiles as
far as it uses them. Each unit gets a budget of its own but not a larger one, a share of its own
size, and still stops at it (470 and 563 calls kept out of line for the unit's growth, 935 in the
one file). Same bytes; warm instructions +0.05 %, time +1.0 % (aligned -0.9 %: placement);
fresh README +30 µs CPU, notes +6 µs; +70 KB of code, the shared functions both units keep a copy
of. A split also has to keep one instance of state that the shared code holds in function-local
statics (image-decoding counter, root cache, `--compress` work, curl's init), and `TailWriter`'s
scratch becomes an `inline thread_local`, defined once for all units.

**Byte classes scanned a byte at a time.** The parser's ordinary-byte runs take SSE2 now (Phase
2); left are `NeedsInlineParse` (3 % of the essay's instructions) and `ContainsByteClass` (table
cells, `WriteEscapedLiteral`'s runs, `StripInlineMarkdown`). Their loop ORs a table load per byte
into one register: about 17 instructions per 8 bytes, not the 28 measured on 2026-10-09. Ten SSE2
compares cost more (about 40 per 16 bytes without VEX: every `pcmpeqb` overwrites its operand, so
each needs a register copy); an SSSE3 `pshufb` nibble table about 16 per 16 bytes for the stops
and 13 for the classes of text without one, but behind a call, the CPU test and table loads per
paragraph it gained on the essay only (see *Tried and rejected*). Most table cells are under 16
bytes. The paragraph's searches for '\n', '$', "\(" and "[^" (`WrapAsciiRuns`) and for 0xE2
(`ParseInlineRuns`) are glibc's AVX2 `memchr`, a fraction of an instruction a byte: one SSE2
pass for all of them costs more on long paragraphs. A VEX (AVX) build would drop the copies;
not measured (2026-10-13).

**One text object per line.** Every run is its own `q … BT … ET Q` (about 70
bytes besides the text); 2,322 of 3,999 text objects in the 96 KiB ASCII fixture
follow one on the same line. Switching font and colour inside the line's text
object with `Td` would save 70 to 130 KB of that 569 KB PDF. Changes the bytes of
every document with links, code or emphasis.

**glibc's mmap threshold and per-build temporaries.** Allocations of 128 KiB or
more are mapped until one is freed, which raises the threshold. A reservation of
8x the input instead of 4x kept the threshold low and cost 75 faults and 10 %
per warm build. `mallopt` (`M_MMAP_THRESHOLD`, `M_TRIM_THRESHOLD`) in the CLI or
keeping large temporaries between builds would remove the faults; with
`GLIBC_TUNABLES` at 64 MiB thresholds and a 16 MiB top pad the 96 KiB Unicode
fixture ran 5.4 % faster and `baseline.md`'s bookmarks lost 10 of their 23 µs
(2026-10-09). Measure batch mode before choosing.

**CIDs in order of first use.** CIDs are code points, so `CIDToGIDMap` runs to the
largest one shown: 16 KB for one arrow, up to 80 KB for CJK, often more than the
subset. CIDs numbered by first use would shrink it to two bytes per character, or
to `/Identity`.

**The `name` table of the font subset.** 15.6 KB of a 33 KB DejaVu Sans subset.
It carries the license notice, so it stays; keeping only the records with the
notices would save about 10 KB per Unicode PDF.

**The object table.** `PdfObjects::Object` is 72 bytes. The table is now kept from export
to export (no growth after the first), so only a single export grows it; outline entries
could format their consecutive object numbers once (about 250 instructions a heading).

**Per-export allocations.** `BuildInto` grows the file without filling it now
(`ResizeForOverwrite`, see *Buffers and the content stream*). The remaining per-export
allocations are the parser's block strings, the dictionaries moved into `PdfObjects` (a head kept
per object would need callers to write into it) and `WrapText`'s vector of lines for headings and
image fallbacks.

**Phase 2 items left open (2026-10-13).** The fresh-process leftovers (read() into the input
string, the 1 MB buffer and font mapping left to exit) and the renderers in translation units of
their own were not measured in this round.

**Branchless candidate choice in the DEFLATE encoder.** Font programs are its
slowest input (151 MB/s), with about 0.5 mispredictions a byte, 43 % of them on
the window test of the hash candidates. Comparing all three candidates without
branches would leave one unpredictable branch per position. Single large exports
could also compress pages on several threads.

**Hot functions grouped in `.text.hot`.** 16 KB of book code that no document runs
measured +0.58 to +0.66 % pinned on the documentation sites with the same
instructions everywhere (2026-10-09): placement. `__attribute__((hot))` on the
renderers' hot functions would keep edits to cold code from moving them; measure
their speed and whether later measurements steady.

**SVG conversion at `-O2`, and forms kept between documents.** `svg.cpp` at `-O2`:
nine charts 1.82 → 1.40 ms, the 2.1 MB scatter plot 69 → 57 ms, for 53 KB more
code. A form without text and images could be cached like a PNG. Measure how often
batches repeat an SVG first.

**Object streams for tagged documents.** A PDF/UA file has an object per structure
element: 24,228 in the fastapi documentation, 2.6 MB of its 4.4 MB over PDF/A.
Compressed object streams and a cross-reference stream would hold them in a
fraction; the reversible profile accepts only a classic xref table, so tagged
files with an embedded source would keep it.

**Table borders in one artifact per row.** Tagged, each cell's border is an
artifact before its TD: two marked-content sequences a cell, and the table fixture
takes 2.1 times its `--pdfa` time. Borders first, one artifact a row, would halve
them, at a change of `RenderTable`'s loop that untagged documents must not pay for.

**`BuildInto` moves every page's content once.** Done for repeated builds in round four
(`LeaveGaps`, above). A first export, or one whose objects between pages changed length,
still moves the pages after the change.

**The ASCII word loop.** Done in round 2 (`MeasureWords`, above). Left: texts under 16 bytes
keep the byte loop, and `WrapAsciiInline` still parses, builds segments and copies run text per
paragraph.

**The Unicode word loop.** `ScanWideWord` is about 18 instructions a character, bound by its
chain of `addsd`; `WrapStyledInline` spends about 120 more a word (run bookkeeping, line
decisions) and 19 % of README's branch misses. Inlined into `WrapStyledInline` through
`WrapWideWords` (paragraphs without inline syntax), GCC keeps the sum on the stack, a store and
a load in the chain; see *Tried and rejected* for what did not fix it. Headings still wrap
through `WrapText` (a vector and strings per heading, under 1 % of README).

**Records built on the stack and copied into vectors (2026-10-19).** `WrapAsciiInline` spends
9.6 % of its cycles on the copy of each `AsciiSegment` from the stack; writing its fields in place
changed nothing measurable (below), so the samples may be skid. (The `LineInfo` copy was taken:
round three, continued.)

**Short searches in table cells (2026-10-19).** `memchr` is 7.8 % of table-heavy's cycles at 2.5 %
of its instructions: about 28 K calls a build on cells of 10 to 60 bytes (the row's '\\' and its
cells' '|' in `SplitTableCells`, '$' and "\(" per row, the formula bytes in `EraseMathTextBytes`
and `WrapMathCell`, the parser's 0xE2, '$' and "\("). A byte loop for the parser's three lost
(below); one SSE2 pass a row giving its pipes as bits, and the formula byte known from the parse,
are left.

**Formulas at `-O2` (2026-10-19).** `math_parser.cpp` and `math_layout.cpp` are built at `-Os`.
Both at `-O2`: tester-noimg -6.1 % instructions and -13.6 % time (ab.sh), other fixtures unchanged,
for +52 KB of text (layout alone -3.4 % and -8.4 % for +33 KB, the parser alone -2.7 % and -4.2 %
for +19 KB). Math is about a fifth of a build of `tester.md`, the GUI's test document. Round five
took two thirds of it for 9 KB (vector string operations and small inlining at `-Os`, see round
5); the rest is `-O2`'s inlining of `FindCommand`, `WriteFixed2` and the emit loop.

**`BuildInto`'s move of the page content (2026-10-19).** Taken in round four for builds
that follow one of the same layout on their thread (`LeaveGaps`).

**Keeping the header row's wrapped cells.** A table that breaks wraps its header
row again (about 0.3 % of the table fixture's 1.7 %); keeping them needs a second
set of cell buffers in the hot loop. **Inserting the TOC block** moves every later
block (0.35 % of that build); a slot left by the parser would avoid it at the price
of a test there.

**Fallback-font documents whose first missing character comes late.** The probe stops the
layout in the system font at the first block with such a character; when it is near the end,
that layout is nearly whole, and the source is scanned on top (`NonAsciiCodepoints`, about 80
instructions a CJK character): the essay with CJK lines at its end is 2 % slower warm than
4.6.1. A source whose only characters the system font lacks are not drawn (a comment, a URL)
has the fallback fonts probed for its guess, about 2 M instructions in a fresh process. Both
parse the document again for the second layout; keeping the parse between the two would save
that.

## Tried and rejected

Each was measured, lost, and is described in full in the
[Performance History](https://github.com/Butterski/rayomd/wiki/Performance-History).

Slides laid out again (2026-12-23):
- `slide_flow.cpp` at `-O2`: 33 KB for 2 % of a PPTX's instructions. The last paragraph's and run's properties of a PPTX
  kept and written again where the next has the same: 0.5 to 2 % more instructions, also in tables.

Packages and PNG pages (2026-12-22):
- The parts' matcher: 32-byte SSE2 steps (its gain over the PDF's encoder fell from 13.8 to 4.7 %), stopping at a match
  "good enough" (24 to 64 bytes: no time, up to 0.6 % larger), two candidates without a branch, blocks smaller for XML
  (larger and slower), a BMI2 clone (0.5 %), `-O3` (slower).
- The parts' matcher, second round (2026-12-23; cycles and sizes of the encoder alone):
  the last distance tried first: only 1 to 3 % of the matches repeat it (11 % in parts of 1 to 4 KB), and 82 to 98 % have
  none of the last 16. Matches only at tags and where one ended: 30 % larger; only at tags 63 %. A code made ahead for
  small parts: 7.7 % larger at best for 1 to 4 KB, 3.1 % for 4 to 20 KB, within 1 % of a part's own for 4 of 237. A block
  in two halves side by side, each with a table: 7 % larger on long parts. One place a position, three or four
  positions: 4.4 % larger. A step without any branch that writes its tokens: 5 to 8 % slower. A hash of four bytes: 2 %
  slower, of six: 3.6 % larger. A table of 8 KB: 3 % faster, 2 % larger. Places out of the window cleared every 32 KB: 1 % on
  long parts. A long match followed 32 bytes at a time: a tenth fewer mispredictions, 2.5 % slower. The step left
  early where its first place matches 16 bytes: even. For small parts: counts of 16 bits and a sort by six bits: even.
- PNG rows: Sub, Up or Paeth on palette pages (larger), no matches with the row above (2.7 % larger for 1 % of the
  time), the encoder built for AVX2 and BMI2 (1.2 %), a table of letters that fits the first-level cache (no faster,
  0.8 % larger), two rows side by side, a step without branches (above).
- Bands of 64, 96 or 192 KB instead of 128: even. 2 MB pages for buffers of 161 KB: 38 faults less, more cycles.
- The package writers (`docx_body.cpp`, `odt_body.cpp`, `epub_xhtml.cpp`) at `-O2`: 2 to 6 % fewer user cycles for 86 KB
  of code; their struct copies as vector loops: 1 % for DOCX, nothing for the others.
- Prefaulting the heap or the text (`MADV_POPULATE_WRITE`, `MADV_POPULATE_READ`): the heap even, the text 15 % more
  cycles. A larger heap step (`M_TOP_PAD`): even.

Outputs in pieces (2026-12-23):
- `copy_file_range` and `sendfile` for pieces that are neither summed nor encoded (a JPEG in a PDF, a site's images): 2
  to 7 % of a document of photos, for a second path. Chunks of 32, 128 and 256 KB: even, even, up to 20 % slower.
- An EPUB's one large chapter deflated while it is written, as a DOCX's body: 1.5 to 2.5 % more cycles for 100 to 330 KB of
  Markdown on one CPU, on four busy ones up to 5 % more and 4 to 12 % more time; 3 MB of Markdown even. XHTML is made
  faster than the helper takes it over.
- A DOCX's body streamed on its own thread from 256 KB on: 1 to 2 % more cycles below 1 MB, for 10 to 30 faults less.
- Batches otherwise: a document costs two opens, a read, a write, two closes and four calls that ask; half of the
  kernel's time is the opens, a warm worker faults 2 to 5 pages a document. Nothing left above 1 %.

Text and layout:
- Round 3 (2026-10-19): `WrapUnits` shared by the cells of a table (the last one of a size and
  width kept for the thread, texts up to 4,096 units given that many units' slack, so its two
  divisions run once a table): table-heavy -0.5 % instructions, cycles even (median +0.8 %, min
  -0.2 %, 31 runs); the divisions overlap the work around them. `AsciiSegment` written in place
  instead of an aggregate copied from the stack: essay -0.02 % instructions, cycles even.
- Round 4 (opt4/hot4, 2026-10-19): `UsedCidSet`'s plain bits as a 64 KB byte map (`IsPlain` one
  load, no shift and `bt`): instructions README -2.1 %, code-heavy -4.0 %, table-heavy -1.5 %,
  polish -1.6 %, but aligned cycles README +0.0 %, code-heavy -0.1 %, table-heavy -0.8 %,
  tester-noimg +0.4 % (paired, 15 runs), the set 16 to 72 KB: `WriteCidText` is bound by the
  stores and the loop's exit, not the test. Table rows split by one SSE2 pass each (the pipes as
  16-bit masks, flags for '\\', '$' and the math text bytes or '&', so math tables skip
  `EraseMathTextBytes`): 4 K fewer `memchr` calls a table-heavy build, but the pass costs more
  (instructions table-heavy +0.8 %, README +0.9 %, notes +1.0 %; aligned cycles table-heavy
  -0.1 %, README +0.8 %, notes +0.9 %); `SplitTableRowRaw` went out of line and `ClassifyLine`
  lost 136 bytes of inlining.
- Round 3, continued (opt3/next, 2026-10-19): the line classes in a vector `resize`d first, then
  classified into each slot: +0.02 to +0.25 % instructions (the fill loop); emplacing each slot is
  kept. The paragraph tests' pass without telling the parser about 0xE2 (`maySymbols`): essay
  -0.9 % instead of -1.3 % instructions, code-heavy +0.9 % cycles aligned. `TailWriter::Short` for
  every length up to 32 (16-, 8-, 4- and 1-byte moves) and for the font name: +9.3 KB of code,
  `Text` out of `PaintAsciiRuns`, essay +0.30 % instructions; only 8 to 16 bytes is kept.
  `ParseInlineRuns`' searches for 0xE2, '$' and "\(" as one pass (`SyntaxBits`: a byte loop under
  32 bytes, AVX2 from 32): +0.02 to +0.16 % instructions, cycles table-heavy +0.26 %, notes
  +0.43 %: on short cells `memchr` costs less than the byte loop. A fence's text returned by value
  from `FenceText`: a string destructor went out of line in `ParseMarkdownImpl` (notes +0.28 %);
  writing into the block's text is kept.

- Carrying run widths from wrapping to painting in the Unicode renderer: no gain
  once the additions had to stay in order.
- Forcing more calls inline in `tiny_pdf.cpp`: moves the loss to other calls.
- Two style fields in `AsciiRun` instead of one byte: `WrapAsciiRuns` +6 %.
- Autolinks: testing each 8-byte block before summing its classes (+0.2 %), the
  check out of line (+0.45 %), a stop mask once no `:`/`@` lies ahead (+0.36 %).
- Counting missing glyphs by decoding the document again: +15 to 27 %; counted
  where `?` is written instead, at no cost.
- Bookmarks with a string per entry and a `/Dests` name tree: +6.5 % instructions,
  +8 % time; one `TailWriter` for the whole outline evicted L1.
- Two-byte CID strings with four compares a byte (+4.5 % instructions) or two
  loads and a byte-wise store (+0.6 %).
- A branchless `WriteFixed2` (+1.84 % instructions, +0.72 % time) and
  `WriteFixed2` forced inline (+1.19 %, +1.81 %). Copying a repeated operand (the
  font size, the baseline) from a cache instead of formatting it: -1.5 % essay
  instructions, +0.4 to +1.5 % cycles (the hit test mispredicts). The size alone, which changes
  only between blocks, is kept (`SizeMemo`, round three).
- A line's baseline formatted once for all its runs (round three, 2026-10-19): passed to
  `PaintText` and `Text` as a parameter, `PaintText` took 10.7 instructions more a call (its
  arguments spill to the stack; table-heavy +0.61 %, the math-table lines have one text span);
  through a renderer member set around each call, essay +0.19 %, table-heavy +0.29 % (GCC took
  `WriteFixed2` out of `PaintAsciiRuns`' text); only bold text's second baseline copied from the
  first (`TailWriter::Again`), table-heavy +0.12 %, polish +0.06 % (the pointer stays live across
  `WriteCidText`). Most lines are one run: 888 text objects of README on 464 baselines, the
  essay's 1,026 on 722.
- Word ends in `WrapAsciiInline` and `WrapAsciiWords` found with SSE2 and the
  advances summed with four accumulators: +9 % instructions, +7 % cycles on the
  essay (the tail switch mispredicts). Words of up to 8 bytes summed without a
  length branch (16 bytes compared, the rest blanked to spaces): -29 % branch
  misses, +11 % instructions, cycles even, L1i misses x2.7.
- `MeasureWords` (2026-10-19), what did not make it: every text through the vector pass, short
  ones in a path of their own behind the call (notes +1.36 % instructions: about 100 instructions
  a table cell against the byte loop's 50; the byte loop below 16 bytes is kept); the byte loop up
  to 32 bytes (notes +0.59 %) or 8 (+1.22 %); positions written eight at a time by `tzcnt` rounds
  (5 instructions an edge, about 20 edges a 64-byte step of prose; the table, 8 a mask byte, is
  kept: essay -1.2 % more); the short loop inside each `WrapAsciiWords` instantiation (four copies,
  +5 KB, before `BreakAsciiWords`); the measure buffers a member of `AsciiRuns` (the standard
  renderer's constructor went out of line, +6 KB; they are the thread's `WrapScratch`).
- `WriteCidText`'s plain CIDs copied in AVX2 (2026-10-19): eight units a step with their plain
  bits gathered (README -3.8 %, code-heavy -4.7 % instructions, but the function's cycles +35 %:
  Zen 2's `vpgatherdd` is microcoded); sixteen ASCII units a step looked up in a register (no
  gather): README -3.2 %, code-heavy -3.9 %, polish +1.0 % instructions, the function's cycles
  -9 % on code-heavy and +10 % on README; only runs of 32 units or more: table-heavy +1.6 %
  instructions (inlining) and the same split of cycles. Four plain units tested together and
  stored as one 8-byte word, scalar: README +1.9 %, code-heavy +3.2 %, table-heavy +1.5 %
  instructions, cycles +1.6 to +2.1 %. The scalar loop, a bit test and a store a unit, stays.
- `NeedsInlineParse`'s byte classes 32 bytes a step in AVX2 (2026-10-19): two pairs of nibble
  tables (`vpshufb`) giving 13 blocks of bytes of one class, ORed over the text, for text from 64
  bytes: instructions essay -2.3 %, README -0.3 %, and essay cycles -2.3 % in the release build,
  but even (+0.15 %, 0.00 %, +0.27 %, 21 runs each) in builds with functions and loops aligned
  (`-falign-functions=64 -falign-loops=32`): the table loop's loads overlap the work around them,
  and the gain was the layout's. tester-noimg +0.3 to +1.1 % cycles. Not taken.
- The highlight lexer's first tests of a byte (line feed, space, word) as a `switch` on a table of
  byte kinds (2026-10-19), so that a word not at a line start went straight to `Word`: code-heavy
  +1.7 % instructions, +2.2 to +2.6 % cycles. The tests one after another stay.
- `MeasureWideWords` without the gather (2026-10-19): the eight widths of a step loaded one at a
  time from the cache, summed in a register, an uncached one sending the step to the unit loop:
  cycles even (README -0.0 %, table-heavy -0.3 %, tester-noimg +0.2 %), instructions README
  +3.1 %, table-heavy +2.8 %, polish +3.0 %. Unlike the standard renderer's sums the wide gather
  stays.
- Tables with formulas, cells read once for their byte classes (inline syntax, and control bytes
  for the math text bytes) instead of `ContainsByteClass` then two `memchr`: table-heavy +0.9 %
  instructions; a byte loop for the two math text bytes in place of the two `memchr`: +1.4 %.
- Keeping the default font alive at exit: 1 to 2 % less CPU, no faster by the
  clock (ending the one-shot export with `_Exit`, which skips all of the teardown, is
  kept). Loading the cmap block by block: 10 of 156 faults, a test per glyph
  lookup, atomics for shared fonts.
- Exact cell reservation in table rows: `table_96kb.md` -0.57 % instructions,
  others +0.10 to +0.29 %.
- An SSE2 scan of PDF literal strings: -0.07 %; most strings are short (the same
  scan once per paragraph instead, a flag for all its runs, is kept: essay -4.8 %).
- SSE2 runs of ASCII in UTF-8 decoding: single fixtures -0.5 %, `unicode_96kb.md`
  +0.53 %, as simdutf did.
- `NeedsInlineParse` in SIMD (2026-10-13): ten SSE2 compares a step, inline (essay +0.56 %
  instructions); SSSE3 nibble tables in a template kernel, stops and classes in one pass (essay
  -1.1 % instructions, other fixtures +0.6 to +1.8 % aligned with the same instructions: the
  template moved `tiny_pdf.cpp`'s inlining and took `NeedsInlineParse` out of `.text.hot`); the
  same tables out of line behind the old signature, stops and classes in two passes (essay
  -1.0 % instructions and -1.1 % aligned time; README +0.55 %, table-heavy +0.9 %, tester-noimg
  +0.8 % aligned, notes +0.1 % instructions).
- `ScanWideWord` out of line, the sum in a register: README +2.2 % instructions, +3.0 % time
  aligned. `WrapWideWords` out of line (+0.2 % instructions) and the width cache filled outside
  the word loop (+0.3 %): the sum stayed on the stack. A two- and three-byte fast path in
  `WriteUtf8Units`: -0.1 to -0.2 % instructions on Unicode fixtures, not kept (2026-10-13).
- One 8 KB bitset for plain and used CIDs: a CID shown for a character the font lacks is its
  code point too (drawn as '?'), so the used set needs a bit of its own for every CID.
- A static build against musl: short ASCII 41 % faster, `single_01.md` 45 % and a
  PNG 8 % slower (musl's allocator). glibc's static build is the `-static` asset.
- Highlighting at `-Os` (1.5 times slower lexers for 12 KB) and the highlighted
  path as `RAYOMD_COLD` (more instructions than the lexer).
- Keeping the parser's top-level line tables between exports: -0.35 % instructions on
  README, but a one-shot export held them to the end (README +12 faults, +30 µs). Reserving a
  line per 16 bytes instead of 48: essay +5 faults fresh.
- Headings wrapped through `WrapWideWords` directly instead of `WrapText`'s vector of lines:
  the new instantiation moved GCC's inlining of `WrapText` (table-heavy +0.8 %, aligned too).
- The fallback font guessed from the source before every Unicode layout (2026-10-14): the scan
  of the source cost the Polish note 5.7 % of its instructions; stopping at the first missing
  character without the guess laid `tester.md` with CJK lines out three times (+43 %). The probe
  at that character is kept.
- `StripInlineMarkdownView` in `markdown_parser.cpp`: GCC inlined less into `ClassifyLine`
  (+2 %, notes +0.4 %); it lives in `inline_markdown.cpp`. Plain table cells in buffers not
  kept between exports: notes +0.4 % in malloc.
- The CFF flattener's tokens copied with `memcpy`: at `-Os` that is `rep movsb`, 25 % fewer
  instructions and 8 % more time than the `std::string` it replaced; a byte loop is kept.
- Page footnotes' `ReplayNote` growing the content once (`resize`, then `memcpy`) instead of three
  appends (2026-10-18): perf -0.14 % instructions on 306 notes, but the note's copy of unknown
  length in a cold function became `rep movsb` (callgrind 2.8 times the function's cost). The
  appends are kept.
- Page footnotes, measuring a note taller than a page only as far as needed (2026-10-19): its
  blocks laid out one at a time, each moved into a vector of one, stopping a point below the
  height that no page holds (mixed-u, page over end, +3.34 % against +3.73 % for the stop kept, the
  same build otherwise), but 1.7 KB of
  code (`Block`'s move assignment and swap) and blocks that move while laid out; kept is a stop
  through the cancel flag half a page lower (+0.5 KB). The notes' kept buffer in the slot of
  `AddOutline`'s scratch, so that no second thread-local string is made: `KeptLocal` went out of
  line in `AddOutline` too, a call on every export with headings; it has a slot of its own.
  `TtfFont::IsComposite` always inlined, to keep 5.2.2's choice once the page-footnote templates
  left `tiny_pdf.cpp` (+0.004 % on README there): on integ2, where GCC leaves it out of line, the
  same cost polish +0.02 %, README +0.01 %.
- Long pages (2026-10-18): a five-digit fast path in `WriteFixed2` for their coordinates up to
  14,400 moved GCC's inlining (+0.2 to +0.4 % instructions on fixed pages); their top is at 9,900
  instead (`kLongPageTop`). The renderers' page setup out of line (`SetPageSize`, the long-page
  branch in it): 5.3 KB less text, but `Renderer`'s constructor went into `BuildUnicodePdfBytes`
  and its `KeptBuffer::Take`s out of line (polish +0.06 %, notes +0.02 % instructions).

Print output (`--black-text`, 2026-10-18; instructions of `--bench` with the flag over without,
README.md, 18.8 % before and 3.9 % kept):

- The renderers writing greys: 27 colour writes in `tiny_pdf.cpp` besides the SVG converter,
  the theme and the formulas, a test on each default path, and other bytes than the padded
  rewrite.
- Marking 16 words of stop bits, then taking them (no call in the vector loop): +22 % over the
  fused loop, the words stored and read back. Step offsets instead of pointers: +17 % (GCC
  recomputed the base at each stop). Broadcast constants: rebuilt in three instructions after
  each call; two `pshufb` tables are loaded in one.
- One memo slot for each hash of the last 8 bytes: operators sharing them ("0.05 0.30 0.08 rg",
  "0.08 0.08 0.08 rg") evicted each other, 49 misses an export; two ways kept. The memo on the
  stack of each build: every build misses its colours again; in static TLS: 9 KB more for every
  thread of every process. One on the heap from the first use is kept.
- SSE2's four 16-byte compares inlined at each step of the scan: 3.4 KB of code; out of line
  they are one call a 64-byte step, on CPUs without AVX2 only.
- `--hide-tags` (README.md with Obsidian's dialect, 95.6 K instructions a build before, 66 K kept):
  line feeds from an SSE2 bit mask instead of a `memchr` a line, and plain lines in a loop of their
  own (57 K, +1.2 KB of code); `NextTag` inlined (a 5 KB note dense with tags 1.2 K a build cheaper,
  +490 bytes); the next tag taken from the next '#' found for each line (that note +0.6 %).

Binary size (2026-10-19):

- `png_filter.cpp` at `-O2` without rewriting the row ends: 37 KB less, but the mascot's export
  +3.84 % instructions (callgrind): the scalar ends out of line in `FilterCosts::Add`, the Paeth
  pair loop +0.74 M. Kept only with the vector row ends and the peeled loop (-3.4 %).
- `no_unwind.cpp` in the static build as first tried: glibc's libc.a links libgcc's unwinder for
  thread cancellation, so `_Unwind_Resume` was defined twice. Superseded in round 5: `no_unwind.cpp`
  now also stubs the entry points libc.a calls, and the static build links no unwinder (-107 KB).
- `-Oz` for the `-Os` units: GCC 13 -4,096 (round 5); GCC 12 or newer, the release runners'
  GCC 11 rejects it. Not measured, excluded by its requirement: `-z pack-relative-relocs` (DT_RELR,
  most of the 11 KB of `.rela.dyn`; needs glibc 2.36 at run time, newer than systems the release
  runs on).
- UCRT's own `strtod` for the page size and margin options on MinGW UCRT builds (round 4,
  2026-10-19): libstdc++ makes `strtod` libmingwex's `__mingw_strtod` (its gdtoa), 18,944 bytes of
  a UCRT-linked `rayomd.exe`. mingw-w64's headers call UCRT's conforming to C99, but Wine's
  ucrtbase reads no hexadecimal (`0x10x0x20in` became an error), and whether Microsoft's rounds
  every long decimal as gdtoa does could not be checked here: a page size could then change a PDF.
- Linkers with identical code folding (round 4, 2026-10-19; GCC 13 and 11, dynamic): gold
  (binutils 2.42) has no `INSERT` for `src/hot.ld` and keeps the unwind tables `no_unwind.ld`
  drops, 1,276,952 bytes against bfd's 1,264,280; its `--icf=safe` and `--icf=all` -16,384 from
  there, and gold is deprecated upstream. lld 14 (GCC 11): `--icf=safe` folds nothing (GCC emits
  no address-significance tables), `--icf=all` -14,944, with `hot.ld` and `no_unwind.ld`
  1,255,576 against bfd's 1,272,408, but `all` may fold functions whose addresses are compared.
  The release links with GNU ld; not switched.

Considered and declined for security (round 4, 2026-10-19; RayoMD reads untrusted Markdown, SVG,
PNG and fonts): Ubuntu's GCC hardening defaults stay. `-fno-stack-protector` (canaries in 715
functions) would take 32,768 bytes off the dynamic GCC 13 binary, `-fcf-protection=return` (no
IBT `endbr64`, SHSTK marking kept) 8,264.

Note embeds and linked notes (2026-10-19; per embed against the same text inline, perf stat,
100 embeds of small notes: warm 10.2 K instructions and 4.9 µs before the process's note cache,
10.5 K and 3.4 µs with it, of which about 6.8 K the resolver's lookups and copies, 3.4 K the note's
own parse and 0.75 K its `<!---->` line in the document's):

- The embed line as an empty line instead of `<!---->` (0.75 K an embed less): an empty line does
  not end an indented code block, a list item followed by indented text, or an HTML block of
  CommonMark's kinds 1 to 5, and a comment does; the bytes would change for such documents.
- One parse of the document with every note's text in place of its embed line (no parse per
  note, about 1.1 K an embed, no splice): each note's link definitions would apply to the others
  and to the document, and a note that leaves a fence, an HTML block, a display formula or an
  Obsidian comment open would swallow what follows it, which its own parse contains.
- Skipping Obsidian's rewrite for notes without its syntax: `RewriteObsidian`'s first test,
  `FindSyntaxPair` (SSE2), is that check, 0.4 K a note of 90 bytes.
- The name index ordered by `std::sort`: 1.35 KB of instantiations against a Shell sort of the
  same total order, which runs once per change of the vault.
- The process cache's notes and roots in maps of their own value types: 1.2 KB more than slots of
  a vector behind the `unordered_map<std::string, int>` the parser already instantiates.
- A cold export pays for the cache: 2.2 K instructions a note more than without it (the copies of
  its path and the slot), 0.9 µs; a warm build saves three of a note's four system calls.

Images and compression:

- zlib at levels 1 to 9, zlib-ng 2.3.3, libdeflate 1.26 (levels 1 to 12) and ISA-L
  2.31 as encoders: slower, larger, or (ISA-L) larger and NASM assembly.
- zlib-ng and ISA-L inflate (2.1 and 2.3 ms on the mascot against libdeflate's
  1.75), Wuffs v0.4 (6.2 against 4.6 ms), and later libdeflate itself, replaced
  by RayoMD's row-at-a-time inflater.
- Fixed PNG filters: 6 to 20 % faster, streams up to 2.7 times as large.
- Uncompressed streams: a 4 MiB PDF for the mascot.
- SSSE3 or AVX2 RGBA split: no faster than SSE2 without dispatch.
- The 4-byte hash table in image mode: 6.4 times the time on the opaque photo.
- Keeping the four candidate residual rows while scoring: slower than filtering
  again. AVX2 Sub and Average one pixel at a time: slower than SSE2. Two filters'
  sums in one accumulator: within 0.6 %.
- Huge pages for the compressor's output (+1.7 MB, +1 %), for every buffer of a
  long process (batches 3.5 to 5.7 % slower), and glibc's `malloc.hugetlb` (less
  gain than aligned `MADV_HUGEPAGE`).
- A helper thread on a process pinned to one CPU (+1.5 %); filtering in the
  helpers (+3.4 %); segments taken only when complete (helpers idle); helpers for
  every CPU in a batch (1 to 4 % slower).
- Image cache keys by path, size and time (misses edits that keep both) or a
  non-cryptographic hash (collisions to order).
- `-no-pie` for the dynamic build (2026-10-13): 21 to 45 µs less per fresh export (no
  relative relocations), 17 to 48 µs with `-z noseparate-code`, but the executable loses
  address randomisation, and RayoMD reads untrusted Markdown, SVG and PNG input. Not taken;
  the static edition is the fast-start option.
- `src/hot.ld` regenerated after the second optimization round (2026-10-19, 999 sections):
  warm time +0.38 % geomean (code-heavy +1.21 %, table-heavy +1.09 %, notes +1.08 %), fresh
  exports +0.26 % against the list of `e4bdc54`, which stays.

## Keeping the release light

- Build `Release`; never benchmark Debug binaries.
- Keep curl, profiling, TSAN, and LTO off in the default package.
- On Linux, disable zlib discovery only when the smallest portable artifact is
  more important than PNG alpha decoding.
- Keep embedding opt-in. It has no dependency cost, but increases every
  reversible PDF by the exact source plus profile overhead.
- Keep remote image fetching opt-in and exclude network latency from stable
  performance claims.
- Keep generated corpora, PDFs, reports, profiling binaries, and build trees out
  of source control.
- Do not raise the 10 MiB reversible limit without maximum-case output/RSS
  measurements on both platforms.
- Keep the C++17 filesystem library out of `src/` and `include/`: use `src/common/path.h`.
  Statically linked on MinGW (whose libstdc++.a has no per-function sections) one path
  operation pulled the codecvt and locale facets and the file streams; replacing it made
  `rayomd.exe` 2,358,272 → 1,580,032 bytes (−778 KB) and the dynamic Linux binary
  1,333,944 → 1,268,400 (−65 KB), with identical PDFs and warm instructions −0.6 to +0.05 %
  (opt3, 2026-10-19).

The router (`tools/benchmark.py`) retains focused implementations under
`scripts/`. Dated measurements go to the wiki: the
[benchmark index](https://github.com/Butterski/rayomd/wiki/Benchmarks) and
[Performance History](https://github.com/Butterski/rayomd/wiki/Performance-History).
