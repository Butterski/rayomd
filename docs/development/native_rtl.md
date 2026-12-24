# Text From The Right

How PDF and PNG pages set Persian, Arabic, Hebrew, Urdu and the other scripts that run from the right, alone and in one line
with text from the left. EPUB and HTML leave the letters and their order to the reader's program and say which way each block
runs; DOCX, ODT and PPTX leave it to Word and PowerPoint. All take the way of a block from `src/core/text_way.h`.

## Which way a block runs

- The document: `dir: rtl` or `dir: ltr` in the front matter, else `lang` where that is a language from the right (`ar`, `fa`,
  `he`, `ur`, ...), else its first letter.
- A block: an HTML `dir` attribute on it, else its first letter. In text from the right a block that begins with a Latin word runs
  from the left only if more of its words are Latin than are not, one with a capital counted half and one with a Persian ending
  not at all: a Persian paragraph may begin with an English name, and an English one hold Persian words. Around Markdown, `<div dir="rtl">` counts as text from the
  right. Code, formulas, tags and character references do not count, and the first 256 bytes tell.
- A list goes by its first item, in text from the right by any of its items. All its markers stand on one side; an item of
  the other direction only orders its own words that way.
- Each table cell goes its own way; the table goes by its header row, a quote or an alert by what is in it, else by its title.
- Code always runs from the left, tokens in their order, the words of a comment or a string as in any text.

## The page

A block from the right stands on the right: aligned there, its bullets, numbers and checkboxes at the right, what is nested further
in to the left, a quote's bar at the right, a table's first column at the right, the first of a row of images there. A column
aligned by the table (`:-:`, `--:`) keeps that side of the page. Formulas, diagrams and single images stand in the middle as
ever. The table of contents, footnote rule and page follow the document, a footnote its own text. A theme's header and footer
fields stay where the theme has them; their text is ordered.

The renderer lays such a block out as if it stood on the left, in the column as the page's mirror image has it
(`Renderer::Turn`), and the paint calls mirror where they paint. Lines are 1.35 em apart, or as far as the letters need where
they are higher, as with vowel signs or in Nastaliq (`RightLines`; a row of a table by the tallest of its cells).

## A line

1. The inline parser gives a paragraph's runs; references to joiners and direction marks (`&zwnj;`, `&lrm;`), which it drops
   elsewhere, stay near letters from the right. `RightText` (`src/core/right_text.h`) finds the level of each character with the
   Unicode Bidirectional Algorithm (`bidi.h`, all of UAX #9). Inline code, and links in letters from the left alone, are
   isolates that run from there; `C++`, `C#` and `.NET` keep their signs at their side; a formula counts as an object, a
   note's number as a digit.
2. Each word is shaped (`shaping.h`): the letters' joining forms, ligatures, marks and kerning by the font's GSUB, GPOS and GDEF
   tables, or by Unicode's presentation forms where a font has none, in the forms of the front matter's `lang` (Urdu's digits).
   Letters join across bold, links and other styles.
3. The paragraph becomes codes, one for each character, in the order they are read; the renderer breaks them into lines as those
   of any text.
4. Each line is put in the order it is seen in and painted from the left. The signs that keep code and links apart show nothing,
   but stand in the line until then (`RightText::Sign`): a word that touches code stays on its side of it.

## What the PDF has

- One two-byte code for each character, in the order seen from the left, on one baseline. Its ToUnicode entry is that one
  character: a letter and never a presentation form, for a mirrored bracket the bracket that was written.
- A cluster (a letter with its marks and dots, a ligature) is one glyph, drawn by the leftmost of its letters' codes; the others
  are empty glyphs that share its width, and marks have none. In a TrueType subset it is a composite glyph, in a CFF
  one a charstring of the joined outlines.
- Letters that the document's font lacks have another, `/F6`, which shows all letters from the right that it has, so that words
  are in one font, and those that it lacks as well a second, `/F7` (`FindScriptFont`: `RAYOMD_FALLBACK_FONT`, those where
  systems have them, then any in the font folders of the system and the user). A font without Latin letters, as most Arabic
  ones are, cannot be the document's: named by `RAYOMD_FONT` it is `/F6`, whatever the document's font has. Blanks between its
  words are in it too, as wide as the document's. A theme's font shows all of its text.
- No ActualText, no `/ReversedChars` outside `--pdfua`, no `/Direction`: readers that turn text around do so by its letters, and
  each of these made some of them turn it twice. The choice was measured with poppler, PDFium, pdf.js, MuPDF and PDFBox
  (wiki, *Right-to-Left-Text-Research-2026-12-23*).
- With `--pdfua` codes from the right are in `/ReversedChars`, and `WritingMode` tells the way of the document.

A document without such text never runs any of this: the first letter from the right that is painted stops the layout, which
starts again with a `RightLayout`.

## Slides

`SlideFlow` (`src/core/slide_right.cpp`) sets the slides of a PDF or of PNG pages by the same rules; a PPTX's layout never
does. The first letter from the right that a slide paints has the deck laid out again, its fonts then copies that have the
codes (`DeckFonts::SetRight`); a theme's font too gets one for the letters it lacks.

- A slide's texts are read once and broken at several scales, so the level of each code stays beside the words
  (`SlideFlow::levels_`), and a line is put in order when it is drawn (`OrderLine`).
- A block from the right is laid out as if on the left and then goes to the other side of its box (`SlideFlow::Turned`), as
  does what in it stands on the left. Text without an alignment begins on its own side; what is centred stays so, `text-left`
  and `text-right` are sides of the slide.
- The parts of a slide, its header, footer and number, pictures and the columns `::left::` and `::right::` stay where the
  theme and the author have them. A long list in several columns has its first at the right.
- Letters from the right have none of the space a theme puts between letters, which would tear joined ones apart.

## Limits

- Words are shaped alone, so kerning over a blank is lost (Amiri, Noto Nastaliq).
- No justified lines and so no kashida, no hyphenation, no fake italics that lean to the left.
- Digits stay as written.
- Vertical text and the letters beyond U+FFFF are not set.
- PDFium swaps Latin words in lines from the right when it copies them, and pdf.js loses the zero-width non-joiner; both do so
  whatever the PDF has.
