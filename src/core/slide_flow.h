// SPDX-License-Identifier: Apache-2.0

#pragma once

// The content of a slide laid out and painted in its theme's look (deck_looks.h): text in runs with the
// theme's faces, sizes, colours and spaces between letters, lists, quotes, code, tables, formulas and
// pictures, as a list of what is drawn where, in points. A slide too full is laid out several times: its texts
// are read once, as words and their widths in the font's units, which every layout breaks into lines at its own
// scale; only one that is drawn makes the list, so a PPTX, which asks where the blocks are, has none. Text is
// UTF-8; SlideFonts measures and writes it in the document's fonts. Built at -Os: -O2 took 33 KB for 2 % of a
// PPTX's instructions.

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
class RightText;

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

    // ---- Text from the right (slide_right.cpp). Null in a deck without any and in a PPTX's layout: nothing of it runs then.
    // What makes the codes such text is shown in (right_text.h): with it `Width` and `Show` take those, as UTF-8, each line
    // in the order it is seen in.
    RightText* right = nullptr;
    bool fromRight = false;                    // the deck runs from there
    // The number `right` has for the font of `face`.
    virtual uint8_t RightFace(uint8_t) { return 0; }
    // Whether a deck without `right` has shown a letter from the right: it is laid out again.
    virtual bool MetRight() const { return false; }
    // `text`, a line of its own, as `Width` and `Show` take it, until the next one is asked for; in codes it has no space at
    // each letter (`letters`).
    RAYOMD_HOT_INLINE std::string_view LineOf(std::string_view text, uint8_t face, double& letters) {
        return right == nullptr ? text : RightLine(text, face, letters);
    }
    std::string_view LineOf(std::string_view text, uint8_t face) {
        double letters = 0.0;
        return LineOf(text, face, letters);
    }
    // How wide it is in the regular face at `size`, with the space `letters` at each letter.
    double LineWidth(std::string_view text, double size, double letters);

protected:
    // Those of a face text asks for the first time: a deck without italics loads no italic font.
    virtual const uint16_t* LoadAdvances(uint8_t face) = 0;
    // `like` with its text measured and shown by this.
    MathFallbackFont TextOfFormulas(const MathFallbackFont& like);

    std::string_view RightLine(std::string_view text, uint8_t face, double& letters);

private:
    const uint16_t* advances_[kSlideFaces] = {};
    std::string line_;    // LineOf's codes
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

// What a column that gets as wide as its content (SlideFlow::fitRight) does with something in it once that is known.
struct FlowHold {
    enum class Kind : uint8_t {
        None,      // it stands
        Stretch,   // it goes on to `taken` before the column's right edge
        Middle,    // the room beside it is shared, or is all at its left; `taken` is where it ends and what lies
        Right,     // between its own box and the column's right edge
        Mirror,    // it is on the other side of its box (SlideFlow::Turned), which ends at the column's right edge less
    };             // `taken` and its left
    Kind kind = Kind::None;
    double taken = 0.0;

    // The place of what begins at `x`, in a column that ends at `right`.
    void Apply(double right, double& x, double& width) const {
        if (kind == Kind::Stretch) width = std::max(right - taken - x, 0.0);
        else if (kind == Kind::Mirror) x = right - taken - x - width;
        else if (kind != Kind::None) x += std::max(right - taken, 0.0) * (kind == Kind::Middle ? 0.5 : 1.0);
    }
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
    FlowHold hold;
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
    bool sided = false;       // `align` is a side of the slide, also of text from the right, else 1 is where text begins
    double line = 0.0;        // the height of its lines in points, 0 for the style's
};

class SlideFlow {
public:
    // `plainMath`: appends a formula as plain text, where columns are to have room for that too (a PPTX's), or null.
    SlideFlow(SlideFonts& fonts, SlidePictures& pictures, const Footnotes& notes, const PdfOptions& options,
        void (*plainMath)(std::string& out, std::string_view tex))
        : fonts_(fonts), pictures_(pictures), notes_(notes), highlight_(options.highlightCode), ofRight_(fonts.right != nullptr), plainMath_(plainMath) {}

    // Forgets all for a slide of `frame` in `colors`, both kept by the caller while it is laid out.
    void Begin(const Deck& deck, const SlideFrame& frame, const DeckColors& colors);
    // Begins a layout of the slide: the same blocks in the same order as those before it. Without `draw` only the
    // heights, the places and the numbers of the notes referred to are of use: no items, links and other marks.
    void Again(bool draw);
    bool Drawing() const { return draw_; }

    // Lays a block out from `y` on, without the spaces around it; on the side SideOf gives it once it is Turned there.
    void Add(const Block& block, const FlowBox& box);
    // Blocks below one another.
    void Add(const std::vector<Block>& blocks, const FlowBox& box);
    // A heading, `size` and `line` in points.
    void Heading(const Block& block, const FlowBox& box, double size, double line, bool bold, uint32_t rgb);
    // A paragraph like the box's others, but larger or bold.
    void Paragraph(const std::string& text, const FlowBox& box, double size, double line, bool bold);
    // Footnote `number`: its number and text, then its blocks.
    void Note(size_t number, const FlowBox& box);
    // The width of a heading in `size` on one line; Heading lays it out next.
    double HeadingWidth(const Block& block, double size, bool bold, uint32_t rgb);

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
    // The column that `fitRight` was set for, laid out since `from`, ends at `right`.
    void Fit(const Point& from, double right);

    // ---- Text from the right. A block that stands on the right is laid out as if on the left, and then all of it goes to
    // the other side of its box; what in it stands on the left goes there twice.
    // Whether the deck has any.
    bool OfRight() const { return ofRight_; }
    // The side of `block`, an item's being its list's, and the way its text runs.
    bool SideOf(const Block& block) { return ofRight_ && ChooseSide(block); }
    bool SideOfNote(const Block& note) { return ofRight_ && (ChooseSide(note), textRight_); }
    // That of the list [first, end).
    bool SideOfList(const Block* first, const Block* end) const { return ofRight_ && ChooseList(first, end); }
    // An alignment that is a side of the slide, where it is laid out.
    uint8_t AlignOf(uint8_t align) const { return right_ && (align & 1) != 0 ? static_cast<uint8_t>(4 - align) : align; }
    // While what is in `box` is laid out on the side `right`.
    class Turned {
    public:
        RAYOMD_HOT_INLINE Turned(SlideFlow& flow, bool right, FlowBox& box) : flow_(flow), turned_(right != flow.right_) {
            if (turned_) flow_.Turn(box, *this);
        }
        RAYOMD_HOT_INLINE ~Turned() { End(); }
        RAYOMD_HOT_INLINE void End() {
            if (turned_) flow_.TurnBack(*this);
        }
        Turned(const Turned&) = delete;
        Turned& operator=(const Turned&) = delete;

    private:
        friend class SlideFlow;
        SlideFlow& flow_;
        bool turned_;
        size_t items_, links_;     // where it began, and the box, once it is turned
        double left_, width_;
    };

    double y = 0.0;                        // down from the column's top
    double cap = 0.0;                      // how high a picture may be
    double fitRight = 0.0;                 // the right edge of a column that gets as wide as its content, 0 of any other
    bool wrapped = false;                  // a line was broken because it was full
    bool linked = true;                    // links are asked for
    std::vector<SlideItem> items;
    std::vector<SlideLink> links;
    std::vector<SlideMark> marks;
    std::vector<double> pictureRows;         // the heights of the lines of pictures
    std::vector<MathFormula> formulas;
    std::string text;
    std::vector<FlowPlace> places;         // the caller's to clear
    std::vector<SlideTable> tables;

private:
    // Items and links whose place `fitRight` leaves open.
    struct Held {
        Point from, to;
        FlowHold hold;
    };
    // Those since `from`, of a box that ends `beside` before the column does: a line that is `align`ed and ends at `right`.
    void HoldLine(const Point& from, uint8_t align, double right, double beside);
    // `count` items from `first` on, which go on to the end of their box.
    void HoldGround(size_t first, size_t count, double beside);
    double Beside(double left, double width) const { return fitRight - (left + width); }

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
    // What the words of a stretch of text have in common at any scale.
    struct Run {
        enum : uint8_t { kUnderline = 1, kStrike = 2, kMarked = 4 };
        enum Script : uint8_t { kLevel, kRaised, kLowered };
        enum Size : uint8_t { kText, kCode, kHeadingCode };
        double width = 0.0;       // a formula's
        uint32_t first = 0;       // its words
        uint32_t last = 0;
        uint32_t rgb = 0;
        uint32_t tile = 0;        // the code it is, 0 for none
        uint32_t tex = 0;         // a formula's in tex_, also of one that shows its source
        uint32_t texSize = 0;
        int url = -1;
        int formula = -1;
        int note = 0;
        uint8_t face = 0;
        uint8_t decor = 0;
        Script script = kLevel;
        Size size = kText;
        bool spaced = false;      // with the theme's space at each letter
        bool display = false;
        uint8_t level = 0;        // a formula's among text from the right (Bidi)
    };
    struct Word {
        enum : uint8_t { kTouches = 1, kWhole = 2, kBreak = 4, kLead = 8, kTrail = 16, kWide = 32 };
        uint32_t begin;           // in SlideFlow::text
        uint32_t end;
        uint32_t from;            // the units of the words of its run before it and of the blanks between them
        uint32_t units;           // its width in 1/1000 em
        uint32_t run;
        uint32_t blank : 26;      // the run of the blank before it; kNoBlank for none
        uint32_t flags : 6;       // kWide: not ASCII alone
    };
    // A text as words, read once for all layouts of its slide.
    struct Piece {
        const char* key;          // the text it is
        uint32_t size;
        uint32_t first, last;     // words_
        uint32_t firstRun, lastRun;
        bool counted;             // CountLines can tell its lines
        bool strung;              // strung_ has its runs
        bool formulas;
        double most;              // of a table's cell: the width it would take, to the text's size
    };
    // A table likewise: its cells, and what its columns need and would take, to the text's size.
    struct TablePiece {
        const Block* key;
        uint32_t cells;           // the first one's text in pieces_
        uint32_t count;
        uint32_t widths;          // columnWidths_[widths, + 2 * columns), those they need first
    };
    // A block of code likewise.
    struct CodePiece {
        const char* key;
        uint32_t size;
        uint32_t first, last;     // codeLines_
        double widest;            // in em
        uint32_t begin;           // its text in SlideFlow::text, kNoBlank until it is asked for
        uint32_t classes;         // in classes_
        uint8_t language;
    };
    // A run at the scale of a layout: its size, the space at each letter, its blank's width and the room beside the
    // first and the last word of a tile.
    struct Sized {
        double size, letters, space, edge;
    };
    // Where a run stands were its text one line, and the rest, all to the text's size: true for every layout.
    struct Strung {
        double start, end;
        double unit;              // the width of a unit of its words
        double letters, edge;
    };
    // The room a word takes.
    struct WordExtent {
        double space, lead, width, trail;
        double Whole() const { return lead + width + trail; }
    };
    // A word, or a part of one, on the line.
    struct Placed {
        uint32_t word;
        uint32_t begin, end;
        bool lead, trail;
        double x, width;
    };
    static constexpr uint32_t kNoBlank = (1u << 26) - 1;
    static constexpr uint32_t kSplit = kNoBlank - 1;   // none, but a line may end there (BreakIn)
    static constexpr uint32_t kMaxRuns = kSplit;
    static constexpr double kSame = 1e-6;              // sums of the same widths in another order differ by less

    // Where a line may end inside of `word`, as in browsers and office programs; 0 for nowhere.
    static size_t BreakIn(std::string_view word);

    double Measure(std::string_view text, uint8_t face) const;
    double MeasureFirst(std::string_view text, uint8_t face) const;
    uint32_t Units(std::string_view text, uint8_t face, bool& wide) const;
    double Letters(std::string_view text, double letters) const;
    Look TextLook(const FlowBox& box) const;
    float CodePad(const Look& look) const { return look.heading ? std::min(style_->codePadX, 0.2f) : style_->codePadX; }
    void Text(std::string_view text, const Look& look, double left, double width);
    // ---- words
    uint32_t Keep(std::string_view text, const Look& look, double width);
    template <typename Read>
    uint32_t KeepAs(const char* key, size_t size, const Look& look, double width, const Read& read);
    void Parse(std::string_view text, const Look& look, double width);
    void ParseLine(std::string_view text, const Look& look, double width);
    uint32_t AddRun(const Run& run);
    void AddWords(std::string_view text, const Run& like);
    void Join(Word& word);
    void AddWord(std::string_view text, uint32_t run, bool whole);
    bool LayFormula(Run& run, std::string_view tex, const Look& look, double width);
    void AddFormula(std::string_view tex, bool display, const Look& look, double width, int url);
    bool FormulasAgain(const Piece& piece, const Look& look, double width);
    void AddReference(int note, std::string_view label, const Look& look);
    int Url(std::string_view url);
    RAYOMD_HOT_INLINE void AddText(std::string_view shown, const Run& like) {
        if (shaped_) AddShaped(like);
        else AddWords(shown, like);
    }
    // ---- text from the right (slide_right.cpp)
    bool ChooseSide(const Block& block);
    bool ChooseList(const Block* first, const Block* end) const;
    void SetWay(std::string_view text);
    void Turn(FlowBox& box, Turned& turned);
    void TurnBack(Turned& turned);
    void Mirror(size_t firstItem, size_t firstLink, double left, double width);
    void AddTurned(const std::vector<Block>& blocks, const Block& block, const FlowBox& box, const Block*& listEnd, bool& list);
    // The codes of a line of a text: its pieces, in the order AddText and AddFormula ask for them.
    void BeginShapes();
    void AddShape(std::string_view text, uint8_t face, uint8_t kind);
    void EndShapes();
    void ShapeRuns(const InlineRuns& runs, size_t first, const Look& look);
    uint8_t NextLevel();
    void AddShaped(const Run& like);
    void AddSource(std::string_view source, const Run& run, uint8_t level);
    void LevelBlank(size_t word);
    void NoteSigns(uint32_t begin, uint32_t place);
    void NotePiece(size_t index);
    void RightLines(size_t piece, Look look, double left, double width);
    // The height of the lines of a table's row, whose texts are those from `first` on: `line`, or what the highest needs.
    double RowLine(size_t first, size_t count, double size, double line) const;
    void OrderLine();
    // How far below the baseline a line under SlideFlow::text[begin, end) is, to its size: `under`, or below all letters.
    double Under(uint32_t begin, uint32_t end, double under) const { return ofRight_ ? std::max(under, Depth(begin, end)) : under; }
    double Depth(uint32_t begin, uint32_t end) const;
    void ShapeCode(CodePiece& piece);
    bool HasRightCode(uint32_t begin, uint32_t end) const;
    uint32_t RightCodeLine(const CodePiece& piece, uint32_t at, double left, double right, double line, double size);
    // ---- lines
    Sized SizeOf(const Run& run, const Look& look) const;
    void SizeRuns(const Piece& piece, const Look& look);
    void StringRuns(Piece& piece, const Look& look);
    WordExtent ExtentOf(const Word& word) const;
    bool CountLines(Piece& piece, const Look& look, double width);
    void Lines(Piece& piece, const Look& look, double left, double width);
    void PlaceWord(uint32_t word, const WordExtent& extent, const Look& look, double left, double width);
    void CutWord(uint32_t word, const WordExtent& extent, const Look& look, double left, double width);
    void RoomFor(const Run& run, const Look& look, double& above, double& below) const;
    void Flush(const Look& look, double left, double width);
    void DrawLine(const Look& look, double start, double baseline, double top);
    void WidthsOf(Piece& piece, const Look& look, double& least, double& most);
    // ---- blocks
    void Item(const Block& block, const FlowBox& box);
    void DrawMarker(const Block& block, const Look& look, double left, double unit, int depth, size_t at);
    void Quote(const Block& block, const FlowBox& box);
    void Code(const Block& block, const FlowBox& box);
    struct CodeSize {
        double fit;               // how much smaller it is than the theme's
        double width;             // of its tile
    };
    CodeSize Source(std::string_view code, uint8_t language, const FlowBox& box, uint32_t tile);
    CodePiece& KeepCode(std::string_view code, uint8_t language);
    void ShowCode(CodePiece& piece, std::string_view code);
    uint32_t CodeLine(const CodePiece& piece, uint32_t at, double left, double right, double line, double size);
    void Table(const Block& block, const FlowBox& box);
    void Formula(const Block& block, const FlowBox& box);
    void Images(const Block& block, const FlowBox& box);
    void ImageText(const Block& block, const FlowBox& box);
    bool Diagram(const Block& block, const FlowBox& box);
    // Notes where `block`, begun at `top`, was laid out; `index` its place, taken before what is in it.
    void MarkPlace(const Block& block, const FlowBox& box, size_t index, double top);
    // A new item, which goes nowhere in a layout that is not drawn.
    SlideItem& NewItem() { return draw_ ? items.emplace_back() : nowhere_ = SlideItem(); }
    SlideItem& Tile(double x, double top, double width, double height, uint32_t rgb, double round = 0.0);

    SlideFonts& fonts_;
    SlidePictures& pictures_;
    const Footnotes& notes_;
    const bool highlight_;
    const bool ofRight_;
    void (*const plainMath_)(std::string& out, std::string_view tex);
    const Deck* deck_ = nullptr;
    const DeckStyle* style_ = nullptr;
    const SlideFrame* frame_ = nullptr;
    const DeckColors* colors_ = nullptr;
    bool draw_ = true;
    SlideItem nowhere_;

    // The slide's texts, in the order a layout asks for them, and the next one.
    std::vector<Piece> pieces_;
    std::vector<CodePiece> codes_;
    std::vector<TablePiece> tablePieces_;
    size_t next_ = 0;
    size_t nextCode_ = 0;
    size_t nextTable_ = 0;
    std::vector<Word> words_;
    std::vector<Run> runs_;
    std::vector<Strung> strung_;           // of the runs with the same number
    std::string tex_;
    std::vector<double> codeLines_;        // the width of each line of code, in em
    std::vector<Held> held_;
    std::vector<double> columnWidths_;
    std::vector<uint8_t> classes_;         // of the characters of code that is highlighted
    std::vector<uint32_t> prefix_, bounds_;   // MeasureWords'
    std::vector<SharedUrl> urls_;

    std::vector<Sized> sized_;             // of the text being broken into lines, from its first run on
    uint32_t sizedFrom_ = 0;
    std::vector<Placed> line_;             // in a layout that is not drawn the formulas alone
    bool lineUsed_ = false;
    double lineEnd_ = 0.0;
    double firstBaseline_ = 0.0;           // of the last text
    uint32_t blank_ = kNoBlank;            // the run of the space before the next word, or kSplit
    bool broken_ = true;                   // the next word begins a line
    uint32_t tile_ = 0;

    // Of text from the right, all empty without any.
    bool right_ = false;                   // OnRight
    bool textRight_ = false;               // the text laid out next runs from the right
    bool shaped_ = false;                  // the line being read has codes: shapes_
    struct Shape {
        uint32_t end;                      // of its codes in shapedText_
        bool letters;                      // some run from the right
    };
    std::vector<Shape> shapes_;
    size_t nextShape_ = 0;
    std::string shapedText_;
    std::vector<uint8_t> shapedLevels_;    // of each byte
    // Of the texts with the same number in pieces_: whether it runs from the right, and the height the lines need for its
    // letters from there, in 1/1000 of its size.
    struct RightPiece {
        bool right = false;
        uint16_t high = 0;
    };
    std::vector<RightPiece> rightPieces_;
    uint16_t high_ = 0;                    // of the text being read
    uint8_t blankLevel_ = 0;               // of the blank `blank_`
    std::vector<uint8_t> levels_;          // of the bytes of SlideFlow::text; 0 where it ends before those
    // Signs of direction, which show nothing but stand between what is beside them (RightText::Sign): the byte each stands
    // before, in shapedText_, and in SlideFlow::text.
    struct Sign {
        uint32_t before;
        uint8_t level;
    };
    std::vector<Sign> shapedSigns_;
    size_t nextSign_ = 0;
    std::vector<Sign> signs_;
    // The characters of a line, blanks between its words and signs too.
    struct Cell {
        uint32_t at;                       // in SlideFlow::text
        uint32_t bytes;                    // 0: a formula, or a sign, which has no run (kNoBlank)
        uint32_t placed;                   // of line_
        uint32_t run;
    };
    std::vector<Cell> cells_;
    std::vector<uint8_t> cellLevels_;
    std::vector<uint32_t> order_;
    std::vector<Placed> ordered_;
    std::string orderedText_;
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
