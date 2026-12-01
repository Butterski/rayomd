# Native Mermaid diagrams

RayoMD draws a defined **subset of Mermaid** natively: flowcharts, sequence diagrams, pie charts,
state, class and entity relationship diagrams, XY charts, gantt charts, timelines, quadrant charts,
user journeys, kanban boards, packet diagrams, mind maps and git graphs, laid out by RayoMD and
written as an SVG document that its own SVG converter (`src/core/svg.cpp`) turns into a form
XObject. It is not Mermaid: there is no browser, no JavaScript, no theme engine and no new
dependency, and the pictures follow Mermaid's default proportions without copying its pixels.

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
  polygons), no `transform` but a quarter turn written as its matrix (`matrix(0 -1 1 0 e f)`, the
  quadrant chart's y-axis texts), no `A` arcs, no `foreignObject`, no scripts, no style sheets.
  The converter loads libm only for rotate(), skews and arcs, so a diagram never loads it; the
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
  `kPrintPalette`'s series are eight greys of luminance 0.5 to 0.85, each at least 0.1 from the
  next, so `--black-text` (which blackens a luminance below 0.5) keeps neighbouring slices, bars
  and lines apart and the black labels on them readable.
- `ToSvg(source, host, palette, svg, &geometry)` also reports where the layout put nodes, texts
  and edge ends, for the tests' layout checks.

## The source

- UTF-8 that XML can hold: no control characters but tab, line feed and carriage return, no
  surrogates, U+FFFE or U+FFFF. Anything else refuses the diagram.
- Blank lines and lines starting with `%%` (comments, `%%{init: ...}%%` directives) are skipped,
  also before the header. A front matter block (`---` ... `---`) at the very start is read past;
  its title and configuration are not drawn.
- The first statement names the type: `flowchart` or `graph`, `sequenceDiagram`, `pie`,
  `stateDiagram-v2` or `stateDiagram`, `classDiagram`, `erDiagram`, `xychart-beta` or `xychart`,
  `gantt`, `timeline`, `quadrantChart`, `journey`, `kanban`, `packet-beta` or `packet`, `mindmap`,
  `gitGraph`. Every other type (`sankey-beta`, `block-beta`, `requirementDiagram`,
  `flowchart-elk`, `classDiagram-v2`, ...) is refused.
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

## State diagrams

Header: `stateDiagram-v2` or `stateDiagram`. Statements end at a line feed. State ids: letters,
digits, `_`, bytes past ASCII, `-` and `.` between them.

| Form | Meaning |
|---|---|
| `id` `state id` | A state, its name the id. |
| `state "text" as id` `id : text` | A description of the state. One description is drawn as its name; with two or more (each statement adds one) the box shows the id, a rule, and the descriptions, as Mermaid does. |
| `a --> b` `a --> b : text` | A transition, labelled as flowchart links are. |
| `[*] --> a` `a --> [*]` | The start (a filled circle) where `[*]` is the source, the end (a ring round a dot) where it is the target: one of each per scope, the top level and each composite. |
| `state id {` ... `}` `state "text" as id {` ... `}` | A composite state, nested up to 12 deep, transitions to and from it as to a subgraph. A state belongs to the first composite it is mentioned in. |
| `state id <<choice>>` `<<fork>>` `<<join>>` | A small rhombus; a bar across the flow (70 × 7 px, upright where the flow goes across). |
| `note left of id : text` `note right of id` ... `end note` | A note beside the state; a note's lines are the lines up to `end note`, several notes on one side are one note. |
| `direction TB` (and `BT`, `LR`, `RL`) | In a composite, its direction; outside, the diagram's (default `TB`). |
| `classDef name[,name] props` `class a,b name` `id:::name` | Styles, as in flowcharts (`:::` also in transitions). |
| `accTitle: ...` `accDescr: ...` `accDescr { ... }` `%% ...` | Read past. |

- Refused: concurrent regions (`--` in a composite), other `<<...>>` stereotypes, a composite
  declared twice or made a choice, fork or join, `[*]` alone or with a description, notes `over`
  a state or floating (`note "text" as N`), an empty note, `style`, `hide empty description`,
  chains (`a --> b --> c`), `}` without a composite, a composite left open, a transition between
  a composite and a state inside it, and any other statement.

**Layout.** The flowchart's layered layout (*Flowcharts*, *Layout*): states are its nodes, composite
states its subgraphs, `[*]` nodes belong to the composite they are written in. A note is laid out
with its state as one item: beside it on the level's order axis (left and right where the flow
goes down or up, above and below where it goes across, so transitions never cross it), 16 px
away and centred on it; transitions end on the state's own outline.

Proportions: states are rounded boxes (`rx` 5) with 15 px of padding across and 8 down, a rule
4 px under the name; start and end circles 14 px across; choices 28 px; notes 10 px of padding
across and 6 down. Colours: states in `nodeFill`/`nodeStroke`, composites in
`clusterFill`/`clusterStroke` with their name over a rule at the top, start, end, forks and joins
in `line`, notes in `noteFill`/`clusterStroke`.

## Class diagrams

Header: `classDiagram`. Statements end at a line feed or `;`. Class names: letters, digits, `_`,
bytes past ASCII, `-` between them.

| Form | Meaning |
|---|---|
| `class A` `class A {` members `}` `class A {}` | A class; a body holds a member or `<<annotation>>` a line. |
| `A : member` | A member. With `(` it is a method, else an attribute; members are drawn as written, left-aligned. A trailing `$` (at the end, or right after the parameters) makes it static, drawn underlined; `*` abstract, left out of the text. |
| `class A~T~` `List~int~ ids` `List~List~int~~` | Generics, drawn `A<T>`; a leading `~` is the package visibility. |
| `class A["label"]` | The label drawn instead of the name. |
| `<<interface>> A` `class A <<interface>>` | Annotations, in guillemets over the name. |
| `A <\|-- B` `A *-- B` `A o-- B` `A <-- B` `A -- B` `A <.. B` `A <\|.. B` `A .. B` | Inheritance, composition, aggregation, association, link; dotted: dependency, realization, dotted link. Each mark may stand at either end (`B --\|> A`, `B --* A`, ...) or both (`A <\|--\|> B`). |
| `A "1" --> "*" B` | Cardinalities beside the ends. |
| `A --> B : text` | A label on the middle of the line. |
| `namespace N {` class statements `}` | A subgraph of its classes; written again, the same one. |
| `note "text"` `note for A "text"` | A note; one for a class joined to it by a dashed line. `\n` and `<br>` break its lines. |
| `direction TB` (and `BT`, `LR`, `RL`) | The diagram's direction. |
| `style A props` `classDef name props` `cssClass "A,B" name` `class A:::name` `A:::name` | Styles, as in flowcharts; notes take none. |
| `click ...` `link ...` `callback ...` `accTitle: ...` `accDescr ...` `%% ...` | Read past. |

- Refused: lollipop interfaces (`()--`, `--()`), backtick names, `:::` in a relation, a bare
  name, an unclosed body, generic or label, text after a body's `{`, a namespace inside another
  or holding anything but class statements, a note without a quoted text, `cssClass` naming an
  unknown class, an annotation without a class, an empty member, and any other statement.

**Layout.** The flowchart's layered layout, relations as its edges going from the class written
first, namespaces as its subgraphs. Cardinalities sit beside the line past the end's mark, on the
side towards the class's middle, else the other, moved along the line until they clear the class,
the marks and lines that end there and the cardinalities placed before (at a class with more
than 64 ends each takes its first place); the space between the layers grows to hold them.

Proportions: classes 10 px of padding across; the annotations and the name (in bold, as in
Mermaid: the host's bold face, measured as drawn) 8 px from the box's top and the first rule,
members 6 px inside their compartment, an empty compartment 12 px; marks 18 px along the line and
14 px across (arrows as flowchart arrowheads); relation lines 1.5 px, dotted `4 3`.
Colours: classes in `nodeFill`/`nodeStroke`, namespaces in `clusterFill`/`clusterStroke`, notes
in `noteFill`/`clusterStroke`, lines and marks in `line`.

## ER diagrams

Header: `erDiagram`. Statements end at a line feed. Entity names: letters, digits, `-`, `_`,
bytes past ASCII.

| Form | Meaning |
|---|---|
| `NAME` | An entity. |
| `name[Label]` `name["Label"]` | The label drawn instead of the name (here or in a relationship). |
| `NAME {` attributes `}` `NAME {}` | Attributes, one a line: `type name`, then optionally keys `PK`, `FK`, `UK` (separated by commas) and a `"comment"`. Types start with a letter and may hold digits, `-`, `_`, brackets and parentheses (`varchar(255)`, `string[]`) and end with `?`; names may start with `*`. |
| `A \|\|--o{ B : label` | A relationship: a cardinality at each end, `--` identifying (solid) or `..` not (dashed), and a label, one word or quoted (`""` for none). |
| `\|o` `o\|` · `\|\|` · `}o` `o{` · `}\|` `\|{` | Zero or one · exactly one · zero or more · one or more, at either end. |
| `direction TB` (and `BT`, `LR`, `RL`) | The diagram's direction. |
| `style a,b props` `classDef name props` `class a,b c1,c2` `NAME:::c1,c2` | Styles, as in flowcharts (`:::` also in relationships). |
| `accTitle: ...` `accDescr ...` `%% ...` | Read past. |

- Refused: the word forms of cardinalities (`one or more`, `only one`, `1+`, `to`,
  `optionally to`, ...), a relationship without a label or with unquoted words, quoted entity
  names, subgraphs, an attribute without a type or a name or with other keys, an unclosed
  block, alias or text, and any other statement.

**Layout.** The flowchart's layered layout, relationships as its edges from the entity written
first, with 36 px between the layers (room for the marks at both ends) and self relationships
as loops reaching 54 px. At each end, next to the entity, the maximum (a bar for one, a crow's
foot 16 px long and 16 px wide for many), further out the minimum (a bar for one, a ring of
5 px radius for zero, the line stopping at the ring).

Proportions: an entity is a table: its name in a row of 8 px of padding down and 15 across,
then a row per attribute, its cells (12 px text) 8 px of padding across and 4 down, the columns
as wide as their widest cell and left out where no row fills them, the last widened to the box.
An entity without attributes is at least 100 × 75 px. Colours: entities in
`nodeFill`/`nodeStroke`, attribute rows alternating `nodeFill` tinted 0.6 and 0.85 towards
white, lines and marks in `line`.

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
- Without an x-axis the values are numbered from 1, one category each, at most 1,000 (Mermaid
  draws a number axis from 1 to their count).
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
  clock. A dateFormat of times alone (a `Y` only in `[text]` reads no year) reads them on
  1970-01-01, refused where the axisFormat shows the day or days are excluded (Mermaid takes
  today).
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
  section's name, periods before the first section (Mermaid leaves them out), `accDescr { ... }`
  (and `accTitle {`), any other statement.

**Layout.** A column a period, left to right, 150 px wide (wider where a word is longer) and 20 px
apart: section boxes over their periods' columns, period boxes as tall as the tallest, a line with
an arrowhead under them, each period's events stacked under it 10 px apart, a dashed line from the
period down through them. Text wraps at spaces into the column in one pass over the words.
Periods and sections 14 px, events 12 px, the title 16 px.

## Mind maps

Header: `mindmap`, alone on its line. Then a node per line: its parent is the nearest node above
it that is less indented, a tab and a space counting one column each, as in Mermaid. The first
node is the root.

| Form | Meaning |
|---|---|
| `text` | A node of plain text, Mermaid's default shape: a box with round corners, underlined. |
| `id[text]` `id(text)` `id((text))` `id))text((` `id)text(` `id{{text}}` | Square, rounded, circle, bang, cloud, hexagon. The id may be left out; it is not drawn. |
| `id["text"]` | Quoted text, in any of the shapes; it may hold brackets. |
| `::icon(...)` `:::class names` | On a line of their own after a node: read past. |

- Text wider than 200 px wraps at spaces, as Mermaid's `maxNodeWidth`; `<br>` breaks lines.
- Refused: a second root (a line, after the first node, as little indented as it), Markdown
  strings (`` "`...`" ``), a shape that does not close as it opened or has text after it, an
  empty shape, a lone `{` or `}`, the `(-`/`-)` forms, a class or icon on a node's line or before
  the first node, text after the header.

**Layout.** A tidy tree. The root is in the middle; its branches in source order go down its
right side, then up its left (clockwise), split where the two sides' heights come closest. A
subtree is a band of its children's bands stacked downwards, its node centred between the first
and the last child's; one pass up the tree measures the bands, one down places them. Children
stand 50 px out from their parent's side, subtrees 10 px apart (the root's branches 20 px).

The root is drawn in the node colours with 16 px text; branch k of the root in
`SeriesColour(palette, k)`, its deeper nodes tinted towards white (0.45, then 0.7), text by
`TextOn`. Edges are cubic Béziers from a parent's side to its child's, in the branch's colour,
3, 2 and then 1.5 px wide. Clouds (bumps) and bangs (edges curved in) are Bézier paths.

## Git graphs

Header: `gitGraph` or `gitGraph:`, or with a direction: `gitGraph LR:` (the default), `TB:`,
`BT:`. A statement per line; `%%` starts a comment, also after a statement.

| Form | Meaning |
|---|---|
| `commit` | A commit on the current branch, after its head. |
| `commit id: "x" tag: "v1" type: HIGHLIGHT` | Options in any order: an id, drawn beside the commit; tags, any number; `type:` `NORMAL`, `REVERSE` (crossed) or `HIGHLIGHT` (a square). Strings in `"` or `'`, without escapes. |
| `branch name` `branch "name" order: 2` | A branch at the current head, then checked out, as in Mermaid. Names: letters, digits and `_`, with `-`, `.` and `/` inside; or quoted. |
| `checkout name` `switch name` | Makes the branch current. |
| `merge name` with `id:`, `tag:`, `type:` | A merge commit, ringed (`type:` draws it as that type instead). |
| `cherry-pick id: "x"` with `parent: "y"`, `tag:` | A copy of commit x on the current branch with two cherries, tagged `cherry-pick:x` (`cherry-pick:x\|parent:y` for a merge commit) or with the tags given; a link from x, as Mermaid draws. |
| `accTitle: ...` `accDescr: ...` `accDescr { ... }` | Read past. |

- The main branch is `main`; a `%%{init}%%` directive's `mainBranchName` is read past with the
  directive.
- Ids are drawn only where the source gives them; Mermaid's own are random.
- Refused, as Mermaid's errors: an unknown branch, a branch made twice, merging a branch into
  itself, merging when either side has no commits, when both have one head or when the current
  head is on the other branch, a duplicate id (Mermaid only warns for `commit`, and loses a
  commit), cherry-picking an unknown commit, one of the current branch, a merge commit without
  `parent:`, a `parent:` that is not its parent, or onto a branch without commits. Also refused:
  merging a branch whose head is an older commit of the current branch (nothing new), no commit
  at all, `msg:` and bare messages, `title`, `;`, and any other statement.

**Layout.** A lane per branch: main first, then by `order:` (0 where not given), branches of one
order as they were made; lane k in `SeriesColour(palette, k)`. Each commit takes a column of its
own in source order, 50 px after the one before and further where labels on its lane's side need
room; lanes are 50 px apart and further for the labels between them and the branch names. LR:
commits go right, lanes down, branch names in a column at the left; TB and BT: commits go down
or up, lanes right, branch names at the top or the bottom.

Commits are circles of 10 px radius in their lane's colour. Links, 4 px wide, run from a
parent's outline to its commit's: along a lane; to a branch's first commit, across from the
parent and then along; from a merged or picked commit, along its lane and then across into the
commit where that lane is clear up to it, else across first where the commit's lane is clear,
else along the channel between the commit's lane and its neighbour. Turns are quarter circles of
14 px. A merge's link from the merged branch takes that branch's colour, all others the commit's.
Ids (12 px, `muted`, on a `nodeFill` background) go after the lane (under it in LR, right of it
going down), tags before it; either moves over when links leave or enter the commit only on its
side. Branch names are boxes of their lane's colour, with dashed guides along the lanes.

## Quadrant charts

Header: `quadrantChart`, alone on its line. A statement a line.

| Form | Meaning |
|---|---|
| `title Text` | The title, above the chart. |
| `x-axis Low --> High` `x-axis Low -->` `x-axis Low` | The texts under the left and the right half; an arrow without its text is drawn after the first (`Low ⟶`), as Mermaid does. |
| `y-axis Low --> High` `y-axis Low` | The texts beside the lower and the upper half, turned to read upwards. |
| `quadrant-1 Text` ... `quadrant-4 Text` | The texts of the quadrants: 1 top right, 2 top left, 3 bottom left, 4 bottom right. |
| `Name: [x, y]` | A point, `x` and `y` from 0 to 1 (`y` upwards), its name under it. |
| `Name: [x, y] radius: 12, color: #f80, stroke-color: #333, stroke-width: 2px` | Its look, in any order: the radius (at most 100), the fill, the outline and its width (at most 20); the outline only with a width, as in Mermaid. |
| `Name:::class: [x, y]` `classDef class color: #f80, radius: 8` | A class's look under the point's own. |
| `accTitle: ...` `accDescr: ...` `%% ...` | Read past. |

- Texts as written or in double quotes; a quoted one may hold a `,` or `:`.
- Refused: a value outside 0 to 1 or not a number, one value, a missing bracket, a style other
  than the four or a value RayoMD cannot check, a radius of 0, a class no `classDef` names, a
  Markdown string (`` "`...`" ``), an empty text, `quadrant-5` and any other statement, a chart
  of nothing but a title.

**Layout.** Four quadrants of 200 px square, their texts (14 px) at the top of each where there
are points and in its middle where there are none, wrapped at 190 px. The x-axis texts go under
the points from the left of each half; without points, over the quadrants, centred (Mermaid's
default). The y-axis texts go left of everything, turned a quarter (written as
`matrix(0 -1 1 0 e f)`, which the converter applies without a sine), from the bottom of each
half or centred. Points are circles of 5 px radius unless styled, their names (12 px) 5 px under
them; the chart grows to hold points and names at its edges.

Colours: quadrants `nodeFill` tinted towards white by 0, 0.25, 0.5 and 0.75 (1 to 4), their
borders `nodeStroke` (1 px inside, 2 px around), points `accent`, texts `text` (on the quadrants
`TextOn` their fill).

## User journeys

Header: `journey`, alone on its line. A statement a line.

| Form | Meaning |
|---|---|
| `title Text` | The title, above the journey. |
| `section Name` | A box over the tasks after it, in its series colour. |
| `Task: 5` `Task: 3: Ana, Ben` | A task, its score (1 to 5) and the actors in it. |
| `# ...` `accTitle: ...` `accDescr: ...` `%% ...` | Read past (Mermaid's `#` comment, at the start of a line). |

- Refused: a score that is not one of 1 to 5 (`0`, `6`, `4.5`), a missing score, an empty actor,
  `:` among the actors, `#` in a task, a section without a name or with `:` or `#` in it, tasks
  before the first section, `accDescr { ... }`, any other statement.

**Layout.** A column a task, left to right, 150 px wide and 30 px apart: the section boxes over
their tasks' columns, the task boxes (text wrapped at 130 px, at least 50 px tall) with a dot of
7 px radius on their top edge for each of their actors, a line with an arrowhead under them,
then each task's face: a circle of 15 px radius as high as its score (5 at the top, 30 px lower
for each point less), with a smile above 3, a straight mouth at 3 and a frown below, on a dashed
line down the column. The actors are listed at the left, a dot and a name each.

Colours: sections in the series colours in order, their tasks tinted halfway towards white
(text `TextOn` the fill), actors in the series colours after the sections', faces `noteFill`
outlined in `muted`, the line `line`.

## Kanban boards

Header: `kanban`, alone on its line. A column or a card a line.

| Form | Meaning |
|---|---|
| `id[Title]` `[Title]` `Title` | A column, on a line indented no more than the first column. |
| `id[Text]` `[Text]` `Text` | A card of the column before it, on a line indented more than the first column. |
| `Text@{ ticket: MC-1, assigned: 'Ana', priority: 'High' }` | A card's ticket and the one it is assigned to, under its text; its priority (`Very High`, `High`, `Low`, `Very Low`), a bar on its left edge; `label` in place of its text. Values as written (up to the next comma) or in single or double quotes (up to the closing one), as YAML's flow mappings read them. |
| `accTitle: ...` `accDescr: ...` `%% ...` | Read past. |

- Ids are read past: a card shows its text, and ids need not be unique, as in Mermaid.
- Refused: an empty text, a bracket or brace in a text, an id with a character ids cannot have,
  metadata on a column or over several lines, a key other than the four or one given twice, a
  priority other than the four, an empty value, an unclosed quote or text after one, a board
  without columns, any other statement.

**Layout.** Columns 200 px wide side by side, 10 px apart and as tall as the tallest: the title
(14 px, wrapped at 180 px) at the top, the cards under it in order, 180 px wide and 10 px apart,
their text (14 px) wrapped at 164 px. A card's ticket and the one it is assigned to (12 px) share
a line under the text, left and right, unless they would come within 12 px of each other; then
the ticket goes over the other, each wrapped. A long word stays whole, as in every wrapped label.

Colours: columns in the series colours tinted 75 % towards white, bordered in the colour; cards
`nodeFill` tinted 70 % towards white, bordered `nodeStroke`, their text `TextOn` that fill, ticket
and assignee `muted`; priority bars `critical` (Very High), `critical` tinted 45 % (High), `accent`
tinted 35 % (Low), `muted` tinted 50 % (Very Low). Tickets are no links: Mermaid's `ticketBaseUrl`
is configuration, which RayoMD does not read.

## Packet diagrams

Header: `packet-beta` or `packet`, alone on its line. A field a line.

| Form | Meaning |
|---|---|
| `title Text` | The title, under the rows, where Mermaid draws it. |
| `0-15: "Name"` `16: "Name"` | A field of the bits from the first to the last, or of one bit. |
| `+8: "Name"` | A field of the next 8 bits. |
| `accTitle: ...` `accDescr: ...` `%% ...` | Read past; a `%%` comment also after a field. |

- Names in double or single quotes, possibly empty; blanks allowed around the numbers, `-`, `+`
  and `:`. Each field starts where the one before ends (the first at bit 0), as Mermaid requires.
- Refused: a gap or an overlap, a range that ends before it starts, `+0`, a name without quotes
  or with text after it, a bit number of ten digits, a bit past 8,191, a diagram of nothing but a
  title, any other statement.

**Layout.** Rows of 32 bits, 32 px a bit and 32 px tall, 15 px apart; a field across a row's end
goes on at the start of the next. Each field's name (12 px) is centred in it, the numbers of its
first and last bit (10 px) over its corners, one number over a field of one bit. Names are not
wrapped or shrunk: one wider than its field passes its borders, as in Mermaid.

Colours: fields `nodeFill` bordered `nodeStroke`, names `TextOn` that fill, bit numbers `muted`,
the title `text`.

## Limits

One diagram: 128 KiB of source, labels of 2,048 bytes and 32 lines; flowcharts of 1,000 nodes,
256 subgraphs nested 12 deep, 2,000 edges (after chains and `&` are expanded), 256 class names,
20,000 nodes of all levels' layered graphs (items, ports and bends); sequence diagrams of 64
participants, 2,000 statements and frames nested 16 deep; pies of 64 slices; state diagrams of
1,000 states (start, end, fork, join and choice nodes and composites included), 256 composites
nested 12 deep, 2,000 transitions and 1,000 notes; class diagrams of 1,000 classes and notes,
256 namespaces, 2,000 relations (note links included) and 4,000 members and annotations; ER
diagrams of 1,000 entities, 2,000 relationships, 4,000 attributes and 8,000 class uses (each class
a `class` statement names, for each entity it names); XY charts of 16 series,
1,000 categories and 10,000 values; gantt charts of 1,000 tasks and 1,000 excluded dates (as
written); timelines of 256 periods and 2,000 events; quadrant charts of 1,000 points and 256
classes; user journeys of 1,000 tasks and 64 actors; kanban boards of 64 columns and 1,000 cards;
packet diagrams of 1,000 fields and 8,192 bits; mind maps of 1,000 nodes; git graphs of 2,000
commits and 64 branches; 768 KiB of text drawn (a label repeats on every link `&` makes)
and 4 MiB of SVG.
Past any limit the diagram is refused and shown as code. A 200-node flowchart with 299 edges
lays out in about 3 ms (2.8 ms at `-Os`, and 1.5 ms more for `ConvertSvg`; 186 KB of SVG).

These keep the SVG within the converter's limits: 1 MiB of text, 64 KiB a text element,
500,000 elements and 64 MiB of content.

## Files

| File | Role |
|---|---|
| `src/core/mermaid.{h,cpp}` | Reading, layout and SVG writing: the shared helpers, the layered layout (`FlowLayout`), flowcharts, sequence diagrams and pie charts, and the dispatch to the other types, whose files it includes in its translation unit. Built at `-Os`. |
| `src/core/mermaid_state.inc` | State diagrams. |
| `src/core/mermaid_class.inc` | Class diagrams and the relation drawing ER diagrams share, included after it. |
| `src/core/mermaid_er.inc` | ER diagrams, included after `mermaid_class.inc`. |
| `src/core/mermaid_axis.inc` | What charts share: chart numbers, nice ticks, wrapped labels, the calendar, time ticks and their labels. |
| `src/core/mermaid_xychart.inc` `mermaid_gantt.inc` `mermaid_timeline.inc` | XY charts, gantt charts, timelines, included after `mermaid_axis.inc`. |
| `src/core/mermaid_quadrant.inc` `mermaid_journey.inc` | Quadrant charts and user journeys, included after `mermaid_axis.inc`, whose numbers, wrapped labels and groups they use. |
| `src/core/mermaid_kanban.inc` `mermaid_packet.inc` | Kanban boards and packet diagrams; the board wraps its labels with `mermaid_axis.inc`'s `WrapLabel`. |
| `src/core/mermaid_mindmap.inc` | Mind maps. |
| `src/core/mermaid_git.inc` | Git graphs; included after `mermaid_mindmap.inc`, whose `kKappa` it uses. |
| `src/core/svg.{h,cpp}` | Converts the SVG into a form (`ConvertSvg`). |
| `tests/mermaid_tests.inc` | Syntax, refusals, layout invariants, golden SVG digests, conversion and limits; core check 127. |
| `tests/mermaid_state_tests.inc` | The same for state diagrams, included by `mermaid_tests.inc`. |
| `tests/mermaid_class_tests.inc` | The same for class diagrams. |
| `tests/mermaid_er_tests.inc` | The same for ER diagrams. |
| `tests/mermaid_xychart_tests.inc` `mermaid_gantt_tests.inc` `mermaid_timeline_tests.inc` | The same for each chart type. |
| `tests/mermaid_quadrant_tests.inc` `mermaid_journey_tests.inc` | The same for quadrant charts and user journeys. |
| `tests/mermaid_kanban_tests.inc` `mermaid_packet_tests.inc` | The same for kanban boards and packet diagrams. |
| `tests/mermaid_mindmap_tests.inc` | The same for mind maps. |
| `tests/mermaid_git_tests.inc` | The same for git graphs. |
| `tests/fuzz/` | The `mermaid` target: a fixed-width host, then `ConvertSvg` on what it drew. |

## Verifying a change

```sh
build/<dir>/rayomd-core-tests          # exit code 127 is the Mermaid check
build/<dir>/tests/fuzz/rayomd-fuzz-replay tests/fuzz/regressions tests/fuzz/seeds
```

The golden digests in `tests/mermaid_tests.inc` pin the SVG of a few diagrams under a fixed-width
host: a change of what diagrams look like moves them; re-pin them on purpose and say why. Look
at the pictures after a layout change: `rsvg-convert` draws the SVGs much as RayoMD does.
