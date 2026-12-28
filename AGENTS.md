# RayoMD Agent Guide

Read this file before changing the project. It records the product goal,
architecture, release hygiene, and benchmark guardrails that are easy to lose
between sessions.

## Product Goal

RayoMD is a tiny native converter of Markdown to PDF, EPUB 3, DOCX, PPTX, ODT, HTML and PNG. The default
value is:

- very small packaged binaries
- fast startup and conversion
- low memory use for normal documents
- no browser, LaTeX, or Pandoc dependency
- a compact cross-platform CLI; the desktop app lives in the separate rayomd-gui repository,
  which embeds the engine through `rayomd::engine`

Treat the native renderer as a fast Markdown subset, not a full Pandoc clone.

## Release Readiness Priorities

- Keep the repository root clean: source entry points, `README.md`, `LICENSE`,
  `CMakeLists.txt`, `CMakePresets.json`, `.editorconfig`, `AGENTS.md`,
  `CONTRIBUTING.md`, `VERSION`, the main smoke document and `skills/` (the Agent Skill)
  belong there.
- Keep source-coupled fixtures, specifications, and decision documents under
  docs/; keep longer user guides, dated reports, benchmark results, and research
  archives in the GitHub wiki. Release benchmark records are not kept in the
  repository.
- Keep generated build trees, generated PDFs, benchmark corpora, local binaries,
  caches, and one-off scratch files out of source.
- Prefer reproducible helper scripts under `scripts/` over ad hoc command blobs.
- Keep README claims accurate, conservative, and easy to reproduce.
- Do not advertise native mode as full CommonMark, Pandoc, LaTeX math, or
  syntax-highlight compatible unless those features are actually implemented.

## Current Feature Surface

Native PDF mode supports the core document features listed in `README.md`,
including headings, paragraphs, lists (with GitHub task lists; bullets are drawn as paths by
depth, `AppendBulletMarker`; an item's text and its other blocks stand on one edge, `RenderItem`, its
bullet, number or checkbox before it, drawn with the first line, `DrawItemMarker`), block quotes and
GitHub alerts (one panel a page behind their blocks, `QuotePanel`: `RenderQuote` draws it before them
and fills in its bottom afterwards; its blocks take the paths of any others with the quote's
`textColors`; `NewPageInQuote`, which `NewPage` reaches through the panel, ends it and goes on), fenced
code blocks (tabs to stops of four characters, `ExpandCodeTabs`; long lines cut at blanks,
`RenderLongCodeLine`), pipe tables (columns by content, `MeasureTableColumns`, or equal where every
cell has one line in equal ones, which only the cells' sizes tell; whose header row repeats on every
page), rule lines, natively typeset math for a TeX subset, inline emphasis
cleanup, clickable Markdown links (also bare URLs, email addresses and shortcut
references), bookmarks and `#anchor` links from headings, HTML comments, `<br>`
and character references, document metadata from the front matter (`/Info` title,
author, subject and keywords, the catalog's `/Lang`; `FrontMatterMetadata` reads
the YAML subset; the `/Producer` names the version, `kStandardProducer`/`kUnicodeProducer`, 0.0.0
in the core tests, which have no `RAYOMD_VERSION`, so their golden digests hold across releases),
opt-in page numbers ("N"; "N / M" is a theme's `{page} / {pages}`), page
sizes (A4 by default, presets, landscape and custom sizes; the renderers' `pageW`/`pageH`, never
constants; one long page,
`--page-size=WIDTHxauto`, `PdfPageSize::autoHeight`: `ResolvePageSize` gives the nominal height,
width × √2, and what sizes content to a page (image, diagram and formula fits, `MaxMathHeight`,
title pages, the cover) reads it as `fitH`; a page lays out on `fullH`, `kMaxPageSide`, from its
top `pageH`, `kLongPageTop` (9,900), down to −4,500, so every coordinate stays under 10,000 and
takes `WriteFixed2`'s fast branch; what tests for room on a fresh page reads `fullH`, and the
bottom limit `textBottom` starts a margin above the page's bottom (`margin + (pageH - fullH)`,
so `margin` bit for bit on fixed sizes, where `fitH` and `fullH` are `pageH`). `NewPage` notes
each finished long page's box bottom (cold `EndLongPage`, a margin below the cursor; `PageBottoms`
is nullptr otherwise): its MediaBox, page number and footer band start there),
standalone local images (PNG, JPEG, SVG drawn as vectors, and pages of PDF files, `a.pdf#page=3`,
`a.pdf#pages=2-9`, `docs/development/pdf_pages.md`), and HTTP/HTTPS
images on Windows or curl-enabled Linux builds with fallback text.
Photos stand upright in every format, as their EXIF says (contract: `docs/development/native_photos.md`): in a PDF and on
PNG pages by a form around the file's own bytes (`ImageRegistry::AsShown`), in a PPTX by the frame (`AppendTurn`), in a DOCX
and an ODT as a turned file, without loss where the edges are whole blocks (`TurnPhoto`). `--image-dpi[=N]` (`PdfOptions::imageDpi`) reduces JPEGs to the
pixels their places need (`PhotoFitter`), all but PNG pages; a picture's place is measured by the size it had
(`PdfImage::shownWidth`, `Picture::width`), so nothing moves. Without a turned JPEG or the option no byte changes: keep new
work on photos behind `PhotoFitter::Reduces` or an orientation.
Inline HTML (`WriteHtmlTag` in `inline_markdown.cpp`, on `html.h`'s `ScanTag`): emphasis,
code and link tags set counters in `RunWriter::html`, which only then (`html.active`) takes the
out-of-line `FlushHtml`/`CloseHtml`; `<u>`/`<ins>` and `<mark>` are `InlineRun::decor`, which
both renderers paint around a run's text (`PaintDecor`; the standard renderer's style bits 32
and 64); `<sup>`/`<sub>` are `InlineMath::Sup`/`Sub` runs that `InlineRuns::scripts` sends to
the general paths, which box them in the `MathPool` like footnote numbers (`PaintScript`), and
that table cells lay out as text. Elements dropped with their content and scripts skip to their
close tag, so each byte is read once. HTML blocks give `Block::align` (2 centre, 3 right take the
cold `RenderAlignedParagraph`/`RenderAlignedHeading`, each line moved by what it leaves; 0 and 1
keep the unchanged renderers), image sizes (`ImageSource::widthHint`/`heightHint`, applied before
the fit to the page by `PlacePicture`) and rows (`ImageSource::row`, `RenderImageRow`: 6 points
apart, one bottom per line, the alt texts joined by " · " when one image cannot be shown), and
`BlockType::Anchor`, a `#id` target where the next block starts (`MarkAnchor`, the renderers'
`ids`). Of `style` and `class` only page breaks are read (`PageBreaks` in `html_blocks.cpp`:
`page-break-*`/`break-*` that force one, the classes `page-break`, `pagebreak`, `new-page`),
as `BlockType::PageBreak` blocks before an element or at its close (`HtmlState::Open::breakAfter`).
`PdfOptions::pageBreakBeforeLevel` (`--page-break-before=hN`) inserts PageBreak blocks before the
top-level headings of those levels and their anchors (`BreakBeforeHeadings`, `contents.cpp`,
before `PlaceContents`); renderers break only a page with something on it.
Footnotes as on GitHub (`[^label]` and `[^label]:` definitions, also in quotes and
list items): numbered by first reference in reading order, drawn as raised link
numbers (one `MathPool` box each, so they take the cold formula paths and the fast
paragraph path stays as it was), and set after the text at 0.85 of the body size,
each note's number linking back. Only `ParseMarkdown(markdown, &footnotes)` reads
them; `footnotes.cpp` holds their numbering, kept out of the parser's translation
unit, where it moved GCC's inlining of the line classifier. A table with a reference
shows its cells as plain text, as one with a formula does. Without definitions the
PDF bytes stay as they are.
`--footnotes=page` (`PdfOptions::footnotes`, `FootnotePlacement::Page`) sets each note at the foot
of the page of its first reference. The steps are one copy for both renderers in `page_notes.cpp`
(`PageNoteCore`, at `-Os`, beside the account `PageNotes`), which sees a renderer through a
`NoteHost` (references to the fields both have, one `NoteCall` dispatch, `PageNoteLayout<R>::Call`,
for what each does its own way); `tiny_pdf.cpp` keeps only that dispatch, the line and row hooks
of the cold paths and `SetNotesAside`: every note is laid out once before the text (`Measure`, in
`footMode`: no page
breaks, the content, links, marks, images and glyph counts it made taken back) for its height and
the notes it refers to; the cold paths that paint references (`RenderMathLines`,
`RenderMathTextLines` with `EnsureNotes`, `RenderMathTable` rows) keep room below the line for its
notes not placed yet (and the 18-point rule), which then wait at the foot (`textBottom`, what
`Ensure` and the tables' bottom tests compare with: `margin` bit for bit outside this mode on fixed
sizes, a margin above a long page's bottom; nested blocks change only `margin` and `textW`,
`Indent`/`RestoreColumn`, so a page has the same top and bottom in them); `NewPage` (through the
`PageNotes::pageEnds` pointer: a direct call put it in a cycle with the paint paths and moved GCC's
inlining of `MarkHeading`), the end of
a document and of each book file paint them (`Paint`). The measuring layout writes into the
stash (`PageNotes::content`, kept by the thread from export to export, and `FootStash`'s links,
headings and anchors, swapped for the renderer's while it runs; one `PageNotes::Info` a note holds
its height, state and where its layout ended). A note whose blocks after its first paragraph refer
to no note (`MayCut`) is measured with its bottom at `PageNoteBase::cut`, half a page below where
it is too tall for a page: once a page would end there below it, `Break` sets `stop`, at which
`NoteHost::cancel` (the build's `g_cancel`) points meanwhile, so `BuildCancelled` ends its blocks
and a note of many pages, which the end section lays out again, is not laid out whole twice; the
half page is more than the room any layout keeps without filling it, so nothing changes in a note
that fits. `Paint` replays a note from the stash (`ReplayNote`)
under one `cm` translation, its links, marks and references moved by as much, instead
of laying it out again; only under PDF/UA and for a note whose layout changed the images is it laid
out a second time (`PageNotes::Replayed`), and only then is the renderer set aside (`FootScope`:
its shared buffers traded with `FootBuffers` by `SwapFootBuffers`, so a paragraph or table row
broken by the page goes on; the paragraph and table runs trade places with the thread's
`KeptBuffer` slots, which the renderer emptied when it started, as a second destructor of those
types moved GCC's inlining of the renderers' destructors). A note
only notes refer to (`Footnotes::referenced`) goes with the first that does, at most 8 deep; a
cluster too tall for a page with its line stays in the end section, which then holds only such
notes. Under PDF/UA a foot note is a Note of the Document opened over the open elements
(`StructTree::BeginUnder`/`EndUnder`, which keep the flow's label, table and artifact state),
painted before `PageBreak`, so its MCIDs are its page's. End placement keeps the code path and the
bytes it had.
Captions and cross-references (`{#fig:x}`, `@fig:x`, pandoc-crossref's syntax; contract:
`docs/development/native_crossref.md`): `CrossReference` (`crossref.cpp`) numbers the named blocks after the parse and writes
captions, anchors and links as ordinary blocks and Markdown, for all formats; `CrossReferenceBook` in `ParseBookFiles`, one
count through the files; `CrossReferenceSlides` before `DivideDeck`. What a name looks like is `label.h`'s alone. The parser notes
that a block has one (`NoteText` and the functions after it, into `Footnotes::named`), so that a document without names pays
a few instructions a paragraph and no walk: a new place that makes a paragraph or an item calls `NoteText`. The renderers know its anchors by
`Block::number` (`kCaptionedAnchor`, `kNamedAnchor`): `LeadRoom::ReserveNamed` keeps a caption with its picture. A
`BuildSession` parses and lays out such a document whole (`ParseInSession`).
Fenced code whose info string names a language GitHub knows (29 lexers: shell and
console, PowerShell, batch, JavaScript and TypeScript, Python, C, C++, C#, Java, Kotlin,
Go, Rust, Swift, PHP, Ruby, SQL, HTML and XML, CSS and SCSS, JSON, YAML, TOML, INI,
Dockerfile, diff) is drawn in the colours of GitHub's light theme; `--no-highlight`
(`PdfOptions::highlightCode`) and blocks in no known language keep the one-colour path
and its bytes. The lexers in `highlight.cpp` read every byte once in one forward pass;
every rule is bounded, so time stays linear for any input. Keep it that way: a new rule
that scans ahead must stop at the end of its line or mark what it scanned, never rescan.
A ```` ```mermaid ```` fence (`Block::codeLanguage == kMermaidCode`, set by the parser's
`FenceLanguage`) is drawn as its diagram: `RenderCode` asks `RenderDiagram` first, which takes it
through `ImageRegistry::AddDiagram` (`Mermaid::ToSvg` with the renderer's `SvgHost`, a theme's
accent colour, then `ConvertSvgImage`) and draws the form centred as an image, a Figure under
PDF/UA with the source as its alt text. With `--no-diagrams` (`PdfOptions::diagrams`), or for a
type, syntax or size the module refuses, the block takes the one-colour code path with the bytes
of a fence without a language; documents without such fences are unchanged. A drawn diagram is
kept for the process (`diagram_cache.cpp`, at most 16 MiB) by its renderer's fonts (their
`TtfFont::loadId`), palette and source, with the text runs its form shows: a later build, such as
the GUI's preview on every edit, takes the form and replays the runs into its own glyph sets
(`CidText`), so the PDF is the one an uncached build makes (`Mermaid::Layouts` counts the
layouts for the tests). Its containers live in that unit: inside `tiny_pdf.cpp` they changed what
GCC inlined into `PdfObjects::BuildInto`, moving `WrapAsciiInline` 144 bytes and essay.md 2 to 4 %
slower at equal instructions.
A table of contents comes at the first paragraph `[TOC]` or `[[_TOC_]]` (later ones draw
nothing), or with `--toc` (`PdfOptions::toc`) first or after a title heading; it lists
the top-level headings to `--toc-depth` levels, without a document's only level-1 heading
when that comes first and without headings of footnote references alone. The renderers
lay out its entries in the flow and link them to the headings; the builder adds the page
numbers and the dot leaders afterwards as a content stream of each table page's own,
beside a theme's header and footer, so one layout pass suffices. A TOC entry finds its
heading by the address of the heading's text, which `HeadingMark::text` keeps.
Formulas in an entry are typeset as in the heading (`RenderContentsFormulas`),
the bookmarks and the title show them as text (`PlainHeading`, `math_plain.h`).
`--number-headings[=N]` (`PdfOptions::numberHeadings`) numbers the headings of the top level as
the table would list them (`NumberHeadings`, `NumberBookHeadings` in `contents.cpp`: a side table
of numbers by the heading's text address, never written into `Block::text`); the renderers draw
a numbered heading through `RenderAlignedHeading` with the number before the text, its mark
keeping the text alone so anchors and titles do not change, the table's entries carry the number
(`NumberContents`) and the bookmarks a numbered copy of the marks (`NumberedHeadings`).
Obsidian's Markdown (`--dialect=obsidian`, `PdfOptions::dialect`; `dialect_rewrite.cpp`, at `-O2`):
`BuildPdf` and `BuildBookPdf` keep the dialect for their thread (`DialectScope`), and
`ParseMarkdown` then turns Obsidian's syntax into RayoMD's before it parses
(`ObsidianToCommonMark`: one pass, every line kept where it was for the source map, fences,
code spans, formulas and the front matter left alone; each opener's search is cached per line, so
text of unclosed openers stays linear). The pass changes only lines with "[[", "==" or "%%" (or in
a comment): it jumps between those pairs (`FindSyntaxPair`, SSE2) and copies the text between
them in runs, reading the other lines only for the fences and formulas they open; within a line
it skips to the next byte that can start syntax (`NextSyntaxByte`). A document without a pair is
parsed as it is. Keep it so: a preview builds the note on every edit, and a byte-at-a-time pass
at `-Os` made README.md 32 % slower to build in this dialect, now 2 %. Highlights become
`<mark>`, comments go, wiki links become links to `note.md#heading` and so pass `Html::SafeUrl` as
any Markdown link, embeds Markdown images
or a sized `<img>`. Callouts are the parser's (`TakeCallout`): `Block::alert` 1 to 7 picks the bar
colour, `Block::text` holds the title, which the renderers draw (`RenderCallout`); GitHub alerts
keep an empty `text`. In a book `BookTargets::FileByName` resolves a link by the note's name. The
GitHub dialect never runs any of it: its bytes stay as they are. The pass also leaves out Obsidian's
block ids (` ^id` ending a line, `^id` alone): `FindSyntaxPair` takes a `^` after a blank or a line
start as a pair, so a note without one keeps the fast path.
Note embeds (`embeds.cpp`, `vault.cpp`, both `-Os`): under the dialect, with a `sourcePath` and
without `PdfOptions::embedsAsLinks` (`--embeds=link`), a line `![[note]]` from the first column at
the top level prints the note (`#heading` its section, `#^id` its block). `BuildPdf` tests
`MayEmbedNotes` (the dialect, then one `find("![[")`) and only then `BuildWithEmbeds` (cold):
`ResolveEmbeds` reads the notes through a `Vault` (root `PdfOptions::vaultRoot`, else the note's
folder, canonical; relative to the note, to the root, then by name in an index built once, at
most 20,000 entries and 32 levels; on Windows no reparse point below the root,
`DirectPathHasLink`), at most 1,000 embeds, 8 deep, 32 MiB, cycles by path and file identity,
each entry's footnote labels suffixed `~eN`; the fonts are chosen on all of the text
(`EmbedSet::all`, also for `GuessFallbackFont`). Paths are UTF-8 strings throughout (normalized in
place, `Normalize`, only when a name has a "." or empty component); on Linux a candidate is one
`openat2` beneath the root's descriptor (opened on the first note not in the cache), and a note
read costs that, an `fstat`, one `read` into the string kept and a `close`; each folder and name is
looked up once a build, and the name index is one `readdir` walk (`Walk`) into a single string
buffer, ordered by an 8-byte key of each name. What a vault read is kept for the process (`Kept` in
`vault.cpp`: notes as `shared_ptr<const std::string>`, at most `kMaxNoteCacheBytes` (64 MiB) and
4,096 notes, least recently used out first; the name indexes of the last four roots; resolved
roots), so a preview, `--serve` or a batch builds the same note again for one `stat` a note (one
`GetFileAttributesExW` on Windows): size, last write and status change to the nanosecond, device and
inode must be as they were, a note written within `SetNoteSettleTime` (2 s) of its read is never
kept, and only what `Check` accepted (beneath the root, through no link) enters; an index is kept
with the identity of every folder it read and every link's target, each checked by one `stat`.
Keep new caching of files on this rule: a file that changed, moved or became a link out of the
vault must be read again on the next build (`CheckNoteCache`). The parse does
not change for any other document: `ParseObsidian` takes the rewrite from `RewriteDocument`, which
in a build in an `EmbedScope` first turns the document's embed lines into `<!---->` (a comment ends
the block before it and gives none; the rewrite leaves it, so it turns no embed into a link), and
`ParseWithFootnotes` (footnotes.cpp) hands that build to `ParseWithEmbeds`, which splices each
entry's blocks after the parse at the first block past its line, stamped with that line
(`SpliceEmbeds`). A test for embeds in `ParseObsidian` (+0.35 % instructions on notes.md) or
`ParseMarkdownImpl`, or a field in `ImageSource`, moved what GCC inlined into `ParseMarkdownImpl`:
images of an entry take its folder from a side table by address (`EmbedImageBase`), which
`LocalImagePolicy` resolves inside the root; with a vault, local images may lie anywhere in it.
Books of linked notes (`--follow-links[=N]`, `RayoMd::Book::ReadLinkedBook` in `book.cpp`):
breadth first through the same `Vault`, at most 1,000 notes and `kMaxBookBytes`;
`PdfOptions::backlinks` makes `BuildBookPdf` append "Linked from:" paragraphs (`AddBacklinks`),
whose links resolve as any book link (`BookFileOfLink`, shared with `BookTargets`).
`PdfOptions::hideTags` (`--hide-tags`, Obsidian's dialect only; `DialectScope` keeps it for the
thread, `HiddenTags()`) drops Obsidian's `#tags` before that pass (`HideTags`, `TagHider` in
`dialect_rewrite.cpp`: a note with no possible tag, a '#' at a line's start or after a blank with
a tag's bytes after it (`NextTag`), is read once by `memchr` and left as it is; else lines read up
to the last possible tag, a line of text from the first column without further reading, only those
with a possible tag or "%%" scanned, fences, display formulas, indented code, code spans, formulas,
comments, wiki links and the front matter left alone; a tag goes with one space next to it and a
line keeps its place; the text without tags is written into `RewriteObsidian`'s `out`, which the
pair-gated pass then reads). Without the flag `RewriteObsidian` only asks `HiddenTags()`, and the
pair-gated pass is as it was.
Print output (`--black-text`, `PdfOptions::blackText`): after layout and before
`CompressPageContents`, both builders hand the page content, a theme's bands and cover and the
table of contents' overlays to `Internal::PrintColors` (`print_colors.cpp`), as `WritePageNumbers`
the page numbers' operators; every `rg`/`RG`/`g`/`G` becomes the grey of its luminance (black
below 0.5) over the same bytes, padded with spaces, so no offset or length moves. Diagrams take
`Mermaid::kPrintPalette` (the cache keys on the palette) and their form's colours the same pass;
images keep theirs. A new paint needs nothing: its colour operator is rewritten with the rest.
Without the flag nothing runs and the bytes stay as they are.
Emoji in colour (contract: `docs/development/native_emoji.md`; `--emoji`, `PdfOptions::emoji`, off by default) in PDF, PNG and slides:
without the option one test a build (`InColor`), and the bytes and instructions of a build that knows nothing of them; keep it so. With it
`BuildWithEmoji` builds a document that has some (`HasEmoji`) with each written as a mark that is a formula to the parser (`kEmojiMark`,
in dollar signs) and a box to the renderers (`MathFormula::Picture`, `InlinePictures`), filled with a glyph of a Type 3 font
(`AddEmojiFonts`) or a tile of a PNG page. `CurrentEmoji` is the set of the build. A mark must never be read on a page: each is
accounted for (`EmojiSet::Settle`), text painted and addresses are searched (`NoteEmojiText`), and the document is built again without
those that found no box. A new place that shows source text needs nothing. One that hands text over before the build has ended (a page,
a callback) must ask `EmojiWhole` first. A table with emoji alone has `hasMath` false and its cells' Markdown; `HasBoxes` sends it to
`RenderMathTable` all the same, whose cells then go through `PaintMarkdownLine`, as the lines of paragraphs with formulas do.
Text from the right (Persian, Arabic, Hebrew, Urdu; contract: `docs/development/native_rtl.md`) in PDF, PNG and slides:
nothing of it runs in a document without such a letter. The first one painted stops the layout (`UsedCidSet::fromRight`,
`NeedsRight`), and `BuildUnicodePdfBytes` lays the document out again with a `RightLayout`, for which the Unicode renderer's
`rtl` stands. Its text becomes codes, one for each character, that wrap, measure and paint as any others (`RightText`): paragraphs
in `WrapRightInline`, the general path in `ShapeSpans` and `OrderSpans`, plain lines in `WrapRightLines`, code in `RenderRightCode`.
A block from the right is laid out as if on the left in the mirrored column (`Turn`), and each paint call puts what it paints on the
page's other side (`PlaceOf`): a new paint call must take its x through `PlaceOf` with its width where `special` is not 0,
and a new layout state that depends on the way of a block goes into `RightLayout`. A test of `rtl` belongs outside the hot
paint and wrap functions, or into the byte `special` they test already (`tags` and mirroring in one). Which way a block runs is
`text_way.h`'s for every format: no second rule. References to joiners and direction marks (`&zwnj;`, `&lrm;`) stay in text near
such letters only (`DropsReference`), so other documents keep their bytes.
Books (`--book`, `BuildBookPdf`) make one PDF of the files a SUMMARY.md lists (mdBook,
GitBook), of a folder, or of the files given. Each file is parsed on its own (its link
definitions, footnotes and heading anchors are its own) and begins on a new page, so the
page of a link, a heading mark or a note mark tells its file: `BookTargets` resolves
`#fragment` within the file and `b.md#fragment` across files with no file field on the
renderers' structures. Single documents pass `book == nullptr` through the builders and
must keep their bytes; book-only work stays in `RAYOMD_COLD` code and `book.cpp`.
The files a SUMMARY.md lists or a book folder holds must lie in that folder once links and
`..` are resolved (`ChapterReader`'s root; `GetFinalPathNameByHandleW` on Windows, whose
standard library resolves no link): a book from elsewhere must not put the reader's files into
its PDF. Files named on the command line are the user's choice and are not confined.
Opt-in compression (`--compress`, `PdfOptions::compress`) writes page content, the
font program and both CMaps as FlateDecode where that makes the file smaller, with
RayoMD's own DEFLATE encoder; never the XMP metadata or an embedded source, which
the reversible profile reads uncompressed. Without it the PDF bytes stay as they
are.
Company themes (`--theme=FILE`, `PdfOptions::theme`): a TrueType or OpenType font for all
text (no fallback font then), with optional bold, italic and bold italic faces (`/F2`, `/F4`,
`/F5`; the Unicode renderer's `faces`, `ChooseFace`): with any of them `multiFace` is set,
paragraphs take the general `WrapStyled` path, and every width and paint of styled text goes
through `SpanFont`/`PaintSpanText`, so measure and paint use the same face; without them every
one of those calls is `font`/`PaintText` as before. Heading, link and accent colours (the renderers'
`headingColor`/`linkColor`/`ruleColor`/`plainQuoteBar`, from `ThemePalette`, never
literals), header and footer fields with placeholders and a logo (one overlay stream
per page, like the page numbers, whose glyphs join the subset before it is cut), and a
cover page before the first page. Without a theme the PDF bytes stay as they are.
The Rayo palette (`--rayo-*` theme keys, `PdfTheme::palette`; the names other Rayo projects
share, inspired by Obsidian's Pele) colours diagrams (`Mermaid::PaletteFor`) and the document's
own parts: the renderers read body text, inline code, code and table fills, cell borders and
bullets from `DocumentColors` (`ThemePalette::document`), which is `kStyleDocumentColors`, the
style's literals, unless the theme sets `--rayo-fg`, `-surface`, `-border` or `-muted`. A new
paint of a part those keys colour reads its colour there, never a literal; a cell border's stroke
travels with its row (`CellBorderText::stroke`) so no cell tests the theme.
PDF/A-3b (`--pdfa`, `PdfOptions::pdfa`) takes the Unicode renderer for all text, as
every font must be embedded: page numbers become a footer band in the document's
font, formulas are typeset in the embedded formula fonts as in any export, and without
a TrueType or OpenType font the export fails
(`PdfaFontUnavailable`) instead of falling back to the standard fonts. It adds an
sRGB output intent, XMP metadata that tells what the Info dictionary does
(`PdfaText` makes both hold the same text), a trailer `/ID` and `/F 4` on links,
and stays PDF 1.7 with an embedded source. Check changes with veraPDF
(`verapdf -f 3b`). Without it the PDF bytes stay as they are.
`PdfOptions::pdfua` (`--pdfua`) writes tagged PDF/UA-1: the fonts as with `pdfa`, formulas
typeset, each a `Formula` with its words and MathML, and a structure
tree (`src/core/tagged.h`) that the Unicode renderer fills as it
paints. Every paint of that renderer goes through it: `PaintText` and `DrawImage` mark
content of the open element, `DrawRect`, `DrawStrokeRect` and rules mark artifacts, and
every block opens its element. A new paint call in the Unicode renderer must do the same,
or veraPDF fails with "content neither marked as Artifact nor tagged" (`verapdf -f ua1`),
and Debug builds assert. Untagged documents keep their bytes: each hook tests `tags` first,
and the tagged-only work is in `RAYOMD_COLD` functions and `tagged.cpp`.
`PdfOptions::pdfua2` (`--pdfua=2`) makes it PDF/UA-2 and WTPDF 1.0: contract, limits and price in
`docs/development/native_tagged_pdf.md`. A new kind of link into the document must set
`InternalLink::target`, or it goes to the top of its page (core check 166). A new construct in
`spoken_math.cpp` must not make two formulas sound alike (core check 165).
`PdfOptions::sourceMap` (rayomd-gui keeps its editor and preview together with it) gets each
top-level block's source lines and where it is laid out (`SourceBlock`: pages counted with a
theme's cover, y down from the page's top edge). The parser stamps the lines at depth 0 only
(`Block::sourceLine`/`sourceLines`, in the padding after `align`; `StampSourceLines`), and
`RenderBlocks` notes each stamped block after drawing it (`NoteSourceBlock`, cold); inserted
blocks (the `--toc` table, a book's titles), nested ones and footnotes have no entry, and books
never fill it. The hooks only read layout state: the PDF bytes are the same with or without a
map (`CheckSourceMap`).
`TinyPdf::BuildSession` (rayomd-gui's preview on every edit; `src/core/build_session.h` and `.cpp`,
design and numbers in `docs/development/incremental_builds.md`) gives the bytes, result and source map
`BuildPdf` gives and takes the layout of the top-level blocks an edit left alone from its last build:
a build of a session is `BuildPdf` with the session set for the thread (`CurrentLayoutSession`); the
builders lay its blocks out one at a time (`SessionAccess::Render`, `RenderBlockRange`, reached
through `SessionCalls`; compiled only with `RAYOMD_BUILD_SESSION`, which the engine library and the core
tests set and the command lines do not, so they carry none of it), note the renderer's state before each
(`LayoutMark`) and replay a run of blocks equal to the last build's from the same state (page content,
pages, links, headings, anchors, contents lines, source map entries, CIDs and formula glyphs). A new
piece of renderer state that a later block reads goes into `LayoutMark` and `SessionAccess` (compared
where a run starts, set where it ends), a new field of `Block` into `SameBlock`, a new option into
`SameOptions` (static_asserts on their sizes catch it); anything that a block's page content depends
on beyond its block and that state (as footnote numbers, image names, PDF/UA's tags) must make the
session lay those blocks out, or the whole document. Ordinary builds pay one test of the thread's
session per build. Core check 137 (`tests/session_tests.inc`) compares random edits built both ways.
A session's parse goes on from its last build's (`ParseInSession`, `src/core/session_parse.h`): the
builders parse into the session's blocks (`BuildBlocks`), and the session's copy of the level parse
notes its block loop's state at every pass (`DocumentPass`). The level parse's body is
`src/core/markdown_parser_level.inc`: `ParseMarkdownImpl` includes it without hooks
(`RAYOMD_SESSION_LEVEL` 0), and `src/core/session_parse.cpp`, which compiles `markdown_parser.cpp` a
second time in the engine library only (its external functions renamed), as `ParseSessionDocument`
with them; hooks in the plain copy, or both copies in one unit, cost BuildPdf 0.4 to 2 % (round 5 in
performance.md). A new external function of `markdown_parser.cpp` must be renamed there too. New state
that the loop carries from one pass to the next (beyond the line, the open HTML elements and the
ParseBudget) must go into `ParsePass` and be compared there, and anything a later pass reads before
its own line, or a transformation of the blocks after the parse, must make the session parse whole.
The session's copy classifies only the lines an edit changed (`ClassifyInSession`): the others are the
last parse's, shifted (`ParseLines` in the record), and `ResolveMathOpeners` and the definitions'
pass run again between blank lines with no fence open. A new pass over the lines before the block
loop, or a line class that depends on lines past a blank line, must go there too (or make it
classify whole). The tape keeps the page content in pieces of buffers its tapes share
(`LayoutTape::pieces`, without the page gaps); nothing outside `build_session.cpp` reads it.
A session builds from its own copy of the text (`SessionText`, `KeptText` in `build_session.cpp`),
changed in place where the next text differs, with its WinAnsi text: the parse record views it, the
font choice reads counts kept with it (bytes from 0x80, `CharacterReferenceNeedAt`, "]:"). A new
test of ChooseFonts' over the text, or a new rule of `TranscodeToWinAnsi` that reads past a
character, must go into `SessionText::Fonts` too. A session's assembly takes the last build's bytes
of link annotations and outline entries by what made them (`AssemblyTape`): a new input of their
bytes goes into its keys (`SessionAnnotations::Add`, `TakeOutlineEntry`), and a page dictionary's
text before `/Contents` must stay the same on every page of fixed size (`NotePagePrefix`). The
in-place replay trusts only bytes no laid-out block wrote near: keep it before the first one.
Session-only code in `tiny_pdf.cpp` stays behind `RAYOMD_BUILD_SESSION`, with the command line's
code unchanged (`cmp` of `rayomd` against master's build).
EPUB 3 output (`BuildEpub`, `BuildBookEpub`; `--format=epub` or an output named `.epub`; contract and
limits: `docs/development/native_epub.md`) writes the same parse as reflowing XHTML chapters: no PDF
layout, its own units (`epub.cpp`, `epub_xhtml.cpp`), formulas through `MathFormula::EmitSvgElement`
(each `<svg>` complete in itself: KOReader draws one without the rest of its chapter), the
shared reads of `front_matter.cpp`, `anchors.cpp` and `image_source.cpp`. Links are written as
hrefs where their target's chapter is known (in a file without page breaks all but links to notes), else as
target tokens resolved once every element has its chapter; a new kind of link target goes into the index
pass (`Builder::Impl::Index`), which gives it a chapter only if it is written there in every case. A chapter
without a token is packed while the next is written (`PackAhead`). Every byte of text goes through `AppendXmlText` (plain
ASCII 16 bytes a step), and every EPUB passes `XmlWellFormed` in the tests and the `buildepub` fuzz
target, and epubcheck in CI. Deflating is most of a build: what every package has alike, whole parts or the
pieces others are put together of, is in the binary deflated already (`packed_parts.inc`, below) and never written;
a style sheet of other options (`PackageEntry::shared`, which only an entry that depends on the options alone may
set) is deflated once a thread and added again while its bytes stay the same (`ZipWriter::Pack`, `AddPacked`,
through `ZipPackage` in `export_shared.cpp`, which the package formats share).
Every output but PDF and PNG keeps the status symbols U+2705, U+26A0 and U+274C (`KeepSymbolsScope`, read by
`ParseInlineRuns` only for text with a 0xE2), which the PDF turns into `[OK]`, `[!]` and `[X]`. EPUB, HTML, DOCX and ODT
keep images among text (`KeepPicturesScope`: a run `InlineMath::Picture`, its text the alt text, its link
`PictureTarget`'s bytes); a writer that takes them up must handle that run before it reads a run's link.
Which way text runs is `text_way.cpp`'s: a block's by its first letter, `ExportParse::fromRight` the document's; only
EPUB and HTML write `dir`. The widths of a table's words there are `table_words.cpp`'s, at `-O2`: both read two functions a cell.
A book's PDF and EPUB key a file's image sources by its folder (`ImageRegistry::SetChapter`).
DOCX output (`BuildDocx`, `BuildBookDocx`; `--format=docx` or an output named `.docx`; contract and
limits: `docs/development/native_docx.md`) writes the same parse as WordprocessingML in one pass,
its own units (`docx.cpp`: the package's parts and the build; `docx_body.cpp`: blocks, runs, lists,
tables, pictures, notes, the TOC field), no PDF layout and nothing of `tiny_pdf.cpp`. What the outputs
share lives in units of its own: the parse (`export_parse.cpp`), XML text (`xml_text.cpp`), links, dates
and the ZIP (`export_shared.cpp`), colours (`style_colors.cpp`), and for the Office formats pictures
(`picture_store.cpp`), Office Math (`omml.cpp`), relationships (`opc.cpp`) and font names; moving code
there must keep the bytes of every format. Every DOCX passes `DocxChecks::Problems` (`tests/docx_checks.h`:
parts, relationships, bookmarks, ids, Office Math placement) in the tests and the `builddocx` fuzz
target, and the Open XML SDK's validator (`tests/docx_validator`) and LibreOffice in CI. Bookmarks
nest (a heading's holds a note reference's): each takes its id from `BookmarkStart`. A display formula
in a sentence cuts its paragraph in two, in DOCX and ODT (`ContinueSentence`): the first part's
properties are then written again (`current`), so a body goes to its stream only when a paragraph has
ended, an ODT's not from a note inside of one (`inNote`). Text that is no code goes through
`FlowingText` (one blank for a run of white space); what else is written into a paragraph sets `blank`
(an ODT's `gap`), or the blank after it is lost. Formulas are
Office Math written from the parser's node tree (`omml.cpp`, `AppendOmml`), with the characters
`MathGlyphUnicode` and `MathCompositeUnicode` give (the composites' from the generator's `uni=`); a
new node kind of the parser goes there too. A theme's font is written by its family (read from the
font's name table) and, with `--embed-fonts`, its TrueType faces as obfuscated `word/fonts/*.odttf`
(`Obfuscate`; LibreOffice's rendering of an embedded font no system has checks it); its header,
footer and cover follow the PDF's (`Band`, `WriteCover`: a section of its own, the text's pages
numbered after it). Diagrams and SVG images are pictures: the SVG (a diagram's is the EPUB's) named
by an `asvg:svgBlip` beside a PNG that `FormRasterizer` (`form_raster.cpp`) draws of the form
`ConvertSvg` makes with `ContentPainter`, which reads exactly the operators the engine writes: a new
operator or form resource in `svg.cpp` goes there too, or the PNG lacks it.
Text is set in a TrueType face stretched to Helvetica's AFM widths, so the PNG keeps the SVG's
layout. A picture is drawn whole or not at all (its limits and the build's 2^28 pixels give the
alt text or a diagram's code). Its canvas, pixels and rows are kept for the thread (`Kept`) on 2 MB
pages: buffers of their own faulted 1,900 pages in for README.md's diagram, a fresh export 10.8 ms
instead of 8.2. `FormRasterizer::DrawSvg` keeps what it drew for the process (at most 32 MiB) by
the faces' files (path and stamp), the scale and the SVG, with what the drawing took of the build's
pixels and decode budget: a later build takes a picture only where its budgets would allow the
drawing and charges them the same, so a document never depends on what the process kept, and one
whose `data:` image could not be decoded is not kept. Keep new caching of pictures on this rule.
With `PdfOptions::imageCacheDirectory` a picture of 32,768 pixels or more is also kept between
processes, by the SHA-256 of that key with the same facts (`FindKeptPicture`, `KeepDrawnPicture`;
entries `*.pic.rimg` of the image cache, `LoadCachedPicture`): raise `kPictureMagic`'s generation in
`image_cache.cpp` with any change to what a picture's PNG holds, and compare DOCX output between
builds with `--no-image-cache`. A DOCX of 16 diagrams exported again took 5.8 ms in place of 60.
Its PNG is shared with the package, not copied (`MediaFile::held`, `PackageEntry::held`: read an
entry's bytes through `PackageEntry::Bytes()`). Where the process has a CPU to spare
(`FormRasterizer::CanDrawAhead`), a file's diagrams are drawn ahead on the helper threads while its
body is written (`DrawDiagramsAhead`, `FormRasterizer::DrawAhead`), each as the first picture of a
build, and taken as kept ones are; the build draws a picture no helper took yet, and one waiting
while a helper draws its own: on four CPUs a fresh export of a document of 16 diagrams 38 % faster.
A small picture file, and any for a string or standard output, is read straight into the string its entry keeps
(`ReadResolvedImage`: no zero-filled vector, no copy; tester.md's 260 KB PNG made 17 % of a warm build); a larger one
is read as the package is written (`Picture::file`, `PackageEntry::file`; `file_pieces.h`).
From `EntryStream::kStreamFromBytes` (128 KiB) of body, or 1 MB (`kHereFrom`) where the process has no CPU to
spare, the body is deflated while it is written: at a paragraph's end (`EndParagraph`, `OfferBody`) the writer
hands its buffer to an `EntryStream` (`export_shared.cpp`) a step at a time, keeping the last 16
bytes it reads back (`AfterTable`, `EndWithParagraph`, `Assemble`'s end test); a helper puts the
pieces together and compresses each DEFLATE block once its bytes and their look-ahead
came (`RayoMd::Flate::PartStream`: the blocks `DeflatePart` makes), or the building thread does (`Here`), and the
package takes the body packed. What is compressed is forgotten, so that the body takes some 450 KB of memory whatever
its size, unless the entries' bytes are to be read (`EntriesFor::Reading`: tests, a viewer). So everything the body holds at a paragraph's end is final: a
writer that goes back over it (a mark it truncates to, bytes it patches) must do so within a
paragraph, as `AppendOmml` does; the bytes handed over count toward the output limit in
`Builder::writtenBytes`, as media do (`Stopped` stays as it was: a test of the stream there cost
lists.md 0.4 % more instructions on one CPU). The bytes are the same on any number of CPUs
(`CheckDocxStream`, core check 142). A batch's workers count as threads that build
(`RayoMd::Thread::BuildingThread`, `SpareCpus`): where each CPU has one, helpers would only take turns with them. On four CPUs fresh exports of bodies from 470 KB to 2.3 MB took 7 to 26 % less time;
bodies of about 220 KB that compress 20 to 37 times took up to 10 % more, the helper's start costing
what their few blocks save.
WebP images are their alt text.
Slides (`--slides[=marp|slidev]`, `--no-slides`, `PdfOptions::slides`; contract:
`docs/development/native_slides.md`): a document with `marp: true` in its front matter, or read so by the
option, is a page a slide in a PDF and as PNGs; a PPTX is always slides. `ReadDeck` (`deck.cpp`) passes over
the source once: what Marp and Slidev mean beyond Markdown (separators, directives, front matters, slots,
pictures behind a slide, components) leaves the text or is rewritten in place, and is kept by line; one parse
serves the deck, and `DivideDeck` divides its top-level blocks by `Block::sourceLine`. `RenderDeck`
(`slides.cpp`) lays each slide's columns out through `SlideFlow` (`slide_flow.cpp`) in the theme's `DeckStyle`
(`deck_looks.cpp`, read off the tools' style sheets) as a list of items, a slide too high again smaller, and
`SlidePainter` writes them in their final colours; the renderers of ordinary pages draw nothing of a slide, they only
hold its pages, links, marks and images (`SlideHost`, `DeckLayout<R>::Call` in `tiny_pdf.cpp`). A new `BlockType` or
field of `Block` that shows needs its place in `SlideFlow::Add` and in `pptx_shapes.cpp`. Text is UTF-8 throughout;
`SlideFonts` writes it in the standard fonts (Times for seriph) or the document's. Core check 153
(`tests/deck_looks_tests.inc`) measures the looks from the PDF's operators and the PPTX's XML.
Whatever a build has beside its text and options comes through one pointer, `BuildExtras` (a deck and its parse; its
`geometry`, for a PPTX's layout; `pages`, for PNG), tested once: every other document keeps its code path and
bytes. `BuildsDeck` looks at the first byte of every document; keep it so.
PPTX output (`BuildPptx`; `--format=pptx` or an output named `.pptx`; contract and limits:
`docs/development/native_pptx.md`) lays the deck out as the PDF's slides (`LayOutDeck`, whose `DeckGeometry` has
the one parse and says where each block of it stands; no PDF is made and images are read for their size alone,
`ImageBytes::Sized`) and writes each slide's blocks as PowerPoint's own shapes at those places (`pptx_shapes.cpp`):
text boxes, lists, tables, pictures from the shared `PictureStore`, notes, a master and theme a look of the deck. A
formula is Office Math
(`AppendOmml` with an `OmmlText`) in `mc:AlternateContent` with a picture, or in text as plain text
(`math_plain.h`), for readers without it. A slide's part is final once written and goes to a `PackAhead` (`export_shared.h`), which deflates it on a helper
or, on one CPU, at once, and gives its buffer to a later slide.
Every PPTX passes `PptxChecks::Problems` (`tests/pptx_checks.h`) in the tests and the `builddeck` fuzz target,
and the Open XML SDK's validator and LibreOffice in CI. No book is a PPTX.
PNG pages (`BuildPng`, `BuildBookPng` into a `PngPages`; `--format=png` or an output named `.png`; contract:
`docs/development/native_png.md`): the pages of a PDF of the same options, drawn from the renderers' operators in
memory. `DrawPages` in `tiny_pdf.cpp` lays the document out and `FinishWithoutPdf` hands a `PageScene` over (the
core names nothing of the PNG units); `page_raster.cpp` draws its pages on the building thread and the helpers with
`ContentPainter`. An operator the renderers, the theme, the formulas or `svg.cpp` begin to write goes into
`ContentPainter::Operator`, or pages and DOCX pictures lack it. The files depend on the input, options and fonts
alone, not on threads or on what the process kept; `tests/verify_cli.py` holds every page to poppler's picture of
the PDF. A page is drawn in the colours of a palette, a byte a pixel (`R::Palette`, `IndexedSurface`,
`IndexedPngEncoder`), unless it shows images or gradients or has too many colours, and then in pixels
(`PagePngEncoder`, from the spans the canvas was drawn on: whatever writes pixels in `canvas.cpp` marks its rows,
`Impl::Mark`). Either way it is kept first (`Canvas::Record`, `DisplayList`) and drawn and encoded a band of rows at
a time, which stays in the second-level cache; a page with an SVG's form is drawn whole, as the form's work budget
would pay for each band. So a new drawing call of the canvas goes into `DisplayList` too, or fails it (`Fail`). What an
encoder is told of a page's letters (`LetterRepeats`) goes by their keys, never by addresses.
HTML output (`BuildHtml`, `BuildBookHtml`, `BuildBookSite`; `--format=html` or an output named `.html`
or `.htm`; contract and limits: `docs/development/native_html.md`) is the EPUB's body writer with
another `Flavour` (`epub_xhtml.h`): one page with everything in it, or a book's folder of pages. What
differs is behind `Builder::Impl::Html()`: ids are GitHub's anchors and the document's own
(`IndexPage`; every id a page makes for itself has a '.', which no slug has, and an HTML id that begins
so gives way, `ReservedId`), relative links stay, diagrams and formulas are `<svg>` in the text, a page
break is a `<div>`. A new construct of the body writer must hold for all three flavours: text and
ids through `AppendXmlText`, hrefs through tokens. Formulas take their glyphs by `<use>` from one
`<defs>` a page (`MathFormula::EmitSvgUses`, `AppendMathGlyphDefs`, the glyphs of each chapter in
`Builder::glyphs`), so a site's page defines what it shows. The text is written with five-byte tokens
(`\x01` a target, `\x02` a media file); `PageText` finds them once and sums the size, `Join` takes the
room once or refuses it past 1 GiB and encodes each image in place. Mermaid's SVG stands in the page
itself, not in an `<img>`: whatever `mermaid.cpp` lets through from a diagram's source must stay unable
to name a URL or leave its attribute (`IsPaintValue`). SVG files stay `<img>`, so their scripts never
run. Every page passes `HtmlChecks` (`tests/html_checks.h`) in the tests and the `buildhtml` and
`buildbook` fuzz targets.
ODT output (`BuildOdt`, `BuildBookOdt`; `--format=odt` or an output named `.odt`; contract and
limits: `docs/development/native_odt.md`) writes the same parse as OpenDocument 1.3 text in one
pass, its own units (`odt.cpp`: styles, page layouts, cover, metadata, manifest and the build;
`odt_body.cpp`: blocks, runs, lists, tables, notes, pictures, frames; `mathml.cpp`: formulas), with
the DOCX's look, options and limits and what both need in the shared units (`NoteBody`, `BandPieces`,
`FitPicture`, `ReadThemeFaces`). Everything has a named style; what one cannot say is an automatic
style, noted once by its facts (`Builder::Impl::Automatic`) and put before the text at the end, so
`content.xml` is not streamed. No ODF list may hold a table: `StartTable` closes the lists of the
container (`CloseLists`) and `OpenItem` opens them again under `text:continue-list` and
`text:list-header`; whatever writes into a list item goes through `StartParagraph` or `WriteList`,
which call it. A note's text stands where it is referred to, so writing one runs inside of a
paragraph (`Container` sets the lists aside; `runs[1]` its inline runs). LibreOffice's rules the
markup depends on, each found by looking at its pages: a formula's `svg:y` counts only in an automatic
style of `content.xml`; a border in an automatic style drops the named style's padding, one margin its
other one (`SpaceAfter`); tab stops count from the paragraph's edge, not from its text's; a filled
paragraph in a list needs its own `fo:margin-left`; paragraphs with the same border and fill join,
their space too (`KeepApart`); two pages with odd numbers in a row get an empty one between (the
cover is page 0). Formulas are written twice in one walk, MathML and the StarMath annotation, from
which LibreOffice lays them out: its reading of MathML alone loses accents and shows ¿ for a missing
operand, so in StarMath everything but a letter in italics is quoted or braced. The frame is
LibreOffice's own box, estimated in `mathml.cpp` (measured constants: a change there is compared over
UNO with the sizes LibreOffice gives, see the contract); a new node kind of the parser goes there and
into `omml.cpp`. Every ODT passes `OdtChecks::Problems` (`tests/odt_checks.h`) in the tests and the
`buildodt` fuzz target.
Native exports can opt into the `rayomd-source/1` reversible PDF profile.
Embedding is disabled by default because it exposes the complete source,
including content not visible on rendered pages. Recovery is byte-exact and
format-specific; it must never silently fall back to heuristic PDF conversion.
Keep ordinary non-reversible exports on their unchanged PDF 1.7 fast path.
The profile limits PDFs to 256 MiB and source to 10 MiB. The source cap is
based on the measured maximum exact-recovery case; reject larger inputs before
rendering to avoid excessive output and peak memory.

Important math details (contract: `docs/development/native_math.md`):

- Math is a TeX subset, not LaTeX. Unknown or malformed input degrades to readable
  output; every hard limit shows the formula's complete source. It must never
  crash, hang, or fail the export.
- Math must not change the PDF bytes of a document without math syntax;
  `CheckNoMathGolden` in `tests/core_tests.cpp` pins them. Re-pin it only for a
  deliberate plain-text output change and say why. Formula-bearing text
  takes separate wrap and paint functions (`RAYOMD_MATH_COLD`) so the plain paths
  stay untouched.
- Math is laid out on the Times and Symbol AFM metrics and painted in five embedded
  fonts (`/M1`..`/M5`, RayoMDMath, TeX Gyre Termes outlines at those advances), each
  added only when a formula painted one of its glyphs and holding only those
  (`MathGlyphUse`, `BuildMathFaceFont`). ASCII documents with math stay on the
  standard-font path.
- `src/core/math_symbols.inc`, `src/core/math_font_metrics.inc` and
  `src/core/math_glyphs.inc` are generated by `scripts/generate_math_tables.py`; never
  edit them by hand. Every code a formula can paint must have a glyph there
  (`paintable_slots` in the generator; `CheckMathLayout` checks all five faces).

Important image/link details:

- Local image paths are resolved relative to `TinyPdf::BuildOptions::sourcePath`
  when the caller provides an input file path. On POSIX a document's image found inside its root
  is kept for the process by the joined path and root with the stamp of the file it resolved to
  (`KeptImagePath` in `vault.cpp`, at most 4,096): a later build resolves it with one `stat`, whose
  stamp the image caches then take, instead of `realpath`'s one call a path component and a
  `stat`. Only the same file (size, times, device and inode) keeps the answer: a file that
  changed, moved, or that the path now reaches through another link is resolved again. A theme's
  logo is kept the same way by its absolute path (no root). Keep new caching of files on this rule.
- URL images are controlled by `BuildOptions::enableUrlImages`.
- Windows image support uses WinHTTP/WIC through the Win32 build. WIC sees only PNG and JPEG
  files (by their magic bytes) that RayoMD's own readers reject, once, through Microsoft's own
  decoder for that format (`CreateDecoder` with `GUID_VendorMicrosoft`, checked, metadata on
  demand); never `CreateDecoderFromStream`, which lets every installed codec parse the bytes.
- Linux URL images use libcurl when `RAYOMD_USE_CURL` is defined.
- URL images reach only public addresses (`IsUnsafeIpv4Address`/`IsUnsafeIpv6Address` in
  `access_policy.cpp`, the core tests' `CheckUrlAddressFilter`), checked on the address actually
  connected to as well (curl's open-socket callback, WinHTTP's `WINHTTP_OPTION_CONNECTION_INFO`)
  against DNS rebinding. A fetch stops at the first error or status other than 2xx/3xx, sends
  no cookies or credentials, and has a deadline: 20 s per URL, redirects included, and 60 s for
  all of a build's (`UrlFetchBudget`).
- Theme fonts and logos are local files. On Windows `ParseTheme` and the build refuse UNC,
  device and drive-relative paths and mapped network drives (`IsNetworkOrDevicePath`,
  `IsLocalThemeFile`) before anything opens them: a share would mean an SMB or WebDAV connection
  with the user's credentials on every build.
- The Windows direct local-image path (`TryOpenDirect`) checks containment by name before it
  opens anything and follows no symbolic link, junction or mount point (name-surrogate reparse
  points), in the file or a folder below the document's.
- PNGs with transparency are inflated by RayoMD's own inflater (`inflate.cpp`) and
  re-encoded by its own encoder (`flate.cpp`), on every platform; no zlib or libdeflate.
- Such a PNG of 32,768 pixels or more is kept between processes in
  `PdfOptions::imageCacheDirectory`, a file per SHA-256 of the PNG (SHA-NI where the
  CPU has it). The library default is off; both command lines use the user
  cache directory unless `--no-image-cache`; `--bench` never does. An entry holds the
  RayoMD version and, in `kMagic` of `src/core/image_cache.cpp`, the encoding's
  generation: raise it with any change to the bytes `BuildDecodedPngImage` writes (`kFastMagic`
  for `--fast-images`' mode, whose entries are `*.fast.rimg`; `kPictureMagic` for DOCX's
  pictures, `*.pic.rimg`), and compare image output between builds with `--no-image-cache`, or
  one build reads the other's streams.
- `--fast-images` (`PdfOptions::fastImages`) re-encodes such a PNG in the encoder's fast mode
  (`DeflateImageSegment(..., fast)`: one match candidate a position, incompressible data skipped
  sooner): its image streams a few percent larger, the same pixels. Without it the PDF bytes stay
  as they are; its streams are kept apart in both image caches.
- Failed images should degrade to useful fallback text instead of failing the
  whole conversion. Each is counted through `ImageFailures` (`image_source.h`) with its source, of which `PdfOptions::failedImage` gets
  the first; a layout that is thrown away takes its own back (`Forget`). One that only the drawing of a PNG's pages finds damaged
  (`PageImages`) is counted there, without its source. A source that failed (the policy refused it, the file is missing, it cannot be
  read or decoded) fails at once for the rest of its build (`ImageRegistry::FailSource`: index -1
  under its `source:` key), as one that resolved takes its index: a missing file shown 700 times
  cost 700 `realpath` walks a build. Not one the decode budget refused or a cancel ended.
- An SVG image (a file or URL) is converted by `src/core/svg.cpp`, without a
  dependency, into a form XObject for each document, as its text uses the
  document's fonts and its `data:` images the document's image indices; such forms never enter
  the cross-document image cache. Their `data:` images do: decoded once a process and kept by
  the SHA-256 of their bytes (`ImageRegistry::AddDecoded`). The form itself is kept for later
  builds of the process by what decides it (`ImageRegistry::ConvertSvgFile`, `diagram_cache.cpp`'s
  `ConvertedSvg`, at most 32 MiB): the file's key and stamp (as the raster cache's), the renderer
  and its fonts (`TtfFont::loadId`), and the index its first `data:` image took, with the images
  it registered and its text runs; `TakeConvertedSvg` registers those images again, charged to
  the decode budget, and replays the runs into the glyph sets (`CidText`), so a build that takes
  it writes the bytes a conversion writes (core check 138, `CheckEditedMedia`). A conversion that
  the budget refused an image, or that a cancel ended, is not kept; a kept form the budget would
  refuse an image of is converted again. One that needs what the converter does not draw (HTML,
  scripts, style sheets it cannot match) or hits a limit shows its alt text. Keep every limit
  failing closed: SVG input is untrusted.
- The images of one build decode at most `kDecodeBudgetPixels` (2^30) pixels in all
  (`DecodeBudget`, one per `ImageRegistry`, so per pass of a build): a re-encoded PNG, a WIC
  decode and an SVG's `data:` image are charged before their pixels are read, and an image
  taken from a cache (the process's or the persistent one) what its decode took
  (`PdfImage::decodedPixels`), so a PDF never depends on what the caches hold. Past it an
  image is not decoded: it shows its alt text and counts in `failedImages`. A new way to
  decode pixels must charge it. Photos that `--image-dpi` reduces, or that a DOCX or an ODT turns, have a budget
  of their own of the same size (`PhotoFitter::Charge`), charged on a cache hit too. The first 32 pixels a byte of a file are free,
  so an album of any length comes out whole and upright. A photo past the budget goes in as its file is and is counted
  (`BuildResult::photosLeft`).
- Links are emitted as PDF annotations; keep visible text and annotation rects
  aligned when changing wrapping or text layout.
- A link's target is one `SharedUrl` (`shared_url.h`) for all its spans, words, lines and
  rectangles; the fast paths' runs hold views into their parse, which `RunLinkUrls` copies once a
  link (by view and `NextRunsParse` id). Never copy a target per piece: a 100 KB URL over 100 KB of
  link text took 580 MB (14.6 GB with styled text). Targets of `kSharedActionUrlBytes` (1 KiB) or
  more are written once, as a URI action object every annotation of the link names; shorter ones
  stay inside each annotation, so ordinary documents keep their bytes.
- Every link target goes through `Html::SafeUrl` before it can become a `/URI`: Markdown inline
  links and resolved references (`ParseInlineRuns`), linked image blocks (`ParseStandaloneImage`,
  `ParseImageAt`) and HTML `<a href>`. A refused one (`javascript:`, `vbscript:`, `data:`,
  `file:`, a drive path, a `\\host` share) keeps its text without an annotation. Bare URLs and
  `<…>` autolinks are `http(s)` or `mailto:` by construction. A new way to make a link must call
  it too. `SafeUrl` reads the scheme without the control bytes and DEL that `AppendUriLiteral`
  leaves out of the `/URI`, so what it checks is what a viewer gets (`java&#1;script:` was a
  `javascript:` link); keep the two in step when either changes.
- Headings make the PDF outline, and `#anchor` links go to them by GitHub's
  anchor rules (`HeadingTargets`) with explicit destinations; a link to a missing
  anchor is dropped. Renderers note a heading where its first line lands
  (`MarkHeading`, next to that line's `Ensure`): keep them together when
  changing heading layout. A heading keeps room for what follows it on its page
  (`HeadingKeep`; its sum over a run of headings stops past the page height, where the page
  breaks anyway, so a run is linear): two lines, or what cannot be parted (`LeadRoom`: a picture, a
  table's first two rows, a formula, a quote's first blocks), measured only where the page may be too
  short, and a table's header row repeats after a page break (the row
  loop goes back to row 0): keep link rectangles on the page they are drawn on.

## Architecture Map

- `include/rayomd/tiny_pdf.h`
  Public native exporter API. Keep this small and stable.

- `src/core/tiny_pdf.cpp`
  Native PDF assembly, font handling, image decoding/cache, link annotations, and the
  standard/Unicode renderers. This remains the performance-critical export facade.

- `src/core/front_matter.cpp`, `src/core/anchors.cpp` and `src/core/image_source.cpp`
  What every output format reads the same way, kept out of `tiny_pdf.cpp`: the front matter's
  metadata (`FrontMatterMetadata`; `IsLanguageTag`, RFC 5646's well-formed tags, for `/Lang` and
  `dc:language`) and, for decks, a front matter's entries (`YamlEntries`: the YAML subset with lists, block
  scalars and maps one level down, at most 4,096), GitHub's heading anchors (`HeadingSlug`, `PercentDecoded`),
  and where images come from (`LocalImagePolicy`, `ReadLocalImageFile`, `FetchUrlBytes`, which
  reads `PdfOptions::cancel` itself, and the Windows direct open). EPUB
  (`docs/development/native_epub.md`) uses them without the PDF engine. Built at `-Os`; on MinGW
  `image_source.cpp`'s calls of `std::wstring` members are in `string_instances.cpp`.

- `src/core/markdown_parser.cpp`
  Internal Markdown block model and parser; keep renderer-independent document cleanup here. A level
  is parsed from lines, views of one text: a list item's or quote's (`nested`) are the document's own
  without markers and indentation, joined to a text only where it is rewritten (`JoinLines`:
  reference links, callouts, a line that still ends in a carriage return).

- `src/core/table_rows.h` and `src/core/table_rows.cpp`
  A table's cells (`Block::rows`): one string with the text of all, each cell a range of it, read as
  views; the split of a pipe table's lines (`AddLine`, 16 bytes a step) and the plain cells of a table
  with formulas or note references (`ShowPlain`). `Block` holds a pointer, so every other block is 40
  bytes smaller. Built at `-O2`; `CheckRowSplit` holds the split to a byte-at-a-time reference.

- `src/core/footnotes.h` and `src/core/footnotes.cpp`
  Footnotes in the parser: reading a definition's lines, the numbering by first
  reference once the document is read, and the plain text with reference markers of
  headings and tables that waited for it (`Block::notesPending`). Built at `-Os`.

- `src/core/page_notes.h` and `src/core/page_notes.cpp`
  Footnotes at the foot of the page (`--footnotes=page`): the account the renderers keep, each
  note's height, the notes it refers to and where its measured layout ended (one `Info` a note),
  the measured layouts' content, the clusters a line's references bring, which notes wait at the
  foot of the page and which go after the text. Room for the clusters and the waiting notes is
  taken once for all notes, so placing a line's notes allocates nothing. Layout and paint stay in
  `tiny_pdf.cpp` (`PageNoteLayout`, `ReplayNote`); every walk meets a note once. Built at `-Os`.

- `src/core/highlight.h` and `src/core/highlight.cpp`
  Syntax highlighting: the language an info string names (a table made at compile
  time), the lexers that give each byte of a code block a token class, and the colours.
  Built at `-O2`: per-byte code, 1.5 times as fast as at `-Os`. The renderers split a
  line into runs of one colour (`SplitCodeRuns`) and draw them in one text object; the other
  outputs take them one by one (`CodeRunEnd`, sixteen classes a step).

- `src/core/html.h`, `src/core/html.cpp` and `src/core/html_blocks.cpp`
  HTML inside Markdown: the elements RayoMD knows (`Html::Tag`: GitHub's sanitizer
  allowlist, `u`, `center`, CommonMark's block names and the elements dropped with their
  content; looked up by a 60-bit key in an open-addressed table made at compile time),
  CommonMark's raw HTML tags (`ScanTag`: at most 4,096 bytes and 64 attributes; it clears only
  the values the token had, `TagToken::seen`, so hot callers keep one token) and HTML block
  conditions, and which URLs a link or image may have (`SafeUrl`). `QuoteCache` answers each
  tag's closing quote, so text of unterminated quotes stays linear; a new scan must stay bounded
  the same way. HTML blocks: the parser classifies their first line (`LineKind::HtmlBlock`,
  the start condition in `LineInfo::level`; condition 7 does not interrupt a paragraph),
  collects them as CommonMark ends them (a view of the source when their lines are one piece of
  it) and hands them to `MapBlock` in `html_blocks.cpp`, which turns text and inline tags into
  paragraphs for the inline parser (white space collapsed, Markdown syntax escaped) and block
  elements into blocks; an element left open keeps aligning later blocks of its level
  (`HtmlState`, `ApplyAlignments`). The close tags of quotes, lists and tables are found in one
  pass per block, made at the first such element (`Containers`), never searched for once per
  open tag. `MapParagraph` turns a paragraph of only images into an Image block with a `row`,
  and one of only an `<a id>` into an Anchor block, whose id `HeadingTargets` resolves exactly.
  `html.cpp` is built at `-O2`, `html_blocks.cpp` at `-Os` (at `-O2` it is 25 KB larger for 3 %
  on documents of HTML paragraphs); checked by `tests/html_tests.inc`.

- `src/core/contents.h` and `src/core/contents.cpp`
  The table of contents: turning the marker paragraph into a `BlockType::Contents` block
  (or inserting one for `--toc`) and listing the headings it shows, also a book's, and the
  numbers of `--number-headings`. Built at `-Os`; the marker scan runs for every document, so
  it looks at a block's text length first.

- `src/core/label.h` and `src/core/label.cpp`
  The grammar of `{#fig:x}` and `@fig:x` (`LabelAt`, `LabelEnds`, `KindAt`, `NameEnd`), and what the parser notes of labels.
  No other unit searches a text for `#fig:` to tell what it is. Built at `-Os`.

- `src/core/crossref.h` and `src/core/crossref.cpp`
  Named figures, tables, equations, listings and sections and the references to them: `Naming` walks the blocks,
  then `Referring` their texts. Which `@` stand in the text is the inline parser's word: `AskWhatShows` has it read a copy with
  a mark of the same length over each reference, and `FormulasOf` the same for `$$ ... $$ {#eq:x}`; do not judge code or
  formulas here. Built at `-Os`; checked by `tests/crossref_tests.inc` and the fuzz target `crossref`.

- `src/core/dialect.h`, `src/core/dialect.cpp` and `src/core/dialect_rewrite.cpp`
  Obsidian's dialect: the thread's dialect (`DialectScope`, `ObsidianDialect`: `dialect.cpp`, at
  `-Os`, as every build reads it), its syntax turned into RayoMD's before the parse
  (`ObsidianToCommonMark`) and its callouts (`TakeCallout`: `dialect_rewrite.cpp`, at `-O2`, as the
  pass reads every note on every build of a preview). At `-O2` the flag's functions, which every
  build runs from `src/hot.ld`'s group, were aligned to 16 bytes and moved every hot function after
  them 32 bytes: essay.md 2.3 % slower at equal instructions. Checked by `tests/dialect_tests.inc`.

- `src/core/vault.h` and `src/core/vault.cpp`
  The notes a document embeds or links to: a root folder (`Vault`), resolution relative to the
  note, the root, then by name (an index built once, bounded), confinement by resolved path, and
  on Windows `DirectPathHasLink` (shared with `tiny_pdf.cpp`'s direct image path); the process's
  cache of notes, name indexes, resolved roots and documents' image paths (`KeptImagePath`), and
  `ResolvedPath`/`IsWithinRoot` on UTF-8
  paths. Its paths are UTF-8 strings joined and normalized by `src/common/path.h`'s lexical
  functions; on Windows a path that comes from a directory listing stays a wide
  `RayoMd::File::Path` until it is opened (a name with an unpaired surrogate has no UTF-8 form);
  only containment tests read it as UTF-8. Built at `-Os`.

- `src/core/embeds.h` and `src/core/embeds.cpp`
  Obsidian's note embeds: reading them (`ResolveEmbeds`, bounded in count, depth, bytes read and
  scanned, lookups), the build's `EmbedScope`, and splicing their blocks into the parse
  (`ParseWithEmbeds`, `SpliceEmbeds`). Built at `-Os`; checked by `tests/embeds_tests.inc`
  (core test exits 130, embeds, and 131, linked notes and backlinks).

- `src/core/build_session.h` and `src/core/build_session.cpp`
  `BuildSession`: the tape of the last build (blocks, marks, page content in pieces of shared
  buffers, the renderer's marks and sets), the blocks compared with it (`SameBlock`, runs of one
  shift without images), runs replayed into the renderer, options compared (`SameOptions`), the
  parse's side (`ParseInSession`, `ResumeLine`); `src/core/session_parse.cpp` the session's copy of
  the level parse and its line classes (`ClassifyInSession`). The renderers' side (`SessionAccess`)
  is in `tiny_pdf.cpp`, reached through `SessionCalls`; all only with `RAYOMD_BUILD_SESSION` (the
  `rayomd_engine` library and the core tests). `build_session.cpp` is built at `-Os`; checked by
  `tests/session_tests.inc`.

- `src/core/book.h` and `src/core/book.cpp`
  Books: reading `--book`'s inputs for both command lines (SUMMARY.md as mdBook and
  GitBook read it, a folder, files), a note and its linked notes for `--follow-links`
  (`ReadLinkedBook`), and parsing a book's files for `BuildBookPdf` (with `--backlinks`'
  paragraphs, `AddBacklinks`). Built at
  `-Os`, outside `tiny_pdf.cpp` and its inlining budget. A book's files total at most 128 MiB,
  what one document may have (`kMaxBookBytes`), and a SUMMARY.md that lists a file again under
  any name (a link, letter case, `x/../`) is refused: files are told apart by their identity
  (`RayoMd::File::FileIdentity`, device and inode or volume and file index), not their names.
  From 256 KiB of text `ParseBookFiles` parses the files on up to six threads (`ForEachBookFile`,
  one a usable CPU), each helper under the calling thread's dialect, hidden tags, WinAnsi
  character references (`WinAnsiReferences::Active`), pictures (`KeepPictures`) and status symbols (`KeepSymbols`, which an
  EPUB build keeps as written); a new thread-local the parser reads must be
  handed to them there too, or a large book parses differently from a small one (`CheckBook`,
  core check 96, builds a 400 KB book with references and Obsidian's syntax on all CPUs and on one).

- `src/core/print_colors.h` and `src/core/print_colors.cpp`
  `--black-text`'s rewrite of finished content (`PrintColors`): 64 bytes a step in AVX2 (two
  `pshufb` tables; with BMI, chosen once as in `png_filter.cpp`) or SSE2, a bit for each byte
  that opens or closes a string ('(' ')' '\\' '<' '>') or ends a colour operator ('g', 'G'), taken
  by the state of strings it is in (a loop for literal strings; an escape clears the next bit). An
  operator whose bytes, operands and next byte were met before becomes what they became then, one
  XOR of its last 32 bytes (`OperandMemo`: keyed by the last 8, two ways; one per thread, on the
  heap from the first use, as an outcome depends only on those bytes); only a new one is parsed
  (`Operator`, cold). `PrintColorsScalar`, byte by byte without the memo, is the reference the
  tests hold the vector scans to (`CheckRewriteScans`) and the scan of streams under 64 bytes.
  Built at `-O2`. README.md: 3.9 % more instructions with the flag (18.8 % in 5.2.1).

- `src/core/pdf_page.h` and `src/core/pdf_page.cpp`
  Pages of PDF files as images (contract: `docs/development/pdf_pages.md`), only in a PDF. `PdfFile` is an open file,
  `PdfFile::Look` walks all a page names without writing it (size, hidden layers, limits, what `--pdfa` and `--pdfua`
  refuse: `PdfPageRule`), `PdfPageCopies` writes it through a `PdfObjectSink` as a form XObject over the unit square.
  One class does both, `PdfPageCopier`, so what was looked at is what is written. Two things decide what can reach a copy:
  `kPaintingKeys`, all the keys painting needs, and `Belongs`, whether a value is what its place holds (`Role`), also where
  the page chose the names. An object is known by its number and its role (`NumberOf`). Never copy by another way, and
  add a key only with its entry in `CheckKept` of the tests. In `tiny_pdf.cpp`: `ImageRegistry::ResolvePdfPage` (`#page=`),
  `ShowPdfPage` (a file is opened once a build, `pdfFiles`, its bytes kept for later ones, `kept_pdfs.h`), the page on
  `PdfImage::svg` (`PdfPageForm`), `AddPdfPages` before `AddSvgForms`, whose large streams are pieces of the output, not
  copied (`PdfObjects::MoveApart`). Built at `-Os`.
- `src/core/pdf_operators.h` and `src/core/pdf_operators.cpp`
  `ScanOperators`, the one pass over the operators of a page: it keeps them from the state around the form, and refuses what
  a `PdfPageRule` does; only a stream it changes is written anew. The bytes it stops at are found 64 at a time (`FindStops`:
  AVX2, chosen once, or SSE2, a bit for each) and everything else is one state machine for all forms, `OperatorPass`. A
  new stop goes into `kBalanceStops` or `kArchiveStops`, the SSE2 form's comparisons, and the parts `CheckScanForms` of the
  tests makes its texts of, which holds both to the loop over bytes. Built at `-O2`.
- `src/core/kept_pdfs.h` and `src/core/kept_pdfs.cpp`
  The bytes of those files for later builds of the process, by path and stamp (64 MiB at most, the longest unused out
  first): a shown scan of 25 MB takes 2.2 ms a build of a preview, 22 when it was read each time. Only of a file that was not
  written to for the vault's settle time before it was read (`IsSettled`): RayoMD itself writes a PDF over the old one, and a
  build that read it meanwhile would leave a page of both to all builds after it. Keep no more than the
  bytes: what a file may show depends on the build's rule and account. Built at `-Os`.
- `src/core/pdf_page_row.h` and `src/core/pdf_page_row.cpp`
  `#pages=` read, and turned into a row of images (`ShowPagesAsRow`) where the block could not be shown as it is
  (`ShowPdfPages` in `tiny_pdf.cpp`), so no other image pays for it. Built at `-Os`.
- `src/core/pdf_read/`
  The object layer that reads those files: values and syntax, cross-reference tables and streams, object streams,
  `/Prev` chains, repair of damaged files, filters, the page tree, which is walked only as far as pages are asked for
  (`Document::HasPage`). It is RayoPDF's (`../rayopdf`, Apache-2.0, the same authors) at commit 90736c6, `src/pdf/{value.h,syntax,filters,document}`, because reading any PDF safely is a
  project of its own, with its own fuzz targets: `rayomd_pdf_source.cpp` reads only what RayoMD writes, on purpose. A copy, not a
  dependency, as RayoMD has none, and cut to its use (76 KB of code became 37): no decryption (encrypted files are
  refused), no reading on several threads, no streaming readers or resumable filters, no report or chunk pool, no fast
  paths of the parser and no TIFF predictor, and `RayoMd::Inflate::InflateAll` for its own inflater. `budget.h` is RayoMD's own: every loop over a
  file's bytes, entries or objects charges it (`Budget::Spend`), every value that is kept too (`Hold`), to the file and to
  the `Account` all files of a build share, so that a hostile document ends within seconds; a new loop must do so as well,
  one of a filter must ask `Asked` each 64 KB (`Budget::GoesOn`; the desktop app's own flag, which decodes whole images with them),
  and a buffer that is kept while a file is open must be charged or given back (`Builder::Trim`). Keep the namespace and
  the order of the functions, so that the two can be compared. To bring it up to date, read
  `git -C ../rayopdf log -p 90736c6.. -- src/pdf/value.h 'src/pdf/syntax.*' 'src/pdf/filters.*' 'src/pdf/document.*'`,
  take what concerns the code that is here, and move the commit in the seven files' headers and here. A fault found
  here is mended in RayoPDF too.
- `src/core/svg.h` and `src/core/svg.cpp`
  SVG to a PDF form XObject: a non-recursive XML reader, the CSS cascade for
  presentation attributes, `style` and simple selectors, paths, shapes, clips,
  linear gradients, `use`, text in the host's font and `data:` images through the
  host (`SvgHost`, implemented by `tiny_pdf.cpp` for each renderer). Built at `-Os`;
  every input-size, depth, work and output limit makes `ConvertSvg` return false.

- `src/core/mermaid.h`, `src/core/mermaid.cpp` and `src/core/mermaid_*.inc`
  Mermaid diagrams (flowcharts with subgraphs and styles, sequence diagrams, pie charts, state,
  class and ER diagrams, XY and gantt charts, timelines, quadrant charts, user journeys, kanban
  boards, packet diagrams, mind maps, git graphs; contract: `docs/development/native_mermaid.md`):
  read, laid out (a layered layout per subgraph level with fixed sweep counts, which state, class
  and ER diagrams share; lanes, rows, axes, a calendar of integer days, tidy trees) and written as
  an SVG that `ConvertSvg` draws without libm, labels measured with the converter's own
  `SvgHost::TextWidth`. Each type after the first three is a file `mermaid.cpp` includes into its
  translation unit (`mermaid_state.inc`, ...; what charts share in `mermaid_axis.inc`), its checks
  in `tests/mermaid_<type>_tests.inc`. Built at `-Os`; an unsupported, malformed or over-limit
  diagram makes `Mermaid::ToSvg` return false, and the caller draws the code block. Every colour
  comes from the `Palette` (`SeriesColour`, `TextOn`, tints of its colours), so a theme's Rayo
  palette and `--black-text`'s greys reach every type; no clock (a gantt chart never draws today),
  no random ids. Pie arcs are Béziers from the module's own sine, turned text a
  `matrix(0 -1 1 0 e f)` (a `rotate()` makes the converter load libm); keep transcendental calls
  out.

- `src/core/diagram_cache.h` and `src/core/diagram_cache.cpp`
  The process's drawn forms for `ImageRegistry`: diagrams (`AddDiagram`) and SVG files and URLs
  (`ConvertSvgFile`, `TakeConvertedSvg`): keys, bounds and locks, and the containers whose
  instantiations stay out of `tiny_pdf.cpp`. Built at `-Os`.

- `src/core/cff.h` and `src/core/cff.cpp`
  OpenType fonts with PostScript outlines: the 'CFF ' table checked once when the font
  loads (INDEXes, DICTs, FDSelect, private DICTs and subroutines), each glyph's Type 2
  charstring with its subroutines inlined (`Desubroutinize`, bounded in depth, bytes and
  work), and the font programs written of it: a CID-keyed subset whose CIDs are the code
  points (FontFile3 /CIDFontType0C, no CIDToGIDMap) and simple fonts with a built-in
  encoding. `ReadOutline` is the one reader of a Type 2 charstring's outline (letters of PNG pages, and the formula
  glyphs' paths of `math_layout.cpp`). Built at `-Os`; every read is bounds-checked, as font files are untrusted.

- `src/core/tagged.h` and `src/core/tagged.cpp`
  PDF/UA's structure tree: elements opened and closed as the renderer paints, marked
  content and artifacts in the page streams, lists, tables and links tracked across
  blocks and pages, and the tree's objects written into one buffer the PDF views
  (StructTreeRoot, elements, ParentTree, IDTree). Built at `-Os`; elements hold no
  heap memory of their own.

  Also formulas (`BeginFormula`), and for PDF/UA-2 the element that each heading, HTML id, note and first reference
  is, which links and bookmarks name (`StructTarget`, `ElementOf`). What belongs to the place in the text that is
  painted is in `Flow`, which waits while a note at the foot of a page is painted: a new field of that kind goes there.

- `src/core/formula_texts.h`, `src/core/formula_texts.cpp`, `src/core/text_string.h` and `src/core/text_string.cpp`
  What a tagged PDF says of each TeX (`FormulaTexts`), once however often it is shown: its `/Alt`, in the buffer of the
  elements' attributes, and its MathML, a file numbered when it is first shown. They are made of the parse that the
  layout made (`MathFormula::LastParse`), so ask for them before another formula is laid out. `text_string` writes the
  PDF text strings: ASCII as it is, else UTF-16 as hex. Built at `-Os`.

- `src/core/spoken_math.h` and `src/core/spoken_math.cpp`
  A parsed formula in English words, the `/Alt` of a tagged PDF's formulas (`AppendSpokenMath`), and whether it has a
  command the parser does not know (`HasUnknownCommand`), whose source is its `/Alt` instead. Two formulas that differ
  must not be said alike: core check 165 (`tests/spoken_tests.inc`) compares the words of some ten thousand formulas
  with their structure; give it a form for each new construct. Built at `-Os`; fuzz target `math`.

- `src/core/rayomd_pdf_source.h` and `src/core/rayomd_pdf_source.cpp`
  Bounded reversible-profile metadata, SHA-256 integrity (SHA-NI where the CPU has it,
  checked against the portable code by the core tests), hostile-input inspection, and byte-exact
  source recovery. Keep this limited to RayoMD's exact classic-xref profile
  rather than growing a general PDF parser.

- `src/core/image_cache.h` and `src/core/image_cache.cpp`
  The persistent cache of re-encoded PNGs and of DOCX's pictures (an entry kind each, with its
  magic and file name): entry format, checks, atomic writes and least-recently-used trimming. Cold
  code, kept out of `tiny_pdf.cpp`, whose inline budget it would otherwise take from hot calls.

- `src/core/docx_source.h`, `src/core/docx_source.cpp`, `src/core/inline_trace.h` and
  `src/core/inline_trace.cpp`
  A DOCX's parts with where their text comes from in the Markdown, for rayomd-gui's DOCX view, whose
  user edits the page (`BuildDocxEntriesWithSource`; contract: `docs/development/native_docx.md`, *For a
  viewer that edits*). Only in builds with `RAYOMD_VIEWER` (the `rayomd_engine` library and the core
  tests): `docx_body.cpp`'s hooks are `RAYOMD_SOURCE(...)`, `inline_markdown.cpp`'s `RAYOMD_TRACE(...)`,
  nothing in the command lines (`cmp` of `rayomd` against master's build). `SourceText` finds a
  Block's text again in the lines the block came from; a new way the parser makes text of lines (a
  marker, a join, a rewrite) must be followed there, else that text is not marked and cannot be
  edited on the page. A new append in `ParseInlineRuns` of text that is not what the loop passed needs
  a `RAYOMD_TRACE` note. Core check 143 (`tests/viewer_tests.inc`).
  A `DocxSession` (`docx.h`; `Take`, `Same`, `BeginBlock`/`EndBlock` in `docx_body.cpp`) gives the next
  build of an edited document the markup of the top-level blocks whose lines, parse and surroundings are
  as they were (`WrittenBlock`: what a block's markup names by numbers counted over the document, and what
  it depends on besides itself). New state of `Builder::Impl` that a later block's markup reads must be
  noted there and compared in `Same`, or the block written with it marked `step.own`, which is never taken;
  a new field of `Block` goes into `SameBlock`, a new option into `SameOptions` (`build_session.cpp`).
  `CheckSession` compares random edits built with and without one, part by part.

- `src/core/inline_markdown.cpp`
  Renderer-neutral inline span parsing for emphasis, code, images, links, and math
  delimiters. Both renderers consume this model so visible text and link annotations
  cannot drift. `ParseInlineRuns` is the parser (flat runs for the hot paths);
  `ParseInlineSpans` is the same result as strings, for tests and cold paths; the spans of one
  link share its target (`SharedUrl`, `shared_url.h`), never a copy each. The parser copies text
  up to the next byte that may start syntax (`FindStops`: AVX2 nibble tables where the CPU has them,
  checked against `kByteClasses` by a static_assert; else `FindByteClass`'s SSE2): a new syntax byte
  goes into `kByteInlineSyntax`, and the tables follow. A paragraph's run-path tests ('\n', '$',
  "\(", "[^", 0xE2) are one pass, `ParagraphRunsTest` (nibble tables checked by a static_assert;
  core check against the searches in `inline_lookahead_tests.inc`); `StripInlineMarkdown` parses into
  the thread's `ScratchRuns`. `NeedsInlineParse` (inline in the header) jumps from 64 bytes between
  bytes with any class (`FindClassedByte`: the same nibble scheme, `kClassNibbles`, and 0xE2): a new
  class from 0x80 must be compared there too, or the static_assert fails.

- `src/core/math_parser.h` and `src/core/math_parser.cpp`
  Tokenizer, parser, error recovery, and limits for the TeX math subset; produces a
  bounded node arena. Uses the generated `src/core/math_symbols.inc`.

- `src/core/math_layout.h` and `src/core/math_layout.cpp`
  Renderer-neutral TeX-like box layout, draw list, PDF operator emission, and the
  embedded formula fonts (`BuildMathFaceFont`). Uses the generated
  `src/core/math_font_metrics.inc` and `src/core/math_glyphs.inc`. Cold code,
  compiled with `-Os`. Also exports `kStandardWordAdvances`, the exact AFM widths the
  standard-font renderer wraps and paints with. `EmitSvg` writes a formula as an SVG of paths
  for EPUB (glyphs from their Type 2 charstrings, read once a thread, `GlyphPathData`; shapes
  through `EmitShapeTo`'s SVG sink; the PDF sink keeps `PathOut` and its bytes), `EmitSvgUses` one for
  HTML that names each glyph's outline (`AppendMathGlyphDefs` defines a page's once), and
  `MathGlyphOutline` gives a glyph's outline to PNG pages. `Paint` (viewer builds) hands a formula's
  pieces to a `MathPainter`.

- `scripts/generate_math_tables.py`
  Regenerates the math tables from the Adobe Core 14 AFM files and, with `--glyph-dir`,
  the formula glyphs from TeX Gyre Termes (fontTools; inputs not stored in the
  repository, pinned by SHA-256). TeX Gyre's GUST Font License is in
  `third_party/tex-gyre/`. Each composite names the character it stands for (`uni=`,
  `kMathCompositeUnicode`), which DOCX's Office Math writes; a new composite needs one.

- `src/core/export_options.cpp` and `src/common/text_utils.cpp`
  Shared typed style/margin conversion, CLI option parsing primitives (also theme
  files, `ParseTheme`), and non-public text helpers. `export_options.cpp` is built at
  `-Os`: it runs once per run. To find the first of a few bytes use `Text::FindAny`, never
  `find_first_of`, which calls memchr for each byte of the text.

- `src/core/access_policy.h` and `src/core/access_policy.cpp`
  What builds may reach: the address classes URL images may not connect to, and Windows theme
  paths that are no local file. Pure where it can be, so the core tests check it on every
  platform. Built at `-Os`.

- `src/core/png_filter.cpp`
  PNG row filters: undoing them when a PNG is decoded, choosing and applying them when
  its pixels are re-encoded for a PDF. Choosing and applying in AVX2 where the CPU has it
  (GCC/Clang `target("avx2")`, chosen once), else SSE2 on x86-64, with the scalar
  functions kept as the reference and the fallback; core check 99 compares the dispatched,
  the SSE2 and the scalar code with the textbook filters. Built at `-O2`: a row's last bytes take
  its last full vector step again (the costs of what the step before counted masked off,
  `kTailMask`), so scalar code runs only for the first pixel and rows shorter than a step; at
  `-O3` GCC vectorized those scalar loops into 45 KB of code, now 9 KB, for 3.5 % fewer
  instructions on a 1024x1024 RGBA PNG.

- `src/core/word_bounds.h` and `src/core/word_bounds.cpp`
  The standard renderer's word measuring (`MeasureWords`): every word's first byte and end as
  positions (a 64-byte step's white-space bits, their edges, flattened a mask byte at a time from a
  table) and the prefix sums of the AFM advances (a byte at a time: AVX2's gather costs more cycles
  on Zen 2, see performance.md), so a word's width is
  `prefix[end] - prefix[begin]`, the same integer as summing it byte by byte. AVX2 where the CPU has
  it (asked once), else SSE2, else bytes; texts under 16 bytes always bytes. `BreakAsciiWords` and
  `WrapAsciiInline` in `tiny_pdf.cpp` wrap from them in the thread's `WrapScratch` (page footnotes
  trade it in `SwapFootBuffers`); texts under `kShortAsciiText` (16) bytes, most table cells, are
  read a byte at a time there, as the pass costs more than it saves. `MeasureWideWords` does the
  same for the Unicode renderer's UTF-16 text (widths gathered from `TtfFont::widthCache`, which has
  an entry more for it; a surrogate or an uncached width a unit at a time through the font), whose
  wrapping (`BreakWideWords`, `PlaceStyledWords`) decides in integer units where they are farther
  from the width than the double sums' rounding (`WrapUnits`) and lays a paragraph out again in
  doubles otherwise: a change to how widths are summed or compared must keep both paths. Core check
  133 compares the dispatched, SSE2 and portable code with byte and unit loops. `SplitColorRuns`
  splits a line of highlighted code into runs of one colour sixteen characters a step (AVX2, else
  the loop `SplitColorRunsScalar`) for both renderers' `PaintCodeLine`; core check 134.

- `src/core/bidi.h` and `src/core/bidi.cpp`
  The Unicode Bidirectional Algorithm (UAX #9, complete: explicit embeddings, overrides and isolates to depth 125,
  bracket pairs): `Bidi::Resolve` gives a paragraph's levels, `LineLevels` rule L1 for a line of it, `Order` rule L2. Linear in
  the text, whatever it is. Three passes a sequence: W1 to W4, W5 to W7, N1 to I2, with N0 between where there are neutrals.
  Core check 161: a digest of every sequence of up to four classes, pinned where it was equal to `BidiTest.txt` line by line,
  picked lines of `BidiCharacterTest.txt`, the standard's examples, sentences. A changed digest is a broken rule, not a
  new pin. Built at `-Os`.

- `src/core/shaping.h` and `src/core/shaping.cpp`
  Shaping: the glyphs a word of Arabic, Hebrew, Syriac, Thaana, N'Ko and the scripts like them is set with, by the font's
  GSUB, GPOS and GDEF, after HarfBuzz: `Shaper::Shape` normalizes a word and orders its marks (shadda first, UAX #53's
  modifiers), joins its letters, runs the lookups of the features in thirteen stages and one for GPOS, in reading order,
  and gives the glyphs from left to right. A font without forms gets Unicode's presentation forms, one without GPOS
  Hebrew's composed points and marks placed by the boxes of outlines. The text comes mirrored; its script is that of its
  first letter. Left out: GSUB 3 and 8, device tables, FeatureVariations, the `kern` table, `stch`, fractions, dotted
  circles, contexts more than 8 deep, letters that hang on others by lookups of different flags at once.
  Tables are untrusted and may change while they are read (a mapped file): every read is checked against its table, an
  offset of 0 leads to `kNull`, where all reads give 0, and what is remembered (`Table::subtables`, `answers_`) says where
  to look or what an index was, never that a read is safe. A word has a budget of steps and of glyphs; when one runs
  out, its lookups end and it keeps the glyphs it has. The budget goes by the word alone, so that a word's glyphs do not
  depend on the words before it.
  Speed: a `Digest` of its first coverage passes over a lookup or subtable that no glyph of the word is in, a second one
  a context whose neighbours the word lacks; answers of coverages and ClassDefs are kept (32 KB a `Shaper`). A shaper is
  made in 10 to 250 us; a word takes 0.7 us in DejaVu Sans, 15 in Noto Nastaliq Urdu. Built at `-Os` (20 KB; `-O2` is a
  third faster for 9 KB more). `RightText` calls it, once for each different word of a build.
  Core check 162 (`tests/shaping_tests.inc`): fonts made of a few lookups in the test, what each case expects taken from
  HarfBuzz 15.2.0 with the same tables; cases of its own where this shaper goes another way on purpose; DejaVu Sans 2.37
  by a digest where the machine has it; broken tables, circles, growth and 100,000 characters in bounded time. Fuzz
  target `shaping`.

- `src/core/right_text.h` and `src/core/right_text.cpp`
  Text from the right as codes for the Unicode renderer, `SlideFlow` and SVG text: a paragraph's pieces (`Add`, `AddBox`), their
  levels (`Resolve`: code and links in Latin letters are isolates, `C++` keeps its signs), each word shaped once a build
  (`KeyIndex`), and its lines in the order they are seen in (`Put`, `EndLine`). A code stands for one character; the cluster's
  leftmost letter draws all of it, as a glyph built of the font's (`GlyphsOf`: a composite in a TrueType subset, one charstring in
  a CFF one), the others are empty. Codes come from ranges the document shows nothing of, low ones first, as a CIDToGIDMap
  goes up to the highest (`kRanges`, `NextCode`). `FaceFor` gives a letter its font: the script's, the text's own, others.
  Built at `-Os`; core check 163 (`tests/right_text_tests.inc`: orders held to the algorithm on random paragraphs, pages read back).

- `src/core/emoji.h` and `src/core/emoji.cpp`
  Emoji of a document: where one ends (`EmojiEnd`, the sequences of UTS #51 over `EmojiKindOf`), whether a text has any (`HasEmoji`),
  the glyphs of one and whether they are pictures (`EmojiShaper`: `Shaper` with the font's `ccmp`; each glyph's work charged once
  a shaper), the font (`EmojiFont`, once a process), and `EmojiSet`, the marks of a build: the pass that writes them (`Marker`: linear, every
  failed search remembered), what became of each, the operators that show one. Built at `-Os`. Core check 170 (`tests/emoji_tests.inc`);
  the core tests and `verify_cli.py` take no system font for emoji but their own.

- `src/core/color_font.h` and `src/core/color_font.cpp`
  A font with colours, mapped and untrusted: `cmap` format 12, the layers and paint graphs of `COLR`, the pictures of `CBDT`. `Look`
  measures a glyph before it is drawn and keeps what it found for the process, of a strike the indexes of its palette
  (`ReadPngIndexes`): a PDF makes its mask of them, a page its pixels. `Paint` walks its graph for a `PaintSink`. Built at `-Os`;
  fuzz target `colorfont`, whose seeds `tests/fuzz/seeds.py` makes.

- `src/core/emoji_fonts.h` and `src/core/emoji_fonts.cpp`
  The Type 3 fonts of a PDF's emoji. A glyph becomes objects once a process (`EmojiObjects`, kept up to 8 MiB), which refer to each other
  by place and get numbers in each build. A strike's palette and rows are taken as they lie in the font. Built at `-Os`.

- `src/core/color_tile.h` and `src/core/color_tile.cpp`
  The same glyphs as pixels for PNG pages (`EmojiTiles`, one a thread, `PageHost`'s), kept by size and quarter of a pixel: a strike halved
  and scaled as any image, a paint graph in float layers with exact coverage. The layers and masks are in a `TileRoom` that every tile
  leaves clear, by the boxes that were painted. Built at `-Os`, in PNG builds, and always in the engine library: rayomd-gui draws
  the emoji of its own text with `DrawColorTile` (which takes the text's colour for a glyph that asks for it, `Glyph::inked`; pages
  have black), `StrikeLevel` and `ReadStrike`.

- `src/core/tile_kernels.h` and `src/core/tile_kernels.cpp`
  The rows of such a tile: colours over pixels, the steps of round gradients (two doubles a time: four floats in the focal form
  pick another step at 0.03 % of Noto's pixels), floats to bytes. C++ references, and SSE2 and AVX2 forms (`ActiveTileKernels`) that
  give the same bytes, held to each other by core check 170. Linear gradients share `gradientRow` of `src/raster/kernels.h` with the
  canvas. Built at `-O2`.

- `src/core/unicode_props.h` and `src/core/unicode_props.cpp`
  Which characters are emoji (`EmojiKindOf`), and what right-to-left text needs to know of characters: `Bidi_Class`, `Joining_Type` (one lookup in three small tables, no
  search), mirrors, brackets, combining classes, the compositions of Hebrew and Arabic and Arabic's presentation forms.
  The tables, `src/core/unicode_props.inc` (9 KB), are generated.

- `scripts/generate_unicode_props.py`
  Makes them from the Unicode Character Database (version and SHA-256 of each file in the script; `--fetch` downloads them);
  `--check` compiles the lookups and compares every code point with the database. The Unicode License is in `NOTICE`.

- `src/common/file_io.cpp`
  Whole-file reads and writes through C stdio (`RayoMd::File`), wide paths on Windows. On POSIX,
  `WriteAll` overwrites an existing file in place and cuts it to size (no `O_TRUNC`): truncating
  an ext4 file to zero made its close start writeback, 0.1 ms per export. Keep it so; the cost
  is that a crash can leave old and new bytes mixed. A read into a `std::string` takes its room
  without filling it first (`ResizeForOverwrite`): the read writes every byte.
- `src/common/file_pieces.h` and `src/common/file_pieces.cpp`
  An output in the pieces it was made of (`RayoMd::File::Pieces`), written with `writev` (Windows: one after the
  other) and never put together: a package's packed parts and pictures lie where they were made. On POSIX an image
  file of 32 KiB or more (`kKeptImageBytes`) is not even read by the build but for its header (`KeepResolvedImage`):
  the writer reads it 64 KiB at a time through one buffer, sums it up for the ZIP (the CRC goes into its two headers
  then) or encodes it for the HTML page, and writes it. Ten photos of 3 MB in a DOCX: 15,330 page faults became 139
  and 36 MB of memory 3. It takes a file only while it is the one whose header was read (`KeptFile`: device, inode,
  size, times); if not, or where the output is one of the images or no regular file, `WriteAll` says `Changed` and
  `RunExport` builds again with the images in memory, as for standard output from the start. A PDF does
  the same with the streams of its images (`PdfObjects::AddStreamApart`, `PlaceApart` for the cross-reference table;
  a JPEG stays unread, `ImageRegistry::LeaveUnread`), but not with `--pdfa` and `--embed-source`, whose /ID is made of
  the file's bytes: ten photos of 3 MB took 45 instead of 263 million cycles. The command lines call
  the builds of `export_pieces.h`; the public functions put the same bytes into one string through the same code
  (`Pieces` without `apart`). Built at `-Os`; core check 155, `verify_pictures_written` in `verify_cli.py`.

- `src/common/path.h` and `src/common/path.cpp`
  The file-system layer in place of the C++17 filesystem library, which the engine and both
  command lines no longer use (statically linked on MinGW it pulled the locale facets and file
  streams: 779 KB of rayomd.exe; 65 KB on Linux). `RayoMd::File::Path` is the native string
  (`std::wstring` on Windows, `std::string` elsewhere); the lexical functions (`AppendPath`,
  `ParentOf`, `FileNameOf`, `StemOf`, `ExtensionOf`, `ReplaceExtension`, `Normalize`,
  `RelativePath`, `IsAbsolute`, `RelativePart`, `RootLength`) take either kind and give what
  libstdc++'s path members give on Linux, with Windows' separators and roots there (a share's
  `\\server` is a root name, which MinGW's libstdc++ got wrong); the operations (`StatusOf`,
  `CreateDirectories`, `Remove`, `Rename`, `SetWriteTimeNow`, `SetOwnerOnly`, `Absolute`,
  `Resolved`, `TempDirectory`, `ForEachEntry`, `Walk`) answer as the library's did, `Walk` in
  `recursive_directory_iterator`'s order with `skip_permission_denied`, never entering a link.
  Core check 135 (`tests/path_tests.inc`) holds both to the library. Built at `-Os`. Keep
  `<filesystem>` out of `src/` and `include/` (tests may use it).

- `src/common/exact_math.h` and `src/common/exact_math.cpp`
  `ceil`, `floor`, `trunc`, `lround`, `llround`, `sqrt` and `fmod` without libm, bit for bit as
  glibc's (the core tests compare them), so the dynamic Linux build needs no `libm.so`. Use them,
  never `<cmath>`'s or other libm calls, in RayoMD's code: one direct call puts libm back into
  every process (`readelf -d build/linux/rayomd` must list libc only). `svg.cpp`'s `atan2`,
  `sincos` and `tan` are loaded from libm.so.6 on first use; a new transcendental function goes
  there too.

- `src/common/compiler.h`
  The inlining hints every translation unit uses: `RAYOMD_HOT_INLINE`, `RAYOMD_HOT_LAMBDA`,
  `RAYOMD_NOINLINE`, `RAYOMD_COLD` and `RAYOMD_SHARED`. Define them here only, never per file.

- `src/common/string_growth.h`
  A std::string grown without filling it (`SetStringLength`, through libstdc++'s private
  `_M_set_length` in an explicit instantiation; `ResizeForOverwrite`), a copy in each translation
  unit that includes it (an unnamed namespace); other libraries fill (`resize`). `tiny_pdf.cpp`'s
  `TailWriter`, `XmlTail` and the ZIP writer's entry bodies use it.

- `src/hot.ld` and `scripts/hot_sections.py`
  The order in which GNU ld places the code fresh exports run (Release, Linux, dynamic and
  static), of every format (`--format`): functions the same formats run form a group, and the
  groups stand so that the exports of each format touch the fewest 64 KB windows, two short notes
  and the PDF weighing most. The few large arrays of `.bss` go behind the small variables. Generated,
  never edited by hand; regenerate with the script (its docstring has the commands) after larger
  changes to the code every export runs, and compare fresh exports with both binaries copied anew
  (`cp`) on one file system: a file as the linker wrote it, or read back after its pages were
  dropped, has smaller folios in the page cache and starts 5 to 15 % slower. Stale names are harmless.

- `src/core/inflate.h` and `src/core/inflate.cpp`
  RayoMD's zlib/DEFLATE decoder (`ZlibReader`): resumable output a piece at a time
  through a window, two-level decode tables, a fast loop that looks up the next code
  before its refill. It accepts exactly what zlib's `uncompress()` accepts for an output
  of known size; the core tests hold it to libdeflate on mutated streams. `InflateAll` drives the same decoder over the
  streams of a PDF someone else wrote: of unknown size, perhaps cut short or without a header.

- `src/core/flate.h` and `src/core/flate.cpp`
  The DEFLATE/zlib encoder behind `--compress` and every re-encoded image: greedy
  matching over two hash tables, SSE2 or AVX2 Adler-32. Image rows go through `DeflateImageSegment` (the 8-byte table
  only, segments of `ImageSegmentSize` with `kImageSegmentHistory` bytes of history,
  optionally waiting for input another thread is still writing); `ZlibCompressImage` is
  the same stream made on one thread. Output depends only on the input. Its tables live
  per thread and are never cleared between streams: one calloc block (`HashTables`, 320 KB, so
  mapped fresh), whose entries are written once as a call's hashes first reach them, so a small
  stream faults in a few pages, not 80 (a fresh EPUB of a note 39 % fewer faults, 15 % less CPU).
  The token room is allocated without zeroing for the same reason (a vector zeroed 255 KB). An image
  segment's matches are extended 16 bytes a step (`RowMatchLength`, SSE2). `SparseDeflater` writes the
  stream of a PNG page of pixels: its writer names the runs of zeros (rows that repeat), which cost their
  tokens and are never looked at, and only the bytes between are matched. The PDF's bytes hang on every
  choice of the matchers here. Built at `-O2`: within 1 % of `-O3` at half the code.

- `src/core/flate_block.h` and `src/core/flate_block.cpp`
  The half after the matchers, for all of them: a block's symbols as tokens of one or two literals or a match
  (`LiteralToken`, `PutLiterals`, `MatchToken`), the choice of stored, fixed or dynamic by exact bit count, code
  lengths from a radix sort, and the bits, two tokens a store and no branch on their kind (BMI2 where the CPU has
  it). A block's bits depend on its symbols alone. Built at `-O2`.

- `src/core/part_deflate.h` and `src/core/part_deflate.cpp`
  The encoder of the packages' parts, XML most of it (`DeflatePart`; `PartStream` a block at a time over a part
  still being written: a block reads only a little past its limit, so with those bytes come it is the block of the
  whole part; `DeflateAfter` what follows bytes the reader has): one table of 5-byte hashes, two places each of 16 bits, at most 16 KB, less than that for parts
  under 8 KB. A step (`StepsWith`, in AVX2 and BMI2 where the CPU has them, to the same bytes) enters four positions
  and rates four places of the first three without a branch; a match goes on past what was rated and a byte back.
  Parts up to 512 bytes take DEFLATE's fixed code (`EmitFixedBlock`). Its tables and tokens are the caller's
  (`PartScratch`, one a thread). It may change the bytes of a package, never of a PDF. Built at `-O2`.

- `src/core/packed_parts.h`, `src/core/packed_parts.cpp`, `src/core/packed_parts.inc` and
  `scripts/generate_packed_parts.py`
  The 63 pieces of text (`KnownPart`) that packages have alike, 92 KB deflated by zopfli to 19.8 KB: whole parts of the
  default options (style sheets, masters, layouts, themes, relationships, settings), and the starts, ends and middles of
  parts that a title, a date, links or slides stand in (content types, `content.opf`, `core.xml`, a chapter's, a
  slide's and a document's first bytes). A part's writer names them (`PartWriter::Known`, `KnownEnd`, `export_shared.h`)
  with the function that writes their text; a package takes the data, their length and CRC (`Crc32Append`) and calls
  none of those functions. `BuildDocxEntries` and its like still give the text. The rules: what decides that a piece is
  named must be all that its text depends on. So a style sheet's writer gets one value (`StyleInputs`, `Look`) and
  nothing else, and that value is compared whole with the default options' (`SameInputs`). Core check 151 writes 19 documents
  under 37 sets of options in four formats both ways and holds the pieces, the table and the packages to each other;
  a new option that reaches a part belongs in `Options` of `tests/packed_parts_tests.inc`, a new kind of part in
  `Documents`. After a change of a piece's text the packages have the old one until the script has run again and the binary
  is built again (check 151 fails until then); a piece new in `KnownPart` is written as text meanwhile. The script
  takes the texts from `rayomd-core-tests --packed-parts` and needs the zopfli module. The data of some pieces copy from the piece
  before them (`PackedPart::after`), 21 to 53 bytes for a part's end; one that does not stand there is written as text.

- `src/core/indexed_png.h` and `src/core/indexed_png.cpp`
  PNG files a byte a pixel (`IndexedPngEncoder`, a band of rows at a time; `EncodeIndexedPng` for a drawing at once):
  pages in a palette's colours and the pictures of DOCX, PPTX and ODT. The rows a canvas drew are DEFLATE's window as
  they stand: their runs and what they share with the row above are read off as bits, 64 pixels a word (AVX2 or
  SSE2), a row that repeats is filter Up, blank rows are not looked at, and what is left is matched with the letters
  drawn before, looked up by their first four pixels or, for a kept page, known (`LetterRepeats`). Its bytes do not
  depend on where bands end. Built at `-O2`; checked by `tests/palette_tests.inc` (core check 150).

- `src/core/image_encoder.h` and `src/core/image_encoder.cpp`
  `ImagePlanesEncoder`: the colour and alpha planes of a re-encoded PNG compressed in
  segments while they are decoded, by the process's helper threads and the decoding thread; the
  bytes do not depend on how many threads take part. DOCX's pictures (`EncodePng`) go through it
  too, where a palette does not do. What one encoder leaves to the next on its thread (`KeptMemory`, at
  most 16 MiB: the planes' output buffers, and the region the segment buffers are carved from, in large
  rooms) is mapped once a thread, not once an image (16 diagrams: 1,850 page faults less).

- `src/common/large_room.h` and `src/common/large_room.cpp`
  Room for large buffers, on Linux on 2 MB pages from 512 KB (`LargeRoom`: the image encoder's, `Region`'s and
  decoded images'), and an allocator for vectors in it that are not cleared first (`R::PixelVector`: whoever
  resizes one writes every pixel). A page fault costs 6,500 cycles, those of clearing the page among them.

- `src/core/helper_pool.h` and `src/core/helper_pool.cpp`
  The process's helper threads (at most three, started on first use, never stopped) that image
  planes, a package's entries, its pictures drawn ahead and PNG pages share: a `HelperJob` is
  queued once for each helper it wants, at once or one by one as work comes (`PackAhead`; a thread is
  started when none waits), a helper runs its `Work` until nothing is left, and
  `LeaveHelpers` waits for them. A job's output never depends on how many helpers came.

- `src/core/theme.h` and `src/core/theme.cpp`
  The layout of a theme's header, footer and cover page (placeholders, ellipses,
  wrapping) on UTF-8 text, behind `ThemeTextFont`, which each renderer implements in
  `tiny_pdf.cpp`. Built at `-Os`, and kept out of `tiny_pdf.cpp` on purpose (see the
  inlining guardrail below). A field is expanded once per build and its text stops at
  `FieldBytes` of its line (more than normal text can show there); text too wide is cut by a
  search over its character ends, not a character at a time.

- `src/core/long_page.h` and `src/core/long_page.cpp`
  One long page (`PdfPageSize::autoHeight`): `kLongPageTop`, the box bottoms of a build's pages,
  kept for the thread so a renderer holds only a pointer (null for fixed sizes), each a margin
  below where its layout ended, and the MediaBox from there to the top. Built at `-Os`; inside
  `tiny_pdf.cpp`, the vector's code moved the renderers' constructors out of line and widened
  `ResolvePageSize`. The renderers' `fitH` and `fullH` have no default value: one store more in
  `StandardRenderer`'s constructor took it out of `BuildStandardPdfBytes` (+3.3 KB).

- `src/core/page_numbers.h` and `src/core/page_numbers.cpp`
  `--page-numbers` (`WritePageNumbers`): "N" in Helvetica centred at the foot of each page, a
  stream object of its own after the page's content. All of a build's objects are written whole
  into one buffer kept for the thread, which `PdfObjects::AddView` views until `BuildInto`; the
  text before the number is formatted once for each count of digits on pages of a fixed size, and
  the label counts up in place. The objects are what `PdfObjects::AddStream` wrote before (its
  `"<<  /Length n >>"` with two spaces), byte for byte; `CheckPageNumbers` holds each one's
  `/Length` and centring. 2,000 pages: 950 instructions a page, 3,700 before (performance.md).
  Built at `-Os`.

- `src/core/file_identifier.h` and `src/core/file_identifier.cpp`
  The 128-bit hash of a PDF's `/ID` and an EPUB's `dc:identifier` (`ContentUuid`), for each of which
  SHA-256 would be up to 100 times slower. Built at `-Os`.

- `src/core/pdfa.h` and `src/core/pdfa.cpp`
  What PDF/A-3b adds: the 480-byte sRGB ICC profile (a v4.2 display profile written
  as data, SHA-256 in the source), the XMP packet with the PDF/A identification and,
  with an embedded source, the reversible profile's properties and their extension
  schema. Built at `-Os`.

- `src/common/batch_report.cpp`
  What both command lines share for batch export: the JSON Lines report (one
  line per document, written by the worker that finished it), the up-to-date
  check behind `--skip-unchanged` (PDF newer than its Markdown and ending in
  `%%EOF`), the collection of a folder's Markdown files (`.md` and `.markdown` in any letter case,
  `--recursive` also its subfolders; sorted by name as indices: a sort
  of the files themselves, two paths each, was 20 KB of code) and the workers (`RunJobs`: one a
  usable CPU, at most 6, unless `--workers`; they take the inputs' sizes for the 16/64 MiB limits
  between them before they build). Keep per-file work off the thread that starts them: three stats
  a file there were 16 ms before the first build of 2,000 notes. Output folders are made once a
  run of their files.

- `src/cli/main_cli.cpp`
  Portable CLI entry point for Linux and non-GUI workflows. Supports single
  export, stdin Markdown export, folder batch, stdin batch, warm serve mode (also
  `--serve --json`, protocol 1 for front ends: `RunServeJson`),
  books, and benchmarks. Built at `-Os` with `batch_report.cpp` and the Windows CLI: the glue
  runs once a run (`--bench` and `--serve` only call the engine in their loops). What exports free
  stays the process's (`KeepFreedMemory`, glibc's `mallopt`), but for a single short document.

- `src/cli/serve_request.h` and `src/cli/serve_request.cpp`
  `--serve --json`'s request reader for both command lines: the JSON of one request a line
  (`ParseRequest`: exactly protocol 1's fields, strings, integers and one array of strings, `\u`
  escapes with surrogate pairs, valid UTF-8; anything else refused, each byte read once), the
  batch flags a request may not give (`IsBatchFlag`), and lines of standard input through a buffer
  of its own (`LineReader`: a line over `kMaxRequestBytes`, 32 MiB, read to its end without being
  held). A request's `args` go through the command line's own `ParseExportOptions`, its answer
  through `RayoMd::Batch::AppendRecord`, so the option vocabulary and the report stay one. A
  string's plain runs end 16 bytes a step (`PlainRunEnd`, SSE2; bytes elsewhere), UTF-8 runs are
  checked without rescanning and escapes in a row decoded into a block: a 1 MB request of ASCII
  Markdown parses in 0.3 ms, 2.75 before (CJK raw 1.4 against 6.0, as `\u` escapes 5.0 against
  11.2). Not part of the engine library; built at `-Os`; fuzz target `serve_request`.

- `src/cli/help.h`
  The help of both command lines: `--help` and `-h` print it on standard output, a command line
  without arguments on standard error; an argument error ends with a line pointing to `--help`
  instead. The commands, then the options by topic, in one text (`kHelpSource`) that `LayOutHelp`
  lays out as it is printed (a tab moves on to the description column), so neither binary stores
  the padding. Each command line names its title, program and image cache before including it.
  `tests/verify_cli.py` checks that the help names every `"--flag"` literal of `main_cli.cpp` in
  lines of at most 79 columns, so a new flag goes into it too. It is also what both command lines
  know of their arguments: `--help`, `-h` and `--version` anywhere; the commands (`IsCommand`),
  before which options are moved after them; the options that take a value, also as the next
  argument (`TakesValue`; `TakesLevel` for a digit after `--number-headings`/`--follow-links`); and
  the hint after an unknown argument (`UnknownOptionHint`, `UnknownCommandHint`): the nearest
  `--flag` of the help text or style or margin word (`NearestWord`, an edit distance), the help's
  `--name=FORM`, or where an option or a file goes. A new option that takes a value goes into
  `TakesValue`; a new command into `IsCommand`.

- `src/cli/messages.h`
  What both command lines say of an export in the same words: a failed build's error
  (`ExportFailure`), the missing-character warning, why a file could not be read or written
  (`ReadError`, `WriteError`: the path and, in parentheses, what is there now, a missing output
  folder, else the system's text of the failing call's error, `LastSystemError`; on Windows
  `FormatMessageW`'s, in English where installed), a PDF given as the Markdown (`IsPdf`, exit 3,
  before anything is written), why a folder cannot be read or made (`NotAFolder`, `MakeFolder`).
  The Windows CLI's file helpers keep the failing call's `GetLastError` through their cleanup.
  Errors and warnings go to standard error on both, standard output keeps what was asked for
  (`--serve`'s replies, `--doctor`, `--inspect-source`); `verify_errors` in `tests/verify_cli.py`
  holds both binaries to it. Warnings, the PDF written: characters without a glyph (naming a
  RAYOMD_FONT or RAYOMD_FALLBACK_FONT nobody can open, `UnreadableFontVariables`), images that could
  not be shown (`FailedImagesWarning`, the flags that would admit them for the build), empty
  standard input; a note when --stdin, --stdin-batch or --serve read a terminal
  (`TerminalInputNote`). A new message both say goes here.

- `src/cli/output_format.h`
  The formats in one table (`kFormats`: extension, name, `--format` word, how a complete file ends,
  `Batch::FileEnd`, and whether the build has it, `RAYOMD_FORMAT_*`), for both command lines: a new format is a
  row there, in `BuildDocument`/`BuildBook` below it and in CMake's `rayomd_known_formats`. The choice of an
  export's format (`ResolveFormat`: `--format`, else the output's name, else the build's first; a contradiction or
  a format the build lacks is exit 2), the options a format or a book refuses (`OptionConflict`) and `--dpi`.

- `src/cli/output_files.h`
  One export as both command lines run it (`RunExport`): the build, its messages and its files. The build gives its
  output in pieces (`file_pieces.h`) and is made again without unread files where one changed. A PNG's pages are
  written as they come, from several threads (`PngFiles`; `deck-001.png`, one page under the name given), a book's
  site is a folder of files (`WriteFiles`; its large images are read as they are written, `SiteFile`), everything
  else one file. `--skip-unchanged` looks at the first page,
  which is written last (`CheckedOutput`). In a batch `deck-002.png` can be a page of deck.md and all of deck-002.md:
  `BatchOutputs` notes such names (`PageNames`), and a document that has such a page is refused.

- `src/core/deck.h`, `src/core/deck.cpp`, `src/core/deck_looks.h` and `src/core/deck_looks.cpp`
  Slide decks in Marp's and Slidev's Markdown: `ReadDeck` reads one (the pass over the source, the syntax it is
  in, directives and front matters through `YamlEntries` of `front_matter.cpp`, imported files through a `Vault`)
  into text for the parser and what a slide has besides, `DivideDeck` divides the parse into slides and columns;
  every search ahead is bounded or its failure remembered (core check 144 times hostile decks). `deck_looks.cpp`
  has the tools' built-in themes as tables in their CSS pixels: type and spaces (`DeckStyle`, `SpaceBetween`), the
  parts of a slide (`FrameOf`), colours of both looks (`ColorsOf`), pictures in their part (`PlacePicture`), a company
  theme's header and footer on slides (`ThemeEdges`), quote marks as paths. Built at `-Os`.

- `src/core/slides.h` and `src/core/slides.cpp`
  Slides laid out and drawn (`RenderDeck`), one copy for both builders behind `SlideHost`: a slide's columns, its
  title's floor, long lists in columns, another layout when it is too high, footnotes at its foot, background,
  pictures and edges, links, marks and source map entries; for a PPTX where each block stands (`DeckGeometry`). Built
  at `-Os`; core check 145.

- `src/core/slide_flow.h` and `src/core/slide_flow.cpp`
  A slide's blocks as items in points (`SlideFlow`: words, lines, lists, quotes, code, tables, formulas, pictures),
  what writes them as a page's operators (`SlidePainter`), and the fonts both see (`SlideFonts`,
  `StandardSlideFonts`: Helvetica or Times, and Courier, in WinAnsiEncoding). A slide's texts are read once and broken
  again by each of its layouts; one that is not drawn (`Again`) only counts lines (`CountLines`), so a change to how
  lines break (`Lines`, `PlaceWord`, `CutWord`) needs its twin there (`CheckFlow`). Built at `-Os`; core checks 145
  and 153.

- `src/core/slide_right.cpp`
  `SlideFlow`'s text from the right (`docs/development/native_rtl.md`): which side a block stands on (`Turned`), words as
  the codes of `RightText` with their levels, and lines, also of code, in the order they are seen in (`OrderLine`). Nothing of
  it runs without `SlideFonts::right`, which a PPTX's layout never has; keep the path of other decks to one test of `ofRight_`.
  Built at `-Os`; core check 164 (`tests/right_slides_tests.inc`).

- `src/core/font_families.h` and `src/core/font_families.cpp`
  Where the common systems keep sans, serif and monospaced families that look like the standard fonts
  (`NextSystemFamily`): what a deck is set in that those cannot show (`DeckFonts` in `tiny_pdf.cpp`), and what PNG
  pages and pictures draw them in (`face_files.cpp`), whose look its order decides. Built at `-Os`.

- `src/core/export_parse.h`, `src/core/export_parse.cpp`, `src/core/style_colors.h`,
  `src/core/style_colors.cpp`, `src/core/picture_store.h`, `src/core/picture_store.cpp`, `src/core/opc.h`,
  `src/core/opc.cpp`, `src/core/font_names.h`, `src/core/font_names.cpp`, `src/core/math_text.h` and
  `src/core/math_text.cpp`
  What outputs share besides `export_shared.cpp`: the parse of a document or a book with its contents, numbers and
  metadata (`ExportParse`: EPUB, DOCX, ODT, HTML; its `parts`, a book's, and `Asian`, which East Asian writing a text has, are
  DOCX's and ODT's; `BandPieces`, a theme's header fields); the style's or theme's
  colours as RGB, greyed by `--black-text` (`Colors`, `MakeColors`: all of them and the slides); a package's pictures,
  an SVG or diagram with its PNG, within the build's limits (`PictureStore`, `FitPicture`: DOCX, PPTX, ODT); Office
  packages' relationships and properties (`Relationships`: DOCX, PPTX); a font file's family name and a theme's
  faces to embed (`FileFontFamily`, `ReadThemeFaces`: DOCX, PPTX, ODT); a formula's characters in Unicode
  (Office Math, MathML). Built at `-Os`.

- `src/core/epub.h`, `src/core/epub.cpp`, `src/core/epub_xhtml.h` and `src/core/epub_xhtml.cpp`
  EPUB output: `epub.cpp` the build, package documents and navigation; `epub_xhtml.cpp` the
  chapters (blocks, inline runs, links as target tokens, notes, images, diagrams, formulas), the
  style sheet, the embedded fonts and a cover's body, for HTML's pages too (`Flavour`). A table's `TableWidth` and
  the rules of `AppendWideTables` are two ends of one sum: the paddings in both must agree. `epub.h`
  gives the entries (`BuildEpubEntries`) for the tests and the fuzz target. Built at `-Os`; checked
  by `tests/epub_tests.inc` (core checks 139 and 140).

- `src/core/html_export.h` and `src/core/html_export.cpp`
  HTML output around the text `epub_xhtml.cpp` writes: the document's head and page rules
  (`kPageRules`: the column, what scrolls on its own, print), a book as one page, a site's index, pages,
  links between them and names (`SitePageNames`: no two the same in any letter case), and tokens
  replaced in one pass (`PageText`, `Join`), a large image's by a piece of the output that is encoded as it is
  written. Built at `-Os`; checked by `tests/html_export_tests.inc`
  (core check 148) through `tests/html_checks.h`.

- `src/common/process_end.h`
  Whether the process ends after the build it makes (`--export`, `--stdin`): `ExportParse` then leaves
  its blocks to the kernel instead of freeing a string an item and cell.
- `src/common/base64.h` and `src/common/base64.cpp`
  Base64 for the images and fonts in an HTML page: 24 bytes a step with AVX2 where the CPU has it
  (asked once), else three by a table (`EncodeBase64Portable`, which the tests hold the vector code
  to, both to a byte-at-a-time encoder). Built at `-O2`.

- `src/core/xml_text.h`, `src/core/xml_text.cpp`, `src/core/export_shared.h` and
  `src/core/export_shared.cpp`
  What the package formats and HTML share: `AppendXmlText` (plain ASCII 16 bytes a step; a run of valid
  multi-byte UTF-8 copied in one loop, `KeptUtf8Run`, under the rule `DecodeUtf8` and the C1 and
  U+FFFE/U+FFFF exclusions give, which `CheckXmlTextUtf8` holds it to: CJK text 46 % fewer
  instructions), `AppendUnsigned` (through `XmlTail::Unsigned`, not `std::to_chars`), and
  `XmlTail`, through which DOCX, PPTX and ODT write their paragraphs, runs, cells and bookmarks (a raw pointer
  into the string's end, a test of the room left a write: a DOCX of code 14.7 % fewer
  instructions, one of tables 12.0 %, than with `std::string::append`, a call into libstdc++
  each); the escaping is one template over its sink, and EPUB keeps the string's append (through
  `XmlTail` its builds took up to 0.9 % more instructions). The anchors and notes of a file (`IndexAnchors`),
  external URLs (`UsableAuthority`, `AppendExternalUrl`: a
  byte's rule from a table, kept bytes copied in runs; `CheckExternalUrls` holds them to the
  byte-at-a-time originals), `WalkBlocks`, `FragmentTarget`, image types and fallback text,
  `PackageDate`, `NameBasedUuid`, and `ZipPackage`: the deflated entries packed on the helper
  threads (`PackJob`, largest first, as many helpers as the input besides the largest entry keeps
  as busy as that one, from 16 KiB of it) and written in order with `ZipWriter::AddPacked`, the
  bytes of a sequential build: on four CPUs tester.md's EPUB 38 % faster, README.md's 15 %, a fresh
  export of README.md 6 %. An entry deflated while it was written (`EntryStream`, DOCX's body) is
  sized without waiting (`PackageEntry::Size`), and the building thread packs the others before
  it waits for the stream's helper. `PackAhead` takes parts that are whole while the builder writes others
  (a PPTX's slides): the helpers deflate them, or the builder at once, and their buffers serve later parts.
  `PackKnown` puts known pieces and the text between them together as one DEFLATE stream: up to 160 bytes of text in a
  stored block, more deflated between them; a text below 32 KB that starts with a known piece
  (`PackageEntry::StartsWith`) is deflated after it, copying from it (`DeflateAfter`).
  Parts of up to a kilobyte that are alike are deflated once a package (`SmallEntries`). Built at `-Os`.

- `src/core/table_columns.h`, `src/core/table_columns.cpp`
  The widths of a table's columns by their content, for a PDF's pages, and for DOCX and ODT, whose readers do not all lay columns out.
  It reads every table's text: a cell shorter than what its column has is only asked, at a few bytes, for
  a longer word (`FindLonger`), and a sentence counts by its bytes. A table of 4,500 cells: 3 % of its DOCX. A table
  whose words do not fit side by side takes a smaller look (`kTableLooks`) before a word is cut, and numbers are looked
  for (`Numbers`, a second reading of the columns it asks about) only when one must be.
  Core check 154.

- `src/core/docx.h`, `src/core/docx.cpp`, `src/core/docx_body.h`, `src/core/docx_body.cpp`,
  `src/core/omml.h`, `src/core/omml.cpp`, `src/core/image_info.h` and `src/core/image_info.cpp`
  DOCX output: `docx.cpp` the build and the package's parts (content types, relationships,
  styles, settings, numbering, notes, footer, core and app properties); `docx_body.cpp` the body
  and the notes (bookmarks, links, lists through numbering instances, quotes and alert boxes,
  code a paragraph a line, tables, inline pictures, Word's notes, the TOC field); `omml.cpp`
  formulas as Office Math from the parser's node tree (only what LibreOffice reads too, no empty
  argument, arguments of operators in a row eight deep); `image_info.cpp` the pixel size of a PNG,
  JPEG or GIF from its header, and a JPEG's EXIF orientation. `docx.h` gives the entries (`BuildDocxEntries`) for the tests and
  the fuzz target. What every table, box, alert or hairline has alike is in a style of `styles.xml`, which
  LibreOffice reads as Word does (borders, cell margins, `w:tblStylePr`); run `scripts/generate_packed_parts.py` after a
  change to one. Built at `-Os` (`omml.cpp` with the math units' `small_step_options`); checked
  by `tests/docx_tests.inc` (core checks 141 and 142) through `tests/docx_checks.h`.

- `src/core/pptx.h`, `src/core/pptx.cpp`, `src/core/pptx_shapes.h` and `src/core/pptx_shapes.cpp`
  PPTX output: `pptx.cpp` the build and the package (masters, layouts and themes a look of the deck,
  properties, notes slides); `pptx_shapes.cpp` a slide's shapes at the places the layout gives them (text
  boxes, lists, code, quotes, tables, pictures, formulas in two forms, links, edges, notes). `pptx.h` gives the
  entries (`BuildPptxEntries`) for the tests and the fuzz target. Built at `-Os`; checked by
  `tests/pptx_tests.inc` (core check 146) through `tests/pptx_checks.h`.

- `src/core/odt.h`, `src/core/odt.cpp`, `src/core/odt_body.h`, `src/core/odt_body.cpp`,
  `src/core/mathml.h` and `src/core/mathml.cpp`
  ODT output: `odt.cpp` the build and the package (fonts, named and list styles, page layouts and
  master pages, header, footer, cover, metadata, LibreOffice's settings, the manifest);
  `odt_body.cpp` the text and its automatic styles (bookmarks, links, lists around tables, quotes as
  paragraphs or boxes, code a paragraph a line, notes in place, the index, frames for pictures and
  formulas); `mathml.cpp` a formula as MathML with its StarMath annotation and the box LibreOffice
  gives it (`MathMlBox`). `odt.h` gives the entries (`BuildOdtEntries`) for the tests and the fuzz
  target. Built at `-Os` (`mathml.cpp` with the math units' `small_step_options`); checked by
  `tests/odt_tests.inc` (core check 149) through `tests/odt_checks.h`.

- `src/core/content_painter.h` and `src/core/content_painter.cpp`
  Draws content streams of the engine's own operators on `src/raster/`'s canvas (`ContentPainter`): the forms of
  DOCX's, PPTX's and ODT's pictures and the pages of PNG output, whose hosts (`ContentHost`) draw text and images.
  A page's upright boxes and rules go on whole pixels (`SnapBoxes`); a form's keep their places.
  Built at `-O2`.

- `src/core/photo_fit.h` and `src/core/photo_fit.cpp`
  Photos of one build (`PhotoFitter`): the size each needs (`Reduce`), the turn (`Turn`), the image cache, what a build may decode
  (`Charge`: before any cache is asked, so that what a build writes never depends on what they hold), and the photos
  made ahead on the helper threads (`FitAhead`, a `HelperJob`; the build takes them by source, size and file size). A photo
  that is not reduced keeps the file's own key: never put the option or a size into the key of another file. The PDF's registry, `PictureStore` and
  `epub_xhtml.cpp` each have one. Built at `-Os`; checked by `tests/photo_tests.inc` (core check 167).

- `src/raster/jpeg_bits.h`, `src/raster/jpeg_bits.cpp`, `src/raster/plane_scale.h`, `src/raster/plane_scale.cpp`, `src/raster/jpeg_encode.h`
  and `src/raster/jpeg_encode.cpp`
  Photos from their DCT coefficients. `jpeg_bits.h` has the bits of a scan (`BitReader`: keep it in a local, by value: an address that
  escapes puts it back in memory, 15 % of a photo) and tables of up to two coefficients a look (`HuffmanTable`). `PlaneScaler` takes a
  component's blocks to the pixels of the reduced picture, a `Part` of the rows a thread, `EncodeJpeg` writes libjpeg-turbo's bytes and
  `TurnLevels` jpegtran's. `ShrinkPhoto` and `TurnPhoto` in `jpeg.cpp` read the file for them, on several threads by its restart markers
  (`PhotoTarget::crew`). Every vector form has a C++ one that core check 167 holds it to. A change of their output needs new goldens from
  libjpeg-turbo, never from RayoMD, and another `photo 3` in `PhotoFitter::Make`. All are built at `-O2`. `MakeLook` runs
  for every small JPEG on a PNG page: measure icons too.

- `src/core/form_raster.h` and `src/core/form_raster.cpp`
  The PNGs of SVG pictures (DOCX, PPTX, ODT): `FormRasterizer` draws a `ConvertSvg` form at two pixels a point
  (text stretched to Helvetica's AFM widths, in the fonts it finds: the theme's TrueType face, `RAYOMD_FONT`, the
  system's Arial or Liberation Sans ..., `font_families.cpp`), its `SvgHost` (Helvetica's metrics, `data:` PNGs decoded
  within 2^30 pixels a build), drawn a band of 128 KB of rows at a time from a `DisplayList` where a palette holds
  its colours, the thread's kept buffers (`Kept`: what passes 8 MiB let go), the kept
  pictures of the process and of the image cache directory (`DrawSvg`, `FindKeptPicture`,
  `KeepDrawnPicture`) and the pictures drawn ahead (`FormRasterizer::Ahead`, a `HelperJob`). Its limits fail
  closed: a picture is drawn whole or not at all. Built at `-O2`, its once-a-picture functions `RAYOMD_COLD`.

- `src/core/png_codec.h` and `src/core/png_codec.cpp`
  The rasterizer's pixels as PNG files and back: `EncodePng` for the pictures that show an image or a gradient
  or have more colours than a palette (a clear or repeated
  row gets its filter without the heuristic's sums and scores, an RGBA row is filtered over its span of
  unclear pixels only, `UnclearSpan`: the bytes the full heuristic gives), `DecodePng`, which reduces a
  picture while it reads it, and `Region`, a buffer kept for its thread. `EncodePngPixels` and
  `DecodePngPixels` (`form_raster.cpp`) are the tests' way in. Built at `-O2`.

- `src/core/face_files.h` and `src/core/face_files.cpp`
  Font files whose outlines the rasterizer draws, mapped read-only (`OpenFaceFile`, `OpenSystemFamily`). Built at
  `-Os`.

- `src/core/page_scene.h`, `src/core/page_raster.cpp`, `src/core/page_text.h`, `src/core/page_text.cpp`,
  `src/core/page_png.h` and `src/core/page_png.cpp`
  PNG pages: `page_scene.h` what `tiny_pdf.cpp` hands over (`PageScene`, `PageSink`; the only one of them it knows),
  `page_raster.cpp` the pages drawn in parallel, each in bands (`PageJob`), pictures at the level they are drawn
  (`PageImages`), what all SVG forms of a build may take together (`FormLimits`, the same for every page whatever
  their order) and `BuildPng`; `page_text.cpp` the faces of a page's fonts and strings of kept letters; `page_png.cpp`
  the files of pages in pixels, from the spans drawn on (`PagePngEncoder`). Built at `-O2`; checked by
  `tests/png_tests.inc` (core check 147), `tests/palette_tests.inc` (core check 150) and against poppler.

- `src/raster/`
  The rasterizer under `content_painter.cpp` (namespace `RayoMd::Raster`): rayomd-gui's `src/gfx` and
  `src/text` core (Apache-2.0, the same authors), anti-aliased scanline rasterizing in bands of
  cells, strokes and dashes, a canvas with clips, masks, opacity and linear gradients that notes the span of
  each row it draws on (`TrackRows`), TrueType outlines (`sfnt.cpp`, `glyf.cpp`; PostScript ones are read in
  `cff.cpp`), every step bounded by a `WorkBudget` (segments and the rows they cross,
  pixels painted, dash pieces, the cancel flag). For PNG pages and pictures also letters as kept masks
  (`glyph_masks.cpp`: lines flattened once for a letter's four phases, `GlyphLines`), a palette of at most 256 colours that a canvas draws in (`palette.cpp`: coverage in 32 steps,
  a ramp a colour over another, which entry a colour gets a matter of what was asked before), drawings kept and drawn
  a band at a time, with where their letters repeat (`display_list.cpp`), small shapes' coverage summed as their lines
  come (`Rasterizer::ResetSmall`, flattened in place by `flatten.h`), and a
  JPEG decoder (`jpeg.cpp`, its SSE2 arithmetic in `jpeg_kernels.cpp` held to C++ forms by core check 147). Its
  kernels (`kernels.cpp`: a row's coverage, solid, span and mask blends, ramps of a palette, bilinear rows) are SSE2 on x86-64
  and AVX2 where the CPU has it (`ActiveKernels`, chosen once), defined exactly in `kernels.h` and held byte
  for byte to the C++ references (`ScalarKernels`) by `CheckRasterKernels`; other targets take the references.
  `kernels.cpp`, `raster.cpp` and `canvas.cpp` are built at `-O2` with `form_raster.cpp` (diagrams.md 11 %
  faster for 17 KB), the stroker, flattener and glyph readers at `-Os` (at `-O2`: 1 % for 11 KB more). Keep
  it in step with rayomd-gui's copy where a fix applies to both.

- `src/core/zip_writer.cpp`, `src/core/xml_check.cpp` and `src/common/crc32.cpp`
  The package formats' container (`ZipWriter`: stored or deflated entries, fixed dates, no ZIP64), the
  check of XML an EPUB may hold (`XmlWellFormed`: well-formed with namespaces, XML 1.0 in UTF-8,
  SVG 1.1's DOCTYPE only, ASCII names; printable ASCII and the stops of text and attribute values
  found 16 bytes a step; bounded, linear but for at most 64 bindings a lookup; SVG images and
  diagrams pass it or are not stored; `tests/verify_cli.py` holds what an EPUB takes to expat on
  2,000 mutated SVGs; `-O2`, as it reads every byte of each SVG: README.md's EPUB 6.2 % faster
  for 3.8 KB) and the CRC-32 (PCLMULQDQ
  folding from 64 bytes where the CPU has it, else slice-by-8, its tables made on first use;
  `-O2`; core check 139 holds both to a bitwise CRC at every start within 16 bytes).

- `src/cli/terminate.cpp`
  The terminate handler in place of libstdc++'s (whose demangler is 61 KB) where `no_unwind.cpp`
  is not linked (Debug builds, other compilers): the same message with the exception's type as
  the ABI names it (`St9bad_alloc`), then `abort()`. Not part of the engine library.

- `src/cli/std_throws.cpp`
  The release CLIs' `std::__throw_*` functions (Linux and MinGW): the error libstdc++ would throw
  is reported as the terminate handler reported it and the process aborts. libstdc++ defines them
  all in one archive member, which links the exception classes, the copy-on-write string of their
  `what()` and `std::system_error`'s categories (45 KB of `rayomd.exe`, 6 KB on Linux). Every one
  the program refers to must be defined there: a missing one links the member, and the link then
  fails on the duplicate definitions.

- `src/cli/no_unwind.cpp` and `src/cli/no_unwind.ld`
  The exception runtime of the Linux (dynamic and static) and the MinGW release CLIs:
  `__cxa_throw` prints the terminate message and aborts, so libgcc's unwinder, the personality
  routine (`_v0`, on MinGW `_seh0`) and the emergency exception pool (a 73 KB allocation at every
  start) are never linked, and on Linux the linker script drops the unwind and exception tables
  nothing reads then (58 KB dynamic, 107 KB static). For the static build it also defines what
  glibc's libc.a calls of the unwinder (`__gcc_personality_v0` for stdio's cleanups,
  `_Unwind_ForcedUnwind` and `_Unwind_GetCFA` for a thread's exit or cancellation, which RayoMD
  never does): a symbol of libgcc_eh.a still referenced would link it again, and the link fails
  on the duplicates. Its terminate handler takes `terminate.cpp`'s place (no exception is ever
  active). The nothrow `operator new` is its own (malloc and the new-handler, null when both
  fail; libstdc++'s caught a throw). Release builds only, as only they compile without
  exceptions; not the engine library. Windows keeps its SEH tables (`.pdata`, `.xdata`): the
  x64 ABI requires them of every function that calls or saves registers.

- `src/win32/main_windows_cli.cpp`
  The Windows CLI: wide paths, `CommandLineToArgvW`, a console program. Its modes mirror
  `main_cli.cpp`; change both. A MinGW cross-build runs under Wine for local checks of the
  CLI glue.

- `src/win32/delay_load.cpp`, `delay_import_pointers.cpp`, `delay_image_load.cpp` and
  `delay_image_import_pointers.cpp`
  System DLLs loaded on first use in GNU and Clang builds: `delay_load.cpp` for
  `CommandLineToArgvW`; `delay_image_*.cpp` for the engine's own Windows imports (OLE,
  Winsock, WinHTTP), which are also linked into `rayomd_engine`.

- `src/win32/string_instances.cpp`
  The `std::string`/`std::wstring` members the MinGW CLI (GCC) calls out of line, instantiated one
  by one: GNU ld keeps every PE function that has SEH unwind data, so libstdc++'s whole
  `string-inst.o` and `wstring-inst.o` were linked for the first member called (32 KB). A member
  not listed links them again without an error; `performance.md` ("Regression and size gate") has
  the command that lists what the objects call.

- `src/win32/rayomd.rc`
  Windows manifest and app icon resources. Keep resource changes localized here.

- `CMakeLists.txt`
  Cross-platform build. Windows and non-Windows builds produce `rayomd`
  (`rayomd.exe` on Windows).
  `rayomd_engine` (alias `rayomd::engine`) is the exporter as a static library for other
  front ends: not built by default, compiled from the same core sources a second time so the
  CLI's link order and `src/hot.ld` placement stay, with `include` and `src` as public include
  directories. rayomd-gui adds this directory with `add_subdirectory`; `tests/engine_consumer`
  builds a program against it the same way. `RAYOMD_TOP_LEVEL` (this directory is the
  top-level project) gates the tests, and `RAYOMD_BUILD_CLI` (default: `RAYOMD_TOP_LEVEL`)
  the command-line executable.

- `VERSION`
  Single source for the release version. CMake compiles it into both command-line
  entry points; update it only for release/versioning work.

- `CONTRIBUTING.md`
  Short contributor guide with project priorities, build/verify commands,
  performance expectations, and versioning rules.

- `third_party/libdeflate/`
  libdeflate v1.26's decompressor, the files it needs and unchanged (MIT): the core
  tests' independent reference for RayoMD's inflater and encoder. No executable links
  it (`EXCLUDE_FROM_ALL`). Its compressor is not vendored.

- `tester.md`
  Main hand-written smoke/regression document. It covers Unicode text, inline
  styles, code, math, tables, nested lists, block quotes, links, local images,
  remote images, and failed image fallbacks.

- tests/verify_cli.py
  Cross-platform black-box correctness verification for an already-built binary.
  Keep building and timing outside this verifier.

- tests/core_tests.cpp
  Unit and PDF-level tests linked against the core sources, with libstdc++'s assertions on
  (`_GLIBCXX_ASSERTIONS`, as the fuzz targets: Arch builds everything so, and an index past a view's end
  stopped its packages of 6.1.0). No test depends on the environment it runs in: `main` clears
  `SOURCE_DATE_EPOCH`, which `makepkg` sets and packages take their date from (it stopped 6.2.0's);
  a test that sets a variable clears it again. The math checks live in
  `tests/math_markdown_tests.inc`, `tests/math_parser_tests.inc`,
  `tests/math_layout_tests.inc`, and `tests/no_math_golden.inc`, which it includes;
  `tests/inline_lookahead_tests.inc` holds the checks of the inline parser's
  look-ahead tables, `tests/parse_limits_tests.inc` the parser's limits on hostile input
  (`CheckParseLimits`) and the golden digests of what they must leave alone, and
  `tests/hardening_tests.inc` those of hostile and abandoned builds (cancellation, files that
  are no regular files, fonts changed after loading, image containment, cache permissions, the
  decode budget and the SVG `data:` image cache); `tests/dialect_tests.inc` checks Obsidian's
  dialect, `tests/mermaid_tests.inc` the Mermaid diagrams (syntax, refusals, layout
  invariants, golden SVG digests, conversion, limits; the later types in the
  `tests/mermaid_<type>_tests.inc` it includes), `tests/long_page_tests.inc` the long
  pages of `--page-size=WIDTHxauto` (boxes, fits, page numbers and bands, books, the source map),
  `tests/page_notes_tests.inc` footnotes at the foot of the page in both renderers (each note
  on its reference's page, by the links' destinations; tables, books, PDF/UA, the source map),
  `tests/page_look_tests.inc` how code, quotes, lists, tables and headings stand on the pages (places
  and colours read from the operators),
  and `tests/print_tests.inc` print output (`--black-text` against the default PDF in both
  renderers, `--hide-tags`); `tests/bidi_tests.inc`, `tests/shaping_tests.inc` and `tests/right_text_tests.inc` text
  from the right, from the algorithm and the fonts' tables to the places of letters on a page; `tests/epub_tests.inc` and `tests/docx_tests.inc` the EPUB and DOCX
  writers, `tests/deck_tests.inc` how a deck is read (syntaxes, directives, limits), `tests/slides_tests.inc`
  slides as PDF (places, sizes, colours, PDF/UA), `tests/right_slides_tests.inc` those with text from the right, `tests/pptx_tests.inc`, `tests/odt_tests.inc`,
  `tests/html_export_tests.inc` and `tests/png_tests.inc` the writers of those formats, `tests/photo_tests.inc` photos turned and
  reduced (against libjpeg-turbo's bytes), `tests/spoken_tests.inc` formulas
  in words, `tests/tagged_two_tests.inc` PDF/UA-2 (the element of every kind of link, `/Ref`, MathML files, late images), `tests/palette_tests.inc`
  drawings in a palette and in bands with their encoder, `tests/packed_parts_tests.inc` the parts deflated ahead.
  DOCX, PPTX, ODT, HTML and tagged PDFs
  are held to `tests/<format>_checks.h` (`tagged_checks.h`), which the fuzz targets share.

- `tests/fuzz/`
  libFuzzer targets of the engine's untrusted-input entry points (`fuzz_targets.h`): Markdown
  through `BuildPdf` (the first two bytes choose the options, the third, the text's first, more)
  and as an EPUB (`buildepub`), a DOCX (`builddocx`), an ODT (`buildodt`), an HTML page (`buildhtml`),
  PNG pages (`buildpng`) and slides, PDF and PPTX (`builddeck`), books of up to eight files through every
  format that takes them (`buildbook`: files split at NUL bytes, every third in a subfolder, parts),
  `PdfSource::Inspect`, pages of PDF files copied and opened again (`pdfpage`), `ParseTheme`
  and builds with its theme, TrueType and OpenType fonts loaded and subset as a theme's font,
  bare CFF, image decoding, JPEG files through PNG pages' decoder (`jpeg`) and as a document's photos (`photo`), a word in a font of any tables (`shaping`),
  SVG through both hosts, Mermaid diagrams through `Mermaid::ToSvg`
  and `ConvertSvg`, formulas in words and as MathML (`math`), and `--serve --json`'s request lines (`serve_request`, `fuzz_serve.cpp`).
  `fuzz_internal.cpp` compiles `tiny_pdf.cpp` inside itself to reach its internal names (and reads fonts into memory instead of
  mapping them, so ASan sees overreads); each target runs on a 2 MiB stack. `-DRAYOMD_FUZZ=ON` with
  clang builds `rayomd-fuzz-<target>` (ASan, UBSan); `tests/fuzz/run.sh BUILD SECONDS` runs them on
  the corpus `seeds.py collect` makes (-timeout=10, -rss_limit_mb=2048). Every test build on Linux
  builds `rayomd-fuzz-replay`, the ctest entry that runs `tests/fuzz/regressions/<target>/` and
  `tests/fuzz/seeds/<target>/` through the same targets without libFuzzer (`buildepub`,
  `builddocx`, `buildodt`, `buildhtml` and `buildpng` also those of `buildpdf`, whose input they take, `jpeg`
  and `photo` those of `image`); a `.rep` regression
  describes a large input in a few lines (`replay_main.cpp`). Add each input a fuzzer finds there,
  minimized, with the fix. The seeds are synthetic (`seeds.py generate`: no third-party font data).

- tools/benchmark.py
  Maintained entry point for run, A/B (warm engine and fresh process),
  competitor (`competitors-slides`: Marp CLI, Slidev and Pandoc's PPTX), and reversible-profile performance
  workflows. Focused implementations remain under scripts/.

- docs/slides_marp.md and docs/slides_slidev.md
  Sample decks of both syntaxes, ten and sixteen slides, that the tests, the comparison and `src/hot.ld` read.

- `.github/workflows/`
  GitHub Actions for Linux/Windows CI, repository hygiene, fuzzing, and CodeQL. Keep
  README badges aligned with workflow filenames when adding or renaming checks.

- docs/assets/branding/ and docs/assets/demo/
  Project branding sources and demo media, kept separate.

- `docs/development/`
  Source-coupled performance workflow, format profiles, the contracts of native math, Mermaid diagrams, slides
  and every output format besides PDF, and architecture decisions.

- [GitHub wiki](https://github.com/Butterski/rayomd/wiki)
  User guides, dated benchmark reports, and optimization research. Wiki history
  is context, not a mandate to keep old experiments alive.

## Build And Verify

Windows release build:

```sh
cmake -S . -B build/windows -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build/windows --config Release
```

Linux release build:

```sh
cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux --config Release
```

The default Linux build intentionally avoids a libcurl runtime dependency. Use
`-DRAYOMD_USE_CURL=ON` only when producing a Linux build that should fetch
HTTP/HTTPS images and can target a known distro/libcurl baseline. Release builds link
libstdc++ and libgcc statically and do without libm (`exact_math.h`), so the binary needs only libc.
`-DRAYOMD_STATIC=ON` links glibc in as well: the static release asset, about
0.95 MB larger and 0.3 ms faster to start, with no runtime dependency. It is linked
`-static-pie`, position-independent like the dynamic build so the kernel loads it at a random
address (up to 0.04 ms of a fresh start more than plain `-static`'s fixed-address ET_EXEC). Not with
`-static-libgcc`/`-static-libstdc++`, after which GCC 13 links libc dynamically under
`-static-pie`; CI checks the result with `readelf` (no INTERP or NEEDED, Type DYN), as `ldd`
calls a static-pie "statically linked" and succeeds.
`-DRAYOMD_SERVE_JSON=OFF` leaves out `--serve --json` (`src/cli/serve_request.cpp` and the
session loop, behind `#if RAYOMD_SERVE_JSON` in both command lines): 12,360 bytes less on Linux,
exactly the binary without the protocol, every PDF the same. Such a build answers
`--serve --json` with exit 2 and `--doctor` prints `serve_json=disabled`, which
`tests/verify_cli.py` reads; CI builds and verifies it. Releases keep the default, ON.
`-DRAYOMD_EMOJI=OFF` leaves out emoji in colour (`emoji.cpp`, `color_font.cpp`, `emoji_fonts.cpp`, `color_tile.cpp`, and behind
`#if RAYOMD_EMOJI` what calls them): 77,824 bytes less on Linux, every document without `--emoji` the same. Such a build answers
`--emoji` with exit 2 and `--doctor` prints `emoji=disabled`, which `tests/verify_cli.py` reads; CI builds and verifies it. In the
engine library `PdfOptions::emoji` stays and does nothing. The core tests need the default, ON, as releases have it.
`-DRAYOMD_FORMATS=pdf` or any list of `pdf;epub;docx;pptx;odt;html;png` (the default, all of them) compiles
some output formats: the others' sources are left out, by lists in `CMakeLists.txt` for what one format has alone
(`RAYOMD_<FORMAT>_SOURCES`) and what some share (`RAYOMD_PACKAGE_SOURCES`, `RAYOMD_XHTML_SOURCES`,
`RAYOMD_OPC_SOURCES`, `RAYOMD_OFFICE_SOURCES`, `RAYOMD_RASTER_SOURCES`). PPTX and PNG are pages, so either keeps the
page layout; the others go without it (`RAYOMD_PDF_ONLY_SOURCES`), those that draw pictures with a few of its
units (`RAYOMD_RASTER_CORE_SOURCES`). A build without PDF has no session. The command lines refuse a format they
lack (exit 2) and `--doctor` prints `formats=`. A unit goes into the narrowest list whose formats call it. The core
tests and fuzz targets need every format; CI builds and verifies each edition.

CMake 3.21 or newer can use the presets of `CMakePresets.json` instead: `release`
(`build/linux`), `release-static`, `release-curl`, `asan` (AddressSanitizer and
UBSan), `tsan` and, on Windows, `windows-mingw`; each writes `compile_commands.json`.

```sh
cmake --preset release && cmake --build --preset release && ctest --preset release
```

Cross-platform CLI verification (after building):

```sh
python3 tests/verify_cli.py --binary build/linux/rayomd
python tests/verify_cli.py --binary build/windows/rayomd.exe
```

Native benchmark examples:

```sh
build/linux/rayomd --bench tester.md benchmark-output/manual 1000 modern normal
build/windows/rayomd.exe --bench tester.md benchmark-output/manual 1000 modern normal
```

Performance watcher examples:

```sh
python tools/benchmark.py run -- --binary build/windows/rayomd.exe --platform windows --suite watch --label local
python3 tools/benchmark.py run -- --binary build/linux/rayomd --platform linux-wsl --suite watch --label local
```

When performance is part of the task, record before/after numbers. Do not keep a
change that improves one tiny case but clearly regresses larger documents,
batching, or memory without calling out the tradeoff.

GitHub CI entry points:

- `.github/workflows/ci.yml`
  Builds and smokes the Linux native CLI plus the Windows MinGW CLI, and builds, checks and
  installs the Arch package from the checkout with `makepkg`, whose flags and environment have
  failed tests that pass everywhere else.

- `.github/workflows/hygiene.yml`
  Checks release files, script syntax, local README targets, and generated
  output exclusions.

- `.github/workflows/codeql.yml`
  Runs C++ CodeQL analysis on the Linux native build path.

- `.github/workflows/fuzz.yml`
  Builds the libFuzzer targets with clang on Arch, replays the regressions and seeds under ASan
  and UBSan, and runs each target 60 s on the seed corpus; any crash, timeout or OOM fails it.

- `.github/workflows/release.yml`
  Packages default Linux, curl-enabled Linux, static Linux and Windows artifacts for matching
  version bumps, `v<VERSION>` tags, and manual dispatch; keep `VERSION` and package contents
  aligned. Archives are packed at zopfli strength (`pigz -11` for the `.tar.gz`, 7-Zip's
  `-mx=9 -mpass=15` for the `.zip`): the same formats, 29 to 52 KB smaller each than `tar -z`
  and zlib's level 6 (5.2.5's binaries). Its `container` job builds `ghcr.io/butterski/rayomd`
  (`packaging/container/Dockerfile`: the static asset on `scratch` with DejaVu Sans) from that
  asset, smoke-tests and pushes it, and adds its size to the release notes.

## Benchmark And Documentation Rules

- `README.md` describes every user-visible feature in its Features section, each with a
  short, working example; keep that section in step when a feature is added or changes.
  Complete flag tables, exit codes, build variants, API details and benchmark methodology
  stay in the GitHub wiki.
- When user-visible behavior changes, update the relevant wiki page and the README's
  Features section.
- Update `VERSION` and the README version badge together when preparing a
  release.
- Keep benchmark claims dated and scoped.
- Distinguish warm `--bench` timings from end-to-end export and batch timings.
- Mention Linux storage location when reporting WSL/Linux batch numbers.
- Keep raw generated reports under ignored `benchmark-output/`, not source.
- The wiki commercial benchmark campaign is archival
  marketing-safe wording and caveats. Do not copy raw headline numbers without
  the caveats about synthetic corpora, warm `--bench` versus end-to-end I/O,
  and Linux storage location.

## Performance Guardrails

- Keep the default native path dependency-light.
- Linux release builds link the C++ runtime statically with `--gc-sections`: a process
  starts 0.6 ms sooner and warm builds run 5 % faster than with `libstdc++.so`. Keep
  iostreams (`<iostream>`, `<fstream>`, `<sstream>`) out of the CLI and the core: they
  pull about 460 KB of locale and stream code into that build. Use `RayoMd::File` and
  C stdio, without the printf family (`snprintf`, `swprintf`, `fprintf`) in code the Windows build
  links: libstdc++ makes them MinGW's own formatter and gdtoa (30 KB of `rayomd.exe`); write
  numbers with `std::to_chars` or by hand (`std::to_string` and `to_chars` for integers are
  header code). `strtod` links MinGW's too (gdtoa's parser, 17 KB): it is in `export_options.cpp`
  only.
- Release builds compile without exceptions and RTTI on Windows and Linux, on Linux also without
  unwind tables (221 KB of the 1.74 MB binary): never write `try`, `catch`, `throw`,
  `dynamic_cast` or `typeid`. An
  exception the C++ runtime throws (`std::bad_alloc`) ends the process, as it did before: in the
  release command lines where it is made (`src/cli/std_throws.cpp` for libstdc++'s
  `std::__throw_*`, `src/cli/no_unwind.cpp`'s `__cxa_throw` for the rest, Linux and MinGW),
  in Debug builds through the command lines' own terminate handler
  (`src/cli/terminate.cpp`, the only `-fexceptions` file; libstdc++'s links the C++ demangler,
  61 KB). A call-graph profile with
  `perf --call-graph=dwarf` needs a build with `-fasynchronous-unwind-tables`, and without
  `src/cli/no_unwind.ld`, which drops the unwind tables of the dynamic release.
- Fonts are mapped read-only (`FileBytes`); read font data in place instead of copying
  the file.
- `TtfFont` is allocated by its own `operator new` (calloc) or lives in static storage:
  its 128 KB width cache relies on starting zeroed. Never put one on the stack. The cache
  is read by code point (`CodepointWidth`) and by CID (`WidthForCid`); both must keep the
  rule of `CidForCodepoint`.
- A PNG with transparency is decoded a row at a time: `ZlibReader` hands out each row
  from a window of the last 32 KB and a chunk, and the filtered colour and alpha rows go
  straight into `ImagePlanesEncoder`'s segment buffers, which are reused once compressed,
  so no plane is held whole. The encoder, its segment schedule and history, and the filter
  heuristic all decide the image bytes; change them only on purpose. A segment's bytes are
  published with release order after they are written; on a decode error the encoder's
  destructor abandons the planes and waits for its helpers. From `kImageThreadPixels`,
  helpers join in for each usable CPU (the affinity mask) that no other decode of the
  process holds, within the decode's share of the pool's three, so a busy batch asks for
  none. An encoder's buffers are what the last encoder on its thread left (`KeptMemory`, at most
  16 MiB, its segment region on 2 MB pages, `MADV_HUGEPAGE` on Linux), which saves most of a
  fresh process's page faults.
- `WriteFixed2` may overwrite all `kFixed2MaxChars` bytes from where it starts (an operand under
  10,000 writes ".dd" after its digits whether it has decimals or not), within the room every
  caller must leave; never call it where bytes after the number must survive.
- Avoid adding large runtimes, browser engines, TeX stacks, or heavy document
  libraries to the native package.
- Reuse output buffers in batch/server paths where practical.
- A per-thread object with a destructor is `RAYOMD_THREAD_OBJECT(Type, name)`
  (`src/common/thread_object.h`), never a plain `static thread_local`: MinGW's emulated TLS frees
  a thread's storage before the C++ thread_local destructors run (GCC PR 80816), which crashed
  every batch worker and build thread as it ended. Elsewhere the macro is the same `static
  thread_local`; on MinGW the object lives on the heap and a fiber-local storage callback destroys
  it. Trivially destructible thread_locals (flags, pointers) need nothing. Core check 136.
- Be careful with per-line/per-span heap allocation in `tiny_pdf.cpp`.
- Page content is rendered straight into the caller's output buffer and
  `PdfObjects::BuildInto` assembles the file in place around it. Do not go back
  to one string per page: allocating and freeing those buffers cost 7-15 % of a
  warm build on Windows. Each page's content starts after a gap (`NewPage`'s
  `StartPageContent`): what the thread's last build put before it (`PdfObjects::LeaveGaps`,
  off for `--black-text` and `--compress`), so a build of the same layout moves no content;
  `pageStarts[k]` is where page k's content starts, and page k ends at `pageStarts[k + 1]`
  less `PageGapBefore(k + 1)`, not at the next start. Code that reads the content between
  pages must take the gap out or turn the gaps off; the gap's last byte is the byte the page
  would follow without it (PDF/UA's `StructTree::NewLine` reads it). Core check 62 builds
  every option profile on a warm thread against a new one.
- Paragraph text is parsed and wrapped as flat runs (`InlineRuns`, `AsciiRuns`,
  `StyledRuns`): one text buffer per paragraph, reused from paragraph to
  paragraph. Keep a string or vector per span, word, or line off these paths.
- Every look-ahead of the inline parser goes through `InlineScanner`, which
  answers from tables once a paragraph has spent its byte budget. A new scan
  that runs "to the end for every opener" must go there too, or text with
  thousands of unterminated openers becomes quadratic again. Matchers outside it
  (bare URLs, shortcut references) must fail in constant time or never rescan
  text: `CheckInlineLookahead` holds a megabyte of `http://(` and 120,000 `[`.
- What the parser adds to a document beyond its text is bounded for the whole document by
  `ParseBudget` (`inline_markdown.h`), which `ParseMarkdown` keeps for its thread and every
  nested level and footnote shares, so nesting cannot multiply it: the destination bytes resolved
  references copy in (twice the document and 1 MiB; a definition's destination has at most
  `kMaxReferenceDestinationBytes`) and the empty cells that complete short table rows (2^19, as
  in cmark-gfm; a table header has at most `kMaxTableColumns` cells, and a data row is split up
  to its header's cells only, so a line of pipes makes no more; HTML tables take theirs from the
  same budget, `TakePaddedCells`, and one past it is read as text). Past a budget the input
  stays text. A new expansion that copies or pads must draw on it. Rewrites of text go into a new
  buffer in one pass (`NormalizeSymbols`), never `std::string::replace` in a loop.
- Prefer measured changes over plausible micro-optimizations.
- `src/core/tiny_pdf.cpp` sits at GCC's `-O3` inline-unit-growth limit, so any edit
  can move which hot calls get inlined. Profile the hot paths after a change; mark
  hot helpers `RAYOMD_HOT_INLINE` and hot lambdas `RAYOMD_HOT_LAMBDA`, and keep rare
  paths in `RAYOMD_COLD` functions that do not call small hot helpers directly.
  `TailWriter::Lit` and `Bytes` are always inlined: left to GCC, a call for each
  one-byte separator cost 1.6 % of a warm build; so is `PdfObjects::WriteTail`'s `text` (page
  footnotes' code had left one more of its calls out of line). A new cold feature goes into a
  translation unit of its own behind a small interface, as `theme.cpp` does: inside
  `tiny_pdf.cpp`, the theme layout moved `std::string::push_back` and appends of the
  link annotations out of line (+2.6 % instructions on `baseline.md`). Write output
  that grows by pieces through `TailWriter` (`XmlTail` in the package formats' writers), not
  per-byte `push_back`. A `TailWriter` writes past the string's size until it ends: nothing else
  may append to that string meanwhile. Grow a string that is then written whole with
  `ResizeForOverwrite` (`src/common/string_growth.h`), not `resize` (which fills it).
- `math_parser.cpp`, `math_layout.cpp`, `cff.cpp` and `omml.cpp` stay at `-Os` but take GCC's
  `small_step_options` (`CMakeLists.txt`): `-mstringop-strategy=vector_loop` and
  `--param=max-inline-insns-size=12`. At plain `-Os` their small struct copies and zeroing are
  `rep movs`/`rep stos` and every one-line helper a call (tester.md x700 10.8 % slower). A unit
  that runs a step a node or a glyph and must stay small belongs there, not at `-O2` (52 KB for
  math). `MathFormula::Layout`'s parse arena is the thread's (`RAYOMD_THREAD_OBJECT`).
- Keep image caches bounded. Image support can dominate memory on large or many
  remote images.
- Linux benchmarks are much faster on native/ext4 storage than on `/mnt/*` WSL
  mounts. State the storage location when reporting Linux benchmark numbers.

## Correctness Guardrails

- Native mode should fail gracefully. Missing images, unsupported image formats,
  and unavailable URLs should produce fallback text, not crash.
- Keep ASCII and Latin documents on the standard-font path when possible. A document whose
  characters all have a WinAnsiEncoding code is transcoded once in `BuildPdf`
  (`TranscodeToWinAnsi`); link targets, image paths and formula sources go back to UTF-8
  where they leave the renderer (`WinAnsiToUtf8`).
- Preserve Unicode output by loading/subsetting a system font when needed, TrueType or
  OpenType/CFF (`RAYOMD_FONT`, then known per-OS paths, then a bounded scan of the font
  directories). Without any font, the document degrades to the standard fonts
  and `BuildResult::missingCharacters` counts what they could not show; never
  fail the export for a missing font.
- A document the system font lacks characters of is laid out in it only up to the first block
  that drew one (`Renderer::ProbeFallback`); the fallback font `GuessFallbackFont` picks from the
  source then draws it, and `NeedsRebuild` keeps that build only when the system font's choice
  could not differ (`kLayoutChars`, `FallbackChoice::stable`). Anything new that layout paints in
  the document's font besides the text (numbers, marks, substitutes) must be in `kLayoutChars`,
  or set a flag that makes the guess unstable, as formulas (`MathPool::LaidOut`) and SVG text
  (`ImageRegistry::SvgAttempted`) do; a theme's bands and cover, PDF/A and PDF/UA page numbers
  and URL images turn the probe off (`FallbackGuessAllowed`). Compare such changes on CJK
  documents in both fallback fonts (`docs/development/performance.md`, *Comparing whole PDFs*).
- Keep PDF syntax valid: object ids, xrefs, page resources, image XObjects, and
  link annotations must remain consistent.
- `BuildOptions::sourcePath` matters for relative images; pass it from every
  file-based caller.
- A caller abandons a build by setting `PdfOptions::cancel` (rayomd-gui does, for previews no
  longer wanted): `BuildPdf` and `BuildBookPdf` then return `BuildError::Cancelled` without a
  PDF. `BuildCancelled()` in `tiny_pdf.cpp` reads the flag of the build running on its thread
  (`CancelScope`); the block loop, table rows, code lines, a book's files, PNG rows, URL fetches
  and SVG conversion (`SvgHost::Cancelled`) ask it. A new loop that can run long asks it too. It
  is out of line: inlined at its call sites it grew `tiny_pdf.cpp` past GCC's inlining budget
  (+0.54 % instructions on README.md). Work a cancel cut short is never cached: a cancelled
  image decode is no failed image (`StoreFailure` is skipped). The parser itself does not stop,
  about 7 ms per MB of Markdown.
- Keep visible link text and annotation rectangles aligned when changing text
  wrapping, painting, or page splitting.
- A word is the text between two white spaces of the source, also across emphasis,
  code, and link boundaries. Never insert a space or break a line inside it; only a
  word wider than the line is cut, behind a '/' or '-' in the last third of the line, else by character
  (`WordPartEnd`; long lines of code at blanks first, `CodeRowEnd`).
- Standard-font text is measured with the exact AFM advances of the font that shows
  it (`kStandardWordAdvances`); keep wrapping, painting, and link rectangles on them.
- Everything is compiled with `-ffp-contract=off`: without it GCC fuses multiply-adds where the target has them
  (`-march=native`, the `amd64v3` GCC of GitHub's Ubuntu runners, ARM), and a file then depends on the build, vector
  code no longer on its C++ reference (`emoji: a row in avx2` failed on the runner alone). To see what another
  target does, build with `-DCMAKE_CXX_FLAGS=-march=x86-64-v3`.
- A performance change must not change PDF bytes unless that is its stated
  purpose. Line breaks and coordinates come from floating-point sums, so keep
  the order of those additions when restructuring wrapping or measuring code,
  and compare whole PDFs before and after (see `docs/development/performance.md`).

## Packaging And Licensing

- Default Windows release should be a single `rayomd.exe` where
  possible.
- Default Linux release should be a compact `rayomd` CLI binary.
- `packaging/arch/` holds the Arch Linux PKGBUILDs (`rayomd` from the source tag, with
  curl; `rayomd-bin` from the static release asset) and their `.SRCINFO`. Do not bump them by hand:
  the release workflow's `arch` job runs `packaging/arch/update.sh <version>` (pkgver,
  pkgrel, sha256sums, `.SRCINFO`), builds, checks and smoke-tests both packages on Arch,
  commits the result to the default branch and, when the `AUR_SSH_PRIVATE_KEY` secret is
  set, pushes both to the AUR. `publish` and `arch` run only for `master`/`main` or a tag and in
  the `release` environment, which holds that secret (with its protection rules in the
  repository settings); a manual run on another branch builds but publishes nothing.
- `skills/rayomd/` is the Agent Skill (agentskills.io format: `SKILL.md`,
  `references/syntax.md`) for agents that make PDFs with the CLI. Not built; keep its commands
  and the report's fields in step with `PrintUsage` and README, its syntax reference with
  README's Features and Boundaries; `skills-ref validate skills/rayomd` checks it.
- RayoMD's own code is licensed under Apache-2.0. Keep `LICENSE`,
  `NOTICE`, README license wording, and SPDX headers aligned when changing
  licensing metadata.
- Keep generated build trees, benchmark outputs, PDFs, and temporary corpora out
  of source unless the user explicitly asks to track a specific artifact.

## Change Style

- Match the existing C++17 style.
- Keep changes scoped to the touched subsystem.
- Prefer standard library and platform APIs already in use over new
  dependencies.
- Add small helper functions when they reduce repeated PDF/string/layout logic.
- Avoid broad refactors unless needed for a measured performance or correctness
  issue.
- Use structured parsers/APIs when available instead of ad hoc string surgery.
- Protect user changes in the working tree. Check `git status --short` before
  editing and do not revert unrelated work.
