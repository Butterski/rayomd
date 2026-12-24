# Native slides

RayoMD reads slide decks written in **Marp's** and in **Slidev's** Markdown and draws a page, a slide
or an image each: a PDF of slides, a PPTX ([native_pptx.md](native_pptx.md)), PNGs
([native_png.md](native_png.md)). There is no browser and no CSS: the tools' built-in themes are tables
of type sizes, distances and colours read off the tools' own style sheets, and a slide's text is laid out
by them.

This file is the engineering contract. Keep it accurate when the reader, the layouts or the options
change.

## What is a deck

| `--slides…` (`PdfOptions::slides`) | PDF, PNG | PPTX |
|---|---|---|
| none (`Auto`) | slides when the front matter has `marp: true` | slides |
| `--slides` (`On`) | slides | slides |
| `--slides=marp`, `--slides=slidev` | slides, in that syntax | slides, in that syntax |
| `--no-slides` (`Off`) | pages | slides |

EPUB, DOCX, ODT and HTML read a deck as an ordinary document. PDF/UA has no slides: with `--pdfua` a
deck is pages. A book is never slides. A file exported as pages that shows Slidev's own Markdown (a front
matter after the first with `layout` or `transition`, a line `::right::`, outside of code) has the command lines
say so on standard error: "looks like a Slidev deck; --slides makes slides of it" (`LooksLikeSlidev`).

The syntax, unless it is given: a front matter with `marp`, another key Marp alone has (`paginate`, `headingDivider`,
`header`, `size`, ...), the theme `gaia` or `uncover`, or the class `lead` or `invert` is Marp's; one with any other
theme but `default`, which both have, or with `layout`, `transition`, `mdc`, `colorSchema`, `canvasWidth`,
`aspectRatio`, `routerMode`, `drawings`, `highlighter`, `lineNumbers`, `background`, `class`, `info`, `fonts`,
`favicon`, `addons`, `defaults` or another key Slidev alone has, a line `::name::`, or a later `---` followed by a
front matter with a key Slidev knows, is Slidev's; anything else Marp's. A document without `marp` that has no separator and at least two
headings of level 1 or 2 is divided before those (a link target, `<a id>`, goes with the heading after it), so
that an ordinary document gives useful slides.

## Guarantees

- **Other documents do not change.** Without `marp: true` and without the options above every build
  gives the bytes it gave (one test of the first byte a build).
- **Every slide is one page**, also a blank one, of the deck's size, and nothing is drawn outside its
  content box but the pictures and edges the theme puts there. A slide with more than fits is made
  smaller until it does.
- **One parse serves the deck**: link reference definitions, footnotes and heading anchors work across
  slides.
- **Time is linear in the input**, however hostile: every search ahead is bounded or its failure
  remembered (`Finder`, `FenceEnd`, `FrontMatters`, `SkipCode`, `SkipMath`), and each limit below has a defined
  result.
- The same input and options give the same bytes.

## Reading (`src/core/deck.h`, `deck.cpp`)

`ReadDeck` passes over the source once. It gives the Markdown to parse and keeps, by line of that text,
what the parser would drop; after the parse `DivideDeck` divides the top-level blocks into slides by the
line each begins on. In a Marp deck every line stays in its place; a Slidev deck's front matters leave
the text, and `Deck::lines` has the source line of every line for the source map.

Code, fenced or indented, code spans, HTML blocks and in Slidev formulas hide what looks like syntax in them; a
fence may begin on a list item's line and ends with that item. A comment hides what is in it, also separators.
In Marp a fence or a comment that nothing closes runs to the end of the document, as in CommonMark; in Slidev,
which cuts a deck into slides first, to the next separator, before which the line that closes it is then written.

### Marp

Slides are parted by the rules of the top level (`---`, `***`, `___`; `<hr>` is a rule on the slide) and
before the headings of `headingDivider`, where the slide has a block already.

A comment that begins with `key: value` and has a key Marp knows holds directives, as the front matter
does:

- Of the deck, the last one wins: `theme` (`default`, `gaia`, `uncover`; any other name is `default`),
  `size` (`16:9`, `4:3`), `headingDivider` (a level N: 1 to N; a list: those), `lang`, `title`, `author`,
  `description`, `keywords` (the document's metadata). `style`, `math`, `url`, `image` and `marp` are
  taken and do nothing.
- Of a slide and all later ones, or with a leading `_` of that slide alone: `paginate` (`true`, `false`,
  `hold`, `skip`, as Marp counts them; numbers start at 1), `header`, `footer` (plain text of their
  Markdown, without its images), `class` (`invert`; in gaia also `lead` and `gaia`), `backgroundColor`, `backgroundImage`
  (`url(…)`), `backgroundSize`, `color`. `backgroundPosition`, `backgroundRepeat` and `transition` are
  taken and do nothing.

`<!-- fit -->` in a heading makes it as wide as the slide's content. Comments that begin with
`prettier-ignore`, `markdownlint-` or `lint ` are dropped. Every other comment is a presenter's note.

Images: `![bg](a.png)` is a background and leaves the text. Its keywords: `cover` (the default), `contain`
or `fit`, `auto`, `N%` (of its area's width), `w:`, `h:`, `left` or `right` with or without `:N%`,
`vertical`; several share the area side by side, or one below the other. `![w:200 h:3em](a.png)` sizes an
image in the text, in CSS units or percent of the text's width. Filters are dropped. `![bg](#123)` and
`![](white)` set the slide's colours.

Marp keeps the line breaks of a paragraph: a line that goes on in the next one, both text of one paragraph, item
or quote, gets two spaces at its end, or `<br>` where the paragraph has emphasis or links, which may go over
the line's end (`WriteBreak`). None is written within a code span, a formula, a tag or a link's target, nor after
the mark of an alert or a definition.

### Slidev

Slides are parted by lines that begin with `---`, wherever they stand outside code and comments (`---` under
a line of text is a separator, not a heading). The lines after one are the slide's front matter when the
separator is not longer than three dashes, the next line is not blank, a line `---` closes them, and they
begin with a key (or with a comment and have a key Slidev knows). A ` ```yaml ` block before anything else
on a slide is its front matter too.

- Of the deck, in the first slide's front matter: `theme` (`seriph`, `@slidev/theme-seriph`, else
  `default`), `aspectRatio` (`16/9`, `4:3`, `1.6`; 0.3 to 4), `canvasWidth` (100 to 10,000, 980 without),
  `colorSchema: dark`, `defaults`, and the metadata as in any document.
- Of a slide: `layout`, `class` (`text-left`, `text-center`, `text-right`), `background` (a colour or a
  picture), `image`, `backgroundSize`, `imageForeground: dark`, `url`, `zoom` (0.1 to 5), `hide` or
  `disabled`, `title`, `level` and `hideInToc` (for `<Toc>`), `src`.
- `::left::`, `::right::`, `::bottom::`, `::default::` begin the parts of `two-cols` and `two-cols-header`.
- The last comment of a slide, with nothing after it, is its note.

`src: file.md#2,5-7` puts that file's slides, or those of the range, in the slide's place, the importing
slide's keys winning over theirs. The file is found from the deck's folder, or the importing file's, or
with a leading `/` from the deck's folder, through the same confinement as Obsidian's notes (`Vault`): never
outside that folder. Relative image paths, also of a `background`, start at the folder of the file that names them;
its footnote labels are its own. A file that is missing, outside, imported by itself or past a limit shows its path.

Components are left out and what they hold stays; every step of an animation is shown (`<v-click>`,
`v-clicks`); of a ` ````md magic-move ` block the last step. `<Link to="3">`, `[…](/3)` and the entries of `<Toc>`, a
list of the slides' titles, go to `#slide.3`, which no heading's anchor can be; `<Youtube>` and `<Tweet>` are links. `/picture.png` is
`public/picture.png`. `<<< @/file` stays text.

## The themes (`src/core/deck_looks.h`, `deck_looks.cpp`)

A slide is 540 points high and 960 (16:9), 720 (4:3) or 540 times the aspect ratio wide. A CSS pixel is
0.75 points in Marp's decks and the width over `canvasWidth` in Slidev's. `DeckStyle` has a theme's type and
spaces in those pixels, with what its style sheet gives in `em` worked out; `FrameOf` the parts of a slide by its
layout, `ColorsOf` the colours of a look. The spaces above and below blocks collapse as margins do
(`SpaceBetween`).

| | default | gaia | uncover | Slidev's default, seriph |
|---|---|---|---|---|
| text, its line | 29, 43.5 | 35, 47.25 | 40, 56 | 17.6, 24 |
| space at each letter | | 1.25 | 3 (small headings 2 and 1) | |
| level 1 and 2 headings | 46.4, 37.7 bold | 63, 52.5 bold | 80, 68 bold | 36, 30 regular; 60 and 96 by layout |
| lists: indent, space between items | 58, 7.25 | 40, 10.5 | 40, none; at the left | 22.9, none in lines of 31.7; square bullets |
| code in text | 85 % on a round tile, 100 % in headings | 80 % on dark, never broken | 100 % on pale | 90 % on pale |
| code | 24.65 in a frame | 24.5 on dark | 28 on pale | 12, Vitesse's colours |
| quotes | grey, a bar | marks at both ends | 90 %, centred, large pale marks | 80 % on a tile with a thin bar |
| tables | a grid, every second row tinted | a solid head, the odd rows tinted | centred, open: 3 below the head, 1 between rows | rules below rows, a regular head, as wide as the column |
| besides | | two faint halves behind it | a corner behind the number | the paragraph after a title at half its colour; statements and facts bold; links in the text's colour over dashes; a cover's picture darker towards its foot; `layout: none` in a browser's bare 16 |

A table's text has the size of the slide's, its columns the widths their cells take on one line; one wider than
its place gives each column what its longest word needs and shares the rest (`ColumnWidths`); where those words
together are wider than it, the widest columns alone give way, down to one width.

Headings and cells show the marks their Markdown has, also in a table with formulas: the parse keeps it for slides
(`SlideTextScope`, `HeadingMarkdown`), where documents show headings plain. Links, bookmarks and titles take the
plain text.

The headers and footers of the default theme and uncover take a second line where they are long, uncover's between
the text's margins; gaia's, which cuts them off below one line, end in "…".

seriph is set in Times, one of the standard fonts (`/S1`, `/S2`, `/S4`, `/S5`).

A deck with a character the standard fonts lack is set in TrueType fonts (`DeckFonts` in `tiny_pdf.cpp`): `--theme`'s
family; else `RAYOMD_FONT`; else a family of the system's with its own bold and italic faces, Helvetica's look first
(`font_families.cpp`: Liberation Sans, Arial, DejaVu Sans, Noto Sans, FreeSans, Roboto), in seriph Times' (Liberation
Serif, Times New Roman, DejaVu Serif, Noto Serif, FreeSerif). Code is in a monospaced one (Liberation Mono, Courier
New, DejaVu Sans Mono, Noto Sans Mono, FreeMono). A face is read when text first asks for it, and embedded as a subset
when it has shown some. A character that face lacks comes from the first of these that has it: the family's regular
face, the font other documents get, up to two fallback fonts, those with the most of what is missing first; one beyond
the BMP from the font that has most of the deck's, with codes of the private use area whose ToUnicode is the
character. Emoji are in colour where the system has a font for them ([native_emoji.md](native_emoji.md)). What no font has is `?` and is reported. A diagram's text takes its characters the same way. In a deck with
text from the right the first fallback font is the one for its letters (`FindScriptFont`), where the regular face lacks some.

Alerts are GitHub's in every theme, with the theme's bar or marks in their colour. The colours of code and of
alerts' titles have a contrast of 4.5 on gaia's grounds; on its blue (`class: gaia`), where no colour has, the
titles are the text's.

What the themes have and these slides leave out: web fonts (Helvetica stands for every sans, Times for PT Serif),
shadows, `:marker` colours, upper-case level 6 headings, the colours of emphasis in headings, and highlight.js's
colours in Marp's gaia and uncover.

## Layout (`src/core/slides.h`, `slides.cpp`, `slide_flow.h`, `slide_flow.cpp`)

`SlideFlow` lays blocks out in points as a list of what is drawn where (`SlideItem`): text in the theme's faces,
rectangles, marks, pictures, formulas. Nothing is written while a slide is laid out, so one moved to the slide's
middle costs no drawing; `SlidePainter` then writes the page's operators in the slide's final colours. `SlideFonts` measures and writes the text: `StandardSlideFonts` in WinAnsiEncoding, `UnicodeSlideFonts`
(`tiny_pdf.cpp`) in the document's TrueType faces. The renderers of ordinary pages draw nothing of a slide; they
hold its pages, links, marks and pictures (`SlideHost`).

A slide that is too full is laid out up to five times, as often again for each number of columns its lists are tried in.
What does not change with the scale is done once a slide (`KeepAs`, `KeepCode`, `TablePiece`): its texts are parsed
and cut into words whose widths are whole units of 1/1000 em (`AddWords`, with `MeasureWords` of `word_bounds.h`), code is
measured line by line, table columns by their cells. A layout asks for the texts in the same order as those before it, by which it finds them.
Only a layout that is drawn (`Again`) places words and makes items: the first of a PDF's slide, which fits most, and the
last. The others count lines (`CountLines`): from where the words would stand were the text one line, a line's end is
found near where the line before ended. A PPTX never draws, but for slides whose place depends on their widest line. Both
ways must give the same heights: core check 145 compares them (`CheckFlow`).

Lines break at blanks, behind a hyphen between letters and between brackets `](`, as browsers break them; a word wider
than its line is cut. A blank before code is the text's. Code whose lines are too long for its column is drawn
smaller, to half its size at most, before its lines break (`Source`), as Marp's themes shrink it.

Persian, Arabic, Hebrew and other text from the right stands at the right, in PDFs and PNGs ([native_rtl.md](native_rtl.md),
*Slides*): where this file says that a block begins at the left, such a one begins at the right, its markers, bars and first
column there.

Where the slide is as wide as its content (Slidev's `center`) and for lists in centred text, what was laid out at the
left is moved by half of what its widest line leaves (`Extent`). What depends on that width itself waits for it
(`SlideFlow::fitRight`, `FlowHold`, `Fit`), as in a browser: a formula and other centred lines are in the middle of the block, the
grounds of code and quotes and a rule go on to its edge, each within its own margins; in a list in columns to the column's. Images inside of lists, quotes and footnotes have
the size those of a slide have.

A slide too high for its content box is laid out again, at most five times: first with its pictures and
diagrams lower by what is missing, when they keep 0.3 of their height; else smaller; what is still
too high then is scaled as it stands. Its title gets no smaller than 0.7 of its size. Where the text would be
under 0.55 of the theme's, a list of eight items or more stands in two or three columns, whichever gives the larger
text (`LayItems`). `uncover`'s text may reach past the lines of its header and footer at the theme's size, as
Marp's does; text made smaller stays between them. Footnotes stand at the foot of the slide that refers to them
first.

The film over a cover's picture gets darker from top to foot (`Shade`): a picture of two by 52 pixels in a PDF, whose
drawings have no opacity that changes, bands of 10 points in PNG pages where those end between pixels.

Diagrams are drawn in dark colours wherever the slide's ground is dark (`DiagramPalette`), each slide for itself.

A company theme (`--theme`) gives slides its font, its colours in the normal look, and its header, footer and logo in
the type of the deck's theme (`ThemeEdges`): where the slide has none of its own, so a deck's `header` replaces the
theme's, its `footer` or page number the theme's footer. A deck's title slide and those with `paginate: skip`
have neither. The theme's cover comes only before a deck without a title slide of its own (`HasTitleSlide`: a `lead`,
`cover` or `intro` slide, or a level 1 heading with at most two paragraphs or pictures).

`--black-text` draws every slide in the normal look on white, in greys. The page options (style, margin,
`--page-size`, `--toc`, `--number-headings`, `--page-break-before`, `--footnotes=page`) do nothing on slides;
`--page-numbers` numbers every slide that has no number of its own.

A source map (`PdfOptions::sourceMap`) has an entry for each block; imported blocks have the line of the slide
that imports them. `BuildSession` lays a deck out whole.

## Limits

| Limit | Past it |
|---|---|
| 10,000 slides | later separators part nothing |
| 16 pictures behind a slide | the first 16 |
| 64 KiB of notes a slide, 1,000 bytes of a header or footer | cut at a character |
| a picture beside the text leaves it 72 points | the picture is narrower |
| imports 8 deep, 1,000 a deck, 32 MiB of text | the path is shown |
| 1 MiB of `<Toc>` lists | later ones are empty |
| 4,096 entries of a front matter | the first 4,096 |
| tags of 4,096 bytes and 64 attributes | text |

Not supported: CSS (`style`, `<style>`, `class` names of utility frameworks), theme packages, image filters,
Vue components, Obsidian's note embeds in a deck (they are links).
