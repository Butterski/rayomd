// SPDX-License-Identifier: Apache-2.0

#pragma once

// A theme's header, footer and cover page as PDF content operators. Kept apart from the engine
// (tiny_pdf.cpp), which sits at GCC's inlining limit: there, this cold code moved what the hot
// paths inline. Text is UTF-8; the renderer that owns the font measures and writes it.

#include "rayomd/tiny_pdf.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// The font a theme's text is shown in, as the renderer that owns it measures and writes it.
class ThemeTextFont {
public:
    virtual ~ThemeTextFont() = default;
    virtual double Width(std::string_view utf8, double size, bool bold) const = 0;
    // A text object showing `utf8` from (x, baseline), ending with a line feed.
    virtual void Emit(std::string& out, std::string_view utf8, double x, double baseline, double size, bool bold) const = 0;
    // What ends text cut short, UTF-8.
    virtual std::string_view Ellipsis() const = 0;
};

// What a theme's text tells of the document: its title (the front matter's, else the first
// heading's), author, subject and date.
struct ThemeDocument {
    std::string_view title;
    std::string_view author;
    std::string_view subject;
    std::string_view date;
};

struct ThemePage {
    double width = 0.0;
    double height = 0.0;   // the top edge, where the header goes
    double margin = 0.0;
    // Long pages (PdfPageSize::autoHeight): the bottom of each page's box, above which the footer
    // goes; nullptr for pages from 0 up.
    const double* bottoms = nullptr;
};

// The theme's logo among the document's images, /Im(index + 1); index -1 when there is none.
struct ThemeLogoImage {
    int index = -1;
    double aspect = 1.0;   // width over height
};

inline bool HasThemeBands(const PdfTheme& theme) {
    return !theme.headerLeft.empty() || !theme.headerCenter.empty() || !theme.headerRight.empty() ||
        !theme.footerLeft.empty() || !theme.footerCenter.empty() || !theme.footerRight.empty();
}

// The header and footer of every page, one content stream each: text in `mutedColor` (the theme
// palette's, PDF colour operands; empty for grey) in the middle of the top and bottom margin, at its
// left, centre and right, shortened with an ellipsis to fit its share of the line; {title},
// {author}, {subject}, {date}, {page} and {pages} replaced (a field's text up to about 4.4 bytes a
// point of the line, more than any normal text can show there), and a field that is just {logo}
// showing the logo. With `pageNumbers` an empty footer centre shows "{page}".
std::vector<std::string> ThemeBandStreams(const PdfTheme& theme, bool pageNumbers, const ThemeDocument& document,
    size_t pages, const ThemePage& page, const ThemeLogoImage& logo, const ThemeTextFont& font, std::string_view mutedColor);

// A field's text on page `page` of `pages`, its placeholders but {logo} replaced, cut where it is longer
// than a line `width` points wide can show.
std::string ThemeFieldText(std::string_view field, const ThemeDocument& document, size_t page, size_t pages, double width);

// The cover page's content stream, centred: the logo, the title in `headingColor` over a short
// rule in `ruleColor` (PDF colour operands), the subject, and the author and the date near the
// foot, the subject and the date in `mutedColor` and the author in `textColor` (the theme palette's;
// empty for their greys). What the document does not give is left out.
std::string ThemeCoverStream(const ThemeDocument& document, const ThemePage& page, const ThemeLogoImage& logo,
    const ThemeTextFont& font, std::string_view headingColor, std::string_view ruleColor, std::string_view textColor,
    std::string_view mutedColor);

} // namespace TinyPdf::Internal
