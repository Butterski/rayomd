// SPDX-License-Identifier: Apache-2.0

#pragma once

// The content of a slide laid out and painted in its theme's look (deck_looks.h): text in runs with the
// theme's faces, sizes, colours and spaces between letters, lists, quotes, code, tables, formulas and
// pictures, as a list of what is drawn where, in points. A slide laid out again, smaller, or a column moved
// down to the slide's middle draws nothing twice; a PPTX, which only asks where the blocks are, draws
// nothing. Text is UTF-8; SlideFonts measures and writes it in the document's fonts. Built at -O2: every
// character of a deck passes it.

#include "deck_looks.h"
#include "math_layout.h"
#include "shared_url.h"
#include "../common/compiler.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

struct Footnotes;

// A face of a slide's text: bold and italic bits, or code.
constexpr uint8_t kFaceBold = 1;
constexpr uint8_t kFaceItalic = 2;
constexpr uint8_t kFaceCode = 4;
constexpr size_t kSlideFaces = 5;

// The fonts of a build as slides use them.
class SlideFonts {
public:
    virtual ~SlideFonts() = default;
    // The width of `text` in ems.
    virtual double Width(std::string_view text, uint8_t face) = 0;
    // Appends the text objects that show `text` from (x, baseline), in the current colour and with the space at each
    // letter, `letters`, that the page's state has.
    virtual void Show(std::string& out, uint8_t face, std::string_view text, double x, double baseline, double size, double letters) = 0;
    // What ends text cut short.
    virtual std::string_view Ellipsis() const = 0;

    // The advances of the characters below 128 in `face`, in 1/1000 em; null when text has not asked for them yet.
    const uint16_t* KnownAdvances(uint8_t face) const { return advances_[face]; }
    // The same, loaded then.
    RAYOMD_HOT_INLINE const uint16_t* Advances(uint8_t face) {
        if (advances_[face] == nullptr) advances_[face] = LoadAdvances(face);
        return advances_[face];
    }
    const MathFallbackFont* math = nullptr;    // for what the formula fonts lack

protected:
    // Those of a face text asks for the first time: a deck without italics loads no italic font.
    virtual const uint16_t* LoadAdvances(uint8_t face) = 0;
    // `like` with its text measured and shown by this.
    MathFallbackFont TextOfFormulas(const MathFallbackFont& like);

private:
    const uint16_t* advances_[kSlideFaces] = {};
};

// The standard fonts in WinAnsiEncoding: Helvetica's or Times' faces, /F1, /F2, /F4 and /F5 or /S1, /S2, /S4
// and /S5, and Courier, /F3. A character they do not have shows as its base letter, a lookalike or '?'.
class StandardSlideFonts final : public SlideFonts {
public:
    explicit StandardSlideFonts(bool serif);
    double Width(std::string_view text, uint8_t face) override;
    void Show(std::string& out, uint8_t face, std::string_view text, double x, double baseline, double size, double letters) override;
    std::string_view Ellipsis() const override { return "\xE2\x80\xA6"; }

    uint8_t used = 0;   // bit N: face N has shown text

private:
    const uint16_t* LoadAdvances(uint8_t face) override;

    MathFallbackFont fallback_{};
    const uint16_t* widths_[kSlideFaces];   // of codes from 32 on
    uint16_t ascii_[kSlideFaces][128];
    const bool serif_;
};

// An image among the document's, /Im(index + 1), and its size in CSS pixels.
struct SlideImage {
    int index = -1;
    int width = 0;
    int height = 0;
};

// The pictures of a deck; false for one that cannot be shown.
class SlidePictures {
public:
    virtual bool Image(const ImageSource& source, SlideImage& image) = 0;
    virtual bool Diagram(std::string_view source, SlideImage& image) = 0;

protected:
    ~SlidePictures() = default;
};

// Something drawn. Its place: `x` and `y` its left and top, of text and formulas the start of the baseline; down
// from the slide's top once it is placed.
struct SlideItem {
    enum class Kind : uint8_t {
        Text,      // [begin, end) of SlideFlow::text in `face`, `height` its size, `extra` the space at each letter
        Fill,      // a rectangle
        Frame,     // its outline, `extra` wide, within it
        Dashes,    // a line of dashes `height` wide
        Disc, Ring,
        Tick,      // a done task's, in its box
        Mark,      // a quote's: `begin` 1 for the one that ends it
        Image,     // number `begin`
        Formula,   // SlideFlow::formulas' `begin`
    };
    Kind kind = Kind::Text;
    uint8_t face = 0;
    bool stretch = false;     // as wide as the column's widest line, where that is what the column is (SlideFrame::wrap)
    uint32_t rgb = 0;
    uint32_t begin = 0;
    uint32_t end = 0;
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
    double extra = 0.0;
    double round = 0.0;       // the radius of its corners
};

struct SlideLink {
    double x, top, width, height;
    SharedUrl url;
};
// A heading, an HTML id or a reference to a footnote, and where it is.
struct SlideMark {
    enum class Kind : uint8_t { Heading, Anchor, Reference } kind;
    int number;               // the heading's level, the note's number
    std::string_view text;
    double top;
};

// What stands inside of a block besides text, where it has been laid out, in the order it was: an image of a row, or a
// block in a list item, a quote or a note that is no text. A PPTX, whose text holds none of them, has shapes there.
struct FlowPlace {
    const Block* block = nullptr;
    uint32_t inside = 0;                 // how many of those after it are in it
    bool picture = false;                // it is an image or a diagram, drawn
    double x = 0.0, top = 0.0, width = 0.0, bottom = 0.0;
    double unit = 1.0;                   // the points of a pixel of the theme's: of its text
    double edge = 1.0;                   // and of its edges (code made smaller to fit)
    uint32_t rgb = 0;                    // of its text
    uint32_t table = 0;                  // a table's among SlideFlow::tables
};

// The widths of a table's columns and the heights of its rows, in points at the block's scale of 1.
struct SlideTable {
    std::vector<float> columns;
    std::vector<float> rows;
};

// Where the blocks of a column, an item, a quote stand.
struct FlowBox {
    double left = 0.0;
    double width = 0.0;
    double unit = 1.0;        // the points of a pixel of the theme's
    uint32_t rgb = 0;         // of its text
    uint8_t align = 1;        // of text without one of its own
    uint8_t depth = 0;        // the lists around it
    double line = 0.0;        // the height of its lines in points, 0 for the style's
};

class SlideFlow {
public:
    // `plainMath`: appends a formula as plain text, where columns are to have room for that too (a PPTX's), or null.
    SlideFlow(SlideFonts& fonts, SlidePictures& pictures, const Footnotes& notes, const PdfOptions& options,
        void (*plainMath)(std::string& out, std::string_view tex))
        : fonts_(fonts), pictures_(pictures), notes_(notes), highlight_(options.highlightCode), plainMath_(plainMath) {}

    // Forgets all for a slide of `frame` in `colors`, both kept by the caller while it is laid out.
    void Begin(const Deck& deck, const SlideFrame& frame, const DeckColors& colors);

    // Lays a block out from `y` on, without the spaces around it.
    void Add(const Block& block, const FlowBox& box);
    // Blocks below one another.
    void Add(const std::vector<Block>& blocks, const FlowBox& box);
    // A heading, `size` and `line` in points.
    void Heading(const Block& block, const FlowBox& box, double size, double line, bool bold, uint32_t rgb);
    // A paragraph like the box's others, but larger or bold.
    void Paragraph(const std::string& text, const FlowBox& box, double size, double line, bool bold);
    // Footnote `number`: its number and text, then its blocks.
    void Note(size_t number, const FlowBox& box);
    // The width of a heading in `size` on one line.
    double HeadingWidth(const Block& block, double size, bool bold);

    // What has been laid out so far.
    struct Point {
        size_t items = 0, links = 0, marks = 0;
    };
    Point Here() const { return { items.size(), links.size(), marks.size() }; }
    // How far to the right what was laid out since `from` reaches.
    double Extent(const Point& from) const;
    void Move(const Point& from, const Point& to, double dx, double dy);
    // As if made `scale` times as large around (0, 0), then moved.
    void Place(const Point& from, const Point& to, double scale, double dx, double dy);
    // The items since `from` that stretch, to `width`.
    void Stretch(const Point& from, double width);

    double y = 0.0;                        // down from the column's top
    double cap = 0.0;                      // how high a picture may be
    bool wrapped = false;                  // a line was broken because it was full
    std::vector<SlideItem> items;
    std::vector<SlideLink> links;
    std::vector<SlideMark> marks;
    std::vector<double> pictureRows;         // the heights of the lines of pictures
    std::vector<MathFormula> formulas;
    std::string text;
    std::vector<FlowPlace> places;         // the caller's to clear
    std::vector<SlideTable> tables;

private:
    // How text is set, in points.
    struct Look {
        double size = 0.0;
        double line = 0.0;
        double letters = 0.0;
        uint32_t rgb = 0;
        uint8_t face = 0;
        uint8_t align = 1;
        bool heading = false;
        bool cell = false;
    };
    struct Word;
    struct Placed {
        size_t word;
        double x;
    };

    double Measure(std::string_view text, uint8_t face) const;
    double MeasureFirst(std::string_view text, uint8_t face) const;
    double Letters(std::string_view text, double letters) const;
    Look TextLook(const FlowBox& box) const;
    float CodePad(const Look& look) const { return look.heading ? std::min(style_->codePadX, 0.2f) : style_->codePadX; }
    void Text(std::string_view text, const Look& look, double left, double width);
    // ---- words
    void Parse(std::string_view text, const Look& look, double width);
    void ParseLine(std::string_view text, const Look& look, double width);
    void AddWords(std::string_view text, const Word& like);
    void AddWord(std::string_view text, Word word);
    void AddFormula(std::string_view tex, bool display, const Look& look, double width);
    void AddReference(int note, std::string_view label, const Look& look);
    int Url(std::string_view url);
    // ---- lines
    void Lines(size_t first, size_t last, const Look& look, double left, double width);
    void PlaceWord(size_t word, const Look& look, double left, double width);
    void Flush(const Look& look, double left, double width);
    void WidthsOf(size_t first, size_t last, double& least, double& most) const;
    // ---- blocks
    void Item(const Block& block, const FlowBox& box);
    void Quote(const Block& block, const FlowBox& box);
    void Code(const Block& block, const FlowBox& box);
    double Source(std::string_view code, uint8_t language, const FlowBox& box, uint32_t tile);
    void Table(const Block& block, const FlowBox& box);
    void Formula(const Block& block, const FlowBox& box);
    void Images(const Block& block, const FlowBox& box);
    void ImageText(const Block& block, const FlowBox& box);
    bool Diagram(const Block& block, const FlowBox& box);
    // Notes where `block`, begun at `top`, was laid out; `index` its place, taken before what is in it.
    void MarkPlace(const Block& block, const FlowBox& box, size_t index, double top);
    SlideItem& Tile(double x, double top, double width, double height, uint32_t rgb, double round = 0.0);

    SlideFonts& fonts_;
    SlidePictures& pictures_;
    const Footnotes& notes_;
    const bool highlight_;
    void (*const plainMath_)(std::string& out, std::string_view tex);
    const Deck* deck_ = nullptr;
    const DeckStyle* style_ = nullptr;
    const SlideFrame* frame_ = nullptr;
    const DeckColors* colors_ = nullptr;

    std::vector<Word> words_;
    std::vector<Placed> line_;
    double lineEnd_ = 0.0;
    double firstBaseline_ = 0.0;           // of the last text
    std::vector<SharedUrl> urls_;
    double blank_ = -1.0;                  // the space before the next word, below 0 for none
    bool broken_ = true;                   // the next word begins a line
    uint32_t tile_ = 0;
    float codePad_ = 0.0f;                 // beside the code of the text being parsed, a share of its size
    std::vector<uint8_t> classes_, lineClasses_;
};

struct SlideFlow::Word {
    enum : uint8_t { kTouches = 1, kWhole = 2, kBreak = 4, kDisplay = 8, kUnderline = 16, kStrike = 32, kMarked = 64 };
    uint32_t begin = 0;       // in SlideFlow::text
    uint32_t end = 0;
    double width = 0.0;
    double space = 0.0;       // the blank before it
    double lead = 0.0;        // the room of a tile's edge before and after it
    double trail = 0.0;
    double size = 0.0;
    double rise = 0.0;
    double letters = 0.0;
    uint32_t rgb = 0;
    uint32_t tile = 0;        // the code it is a word of, 0 for none
    int url = -1;
    int formula = -1;
    int note = 0;
    uint8_t face = 0;
    uint8_t flags = 0;
};

// Writes what a flow holds, or a line of a slide's own, as a page's operators; one a page, which it leaves
// the graphics state of as it was.
class SlidePainter {
public:
    SlidePainter(std::string& out, SlideFonts& fonts, double height, MathGlyphUse* glyphs)
        : out_(out), fonts_(fonts), height_(height), glyphs_(glyphs) {
        out_ += "q\n";
    }
    ~SlidePainter() { out_ += "Q\n"; }
    SlidePainter(const SlidePainter&) = delete;
    SlidePainter& operator=(const SlidePainter&) = delete;

    void Paint(const SlideFlow& flow, DeckTheme theme);
    void Fill(double x, double top, double width, double height, uint32_t rgb);
    void Triangle(double side, double width, uint32_t rgb);
    void Image(int index, double x, double top, double width, double height, const SlideRect* clip = nullptr);
    // A line of the slide's edge, cut short with an ellipsis where it has no room.
    void Line(const SlideText& line);

    bool formulas = false;    // one was painted

private:
    void Number(double value);
    void Color(uint32_t rgb);
    void StrokeColor(uint32_t rgb);
    void Letters(double space);
    void RoundPath(const SlideItem& item, double round);

    std::string& out_;
    SlideFonts& fonts_;
    const double height_;
    MathGlyphUse* const glyphs_;
    int64_t color_ = -1;
    double letters_ = 0.0;
};

} // namespace TinyPdf::Internal
