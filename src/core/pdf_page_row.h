// SPDX-License-Identifier: Apache-2.0

#pragma once

// Which pages of a PDF file an image of the Markdown names, and how several stand in a row (docs/development/pdf_pages.md).
// The pages themselves are pdf_page.h's. Built at -Os.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace TinyPdf::Internal {

struct Block;
struct ImageSource;

// The page or pages an image's source names after the file: "annex.pdf#page=3", "annex.pdf#pages=2-9" and
// "annex.pdf#pages=2-", to the last one. From 1.
struct PdfPageRange {
    size_t pathLength = 0;    // of the source, before the '#'
    uint32_t first = 0;
    uint32_t last = 0;        // kToTheEnd without an end
    bool several = false;     // "#pages="

    static constexpr uint32_t kToTheEnd = UINT32_MAX;
};
// False for a source that names no page, or none that could be: page 0, an end before the start.
bool ReadPdfPageRange(std::string_view source, PdfPageRange& range);

// The most pages one image shows, and all those of a document that name several: a line of Markdown is a thousand pages.
constexpr uint32_t kMaxPdfPagesOfAnImage = 1000;
constexpr uint32_t kMaxPdfPagesInRows = 20000;

// For an image that names several pages, `first`: the same of the first one, to measure. Until ForgetImageBase(first) it is
// found where `source` is.
bool FirstOfPages(const ImageSource& source, ImageSource& first);

// What ShowPagesAsRow asks of a renderer, by functions as it has two.
struct PageRowHost {
    void* renderer;
    bool winAnsi;    // its blocks' text is, not UTF-8
    // Whether it can show `image`, whose source is `utf8` in UTF-8. `pages`, if any, gets the page count of the file when the
    // image is a page of a PDF: that takes reading its whole page tree.
    bool (*canShow)(void* renderer, const std::string& utf8, const ImageSource& image, uint32_t* pages);
    void (*showRow)(void* renderer, const Block& row);
};

// Shows `block`, an image or a row of images of which one or more name several pages, with an image for each page: a row,
// as the images of one paragraph are, so that as many stand side by side as their width allows, and pages as wide as the
// text one below the other. False, with nothing shown, when none names several pages or an image cannot be shown.
bool ShowPagesAsRow(const Block& block, const PageRowHost& host);

} // namespace TinyPdf::Internal
