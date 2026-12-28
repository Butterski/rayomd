# Emoji In Colour

How PDF and PNG pages, and slides in both, show emoji with `--emoji` (`PdfOptions::emoji`, `EmojiStyle::Color`): as glyphs of the
system's emoji font, in its colours, in the size of the text around them. The other formats write the characters and leave the picture
to Word, LibreOffice, the browser or the e-reader.

Without the option (`--emoji=text` says the same) every document has the bytes of a RayoMD that knows nothing of this, and takes its
instructions within 0.1 %: a build asks once whether colour is wanted, looks for no emoji and opens no font. Most emoji then print as `?`, ✅ ⚠️ ❌ as `[OK]` `[!]` `[X]`, and the
warning about characters without a glyph names the option.

`-DRAYOMD_EMOJI=OFF` (CMake) builds RayoMD without it, 76 KB smaller: `--emoji` is then an error (exit 2), `--doctor` prints
`emoji=disabled`, and `EmojiStyle::Color` does nothing in the engine library.

## What is an emoji

- A character that Unicode shows as a picture by itself (`Emoji_Presentation`: ✅, 🚀), one past U+FFFF that is an emoji at all
  (no font for text has it), and any other emoji with U+FE0F behind it (`⚠️`, `❤️`, `©️`). A bare `⚠`, `❤` or `©`, and
  anything with U+FE0E, is text, as the fonts for text have it; a bare `⚠` prints as `[!]`.
- A sequence is one emoji: a skin tone, joined ones (👩‍💻), a flag of two letters or of tags, a keycap (2️⃣). `EmojiEnd` follows
  the grammar of UTS #51. A sequence the font does not have falls apart into those of its parts that it has.
- In code, in formulas and in diagrams an emoji is text, as before.

## The font

`RAYOMD_EMOJI_FONT`, else the first of the places where systems have one (`kEmojiFonts` in `src/core/font_families.cpp`): Noto Color
Emoji on Linux, Segoe UI Emoji on Windows. It is opened once a process, by the first document with an emoji. Without one a document is
as without the option (`BuildResult::lacksEmojiFont`), and a warning names the package to install. A font may have

| Tables | Glyphs | Fonts |
|---|---|---|
| `CBDT`, `CBLC` | a PNG each, of the largest size (index formats 1 and 3, image formats 17 and 18) | Noto Color Emoji of Debian, Ubuntu, Arch |
| `COLR` 0, `CPAL` | layers of one colour each | Twemoji, older Segoe UI Emoji |
| `COLR` 1, `CPAL` | a graph of paints: colours, linear and radial gradients, moves, scales, transforms, layers, and the blends *over*, *in* and *soft light* | Noto Color Emoji of Fedora |

A font whose `fsType` forbids embedding is not used. The first palette is taken, and of a variable font the default instance.

## How it is shown

1. `BuildWithEmoji` (`tiny_pdf.cpp`) writes each emoji of the source as a mark, `$`, the byte 4, a number in control characters and `$`
   (the byte 5 for both `$` until `RewriteDocument` has run: the passes before the parser look for formulas too, and must not pair them)
   (`EmojiSet::Mark`). What is no text keeps its emoji: front matter, code, tags, addresses, names of links and notes, a picture's text.
   Texts of other files are marked as they are read: the notes that an Obsidian document embeds, each in a copy of the set
   (`EmbedSet`), and the slides that a Slidev deck takes in (`src:`).
2. The parser takes a mark for a formula, wherever it is: also in the text of a link and in an HTML table. A table that has
   emoji and no formula keeps the inline Markdown of its cells.
3. The renderers lay a formula out as a box, so an emoji is a box 1.2 em wide or as wide as its font says, which moves no line
   (`MathFormula::Picture`). The box is filled with one character of a Type 3 font, `/E1` and on, 255 emoji each. The text around it stays in
   the document's font: a Latin document in the standard fonts.
4. A PDF has each glyph once (`src/core/emoji_fonts.cpp`): a stream of operators for a painted one, for a strike its picture, whose palette
   and rows are the font's own bytes, and a mask. Its code's ToUnicode entry is the whole emoji, so it is found and copied; under
   `--pdfua` it is text of the paragraph, heading or cell it stands in.
   The points of an outline are written as whole numbers, as a font has them, where an em has 500 units or more: only the control
   points of curves turned cubic move by that, half a unit at most. Those of a shape that is scaled or turned have one decimal: as
   whole numbers they closed gaps a pixel wide, as between the windows of Noto's houses.
5. A PNG page draws the same glyph with `src/core/color_tile.cpp`, once a size and quarter of a pixel. A page with an emoji is encoded
   in pixels, not in a palette's colours, as one with a photo is.
6. Whatever uses a text once more, as a bookmark, a title, an anchor or a theme's `{title}`, takes it through `TypedText`, which puts back
   what was typed; Slidev's `<Toc/>` shows the mark again. Core check 170 compares all of that with the document's emoji as text.

A line of Chinese, Japanese or Korean text is filled up to its end with emoji in it as without, where it is one word that is wider than
the line; around formulas such text breaks only where it touches them, as before.

**No mark is read on a page.** `EmojiSet` counts them: one becomes a box when it is measured. After a layout, a mark that did not, or that is found
in painted text or in a link's address, has the document laid out again with the character that stood there; the other
emoji stay as they are. A PNG page is handed over only after that. This ends after six layouts at the latest, then without colour.

Details that viewers need:

- A soft mask of a PDF replaces the one before it. Each side of a blend is a group of its own.
- Every group has the box of its glyph. poppler's cairo backend loses what is in a much larger one.
- Each font has a glyph named `m`, 0.6 em wide, that nothing uses: poppler takes the size of a Type 3 font's text from it, and without
  it `pdftotext` moves emoji out of their sentences.

## Untrusted fonts and text

- Every read is checked against its table. A glyph is measured before it is shown (`ColorFont::Look`), and charged while it is read:
  1 for a point of an outline, 15 for a paint, 8 for a clip, 16 for a colour of a gradient, 1 for 16 pixels of a strike. A glyph may
  take 600,000, the emoji of a document 16 million; Noto's largest takes 198,000, all of its glyphs 10 million. Besides that a glyph is at
  most 24 paints deep and fills 200 squares of an em, with four blends within each other and a reach of 4 em; a strike has at most
  1,024 pixels a side. What is beyond that is text.
- The marking pass goes over the source once. What it searches for is charged to 32 times the text's size, past which the rest of the
  text keeps its emoji as text. An emoji has at most 128 bytes (Unicode's longest sequence has 35), a build at most 100,000 of them.
- A document that has the byte 4 of the marks, or `&#4;`, in any file of a book, has its emoji as text.
- Core check 170 (`tests/emoji_tests.inc`) parses 30,000 random documents of prices, formulas, comments, tags, links, callouts, pictures and emoji in
  five syntaxes, and with embedded notes and slides of other files, with and without marks, which have to say the same; it makes a font of each kind, and damages each byte of them.
  It holds the vector rows to their C++ references and a strike's indexes to its pixels, and the numbers of outlines to those of the font. The fuzz target is `colorfont`.
  The emoji properties of `unicode_props.inc` are generated (`scripts/generate_unicode_props.py`).

## Limits

- Not drawn: `sbix` (Apple) and OpenType-SVG fonts, sweep gradients, turned and slanted paints, gradients that repeat, and other blends.
  An emoji that needs one is text.
- Segoe UI Emoji has not been tested, neither its layers nor its paint graphs: the test machines have no Windows fonts.
- Emoji in code, formulas, diagrams, SVG pictures, `<sup>` and `<sub>`, a theme's header and footer, and the text shown for a missing
  picture are text.
- `:rocket:` stays as it is typed. An emoji right behind a backslash is text.
- A character reference is the emoji it stands for (`&#128640;`, `&#x2705;`, and joined ones).
- `--black-text` is for the text: emoji keep their colours.
- A PPTX is not concerned: PowerPoint draws its emoji.
- An editor's session (`BuildSession`) lays a document with emoji out whole on every change.
