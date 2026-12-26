// SPDX-License-Identifier: Apache-2.0

#include "pptx_shapes.h"

#include "export_shared.h"
#include "highlight.h"
#include "inline_markdown.h"
#include "math_layout.h"
#include "math_plain.h"
#include "math_parser.h"
#include "omml.h"
#include "../common/exact_math.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <string_view>
#include <unordered_map>

namespace TinyPdf::Internal::Pptx {

namespace {

constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr double kEmuPerPoint = 12700.0;
constexpr size_t kMaxLinkBytes = 2048;
// What a build's formulas may take as Office Math; past it they show their TeX.
constexpr size_t kMaxOmmlBytes = size_t(64) << 20;

// Programs set text of an exact line height with its baseline lower than the PDF's, by more in wider lines:
// PowerPoint at 0.8 of the height, LibreOffice above it by the letters' depth. How far up a box goes for the
// middle of the two, in points; down for lines tighter than their letters.
double Rise(double pitch, double size) {
    return 0.4 * pitch - 0.4465 * size;
}
// The room beside text that is no wider than its box, so that no program breaks a line the layout did not.
constexpr double kSlackShare = 0.03;

// A run's format. kNone: the colour text has by itself where it stands.
struct RunProps {
    int size = 1800;             // hundredths of a point
    uint32_t color = kNone;
    uint32_t highlight = kNone;
    uint32_t link = 0;           // its relationship, 0 for none
    bool jump = false;           // the link goes to a slide
    bool bold = false;
    bool italic = false;
    bool strike = false;
    bool underline = false;
    bool mono = false;
    bool heading = false;        // it is of a heading, whose code has a size of its own
    int letters = 0;             // the space added to each letter, hundredths of a point
    int8_t script = 0;           // 1 raised, 2 lowered
};

// A paragraph's place in its box, in points.
struct Para {
    double left = 0.0;           // where its lines begin
    double hanging = 0.0;        // how far before that the first does, with its marker
    double before = 0.0;         // the space above it
    double pitch = 0.0;          // the height of its lines
    uint8_t align = 0;           // 2 centred, 3 right
    int level = 0;
    const char* bullet = nullptr;
    const char* bulletFont = "Arial";
    int number = 0;              // where PowerPoint counts its automatic number from, 0 for none
};

struct Box {
    double x = 0.0;
    double top = 0.0;
    double width = 0.0;
    double height = 0.0;
};

// What the paragraphs and runs of a box have without saying so: from its own list style (WriteText), or its
// master's. 0 and kNone: nothing, each says it.
struct BoxStyle {
    int size = 0;                // hundredths of a point
    int pitch = -1;              // the lines' height, likewise; -1 for none
    int letters = 0;             // the space added to each letter, likewise
    uint32_t color = kNone;
    uint8_t align = 1;           // 2 centred
    bool bold = false;
    bool mono = false;
    int levels = 0;              // of the list style, 0 for none
};

// What a text box or shape is drawn on: its fill and line, kNone for none, and how round its corners are.
struct Ground {
    uint32_t fill = kNone;
    uint32_t line = kNone;
    double lineWidth = 0.0;
    double round = 0.0;          // points
};

} // namespace

int TextSize(double points) {
    return static_cast<int>(std::clamp<long long>(RayoMd::ExactMath::LlRound(points * 100.0), 100, 400000));
}

void AppendEmu(std::string& out, double points) {
    XmlTail w(out);
    w.Int(RayoMd::ExactMath::LlRound(points * kEmuPerPoint));
}

void AppendTableStyleId(std::string& out, size_t style) {
    Lit(out, "{7A4E0B10-52D1-4C3E-9A00-");
    AppendUnsigned(out, style, 12);
    out += '}';
}

class SlideWriter::Impl {
public:
    Impl(SlideWriter& writer, const PdfOptions& buildOptions, Deck& slides, const std::vector<Block>& parsed, const Footnotes& footnotes,
        const DeckGeometry& places)
        : w(writer), options(buildOptions), deck(slides), blocks(parsed), notes(footnotes), geometry(places), labels(footnotes.numbers) {}

    void Write(size_t index, SlidePart& slidePart);
    bool Stopped() {
        if (!cancelled && CancelSet(options.cancel)) cancelled = true;
        if (!tooLarge && written + (part != nullptr ? part->xml.size() + runsText.size() : 0) + w.pictures.Bytes() > kMaxOutputBytes) {
            tooLarge = true;
        }
        return cancelled || tooLarge;
    }

    bool cancelled = false;
    bool tooLarge = false;

private:
    enum class Kind : uint8_t { Title, Content, Text };

    // ---- the slide's own parts
    void WritePictures(const SlideFrame& frame);
    void WriteEdge(const SlideText& text, bool number);
    void WriteBlocks();

    // ---- shapes
    uint32_t Id() { return nextId++; }
    void AppendBox(const Box& box);
    void AppendShape(const Box& box, const Ground& ground);
    void WriteRect(const Box& box, uint32_t rgb);
    void WriteShade();
    void WriteCorner();
    void WriteQuoteMark(const Box& box, uint32_t rgb, bool end);
    void WriteThemeEdges();
    void WritePicture(uint32_t picture, const Box& box, std::string_view alt, std::string_view link, const double* crop = nullptr);
    template <typename Content>
    void WriteText(Kind kind, const Box& box, double insetLeft, double insetTop, double insetRight, const Ground& ground, const BoxStyle& list,
        const Content& content);
    void AppendListStyle(const BoxStyle& given, const BoxStyle& list);
    template <typename Shape>
    void WriteVariants(const Shape& shape);

    // ---- blocks
    void WriteTitle(const Block& block, const PlacedBlock& place);
    RunProps HeadingProps(const Block& block, double size) const;
    Box Deeper(const Box& box, double size) const;
    Box Roomier(const Box& box, uint8_t align, double size) const;
    size_t WriteFlow(const std::vector<PlacedBlock>& placed, size_t at);
    void WriteCode(const Block& block, const PlacedBlock& place);
    void WriteQuote(const Block& block, const PlacedBlock& place);
    void WriteTable(const Block& block, const PlacedBlock& place);
    void WriteFormulaBlock(const Block& block, const PlacedBlock& place);
    void WriteNotes(const std::vector<PlacedBlock>& placed, size_t at);

    // ---- paragraphs of a box
    void Hold(const PlacedBlock& place, const PlacedBlock* end);
    void WriteInlays();
    bool FlowInlay(const Block& block, double inset, int level);
    bool WriteDiagram(const Block& block, const PlacedBlock& place);
    void FlowImageText(const Block& block, double inset, int level, uint8_t align);
    void FlowBlocks(const std::vector<Block>& list, double inset, int depth);
    double Room(double width, double size) const { return width * kSlackShare + size; }
    void FlowBlock(const Block& block, double inset, int depth);
    void FlowItem(const Block& block, double inset, int depth);
    double Hanging(const Block& block) const;
    void WriteAlertTitle(const Block& block, double inset, int level);
    void FlowText(std::string_view text, double inset, int level, uint8_t align);
    void Begin(const Para& p);
    void End();
    void CodeLines(const Block& block, const Para& line);

    // ---- text
    void WriteInline(std::string_view text, const RunProps& base);
    void WriteRuns(std::string_view text, const RunProps& base);
    void WriteRun(const InlineRun& run, const RunProps& base);
    void WriteTextRun(std::string_view text, const RunProps& props);
    void WriteProperties(XmlTail& o, const RunProps& props);
    void WriteBreak(const RunProps& props);
    void WriteFormula(std::string_view tex, bool alone, const RunProps& base);
    void WritePlainFormula(std::string_view tex, const RunProps& base);
    void WriteNoteNumber(size_t number, const RunProps& base);
    bool SetLink(std::string_view url, RunProps& props);

    // ---- links in the deck
    void IndexTargets();
    uint32_t SlideOfFragment(std::string_view fragment);

    const DeckStyle& Style() const { return *frame.style; }
    // The points of a hundredth's worth of `points`.
    static int Hundredths(double points) { return static_cast<int>(RayoMd::ExactMath::LlRound(points * 100.0)); }
    // The height of lines of text and of a list's, in points: a quote's have their own.
    double TextPitch() const { return linePitch > 0.0 ? linePitch : Style().line * scale; }
    double ItemPitch() const { return linePitch > 0.0 ? linePitch : Style().itemLine * scale; }

    // Text of the theme's size at the scale of the block.
    const RunProps& Base() {
        if (baseScale != scale) {
            baseScale = scale;
            textBase.size = TextSize(Style().text * scale);
            textBase.letters = Hundredths(Style().letters * scale);
        }
        textBase.color = textColor;
        return textBase;
    }
    RunProps CodeBase() const {
        RunProps props;
        props.size = TextSize(Style().block * scale);
        props.mono = true;
        return props;
    }
    // The list style of a box of text of the theme's size.
    BoxStyle ListStyle(int levels, bool items = false) {
        const RunProps& base = Base();
        BoxStyle list;
        list.size = base.size;
        list.letters = base.letters;
        list.pitch = Pitch(items ? ItemPitch() : TextPitch());
        list.levels = levels;
        return list;
    }
    static int Pitch(double points) {
        return static_cast<int>(std::clamp<long long>(RayoMd::ExactMath::LlRound(points * 100.0), 0, 158400));
    }
    // A colour as a run names it: not at all when text there has it by itself.
    uint32_t Named(uint32_t rgb) const { return rgb == ownColor ? kNone : rgb; }

    SlideWriter& w;
    const PdfOptions& options;
    Deck& deck;
    const std::vector<Block>& blocks;
    const Footnotes& notes;
    const DeckGeometry& geometry;
    const FootnoteLabels labels;

    // The slide being written.
    size_t slide = 0;
    SlidePart* part = nullptr;
    DeckColors colors;           // the slide's
    DeckColors look;             // those of its master
    BoxStyle lookTitle;          // what the text of its placeholders is like
    BoxStyle lookBody;
    uint32_t ownColor = kNone;   // what text has without naming a colour: the master's of its placeholder
    BoxStyle own;                // and the rest of what it does not name
    bool contentUsed = false;    // the slide's text placeholder is taken
    SlideFrame frame;
    uint32_t nextId = 2;
    size_t shapes = 0;           // named in the order they are written
    std::unordered_map<uint32_t, uint32_t> slideLinks;   // the relationships to other slides
    size_t written = 0;          // the bytes of the slides before

    // What the block being written holds besides text (PlacedBlock::nested), in the order the layout drew it, and
    // what its text has passed: a blank line as high keeps its room, and it stands there as shapes of its own after
    // the box.
    const PlacedBlock* nested = nullptr;
    const PlacedBlock* nestedEnd = nullptr;
    std::vector<const PlacedBlock*> inlays;
    size_t rowImage = 0;         // of the row of images being written

    // The text being written.
    double scale = 1.0;          // the points of a pixel of the theme's (DeckStyle)
    RunProps textBase;           // Base's
    double baseScale = -1.0;     // the scale it was made at, below 0 for none
    uint8_t quoteAlign = 0;      // how a quote's text is aligned, 0 as its box
    double outdent = 0.0;        // how much further left its box begins than its column, for numbers of many digits
    double linePitch = 0.0;      // the height of a quote's lines in points, 0 for the style's
    PdfTheme::Palette palette;   // the slide's diagrams'
    uint32_t textColor = kNone;
    double gap = 0.0;            // the space above the next paragraph, in points
    std::string* out = nullptr;  // the paragraph's runs
    std::string runsText;
    Para para;
    RunProps empty;              // the size of a paragraph without text
    bool paragraphMath = false;
    bool wholeText = false;      // WriteRuns writes all of a paragraph
    bool officeMath = true;      // formulas as Office Math; else their TeX (the fallback of a shape with one)
    bool sawMath = false;
    size_t ommlBytes = 0;
    // The automatic numbers at each level: where the last paragraph's count began, 0 for none, and the
    // number that comes next. PowerPoint counts paragraphs of one level that begin at the same number and
    // follow each other, deeper ones between them aside; LibreOffice begins at every startAt anew. So a
    // list from 1 counts without one, and the items of another each begin at their own number.
    struct Counter {
        int start = 0;
        long long next = 0;
    };
    Counter counters[9];

    bool indexed = false;
    struct Targets {
        const std::vector<Block>* blocks = nullptr;
        const Footnotes* notes = nullptr;
        std::unordered_map<std::string, uint32_t> anchors;
        std::vector<uint32_t> noteTargets;
        std::vector<uint32_t> referenceTargets;
        uint32_t top = 0;
    };
    Targets targets;
    std::unordered_map<const Block*, uint32_t> slideOf;   // of the headings, HTML ids and notes

    InlineRuns runs;
    std::string codeText;
    std::vector<uint8_t> codeClasses;
    MathParseResult mathParse;
};

// ---------------------------------------------------------------------------------------------
// Shapes

void SlideWriter::Impl::AppendBox(const Box& box) {
    std::string& o = part->xml;
    Lit(o, "<a:off x=\"");
    AppendEmu(o, box.x);
    Lit(o, "\" y=\"");
    AppendEmu(o, box.top);
    Lit(o, "\"/><a:ext cx=\"");
    AppendEmu(o, std::max(box.width, 0.0));
    Lit(o, "\" cy=\"");
    AppendEmu(o, std::max(box.height, 0.0));
    Lit(o, "\"/>");
}

void AppendFill(std::string& o, uint32_t rgb) {
    if (rgb == kNone) {
        Lit(o, "<a:noFill/>");
        return;
    }
    Lit(o, "<a:solidFill><a:srgbClr val=\"");
    AppendHexColor(o, rgb);
    Lit(o, "\"/></a:solidFill>");
}

// "<p:cNvPr id="N" name="`name` M"" of a new shape.
void AppendShapeName(std::string& o, uint32_t id, const char* name) {
    Lit(o, "<p:cNvPr id=\"");
    AppendUnsigned(o, id);
    Lit(o, "\" name=\"");
    o += name;
    o += ' ';
    AppendUnsigned(o, id - 1);
    o += '"';
}

// The geometry, fill and line of a shape at `box`.
void SlideWriter::Impl::AppendShape(const Box& box, const Ground& ground) {
    std::string& o = part->xml;
    const double side = std::min(box.width, box.height);
    if (ground.round > 0.0 && side > 0.0) {
        Lit(o, "<a:prstGeom prst=\"roundRect\"><a:avLst><a:gd name=\"adj\" fmla=\"val ");
        AppendUnsigned(o, static_cast<uint64_t>(std::clamp<long long>(RayoMd::ExactMath::LlRound(ground.round / side * 100000.0), 0, 50000)));
        Lit(o, "\"/></a:avLst></a:prstGeom>");
    } else {
        Lit(o, "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom>");
    }
    AppendFill(o, ground.fill);
    if (ground.line == kNone) return;
    Lit(o, "<a:ln w=\"");
    AppendEmu(o, ground.lineWidth);
    Lit(o, "\">");
    AppendFill(o, ground.line);
    Lit(o, "</a:ln>");
}

// Of a shape without text: what is between its name and its place, and after its fill.
constexpr char kShapeMiddle[] = "/><p:cNvSpPr/><p:nvPr/></p:nvSpPr><p:spPr><a:xfrm";
constexpr char kShapeEnd[] = "<a:ln><a:noFill/></a:ln></p:spPr></p:sp>";

void SlideWriter::Impl::WriteRect(const Box& box, uint32_t rgb) {
    std::string& o = part->xml;
    Lit(o, "<p:sp><p:nvSpPr>");
    AppendShapeName(o, Id(), "Shape");
    o += kShapeMiddle;
    o += '>';
    AppendBox(box);
    Lit(o, "</a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom>");
    AppendFill(o, rgb);
    o += kShapeEnd;
}

// The film over a cover's pictures.
void SlideWriter::Impl::WriteShade() {
    std::string& o = part->xml;
    Lit(o, "<p:sp><p:nvSpPr>");
    AppendShapeName(o, Id(), "Shade");
    o += kShapeMiddle;
    o += '>';
    AppendBox({ 0.0, 0.0, deck.width, deck.height });
    Lit(o, "</a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom><a:gradFill><a:gsLst>");
    for (const bool foot : { false, true }) {
        Lit(o, "<a:gs pos=\"");
        o += foot ? "100000" : "0";
        Lit(o, "\"><a:srgbClr val=\"000000\"><a:alpha val=\"");
        AppendUnsigned(o, static_cast<uint64_t>((foot ? kShadeFoot : kShadeTop) * 100000.0));
        Lit(o, "\"/></a:srgbClr></a:gs>");
    }
    Lit(o, "</a:gsLst><a:lin ang=\"5400000\" scaled=\"0\"/></a:gradFill>");
    o += kShapeEnd;
}

// uncover's corner behind the page number.
void SlideWriter::Impl::WriteCorner() {
    std::string& o = part->xml;
    Lit(o, "<p:sp><p:nvSpPr>");
    AppendShapeName(o, Id(), "Corner");
    o += kShapeMiddle;
    Lit(o, " flipH=\"1\">");
    AppendBox({ deck.width - frame.corner, deck.height - frame.corner, frame.corner, frame.corner });
    Lit(o, "</a:xfrm><a:prstGeom prst=\"rtTriangle\"><a:avLst/></a:prstGeom>");
    AppendFill(o, colors.corner);
    o += kShapeEnd;
}

// A quote's mark as the PDF draws it, the one that ends the quote turned upside down.
void SlideWriter::Impl::WriteQuoteMark(const Box& box, uint32_t rgb, bool end) {
    const QuoteMark& mark = QuoteMarkOf(deck.theme);
    std::string& o = part->xml;
    Lit(o, "<p:sp><p:nvSpPr>");
    AppendShapeName(o, Id(), "Quote");
    o += kShapeMiddle;
    o += end ? " rot=\"10800000\">" : ">";
    AppendBox(box);
    Lit(o, "</a:xfrm><a:custGeom><a:avLst/><a:gdLst/><a:ahLst/><a:cxnLst/><a:rect l=\"0\" t=\"0\" r=\"r\" b=\"b\"/><a:pathLst><a:path w=\"");
    const auto units = [&o](float value) { AppendUnsigned(o, static_cast<uint64_t>(value * 100.0f + 0.5f)); };
    units(mark.width);
    Lit(o, "\" h=\"");
    units(mark.height);
    Lit(o, "\">");
    const float (*point)[2] = mark.points;
    const auto points = [&](int count) {
        for (; count > 0; count--, point++) {
            Lit(o, "<a:pt x=\"");
            units((*point)[0]);
            Lit(o, "\" y=\"");
            units((*point)[1]);
            Lit(o, "\"/>");
        }
    };
    for (const char* command = mark.commands; *command != '\0'; command++) {
        switch (*command) {
        case 'M':
            Lit(o, "<a:moveTo>");
            points(1);
            Lit(o, "</a:moveTo>");
            break;
        case 'L':
            Lit(o, "<a:lnTo>");
            points(1);
            Lit(o, "</a:lnTo>");
            break;
        case 'C':
            Lit(o, "<a:cubicBezTo>");
            points(3);
            Lit(o, "</a:cubicBezTo>");
            break;
        default: Lit(o, "<a:close/>"); break;
        }
    }
    Lit(o, "</a:path></a:pathLst></a:custGeom>");
    AppendFill(o, rgb);
    o += kShapeEnd;
}

// A picture at `box`; `crop`: the shares of it cut at its left, top, right and bottom.
void SlideWriter::Impl::WritePicture(uint32_t picture, const Box& box, std::string_view alt, std::string_view link, const double* crop) {
    const Picture& file = w.pictures.all[picture];
    // <a:srcRect> cuts the file's picture, before it is turned: the shown side (left, top, right, bottom) that each side
    // of the file is, by orientation.
    static constexpr uint8_t kSidesOf[9][4] = { {0, 1, 2, 3}, {0, 1, 2, 3}, {2, 1, 0, 3}, {2, 3, 0, 1}, {0, 3, 2, 1}, {1, 0, 3, 2},
        {1, 2, 3, 0}, {3, 2, 1, 0}, {3, 0, 1, 2} };
    double turned[4];
    if (crop != nullptr && file.orientation > 1) {
        for (int side = 0; side < 4; side++) turned[side] = crop[kSidesOf[file.orientation][side]];
        crop = turned;
    }
    const uint32_t relationship = part->relationships.Media(picture, "../media/", file.extension);
    const uint32_t vector = file.svg != kNoPicture ? part->relationships.Media(file.svg, "../media/", w.pictures.all[file.svg].extension) : 0;
    RunProps props;
    const bool linked = !link.empty() && SetLink(link, props);
    std::string& o = part->xml;
    Lit(o, "<p:pic><p:nvPicPr>");
    AppendShapeName(o, Id(), "Picture");
    Lit(o, " descr=\"");
    AppendXmlText(o, alt, true);
    if (linked) {
        Lit(o, "\"><a:hlinkClick r:id=\"rId");
        AppendUnsigned(o, props.link);
        if (props.jump) Lit(o, "\" action=\"ppaction://hlinksldjump");
        Lit(o, "\"/></p:cNvPr>");
    } else {
        Lit(o, "\"/>");
    }
    Lit(o, "<p:cNvPicPr><a:picLocks noChangeAspect=\"1\"/></p:cNvPicPr><p:nvPr/></p:nvPicPr><p:blipFill>");
    AppendBlip(o, relationship, vector);
    if (crop != nullptr) {
        Lit(o, "<a:srcRect");
        static constexpr char kSides[4][5] = { " l=\"", " t=\"", " r=\"", " b=\"" };
        long long shares[4];
        for (int side = 0; side < 4; side++) {
            shares[side] = std::clamp<long long>(RayoMd::ExactMath::LlRound(crop[side] * 100000.0), 0, 99999);
            // Something of the picture is left between two sides.
            if (side >= 2) shares[side] = std::min(shares[side], 99999 - shares[side - 2]);
            const long long share = shares[side];
            if (share == 0) continue;
            o += kSides[side];
            AppendUnsigned(o, static_cast<uint64_t>(share));
            o += '"';
        }
        Lit(o, "/>");
    }
    Lit(o, "<a:stretch><a:fillRect/></a:stretch></p:blipFill><p:spPr><a:xfrm");
    AppendTurn(o, file.orientation);
    o += '>';
    // The frame before a quarter turn, about the same centre.
    const bool quarter = file.orientation >= 5;
    AppendBox(quarter ? Box{ box.x + (box.width - box.height) * 0.5, box.top + (box.height - box.width) * 0.5, box.height, box.width } : box);
    Lit(o, "</a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></p:spPr></p:pic>");
}

// What `shape` writes; where it holds a formula, twice: with Office Math for PowerPoint 2010 and later,
// and with its formulas as plain text for the others, among them LibreOffice.
template <typename Shape>
void SlideWriter::Impl::WriteVariants(const Shape& shape) {
    std::string& o = part->xml;
    const size_t start = o.size();
    const uint32_t id = nextId;
    const double savedGap = gap;
    sawMath = false;
    shape();
    if (!sawMath) return;
    const std::string office = o.substr(start);
    o.resize(start);
    Lit(o, "<mc:AlternateContent xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\">"
           "<mc:Choice xmlns:a14=\"http://schemas.microsoft.com/office/drawing/2010/main\" Requires=\"a14\">");
    o += office;
    Lit(o, "</mc:Choice><mc:Fallback>");
    nextId = id;
    gap = savedGap;
    officeMath = false;
    const uint32_t failed = w.pictures.failures.Count();   // counted once
    shape();
    w.pictures.failures.Forget(failed);
    officeMath = true;
    Lit(o, "</mc:Fallback></mc:AlternateContent>");
}

// The list style of a box: what most of its paragraphs and runs are like, once for all of them, where it is not
// what they have by themselves (`given`).
void SlideWriter::Impl::AppendListStyle(const BoxStyle& given, const BoxStyle& list) {
    if (list.levels == 0) return;
    XmlTail o(part->xml);
    o.Lit("<a:lstStyle>");
    for (int level = 1; level <= list.levels; level++) {
        o.Lit("<a:lvl");
        o.Int(level);
        o.Lit("pPr");
        if (list.align != given.align) o.Bytes(list.align == 2 ? std::string_view(" algn=\"ctr\"") : std::string_view(" algn=\"l\""));
        o.Lit("><a:lnSpc><a:spcPts val=\"");
        o.Int(list.pitch);
        o.Lit("\"/></a:lnSpc>");
        const bool size = list.size != given.size;
        const bool letters = list.letters != given.letters;
        if (size || letters || list.color != kNone || list.mono) {
            o.Lit("<a:defRPr");
            if (size) {
                o.Lit(" sz=\"");
                o.Int(list.size);
                o.Byte('"');
            }
            if (letters) {
                o.Lit(" spc=\"");
                o.Int(list.letters);
                o.Byte('"');
            }
            o.Byte('>');
            if (list.color != kNone) {
                o.Lit("<a:solidFill><a:srgbClr val=\"");
                o.Hex(list.color);
                o.Lit("\"/></a:solidFill>");
            }
            if (list.mono) o.Lit("<a:latin typeface=\"Courier New\"/><a:cs typeface=\"Courier New\"/>");
            o.Lit("</a:defRPr>");
        }
        o.Lit("</a:lvl");
        o.Int(level);
        o.Lit("pPr>");
    }
    o.Lit("</a:lstStyle>");
}

// A text box at `box`, its text at the insets (points) from its edges and like `list`, unless it says otherwise;
// `content` writes the paragraphs. A placeholder's insets are its layout's: none.
template <typename Content>
void SlideWriter::Impl::WriteText(Kind kind, const Box& box, double insetLeft, double insetTop, double insetRight,
    const Ground& ground, const BoxStyle& list, const Content& content) {
    if (kind != Kind::Text) part->content = true;
    const BoxStyle given = kind == Kind::Title ? lookTitle : kind == Kind::Content ? lookBody : BoxStyle();
    const uint32_t savedColor = ownColor;
    WriteVariants([&]() {
        std::string& o = part->xml;
        Lit(o, "<p:sp><p:nvSpPr>");
        AppendShapeName(o, Id(), kind == Kind::Title ? "Title" : kind == Kind::Content ? "Content" : "Text");
        if (kind == Kind::Title) Lit(o, "/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"title\"/></p:nvPr>");
        else if (kind == Kind::Content) Lit(o, "/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph idx=\"1\"/></p:nvPr>");
        else Lit(o, "/><p:cNvSpPr txBox=\"1\"/><p:nvPr/>");
        Lit(o, "</p:nvSpPr><p:spPr><a:xfrm>");
        AppendBox(box);
        Lit(o, "</a:xfrm>");
        if (kind == Kind::Text) {
            AppendShape(box, ground);
        }
        if (kind == Kind::Text) {
            Lit(o, "</p:spPr><p:txBody><a:bodyPr wrap=\"square\" lIns=\"");
            AppendEmu(o, insetLeft);
            Lit(o, "\" tIns=\"");
            AppendEmu(o, insetTop);
            Lit(o, "\" rIns=\"");
            AppendEmu(o, insetRight);
            Lit(o, "\" bIns=\"0\"><a:normAutofit/></a:bodyPr>");
        } else {
            Lit(o, "</p:spPr><p:txBody><a:bodyPr><a:normAutofit/></a:bodyPr>");
        }
        AppendListStyle(given, list);
        own = given;
        if (list.levels != 0) {
            own = list;
            own.bold = given.bold;
            if (list.color != kNone) ownColor = list.color;
        }
        std::fill(std::begin(counters), std::end(counters), Counter());
        const size_t start = o.size();
        content();
        if (o.size() == start) Lit(o, "<a:p/>");
        Lit(o, "</p:txBody></p:sp>");
    });
    ownColor = savedColor;
    own = BoxStyle();
}

// ---------------------------------------------------------------------------------------------
// The slide

void SlideWriter::Impl::Write(size_t index, SlidePart& slidePart) {
    slide = index;
    part = &slidePart;
    nextId = 2;
    slideLinks.clear();
    contentUsed = false;
    Slide& current = deck.slides[index];
    // The pictures first: whether one can be shown decides the text's colours.
    current.pictureShown = false;
    std::vector<uint32_t> pictures;
    for (const DeckPicture& picture : current.pictures) {
        ImageSource source;
        source.src = *picture.src;
        source.heightHint = picture.fit == DeckPicture::Fit::Size ? kKeepsPixels : kCoversRoom;
        const uint32_t shown = Stopped() ? kNoPicture : w.pictures.Show(source, std::string_view());
        current.pictureShown = current.pictureShown || shown != kNoPicture;
        pictures.push_back(shown);
    }
    colors = ColorsOf(deck, current, options);
    Slide plain;
    plain.look = current.look;
    look = ColorsOf(deck, plain, options);
    const SlideFrame lookFrame = FrameOf(deck, plain, look);
    lookTitle = lookBody = BoxStyle();
    lookTitle.align = lookBody.align = lookFrame.align == 2 ? 2 : 1;
    lookTitle.size = TextSize(lookFrame.title * deck.pixel);
    lookTitle.letters = Hundredths(lookFrame.style->headingLetters[0] * deck.pixel);
    lookTitle.bold = lookFrame.boldTitle;
    lookBody.size = TextSize(lookFrame.style->text * deck.pixel);
    lookBody.letters = Hundredths(lookFrame.style->letters * deck.pixel);
    ownColor = look.roles.text;
    textColor = Named(colors.roles.text);
    frame = FrameOf(deck, current, colors);
    baseScale = -1.0;
    palette = options.theme.palette;
    DiagramPalette(colors, palette);
    part->start = BeginSlide(part->xml, colors, part->masterBackground);
    for (size_t at = 0; at < pictures.size(); at++) {
        if (pictures[at] == kNoPicture) continue;
        const Picture& file = w.pictures.all[pictures[at]];
        const SlideRect& area = frame.pictures[at];
        if (area.width <= 0.0) continue;
        const DeckPicture& picture = current.pictures[at];
        const double pixels = file.pointWidth > 0.0 ? file.pointWidth / 0.75 : file.width;
        const double rows = file.pointWidth > 0.0 ? file.pointHeight / 0.75 : file.height;
        if (!(pixels > 0.0) || !(rows > 0.0)) continue;
        const SlideRect place = PlacePicture(picture, area, pixels, rows, deck.pixel);
        // What reaches past its part of the slide is cut off.
        const double crop[4] = { std::max(0.0, area.x - place.x) / place.width, std::max(0.0, area.top - place.top) / place.height,
            std::max(0.0, place.x + place.width - area.x - area.width) / place.width,
            std::max(0.0, place.top + place.height - area.top - area.height) / place.height };
        const Box box{ std::max(place.x, area.x), std::max(place.top, area.top), place.width * (1.0 - crop[0] - crop[2]),
            place.height * (1.0 - crop[1] - crop[3]) };
        WritePicture(pictures[at], box, std::string_view(), std::string_view(), crop);
    }
    if (current.shade && current.pictureShown) WriteShade();
    if (!current.link.empty() && !frame.pictures.empty() && frame.pictures.front().width > 0.0) {
        const SlideRect& area = frame.pictures.front();
        scale = deck.pixel;
        const double height = Style().line * scale;
        WriteText(Kind::Text, { area.x, area.top + (area.height - height) * 0.5, area.width, height }, 0.0, 0.0, 0.0, Ground(), BoxStyle(), [&]() {
            Para p;
            p.align = 2;
            p.pitch = height;
            RunProps props = Base();
            const bool linked = SetLink(current.link, props);
            if (!linked) props.color = colors.roles.link;
            Begin(p);
            WriteTextRun(current.link, props);
            End();
        });
    }
    WriteBlocks();
    if (current.layout == SlideLayout::End && current.columns.empty()) {
        SlideText end;
        end.text = "END";
        end.x = deck.width * 0.5;
        end.size = Style().text * deck.pixel;
        end.letters = 2.0 * deck.pixel;
        end.baseline = deck.height * 0.5 + end.size * 0.35;
        end.width = deck.width;
        end.align = 2;
        end.rgb = colors.roles.text;
        WriteEdge(end, false);
    }
    if (frame.corner > 0.0) WriteCorner();
    const SlideEdges& edges = geometry.edges[index];
    for (size_t line = 0; line < edges.header.size(); line++) WriteEdge(EdgeLine(frame.header, edges.header, line, false), false);
    for (size_t line = 0; line < edges.footer.size(); line++) WriteEdge(EdgeLine(frame.footer, edges.footer, line, true), false);
    WriteEdge(frame.number, true);
    WriteThemeEdges();
    written += part->xml.size();
    part = nullptr;
}

// A company theme's header and footer where the slide has none of its own.
void SlideWriter::Impl::WriteThemeEdges() {
    std::vector<std::string> text;
    std::vector<SlideText> lines;
    ThemeEdges(deck, slide, options, frame, colors, text, lines);
    for (const SlideText& line : lines) {
        if (line.text != kThemeLogo) {
            WriteEdge(line, false);
            continue;
        }
        const uint32_t logo = w.pictures.Logo();
        if (logo == kNoPicture) continue;
        const Picture& file = w.pictures.all[logo];
        const double ratio = file.pointWidth > 0.0 ? file.pointWidth / file.pointHeight : static_cast<double>(file.width) / std::max(file.height, 1u);
        const double width = std::min(kThemeLogoHeight * ratio, line.width);
        const double height = width / ratio;
        WritePicture(logo, { line.align == 1 ? line.x : line.align == 2 ? line.x - width * 0.5 : line.x - width,
            line.baseline - line.size * 0.35 - height * 0.5, width, height }, std::string_view(), std::string_view());
    }
}

// A line of the slide's own; its number as a field where it is the slide's place in the deck, which such
// a field shows (LibreOffice and Google Slides count from 1 whatever the presentation says).
void SlideWriter::Impl::WriteEdge(const SlideText& text, bool number) {
    if (text.text.empty()) return;
    const bool field = number && deck.slides[slide].number == static_cast<uint32_t>(slide + 1);
    const double height = text.size * 1.35;
    const double left = text.align == 2 ? text.x - text.width * 0.5 : text.align == 3 ? text.x - text.width : text.x;
    const Box box{ left, text.baseline - LineBaseline(height, text.size) - Rise(height, text.size), text.width, height };
    std::string& o = part->xml;
    Lit(o, "<p:sp><p:nvSpPr>");
    AppendShapeName(o, Id(), number ? "Slide Number" : "Text");
    if (field) Lit(o, "/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"sldNum\" sz=\"quarter\" idx=\"12\"/></p:nvPr>");
    else Lit(o, "/><p:cNvSpPr txBox=\"1\"/><p:nvPr/>");
    Lit(o, "</p:nvSpPr><p:spPr><a:xfrm>");
    AppendBox(box);
    Lit(o, "</a:xfrm>");
    if (!field) Lit(o, "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom><a:noFill/>");
    if (field) Lit(o, "</p:spPr><p:txBody><a:bodyPr><a:normAutofit/></a:bodyPr>");
    else Lit(o, "</p:spPr><p:txBody><a:bodyPr wrap=\"square\" lIns=\"0\" tIns=\"0\" rIns=\"0\" bIns=\"0\"><a:normAutofit/></a:bodyPr>");
    RunProps props;
    props.size = TextSize(text.size);
    props.letters = Hundredths(text.letters);
    props.color = text.rgb;
    Para p;
    p.align = text.align;
    p.pitch = height;
    Begin(p);
    if (field) {
        Lit(*out, "<a:fld id=\"{B6F15528-21DE-4FAA-801E-634DDDAF4B2B}\" type=\"slidenum\">");
        XmlTail tail(*out);
        WriteProperties(tail, props);
        tail.Lit("<a:t>");
        tail.Text(text.text);
        tail.Lit("</a:t></a:fld>");
    } else {
        WriteTextRun(text.text, props);
    }
    End();
    Lit(o, "</p:txBody></p:sp>");
}

void SlideWriter::Impl::WriteBlocks() {
    const std::vector<PlacedBlock>& placed = geometry.slides[slide];
    bool titled = false;
    for (size_t at = 0; at < placed.size() && !Stopped();) {
        const PlacedBlock& place = placed[at];
        if (place.nested) {   // written with its block
            at++;
            continue;
        }
        scale = place.scale;
        if (place.block >= blocks.size()) {
            WriteNotes(placed, at);
            break;
        }
        const Block& block = blocks[place.block];
        const bool first = !titled;
        titled = titled || block.type != BlockType::Anchor;
        switch (block.type) {
        case BlockType::Heading:
            if (first && HasText(HeadingText(block))) {
                WriteTitle(block, place);
                at++;
                break;
            }
            at = WriteFlow(placed, at);
            break;
        case BlockType::Paragraph:
        case BlockType::Bullet:
        case BlockType::Numbered:
            at = WriteFlow(placed, at);
            break;
        case BlockType::Quote:
            WriteQuote(block, place);
            at++;
            break;
        case BlockType::Code:
            if (!WriteDiagram(block, place)) WriteCode(block, place);
            at++;
            break;
        case BlockType::MathBlock:
            WriteFormulaBlock(block, place);
            at++;
            break;
        case BlockType::Table:
            WriteTable(block, place);
            at++;
            break;
        case BlockType::Rule:
            WriteRect({ place.x, place.top, place.width, place.bottom - place.top }, colors.roles.rule);
            at++;
            break;
        case BlockType::Image: {
            if (!place.picture) {
                at = WriteFlow(placed, at);
                break;
            }
            const ImageSource* source = block.image.get();
            const std::string* alt = &block.text;
            for (size_t image = 0; at < placed.size() && placed[at].block == place.block && placed[at].picture; at++, image++) {
                const PlacedBlock& one = placed[at];
                const Box box{ one.x, one.top, one.width, one.bottom - one.top };
                const uint32_t shown = Stopped() ? kNoPicture : w.pictures.Show(*source, std::string_view());
                if (shown != kNoPicture) {
                    WritePicture(shown, box, *alt, source->link);
                } else {
                    WriteText(Kind::Text, box, 0.0, 0.0, 0.0, Ground(), BoxStyle(), [&]() {
                        Para p;
                        p.pitch = TextPitch();
                        Begin(p);
                        WriteTextRun(ImageFallbackText(*source, *alt), Base());
                        End();
                    });
                }
                if (image >= block.image->row.size()) {
                    at++;
                    break;
                }
                source = &block.image->row[image];
                alt = &source->alt;
            }
            break;
        }
        default:
            at++;
            break;
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Blocks

// How many list levels the paragraphs of `block` take (Para::level), whose own are at `depth`.
int Levels(const Block& block, int depth) {
    const bool item = block.type == BlockType::Bullet || block.type == BlockType::Numbered;
    const int level = depth + (item ? block.level : 0);
    int levels = level + 1;
    if (levels >= 9) return 9;
    for (const Block& child : block.children) levels = std::max(levels, Levels(child, item ? level + 1 : level));
    return levels;
}

void SlideWriter::Impl::WriteTitle(const Block& block, const PlacedBlock& place) {
    const double size = place.size;
    const double pitch = size * frame.HeadingLine(block.level) / frame.HeadingSize(block.level);
    const double rise = Rise(pitch, size);
    const uint8_t align = block.align != 0 ? block.align : frame.align;
    Box box = Deeper({ place.x, place.top - rise, place.width, place.bottom - place.top + std::max(rise, 0.0) }, size);
    // A title of one line has room for what other programs' letters are wider.
    if (frame.wrap) box = Roomier(box, align, size);
    ownColor = look.title;
    WriteText(Kind::Title, box, 0.0, 0.0, 0.0, Ground(), BoxStyle(), [&]() {
        Para p;
        p.align = align;
        p.pitch = pitch;
        Begin(p);
        WriteInline(HeadingMarkdown(block), HeadingProps(block, size));
        End();
    });
    ownColor = look.roles.text;
}

// The runs of a heading of a slide, `size` in points.
RunProps SlideWriter::Impl::HeadingProps(const Block& block, double size) const {
    const int level = std::clamp(block.level, 1, 6);
    RunProps props;
    props.size = TextSize(size);
    props.letters = Hundredths(Style().headingLetters[level - 1] * size / Style().headings[level - 1]);
    props.color = Named(level == 1 ? colors.title : level == 6 ? colors.small : colors.roles.heading);
    props.bold = frame.HeadingBold(level);
    props.heading = true;
    return props;
}

// `box`, of text of `size`, with room below it within the slide: programs make text smaller that is higher than
// its box by a hair.
Box SlideWriter::Impl::Deeper(const Box& box, double size) const {
    return { box.x, box.top, box.width, box.height + std::min(0.3 * size, std::max(deck.height - box.top - box.height, 0.0)) };
}

// `box`, of text of `size` that is no wider than it, with room beside the text on the side it does not begin at,
// within the slide.
Box SlideWriter::Impl::Roomier(const Box& box, uint8_t align, double size) const {
    const double room = Room(box.width, size);
    const double before = align == 1 ? 0.0 : std::min(room, box.x);
    const double after = align == 3 ? 0.0 : std::min(room, std::max(deck.width - box.x - box.width, 0.0));
    if (align == 2) {
        const double both = std::min(before, after);
        return { box.x - both, box.top, box.width + 2.0 * both, box.height };
    }
    return { box.x - before, box.top, box.width + before + after, box.height };
}

// Text blocks of a column that follow each other, from placed[at] on, as one box; the index after them.
size_t SlideWriter::Impl::WriteFlow(const std::vector<PlacedBlock>& placed, size_t at) {
    const PlacedBlock& first = placed[at];
    const auto items = [this](const PlacedBlock& place) {
        const BlockType type = blocks[place.block].type;
        return type == BlockType::Bullet || type == BlockType::Numbered;
    };
    double bottom = first.bottom;
    size_t end = at;
    size_t lists = 0;
    size_t others = 0;
    for (; end < placed.size(); end++) {
        const PlacedBlock& place = placed[end];
        if (place.nested) continue;
        if (place.block >= blocks.size() || place.column != first.column || place.picture || std::abs(place.x - first.x) > 0.5f ||
            std::abs(place.width - first.width) > 0.5f || place.top < bottom - 0.5f) {
            if (end > at) break;
        }
        const BlockType type = blocks[place.block].type;
        if (type != BlockType::Paragraph && type != BlockType::Bullet && type != BlockType::Numbered && type != BlockType::Heading &&
            type != BlockType::Anchor && type != BlockType::Image) {
            break;
        }
        (items(place) ? lists : others)++;
        bottom = place.bottom;
    }
    const Kind kind = contentUsed ? Kind::Text : Kind::Content;
    contentUsed = true;
    int levels = 1;
    for (size_t index = at; index < end; index++) {
        if (!placed[index].nested) levels = std::max(levels, Levels(blocks[placed[index].block], 0));
    }
    const double size = Style().text * scale;
    BoxStyle list = ListStyle(levels, lists > others);
    list.align = frame.align == 2 ? 2 : 1;
    list.color = textColor;
    const double rise = Rise(items(first) ? ItemPitch() : TextPitch(), size);
    const Box place = Deeper({ first.x, first.top - rise, first.width, bottom - first.top + std::max(rise, 0.0) }, size);
    // As wide as the column its lines break in, but for a hair; as wide as its text, with room.
    const double column = first.column < 4 ? (frame.columns && !frame.stacked ? frame.left.width : frame.main.width) : first.width;
    const bool narrow = first.width < column - 1.0f && !(frame.columns && first.width > frame.left.width - 1.0f);
    const uint8_t aligned = frame.wrap || items(first) ? 1 : frame.align;
    Box box = place;
    if (narrow || frame.wrap) box = Roomier(place, aligned == 2 ? 2 : 1, size);
    else if (aligned == 1) box.width += std::min(0.15 * size, std::max(deck.width - place.x - place.width, 0.0));
    for (size_t index = at; index < end; index++) {
        const Block& block = blocks[placed[index].block];
        if (!placed[index].nested && items(placed[index])) outdent = std::max(outdent, (Hanging(block) - Style().indent * (block.level + 1)) * scale);
    }
    outdent = std::min(outdent, std::max(box.x, 0.0));
    box.x -= outdent;
    box.width += outdent;
    WriteText(kind, box, 0.0, 0.0, 0.0, Ground(), list, [&]() {
        inlays.clear();
        double above = first.top;
        for (size_t index = at; index < end && !Stopped(); index++) {
            const PlacedBlock& here = placed[index];
            if (here.nested) continue;
            const Block& block = blocks[here.block];
            Hold(here, placed.data() + placed.size());
            gap = std::max(0.0, static_cast<double>(here.top) - above);
            above = here.bottom;
            const uint8_t align = block.align != 0 ? block.align : frame.align;
            if (block.type == BlockType::Heading) {
                Para p;
                p.align = align;
                p.pitch = here.size * frame.HeadingLine(block.level) / frame.HeadingSize(block.level);
                p.before = gap;
                Begin(p);
                WriteInline(HeadingMarkdown(block), HeadingProps(block, here.size));
                End();
            } else if (block.type == BlockType::Paragraph && here.lead) {
                Para p;
                p.align = align;
                p.pitch = frame.lead.line * scale;
                p.before = gap;
                Begin(p);
                RunProps props = Base();
                props.size = TextSize(frame.lead.size * scale);
                props.bold = frame.lead.bold;
                props.color = colors.lead;
                WriteInline(block.text, props);
                End();
            } else if (block.type == BlockType::Paragraph) {
                FlowText(block.text, 0.0, 0, align);
            } else if (block.type == BlockType::Image) {
                FlowImageText(block, 0.0, 0, align);
            } else if (block.type != BlockType::Anchor) {
                FlowItem(block, 0.0, 0);
            }
        }
    });
    WriteInlays();
    outdent = 0.0;
    return end;
}

// The block at `place` is written next, with what the layout has inside of it, all before `end`.
void SlideWriter::Impl::Hold(const PlacedBlock& place, const PlacedBlock* end) {
    nested = nestedEnd = &place + 1;
    if (place.nested) nestedEnd += place.inside;
    else while (nestedEnd != end && nestedEnd->nested) nestedEnd++;
}

// What a box's text has passed, once the box is written.
void SlideWriter::Impl::WriteInlays() {
    nested = nestedEnd = nullptr;
    const std::vector<const PlacedBlock*> all = std::move(inlays);
    inlays.clear();
    const double savedScale = scale;
    const uint32_t savedColor = textColor;
    for (size_t at = 0; at < all.size() && !Stopped(); at++) {
        const PlacedBlock& place = *all[at];
        const Block& block = *place.inner;
        scale = place.scale;
        textColor = Named(place.rgb);
        switch (block.type) {
        case BlockType::Image: {
            // Those of a row follow each other.
            const size_t image = at > 0 && all[at - 1]->inner == &block ? ++rowImage : (rowImage = 0);
            const ImageSource& source = image == 0 ? *block.image : block.image->row[image - 1];
            const uint32_t shown = w.pictures.Show(source, std::string_view());
            if (shown != kNoPicture) WritePicture(shown, { place.x, place.top, place.width, place.bottom - place.top }, image == 0 ? block.text : source.alt, source.link);
            break;
        }
        case BlockType::Code:
            if (!WriteDiagram(block, place)) WriteCode(block, place);
            break;
        case BlockType::Quote: WriteQuote(block, place); break;
        case BlockType::Table: WriteTable(block, place); break;
        case BlockType::MathBlock: WriteFormulaBlock(block, place); break;
        default: break;
        }
    }
    scale = savedScale;
    textColor = savedColor;
}

// The diagram a ```mermaid block was laid out as; false where it is code.
bool SlideWriter::Impl::WriteDiagram(const Block& block, const PlacedBlock& place) {
    const uint32_t diagram = place.picture ? w.pictures.Diagram(CodeText(block, codeText), &palette) : kNoPicture;
    if (diagram == kNoPicture) return false;
    WritePicture(diagram, { place.x, place.top, place.width, place.bottom - place.top }, block.text, std::string_view());
    return true;
}

void SlideWriter::Impl::WriteCode(const Block& block, const PlacedBlock& place) {
    const DeckStyle& style = Style();
    // The tile's edges keep their width where long lines made the code smaller (PlacedBlock::size).
    const double unit = place.size;
    const Box box{ place.x, place.top, place.width, place.bottom - place.top };
    Ground ground;
    ground.fill = colors.roles.codeTile;
    ground.round = style.blockRadius * unit;
    if (style.blockBorder > 0.0f) {
        ground.line = colors.blockBorder;
        ground.lineWidth = style.blockBorder * unit;
    }
    BoxStyle list;
    list.size = TextSize(style.block * scale);
    list.pitch = Pitch(style.blockLine * scale);
    list.levels = 1;
    list.mono = true;
    if (colors.roles.plainCode != ownColor) list.color = colors.roles.plainCode;
    const double padX = std::min(style.blockPadX * unit, box.width * 0.2);
    const double rise = Rise(style.blockLine * scale, style.block * scale);
    WriteText(Kind::Text, box, padX, std::max(style.blockPadY * unit - rise, 0.0), padX * 0.5, ground, list, [&]() {
        Para line;
        line.pitch = style.blockLine * scale;
        gap = 0.0;
        CodeLines(block, line);
    });
}

// A quote or alert: a box with its bar at the left, or its marks at both ends.
void SlideWriter::Impl::WriteQuote(const Block& block, const PlacedBlock& place) {
    const DeckStyle& style = Style();
    const unsigned alert = std::min<unsigned>(block.alert, 7);
    const double unit = scale;
    const Box box{ place.x, place.top, place.width, place.bottom - place.top };
    const bool barred = style.quote != DeckStyle::Quote::Marks;
    const double bar = style.quoteBar * unit;
    const double padX = std::min(style.quotePadX * unit, box.width * 0.2);
    const double padY = (alert != 0 || style.quote == DeckStyle::Quote::Box ? style.quotePadY : 0.0f) * unit;
    const uint8_t align = deck.theme == DeckTheme::MarpUncover ? frame.align : 1;
    Ground ground;
    if (colors.roles.quoteFill != colors.background) ground.fill = colors.roles.quoteFill;
    if (style.quote == DeckStyle::Quote::Box) ground.round = 4.0 * unit;
    const uint32_t saved = textColor;
    textColor = kNone;
    scale = unit * style.quoteSize;
    linePitch = style.quoteLine * unit;
    BoxStyle list = ListStyle(Levels(block, 0));
    list.align = align == 2 ? 2 : 1;
    const uint32_t color = alert != 0 && style.quote == DeckStyle::Quote::Bar ? colors.roles.text : colors.roles.quoteText;
    if (color != ownColor) list.color = color;
    const double rise = Rise(linePitch, style.text * scale);
    // Up above its top where the theme leaves no room above the text.
    const double up = std::max(rise - padY, 0.0);
    const Box text = ground.fill == kNone ? Deeper({ box.x, box.top - up, box.width, box.height + up }, style.text * scale) : box;
    WriteText(Kind::Text, text, bar + padX, std::max(padY - rise, 0.0), align == 2 ? bar + padX : padX * 0.8, ground, list, [&]() {
        inlays.clear();
        Hold(place, geometry.slides[slide].data() + geometry.slides[slide].size());
        gap = 0.0;
        quoteAlign = align;
        if (alert != 0) {
            WriteAlertTitle(block, 0.0, 0);
            if (block.text.empty() || CalloutHasBody(block)) FlowBlocks(block.children, 0.0, 0);
        } else if (block.children.empty()) {
            FlowText(block.text, 0.0, 0, align);
        } else {
            FlowBlocks(block.children, 0.0, 0);
        }
        quoteAlign = 0;
    });
    textColor = saved;
    scale = unit;
    linePitch = 0.0;
    if (barred) {
        if (bar > 0.0) WriteRect({ box.x, box.top, bar, box.height }, alert == 0 ? colors.roles.quoteBar : colors.roles.alerts[alert]);
    } else {
        const SlideRect mark = QuoteMarkPlace(deck.theme);
        const uint32_t rgb = alert != 0 ? colors.roles.alerts[alert] : deck.theme == DeckTheme::MarpGaia ? colors.roles.muted : colors.roles.quoteBar;
        const double width = mark.width * unit;
        const double height = mark.height * unit;
        WriteQuoteMark({ box.x + mark.x * unit, box.top + mark.top * unit, width, height }, rgb, false);
        WriteQuoteMark({ box.x + box.width - mark.x * unit - width, box.top + box.height - mark.top * unit - height, width, height }, rgb, true);
    }
    WriteInlays();
}

// The columns and rows of the layout (SlideTable), in the theme's table style.
void SlideWriter::Impl::WriteTable(const Block& block, const PlacedBlock& place) {
    const SlideTable& table = geometry.tables[place.table];
    const size_t columns = table.columns.size();
    if (columns == 0 || table.rows.size() != block.rows.size()) return;
    const DeckStyle& style = Style();
    const auto emu = [](double points) { return RayoMd::ExactMath::LlRound(points * kEmuPerPoint); };
    TableStyle wanted;
    wanted.line = std::max<long long>(emu(style.gridLine * scale), 1);
    wanted.headLine = std::max<long long>(emu(style.headLine * scale), 1);
    wanted.border = colors.grid;
    wanted.header = colors.head == colors.background ? kNoFill : colors.head;
    wanted.stripe = style.stripes == 0 || colors.stripe == colors.background ? kNoFill : colors.stripe;
    wanted.stripes = style.stripes;
    wanted.grid = style.grid == DeckStyle::Grid::All;
    wanted.lastLine = style.lastLine;
    // Tables of a slide have one, and mostly those of its neighbours.
    size_t number = w.tableStyles.size();
    for (size_t back = 1; back <= std::min<size_t>(w.tableStyles.size(), 8) && number == w.tableStyles.size(); back++) {
        if (w.tableStyles[w.tableStyles.size() - back] == wanted) number -= back;
    }
    if (number == w.tableStyles.size()) w.tableStyles.push_back(wanted);
    double height = 0.0;
    for (const float row : table.rows) height += row;
    const double pitch = style.wideTables ? 1.5 * style.text * scale : TextPitch();
    const double padX = std::min(style.cellPadX * scale, static_cast<double>(place.width) / static_cast<double>(columns) * 0.25);
    const double padY = std::max(style.cellPadY * scale - Rise(pitch, style.text * scale), 0.0);
    // The margins of a cell by its alignment: a little less than the theme's beside the end of its text, so
    // that no program breaks what the layout has on one line.
    std::string margins[3];
    for (int align = 0; align < 3; align++) {
        Lit(margins[align], "</a:txBody><a:tcPr marL=\"");
        AppendEmu(margins[align], padX * (align == 0 ? 1.0 : align == 1 ? 0.6 : 0.2));
        Lit(margins[align], "\" marR=\"");
        AppendEmu(margins[align], padX * (align == 0 ? 0.2 : align == 1 ? 0.6 : 1.0));
        Lit(margins[align], "\" marT=\"");
        AppendEmu(margins[align], padY);
        Lit(margins[align], "\" marB=\"");
        AppendEmu(margins[align], padY * 0.5);
        Lit(margins[align], "\"/></a:tc>");
    }
    WriteVariants([&]() {
        std::string& o = part->xml;
        Lit(o, "<p:graphicFrame><p:nvGraphicFramePr>");
        AppendShapeName(o, Id(), "Table");
        Lit(o, "/><p:cNvGraphicFramePr><a:graphicFrameLocks noGrp=\"1\"/></p:cNvGraphicFramePr><p:nvPr/></p:nvGraphicFramePr><p:xfrm>");
        AppendBox({ place.x, place.top, place.width, height });
        Lit(o, "</p:xfrm><a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/table\"><a:tbl>"
               "<a:tblPr firstRow=\"1\"");
        if (wanted.stripe != kNoFill) Lit(o, " bandRow=\"1\"");
        Lit(o, "><a:tableStyleId>");
        AppendTableStyleId(o, number);
        Lit(o, "</a:tableStyleId></a:tblPr><a:tblGrid>");
        for (const float width : table.columns) {
            Lit(o, "<a:gridCol w=\"");
            AppendEmu(o, width);
            Lit(o, "\"/>");
        }
        Lit(o, "</a:tblGrid>");
        for (size_t row = 0; row < block.rows.size() && !Stopped(); row++) {
            const bool head = row == 0;
            Lit(o, "<a:tr h=\"");
            AppendEmu(o, table.rows[row]);
            Lit(o, "\">");
            for (size_t column = 0; column < columns; column++) {
                XmlTail(o).Lit("<a:tc><a:txBody><a:bodyPr/>");
                Para p;
                const int align = block.rows.Align(column);
                const bool middle = align == 0 || (align != 1 && (head ? style.middleHead : style.middleCells));
                p.align = middle ? 2 : align == 1 ? 3 : 0;
                p.pitch = pitch;
                RunProps props = Base();
                props.bold = head && style.boldHead;
                if (head) props.color = colors.headText;
                Begin(p);
                empty = props;
                if (column < block.rows[row].size()) {
                    WriteInline(block.rows[row][column], props);
                }
                End();
                XmlTail(o).Bytes(margins[middle ? 1 : align == 1 ? 2 : 0]);
            }
            Lit(o, "</a:tr>");
        }
        Lit(o, "</a:tbl></a:graphicData></a:graphic></p:graphicFrame>");
    });
}

// A display formula: Office Math in a box for PowerPoint, and its picture for others; its text where it has
// neither.
void SlideWriter::Impl::WriteFormulaBlock(const Block& block, const PlacedBlock& place) {
    std::string_view tex = block.text;
    while (!tex.empty() && tex.back() == '\n') tex.remove_suffix(1);
    const double size = Style().text * scale;
    Box box{ place.x, place.top, place.width, place.bottom - place.top };
    // Where its place is as wide as the content of the slide or the list, that may be the formula alone.
    if (frame.wrap || (frame.align == 2 && place.nested)) box = Roomier(box, 2, size);
    const uint32_t color = textColor == kNone ? ownColor : textColor;
    const OmmlText drawing{ TextSize(size), color };
    std::string office;
    if (ommlBytes < kMaxOmmlBytes && !AppendOmml(office, tex, true, mathParse, &drawing)) office.clear();
    ommlBytes += office.size();
    if (office.empty()) {
        WriteText(Kind::Text, box, 12.0 * scale, 0.0, 12.0 * scale, Ground(), BoxStyle(), [&]() {
            Para p;
            p.pitch = Style().blockLine * scale;
            Begin(p);
            WriteTextRun(tex, CodeBase());
            End();
        });
        return;
    }
    std::string& o = part->xml;
    const uint32_t id = nextId;
    Lit(o, "<mc:AlternateContent xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\">"
           "<mc:Choice xmlns:a14=\"http://schemas.microsoft.com/office/drawing/2010/main\" Requires=\"a14\">");
    WriteText(Kind::Text, box, 0.0, 0.0, 0.0, Ground(), BoxStyle(), [&]() {
        Lit(o, "<a:p><a:pPr algn=\"ctr\"/><a14:m xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\">");
        o += office;
        Lit(o, "</a14:m></a:p>");
    });
    Lit(o, "</mc:Choice><mc:Fallback>");
    nextId = id;
    const MathFormula formula = MathFormula::Layout(tex, size * kSlideMathSize, true, nullptr, box.width, false, box.height);
    std::string svg;
    uint32_t picture = kNoPicture;
    if (!formula.SourceFallback() && formula.EmitSvg(svg, color)) {
        // Its units are points.
        std::string extent = " width=\"";
        RayoMd::Text::AppendFixed2(extent, formula.Width() + 2.0 * formula.SvgOverhang());
        Lit(extent, "pt\" height=\"");
        RayoMd::Text::AppendFixed2(extent, formula.Ascent() + formula.Descent() + 2.0 * formula.SvgPad());
        Lit(extent, "pt\"");
        svg.insert(4, extent);
        picture = w.pictures.AddSvg(std::move(svg), true);
    }
    if (picture != kNoPicture) {
        const Picture& file = w.pictures.all[picture];
        const double fit = std::min(1.0, box.width / file.pointWidth);
        const double width = file.pointWidth * fit;
        const double height = file.pointHeight * fit;
        // In the middle of its place, as the layout has it.
        WritePicture(picture, { box.x + (box.width - width) * 0.5, box.top + (box.height - height) * 0.5, width, height }, tex, std::string_view());
    } else {
        WriteText(Kind::Text, box, 0.0, 0.0, 0.0, Ground(), BoxStyle(), [&]() {
            Para p;
            p.align = 2;
            p.pitch = TextPitch();
            Begin(p);
            WritePlainFormula(tex, Base());
            End();
        });
    }
    Lit(o, "</mc:Fallback></mc:AlternateContent>");
}

// The footnotes at the foot of the slide, under their rule, from placed[at] on.
void SlideWriter::Impl::WriteNotes(const std::vector<PlacedBlock>& placed, size_t at) {
    const PlacedBlock& first = placed[at];
    // Their scale is their own: kSlideNoteSize of the slide's.
    const double text = Style().text * scale / kSlideNoteSize;
    WriteRect({ first.x, first.top - 0.5 * text, first.width / 3.0, std::max(0.04 * text, 0.4) }, colors.roles.rule);
    const double rise = Rise(TextPitch(), Style().text * scale);
    double bottom = first.bottom;
    int levels = 1;
    for (size_t index = at; index < placed.size(); index++) {
        if (placed[index].nested) continue;
        bottom = placed[index].bottom;
        levels = std::max(levels, Levels(notes.notes[placed[index].block - blocks.size()], 0));
    }
    WriteText(Kind::Text, Deeper({ first.x, first.top - rise, first.width, bottom - first.top + rise }, Style().text * scale), 0.0, 0.0, 0.0, Ground(), ListStyle(levels), [&]() {
        inlays.clear();
        double above = first.top;
        for (size_t index = at; index < placed.size() && !Stopped(); index++) {
            if (placed[index].nested) continue;
            const size_t number = placed[index].block - blocks.size() + 1;
            const Block& note = notes.notes[number - 1];
            Hold(placed[index], placed.data() + placed.size());
            gap = std::max(0.0, static_cast<double>(placed[index].top) - above);
            above = placed[index].bottom;
            Para p;
            p.pitch = TextPitch();
            p.before = gap;
            Begin(p);
            WriteTextRun(std::to_string(number) + ". ", Base());
            WriteInline(NoteBody(note, number), Base());
            End();
            for (const Block& child : note.children) {
                gap = std::max(SpaceAbove(Style(), child), 0.25 * Style().text) * scale;
                FlowBlock(child, 16.0 * Style().text / 11.5, 0);
            }
        }
    });
    WriteInlays();
}

// ---------------------------------------------------------------------------------------------
// Paragraphs of a box: `inset` in pixels of the theme's from its text's left edge

void SlideWriter::Impl::FlowBlocks(const std::vector<Block>& list, double inset, int depth) {
    const Block* before = nullptr;
    for (const Block& block : list) {
        if (Stopped()) return;
        if (before != nullptr) gap = SpaceBetween(Style(), *before, block) * scale;
        FlowBlock(block, inset, depth);
        if (block.type != BlockType::Anchor) before = &block;
    }
}

// An alert's or callout's title, bold in its colour.
void SlideWriter::Impl::WriteAlertTitle(const Block& block, double inset, int level) {
    const unsigned alert = std::min<unsigned>(block.alert, 7);
    RunProps props = Base();
    props.bold = true;
    props.color = colors.roles.alertTitles[alert];
    Para p;
    p.left = inset * scale;
    p.level = level;
    p.align = quoteAlign;
    p.pitch = TextPitch();
    p.before = gap;
    Begin(p);
    if (block.text.empty()) WriteTextRun(kAlertTitles[alert], props);
    else WriteRuns(block.text, props);
    End();
    gap = 0.0;
}

void SlideWriter::Impl::FlowBlock(const Block& block, double inset, int depth) {
    const int level = std::min(depth, 8);
    switch (block.type) {
    case BlockType::Heading: {
        const int step = std::clamp(block.level, 1, 6) - 1;
        const double size = Style().headings[step] * scale;
        RunProps props = Base();
        props.size = TextSize(size);
        props.letters = Hundredths(Style().headingLetters[step] * scale);
        props.bold = Style().bold;
        Para p;
        p.left = inset * scale;
        p.level = level;
        p.align = quoteAlign;
        p.pitch = Style().headingLines[step] * scale;
        p.before = gap;
        props.heading = true;
        Begin(p);
        WriteInline(HeadingMarkdown(block), props);
        End();
        break;
    }
    case BlockType::Bullet:
    case BlockType::Numbered: FlowItem(block, inset, depth); break;
    case BlockType::Quote:
    case BlockType::Code:
    case BlockType::MathBlock:
    case BlockType::Table: FlowInlay(block, inset, level); break;
    case BlockType::Image:
        if (!FlowInlay(block, inset, level)) FlowImageText(block, inset, level, block.align);
        break;
    case BlockType::Paragraph: FlowText(block.text, inset, level, block.align != 0 ? block.align : quoteAlign); break;
    default: break;
    }
}

// `block`, which the text around it does not hold: a blank line as high keeps the room the layout gave it. False
// where that drew none of its images: their text stands for them.
bool SlideWriter::Impl::FlowInlay(const Block& block, double inset, int level) {
    if (nested == nestedEnd || nested->inner != &block) return false;
    double top = nested->top;
    double bottom = nested->bottom;
    for (; nested != nestedEnd && nested->inner == &block; nested += nested->inside + 1) {
        top = std::min<double>(top, nested->top);
        bottom = std::max<double>(bottom, nested->bottom);
        inlays.push_back(nested);
    }
    Para p;
    p.left = inset * scale;
    p.level = level;
    p.pitch = bottom - top;
    p.before = gap;
    Begin(p);
    End();
    return true;
}

// Images that cannot be shown: their alt texts.
void SlideWriter::Impl::FlowImageText(const Block& block, double inset, int level, uint8_t align) {
    Para p;
    p.left = inset * scale;
    p.level = level;
    p.align = align;
    p.pitch = TextPitch();
    p.before = gap;
    Begin(p);
    const auto item = [&](const ImageSource& source, const std::string& alt) {
        RunProps props = Base();
        if (!source.link.empty()) SetLink(source.link, props);
        WriteTextRun(ImageFallbackText(source, alt), props);
    };
    item(*block.image, block.text);
    for (const ImageSource& image : block.image->row) {
        WriteTextRun(" \xC2\xB7 ", Base());
        item(image, image.alt);
    }
    End();
}

void SlideWriter::Impl::FlowText(std::string_view text, double inset, int level, uint8_t align) {
    Para p;
    p.left = inset * scale;
    p.level = level;
    p.align = align;
    p.pitch = TextPitch();
    p.before = gap;
    Begin(p);
    WriteInline(text, Base());
    End();
}

// How far before its text the marker of an item begins, in pixels of the theme's.
double SlideWriter::Impl::Hanging(const Block& block) const {
    const DeckStyle& style = Style();
    if (style.indent <= 0.0f) return 0.0;
    if (block.task != 0) return 1.02 * style.text + style.markerGap;
    if (block.type == BlockType::Bullet) return 0.903 * style.text + style.markerGap;
    // With room for programs whose number is a little wider than the layout's.
    const double digits = static_cast<double>(std::to_string(block.number).size());
    return (0.556 * digits + 0.8) * style.text + style.letters * (digits + 2.0) + style.markerGap;
}

// A list item: its marker PowerPoint's own, a task's box among them, but for a number it would count otherwise.
void SlideWriter::Impl::FlowItem(const Block& block, double inset, int depth) {
    static constexpr char kBullets[3][4] = { "\xE2\x80\xA2", "\xE2\x97\xA6", "\xE2\x96\xAA" };   // • ◦ ▪
    const DeckStyle& style = Style();
    const int nesting = depth + block.level;
    const int level = std::min(nesting, 8);
    const double at = inset + style.indent * (block.level + 1);
    Para p;
    p.level = level;
    p.pitch = ItemPitch();
    p.before = gap;
    std::string marker;
    if (style.indent <= 0.0f) {
        // A list without markers.
    } else if (block.task != 0) {
        p.bullet = block.task == 2 ? "\xE2\x98\x91" : "\xE2\x98\x90";   // ☑ ☐
        p.bulletFont = "Segoe UI Symbol";
    } else if (block.type == BlockType::Bullet) {
        p.bullet = kBullets[style.squares ? 2 : std::min(nesting, 2)];
    } else {
        const Counter counter = counters[level];
        if (counter.start == 1 && block.number == counter.next) p.number = 1;
        else if (block.number >= 1 && block.number <= 32767 && block.number != counter.start) p.number = block.number;
        else marker = std::to_string(block.number) + ". ";   // it would be counted on, or is no startAt
    }
    p.left = at * scale;
    p.hanging = std::min(Hanging(block) * scale, p.left + outdent);
    Begin(p);
    if (p.number != 0) counters[level] = { p.number, static_cast<long long>(block.number) + 1 };
    if (!marker.empty()) WriteTextRun(marker, Base());
    WriteInline(block.text, Base());
    End();
    if (block.children.empty()) return;
    const Block& first = block.children.front();
    gap = (KindOf(first) == kListKind ? static_cast<double>(style.nestedGap) : std::max(SpaceAbove(style, first), static_cast<double>(style.below[kTextKind]))) * scale;
    const uint8_t saved = quoteAlign;
    quoteAlign = 0;
    FlowBlocks(block.children, at, nesting + 1);
    quoteAlign = saved;
}

// Code a paragraph a line, in the colours of its tokens, a diff's added and removed lines on their tint.
void SlideWriter::Impl::CodeLines(const Block& block, const Para& line) {
    const std::string_view text = CodeText(block, codeText);
    const uint8_t language = block.codeLanguage;
    const bool highlight = language != 0 && language != kMermaidCode && options.highlightCode && !text.empty();
    if (highlight) {
        codeClasses.resize(text.size());
        ClassifyCode(language, text, codeClasses.data());
    }
    RunProps props = CodeBase();
    for (size_t start = 0; !Stopped();) {
        const size_t end = std::min(text.find('\n', start), text.size());
        Para p = line;
        p.before = start == 0 ? gap : 0.0;
        Begin(p);
        empty = props;
        props.highlight = kNone;
        if (highlight && end > start) {
            const uint8_t first = codeClasses[start];
            if (first == kCodeInserted) props.highlight = colors.roles.inserted;
            else if (first == kCodeDeleted) props.highlight = colors.roles.deleted;
        }
        for (size_t at = start; at < end && !Stopped();) {
            size_t stop = end;
            uint8_t color = 0;
            if (highlight) {
                color = kCodeColorOfClass[codeClasses[at] & 15];
                stop = CodeRunEnd(text, codeClasses.data(), at, end);
            }
            props.color = Named(color == 0 ? colors.roles.plainCode : colors.roles.tokens[color]);
            WriteTextRun(text.substr(at, stop - at), props);
            at = stop;
        }
        End();
        if (end >= text.size()) break;
        start = end + 1;
    }
}

void SlideWriter::Impl::Begin(const Para& p) {
    para = p;
    para.left += outdent;
    runsText.clear();
    out = &runsText;
    paragraphMath = false;
    empty = Base();
    // Numbers of its level end at a paragraph without one, those of deeper levels at any.
    for (int level = p.number != 0 ? p.level + 1 : p.level; level < 9; level++) counters[level] = Counter();
}

// Writes the paragraph Begin began: its properties, which depend on what it holds, and its runs.
void SlideWriter::Impl::End() {
    XmlTail o(part->xml);
    const auto emu = [&o](double points) { o.Int(RayoMd::ExactMath::LlRound(points * kEmuPerPoint)); };
    // What its box has said already is left out, all of it where that is everything.
    static constexpr std::string_view kAligned[3] = { " algn=\"l\"", " algn=\"ctr\"", " algn=\"r\"" };
    const uint8_t align = std::max<uint8_t>(para.align, 1);
    const int pitch = Pitch(para.pitch);
    const bool marked = para.bullet != nullptr || para.number != 0;
    const bool indented = para.left != 0.0 || para.hanging != 0.0 || marked;
    const bool holds = paragraphMath || pitch != own.pitch || para.before > 0.005 || marked;
    o.Lit("<a:p>");
    if (holds || indented || para.level != 0 || align != own.align) {
        o.Lit("<a:pPr");
        if (indented) {
            o.Lit(" marL=\"");
            emu(std::clamp(para.left, 0.0, 4032.0));
            o.Lit("\" indent=\"");
            emu(-std::min(para.hanging, 4032.0));
            o.Byte('"');
        }
        if (para.level != 0) {
            o.Lit(" lvl=\"");
            o.Int(para.level);
            o.Byte('"');
        }
        if (align != own.align) o.Bytes(kAligned[align - 1]);
        if (!holds) {
            o.Lit("/>");
        } else {
            o.Byte('>');
            // Lines of the layout's height; a formula makes its line as high as it needs.
            if (paragraphMath) {
                o.Lit("<a:lnSpc><a:spcPct val=\"117000\"/></a:lnSpc>");
            } else if (pitch != own.pitch) {
                o.Lit("<a:lnSpc><a:spcPts val=\"");
                o.Int(pitch);
                o.Lit("\"/></a:lnSpc>");
            }
            if (para.before > 0.005) {
                o.Lit("<a:spcBef><a:spcPts val=\"");
                o.Int(Pitch(para.before));
                o.Lit("\"/></a:spcBef>");
            }
            if (para.bullet != nullptr) {
                o.Lit("<a:buFont typeface=\"");
                o.Bytes(para.bulletFont, std::char_traits<char>::length(para.bulletFont));
                o.Lit("\"/><a:buChar char=\"");
                o.Bytes(para.bullet, 3);
                o.Lit("\"/>");
            } else if (para.number != 0) {
                o.Lit("<a:buFont typeface=\"+mj-lt\"/><a:buAutoNum type=\"arabicPeriod");
                if (para.number != 1) {
                    o.Lit("\" startAt=\"");
                    o.Int(para.number);
                }
                o.Lit("\"/>");
            }
            o.Lit("</a:pPr>");
        }
    }
    if (!runsText.empty()) {
        o.Bytes(runsText);
    } else if (empty.size != own.size) {
        o.Lit("<a:endParaRPr sz=\"");
        o.Int(empty.size);
        o.Lit("\"/>");
    }
    o.Lit("</a:p>");
    out = nullptr;
}

// ---------------------------------------------------------------------------------------------
// Text

// A run's properties, where it has some its box does not.
void SlideWriter::Impl::WriteProperties(XmlTail& o, const RunProps& props) {
    const bool mono = props.mono && !own.mono;
    const bool colored = props.color != kNone && props.color != ownColor;
    const bool plain = !colored && props.highlight == kNone && !mono && props.link == 0;
    if (plain && props.size == own.size && props.letters == own.letters && props.bold == own.bold && !props.italic && !props.underline && !props.strike && props.script == 0) return;
    o.Lit("<a:rPr");
    if (props.size != own.size) {
        o.Lit(" sz=\"");
        o.Int(props.size);
        o.Byte('"');
    }
    if (props.letters != own.letters) {
        o.Lit(" spc=\"");
        o.Int(props.letters);
        o.Byte('"');
    }
    if (props.bold != own.bold) {
        o.Lit(" b=\"");
        o.Byte(props.bold ? '1' : '0');
        o.Byte('"');
    }
    if (props.italic) o.Lit(" i=\"1\"");
    if (props.underline) o.Lit(" u=\"sng\"");
    if (props.strike) o.Lit(" strike=\"sngStrike\"");
    if (props.script == 1) o.Lit(" baseline=\"30000\"");
    else if (props.script == 2) o.Lit(" baseline=\"-25000\"");
    if (plain) {
        o.Lit("/>");
        return;
    }
    o.Byte('>');
    if (colored) {
        o.Lit("<a:solidFill><a:srgbClr val=\"");
        o.Hex(props.color);
        o.Lit("\"/></a:solidFill>");
    }
    if (props.highlight != kNone) {
        o.Lit("<a:highlight><a:srgbClr val=\"");
        o.Hex(props.highlight);
        o.Lit("\"/></a:highlight>");
    }
    if (mono) o.Lit("<a:latin typeface=\"Courier New\"/><a:cs typeface=\"Courier New\"/>");
    if (props.link != 0) {
        o.Lit("<a:hlinkClick r:id=\"rId");
        o.Unsigned(props.link);
        if (props.jump) o.Lit("\" action=\"ppaction://hlinksldjump");
        o.Lit("\"/>");
    }
    o.Lit("</a:rPr>");
}

void SlideWriter::Impl::WriteBreak(const RunProps& props) {
    XmlTail o(*out);
    o.Lit("<a:br>");
    WriteProperties(o, props);
    o.Lit("</a:br>");
}

// A run of `text`; a tab as a space, as the PDF draws one, a line feed as a line break.
void SlideWriter::Impl::WriteTextRun(std::string_view text, const RunProps& props) {
    for (size_t from = 0; from < text.size();) {
        const size_t stop = std::min(RayoMd::Text::FindAny(text, from, '\t', '\n', '\r'), text.size());
        if (stop > from) {
            XmlTail o(*out);
            o.Lit("<a:r>");
            WriteProperties(o, props);
            o.Lit("<a:t>");
            o.Text(text.substr(from, stop - from));
            o.Lit("</a:t></a:r>");
        }
        if (stop < text.size()) {
            if (text[stop] == '\n') {
                WriteBreak(props);
            } else if (text[stop] == '\t') {
                XmlTail o(*out);
                o.Lit("<a:r>");
                WriteProperties(o, props);
                o.Lit("<a:t> </a:t></a:r>");
            }
        }
        from = stop + 1;
    }
}

// Paragraph text: inline Markdown, its line feeds line breaks.
void SlideWriter::Impl::WriteInline(std::string_view text, const RunProps& base) {
    size_t end = text.find('\n');
    // The whole text of a paragraph: a formula that is all of it is a display formula of its own.
    wholeText = end == std::string_view::npos && out->empty();
    WriteRuns(text.substr(0, end), base);
    wholeText = false;
    while (end != std::string_view::npos) {
        WriteBreak(base);
        const size_t start = end + 1;
        end = text.find('\n', start);
        WriteRuns(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start), base);
    }
}

void SlideWriter::Impl::WriteRuns(std::string_view text, const RunProps& base) {
    if (text.empty()) return;
    if (!NeedsInlineParse(text, RayoMd::Text::kByteSymbolLead)) {
        WriteTextRun(text, base);
        return;
    }
    ParseInlineRuns(text, runs);
    // A link's target is asked for once for all of its runs.
    size_t begin = std::string::npos;
    size_t end = 0;
    RunProps linked = base;
    for (size_t index = 0; index < runs.runs.size() && !Stopped(); index++) {
        InlineRun run = runs.runs[index];
        if (run.math == InlineMath::None && !run.lineBreak) {
            // Runs of one format that follow each other in the text are one.
            for (; index + 1 < runs.runs.size(); index++) {
                const InlineRun& next = runs.runs[index + 1];
                if (next.begin != run.end || next.math != InlineMath::None || next.lineBreak || next.bold != run.bold || next.italic != run.italic ||
                    next.strike != run.strike || next.code != run.code || next.decor != run.decor || next.urlBegin != run.urlBegin || next.urlEnd != run.urlEnd) {
                    break;
                }
                run.end = next.end;
            }
        }
        const std::string_view url = runs.Url(run);
        if (url.empty() || run.math == InlineMath::Note) {
            WriteRun(run, base);
            continue;
        }
        if (run.urlBegin != begin || run.urlEnd != end) {
            begin = run.urlBegin;
            end = run.urlEnd;
            linked = base;
            SetLink(url, linked);
        }
        WriteRun(run, linked);
    }
}

void SlideWriter::Impl::WriteRun(const InlineRun& run, const RunProps& base) {
    const std::string_view text = runs.Text(run);
    if (run.math == InlineMath::Note) {
        const auto found = notes.numbers.find(NormalizeReferenceLabel(text));
        if (found != notes.numbers.end() && found->second > 0) WriteNoteNumber(static_cast<size_t>(found->second), base);
        return;
    }
    if (run.math == InlineMath::Inline || run.math == InlineMath::Display) {
        const bool display = run.math == InlineMath::Display;
        WriteFormula(text, display && wholeText && runs.runs.size() == 1, base);
        return;
    }
    if (run.lineBreak) {
        WriteBreak(base);
        return;
    }
    RunProps props = base;
    props.bold = props.bold || run.bold;
    props.italic = props.italic || run.italic;
    props.strike = run.strike;
    props.underline = (run.decor & kDecorUnderline) != 0;
    props.script = run.math == InlineMath::Sup ? 1 : run.math == InlineMath::Sub ? 2 : 0;
    if (run.code) {
        props.mono = true;
        props.letters = 0;
        if (props.heading) props.bold = false;   // as the PDF's, which has no bold code
        props.size = std::max(static_cast<int>(RayoMd::ExactMath::LlRound(props.size * static_cast<double>(props.heading ? Style().headingCode : Style().codeSize))), 100);
        props.highlight = colors.roles.codeFill;
        if (props.link == 0) props.color = Named(colors.roles.codeText);
        if (Style().codeWhole && text.find(' ') != std::string_view::npos) {
            // The theme keeps it on one line.
            std::string whole;
            for (const char ch : text) {
                if (ch == ' ') whole += "\xC2\xA0";
                else whole += ch;
            }
            if ((run.decor & kDecorMark) != 0) props.highlight = colors.roles.mark;
            WriteTextRun(whole, props);
            return;
        }
    }
    if ((run.decor & kDecorMark) != 0) props.highlight = colors.roles.mark;
    WriteTextRun(text, props);
}

// `alone`: a display formula with a paragraph of its own, which Office Math has an element for.
void SlideWriter::Impl::WriteFormula(std::string_view tex, bool alone, const RunProps& base) {
    if (ommlBytes < kMaxOmmlBytes) {
        const OmmlText drawing{ base.size, base.color == kNone ? ownColor : base.color };
        const size_t before = out->size();
        Lit(*out, "<a14:m xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\">");
        if (AppendOmml(*out, tex, alone, mathParse, &drawing)) {
            sawMath = true;
            if (officeMath) {
                Lit(*out, "</a14:m>");
                ommlBytes += out->size() - before;
                paragraphMath = true;
                return;
            }
        }
        out->resize(before);
    }
    WritePlainFormula(tex, base);
}

// What a formula says, for a program that has no Office Math.
void SlideWriter::Impl::WritePlainFormula(std::string_view tex, const RunProps& base) {
    std::vector<MathRun> pieces;
    AppendMathRuns(pieces, tex);
    for (const MathRun& piece : pieces) {
        RunProps props = base;
        props.italic = base.italic || piece.italic;
        if (piece.script != 0) props.script = piece.script;
        WriteTextRun(piece.text, props);
    }
}

void SlideWriter::Impl::WriteNoteNumber(size_t number, const RunProps& base) {
    if (number == 0 || number > notes.notes.size()) return;
    RunProps props = base;
    props.script = 1;
    props.link = 0;
    props.color = colors.roles.link;
    WriteTextRun(std::to_string(number), props);
}

// Gives `props` the link to `url`, or nothing when it leads nowhere the deck has or PowerPoint opens.
bool SlideWriter::Impl::SetLink(std::string_view url, RunProps& props) {
    if (url.empty()) return false;
    if (url[0] == '#') {
        const uint32_t target = SlideOfFragment(url.substr(1));
        if (target == kNone) return false;
        uint32_t& relationship = slideLinks[target];
        if (relationship == 0) {
            std::string file = "slide";
            AppendUnsigned(file, static_cast<uint64_t>(target) + 1);
            Lit(file, ".xml");
            relationship = part->relationships.Part("slide", file);
        }
        props.link = relationship;
        props.jump = true;
        return true;
    }
    if (url.size() > kMaxLinkBytes || !HasScheme(url) || !UsableAuthority(url)) return false;
    props.link = part->relationships.Link(url);
    props.jump = false;
    return true;
}

// ---------------------------------------------------------------------------------------------
// Links in the deck

// The slides of the headings, HTML ids and notes, made at the first link that may name one.
void SlideWriter::Impl::IndexTargets() {
    indexed = true;
    for (uint32_t index = 0; index < deck.slides.size(); index++) {
        const auto note = [&](const Block& block) {
            if (block.type == BlockType::Heading || block.type == BlockType::Anchor) slideOf.emplace(&block, index);
        };
        for (const SlideColumn& column : deck.slides[index].columns) {
            for (uint32_t at = column.first; at < column.last; at++) {
                note(blocks[at]);
                WalkBlocks(blocks[at].children, note);
            }
        }
        for (const PlacedBlock& place : geometry.slides[index]) {
            if (place.block < blocks.size()) continue;
            const Block& footnote = notes.notes[place.block - blocks.size()];
            slideOf.emplace(&footnote, index);
            WalkBlocks(footnote.children, note);
        }
    }
    targets.blocks = &blocks;
    targets.notes = &notes;
    IndexAnchors(targets, [this](char, const Block& block, const std::string&) {
        const auto found = slideOf.find(&block);
        return found != slideOf.end() ? found->second : kNone;
    });
}

uint32_t SlideWriter::Impl::SlideOfFragment(std::string_view fragment) {
    if (!indexed) IndexTargets();
    const uint32_t target = FragmentTarget(targets, nullptr, fragment, [](const char*) { return kNone; }, kNone);
    if (target != kNone) return target;
    // "#3" and "#slide.3" (Deck::anchors): the third slide.
    if (fragment.substr(0, 6) == "slide.") fragment.remove_prefix(6);
    size_t number = 0;
    for (const char ch : fragment) {
        if (ch < '0' || ch > '9' || number > deck.slides.size()) return kNone;
        number = number * 10 + static_cast<size_t>(ch - '0');
    }
    return number > 0 && number <= deck.slides.size() ? static_cast<uint32_t>(number - 1) : kNone;
}

SlideWriter::SlideWriter(const PdfOptions& options, Deck& deck, const std::vector<Block>& blocks,
    const Footnotes& notes, const DeckGeometry& geometry)
    : pictures(options), impl(new Impl(*this, options, deck, blocks, notes, geometry)) {
    pictures.turnsFrames = true;
    pictures.photos.SetRoom(deck.width, deck.height);
}
SlideWriter::~SlideWriter() = default;

void SlideWriter::Write(size_t slide, SlidePart& part) {
    impl->Write(slide, part);
}
bool SlideWriter::Cancelled() const {
    return impl->cancelled;
}
bool SlideWriter::TooLarge() const {
    return impl->tooLarge;
}

} // namespace TinyPdf::Internal::Pptx
