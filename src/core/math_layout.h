// SPDX-License-Identifier: Apache-2.0

#pragma once

// Native TeX-subset math: box layout and PDF content-stream emission for one formula.
// Renderer-neutral; knows nothing about pages. Contract: docs/development/native_math.md.

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

struct MathParseResult;   // math_parser.h
namespace Cff {
class OutlineSink;        // cff.h
}

// ---- fonts -----------------------------------------------------------------------------
// Five fonts, embedded: the outlines of TeX Gyre Termes and TeX Gyre Termes Math at the
// advances of the Adobe Times and Symbol AFM files, so formulas lay out as on the standard
// fonts. A formula's glyphs are codes of /M1 .. /M5 (in the Times-Roman, -Italic, -Bold,
// -BoldItalic and Symbol encodings); Emit marks each code it paints in a MathGlyphUse, and the
// renderer embeds each face it marked with those codes only (BuildMathFaceFont) and lists it
// under kMathFonts[face].resourceName in the /Font dictionary of every page. A document
// without a painted glyph adds nothing.
struct MathFontResource {
    const char* resourceName;   // /Font key without the slash: "M1" .. "M5"
    const char* fontName;       // the embedded font's name, before its subset tag
};
inline constexpr int kMathFontCount = 5;
inline constexpr MathFontResource kMathFonts[kMathFontCount] = {
    {"M1", "RayoMDMath-Roman"}, {"M2", "RayoMDMath-Italic"}, {"M3", "RayoMDMath-Bold"},
    {"M4", "RayoMDMath-BoldItalic"}, {"M5", "RayoMDMath-Symbol"}};

// The codes the formulas of a document painted: a bit per code of each face.
struct MathGlyphUse {
    uint64_t bits[kMathFontCount][4] = {};

    bool Has(int face, unsigned code) const { return (bits[face][(code >> 6) & 3] >> (code & 63)) & 1; }
};

// The parts of the embedded font of face `face` (0 .. 4) that holds the codes `use` marks.
struct MathFaceFont {
    std::string program;      // FontFile3 /Type1C: a CFF font with a built-in encoding of the codes
    std::string toUnicode;    // a ToUnicode CMap of one-byte codes
    std::string widths;       // " /FirstChar f /LastChar l /Widths [...]", 0 for codes not marked
    std::string descriptor;   // " /Flags 4 /FontBBox [...] ... /StemV 85": FontDescriptor entries
    std::string codes;        // the codes, a byte each, ascending: what the subset tag is made of
};
// False when `use` marks no code of the face that has a glyph.
bool BuildMathFaceFont(int face, const MathGlyphUse& use, MathFaceFont& out);

// The outline of the formula glyph of face `face` (0 .. 4) and `code` as SVG path data in font
// units, y up, as EmitSvg draws it. False when the face has no such glyph; `complete` tells
// whether its whole charstring was read.
bool MathGlyphSvgPath(int face, unsigned code, std::string& d, bool* complete = nullptr);

// The same outline into `sink` (cff.h), for PNG pages; false for a code without a glyph.
bool MathGlyphOutline(int face, unsigned code, Cff::OutlineSink& sink);

// A <path id="g.F-C"> for each glyph `use` marks that has an outline: what EmitSvgUses' formulas name.
void AppendMathGlyphDefs(std::string& out, const MathGlyphUse& use);

// The character formula glyph `code` of face `face` (0 .. 4) stands for, as its ToUnicode CMap
// maps it, and that of composite `id` (a Composite node's a); 0 for none. What Office Math writes
// (omml.cpp).
uint32_t MathGlyphUnicode(int face, unsigned code);
uint32_t MathCompositeUnicode(unsigned id);

// The advance of formula glyph `code` of face `face` (0 .. 4), the Adobe AFM files' and the embedded
// fonts', in 1/1000 em; 0 where the face encodes none.
uint16_t MathGlyphAdvance(int face, unsigned code);

// ---- exact widths of the standard renderer's text fonts -----------------------------------
// /F1 Helvetica, /F2 Helvetica-Bold, /F3 Courier, all in WinAnsiEncoding: the text is ASCII,
// or Latin text transcoded to WinAnsi codes 0x80..0xFF. Bytes below 32 and codes without a
// WinAnsi glyph count as zero width.
enum class StandardTextFont { Regular, Bold, Mono };
double StandardTextWidth(std::string_view text, double size, StandardTextFont font);

// The same advances by byte, for wrapping text a word at a time: index the array with
// static_cast<size_t>(font). byte[] is 0 for the four ASCII white-space bytes, so a single
// lookup both measures a byte and ends a word, and 1 for any other byte the font has no
// glyph for, which keeps that byte inside its word.
struct StandardWordAdvances {
    uint16_t space;         // advance of ' ', AFM units (1/1000 em)
    uint16_t byte[256];     // advance of each byte, AFM units
};
extern const std::array<StandardWordAdvances, 3> kStandardWordAdvances;

// The advances of codes 32 to 255 in WinAnsiEncoding of the standard text font in `style`, 1 bold and 2
// italic: Times' faces, or Helvetica's, whose italics are as wide as its upright ones.
const uint16_t* StandardTextWidths(bool serif, unsigned style);

// ---- fallback for characters the standard fonts cannot show --------------------------------
// The Unicode renderer provides one, and the standard renderer for Latin text. The struct and
// its context must outlive every MathFormula laid out with it. `measure` is called during
// Layout, `emit` only during Emit.
struct MathFallbackFont {
    void* context;
    double (*measure)(void* context, std::string_view utf8, double size);
    void (*emit)(void* context, std::string& content, std::string_view utf8,
                 double x, double baseline, double size, std::string_view rgb);
    double ascent;    // ink height above the baseline (not the line ascent), in em of `size`
    double descent;   // ink depth below the baseline, in em of `size`, positive
};

// One positioned drawing primitive (glyph, rule, vector shape or fallback text run).
struct MathItem {                 // 24 bytes, trivially copyable
    float x, y;                   // relative to the formula origin (left end of the baseline), y up, points
    float a;                      // glyph, fallback text: font size | rule: width | shape: per shape
    union { float b; uint32_t textOffset; };   // rule: height | shape: per shape | fallback: offset into text_
    union { float c; uint32_t textLength; };   // shape: per shape | fallback: byte length
    uint8_t kind;
    uint8_t font;                 // glyph: 1..5
    uint8_t code;                 // glyph: character code | shape: shape id
    uint8_t flags;                // glyph: slant, outline, heavy, join, transform id | shape: mirror, transpose
};
static_assert(sizeof(MathItem) == 24, "MathItem is a 24-byte record");

// How a formula's glyph is drawn from its outline (MathGlyphSvgPath: 1000 units to the em, y up):
// through the matrix [a b c d], then filled, stroked `stroke` units wide, or both.
struct MathGlyphLook {
    double a = 1.0, b = 0.0, c = 0.0, d = 1.0;
    double stroke = 0.0;
    bool filled = true;
    uint8_t id = 0;   // the same for the same look, below kMathGlyphLooks
};
inline constexpr unsigned kMathGlyphLooks = 32;

// Takes a formula piece by piece, for a viewer that draws glyphs itself (rayomd-gui): places and
// sizes in points from the formula's origin, y up.
class MathPainter {
public:
    // Glyph `code` of face `face` (0 .. 4) at `size` points to the em, its origin at (x, y).
    virtual void Glyph(int face, unsigned code, const MathGlyphLook& look, double x, double y, double size) = 0;
    virtual void Rule(double x, double y, double width, double height) = 0;
    // A shape at (x, y): SVG path data (M, L, C, Z) in points from there, filled with stroke 0, else
    // stroked that wide, with round caps for `round`. The same shape has the same data everywhere.
    virtual void Shape(std::string_view path, double x, double y, double stroke, bool round) = 0;
    // Text the MathFallbackFont given to Layout measured, on its baseline at (x, y).
    virtual void Text(std::string_view utf8, double x, double y, double size) = 0;

protected:
    ~MathPainter() = default;
};

// A laid-out formula. Default-constructible, movable, immutable after layout, safe to Emit many
// times and from several threads. Holds no reference to the TeX source or the node arena.
// Pictures that stand in text as formulas do, a build's emoji (emoji.h): a formula whose TeX is a mark that these know.
class InlinePictures {
public:
    // The number and the width, in em of the text around it, of the picture of `mark`; false for what is no mark.
    virtual bool Measure(std::string_view mark, uint32_t& picture, double& width) = 0;
    // Appends the operators that show it in text of `size` from (x, baseline) on.
    virtual void Show(std::string& content, uint32_t picture, double size, double x, double baseline) = 0;
    // What it is as text (UTF-8).
    virtual std::string_view TextOf(std::string_view mark) const = 0;
    // `markdown` with its emoji as marks; false when it has none. For text a build reads on its way, a deck's slides from
    // another file; always in the same order.
    virtual bool Mark(std::string_view markdown, std::string& out) = 0;

protected:
    ~InlinePictures() = default;
};

// Those of the build on this thread, or null.
#if RAYOMD_EMOJI
InlinePictures* CurrentPictures();
#else
inline InlinePictures* CurrentPictures() { return nullptr; }
#endif
class PicturesScope {
public:
    explicit PicturesScope(InlinePictures& pictures);
    ~PicturesScope();
    PicturesScope(const PicturesScope&) = delete;
    PicturesScope& operator=(const PicturesScope&) = delete;

private:
    InlinePictures* const previous_;
};

class MathFormula {
public:
    MathFormula() = default;

    // Makes an empty formula the picture of `mark` (CurrentPictures) in text of `textSize`, which only Emit shows; false for what
    // is no mark.
    bool TakePicture(std::string_view mark, double textSize);

    // Parses and lays out `tex` (TeX math subset) at `fontSize` points. Never fails: malformed
    // input is recovered and a hard limit shows the formula's own source as upright text.
    //   display   display style (true) or text style (false).
    //   fallback  painter for non-ASCII text; nullptr makes such characters '?'.
    //   maxWidth  available width in points, 0 = unlimited.
    //   bold      bold context (heading, table header): bold Times faces and heavy Symbol glyphs.
    //   maxHeight available height (ascent + descent) in points, 0 = unlimited.
    // A formula that exceeds a limit is re-laid out smaller (to 75 %) and then scaled uniformly
    // (to 50 %) until it fits both. If even that is not enough, Width() stays above maxWidth or
    // Ascent() + Descent() above maxHeight, and the caller shows the source instead. A source
    // fallback is never shrunk.
    static MathFormula Layout(std::string_view tex, double fontSize, bool display,
                              const MathFallbackFont* fallback = nullptr, double maxWidth = 0.0,
                              bool bold = false, double maxHeight = 0.0);

    // The parse of this thread's last Layout, for what is said of the formula besides its picture.
    static const MathParseResult& LastParse();

    // Same, from an already parsed arena. `tex` is used only for the source fallback.
    // `parsed` must obey the arena rules of the contract, as every ParseMath result does.
    static MathFormula LayoutParsed(const MathParseResult& parsed, std::string_view tex,
                                    double fontSize, bool display,
                                    const MathFallbackFont* fallback = nullptr, double maxWidth = 0.0,
                                    bool bold = false, double maxHeight = 0.0);

    double Width() const { return width_; }      // points; includes the trailing italic correction
    double Ascent() const { return ascent_; }    // points above the baseline, >= 0
    double Descent() const { return descent_; }  // points below the baseline, >= 0
    // No extent at all (nothing was laid out): the caller shows the source. A formula with
    // height but no width (a strut such as \vphantom) is not empty; it paints nothing.
    bool Empty() const { return width_ <= 0.0 && ascent_ <= 0.0 && descent_ <= 0.0; }
    // A hard limit was hit: the formula is its own source as upright text (possibly cut).
    bool SourceFallback() const { return sourceFallback_; }

    // Appends content-stream operators that paint the formula with the left end of its baseline
    // at (x, baseline) in colour `rgb` ("r g b", used for fill and stroke). Uses only /M1../M5
    // and, for fallback text, the MathFallbackFont given to Layout. The box
    // [x, x + Width()] x [baseline - Descent(), baseline + Ascent()] covers everything drawn,
    // except that the first glyph may overhang the left edge by at most 0.19 em (italic f, j;
    // an accent wider than its letter); fallback text is boxed by the ascent and descent
    // given, whatever its ink. Leaves the graphics state as found. `rgb` is the fill colour's
    // operands, "0 0 0" when empty. With `use`, marks there the code of every glyph it paints.
    void Emit(std::string& content, double x, double baseline, std::string_view rgb, MathGlyphUse* use = nullptr) const;

    // The formula as an SVG document of paths, in points (its viewBox): the left end of its
    // baseline at (0, 0), y down, a margin of 0.1 em above and below and 0.2 em at both ends for
    // glyphs that overhang the box (SvgPad, SvgOverhang). `rgb` 0xRRGGBB. False for an empty
    // formula, a source fallback and one with fallback text items. Writes no non-ASCII byte.
    bool EmitSvg(std::string& svg, uint32_t rgb) const;
    // The same as an element of an XHTML page, drawn in `currentColor`; it needs nothing outside itself. Fallback
    // text is a <text> in the font around the element, squeezed or spread to the width it was laid out at.
    bool EmitSvgElement(std::string& svg) const;
    // The same picture for an HTML page: an <svg> without a namespace, drawn in `currentColor`, whose
    // glyphs are <use> elements of the outlines the page defines once (AppendMathGlyphDefs); marks in
    // `use` those it takes. False as EmitSvg.
    bool EmitSvgUses(std::string& svg, MathGlyphUse& use) const;
    // Hands the formula's pieces to `painter`; false, with nothing handed over, for an empty formula
    // and a source fallback. Only the engine library has it (RAYOMD_VIEWER).
    bool Paint(MathPainter& painter) const;
    int32_t PictureNumber() const { return picture_; }     // InlinePictures', -1 for a formula
    double SvgPad() const { return 0.1 * size_; }
    double SvgOverhang() const { return 0.2 * size_; }

private:
    bool EmitSvgIn(std::string& svg, std::string_view color, MathGlyphUse* use) const;

    friend struct MathFormulaInspector;          // item access for the layout harness only
    std::vector<MathItem> items_;
    std::string text_;                           // UTF-8 of fallback text items (usually empty)
    const MathFallbackFont* fallback_ = nullptr;
    double width_ = 0.0;
    double ascent_ = 0.0;
    double descent_ = 0.0;
    double scale_ = 1.0;                         // uniform fit scale applied by Emit (0.5 .. 1)
    double size_ = 0.0;                          // the base size laid out at, points
    bool hasStroke_ = false;
    int32_t picture_ = -1;                       // Picture's number
    bool sourceFallback_ = false;
};

} // namespace TinyPdf::Internal
