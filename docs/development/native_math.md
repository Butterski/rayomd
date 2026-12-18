# Native math (TeX subset)

RayoMD typesets a defined **TeX math subset** natively. It is not LaTeX: there are no
packages, macros, counters or cross-references, and anything outside the subset degrades
to readable output instead of failing. No browser, TeX installation, font file on the
system or new dependency is involved: the formula fonts are built into RayoMD.

This file is the engineering contract for the feature. Keep it accurate when the parser,
the layout or the Markdown rules change.

## Guarantees

- **Math adds nothing to a document without math syntax: it renders byte for byte as
  without the feature.** `tests/core_tests.cpp` (`CheckNoMathGolden`) pins this with
  SHA-256 digests of an ASCII fixture; the standard-font path is platform independent, so
  the digests hold on Windows and Linux. They move only with a deliberate change of the
  plain-text output, which re-pins them and says why.
- An ASCII document with math stays on the standard-font path, and so does a Latin one
  (every character in WinAnsiEncoding). Math loads no font file: it embeds its own formula
  fonts, subset to the glyphs the formulas paint.
- Malformed, unsupported or hostile input never crashes, hangs or fails the export. Every
  limit has one defined outcome (see [Limits](#limits)).
- The module has no mutable global state; `Layout` and `Emit` are safe from several threads.

## Markdown syntax

| Form | Meaning |
|---|---|
| `$x^2$` | Inline formula. Pandoc's rule: the opening `$` is followed by a non-space, the closing `$` is preceded by a non-space and not followed by a digit. The first closing candidate decides. |
| `$$ … $$` on its own line(s) | Display formula (block). A blank line inside ends the attempt; an unterminated `$$` is literal text. |
| `text $$…$$ text` | Display formula inside a paragraph, on a line of its own. |
| ```` ```math ```` / `~~~math` fence | Display formula (GitHub style). An empty or unterminated one stays a code block. |
| `\( x \)` | Inline formula, **only with inner spaces**. `\(x\)` stays an escaped parenthesis pair. |
| `\[` … `\]` on their own lines, or `\[ x \]` as a whole line | Display formula. Inline `\[…\]` is not recognised (it is a common bracket escape). |

- `\$` is a literal dollar. `$5 and $10`, `$x$5` and an unterminated `$x` stay literal.
- Code spans and fenced code are opaque: a `$` inside them never starts a formula.
- Emphasis markers inside a formula are inert (`$a*b*c$`, `$a_i + b_j$`).
- Table rows are split at every unescaped `|` as before; write `\|` for a bar inside a
  formula in a table cell (`$\|x\|$` is the formula `|x|`). A table row that contains `$`
  or `\(` keeps its backslashes; other rows drop escape backslashes as before.
- An inline candidate longer than 1,024 bytes (8,192 for `$$…$$`) is not typeset: it is
  shown verbatim as one code span.
- Headings and table cells keep their formulas: the parser stores them between private
  sentinel bytes (`0x01 … 0x02`) and sets `Block::hasMath`. Sentinel bytes in user input
  are removed, and a block without `hasMath` takes the unchanged plain-text path.

## TeX subset

Supported (complete tables: `src/core/math_symbols.inc`, generated):

- Variables, digits, punctuation, primes; Greek letters (lower, upper, variants);
  ordinary symbols, binary operators, relations and negated relations (`\not` too),
  arrows, dots (`\ldots \cdots \vdots \ddots`).
- Superscripts and subscripts, nested and combined; `\limits` / `\nolimits`.
- `\frac \dfrac \tfrac \cfrac \binom`, infix `\over` / `\choose`, `\sqrt`, `\sqrt[n]`.
- Big operators (`\sum \prod \int \oint \iint \iiint \bigcup \bigcap \coprod …`), named
  operators (`\sin \log \lim \max …`), `\operatorname`, `\operatorname*`, `\bmod`, `\pmod`.
- Delimiters: `\left … \middle … \right` and the `\big` family for
  `( ) [ ] \{ \} | \| \langle \rangle \lfloor \rfloor \lceil \rceil` and `.`.
- Accents and decorations: `\hat \check \tilde \acute \grave \dot \ddot \breve \bar \vec
  \overline \underline \widehat \widetilde \overrightarrow \overleftarrow`,
  `\overset \underset \stackrel \substack`, `\underbrace \overbrace`, `\boxed`,
  `\cancel`, `\xrightarrow`, `\phantom \hphantom \vphantom`.
- Fonts and text: `\mathrm \mathbf \mathit \mathbb \mathcal \boldsymbol`,
  `\text \textbf \textit \textrm`; spacing `\, \: \; \! \quad \qquad \hspace`.
- Environments: `matrix pmatrix bmatrix Bmatrix vmatrix Vmatrix` (and starred forms),
  `smallmatrix cases dcases rcases array aligned align alignat gathered gather split
  equation multline eqnarray subarray`; `&`, `\\`, `\hline`; `\tag{…}`.
- Unicode symbols typed directly in a formula (Greek, operators, arrows, super- and
  subscript digits) map to the same glyphs as their commands.

Deliberate deviations and degradations:

- An unknown control word is set as an upright operator name without its backslash
  (`\sgn`, `\tr` come out right); an unknown environment is set as a centred matrix.
- `%` starts a comment only in a multi-line formula, so `$50%$` prints `50%`.
- Only five fonts exist: `\mathsf`, `\mathtt` and `\mathfrak` are set in the Roman face;
  `\mathbb` is outlined Bold and `\mathcal` outlined BoldItalic.
- `\mathit{diff}` is spaced like the product *d·i·f·f*.
- Symbols that neither Times nor Symbol contains are composed from available glyphs and
  strokes (for example `\mp \ll \gg \mapsto \hbar \circ \oint`); a few rare ones fall back
  to a similar glyph.
- `\text{…}` words with non-ASCII characters are painted with the document's embedded
  font (Unicode documents), or in Helvetica (Latin documents, whose characters all have a
  WinAnsiEncoding code); an ASCII document has no such text.
- Over-wide display formulas are not broken into lines automatically.

## Fonts and PDF output

- Math is laid out on the metrics of the PDF standard fonts **Times-Roman, Times-Italic,
  Times-Bold, Times-BoldItalic and Symbol** (their codes and AFM advances), and painted in
  five embedded fonts that carry those advances: RayoMDMath-Roman, -Italic, -Bold,
  -BoldItalic and -Symbol, under the resource names `/M1`…`/M5`. Their glyphs are the
  outlines of TeX Gyre Termes (the Times faces, glyph by glyph name) and TeX Gyre Termes
  Math (Symbol, by Unicode value, else Termes; scaled and centred onto the ink box of the
  Adobe glyph), bundled as charstrings in `src/core/math_glyphs.inc`; their licence is the
  GUST Font License (`third_party/tex-gyre/`). Every code a formula can paint has a glyph
  (549: 113 Roman and Bold, 97 Italic and BoldItalic, 129 Symbol).
- `MathFormula::Emit` marks each code it paints in a `MathGlyphUse`. A renderer that
  painted a glyph of a face adds four objects for it: the font program (FontFile3
  `/Subtype /Type1C`, a CFF font of those codes with a built-in encoding, FlateDecode under
  `--compress`), its `/FontDescriptor` (`/Flags 4`), a ToUnicode CMap, and a Type1 font
  dictionary with `/FirstChar /LastChar /Widths` and no `/Encoding`. The fonts are named
  `/ABCDEF+RayoMDMath-…`, the tag made from the codes, and listed in every page's `/Font`
  resources. A document without a painted glyph adds nothing.
- PDF/A (`--pdfa`) typesets formulas like any export. PDF/UA (`--pdfua`) shows every
  formula's complete TeX source, as over a limit (`MathPool::Disable`): formulas have no
  structure tags yet.
- Symbol glyphs are shown one per text operator, so every glyph is placed by the layout,
  whatever its advance.
- `MathFormula::Emit` is graphics-state neutral (one `q … Q`), writes 7-bit ASCII, and
  paints inside the box it reports, except for the documented 0.19 em left overhang of
  the first glyph.
- The Helvetica and Courier text fonts declare `/Encoding /WinAnsiEncoding`, under which
  `'` and `` ` `` are the straight quote and the grave accent. With `--embed-source` the
  file is declared PDF 2.0, which no longer exempts the standard fonts from `/FirstChar`,
  `/LastChar`, `/Widths` and `/FontDescriptor`; no viewer problem is known.

## Layout rules in the renderers

- Math is laid out at **1.08 × the surrounding text size** (Times looks small next to
  Helvetica and Segoe UI).
- An inline formula is one unbreakable box. A line grows only by the amount its tallest
  or deepest formula leaves the normal line box by more than 0.10 × the text size; lines
  without formulas keep the old metrics exactly.
- Source whitespace decides spacing around a formula: `($x$)` and `$n$-th` stay tight.
- A display formula is centred in the available width (body, list item, quote strip).
- Fit: a formula wider or taller than the available space is re-laid out smaller (to
  75 %) and then scaled uniformly, never below **50 % of its nominal size**. If it still
  does not fit, the complete TeX source is shown instead (code style inline, a tinted box
  for a block), wrapped inside the page.
- ASCII documents measure all text, formula-bearing lines included, with the exact AFM
  advances of the font that shows it: Helvetica, Helvetica-Bold for headings and table
  header cells, Courier for code. `kStandardWordAdvances` in `math_layout.cpp` derives the
  per-byte tables of the text renderer from the same generated metrics.
- Headings and table header cells pass a bold flag: bold Times faces and heavy Symbol.

## Limits

One formula: 16,384 source bytes, 8,192 parse nodes, nesting depth 24, 64 rows × 24
columns, 8,192 draw items. A formula over any limit is not typeset: the renderers show
its complete source. Layout and emission of the worst accepted input take a few
milliseconds; `tests/math_layout_tests.inc` times a hostile set.

Known performance gap (not introduced by math, but math adds a trigger): the emphasis
scan in `inline_markdown.cpp` is quadratic for thousands of *unmatched* emphasis openers
in one paragraph, for example 20,000 repetitions of `*a $b*c$ `.

## Files

| File | Role |
|---|---|
| `src/core/math_parser.{h,cpp}` | Tokenizer and parser for the subset; node arena; error recovery; limits. |
| `src/core/math_layout.{h,cpp}` | TeX-like box layout, draw list, PDF emission, the embedded faces (`BuildMathFaceFont`), exact standard-font widths. |
| `src/core/math_symbols.inc`, `src/core/math_font_metrics.inc`, `src/core/math_glyphs.inc` | Generated tables (commands, Unicode map, composites, per-glyph metrics, glyph outlines). Do not edit. |
| `scripts/generate_math_tables.py` | Regenerates the tables from the Adobe Core 14 AFM files and TeX Gyre Termes. |
| `src/core/cff.{h,cpp}` | Writes the CFF font program of an embedded face (`WriteSimpleFont`). |
| `src/core/inline_markdown.*`, `src/core/markdown_parser.*` | Which bytes are formulas (`InlineSpan::math`, `BlockType::MathBlock`, `Block::hasMath`). |
| `src/core/tiny_pdf.cpp` | Renderer integration: the "Native math integration" section and the `RAYOMD_MATH_COLD` functions of both renderers. |
| `src/core/omml.{h,cpp}` | DOCX: formulas as Office Math from the node tree (no layout); characters through `MathGlyphUnicode` and `MathCompositeUnicode` (`math_layout.cpp`, the composites' `uni=` in the generator). |
| `tests/math_*_tests.inc`, `tests/no_math_golden.inc` | Parser, layout, Markdown and golden tests, included by `tests/core_tests.cpp`. |

Both math translation units are compiled with `-Os`; they run only for documents with
formulas. Engine rules apply: no exceptions, RTTI, iostream, regex or locale.

## Regenerating the tables

The metrics come from the Adobe Core 14 AFM files (Times-Roman, Times-Italic, Times-Bold,
Times-BoldItalic, Symbol, Helvetica, Helvetica-Bold, Courier, plus their `readme.txt`).
The glyph outlines come from TeX Gyre Termes 2.004 (`texgyretermes-regular.otf`,
`-italic`, `-bold`, `-bolditalic`, CTAN `fonts/tex-gyre/opentype/`) and TeX Gyre Termes
Math 1.543 (`texgyretermes-math.otf`, CTAN `fonts/tex-gyre-math/opentype/`), read with
fontTools (`pip install fonttools`). None of these files is stored in the repository. The
generator pins them by size and SHA-256 and prints the digests into the generated files.
Matplotlib ships an identical copy of the AFM files under `mpl-data/fonts/pdfcorefonts`.

```sh
python scripts/generate_math_tables.py --afm-dir <AFM directory> --glyph-dir <TeX Gyre directory>
python scripts/generate_math_tables.py --afm-dir <dir> --glyph-dir <dir> --check   # exit 1 if a file would change
```

Adobe's notice travels at the top of the generated files and in `NOTICE`; the TeX Gyre
copyright lines at the top of `math_glyphs.inc`, its licence in `third_party/tex-gyre/`
and `NOTICE`.

## Verifying a change

```sh
build/<dir>/rayomd-core-tests          # exit codes 55-61 are the math checks
python tests/verify_cli.py --binary build/<dir>/rayomd
build/<dir>/rayomd --export tester.md out.pdf native modern normal   # section 3 is the math showcase
```

Look at the rendered pages after any layout change: rasterise the PDF (Poppler's
`pdftoppm` or Ghostscript) and compare formulas against a LaTeX rendering.
