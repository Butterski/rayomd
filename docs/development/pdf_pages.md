# Pages of PDF files as images

In a PDF, a page of another PDF file is an image like any other:

```markdown
![Loss over time](loss.pdf)
![The signed offer](offer.pdf#page=3)
![Annex A](annex.pdf#pages=2-9)
```

| Source | Shows |
|---|---|
| `a.pdf` | its first page |
| `a.pdf#page=3` | page 3 |
| `a.pdf#pages=2-9` | pages 2 to 9, each an image |
| `a.pdf#pages=2-` | page 2 to the last |

The path follows the rules of every local image. A page is as large as it is on
paper and is made smaller to fit the text's width and the page's height. The pages of a range are a row, as several
images in one paragraph are: pages as wide as the text stand one below the other, smaller ones side by side, so that
`<img src="talk.pdf#pages=1-12" width="30%">` is an overview of a talk. One page works wherever an image stands on its
own: in lists and quotes, in books, on slides and as a slide's background. A range works in the same places but slides,
which show one page an image: `#pages=` shows its alt text there.

An image whose file or page is not there shows its alt text and is counted in the warning. A range is shown whole or not
at all.

## What is copied

The page becomes a form XObject over the unit square, as an SVG image does (`src/core/pdf_page.cpp`). Its content is
copied, not drawn: text stays text, drawings stay sharp. A content stream is copied as it lies in the file, still
compressed; a page with several has them joined. The box is the page's CropBox, turned by `/Rotate` and scaled by
`/UserUnit`. Pages of one file share their fonts and pictures, a file is read once,
and a page shown at two sizes is copied once.

No operator of a page acts on what stands around it in the document. Every stream of operators, of the page and of the forms,
field pictures, glyphs and patterns it names, is read once: a `q`, `BT`, `BX` or marked content that is left open is closed at
its end, and a `Q`, `ET`, `EX` or `EMC` that closes nothing is blanked, which viewers pass over on a page. Only such a stream
is written anew (`src/core/pdf_operators.cpp`). One doubt stays: where the data of an inline image has an `EI` right behind it
and another, alone, follows later, what lies between is taken for data and left as it is, though a viewer that works out
the length of the image runs it.

What the content names is followed through seven kinds of resources: fonts, XObjects, graphics states, colour spaces,
patterns, shadings and properties. Form fields, stamps and other annotations keep what they look like: their normal
appearances are drawn over the page, but not hidden ones.

Only what painting needs is copied, whatever leads to it. A list names every entry of the format that a page's painting
takes (`kPaintingKeys`), and each value must be what its place holds: under `/Font` a font, under `/XObject` an image or a
form (`PdfPageCopier::Belongs`). So actions, scripts, links, structure, metadata, attachments, streams whose data lies in
another file and PostScript stay out, also under a name the page chose, and also those of a later version of the format.
An entry the format gains for painting must be added to the list; core check 168 holds it to the tables of ISO 32000-1.

The bytes are the same for the same files. Documents without such an image do not run any of this.

## With `--pdfa` and `--pdfua`

A page is shown only when its file's metadata declares PDF/A-1, -2 or -3, and when nothing that is copied breaks a rule
RayoMD can check: every font embedded, no CMYK colours, no LZW or JPEG 2000 streams, no transfer functions, no
interpolated images. `--pdfua` also asks for conformance level A or U, or PDF/UA, which have a Unicode value for every
glyph, and refuses a page that marks parts of itself as artifacts, as these may not stand in a figure. A page whose inline
image some readers would end sooner than others is refused too: what one takes for the image's data the other runs. The
page is a figure with the image's alt text, and the number of the page after it where one image shows several.

`--pdfua=2` asks the same as `--pdfua`; with `--pdfa` it makes PDF/A-4, which takes the same pages.

A file that says it is PDF/A and is not, in a way that only a validator sees, makes a PDF that is not either.

## Limits

- Only PDF output. PNG pages, EPUB, DOCX, PPTX, ODT and HTML show the alt text, with the warning.
- Encrypted files are refused, with a password or without.
- A page with content that may be hidden is refused, as a copy would show it: content of a layer that is off, by itself, in
  a group of layers, by the file's base state or by an automatic state (`/AS`); and any content whose layers have a policy
  of `AllOff` or `AnyOff` or an expression (`/VE`), which are not worked out. Only a picture or form that every viewer
  leaves out for its own `/OC` is left out of the copy too, and the page shown.
- Links inside of a copied page do not work, and form fields cannot be filled in.
- A page with a stream of operators over 64 MiB, unpacked, is refused, as it could not be read whole.
- The copy has no output intent. A page that relies on its file's CMYK profile shows the reader's own colours.
- `--black-text` leaves the colours of a page as it leaves those of a photo, and `--image-dpi` leaves its pictures.
- In Obsidian's dialect `![[annex.pdf]]` stays a link; write `![Annex](annex.pdf)`.
- At most 1,000 pages an image and 20,000 a document by `#pages=`. A file is at most 32 MiB, as every image.
- The files of one document, book or deck share one account: 256 MiB of memory for their values, a second or two of one
  core's work and some for each of their bytes, and copies of twice their bytes and 16 MiB. A file alone may take 16 MiB of
  values and 32 bytes for each of its own, so that a small one leaves enough to the others. What does not fit shows its alt
  text, in the order of the document, the same on every run. Of 68,199 real files the values take 60 KiB at the
  median and 34 MiB at most, and none needs more work or copies than its own bytes bring. The bytes of the files
  themselves are kept while the document is built, as those of its photos, and up to 64 MiB of files of 64 KiB or more, and
  of any size from a URL, for later builds of the process, while the files stay the same; not of a file written to in the two
  seconds before it was read. Documents built at the same time (`--batch`,
  `--serve`) have an account each.

## The reader

`src/core/pdf_read/` is the object layer of [RayoPDF](https://github.com/Butterski/rayopdf) (Apache-2.0, the same authors)
at commit 90736c6, cut to what a copy needs. It reads cross-reference tables and streams, object streams, hybrid files and
updated ones, and repairs damaged files by one scan. `AGENTS.md` tells what was cut and how the two are kept in step.

All that reading costs is charged where it is done (`pdf_read/budget.h`): bytes scanned, parsed and decoded at every stage
of a filter chain, also when a stage fails, entries passed in a search, objects looked at, values kept. So a small file
that makes a reader do the same work again and again ends as soon as a large one that is honest. Nesting is at most 64
deep, a file has at most 1,048,576 pages, and a stream gives at most a thousand times its size. The page tree is walked
only as far as the document shows its pages.

## How it is checked

- Core check 168 (`tests/pdf_pages_tests.inc`): where a page stands, turned and cropped; ranges, in lists, quotes, rows,
  HTML and books; every entry painting needs; what is left out; layers; operators left open; PDF/A and PDF/UA; the other
  formats; files made to be slow or large, each with a limit of time and memory; and many files in one document or book.
- `tests/verify_cli.py`: a page with a script, a launch action, a picture in another file and a way back to the page tree.
- Fuzz target `pdfpage`: any bytes are opened, looked at and copied; the copy opens again and has no action, script,
  address, attachment or other way out.
- By hand, over real files: poppler draws the source's page and the copy, and the pixels are compared; veraPDF validates
  documents with pages of files that declare PDF/A.
