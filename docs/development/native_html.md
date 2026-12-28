# Native HTML output

RayoMD writes **HTML** from the same parse that its PDF renderers draw and its EPUB writer reads: a
document or a book as one page complete in itself, or a book as a folder of linked pages. The text is
the EPUB's (`epub_xhtml.cpp`, its `Builder` with another `Flavour`); what an HTML page has of its own
is in `html_export.cpp`: the document around the text, its style, the place of images, and a site's
pages and their names. A browser lays it out: no fonts are measured, no pages are cut.

This file is the engineering contract for the format. Keep it accurate when the writer, the CLI or
the build change. What the text shows of each Markdown construct is in
[`native_epub.md`](native_epub.md#blocks), the same but for what is named here.

## Guarantees

- **One page takes nothing from elsewhere.** Its style sheet, images, diagrams, formulas and embedded
  fonts are in the file; it has no script, no event handler and no reference to a network address but
  the links the source made. A site takes its files from its own folder only.
- **The same input and options give the same bytes.** No clock and no file time enters a page.
- **Every page is well formed**: each element closed in order, attributes quoted, each id once, and
  everything a `#...` of the page names there. `tests/html_checks.h` holds every page of the core tests
  and the fuzz targets to that, and Python's `html.parser` the command line's (`tests/verify_cli.py`).
- **Hostile input fails closed.** Document text is escaped by `AppendXmlText`, link targets have passed
  `Html::SafeUrl`, SVG files are shown only through `<img>`, where a browser runs no script and loads
  nothing; every limit below shows a fallback or ends the build with an error.
- **PDF, EPUB and DOCX do not change**: the EPUB's bytes are those it had before its body writer
  served HTML.

## The page

```html
<!DOCTYPE html>
<html lang="...">                 the front matter's lang, left out without one
<head> charset, viewport, title, author, description, generator, <style>
<body>
<svg ...><defs>...</defs></svg>   the outlines its formulas use, only with formulas
<header class="cover">            only with a theme's cover: logo, title, subject, author, date
<h1 class="title">, <nav class="toc">   a book's title and table of contents
<main>...</main>
</body>
</html>
```

The title is the front matter's, else the first heading, else the file's name, else "Untitled". The
generator is "RayoMD VERSION" (0.0.0 in the core tests). The file ends in `</html>` and a line feed,
which `--skip-unchanged` takes for a complete page. Void elements are written with `/>`, which HTML
reads as without it.

### Where the text differs from the EPUB's

- **Ids are the anchors other pages link to**: GitHub's for a heading (`HeadingSlug`, a repeated one
  `-1`, `-2`, ...), an HTML id as written, `fn-N` a note and `fnref-N` its first reference. In a book as
  one page the ids of its file N > 1 begin with `N.` (`2.install`), and each file is a
  `<section class="file" id="file.N">`. The page's own ids have a '.', which no heading's anchor has:
  `g.F-C` a glyph, `file.N`. An HTML id that begins as one of those, or holds what an HTML parser would
  change (a tab, a control, bytes that are no UTF-8), is written as `id.N`, as is a note's whose id a
  heading took; links in the document follow it. A heading of no letters or digits (`## !!!`) has an
  `id.N` too, which the table of contents links to, so it takes no other heading's anchor.
- **Links** in the document are `#id`, percent-encoded where a fragment or an attribute needs it, `#`
  the top of the page. A relative target the book has no file for is written as the source has it
  (`AppendExternalUrl`): the page usually lies beside those files. That of a book's file in a subfolder
  is written as from the book's folder (`UrlAboveFolder`: `config.yaml` in `sub/x.md` is
  `sub/config.yaml`, `../LICENSE` is `LICENSE`), with `./` before what would else read as a scheme or a
  host. An EPUB leaves such links out.
- **Page breaks** are `<div class="page-break"></div>`, which breaks the printed page; they start no
  page of their own.
- **Notes** are `<aside role="doc-footnote">` at the end of the document, or of the book's file.
- **Diagrams** are the EPUB's SVG in the text, in `<figure class="diagram" role="img"
  aria-label="SOURCE">`. Mermaid's styles reach it as checked paint values and lengths only
  (`IsPaintValue`, which takes no `url(` anywhere in a value), so it names nothing outside.
- **Formulas** are `<svg class="mi" role="img" aria-label="TEX">` in `currentColor`, sized and set on
  the baseline in `em` as the EPUB's images. A glyph is a `<use>` of an outline the page defines once
  (`MathFormula::EmitSvgUses`, `AppendMathGlyphDefs`): the 20 formulas of `tester.md` and their 68
  outlines take 37 KB, the EPUB's SVG files of them 59 KB. A site's pages define their own glyphs each.
- **Images** of one page are `data:` URIs (with `--image-dpi` photos are reduced first, [native_photos.md](native_photos.md)),
  once for each time they are shown: an `<img>` cannot name
  another's data. A book that shows a large image often is better a site, which stores it once. An
  image with both sizes given keeps their ratio when the page is narrower than it. One among text, as in the
  EPUB, is `<img class="t">` on its line.

## A site

`BuildBookSite`, `--book PATHS... FOLDER --format=html`:

```
index.html     the cover or title, and the table of contents
NAME.html      a page a file of the book, with links to the one before, the index and the next
style.css
img/iN.ext     each image once; fonts/fN.ttf with --embed-fonts
```

A page is named after its file's path in the book's folder without its extension, `-` between folders
and for the characters file systems refuse (`<>:"|?*`, controls), at most 200 bytes of it
(`SitePageNames`). Names are told apart without letter case (`LowerCase`, as Windows and macOS do), and
none is `index`: a repeated one is numbered (`index-1.html`). A file outside the folder gives its last
name. Links between the book's files go to those pages (`name.html#id`); one to another file is
written as from the book's folder, so it holds where the site lies in that folder's place.

The index lists what the book's table of contents lists (`--toc-depth`), parts included, and every
file that has no heading there by its title: each page is reached from it. Without a title of its own a book
goes by its folder's name, or by its first file where that is a README or index. A part has no page. Files
that an earlier site left in the folder stay.

## Style

The EPUB's style sheet (`AppendStyleSheet`: the style preset, a theme's colours and Rayo palette,
`--black-text`'s greys) and after it the page's own rules (`kPageRules`): a column of at most 42 em,
which holds 80 characters of code, white behind it. Code, tables, diagrams and display formulas wider than the
column scroll on their own, with a shadow at the edge they go on past (gradients of the element's
background, no script; a table's head is clear enough to show it), and so does a line with a formula of more
than 20 em. Images narrow to the column and to 80 % of the window's height, a diagram to 0.85 of its size
(`KeepReadable`, a `min-width`), where its labels are 10 to 12 pixels high; from there on it scrolls. At the top
level a diagram or a table wider than the text uses a wide window's margins, up to 72 em.

- **Space**: half a line (0.75 em) between blocks of text and lists, two thirds (1 em) around code, tables,
  quotes, images and diagrams; nothing above a page's first block; the same above and below the text of a
  quote. On a window narrower than 40 em headings are smaller.
- **Tables**: heads stand over their columns' left edge as in the PDF, unless the column is aligned.
  Words stay whole, as the table scrolls. A cell with a word of 24 letters or more, a path or a digest, takes 12 to
  24 em (class `w`) and is broken inside; one of 60 bytes or more takes at least 10 (class `p`); a number with its
  unit in a right-aligned column stays on one line (class `k`, up to 16 bytes). A table that needs more than 44 em of
  its text side by side is in a `<div class="wide">` (`TableWidth`: its columns' longest words in Helvetica's
  widths, and the cells' padding).
- **Text from the right**: a document whose front matter (`dir`, else `lang`), or else whose first letter, runs from the right
  (Hebrew, Arabic, Syriac, Thaana, N'Ko; the rules are [native_rtl.md](native_rtl.md)'s) has `dir="rtl"` on its `<html>`, and a
  heading, paragraph, list, item, quote, table or cell that goes the other way than what it is in, by its text or an HTML `dir`
  attribute, has its own. Lists, quote bars and
  contents turn with it; code (`dir="ltr"`), formulas and diagrams never do. Only then does the page have the rules for it.
- **Formulas** stay on their line with what touches them (`<span class="k">`), short code with a `-` or `/`
  is not broken (`<code class="k">`), nor an option in longer code; the line of an address or a path may end after
  its slashes (`<wbr/>`), where browsers would cut it anywhere.

Printed (`@media print`), a page takes the paper's width less margins of 19 mm; code and tables wrap. A `wide`
table, for which a browser would shrink the whole document, gets smaller letters until its words fit side by side, at
least half the text's size (`AppendWideTables`), and only then are words broken, each column keeping its share of
the paper. Page breaks and a book's files begin new pages, quotes, figures and table rows stay whole, and a site's links
between pages are left out; colours print as they are. There is no dark variant: the page says so
(`color-scheme: light`).

A theme's header and footer fields need pages and do not apply. `--embed-fonts` embeds its font files
whole (`@font-face`, at most 32 MiB in all, none when the regular face cannot be), as in the EPUB.

PDF only, ignored for HTML: `--page-size`, the margins, `--page-numbers`, `--style`, `--compress`,
`--fast-images`, `--pdfa`, `--pdfua`, `--embed-source`; `--footnotes=page` gives the notes after the
text.

## Writing it

The text is written once with five-byte tokens in place of what is not known yet: `\x01` and a
target's index for a link, `\x02` and an image's for its data. `PageText` finds them in one pass, makes
the hrefs and sums the size. A document's body then becomes the page where it lies
(`PageText::WriteInPlace`): its string was given room for one and a half times the Markdown and 12 KB,
and from its end back each piece moves right by the head's size and what the tokens before it grew, a
token's href or image written between. Where that room is short (images) or links shrink the text by more
than the head, and for books, `Join` takes the output's room once, or refuses it, and copies the pieces.
Base64 (`src/common/base64.cpp`, `-O2`) takes 24 bytes a
step with AVX2 where the CPU has it, else three by a table; the core tests hold both to a
byte-at-a-time encoder.

## Limits

| Limit | Value | Past it |
|---|---|---|
| source | 128 MiB of Markdown (a book: the sum of its files) | `SourceTooLarge` |
| one image | 32 MiB (`kMaxImageBytes`) | alt text |
| all images | 256 MiB, each counted once | alt text |
| formula SVG | 64 MiB, each formula counted once | TeX source as code |
| diagram SVG | 64 MiB, each source counted once | code |
| media files | 50,000 | alt text |
| embedded fonts | 32 MiB | not embedded |
| output | 1 GiB, a site's files together; images as base64 | `OutputTooLarge` (`BuildError` 10, exit 20), with nothing reserved or written |

`PdfOptions::cancel` is asked where the EPUB's writer asks it and before each page; a cancelled build
returns `Cancelled` with nothing.

## API

```cpp
BuildResult BuildHtml(const std::string& markdown, const PdfOptions& options, std::string& htmlBytes);
BuildResult BuildBookHtml(const Book& book, const PdfOptions& options, std::string& htmlBytes);
struct OutputFile { std::string name, bytes; };
BuildResult BuildBookSite(const Book& book, const PdfOptions& options, std::vector<OutputFile>& files);
```

`BuildResult::pages` is 1, or the site's pages with its index.

## Command line

- `--format=html`, or an output named `.html` or `.htm`.
- `--book PATHS... out.html` writes one page. The output is the last path before the options, which
  begin at the first `--name` or at the style and margin words before it (`BookOutput`), whatever the
  files before it are named. When it names no format, `--book PATHS... FOLDER --format=html` takes it
  as the site's folder and makes it; an empty name and `-` are refused (exit 2). `--follow-links`
  writes one page.
- `--stdin`, `--stdin-batch`, `--batch`, `--serve` and `--serve --json` take the format;
  `--bench --format=html` measures it.

## Build

`html` in `RAYOMD_FORMATS` compiles `html_export.cpp` (`-Os`), `base64.cpp` (`-O2`) and, with or without
EPUB, `epub_xhtml.cpp`, and defines `RAYOMD_FORMAT_HTML`.

## Validation

- Core check 148 (`tests/html_export_tests.inc`): base64; ids and links, among them ids with quotes and
  ids that meet the page's own; notes, breaks, formulas, diagrams, contents, metadata; text from the right; images,
  also among text, a page past 1 GiB, note embeds, a theme with its cover and font; a book as one page and as a site, relative
  links from its subfolders, page names; cancellation.
- Fuzz target `buildhtml`: BuildPdf's inputs and options as a page, held to `tests/html_checks.h`;
  `buildbook` builds each book as one page and as a site too.
- `tests/verify_cli.py` (`verify_html`): the format by name and flag, a book as a page and a folder,
  standard input and output, batches and `--skip-unchanged`, `--serve --json`, `--bench`.
- By hand before a release: `tester.md`, `README.md` and a site of `docs/development` in a browser, at
  the width of a phone too, and printed.
