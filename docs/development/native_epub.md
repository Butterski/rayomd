# Native EPUB output

RayoMD writes **EPUB 3.3** from the same parse that its PDF renderers draw: the block tree of
`ParseMarkdown`, its footnotes and the inline runs of `ParseInlineRuns`. EPUB text reflows, so
no PDF layout runs: no fonts are measured, no pages are cut, and nothing of `tiny_pdf.cpp`'s
renderers is used. Formulas are laid out by the PDF's math layout and written as inline SVG.

This file is the engineering contract for the format. Keep it accurate when the writer, the
CLI or the build change. DOCX, which shares the package code (`export_shared.cpp`), has its own:
`native_docx.md`; so has HTML, whose text the EPUB's body writer (`epub_xhtml.cpp`) writes too:
`native_html.md`.

## Guarantees

- **The same input and options give the same bytes.** ZIP entries carry the fixed time
  1980-01-01 00:00. `dc:identifier` is a `urn:uuid:` of version 8 (`ContentUuid`): 128 bits
  of the hash a PDF's `/ID` is made of, here of the source (a book's: of its files' identifiers in order). `dcterms:modified` is the front matter's `date` when it
  reads as a date, else `SOURCE_DATE_EPOCH`, else 2000-01-01T00:00:00Z. No clock and no file time
  enters an EPUB.
- **The PDF does not change.** PDF exports keep their bytes and their speed: code shared with
  EPUB moves out of `tiny_pdf.cpp` only with the 2,875-PDF corpus byte-identical and warm
  instructions within noise.
- **Every EPUB is well formed.** The container is a valid ZIP (`mimetype` first, stored, no
  extra field), every XHTML entry is well-formed XML, and every manifest item exists. Characters
  XML 1.0 forbids (C0 controls other than tab, LF and CR, U+FFFE, U+FFFF) and the parser's
  sentinels (`\x01` to `\x03`) are never written. epubcheck 5 passes on the test documents.
- **Hostile input fails closed.** Every limit below either shows a fallback (alt text, TeX
  source, code) or ends the build with an error; nothing crashes, hangs or grows without bound.

## Container

```
mimetype                      stored, "application/epub+zip"
META-INF/container.xml
OEBPS/content.opf             metadata, manifest, spine
OEBPS/nav.xhtml               EPUB 3 navigation
OEBPS/toc.ncx                 EPUB 2 readers' table of contents
OEBPS/style.css
OEBPS/cover.xhtml             only with a theme's cover
OEBPS/c0001.xhtml ...         chapters (four digits)
OEBPS/img/  OEBPS/fonts/
```

XHTML, CSS, OPF, NCX and SVG are deflated by RayoMD's own encoder for packages (`Flate::DeflatePart`;
`container.xml`, the default style sheet and what `content.opf`, `nav.xhtml`, `toc.ncx` and the chapters have alike
without a language are in the binary deflated already, `packed_parts.inc`),
each stored instead when that is not smaller; PNG,
JPEG, GIF, WebP and fonts are stored. CRC-32 is `src/common/crc32.cpp`. Where the process may use
more than one CPU, the entries are deflated on the helper threads (`helper_pool.h`), each on its
own, and written in order: the EPUB has the same bytes on any number of CPUs.

## Metadata

From the front matter, as the PDF's `/Info` reads it (`FrontMatterMetadata`): `title` (else the
first heading, else the file name, else "Untitled": a title that writes as no text counts as
none), `author` (each a `dc:creator`), `subject`/`description` to `dc:description`, `keywords` to
`dc:subject` (creators and subjects that write as no text are left out), `lang` to `dc:language`
(`und` without one, or for one that is no well-formed RFC 5646 tag, `IsLanguageTag`, the rule of
the PDF's `/Lang` too; also `xml:lang` of every chapter). EPUB
Accessibility 1.1: `schema:accessMode` textual (and visual when an image, diagram or formula is
shown), `schema:accessModeSufficient` textual, `schema:accessibilityFeature` structuralNavigation,
tableOfContents, readingOrder (and alternativeText with the visual mode),
`schema:accessibilityHazard` none, and a one-line `schema:accessibilitySummary`.

## Chapters

- A document is one chapter, split at its top-level `PageBreak` blocks: `\pagebreak`,
  `\newpage`, `<!-- pagebreak -->`, HTML page-break styles and classes, and the breaks
  `--page-break-before=hN` inserts. This is the PDF's page-break rule; a reflowing reader has no
  other page. A block that writes nothing (a second `[TOC]`, an anchor without a target) counts
  neither before nor after a break, so no chapter is empty.
- A book (`--book`, `--follow-links`) starts a chapter at each file, split further by its page
  breaks. A SUMMARY.md part is a navigation entry without a file.
- Element ids are generated: `h<N>` headings, `a<N>` HTML anchors, `n<N>` notes, `r<N>` the
  first reference of a note; `#slug` links (GitHub's anchors, HTML ids) resolve to them.
- The navigation (`nav.xhtml`, `toc.ncx`) lists the top-level headings to `--toc-depth`, each
  linking to its chapter and anchor. `[TOC]`, `[[_TOC_]]` and `--toc` also place the table into
  the text, as a list of links; a book's `--toc` gives it a page of its own (`contents.xhtml`)
  after the title page, as the PDF does. `--number-headings` numbers headings, navigation and the
  table alike (`NumberHeadings`).

## Blocks

| Markdown | XHTML |
|---|---|
| headings | `<h1>`..`<h6>` with generated `id`s; GitHub's slugs (`HeadingSlug`, shared with the PDF) resolve to them |
| paragraphs | `<p>`; centred and right alignment as classes |
| lists, task lists | `<ul>`/`<ol start>` from runs of sibling items; a task among them is `<li class="task">` with ☐ or ☑ in a `<span class="box">` that hangs where a bullet stands, no form control |
| quotes | `<blockquote>`; lists inside quotes stay lists (the PDF flattens them) |
| GitHub alerts, Obsidian callouts | `<div class="alert aK" role="note">` (K the PDF's alert number, 1 to 7) with the title the PDF draws, a callout's title as inline Markdown |
| code | `<pre><code>`, tabs kept (`tab-size: 4`); highlighted code as one `<span class="tN">` a token run, with GitHub light colours in the style sheet; `--no-highlight` and unknown languages plain |
| Mermaid | `<img src="img/dN.svg" alt="SOURCE">`, one file a source; a diagram `ToSvg` refuses, one past the diagram limits, or `--no-diagrams`, is code |
| math | see [Math](#math) |
| tables | `<table>` with `<thead>`; column alignment as classes; `<sup>`/`<sub>` in cells stay markup. Words stay whole; a cell with one of 24 letters or more, a path or a digest, is of class `w` (24 em wide at most, broken anywhere). A table whose longest words do not fit a phone's page of large text side by side (`TableWidth`) is in a `<div class="wide">` that has what it needs in em (`--t`, and `--w` for each column's head): its letters are as large as its words fit the page with, at least half the text's size, and only below that are words broken, each column keeping its share of the page (`AppendWideTables`) |
| rules | `<hr/>` |
| images | `<img>` (in `<a>` when linked); size hints as CSS, an SVG with a `viewBox` alone as wide as the PDF draws it (`ViewBoxWidth`); image rows side by side, an image of a row that cannot be shown as its alt text among them (the PDF shows the row's alt texts) |
| images among text | `<img class="t">` in the sentence, list item or cell (`KeepPicturesScope`, `InlineMath::Picture`: also DOCX and ODT), where the PDF has `image: ALT`; one that cannot be shown is its alt text and counts in `failedImages`; in a heading, whose text the navigation repeats, the alt text |
| HTML anchors | `<span id>` where the next block starts |
| footnotes | `<a epub:type="noteref">` and `<aside epub:type="footnote">` at the end of the chapter that holds the first reference, which readers show as pop-ups; a note first referred to from another note goes with that note; a note never referred to goes at the end of its file's last chapter; `--footnotes=page` gives the same |
| inline | code of up to 12 bytes (24 in HTML) with a `-` or `/` is `<code class="k">`, which no line is broken in, as is an option in longer code; `<strong>`, `<em>`, `<del>`, `<code>`, `<u>`, `<mark>`, `<sup>`, `<sub>`, `<br/>` |
| status symbols | U+2705, U+26A0 and U+274C as written (`KeepSymbolsScope`); the PDF's standard fonts show them as `[OK]`, `[!]` and `[X]` |

Links: external targets are those the PDF links (every one has passed `Html::SafeUrl`) that name
their scheme (`https:`, `mailto:`) and whose authority epubcheck's URL parser takes (`UsableAuthority`: a port
up to 65535, at most one `@`, a host without spaces, a colon or `<>[]\^|"{}` but an IPv6 address in
brackets; for `http:`, `https:`, `ftp:`, `ws:` and `wss:` a host at all after `//`, without empty
labels, and a `%` in it only before the hex digits of a byte a host may hold;
`http://localhost:PORT/`, `http://` and `http://e.com:99999/` keep their text without a link); brackets after the authority are percent-encoded. Any scheme the PDF links
stays a link: epubcheck warns (HTM-025) of schemes outside the URI scheme list it carries, which
predates `sms:`, `geo:` and `magnet:` and lacks applications' own (`obsidian:`, `zotero:`), but a
reader may hand them to the system; the test documents have none. A relative link that names
no file of the book keeps its text without a link, as an EPUB holds no other files. A `#fragment`
resolves by the PDF's rules (headings, HTML ids, notes) to `cNNNN.xhtml#id`; one that resolves to
nothing keeps its text without a link. A book's links between files resolve through
`BookFileOfLink`, to the file's top when the fragment names nothing there. Obsidian's dialect,
embeds, `--hide-tags` and `--backlinks` work as for the PDF: they act in or before the parse.

## Math

A formula is laid out by `MathFormula::Layout` as in the PDF and written into the text as
`<svg class="mi" role="img" aria-label="TEX">`, sized and set on the line in `em`: paths of the embedded
TeX Gyre Termes outlines (their Type 2 charstrings decoded to relative path commands), rules and the
layout's shapes, in `currentColor`, so a formula has the colour of its heading or link and stays readable
in a reader's night theme, which an SVG file shown by `<img>` does not. A chapter with one has
`properties="svg"` in the manifest.

Each `<svg>` is complete in itself: unlike in HTML its glyphs are no `<use>` of outlines defined once a
chapter, as KOReader draws every `<svg>` on its own (crengine's `writeSVGNode` copies the one element into
the document its SVG library reads) and would show no glyph. A formula shown again is written again.
Characters the formula fonts lack (`\text{zażółć}`) are a `<text>` in the font around the formula, spread or
squeezed (`textLength`) to the width they were laid out at. A formula past a math limit and those past the
build's 64 MiB of formula SVGs, each counted as often as it is shown, show their TeX source as code.

What touches a formula in the text, up to 12 letters or signs on each side (`(x`, `n-th`, the comma after it),
is with it in a `<span class="k">` that no line is broken in: an `<svg>` is a box that lines may end on
either side of.

## Text from the right

A document that runs from the right by its front matter (`dir`, else `lang`) or else its first letter has `dir="rtl"` on each `<body>` and
`page-progression-direction="rtl"` in the spine, so its pages turn that way; what goes the other way in either
kind of document has its own `dir`, as in [HTML](native_html.md#style). The style sheet then has the logical
properties that turn lists and quote bars; any other EPUB has the older physical ones, which every reader knows.

## Images

- Local images resolve and are confined by the PDF's rules (`LocalImagePolicy`, shared), a book's
  from each file's folder (the same `src` in two folders is two images); URL images only with
  `--allow-url-images`, under the same address filters and deadlines, and are always embedded,
  never left remote.
- PNG, JPEG, GIF and WebP are copied as they are, their type taken from their magic bytes;
  pixels are never decoded, but of photos that `--image-dpi` reduces ([native_photos.md](native_photos.md)). An SVG file is copied as it is if it is XML an EPUB may hold
  (`XmlWellFormed`: well-formed with namespaces, every prefix bound, qualified names of NCNames,
  namespace names without references or white space other than spaces, XML 1.0 in UTF-8, no
  DOCTYPE identifier but SVG 1.1's, names in ASCII, as expat, Firefox's XML parser, refuses many
  others the fifth edition allows) whose root is an SVG `<svg>`, and is shown only through
  `<img>`, in which reading systems' web engines run no script and load no external resource.
- A file is read once a build however its path is spelled (`a.png`, `./a.png`): an image, or a
  failure, is kept by the key its path resolves to (`ResolveImageSource`).
- An image that cannot be shown displays its alt text and counts in `failedImages`; so does a
  theme logo that cannot be read, as in the PDF.

## Style

One style sheet: the style preset (generic font families, sizes and spacing in `em`), the heading,
link and accent colours, and the Rayo palette (`--rayo-fg`, `-surface`, `-border`, `-muted`) where
a theme sets them; `--black-text` writes greys as the PDF does, also for the `#rrggbb` and `#rgb`
colours of diagram SVGs (named CSS colours in a diagram's own `style` stay). A theme's font faces are embedded
whole only with `--embed-fonts` (font licences often forbid embedding the files), at most 32 MiB
in all, and none when the regular face cannot be (a TrueType collection, a file that cannot be
read): the family would set all text in another face. A theme's `cover` makes `cover.xhtml`. For WCAG 2.1 AA, which DAISY Ace checks: links in
text are underlined (the navigation's and tables of contents' are not), and alert titles take
their bars' colours darkened where those have less than 4.5:1 on the quote's fill, and links in quotes, code and
table heads are the PDF's darker blue. A word wider
than the line is cut, as in the PDF; what tables do is [above](#blocks); code is sized from the text, not
from browsers' smaller default for monospace.

A reading system's night theme must find nothing dark on its black: text and headings in a black have no
colour of their own, whatever has a fill (table heads, marks, quotes, code) has its text colour with it, links are
#2376D1, 4.6:1 on white and on black, formulas `currentColor`, and every image has a white ground, as black lines on
a clear one would vanish. A theme's headings and links are lightened to 4.5:1 on black where the reader says that it
is dark (`prefers-color-scheme`).

PDF only, ignored for EPUB (so one set of batch flags serves both): `--page-size`, the margins,
`--page-numbers`, `--style` (PDF styles differ only in body size, which readers control),
`--compress`, `--fast-images`, `--pdfa`, `--pdfua`, `--embed-source`, a theme's
header and footer bands and logo.

## Limits

| Limit | Value | Past it |
|---|---|---|
| source | 128 MiB of Markdown (as the PDF; a book: the sum of its files) | `SourceTooLarge` |
| chapters | 10,000 | later page breaks are ignored |
| one image | 32 MiB (`kMaxImageBytes`) | alt text |
| all images | 256 MiB | alt text |
| formula SVGs | 64 MiB, a formula as often as it is shown | TeX source as code |
| diagram SVGs | 64 MiB | code |
| media files (images, diagrams, fonts) | 50,000 (with the chapters within the ZIP's 65,000 entries) | alt text, code, TeX source; a font is not embedded |
| embedded fonts | 32 MiB | not embedded |
| output | 1 GiB of entries, counted as chapters and media are written | `OutputTooLarge` (`BuildError` 10, exit 20), writing stops there |

`PdfOptions::cancel` is asked in the block loop, each inline run, image reads, formulas and
diagrams; a cancelled build returns `Cancelled` without bytes.

## API

```cpp
BuildResult BuildEpub(const std::string& markdown, const PdfOptions& options, std::string& epubBytes);
BuildResult BuildBookEpub(const Book& book, const PdfOptions& options, std::string& epubBytes);
```

`PdfOptions` stays the one options type (its PDF-only fields are named above); `BuildResult::pages`
holds the chapter count.

The engine library (`RAYOMD_VIEWER`) also has `BuildEpubEntriesWithSource` (`src/core/epub.h`) for a
viewer that keeps an editor and the EPUB together: `BuildEpubEntries`' entries, and for each top-level
block of the Markdown (of a list, each item) its lines and its markup's place in its chapter. A formula
there is its `<svg>` element without the drawing (`<svg class="mi" ... aria-label="x^2" style="..."/>`):
the viewer sets it from its label. It shows its source where the EPUB's does.

## Command line

- `--format=pdf|epub|docx`. Without it an output named `.pdf`, `.epub` or `.docx` (any case)
  decides, else the build's first format (PDF where built, else EPUB, else DOCX). `--format=X` with
  an output named with another format's extension is exit 2 (`--format=epub, but the output is
  named .pdf`). Any other extension gets the format's appended, as for PDF (`out.txt` becomes
  `out.txt.epub`). Default outputs, folders and batches take the format's extension.
- `--book`'s output is the first argument that ends as a format's file does.
- `--stdin`, `--stdin-batch`, `--batch`, `--serve` and `--serve --json` (a request's `args` may
  hold `--format`) take the format. `--skip-unchanged` takes an EPUB as up to date when it is
  newer than its Markdown and ends in the ZIP end-of-central-directory record.
- `--bench --format=epub` measures EPUB builds; `--doctor` prints `formats=`.
- A format the build does not have: exit 2.

## Build

`RAYOMD_FORMATS` (CMake list, default `pdf;epub;docx;pptx;odt;html;png`) compiles a format's sources only
when it is listed, and defines `RAYOMD_FORMAT_PDF`, `RAYOMD_FORMAT_EPUB` and so on to 0 or 1. The selection
is at compile time, as MinGW's linker keeps unused functions. `epub_xhtml.cpp` is shared with HTML
([native_html.md](native_html.md)). A build without PDF has no `BuildSession`, `--inspect-source` or
`--recover-source`, but still compiles `rayomd_pdf_source.cpp` (SHA-256, UTF-8 checks) and the math units.
CI builds the default and each format alone.
