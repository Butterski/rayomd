# Native Mermaid diagrams

RayoMD draws a defined **subset of Mermaid** natively: flowcharts, sequence diagrams, pie
charts, XY charts, gantt charts and timelines, laid out by RayoMD and written as an SVG document
that its own SVG converter (`src/core/svg.cpp`) turns into a form XObject. It is not Mermaid:
there is no browser, no JavaScript, no theme engine and no new dependency, and the pictures follow
Mermaid's default proportions without copying its pixels.

This file is the engineering contract for the feature. Keep it accurate when the reader, the
layout or the drawing change.

## Guarantees

- **A diagram RayoMD does not draw stays the code block it is today, byte for byte.**
  `Mermaid::ToSvg` returns false for an unsupported diagram type, a statement outside the
  subset, malformed syntax and any input past a [limit](#limits); the caller then draws the
  fence's content as code, exactly as without the feature. A diagram never fails an export.
- Every SVG `ToSvg` writes converts: `ConvertSvg` accepts it and draws something
  (`tests/mermaid_tests.inc` converts every accepted diagram of the tests; the `mermaid` fuzz
  target aborts when one does not convert).
- Malformed, unsupported or hostile input never crashes or hangs. Every phase is linear in the
  input or runs a fixed number of sweeps over a graph whose size the limits bound.
- The SVG uses only what the converter draws without help: `rect`, `circle`, `polygon`, `path`
  (`M`, `L`, `C`, `Z` only) and `text`, presentation attributes, no `<marker>` (arrowheads are
  polygons), no `transform`, no `A` arcs, no `foreignObject`, no scripts, no style sheets. The
  converter loads libm only for rotations, skews and arcs, so a diagram never loads it; the
  module itself calls no libm function (pie slices are cubic Béziers from RayoMD's own sine).
- The same source, host and palette give the same SVG bytes. The module has no mutable global
  state; `ToSvg` is safe from several threads with a host each.

## Interface

`src/core/mermaid.h`, namespace `TinyPdf::Internal::Mermaid`:

```cpp
struct Palette {   // 0xRRGGBB
    uint32_t text, line, nodeFill, nodeStroke, clusterFill, clusterStroke, noteFill, accent, muted, critical;
    uint32_t series[8];   // kDerived: SeriesColour derives it
};
constexpr Palette kDefaultPalette = { 0x333333, 0x333333, 0xECECFF, 0x9370DB, 0xFFFFDE, 0xAAAA33, 0xFFF5AD, 0x9370DB,
    0x666666, 0xFF8888, { kDerived, ... } };
Palette PaletteFor(const PdfTheme& theme, bool blackText);
uint32_t SeriesColour(const Palette& palette, size_t index);
uint32_t TextOn(const Palette& palette, uint32_t fill);
bool ToSvg(std::string_view source, SvgHost& host, const Palette& palette, std::string& svg);
```

- `source` is the fence's content, `host` the `SvgHost` that will convert the SVG: labels are
  measured with `host.TextWidth`, the converter's own measure, so boxes fit their text exactly.
- Sizes are px user units (the converter draws 1 px as 0.75 pt). A diagram larger than 32,767
  units in either direction keeps its layout and gets a smaller `width`/`height` with a
  `viewBox` of its full size, so no number of the form passes the converter's `kMaxReal`.
- Colours come from the palette only. The default palette is Mermaid's default theme;
  `PaletteFor` gives a build's: `kPrintPalette` with `--black-text`, else the default with a
  theme's `accent-color` in `nodeStroke` and `accent`, then the theme's Rayo palette:

  | Theme key | Palette | Drawn as |
  |---|---|---|
  | `--rayo-fg` | `text` | labels, titles, messages |
  | `--rayo-muted` | `muted` | secondary text: axis ticks, dates, commit ids |
  | `--rayo-line` | `line` | edges, arrows, lifelines, slice borders |
  | `--rayo-surface` | `nodeFill` | node and participant boxes |
  | `--rayo-surface-alt` | `clusterFill` | subgraphs, edge label backgrounds, activations |
  | `--rayo-border` | `nodeStroke`, `clusterStroke` | node and subgraph borders |
  | `--rayo-note` | `noteFill` | notes |
  | `--rayo-accent` | `accent` | autonumber marks, derived series colours |
  | `--rayo-critical` | `critical` | critical gantt tasks |
  | `--rayo-series-1` ... `-8` | `series` | pie slices and other series |

- `SeriesColour(palette, k)` is series k's colour: `series[k % 8]` where set, from the ninth on
  mixed towards `nodeFill` (0.45, then 0.7); where unset, derived from `accent` and
  `clusterStroke` (their channels rotated, then mixed towards `nodeFill`), as pie slices always
  were. `TextOn(palette, fill)` is the colour of text on a coloured fill: `text` where its
  luminance is at least as far from the fill's as the opposite extreme's, else white or black.
- `ToSvg(source, host, palette, svg, &geometry)` also reports where the layout put nodes, texts
  and edge ends, for the tests' layout checks.

## The source

- UTF-8 that XML can hold: no control characters but tab, line feed and carriage return, no
  surrogates, U+FFFE or U+FFFF. Anything else refuses the diagram.
- Blank lines and lines starting with `%%` (comments, `%%{init: ...}%%` directives) are skipped,
  also before the header. A front matter block (`---` ... `---`) at the very start is read past;
  its title and configuration are not drawn.
- The first statement names the type: `flowchart` or `graph`, `sequenceDiagram`, `pie`,
  `xychart-beta` or `xychart`, `gantt`, `timeline`. Every other type (`classDiagram`,
  `stateDiagram-v2`, `erDiagram`, `mindmap`, `flowchart-elk`, ...) is refused.
- Labels: runs of white space become one space; `<br>`, `<br/>` and `<br />` (any case) break
  lines; other HTML and Markdown in labels is shown as written. Quoted labels (`"..."`) may hold
  the brackets and characters that would end an unquoted one; neither may span lines.

## Flowcharts

Header: `flowchart` or `graph`, optionally a direction `TB`/`TD` (default), `BT`, `LR`, `RL`.
Statements end at a line feed or `;`.

| Form | Meaning |
|---|---|
| `id` | A node, its label the id. Ids: letters, digits, `_`, bytes past ASCII, `-` between them. |
| `id[text]` `id(text)` `id([text])` `id[[text]]` `id[(text)]` `id((text))` `id{text}` `id{{text}}` | Rectangle, rounded rectangle, stadium, subroutine, cylinder, circle, rhombus, hexagon. |
| `id[/text/]` `id[\text\]` `id[/text\]` `id[\text/]` | Parallelogram, parallelogram leaning left, trapezoid, inverted trapezoid. |
| `id["text"]` | A quoted label, in any of the shapes. A later definition replaces an earlier one. |
| `a --> b` `a --- b` | Arrow, open link. |
| `a -.-> b` `a -.- b` `a ==> b` `a === b` | Dotted, thick. |
| `a --x b` `a --o b` `a <--> b` `a x--x b` `a o--o b` | Cross and circle ends, both ends. |
| `a ~~~ b` | An invisible link: laid out, not drawn. |
| `a ---> b` `a -..-> b` `a ===> b` | Longer links span more layers (up to 8). |
| `a -->|text| b` `a -- text --> b` `a == text ==> b` `a -. text .-> b` | Link labels. |
| `a --> b --> c` `a & b --> c & d` | Chains; `&` links every node on one side with every node on the other. |
| `a --> a` | A loop beside the node. |
| `subgraph id [title]` `subgraph id` `subgraph "title"` `subgraph title words` ... `end` | A subgraph, nested up to 12 deep. A node belongs to the first subgraph it is mentioned in. Its id can be linked to and styled. |
| `direction TB` (and the others) | In a subgraph, its direction; outside, the chart's. |
| `classDef name[,name] props` `class id[,id] name` `id:::name` `style id props` | Styles; `classDef default` applies to every node. Later declarations override earlier ones; `style` overrides classes. |
| `linkStyle ...` `click ...` `accTitle: ...` `accDescr: ...` `accDescr { ... }` | Read past; nothing drawn changes. |

- Style properties drawn: `fill`, `stroke`, `stroke-width` (px, at most 20), `color` (the
  label) and `stroke-dasharray` (at most eight lengths). Colours are names, `#hex`,
  `rgb()`/`rgba()`/`hsl()`/`hsla()` as the converter reads them. Other properties and values
  that do not check are left out.
- Refused: `id>text]` (asymmetric), `(((...)))`, `@{ ... }` shapes, a start end without an
  end (`<--`), two labels on one link, an edge between a subgraph and a node or
  subgraph inside it, a loop on a subgraph, a subgraph declared twice, a shape on a subgraph's id,
  `end` without a subgraph, a subgraph left open, and any other statement.

**Layout.** Each level (the chart and the inside of each subgraph) is a layered (Sugiyama)
layout of its items, the subgraphs among them as boxes laid out first:

1. Cycles broken by a depth-first search in source order, the edges back reversed.
2. Layers by the longest path from the sources, then each source moved down next to its
   nearest successor. Layers are doubled: nodes take even layers, and every edge has a bend on
   the odd layer between, where its label sits as a node of the label's size (labels never
   overlap nodes or each other).
3. Crossings reduced by 8 barycentre sweeps (down and up); the order with the fewest crossings
   (counted with a Fenwick tree) stays.
4. Coordinates by 8 sweeps that place each layer as near the nodes it links to as its order and
   spacing allow (weighted least squares by pooling adjacent violators), long edges weighted to
   stay straight.
5. The level turned to its direction; edges drawn through their bends as Catmull-Rom splines
   (cubic Béziers), clipped to the node's outline, arrowheads as triangles.

An edge into a subgraph crosses its border at a port that the subgraph's own layout routes from
its top or bottom side, so the edge reaches its node around the others. A subgraph that edges
cross takes its parent's direction, as Mermaid's does; one they do not cross, its own.

Proportions: labels 14 px (edge labels 12 px), lines 1.3 em apart; nodes 15 px of padding
across, 10 down; 50 px between nodes of a layer, 50 px between layers; subgraphs 10 px of
padding under a title.

## Sequence diagrams

Header: `sequenceDiagram`. Statements end at a line feed or `;`. Names may hold spaces but none
of `< = > - : , ;`.

| Form | Meaning |
|---|---|
| `participant A` `participant A as Alice` `actor B as Bob` | A box or a stick figure, in order of first mention. |
| `A->B: text` `A-->B: text` | Solid or dotted line without a head. |
| `A->>B: text` `A-->>B: text` | Solid or dotted arrow. |
| `A-xB: text` `A--xB: text` | A cross at the end. |
| `A-)B: text` `A--)B: text` | An open arrowhead (asynchronous). |
| `A->>A: text` | A message to oneself, a loop on the right. |
| `A->>+B: text` `B-->>-A: text` | Activates the target; deactivates the source. |
| `activate A` `deactivate A` | Activation boxes, nested, offset 5 px a level. |
| `Note left of A: text` `Note right of A: text` `Note over A: text` `Note over A,B: text` | Notes. |
| `loop` `alt`/`else` `opt` `par`/`and` `critical`/`option` `break` + text ... `end` | Frames with their keyword and condition, nested up to 16 deep. |
| `rect COLOR` ... `end` | A background in that colour (checked as styles are; no `url()`). |
| `autonumber` `autonumber 10 5` `autonumber off` | Numbers each message from here (from 1 by 1, or from 10 by 5), or stops. |
| `title text` | A title above the diagram. |

- Participants are drawn again under the diagram, as Mermaid does.
- Refused: `create`, `destroy`, `box`, `links`, `link`, `properties`, `details`, `<<->>`
  arrows, `else` outside `alt`, `and` outside `par`, `option` outside `critical`, `end` without a
  frame, a frame left open, deactivating a participant that is not active, and any other
  statement.

**Layout.** Lanes and rows in one pass each: the space between neighbouring lanes is the widest
of their boxes' needs, the messages between them (the widest needs taken by span, narrowest
first), self messages and notes beside them; then the statements go down a row each. Frames
wrap what they hold.

## Pie charts

| Form | Meaning |
|---|---|
| `pie` | The header; `pie showData`, `pie title Text` and `pie showData title Text` too. |
| `title Text` | The title, above the chart. |
| `"Label" : 42.5` | A slice: a label in double quotes and a non-negative decimal number. |
| `showData` | The values in the legend (`Label [42.5]`, as written). |

- Slices go clockwise from the top in source order; each percentage is drawn inside its slice
  where the slice is wide enough for it. A slice of 0 has no wedge and keeps its legend entry.
- Refused: a negative or malformed value, no slice above 0, more than 64 slices.

## XY charts

Header: `xychart-beta` or `xychart`, optionally `horizontal` (the categories down the left side,
bars growing to the right) or `vertical` (the default). A statement a line.

| Form | Meaning |
|---|---|
| `title "Text"` `title Text` | The title, above the chart. |
| `x-axis [a, "b c", d]` `x-axis "Title" [a, b]` `x-axis Title [a, b]` | Categories, quoted where they hold `,`, `]` or `"`; a title before them, quoted or one word. |
| `x-axis "Title" 0 --> 100` `x-axis 0 --> 100` | A number range: each series' values spread evenly from its start to its end. |
| `x-axis Title` `y-axis Title` | A title alone. |
| `y-axis "Title" 0 --> 100` `y-axis 0 --> 100` | The value axis's range, with or without a title. |
| `bar [1, 2.5, -3]` `bar "Name" [...]` | A bar series; a named one gets a legend entry. |
| `line [...]` `line "Name" [...]` | A line series. |
| `accTitle: ...` `accDescr: ...` | Read past. |

- Numbers: an optional sign, digits and a fraction (`-.5`, `+3`, `12.25`), at most 12 digits
  before the point and 6 after.
- Without an x-axis the values are numbered from 1, one category each (Mermaid draws a number
  axis from 1 to their count).
- Without a y range the value axis spans the data, and 0 where there are bars, out to the ticks
  next to it (Mermaid spans the data alone, so its smallest bar has no height). A given range is
  kept; values beyond it are drawn at its end. Bars grow from 0, or from the axis's end nearer
  to it.
- Series take `SeriesColour` in source order across bars and lines. The bars of several series
  stand side by side in their category (Mermaid draws them over each other).
- Refused: no series, a series whose length differs from the categories (along a number range or
  without an x-axis: from the first series), a value that is not such a number (also Mermaid's
  point labels, `[540 "PaLM"]`), categories on the y-axis, a range whose start is not below its
  end, an unknown header option, any other statement.

**Layout.** A plot of 560 by 320 px (320 by 560 on its side), the category axis longer where its
labels need it: equal slots, each at least as wide as its label wrapped at spaces to the slot (to
160 px beside the plot), bars taking 70 % of a slot. Number axes tick at 1, 2 or 5 × 10^n, at
most 10 intervals and as many as keep their labels 12 px apart (8 px between stacked ones),
labelled in `muted`, with gridlines in a tint of `line`. Text stays horizontal: the left axis's
title above it, the bottom axis's under its labels, the legend under the chart's title. Labels
12 px, axis titles 14 px, the title 16 px.

## Gantt charts

Header: `gantt`. A statement a line; the settings hold for the whole chart wherever they stand.

| Form | Meaning |
|---|---|
| `title Text` | The title, above the chart. |
| `section Name` | A band of the tasks after it, its name on the left. |
| `Name : 2024-01-01, 3d` | A task from a date for a duration. |
| `Name : id, 2024-01-01, 2024-01-05` | With an id that `after` can name, to a date. |
| `Name : after a b, 1w` | From the latest end of the tasks named, defined before or after it. |
| `Name : 3d` `Name : 2024-01-09` | From the previous task's end. |
| `Name : done, active, crit, milestone, ...` | Tags before the rest: a done, active or critical bar; a milestone, a rhombus halfway between its start and end. |
| `dateFormat YYYY-MM-DD` | How dates are written: `YYYY`, `YY`, `MM`, `M`, `DD`, `D`, `HH`, `H`, `mm`, `m`, `ss`, `s`, `[text]`, other characters as written (of the letters only `T`); read strictly as dayjs reads them (`M` without a leading zero, `YY` from 1969 to 2068). Default `YYYY-MM-DD`. |
| `axisFormat %d %b` | The tick labels: `%Y %m %d %e %b %H %M %S %%` and text. Default `%Y-%m-%d`. |
| `excludes weekends, monday, 2024-03-15` | Excluded days: weekends, day names, dates (`YYYY-MM-DD` or the dateFormat); several lines add up. |
| `weekend friday` `weekend saturday` | Weekends are Friday and Saturday, or Saturday and Sunday (the default). |
| `inclusiveEndDates` | An end written as a date includes that day. |
| `tickInterval 1day` | The tick step: a count of `millisecond`, `second`, `minute`, `hour`, `day`, `week` or `month` (of seconds, minutes and hours one that divides the next unit, of days up to 31, of months up to 12); kept where its labels stay apart, else the automatic step. |
| `weekday monday` | The day a `tickInterval` of weeks starts on (default Sunday). |
| `todayMarker ...` `click ...` `accTitle: ...` `accDescr: ...` | Read past: nothing drawn changes (RayoMD never draws today). |

- Durations: digits with a fraction (`1.5d`), 12 digits at most, and `ms`, `s`, `m`, `h`, `d`,
  `w`, `M` or `y`, added as dayjs adds them: milliseconds truncated, days and weeks rounded to
  whole days, months and years without their fraction and the day of the month kept where the
  month has it, else its last.
- Dates are exact: milliseconds from 1970-01-01 by the proleptic Gregorian calendar in integer
  arithmetic (Howard Hinnant's `days_from_civil`), years 1 to 9999, no time zone, never the
  clock. A dateFormat of times alone reads them on 1970-01-01, refused where the axisFormat shows
  the day or days are excluded (Mermaid takes today).
- Excludes, as Mermaid's: a task whose end is a duration, or a date not written `YYYY-MM-DD`,
  ends on the n-th day after its start that is not excluded, n its length in whole days (its end
  moves by the excluded days on the way), its bar drawn to before the last run of excluded days;
  an end written `YYYY-MM-DD` stays. Weekdays are counted by whole weeks and the excluded dates
  in one sorted pass. Excluded days are shaded where the chart spans less than six years.
- Refused: other dateFormat tokens (`MMM`, `Do`, `hh`, `A`, `X`, ...) and axisFormat codes,
  `until`, `vert`, `topAxis`, `displayMode`, `includes`, `accDescr { ... }`, an `after` naming
  an unknown id, a cycle of `after`s, a first task without a start, an end before its start, a
  date or duration that does not read, dates outside the years 1 to 9999, every weekday
  excluded, `#` or `;` in a setting or task, any other statement.

**Layout.** A time axis of 600 px from the earliest start to the latest end, ticked at the finest
step of d3's ladder (1 to 500 ms; 1, 5, 15, 30 s; 1, 5, 15, 30 min; 1, 3, 6, 12 h; 1, 2 days; a
week from Sunday; 1, 3 months; 1, 2, 5, 10, ... 5,000 years) that the axisFormat shows and whose
labels keep 8 px apart, at d3's places (days of the month from the 1st, months from January,
...), with gridlines. A row of 26 px a task with a bar of 20 px; sections as bands, alternately
a tint of a series colour and of `clusterFill`, their names wrapped at 150 px on the left. Bars
in `nodeFill` (active `clusterFill`, done a tint of `muted`, critical `critical`, or a `critical`
border on an active or done one); a label inside its bar where it fits, in `TextOn` the fill,
else after it, or before it where after would reach 75 px past the axis. Labels 12 px, the title
16 px.

## Timelines

Header: `timeline`, optionally `LR`. A statement a line.

| Form | Meaning |
|---|---|
| `title Text` | The title, above the chart. |
| `section Name` | A box over the periods after it; they and their events take its series colour. |
| `Period` | A period without events. |
| `Period : event : event` | A period and its events, each after a `:` and a blank (a `:` that text follows stays in the event, `at 10:30`). |
| `: event` | More events of the period before. |
| `# ...` `accTitle: ...` `accDescr: ...` | Read past (Mermaid's `#` comment, at the start of a line). |

- Without sections, each period takes the next series colour; events are boxes of their
  period's colour tinted towards white, text in `TextOn` the fill.
- Refused: `timeline TD` and other header words, an event before any period, an empty event, a
  `:` with text right after it that starts no event (`2020 :x`), `#` in a period, `:` in a
  section's name, periods before the first section (Mermaid leaves them out), any other
  statement.

**Layout.** A column a period, left to right, 150 px wide (wider where a word is longer) and 20 px
apart: section boxes over their periods' columns, period boxes as tall as the tallest, a line with
an arrowhead under them, each period's events stacked under it 10 px apart, a dashed line from the
period down through them. Text wraps at spaces into the column in one pass over the words.
Periods and sections 14 px, events 12 px, the title 16 px.

## Limits

One diagram: 128 KiB of source, labels of 2,048 bytes and 32 lines; flowcharts of 1,000 nodes,
256 subgraphs nested 12 deep, 2,000 edges (after chains and `&` are expanded), 256 class names,
20,000 nodes of all levels' layered graphs (items, ports and bends); sequence diagrams of 64
participants, 2,000 statements and frames nested 16 deep; pies of 64 slices; XY charts of 16
series, 1,000 categories and 10,000 values; gantt charts of 1,000 tasks and 1,000 excluded dates
(as written); timelines of 256 periods and 2,000 events; 768 KiB of text drawn (a label repeats
on every link `&` makes) and 4 MiB of SVG.
Past any limit the diagram is refused and shown as code. A 200-node flowchart with 299 edges
lays out in about 3 ms (2.8 ms at `-Os`, and 1.5 ms more for `ConvertSvg`; 186 KB of SVG).

These keep the SVG within the converter's limits: 1 MiB of text, 64 KiB a text element,
500,000 elements and 64 MiB of content.

## Files

| File | Role |
|---|---|
| `src/core/mermaid.{h,cpp}` | Reading, layout and SVG writing for flowcharts, sequence diagrams and pie charts, the other types' files included. Built at `-Os`. |
| `src/core/mermaid_axis.inc` | What charts share: chart numbers, nice ticks, wrapped labels, the calendar, time ticks and their labels. |
| `src/core/mermaid_xychart.inc` `mermaid_gantt.inc` `mermaid_timeline.inc` | XY charts, gantt charts, timelines. |
| `src/core/svg.{h,cpp}` | Converts the SVG into a form (`ConvertSvg`). |
| `tests/mermaid_tests.inc` | Syntax, refusals, layout invariants, golden SVG digests, conversion and limits; core check 125. |
| `tests/mermaid_xychart_tests.inc` `mermaid_gantt_tests.inc` `mermaid_timeline_tests.inc` | The same for each chart type, included by `mermaid_tests.inc`. |
| `tests/fuzz/` | The `mermaid` target: a fixed-width host, then `ConvertSvg` on what it drew. |

## Verifying a change

```sh
build/<dir>/rayomd-core-tests          # exit code 125 is the Mermaid check
build/<dir>/tests/fuzz/rayomd-fuzz-replay tests/fuzz/regressions tests/fuzz/seeds
```

The golden digests in `tests/mermaid_tests.inc` pin the SVG of a few diagrams under a fixed-width
host: a change of what diagrams look like moves them; re-pin them on purpose and say why. Look
at the pictures after a layout change: `rsvg-convert` draws the SVGs much as RayoMD does.
