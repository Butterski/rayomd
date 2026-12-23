// SPDX-License-Identifier: Apache-2.0

#include "slides.h"

#include "deck_looks.h"
#include "highlight.h"
#include "html.h"
#include "inline_markdown.h"
#include "math_layout.h"
#include "print_colors.h"
#include "../common/exact_math.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace TinyPdf {

using namespace Internal;

namespace {

using namespace std::string_view_literals;
using RayoMd::Text::AppendFixed2;

constexpr double kText = 11.5;        // the renderers' text, in their units
constexpr double kCode = 9.5;         // and their code
constexpr double kMathSize = 1.08;    // formulas to their text (tiny_pdf.cpp's kMathSizeFactor)
constexpr double kFar = 1e15;         // a page this high never ends
constexpr double kPictureSpace = 10.0;
constexpr double kPictureGap = 6.0;   // between images side by side
constexpr double kNoteRuleSpace = 18.0;
constexpr double kLeastWidth = 24.0;  // of a column's innermost blocks: two letters
constexpr int kLayouts = 4;           // of a slide, at most

// The renderers' colour operands on slides (tiny_pdf.cpp: the style's, kDeckDocumentColors, a quote's,
// the bars of alerts, code tokens) and what each colours. The core tests hold that none is missing.
enum Role : uint8_t {
    kText_, kMuted, kBorder, kCodeText, kCodeFill, kCodeTile, kMathTile, kTableFill, kQuoteFill, kQuoteText, kHeading, kTitle,
    kLink, kRule, kMark, kInserted, kDeleted, kQuoteBar, kAlerts, kPlainCode = kAlerts + 7, kTokens, kRoles = kTokens + 9,
};
struct StyleOperand {
    char from[15];
    uint8_t role;
};
constexpr StyleOperand kStyleOperands[] = {
    { "0.08 0.08 0.08", kText_ }, { "0.08 0.08 0.07", kText_ }, { "0.04 0.04 0.04", kText_ }, { "0.10 0.10 0.09", kText_ },
    { "0.10 0.10 0.10", kText_ }, { "0.45 0.45 0.45", kMuted }, { "0.42 0.47 0.53", kMuted }, { "0.72 0.72 0.72", kBorder },
    { "0.18 0.18 0.17", kCodeText }, { "0.94 0.94 0.92", kCodeFill }, { "0.95 0.95 0.93", kCodeTile }, { "0.97 0.97 0.95", kMathTile },
    { "0.91 0.93 0.95", kTableFill }, { "0.94 0.95 0.96", kQuoteFill }, { "0.18 0.22 0.25", kQuoteText }, { "0.10 0.15 0.18", kQuoteText },
    { "0.16 0.16 0.15", kCodeText }, { "0.88 0.89 0.88", kCodeFill }, { "0.02 0.02 0.02", kHeading }, { "0.02 0.02 0.01", kTitle },
    { "0.05 0.30 0.68", kLink }, { "0.68 0.68 0.68", kRule }, { "1 0.973 0.773", kMark }, { ".855 .984 .882", kInserted },
    { "1 .922 .914", kDeleted }, { "0.45 0.62 0.72", kQuoteBar }, { "0.04 0.41 0.85", kAlerts }, { "0.10 0.50 0.22", kAlerts + 1 },
    { "0.51 0.31 0.87", kAlerts + 2 }, { "0.60 0.40 0.00", kAlerts + 3 }, { "0.82 0.14 0.18", kAlerts + 4 }, { "0.00 0.58 0.62", kAlerts + 5 },
    { "0.50 0.50 0.50", kAlerts + 6 },
};
constexpr size_t kStyleOperandCount = sizeof(kStyleOperands) / sizeof(kStyleOperands[0]);
constexpr std::string_view kTitleOperand = "0.02 0.02 0.01";
constexpr std::string_view kHeadingOperand = "0.02 0.02 0.02";
constexpr std::string_view kRuleOperand = "0.68 0.68 0.68";

struct Operands {
    OperandColor colors[kStyleOperandCount + 10];
    size_t count = 0;

    explicit Operands(const DeckColors& deck) {
        const Colors& c = deck.roles;
        uint32_t roles[kRoles] = { c.text, c.muted, c.border, c.codeText, c.codeFill, c.codeTile, c.mathTile, c.tableFill, c.quoteFill,
            c.quoteText, c.heading, deck.title, c.link, c.rule, c.mark, c.inserted, c.deleted, c.quoteBar };
        for (int alert = 1; alert <= 7; alert++) roles[kAlerts + alert - 1] = c.alerts[alert];
        for (const StyleOperand& operand : kStyleOperands) colors[count++] = { operand.from, roles[operand.role], roles[operand.role] };
        for (uint8_t token = 0; token < 10; token++) {
            const uint32_t color = token == 0 ? c.plainCode : c.tokens[token];
            colors[count++] = { CodeColor(token), color, color };
        }
    }
};

void AppendColor(std::string& out, uint32_t rgb) {
    char text[kColorOperandBytes];
    out.append(text, WriteColorOperands(text, rgb));
}

// `value` right-aligned in the `width` bytes at `out`, spaces before it.
void WriteField(char* out, size_t width, double value, int decimals) {
    int64_t scale = 1;
    for (int place = 0; place < decimals; place++) scale *= 10;
    int64_t scaled = RayoMd::ExactMath::LlRound(value * static_cast<double>(scale));
    const bool negative = scaled < 0;
    if (negative) scaled = -scaled;
    std::memset(out, ' ', width);
    size_t at = width;
    for (int digit = 0; at > 0 && (digit <= decimals || scaled != 0); digit++) {
        if (digit == decimals && decimals != 0) {
            out[--at] = '.';
            if (at == 0) break;
        }
        out[--at] = static_cast<char>('0' + scaled % 10);
        scaled /= 10;
    }
    if (negative && at > 0) out[at - 1] = '-';
}

// "q S 0 0 S X Y cm" and a line feed, each operand in a field of its own, so that it can be written once
// a column is laid out without moving what follows.
constexpr size_t kPlaceField = 12;
constexpr size_t kPlaceBytes = 2 + kPlaceField + 5 + kPlaceField + 2 * (1 + kPlaceField) + 4;

void WritePlace(char* out, double scale, double x, double y) {
    std::memcpy(out, "q ", 2);
    WriteField(out + 2, kPlaceField, scale, 8);
    std::memcpy(out + 2 + kPlaceField, " 0 0 ", 5);
    std::memcpy(out + 7 + kPlaceField, out + 2, kPlaceField);
    char* at = out + 7 + 2 * kPlaceField;
    *at = ' ';
    WriteField(at + 1, kPlaceField, x, 2);
    at += 1 + kPlaceField;
    *at = ' ';
    WriteField(at + 1, kPlaceField, y, 2);
    std::memcpy(at + 1 + kPlaceField, " cm\n", 4);
}

class DeckRenderer {
public:
    DeckRenderer(const SlideHost& host, Deck& deck, const PdfOptions& options, DeckGeometry* geometry)
        : h(host), deck_(deck), options_(options), geometry_(geometry), map_(host.sourceMap) {}

    void Render();

private:
    // An image of a line of them, and its size in units.
    struct Shown {
        SlideImage image;
        const ImageSource* source;
        double width;
        double height;
    };
    // A column of the slide: its place, and where what it drew begins in the renderer's lists.
    struct Part {
        SlideSlot slot = SlideSlot::Main;
        SlideRect box;
        size_t place = 0;                // its `cm` in the content
        size_t links = 0;
        size_t headings = 0;
        size_t ids = 0;
        size_t map = 0;
        size_t placed = 0;
        double used = 0.0;               // its height, in units
        std::vector<double> pictures;    // the heights of its lines of pictures, in units
    };

    bool Call(SlideCall what, size_t index = 0, void* data = nullptr) { return h.call(h.renderer, what, index, data); }
    // For the geometry alone a block is measured where it can be: what it would draw is thrown away.
    bool Measured(const Block& block, uint8_t align) {
        return geometry_ != nullptr && Call(SlideCall::Measure, align, const_cast<Block*>(&block));
    }
    void DrawBlock(const Block& block) {
        if (!Measured(block, 0)) Call(SlideCall::Block, 0, const_cast<Block*>(&block));
    }
    std::vector<LinkRect>& Links() { return h.pageLinks.back(); }
    size_t Page() const { return h.pageStarts.size() - 1; }
    double ColumnWidth() const { return h.pageW - h.margin * 2.0; }
    // The margins of a column in the middle. What pictures and formulas may be high is without them and
    // without those of the blocks they stand in.
    void SetMargin(double margin) {
        h.margin = margin;
        h.fitH = h.pageH + (margin + inset_) * 2.0;
    }
    std::string Utf8(std::string_view text) const {
        return h.winAnsi ? RayoMd::Text::WinAnsiToUtf8(std::string(text)) : std::string(text);
    }

    void MeasureImages();
    void NameImages(std::vector<Block>& blocks, const std::vector<Block>& parsed);
    void SizeNested(std::vector<Block>& blocks);
    void SizeImage(Shown& image, double column, double highest) const;
    void DrawSlide(size_t index);
    void DrawPictures();
    void DrawEdge(const SlideText& text);
    void FillRect(double x, double y, double width, double height, uint32_t rgb);
    void DrawImage(const SlideImage& image, double x, double y, double width, double height);

    void LayOutColumns();
    void MakeParts();
    void LayPart(Part& part);
    void LayBlock(Part& part, uint32_t index, uint32_t last);
    void LayHeading(const Block& block, uint32_t index, uint8_t align);
    void LayImage(Part& part, const Block& block, uint32_t index);
    bool LayDiagram(Part& part, const Block& block, uint32_t index);
    void LayNotes();
    void FindNotes(size_t from, size_t to, uint8_t part);
    void Rewind();
    double UsedHeight() const;
    double LowerCap(double excess) const;
    void PlaceParts(double available, double used);
    void FinishPart(size_t part, double scale, double x, double y);
    double SpaceAfter(const Block& block) const;
    void NotePlace(uint32_t block, double x, double width, double top, double bottom, double size = 0.0, bool picture = false);
    void NoteNested(uint32_t block, size_t from);

    double LayCode(const Block& block);
    double WidestLine(uint32_t first, uint32_t last) const;
    double WidestLine(const Block& block, double inset) const;
    double WidestText(const std::string& markdown) const;
    double PictureWidth(const Block& block) const;
    double FormulaWidth(std::string_view tex, double size, bool display, bool bold) const;
    double HeadingWidth(const Block& block, double size) const;
    void WrapText(const std::string& text, double width, double size, bool bold, std::vector<std::string_view>& lines) const;

    const SlideHost& h;
    Deck& deck_;
    const PdfOptions& options_;
    DeckGeometry* const geometry_;
    std::vector<SourceBlock>* const map_;

    // The slide being drawn.
    Slide* slide_ = nullptr;
    size_t index_ = 0;
    DeckColors colors_;
    SlideFrame frame_;
    std::vector<Part> parts_;
    double scale_ = 1.0;                 // the points of a unit
    double full_ = 1.0;                  // the same before anything was made smaller
    double cap_ = kFar;                  // how high a picture may be, in points
    double inset_ = 0.0;                 // the margins of the slide's innermost blocks, in units
    double after_ = 0.0;                 // the space below the last block, in units
    bool grouped_ = false;               // in a list that stands in the middle of centred text
    // The notes its text refers to first, in the order found, each with the part that refers to it.
    struct NoteRef {
        size_t note;
        uint8_t part;
    };
    std::vector<NoteRef> notes_;
    std::vector<bool> noted_;            // the notes of the slides so far
    // The width and height, in units, of the pictures of slides whose text stands in their middle.
    std::unordered_map<const Block*, std::pair<double, double>> extents_;
    double noteInset_ = 0.0;             // inset_ of the notes
    size_t named_ = 0;                   // NameImages' names so far
    uint8_t part_ = 0;                   // the column being laid out
};

bool IsAscii(std::string_view text) {
    uint64_t bits = 0;
    size_t at = 0;
    for (; at + 8 <= text.size(); at += 8) {
        uint64_t word;
        std::memcpy(&word, text.data() + at, 8);
        bits |= word;
    }
    for (; at < text.size(); at++) bits |= static_cast<unsigned char>(text[at]);
    return (bits & 0x8080808080808080u) == 0;
}

// How far in the innermost blocks of `block` stand on each side, at most (the renderers' Indent).
double InsetOf(const Block& block) {
    double deepest = 0.0;
    for (const Block& child : block.children) deepest = std::max(deepest, InsetOf(child));
    const bool item = block.type == BlockType::Bullet || block.type == BlockType::Numbered;
    return block.children.empty() ? 0.0 : deepest + 16.0 + (item ? block.level * 18.0 : 0.0);
}

void DeckRenderer::Render() {
    const double saved[] = { h.margin, h.textBottom, h.pageW, h.pageH, h.fitH, h.fullH };
    h.sourceMap = nullptr;   // the slides' own entries go there
    if (map_ != nullptr) map_->clear();
    if (geometry_ != nullptr) geometry_->slides.assign(deck_.slides.size(), {});
    noted_.assign(h.footnotes.notes.size(), false);
    MeasureImages();
    for (size_t index = 0; index < deck_.slides.size(); index++) {
        if (options_.cancel != nullptr && options_.cancel->load(std::memory_order_relaxed)) break;
        if (index > 0) Call(SlideCall::NewPage);
        DrawSlide(index);
    }
    h.margin = saved[0];
    h.textBottom = saved[1];
    h.pageW = saved[2];
    h.pageH = saved[3];
    h.fitH = saved[4];
    h.fullH = saved[5];
    h.sourceMap = map_;
}

// Before any slide: the size of the images inside of lists, quotes and footnotes, which the renderers draw, and
// the width of what stands in the middle of a slide with its text.
void DeckRenderer::MeasureImages() {
    if (geometry_ != nullptr) {
        NameImages(h.blocks, geometry_->blocks);
        NameImages(h.footnotes.notes, geometry_->notes.notes);
    }
    full_ = DeckTextPixels(deck_.theme) * deck_.pixel / kText;
    Call(SlideCall::Save);
    for (Block& block : h.blocks) SizeNested(block.children);
    for (Block& note : h.footnotes.notes) {
        SizeNested(note.children);
        noteInset_ = std::max(noteInset_, InsetOf(note));
    }
    for (const Slide& slide : deck_.slides) {
        if (slide.layout != SlideLayout::Center) continue;
        for (const SlideColumn& column : slide.columns) {
            for (uint32_t index = column.first; index < column.last; index++) {
                const Block& block = h.blocks[index];
                if (block.type == BlockType::Code && block.codeLanguage == kMermaidCode) {
                    SlideDrawing drawing{ block.text, {} };
                    if (Call(SlideCall::Diagram, 0, &drawing)) extents_[&block] = { drawing.image.width * 0.75, drawing.image.height * 0.75 };
                } else if (block.type == BlockType::Image) {
                    double width = -kPictureGap;
                    double height = 1.0;
                    for (size_t at = 0; at <= block.image->row.size(); at++) {
                        Shown shown{ {}, at == 0 ? block.image.get() : &block.image->row[at - 1], 0.0, 0.0 };
                        const std::string path = Utf8(shown.source->src);
                        SlidePicture request{ path, *shown.source, {} };
                        if (!Call(SlideCall::Picture, 0, &request) || request.image.width <= 0 || request.image.height <= 0) continue;
                        shown.image = request.image;
                        SizeImage(shown, kFar, kFar);
                        width += kPictureGap + shown.width;
                        height = std::max(height, shown.height);
                    }
                    extents_[&block] = { width, height };
                }
            }
        }
    }
    Call(SlideCall::Restore);
}

// `blocks`, a copy of `parsed` in the fonts' encoding, may have lost letters of a path: such an image gets a name.
void DeckRenderer::NameImages(std::vector<Block>& blocks, const std::vector<Block>& parsed) {
    for (size_t index = 0; index < blocks.size(); index++) {
        NameImages(blocks[index].children, parsed[index].children);
        if (blocks[index].image == nullptr) continue;
        ImageSource& copy = *blocks[index].image;
        const ImageSource& written = *parsed[index].image;
        for (size_t at = 0; at <= copy.row.size(); at++) {
            ImageSource& image = at == 0 ? copy : copy.row[at - 1];
            const ImageSource& source = at == 0 ? written : written.row[at - 1];
            if (Utf8(image.src) == source.src) continue;
            const std::string name = '\x01' + std::to_string(named_++);
            SlidePicture request{ source.src, source, {}, &name };
            if (Call(SlideCall::Picture, 0, &request)) image.src = name;
        }
    }
}

// Gives the images of `blocks` the size those of a slide have, CSS pixels of the slide, in the points of a page that a
// renderer takes: its units, text of 11.5. They stand at the left as in the tools, not in the middle.
void DeckRenderer::SizeNested(std::vector<Block>& blocks) {
    const double pixel = deck_.pixel / full_;
    for (Block& block : blocks) {
        SizeNested(block.children);
        if (block.image == nullptr) continue;
        if (block.align == 0) block.align = 1;
        for (size_t at = 0; at <= block.image->row.size(); at++) {
            ImageSource& source = at == 0 ? *block.image : block.image->row[at - 1];
            if (source.widthPercent) continue;
            source.widthHint = static_cast<float>(source.widthHint / 0.75 * pixel);
            source.heightHint = static_cast<float>(source.heightHint / 0.75 * pixel);
            if (source.widthHint > 0.0f || source.heightHint > 0.0f) continue;
            const std::string path = Utf8(source.src);
            SlidePicture request{ path, source, {} };
            if (Call(SlideCall::Picture, 0, &request)) source.widthHint = static_cast<float>(request.image.width * pixel);
        }
    }
}

void DeckRenderer::DrawSlide(size_t index) {
    index_ = index;
    slide_ = &deck_.slides[index];
    if (options_.pageNumbers && slide_->number == 0) slide_->number = static_cast<uint32_t>(index + 1);
    // The pictures first: whether one can be shown decides the text's colours.
    std::vector<SlideImage> pictures;
    slide_->pictureShown = false;
    for (const DeckPicture& picture : slide_->pictures) {
        const ImageSource source;
        SlidePicture request{ *picture.src, source, {} };
        if (!Call(SlideCall::Picture, 0, &request)) request.image.index = -1;
        slide_->pictureShown = slide_->pictureShown || request.image.index >= 0;
        pictures.push_back(request.image);
    }
    colors_ = ColorsOf(deck_, *slide_, options_);
    frame_ = FrameOf(deck_, *slide_, colors_);
    if (geometry_ != nullptr) {
        // Only the places of the blocks are asked for.
        LayOutColumns();
        return;
    }
    FillRect(0.0, 0.0, deck_.width, deck_.height, colors_.background);
    for (size_t at = 0; at < pictures.size(); at++) {
        const SlideImage& image = pictures[at];
        const SlideRect& area = frame_.pictures[at];
        if (image.index < 0 || image.width <= 0 || image.height <= 0 || area.width <= 0.0) continue;
        const SlideRect place = PlacePicture(slide_->pictures[at], area, image.width, image.height, deck_.pixel);
        // Clipped to its part of the slide.
        std::string& out = h.content;
        out += "q ";
        for (const double value : { area.x, deck_.height - area.top - area.height, area.width, area.height }) {
            AppendFixed2(out, value);
            out += ' ';
        }
        out += "re W n\n";
        DrawImage(image, place.x, deck_.height - place.top - place.height, place.width, place.height);
        out += "Q\n";
    }
    if (slide_->shade && slide_->pictureShown) {
        SlideDrawing film{ "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"9\"><rect width=\"16\" height=\"9\" fill-opacity=\".4\"/></svg>", {} };
        const SlideRect& area = frame_.pictures.front();
        if (Call(SlideCall::Vector, 0, &film)) DrawImage(film.image, area.x, deck_.height - area.top - area.height, area.width, area.height);
    }
    if (!slide_->link.empty() && !frame_.pictures.empty() && frame_.pictures.front().width > 0.0) {
        // An embedded page: its address, a link, in the middle of its place.
        const SlideRect& area = frame_.pictures.front();
        SlideText text;
        text.text = slide_->link;
        text.width = area.width * 0.9;
        const double width = h.font.Width(slide_->link, frame_.body, false);
        text.size = width > text.width ? frame_.body * text.width / width : frame_.body;
        text.align = 2;
        text.x = area.x + area.width * 0.5;
        text.baseline = area.top + area.height * 0.5 + text.size * 0.35;
        text.rgb = colors_.roles.link;
        text.width = area.width;
        DrawEdge(text);
        if (Html::SafeUrl(slide_->link)) {
            const double shown = std::min(width, area.width * 0.9);
            const double bottom = deck_.height - text.baseline - text.size * 0.2;
            Links().push_back({ text.x - shown * 0.5, bottom, text.x + shown * 0.5, bottom + text.size * 1.2, SharedUrl(slide_->link) });
        }
    }
    h.ids.push_back({ 0, deck_.names[index], Page(), deck_.height });
    h.ids.push_back({ 0, deck_.anchors[index], Page(), deck_.height });
    LayOutColumns();
    if (slide_->layout == SlideLayout::End && slide_->columns.empty()) {
        SlideText end;
        end.text = "END";
        end.x = deck_.width * 0.5;
        end.size = frame_.body;
        end.baseline = deck_.height * 0.5 + end.size * 0.35;
        end.width = deck_.width;
        end.align = 2;
        end.rgb = colors_.roles.text;
        DrawEdge(end);
    }
    DrawEdge(frame_.header);
    DrawEdge(frame_.footer);
    DrawEdge(frame_.number);
}

void DeckRenderer::FillRect(double x, double y, double width, double height, uint32_t rgb) {
    std::string& out = h.content;
    out += "q ";
    AppendColor(out, rgb);
    out += " rg ";
    for (const double value : { x, y, width, height }) {
        AppendFixed2(out, value);
        out += ' ';
    }
    out += "re f Q\n";
}

void DeckRenderer::DrawImage(const SlideImage& image, double x, double y, double width, double height) {
    std::string& out = h.content;
    out += "q ";
    AppendFixed2(out, width);
    out += " 0 0 ";
    AppendFixed2(out, height);
    out += ' ';
    AppendFixed2(out, x);
    out += ' ';
    AppendFixed2(out, y);
    out += " cm /Im";
    out += std::to_string(image.index + 1);
    out += " Do Q\n";
}

// A line of the slide's own, cut short with an ellipsis where it has no room.
void DeckRenderer::DrawEdge(const SlideText& text) {
    if (text.text.empty() || text.width <= 0.0) return;
    std::string cut;
    std::string_view shown = text.text;
    double width = h.font.Width(shown, text.size, false);
    if (width > text.width) {
        std::vector<size_t> ends;
        for (size_t at = 1; at <= shown.size(); at++) {
            if (at == shown.size() || (static_cast<unsigned char>(shown[at]) & 0xC0) != 0x80) ends.push_back(at);
        }
        const std::string_view ellipsis = h.font.Ellipsis();
        const double room = text.width - h.font.Width(ellipsis, text.size, false);
        size_t fits = 0;
        for (size_t high = ends.size(); fits < high;) {
            const size_t middle = (fits + high + 1) / 2;
            if (h.font.Width(shown.substr(0, ends[middle - 1]), text.size, false) <= room) fits = middle;
            else high = middle - 1;
        }
        if (fits == 0) return;
        cut = shown.substr(0, ends[fits - 1]);
        cut += ellipsis;
        shown = cut;
        width = h.font.Width(shown, text.size, false);
    }
    std::string& out = h.content;
    out += "q ";
    AppendColor(out, text.rgb);
    out += " rg ";
    h.font.Emit(out, shown, text.align == 2 ? text.x - width * 0.5 : text.align == 3 ? text.x - width : text.x,
        deck_.height - text.baseline, text.size, false);
    out += "Q\n";
}

// ---------------------------------------------------------------------------------------------
// Columns

void DeckRenderer::MakeParts() {
    parts_.clear();
    for (const SlideSlot slot : { SlideSlot::Main, SlideSlot::Left, SlideSlot::Right, SlideSlot::Bottom }) {
        const auto& columns = slide_->columns;
        if (std::none_of(columns.begin(), columns.end(), [slot](const SlideColumn& column) { return column.slot == slot; })) continue;
        Part& part = parts_.emplace_back();
        part.slot = slot;
        part.box = slot == SlideSlot::Left ? frame_.left : slot == SlideSlot::Right ? frame_.right : frame_.main;
    }
}

void DeckRenderer::LayOutColumns() {
    MakeParts();
    if (parts_.empty()) return;
    full_ = frame_.body / kText;
    scale_ = full_ * slide_->zoom;
    // Text so large that nothing would be left between the margins of its innermost blocks is smaller.
    inset_ = noteInset_;
    for (const SlideColumn& column : slide_->columns) {
        for (uint32_t index = column.first; index < column.last; index++) inset_ = std::max(inset_, InsetOf(h.blocks[index]));
    }
    for (const Part& part : parts_) scale_ = std::min(scale_, part.box.width / (inset_ * 2.0 + kLeastWidth));
    cap_ = kFar;
    notes_.clear();
    Call(SlideCall::Save);
    const double bodySize = h.bodySize;
    const double lineHeight = h.lineHeight;
    const double available = frame_.main.height;
    double used = 0.0;
    for (int layout = 1;; layout++) {
        for (part_ = 0; part_ < parts_.size(); part_++) LayPart(parts_[part_]);
        part_ = static_cast<uint8_t>(parts_.size() - 1);
        LayNotes();
        h.content += "Q\n";
        h.bodySize = bodySize;
        h.lineHeight = lineHeight;
        used = UsedHeight();
        if (used <= available + 0.01 || layout == kLayouts) break;
        // More than fits: the pictures give what is missing when they can, else all of it gets smaller.
        const double cap = layout == 1 ? LowerCap(used - available) : 0.0;
        if (cap > 0.0) cap_ = cap;
        else scale_ *= std::max(0.5, 0.98 * RayoMd::ExactMath::Sqrt(available / used));
        Rewind();
    }
    PlaceParts(available, used);
}

void DeckRenderer::LayPart(Part& part) {
    if (part_ > 0) h.content += "Q\n";
    part.place = h.content.size();
    h.content.append(kPlaceBytes, ' ');
    part.links = Links().size();
    part.headings = h.headings.size();
    part.ids = h.ids.size();
    part.map = map_ != nullptr ? map_->size() : 0;
    part.placed = geometry_ != nullptr ? geometry_->slides[index_].size() : 0;
    part.pictures.clear();
    h.pageW = part.box.width / scale_;
    h.pageH = part.box.height / scale_;
    SetMargin(0.0);
    h.fullH = kFar;
    h.textBottom = -kFar;
    h.y = h.pageH;
    after_ = 0.0;
    grouped_ = false;
    if (frame_.wrap) {
        double widest = 0.0;
        for (const SlideColumn& column : slide_->columns) {
            if (column.slot == part.slot) widest = std::max(widest, WidestLine(column.first, column.last));
        }
        SetMargin(std::max(0.0, (h.pageW - widest) * 0.5));
    }
    for (const SlideColumn& column : slide_->columns) {
        if (column.slot != part.slot) continue;
        for (uint32_t index = column.first; index < column.last; index++) LayBlock(part, index, column.last);
    }
    part.used = h.pageH - h.y - after_;
}

void DeckRenderer::LayBlock(Part& part, uint32_t index, uint32_t last) {
    const Block& block = h.blocks[index];
    const uint8_t align = block.align != 0 ? block.align : frame_.align;
    const bool item = block.type == BlockType::Bullet || block.type == BlockType::Numbered;
    if (!item && grouped_) {
        grouped_ = false;
        SetMargin(0.0);
    } else if (item && !grouped_ && align == 2 && !frame_.wrap) {
        // A list in centred text: its items one below the other, as wide as the widest, in the middle.
        uint32_t end = index + 1;
        while (end < last && (h.blocks[end].type == BlockType::Bullet || h.blocks[end].type == BlockType::Numbered)) end++;
        grouped_ = true;
        SetMargin(std::max(0.0, (h.pageW - WidestLine(index, end)) * 0.5));
    }
    const double top = h.y;
    const size_t from = h.content.size();
    double fit = 1.0;
    if (block.type == BlockType::Heading) {
        LayHeading(block, index, align);
    } else if (block.type == BlockType::Image) {
        LayImage(part, block, index);
    } else if (block.type != BlockType::Code || block.codeLanguage != kMermaidCode || !LayDiagram(part, block, index)) {
        if (block.type == BlockType::Paragraph && align >= 2) {
            SlideParagraph paragraph{ block.text, align };
            if (!Measured(block, align)) Call(SlideCall::AlignedParagraph, 0, &paragraph);
        } else {
            fit = block.type == BlockType::Code ? LayCode(block) : 1.0;
            if (fit == 1.0) DrawBlock(block);
        }
        if (h.y != top) after_ = SpaceAfter(block) * fit;
        NotePlace(index, h.margin, ColumnWidth(), top, h.y + (h.y != top ? after_ : 0.0));
        if (geometry_ != nullptr) geometry_->slides[index_].back().scale = static_cast<float>(fit);
        if (!block.children.empty()) NoteNested(index, from);
    }
    if (geometry_ != nullptr) h.content.resize(from);   // nothing shows what was drawn
    if (map_ != nullptr && block.sourceLine != kNoSourceLine) {
        SourceBlock entry;
        entry.firstLine = deck_.SourceLine(block.sourceLine);
        entry.endLine = deck_.SourceLine(block.sourceLine + std::max<uint32_t>(block.sourceLines, 1) - 1) + 1;
        entry.page = entry.endPage = static_cast<uint32_t>(Page());
        entry.top = static_cast<float>(top);
        entry.bottom = static_cast<float>(h.y);
        map_->push_back(entry);
    }
}

// Code whose lines are too long for the column gets smaller, to half its size at most, before they break,
// as Marp's themes make it. Lays it out and returns its size, or 1, nothing done, for code that fits.
double DeckRenderer::LayCode(const Block& block) {
    const double width = ColumnWidth();
    const double widest = WidestLine(block, 0.0);
    if (widest <= width) return 1.0;
    // Two decimals, as the operands have them.
    const double fit = std::max(0.5, RayoMd::ExactMath::Floor(width / (widest + 0.5) * 100.0) / 100.0);
    const double top = h.y;
    const double pageW = h.pageW;
    h.content += "q ";
    for (const double value : { fit, 0.0, 0.0, fit, h.margin * (1.0 - fit), top * (1.0 - fit) }) {
        AppendFixed2(h.content, value);
        h.content += ' ';
    }
    h.content += "cm\n";
    h.pageW = h.margin * 2.0 + width / fit;
    DrawBlock(block);
    h.pageW = pageW;
    h.y = top + (h.y - top) * fit;
    h.content += "Q\n";
    return fit;
}

// The space a renderer leaves below a block, in units.
double DeckRenderer::SpaceAfter(const Block& block) const {
    switch (block.type) {
    case BlockType::Paragraph: return 5.0;
    case BlockType::Bullet:
    case BlockType::Numbered: return block.children.empty() ? 7.0 : SpaceAfter(block.children.back());
    case BlockType::Quote: return 7.0;
    case BlockType::Code: return 8.0;
    case BlockType::MathBlock:
    case BlockType::Table: return 9.0;
    case BlockType::Image: return kPictureSpace;
    case BlockType::Rule: return 13.0;
    default: return 0.0;
    }
}

void DeckRenderer::NotePlace(uint32_t block, double x, double width, double top, double bottom, double size, bool picture) {
    if (geometry_ == nullptr) return;
    geometry_->slides[index_].push_back({ block, part_, picture, false, static_cast<float>(x), static_cast<float>(top),
        static_cast<float>(width), static_cast<float>(bottom), 1.0f, static_cast<float>(size) });
}

// An operand of the renderers' ("-12.5") and the blank after it, off the front of `text`; false for anything else.
bool TakeOperand(std::string_view& text, double& value) {
    size_t at = !text.empty() && text[0] == '-' ? 1 : 0;
    double number = 0.0;
    double unit = 0.0;       // of the next decimal, 0 before the point
    const size_t first = at;
    for (; at < text.size() && text[at] != ' '; at++) {
        if (text[at] == '.' && unit == 0.0) {
            unit = 0.1;
        } else if (text[at] < '0' || text[at] > '9') {
            return false;
        } else if (unit == 0.0) {
            number = number * 10.0 + (text[at] - '0');
        } else {
            number += (text[at] - '0') * unit;
            unit *= 0.1;
        }
    }
    if (at == first || at == text.size()) return false;
    value = first == 1 ? -number : number;
    text.remove_prefix(at + 1);
    return true;
}

// The pictures the renderer drew inside of `block`, in the content from `from` on: each a line
// "q W 0 0 H X Y cm /ImN Do Q" of its own, which no text can look like.
void DeckRenderer::NoteNested(uint32_t block, size_t from) {
    if (geometry_ == nullptr) return;
    const std::string_view drawn = std::string_view(h.content).substr(from);
    for (size_t at = 0; at < drawn.size();) {
        const size_t end = std::min(drawn.find('\n', at), drawn.size());
        std::string_view line = drawn.substr(at, end - at);
        at = end + 1;
        double m[6];
        if (line.substr(0, 2) != "q ") continue;
        line.remove_prefix(2);
        if (!std::all_of(std::begin(m), std::end(m), [&line](double& value) { return TakeOperand(line, value); }) ||
            line.substr(0, 6) != "cm /Im") {
            continue;
        }
        NotePlace(block, m[4], m[0], m[5] + m[3], m[5], 0.0, true);
        geometry_->slides[index_].back().nested = true;
    }
}

void DeckRenderer::LayHeading(const Block& block, uint32_t index, uint8_t align) {
    const int level = std::clamp(block.level, 1, 6);
    const std::string_view color = level == 1 ? kTitleOperand : kHeadingOperand;
    double size = frame_.headings[level] / full_;
    // The space above it takes in the one the block before left.
    if (h.y != h.pageH) h.y -= std::max(0.0, frame_.headingTop / full_ - after_);
    const double top = h.y;
    const double width = ColumnWidth();
    const bool fits = block.sourceLine != kNoSourceLine && deck_.IsFit(block.sourceLine);
    if (block.hasMath) {
        if (fits) {
            // A little less than all of it, as its parts are measured one by one.
            const double whole = HeadingWidth(block, 100.0) * 0.01;
            if (whole > 0.0) size = std::min(width * 0.98 / whole, h.pageH * 0.8 / 1.35);
        }
        SlideHeading heading{ block, size, color, frame_.bold, align };
        Call(SlideCall::MathHeading, 0, &heading);
    } else if (!block.text.empty()) {
        const std::string text = Utf8(block.text);
        std::vector<std::string_view> lines;
        if (fits) {
            const double whole = h.font.Width(text, 1000.0, frame_.bold) * 0.001;
            if (whole > 0.0) size = std::min(width / whole, h.pageH * 0.8 / 1.35);
            lines.push_back(text);
        } else {
            WrapText(text, width, size, frame_.bold, lines);
        }
        h.headings.push_back({ level, block.text, Page(), h.y });
        for (const std::string_view line : lines) {
            if (geometry_ != nullptr) {
                h.y -= size * 1.35;
                continue;
            }
            double x = h.margin;
            if (align >= 2) x += (width - h.font.Width(line, size, frame_.bold)) * (align == 2 ? 0.5 : 1.0);
            h.content += "q ";
            h.content += color;
            h.content += " rg ";
            h.font.Emit(h.content, line, x, h.y - size, size, frame_.bold);
            h.content += "Q\n";
            h.y -= size * 1.35;
        }
    }
    NotePlace(index, h.margin, width, top, h.y, size);
    after_ = frame_.headingBottom / full_;
    h.y -= after_;
}

// The lines of `text` no wider than `width`, broken at blanks; a word wider than that is cut between
// characters. Each word is measured once.
void DeckRenderer::WrapText(const std::string& text, double width, double size, bool bold, std::vector<std::string_view>& lines) const {
    const std::string_view all(text);
    const double blank = h.font.Width(" ", size, bold);
    size_t start = 0;       // the line's first byte
    size_t end = 0;         // and the end of its last word
    double used = 0.0;
    for (size_t at = all.find_first_not_of(' '); at != std::string_view::npos; at = all.find_first_not_of(' ', at)) {
        const size_t stop = std::min(all.find(' ', at), all.size());
        double word = h.font.Width(all.substr(at, stop - at), size, bold);
        if (end > start && used + blank + word > width) {
            lines.push_back(all.substr(start, end - start));
            start = end;
        }
        if (end > start) {
            used += blank + word;
        } else {
            start = at;
            if (word > width) {
                word = 0.0;
                for (size_t cut = at; cut < stop;) {
                    size_t next = cut + 1;
                    while (next < stop && (static_cast<unsigned char>(all[next]) & 0xC0) == 0x80) next++;
                    const double one = h.font.Width(all.substr(cut, next - cut), size, bold);
                    if (cut > start && word + one > width) {
                        lines.push_back(all.substr(start, cut - start));
                        start = cut;
                        word = 0.0;
                    }
                    word += one;
                    cut = next;
                }
            }
            used = word;
        }
        end = at = stop;
    }
    if (end > start) lines.push_back(all.substr(start, end - start));
}

// An image, or a row of them side by side, 6 apart, on as many lines as the column needs: in CSS pixels
// of the slide, no wider than the column and no higher than it or the cap.
void DeckRenderer::LayImage(Part& part, const Block& block, uint32_t index) {
    const double top = h.y;
    const double column = ColumnWidth();
    const uint8_t align = block.align != 0 ? block.align : frame_.align;
    std::vector<Shown> shown;
    const auto resolve = [&](const ImageSource& source) {
        const std::string path = Utf8(source.src);
        SlidePicture request{ path, source, {} };
        const bool resolved = Call(SlideCall::Picture, 0, &request);
        shown.push_back({ request.image, &source, 0.0, 0.0 });
        return resolved && request.image.width > 0 && request.image.height > 0;
    };
    bool all = resolve(*block.image);
    for (const ImageSource& image : block.image->row) all = all && resolve(image);
    if (!all) {
        Call(SlideCall::ImageText, align, const_cast<Block*>(&block));
        after_ = 5.0;
        NotePlace(index, h.margin, column, top, h.y + after_);
        return;
    }
    const double highest = std::min(cap_, part.box.height) / scale_;
    for (Shown& one : shown) SizeImage(one, column, highest);
    for (size_t first = 0; first < shown.size();) {
        size_t last = first;
        double width = -kPictureGap;
        double height = 0.0;
        while (last < shown.size() && (last == first || width + kPictureGap + shown[last].width <= column + 1e-6)) {
            width += kPictureGap + shown[last].width;
            height = std::max(height, shown[last].height);
            last++;
        }
        const double bottom = h.y - height;
        double x = h.margin + (align >= 2 ? (column - width) * (align == 2 ? 0.5 : 1.0) : 0.0);
        for (; first < last; first++) {
            const Shown& one = shown[first];
            DrawImage(one.image, x, bottom, one.width, one.height);
            if (!one.source->link.empty()) {
                Links().push_back({ x, bottom, x + one.width, bottom + one.height, SharedUrl(one.source->link) });
            }
            NotePlace(index, x, one.width, bottom + one.height, bottom, 0.0, true);
            x += one.width + kPictureGap;
        }
        part.pictures.push_back(height);
        h.y = bottom - (last < shown.size() ? kPictureGap : 0.0);
    }
    after_ = kPictureSpace;
    h.y -= after_;
}

// An image's size in a column `column` wide and `highest` high.
void DeckRenderer::SizeImage(Shown& image, double column, double highest) const {
    const double pixel = deck_.pixel / full_;
    const ImageSource& source = *image.source;
    image.width = image.image.width * pixel;
    image.height = image.image.height * pixel;
    // An <img>'s or a Marp image's size: points at 0.75 a pixel.
    const double wide = source.widthPercent ? source.widthHint * column : source.widthHint / 0.75 * pixel;
    const double high = source.heightHint / 0.75 * pixel;
    const double ratio = image.height / image.width;
    if (wide > 0.0) image.width = wide;
    else if (high > 0.0) image.width = high / ratio;
    image.height = high > 0.0 ? high : image.width * ratio;
    const double fit = std::min(1.0, std::min(column / image.width, highest / image.height));
    image.width *= fit;
    image.height *= fit;
}

// A ```mermaid block as its diagram, in the middle, its text as large to the slide's as on a page. It is
// drawn in the colours of the deck's own look: on a slide of another it stands on that look's ground.
bool DeckRenderer::LayDiagram(Part& part, const Block& block, uint32_t index) {
    SlideDrawing drawing{ block.text, {} };
    if (!Call(SlideCall::Diagram, 0, &drawing) || drawing.image.width <= 0 || drawing.image.height <= 0) return false;
    const bool ground = slide_->look != deck_.look && !options_.blackText;
    const double pad = ground ? 8.0 : 0.0;
    double width = drawing.image.width * 0.75;
    double height = drawing.image.height * 0.75;
    const double highest = std::min(cap_, part.box.height) / scale_ - pad * 2.0;
    const double fit = std::min(1.0, std::min((ColumnWidth() - pad * 2.0) / width, highest / height));
    if (!(fit > 0.0)) return false;
    width *= fit;
    height *= fit;
    const double x = h.margin + (ColumnWidth() - width) * 0.5;
    const double bottom = h.y - pad - height;
    if (ground) {
        Slide plain;
        plain.look = deck_.look;
        FillRect(x - pad, bottom - pad, width + pad * 2.0, height + pad * 2.0, ColorsOf(deck_, plain, options_).background);
    }
    DrawImage(drawing.image, x, bottom, width, height);
    NotePlace(index, x, width, bottom + height, bottom, 0.0, true);
    part.pictures.push_back(height + pad * 2.0);
    after_ = kPictureSpace;
    h.y = bottom - pad - after_;
    return true;
}

// The notes that links [from, to), the ones of column `part`, refer to for the first time in the deck.
void DeckRenderer::FindNotes(size_t from, size_t to, uint8_t part) {
    const std::vector<LinkRect>& links = Links();
    for (size_t at = from; at < to; at++) {
        const std::string_view url = links[at].url.View();
        if (url.size() < 3 || url[0] != '#' || url[1] != '^') continue;
        size_t number = 0;
        for (size_t digit = 2; digit < url.size() && url[digit] >= '0' && url[digit] <= '9' && number <= noted_.size(); digit++) {
            number = number * 10 + static_cast<size_t>(url[digit] - '0');
        }
        if (number == 0 || number > noted_.size() || noted_[number - 1]) continue;
        const auto& references = h.noteMarks.references;
        if (number > references.size() || references[number - 1].top == NoteMarks::kUnplaced || references[number - 1].page != Page()) continue;
        noted_[number - 1] = true;
        notes_.push_back({ number - 1, part });
    }
}

// The notes the slide refers to first, below its last column under a short rule, and those they refer to.
void DeckRenderer::LayNotes() {
    if (noted_.empty()) return;
    for (size_t part = 0; part < parts_.size(); part++) {
        FindNotes(parts_[part].links, part + 1 < parts_.size() ? parts_[part + 1].links : Links().size(), static_cast<uint8_t>(part));
    }
    if (notes_.empty()) return;
    if (grouped_) SetMargin(0.0);
    const double width = ColumnWidth();
    h.y -= kNoteRuleSpace * 0.5;
    std::string& out = h.content;
    out += "q ";
    out += kRuleOperand;
    out += " RG 0.5 w ";
    AppendFixed2(out, h.margin);
    out += ' ';
    AppendFixed2(out, h.y);
    out += " m ";
    AppendFixed2(out, h.margin + width / 3.0);
    out += ' ';
    AppendFixed2(out, h.y);
    out += " l S Q\n";
    h.y -= kNoteRuleSpace * 0.5;
    h.bodySize *= kNoteTextFactor;
    h.lineHeight = h.bodySize * 1.35;
    for (size_t at = 0; at < notes_.size(); at++) {
        const size_t note = notes_[at].note;
        const double top = h.y;
        const size_t from = h.content.size();
        const size_t links = Links().size();
        h.noteMarks.notes[note] = { Page(), top };
        Call(SlideCall::Note, note);
        after_ = 5.0;
        NotePlace(static_cast<uint32_t>(h.blocks.size() + note), h.margin, width, top, h.y + after_);
        NoteNested(static_cast<uint32_t>(h.blocks.size() + note), from);
        FindNotes(links, Links().size(), part_);
    }
    parts_.back().used = h.pageH - h.y - after_;
}

double DeckRenderer::UsedHeight() const {
    double above = 0.0;
    double beside = 0.0;
    for (const Part& part : parts_) {
        if (frame_.stacked && (part.slot == SlideSlot::Main || part.slot == SlideSlot::Bottom)) above += part.used;
        else beside = std::max(beside, part.used);
    }
    return (above + beside) * scale_;
}

// How high the slide's pictures may be, in points, so that it is `excess` lower; 0 when that would leave
// less than 0.3 of their height.
double DeckRenderer::LowerCap(double excess) const {
    const Part* tallest = nullptr;
    std::vector<double> heights;
    for (const Part& part : parts_) {
        if (frame_.stacked && (part.slot == SlideSlot::Main || part.slot == SlideSlot::Bottom)) {
            heights.insert(heights.end(), part.pictures.begin(), part.pictures.end());
        } else if (tallest == nullptr || part.used > tallest->used) {
            tallest = &part;
        }
    }
    if (tallest != nullptr) heights.insert(heights.end(), tallest->pictures.begin(), tallest->pictures.end());
    double total = 0.0;
    for (double& height : heights) total += height *= scale_;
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

// Takes the slide's columns back, to lay them out again.
void DeckRenderer::Rewind() {
    const Part& first = parts_.front();
    const auto cut = [](auto& list, size_t size) { list.erase(list.begin() + static_cast<std::ptrdiff_t>(size), list.end()); };
    h.content.resize(first.place);
    cut(Links(), first.links);
    cut(h.headings, first.headings);
    cut(h.ids, first.ids);
    if (map_ != nullptr) cut(*map_, first.map);
    if (geometry_ != nullptr) cut(geometry_->slides[index_], first.placed);
    for (const NoteRef& ref : notes_) {
        noted_[ref.note] = false;
        h.noteMarks.references[ref.note].top = NoteMarks::kUnplaced;
    }
    notes_.clear();
    Call(SlideCall::Restore);
}

// The columns in their places: what is still too high for the slide made smaller as it stands.
void DeckRenderer::PlaceParts(double available, double used) {
    const double shrink = used > available ? available / used : 1.0;
    const double scale = scale_ * shrink;
    const double top = frame_.main.top + (frame_.middle ? (available - used * shrink) * 0.5 : 0.0);
    double above = 0.0;
    for (size_t index = 0; index < parts_.size(); index++) {
        const Part& part = parts_[index];
        double partTop = top;
        if (frame_.stacked && part.slot == SlideSlot::Bottom) partTop = frame_.main.top + available - part.used * scale;
        else if (part.slot != SlideSlot::Main) partTop += above;
        if (frame_.stacked && part.slot == SlideSlot::Main) above = part.used * scale;
        const double free = part.box.width * (1.0 - shrink);
        const double x = part.box.x + (frame_.align == 2 ? free * 0.5 : frame_.align == 3 ? free : 0.0);
        FinishPart(index, scale, x, deck_.height - partTop - scale * (part.box.height / scale_));
    }
}

// Column `index` at `scale` from (x, y) on: its `cm` written, its colours the slide's, and its links,
// headings and marks moved with it.
void DeckRenderer::FinishPart(size_t index, double scale, double x, double y) {
    const Part& part = parts_[index];
    const Part* const next = index + 1 < parts_.size() ? &parts_[index + 1] : nullptr;
    const auto across = [&](double value) { return x + scale * value; };
    const auto up = [&](double value) { return y + scale * value; };
    const auto down = [&](float value) { return static_cast<float>(deck_.height - up(value)); };
    if (geometry_ == nullptr) {
        char* const content = h.content.data();
        WritePlace(content + part.place, scale, x, y);
        const Operands operands(colors_);
        RecolorContent(content + part.place + kPlaceBytes, content + (next != nullptr ? next->place : h.content.size()),
            operands.colors, operands.count);
    }
    std::vector<LinkRect>& links = Links();
    for (size_t at = part.links; at < (next != nullptr ? next->links : links.size()); at++) {
        LinkRect& link = links[at];
        link.x1 = across(link.x1);
        link.x2 = across(link.x2);
        link.y1 = up(link.y1);
        link.y2 = up(link.y2);
    }
    for (size_t at = part.headings; at < (next != nullptr ? next->headings : h.headings.size()); at++) h.headings[at].top = up(h.headings[at].top);
    for (size_t at = part.ids; at < (next != nullptr ? next->ids : h.ids.size()); at++) h.ids[at].top = up(h.ids[at].top);
    if (map_ != nullptr) {
        for (size_t at = part.map; at < (next != nullptr ? next->map : map_->size()); at++) {
            SourceBlock& entry = (*map_)[at];
            entry.top = down(entry.top);
            entry.bottom = down(entry.bottom);
        }
    }
    if (geometry_ != nullptr) {
        std::vector<PlacedBlock>& placed = geometry_->slides[index_];
        for (size_t at = part.placed; at < (next != nullptr ? next->placed : placed.size()); at++) {
            PlacedBlock& block = placed[at];
            block.x = static_cast<float>(across(block.x));
            block.top = down(block.top);
            block.bottom = down(block.bottom);
            block.width = static_cast<float>(block.width * scale);
            block.size = static_cast<float>(block.size * scale);
            block.scale = static_cast<float>(block.scale * scale);
        }
    }
    for (const NoteRef& ref : notes_) {
        if (ref.part == index) h.noteMarks.references[ref.note].top = up(h.noteMarks.references[ref.note].top);
        if (next == nullptr) h.noteMarks.notes[ref.note].top = up(h.noteMarks.notes[ref.note].top);
    }
}

// ---------------------------------------------------------------------------------------------
// The widest line of blocks, for a column in the middle: in units, kFar for what takes all there is

double DeckRenderer::WidestLine(uint32_t first, uint32_t last) const {
    double widest = 0.0;
    for (uint32_t index = first; index < last; index++) widest = std::max(widest, WidestLine(h.blocks[index], 0.0));
    return widest + 0.5;   // sums of parts may differ from the renderer's in the last bits
}

// A picture as wide as its height leaves it (MeasureImages).
double DeckRenderer::PictureWidth(const Block& block) const {
    const auto known = extents_.find(&block);
    if (known == extents_.end()) return kFar;
    const auto [width, height] = known->second;
    return width * std::min(1.0, std::min(cap_, frame_.main.height) / scale_ / height);
}

double DeckRenderer::WidestText(const std::string& markdown) const {
    double widest = 0.0;
    double line = 0.0;
    bool blank = false;   // the line so far ends with one
    // Code is as wide as Courier's characters where the document's font does not draw it, and so is a blank before it.
    const auto width = [this](const InlineSpan& span, std::string_view text) {
        const std::string shown = Utf8(text);
        if (!span.code || h.trueType) return h.font.Width(shown, kText, span.bold);
        return static_cast<double>(std::count_if(shown.begin(), shown.end(), [](char ch) { return (static_cast<unsigned char>(ch) & 0xC0) != 0x80; })) * kText * 0.6;
    };
    for (const InlineSpan& span : ParseInlineSpans(markdown)) {
        if (span.math == InlineMath::Inline || span.math == InlineMath::Display) {
            line += FormulaWidth(span.text, kText, span.math == InlineMath::Display, span.bold);
            blank = false;
            continue;
        }
        std::string_view text = span.text;
        if (blank && span.code && !h.trueType) line += kText * (0.6 - 0.278);
        for (size_t feed = text.find('\n'); feed != std::string_view::npos || span.lineBreak; feed = text.find('\n')) {
            widest = std::max(widest, line + width(span, text.substr(0, feed)));
            line = 0.0;
            text.remove_prefix(feed == std::string_view::npos ? text.size() : feed + 1);
            if (feed == std::string_view::npos) break;
        }
        line += width(span, text);
        blank = !text.empty() && text.back() == ' ';
    }
    return std::max(widest, line);
}

// A formula in text of `size`; its source's where it is not typeset.
double DeckRenderer::FormulaWidth(std::string_view tex, double size, bool display, bool bold) const {
    const std::string source = Utf8(tex);
    const MathFormula formula = MathFormula::Layout(source, size * kMathSize, display, nullptr, 0.0, bold);
    return formula.Empty() || formula.SourceFallback() ? static_cast<double>(source.size() + 4) * size * 0.6 : formula.Width();
}

// A heading's text in `size` on one line.
double DeckRenderer::HeadingWidth(const Block& block, double size) const {
    if (!block.hasMath) return h.font.Width(Utf8(block.text), size, frame_.bold);
    double width = 0.0;
    ForEachMathTextSegment(block.text, [&](std::string_view segment, bool isMath) {
        if (!isMath) width += h.font.Width(Utf8(segment), size, frame_.bold);
        else if (segment[0] == kNoteMark) width += static_cast<double>(segment.size()) * size * 0.4;
        else width += FormulaWidth(segment, size, false, frame_.bold);
    });
    return width;
}

// `inset`: how far the margins of an item's children are in, on both sides.
double DeckRenderer::WidestLine(const Block& block, double inset) const {
    switch (block.type) {
    case BlockType::Paragraph: return inset * 2.0 + WidestText(block.text);
    case BlockType::Heading: {
        if (block.sourceLine != kNoSourceLine && deck_.IsFit(block.sourceLine)) return kFar;
        return inset * 2.0 + HeadingWidth(block, frame_.headings[std::clamp(block.level, 1, 6)] / full_);
    }
    case BlockType::Bullet:
    case BlockType::Numbered: {
        const double indent = inset + 16.0 + block.level * 18.0;
        const double marker = block.task != 0 ? kText * 0.7 + 5.0
            : block.type == BlockType::Bullet ? kText * 0.75 : h.font.Width(std::to_string(block.number) + ". ", kText, false);
        double widest = indent + inset + marker + WidestText(block.text);
        for (const Block& child : block.children) widest = std::max(widest, WidestLine(child, indent));
        return widest;
    }
    case BlockType::Code: {
        if (block.codeLanguage == kMermaidCode) return PictureWidth(block);
        // Courier's lines by their characters, one a byte in WinAnsi but for its few codes without one.
        const std::string code = !h.trueType && IsAscii(block.text) ? std::string() : Utf8(block.text);
        if (code.empty()) {
            size_t longest = 0;
            for (size_t at = 0; at < block.text.size();) {
                const size_t end = std::min(block.text.find('\n', at), block.text.size());
                longest = std::max(longest, end - at);
                at = end + 1;
            }
            return inset * 2.0 + static_cast<double>(longest) * kCode * 0.6 + 16.0;
        }
        double widest = 0.0;
        for (size_t at = 0; at < code.size();) {
            const size_t end = std::min(code.find('\n', at), code.size());
            const std::string_view line = std::string_view(code).substr(at, end - at);
            const auto characters = std::count_if(line.begin(), line.end(), [](char ch) { return (static_cast<unsigned char>(ch) & 0xC0) != 0x80; });
            widest = std::max(widest, h.trueType ? h.font.Width(line, kCode, false) : static_cast<double>(characters) * kCode * 0.6);
            at = end + 1;
        }
        return inset * 2.0 + widest + 16.0;
    }
    case BlockType::Image:
        // Inside of an item it has the size SizeNested gave it.
        if (inset > 0.0 && !block.image->widthPercent && block.image->widthHint > 0.0f) return inset * 2.0 + block.image->widthHint;
        return PictureWidth(block);
    case BlockType::Anchor: return 0.0;
    default: return kFar;
    }
}

} // namespace

void RenderDeck(const SlideHost& host, Deck& deck, const PdfOptions& options, DeckGeometry* geometry) {
    DeckRenderer(host, deck, options, geometry).Render();
}

namespace {

// Blocks as a layout draws them (CopyDeck).
struct DeckCopy {
    const bool latin;

    std::string operator()(const std::string& text) const {
        if (!latin) return text;
        std::string coded;
        RayoMd::Text::TranscodeToWinAnsiLossy(text, coded);
        return coded;
    }
    ImageSource operator()(const ImageSource& image) const {
        ImageSource copy;
        copy.src = (*this)(image.src);
        copy.link = (*this)(image.link);
        copy.widthHint = image.widthHint;
        copy.heightHint = image.heightHint;
        copy.widthPercent = image.widthPercent;
        copy.alt = (*this)(image.alt);
        for (const ImageSource& next : image.row) copy.row.push_back((*this)(next));
        return copy;
    }
    std::vector<Block> operator()(const std::vector<Block>& blocks) const {
        std::vector<Block> copies;
        copies.reserve(blocks.size());
        for (const Block& block : blocks) {
            Block& copy = copies.emplace_back();
            copy.type = block.type;
            copy.level = block.level;
            copy.number = block.number;
            copy.task = block.task;
            copy.alert = block.alert;
            copy.codeLanguage = block.codeLanguage;
            copy.text = (*this)(block.text);
            if (block.image) copy.image = std::make_unique<ImageSource>((*this)(*block.image));
            for (const std::vector<std::string>& row : block.rows) {
                std::vector<std::string>& cells = copy.rows.emplace_back();
                for (const std::string& cell : row) cells.push_back((*this)(cell));
            }
            copy.children = (*this)(block.children);
            copy.aligns = block.aligns;
            copy.hasMath = block.hasMath;
            copy.align = block.align;
            copy.sourceLines = block.sourceLines;
            copy.sourceLine = block.sourceLine;
        }
        return copies;
    }
};

} // namespace

void CopyDeck(const DeckGeometry& parsed, bool latin, std::vector<Block>& blocks, Footnotes& notes) {
    const DeckCopy copy{ latin };
    blocks = copy(parsed.blocks);
    notes.notes = copy(parsed.notes.notes);
    notes.referenced = parsed.notes.referenced;
    for (const auto& [label, number] : parsed.notes.numbers) notes.numbers.emplace(copy(label), number);
}

} // namespace TinyPdf
