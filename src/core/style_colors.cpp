// SPDX-License-Identifier: Apache-2.0

#include "style_colors.h"

#include "../common/exact_math.h"

#include <algorithm>
#include <cstring>

namespace TinyPdf::Internal {

uint32_t Grey(uint32_t rgb) {
    const double r = ((rgb >> 16) & 255) / 255.0;
    const double g = ((rgb >> 8) & 255) / 255.0;
    const double b = (rgb & 255) / 255.0;
    const long long luminance = RayoMd::ExactMath::LlRound((0.299 * r + 0.587 * g + 0.114 * b) * 1000.0);
    if (luminance < 500) return 0;
    const uint32_t level = static_cast<uint32_t>(RayoMd::ExactMath::LlRound(static_cast<double>(luminance) / 1000.0 * 255.0));
    return std::min<uint32_t>(level, 255) * 0x010101u;
}

Colors MakeColors(const PdfOptions& options) {
    const PdfTheme& theme = options.theme;
    const auto pick = [](int32_t themed, uint32_t style) { return themed >= 0 ? static_cast<uint32_t>(themed) : style; };
    Colors c{};
    c.text = pick(theme.palette.fg, 0x141414);
    c.heading = pick(theme.headingColor, 0x050505);
    c.link = pick(theme.linkColor, 0x0D4DAD);
    c.rule = pick(theme.accentColor, 0xADADAD);
    c.quoteBar = pick(theme.accentColor, 0x739EB8);
    c.codeText = pick(theme.palette.fg, 0x2E2E2B);
    c.codeFill = pick(theme.palette.surface, 0xF0F0EB);
    c.codeTile = pick(theme.palette.surface, 0xF2F2ED);
    c.tableFill = pick(theme.palette.surface, 0xE8EDF2);
    c.border = pick(theme.palette.border, 0xB8B8B8);
    c.quoteFill = 0xF0F2F5;
    c.quoteText = 0x2E383F;
    c.mark = 0xFFF8C5;
    c.mathTile = pick(theme.palette.surface, 0xF7F7F2);
    c.plainCode = 0x1F1F1F;
    c.inserted = 0xDAFBE1;
    c.deleted = 0xFFEBE9;
    c.muted = pick(theme.palette.muted, 0x737373);   // the PDF's bands: 0.45 grey
    const uint32_t alerts[8] = { 0x739EB8, 0x0A69D9, 0x1A8038, 0x824FDE, 0x996600, 0xD1242E, 0x00949E, 0x808080 };
    // The titles: the bars' colours, darkened where they had less than WCAG's 4.5:1 on quoteFill.
    const uint32_t titles[8] = { 0x739EB8, 0x0A69D9, 0x197D37, 0x824FDE, 0x946300, 0xD1242E, 0x007982, 0x6D6D6D };
    const uint32_t tokens[10] = { 0x1F1F1F, 0x59636E, 0x0A3069, 0x0550AE, 0xCF222E, 0x6639BA, 0x953800, 0x116329,
                                  0x82071E, 0x8250DF };
    std::memcpy(c.alerts, alerts, sizeof(alerts));
    std::memcpy(c.alertTitles, titles, sizeof(titles));
    std::memcpy(c.tokens, tokens, sizeof(tokens));
    if (options.blackText) {
        for (uint32_t* color : { &c.text, &c.heading, &c.link, &c.rule, &c.quoteBar, &c.codeText, &c.codeFill, &c.codeTile,
                                 &c.tableFill, &c.border, &c.quoteFill, &c.quoteText, &c.mark, &c.mathTile, &c.plainCode,
                                 &c.inserted, &c.deleted, &c.muted }) {
            *color = Grey(*color);
        }
        for (uint32_t& color : c.alerts) color = Grey(color);
        for (uint32_t& color : c.alertTitles) color = Grey(color);
        for (uint32_t& color : c.tokens) color = Grey(color);
    }
    return c;
}

} // namespace TinyPdf::Internal
