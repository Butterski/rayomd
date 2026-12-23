// SPDX-License-Identifier: Apache-2.0

#include "deck_looks.h"

#include "highlight.h"
#include "theme.h"

#include <algorithm>
#include <cstring>

namespace TinyPdf::Internal {

namespace {

using Quote = DeckStyle::Quote;
using Grid = DeckStyle::Grid;

// clang-format off
// The themes' style sheets (Marp core 4.4, Slidev's 0.25), what they give in em worked out.
// Slidev's default; seriph is it in a serif.
constexpr DeckStyle kSlidev =
    { 17.6f, 24.0f, 31.68f, 0.0f,
      { 36.0f, 30.0f, 24.0f, 20.0f, 16.0f, 14.0f }, { 40.0f, 36.0f, 32.0f, 28.0f, 24.0f, 20.0f }, { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.4f },
      {}, { 16.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
      { 0.0f, 16.0f, 0.0f, 4.0f, 0.0f, 0.0f, 16.0f, 16.0f, 16.0f }, { 0.0f, 16.0f, 0.0f, 4.0f, 0.0f, 0.0f, 16.0f, 16.0f, 16.0f }, false, true,
      22.88f, 3.52f, 0.0f, 0.0f, true,
      0.9f, 0.38f, 0.13f, 0.0f, 4.0f, false, 0.9f,
      12.0f, 18.0f, 8.0f, 8.0f, 4.0f, 0.0f,
      Quote::Box, 0.7955f, 24.0f, 8.0f, 4.0f, 1.0f, 0.0f,
      Grid::Rows, 8.0f, 12.0f, 1.0f, 1.0f, 0, false, false, false, true, true,
      1.0f, true, false };
constexpr DeckStyle InSerif(DeckStyle style) {
    style.serif = true;
    return style;
}
constexpr DeckStyle kStyles[] = {
    // Marp's default: GitHub's Markdown.
    { 29.0f, 43.5f, 43.5f, 0.0f,
      { 46.4f, 37.7f, 31.9f, 30.45f, 29.0f, 26.1f }, { 58.0f, 47.125f, 39.875f, 38.06f, 36.25f, 32.625f }, {},
      { 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f }, { 16.0f, 16.0f, 16.0f, 16.0f, 16.0f, 16.0f },
      { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 24.0f }, { 0.0f, 16.0f, 16.0f, 16.0f, 16.0f, 16.0f, 16.0f, 16.0f, 24.0f }, true, false,
      58.0f, 0.0f, 7.25f, 0.0f, false,
      0.85f, 0.4f, 0.2f, 0.0f, 6.0f, false, 1.0f,
      24.65f, 28.35f, 16.0f, 16.0f, 6.0f, 1.0f,
      Quote::Bar, 1.0f, 43.5f, 29.0f, 8.0f, 7.25f, 0.0f,
      Grid::All, 13.0f, 6.0f, 1.0f, 1.0f, 2, true, true, false, false, true,
      7.25f, false, false },
    // gaia
    { 35.0f, 47.25f, 47.25f, 1.25f,
      { 63.0f, 52.5f, 45.5f, 38.5f, 35.0f, 31.5f }, { 85.05f, 70.875f, 61.425f, 51.975f, 47.25f, 42.525f }, { 1.25f, 1.25f, 1.25f, 1.25f, 1.25f, 1.25f },
      { 31.5f, 26.25f, 22.75f, 19.25f, 17.5f, 15.75f }, {},
      { 0.0f, 35.0f, 35.0f, 35.0f, 35.0f, 35.0f, 35.0f, 35.0f, 17.5f }, { 0.0f, 0.0f, 35.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 17.5f }, true, false,
      40.0f, 0.0f, 10.5f, 10.5f, false,
      0.8f, 0.2f, 0.1f, 0.15f, 0.0f, true, 0.8f,
      24.5f, 33.075f, 12.25f, 12.25f, 0.0f, 0.0f,
      Quote::Marks, 1.0f, 47.25f, 35.0f, 0.0f, 0.0f, 35.0f,
      Grid::All, 14.0f, 7.0f, 1.0f, 1.0f, 1, true, true, false, false, true,
      1.0f, false, false },
    // uncover
    { 40.0f, 56.0f, 56.0f, 3.0f,
      { 80.0f, 68.0f, 56.0f, 48.0f, 40.0f, 32.0f }, { 112.0f, 95.2f, 78.4f, 67.2f, 56.0f, 44.8f }, { 3.0f, 3.0f, 2.0f, 2.0f, 1.0f, 1.0f },
      { 15.0f, 15.0f, 15.0f, 15.0f, 15.0f, 15.0f }, { 30.0f, 30.0f, 30.0f, 30.0f, 30.0f, 30.0f },
      { 0.0f, 0.0f, 0.0f, 15.0f, 0.0f, 0.0f, 0.0f, 0.0f, 20.0f }, { 0.0f, 15.0f, 15.0f, 30.0f, 15.0f, 15.0f, 15.0f, 15.0f, 20.0f }, true, false,
      40.0f, 0.0f, 0.0f, 0.0f, false,
      1.0f, 0.2f, 0.2f, 0.2f, 0.0f, false, 1.0f,
      28.0f, 32.2f, 16.8f, 11.2f, 0.0f, 0.0f,
      Quote::Marks, 0.9f, 46.8f, 72.0f, 0.0f, 0.0f, 36.0f,
      Grid::Rows, 20.0f, 6.0f, 1.0f, 3.0f, 0, true, true, true, false, false,
      1.0f, false, false },
    kSlidev,
    InSerif(kSlidev),
    // Slidev's layout `none`: no theme, only a browser's reset.
    { 16.0f, 24.0f, 24.0f, 0.0f,
      { 16.0f, 16.0f, 16.0f, 16.0f, 16.0f, 16.0f }, { 24.0f, 24.0f, 24.0f, 24.0f, 24.0f, 24.0f }, {}, {}, {}, {}, {}, false, false,
      0.0f, 0.0f, 0.0f, 0.0f, true,
      1.0f, 0.0f, 0.0f, 0.0f, 0.0f, false, 1.0f,
      12.0f, 18.0f, 8.0f, 8.0f, 4.0f, 0.0f,
      Quote::Bar, 1.0f, 24.0f, 0.0f, 0.0f, 0.0f, 0.0f,
      Grid::Rows, 0.0f, 0.0f, 0.0f, 0.0f, 0, false, false, false, false, false,
      1.0f, false, false },
};
// clang-format on

// The content's distance from the slide's edges, and its header, footer and number: from the side, from
// the edge to their line, that line's height, their size.
struct Edges {
    float padX, padY;
    float edgeX, edgeY, edgeLine, edgeSize, edgeLetters;
    float numberX, numberLine, numberSize, numberLetters;
};
constexpr Edges kEdges[] = {
    { 78.5f, 78.5f, 30.0f, 21.0f, 27.0f, 18.0f, 0.0f, 30.0f, 36.0f, 24.0f, 0.0f },
    { 70.0f, 70.0f, 25.0f, 10.0f, 50.0f, 23.1f, 1.25f, 25.0f, 50.0f, 28.0f, 1.25f },
    { 70.0f, 30.0f, 70.0f, 30.0f, 25.2f, 18.0f, 1.0f, 30.0f, 33.6f, 24.0f, 3.0f },
    { 56.0f, 40.0f, 30.0f, 21.0f, 16.0f, 12.0f, 0.0f, 30.0f, 16.0f, 12.0f, 0.0f },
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
    { 0xFFFFFF, 0x000000, 0x000000, 0x2B8FA6, 0x808080, 0x808080, 0xEBEDEF, kGround, 0x1B1B1B, 0xF5F5F5, 0xF5F5F5, 0x1B1B1B,
      0x3AB9D5, 0xF5F5F5, 0x1B1B1B, 0xFFF8C5, false, false },
    { 0x121212, 0xDDDDDD, 0xDDDDDD, 0x3AB9D5, 0x8A8A8A, 0x8A8A8A, 0x2E2F31, kGround, 0xEEEEEE, 0x1B1B1B, 0x1B1B1B, 0xEEEEEE,
      0x3AB9D5, 0x1B1B1B, 0xEEEEEE, 0x4A4420, true, true },
    { 0x0288D1, 0xFFF8E1, 0xFFF8E1, 0x81D4FA, 0xCCE2DE, 0xFFF8E1, 0xFFF8E1, 0x1B93D3, 0x0288D1, 0xCCE2DE, 0xFFF8E1, 0x0288D1,
      0xCCE2DE, kGround, 0xFFF8E1, 0x026AA7, false, true },
};

// Tokens of code on a dark tile, on gaia's grey (4.5:1 at least), and Slidev's own (Vitesse), light and dark.
constexpr uint32_t kDarkTokens[9] = { 0x9198A1, 0xA5D6FF, 0x79C0FF, 0xFF7B72, 0xD2A8FF, 0xFFA657, 0xAFF5B4, 0xFFDCD7, 0xD2A8FF };
constexpr uint32_t kGaiaTokens[9] = { 0xCFD8DC, 0xC5E1A5, 0xB3E5FC, 0xFFCC80, 0xF3D1FA, 0xFFD8C2, 0xC8E6C9, 0xFFDAD6, 0xB3E5FC };
constexpr uint32_t kVitesse[2][9] = {
    { 0xA0ADA0, 0xB56959, 0x2F798A, 0x1E754F, 0x59873A, 0xB07D48, 0x1E754F, 0xAB5959, 0x2F798A },
    { 0x758575, 0xC98A7D, 0x4C9A91, 0x4D9375, 0x80A665, 0xBD976A, 0x4D9375, 0xCB7676, 0x4C9A91 },
};
constexpr uint32_t kDarkAlerts[7] = { 0x4493F8, 0x3FB950, 0xAB7DF8, 0xD29922, 0xF85149, 0x39C5CF, 0x9198A1 };
constexpr uint32_t kGaiaAlerts[7] = { 0xA8D4FA, 0x8CE5A0, 0xE0CDFF, 0xF5CC66, 0xFFC9C4, 0x8CE5EC, 0xCFD8DC };

// What padding, and a picture beside it, leave the text at least, in points.
constexpr double kLeastRoom = 72.0;

bool IsSlidev(DeckTheme theme) {
    return theme == DeckTheme::SlidevDefault || theme == DeckTheme::SlidevSeriph;
}

size_t IndexOf(DeckTheme theme) {
    return std::min<size_t>(static_cast<size_t>(theme), 3);
}

const Palette& PaletteOf(DeckTheme theme, DeckLook look) {
    if (look == DeckLook::Gaia) return kPalettes[8];
    return kPalettes[IndexOf(theme) * 2 + (look == DeckLook::Invert ? 1 : 0)];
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

// `share` of `over` laid on `under`.
uint32_t Blend(uint32_t under, uint32_t over, double share) {
    uint32_t mixed = 0;
    for (int shift = 0; shift < 24; shift += 8) {
        const double value = (under >> shift & 255) * (1.0 - share) + (over >> shift & 255) * share;
        mixed |= static_cast<uint32_t>(value + 0.5) << shift;
    }
    return mixed;
}

bool IsDark(uint32_t rgb) {
    return (rgb >> 16) * 299 + (rgb >> 8 & 255) * 587 + (rgb & 255) * 114 < 128000;
}

bool IsList(const Block& block) {
    return block.type == BlockType::Bullet || block.type == BlockType::Numbered;
}

constexpr float kUncoverMark[][2] = {
    { 44.0f, 19.3f }, { 38.94f, 0.0f }, { 8.14f, 9.59f }, { 0.0f, 40.05f }, { 0.0f, 54.83f }, { 0.0f, 100.0f }, { 41.47f, 100.0f },
    { 41.47f, 54.83f }, { 18.47f, 54.83f }, { 18.43f, 54.55f }, { 18.72f, 27.17f }, { 44.0f, 19.3f },
    { 100.0f, 19.3f }, { 94.94f, 0.0f }, { 64.14f, 9.59f }, { 56.0f, 40.05f }, { 56.0f, 54.83f }, { 56.0f, 100.0f }, { 97.47f, 100.0f },
    { 97.47f, 54.83f }, { 74.47f, 54.83f }, { 74.43f, 54.55f }, { 74.72f, 27.17f }, { 100.0f, 19.3f },
};
// A bold Times' opening mark, as gaia sets it.
constexpr float kGaiaMark[][2] = {
    { 172.0f, 0.0f }, { 70.0f, 34.0f }, { 0.0f, 120.0f }, { 0.0f, 226.0f }, { 0.0f, 294.0f }, { 36.0f, 335.0f }, { 88.0f, 335.0f },
    { 135.0f, 335.0f }, { 170.0f, 300.0f }, { 170.0f, 254.0f }, { 170.0f, 211.0f }, { 142.0f, 181.0f }, { 101.0f, 181.0f },
    { 89.0f, 181.0f }, { 79.0f, 184.0f }, { 70.0f, 188.0f }, { 75.0f, 121.0f }, { 113.0f, 57.0f }, { 180.0f, 14.0f },
    { 446.0f, 0.0f }, { 344.0f, 34.0f }, { 274.0f, 120.0f }, { 274.0f, 226.0f }, { 274.0f, 294.0f }, { 310.0f, 335.0f }, { 362.0f, 335.0f },
    { 409.0f, 335.0f }, { 444.0f, 300.0f }, { 444.0f, 254.0f }, { 444.0f, 211.0f }, { 416.0f, 181.0f }, { 375.0f, 181.0f },
    { 363.0f, 181.0f }, { 353.0f, 184.0f }, { 344.0f, 188.0f }, { 349.0f, 121.0f }, { 387.0f, 57.0f }, { 454.0f, 14.0f },
};
constexpr QuoteMark kUncoverQuote = { "MLCLLLLCZMLCLLLLCZ", kUncoverMark, 100.0f, 100.0f };
constexpr QuoteMark kGaiaQuote = { "MCCCCCCZMCCCCCCZ", kGaiaMark, 454.0f, 335.0f };

} // namespace

BlockKind KindOf(const Block& block) {
    switch (block.type) {
    case BlockType::Heading: return kHeadingKind;
    case BlockType::Bullet:
    case BlockType::Numbered: return kListKind;
    case BlockType::Quote: return kQuoteKind;
    case BlockType::Code: return block.codeLanguage == kMermaidCode ? kPictureKind : kCodeKind;
    case BlockType::MathBlock: return kFormulaKind;
    case BlockType::Table: return kTableKind;
    case BlockType::Rule: return kRuleKind;
    case BlockType::Image: return kPictureKind;
    default: return kTextKind;
    }
}

double SpaceAbove(const DeckStyle& style, const Block& block) {
    if (block.type == BlockType::Anchor) return 0.0;
    const BlockKind kind = KindOf(block);
    return kind == kHeadingKind ? style.headingAbove[std::clamp(block.level, 1, 6) - 1] : style.above[kind];
}

double SpaceBelow(const DeckStyle& style, const Block& block) {
    if (block.type == BlockType::Anchor) return 0.0;
    const BlockKind kind = KindOf(block);
    return kind == kHeadingKind ? style.headingBelow[std::clamp(block.level, 1, 6) - 1] : style.below[kind];
}

double SpaceBetween(const DeckStyle& style, const Block& before, const Block& block) {
    if (IsList(before) && IsList(block) && (before.type == block.type || before.level > 0 || block.level > 0)) {
        if (block.level > before.level) return style.nestedGap;
        double gap = style.itemGap;
        // An item that ends in a paragraph or the like has that one's space below.
        if (!before.children.empty() && !IsList(before.children.back())) gap = std::max(gap, SpaceBelow(style, before.children.back()));
        return gap;
    }
    double above = SpaceAbove(style, block);
    // Slidev's level 2 headings stand apart from the text before them.
    if (style.dashedLinks && block.type == BlockType::Heading && block.level == 2 &&
        (before.type == BlockType::Paragraph || before.type == BlockType::Table || IsList(before))) {
        above = 40.0;
    }
    return std::max(above, SpaceBelow(style, before));
}

const QuoteMark& QuoteMarkOf(DeckTheme theme) {
    return theme == DeckTheme::MarpGaia ? kGaiaQuote : kUncoverQuote;
}

SlideRect QuoteMarkPlace(DeckTheme theme) {
    if (theme != DeckTheme::MarpGaia) return { 0.0, 0.0, 36.0, 36.0 };
    return { 1.1, 11.2, 15.9, 11.7 };   // where the character's ink is in its line
}

double DeckTextPixels(DeckTheme theme) {
    return kStyles[static_cast<size_t>(theme)].text;
}

SlideFrame FrameOf(const Deck& deck, const Slide& slide, const DeckColors& colors) {
    const bool plain = slide.layout == SlideLayout::None;
    const DeckStyle& style = kStyles[plain ? std::size(kStyles) - 1 : static_cast<size_t>(deck.theme)];
    const Edges& edges = kEdges[IndexOf(deck.theme)];
    const double pixel = deck.pixel;
    const bool slidev = IsSlidev(deck.theme);
    SlideFrame frame;
    frame.style = &style;
    frame.pixel = pixel;
    frame.title = style.headings[0];
    frame.titleLine = style.headingLines[0];
    frame.boldTitle = style.bold;
    if (slidev && !plain) frame.lead = { true, false, style.text, style.line, 8.0f };

    const auto title = [&frame](float size, float line) {
        frame.title = size;
        frame.titleLine = line;
        frame.middle = true;
    };
    switch (slide.layout) {
    case SlideLayout::Cover:
    case SlideLayout::Intro:
        title(60.0f, 80.0f);
        if (deck.theme == DeckTheme::SlidevSeriph && slide.layout == SlideLayout::Cover) frame.align = 2;
        break;
    case SlideLayout::Section:
        title(60.0f, 80.0f);
        frame.align = 2;
        break;
    case SlideLayout::Statement:
        title(60.0f, 60.0f);
        frame.align = 2;
        frame.boldTitle = true;
        break;
    case SlideLayout::Fact:
        title(96.0f, 96.0f);
        frame.align = 2;
        frame.boldTitle = true;
        frame.lead = { true, true, 24.0f, 32.0f, 8.0f };
        break;
    case SlideLayout::Quote:
        frame.middle = true;
        frame.lead.above = 16.0f;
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
        frame.wrap = frame.wrap && slide.align == 1;
    }

    double padX = plain ? 0.0 : edges.padX * pixel;
    double padY = plain ? 0.0 : edges.padY * pixel;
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
        frame.columns = true;
        frame.stacked = slide.layout == SlideLayout::TwoColsHeader;
        frame.left = frame.main;
        frame.left.width = frame.main.width * 0.5;
        frame.right = frame.left;
        frame.right.x += frame.left.width;
    }

    for (const bool top : { true, false }) {
        SlideText& text = top ? frame.header : frame.footer;
        text.text = top ? slide.header : slide.footer;
        text.size = edges.edgeSize * pixel;
        text.letters = edges.edgeLetters * pixel;
        const double baseline = LineBaseline(edges.edgeLine, edges.edgeSize) * pixel;
        text.baseline = top ? edges.edgeY * pixel + baseline : deck.height - (edges.edgeY + edges.edgeLine) * pixel + baseline;
        text.x = edges.edgeX * pixel;
        text.width = std::max(rest.width - 2.0 * text.x, 0.0);
        text.align = deck.theme == DeckTheme::MarpUncover ? 2 : 1;
        text.x = text.align == 2 ? rest.x + rest.width * 0.5 : rest.x + text.x;
        text.rgb = colors.roles.muted;
        // gaia cuts its edges off below one line.
        if (!slidev && deck.theme != DeckTheme::MarpGaia) text.pitch = edges.edgeLine * pixel;
    }
    if (slide.number > 0 && slide.number <= deck.names.size()) {
        SlideText& number = frame.number;
        number.text = deck.names[slide.number - 1];
        number.size = edges.numberSize * pixel;
        number.letters = edges.numberLetters * pixel;
        number.baseline = deck.height - (edges.edgeY + edges.numberLine) * pixel + LineBaseline(edges.numberLine, edges.numberSize) * pixel;
        number.width = deck.width * 0.5;
        number.align = 3;
        number.x = deck.width - edges.numberX * pixel;
        number.rgb = colors.number;
        // A footer keeps clear of it.
        if (frame.footer.align == 1) frame.footer.width = std::max(frame.footer.width - 60.0 * pixel, 0.0);
        if (deck.theme == DeckTheme::MarpUncover) frame.corner = std::min(140.0 * pixel, deck.width * 0.25);
    }
    frame.most = frame.main.height;
    // The text of a full slide of uncover's reaches past its header, footer and number; what has to be made
    // smaller goes up to them only.
    if (deck.theme == DeckTheme::MarpUncover) {
        const double line = (edges.edgeY + edges.edgeLine + 4.0) * pixel;
        const bool above = !frame.header.text.empty();
        const bool below = !frame.footer.text.empty() || !frame.number.text.empty();
        const double least = std::max(line, padY);
        // Both, so that what fits stays in the middle.
        if ((above || below) && frame.main.height > 2.0 * (least - padY) + kLeastRoom) {
            frame.main.top = least;
            frame.main.height = deck.height - 2.0 * least;
        }
    }
    return frame;
}

SlideText EdgeLine(const SlideText& text, const std::vector<std::string>& lines, size_t line, bool footer) {
    SlideText one = text;
    one.text = lines[line];
    one.baseline += text.pitch * (static_cast<double>(line) - (footer ? static_cast<double>(lines.size() - 1) : 0.0));
    return one;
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
    const bool slidev = IsSlidev(deck.theme);
    const bool gaia = deck.theme == DeckTheme::MarpGaia;
    const bool uncover = deck.theme == DeckTheme::MarpUncover;
    DeckColors colors;
    Colors& c = colors.roles;
    c = MakeColors(PdfOptions());
    colors.background = palette.background;
    c.text = c.heading = palette.text;
    colors.title = palette.title;
    c.link = palette.link;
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
        std::memcpy(c.tokens + 1, gaia ? kGaiaTokens : kDarkTokens, sizeof(kDarkTokens));
        c.inserted = gaia ? 0x2E4A3A : 0x033A16;
        c.deleted = gaia ? 0x5B3A3A : 0x67060C;
    }
    if (palette.dark) {
        std::memcpy(c.alerts + 1, gaia ? kGaiaAlerts : kDarkAlerts, sizeof(kDarkAlerts));
        std::memcpy(c.alertTitles + 1, gaia ? kGaiaAlerts : kDarkAlerts, sizeof(kDarkAlerts));
        // No colour is far enough from gaia's blue.
        if (look == DeckLook::Gaia) std::fill(std::begin(c.alertTitles) + 1, std::end(c.alertTitles), palette.text);
    }
    if (slidev) {
        std::memcpy(c.tokens + 1, kVitesse[palette.dark], sizeof(kVitesse[0]));
        c.plainCode = c.tokens[0] = palette.dark ? 0xDBD7CA : 0x393A34;
        colors.plainLinks = true;
        if (deck.theme == DeckTheme::SlidevSeriph) {
            c.quoteBar = 0x5D8392;
            if (slide.layout != SlideLayout::Cover && slide.layout != SlideLayout::Intro && slide.layout != SlideLayout::None) colors.title = 0x5D8392;
        }
    }
    uint32_t head = gaia ? c.text : kGround;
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
        colors.plainLinks = colors.plainLinks && theme.linkColor < 0;
        take(c.rule, theme.accentColor);
        take(c.quoteBar, theme.accentColor);
        for (uint32_t* fill : { &c.codeFill, &c.codeTile, &c.tableFill, &c.mathTile }) take(*fill, theme.palette.surface);
        take(c.border, theme.palette.border);
        take(c.muted, theme.palette.muted);
        // A company's colours have a head of theirs: its surface, or in gaia its text's colour.
        if (gaia) take(head, theme.palette.fg);
        else take(head, theme.palette.surface);
        // Code in the company's text colour stands on the company's surface.
        if (theme.palette.surface >= 0 && IsDark(static_cast<uint32_t>(theme.palette.surface)) != palette.darkCode) {
            const Colors plain = MakeColors(PdfOptions());
            std::memcpy(c.tokens + 1, palette.darkCode ? plain.tokens + 1 : kDarkTokens, sizeof(kDarkTokens));
            c.plainCode = c.tokens[0] = theme.palette.fg >= 0 ? c.text : palette.darkCode ? 0x1F2328u : 0xF0F6FCu;
            c.codeText = c.plainCode;
            c.inserted = palette.darkCode ? plain.inserted : 0x033A16;
            c.deleted = palette.darkCode ? plain.deleted : 0x67060C;
        }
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
        if (gaia && slide.background < 0) {
            colors.hasGradient = true;
            colors.gradient[0] = Blend(colors.background, 0x888888, 0.02);
            colors.gradient[1] = Blend(colors.background, 0xFFFFFF, 0.05);
        }
    }
    if (slide.light && slide.pictureShown) c.text = c.heading = colors.title = 0xFFFFFF;
    for (uint32_t* fill : { &c.tableFill, &c.quoteFill, &c.mathTile }) {
        if (*fill == kGround) *fill = colors.background;
    }
    if (colors.plainLinks) c.link = c.text;
    // On a cover the film over the picture is what the text is laid on.
    colors.lead = Blend(slide.shade && slide.pictureShown ? 0x606060 : colors.background, c.text, 0.5);
    if (slide.light && slide.pictureShown) colors.lead = 0xD0D0D0;
    colors.small = slidev || deck.theme == DeckTheme::MarpDefault ? c.quoteText : c.heading;
    if (slidev) colors.small = Blend(colors.background, c.text, 0.4);
    colors.head = head == kGround ? colors.background : head;
    colors.headText = gaia ? palette.background : c.text;
    colors.stripe = c.tableFill;
    colors.grid = c.border;
    colors.blockBorder = deck.theme == DeckTheme::MarpDefault ? c.border : c.codeTile;
    if (uncover) colors.corner = Blend(colors.background, c.text, 0.05);
    if (options.blackText) {
        for (uint32_t* color : { &c.text, &c.heading, &c.link, &c.rule, &c.quoteBar, &c.codeText, &c.codeFill, &c.codeTile, &c.tableFill,
                                 &c.border, &c.quoteFill, &c.quoteText, &c.mark, &c.mathTile, &c.plainCode, &c.inserted, &c.deleted,
                                 &c.muted, &colors.title, &colors.number, &colors.small, &colors.lead, &colors.corner, &colors.head,
                                 &colors.headText, &colors.stripe, &colors.grid, &colors.blockBorder }) {
            *color = Grey(*color);
        }
        // Text on the head's black.
        if (gaia) colors.headText = 0xFFFFFF;
        for (uint32_t& color : c.alerts) color = Grey(color);
        for (uint32_t& color : c.alertTitles) color = Grey(color);
        for (uint32_t& color : c.tokens) color = Grey(color);
    }
    colors.dark = IsDark(colors.background);
    return colors;
}

void DiagramPalette(const DeckColors& colors, PdfTheme::Palette& palette) {
    if (!colors.dark) return;
    const Colors& c = colors.roles;
    palette = PdfTheme::Palette();
    palette.fg = palette.line = static_cast<int32_t>(c.text);
    palette.muted = static_cast<int32_t>(c.muted);
    palette.surface = static_cast<int32_t>(Blend(colors.background, c.text, 0.1));
    palette.surfaceAlt = static_cast<int32_t>(colors.background);
    palette.border = palette.accent = static_cast<int32_t>(Blend(colors.background, c.link, 0.85));
    palette.note = static_cast<int32_t>(IsDark(c.mark) ? c.mark : Blend(colors.background, c.text, 0.2));
}

bool HasTitleSlide(const Deck& deck, const std::vector<Block>& blocks) {
    if (deck.slides.empty()) return false;
    const Slide& slide = deck.slides.front();
    switch (slide.layout) {
    case SlideLayout::Lead:
    case SlideLayout::Cover:
    case SlideLayout::Intro: return true;
    case SlideLayout::Default:
    case SlideLayout::Center: break;
    default: return false;
    }
    size_t others = 0;
    bool titled = false;
    for (const SlideColumn& column : slide.columns) {
        for (uint32_t index = column.first; index < column.last; index++) {
            const Block& block = blocks[index];
            if (block.type == BlockType::Anchor) continue;
            if (!titled) {
                if (block.type != BlockType::Heading || block.level != 1) return false;
                titled = true;
            } else if ((block.type != BlockType::Paragraph && block.type != BlockType::Image && block.type != BlockType::Heading) || ++others > 2) {
                return false;
            }
        }
    }
    return titled;
}

void ThemeEdges(const Deck& deck, size_t index, const PdfOptions& options, const SlideFrame& frame, const DeckColors& colors,
    std::vector<std::string>& text, std::vector<SlideText>& lines) {
    const PdfTheme& theme = options.theme;
    const Slide& slide = deck.slides[index];
    if (!HasThemeBands(theme) || slide.skipped || (index == 0 && deck.titled)) return;
    const std::string* const fields[6] = { &theme.headerLeft, &theme.headerCenter, &theme.headerRight, &theme.footerLeft, &theme.footerCenter,
        &theme.footerRight };
    const ThemeDocument document{ deck.title, deck.meta.author, deck.meta.subject, deck.meta.date };
    const Edges& edges = kEdges[IndexOf(deck.theme)];
    const double side = std::max(edges.edgeX, 25.0f) * deck.pixel;
    const double whole = std::max(deck.width - 2.0 * side, 0.0);
    text.reserve(6);   // the lines view them
    for (size_t edge = 0; edge < 2; edge++) {
        const bool top = edge == 0;
        if (top ? !frame.header.text.empty() : !frame.footer.text.empty() || !frame.number.text.empty()) continue;
        const std::string* const* const three = fields + edge * 3;
        const int used = !three[0]->empty() + !three[1]->empty() + !three[2]->empty();
        for (size_t at = 0; at < 3; at++) {
            if (three[at]->empty()) continue;
            SlideText line = top ? frame.header : frame.footer;
            text.push_back(ThemeFieldText(*three[at], document, index + 1, deck.slides.size(), whole));
            line.text = text.back();
            line.width = used > 1 ? whole / 3.0 : whole;
            line.align = static_cast<uint8_t>(at + 1);
            line.x = at == 0 ? side : at == 1 ? deck.width * 0.5 : deck.width - side;
            line.rgb = colors.roles.muted;
            lines.push_back(line);
        }
    }
}

} // namespace TinyPdf::Internal
