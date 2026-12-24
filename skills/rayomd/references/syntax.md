# What RayoMD renders

RayoMD renders a subset of Markdown natively. It is not Pandoc, LaTeX or a browser: what is
outside the subset never fails the export but comes out as plain text, code or alt text. Write
within the lists below and the output looks as intended.

## Renders

### GitHub Markdown

- Headings (each a PDF bookmark and a `#anchor` link target), paragraphs, `**bold**`,
  `*italic*`, `~~strike~~`, `` `code` ``, links, reference links (full, collapsed, shortcut),
  `<…>` autolinks, bare URLs and e-mail addresses (clickable), rules, block quotes.
- Bullet and numbered lists, nested; task lists (`- [x] done`, `- [ ] open`).
- Pipe tables with column alignment (`|:--|--:|`); the header row repeats on every page the
  table reaches.
- GitHub alerts: `> [!NOTE]`, `> [!TIP]`, `> [!IMPORTANT]`, `> [!WARNING]`, `> [!CAUTION]`.
- Footnotes: `text[^1]` and `[^1]: note`; set after the text, linked both ways, or at the foot
  of the page with `--footnotes=page`.
- Captions and references (releases after 6.2.1), pandoc-crossref's syntax: `![Caption](a.png){#fig:x width=50%}`, `: Caption {#tbl:x}`
  before or after a table, a blank line between, `$$ ... $$ {#eq:x}`, ```` ```{#lst:x .python caption="Caption"} ````, `# Heading {#sec:x}`; refer with
  `@fig:x` ("fig. 1"), `[@fig:x; @tbl:y]`, `[-@fig:x]` ("1"). Numbered and linked in every format; `\@fig:x` is text. Front
  matter: `figureTitle`, `figPrefix: [Abb., Abb.]`, `chapters: true` (2.1). A name that nothing has is warned of and stays as typed.
- Page breaks: `\pagebreak`, `\newpage`, `<!-- pagebreak -->`, and the HTML ones other tools use
  (`<div style="page-break-after: always"></div>`, `break-before: page`, `class="page-break"`); in
  an EPUB each starts a chapter.
- A paragraph `[TOC]` or `[[_TOC_]]`: a table of contents there.
- `<br>`, character references (`&copy;`), HTML comments (hidden).
- YAML front matter (`title`, `author`, `subject` or `description`, `keywords`, `lang`, `dir`): the
  output's metadata, not printed. Without `title` the first heading is the title.
- Unicode text in an embedded subset of a system font (or `RAYOMD_FONT`), with fallback fonts
  for other scripts; Noto Sans CJK first for Chinese, Japanese and Korean.

### Images

- `![alt](path)` with PNG, JPEG or SVG. SVG is drawn as vectors: paths, shapes, transforms,
  clipping, linear gradients, opacity, text, embedded PNG/JPEG. Charts from matplotlib,
  Vega-Lite, Plotly and Graphviz draw close to a browser.
- Relative paths resolve from the Markdown file's folder and must stay inside it (unless
  `--allow-unsafe-local-images`). HTTP/HTTPS images load only with `--allow-url-images`, on
  Windows and the Linux `-curl` build.
- In releases after 6.2.1 a JPEG photo stands upright, as its EXIF says. With `--image-dpi[=N]` photos are reduced to the pixels their places need;
  `<img src="photo.jpg" width="200">` then needs few.
- In a PDF, pages of another PDF: `![Annex A](annex.pdf#page=3)`, `![Annex](annex.pdf#pages=2-9)` or `#pages=2-` to
  the last (at most 1,000), in versions after 6.2.1. Their text stays text. Every other format prints the alt text. `--pdfa`
  takes only files that declare PDF/A-1, -2 or -3, `--pdfua` those that also declare level A or U, or PDF/UA
  (`rayomd --pdfa --pdfua` writes such files).
- A missing or unreadable image prints its alt text, so always write alt text.
- Give an image a line of its own. Inside a sentence, list item or cell only HTML, EPUB, DOCX and ODT draw it,
  since 6.2.0; a PDF and slides print `image: ALT` there, as every format did before.

### HTML inside Markdown

- Inline: `<b>`, `<i>`, `<s>`, `<code>`, `<kbd>`, `<u>`, `<mark>`, `<sup>`, `<sub>`, `<a href>`,
  `<q>`, `<br>`; `<img>` inline shows its alt text.
- Blocks: `align="center"`/`"right"` and `<center>` place text, headings and images (also
  Markdown between an opening and a closing `<div>`); `<img width height>` sizes an image; a
  paragraph of images shows them side by side; `id`, `<a id>`, `<a name>` are link targets;
  `<details>`/`<summary>`, `<pre>`, `<blockquote>`, lists, tables and `<dl>` become their
  Markdown counterparts.
- Other tags are removed and their text kept; `<script>`, `<style>` and the like are left out
  with their content.

### Emoji

- PDF, PNG and slides (releases after 6.2.1) show emoji in colour when the system has a font for them (Noto Color Emoji, Segoe UI
  Emoji, or `RAYOMD_EMOJI_FONT`); else, and with `--emoji=text`, most print as `?` and ✅ ⚠ ❌ as `[OK]` `[!]` `[X]`.
- Write the character itself or its reference (`&#128640;`); `:rocket:` stays as typed. `⚠️` (with U+FE0F) is a picture, `⚠` alone prints as
  `[!]`.
- In code, formulas and diagrams they are not in colour.

### Persian, Arabic, Hebrew, Urdu

- Text from the right is set from the right in PDF, PNG and slides (releases after 6.2.1), EPUB and HTML: joined
  letters, vowel signs, English words, numbers, links and `` `code` `` in their own order within the line. Nothing to
  switch on.
- A block that begins with such a letter stands at the right: heading, paragraph, list with its bullets or numbers,
  quote with its bar, table from its first column on.
- `dir: rtl` (or `lang: fa`, `ar`, `he`, `ur`) in the front matter for a document that begins with a Latin word;
  `dir="rtl"` or `dir="ltr"` on an HTML element for one block.
- `&lrm;`, `&rlm;` and `&zwnj;` (or the characters themselves) work as in a browser; `C++`, `C#` and `.NET` keep their
  signs without one.
- A font with the letters must be installed (DejaVu Sans, Noto Naskh Arabic, Noto Sans Hebrew, Arial) or named by
  `RAYOMD_FONT` or a theme; else the report's `missing_characters` counts them.

### Code

Fenced code with a language name is coloured as GitHub's light theme colours it. The 29
languages and the fence names they answer to:

| Language | Fence names |
|---|---|
| Shell | `sh` `bash` `shell` `zsh` `ksh` `ash` `dash` |
| Shell session | `console` `shellsession` `terminal` (`$ ` prompts) |
| PowerShell | `powershell` `ps1` `pwsh` |
| Batch | `bat` `batch` `cmd` |
| JavaScript | `javascript` `js` `jsx` `mjs` `cjs` `node` |
| TypeScript | `typescript` `ts` `tsx` |
| Python | `python` `py` `py3` `python3` |
| Python console | `pycon` (`>>> ` prompts) |
| C | `c` `h` |
| C++ | `cpp` `c++` `cxx` `cc` `hpp` `cuda` |
| C# | `csharp` `cs` `c#` |
| Java | `java` `groovy` `gradle` |
| Kotlin | `kotlin` `kt` `kts` |
| Go | `go` `golang` |
| Rust | `rust` `rs` |
| Swift | `swift` |
| PHP | `php` |
| Ruby | `ruby` `rb` `rake` |
| SQL | `sql` `mysql` `postgresql` `psql` `sqlite` `tsql` `plsql` |
| HTML | `html` `htm` `xhtml` `vue` `svelte` |
| XML | `xml` `svg` `xsd` `xslt` `xaml` `csproj` `plist` |
| CSS | `css` |
| SCSS | `scss` `sass` `less` |
| JSON | `json` `jsonl` `ndjson` `jsonc` `json5` `geojson` |
| YAML | `yaml` `yml` |
| TOML | `toml` |
| INI | `ini` `cfg` `conf` `properties` `env` `dotenv` `gitconfig` `editorconfig` |
| Dockerfile | `dockerfile` `docker` `containerfile` |
| Diff | `diff` `patch` |

Any other name, or none, prints the block in one colour.

### Math (a TeX subset, typeset natively)

| Write | For |
|---|---|
| `$x^2$` | Inline. No space after the opening `$` or before the closing one, no digit right after the closing one. |
| `$$` … `$$` on lines of their own | Display. No blank line inside. |
| ```` ```math ```` fence | Display (GitHub style). |
| `\( x \)` (with the inner spaces) | Inline. |
| `\[` … `\]` on lines of their own | Display. |

- `\$` is a literal dollar; `$5 and $10` stays text. Code spans and code blocks never hold math.
- In a table cell write `\|` for a bar inside a formula.
- Supported: Greek letters, operators, relations, arrows, dots; sub- and superscripts;
  `\frac \dfrac \tfrac \cfrac \binom \over \choose \sqrt \sqrt[n]`; `\sum \prod \int \oint \iint
  \bigcup \bigcap` and the others, `\limits`; `\sin \log \lim \max`, `\operatorname`, `\bmod`,
  `\pmod`; `\left … \middle … \right` and `\big` sizes; accents (`\hat \bar \vec \tilde \dot
  \overline \underline \widehat \overrightarrow`), `\overset \underset \stackrel \substack`,
  `\underbrace \overbrace \boxed \cancel \xrightarrow`, `\phantom`; `\mathrm \mathbf \mathit
  \mathbb \mathcal \boldsymbol`, `\text \textbf \textit`; spacing `\, \: \; \! \quad \qquad
  \hspace`; environments `matrix pmatrix bmatrix Bmatrix vmatrix Vmatrix smallmatrix cases
  dcases rcases array aligned align alignat gathered gather split equation multline eqnarray
  subarray` with `&`, `\\`, `\hline`, `\tag{…}`; Unicode symbols typed in the formula.

### Mermaid diagrams (drawn natively)

A ```` ```mermaid ```` block whose first statement is `flowchart`/`graph`, `sequenceDiagram`,
`pie`, `stateDiagram-v2`, `classDiagram`, `erDiagram`, `xychart-beta`, `gantt`, `timeline`,
`quadrantChart`, `journey`, `kanban`, `packet-beta`, `mindmap` or `gitGraph` is drawn as a vector
diagram in the document's font.

- Flowcharts: directions `TB`/`TD`, `BT`, `LR`, `RL`; shapes `[ ]` `( )` `([ ])` `[[ ]]` `[( )]`
  `(( ))` `{ }` `{{ }}` `[/ /]` `[\ \]` `[/ \]` `[\ /]`; quoted labels `id["text"]`; links
  `-->` `---` `-.->` `==>` `--x` `--o` `<-->` `~~~`, longer `--->`; link labels `-->|text|` or
  `-- text -->`; chains and `&`; `subgraph` … `end` (nested, with `direction`); `classDef`,
  `class`, `:::name`, `style` (`fill`, `stroke`, `stroke-width`, `color`, `stroke-dasharray`).
  `<br>` breaks a label's line.
- Sequence diagrams: `participant`/`actor` (`as` alias), `->` `-->` `->>` `-->>` `-x` `--x`
  `-)` `--)`, messages to oneself, `+`/`-` and `activate`/`deactivate`, `Note left of`/`right
  of`/`over`, `loop` `alt`/`else` `opt` `par`/`and` `critical`/`option` `break` … `end`,
  `rect COLOR`, `autonumber`, `title`.
- Pie charts: `pie`, `showData`, `title Text`, slices `"Label" : 42.5` (up to 64).
- State diagrams: `[*] --> a`, `a --> b : text`, `state "text" as id`, `id : text`, composites
  `state id { … }`, `<<choice>>` `<<fork>>` `<<join>>`, `note left of id : text` (or `right of`,
  several lines up to `end note`), `direction`, `classDef`/`class`/`:::`.
- Class diagrams: `class A { … }`, `A : +int x`, methods with `(`, `$` static, `*` abstract,
  generics `~T~`, `<<interface>>`, relations `<|--` `*--` `o--` `-->` `--` `..>` `..|>` `..` (either
  way round), cardinalities `A "1" --> "*" B`, labels `: text`, `namespace N { … }`, `note`,
  `note for A "text"`.
- ER diagrams: `A ||--o{ B : label` (`|o` `||` `}o` `}|` at either end, `--` or `..`; a label is
  required, `""` for none), `NAME { type name PK, FK "comment" }`, `name["Label"]`.
- XY charts: `xychart-beta` (`horizontal`), `title`, `x-axis [a, "b c"]` or `x-axis 0 --> 10`,
  `y-axis "Title" 0 --> 100`, `bar [..]` and `line [..]`, up to 16 series.
- Gantt charts: `title`, `dateFormat`, `axisFormat`, `excludes weekends` (day names, dates),
  `section`, tasks `Name : crit, done, id1, 2024-01-01, 3d` (`active`, `milestone`; starts
  `after id1`, ends a date or `ms s m h d w M y`).
- Timelines: `title`, `section`, `2024 : event : event` and `: event` lines.
- Quadrant charts: `title`, `x-axis Low --> High`, `y-axis Low --> High`, `quadrant-1` (top
  right) to `quadrant-4` (bottom right) texts, points `Name: [0.3, 0.7]` (0 to 1) with
  `radius: 8, color: #f80, stroke-color: #333, stroke-width: 2px`, `classDef c …` and `Name:::c`.
- User journeys: `title`, `section`, tasks `Task: 4: Ana, Ben` (a score of 1 to 5, the actors).
- Kanban boards: columns `todo[To do]` and, indented under them, cards `id[Text]` with
  `@{ ticket: T-1, assigned: 'Ana', priority: 'High' }` (`Very High`, `High`, `Low`, `Very Low`).
- Packet diagrams: `packet-beta` (or `packet`), `title`, fields `0-15: "Source Port"`,
  `16: "Flag"`, `+8: "Next 8 bits"`, each from where the last one ended, 32 bits a row.
- Mind maps: the tree by indentation; shapes `[ ]` `( )` `(( ))` `)) ((` `) (` `{{ }}`.
- Git graphs: `commit` (`id:`, `tag:`, `type: HIGHLIGHT`), `branch name` (`order:`),
  `checkout`/`switch`, `merge`, `cherry-pick id:`; `gitGraph LR:`, `TB:` or `BT:`.

### Obsidian notes (`--dialect=obsidian`)

Callouts of every Obsidian type (folded ones print unfolded, nesting kept), `==highlights==`,
`%%comments%%` left out, `[[wiki links]]` (`[[Note#Heading|text]]`), `![[image.png|300]]`,
`![[Note]]`, `![[Note#Heading]]` and `![[Note#^id]]` alone on a line printed in place (from
the vault, `--vault=DIR`), `^block ids` left out, `#tags` left out with `--hide-tags`.

### Slides (a deck: PDF, PPTX, PNG)

Since 6.1.0. Everything above works on a slide (except page breaks and `[TOC]`). A deck in
Marp's Markdown:

```markdown
---
marp: true
theme: default
paginate: true
footer: Team review
title: Team review
---

<!-- _class: lead -->

# Team review

October

---

## Two columns with a picture

![bg right:40%](chart.svg)

- The picture fills the right 40 % of the slide
- $e^{i\pi} + 1 = 0$

<!-- A comment is a speaker note: PowerPoint shows it to the presenter. -->

---

<!-- _class: invert -->

## A dark slide
```

- `---` on a line of its own (a blank line before it) parts the slides; `headingDivider: 2` in the
  front matter starts one at every `#` and `##` instead.
- Front matter, or comments `<!-- key: value -->` for that slide and the ones after it, `<!-- _key:
  value -->` for that slide only: `theme` (`default`, `gaia`, `uncover`), `size` (`16:9`, `4:3`),
  `class` (`lead`: centred, gaia; `invert`: dark; `gaia`: blue, gaia), `paginate`, `header`,
  `footer` (both text only), `backgroundColor`, `color`, `backgroundImage: url(a.png)`.
- `![bg](a.png)` behind the slide, `![bg contain]`, `![bg left]`, `![bg right:33%]`, several side by
  side (`![bg vertical]`: one below the other); `![w:300](a.png)`, `![h:200](a.png)` a picture's size.
- `# <!-- fit --> Title`: a heading as wide as the slide.
- Slidev's Markdown (`--slides=slidev`, or a front matter with `layout:`): a front matter a slide with
  `layout` (`cover`, `intro`, `center`, `section`, `statement`, `fact`, `quote`, `two-cols` with
  `::right::`, `two-cols-header`, `image`, `image-left`, `image-right` with `image: a.png`, `end`),
  `background`, `class: text-center`, `zoom: 0.8`; `theme: seriph`; `colorSchema: dark`;
  `src: other.md#2-4`. The last comment of a slide is its note.
- Not read: `style:` and `<style>`, theme packages, image filters, animations (all steps show), Vue
  components (what they hold stays).

## Degrades

| Written | Printed |
|---|---|
| HTML/CSS layout: inline `style`, classes, style sheets, flex/grid, colours, fonts | The text, without the layout. Styles are read only for page breaks. |
| LaTeX packages, `\usepackage`, macros (`\newcommand`, `\def`), counters, `\label`/`\ref`, automatic equation numbers | Not supported. An unknown command prints as an upright word without its backslash (`\sgn` as "sgn"); an unknown environment as a centred matrix. For numbers, name the formula: `$$ ... $$ {#eq:x}`, `@eq:x`. |
| A formula over the limits (16 KB, nesting 24, 64 rows × 24 columns) or too wide for the page at 50 % size | Its TeX source, as code. Over-wide display formulas are not broken into lines: split them with `aligned`. |
| `\mathsf`, `\mathtt`, `\mathfrak` | The roman face. |
| A formula with an unknown command, with `--pdfua` (releases after 6.2.1; before, every formula was its TeX source) | Typeset as without; its alternate text is its TeX source, and it has no MathML. |
| Other Mermaid types: `sankey-beta`, `C4Context`, `block-beta`, `requirementDiagram`, `architecture-beta`, `flowchart-elk`, … | The source as a code block. So does a drawn type with a statement outside the subset (`@{ }` shapes, `id>text]`, `(((…)))`, `create`/`destroy`/`box` in sequence diagrams, concurrent states `--`, lollipop interfaces `()--`, word cardinalities in ER diagrams, gantt `until`) or over the limits (1,000 nodes, 2,000 edges, 64 participants, 1,000 gantt tasks). |
| An SVG that needs scripts or HTML (an SVG exported from Mermaid) | Its alt text. Use a ```` ```mermaid ```` block instead. |
| SVG radial gradients and patterns; markers, filters and masks | Approximated; not drawn. |
| Code in a language not in the table | One colour. |
| Paragraphs from the right in a DOCX, an ODT or a PPTX | From the left: Word and LibreOffice join and order the letters of Persian, Arabic, Hebrew and Urdu, but no paragraph is marked as running from the right. PDF, PNG, slides, EPUB and HTML set them from the right. |
| Justified lines | Lines end where their words do, in every script. |
| Page layout in an EPUB (`--format=epub`): page size, margins, page numbers, headers and footers | Left to the e-reader, which reflows the text. Formulas and diagrams are SVG images with their source as alt text. |
| Page layout in a DOCX (`--format=docx`) | Left to Word: the table of contents gets its page numbers when Word updates fields, a page breaks where Word fills it. Formulas are Word equations; diagrams and SVG images are SVG pictures with a PNG for Word 2016 and older, whose text is set in a system font. |
| Page layout in an ODT (`--format=odt`) | Left to LibreOffice. Formulas are LibreOffice Math objects with MathML; diagrams and SVG images are SVG pictures with a PNG beside them. |
| Page layout in an HTML page (`--format=html`) | Left to the browser: page size, margins, page numbers, a theme's header and footer do not apply; page breaks count when it is printed. Links to other files stay as written. |
| Formulas in a PPTX read by LibreOffice or Google Slides | A picture of a display formula, the TeX source of an inline one; PowerPoint shows equations. |
| Citations, Pandoc filters and templates | Not supported. |

Write diagrams of other types as a flowchart or a table, equations with the commands above,
and layout as Markdown (tables, `<div align="center">`, page breaks) rather than CSS.
