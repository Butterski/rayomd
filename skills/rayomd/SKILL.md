---
name: rayomd
description: Converts Markdown to PDF, slides (PDF, PowerPoint PPTX), EPUB 3, Word (DOCX), LibreOffice (ODT), HTML or PNG images with the rayomd command-line tool (one small binary, no browser, TeX, Pandoc or Office), with formulas, Mermaid diagrams, highlighted code, tables, tables of contents, page numbers, books of several files, PDF/A and PDF/UA. Use when the user wants a PDF, a slide deck or presentation (also from Marp or Slidev Markdown), an e-book, a Word, PowerPoint or LibreOffice document, a self-contained web page or page images of Markdown the agent wrote or was given (a report, summary, talk, release notes, documentation, a note, a folder of notes or a book).
license: Apache-2.0
compatibility: Needs a shell and the rayomd binary (Linux x64 or Windows x64 release, or the ghcr.io/butterski/rayomd container); network access only to download it.
metadata:
  source: https://github.com/Butterski/rayomd
---

# Markdown to PDF, slides, EPUB, Office documents and HTML with RayoMD

RayoMD reads Markdown and writes the output itself: one export of a short note takes about a
millisecond, the same input and flags give the same bytes, and a document never fails over a
missing image, an unknown TeX command or an unsupported diagram (each degrades to readable text).
Before writing the Markdown, read [references/syntax.md](references/syntax.md) for what renders
and what degrades, and for slides its section on decks.

## 1. Get the binary

```sh
rayomd --version          # prints "rayomd 6.2.1"; on Windows: rayomd.exe --version
```

If it is not on `PATH`, download the release asset for the platform from
https://github.com/Butterski/rayomd/releases and check it against the SHA-256 that GitHub
lists for that asset (`digest` in the releases API, shown on the release page).

| Asset | Platform |
|---|---|
| `rayomd-<version>-linux-x64-static.tar.gz` | Linux x64, no dependency (use this one) |
| `rayomd-<version>-linux-x64-curl.tar.gz` | Linux x64 with glibc and libcurl: HTTP/HTTPS images |
| `rayomd-<version>-linux-x64.tar.gz` | Linux x64 with glibc |
| `rayomd-<version>-windows-x64.zip` | Windows x64, `rayomd.exe` |

Linux (needs `curl`, `python3`, `sha256sum`):

```sh
api=$(curl -fsSL https://api.github.com/repos/Butterski/rayomd/releases/latest)
set -- $(printf '%s' "$api" | python3 -c 'import json,sys
d=json.load(sys.stdin); v=d["tag_name"][1:]; n="rayomd-%s-linux-x64-static.tar.gz" % v
print(v, n, next(a["digest"] for a in d["assets"] if a["name"] == n).split(":")[1])')
v=$1 asset=$2 sum=$3
curl -fLO "https://github.com/Butterski/rayomd/releases/download/v$v/$asset"
echo "$sum  $asset" | sha256sum -c -        # stop if this does not print "OK"
tar -xzf "$asset"
export PATH="$PWD/rayomd-$v-linux-x64-static:$PATH"
rayomd --version
```

Windows (PowerShell):

```powershell
$r = Invoke-RestMethod https://api.github.com/repos/Butterski/rayomd/releases/latest
$v = $r.tag_name.TrimStart('v'); $asset = "rayomd-$v-windows-x64.zip"
$sum = ($r.assets | Where-Object name -eq $asset).digest -replace '^sha256:', ''
Invoke-WebRequest "https://github.com/Butterski/rayomd/releases/download/v$v/$asset" -OutFile $asset
if ((Get-FileHash $asset -Algorithm SHA256).Hash -ne $sum) { throw "SHA-256 mismatch: $asset" }
Expand-Archive $asset -DestinationPath .
$env:PATH = "$PWD\rayomd-$v-windows-x64;$env:PATH"
rayomd.exe --version
```

With Docker and no binary, the container image `ghcr.io/butterski/rayomd` (the static binary,
DejaVu Sans and nothing else; published from the first release whose release notes name it)
takes the same arguments:

```sh
docker run --rm -v "$PWD:/w" -w /w ghcr.io/butterski/rayomd --export report.md report.pdf
```

Paths are inside the container, so keep the Markdown, its images and the PDF under the mounted
folder. If the PDF cannot be written (exit code 12), add `-u "$(id -u):$(id -g)"`. Tags are
`latest` and each version (`ghcr.io/butterski/rayomd:<version>`).

`rayomd --doctor` checks fonts and a test export when something looks wrong; `rayomd --help`
lists every command and option by topic.

## 2. Export

Write the Markdown to a file first and export the file: relative images resolve from the
Markdown file's folder.

```sh
rayomd --export report.md report.pdf
```

The command prints nothing on success and exits 0. `.pdf` is appended to an output name
without it; without an output, the PDF goes beside the Markdown (`report.md` gives
`report.pdf`), and `-` writes it to stdout.

Markdown already in a pipe (no images: with `--stdin` there is no source file to resolve them
from):

```sh
printf '%s\n' "$markdown" | rayomd --stdin report.pdf
```

Several files as one PDF (each from a new page, links between them kept, one outline):

```sh
rayomd --book docs/SUMMARY.md manual.pdf --toc     # files a SUMMARY.md lists (mdBook, GitBook)
rayomd --book chapters manual.pdf --toc            # a folder's .md files by name, README.md first
rayomd --book intro.md usage.md faq.md manual.pdf  # the files given, in that order
```

### Other formats

`rayomd --doctor` prints the formats of a binary: `formats=pdf,epub,docx,pptx,odt,html,png` since
6.1.0, which also brought `--slides`; 6.0.0 has `pdf,epub,docx`. Give `--format=` with the output's
name: a build without the format then stops with exit 2 instead of writing `report.pptx.pdf`.

- `--format=epub`: an EPUB 3 for e-readers (chapters at page breaks, pop-up footnotes, formulas and
  diagrams as SVG images). Page options (paper, margins, page numbers) are ignored.
- `--format=docx`: a document the user will edit in Word or LibreOffice: Word's heading, quote and
  code styles, lists, endnotes (`--footnotes=page`: footnotes), a table of contents Word fills in
  when it updates fields, formulas as Word equations, diagrams and SVG images as pictures; the
  paper, margins, `--page-numbers` and a `--theme`'s font, colours, header, footer and cover apply.
- `--format=odt`: the same for LibreOffice; its formulas are LibreOffice Math's, its table of
  contents has page numbers.
- `--format=html`: one file with its images, diagrams and formulas inside, for a browser, a mail or
  a web server. A book gives one page, or a folder of linked pages when the output is a folder.
- `--format=png`: the PDF's pages, an image each: `report.png` for one page, else `report-001.png`,
  `report-002.png`, … (`--dpi=N`, 36-600, default 144). `--page-size=210mmxauto` gives one long image.

`--pdfa`, `--pdfua`, `--compress` and `--embed-source` are for PDFs and ignored elsewhere.

```sh
rayomd --export report.md report.epub --format=epub --toc
rayomd --export report.md report.docx --format=docx --toc --page-numbers
rayomd --export report.md report.odt --format=odt --toc --page-numbers
rayomd --export report.md report.html --format=html --toc
rayomd --book docs/SUMMARY.md manual.epub --format=epub
rayomd --book docs/SUMMARY.md site --format=html      # site/index.html and a page a file
```

### Slides

A deck is Markdown in Marp's syntax (or Slidev's) with `marp: true` in its front matter and `---`
between the slides ([references/syntax.md](references/syntax.md) has a template). Its PDF has a page
a slide, its PPTX real PowerPoint text, lists, tables, equations and speaker notes, its PNG images
1920 × 1080 a slide:

```sh
rayomd --export talk.md talk.pdf
rayomd --export talk.md talk.pptx --format=pptx
rayomd --export talk.md talk.png --format=png         # talk-001.png, talk-002.png, ...
```

`--slides=marp` or `--slides=slidev` reads a file without `marp: true` as slides; `--no-slides`
prints a deck as a document. A slide with too much on it is drawn smaller until it fits: keep one to
about seven lines or twelve lines of code. Look at the PNGs before handing a deck over.

Options go after the output path, in any order. Style and margin are bare words:

| Ask | Arguments |
|---|---|
| Look | `elegant` (default), `modern`, `tech` |
| Margins | `compact`, `normal` (default), `wide`, `margin=0.75in`, `margin=54pt`, `margin=1.5cm` |
| Table of contents | `--toc`, `--toc-depth=N` (1-6, default 3); or a `[TOC]` paragraph in the text |
| Numbered headings | `--number-headings` (3 levels), `--number-headings=N` (1-6) |
| Page numbers | `--page-numbers` ("N" at the foot of each page; "N / M": `footer-center = {page} / {pages}` in a `--theme` file) |
| Paper | `--page-size=a4` (default), `a3`, `a5`, `letter`, `legal`, each also `-landscape` (`letter-landscape`), or `WIDTHxHEIGHT` in `mm`, `cm`, `in`, `pt` (`150mmx200mm`) |
| One long page for screens | `--page-size=210mmxauto` |
| Chapter per page | `--page-break-before=h1` (`h2`: sections too) |
| Footnotes at the foot of the page | `--footnotes=page` (default: after the text) |
| Numbered figures, tables, equations and links to them (releases after 6.2.1) | no flag: `{#fig:x}` and `@fig:x` in the Markdown, [syntax](references/syntax.md) |
| Archive | `--pdfa` (PDF/A-3b) |
| Accessible, screen readers | `--pdfua` (tagged PDF/UA-1). Releases after 6.2.1 typeset its formulas, with their words as alternate text and their MathML, and have `--pdfua=2` where PDF/UA-2 is asked for (PDF 2.0; with `--pdfa` PDF/A-4). `lang:` in the front matter sets the language |
| Black-and-white printer | `--black-text` |
| Smaller file | `--compress` |
| Obsidian vault note | `--dialect=obsidian`, `--vault=DIR`, `--hide-tags` |
| Code in one colour / Mermaid as code | `--no-highlight` / `--no-diagrams` |
| Images outside the Markdown's folder | `--allow-unsafe-local-images` |
| HTTP/HTTPS images | `--allow-url-images` (Windows, and the Linux `-curl` build) |
| Smaller file with photos (JPEG), for mail (releases after 6.2.1) | `--image-dpi`, or `--image-dpi=N` (96-600 pixels an inch as shown, alone 150); all formats but PNG |
| Company look (font, colours, header, footer, cover) | `--theme=FILE` |
| E-book that reflows (EPUB 3) | `--format=epub` and an output named `.epub` (see above); `--embed-fonts` embeds a theme's font files |
| Word document to edit (DOCX) | `--format=docx` and an output named `.docx` (see above); `--embed-fonts` embeds a theme's TrueType faces |
| LibreOffice document to edit (ODT) | `--format=odt` and an output named `.odt`; `--embed-fonts` as for a DOCX |
| Slides, a presentation | a deck (*Slides*, above) to a `.pdf`, or `--format=pptx` to a `.pptx`; `--slides=marp`, `--slides=slidev`, `--no-slides` |
| Web page (HTML) | `--format=html` and an output named `.html`; for a `--book` also a folder |
| Page images (PNG) | `--format=png` and an output named `.png`; `--dpi=N` |

Examples:

```sh
rayomd --export handbook.md handbook.pdf modern --toc --toc-depth=2 --number-headings --page-numbers
rayomd --export report.md report.pdf --page-size=letter-landscape wide
rayomd --export thesis.md thesis.pdf --footnotes=page --page-break-before=h1
rayomd --export policy.md policy.pdf --pdfa --pdfua --compress
rayomd --export report.md report.pdf --black-text --page-numbers
```

YAML front matter (`title`, `author`, `subject`, `keywords`, `lang`) fills the output's metadata and
is not printed. Persian, Arabic, Hebrew and Urdu are set from the right without a flag; `dir: rtl` there
says so for a document that begins with a Latin word.

### Many documents

For a folder: `rayomd --batch <in-folder> <out-folder> [flags] --report=-` (`--recursive`,
`--skip-unchanged`).

For many exports from one process, `rayomd --serve --json [flags]` reads one JSON request a
line on stdin and answers one JSON line a request, in order, with the fields of the report
below and the request's `id`. It comes with 5.3.0 (5.2.5 and older take `--json` for an output
folder and answer otherwise): its first output line is `{"rayomd":"<version>","protocol":1}`;
use it only when that line comes.

```sh
rayomd --serve --json modern --page-numbers < requests.jsonl
```

Request lines (`input` a Markdown file, or `markdown` text with an optional `source_path`
that its relative images resolve from; `output` required; `args` flags added to the command
line's):

```json
{"id":1,"input":"a.md","output":"a.pdf"}
{"id":2,"markdown":"# Hi\n\n$x^2$","source_path":"notes/hi.md","output":"hi.pdf","args":["--toc"]}
```

A line `quit` or the end of input ends the session.

## 3. Check the result

The exit code says whether the file was written: 0 written; 2 bad arguments; 3 input not
readable or a PDF; 10 and above a build error; 12 output not writable (the message on stderr
says why). A written file can still have degraded parts. A single `--export` says so in
`Warning:` lines on stderr: characters no font has, images that could not be shown (with the
flags that would admit them), and `nothing is named "fig:x"`, a reference without its figure: fix the
name (the JSON record does not count these). For the counts, convert the file through a batch mode with
`--report=-`, which prints one JSON line a document on stdout:

```sh
echo report.md | rayomd --stdin-batch out --report=- --toc --page-numbers
```

```json
{"input":"report.md","output":"out/report.pdf","status":"ok","code":0,"pages":3,"bytes":41234,"ms":0.412,"missing_characters":0,"failed_images":0}
```

`out` is created if needed; the file there, `out/<name>.pdf` (with `--format=epub`
`out/<name>.epub`, whose `pages` counts chapters; `.docx` and `.odt`, whose `pages` is 0, as the
word processor decides the pages; `.pptx`, whose `pages` are its slides; `.html`, 1; with
`--format=png` `output` names the first image and `bytes` counts all), is the one `--export` with
the same flags writes. A one-request `--serve --json` session (see above for which binaries have
it) gives the same record for any output path:

```sh
printf '%s\n' '{"input":"report.md","output":"report.pdf","args":["--toc","--page-numbers"]}' | rayomd --serve --json
```

Check `status` is `"ok"` and `pages` is plausible, then:

- `missing_characters` > 0: characters no font found has a glyph for, printed as a base letter
  or `?`. Install a font that has them (DejaVu Sans or Noto Sans for most alphabets, DejaVu Sans or
  Noto Naskh Arabic for Persian and Arabic, Noto Sans CJK or WenQuanYi Micro Hei for Chinese,
  Japanese and Korean), or set `RAYOMD_FONT` (the text
  font) or `RAYOMD_FALLBACK_FONT` (taken when the text font lacks characters; the document is
  then drawn in it, so it needs Latin too) to a `.ttf`, `.otf` or `.ttc` file, then export
  again. If they are emoji, `--emoji` draws them in colour (PDF and PNG, releases after 6.2.1), with the system's font for
  them: Noto Color Emoji (`fonts-noto-color-emoji` on Debian and Ubuntu), or what `RAYOMD_EMOJI_FONT` names. Else replace
  symbols no font has.
- `failed_images` > 0: images shown as their alt text. A relative path resolves from the
  Markdown file's folder and must stay inside it unless `--allow-unsafe-local-images`; check
  the path and the file's format (PNG, JPEG, SVG; in a PDF also pages of a PDF file). URL images need `--allow-url-images` and a
  build that loads them (Windows, or the Linux `-curl` asset); otherwise download the image
  next to the Markdown and link the local file.
- `status` `"error"`: `error` says why; fix the input or the flags.

## 4. Preview in RayoMD GUI

When the user has [RayoMD GUI](https://github.com/Butterski/rayomd-gui) (the desktop editor
for Linux and Windows) and wants to watch the document:

```sh
rayomd-gui report.md
```

It opens the note beside a live PDF preview. Releases after 1.4.0 reload the file when the
agent rewrites it on disk and the editor holds no unsaved edits, so the preview follows each
rewrite; the PDF to hand over is still made with `rayomd --export`.
