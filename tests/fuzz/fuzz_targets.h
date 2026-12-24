// SPDX-License-Identifier: Apache-2.0

#pragma once

// The engine's entry points for untrusted input, each as a fuzz target: a function of the input
// bytes that returns 0 and aborts (or trips a sanitizer) when the engine misbehaves. One libFuzzer
// executable per target (fuzz_main.cpp, RAYOMD_FUZZ=ON with clang) and the plain replay driver
// of ctest (replay_main.cpp) call them the same way, through RunTarget.

#include <cstddef>
#include <cstdint>
#include <string>

namespace RayoMdFuzz {

using Target = int (*)(const uint8_t* data, size_t size);

// Markdown through TinyPdf::BuildPdf. The first two bytes choose the options (OptionsFrom in
// fuzz_public.cpp), the rest is the document, whose local images resolve in the scratch folder. A tagged
// PDF is as tests/tagged_checks.h holds it (cross-references, elements, formulas, destinations).
int BuildPdf(const uint8_t* data, size_t size);
// The same input through TinyPdf::Internal::BuildEpubEntries and TinyPdf::BuildEpub: every XML
// entry well formed, mimetype first, the ZIP ending in its end record.
int BuildEpub(const uint8_t* data, size_t size);
// The same input through TinyPdf::Internal::BuildDocxEntries and TinyPdf::BuildDocx: the package
// as tests/docx_checks.h holds it (parts, relationships, bookmarks, ids, Office Math), the ZIP
// ending in its end record.
int BuildDocx(const uint8_t* data, size_t size);
// The same input as a deck of slides through TinyPdf::BuildPdf and TinyPdf::Internal::BuildPptxEntries,
// whose package tests/pptx_checks.h holds: bits 4 and 5 of the first byte choose the syntax (the deck's
// own, Marp's, Slidev's), `src` slides are read from the scratch folder.
int BuildDeck(const uint8_t* data, size_t size);
// The same input through TinyPdf::BuildHtml: the page as tests/html_checks.h holds it (every element
// closed, ids once, every "#..." link at one, nothing taken from outside).
int BuildHtml(const uint8_t* data, size_t size);
// The same input through TinyPdf::BuildPng at 36 pixels an inch, bit 6 of the second byte reading it as
// slides: every page given once, a PNG that decodes.
int BuildPng(const uint8_t* data, size_t size);
// The same input through TinyPdf::Internal::BuildOdtEntries and TinyPdf::BuildOdt: the package as
// tests/odt_checks.h holds it (manifest, styles, bookmarks, lists, formulas), the ZIP ending in its
// end record.
int BuildOdt(const uint8_t* data, size_t size);
// Several Markdown files as a book through TinyPdf::BuildBookPdf, TinyPdf::Internal::BuildBookEpubEntries,
// BuildBookDocxEntries and BuildBookOdtEntries, TinyPdf::BuildBookHtml and BuildBookSite: the files are
// separated by NUL bytes (at most eight), named f0.md to f7.md, every third in sub/; a file whose text begins
// with "\x01" is a part, its title the rest. The options are BuildPdf's. A PDF that ends in %%EOF, well-formed
// EPUB entries, a DOCX, an ODT and HTML pages as BuildDocx, BuildOdt and BuildHtml check them.
int BuildBook(const uint8_t* data, size_t size);
// Markdown files, one or several as BuildBook takes them, behind one that names a figure, a table, a formula, a
// listing and a section (TinyPdf::Internal::CrossReference): built as HTML, a PDF and a DOCX and checked as BuildHtml,
// BuildPdf and BuildDocx check them, every link at its target. And the same text beside a name that nothing in it
// asks for, whose blocks must stay as the parse gave them. The first byte: bit 0 a book, 1 chapters, 2 numbered headings,
// 3 a PDF, 4 a DOCX, 5 PDF/UA, 6 with it PDF/UA-2.
int Crossref(const uint8_t* data, size_t size);
// A PDF through RayoMd::PdfSource::Inspect, with and without recovering the source.
int PdfSource(const uint8_t* data, size_t size);
// A PDF of any kind through TinyPdf::Internal::PdfFile, by a rule the first byte chooses: its first pages and its last looked at and
// copied into a PDF of their own, every object of which is given once and named by a number there is, leads to no action, script,
// link, file or part of the document, and which opens again.
int PdfPage(const uint8_t* data, size_t size);
// A theme file through TinyPdf::Internal::ParseTheme, then a build with the theme it gives, as a
// PDF, as a DOCX and as an ODT.
int Theme(const uint8_t* data, size_t size);
// A TrueType or OpenType font: loaded as the engine loads a theme's font and subset by two builds.
int Font(const uint8_t* data, size_t size);
// A bare 'CFF ' table after a 2-byte big-endian glyph count: Cff::ParseCff, Desubroutinize and
// WriteCidKeyedSubset.
int Cff(const uint8_t* data, size_t size);
// Image bytes through the engine's PNG and JPEG decoding (DecodeImageBytes), and through DOCX's PNG
// decoder and writer (DecodePngPixels, EncodePngPixels), whose round trip must give the pixels back.
int Image(const uint8_t* data, size_t size);
// A JPEG file through RayoMd::Raster::DecodeJpeg, whole and reduced.
int Jpeg(const uint8_t* data, size_t size);
// A photo as documents take it: its EXIF, the turn without loss, and reduced and turned as its last two bytes say
// (they come after the picture, where a JPEG may have anything), by raster/jpeg.h, in a DOCX, which holds a turned file, and in
// a PDF; perhaps with a colour model's marker behind the picture. What they make is a JPEG of the size it should have, upright.
int Photo(const uint8_t* data, size_t size);
// A word in a font of any tables through TinyPdf::Internal::Shaper: a byte of flags, one for how many characters and how often
// they are repeated, the characters (a byte each, an index into a list of telling ones), the sizes of GSUB and GPOS (16 bits
// each), GSUB, GPOS, and GDEF to the end. Every glyph one the font has, clusters in reading order from the start on, the same
// again from a shaper that has shaped another word. Bit 5 of the flags has the tables change while they are read.
int Shaping(const uint8_t* data, size_t size);
// A font of emoji through TinyPdf::Internal::ColorFont and EmojiSet: the emoji of a text marked, measured and shown as a PDF's
// Type 3 fonts and as pixels. Every mark has a width, every glyph an end.
int ColorFont(const uint8_t* data, size_t size);
// SVG markup through ConvertSvg with both of the engine's hosts (standard and TrueType fonts) and
// DOCX's (FormRasterizer), which then draws the form as a PNG that must decode.
int Svg(const uint8_t* data, size_t size);
// A Mermaid diagram through Mermaid::ToSvg with a host of fixed-width text, then the SVG it gives
// through ConvertSvg, which must draw it.
int Mermaid(const uint8_t* data, size_t size);
// A formula's TeX through ParseMath, inline and displayed: its words (AppendSpokenMath), the same again, and its MathML
// (AppendPlainMathMl), which must be well formed.
int Math(const uint8_t* data, size_t size);
// Request lines of `rayomd --serve --json` through its line reader (read sizes from the first
// byte) and RayoMd::Serve::ParseRequest; an accepted request rewritten as JSON must read the same.
int ServeRequest(const uint8_t* data, size_t size);

struct NamedTarget {
    const char* name;
    Target target;
};
extern const NamedTarget kTargets[];
extern const size_t kTargetCount;

// The scratch folder of the process: the document folder of BuildPdf (doc.md), holding copies of
// tests/fuzz/seeds/image and tests/fuzz/seeds/svg, and the fonts of tests/fuzz/seeds/font.
// Its graphs.font has the emoji of every target (RAYOMD_EMOJI_FONT). Made on first use, removed at exit. With RAYOMD_FUZZ_FIFO set, it also holds a FIFO, fifo.png.
const std::string& ScratchDir();

// Runs `target` on a thread of 2 MiB of stack, what a MinGW thread gets (the GUI builds on one):
// recursion that a Linux main thread's 8 MiB would hide fails here too.
int RunTarget(Target target, const uint8_t* data, size_t size);

} // namespace RayoMdFuzz
