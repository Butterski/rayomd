// SPDX-License-Identifier: Apache-2.0

#include "style_colors.h"

#include "../common/exact_math.h"

#include <algorithm>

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
    Colors c = kStyleColors;
    const auto take = [](uint32_t& color, int32_t themed) {
        if (themed >= 0) color = static_cast<uint32_t>(themed);
    };
    const PdfTheme::Palette& palette = theme.palette;
    take(c.text, palette.fg);
    take(c.heading, theme.headingColor);
    take(c.link, theme.linkColor);
    take(c.rule, theme.accentColor);
    take(c.quoteBar, theme.accentColor);
    take(c.codeText, palette.fg);
    for (uint32_t* fill : { &c.codeFill, &c.codeTile, &c.tableFill, &c.mathTile }) take(*fill, palette.surface);
    take(c.border, palette.border);
    take(c.muted, palette.muted);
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
