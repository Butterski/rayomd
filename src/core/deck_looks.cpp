// SPDX-License-Identifier: Apache-2.0

#include "deck_looks.h"

#include <algorithm>
#include <cstring>

namespace TinyPdf::Internal {

namespace {

// Type and geometry in CSS pixels: Marp's of a slide 1280 wide, Slidev's of one 980 wide.
struct Type {
    float text;
    float headings[6];
    float above, below;                       // a heading
    float padX, padY;
    float edgeX, edgeY, edgeSize;             // header and footer: from the side, from the edge, the size
    float numberX, numberY, numberSize;
};

constexpr Type kTypes[] = {
    { 29.0f, { 46.4f, 37.7f, 31.9f, 30.45f, 29.0f, 26.1f }, 24.0f, 16.0f, 78.5f, 78.5f, 30.0f, 21.0f, 18.0f, 30.0f, 21.0f, 24.0f },
    { 35.0f, { 63.0f, 52.5f, 45.5f, 38.5f, 35.0f, 31.5f }, 17.0f, 8.0f, 70.0f, 70.0f, 25.0f, 35.0f, 23.1f, 25.0f, 35.0f, 28.0f },
    { 40.0f, { 80.0f, 68.0f, 56.0f, 48.0f, 40.0f, 32.0f }, 15.0f, 30.0f, 70.0f, 30.0f, 0.0f, 30.0f, 18.0f, 40.0f, 30.0f, 24.0f },
    { 17.6f, { 36.0f, 30.0f, 24.0f, 20.0f, 16.0f, 14.0f }, 16.0f, 16.0f, 56.0f, 40.0f, 30.0f, 21.0f, 12.0f, 30.0f, 21.0f, 12.0f },
};

constexpr uint32_t kGround = 0xFFFFFFFFu;     // the slide's background, whatever it is

struct Palette {
    uint32_t background, text, title, link, muted, number, rule, tableFill, codeText, codeFill, codeTile, plainCode;
    uint32_t quoteBar, quoteFill, quoteText, mark;
    bool darkCode;                            // code stands on a dark tile
    bool dark;                                // the slide is dark
};

// By theme, two looks each, Normal and Invert; gaia's third after them.
constexpr Palette kPalettes[] = {
    { 0xFFFFFF, 0x1F2328, 0x224466, 0x0969DA, 0x8C8C8C, 0x777777, 0xD1D9E0, 0xF6F8FA, 0x1F2328, 0xEFF1F3, 0xF6F8FA, 0x1F2328,
      0xD1D9E0, kGround, 0x59636E, 0xFFF8C5, false, false },
    { 0x0D1117, 0xF0F6FC, 0xCEE7FF, 0x4493F8, 0x767778, 0x999999, 0x3D444D, 0x151B23, 0xF0F6FC, 0x1F242B, 0x151B23, 0xF0F6FC,
      0x3D444D, kGround, 0x9198A1, 0x272215, true, true },
    { 0xFFF8E1, 0x455A64, 0x455A64, 0x0288D1, 0x6A7A7D, 0x455A64, 0x455A64, 0xECE8D5, 0xFFF8E1, 0x6A7A7D, 0x455A64, 0xFFF8E1,
      0x6A7A7D, kGround, 0x455A64, 0xFFE082, true, false },
    { 0x455A64, 0xFFF8E1, 0xFFF8E1, 0x81D4FA, 0xDAD8C8, 0xFFF8E1, 0xFFF8E1, 0x586A71, 0x455A64, 0xDAD8C8, 0xFFF8E1, 0x455A64,
      0xDAD8C8, kGround, 0xFFF8E1, 0x7A6A3A, false, true },
    { 0xFDFCFF, 0x202228, 0x202228, 0x009DD5, 0xA5A5A9, 0x202228, 0x202228, 0xF2F1F4, 0x202228, 0xF2F1F4, 0xF2F1F4, 0x202228,
      0xD6D6D8, kGround, 0x202228, 0xFFF8C5, false, false },
    { 0x202228, 0xFFFFFF, 0xFFFFFF, 0x33B1DD, 0x797A7E, 0xFFFFFF, 0xFFFFFF, 0x2B2D33, 0xFFFFFF, 0x2B2D33, 0x2B2D33, 0xFFFFFF,
      0x424448, kGround, 0xFFFFFF, 0x4A4420, true, true },
    { 0xFFFFFF, 0x181818, 0x181818, 0x2B8FA6, 0x808080, 0x808080, 0xEBEDEF, kGround, 0x1B1B1B, 0xF5F5F5, 0xF5F5F5, 0x1B1B1B,
      0x3AB9D5, 0xF5F5F5, 0x1B1B1B, 0xFFF8C5, false, false },
    { 0x121212, 0xDDDDDD, 0xDDDDDD, 0x3AB9D5, 0x8A8A8A, 0x8A8A8A, 0x2E2F31, kGround, 0xEEEEEE, 0x1B1B1B, 0x1B1B1B, 0xEEEEEE,
      0x3AB9D5, 0x1B1B1B, 0xEEEEEE, 0x4A4420, true, true },
    { 0x0288D1, 0xFFF8E1, 0xFFF8E1, 0x81D4FA, 0xCCE2DE, 0xFFF8E1, 0xFFF8E1, 0x1B93D3, 0x0288D1, 0xCCE2DE, 0xFFF8E1, 0x0288D1,
      0xCCE2DE, kGround, 0xFFF8E1, 0x026AA7, false, true },
};

constexpr uint32_t kDarkTokens[9] = { 0x9198A1, 0xA5D6FF, 0x79C0FF, 0xFF7B72, 0xD2A8FF, 0xFFA657, 0xAFF5B4, 0xFFDCD7, 0xD2A8FF };
constexpr uint32_t kDarkAlerts[7] = { 0x4493F8, 0x3FB950, 0xAB7DF8, 0xD29922, 0xF85149, 0x39C5CF, 0x9198A1 };

// What padding, and a picture beside it, leave the text at least, in points.
constexpr double kLeastRoom = 72.0;

// The font's height above and below the baseline, in ems: Helvetica's and Arial's.
constexpr double kAscent = 0.905;
constexpr double kDescent = 0.212;

bool IsSlidev(DeckTheme theme) {
    return theme == DeckTheme::SlidevDefault || theme == DeckTheme::SlidevSeriph;
}

const Type& TypeOf(DeckTheme theme) {
    return kTypes[std::min<size_t>(static_cast<size_t>(theme), 3)];
}

const Palette& PaletteOf(DeckTheme theme, DeckLook look) {
    if (look == DeckLook::Gaia) return kPalettes[8];
    return kPalettes[std::min<size_t>(static_cast<size_t>(theme), 3) * 2 + (look == DeckLook::Invert ? 1 : 0)];
}

// The slide's pictures side by side, or one below the other, in `area`.
void PlacePictures(const Slide& slide, const SlideRect& area, SlideFrame& frame) {
    const size_t count = std::max<size_t>(slide.pictures.size(), slide.link.empty() ? 0 : 1);
    for (size_t index = 0; index < count; index++) {
        SlideRect rect = area;
        if (slide.vertical) {
            rect.height = area.height / static_cast<double>(count);
            rect.top += rect.height * static_cast<double>(index);
        } else {
            rect.width = area.width / static_cast<double>(count);
            rect.x += rect.width * static_cast<double>(index);
        }
        frame.pictures.push_back(rect);
    }
}

} // namespace

double DeckTextPixels(DeckTheme theme) {
    return TypeOf(theme).text;
}

SlideFrame FrameOf(const Deck& deck, const Slide& slide, const DeckColors& colors) {
    const Type& type = TypeOf(deck.theme);
    const double pixel = deck.pixel;
    const bool slidev = IsSlidev(deck.theme);
    SlideFrame frame;
    frame.body = type.text * pixel;
    for (int level = 1; level <= 6; level++) frame.headings[level] = type.headings[level - 1] * pixel;
    frame.headingTop = type.above * pixel;
    frame.headingBottom = type.below * pixel;
    frame.bold = !slidev;

    switch (slide.layout) {
    case SlideLayout::Cover:
    case SlideLayout::Intro:
        frame.middle = true;
        if (deck.theme == DeckTheme::SlidevSeriph && slide.layout == SlideLayout::Cover) frame.align = 2;
        frame.headings[1] = 60.0 * pixel;
        break;
    case SlideLayout::Section:
    case SlideLayout::Statement:
    case SlideLayout::Fact:
        frame.middle = true;
        frame.align = 2;
        frame.headings[1] = (slide.layout == SlideLayout::Fact ? 96.0 : 60.0) * pixel;
        break;
    case SlideLayout::Quote:
        frame.middle = true;
        break;
    case SlideLayout::Center:
        frame.middle = true;
        frame.wrap = true;
        break;
    default:
        // Marp's default theme centres down, gaia only its class `lead`, uncover always, both ways.
        if (slidev) break;
        frame.middle = deck.theme != DeckTheme::MarpGaia || slide.layout == SlideLayout::Lead;
        if (deck.theme == DeckTheme::MarpUncover || (deck.theme == DeckTheme::MarpGaia && frame.middle)) frame.align = 2;
        break;
    }
    if (slide.align != 0) {
        frame.align = slide.align;
        frame.wrap = false;
    }

    double padX = slide.layout == SlideLayout::None ? 0.0 : type.padX * pixel;
    double padY = slide.layout == SlideLayout::None ? 0.0 : type.padY * pixel;
    // Uncover's text reaches past the lines of its header, footer and number: where it has one, up to them.
    if (deck.theme == DeckTheme::MarpUncover && (!slide.header.empty() || !slide.footer.empty() || slide.number > 0)) {
        padY = std::max(padY, (type.edgeY + type.numberSize * 1.35) * pixel);
    }
    // A deck of few pixels (`canvasWidth`) has wide ones.
    padX = std::min(padX, (deck.width - kLeastRoom) * 0.5);
    padY = std::min(padY, (deck.height - kLeastRoom) * 0.5);
    // The pictures' part of the slide, and what is left of it for the text.
    SlideRect rest{ 0.0, 0.0, deck.width, deck.height };
    SlideRect area = rest;
    if (slide.side != 0) {
        const double most = std::max(deck.width - 2.0 * padX - kLeastRoom, 0.0);
        area.width = std::min(deck.width * std::clamp(static_cast<double>(slide.share), 0.0, 1.0), most);
        rest.width -= area.width;
        if (slide.side == 1) rest.x = area.width;
        else area.x = rest.width;
    }
    PlacePictures(slide, area, frame);
    frame.main = { rest.x + padX, padY, std::max(rest.width - 2.0 * padX, kLeastRoom), deck.height - 2.0 * padY };
    if (slide.layout == SlideLayout::TwoCols || slide.layout == SlideLayout::TwoColsHeader) {
        const double gap = std::min(16.0 * pixel, frame.main.width / 3.0);
        frame.columns = true;
        frame.stacked = slide.layout == SlideLayout::TwoColsHeader;
        frame.left = frame.main;
        frame.left.width = (frame.main.width - gap) * 0.5;
        frame.right = frame.left;
        frame.right.x += frame.left.width + gap;
    }

    // The header and footer: their boxes from the edge, or in gaia the middle of a band there.
    const bool bands = deck.theme == DeckTheme::MarpGaia;
    const auto edge = [&](SlideText& text, std::string_view shown, double x, double y, double size, bool top) {
        text.text = shown;
        text.size = size * pixel;
        const double from = y * pixel;
        text.baseline = bands ? (top ? from : deck.height - from) + 0.35 * text.size
            : top ? from + kAscent * text.size : deck.height - from - kDescent * text.size;
        text.x = x * pixel;
    };
    for (const bool top : { true, false }) {
        SlideText& text = top ? frame.header : frame.footer;
        edge(text, top ? slide.header : slide.footer, type.edgeX, type.edgeY, type.edgeSize, top);
        text.width = std::max(rest.width - 2.0 * text.x, 0.0);
        text.align = deck.theme == DeckTheme::MarpUncover ? 2 : 1;
        text.x = text.align == 2 ? rest.x + rest.width * 0.5 : rest.x + text.x;
        text.rgb = colors.roles.muted;
    }
    if (slide.number > 0 && slide.number <= deck.names.size()) {
        edge(frame.number, deck.names[slide.number - 1], type.numberX, type.numberY, type.numberSize, false);
        frame.number.width = deck.width * 0.5;
        frame.number.align = 3;
        frame.number.x = deck.width - frame.number.x;
        frame.number.rgb = colors.number;
        // A footer keeps clear of it.
        if (frame.footer.align == 1) frame.footer.width = std::max(frame.footer.width - 60.0 * pixel, 0.0);
    }
    return frame;
}

SlideRect PlacePicture(const DeckPicture& picture, const SlideRect& area, double width, double height, double pixel) {
    const double ratio = height / width;
    SlideRect place;
    if (picture.fit != DeckPicture::Fit::Size) {
        // At the area's width, less high than it?
        const bool wide = ratio * area.width < area.height;
        place.width = wide == (picture.fit == DeckPicture::Fit::Contain) ? area.width : area.height / ratio;
        place.height = place.width * ratio;
    } else {
        const auto length = [pixel](float value, double whole, double own) {
            return value < 0.0f ? -value * whole : (value > 0.0f ? value : own) * pixel;
        };
        place.width = length(picture.width, area.width, width);
        place.height = length(picture.height, area.height, height);
        if (picture.height == 0.0f) place.height = place.width * ratio;
        else if (picture.width == 0.0f) place.width = place.height / ratio;
    }
    place.x = area.x + (area.width - place.width) * 0.5;
    place.top = area.top + (area.height - place.height) * 0.5;
    return place;
}

DeckColors ColorsOf(const Deck& deck, const Slide& slide, const PdfOptions& options) {
    const DeckLook look = options.blackText ? DeckLook::Normal : slide.look;
    const Palette& palette = PaletteOf(deck.theme, look);
    DeckColors colors;
    Colors& c = colors.roles;
    c = MakeColors(PdfOptions());
    colors.background = palette.background;
    c.text = c.heading = palette.text;
    colors.title = palette.title;
    c.link = palette.link;
    if (deck.theme == DeckTheme::SlidevSeriph) colors.title = c.link = 0x5D8392;
    c.muted = palette.muted;
    colors.number = palette.number;
    c.rule = c.border = palette.rule;
    c.tableFill = palette.tableFill;
    c.codeText = palette.codeText;
    c.codeFill = palette.codeFill;
    c.codeTile = palette.codeTile;
    c.plainCode = c.tokens[0] = palette.plainCode;
    c.quoteBar = palette.quoteBar;
    c.quoteFill = palette.quoteFill;
    c.quoteText = palette.quoteText;
    c.mark = palette.mark;
    c.mathTile = kGround;
    if (palette.darkCode) {
        std::memcpy(c.tokens + 1, kDarkTokens, sizeof(kDarkTokens));
        c.inserted = 0x033A16;
        c.deleted = 0x67060C;
    }
    if (palette.dark) {
        std::memcpy(c.alerts + 1, kDarkAlerts, sizeof(kDarkAlerts));
        std::memcpy(c.alertTitles + 1, kDarkAlerts, sizeof(kDarkAlerts));
    }
    if (look == DeckLook::Normal) {
        const PdfTheme& theme = options.theme;
        const auto take = [](uint32_t& color, int32_t themed) {
            if (themed >= 0) color = static_cast<uint32_t>(themed);
        };
        take(c.text, theme.palette.fg);
        take(c.codeText, theme.palette.fg);
        take(c.heading, theme.headingColor);
        take(colors.title, theme.headingColor);
        take(c.link, theme.linkColor);
        take(c.rule, theme.accentColor);
        take(c.quoteBar, theme.accentColor);
        for (uint32_t* fill : { &c.codeFill, &c.codeTile, &c.tableFill, &c.mathTile }) take(*fill, theme.palette.surface);
        take(c.border, theme.palette.border);
        take(c.muted, theme.palette.muted);
    }
    if (slide.layout == SlideLayout::End) {
        colors.background = 0x000000;
        c.text = c.heading = colors.title = 0xD9D9D9;
    }
    if (options.blackText) {
        colors.background = 0xFFFFFF;
        if (slide.layout == SlideLayout::End) c.text = c.heading = colors.title = 0x000000;
    } else {
        if (slide.background >= 0) colors.background = static_cast<uint32_t>(slide.background);
        if (slide.color >= 0) c.text = c.heading = colors.title = static_cast<uint32_t>(slide.color);
    }
    if (slide.light && slide.pictureShown) c.text = c.heading = colors.title = 0xFFFFFF;
    for (uint32_t* fill : { &c.tableFill, &c.quoteFill, &c.mathTile }) {
        if (*fill == kGround) *fill = colors.background;
    }
    if (options.blackText) {
        for (uint32_t* color : { &c.text, &c.heading, &c.link, &c.rule, &c.quoteBar, &c.codeText, &c.codeFill, &c.codeTile, &c.tableFill,
                                 &c.border, &c.quoteFill, &c.quoteText, &c.mark, &c.mathTile, &c.plainCode, &c.inserted, &c.deleted,
                                 &c.muted, &colors.title, &colors.number }) {
            *color = Grey(*color);
        }
        for (uint32_t& color : c.alerts) color = Grey(color);
        for (uint32_t& color : c.alertTitles) color = Grey(color);
        for (uint32_t& color : c.tokens) color = Grey(color);
    }
    return colors;
}

void DiagramPalette(const Deck& deck, PdfTheme::Palette& palette) {
    const Palette& look = PaletteOf(deck.theme, deck.look);
    if (!look.dark) return;
    palette = PdfTheme::Palette();
    palette.fg = palette.line = static_cast<int32_t>(look.text);
    palette.muted = static_cast<int32_t>(look.muted);
    palette.surface = static_cast<int32_t>(look.tableFill != kGround ? look.tableFill : look.codeTile);
    palette.surfaceAlt = static_cast<int32_t>(look.background);
    palette.border = palette.accent = static_cast<int32_t>(look.link);
    palette.note = static_cast<int32_t>(look.mark);
}

} // namespace TinyPdf::Internal
