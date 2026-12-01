# Plan: the Rayo palette and eight more diagram types

RayoMD draws flowcharts, sequence diagrams and pie charts (`native_mermaid.md`). This plan adds
a palette of named colours that a theme sets for diagrams, eight more Mermaid diagram types, and
then the same palette for the document's own colours. Themeable diagrams through a small set of
named colours, and the choice of types, were inspired by Obsidian's
[Pele](https://github.com/obsidianmd/pele), which renders Mermaid to SVG themed with CSS
variables; RayoMD shares none of its code and keeps its own layouts.

Decisions (2026-12-01):

- The palette is part of the `key = value` theme file (`--theme=FILE`). Its keys are spelled as
  CSS custom properties, `--rayo-*`, the names other Rayo projects use too; a stylesheet (#29)
  would set the same names.
- Eight types: `stateDiagram-v2`, `classDiagram`, `erDiagram`, `xychart-beta`, `gantt`,
  `timeline`, `mindmap`, `gitGraph`. Not planned: `quadrantChart`, `journey` and Mermaid's other
  types (C4, architecture, block, packet, kanban, requirement, radar, sankey, treemap, venn, ...),
  which stay code blocks.
- Not planned: Mermaid's `%%{init}%%` theme variables (directives stay read past: colours come
  from the palette only), CSS selectors or layout, and font sizes, which belong to #29.

Line numbers are those of master at `448ca5c` (5.3.0); they move, the names do not.

## Rules every item follows

The rules of `markdown_features_plan.md` (*Rules every item follows*) hold, and for diagrams:

- **Bytes.** A document with no fence of a newly drawn type exports the same PDF, and a theme
  without `--rayo-*` keys the same diagrams: `CheckGoldens` and `CheckDiagramBlocks` (core check
  127) stay as they are, as does `rayomd-lab/harness/check.sh` over the corpus. A fence of a newly
  drawn type changes the documents that contain it, as the `mermaid` fence did; README.md's
  `xychart-beta` chart (`README.md:162-169`) is one, and its PDF is a measurement fixture:
  re-baselined in that commit.
- **Fail closed.** A statement outside a type's subset, malformed syntax or a limit refuses the
  diagram: `ToSvg` returns false and the block is the code block of today, byte for byte.
- **Bounds.** Every phase is linear in the source or a fixed number of sweeps over a graph the
  limits bound: 128 KiB of source, labels of 2,048 bytes and 32 lines, counts per type. `Bounded`
  checks in `tests/mermaid_tests.inc`; seeds of each type for the `mermaid` fuzz target, written
  here, none copied from Mermaid.
- **The converter's subset.** `rect`, `circle`, `polygon`, `path` with `M L C Z`, `text` and
  presentation attributes; no markers, transforms, `A` arcs or libm (contract, *Guarantees*).
- **Deterministic.** The same source, host and palette give the same SVG: no clock (a gantt chart
  never draws "today") and no random ids (gitGraph's commits).
- **Size.** Each step records the module's code (`mermaid.o` text at `-Os`: 82,039 bytes for the
  three types today, GCC 13.3) and the stripped Linux binary (1,292,888 bytes for 5.3.0). Budget:
  +130 KB for the eight types.
- **One unit.** The types stay in `mermaid.cpp`'s translation unit at `-Os`, each in a file of its
  own that `mermaid.cpp` includes (`mermaid_state.inc`, ...), as `markdown_parser.cpp` includes
  `markdown_parser_level.inc`: internal linkage, and the shared helpers and `FlowLayout` without a
  header. Its tests go into `tests/mermaid_<type>_tests.inc`, included by `mermaid_tests.inc`.
- **Surfaces.** The contract (`native_mermaid.md`, a section per type), README *Diagrams*,
  *Themes* and *Boundaries*, AGENTS.md, the skill's `references/syntax.md`, the wiki's *Diagrams*
  and *Themes* pages, and `help.h`'s theme keys.

## Order

| Step | Item | Size | Status (2026-12-01) |
|---:|---|---|---|
| 1 | The Rayo palette for diagrams | S | done, 721249f |
| 2 | State diagrams | M | done, d4a64d3 |
| 3 | Class diagrams | M | done, 22041f0 |
| 4 | ER diagrams | M | done, 4487114 |
| 5 | XY charts, with the axes gantt charts share | M | done, 072d8c6 |
| 6 | Gantt charts | M–L | done, 397ccc5 |
| 7 | Timelines | S | done, d730079 |
| 8 | Mind maps | M | done, 48973b0 |
| 9 | Git graphs | M | done, e385585 |
| 10 | The palette for the document's colours | M | done, 6743af8 |

Step 1 first: every type draws in the palette. Steps 2-4 reuse the flowchart's layered layout
(`FlowLayout`, `mermaid.cpp:1246-1946`) and run in that order; steps 5-7 share an axis and a
time scale; 8 and 9 are on their own. Step 10 touches the renderers' hot paths and comes last.

## 1. The Rayo palette for diagrams

**Now.** `Mermaid::Palette` holds eight colours (`mermaid.h:21-36`). `ImageRegistry::AddDiagram`
starts from `kDefaultPalette`, `kPrintPalette` with `--black-text`, and puts a theme's
`accent-color` into `nodeStroke` and `accent` (`tiny_pdf.cpp:4849-4854`). Pie slices derive from
`accent` and `clusterStroke` (`SliceColour`, `mermaid.cpp:3080-3087`). A theme file knows
`heading-color`, `link-color` and `accent-color` (`ParseTheme`, `export_options.cpp:203-287`).

**Do.**
- Theme keys, values as the other colours (`#RGB`, `#RRGGBB`), into `PdfTheme::palette`
  (`kStyleColor` when unset):

  | Key | `Mermaid::Palette` | Drawn as |
  |---|---|---|
  | `--rayo-fg` | `text` | labels, titles, messages |
  | `--rayo-muted` | `muted` (new) | secondary text: axis ticks, dates, commit ids |
  | `--rayo-line` | `line` | edges, arrows, lifelines, axes |
  | `--rayo-surface` | `nodeFill` | node fill |
  | `--rayo-surface-alt` | `clusterFill` | subgraphs, edge label backgrounds, activations |
  | `--rayo-border` | `nodeStroke`, `clusterStroke` | node and subgraph borders |
  | `--rayo-note` | `noteFill` | notes |
  | `--rayo-accent` | `accent` | highlights; derived series colours |
  | `--rayo-critical` | `critical` (new) | critical gantt tasks |
  | `--rayo-series-1` ... `--rayo-series-8` | `series` (new) | pie slices, plots, sections, branches |

- `AddDiagram`: `kDefaultPalette`, then `accent-color` as today, then each `--rayo-*` key; with
  `--black-text`, `kPrintPalette` and no theme colour, as today.
- `Mermaid::SeriesColour(palette, k)`: `series[k]` where set, the ninth on tinted towards
  `nodeFill`; unset, derived from `accent` and `clusterStroke` as pie slices are today (bytes
  kept). `Mermaid::TextOn(palette, fill)`: text on a coloured fill, `text` where it contrasts,
  else black or white. Both in `mermaid.h`, for every type.
- `SameTheme` and its `static_assert` (`build_session.cpp:1755-1766`). The diagram cache keys on
  the palette's bytes (`diagram_cache.cpp:68`) and needs nothing.
- The examples that stand for an unknown type (`RefusedFlowcharts`, `CheckDiagramBlocks`) become
  types that stay unknown (`quadrantChart`, `journey`, `C4Context`, `sankey-beta`).

**Tests.** Keys and errors in `CheckTheme`; `SeriesColour` against today's slice colours for 18
slices; each key's colour in a diagram's SVG; a themed and an unthemed build of one document
differ and come from separate cache entries; the goldens unchanged.

## 2. State diagrams

**Subset.** `stateDiagram-v2` and `stateDiagram`; `direction`; states by id, `state "text" as
id`, `id : text` (a description line each); transitions `a --> b` and `a --> b : text`; `[*]` as
start and end, one pair per composite; composite states `state id { ... }` nested up to 12 deep;
`<<choice>>`, `<<fork>>`, `<<join>>`; notes `note left of` / `right of` one-line and multi-line
(`end note`); `classDef`, `class`, `:::`; `%%`. Refused: concurrent regions (`--`), other `<<...>>`.

**Layout and drawing.** A `Flow` for `FlowLayout`: composite states are subgraphs, `[*]` nodes
belong to the composite they are in. States are rounded boxes (with descriptions: the name, a rule,
the lines), start a filled circle, end a ringed one, fork and join bars across the flow, choice a
small rhombus. A note is laid out with its state as one item and drawn beside it; edges end on
the state's outline (the layout learns an outline box inside an item's box).

## 3. Class diagrams

**Subset.** `classDiagram`; `direction`; `class A`, `class A { members }`, `A : member`,
`class A["label"]`, generics `~T~` shown as `<T>`; members as written, a member with `(` a
method, `$` underlined and `*` italic dropped from the text (static and abstract); annotations
`<<interface>>` (in the body or `<<x>> A`); relations `<|--`, `*--`, `o--`, `-->`, `--`, `..>`,
`..|>`, `..` in both directions and with two ends, cardinalities `"1"`, labels `: text`;
`namespace N { ... }` as a subgraph; `note "text"`, `note for A "text"`; `style`, `classDef`,
`cssClass`, `:::`; `click`, `link`, `callback` read past. Refused: lollipops (`()--`).

**Layout and drawing.** Boxes of three compartments (annotation and name, attributes, methods)
sized to their text, laid out by `FlowLayout`; ends drawn as UML marks (hollow triangle, filled
and hollow diamond, open arrow) from polygons and paths; cardinalities beside the ends.

## 4. ER diagrams

**Subset.** `erDiagram`; `direction`; entities by name and `name["label"]` / `name[label]`;
attribute blocks `NAME { type name PK, FK "comment" }`; relationships `A ||--o{ B : label` with
`|o`, `||`, `}o`, `}|` (and mirrored) on `--` (identifying) or `..`, the label quoted or a word;
`style`, `classDef`, `class`, `:::`. Refused: the word forms of cardinalities.

**Layout and drawing.** Entities are tables (name header, a row per attribute: type, name, keys,
comment), laid out by `FlowLayout`; crow's feet, bars and rings at the ends; the label on the
edge's middle as flowchart labels are.

## 5. XY charts

**Subset.** `xychart-beta` (and `xychart`), `horizontal`; `title`; `x-axis` with categories
`[a, "b c"]` or a range `min --> max` and an optional title; `y-axis` with an optional title and
range (else from the data); `bar [..]` and `line [..]` series, several of each, numbers with a
sign and a fraction. Refused: a series whose length differs from the categories.

**Layout and drawing.** Nice-number ticks (1, 2, 5 × 10^n) and their labels in `muted`, axes and
gridlines, bars side by side per category in series colours, lines as polylines. The axis and
its ticks are shared with steps 6-7.

## 6. Gantt charts

**Subset.** `gantt`; `title`; `dateFormat` of `YYYY`, `MM`, `DD`, `HH`, `mm`, `ss` and
separators (default `YYYY-MM-DD`); `axisFormat` of `%Y %m %d %e %b %H %M` and text;
`excludes weekends` and dates; `section`; tasks `name : [done|active|crit|milestone,] [id,]
start, end|duration` with `after a b` starts, durations in `ms s m h d w`, date ends;
`todayMarker`, `tickInterval`, `weekday`, `click` read past. Refused: other tokens, `until`,
`topAxis`, `displayMode`.

**Layout and drawing.** Dates as days from 1970 by the civil calendar, no clock and no time zone;
a time axis with ticks of the step that keeps labels apart; sections as bands, tasks as bars
(normal `nodeFill`, done `muted`, active `clusterFill`, crit `critical`), milestones as rhombi,
labels inside a bar or after it.

## 7. Timelines

**Subset.** `timeline`; `title`; `section`; `period : event : event` and `: event` lines.

**Layout and drawing.** Periods side by side, each in its section's series colour, events below
it; a line under the periods.

## 8. Mind maps

**Subset.** `mindmap`; the tree by indentation; shapes `[square]`, `(rounded)`, `((circle))`,
`))bang((`, `)cloud(`, `{{hexagon}}` and plain text; `::icon(...)` and `:::class` read past.
Refused: a second root, Markdown strings.

**Layout and drawing.** A tidy tree: the root in the middle, its branches split between the right
and the left side, each subtree stacked; a branch in its series colour, text by `TextOn`, edges
as curves.

## 9. Git graphs

**Subset.** `gitGraph` and `gitGraph LR:` / `TB:` / `BT:`; `commit` with `id:`, `tag:`, `type:
NORMAL|REVERSE|HIGHLIGHT`; `branch name` with `order:`; `checkout` / `switch`; `merge` with
`id:`, `tag:`, `type:`; `cherry-pick id:` with `parent:`. The main branch is `main`.

**Layout and drawing.** A lane per branch in its series colour, commits in source order along the
lanes, branch-off and merge curves, merge commits ringed, reverse ones crossed, highlighted ones
square; ids shown only where the source gives them (Mermaid's are random), tags as labels.

## As built (steps 2-9)

Each type is a file `mermaid.cpp` includes, with its checks in `tests/mermaid_<type>_tests.inc`
and its section in `native_mermaid.md`; the flowchart, sequence and pie goldens are unchanged.
`mermaid.o` text at `-Os`: 82,944 bytes after step 1, 180,931 with all eight (+97,987; budget
130 KB). Beyond or against the plan:

- `FlowLayout` lays out boxes beside an item (state notes) and bars across the flow, with
  spacing per diagram (`Flow::rankGap`, `loopReach`); the shared drawing left `DrawFlow` with its
  arithmetic, so flowchart SVGs keep their bytes.
- State diagrams: one description is drawn as the state's name, two or more under the id and a
  rule, as Mermaid does; in a left-right level notes go above (`left of`) and below (`right of`).
- Class diagrams: `-->` ends in a filled arrowhead, Mermaid's marker; `classDiagram-v2` stays
  refused. ER diagrams: a relationship needs its label (`""` for none), and the cardinality
  symbols are read at either end.
- XY charts: the value axis spans the data and 0 where there are bars (Mermaid's spans the data
  alone, its smallest bar empty); bar series stand side by side (Mermaid overlaps them); without
  an `x-axis` the values are numbered as categories.
- Gantt charts: `tickInterval`, `weekday` and `inclusiveEndDates` are read, not passed over; a
  date format without a date counts from 1970-01-01 (Mermaid: today) and is refused where the
  axis shows days or days are excluded. Refused where Mermaid accepts: points labelled in XY
  lines, `accDescr { }` blocks in charts, automatic task ids, keywords in other letter case.
- Git graphs refuse what Mermaid only warns of (a duplicate id) and merges that bring nothing.
- Optimised after that (git lanes by rank, fewer template instantiations, element structs
  without strings, shared SVG writers and statement readers, tables without relocations), every
  SVG byte-identical: `mermaid.o` 154,195 bytes, 154,592 with the contract fixes that followed
  (master 82,039). Stripped binaries against master: Linux 1,383,360 (1,305,536; 1,412,032
  before the pass), static 2,289,712 (2,211,888), MinGW `rayomd.exe` 1,594,880 (1,509,376;
  1,624,064 before). Warm instructions within +0.24 % of master on every fixture but README.md.
- `--black-text` draws the series in eight distinct greys (they alternated two, so a third
  series repeated the first's).
- Beyond the eight: quadrant charts and user journeys (`mermaid_quadrant.inc`,
  `mermaid_journey.inc`) and class names in bold, as Mermaid draws them: `mermaid.o` 155,684 ->
  169,110 bytes. The quadrant chart's y-axis texts are turned by `matrix(0 -1 1 0 e f)`, as
  `rotate()` would make the converter load libm.
- Then kanban boards and packet diagrams (`mermaid_kanban.inc`, `mermaid_packet.inc`): `mermaid.o`
  177,161 bytes. The four types and the bold names cost the stripped binaries 20,480 bytes (Linux
  1,403,840, static 2,310,192); warm instructions without diagrams unchanged (within 0.01 %),
  every one of the 11,700 SVGs identical but the class diagrams' 525 (`font-weight`).
- Open: edges into a namespace or a composite state can kink at its border (the flowchart's
  ports).

## 10. The palette for the document's colours

**Now.** The document's own colours are literals on the renderers' hot paths: body text
`kBodyRunColors` (`tiny_pdf.cpp:8059`, `11967`), table header fill `TableFill` (8003, 11905),
code tiles (9683, 13021), `kMarkFill` (5718).

**Do.** `--rayo-fg` for body text, `--rayo-surface` for code tiles, inline code and table
headers, `--rayo-border` for table rules, `--rayo-muted` for a theme's header and footer; unset,
the bytes of today. Gate: warm A/B (`rayomd-lab/harness/ab.sh --instructions`) at most +0.3 %
instructions on every fixture without a theme.

**As built.** The renderers read their colours from `DocumentColors` (`tiny_pdf.cpp`), which
`ThemePalette` gives: `kStyleDocumentColors`, the literals of before, unless the theme sets
`--rayo-fg`, `--rayo-surface`, `--rayo-border` or `--rayo-muted`, then a copy made once an export
(`Themed`). Beyond the plan, for one colour of text throughout: list bullets (the colour now
written by `AppendBulletMarker`, no longer kept in the bullet's path), table cells and inline code
take `--rayo-fg`; the cover's author too, its subject and date and the contents' dots
`--rayo-muted`; formula source tiles `--rayo-surface`. Quotes, alerts, callouts, checkboxes,
`<mark>` and highlighted code keep their colours. A cell border's stroke travels with its row
(`CellBorderText::stroke`, 32 bytes copied as the literal was), so a cell tests nothing. Warm
instructions against master (with step 1): +0.05 to +0.25 %, notes.md the most; the corpus
(2,875 PDFs) is byte-identical.
