// SPDX-License-Identifier: Apache-2.0

#include "pptx.h"
#include "pptx_shapes.h"

#include "access_policy.h"
#include "font_names.h"
#include "highlight.h"
#include "inline_markdown.h"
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

// A ground of one colour, or gaia's two halves.
void AppendBackground(std::string& s, const DeckColors& colors) {
    Lit(s, "<p:bg><p:bgPr>");
    if (colors.hasGradient) {
        const std::pair<const char*, uint32_t> stops[] = { { "0", colors.background }, { "49900", colors.gradient[0] }, { "50000", colors.background },
            { "100000", colors.gradient[1] } };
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
        AppendSolid(s, colors.background);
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

// A look of the deck as a master has it: its colours, and the parts of a slide in it.
struct Look {
    DeckLook look = DeckLook::Normal;
    DeckColors colors;
    SlideFrame frame;
    double pixel = 1.0;
    SlideRect title;
    SlideRect body;
    SlideRect number;
};

Look MakeLook(const Deck& deck, DeckLook of, const PdfOptions& options) {
    Look look;
    Slide plain;
    plain.look = of;
    look.look = of;
    look.pixel = deck.pixel;
    look.colors = ColorsOf(deck, plain, options);
    look.frame = FrameOf(deck, plain, look.colors);
    const SlideRect& main = look.frame.main;
    // Within the slide also where the deck's pixels are large (`canvasWidth`).
    look.title = { main.x, main.top, main.width, std::min(look.frame.titleLine * deck.pixel, main.height * 0.4) };
    const double below = std::min(look.title.height + look.frame.style->headingBelow[0] * deck.pixel, main.height * 0.6);
    look.body = { main.x, main.top + below, main.width, main.height - below };
    const double width = std::min(120.0 * deck.pixel, deck.width * 0.25);
    const double height = std::min(32.0 * deck.pixel, deck.height * 0.1);
    look.number = { std::max(deck.width - width - 30.0 * deck.pixel, 0.0), std::max(deck.height - height - 21.0 * deck.pixel, 0.0), width, height };
    return look;
}

constexpr char kTitleText[] = "<a:p><a:r><a:rPr lang=\"en-US\"/><a:t>Click to edit Master title style</a:t></a:r></a:p>";
constexpr char kBodyText[] = "<a:p><a:pPr lvl=\"0\"/><a:r><a:rPr lang=\"en-US\"/><a:t>Click to edit Master text styles</a:t></a:r></a:p>";
constexpr char kNumberText[] =
    "<a:p><a:fld id=\"{B6F15528-21DE-4FAA-801E-634DDDAF4B2B}\" type=\"slidenum\"><a:rPr lang=\"en-US\"/><a:t>\xE2\x80\xB9#\xE2\x80\xBA</a:t></a:fld>"
    "<a:endParaRPr lang=\"en-US\"/></a:p>";

void AppendPlaceholders(std::string& s, const Look& look, bool content) {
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
std::string PartStart(size_t room) {
    std::string s;
    s.reserve(room);
    s = kXmlHead;
    return s;
}

constexpr char kColorMap[] =
    "<p:clrMap bg1=\"lt1\" tx1=\"dk1\" bg2=\"lt2\" tx2=\"dk2\" accent1=\"accent1\" accent2=\"accent2\" accent3=\"accent3\" accent4=\"accent4\" "
    "accent5=\"accent5\" accent6=\"accent6\" hlink=\"hlink\" folHlink=\"folHlink\"/>";

std::string Master(const Look& look, size_t index, const std::string& lang) {
    std::string s = PartStart(7600);
    Lit(s, "<p:sldMaster");
    s += kNamespaces;
    Lit(s, "<p:cSld>");
    const DeckStyle& style = *look.frame.style;
    AppendBackground(s, look.colors);
    s += kTreeStart;
    AppendPlaceholder(s, 2, "Title 1", "type=\"title\"", look.title, kTitleText);
    AppendPlaceholder(s, 3, "Text 2", "type=\"body\" idx=\"1\"", look.body, kBodyText);
    AppendPlaceholder(s, 4, "Slide Number 3", "type=\"sldNum\" sz=\"quarter\" idx=\"4\"", look.number, kNumberText);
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
    AppendLevel(s, "a:lvl1pPr", look.frame.title * look.pixel, style.headingLetters[0] * look.pixel, look.frame.boldTitle, "tx2", "+mj", look.frame.align, lang);
    Lit(s, "</p:titleStyle><p:bodyStyle>");
    AppendLevels(s, style.text * look.pixel, style.letters * look.pixel, look.frame.align, lang);
    Lit(s, "</p:bodyStyle><p:otherStyle>");
    AppendLevels(s, style.text * look.pixel, 0.0, 1, lang);
    Lit(s, "</p:otherStyle></p:txStyles></p:sldMaster>");
    return s;
}

std::string LayoutPart(const Look& look, bool content) {
    std::string s = PartStart(2800);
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
    return s;
}

// A theme: the look's colours, its font for headings and text, and Office's plain fills, lines and effects.
std::string Theme(const DeckColors& colors, const std::string& font, const char* name) {
    std::string s = PartStart(2400);
    Lit(s, "<a:theme xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" name=\"");
    s += name;
    Lit(s, "\"><a:themeElements><a:clrScheme name=\"");
    s += name;
    Lit(s, "\">");
    const Colors& c = colors.roles;
    const uint32_t values[12] = { c.text, colors.background, colors.title, c.codeTile, c.link, c.alerts[2], c.alerts[3], c.alerts[4], c.alerts[5],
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
    return s;
}

// The notes' master: the slide's picture over its notes.
std::string NotesMaster(const Deck& deck) {
    std::string s = PartStart(4000);
    Lit(s, "<p:notesMaster");
    s += kNamespaces;
    Lit(s, "<p:cSld>");
    AppendBackground(s, DeckColors());
    s += kTreeStart;
    // On a page of 540 by 720 points.
    const double width = std::min(432.0, 243.0 * deck.width / deck.height);
    const double height = width * deck.height / deck.width;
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
    return s;
}

// A slide's notes, a paragraph a line.
std::string NotesSlide(const std::string& notes) {
    std::string s = kXmlHead;
    Lit(s, "<p:notes");
    s += kNamespaces;
    Lit(s, "<p:cSld>");
    s += kTreeStart;
    Lit(s, "<p:sp><p:nvSpPr><p:cNvPr id=\"2\" name=\"Slide Image 1\"/><p:cNvSpPr><a:spLocks noGrp=\"1\" noRot=\"1\" noChangeAspect=\"1\"/></p:cNvSpPr>"
           "<p:nvPr><p:ph type=\"sldImg\"/></p:nvPr></p:nvSpPr><p:spPr/></p:sp><p:sp><p:nvSpPr><p:cNvPr id=\"3\" name=\"Notes 2\"/><p:cNvSpPr>"
           "<a:spLocks noGrp=\"1\"/></p:cNvSpPr><p:nvPr><p:ph type=\"body\" sz=\"quarter\" idx=\"1\"/></p:nvPr></p:nvSpPr><p:spPr/><p:txBody><a:bodyPr/>"
           "<a:lstStyle/>");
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
    Lit(s, "</p:txBody></p:sp></p:spTree></p:cSld>");
    s += kMasterColors;
    Lit(s, "</p:notes>");
    return s;
}

std::string Presentation(const Deck& deck, size_t looks, bool notes, const std::string& lang) {
    std::string s = PartStart(2800 + deck.slides.size() * 40);
    Lit(s, "<p:presentation");
    s += kNamespaces;
    s.pop_back();
    Lit(s, " saveSubsetFonts=\"1\"><p:sldMasterIdLst>");
    for (size_t look = 0; look < looks; look++) {
        Lit(s, "<p:sldMasterId id=\"");
        AppendUnsigned(s, uint64_t{ 2147483648u } + look * 3);
        Lit(s, "\" r:id=\"rIdMaster");
        AppendUnsigned(s, look + 1);
        Lit(s, "\"/>");
    }
    Lit(s, "</p:sldMasterIdLst>");
    if (notes) Lit(s, "<p:notesMasterIdLst><p:notesMasterId r:id=\"rIdNotesMaster\"/></p:notesMasterIdLst>");
    Lit(s, "<p:sldIdLst>");
    for (size_t slide = 0; slide < deck.slides.size(); slide++) {
        Lit(s, "<p:sldId id=\"");
        AppendUnsigned(s, 256 + slide);
        Lit(s, "\" r:id=\"rIdSlide");
        AppendUnsigned(s, slide + 1);
        Lit(s, "\"/>");
    }
    Lit(s, "</p:sldIdLst><p:sldSz cx=\"");
    AppendEmu(s, deck.width);
    Lit(s, "\" cy=\"");
    AppendEmu(s, deck.height);
    Lit(s, "\"/><p:notesSz cx=\"6858000\" cy=\"9144000\"/><p:defaultTextStyle>");
    AppendLevels(s, 18.0, 0.0, 1, lang);
    Lit(s, "</p:defaultTextStyle></p:presentation>");
    return s;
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

std::string PresentationRelationships(size_t slides, size_t looks, bool notes, bool tables) {
    std::string s = kRelationshipsStart;
    for (size_t look = 1; look <= looks; look++) {
        AppendRelationship(s, Numbered("rIdMaster", look, "").c_str(), "slideMaster", Numbered("slideMasters/slideMaster", look, ".xml").c_str());
    }
    for (size_t slide = 1; slide <= slides; slide++) {
        AppendRelationship(s, Numbered("rIdSlide", slide, "").c_str(), "slide", Numbered("slides/slide", slide, ".xml").c_str());
    }
    if (notes) AppendRelationship(s, "rIdNotesMaster", "notesMaster", "notesMasters/notesMaster1.xml");
    AppendRelationship(s, "rIdProperties", "presProps", "presProps.xml");
    if (tables) AppendRelationship(s, "rIdTables", "tableStyles", "tableStyles.xml");
    AppendRelationship(s, "rIdTheme", "theme", "theme/theme1.xml");
    Lit(s, "</Relationships>");
    return s;
}

std::string ContentTypes(const Deck& deck, const std::vector<Picture>& pictures, size_t looks, const std::vector<bool>& noted, bool notes, bool tables) {
    std::string s = PartStart(2000 + deck.slides.size() * 180);
    Lit(s, "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
           "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
           "<Default Extension=\"xml\" ContentType=\"application/xml\"/>");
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
    part("ppt/presentation.xml", "officedocument.presentationml.presentation.main");
    part("ppt/presProps.xml", "officedocument.presentationml.presProps");
    if (tables) part("ppt/tableStyles.xml", "officedocument.presentationml.tableStyles");
    for (size_t look = 1; look <= looks; look++) {
        part(Numbered("ppt/slideMasters/slideMaster", look, ".xml"), "officedocument.presentationml.slideMaster");
        part(Numbered("ppt/slideLayouts/slideLayout", look * 2 - 1, ".xml"), "officedocument.presentationml.slideLayout");
        part(Numbered("ppt/slideLayouts/slideLayout", look * 2, ".xml"), "officedocument.presentationml.slideLayout");
    }
    for (size_t theme = 1; theme <= looks + notes; theme++) part(Numbered("ppt/theme/theme", theme, ".xml"), "officedocument.theme");
    for (size_t slide = 0; slide < deck.slides.size(); slide++) {
        part(Numbered("ppt/slides/slide", slide + 1, ".xml"), "officedocument.presentationml.slide");
        if (noted[slide]) part(Numbered("ppt/notesSlides/notesSlide", slide + 1, ".xml"), "officedocument.presentationml.notesSlide");
    }
    if (notes) part("ppt/notesMasters/notesMaster1.xml", "officedocument.presentationml.notesMaster");
    part("docProps/core.xml", "package.core-properties");
    part("docProps/app.xml", "officedocument.extended-properties");
    Lit(s, "</Types>");
    return s;
}

} // namespace

void Pptx::BeginSlide(std::string& xml, const DeckColors& colors, uint32_t masterBackground) {
    xml = kXmlHead;
    Lit(xml, "<p:sld");
    xml += kNamespaces;
    Lit(xml, "<p:cSld>");
    if (colors.background != masterBackground) AppendBackground(xml, colors);
    // As kTreeStart, whose place and size of nothing a reader takes by itself.
    Lit(xml, "<p:spTree><p:nvGrpSpPr><p:cNvPr id=\"1\" name=\"\"/><p:cNvGrpSpPr/><p:nvPr/></p:nvGrpSpPr><p:grpSpPr/>");
}

BuildResult BuildPptxEntries(const std::string& markdown, const PdfOptions& options, std::vector<PackageEntry>& entries,
    PackAhead* ahead) {
    entries.clear();
    if (markdown.size() > (size_t(128) << 20)) return { BuildError::SourceTooLarge };
    const auto own = std::make_unique<PdfOptions>(options);
    if (own->slides == SlideSyntax::Auto || own->slides == SlideSyntax::Off) own->slides = SlideSyntax::On;
    const auto deck = std::make_unique<Deck>();
    DeckGeometry geometry;
    BuildResult result = LayOutDeck(markdown, *own, *deck, geometry);
    if (!result.Ok()) return result;

    // Status symbols as written, also in the text's inline Markdown: PowerPoint's fonts have them.
    const KeepSymbolsScope symbols(true);
    const std::vector<Block>& blocks = geometry.blocks;
    const Footnotes& notes = geometry.notes;
    SlideWriter writer(*own, *deck, blocks, notes, geometry);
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
    std::vector<PackageEntry> slides;
    slides.reserve(deck->slides.size() * (anyNotes ? 4 : 2));
    for (size_t index = 0; index < deck->slides.size(); index++) {
        const size_t look = lookOf[index];
        SlidePart part;
        part.masterBackground = looks[look].colors.background;
        if (ahead != nullptr) part.xml = ahead->Buffer();
        writer.Write(index, part);
        if (writer.Cancelled() || CancelSet(options.cancel)) return { BuildError::Cancelled };
        if (writer.TooLarge()) return { BuildError::OutputTooLarge };
        Lit(part.xml, "</p:spTree></p:cSld>");
        part.xml += kMasterColors;
        Lit(part.xml, "</p:sld>");
        slides.push_back({ Numbered("ppt/slides/slide", index + 1, ".xml"), std::move(part.xml), true });
        if (ahead != nullptr) ahead->Take(slides.back());
        std::string& relationships = part.relationships.xml;
        AppendRelationship(relationships, "rIdLayout", "slideLayout",
            Numbered("../slideLayouts/slideLayout", look * 2 + (part.content ? 1 : 2), ".xml").c_str());
        if (noted[index]) {
            const std::string file = Numbered("notesSlide", index + 1, ".xml");
            AppendRelationship(relationships, "rIdNotes", "notesSlide", ("../notesSlides/" + file).c_str());
            std::string back;
            AppendRelationship(back, "rId1", "notesMaster", "../notesMasters/notesMaster1.xml");
            AppendRelationship(back, "rId2", "slide", Numbered("../slides/slide", index + 1, ".xml").c_str());
            slides.push_back({ "ppt/notesSlides/" + file, NotesSlide(deck->slides[index].notes), true });
            slides.push_back({ "ppt/notesSlides/_rels/" + file + ".rels", RelationshipsPart(back), true });
        }
        slides.push_back({ Numbered("ppt/slides/_rels/slide", index + 1, ".xml.rels"), RelationshipsPart(relationships), true });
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
    if (font.empty()) font = deck->theme == DeckTheme::SlidevSeriph ? "Times New Roman" : "Arial";

    const std::string& lang = deck->meta.lang;
    const bool tables = !writer.tableStyles.empty();
    entries.reserve(slides.size() + files.size() + looks.size() * 8 + 16);
    entries.push_back({ "[Content_Types].xml", ContentTypes(*deck, files, looks.size(), noted, anyNotes, tables), true });
    entries.push_back({ "_rels/.rels", PackageRelationships("ppt/presentation.xml"), true, true });
    entries.push_back({ "ppt/presentation.xml", Presentation(*deck, looks.size(), anyNotes, lang), true });
    entries.push_back({ "ppt/_rels/presentation.xml.rels", PresentationRelationships(deck->slides.size(), looks.size(), anyNotes, tables), true });
    std::string properties = kXmlHead;
    Lit(properties, "<p:presentationPr");
    properties += kNamespaces;
    Lit(properties, "</p:presentationPr>");
    entries.push_back({ "ppt/presProps.xml", std::move(properties), true, true });
    if (tables) entries.push_back({ "ppt/tableStyles.xml", TableStyles(writer.tableStyles), true });
    for (size_t index = 0; index < looks.size(); index++) {
        const Look& look = looks[index];
        entries.push_back({ Numbered("ppt/slideMasters/slideMaster", index + 1, ".xml"), Master(look, index, lang), true, true });
        std::string relationships;
        AppendRelationship(relationships, "rIdLayout1", "slideLayout", Numbered("../slideLayouts/slideLayout", index * 2 + 1, ".xml").c_str());
        AppendRelationship(relationships, "rIdLayout2", "slideLayout", Numbered("../slideLayouts/slideLayout", index * 2 + 2, ".xml").c_str());
        AppendRelationship(relationships, "rIdTheme", "theme", Numbered("../theme/theme", index + 1, ".xml").c_str());
        entries.push_back({ Numbered("ppt/slideMasters/_rels/slideMaster", index + 1, ".xml.rels"), RelationshipsPart(relationships), true, true });
        for (size_t layout = 1; layout <= 2; layout++) {
            entries.push_back({ Numbered("ppt/slideLayouts/slideLayout", index * 2 + layout, ".xml"), LayoutPart(look, layout == 1), true, true });
            std::string back;
            AppendRelationship(back, "rId1", "slideMaster", Numbered("../slideMasters/slideMaster", index + 1, ".xml").c_str());
            entries.push_back({ Numbered("ppt/slideLayouts/_rels/slideLayout", index * 2 + layout, ".xml.rels"), RelationshipsPart(back), true, true });
        }
        const char* const name = look.look == DeckLook::Normal ? "RayoMD" : look.look == DeckLook::Invert ? "RayoMD Inverted" : "RayoMD Gaia";
        entries.push_back({ Numbered("ppt/theme/theme", index + 1, ".xml"), Theme(look.colors, font, name), true, true });
    }
    if (anyNotes) {
        entries.push_back({ "ppt/notesMasters/notesMaster1.xml", NotesMaster(*deck), true, true });
        std::string back;
        AppendRelationship(back, "rId1", "theme", Numbered("../theme/theme", looks.size() + 1, ".xml").c_str());
        entries.push_back({ "ppt/notesMasters/_rels/notesMaster1.xml.rels", RelationshipsPart(back), true, true });
        DeckColors plain;
        plain.roles = MakeColors(PdfOptions());
        entries.push_back({ Numbered("ppt/theme/theme", looks.size() + 1, ".xml"), Theme(plain, font, "RayoMD Notes"), true, true });
    }
    for (PackageEntry& slide : slides) entries.push_back(std::move(slide));
    std::string title = deck->meta.title;
    if (!HasText(title) && !FirstHeading(blocks, title)) title = std::string(RayoMd::File::StemOf(options.sourcePath));
    entries.push_back({ "docProps/core.xml", CoreProperties(deck->meta, title, PackageDate(deck->meta)), true });
    entries.push_back({ "docProps/app.xml", AppProperties(), true, true });
    for (size_t index = 0; index < files.size(); index++) {
        std::string name = "ppt/media/";
        AppendMediaName(name, static_cast<uint32_t>(index), files[index].extension);
        entries.push_back({ std::move(name), std::move(files[index].data), false });
        entries.back().held = std::move(files[index].held);
    }
    result.pages = static_cast<uint32_t>(deck->slides.size());
    // The layout's: images it could not show, for which the slides have their text; or the writer's.
    result.failedImages = std::max(result.failedImages, writer.pictures.failed);
    result.missingCharacters = 0;   // the fonts of the reader show the text
    return result;
}

} // namespace TinyPdf::Internal

namespace TinyPdf {

BuildResult BuildPptx(const std::string& markdown, const PdfOptions& options, std::string& pptxBytes) {
    if (&markdown == &pptxBytes) {
        const std::string source = markdown;
        return BuildPptx(source, options, pptxBytes);
    }
    std::vector<Internal::PackageEntry> entries;
    Internal::PackAhead ahead(options.cancel);
    return Internal::ZipPackage(Internal::BuildPptxEntries(markdown, options, entries, &ahead), entries, pptxBytes, options.cancel, &ahead);
}

} // namespace TinyPdf
