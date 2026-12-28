<a id="readme-top"></a>

<div align="center">

<img src="docs/assets/branding/rayomd.png" alt="RayoMD mascot" width="170">

# RayoMD

**Markdown to PDF, slides, EPUB, DOCX, HTML and more from a single small executable, a short note in under a millisecond.**<br>
No browser. No LaTeX. No Pandoc. No runtime.

<a href="https://github.com/Butterski/rayomd/releases/latest"><img alt="Version: 6.3.0 Figures" src="https://img.shields.io/badge/version-6.3.0%20Figures-informational?style=for-the-badge"></a>
<a href="https://github.com/Butterski/rayomd/releases"><img alt="Downloads" src="https://img.shields.io/github/downloads/Butterski/rayomd/total?style=for-the-badge&color=2ea44f"></a>
<a href="LICENSE"><img alt="License: Apache-2.0" src="https://img.shields.io/badge/license-Apache--2.0-blue.svg?style=for-the-badge"></a>

<a href="https://github.com/Butterski/rayomd/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/Butterski/rayomd/actions/workflows/ci.yml/badge.svg"></a>
<a href="https://github.com/Butterski/rayomd/actions/workflows/hygiene.yml"><img alt="Repository Hygiene" src="https://github.com/Butterski/rayomd/actions/workflows/hygiene.yml/badge.svg"></a>
<a href="https://github.com/Butterski/rayomd/actions/workflows/release.yml"><img alt="Release" src="https://github.com/Butterski/rayomd/actions/workflows/release.yml/badge.svg"></a>
<a href="https://github.com/Butterski/rayomd/actions/workflows/codeql.yml"><img alt="CodeQL" src="https://github.com/Butterski/rayomd/actions/workflows/codeql.yml/badge.svg"></a>
<a href="https://github.com/Butterski/rayomd/actions/workflows/fuzz.yml"><img alt="Fuzz" src="https://github.com/Butterski/rayomd/actions/workflows/fuzz.yml/badge.svg"></a>
<img alt="C++17" src="https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus&logoColor=white">
<img alt="Platforms: Windows and Linux" src="https://img.shields.io/badge/platform-Windows%20%7C%20Linux-2ea44f">
<a href="https://github.com/Butterski/rayomd/stargazers"><img alt="GitHub stars" src="https://img.shields.io/github/stars/Butterski/rayomd?style=social"></a>
<a href="https://cli.masoko.net/tools/rayomd/"><img alt="rayomd on The Terminal Index" src="https://cli.masoko.net/badge/rayomd.svg"></a>

[**Download**](https://github.com/Butterski/rayomd/releases/latest) ·
[Quick start](#quick-start) ·
[Features](#features) ·
[Benchmarks](#performance) ·
[Documentation](https://github.com/Butterski/rayomd/wiki)

</div>

> [!TIP]
> **New in 6.3, Figures:** photos stand [upright](#images), and `--image-dpi` makes a PDF of ten of them
> 1.3 MB instead of 25. A page of another PDF is [an image](#images) too. Figures, tables, equations and
> listings are numbered and [referred to](#captions-and-references) in pandoc-crossref's syntax. The
> formulas of an [accessible PDF](#compression-archiving-and-accessibility-pdf) are typeset and have
> words, and `--pdfua=2` writes PDF/UA-2. Persian, Arabic, Hebrew and Urdu run
> [from the right](#persian-arabic-hebrew-and-urdu) in PDFs, PNGs and slides, and `--emoji` shows
> [emoji in colour](#emoji). 6.2 made every format but PDF [faster](#by-format), 6.1 brought
> [slides](#slides-pdf-pptx-png) (PDF, PPTX), [PNG images](#png-images), [HTML pages](#html-pages) and
> [OpenDocument text](#opendocument-text-odt), 6.0 [EPUB 3](#epub-e-books) and
> [Word documents](#word-documents-docx).

RayoMD reads Markdown once and writes it as a PDF, an EPUB 3, a Word document (DOCX), PowerPoint
slides (PPTX), an OpenDocument text (ODT), an HTML page or PNG images, in its own C++17 code: a
small command-line tool for Linux and Windows, and an exporter you can embed through the
[C++ API](https://github.com/Butterski/rayomd/wiki/C++-API). The output's name picks the format
(`.pdf`, `.epub`, `.docx`, `.pptx`, `.odt`, `.html`, `.png`), or `--format`; one set of flags serves
them all, each format taking what applies to it. The desktop app for Linux and Windows,
[RayoMD GUI](https://github.com/Butterski/rayomd-gui), shows the PDF, the EPUB and the Word document
as you type and lets you write on the Word pages too; it lives in its own repository.

| Format | For | What RayoMD writes | Checked with |
|---|---|---|---|
| **PDF**, the default | reading, printing, archiving | pages it lays out itself, with embedded font subsets, bookmarks and links; PDF/A and tagged PDF/UA on request | veraPDF (PDF/A, PDF/UA) |
| **EPUB 3**: `.epub`, `--format=epub` | e-readers | chapters the reader reflows, a navigation document, pop-up footnotes, formulas and diagrams as SVG | EPUBCheck |
| **DOCX**: `.docx`, `--format=docx` | editing in Word | a document in Word's named styles, with its lists, endnotes, table of contents and equations | the Open XML SDK's validator, LibreOffice |
| **PPTX**: `.pptx`, `--format=pptx` | presenting, editing in PowerPoint | slides of text boxes, lists, tables, pictures and equations, with speaker notes | the Open XML SDK's validator, LibreOffice |
| **ODT**: `.odt`, `--format=odt` | editing in LibreOffice | an OpenDocument text in named styles, with its lists, notes, table of contents and formulas you can edit | the ODF Validator, LibreOffice |
| **HTML**: `.html`, `--format=html` | the web, mail, a browser | one file with its images, diagrams and formulas inside and no script, or a book as a folder of linked pages | Python's HTML parser: elements, ids and links |
| **PNG**: `.png`, `--format=png` | previews, chats, issue trackers | the PDF's pages, or a deck's slides, an image each | poppler's picture of the same PDF, page by page |

## Highlights

<table>
<tr>
<td width="33%" valign="top">

### Fast
A short note in about **0.7 ms**, start to exit, as a PDF, EPUB, DOCX, ODT or HTML page; a
1024×1024 PNG in a PDF in 7 to 11 ms, 2 ms once converted. Batches run on up to 64 threads.

</td>
<td width="33%" valign="top">

### Small
A **1.6 MB** Linux download and a 1.7 MB Windows download. No browser engine, TeX stack or
runtime to install.

</td>
<td width="33%" valign="top">

### Math
A TeX subset **typeset natively**: fractions, roots, sums, matrices; embedded fonts in a PDF, SVG
in an EPUB, Word's own equations in a DOCX. No LaTeX.

</td>
</tr>
<tr>
<td valign="top">

### Code, diagrams and images
Code coloured as on GitHub in **29 languages**; **15 Mermaid** diagram types drawn natively; PNG,
JPEG, SVG as vectors and pages of other PDF files.

</td>
<td valign="top">

### Books, e-books and themes
One PDF, **EPUB 3** or **Word document** from a `SUMMARY.md`, tables of contents, company fonts,
colours, headers and a cover.

</td>
<td valign="top">

### Standards
Tagged **PDF/UA-1** and **PDF/UA-2** for screen readers, formulas in words and MathML,
and **PDF/A** for archives, validated with veraPDF; EPUBs that **EPUBCheck** accepts, DOCXs the **Open XML SDK**'s validator passes.

</td>
</tr>
<tr>
<td valign="top">

### Slides
Decks in **Marp's** or **Slidev's** Markdown in the tools' own themes: a PDF, **PowerPoint** slides
of real text, tables and equations, or images. No browser, no Node.js.

</td>
<td valign="top">

### Web pages
A document as **one HTML file** with everything in it and no script, a book as a folder of linked
pages.

</td>
<td valign="top">

### Office
Named styles, real lists, notes and tables of contents, and formulas you can edit, in Word and in
**LibreOffice**.

</td>
</tr>
</table>

## Quick start

<details open>
<summary><b>Linux</b>: download and run</summary>

```sh
curl -LO https://github.com/Butterski/rayomd/releases/download/v6.3.0/rayomd-6.3.0-linux-x64-static.tar.gz
tar -xzf rayomd-6.3.0-linux-x64-static.tar.gz
./rayomd-6.3.0-linux-x64-static/rayomd --export input.md output.pdf
./rayomd-6.3.0-linux-x64-static/rayomd --export input.md output.docx
./rayomd-6.3.0-linux-x64-static/rayomd --export slides.md slides.pptx
```

</details>

<details>
<summary><b>Windows</b>: the command-line tool, <code>rayomd.exe</code></summary>

Download `rayomd-6.3.0-windows-x64.zip` from
[Releases](https://github.com/Butterski/rayomd/releases/latest) and unpack it. `rayomd.exe`
is the same CLI as on Linux:

```sh
rayomd.exe --export input.md output.pdf
rayomd.exe --export input.md output.docx
rayomd.exe --export slides.md slides.pptx
```

Since 5.0.0, `rayomd.exe` started without arguments prints its usage; up to 4.7.0 it opened a
desktop app, which [RayoMD GUI](https://github.com/Butterski/rayomd-gui) replaces.

</details>

<details>
<summary><b>Build from source</b></summary>

A C and C++17 compiler and CMake; on Linux also a TrueType or OpenType font such as
`fonts-dejavu-core`. On Windows add `-G "MinGW Makefiles"`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
./build/rayomd --doctor
./build/rayomd --export input.md output.pdf
./build/rayomd --export input.md output.docx
./build/rayomd --export slides.md slides.pptx
```

</details>

| Package | Size, 6.3 | For |
|---|---:|---|
| `rayomd-<version>-linux-x64-static.tar.gz` | 1,976 KB | Linux, recommended: no dependency, the fastest start |
| `rayomd-<version>-windows-x64.zip` | 1,707 KB | Windows: every CLI mode in one `rayomd.exe` |
| `rayomd-<version>-linux-x64.tar.gz` | 1,586 KB | Linux: needs only glibc |
| `rayomd-<version>-linux-x64-curl.tar.gz` | 1,588 KB | Linux with HTTP/HTTPS images through libcurl |

> [!NOTE]
> Slides and PPTX, ODT, HTML and PNG output are new in 6.1.0, EPUB and DOCX output in 6.0.0. A version
> without a format takes its extension for a part of the name: 6.0.0 given `out.pptx` writes
> `out.pptx.pdf`.

## Performance

Measured on 2026-12-21 on an AMD Ryzen 5 PRO 4650GE in an Arch Linux container without network:
RayoMD 6.0.0 and the other tools at their current versions, in one session. Each tool converts the
repository's `tester.md` (headings, Unicode text, code, tables, lists, quotes, footnotes and
formulas) as a fresh process, start to exit, median of 20 on four pinned cores; the EPUB and DOCX
tools also convert a book, the 42 pages of RayoMD's wiki (644 KB). 6.2.0 is faster in every format
but PDF, which takes as long: [by format](#by-format).

### Against other tools

#### PDF

```mermaid
%%{init: {"themeVariables": {"xyChart": {"plotColorPalette": "#2ea44f"}}}}%%
xychart-beta
    title "tester.md without images, in ms (lower is better)"
    x-axis ["RayoMD", "glu", "Qt 6", "Pandoc + Typst", "Pandoc + WeasyPrint", "md-to-pdf", "Pandoc + XeLaTeX"]
    y-axis "Milliseconds" 0 --> 2200
    bar [1.38, 67, 72, 238, 927, 1743, 2022]
```

| Tool | Version | Without images | With a 1024×1024 PNG | Peak memory | Installed size¹ | Formulas |
|---|---|---:|---:|---:|---:|---|
| **RayoMD** | 6.0.0 | **1.38 ms** | **7.69 ms** | **3.6 MiB** | **1.7 MiB** | typeset |
| glu | 0.0.65 | 67 ms (48×) | 93 ms (12×) | 38 MiB | 27 MiB | TeX source |
| Qt 6 `QTextDocument` + `QPrinter` | 6.12.1 | 72 ms (52×) | 124 ms (16×) | 38 MiB | 358 MiB | TeX source |
| Pandoc + Typst | 3.15, Typst 0.15.1 | 238 ms (172×) | 272 ms (35×) | 126 MiB² | 213 MiB | typeset |
| Pandoc + WeasyPrint | 3.15, WeasyPrint 70.0 | 927 ms (671×) | 1,202 ms (156×) | 126 MiB² | 488 MiB | MathML text and TeX |
| md-to-pdf | 5.2.5, Chromium 159 | 1,743 ms (1,263×) | 1,832 ms (238×) | 196 MiB² | 1,075 MiB | TeX source |
| Pandoc + XeLaTeX | 3.15, TeX Live 2026 | 2,022 ms (1,465×) | 3,288 ms (428×) | 340 MiB² | 990 MiB | typeset |

On one core RayoMD takes 1.44 ms (11.0 ms with the PNG, which it re-encodes on up to four cores)
and the others 71 ms to 2.2 s. In a running process (`--serve`, `--batch`, `--bench`) each
further export takes **0.15 ms**.

#### EPUB 3

| Tool | Version | Without images | With the PNG | Book of 42 files | Peak memory | Installed size¹ | EPUBCheck 5.4.0 | Formulas |
|---|---|---:|---:|---:|---:|---:|---|---|
| **RayoMD** | 6.0.0 | **2.05 ms** | **2.60 ms** | **14 ms** | **3.8 MiB** | **1.7 MiB** | no messages | SVG, the TeX as alt text |
| mdBook + mdbook-epub | 0.5.4, 0.5.4 | – | – | 56 ms (4.0×) | 12 MiB³ | 26 MiB | book: 4 errors | TeX source |
| Pandoc | 3.15 | 57 ms (28×) | 65 ms (25×) | 1,644 ms (118×) | 128 MiB | 168 MiB | `tester.md`: 2 errors | MathML |
| Calibre `ebook-convert` | 9.19.0 | 754 ms (368×) | 795 ms (306×) | – | 130 MiB | 1,802 MiB | no messages | TeX source |

RayoMD and Pandoc colour code, and only RayoMD draws Mermaid diagrams. mdBook's errors are
task-list checkboxes (`<input>`) and a link to an anchor its EPUB lacks; Pandoc's are a missing
`dc:title` (the document has no title in its front matter) and MathML in the navigation not
declared. In the C locale Calibre also writes the language `C`, which EPUBCheck refuses.

#### DOCX

| Tool | Version | Without images | With the PNG | Book of 42 files | Peak memory | Installed size¹ | Open XML SDK | Formulas |
|---|---|---:|---:|---:|---:|---:|---|---|
| **RayoMD** | 6.0.0 | **1.45 ms** | **2.02 ms** | **14 ms** | **3.3 MiB** | **1.7 MiB** | no errors | Office Math |
| Pandoc | 3.15 | 64 ms (44×) | 72 ms (36×) | 1,119 ms (80×) | 129 MiB | 168 MiB | no errors | Office Math |
| Calibre `ebook-convert` | 9.19.0 | 688 ms (474×) | 710 ms (352×) | – | 99 MiB | 1,802 MiB | 73 errors | TeX source |

RayoMD and Pandoc colour code; Calibre's errors are in its `styles.xml` (elements out of order,
empty attribute values).

#### Slides

RayoMD 6.1.0 on 2026-12-22, on the same four cores in a Debian 12 container: each tool converts
a sample deck in its own Markdown, [`slides_marp.md`](docs/slides_marp.md) (10 slides) or
[`slides_slidev.md`](docs/slides_slidev.md) (16 slides), median of 20 fresh processes.

| Tool | Version | PDF | PPTX | PNG images | Peak memory | A slide of the PPTX is |
|---|---|---:|---:|---:|---:|---|
| **RayoMD**, Marp's deck | 6.1.0 | **6.9 ms** | **4.8 ms** | **23 ms** (1920×1080) | **45 MiB**, PPTX 6.2 | text, tables and equations |
| Marp CLI | 4.5.1, Chromium 156 | 1,935 ms (280×) | 2,814 ms (581×) | 2,255 ms (99×, 1280×720) | 220 MiB² | a picture |
| Pandoc | 3.15 | – | 91 ms (19×) | – | 76 MiB | text in Pandoc's own layout |
| **RayoMD**, Slidev's deck | 6.1.0 | **6.8 ms** | **3.4 ms** | **31 ms** (1920×1080) | **46 MiB**, PPTX 4.1 | text, tables and equations |
| Slidev | 53.5.2, Chromium | 5,302 ms (775×) | 7,761 ms (2,269×) | 6,967 ms (221×, 1960×1104) | 422 MiB² | a picture |

Most of RayoMD's PDF time is the decks' 1024×1024 PNG with transparency: with the image cache, the
default, Marp's deck takes 2.0 ms as a PDF and 3.3 ms as a PPTX from the second export on. Marp CLI
and Slidev start a browser for every export. Method, one-core figures and commands:
[slides, HTML and ODT, 2026-12-22](https://github.com/Butterski/rayomd/wiki/Slides-HTML-and-ODT-Comparison-2026-12-22).

¹ Approximate: the tool's packages and their dependencies beyond a base Arch Linux image; Pandoc
is its 168 MiB release binary. Qt comes with any Qt desktop. ² The largest single process; these
tools run several. ³ The book's; mdBook converts books only.

> [!NOTE]
> The documents are `tester.md` without the five lines that test fallbacks: the remote and
> missing images and a formula with an unknown TeX command. RayoMD shows those as fallback text;
> with them XeLaTeX and glu stop with an error, and Pandoc waits on the network. The imageless one
> also drops the mascot PNG. For a PDF, RayoMD converts the PNG every run (`--no-image-cache`), as
> the others do; an EPUB or a DOCX keeps it as it is. Pandoc reads
> `markdown+tex_math_single_backslash-raw_tex`, Calibre `--formatting-type=markdown`. Qt prints
> through a small harness with an 11 pt font. The tools render different Markdown subsets and
> look different, so this compares time to a finished file, not identical output. Method,
> one-core figures, commands and container:
> [comparison of 2026-12-21](https://github.com/Butterski/rayomd/wiki/Markdown-to-PDF-EPUB-and-DOCX-Comparison-2026-12-21);
> page renders of the PDF tools: [comparison of 2026-10-13](https://github.com/Butterski/rayomd/wiki/Markdown-to-PDF-Comparison-2026-10-13).

### By format

RayoMD 6.2.0 alone on 2026-12-23, each document in every format: a fresh process each, median of
120 on the same four cores, timed by a plain loop (the comparison's harness adds up to 0.08 ms).

| Document | PDF | EPUB | DOCX | ODT | HTML | PPTX | PNG pages, 144 dpi |
|---|---:|---:|---:|---:|---:|---:|---:|
| Short note | 0.62 ms | 0.65 ms | 0.66 ms | 0.69 ms | 0.60 ms | 0.89 ms, 4 slides | 2.7 ms, 2 pages |
| Essay, 10,000 words | 1.05 ms | 1.02 ms | 1.09 ms | 1.04 ms | 0.86 ms | 2.11 ms, 31 slides | 12.6 ms, 19 pages |
| `tester.md`, no images | 1.16 ms | 1.36 ms | 0.88 ms | 1.01 ms | 1.00 ms | 3.06 ms, 2 slides | 4.9 ms, 5 pages |
| `tester.md` with the PNG | 7.10 ms | 1.60 ms | 1.23 ms | 1.29 ms | 1.59 ms | 3.37 ms | 13.4 ms |
| In a running process (`--bench`, `tester.md`) | 0.16 ms | 0.27 ms | 0.16 ms | 0.25 ms | 0.13 ms | 0.75 ms | 1.7 ms |

6.1.0, measured beside it, takes 1.2 to 1.8 times as long for an EPUB, a DOCX, an ODT or a PPTX, 1.7
to 4 times for PNG pages, up to 1.2 times for HTML, and as long for a PDF. 6.3.0 takes as long as 6.2
where a document has none of what it adds: -2 to +3 % on the first three as PDF, EPUB, DOCX and HTML
(2026-12-28). What the new features cost is in
[`performance.md`](docs/development/performance.md#the-five-features-of-630-together-2026-12-26). A PDF converts the PNG and
PNG pages draw it, the others store it as it is; an EPUB writes each formula as an SVG into its text,
and a DOCX also draws a PNG of each diagram for Word before 2019.

Pandoc 3.15 writes the HTML of `tester.md` without images in 79 ms and the ODT in 71 ms, in 129 to
134 MiB of memory; RayoMD needs 2.6.

### Release by release

The big steps of the PDF only: 4.0 rewrote the text path in lower-level code and linked the C++
runtime in; 4.1 and 4.2 replaced zlib with RayoMD's own PNG decoder and encoder, a row at a time
and on up to four cores; 4.3 writes Unicode text in two bytes a character; 4.4 cuts what a fresh
process costs around the export (page faults, `libm.so`, the output write) and the work per word
and per allocation in the export itself. 4.5 and 4.6 add work instead: formulas embed their fonts
(`tester.md`'s PDF grows from 75 to 86 KB) and HTML is read, 1 to 9 % on these documents. 5.1
and 5.2 add Mermaid diagrams, Obsidian notes and their embeds, page footnotes, long pages and
print output, and the rounds after 5.2.2 went into speed: a fresh export of these documents
takes about as long as with 4.6.0 (starting the process is most of it), the essay 11 % less, and
an export in a running process 29 % less (`tester.md`: 0.23 to 0.16 ms). 6.0 adds EPUB and DOCX
output and twelve diagram types, and its PDFs take as long as 5.2.5's, within 4 %. 6.1 writes the
same files, and 6.2 sets tables, quotes and code anew in the time 6.0.0 takes, 8 % less to 3 % more
on nine documents. One-shot export onto an existing PDF, one pinned core, median of 40, the six
releases measured in one session:

| Document | 3.2.0 | 4.0.0 | 4.4.0 | 4.6.0 | 5.2.5 | 6.0.0 |
|---|---:|---:|---:|---:|---:|---:|
| Short note, ASCII | 1.83 ms | 0.98 ms | 0.76 ms | 0.79 ms | 0.78 ms | **0.79 ms** |
| Short note, Polish | 2.88 ms | 1.39 ms | 0.88 ms | 0.90 ms | 0.88 ms | **0.91 ms** |
| Essay, 10,000 words | 2.52 ms | 1.66 ms | 1.31 ms | 1.34 ms | 1.19 ms | **1.21 ms** |
| `tester.md`, no images | 3.34 ms | 1.77 ms | 1.27 ms | 1.37 ms | 1.33 ms | **1.34 ms** |
| README of 4.3.1 (Unicode text) | 4.02 ms, 270 KB | 2.43 ms, 270 KB | 1.75 ms, 221 KB | 1.87 ms, 216 KB | 1.92 ms, 218 KB | **2.16 ms**, 221 KB |
| One 1024×1024 RGBA PNG | 92.8 ms | 30.5 ms | 10.7 ms | 10.8 ms | 10.6 ms | **10.4 ms** |

The README row leaves out the README's two images: since 4.6.0 RayoMD draws them as GitHub shows
them (6.0.0: 15.1 ms with both converted, 3.2 ms from the image cache), where earlier releases
printed the HTML as text. 6.0.0 also draws the README's three XY charts, which 5.2.5 showed as
code.

From 32,768 pixels a converted image is kept in the user cache directory, so its next export, in
any process, takes about 2 ms; `--no-image-cache` turns that off. Text and pixels are the same
from 3.2.0 to 4.4.0; 4.5.0 draws bullets as markers and formulas in embedded fonts, and 4.6.0
renders HTML. The fully static Linux edition starts another 0.2 to 0.3 ms sooner.

Every change is profiled on a real export, rewritten, and kept only if a pinned A/B shows it
faster and the PDF, EPUB and DOCX bytes (for a re-encoded image, the pixels) stay the same, unless
changing them is its purpose.
[`performance.md`](docs/development/performance.md) says how the numbers are taken and lists
what is left in the profiles and what was tried and rejected; what each change gained is in the
wiki's [Performance History](https://github.com/Butterski/rayomd/wiki/Performance-History), and
older reports are in the [benchmark index](https://github.com/Butterski/rayomd/wiki/Benchmarks).

<p align="right"><a href="#readme-top">back to top ↑</a></p>

## Features

Every feature works the same from both command lines and the
[C++ API](https://github.com/Butterski/rayomd/wiki/C++-API), in every format unless its section
says otherwise. What each format makes of them:

| Feature | PDF | EPUB | HTML | DOCX | ODT |
|---|---|---|---|---|---|
| [Markdown](#markdown), [HTML](#html-in-markdown), [Obsidian notes](#obsidian-notes), [code highlighting](#code-highlighting) | ✓ | ✓ | ✓ | ✓ | ✓ |
| Headings | bookmarks | the navigation | GitHub's anchors | Word's navigation pane | the Navigator |
| Footnotes | after the text, or at the foot of the page | pop-up notes | after the text | endnotes, or footnotes | endnotes, or footnotes |
| [Captions and references](#captions-and-references) | numbers, linked | numbers, linked | numbers, linked | numbers, linked | numbers, linked |
| [Emoji](#emoji) | in colour with `--emoji`, searchable | the reader's | the browser's | Word's | LibreOffice's |
| [Persian, Arabic, Hebrew, Urdu](#persian-arabic-hebrew-and-urdu) | from the right, joined and ordered | from the right | from the right | ordered by Word, paragraphs from the left | ordered by LibreOffice, paragraphs from the left |
| [Diagrams](#diagrams) | vector graphics | SVG images | inline SVG | SVG pictures, with a PNG | SVG pictures, with a PNG |
| Math | typeset, fonts embedded | inline SVG | inline SVG | Word equations | LibreOffice Math formulas |
| [Images](#images) | PNG, JPEG, SVG, pages of PDF files | PNG, JPEG, GIF, WebP, SVG | PNG, JPEG, GIF, WebP, SVG | PNG, JPEG, GIF, SVG | PNG, JPEG, GIF, SVG |
| [Page layout](#page-layout): size, margins, page numbers | ✓ | the reader's | the browser's | ✓ | ✓ |
| [Tables of contents](#tables-of-contents) | dot leaders, page numbers | a list of links | a list of links | Word's own table | links, page numbers |
| [Themes](#themes) | all of it | colours, cover, fonts with `--embed-fonts` | colours, cover, fonts with `--embed-fonts` | fonts, colours, header and footer, cover | fonts, colours, header and footer, cover |
| [Books](#books), [batches](#batch-conversion), `--serve`, [`--black-text`](#printing) | ✓ | ✓ | ✓, a book also as a folder | ✓ | ✓ |
| [`--compress`, `--pdfa`, `--pdfua`](#compression-archiving-and-accessibility-pdf), [`--embed-source`](#reversible-pdfs) | ✓ | – | – | – | – |

[PNG images](#png-images) show what the PDF's pages show, except for [pages of PDF files](#images): those
show their alt text. [Slides](#slides-pdf-pptx-png) are a PDF, a PPTX or PNG images.

### Markdown

GitHub-flavoured Markdown as people write it. Headings become bookmarks and `#anchor` targets,
bullets are drawn as a browser draws them (a disc, a circle one level in, then squares), a quote or an
alert is one panel with its lists and code in it, and a table has columns as wide as their content
wants and its header row on every page it reaches. A DOCX, an ODT, an EPUB and a printed HTML page set
a table whose words do not fit side by side in smaller text before they break one:

```markdown
# Report

Text with **bold**, *italic*, ~~strike~~, `code` and a [link](https://example.com).
A bare URL like https://example.com and an address like team@example.com are clickable.

- [x] Task lists
- Nested bullet and numbered lists
  1. like this one

> [!WARNING]
> GitHub alerts: NOTE, TIP, IMPORTANT, WARNING and CAUTION.

| Item | Price |
|:-----|------:|
| Tea  |  2.50 |

A sentence with a footnote.[^1]

[^1]: Set after the text, linked both ways, or with --footnotes=page at the foot of the page.
```

Also reference links (full, collapsed and shortcut), `<…>` autolinks, rules, page breaks
(`\pagebreak`, `\newpage`, `<!-- pagebreak -->`), `<br>`, character references such as
`&copy;`, and hidden HTML comments. A link to a `javascript:`, `vbscript:`, `data:` or `file:`
URL, a drive path (`C:\…`) or a network share (`\\host\share`) keeps its text but is not made
clickable, in Markdown as in HTML. In a PDF, Unicode text uses an embedded subset of a system font
(or the one `RAYOMD_FONT` names, TrueType or OpenType: `.ttf`, `.otf`, `.ttc`) with fallback fonts
for other scripts, Noto Sans CJK first for Chinese, Japanese and Korean; Latin text stays on the
PDF standard fonts, which keeps those files small. The other formats but PNG name their fonts and
leave drawing the text to the reader, the browser, Word or LibreOffice.

Footnotes are set after the text, as GitHub shows them. With `--footnotes=page` each note goes to
the foot of the page of its first reference, as in a book: a line that does not leave room for
its notes moves to the next page with them, a note only other notes refer to goes with the first
of them, and a note too tall for a page stays after the text. In a book, each file's notes stay
on its own pages. An EPUB shows the notes as pop-ups; a DOCX or an ODT makes them endnotes, or with
`--footnotes=page` footnotes.

```sh
rayomd --export thesis.md thesis.pdf --footnotes=page
```

### Captions and references

Figures, tables, equations, listings and sections can have a name, in
[pandoc-crossref](https://lierdakil.github.io/pandoc-crossref/)'s syntax. They are numbered, and `@fig:rig` becomes a
linked "fig. 1", in every format, through the files of a book and on slides:

```markdown
# Method {#sec:method}

[@fig:rig; @fig:flow; @fig:loss] and @tbl:runs show that @eq:mass holds.

![The *test* rig](rig.png){#fig:rig width=60%}

![The flow](flow.png){#fig:flow}

![The loss](loss.png){#fig:loss}

$$ m = \rho V $$ {#eq:mass}

| run | loss |
|-----|------|
| 1   | 0.2  |

: Runs {#tbl:runs}
```

The sentence reads "figs. 1-3 and tbl. 1 show that eq. 1 holds", and "Figure 1: The *test* rig" stands under the picture,
never on another page. Front matter sets the words (`figureTitle: Abbildung`, `figPrefix: [Abb., Abb.]`) and `chapters: true` counts 2.1, 2.2.
RayoMD warns of a name that nothing has and of one given twice. The syntax and its limits are in
[`native_crossref.md`](docs/development/native_crossref.md).

One file with a page of another PDF, a formula, a table, a photo and emoji, in 6.2.1 and in 6.3.0
(`--emoji`):

<img src="docs/assets/demo/figures.png" alt="One Markdown file as a PDF in 6.2.1 and in 6.3.0: a page of another PDF, a formula, a table and a photo, each with its number and references to it, and emoji in colour" width="720">

### HTML in Markdown

Inline HTML as GitHub shows it: `<b>`, `<i>`, `<s>`, `<code>`, `<kbd>`, `<u>`, `<mark>`, `<sup>`
and `<sub>`, `<a href>`, `<q>`, `<br>`, and `<img>` as its alt text. Other tags are removed and
their text kept; `<script>`, `<style>` and the like are left out with their content, and links
follow the same URL rules as Markdown links.

HTML blocks become what they stand for: `align="center"` or `"right"` and `<center>` place the
text, headings and images inside (also Markdown between an opening and a closing `<div>`),
`<img width height>` sizes an image, a paragraph of images shows them side by side, a block
element's `id`, `<a id>` or `<a name>` is a `#link` target, and `<details>`/`<summary>`, `<pre>`,
`<blockquote>`, lists, tables and `<dl>` become their Markdown counterparts. Markdown inside an
HTML block shows as written, as on GitHub.

```markdown
<div align="center">
  <a id="top"></a>
  <img src="logo.png" width="120" alt="Logo"> <img src="badge.png" alt="Badge">

# A centred title

Press <kbd>Ctrl</kbd>+<kbd>C</kbd>, then <mark>paste</mark>: H<sub>2</sub>O, E = mc<sup>2</sup>.
</div>

<p align="right"><a href="#top">back to top</a></p>
```

### Emoji

With `--emoji` a PDF, a PNG image and a slide show emoji in the colours of the system's emoji font, in the size of the text around them:

```markdown
# Release 🎉

✅ shipped, 🚀 fast, [📖 manual](https://example.com), by 👩‍💻 from 🇵🇱

| Feature | State |
|---|---|
| **Export** | ⚠️ beta |
```

```sh
rayomd --export release.md release.pdf --emoji
```

Joined emoji, flags, skin tones and keycaps are one picture each. The text keeps its font, so a Latin document stays small, and an
emoji can be searched and copied as what was written. RayoMD brings no font: it takes Noto Color Emoji (on Debian and Ubuntu
the package `fonts-noto-color-emoji`, on Arch Linux `noto-fonts-emoji`) or on Windows Segoe UI Emoji, or the font `RAYOMD_EMOJI_FONT`
names. Without the option, or
without such a font, ✅ ⚠️ ❌ print as `[OK]` `[!]` `[X]` and most others as `?`. The other formats leave them to the program that shows the
file. Which fonts work, and what is left out, is in [`native_emoji.md`](docs/development/native_emoji.md).

### Persian, Arabic, Hebrew and Urdu

Text from the right is set as it is read, on the pages of a PDF, in PNG images and on slides as in EPUB
and HTML: letters join as the font asks, vowel signs stand where they belong, and English words, numbers,
links and `code` keep their own order inside the sentence (the Unicode Bidirectional Algorithm). A
heading, paragraph, list, quote or table that begins with such a letter stands at the right, with its
bullets, numbers, bar and first column. The document goes by `dir: rtl` or a `lang` such as `fa`, `ar`,
`he` or `ur` in its front matter, else by its first letter, and `dir` on an HTML element sets one block:

```markdown
---
lang: fa
---

# گزارش فصل

این خط فارسی را با English، `code` و عدد ۱۲۳ در یک خط می‌آورد.

1. نخستین مورد
2. مورد دوم با [پیوند](https://example.com)

<p dir="ltr">This paragraph runs from the left, with سلام in it.</p>
```

The text's font draws the letters it has and an installed one the others (DejaVu Sans, Noto Naskh Arabic,
Noto Sans Hebrew, Arial and so on). `RAYOMD_FONT` names one, a Nastaliq font too, whose lines then stand
further apart; Latin letters it lacks are in the system's. A [theme](#themes)'s font draws all text. What the
PDF shows can be searched and copied as it was written. How it works, and what is left out, is in
[`native_rtl.md`](docs/development/native_rtl.md).

### Obsidian notes

`--dialect=obsidian` reads a note as Obsidian shows it: callouts of any of Obsidian's types,
with their own titles, folded or not (both print unfolded) and nested; `==highlights==`;
`%%comments%%`, also over several lines, left out; `[[wiki links]]` to a note (`note.md`), a
heading in it or in this note; and `![[embedded images]]`, sized with `|300` or `|300x200` when
the image has a line of its own. In a book (`--book`), a wiki link finds its note by name
wherever it is. Block ids (`^id` at a line's end) are left out. `--hide-tags` leaves `#tags` out
(not in code, formulas or comments; `#1984` is no tag), each with a space next to it; a line of
tags alone becomes a blank line.

A note embedded on a line of its own, `![[Note]]`, is printed in its place: the whole note
(without its front matter), `![[Note#Heading]]` that heading's section, `![[Note#^id]]` the
paragraph or list item that block id marks. Embedded notes may embed others, 8 deep; their
footnotes and images (from their own folder) come with them, their headings join the table of
contents. A note is found next to the embedding note, then from the vault's top, then by name
anywhere in it; `--vault=DIR` sets the vault (default: the note's folder), and nothing outside it
is read. A cycle, a missing note, the 1,001st embed or past 32 MiB of embedded text stay links,
as do embeds in lists and quotes, and every embed with `--embeds=link` or from stdin.

```markdown
> [!tip]- Before you start
> Read [[Setup#Requirements|the requirements]] and ==back up== the vault. %%draft%%

![[diagram.png|300]]

![[Setup#Requirements]]
```

```sh
rayomd --export note.md note.pdf --dialect=obsidian --vault="$HOME/Notes" --hide-tags
```

### Code highlighting

Fenced code in one of 29 languages is coloured as GitHub's light theme colours it: shell,
console, PowerShell, batch, JavaScript, TypeScript, Python, C, C++, C#, Java, Kotlin, Go, Rust,
Swift, PHP, Ruby, SQL, HTML, XML, CSS, SCSS, JSON, YAML, TOML, INI, Dockerfile and diff.
`--no-highlight` draws every block in one colour.

````markdown
```python
def greet(name):
    return f"Hello, {name}"
```
````

### Diagrams

A ` ```mermaid ` block is drawn as its diagram, laid out by RayoMD itself as vector graphics in
the document's font, with no browser or Node.js: flowcharts (`flowchart`/`graph`, every shape and
link, subgraphs, `classDef` and `style`), sequence diagrams (participants, messages, activations,
notes, loops and other frames, `autonumber`), pie charts, state diagrams (composite states,
choices, forks and joins, notes), class diagrams (members, generics, annotations, relations with
cardinalities, namespaces, notes), ER diagrams (attributes with keys, crow's-foot cardinalities),
XY charts (bars and lines), gantt charts (sections, `after` dependencies, milestones, excluded
days), timelines, quadrant charts (points with their own styles and classes), user journeys
(sections, scores as faces, actors), kanban boards (cards with tickets, assignees and
priorities), packet diagrams (bit fields over rows of 32 bits), mind maps and git graphs
(branches, merges, cherry-picks, tags). A theme's Rayo palette colours them (*Themes*). Other
diagram types, and anything past the limits in
[`native_mermaid.md`](docs/development/native_mermaid.md), show their source as a code block, as
does every block with `--no-diagrams`. An EPUB holds each diagram as an SVG image with its source
as the text alternative, an HTML page as SVG in the page itself, a DOCX, PPTX or ODT as an SVG
picture with a PNG for Office before 2019.

````markdown
```mermaid
flowchart LR
    A[Write Markdown] --> B{Diagrams?}
    B -->|yes| C[Drawn natively]
    B -->|no| D[Code block]
```
````

### Math

A TeX subset typeset natively, with no LaTeX, in text, lists, quotes, headings and table cells,
also in PDF/A. In a PDF the formula fonts are built in (TeX Gyre Termes outlines) and embedded
with the glyphs a document uses, so formulas look the same in every viewer; an EPUB or an HTML page
shows each formula as an SVG of the same layout with its TeX as the text alternative; a DOCX or a
PPTX writes Office Math, which Word and PowerPoint let you edit, and an ODT LibreOffice Math's
formulas. Unknown or malformed input degrades to readable output; see
[`native_math.md`](docs/development/native_math.md).

```markdown
The roots are $x = \frac{-b \pm \sqrt{b^2 - 4ac}}{2a}$.

$$
\sum_{i=1}^{n} i = \frac{n(n+1)}{2}
$$
```

### Images

```markdown
![Revenue by quarter](charts/revenue.svg)
![Team photo](photos/team.jpg)
![Annex A](annex.pdf#pages=2-9)
```

- PNG and JPEG, sized to the page; a missing or unreadable image shows its alt text. An image
  inside a sentence, a list item or a table cell stands there in HTML, EPUB, DOCX and ODT; a PDF,
  its PNG pages and slides read `image: alt`. A warning on standard error counts the images
  that could not be shown and names the flags that would admit them.
- In a PDF, a page of another PDF file is an image too: `annex.pdf` (its first page), `annex.pdf#page=3`,
  `annex.pdf#pages=2-9` or `annex.pdf#pages=2-` (to the last). The page is copied, so its text stays text and its
  drawings sharp; scripts, links and attachments stay out. Other formats, PNG pages too, show the alt text, and so
  does a PDF for encrypted files and hidden layers. On slides it is one page an image. `--pdfa` takes only files that
  declare PDF/A-1, -2 or -3, `--pdfua` those that also declare level A or U, or PDF/UA:
  [`pdf_pages.md`](docs/development/pdf_pages.md).
- An EPUB stores PNG, JPEG, GIF, WebP and SVG files as they are, and an HTML page holds them in
  itself; a DOCX, PPTX or ODT stores PNG, JPEG and GIF as they are, and an SVG with a PNG that
  RayoMD draws of it. Only a photo that is reduced, or turned for a DOCX or an ODT, is written anew.
- A photo stands upright, as its EXIF says, in every format. Up to 6.2.1 a phone's portrait photo mostly lay on its side
  in all but EPUB and HTML.
- `--image-dpi` reduces the JPEG photos of a document to the pixels their places need, 150 an inch or `--image-dpi=N`
  (96 to 600), for mail and for the screen. Nothing moves on the page. Ten photos of 12 megapixels took a
  PDF from 25 to 1.3 MB; reducing them took about 0.3 s on one core, at JPEG quality 85:

  ```sh
  rayomd --export visit.md visit.pdf --image-dpi          # also DOCX, PPTX, ODT, EPUB, HTML
  rayomd --export visit.md visit.docx --image-dpi=220
  ```

  Without the option photos keep all their pixels. PNGs always do. `--dpi` is another thing: the size of PNG pages.
  The details are in [`native_photos.md`](docs/development/native_photos.md).
- In a PDF, a PNG with transparency is re-encoded once: from 32,768 pixels on it is kept in the
  user cache directory (`~/.cache/rayomd/images`, on Windows `%LOCALAPPDATA%\RayoMD\cache\images`;
  at most about 256 MB), so later exports of the same image skip the work. Photos that
  were turned or reduced are kept there too. The output is the same either way; `--no-image-cache` keeps nothing.
- `--fast-images` re-encodes such a PNG faster, for image streams a few percent larger (the
  pixels are the same): a 1024x1024 one about 1 ms sooner on one CPU.

  ```sh
  rayomd --export report.md report.pdf --fast-images
  ```
- In a PDF, SVG is drawn as vectors by RayoMD's own converter (the PNG beside an SVG too): paths,
  shapes, transforms, clipping, linear gradients, opacity, text in the document's font, embedded
  PNG/JPEG, and Illustrator style sheets. Charts from matplotlib, Vega-Lite, Plotly and Graphviz
  draw close to a browser; an SVG that needs scripts or HTML (Mermaid) shows its alt text.
- Local images must lie in the input file's folder unless `--allow-unsafe-local-images`;
  HTTP/HTTPS images load only with `--allow-url-images` (Windows, and the curl Linux build).

### Page layout

For the pages of a PDF, a DOCX or an ODT, and for PNG images; an EPUB leaves pages to its reader, an
HTML page to the browser, and slides have their deck's size.
Styles `elegant` (default), `modern` and `tech`; margins `compact`, `normal`, `wide`,
`margin=0.75in`, `margin=54pt` or `margin=1.5cm` (`in`, `pt`, `cm`, `mm`); page sizes `a4`
(default), `a3`, `a5`, `letter`, `legal`, each also `-landscape`, or any `WIDTHxHEIGHT` in `mm`,
`cm`, `in` or `pt`; page numbers ("N"; "N / M" with a theme's `footer-center = {page} / {pages}`).
A new page (in an EPUB, a new chapter) starts at `\pagebreak`, `\newpage` or `<!-- pagebreak -->`,
at the HTML page breaks other tools are given (`<div style="page-break-after: always"></div>`,
`break-before: page`, `class="page-break"`), and with `--page-break-before=h1` before each chapter
heading (`h2`: and each section).

`--page-size=210mmxauto` (any width and unit) makes one long PDF page for reading on screen: no
page breaks but the explicit ones, each page cut just below its text. Images, diagrams and
formulas are still fitted to a page of the width times √2, and a document longer than 200
inches (about 900 lines) goes on to a second long page. A DOCX or an ODT takes pages of the width
times √2.

```sh
rayomd --export report.md report.pdf modern wide --page-size=letter-landscape --page-numbers
rayomd --export notes.md notes.pdf --page-break-before=h1
rayomd --export notes.md notes-screen.pdf --page-size=210mmxauto
```

### Document metadata

The YAML front matter fills the document's properties (a PDF's document information, an EPUB's
package metadata, an Office document's properties, an HTML page's `<title>` and `<meta>`) and is not
shown. Without a `title` the first heading
is the title; `description` stands in for `subject`; `dir: rtl` or `ltr` is the way the text runs where its
language does not say it. A PDF's Producer names the RayoMD version
that made the file, as in `RayoMD Native Standard PDF` followed by the version.

```yaml
---
title: Quarterly report
author: [Ann Smith, Bob Lee]
subject: Sales in Q3
keywords: [sales, q3]
lang: en-GB
---
```

### Tables of contents

A paragraph `[TOC]` or `[[_TOC_]]` becomes a table of contents linked to the headings: in a PDF
with dot leaders and page numbers, in an EPUB or an HTML page a list of links, in a DOCX Word's own
table, which Word fills in with page numbers when it updates it, in an ODT one with page numbers. `--toc` puts one first, and `--toc-depth=N`
(1 to 6, default 3) sets how many heading levels it lists. `--number-headings` numbers the
headings 1, 1.1, 1.1.1 (to `--number-headings=N` levels, default 3) in the text, the table of
contents and the bookmarks; a document's title heading stays unnumbered, and `#links` keep
working.

```sh
rayomd --export handbook.md handbook.pdf --toc --toc-depth=2 --number-headings
```

### Themes

`--theme=FILE` lays a company look over a style: your TrueType or OpenType font with its bold,
italic and bold italic faces (each optional; headings, bold text and table headers in the bold
one), heading, link and accent colours, a header and footer with placeholders (`{title}`,
`{author}`, `{subject}`, `{date}`, `{page}`, `{pages}`, `{logo}`) and a logo, and a cover page.
Paths are relative to the theme file, and theme fonts and logos are local files: on Windows,
network (UNC, WebDAV, mapped network drive) and device paths are refused. See
[Themes](https://github.com/Butterski/rayomd/wiki/Themes). An EPUB or an HTML page takes a theme's
colours and cover, and its fonts with `--embed-fonts` where their licence allows it; a DOCX or an
ODT its font by name (the files with `--embed-fonts`), colours, header and footer, logo and cover;
slides its font, colours, header and footer, and those of a PDF without a title slide its cover.

The theme's Rayo palette colours diagrams and the document's own parts: `--rayo-*` keys whose
names other Rayo tools share. `--rayo-fg` (body text, list bullets, table cells, diagram labels),
`--rayo-muted` (the header and footer, the cover's subject and date, the contents' dots, secondary
diagram text), `--rayo-surface` (code blocks, inline code, table headers, diagram nodes),
`--rayo-border` (table borders, node borders), `--rayo-line`, `--rayo-surface-alt`, `--rayo-note`,
`--rayo-accent`, `--rayo-critical` and `--rayo-series-1` to `--rayo-series-8` (diagrams: edges,
groups, notes, highlights, critical tasks, pie slices and other series). Quotes, alerts and
highlighted code keep their colours. The palette was inspired by Obsidian's
[Pele](https://github.com/obsidianmd/pele), which themes Mermaid diagrams with CSS variables.

<details>
<summary>Example theme file</summary>

```ini
font = fonts/AcmeSans-Regular.ttf
font-bold = fonts/AcmeSans-Bold.ttf
font-italic = fonts/AcmeSans-Italic.ttf
font-bold-italic = fonts/AcmeSans-BoldItalic.ttf
heading-color = #0B3D91
link-color = #0B6E4F
accent-color = #F2A900
header-left = {logo}
header-right = {title}
footer-left = {author}
footer-right = {date}
logo = acme-logo.svg
cover = yes
--rayo-surface = #EEF3FB
--rayo-border = #0B3D91
--rayo-series-1 = #0B3D91
--rayo-series-2 = #F2A900
```

</details>

### Books

`--book` makes one PDF, EPUB, DOCX, ODT or HTML page of several files (or the PNG images of its
pages): those a `SUMMARY.md` lists (mdBook and GitBook, with parts and nesting), a folder's files by
name with `README.md` first, or the files given. Each starts on a new page (in an EPUB, a new chapter), links between them
(`other.md#heading`) stay links inside the book, the bookmarks nest by part, and `--toc` gives one
table of contents for the whole book. A book's files may total 128 MiB, as much as one document,
and a `SUMMARY.md` lists each file once (another name for it, such as a link, counts as the same
file). The files a `SUMMARY.md` lists or a book folder holds must lie in that folder, also once
links and `..` are resolved, so a book from elsewhere cannot put your other files into its output.

`--follow-links[=N]` makes a book of a note and the notes it links to, N links deep (1 to 6,
default 1): breadth first, in the order of the links, each note once, at most 1,000 notes (the
command says how many it left out). Relative `.md` links count, and with `--dialect=obsidian`
wiki links and embeds, found as embeds are, inside the vault. `--backlinks` ends each file of
any book with "Linked from:" and links to the files that link to it.

```sh
rayomd --book docs/src/SUMMARY.md manual.pdf --toc --page-numbers
rayomd --book docs/src site --format=html       # site/index.html, a page a file
rayomd --export Project.md project.pdf --dialect=obsidian --follow-links=2 --backlinks
```

### Where the output goes

The format is `--format`'s, else the output's extension (`.pdf`, `.epub`, `.docx`, `.pptx`, `.odt`,
`.html` or `.htm`, `.png`, in any letter case), else PDF; a `--format` the name contradicts is an
error. Without an output name, `--export notes.md` writes `notes.pdf` (`notes.epub`, `notes.docx`)
beside the Markdown, also with options in its place; a folder as the output gets the file in it. `-`
writes to standard output for pipes, with `--stdin` too, and never to a terminal. Any other name
gets the format's extension unless it ends in it. PNG images of more than one page are numbered:
`notes.png` becomes `notes-001.png`, `notes-002.png` and so on.

```sh
rayomd --export notes.md --toc                  # notes.pdf
rayomd --export notes.md --format=epub          # notes.epub
rayomd --export notes.md docs/                  # docs/notes.pdf
cat notes.md | rayomd --stdin - --format=docx > notes.docx
```

### EPUB e-books

An output named `.epub`, or `--format=epub`, writes an EPUB 3 that e-readers reflow: chapters
split at page breaks (`--page-break-before=h1` starts one at each chapter heading), a navigation
document of the headings, footnotes as pop-up notes, images as they are, and Mermaid diagrams and
formulas as SVG images whose text alternative is their source. The content flags apply as for a
PDF (`--toc`, `--number-headings`, `--dialect=obsidian`, `--black-text`, a theme's colours and
cover), and `--embed-fonts` adds a theme's font files where their licence allows it. Page size,
margins, styles, `--page-numbers` and a theme's header and footer are the reader's to decide, and
`--compress`, `--pdfa`, `--pdfua` and `--embed-source` are a PDF's: an EPUB ignores them, so one
set of flags serves every format. `--book`, `--batch`, `--stdin`, `--serve`, `--serve --json` and
`--bench` take the format.

The EPUBs of the 359 test documents, in four option profiles, pass EPUBCheck 5.4.0 without an
error or warning, and CI checks `tester.md`'s on every change; [Performance](#performance)
compares the time with Pandoc's, Calibre's and mdBook's. The format's details are in
[`native_epub.md`](docs/development/native_epub.md).

```sh
rayomd --export notes.md notes.epub --toc
rayomd --book docs/SUMMARY.md manual.epub
rayomd --batch notes epub-out --format=epub --recursive
```

### Word documents (DOCX)

An output named `.docx`, or `--format=docx`, writes a Word document in named styles (Heading 1 to
6, Quote, the code and table styles), so Word's navigation pane, outline and style gallery work
on it: lists as Word's numbering, footnotes as Word's endnotes (`--footnotes=page`: footnotes),
the table of contents as Word's TOC field already filled with linked entries (Word offers to
update it and adds the page numbers), links to headings and anchors as bookmarks, code coloured
as on GitHub, tables with a repeating header row, PNG, JPEG, GIF and SVG images at the PDF's size,
and formulas as Word's own equations (Office Math: fractions, sums and integrals, matrices,
accents, delimiters), which Word lets you edit and LibreOffice shows. Mermaid diagrams and SVG
images are written as SVG, which Word 2019 and later draw, with a PNG that RayoMD draws of each
for older readers; from 32,768 pixels that PNG is kept in the user cache directory, as converted
PNGs are for a PDF, so a later export of the same diagram skips the drawing (`--no-image-cache`
keeps nothing). Page size, margins, the style's text size and `--page-numbers` set the page; a
theme gives its font (by name, the files embedded with `--embed-fonts`), colours, header and
footer with page fields and the logo, and a cover page. `--book`, `--batch`, `--stdin`,
`--serve`, `--serve --json` and `--bench` take the format.

Every test document passes the Open XML SDK's validator and opens in LibreOffice, which CI checks
on every change; [Performance](#performance) compares the time with Pandoc's and Calibre's.
`--compress`, `--fast-images`, `--pdfa`, `--pdfua` and `--embed-source` are a PDF's and ignored.
The format's details are in [`native_docx.md`](docs/development/native_docx.md).

```sh
rayomd --export report.md report.docx --toc --number-headings
rayomd --book docs/SUMMARY.md manual.docx
rayomd --batch notes docx-out --format=docx --recursive
```

### Slides (PDF, PPTX, PNG)

A file with `marp: true` in its front matter is a deck: a page a slide as a PDF, a slide a slide as
a PPTX, an image a slide as PNG. `--slides` reads any file so (a PPTX always does), in Marp's or
Slidev's Markdown, whichever it is written in, or the one `--slides=marp` or `--slides=slidev`
names; an ordinary document without `---` rules is divided at its headings of level 1 and 2.
`--no-slides` prints a deck as pages.

RayoMD draws the tools' built-in themes itself, with no browser and no Node.js: Marp's default, gaia
and uncover, Slidev's default and seriph, and their dark looks, in the tools' own sizes, spaces and
table, quote and list styles. A slide with too much on it is made smaller until it fits, a long list
set in columns first. Code, tables, formulas, Mermaid diagrams, alerts, footnotes and links between
slides work as in any document.

- **Marp**: directives for the deck or, with `_`, for one slide (`theme`, `size`, `class`,
  `paginate`, `header`, `footer`, `backgroundColor`, `color`, `headingDivider`, …), backgrounds
  (`![bg left:40%](a.png)`, several side by side), image sizes (`![w:200](a.png)`),
  `<!-- fit -->` headings, and comments as speaker notes.
- **Slidev**: a front matter a slide with its `layout` (`cover`, `center`, `section`, `two-cols`,
  `image-right` and the other built-in ones), `background`, `class` and `zoom`, slots (`::right::`),
  other files' slides (`src: intro.md#2-4`), `<Toc>`, and every step of an animation at once.
- **PPTX**: titles and text in PowerPoint's own placeholders, its lists, tables, page numbers and
  notes, code in its colours, pictures, and equations PowerPoint edits (other programs show a
  picture of them).

Style sheets, theme packages, image filters and Vue components are not read; the contract is
[`native_slides.md`](docs/development/native_slides.md), and for PowerPoint files
[`native_pptx.md`](docs/development/native_pptx.md). A theme (`--theme`) gives slides a company's
font and colours, and its header and footer where the deck sets none.

```markdown
---
marp: true
theme: gaia
paginate: true
footer: Quarterly review
---

<!-- _class: lead -->

# Quarterly review

---

![bg right:40%](charts/revenue.svg)

## Revenue

- Up **12 %** on last year
- Growth $g = \frac{Q_3 - Q_2}{Q_2}$

<!-- Mention the new office. -->
```

```sh
rayomd --export deck.md deck.pdf
rayomd --export deck.md deck.pptx
rayomd --export deck.md deck.png                      # deck-001.png, ... 1920 x 1080 each
rayomd --export talk.md talk.pptx --slides=slidev
```

### OpenDocument text (ODT)

An output named `.odt`, or `--format=odt`, writes an OpenDocument 1.3 text, LibreOffice's own format,
in named styles (Heading 1 to 6, Quotations, Preformatted Text, the table styles), so its Navigator,
outline and style list work on it: lists that keep their numbers around a table inside an item,
footnotes as endnotes (`--footnotes=page`: footnotes), a table of contents whose entries link to
their headings and show their pages, links and anchors as bookmarks, code coloured as on GitHub,
tables with a repeating header row, images at the PDF's size, diagrams and SVG images as SVG with a
PNG beside them. Formulas are embedded MathML with LibreOffice Math's own source beside it: a double
click edits them, and they stand on the text's baseline. Page size, margins, the style's text size,
`--page-numbers` and a theme's font (`--embed-fonts` puts its TrueType files into the document),
colours, header, footer and cover apply as in a DOCX.

The ODF Validator accepts the test documents, and CI converts them with LibreOffice.
`--compress`, `--fast-images`, `--pdfa`, `--pdfua` and `--embed-source` are a PDF's and ignored.
The format's details are in [`native_odt.md`](docs/development/native_odt.md).

```sh
rayomd --export report.md report.odt --toc --page-numbers
rayomd --book docs/SUMMARY.md manual.odt --toc
rayomd --batch notes odt-out --format=odt --recursive
```

### HTML pages

An output named `.html`, or `--format=html`, writes one page complete in itself: its style, images,
Mermaid diagrams and formulas (as SVG) are in the file, it runs no script and loads nothing, so it can
be mailed, archived or opened from a folder. Headings have the anchors GitHub gives them, wide tables,
code and formulas scroll on their own, Arabic and Hebrew run from the right, and printed it breaks pages
where the Markdown does. The content
flags apply as for a PDF (`--toc`, `--number-headings`, `--dialect=obsidian`, `--black-text`, a theme's
colours, cover and, with `--embed-fonts`, fonts); page size, margins and page numbers are the browser's.

`--book` writes one page of all files, or with a folder as its output a site: `index.html` with the
table of contents, a page a file with links to the next, `style.css` and the images once each. Links
between the files stay links between the pages. The format's details are in
[`native_html.md`](docs/development/native_html.md).

```sh
rayomd --export notes.md notes.html --toc
rayomd --book docs/SUMMARY.md manual.html
rayomd --book docs/ site --format=html          # site/index.html, a page a file
```

### PNG images

An output named `.png`, or `--format=png`, draws the pages a PDF of the same options has, or a deck's
slides, an image each: `notes.png` for one page, else `notes-001.png`, `notes-002.png` and so on.
`--dpi=N` (36 to 600, default 144) is the pixels an inch takes: 1920 × 1080 for a slide at 144, 1191 ×
1684 for an A4 page. `--page-size=210mmxauto` makes one image as high as the document, up to 200
inches. RayoMD draws letters, vector graphics and pictures itself, on up to four cores; text in the PDF
standard fonts, which a PDF leaves to its viewer, is drawn in the system's Liberation Sans, Arial or the
closest it has. CI compares every page with poppler's picture of the PDF. The format's details are in
[`native_png.md`](docs/development/native_png.md).

```sh
rayomd --export notes.md notes.png --page-size=210mmxauto
rayomd --export deck.md deck.png --dpi=192            # slides of 2560 x 1440
```

### Batch conversion

`--batch` converts the `.md` and `.markdown` files of a folder on up to 64 threads (6 by
default) and says so when there are none; `--recursive` mirrors its subfolders,
`--skip-unchanged` keeps outputs newer than their Markdown, and `--report` writes one JSON line
per document (`-` for standard output). `--stdin` converts Markdown piped in, `--stdin-batch`
converts the paths piped in, and `--serve` stays running and converts each path it reads,
answering one line per document.

```sh
rayomd --batch docs pdf-out --recursive --skip-unchanged --report=report.jsonl --workers=8
cat notes.md | rayomd --stdin notes.pdf
```

### Front ends: `--serve --json`

`--serve --json` keeps one process running for an editor plugin, an agent tool or a script: each
line in is a JSON request with its own input (a file, or the Markdown text with the file it stands
for), output and export flags; each line out is the request's `--report` record with its `id`.
The first line out is `{"rayomd":"VERSION","protocol":1}`; a bad request gets an error line and
the session goes on. Each file is byte for byte the one `--export` writes with the same flags, in
the format its `output` is named for (`.epub`, `.pptx`, …) or `"--format=…"` in `args` says.

```sh
printf '%s\n' '{"id":"1","input":"notes/a.md","output":"out/a.pdf","args":["--toc","--page-size=a5"]}' \
  '{"id":"2","markdown":"# Title\n\n![logo](logo.png)","source_path":"notes/b.md","output":"out/b.pdf"}' \
  | rayomd --serve --json
```

### Compression, archiving and accessibility (PDF)

- `--compress` writes page content, fonts and CMaps as FlateDecode streams with RayoMD's own
  DEFLATE encoder: text-heavy PDFs come out two to five times smaller.
- `--pdfa` writes PDF/A-3b for archiving: every font embedded (the formula fonts too), an sRGB
  output intent, XMP metadata and a file identifier.
- `--pdfua` writes tagged PDF/UA-1 for screen readers: headings, lists, tables with header
  scope, figures with their alt text, formulas, links and footnotes in reading order, decoration
  marked as artifacts; the language is the front matter's `lang`, else `en`.
- `--pdfua=2` writes PDF/UA-2 and WTPDF 1.0 (accessibility and reuse) in a PDF 2.0 file instead, and
  with `--pdfa` PDF/A-4. PDF/UA-1 is older and better known: take `--pdfua=2` only where PDF/UA-2 is
  asked for.

A tagged formula is typeset, with its MathML attached and its words as alternate text: `$\sqrt{a+b}$` is
"the square root of a plus b, end root". Outside English documents (`lang`) the text is a line of
symbols, `√(a + b)`. No screen reader has been tested with the files yet; what was tested is in
[`native_tagged_pdf.md`](docs/development/native_tagged_pdf.md).

PDF/A and PDF/UA need a TrueType or OpenType font to embed. A file made with `--pdfa` and `--pdfua`
claims both, and every test document passes veraPDF. See
[Archival and Accessible PDFs](https://github.com/Butterski/rayomd/wiki/Archival-and-Accessible-PDFs).

```sh
rayomd --export policy.md policy.pdf --pdfa --pdfua --compress
rayomd --export lecture.md lecture.pdf --pdfua=2
```

### Printing

`--black-text` makes any output for a black-and-white printer: text, links, headings,
code, quote bars and rules come out black, fills (code blocks, table headers, highlights) in light
greys of their colours' luminance, and diagrams in a grey palette, each series (pie slice, bar,
line) a grey of its own. Images, and the emoji of `--emoji`, keep their colours, and
nothing moves: only the colours change.

```sh
rayomd --export report.md report.pdf --black-text --page-numbers
```

### Reversible PDFs

`--embed-source` attaches the exact Markdown to the PDF and `--recover-source` gets it back byte
for byte; `--inspect-source` describes it.

> [!IMPORTANT]
> Embedding is off by default: the file then carries the whole source, including anything not
> shown on the pages. See [Reversible PDFs](https://github.com/Butterski/rayomd/wiki/Reversible-PDFs).

```sh
rayomd --export notes.md notes.pdf --embed-source
rayomd --recover-source notes.pdf recovered.md
```

### Agents

[`skills/rayomd`](skills/rayomd/SKILL.md) is an [Agent Skill](https://agentskills.io/specification)
for agents that write Markdown and have a shell: getting the binary and checking its SHA-256, the
commands for the common asks, checking the result (`pages`, `failed_images`,
`missing_characters`) and what to do when a count is not zero, and in
[`references/syntax.md`](skills/rayomd/references/syntax.md) what renders and what degrades.
Releases also publish a container image, the static binary on `scratch` with DejaVu Sans (about
2.5 MB), for CI jobs and sandboxes; [RayoMD GUI](https://github.com/Butterski/rayomd-gui) shows
the live preview of a note an agent rewrites.

```sh
cp -r skills/rayomd ~/.claude/skills/
docker run --rm -u "$(id -u):$(id -g)" -v "$PWD:/w" ghcr.io/butterski/rayomd --export notes.md notes.pdf
```

### Diagnostics

`--doctor` checks fonts, temporary output and a smoke export, and lists the build's output formats
(`formats=pdf,epub,docx,pptx,odt,html,png`); `--bench` times repeated exports of one document;
`--version` prints the version. `--help` also lists the exit codes and the font variables `RAYOMD_FONT`,
`RAYOMD_FALLBACK_FONT` and `RAYOMD_EMOJI_FONT`; every code is in the
[CLI Reference](https://github.com/Butterski/rayomd/wiki/CLI-Reference).

```sh
rayomd --doctor
rayomd --bench report.md bench-out 200 modern normal
```

<p align="right"><a href="#readme-top">back to top ↑</a></p>

## Boundaries

> [!NOTE]
> RayoMD's renderer is a fast Markdown subset, not a Pandoc clone. When you need the things
> below, use Pandoc, LaTeX or a browser renderer.

It does not promise full CommonMark/Pandoc compatibility, complete LaTeX math (packages,
macros, numbers for formulas without a name), highlighting for every language, citations, filters,
templates, subfigures and lists of figures, paragraphs from the right in DOCX, ODT and PPTX (their programs join
and order the letters), complete SVG (radial gradients and patterns are approximated; markers, filters and masks are not drawn),
all of Mermaid (fifteen of its diagram types are drawn, a subset of each; Mermaid's own layout is not
copied exactly), or HTML/CSS layout (inline styles, classes and style sheets are read only for page
breaks). Missing or unsupported images and malformed math degrade to readable fallbacks instead of
failing the export. By format:

- **PDF**: lines are not justified, nor Arabic letters stretched to fill them (kashida). Under `--pdfua` a theme's cover
  page is tagged as decoration, and a formula with a command RayoMD does not know has its TeX as alternate text.
  Pages copied from PDF files lose their links, and encrypted files are not read.
  Emoji in code, formulas and diagrams are never in colour. Apple's emoji font and OpenType-SVG fonts are not read, and
  Segoe UI Emoji has not been tested.
- **EPUB**: fonts and pages are the reading system's; formulas and diagrams are SVG images, not
  MathML.
- **DOCX**: Word lays the text out, so lines and pages break where Word breaks them, not where the
  PDF does; formulas are Office Math built from their TeX's structure, and a diagram's PNG for
  older readers sets its text in a system font at Helvetica's widths.
- **Slides**: Marp's and Slidev's built-in themes only, drawn from their sizes and colours, not their
  style sheets, in Helvetica or, for seriph, Times; no CSS, animations, or Vue components. A book is never slides, and slides have no
  PDF/UA tags. In a PPTX, text in scripts Arial lacks may break its lines elsewhere.
- **ODT**: the reader lays the text out, so lines and pages break where it breaks them. The frame of
  a formula is measured for LibreOffice; another reader may set the formula in it a little narrower
  or wider. `\hline` and column rules inside of a formula's array are left out.
- **HTML**: one page embeds an image each time it is shown; a large book is better written as a
  folder.
- **PNG**: interlaced PNGs and GIF and WebP pictures show their alt text, as in a PDF on Linux. So do pages
  of PDF files, which only a PDF shows.
- **Photos**: `--image-dpi` reduces JPEGs, not PNGs, nor CMYK files; one in a list or a table's cell gets the pixels the
  text's whole width needs.

The complete matrix is in [Native Markdown Support](https://github.com/Butterski/rayomd/wiki/Native-Markdown-Support).

## Documentation

| Topic | Guide |
|---|---|
| Installation and builds | [Getting Started](https://github.com/Butterski/rayomd/wiki/Getting-Started) |
| Commands, flags and exit codes | [CLI Reference](https://github.com/Butterski/rayomd/wiki/CLI-Reference) |
| Folders, reports, incremental runs | [Batch Conversion](https://github.com/Butterski/rayomd/wiki/Batch-Conversion) |
| One document or site of many files | [Books](https://github.com/Butterski/rayomd/wiki/Books) |
| Decks in Marp's and Slidev's Markdown | [Slides](https://github.com/Butterski/rayomd/wiki/Slides) |
| Fonts, colours, headers, cover pages | [Themes](https://github.com/Butterski/rayomd/wiki/Themes) |
| PDF/A and PDF/UA | [Archival and Accessible PDFs](https://github.com/Butterski/rayomd/wiki/Archival-and-Accessible-PDFs) |
| Supported Markdown subset | [Native Markdown Support](https://github.com/Butterski/rayomd/wiki/Native-Markdown-Support) |
| Exact source recovery and privacy | [Reversible PDFs](https://github.com/Butterski/rayomd/wiki/Reversible-PDFs) |
| Embedding the exporter | [C++ API](https://github.com/Butterski/rayomd/wiki/C++-API) |
| Release assets and dependencies | [Packaging and Releases](https://github.com/Butterski/rayomd/wiki/Packaging-and-Releases) |
| Benchmarks and caveats | [Benchmarks](https://github.com/Butterski/rayomd/wiki/Benchmarks) |
| Regression measurement | [Performance Watcher](https://github.com/Butterski/rayomd/wiki/Performance-Watcher) |

Engineering contracts stay beside the code:
[`performance.md`](docs/development/performance.md),
[`native_math.md`](docs/development/native_math.md),
[`native_tagged_pdf.md`](docs/development/native_tagged_pdf.md),
[`native_mermaid.md`](docs/development/native_mermaid.md),
[`native_slides.md`](docs/development/native_slides.md), [`native_crossref.md`](docs/development/native_crossref.md),
[`native_epub.md`](docs/development/native_epub.md),
[`native_docx.md`](docs/development/native_docx.md),
[`native_pptx.md`](docs/development/native_pptx.md),
[`native_odt.md`](docs/development/native_odt.md),
[`native_html.md`](docs/development/native_html.md),
[`native_png.md`](docs/development/native_png.md),
[`native_photos.md`](docs/development/native_photos.md),
[`pdf_pages.md`](docs/development/pdf_pages.md),
[`reversible_pdf_profile.md`](docs/development/reversible_pdf_profile.md) and
[`arbitrary_pdf_research_decision.md`](docs/development/arbitrary_pdf_research_decision.md).

## Contributing

Read [`AGENTS.md`](AGENTS.md) and [`CONTRIBUTING.md`](CONTRIBUTING.md) first. A change to hot
code comes with before/after measurements and byte-identical output unless changing the output
is its purpose; benchmark claims stay dated and scoped; builds, PDFs and corpora stay out of
the repository.

<a href="https://github.com/Butterski/rayomd/graphs/contributors">
  <img src="https://contrib.rocks/image?repo=Butterski/rayomd" alt="Contributors">
</a>

## Star history

<a href="https://star-history.com/#Butterski/rayomd&Date">
  <img src="https://api.star-history.com/svg?repos=butterski%2Frayomd&type=Date" alt="Star history chart" width="600">
</a>

## License

RayoMD is released under the Apache License 2.0; see [`LICENSE`](LICENSE). [`NOTICE`](NOTICE)
lists the third-party code and the runtime libraries linked into the release binaries.

<p align="right"><a href="#readme-top">back to top ↑</a></p>
