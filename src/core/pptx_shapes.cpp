// SPDX-License-Identifier: Apache-2.0

#include "pptx_shapes.h"

#include "export_shared.h"
#include "highlight.h"
#include "inline_markdown.h"
#include "math_layout.h"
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

// The renderers' units (slides.cpp): text of 11.5, code of 9.5 and tables of 9.6, a line 1.35 of its
// text high, and the distances their blocks have.
constexpr double kText = 11.5;
constexpr double kCode = 9.5;
constexpr double kTable = 9.6;
constexpr double kPitch = 1.35;
constexpr double kListInset = 16.0;
constexpr double kListStep = 18.0;
constexpr double kDigit = 6.4;            // of a list's number, whose text begins this far and 8 after it
constexpr double kCellPad = 5.0;
constexpr double kMathSize = 1.08;        // formulas to their text (tiny_pdf.cpp's kMathSizeFactor)
// Word processors set text of an exact line height lower than the PDF, by about this much of its size.
constexpr double kLineRise = 0.1;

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
    uint32_t color = kNone;
    uint8_t align = 1;           // 2 centred
    bool bold = false;
    bool mono = false;
    int levels = 0;              // of the list style, 0 for none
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
    void WriteRect(const Box& box, uint32_t rgb, int alpha = 0);
    void WritePicture(uint32_t picture, const Box& box, std::string_view alt, std::string_view link, const double* crop = nullptr);
    template <typename Content>
    void WriteText(Kind kind, const Box& box, double insetLeft, double insetTop, double insetRight, uint32_t fill, const BoxStyle& list,
        const Content& content);
    void AppendListStyle(const BoxStyle& given, const BoxStyle& list);
    template <typename Shape>
    void WriteVariants(const Shape& shape);

    // ---- blocks
    void WriteTitle(const Block& block, const PlacedBlock& place);
    size_t WriteFlow(const std::vector<PlacedBlock>& placed, size_t at);
    void WriteCode(const Block& block, const PlacedBlock& place);
    void WriteQuote(const std::vector<PlacedBlock>& placed, size_t at);
    void WriteTable(const Block& block, const PlacedBlock& place);
    void WriteFormulaBlock(const Block& block, const PlacedBlock& place);
    void WriteNotes(const std::vector<PlacedBlock>& placed, size_t at);

    // ---- paragraphs of a box
    void Hold(const std::vector<PlacedBlock>& placed, size_t at);
    void WriteInlays();
    bool FlowPictures(const Block& block, double inset, int level);
    void FlowImageText(const Block& block, double inset, int level, uint8_t align);
    void FlowBlocks(const std::vector<Block>& list, double inset, int depth);
    void FlowBlock(const Block& block, double inset, int depth);
    void FlowItem(const Block& block, double inset, int depth);
    void FlowCode(const Block& block, double inset, int level);
    void FlowText(std::string_view text, double inset, int level, uint8_t align, double after);
    void Begin(const Para& p);
    void End();
    void CodeLines(const Block& block, const Para& line);

    // ---- text
    void WriteInline(std::string_view text, const RunProps& base);
    void WriteRuns(std::string_view text, const RunProps& base);
    void WriteRun(const InlineRun& run, const RunProps& base);
    void WriteMathText(std::string_view text, const RunProps& base);
    void WriteTextRun(std::string_view text, const RunProps& props);
    void WriteProperties(const char* element, const RunProps& props);
    void WriteBreak(const RunProps& props);
    void WriteFormula(std::string_view tex, bool display, bool alone, const RunProps& base);
    void WriteNoteNumber(size_t number, const RunProps& base);
    bool SetLink(std::string_view url, RunProps& props);

    // ---- links in the deck
    void IndexTargets();
    uint32_t SlideOfFragment(std::string_view fragment);

    RunProps Base(double size) const {
        RunProps props;
        props.size = TextSize(size * scale);
        props.color = textColor;
        return props;
    }
    // The list style of a box whose text is of `size` units at the slide's scale, in lines of its pitch.
    BoxStyle ListStyle(double size, int levels) const {
        BoxStyle list;
        list.size = TextSize(size * scale);
        list.pitch = Pitch(size * kPitch * scale);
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

    // The pictures inside of the block being written, in the order the layout drew them (PlacedBlock::nested),
    // and those its text has passed: a blank line as high keeps their room, and they stand there after the box.
    struct Inlay {
        uint32_t picture;
        Box box;
        std::string_view alt;
        std::string_view link;
    };
    const PlacedBlock* nested = nullptr;
    const PlacedBlock* nestedEnd = nullptr;
    std::vector<Inlay> inlays;

    // The text being written.
    double scale = 1.0;          // the points of a unit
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

void AppendFill(std::string& o, uint32_t rgb, int alpha = 0) {
    if (rgb == kNone) {
        Lit(o, "<a:noFill/>");
        return;
    }
    Lit(o, "<a:solidFill><a:srgbClr val=\"");
    AppendHexColor(o, rgb);
    if (alpha != 0) {
        Lit(o, "\"><a:alpha val=\"");
        AppendUnsigned(o, static_cast<uint64_t>(alpha));
        Lit(o, "\"/></a:srgbClr></a:solidFill>");
    } else {
        Lit(o, "\"/></a:solidFill>");
    }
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

void SlideWriter::Impl::WriteRect(const Box& box, uint32_t rgb, int alpha) {
    std::string& o = part->xml;
    Lit(o, "<p:sp><p:nvSpPr>");
    AppendShapeName(o, Id(), "Shape");
    Lit(o, "/><p:cNvSpPr/><p:nvPr/></p:nvSpPr><p:spPr><a:xfrm>");
    AppendBox(box);
    Lit(o, "</a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom>");
    AppendFill(o, rgb, alpha);
    Lit(o, "<a:ln><a:noFill/></a:ln></p:spPr></p:sp>");
}

// A picture at `box`; `crop`: the shares of it cut at its left, top, right and bottom.
void SlideWriter::Impl::WritePicture(uint32_t picture, const Box& box, std::string_view alt, std::string_view link, const double* crop) {
    const Picture& file = w.pictures.all[picture];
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
    Lit(o, "<a:stretch><a:fillRect/></a:stretch></p:blipFill><p:spPr><a:xfrm>");
    AppendBox(box);
    Lit(o, "</a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></p:spPr></p:pic>");
}

// What `shape` writes; where it holds a formula, twice: with Office Math for PowerPoint 2010 and later,
// and with the formula's TeX for the others, among them LibreOffice.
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
    const uint32_t failed = w.pictures.failed;   // counted once
    shape();
    w.pictures.failed = failed;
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
        if (size || list.color != kNone || list.mono) {
            o.Lit("<a:defRPr");
            if (size) {
                o.Lit(" sz=\"");
                o.Int(list.size);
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
void SlideWriter::Impl::WriteText(Kind kind, const Box& box, double insetLeft, double insetTop, double insetRight, uint32_t fill,
    const BoxStyle& list, const Content& content) {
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
            Lit(o, "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom>");
            AppendFill(o, fill);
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
    lookTitle.size = TextSize(lookFrame.headings[1]);
    lookTitle.bold = lookFrame.bold;
    lookBody.size = TextSize(lookFrame.body);
    ownColor = look.roles.text;
    textColor = Named(colors.roles.text);
    frame = FrameOf(deck, current, colors);
    BeginSlide(part->xml, colors.background, part->masterBackground);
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
    if (current.shade && current.pictureShown) WriteRect({ 0.0, 0.0, deck.width, deck.height }, 0x000000, 40000);
    if (!current.link.empty() && !frame.pictures.empty() && frame.pictures.front().width > 0.0) {
        const SlideRect& area = frame.pictures.front();
        scale = frame.body / kText;
        const double height = frame.body * kPitch;
        WriteText(Kind::Text, { area.x, area.top + (area.height - height) * 0.5, area.width, height }, 0.0, 0.0, 0.0, kNone, BoxStyle(), [&]() {
            Para p;
            p.align = 2;
            p.pitch = height;
            RunProps props = Base(kText);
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
        end.size = frame.body;
        end.baseline = deck.height * 0.5 + end.size * 0.35;
        end.width = deck.width;
        end.align = 2;
        end.rgb = colors.roles.text;
        WriteEdge(end, false);
    }
    WriteEdge(frame.header, false);
    WriteEdge(frame.footer, false);
    WriteEdge(frame.number, true);
    written += part->xml.size();
    part = nullptr;
}

// A line of the slide's own; its number as a field where it is the slide's place in the deck, which such
// a field shows (LibreOffice and Google Slides count from 1 whatever the presentation says).
void SlideWriter::Impl::WriteEdge(const SlideText& text, bool number) {
    if (text.text.empty()) return;
    const bool field = number && deck.slides[slide].number == static_cast<uint32_t>(slide + 1);
    const double height = text.size * kPitch;
    const double left = text.align == 2 ? text.x - text.width * 0.5 : text.align == 3 ? text.x - text.width : text.x;
    const Box box{ left, text.baseline - text.size * (1.0 + kLineRise), text.width, height };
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
    props.color = text.rgb;
    Para p;
    p.align = text.align;
    p.pitch = height;
    Begin(p);
    if (field) {
        Lit(*out, "<a:fld id=\"{B6F15528-21DE-4FAA-801E-634DDDAF4B2B}\" type=\"slidenum\">");
        WriteProperties("a:rPr", props);
        Lit(*out, "<a:t>");
        AppendXmlText(*out, text.text);
        Lit(*out, "</a:t></a:fld>");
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
            WriteQuote(placed, at);
            at++;
            break;
        case BlockType::Code: {
            const uint32_t diagram = place.picture ? w.pictures.Diagram(block.text) : kNoPicture;
            if (diagram != kNoPicture) {
                if (deck.slides[slide].look != deck.look && !options.blackText) {
                    // On a slide of another look: the ground of the deck's own, which the diagram is drawn for.
                    Slide plain;
                    plain.look = deck.look;
                    const double pad = 8.0 * scale;
                    WriteRect({ place.x - pad, place.top - pad, place.width + pad * 2.0, place.bottom - place.top + pad * 2.0 },
                        ColorsOf(deck, plain, options).background);
                }
                WritePicture(diagram, { place.x, place.top, place.width, place.bottom - place.top }, block.text, std::string_view());
            } else {
                WriteCode(block, place);
            }
            at++;
            break;
        }
        case BlockType::MathBlock:
            WriteFormulaBlock(block, place);
            at++;
            break;
        case BlockType::Table:
            WriteTable(block, place);
            at++;
            break;
        case BlockType::Rule:
            WriteRect({ place.x, place.top + 5.0 * scale - 0.4 * scale, place.width, 0.8 * scale }, colors.roles.rule);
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
                    WriteText(Kind::Text, box, 0.0, 0.0, 0.0, kNone, BoxStyle(), [&]() {
                        Para p;
                        p.pitch = kText * kPitch * scale;
                        Begin(p);
                        WriteTextRun(ImageFallbackText(*source, *alt), Base(kText));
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
    const double rise = size * kLineRise;
    ownColor = look.title;
    WriteText(Kind::Title, { place.x, place.top - rise, place.width, place.bottom - place.top + rise }, 0.0, 0.0, 0.0, kNone, BoxStyle(), [&]() {
        RunProps props;
        props.size = TextSize(size);
        props.color = Named(block.level == 1 ? colors.title : colors.roles.heading);
        props.bold = frame.bold;
        Para p;
        p.align = block.align != 0 ? block.align : frame.align;
        p.pitch = size * kPitch;
        Begin(p);
        if (block.hasMath) WriteMathText(block.text, props);
        else WriteTextRun(block.text, props);
        End();
    });
    ownColor = look.roles.text;
}

// Text blocks of a column that follow each other, from placed[at] on, as one box; the index after them.
size_t SlideWriter::Impl::WriteFlow(const std::vector<PlacedBlock>& placed, size_t at) {
    const PlacedBlock& first = placed[at];
    double bottom = first.bottom;
    size_t end = at;
    for (; end < placed.size(); end++) {
        const PlacedBlock& place = placed[end];
        if (place.nested) continue;
        if (place.block >= blocks.size() || place.column != first.column || place.picture || std::abs(place.x - first.x) > 0.5f ||
            std::abs(place.width - first.width) > 0.5f) {
            break;
        }
        const BlockType type = blocks[place.block].type;
        if (type != BlockType::Paragraph && type != BlockType::Bullet && type != BlockType::Numbered && type != BlockType::Heading &&
            type != BlockType::Anchor && type != BlockType::Image) {
            break;
        }
        bottom = place.bottom;
    }
    const double rise = kText * scale * kLineRise;
    const Kind kind = contentUsed ? Kind::Text : Kind::Content;
    contentUsed = true;
    const Box box{ first.x, first.top - rise, first.width, bottom - first.top + rise };
    int levels = 1;
    for (size_t index = at; index < end; index++) {
        if (!placed[index].nested) levels = std::max(levels, Levels(blocks[placed[index].block], 0));
    }
    BoxStyle list = ListStyle(kText, levels);
    list.align = frame.align == 2 ? 2 : 1;
    list.color = textColor;
    WriteText(kind, box, 0.0, 0.0, 0.0, kNone, list, [&]() {
        inlays.clear();
        double above = first.top;
        for (size_t index = at; index < end && !Stopped(); index++) {
            const PlacedBlock& place = placed[index];
            if (place.nested) continue;
            const Block& block = blocks[place.block];
            Hold(placed, index);
            gap = std::max(0.0, static_cast<double>(place.top) - above);
            above = place.bottom;
            const uint8_t align = block.align != 0 ? block.align : frame.align;
            if (block.type == BlockType::Heading) {
                RunProps props;
                props.size = TextSize(place.size);
                props.color = Named(block.level == 1 ? colors.title : colors.roles.heading);
                props.bold = frame.bold;
                Para p;
                p.align = align;
                p.pitch = place.size * kPitch;
                p.before = gap;
                Begin(p);
                if (block.hasMath) WriteMathText(block.text, props);
                else WriteTextRun(block.text, props);
                End();
            } else if (block.type == BlockType::Paragraph) {
                FlowText(block.text, 0.0, 0, align, 5.0);
            } else if (block.type == BlockType::Image) {
                FlowImageText(block, 0.0, 0, align);
            } else if (block.type != BlockType::Anchor) {
                FlowItem(block, 0.0, 0);
            }
        }
    });
    WriteInlays();
    return end;
}

// The block at placed[at] is written next, with the pictures the layout drew inside of it.
void SlideWriter::Impl::Hold(const std::vector<PlacedBlock>& placed, size_t at) {
    nested = placed.data() + at + 1;
    for (nestedEnd = nested; nestedEnd != placed.data() + placed.size() && nestedEnd->nested; nestedEnd++) {}
}

// The pictures of a box's text, once the box is written.
void SlideWriter::Impl::WriteInlays() {
    nested = nestedEnd = nullptr;
    for (const Inlay& inlay : inlays) WritePicture(inlay.picture, inlay.box, inlay.alt, inlay.link);
    inlays.clear();
}

void SlideWriter::Impl::WriteCode(const Block& block, const PlacedBlock& place) {
    // The tile reaches 3 units above the first line and 2 below the last.
    const Box box{ place.x, place.top - 3.0 * scale, place.width, place.bottom - place.top + 5.0 * scale };
    BoxStyle list = ListStyle(kCode, 1);
    list.mono = true;
    if (colors.roles.plainCode != ownColor) list.color = colors.roles.plainCode;
    WriteText(Kind::Text, box, 8.0 * scale, (3.0 - kCode * kLineRise) * scale, 8.0 * scale, colors.roles.codeTile, list, [&]() {
        Para line;
        line.pitch = kCode * kPitch * scale;
        gap = 0.0;
        CodeLines(block, line);
    });
}

// A quote or alert: a box on its fill, its bar at the left; what it holds besides text and pictures is text
// there too.
void SlideWriter::Impl::WriteQuote(const std::vector<PlacedBlock>& placed, size_t at) {
    const PlacedBlock& place = placed[at];
    const Block& block = blocks[place.block];
    const unsigned alert = std::min<unsigned>(block.alert, 7);
    const Box box{ place.x, place.top - 2.0 * scale, place.width, place.bottom - place.top + 3.0 * scale };
    const uint32_t saved = textColor;
    textColor = kNone;
    BoxStyle list = ListStyle(kText, Levels(block, 0));
    if (colors.roles.quoteText != ownColor) list.color = colors.roles.quoteText;
    WriteText(Kind::Text, box, 14.0 * scale, (2.0 - kText * kLineRise) * scale, 8.0 * scale,
        colors.roles.quoteFill == colors.background ? kNone : colors.roles.quoteFill, list, [&]() {
            inlays.clear();
            Hold(placed, at);
            gap = 0.0;
            if (alert != 0) {
                Para p;
                p.pitch = kText * kPitch * scale;
                RunProps props = Base(kText);
                props.bold = true;
                props.color = colors.roles.alertTitles[alert];
                Begin(p);
                if (block.text.empty()) WriteTextRun(kAlertTitles[alert], props);
                else WriteRuns(block.text, props);
                End();
                if (block.text.empty() || CalloutHasBody(block)) FlowBlocks(block.children, 0.0, 0);
            } else if (block.children.empty()) {
                FlowText(block.text, 0.0, 0, 0, 7.0);
            } else {
                FlowBlocks(block.children, 0.0, 0);
            }
        });
    textColor = saved;
    WriteRect({ box.x, box.top, 3.0 * scale, box.height }, alert == 0 ? colors.roles.quoteBar : colors.roles.alerts[alert]);
    WriteInlays();
}

// Columns of one width; a row as high as the lines its cells take, in shares of the height the layout gave
// the table.
void SlideWriter::Impl::WriteTable(const Block& block, const PlacedBlock& place) {
    size_t columns = 0;
    for (const auto& row : block.rows) columns = std::max(columns, row.size());
    if (columns == 0) return;
    const double width = static_cast<double>(place.width) / static_cast<double>(columns);
    const double height = place.bottom - place.top - 3.0 * scale;
    const double line = kTable * 1.32;
    std::vector<double> heights;
    double total = 0.0;
    for (const auto& row : block.rows) {
        size_t longest = 0;
        for (const std::string& cell : row) longest = std::max(longest, cell.size());
        const double lines = 1.0 + static_cast<double>(static_cast<size_t>(static_cast<double>(longest) * kTable * 0.5 /
            std::max(16.0, width / scale - kCellPad * 2.0)));
        heights.push_back(lines * line + kCellPad * 2.0);
        total += heights.back();
    }
    const double stretch = std::max(1.0, height / (total * scale));
    const TableStyle wanted{ RayoMd::ExactMath::LlRound(0.45 * scale * kEmuPerPoint), colors.roles.border,
        colors.roles.tableFill == colors.background ? kNoFill : colors.roles.tableFill };
    // Tables of a slide have one, and mostly those of its neighbours.
    size_t style = w.tableStyles.size();
    for (size_t back = 1; back <= std::min<size_t>(w.tableStyles.size(), 8) && style == w.tableStyles.size(); back++) {
        const TableStyle& known = w.tableStyles[w.tableStyles.size() - back];
        if (known.line == wanted.line && known.border == wanted.border && known.header == wanted.header) style -= back;
    }
    if (style == w.tableStyles.size()) w.tableStyles.push_back(wanted);
    WriteVariants([&]() {
        std::string& o = part->xml;
        Lit(o, "<p:graphicFrame><p:nvGraphicFramePr>");
        AppendShapeName(o, Id(), "Table");
        Lit(o, "/><p:cNvGraphicFramePr><a:graphicFrameLocks noGrp=\"1\"/></p:cNvGraphicFramePr><p:nvPr/></p:nvGraphicFramePr><p:xfrm>");
        AppendBox({ place.x, place.top + 3.0 * scale, place.width, height });
        Lit(o, "</p:xfrm><a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/table\"><a:tbl>"
               "<a:tblPr firstRow=\"1\"><a:tableStyleId>");
        AppendTableStyleId(o, style);
        Lit(o, "</a:tableStyleId></a:tblPr><a:tblGrid>");
        for (size_t column = 0; column < columns; column++) {
            Lit(o, "<a:gridCol w=\"");
            AppendEmu(o, width);
            Lit(o, "\"/>");
        }
        Lit(o, "</a:tblGrid>");
        // The margins of a cell, the same for all: its borders and the header's fill are the table style's.
        std::string margins;
        Lit(margins, "</a:txBody><a:tcPr marL=\"");
        AppendEmu(margins, kCellPad * scale);
        Lit(margins, "\" marR=\"");
        AppendEmu(margins, kCellPad * scale);
        Lit(margins, "\" marT=\"");
        AppendEmu(margins, (kCellPad - kTable * kLineRise) * scale);
        Lit(margins, "\" marB=\"");
        AppendEmu(margins, (kCellPad - kTable * kLineRise) * scale);
        Lit(margins, "\"/></a:tc>");
        for (size_t row = 0; row < block.rows.size() && !Stopped(); row++) {
            Lit(o, "<a:tr h=\"");
            AppendEmu(o, heights[row] * stretch * scale);
            Lit(o, "\">");
            for (size_t column = 0; column < columns; column++) {
                Lit(o, "<a:tc><a:txBody><a:bodyPr/>");
                Para p;
                const int align = column < block.aligns.size() ? block.aligns[column] : -1;
                p.align = align == 0 ? 2 : align == 1 ? 3 : 0;
                p.pitch = line * scale;
                RunProps props = Base(kTable);
                props.bold = row == 0;
                Begin(p);
                empty = props;
                if (column < block.rows[row].size()) {
                    if (block.hasMath) WriteMathText(block.rows[row][column], props);
                    else WriteInline(block.rows[row][column], props);
                }
                End();
                o += margins;
            }
            Lit(o, "</a:tr>");
        }
        Lit(o, "</a:tbl></a:graphicData></a:graphic></p:graphicFrame>");
    });
}

// A display formula: Office Math in a box for PowerPoint, and its picture for others; its TeX where it has
// neither.
void SlideWriter::Impl::WriteFormulaBlock(const Block& block, const PlacedBlock& place) {
    std::string_view tex = block.text;
    while (!tex.empty() && tex.back() == '\n') tex.remove_suffix(1);
    const Box box{ place.x, place.top, place.width, place.bottom - place.top };
    const OmmlText drawing{ TextSize(kText * scale), colors.roles.text };
    std::string office;
    if (ommlBytes < kMaxOmmlBytes && !AppendOmml(office, tex, true, mathParse, &drawing)) office.clear();
    ommlBytes += office.size();
    const auto source = [&]() {
        WriteText(Kind::Text, box, 12.0 * scale, 0.0, 12.0 * scale, kNone, BoxStyle(), [&]() {
            Para p;
            p.pitch = kCode * kPitch * scale;
            RunProps props = Base(kCode);
            props.mono = true;
            Begin(p);
            WriteTextRun(tex, props);
            End();
        });
    };
    if (office.empty()) {
        source();
        return;
    }
    std::string& o = part->xml;
    const uint32_t id = nextId;
    Lit(o, "<mc:AlternateContent xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\">"
           "<mc:Choice xmlns:a14=\"http://schemas.microsoft.com/office/drawing/2010/main\" Requires=\"a14\">");
    WriteText(Kind::Text, box, 0.0, 0.0, 0.0, kNone, BoxStyle(), [&]() {
        Lit(o, "<a:p><a:pPr algn=\"ctr\"/><a14:m xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\">");
        o += office;
        Lit(o, "</a14:m></a:p>");
    });
    Lit(o, "</mc:Choice><mc:Fallback>");
    nextId = id;
    const MathFormula formula = MathFormula::Layout(tex, kText * kMathSize * scale, true, nullptr, box.width, false, box.height);
    std::string svg;
    uint32_t picture = kNoPicture;
    if (!formula.SourceFallback() && formula.EmitSvg(svg, colors.roles.text)) {
        // Its units are points.
        std::string size = " width=\"";
        RayoMd::Text::AppendFixed2(size, formula.Width() + 2.0 * formula.SvgOverhang());
        Lit(size, "pt\" height=\"");
        RayoMd::Text::AppendFixed2(size, formula.Ascent() + formula.Descent() + 2.0 * formula.SvgPad());
        Lit(size, "pt\"");
        svg.insert(4, size);
        picture = w.pictures.AddSvg(std::move(svg), true);
    }
    if (picture != kNoPicture) {
        const Picture& file = w.pictures.all[picture];
        const double fit = std::min(1.0, box.width / file.pointWidth);
        const double width = file.pointWidth * fit;
        const double height = file.pointHeight * fit;
        // The formula stands on the bottom of its place, the picture's edge below it.
        const double top = box.top + box.height + formula.SvgPad() * fit - height;
        WritePicture(picture, { box.x + (box.width - width) * 0.5, top, width, height }, tex, std::string_view());
    } else {
        source();
    }
    Lit(o, "</mc:Fallback></mc:AlternateContent>");
}

// The footnotes at the foot of the slide, under their rule, from placed[at] on.
void SlideWriter::Impl::WriteNotes(const std::vector<PlacedBlock>& placed, size_t at) {
    const PlacedBlock& first = placed[at];
    WriteRect({ first.x, first.top - 9.25 * scale, first.width / 3.0, 0.5 * scale }, colors.roles.rule);
    const double full = scale;
    scale *= kNoteTextFactor;
    const double rise = kText * scale * kLineRise;
    double bottom = first.bottom;
    for (size_t index = at; index < placed.size(); index++) {
        if (!placed[index].nested) bottom = placed[index].bottom;
    }
    int levels = 1;
    for (size_t index = at; index < placed.size(); index++) {
        if (!placed[index].nested) levels = std::max(levels, Levels(notes.notes[placed[index].block - blocks.size()], 0));
    }
    WriteText(Kind::Text, { first.x, first.top - rise, first.width, bottom - first.top + rise }, 0.0, 0.0, 0.0, kNone, ListStyle(kText, levels), [&]() {
        inlays.clear();
        for (size_t index = at; index < placed.size() && !Stopped(); index++) {
            if (placed[index].nested) continue;
            const size_t number = placed[index].block - blocks.size() + 1;
            const Block& note = notes.notes[number - 1];
            Hold(placed, index);
            gap = index == at ? 0.0 : 5.0 * full;
            Para p;
            p.pitch = kText * kPitch * scale;
            p.before = gap;
            Begin(p);
            WriteTextRun(std::to_string(number) + ". ", Base(kText));
            WriteInline(NoteBody(note, number), Base(kText));
            End();
            gap = 5.0 * scale;
            FlowBlocks(note.children, kListStep, 0);
        }
    });
    WriteInlays();
    scale = full;
}

// ---------------------------------------------------------------------------------------------
// Paragraphs of a box: `inset` in units from its text's left edge

void SlideWriter::Impl::FlowBlocks(const std::vector<Block>& list, double inset, int depth) {
    for (const Block& block : list) {
        if (Stopped()) return;
        FlowBlock(block, inset, depth);
    }
}

void SlideWriter::Impl::FlowBlock(const Block& block, double inset, int depth) {
    const int level = std::min(depth, 8);
    switch (block.type) {
    case BlockType::Heading: {
        static constexpr double kSizes[7] = { 0, 18, 16, 14, 13, 12, 11.5 };
        const double size = kSizes[std::clamp(block.level, 1, 6)];
        RunProps props = Base(size);
        props.bold = true;
        Para p;
        p.left = inset * scale;
        p.level = level;
        p.pitch = size * kPitch * scale;
        p.before = gap;
        Begin(p);
        if (block.hasMath) WriteMathText(block.text, props);
        else WriteTextRun(block.text, props);
        End();
        gap = 7.0 * scale;
        break;
    }
    case BlockType::Bullet:
    case BlockType::Numbered: FlowItem(block, inset, depth); break;
    case BlockType::Quote: {
        const unsigned alert = std::min<unsigned>(block.alert, 7);
        if (alert != 0) {
            RunProps props = Base(kText);
            props.bold = true;
            props.color = colors.roles.alertTitles[alert];
            Para p;
            p.left = (inset + 14.0) * scale;
            p.level = level;
            p.pitch = kText * kPitch * scale;
            p.before = gap;
            Begin(p);
            if (block.text.empty()) WriteTextRun(kAlertTitles[alert], props);
            else WriteRuns(block.text, props);
            End();
            gap = 0.0;
            if (block.text.empty() || CalloutHasBody(block)) FlowBlocks(block.children, inset + 14.0, depth);
        } else if (block.children.empty()) {
            FlowText(block.text, inset + 14.0, level, 0, 7.0);
        } else {
            FlowBlocks(block.children, inset + 14.0, depth);
        }
        break;
    }
    case BlockType::Code:
        if (block.codeLanguage != kMermaidCode || !FlowPictures(block, inset, level)) FlowCode(block, inset, level);
        break;
    case BlockType::MathBlock: {
        Para p;
        p.left = inset * scale;
        p.level = level;
        p.align = 2;
        p.pitch = kText * kPitch * scale;
        p.before = gap;
        Begin(p);
        WriteFormula(block.text, true, true, Base(kText));
        End();
        gap = 9.0 * scale;
        break;
    }
    case BlockType::Table:
        for (size_t row = 0; row < block.rows.size() && !Stopped(); row++) {
            Para p;
            p.left = inset * scale;
            p.level = level;
            p.pitch = kText * kPitch * scale;
            p.before = gap;
            Begin(p);
            RunProps props = Base(kText);
            props.bold = row == 0;
            for (size_t column = 0; column < block.rows[row].size(); column++) {
                if (column > 0) WriteTextRun(" | ", props);
                if (block.hasMath) WriteMathText(block.rows[row][column], props);
                else WriteInline(block.rows[row][column], props);
            }
            End();
            gap = 2.0 * scale;
        }
        gap = 9.0 * scale;
        break;
    case BlockType::Image:
        if (!FlowPictures(block, inset, level)) FlowImageText(block, inset, level, block.align);
        break;
    case BlockType::Paragraph: FlowText(block.text, inset, level, block.align, 5.0); break;
    default: break;
    }
}

// The images of `block`, or the diagram, where the layout drew them inside of an item or a quote: a blank line
// as high keeps their room in the text. False where it drew none: their text stands for them.
bool SlideWriter::Impl::FlowPictures(const Block& block, double inset, int level) {
    const bool diagram = block.type == BlockType::Code;
    const size_t count = diagram ? 1 : 1 + block.image->row.size();
    if (static_cast<size_t>(nestedEnd - nested) < count) return false;
    const size_t first = inlays.size();
    double top = nested->top;
    double bottom = nested->bottom;
    for (size_t index = 0; index < count; index++) {
        const PlacedBlock& place = nested[index];
        const ImageSource* const source = diagram ? nullptr : index == 0 ? block.image.get() : &block.image->row[index - 1];
        const uint32_t picture = Stopped() ? kNoPicture : diagram ? w.pictures.Diagram(CodeText(block, codeText)) : w.pictures.Show(*source, std::string_view());
        if (picture == kNoPicture) {
            inlays.resize(first);
            return false;
        }
        top = std::min<double>(top, place.top);
        bottom = std::max<double>(bottom, place.bottom);
        inlays.push_back({ picture, { place.x, place.top, place.width, place.bottom - place.top }, diagram || index == 0 ? block.text : source->alt,
            diagram ? std::string_view() : std::string_view(source->link) });
    }
    nested += count;
    Para p;
    p.left = inset * scale;
    p.level = level;
    p.pitch = bottom - top;
    p.before = gap;
    Begin(p);
    End();
    gap = 10.0 * scale;
    return true;
}

// Images that cannot be shown: their alt texts.
void SlideWriter::Impl::FlowImageText(const Block& block, double inset, int level, uint8_t align) {
    Para p;
    p.left = inset * scale;
    p.level = level;
    p.align = align;
    p.pitch = kText * kPitch * scale;
    p.before = gap;
    Begin(p);
    const auto item = [&](const ImageSource& source, const std::string& alt) {
        RunProps props = Base(kText);
        if (!source.link.empty()) SetLink(source.link, props);
        WriteTextRun(ImageFallbackText(source, alt), props);
    };
    item(*block.image, block.text);
    for (const ImageSource& image : block.image->row) {
        WriteTextRun(" \xC2\xB7 ", Base(kText));
        item(image, image.alt);
    }
    End();
    gap = 5.0 * scale;
}

void SlideWriter::Impl::FlowText(std::string_view text, double inset, int level, uint8_t align, double after) {
    Para p;
    p.left = inset * scale;
    p.level = level;
    p.align = align;
    p.pitch = kText * kPitch * scale;
    p.before = gap;
    Begin(p);
    WriteInline(text, Base(kText));
    End();
    gap = after * scale;
}

// A list item: its marker PowerPoint's own, but for a task's box and a number it would count otherwise.
void SlideWriter::Impl::FlowItem(const Block& block, double inset, int depth) {
    static constexpr char kBullets[3][4] = { "\xE2\x80\xA2", "\xE2\x97\xA6", "\xE2\x96\xAA" };   // • ◦ ▪
    const double at = inset + kListInset + block.level * kListStep;
    const int level = std::min(depth + block.level, 8);
    Para p;
    p.level = level;
    p.pitch = kText * kPitch * scale;
    p.before = gap;
    std::string marker;
    if (block.task != 0) {
        p.hanging = 13.0;
        marker = block.task == 2 ? "\xE2\x98\x91 " : "\xE2\x98\x90 ";   // ☑ ☐
    } else if (block.type == BlockType::Bullet) {
        p.hanging = kText * 0.75;
        p.bullet = kBullets[std::min(depth + block.level, 2)];
    } else {
        p.hanging = 8.0 + kDigit * static_cast<double>(std::to_string(block.number).size());
        const Counter counter = counters[level];
        if (counter.start == 1 && block.number == counter.next) p.number = 1;
        else if (block.number >= 1 && block.number <= 32767 && block.number != counter.start) p.number = block.number;
        else marker = std::to_string(block.number) + ". ";   // it would be counted on, or is no startAt
    }
    p.left = (at + p.hanging) * scale;
    p.hanging *= scale;
    Begin(p);
    if (p.number != 0) counters[level] = { p.number, static_cast<long long>(block.number) + 1 };
    if (!marker.empty()) WriteTextRun(marker, Base(kText));
    WriteInline(block.text, Base(kText));
    End();
    gap = 7.0 * scale;
    FlowBlocks(block.children, at, depth + block.level + 1);
}

void SlideWriter::Impl::FlowCode(const Block& block, double inset, int level) {
    Para line;
    line.left = (inset + 8.0) * scale;
    line.level = level;
    line.pitch = kCode * kPitch * scale;
    CodeLines(block, line);
    gap = 8.0 * scale;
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
    RunProps props = Base(kCode);
    props.mono = true;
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
    runsText.clear();
    out = &runsText;
    paragraphMath = false;
    empty = Base(kText);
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
                o.Lit("<a:buFont typeface=\"Arial\"/><a:buChar char=\"");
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

void SlideWriter::Impl::WriteProperties(const char* element, const RunProps& props) {
    const bool mono = props.mono && !own.mono;
    const bool colored = props.color != kNone && props.color != ownColor;
    const bool plain = !colored && props.highlight == kNone && !mono && props.link == 0;
    if (plain && props.size == own.size && props.bold == own.bold && !props.italic && !props.underline && !props.strike && props.script == 0) return;
    XmlTail o(*out);
    o.Byte('<');
    o.Bytes(element, std::char_traits<char>::length(element));
    if (props.size != own.size) {
        o.Lit(" sz=\"");
        o.Int(props.size);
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
    o.Lit("</");
    o.Bytes(element, std::char_traits<char>::length(element));
    o.Byte('>');
}

void SlideWriter::Impl::WriteBreak(const RunProps& props) {
    Lit(*out, "<a:br>");
    WriteProperties("a:rPr", props);
    Lit(*out, "</a:br>");
}

// A run of `text`; a tab as a space, as the PDF draws one, a line feed as a line break.
void SlideWriter::Impl::WriteTextRun(std::string_view text, const RunProps& props) {
    for (size_t from = 0; from < text.size();) {
        const size_t stop = std::min(RayoMd::Text::FindAny(text, from, '\t', '\n', '\r'), text.size());
        if (stop > from) {
            Lit(*out, "<a:r>");
            WriteProperties("a:rPr", props);
            Lit(*out, "<a:t>");
            AppendXmlText(*out, text.substr(from, stop - from));
            Lit(*out, "</a:t></a:r>");
        }
        if (stop < text.size()) {
            if (text[stop] == '\n') {
                WriteBreak(props);
            } else if (text[stop] == '\t') {
                Lit(*out, "<a:r>");
                WriteProperties("a:rPr", props);
                Lit(*out, "<a:t> </a:t></a:r>");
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
        WriteFormula(text, display, display && wholeText && runs.runs.size() == 1, base);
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
        props.highlight = colors.roles.codeFill;
        if (props.link == 0) props.color = Named(colors.roles.codeText);
    }
    if ((run.decor & kDecorMark) != 0) props.highlight = colors.roles.mark;
    WriteTextRun(text, props);
}

// Heading and cell text with formulas (Block::hasMath): plain text, formulas and note marks.
void SlideWriter::Impl::WriteMathText(std::string_view text, const RunProps& base) {
    ForEachMathTextSegment(text, [&](std::string_view segment, bool isMath) {
        if (!isMath) WriteTextRun(segment, base);
        else if (segment[0] == kNoteMark) WriteNoteNumber(NoteMarkNumber(segment), base);
        else WriteFormula(segment, false, false, base);
    });
}

// `alone`: a display formula with a paragraph of its own, which Office Math has an element for.
void SlideWriter::Impl::WriteFormula(std::string_view tex, bool display, bool alone, const RunProps& base) {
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
    RunProps props = base;
    props.mono = true;
    const char* const mark = display ? "$$" : "$";
    std::string source = mark;
    source += tex;
    source += mark;
    WriteTextRun(source, props);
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

SlideWriter::SlideWriter(const PdfOptions& options, const PdfOptions& pictureOptions, Deck& deck, const std::vector<Block>& blocks,
    const Footnotes& notes, const DeckGeometry& geometry)
    : pictures(pictureOptions), impl(new Impl(*this, options, deck, blocks, notes, geometry)) {}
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
