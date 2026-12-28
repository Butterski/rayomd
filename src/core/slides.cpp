// SPDX-License-Identifier: Apache-2.0

#include "slides.h"

#include "deck_looks.h"
#include "highlight.h"
#include "html.h"
#include "photo_fit.h"
#include "text_way.h"
#include "../common/exact_math.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace TinyPdf {

using namespace Internal;

namespace {

using namespace std::string_view_literals;

constexpr double kFar = 1e15;
constexpr int kLayouts = 5;              // of a slide in as many columns, at most
constexpr double kLeastScale = 0.02;     // of the theme's size
constexpr double kTitleFloor = 0.7;      // a full slide's title is no smaller than this share of its size
constexpr double kColumnsBelow = 0.55;   // long lists stand in columns where the text would be smaller
constexpr int kMostColumns = 3;
constexpr size_t kColumnItems = 8;       // items a list has at least that is worth columns

bool IsItem(const Block& block) {
    return block.type == BlockType::Bullet || block.type == BlockType::Numbered;
}

class DeckRenderer final : public SlidePictures {
public:
    DeckRenderer(const SlideHost& host, Deck& deck, const PdfOptions& options, DeckGeometry* geometry)
        : h(host), deck_(deck), options_(options), geometry_(geometry), flow_(host.fonts, *this, host.footnotes, options, geometry != nullptr ? geometry->plainMath : nullptr) {
        flow_.linked = geometry == nullptr;
    }

    bool Render();

    bool Image(const ImageSource& source, SlideImage& image) override;
    bool Diagram(std::string_view source, SlideImage& image) override;

private:
    // A column of the slide: its place, and what the flow and `placed_` hold of it.
    struct Part {
        SlideSlot slot = SlideSlot::Main;
        SlideRect box;
        SlideFlow::Point from, to;
        size_t placed = 0;
        size_t pictures = 0;
        double used = 0.0;               // its height with the spaces the theme has around its blocks
        double foot = 0.0;               // of which below the last
        double shift = 0.0;              // how far to the right it stands in its box
    };

    void DrawSlide(size_t index);
    void DrawBackground(SlidePainter& painter, const std::vector<SlideImage>& pictures);
    void DrawLink(SlidePainter& painter);
    void DrawThemeEdges(SlidePainter& painter);
    void BreakEdge(const SlideText& text, std::vector<std::string>& lines);
    int Vector(const std::string& svg);

    void LayOut();
    double LayOutIn(int columns, bool more);
    void Lay(double shrink, int columns, bool draw);
    void LayPart(Part& part, int columns);
    uint32_t LayItems(uint32_t first, uint32_t last, const FlowBox& box, int columns);
    void Fit(const SlideFlow::Point& from, size_t first, double right);
    RAYOMD_HOT_INLINE void LayBlock(uint32_t index, const Block* before, const FlowBox& box) {
        if (!flow_.OfRight()) LayTurned(index, before, box);
        else TurnBlock(index, before, box);
    }
    void TurnBlock(uint32_t index, const Block* before, const FlowBox& box);
    void LayTurned(uint32_t index, const Block* before, const FlowBox& box);
    void LayNotes();
    double Used() const;
    double LowerCap(double excess) const;
    void PlaceParts(double available, double used);
    void Keep();
    PlacedBlock& Note(uint32_t block, const FlowBox& box, double top);
    void NotePlaces(uint32_t block, bool nested);
    size_t Page() const { return h.pageStarts.size() - 1; }

    const SlideHost& h;
    Deck& deck_;
    const PdfOptions& options_;
    DeckGeometry* const geometry_;
    SlideFlow flow_;
    bool formulas_ = false;

    // The slide being drawn.
    Slide* slide_ = nullptr;
    size_t index_ = 0;
    DeckColors colors_;
    SlideFrame frame_;
    SlideEdges edges_;
    PdfTheme::Palette palette_;          // its diagrams'
    std::vector<Part> parts_;
    std::vector<PlacedBlock> placed_;
    size_t tables_ = 0;                  // the geometry's before this slide
    uint32_t title_ = kNoSourceLine;     // the block that is its first heading
    double unit_ = 1.0;                  // the points of a theme's pixel
    double titleUnit_ = 1.0;             // and in its title
    double cap_ = kFar;                  // how high a picture may be, in points
    uint8_t part_ = 0;
    bool columned_ = false;              // a list of it is long enough for columns
    double listRight_ = 0.0;   // where the lists in columns of the part being laid out end
    std::vector<uint32_t> notes_;        // the footnotes it refers to first, in the order found
    std::vector<bool> noted_;            // those of the slides so far
    std::unordered_map<const ImageSource*, SlideImage> images_;       // resolved once each
    std::unordered_map<const char*, SlideImage> diagrams_;            // by their text's place; index -1: its source is shown
};

bool DeckRenderer::Render() {
    if (h.sourceMap != nullptr) h.sourceMap->clear();
    if (geometry_ != nullptr) {
        geometry_->slides.assign(deck_.slides.size(), {});
        geometry_->edges.assign(deck_.slides.size(), {});
    }
    noted_.assign(h.footnotes.notes.size(), false);
    for (size_t index = 0; index < deck_.slides.size(); index++) {
        if (options_.cancel != nullptr && options_.cancel->load(std::memory_order_relaxed)) break;
        if (index > 0) h.call(h.renderer, SlideCall::NewPage, nullptr);
        DrawSlide(index);
        if (geometry_ == nullptr && h.fonts.MetRight()) break;   // all of it is laid out again
    }
    return formulas_;
}

bool DeckRenderer::Image(const ImageSource& source, SlideImage& image) {
    const auto [known, added] = images_.try_emplace(&source);
    if (added) {
        SlidePicture request;
        request.path = &source.src;
        request.source = &source;
        if (h.call(h.renderer, SlideCall::Picture, &request)) known->second = request.image;
        else known->second.index = -1;
    }
    image = known->second;
    return image.index >= 0;
}

bool DeckRenderer::Diagram(std::string_view source, SlideImage& image) {
    const auto [known, added] = diagrams_.try_emplace(source.data());
    if (added) {
        SlidePicture request;
        request.text = source;
        request.palette = &palette_;
        if (h.call(h.renderer, SlideCall::Diagram, &request)) known->second = request.image;
        else known->second.index = -1;
    }
    image = known->second;
    return image.index >= 0;
}

// An SVG of the slide's own as an image; -1 for none.
int DeckRenderer::Vector(const std::string& svg) {
    SlidePicture request;
    request.text = svg;
    return h.call(h.renderer, SlideCall::Vector, &request) ? request.image.index : -1;
}

// ---------------------------------------------------------------------------------------------
// The slide

void DeckRenderer::DrawSlide(size_t index) {
    index_ = index;
    slide_ = &deck_.slides[index];
    if (options_.pageNumbers && slide_->number == 0) slide_->number = static_cast<uint32_t>(index + 1);
    // The pictures first: whether one can be shown decides the text's colours.
    std::vector<SlideImage> pictures;
    slide_->pictureShown = false;
    ImageSource covering, sized;   // what PhotoFitter reads of them
    covering.heightHint = kCoversRoom;
    sized.heightHint = kKeepsPixels;
    for (const DeckPicture& picture : slide_->pictures) {
        SlidePicture request;
        request.path = picture.src.get();
        request.source = picture.fit == DeckPicture::Fit::Size ? &sized : &covering;
        if (!h.call(h.renderer, SlideCall::Picture, &request)) request.image.index = -1;
        slide_->pictureShown = slide_->pictureShown || request.image.index >= 0;
        pictures.push_back(request.image);
    }
    colors_ = ColorsOf(deck_, *slide_, options_);
    frame_ = FrameOf(deck_, *slide_, colors_);
    edges_ = SlideEdges();
    BreakEdge(frame_.header, edges_.header);
    BreakEdge(frame_.footer, edges_.footer);
    // Between uncover's header and footer, both ways alike, so that what fits stays in the middle.
    const size_t more = std::max<size_t>(std::max(edges_.header.size(), edges_.footer.size()), 1) - 1;
    if (deck_.theme == DeckTheme::MarpUncover && more > 0) {
        const double less = std::min(static_cast<double>(more) * frame_.header.pitch, frame_.main.height * 0.25);
        frame_.main.top += less;
        frame_.main.height -= 2.0 * less;
    }
    palette_ = options_.theme.palette;
    DiagramPalette(colors_, palette_);
    LayOut();
    if (geometry_ != nullptr) {
        geometry_->slides[index] = std::move(placed_);
        geometry_->edges[index] = std::move(edges_);
        placed_ = {};
        return;
    }
    Keep();
    SlidePainter painter(h.content, h.fonts, deck_.height, h.glyphs);
    DrawBackground(painter, pictures);
    DrawLink(painter);
    painter.Paint(flow_, deck_.theme);
    if (slide_->layout == SlideLayout::End && slide_->columns.empty()) {
        SlideText end;
        end.text = "END";
        end.x = deck_.width * 0.5;
        end.size = frame_.style->text * frame_.pixel;
        end.letters = 2.0 * frame_.pixel;
        end.baseline = deck_.height * 0.5 + end.size * 0.35;
        end.width = deck_.width;
        end.align = 2;
        end.rgb = colors_.roles.text;
        painter.Line(end);
    }
    if (frame_.corner > 0.0) painter.Triangle(frame_.corner, deck_.width, colors_.corner);
    for (size_t line = 0; line < edges_.header.size(); line++) painter.Line(EdgeLine(frame_.header, edges_.header, line, false));
    for (size_t line = 0; line < edges_.footer.size(); line++) painter.Line(EdgeLine(frame_.footer, edges_.footer, line, true));
    painter.Line(frame_.number);
    DrawThemeEdges(painter);
    formulas_ = formulas_ || painter.formulas;
}

// The header or footer `text` in as many lines as it takes and may have, broken at blanks; the last is cut short by
// what draws it where it has no room.
void DeckRenderer::BreakEdge(const SlideText& text, std::vector<std::string>& lines) {
    if (text.text.empty() || text.width <= 0.0) return;
    const auto widthOf = [&](std::string_view shown) { return h.fonts.LineWidth(shown, text.size, text.letters); };
    std::string_view rest = text.text;
    while (static_cast<int>(lines.size()) + 1 < (text.pitch > 0.0 ? kEdgeLines : 1) && widthOf(rest) > text.width) {
        size_t end = 0;
        for (size_t blank = rest.find(' '); blank != std::string_view::npos; blank = rest.find(' ', blank + 1)) {
            if (widthOf(rest.substr(0, blank)) > text.width) break;
            end = blank;
        }
        if (end == 0) break;
        lines.emplace_back(rest.substr(0, end));
        rest.remove_prefix(end + 1);
    }
    lines.emplace_back(rest);
    if (!flow_.OfRight()) return;
    // Each line runs as the first letter of all of them does: a mark that shows nothing tells so.
    const char* const mark = WayOf(text.text, false) == TextWay::Right ? "\xE2\x80\x8F" : "\xE2\x80\x8E";
    for (size_t line = 1; line < lines.size(); line++) lines[line].insert(0, mark);
}

std::string Fixed(double value) {
    std::string text;
    RayoMd::Text::AppendFixed2(text, value);
    return text;
}

std::string Hex(uint32_t rgb) {
    std::string text = "#";
    for (int shift = 20; shift >= 0; shift -= 4) text += "0123456789ABCDEF"[rgb >> shift & 15];
    return text;
}

// The film over a cover's pictures as an SVG: black, its opacity from kShadeTop to kShadeFoot. A drawing has none that
// changes along a line, but a picture two pixels wide has, in 52 steps, each a level of 255. In PNG pages bands do that
// end between pixels, as they do at 144 dpi: a third of the time.
std::string Shade(const Deck& deck, int dpi) {
    constexpr int kBands = 54;   // of 10 points
    if (dpi <= 0 || dpi * 10 % 72 != 0) {
        return "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"160\" height=\"90\"><image width=\"160\" height=\"90\" "
               "preserveAspectRatio=\"none\" href=\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAIAAAA0CAQAAAAKnCEfAAAAFElEQVR42mNgCGUI"
               "ZWJgZGAcuQQAEiMBdxYympEAAAAASUVORK5CYII=\"/></svg>";
    }
    std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" + Fixed(deck.width) + "pt\" height=\"540pt\" viewBox=\"0 0 " + Fixed(deck.width) + " 540\">";
    for (int band = 0; band < kBands; band++) {
        const long long opacity = RayoMd::ExactMath::LlRound((kShadeTop + (kShadeFoot - kShadeTop) * (band + 0.5) / kBands) * 1000.0);
        svg += "<rect y=\"" + std::to_string(band * 10) + "\" width=\"" + Fixed(deck.width) + "\" height=\"10\" fill-opacity=\"." + std::to_string(opacity) + "\"/>";
    }
    return svg + "</svg>";
}

void DeckRenderer::DrawBackground(SlidePainter& painter, const std::vector<SlideImage>& pictures) {
    const double width = deck_.width;
    const double height = deck_.height;
    // PNG pages are white before anything is drawn.
    if (h.dpi == 0 || colors_.background != 0xFFFFFF) painter.Fill(0.0, 0.0, width, height, colors_.background);
    const std::string size = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" + Fixed(width) + "pt\" height=\"" + Fixed(height) + "pt\" viewBox=\"0 0 " +
        Fixed(width) + ' ' + Fixed(height) + "\"><defs><linearGradient id=\"g\" gradientUnits=\"userSpaceOnUse\" ";
    const std::string rect = "</linearGradient></defs><rect width=\"" + Fixed(width) + "\" height=\"" + Fixed(height) + "\" fill=\"url(#g)\"/></svg>";
    if (colors_.hasGradient) {
        // CSS's 135deg: through the middle, as long as the slide's corners need.
        const double reach = (width + height) * 0.25;
        const int ground = Vector(size + "x1=\"" + Fixed(width * 0.5 - reach) + "\" y1=\"" + Fixed(height * 0.5 - reach) + "\" x2=\"" + Fixed(width * 0.5 + reach) +
            "\" y2=\"" + Fixed(height * 0.5 + reach) + "\"><stop offset=\"0\" stop-color=\"" + Hex(colors_.background) + "\"/><stop offset=\".5\" stop-color=\"" +
            Hex(colors_.gradient[0]) + "\"/><stop offset=\".5\" stop-color=\"" + Hex(colors_.background) + "\"/><stop offset=\"1\" stop-color=\"" +
            Hex(colors_.gradient[1]) + "\"/>" + rect);
        if (ground >= 0) painter.Image(ground, 0.0, 0.0, width, height);
    }
    for (size_t at = 0; at < pictures.size(); at++) {
        const SlideImage& image = pictures[at];
        const SlideRect& area = frame_.pictures[at];
        if (image.index < 0 || image.width <= 0 || image.height <= 0 || area.width <= 0.0) continue;
        const SlideRect place = PlacePicture(slide_->pictures[at], area, image.width, image.height, deck_.pixel);
        painter.Image(image.index, place.x, place.top, place.width, place.height, &area);
    }
    if (slide_->shade && slide_->pictureShown) {
        const int film = Vector(Shade(deck_, h.dpi));
        const SlideRect& area = frame_.pictures.front();
        if (film >= 0) painter.Image(film, area.x, area.top, area.width, area.height);
    }
}

// An embedded page: its address, a link, in the middle of its place.
void DeckRenderer::DrawLink(SlidePainter& painter) {
    if (slide_->link.empty() || frame_.pictures.empty() || !(frame_.pictures.front().width > 0.0)) return;
    const SlideRect& area = frame_.pictures.front();
    const double body = frame_.style->text * frame_.pixel;
    SlideText text;
    text.text = slide_->link;
    text.width = area.width * 0.9;
    const double width = h.fonts.Width(h.fonts.LineOf(slide_->link, 0), 0) * body;
    text.size = width > text.width ? body * text.width / width : body;
    text.align = 2;
    text.x = area.x + area.width * 0.5;
    text.baseline = area.top + area.height * 0.5 + text.size * 0.35;
    text.rgb = colors_.roles.link;
    text.width = area.width;
    painter.Line(text);
    if (Html::SafeUrl(slide_->link)) {
        const double shown = std::min(width, area.width * 0.9);
        const double bottom = deck_.height - text.baseline - text.size * 0.2;
        h.pageLinks.back().push_back({ text.x - shown * 0.5, bottom, text.x + shown * 0.5, bottom + text.size * 1.2, SharedUrl(slide_->link) });
    }
}

// A company theme's header and footer where the slide has none of its own.
void DeckRenderer::DrawThemeEdges(SlidePainter& painter) {
    std::vector<std::string> text;
    std::vector<SlideText> lines;
    ThemeEdges(deck_, index_, options_, frame_, colors_, text, lines);
    for (const SlideText& line : lines) {
        if (line.text != kThemeLogo) {
            painter.Line(line);
            continue;
        }
        SlidePicture logo;
        if (!h.call(h.renderer, SlideCall::Logo, &logo) || logo.image.width <= 0 || logo.image.height <= 0) continue;
        double height = kThemeLogoHeight;
        double width = height * logo.image.width / logo.image.height;
        if (width > line.width) {
            height *= line.width / width;
            width = line.width;
        }
        painter.Image(logo.image.index, line.align == 1 ? line.x : line.align == 2 ? line.x - width * 0.5 : line.x - width,
            line.baseline - line.size * 0.35 - height * 0.5, width, height);
    }
}

// Hands the renderer what the slide has besides what is painted: links, marks, the source map's entries.
void DeckRenderer::Keep() {
    const auto up = [this](double top) { return deck_.height - top; };
    h.ids.push_back({ 0, deck_.names[index_], Page(), deck_.height });
    h.ids.push_back({ 0, deck_.anchors[index_], Page(), deck_.height });
    for (SlideLink& link : flow_.links) {
        h.pageLinks.back().push_back({ link.x, up(link.top + link.height), link.x + link.width, up(link.top), std::move(link.url) });
    }
    for (const SlideMark& mark : flow_.marks) {
        switch (mark.kind) {
        case SlideMark::Kind::Heading: h.headings.push_back({ mark.number, mark.text, Page(), up(mark.top) }); break;
        case SlideMark::Kind::Anchor: h.ids.push_back({ 0, mark.text, Page(), up(mark.top) }); break;
        case SlideMark::Kind::Reference: h.noteMarks.MarkReference(mark.number, Page(), up(mark.top)); break;
        }
    }
    for (const PlacedBlock& place : placed_) {
        if (place.nested) continue;
        if (place.block >= h.blocks.size()) {
            h.noteMarks.notes[place.block - h.blocks.size()] = { Page(), up(place.top) };
            continue;
        }
        const Block& block = h.blocks[place.block];
        if (h.sourceMap == nullptr || block.sourceLine == kNoSourceLine) continue;
        SourceBlock entry;
        entry.firstLine = deck_.SourceLine(block.sourceLine);
        entry.endLine = deck_.SourceLine(block.sourceLine + std::max<uint32_t>(block.sourceLines, 1) - 1) + 1;
        entry.page = entry.endPage = static_cast<uint32_t>(Page());
        entry.top = place.top;
        entry.bottom = place.bottom;
        // The images of a row are one block.
        if (!h.sourceMap->empty() && place.picture && h.sourceMap->back().page == entry.page && h.sourceMap->back().firstLine == entry.firstLine) {
            h.sourceMap->back().bottom = std::max(h.sourceMap->back().bottom, entry.bottom);
            continue;
        }
        h.sourceMap->push_back(entry);
    }
}

// ---------------------------------------------------------------------------------------------
// Columns

// The slide's blocks in their places, at the theme's size where they fit, else as much smaller as they must be.
void DeckRenderer::LayOut() {
    placed_.clear();
    parts_.clear();
    notes_.clear();
    flow_.Begin(deck_, frame_, colors_);
    tables_ = geometry_ != nullptr ? geometry_->tables.size() : 0;
    if (slide_->columns.empty()) return;
    title_ = kNoSourceLine;
    columned_ = false;
    size_t items = 0;
    for (const SlideColumn& column : slide_->columns) {
        for (uint32_t index = column.first; index < column.last; index++) {
            const Block& block = h.blocks[index];
            if (title_ == kNoSourceLine && block.type == BlockType::Heading) title_ = index;
            items = !IsItem(block) || (index == column.first) ? IsItem(block) : items + (block.level == 0);
            columned_ = columned_ || items >= kColumnItems;
        }
    }
    double best = 0.0;
    int columns = 1;
    for (int count = 1; count <= kMostColumns; count++) {
        const double scale = LayOutIn(count, columned_ && count < kMostColumns);
        if (scale == 0.0) continue;
        if (scale > best) {
            best = scale;
            columns = count;
        } else {
            LayOutIn(columns, false);
            break;
        }
        if (scale >= kColumnsBelow || !columned_) break;
    }
}

// Lays the slide out with its long lists in `columns` columns, and returns the size of its text to the theme's.
// With `more` columns to try it is 0, and nothing in its place, once the first layout tells that the text will be too
// small: lines that are not broken get lower as they get smaller.
double DeckRenderer::LayOutIn(int columns, bool more) {
    cap_ = kFar;
    const double available = frame_.main.height;
    double shrink = 1.0;
    // A slide that is as wide as its text, or has lists so, asks for the lines' ends in each layout; else the first,
    // which fits most slides, and the one that is shown are drawn.
    const bool ends = frame_.wrap || (frame_.align == 2 && deck_.syntax == SlideSyntax::Slidev);
    double before = 0.0;       // the last layout's shrink and height
    double usedBefore = 0.0;
    double used = 0.0;
    bool capped = false;
    for (int layout = 1;; layout++) {
        Lay(shrink, columns, ends || (geometry_ == nullptr && layout == 1 && columns == 1));
        used = Used();
        if (layout == 1 && used <= frame_.most + 0.01) break;
        if (layout == 1 && more && parts_.size() == 1 && !flow_.wrapped && available < used * kColumnsBelow * 0.9) return 0.0;
        if (used <= available + 0.01 || layout == kLayouts || shrink <= kLeastScale) break;
        // More than fits: the pictures give what is missing when they can, else all of it gets smaller.
        const double cap = layout == 1 ? LowerCap(used - available) : 0.0;
        if (cap > 0.0) {
            cap_ = cap;
            capped = true;
            continue;
        }
        double next = shrink * 0.98 * RayoMd::ExactMath::Sqrt(available / used);
        // From two layouts, where a line through them has the height there is.
        if (usedBefore > used + 0.01 && before > shrink && !capped) next = (shrink - (used - available) * (before - shrink) / (usedBefore - used)) * 0.99;
        capped = false;
        before = shrink;
        usedBefore = used;
        // The least scale wins where 0.98 of this one would be below it.
        shrink = std::max(std::min(next, shrink * 0.98), std::max(shrink * 0.25, kLeastScale));
    }
    if (geometry_ == nullptr && !flow_.Drawing()) {
        Lay(shrink, columns, true);
        used = Used();
    }
    const bool whole = shrink == 1.0 && used <= frame_.most + 0.01;
    PlaceParts(whole ? std::max(available, used) : available, used);
    return used > available && !whole ? shrink * available / used : shrink;
}

void DeckRenderer::Lay(double shrink, int columns, bool draw) {
    for (const uint32_t note : notes_) noted_[note] = false;
    notes_.clear();
    placed_.clear();
    parts_.clear();
    flow_.Again(draw);
    if (geometry_ != nullptr) geometry_->tables.resize(tables_);
    unit_ = frame_.pixel * slide_->zoom * shrink;
    titleUnit_ = std::max(unit_, frame_.pixel * std::min(1.0, static_cast<double>(slide_->zoom)) * kTitleFloor);
    if (shrink == 1.0) titleUnit_ = unit_;
    for (const SlideSlot slot : { SlideSlot::Main, SlideSlot::Left, SlideSlot::Right, SlideSlot::Bottom }) {
        const auto& all = slide_->columns;
        if (std::none_of(all.begin(), all.end(), [slot](const SlideColumn& column) { return column.slot == slot; })) continue;
        Part& part = parts_.emplace_back();
        part.slot = slot;
        part.box = slot == SlideSlot::Left ? frame_.left : slot == SlideSlot::Right ? frame_.right : frame_.main;
        part_ = static_cast<uint8_t>(parts_.size() - 1);
        LayPart(part, columns);
    }
    LayNotes();
    if (geometry_ != nullptr) geometry_->tables.insert(geometry_->tables.end(), flow_.tables.begin(), flow_.tables.end());
}

void DeckRenderer::LayPart(Part& part, int columns) {
    part.from = flow_.Here();
    part.placed = placed_.size();
    part.pictures = flow_.pictureRows.size();
    flow_.y = 0.0;
    flow_.wrapped = false;
    flow_.fitRight = frame_.wrap ? part.box.width : 0.0;
    listRight_ = 0.0;
    flow_.cap = std::min(cap_, part.box.height);
    FlowBox box;
    box.width = part.box.width;
    box.unit = unit_;
    box.rgb = colors_.roles.text;
    box.align = frame_.align;
    box.sided = slide_->align != 0;
    SlideFlow::Turned turned(flow_, h.fonts.fromRight, box);
    const DeckStyle& style = *frame_.style;
    const Block* before = nullptr;
    for (const SlideColumn& column : slide_->columns) {
        if (column.slot != part.slot) continue;
        for (uint32_t index = column.first; index < column.last;) {
            const Block& block = h.blocks[index];
            const bool anchor = block.type == BlockType::Anchor;
            if (!anchor) {
                const bool lead = frame_.lead.shown && block.type == BlockType::Paragraph && before != nullptr && before->type == BlockType::Heading && before->level == 1;
                flow_.y += (before == nullptr ? style.outerSpace ? SpaceAbove(style, block) : 0.0 : lead ? static_cast<double>(frame_.lead.above)
                    : SpaceBetween(style, *before, block)) * unit_;
            }
            if (IsItem(block)) {
                uint32_t end = index + 1;
                size_t items = 1;
                while (end < column.last && IsItem(h.blocks[end]) && (h.blocks[end].type == block.type || h.blocks[end].level > 0 || h.blocks[end - 1].level > 0)) {
                    items += h.blocks[end].level == 0;
                    end++;
                }
                index = LayItems(index, end, box, items >= kColumnItems ? columns : 1);
                before = &h.blocks[index - 1];
                continue;
            }
            LayBlock(index, before, box);
            if (!anchor) before = &block;
            index++;
        }
    }
    turned.End();
    part.to = flow_.Here();
    part.foot = style.outerSpace && before != nullptr ? SpaceBelow(style, *before) * unit_ : 0.0;
    part.used = flow_.y + part.foot;
    if (frame_.wrap) {
        const double extent = flow_.wrapped ? part.box.width : std::min(std::max(flow_.Extent(part.from), listRight_), part.box.width);
        Fit(part.from, part.placed, extent);
        part.shift = std::max(0.0, (part.box.width - extent) * 0.5);
        flow_.fitRight = 0.0;
    }
}

// What was laid out since `from`, and noted from placed_[first] on, is in a column that ends at `right`.
void DeckRenderer::Fit(const SlideFlow::Point& from, size_t first, double right) {
    flow_.Fit(from, right);
    for (size_t at = first; at < placed_.size(); at++) {
        PlacedBlock& place = placed_[at];
        if (place.hold.kind == FlowHold::Kind::None) continue;
        double x = place.x;
        double width = place.width;
        place.hold.Apply(right, x, width);
        place.x = static_cast<float>(x);
        place.width = static_cast<float>(width);
        place.hold = FlowHold();
    }
}

// Items [first, last), a list, side by side in `columns` columns; in centred text one below the other, as
// wide as the widest, in the middle. The index after them.
uint32_t DeckRenderer::LayItems(uint32_t first, uint32_t last, const FlowBox& box, int columns) {
    // What stands together: an item and those below it.
    struct Chunk {
        SlideFlow::Point from;
        size_t placed;
        double top, bottom;
    };
    const DeckStyle& style = *frame_.style;
    const double gap = 1.5 * style.text * unit_;
    FlowBox inner = box;
    const SlideFlow::Turned turned(flow_, flow_.SideOfList(&h.blocks[first], &h.blocks[first] + (last - first)), inner);
    inner.align = 1;
    inner.sided = false;
    if (columns > 1) inner.width = (box.width - gap * (columns - 1)) / columns;
    // Slidev's text in the middle has its lists there too; Marp's themes leave them at the left.
    const bool middle = box.align == 2 && !frame_.wrap && deck_.syntax == SlideSyntax::Slidev;
    const bool own = middle || (frame_.wrap && columns > 1);   // its columns are as wide as its widest item
    const double outer = flow_.fitRight;
    if (own) flow_.fitRight = inner.left + inner.width;
    const SlideFlow::Point start = flow_.Here();
    const size_t noted = placed_.size();
    const double top = flow_.y;
    std::vector<Chunk> chunks;
    const bool wrapped = std::exchange(flow_.wrapped, false);
    for (uint32_t index = first; index < last; index++) {
        const Block& block = h.blocks[index];
        if (index > first) flow_.y += SpaceBetween(style, h.blocks[index - 1], block) * unit_;
        if (index == first || block.level == 0) chunks.push_back({ flow_.Here(), placed_.size(), flow_.y, 0.0 });
        LayBlock(index, nullptr, inner);
        chunks.back().bottom = flow_.y;
    }
    flow_.fitRight = outer;
    if (columns == 1 && !middle) {
        flow_.wrapped = flow_.wrapped || wrapped;
        return last;
    }
    // A list with a line that is full is as wide as it may be.
    const double extent = own && !flow_.wrapped ? std::min(flow_.Extent(start) - box.left, inner.width) : inner.width;
    flow_.wrapped = flow_.wrapped || wrapped;
    if (own) Fit(start, noted, box.left + extent);
    std::vector<size_t> ends;            // of the columns, in chunks
    if (columns > 1) {
        // The lowest height that takes no more columns.
        double low = 0.0;
        double high = flow_.y - top;
        const auto fill = [&](double most) {
            ends.clear();
            double from = chunks.front().top;
            for (size_t at = 0; at < chunks.size(); at++) {
                if (chunks[at].bottom - from <= most + 1e-6 || chunks[at].top == from) continue;
                ends.push_back(at);
                from = chunks[at].top;
            }
            ends.push_back(chunks.size());
            return ends.size() <= static_cast<size_t>(columns);
        };
        for (int step = 0; step < 24; step++) {
            const double half = (low + high) * 0.5;
            if (fill(half)) high = half;
            else low = half;
        }
        fill(high);
    } else {
        ends.push_back(chunks.size());
    }
    const double wide = extent * static_cast<double>(ends.size()) + gap * static_cast<double>(ends.size() - 1);
    const double left = middle ? std::max(0.0, (box.width - wide) * 0.5) : 0.0;
    listRight_ = std::max(listRight_, box.left + wide);
    double bottom = top;
    size_t begin = 0;
    for (size_t column = 0; column < ends.size(); column++) {
        const size_t end = ends[column];
        const double dx = left + (extent + gap) * static_cast<double>(column);
        const double dy = top - chunks[begin].top;
        const bool rest = end < chunks.size();
        flow_.Move(chunks[begin].from, rest ? chunks[end].from : flow_.Here(), dx, dy);
        for (size_t at = chunks[begin].placed; at < (rest ? chunks[end].placed : placed_.size()); at++) {
            PlacedBlock& place = placed_[at];
            place.x += static_cast<float>(dx);
            place.top += static_cast<float>(dy);
            place.bottom += static_cast<float>(dy);
        }
        bottom = std::max(bottom, chunks[end - 1].bottom + dy);
        begin = end;
    }
    flow_.y = bottom;
    return last;
}

PlacedBlock& DeckRenderer::Note(uint32_t block, const FlowBox& box, double top) {
    placed_.push_back({ block, part_, false, false, false, static_cast<float>(box.left), static_cast<float>(top), static_cast<float>(box.width),
        static_cast<float>(flow_.y), static_cast<float>(box.unit), 0.0f, 0, box.rgb, 0, nullptr, FlowHold() });
    if (flow_.fitRight > 0.0) placed_.back().hold = { FlowHold::Kind::Stretch, flow_.fitRight - (box.left + box.width) };
    return placed_.back();
}

// What the flow has laid out of block `block` besides its text (FlowPlace), and keeps no longer.
void DeckRenderer::NotePlaces(uint32_t block, bool nested) {
    for (const FlowPlace& place : flow_.places) {
        placed_.push_back({ block, part_, place.picture, nested, false, static_cast<float>(place.x), static_cast<float>(place.top),
            static_cast<float>(place.width), static_cast<float>(place.bottom), static_cast<float>(place.unit), static_cast<float>(place.edge),
            static_cast<uint32_t>(tables_ + place.table), place.rgb, place.inside, place.block, place.hold });
    }
    flow_.places.clear();
}

// A block of a deck with text from the right, on its side.
RAYOMD_COLD void DeckRenderer::TurnBlock(uint32_t index, const Block* before, const FlowBox& box) {
    FlowBox own = box;
    const SlideFlow::Turned turned(flow_, flow_.SideOf(h.blocks[index]), own);
    LayTurned(index, before, own);
}

void DeckRenderer::LayTurned(uint32_t index, const Block* before, const FlowBox& column) {
    const Block& block = h.blocks[index];
    FlowBox box = column;
    if (block.align != 0 && block.type != BlockType::Table) box.align = flow_.AlignOf(block.align);
    const double top = flow_.y;
    if (block.type == BlockType::Heading) {
        const int level = std::clamp(block.level, 1, 6);
        const double unit = index == title_ ? titleUnit_ : unit_;
        const bool bold = frame_.HeadingBold(level);
        const uint32_t rgb = level == 1 ? colors_.title : level == 6 ? colors_.small : colors_.roles.heading;
        double size = frame_.HeadingSize(level) * unit;
        double line = frame_.HeadingLine(level) * unit;
        if (block.sourceLine != kNoSourceLine && deck_.IsFit(block.sourceLine)) {
            // As wide as the column, at most four fifths of its height; a little less than all of it, as its
            // words are measured one by one.
            const double whole = flow_.HeadingWidth(block, 100.0, bold, rgb) * 0.01;
            const double pitch = line / size;
            if (whole > 0.0) size = std::min(box.width * 0.999 / whole, frame_.main.height * 0.8 / pitch);
            line = size * pitch;
        }
        // Slidev's stand a little to the left.
        if (level == 1 && deck_.syntax == SlideSyntax::Slidev && box.align == 1 && slide_->layout != SlideLayout::None) {
            box.left -= 0.05 * size;
            box.width += 0.05 * size;
        }
        flow_.Heading(block, box, size, line, bold, rgb);
        Note(index, box, top).size = static_cast<float>(size);
        NotePlaces(index, true);
        return;
    }
    if (block.type == BlockType::Paragraph && frame_.lead.shown && before != nullptr && before->type == BlockType::Heading && before->level == 1) {
        box.rgb = colors_.lead;
        flow_.Paragraph(block.text, box, frame_.lead.size * unit_, frame_.lead.line * unit_, frame_.lead.bold);
        Note(index, box, top).lead = true;
        NotePlaces(index, true);
        return;
    }
    flow_.Add(block, box);
    if (!flow_.places.empty() && flow_.places.front().block == &block) {
        // Images, a diagram, code, a quote, a table: the flow has told where it stands itself.
        const size_t first = placed_.size();
        NotePlaces(index, true);
        for (size_t at = first; at < placed_.size() && placed_[at].inner == &block; at++) placed_[at].nested = false;
        return;
    }
    Note(index, box, top);
    NotePlaces(index, true);
}

// The notes the slide refers to first, below its last column under a short rule, and those they refer to.
void DeckRenderer::LayNotes() {
    if (noted_.empty() || parts_.empty()) return;
    size_t mark = 0;
    const auto find = [&] {
        for (; mark < flow_.marks.size(); mark++) {
            const SlideMark& found = flow_.marks[mark];
            if (found.kind != SlideMark::Kind::Reference || noted_[static_cast<size_t>(found.number) - 1]) continue;
            noted_[static_cast<size_t>(found.number) - 1] = true;
            notes_.push_back(static_cast<uint32_t>(found.number - 1));
        }
    };
    find();
    if (notes_.empty()) return;
    Part& part = parts_.back();
    const SlideFlow::Point from = flow_.Here();
    const size_t placed = placed_.size();
    const double text = frame_.style->text * unit_;
    flow_.y = part.used + 0.8 * text;
    FlowBox box;
    box.width = part.box.width;
    box.unit = unit_ * kSlideNoteSize;
    box.rgb = colors_.roles.text;
    SlideFlow::Turned turned(flow_, h.fonts.fromRight, box);
    SlideItem& rule = flow_.items.emplace_back();
    rule.kind = SlideItem::Kind::Fill;
    rule.rgb = colors_.roles.rule;
    rule.y = flow_.y;
    rule.width = part.box.width / 3.0;
    rule.height = std::max(0.04 * text, 0.4);
    flow_.y += 0.5 * text;
    for (size_t at = 0; at < notes_.size(); at++) {
        if (at > 0) flow_.y += 0.25 * text;
        const double top = flow_.y;
        const uint32_t block = static_cast<uint32_t>(h.blocks.size() + notes_[at]);
        flow_.Note(notes_[at] + 1, box);
        Note(block, box, top);
        NotePlaces(block, true);
        find();
    }
    turned.End();
    // They stand where the column begins also when what is above them stands in its middle.
    if (part.shift > 0.0) {
        flow_.Move(from, flow_.Here(), -part.shift, 0.0);
        for (size_t at = placed; at < placed_.size(); at++) placed_[at].x -= static_cast<float>(part.shift);
    }
    part.to = flow_.Here();
    part.used = flow_.y;
    part.foot = 0.0;
}

// The height the slide's columns take, in points, without the space below the last.
double DeckRenderer::Used() const {
    double above = 0.0;
    double beside = 0.0;
    double foot = 0.0;
    for (const Part& part : parts_) {
        if (frame_.stacked && (part.slot == SlideSlot::Main || part.slot == SlideSlot::Bottom)) {
            above += part.used;
            foot = part.foot;
        } else {
            beside = std::max(beside, part.used - (frame_.stacked ? 0.0 : part.foot));
        }
    }
    return above + beside - foot;
}

// How high the slide's pictures may be, in points, so that it is `excess` lower; 0 when that would leave
// less than 0.3 of their height.
double DeckRenderer::LowerCap(double excess) const {
    size_t tallest = parts_.size();
    std::vector<double> heights;
    const auto take = [&](size_t index) {
        const size_t end = index + 1 < parts_.size() ? parts_[index + 1].pictures : flow_.pictureRows.size();
        heights.insert(heights.end(), flow_.pictureRows.begin() + static_cast<std::ptrdiff_t>(parts_[index].pictures),
            flow_.pictureRows.begin() + static_cast<std::ptrdiff_t>(end));
    };
    for (size_t index = 0; index < parts_.size(); index++) {
        const Part& part = parts_[index];
        if (frame_.stacked && (part.slot == SlideSlot::Main || part.slot == SlideSlot::Bottom)) take(index);
        else if (tallest == parts_.size() || part.used > parts_[tallest].used) tallest = index;
    }
    if (tallest < parts_.size()) take(tallest);
    double total = 0.0;
    for (const double height : heights) total += height;
    if (total - excess < total * 0.3 || heights.empty()) return 0.0;
    std::sort(heights.begin(), heights.end(), [](double a, double b) { return a > b; });
    double sum = 0.0;
    for (size_t count = 1; count <= heights.size(); count++) {
        sum += heights[count - 1];
        const double cap = (sum - excess) / static_cast<double>(count);
        if (cap > 0.0 && (count == heights.size() || cap >= heights[count])) return cap * 0.999;
    }
    return 0.0;
}

// The columns in their places on the slide: what is still too high for it made smaller as it stands.
void DeckRenderer::PlaceParts(double available, double used) {
    const double shrink = used > available ? available / used : 1.0;
    double all = used;
    if (parts_.size() == 1) all += parts_.front().foot;   // a theme's space below the last block is in the middle too
    const double top = frame_.main.top + (frame_.main.height - available) * 0.5 + (frame_.middle ? std::max(0.0, available - all * shrink) * 0.5 : 0.0);
    double above = 0.0;
    for (size_t index = 0; index < parts_.size(); index++) {
        const Part& part = parts_[index];
        double partTop = top;
        if (frame_.stacked && part.slot == SlideSlot::Bottom) partTop = frame_.main.top + available - (part.used - part.foot) * shrink;
        else if (part.slot != SlideSlot::Main) partTop += above;
        if (frame_.stacked && part.slot == SlideSlot::Main) above = part.used * shrink;
        const double free = part.box.width * (1.0 - shrink);
        const uint8_t align = h.fonts.fromRight && slide_->align == 0 && frame_.align == 1 ? static_cast<uint8_t>(3) : frame_.align;
        const double x = part.box.x + part.shift + (align == 2 ? free * 0.5 : align == 3 ? free : 0.0);
        flow_.Place(part.from, part.to, shrink, x, partTop);
        const size_t end = index + 1 < parts_.size() ? parts_[index + 1].placed : placed_.size();
        for (size_t at = part.placed; at < end; at++) {
            PlacedBlock& place = placed_[at];
            const float scale = static_cast<float>(shrink);
            place.x = place.x * scale + static_cast<float>(x);
            place.top = place.top * scale + static_cast<float>(partTop);
            place.bottom = place.bottom * scale + static_cast<float>(partTop);
            place.width *= scale;
            place.scale *= scale;
            place.size *= scale;
        }
    }
    if (geometry_ != nullptr && shrink != 1.0) {
        for (size_t index = tables_; index < geometry_->tables.size(); index++) {
            for (float& width : geometry_->tables[index].columns) width *= static_cast<float>(shrink);
            for (float& height : geometry_->tables[index].rows) height *= static_cast<float>(shrink);
        }
    }
}

} // namespace

bool RenderDeck(const SlideHost& host, Deck& deck, const PdfOptions& options, DeckGeometry* geometry) {
    return DeckRenderer(host, deck, options, geometry).Render();
}

} // namespace TinyPdf
