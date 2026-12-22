# Native slides

RayoMD reads slide decks written in **Marp's** and in **Slidev's** Markdown and draws a page, a slide
or an image each: a PDF of slides, a PPTX ([native_pptx.md](native_pptx.md)), PNGs
([native_png.md](native_png.md)). There is no browser and no CSS: the tools' built-in themes are tables
of type sizes, distances and colours, and the renderers that draw the pages of an ordinary PDF draw the
text of a slide.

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
deck is pages. A book is never slides.

The syntax, unless it is given: a front matter with `marp` is Marp's; one with `layout`, `transition`,
`mdc`, `colorSchema`, `canvasWidth`, `aspectRatio`, `routerMode`, `drawings`, `highlighter` or
`lineNumbers`, a line `::name::`, or a later `---` followed by a front matter with a key Slidev knows,
is Slidev's; anything else Marp's. A document without `marp` that has no separator and at least two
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

## Layout (`src/core/slides.h`, `slides.cpp`, `deck_looks.h`, `deck_looks.cpp`)

A slide is 540 points high and 960 (16:9), 720 (4:3) or 540 times the aspect ratio wide. A CSS pixel is
0.75 points in Marp's decks and the width over `canvasWidth` in Slidev's. `deck_looks.cpp` has the themes:
the sizes of text and headings, the distances, the colours of both looks (`FrameOf`, `ColorsOf`).

A renderer lays a column out in its own units, text of 11.5 points on a page as large as the column divided
by the slide's scale S, under one `cm` that is written once the column is done (`WritePlace`). Lists, tables,
code, formulas, quotes and paragraphs are those of any PDF; headings, pictures and diagrams are placed by
`slides.cpp`, in the theme's sizes. The renderers write the style's colour operands; `RecolorContent`
(`print_colors.h`) turns each into the slide's colour over the same bytes (`kStyleOperands` lists them all;
a new colour in the renderers goes there too, or core check 145 fails).

Code whose lines are too long for its column is drawn smaller, to half its size at most, before its lines
break (`LayCode`), as Marp's themes shrink it. The content box of `uncover` ends at the slide's header, footer
and number where it has one.

Where the text stands in the middle (`uncover`, Slidev's `center`), the column is as wide as its widest line, list
item, code, formula or picture (`WidestLine`), so that lists keep one left edge. Images inside of lists, quotes and
footnotes have the size those of a slide have and stand at the left of their text (`SizeNested`).

A slide too high for its content box is laid out again, at most four times: first with its pictures and
diagrams lower by what is missing, when they keep 0.3 of their height; else at a smaller scale; what is still
too high then is scaled as it stands. Footnotes stand at the foot of the slide that refers to them first.

Diagrams are drawn in the deck's own look; on a slide of another look they stand on that look's ground. A
company theme (`--theme`) gives slides its font, its colours in the normal look, its header, footer, logo and
cover. `--black-text` draws every slide in the normal look on white, in greys. The page options (style, margin,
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
