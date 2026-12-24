// SPDX-License-Identifier: Apache-2.0

#include "pdf_page_row.h"

#include "../common/text_utils.h"
#include "embeds.h"
#include "markdown_parser.h"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

namespace TinyPdf::Internal {

bool ReadPdfPageRange(std::string_view source, PdfPageRange& range) {
    if (source.find('#') == std::string_view::npos) return false;    // most sources, a word at a time
    const size_t mark = source.rfind('#');
    const std::string_view fragment = source.substr(mark + 1);
    range.several = fragment.substr(0, 6) == "pages=";
    if (!range.several && fragment.substr(0, 5) != "page=") return false;
    range.pathLength = mark;
    const char* at = fragment.data() + (range.several ? 6 : 5);
    const char* const end = fragment.data() + fragment.size();
    constexpr uint32_t kMaxPageNumber = 1u << 30;
    const auto number = [&](uint32_t& value) {
        const std::from_chars_result read = std::from_chars(at, end, value);
        at = read.ptr;
        return read.ec == std::errc() && value != 0 && value <= kMaxPageNumber;
    };
    if (!number(range.first)) return false;
    range.last = range.first;
    if (range.several && at != end && *at == '-') {
        at++;
        if (at == end) range.last = PdfPageRange::kToTheEnd;
        else if (!number(range.last)) return false;
    }
    // More may follow, as in "#page=3&zoom=100", which viewers know.
    return range.last >= range.first && (at == end || *at == '&');
}

namespace {

bool ReadSeveral(const ImageSource& image, PdfPageRange& range) { return ReadPdfPageRange(image.src, range) && range.several; }

bool NamesSeveral(const ImageSource& image) {
    PdfPageRange range;
    return ReadSeveral(image, range);
}

// Makes `image`, of several pages or one of them already, that of `page`.
void NamePage(ImageSource& image, const PdfPageRange& range, uint32_t page) {
    image.src.resize(range.pathLength);
    image.src += "#page=" + std::to_string(page);
}

struct RowOfPages {
    const PageRowHost& host;
    std::vector<ImageSource> images;

    bool CanShow(const ImageSource& image, uint32_t base, uint32_t* pages) const {
        KeepImageBase(image, base);
        const bool can = host.canShow(host.renderer, host.winAnsi ? RayoMd::Text::WinAnsiToUtf8(image.src) : image.src, image, pages);
        ForgetImageBase(image);
        return can;
    }
    bool Add(const ImageSource& source, const std::string& alt);
};

// Adds the pages `source` names, or the image as it is; false when one cannot be shown.
bool RowOfPages::Add(const ImageSource& source, const std::string& alt) {
    ImageSource image = source;
    image.row.clear();
    image.alt = alt;
    const uint32_t base = EmbedImageBase(source);
    PdfPageRange range;
    if (!ReadSeveral(source, range)) {
        images.push_back(std::move(image));
        return CanShow(images.back(), base, nullptr);
    }
    for (uint32_t page = range.first; page <= range.last; page++) {
        NamePage(image, range, page);
        uint32_t pages = 0;
        if (!CanShow(image, base, range.last == PdfPageRange::kToTheEnd ? &pages : nullptr)) return false;
        if (pages != 0) range.last = pages;
        if (range.last - range.first >= kMaxPdfPagesOfAnImage) return false;
        // Each page is a figure of its own to a screen reader.
        if (range.last != range.first && !alt.empty()) image.alt = alt + " (" + std::to_string(page) + ')';
        images.push_back(image);
    }
    return true;
}

} // namespace

bool FirstOfPages(const ImageSource& source, ImageSource& first) {
    PdfPageRange range;
    if (!ReadSeveral(source, range)) return false;
    first = source;
    first.row.clear();
    NamePage(first, range, range.first);
    KeepImageBase(first, EmbedImageBase(source));
    return true;
}

bool ShowPagesAsRow(const Block& block, const PageRowHost& host) {
    const std::vector<ImageSource>& others = block.image->row;
    if (!NamesSeveral(*block.image) && std::none_of(others.begin(), others.end(), NamesSeveral)) return false;
    RowOfPages pages{ host, {} };
    if (!pages.Add(*block.image, block.text)) return false;
    for (const ImageSource& other : others) if (!pages.Add(other, other.alt)) return false;
    std::vector<ImageSource>& shown = pages.images;
    Block row;
    row.type = block.type;
    row.way = block.way;
    row.align = others.empty() && block.align == 0 ? 2 : block.align;    // centred, as an image alone is
    row.text = shown.front().alt;
    row.image = std::make_unique<ImageSource>(std::move(shown.front()));
    row.image->row.assign(std::make_move_iterator(shown.begin() + 1), std::make_move_iterator(shown.end()));
    // An embedded note's images are found in its folder by their address.
    const uint32_t base = EmbedImageBase(*block.image);
    KeepImageBase(*row.image, base);
    for (const ImageSource& image : row.image->row) KeepImageBase(image, base);
    host.showRow(host.renderer, row);
    ForgetImageBase(*row.image);
    for (const ImageSource& image : row.image->row) ForgetImageBase(image);
    return true;
}

} // namespace TinyPdf::Internal
