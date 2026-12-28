// SPDX-License-Identifier: Apache-2.0

#include "pptx.h"
#include "export_pieces.h"
#include "pptx_shapes.h"

#include "access_policy.h"
#include "font_names.h"
#include "highlight.h"
#include "inline_markdown.h"
#include "math_plain.h"
#include "../common/path.h"

#include <algorithm>
#include <memory>
#include <string_view>

// A PPTX's build: the deck laid out (LayOutDeck) and parsed again for its text, its slides
// (pptx_shapes.cpp), a master with its theme and two layouts for each look the slides have, the notes,
// the package's other parts and the ZIP. Contract: docs/development/native_pptx.md.

namespace TinyPdf::Internal {

using namespace Pptx;

namespace {

constexpr char kNamespaces[] =
    " xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\""
    " xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\""
    " xmlns:p=\"http://schemas.openxmlformats.org/presentationml/2006/main\">";
// The start of a part's shapes: the group they are in, and what follows a slide's or layout's.
constexpr char kTreeStart[] =
    "<p:spTree><p:nvGrpSpPr><p:cNvPr id=\"1\" name=\"\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr><a:xfrm>"
    "<a:off x=\"0\" y=\"0\"/><a:ext cx=\"0\" cy=\"0\"/><a:chOff x=\"0\" y=\"0\"/><a:chExt cx=\"0\" cy=\"0\"/></a:xfrm></p:grpSpPr>";
constexpr char kMasterColors[] = "<p:clrMapOvr><a:masterClrMapping/></p:clrMapOvr>";
constexpr size_t kMaxEntries = 65000;
constexpr char kTextFont[] = "Arial";

// The numbers of a part's name: "slide12.xml".
std::string Numbered(const char* before, size_t number, const char* after) {
    std::string name = before;
    AppendUnsigned(name, number);
    name += after;
    return name;
}

void AppendSolid(std::string& s, uint32_t rgb) {
    Lit(s, "<a:solidFill><a:srgbClr val=\"");
    AppendHexColor(s, rgb);
    Lit(s, "\"/></a:solidFill>");
}

// A slide's ground, of one colour or, `halves` 1, gaia's two halves.
struct Ground {
    uint32_t color = 0xFFFFFF;
    uint32_t halves = 0;
    uint32_t gradient[2] = {};
};
Ground GroundOf(const DeckColors& colors) {
    return { colors.background, colors.hasGradient, { colors.gradient[0], colors.gradient[1] } };
}

void AppendBackground(std::string& s, const Ground& ground) {
    Lit(s, "<p:bg><p:bgPr>");
    if (ground.halves != 0) {
        const std::pair<const char*, uint32_t> stops[] = { { "0", ground.color }, { "49900", ground.gradient[0] }, { "50000", ground.color },
            { "100000", ground.gradient[1] } };
        Lit(s, "<a:gradFill rotWithShape=\"1\"><a:gsLst>");
        for (const auto& [place, rgb] : stops) {
            Lit(s, "<a:gs pos=\"");
            s += place;
            Lit(s, "\"><a:srgbClr val=\"");
            AppendHexColor(s, rgb);
            Lit(s, "\"/></a:gs>");
        }
        Lit(s, "</a:gsLst><a:lin ang=\"2700000\" scaled=\"0\"/></a:gradFill>");
    } else {
        AppendSolid(s, ground.color);
    }
    Lit(s, "<a:effectLst/></p:bgPr></p:bg>");
}

// A placeholder of a master or layout: `type` and `extra` its attributes, `text` what it shows there.
void AppendPlaceholder(std::string& s, int id, const char* name, const char* placeholder, const SlideRect& box, const char* paragraph) {
    Lit(s, "<p:sp><p:nvSpPr><p:cNvPr id=\"");
    AppendUnsigned(s, static_cast<uint64_t>(id));
    Lit(s, "\" name=\"");
    s += name;
    Lit(s, "\"/><p:cNvSpPr><a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph ");
    s += placeholder;
    Lit(s, "/></p:nvPr></p:nvSpPr><p:spPr><a:xfrm><a:off x=\"");
    AppendEmu(s, box.x);
    Lit(s, "\" y=\"");
    AppendEmu(s, box.top);
    Lit(s, "\"/><a:ext cx=\"");
    AppendEmu(s, std::max(box.width, 1.0));
    Lit(s, "\" cy=\"");
    AppendEmu(s, std::max(box.height, 1.0));
    Lit(s, "\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></p:spPr><p:txBody><a:bodyPr wrap=\"square\" lIns=\"0\" tIns=\"0\" "
           "rIns=\"0\" bIns=\"0\" rtlCol=\"0\" anchor=\"t\"><a:normAutofit/></a:bodyPr><a:lstStyle/>");
    s += paragraph;
    Lit(s, "</p:txBody></p:sp>");
}

// Where a look has the parts of a slide: all that its layouts are made of.
struct LookPlaces {
    SlideRect title;
    SlideRect body;
    SlideRect number;
};

// A look of the deck as a master has it: its colours, and the parts of a slide in it. All that the master and the
// theme are made of but for their number, the language and the font.
struct Look {
    LookPlaces places;
    double titleSize = 0.0;      // points, as the space added to each letter
    double titleLetters = 0.0;
    double bodySize = 0.0;
    double bodyLetters = 0.0;
    Colors roles = kStyleColors;
    uint32_t titleColor = 0;
    Ground ground;
    uint8_t bold = 0;            // titles are
    uint8_t align = 1;
    DeckLook look = DeckLook::Normal;
    uint8_t unused = 0;
};
static_assert(std::has_unique_object_representations_v<Colors> && std::has_unique_object_representations_v<Ground> &&
    sizeof(LookPlaces) == 12 * sizeof(double) &&
    sizeof(Look) == sizeof(LookPlaces) + 4 * sizeof(double) + sizeof(Colors) + 4 + sizeof(Ground) + 4);   // no padding (SameInputs)

Look MakeLook(const Deck& deck, DeckLook of, const PdfOptions& options) {
    Look look;
    Slide plain;
    plain.look = of;
    look.look = of;
    const DeckColors colors = ColorsOf(deck, plain, options);
    look.roles = colors.roles;
    look.titleColor = colors.title;
    look.ground = GroundOf(colors);
    const SlideFrame frame = FrameOf(deck, plain, colors);
    look.titleSize = frame.title * deck.pixel;
    look.titleLetters = frame.style->headingLetters[0] * deck.pixel;
    look.bodySize = frame.style->text * deck.pixel;
    look.bodyLetters = frame.style->letters * deck.pixel;
    look.bold = frame.boldTitle;
    look.align = frame.align;
    const SlideRect& main = frame.main;
    LookPlaces& places = look.places;
    // Within the slide also where the deck's pixels are large (`canvasWidth`).
    places.title = { main.x, main.top, main.width, std::min(frame.titleLine * deck.pixel, main.height * 0.4) };
    const double below = std::min(places.title.height + frame.style->headingBelow[0] * deck.pixel, main.height * 0.6);
    places.body = { main.x, main.top + below, main.width, main.height - below };
    const double width = std::min(120.0 * deck.pixel, deck.width * 0.25);
    const double height = std::min(32.0 * deck.pixel, deck.height * 0.1);
    places.number = { std::max(deck.width - width - 30.0 * deck.pixel, 0.0), std::max(deck.height - height - 21.0 * deck.pixel, 0.0), width, height };
    return look;
}

constexpr char kTitleText[] = "<a:p><a:r><a:rPr lang=\"en-US\"/><a:t>Click to edit Master title style</a:t></a:r></a:p>";
constexpr char kBodyText[] = "<a:p><a:pPr lvl=\"0\"/><a:r><a:rPr lang=\"en-US\"/><a:t>Click to edit Master text styles</a:t></a:r></a:p>";
constexpr char kNumberText[] =
    "<a:p><a:fld id=\"{B6F15528-21DE-4FAA-801E-634DDDAF4B2B}\" type=\"slidenum\"><a:rPr lang=\"en-US\"/><a:t>\xE2\x80\xB9#\xE2\x80\xBA</a:t></a:fld>"
    "<a:endParaRPr lang=\"en-US\"/></a:p>";

void AppendPlaceholders(std::string& s, const LookPlaces& look, bool content) {
    int id = 2;
    if (content) {
        AppendPlaceholder(s, id++, "Title 1", "type=\"title\"", look.title, kTitleText);
        AppendPlaceholder(s, id++, "Content 2", "idx=\"1\"", look.body, kBodyText);
    }
    AppendPlaceholder(s, id, "Slide Number 3", "type=\"sldNum\" sz=\"quarter\" idx=\"12\"", look.number, kNumberText);
}

// A level of a text style: `size` in points, `color` a colour of the theme.
void AppendLevel(std::string& s, const char* element, double size, double letters, bool bold, const char* color, const char* font, int align, const std::string& lang) {
    s += '<';
    s += element;
    Lit(s, " marL=\"0\" indent=\"0\"");
    if (align == 2) Lit(s, " algn=\"ctr\"");
    Lit(s, "><a:buNone/><a:defRPr");
    if (!lang.empty()) {
        Lit(s, " lang=\"");
        AppendXmlText(s, lang, true);
        s += '"';
    }
    Lit(s, " sz=\"");
    AppendUnsigned(s, static_cast<uint64_t>(TextSize(size)));
    if (letters > 0.0) {
        Lit(s, "\" spc=\"");
        AppendUnsigned(s, static_cast<uint64_t>(letters * 100.0 + 0.5));
    }
    Lit(s, "\" b=\"");
    s += bold ? '1' : '0';
    Lit(s, "\"><a:solidFill><a:schemeClr val=\"");
    s += color;
    Lit(s, "\"/></a:solidFill><a:latin typeface=\"");
    s += font;
    Lit(s, "-lt\"/><a:ea typeface=\"");
    s += font;
    Lit(s, "-ea\"/><a:cs typeface=\"");
    s += font;
    Lit(s, "-cs\"/></a:defRPr></");
    s += element;
    s += '>';
}

// The nine levels of a text style, alike but for their elements' digit.
void AppendLevels(std::string& s, double size, double letters, int align, const std::string& lang) {
    std::string level;
    AppendLevel(level, "a:lvl1pPr", size, letters, false, "tx1", "+mn", align, lang);
    const size_t open = 6;                      // the digit in "<a:lvl1pPr"
    const size_t close = level.size() - 5;      // and in "</a:lvl1pPr>"
    for (char digit = '1'; digit <= '9'; digit++) {
        level[open] = level[close] = digit;
        s += level;
    }
}

// The start of a part of about `room` bytes.
void PartStart(std::string& s, size_t room) {
    s.reserve(room);
    s += kXmlHead;
}

constexpr char kColorMap[] =
    "<p:clrMap bg1=\"lt1\" tx1=\"dk1\" bg2=\"lt2\" tx2=\"dk2\" accent1=\"accent1\" accent2=\"accent2\" accent3=\"accent3\" accent4=\"accent4\" "
    "accent5=\"accent5\" accent6=\"accent6\" hlink=\"hlink\" folHlink=\"folHlink\"/>";

void Master(std::string& s, const Look& look, size_t index, const std::string& lang) {
    PartStart(s, 7600);
    Lit(s, "<p:sldMaster");
    s += kNamespaces;
    Lit(s, "<p:cSld>");
    AppendBackground(s, look.ground);
    s += kTreeStart;
    AppendPlaceholder(s, 2, "Title 1", "type=\"title\"", look.places.title, kTitleText);
    AppendPlaceholder(s, 3, "Text 2", "type=\"body\" idx=\"1\"", look.places.body, kBodyText);
    AppendPlaceholder(s, 4, "Slide Number 3", "type=\"sldNum\" sz=\"quarter\" idx=\"4\"", look.places.number, kNumberText);
    Lit(s, "</p:spTree></p:cSld>");
    s += kColorMap;
    Lit(s, "<p:sldLayoutIdLst>");
    for (int layout = 0; layout < 2; layout++) {
        Lit(s, "<p:sldLayoutId id=\"");
        AppendUnsigned(s, uint64_t{ 2147483649u } + index * 3 + static_cast<uint64_t>(layout));
        Lit(s, "\" r:id=\"rIdLayout");
        AppendUnsigned(s, static_cast<uint64_t>(layout) + 1);
        Lit(s, "\"/>");
    }
    Lit(s, "</p:sldLayoutIdLst><p:txStyles><p:titleStyle>");
    AppendLevel(s, "a:lvl1pPr", look.titleSize, look.titleLetters, look.bold != 0, "tx2", "+mj", look.align, lang);
    Lit(s, "</p:titleStyle><p:bodyStyle>");
    AppendLevels(s, look.bodySize, look.bodyLetters, look.align, lang);
    Lit(s, "</p:bodyStyle><p:otherStyle>");
    AppendLevels(s, look.bodySize, 0.0, 1, lang);
    Lit(s, "</p:otherStyle></p:txStyles></p:sldMaster>");
}

void LayoutPart(std::string& s, const LookPlaces& look, bool content) {
    PartStart(s, 2800);
    Lit(s, "<p:sldLayout");
    s += kNamespaces;
    s.pop_back();
    if (content) Lit(s, " type=\"obj\" preserve=\"1\"><p:cSld name=\"Title and Content\">");
    else Lit(s, " type=\"blank\" preserve=\"1\"><p:cSld name=\"Blank\">");
    s += kTreeStart;
    AppendPlaceholders(s, look, content);
    Lit(s, "</p:spTree></p:cSld>");
    s += kMasterColors;
    Lit(s, "</p:sldLayout>");
}

// A theme: the look's colours, its font for headings and text, and Office's plain fills, lines and effects.
void Theme(std::string& s, const Look& look, const std::string& font, const char* name) {
    PartStart(s, 2400);
    Lit(s, "<a:theme xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" name=\"");
    s += name;
    Lit(s, "\"><a:themeElements><a:clrScheme name=\"");
    s += name;
    Lit(s, "\">");
    const Colors& c = look.roles;
    const uint32_t values[12] = { c.text, look.ground.color, look.titleColor, c.codeTile, c.link, c.alerts[2], c.alerts[3], c.alerts[4], c.alerts[5],
        c.alerts[6], c.link, c.link };
    static constexpr char kNames[12][9] = { "dk1", "lt1", "dk2", "lt2", "accent1", "accent2", "accent3", "accent4", "accent5", "accent6", "hlink", "folHlink" };
    for (int index = 0; index < 12; index++) {
        Lit(s, "<a:");
        s += kNames[index];
        Lit(s, "><a:srgbClr val=\"");
        AppendHexColor(s, values[index]);
        Lit(s, "\"/></a:");
        s += kNames[index];
        s += '>';
    }
    Lit(s, "</a:clrScheme><a:fontScheme name=\"");
    s += name;
    Lit(s, "\">");
    for (const char* element : { "a:majorFont", "a:minorFont" }) {
        s += '<';
        s += element;
        Lit(s, "><a:latin typeface=\"");
        AppendXmlText(s, font, true);
        Lit(s, "\"/><a:ea typeface=\"\"/><a:cs typeface=\"\"/></");
        s += element;
        s += '>';
    }
    Lit(s, "</a:fontScheme><a:fmtScheme name=\"Office\"><a:fillStyleLst>");
    for (int fill = 0; fill < 3; fill++) Lit(s, "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>");
    Lit(s, "</a:fillStyleLst><a:lnStyleLst>");
    for (const char* width : { "6350", "12700", "19050" }) {
        Lit(s, "<a:ln w=\"");
        s += width;
        Lit(s, "\" cap=\"flat\" cmpd=\"sng\" algn=\"ctr\"><a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill><a:prstDash val=\"solid\"/>"
               "<a:miter lim=\"800000\"/></a:ln>");
    }
    Lit(s, "</a:lnStyleLst><a:effectStyleLst>");
    for (int effect = 0; effect < 3; effect++) Lit(s, "<a:effectStyle><a:effectLst/></a:effectStyle>");
    Lit(s, "</a:effectStyleLst><a:bgFillStyleLst>");
    for (int fill = 0; fill < 3; fill++) Lit(s, "<a:solidFill><a:schemeClr val=\"phClr\"/></a:solidFill>");
    Lit(s, "</a:bgFillStyleLst></a:fmtScheme></a:themeElements></a:theme>");
}

// The notes' master: the slide's picture, of a slide's width to its height, over its notes.
void NotesMaster(std::string& s, double slideWidth, double slideHeight) {
    PartStart(s, 4000);
    Lit(s, "<p:notesMaster");
    s += kNamespaces;
    Lit(s, "<p:cSld>");
    AppendBackground(s, Ground());
    s += kTreeStart;
    // On a page of 540 by 720 points.
    const double width = std::min(432.0, 243.0 * slideWidth / slideHeight);
    const double height = width * slideHeight / slideWidth;
    Lit(s, "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Slide Image 1\"/><p:cNvSpPr><a:spLocks noGrp=\"1\" noRot=\"1\" noChangeAspect=\"1\"/></p:cNvSpPr>"
           "<p:nvPr><p:ph type=\"sldImg\" idx=\"2\"/></p:nvPr></p:nvSpPr><p:spPr><a:xfrm><a:off x=\"");
    AppendEmu(s, (540.0 - width) * 0.5);
    Lit(s, "\" y=\"");
    AppendEmu(s, 72.0);
    Lit(s, "\"/><a:ext cx=\"");
    AppendEmu(s, width);
    Lit(s, "\" cy=\"");
    AppendEmu(s, height);
    Lit(s, "\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom><a:noFill/></p:spPr></p:sp>");
    AppendPlaceholder(s, 3, "Notes 2", "type=\"body\" sz=\"quarter\" idx=\"3\"", { 54.0, 346.0, 432.0, 300.0 }, kBodyText);
    Lit(s, "</p:spTree></p:cSld>");
    s += kColorMap;
    Lit(s, "<p:notesStyle>");
    AppendLevels(s, 12.0, 0.0, 1, std::string());
    Lit(s, "</p:notesStyle></p:notesMaster>");
}

// A slide's notes, a paragraph a line.
PackageEntry NotesSlide(std::string name, const std::string& notes, bool whole) {
    PartWriter part(std::move(name), whole);
    std::string& s = part.Text();
    part.Known(KnownPart::PptxNotes, [&s] {
        s += kXmlHead;
        Lit(s, "<p:notes");
        s += kNamespaces;
        Lit(s, "<p:cSld>");
        s += kTreeStart;
        Lit(s, "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Slide Image 1\"/><p:cNvSpPr><a:spLocks noGrp=\"1\" noRot=\"1\" noChangeAspect=\"1\"/></p:cNvSpPr>"
               "<p:nvPr><p:ph type=\"sldImg\"/></p:nvPr></p:nvSpPr><p:spPr/></p:sp><p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Notes 2\"/><p:cNvSpPr>"
               "<a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"body\" sz=\"quarter\" idx=\"1\"/></p:nvPr></p:nvSpPr><p:spPr/><p:txBody><a:bodyPr/>"
               "<a:lstStyle/>");
    });
    for (size_t at = 0; at <= notes.size();) {
        const size_t end = std::min(notes.find('\n', at), notes.size());
        std::string_view line = std::string_view(notes).substr(at, end - at);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (HasText(std::string(line))) {
            Lit(s, "<a:p><a:r><a:rPr lang=\"en-US\"/><a:t>");
            AppendXmlText(s, line);
            Lit(s, "</a:t></a:r></a:p>");
        } else {
            Lit(s, "<a:p/>");
        }
        at = end + 1;
    }
    part.KnownEnd(KnownPart::PptxNotesEnd, [&s] {
        Lit(s, "</p:txBody></p:sp></p:spTree></p:cSld>");
        s += kMasterColors;
        Lit(s, "</p:notes>");
    });
    return part.Take();
}

// Whether a deck's slides are the default ones, 16:9.
bool WideSlides(const Deck& deck) {
    return deck.width == Deck().width && deck.height == Deck().height;
}

PackageEntry Presentation(const Deck& deck, size_t looks, bool notes, const std::string& lang, bool whole) {
    PartWriter part("ppt/presentation.xml", whole);
    std::string& s = part.Text();
    const auto masters = [&s](size_t count) {
        s += kXmlHead;
        Lit(s, "<p:presentation");
        s += kNamespaces;
        s.pop_back();
        Lit(s, " saveSubsetFonts=\"1\"><p:sldMasterIdLst>");
        for (size_t look = 0; look < count; look++) {
            Lit(s, "<p:sldMasterId id=\"");
            AppendUnsigned(s, uint64_t{ 2147483648u } + look * 3);
            Lit(s, "\" r:id=\"rIdMaster");
            AppendUnsigned(s, look + 1);
            Lit(s, "\"/>");
        }
        Lit(s, "</p:sldMasterIdLst>");
    };
    if (looks == 1) part.Known(KnownPart::PptxPresentation, [&] { masters(1); });
    else masters(looks);
    if (notes) Lit(s, "<p:notesMasterIdLst><p:notesMasterId r:id=\"rIdNotesMaster\"/></p:notesMasterIdLst>");
    Lit(s, "<p:sldIdLst>");
    for (size_t slide = 0; slide < deck.slides.size(); slide++) {
        Lit(s, "<p:sldId id=\"");
        AppendUnsigned(s, 256 + slide);
        Lit(s, "\" r:id=\"rIdSlide");
        AppendUnsigned(s, slide + 1);
        Lit(s, "\"/>");
    }
    const auto end = [&] {
        Lit(s, "</p:sldIdLst><p:sldSz cx=\"");
        AppendEmu(s, deck.width);
        Lit(s, "\" cy=\"");
        AppendEmu(s, deck.height);
        Lit(s, "\"/><p:notesSz cx=\"6858000\" cy=\"9144000\"/><p:defaultTextStyle>");
        AppendLevels(s, 18.0, 0.0, 1, lang);
        Lit(s, "</p:defaultTextStyle></p:presentation>");
    };
    if (WideSlides(deck) && lang.empty()) part.KnownEnd(KnownPart::PptxPresentationEnd, end);
    else end();
    return part.Take();
}

// The styles of the slides' tables: their borders, the first row's fill, the stripes.
std::string TableStyles(const std::vector<TableStyle>& styles) {
    std::string s = kXmlHead;
    const auto border = [&s](const char* side, long long width, uint32_t rgb) {
        s += '<';
        s += side;
        Lit(s, "><a:ln w=\"");
        AppendUnsigned(s, static_cast<uint64_t>(width));
        Lit(s, "\">");
        AppendSolid(s, rgb);
        Lit(s, "</a:ln></");
        s += side;
        s += '>';
    };
    const auto fill = [&s](uint32_t rgb) {
        Lit(s, "<a:fill>");
        AppendSolid(s, rgb);
        Lit(s, "</a:fill>");
    };
    Lit(s, "<a:tblStyleLst xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" def=\"");
    AppendTableStyleId(s, 0);
    Lit(s, "\">");
    for (size_t index = 0; index < styles.size(); index++) {
        const TableStyle& style = styles[index];
        Lit(s, "<a:tblStyle styleId=\"");
        AppendTableStyleId(s, index);
        Lit(s, "\" styleName=\"RayoMD ");
        AppendUnsigned(s, index + 1);
        Lit(s, "\"><a:wholeTbl><a:tcStyle><a:tcBdr>");
        for (const char* side : { "a:left", "a:right", "a:top", "a:bottom", "a:insideH", "a:insideV" }) {
            const std::string_view name(side + 2);
            if (style.grid || name == "insideH" || (name == "bottom" && style.lastLine)) border(side, style.line, style.border);
        }
        Lit(s, "</a:tcBdr></a:tcStyle></a:wholeTbl>");
        if (style.stripe != kNoFill) {
            const char* const band = style.stripes == 1 ? "a:band1H>" : "a:band2H>";
            s += '<';
            s += band;
            Lit(s, "<a:tcStyle><a:tcBdr/>");
            fill(style.stripe);
            Lit(s, "</a:tcStyle></");
            s += band;
        }
        if (style.header != kNoFill || !style.grid) {
            Lit(s, "<a:firstRow><a:tcStyle><a:tcBdr>");
            if (!style.grid) border("a:bottom", style.headLine, style.border);
            Lit(s, "</a:tcBdr>");
            if (style.header != kNoFill) fill(style.header);
            Lit(s, "</a:tcStyle></a:firstRow>");
        }
        Lit(s, "</a:tblStyle>");
    }
    Lit(s, "</a:tblStyleLst>");
    return s;
}

PackageEntry PresentationRelationships(size_t slides, size_t looks, bool notes, bool tables, bool whole) {
    PartWriter part("ppt/_rels/presentation.xml.rels", whole);
    std::string& s = part.Text();
    const auto masters = [&s](size_t count) {
        s += kRelationshipsStart;
        for (size_t look = 1; look <= count; look++) {
            AppendRelationship(s, Numbered("rIdMaster", look, "").c_str(), "slideMaster", Numbered("slideMasters/slideMaster", look, ".xml").c_str());
        }
    };
    if (looks == 1) part.Known(KnownPart::PptxPresentationLinks, [&] { masters(1); });
    else masters(looks);
    for (size_t slide = 1; slide <= slides; slide++) {
        AppendRelationship(s, Numbered("rIdSlide", slide, "").c_str(), "slide", Numbered("slides/slide", slide, ".xml").c_str());
    }
    if (notes) AppendRelationship(s, "rIdNotesMaster", "notesMaster", "notesMasters/notesMaster1.xml");
    part.KnownEnd(tables ? KnownPart::PptxPresentationLinksTables : KnownPart::PptxPresentationLinksEnd, [&s, tables] {
        AppendRelationship(s, "rIdProperties", "presProps", "presProps.xml");
        if (tables) AppendRelationship(s, "rIdTables", "tableStyles", "tableStyles.xml");
        AppendRelationship(s, "rIdTheme", "theme", "theme/theme1.xml");
        Lit(s, "</Relationships>");
    });
    return part.Take();
}

PackageEntry ContentTypes(const Deck& deck, const std::vector<Picture>& pictures, size_t looks, const std::vector<bool>& noted, bool notes, bool tables,
    bool whole) {
    PartWriter types("[Content_Types].xml", whole);
    std::string& s = types.Text();
    types.Known(KnownPart::PptxTypes, [&s] {
        s += kXmlHead;
        Lit(s, "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
               "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
               "<Default Extension=\"xml\" ContentType=\"application/xml\"/>");
    });
    for (const char* extension : { "png", "jpg", "gif", "svg" }) {
        const auto file = std::find_if(pictures.begin(), pictures.end(),
            [extension](const Picture& picture) { return std::string_view(picture.extension) == extension; });
        if (file == pictures.end()) continue;
        Lit(s, "<Default Extension=\"");
        s += extension;
        Lit(s, "\" ContentType=\"");
        s += file->type;
        Lit(s, "\"/>");
    }
    const auto part = [&s](const std::string& name, const char* type) {
        Lit(s, "<Override PartName=\"/");
        s += name;
        Lit(s, "\" ContentType=\"application/vnd.openxmlformats-");
        s += type;
        Lit(s, "+xml\"/>");
    };
    types.Known(KnownPart::PptxTypesStart, [&part] {
        part("ppt/presentation.xml", "officedocument.presentationml.presentation.main");
        part("ppt/presProps.xml", "officedocument.presentationml.presProps");
    });
    if (tables) part("ppt/tableStyles.xml", "officedocument.presentationml.tableStyles");
    const auto parts = [&part](size_t count) {
        for (size_t look = 1; look <= count; look++) {
            part(Numbered("ppt/slideMasters/slideMaster", look, ".xml"), "officedocument.presentationml.slideMaster");
            part(Numbered("ppt/slideLayouts/slideLayout", look * 2 - 1, ".xml"), "officedocument.presentationml.slideLayout");
            part(Numbered("ppt/slideLayouts/slideLayout", look * 2, ".xml"), "officedocument.presentationml.slideLayout");
        }
        part("ppt/theme/theme1.xml", "officedocument.theme");
    };
    if (looks == 1) types.Known(KnownPart::PptxTypesLook, [&] { parts(1); });
    else parts(looks);
    for (size_t theme = 2; theme <= looks + notes; theme++) part(Numbered("ppt/theme/theme", theme, ".xml"), "officedocument.theme");
    for (size_t slide = 0; slide < deck.slides.size(); slide++) {
        part(Numbered("ppt/slides/slide", slide + 1, ".xml"), "officedocument.presentationml.slide");
        if (noted[slide]) part(Numbered("ppt/notesSlides/notesSlide", slide + 1, ".xml"), "officedocument.presentationml.notesSlide");
    }
    if (notes) part("ppt/notesMasters/notesMaster1.xml", "officedocument.presentationml.notesMaster");
    types.KnownEnd(KnownPart::PptxTypesEnd, [&] {
        part("docProps/core.xml", "package.core-properties");
        part("docProps/app.xml", "officedocument.extended-properties");
        Lit(s, "</Types>");
    });
    return types.Take();
}

// The parts of look `index`, whose text is set in `font`: its master, its two layouts and its theme. `plain`: the
// default options' look.
void AppendLook(std::vector<PackageEntry>& entries, const Look& look, size_t index, const Look& plain, const std::string& font, const std::string& lang,
    bool whole) {
    const bool first = index == 0;   // the numbers in the table's texts
    const auto add = [&](std::string name, KnownPart known, bool isKnown, const auto& write) {
        PartWriter part(std::move(name), whole, true);
        if (isKnown) part.KnownEnd(known, [&] { write(part.Text()); });
        else write(part.Text());
        entries.push_back(part.Take());
    };
    const bool usual = SameInputs(look, plain);
    add(Numbered("ppt/slideMasters/slideMaster", index + 1, ".xml"), KnownPart::PptxMaster, first && usual && lang.empty(),
        [&](std::string& s) { Master(s, look, index, lang); });
    add(Numbered("ppt/slideMasters/_rels/slideMaster", index + 1, ".xml.rels"), KnownPart::PptxMasterLinks, first, [&](std::string& s) {
        s += kRelationshipsStart;
        AppendRelationship(s, "rIdLayout1", "slideLayout", Numbered("../slideLayouts/slideLayout", index * 2 + 1, ".xml").c_str());
        AppendRelationship(s, "rIdLayout2", "slideLayout", Numbered("../slideLayouts/slideLayout", index * 2 + 2, ".xml").c_str());
        AppendRelationship(s, "rIdTheme", "theme", Numbered("../theme/theme", index + 1, ".xml").c_str());
        Lit(s, "</Relationships>");
    });
    for (size_t layout = 1; layout <= 2; layout++) {
        add(Numbered("ppt/slideLayouts/slideLayout", index * 2 + layout, ".xml"), layout == 1 ? KnownPart::PptxLayoutContent : KnownPart::PptxLayoutBlank,
            SameInputs(look.places, plain.places), [&](std::string& s) { LayoutPart(s, look.places, layout == 1); });
        add(Numbered("ppt/slideLayouts/_rels/slideLayout", index * 2 + layout, ".xml.rels"), KnownPart::PptxLayoutLinks, first, [&](std::string& s) {
            s += kRelationshipsStart;
            AppendRelationship(s, "rId1", "slideMaster", Numbered("../slideMasters/slideMaster", index + 1, ".xml").c_str());
            Lit(s, "</Relationships>");
        });
    }
    const char* const name = look.look == DeckLook::Normal ? "RayoMD" : look.look == DeckLook::Invert ? "RayoMD Inverted" : "RayoMD Gaia";
    add(Numbered("ppt/theme/theme", index + 1, ".xml"), KnownPart::PptxTheme, usual && font == kTextFont,
        [&](std::string& s) { Theme(s, look, font, name); });
}

// The notes' master and its theme, after those of `looks` looks.
void AppendNotesMaster(std::vector<PackageEntry>& entries, const Deck& deck, size_t looks, const std::string& font, bool whole) {
    PartWriter master("ppt/notesMasters/notesMaster1.xml", whole, true);
    if (WideSlides(deck)) master.KnownEnd(KnownPart::PptxNotesMaster, [&] { NotesMaster(master.Text(), deck.width, deck.height); });
    else NotesMaster(master.Text(), deck.width, deck.height);
    entries.push_back(master.Take());
    PartWriter links("ppt/notesMasters/_rels/notesMaster1.xml.rels", whole, true);
    const auto write = [&links](size_t theme) {
        links.Text() += kRelationshipsStart;
        AppendRelationship(links.Text(), "rId1", "theme", Numbered("../theme/theme", theme, ".xml").c_str());
        Lit(links.Text(), "</Relationships>");
    };
    if (looks == 1) links.KnownEnd(KnownPart::PptxNotesMasterLinks, [&] { write(2); });
    else write(looks + 1);
    entries.push_back(links.Take());
    PartWriter theme(Numbered("ppt/theme/theme", looks + 1, ".xml"), whole, true);
    const Look plain;
    if (font == kTextFont) theme.KnownEnd(KnownPart::PptxNotesTheme, [&] { Theme(theme.Text(), plain, kTextFont, "RayoMD Notes"); });
    else Theme(theme.Text(), plain, font, "RayoMD Notes");
    entries.push_back(theme.Take());
}

// The relationships of a slide on layout `layout` (counted from 1): `xml` those of its links and pictures, then its layout,
// then its notes, `notesFile`, empty for none.
PackageEntry SlideRelationships(std::string name, const std::string& xml, size_t layout, const std::string& notesFile, bool whole) {
    PartWriter part(std::move(name), whole);
    std::string& s = part.Text();
    const auto write = [&] {
        s += kRelationshipsStart;
        s += xml;
        AppendRelationship(s, "rIdLayout", "slideLayout", Numbered("../slideLayouts/slideLayout", layout, ".xml").c_str());
        if (!notesFile.empty()) AppendRelationship(s, "rIdNotes", "notesSlide", ("../notesSlides/" + notesFile).c_str());
        Lit(s, "</Relationships>");
    };
    if (xml.empty() && notesFile.empty() && layout <= 2) {
        part.KnownEnd(layout == 1 ? KnownPart::PptxSlideContent : KnownPart::PptxSlideBlank, write);
    } else {
        write();
    }
    return part.Take();
}

} // namespace

size_t Pptx::BeginSlide(std::string& xml, const DeckColors& colors, uint32_t masterBackground) {
    xml = kXmlHead;
    Lit(xml, "<p:sld");
    xml += kNamespaces;
    Lit(xml, "<p:cSld>");
    if (colors.background != masterBackground) AppendBackground(xml, GroundOf(colors));
    // As kTreeStart, whose place and size of nothing a reader takes by itself.
    Lit(xml, "<p:spTree><p:nvGrpSpPr><p:cNvPr id=\"1\" name=\"\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr/>");
    return colors.background == masterBackground ? xml.size() : 0;
}

BuildResult BuildPptxEntries(const std::string& markdown, const PdfOptions& options, std::vector<PackageEntry>& entries,
    PackAhead* ahead, EntriesFor use) {
    entries.clear();
    if (markdown.size() > (size_t(128) << 20)) return { BuildError::SourceTooLarge };
    const auto own = std::make_unique<PdfOptions>(options);
    if (own->slides == SlideSyntax::Auto || own->slides == SlideSyntax::Off) own->slides = SlideSyntax::On;
    const auto deck = std::make_unique<Deck>();
    DeckGeometry geometry;
    geometry.plainMath = &AppendPlainMath;
    BuildResult result = LayOutDeck(markdown, *own, *deck, geometry);
    if (!result.Ok()) return result;

    // Status symbols as written, also in the text's inline Markdown: PowerPoint's fonts have them.
    const KeepSymbolsScope symbols(true);
    const SlideTextScope slideText;
    const std::vector<Block>& blocks = geometry.blocks;
    const Footnotes& notes = geometry.notes;
    std::string first;   // PdfOptions::failedImage as the layout left it: the writer begins anew
    if (own->failedImage != nullptr) first.swap(*own->failedImage);
    SlideWriter writer(*own, *deck, blocks, notes, geometry);
    writer.pictures.keepFiles = use == EntriesFor::Filing;
    if (options.diagrams) {
        // Each in the colours of its slide.
        std::vector<std::pair<const Block*, PdfTheme::Palette>> diagrams;
        for (const Slide& slide : deck->slides) {
            const auto note = [&](const Block& block) {
                if (block.type != BlockType::Code || block.codeLanguage != kMermaidCode) return;
                PdfTheme::Palette palette = own->theme.palette;
                DiagramPalette(ColorsOf(*deck, slide, *own), palette);
                diagrams.emplace_back(&block, palette);
            };
            for (const SlideColumn& column : slide.columns) {
                for (uint32_t index = column.first; index < column.last; index++) {
                    note(blocks[index]);
                    WalkBlocks(blocks[index].children, note);
                }
            }
        }
        writer.pictures.FitPhotosAhead(blocks);
        writer.pictures.DrawDiagramsAhead(diagrams);
    }

    std::vector<Look> looks;
    std::vector<size_t> lookOf(deck->slides.size());
    for (size_t index = 0; index < deck->slides.size(); index++) {
        const DeckLook look = options.blackText ? DeckLook::Normal : deck->slides[index].look;
        size_t at = 0;
        while (at < looks.size() && looks[at].look != look) at++;
        if (at == looks.size()) looks.push_back(MakeLook(*deck, look, *own));
        lookOf[index] = at;
    }
    std::vector<bool> noted(deck->slides.size());
    for (size_t index = 0; index < noted.size(); index++) noted[index] = HasText(deck->slides[index].notes);
    const bool anyNotes = std::find(noted.begin(), noted.end(), true) != noted.end();

    // The slides first: what they need decides the other parts.
    const bool whole = ahead == nullptr;   // a package's build has it
    std::vector<PackageEntry> slides;
    slides.reserve(deck->slides.size() * (anyNotes ? 4 : 2));
    for (size_t index = 0; index < deck->slides.size(); index++) {
        const size_t look = lookOf[index];
        SlidePart part;
        part.masterBackground = looks[look].ground.color;
        if (ahead != nullptr) part.xml = ahead->Buffer();
        writer.Write(index, part);
        if (writer.Cancelled() || CancelSet(options.cancel)) return { BuildError::Cancelled };
        if (writer.TooLarge()) return { BuildError::OutputTooLarge };
        Lit(part.xml, "</p:spTree></p:cSld>");
        part.xml += kMasterColors;
        Lit(part.xml, "</p:sld>");
        slides.push_back({ Numbered("ppt/slides/slide", index + 1, ".xml"), std::move(part.xml), true });
        if (part.start != 0) slides.back().StartsWith(KnownPart::PptxSlide, part.start);
        if (ahead != nullptr) ahead->Take(slides.back());
        std::string file;
        if (noted[index]) {
            file = Numbered("notesSlide", index + 1, ".xml");
            slides.push_back(NotesSlide("ppt/notesSlides/" + file, deck->slides[index].notes, whole));
            PartWriter back("ppt/notesSlides/_rels/" + file + ".rels", whole);
            back.Known(KnownPart::PptxNotesLinks, [&back] {
                back.Text() += kRelationshipsStart;
                AppendRelationship(back.Text(), "rId1", "notesMaster", "../notesMasters/notesMaster1.xml");
                Lit(back.Text(), "<Relationship Id=\"rId2\" Type=\"");
                back.Text() += kRelationshipTypes;
                Lit(back.Text(), "slide\" Target=\"../slides/slide");
            });
            AppendUnsigned(back.Text(), index + 1);
            Lit(back.Text(), ".xml\"/></Relationships>");
            slides.push_back(back.Take());
        }
        slides.push_back(SlideRelationships(Numbered("ppt/slides/_rels/slide", index + 1, ".xml.rels"), part.relationships.xml,
            look * 2 + (part.content ? 1 : 2), file, whole));
    }
    std::vector<Picture>& files = writer.pictures.all;
    if (slides.size() + files.size() + looks.size() * 8 + 16 > kMaxEntries) return { BuildError::OutputTooLarge };

    // The text's font: the theme's by its family, else one every office has, with the widths the layout is
    // made in: Arial has Helvetica's, Times New Roman Times'.
    std::string font;
    const std::string& fontPath = options.theme.fontPath;
#ifdef _WIN32
    if (!fontPath.empty() && IsLocalThemeFile(fontPath)) font = FileFontFamily(fontPath);
#else
    if (!fontPath.empty()) font = FileFontFamily(fontPath);
#endif
    if (font.empty()) font = deck->theme == DeckTheme::SlidevSeriph ? "Times New Roman" : kTextFont;

    const std::string& lang = deck->meta.lang;
    const bool tables = !writer.tableStyles.empty();
    entries.reserve(slides.size() + files.size() + looks.size() * 8 + 16);
    entries.push_back(ContentTypes(*deck, files, looks.size(), noted, anyNotes, tables, whole));
    entries.push_back(PackageRelationships(KnownPart::PptxPackage, "ppt/presentation.xml", whole));
    entries.push_back(Presentation(*deck, looks.size(), anyNotes, lang, whole));
    entries.push_back(PresentationRelationships(deck->slides.size(), looks.size(), anyNotes, tables, whole));
    PartWriter properties("ppt/presProps.xml", whole);
    properties.KnownEnd(KnownPart::PptxProperties, [&properties] {
        properties.Text() += kXmlHead;
        Lit(properties.Text(), "<p:presentationPr");
        properties.Text() += kNamespaces;
        Lit(properties.Text(), "</p:presentationPr>");
    });
    entries.push_back(properties.Take());
    if (tables) entries.push_back({ "ppt/tableStyles.xml", TableStyles(writer.tableStyles), true });
    const Look plain = MakeLook(Deck(), DeckLook::Normal, PdfOptions());
    for (size_t index = 0; index < looks.size(); index++) AppendLook(entries, looks[index], index, plain, font, lang, whole);
    if (anyNotes) AppendNotesMaster(entries, *deck, looks.size(), font, whole);
    for (PackageEntry& slide : slides) entries.push_back(std::move(slide));
    std::string title = deck->meta.title;
    if (!HasText(title) && !FirstHeading(blocks, title)) title = std::string(RayoMd::File::StemOf(options.sourcePath));
    entries.push_back(CoreProperties(deck->meta, title, PackageDate(deck->meta), whole));
    entries.push_back(AppProperties(whole));
    for (size_t index = 0; index < files.size(); index++) {
        std::string name = "ppt/media/";
        AppendMediaName(name, static_cast<uint32_t>(index), files[index].extension);
        entries.push_back({ std::move(name), std::move(files[index].data), false });
        entries.back().held = std::move(files[index].held);
        entries.back().file = std::move(files[index].file);
    }
    result.pages = static_cast<uint32_t>(deck->slides.size());
    // The layout's: images it could not show, for which the slides have their text; or the writer's.
    result.failedImages = std::max(result.failedImages, writer.pictures.failures.Count());
    if (!first.empty()) *own->failedImage = std::move(first);
    result.photosLeft = writer.pictures.photos.asTheyAre;
    result.missingCharacters = 0;   // the fonts of the reader show the text
    return result;
}

} // namespace TinyPdf::Internal

namespace TinyPdf {

BuildResult BuildPptx(const std::string& markdown, const PdfOptions& options, RayoMd::File::Pieces& output) {
    std::vector<Internal::PackageEntry> entries;
    Internal::PackAhead ahead(options.cancel);
    const BuildResult result = Internal::BuildPptxEntries(markdown, options, entries, &ahead, Internal::EntriesOf(output));
    return Internal::ZipPackage(result, entries, output, options.cancel, &ahead);
}

BuildResult BuildPptx(const std::string& markdown, const PdfOptions& options, std::string& pptxBytes) {
    if (&markdown == &pptxBytes) {
        const std::string source = markdown;
        return BuildPptx(source, options, pptxBytes);
    }
    RayoMd::File::Pieces whole(pptxBytes);
    return BuildPptx(markdown, options, whole);
}

} // namespace TinyPdf
