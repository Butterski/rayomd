// SPDX-License-Identifier: Apache-2.0

#include "picture_store.h"

#include "access_policy.h"
#include "embeds.h"
#include "export_shared.h"
#include "highlight.h"
#include "image_info.h"
#include "mermaid.h"
#include "svg.h"
#include "../common/file_io.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace TinyPdf::Internal {
namespace {

constexpr size_t kMaxAllImageBytes = size_t(256) << 20;
// A build's diagrams as SVG, as the EPUB's; past it they are code.
constexpr size_t kMaxDiagramBytes = size_t(64) << 20;
// The PNG beside an SVG picture: two pixels a point.
constexpr double kPixelsPerPoint = 2.0;

} // namespace

void FitPicture(const Picture& picture, const ImageSource& source, double maxWidth, double maxHeight, double& width,
    double& height) {
    double w = picture.pointWidth > 0.0 ? picture.pointWidth : picture.width * 0.75;
    double h = picture.pointWidth > 0.0 ? picture.pointHeight : picture.height * 0.75;
    const double wantW = source.widthPercent ? source.widthHint * maxWidth : source.widthHint;
    const double wantH = source.heightHint;
    if (wantW > 0.0 && wantH > 0.0) {
        w = wantW;
        h = wantH;
    } else if (wantW > 0.0) {
        h *= wantW / w;
        w = wantW;
    } else if (wantH > 0.0) {
        w *= wantH / h;
        h = wantH;
    }
    const double scale = std::min(1.0, std::min(maxWidth / w, maxHeight / h));
    width = w * scale;
    height = h * scale;
}

PictureStore::PictureStore(const PdfOptions& options) : options_(options), policy_(options) {}

bool PictureStore::Cancelled() const {
    return CancelSet(options_.cancel);
}

void PictureStore::SetChapter(const std::string& path) {
    policy_.SetChapter(path);
}

FormRasterizer& PictureStore::Raster() {
    if (raster_ == nullptr) raster_.reset(new FormRasterizer(options_));
    return *raster_;
}

uint32_t PictureStore::Show(const ImageSource& source, std::string_view folder) {
    if (Cancelled()) return kNoPicture;
    const uint32_t picture = Resolve(source, folder);
    if (picture == kNoPicture) failed++;
    return picture;
}

// A file is read once a build however its path is spelled, as in the EPUB.
uint32_t PictureStore::Resolve(const ImageSource& source, std::string_view folder) {
    const uint32_t base = EmbedImageBase(source);
    std::string sourceKey = std::to_string(base);
    sourceKey += '\0';
    if (!IsHttpUrl(source.src)) sourceKey += folder;
    sourceKey += '\0';
    sourceKey += source.src;
    const auto known = bySource_.find(sourceKey);
    if (known != bySource_.end()) return known->second;
    uint32_t index = kNoPicture;
    ResolvedImage resolved;
    if (ResolveImageSource(policy_, options_, source.src, base, resolved)) {
        const auto added = byKey_.find(resolved.key);
        if (added != byKey_.end()) {
            index = added->second;
        } else {
            std::string bytes;
            const bool read = ReadResolvedImage(resolved, options_, urlBudget_, source.src, bytes);
            if (Cancelled()) return kNoPicture;   // a cancelled read is no failure to keep
            if (read) index = AddBytes(std::move(bytes));
            byKey_.emplace(resolved.key, index);
        }
    }
    bySource_.emplace(std::move(sourceKey), index);
    return index;
}

uint32_t PictureStore::New(size_t size, const char* extension, const char* type, uint32_t width, uint32_t height) {
    bytes_ += size;
    all.emplace_back();
    Picture& picture = all.back();
    picture.extension = extension;
    picture.type = type;
    picture.width = width;
    picture.height = height;
    return static_cast<uint32_t>(all.size() - 1);
}

uint32_t PictureStore::AddBytes(std::string&& bytes) {
    const char* extension = "";
    bool stored = true;
    const char* type = ImageType(bytes, extension, stored);
    if (type == nullptr ? LooksLikeSvg(bytes) : std::strcmp(extension, "svg") == 0)
        return AddSvg(std::move(bytes), type != nullptr);
    uint32_t width = 0, height = 0;
    if (type == nullptr || std::strcmp(extension, "webp") == 0 || !ImagePixelSize(bytes, width, height) ||
        bytes_ + bytes.size() > kMaxAllImageBytes || !Room(1)) {
        return kNoPicture;
    }
    const uint32_t index = New(bytes.size(), extension, type, width, height);
    all[index].data = std::move(bytes);
    return index;
}

// The SVG part, which Word and PowerPoint 2019 and later and LibreOffice 24.2 and later draw, and
// beside it the PNG, which older readers draw; an SVG that is no XML as the EPUB stores it as its
// PNG alone. kNoPicture when the SVG cannot be drawn (as in the PDF, which then shows the alt
// text) or its PNG not made. The PNG's bytes are the rasterizer's, held without a copy.
uint32_t PictureStore::AddSvg(std::string&& svg, bool wellFormed) {
    if (Cancelled()) return kNoPicture;
    std::shared_ptr<const std::string> png;
    double pointWidth = 0, pointHeight = 0;
    uint32_t width = 0, height = 0;
    if (!Raster().DrawSvg(svg, kPixelsPerPoint, png, pointWidth, pointHeight) || !ImagePixelSize(*png, width, height)) {
        return kNoPicture;
    }
    if (!wellFormed) svg.clear();
    if (bytes_ + svg.size() + png->size() > kMaxAllImageBytes || !Room(2)) return kNoPicture;
    uint32_t vector = kNoPicture;
    if (!svg.empty()) {
        vector = New(svg.size(), "svg", "image/svg+xml", 0, 0);
        all[vector].data = std::move(svg);
    }
    const uint32_t index = New(png->size(), "png", "image/png", width, height);
    Picture& drawn = all[index];
    drawn.held = std::move(png);
    drawn.svg = vector;
    drawn.pointWidth = pointWidth;
    drawn.pointHeight = pointHeight;
    return index;
}

uint32_t PictureStore::Logo() {
    if (logoRead_) return logo_;
    logoRead_ = true;
    const std::string& path = options_.theme.logoPath;
    if (path.empty()) return kNoPicture;
    std::string bytes;
    bool local = true;
#ifdef _WIN32
    local = IsLocalThemeFile(path);
#endif
    if (local && RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(path), kMaxImageBytes, bytes)) {
        logo_ = AddBytes(std::move(bytes));
    }
    if (logo_ == kNoPicture) failed++;   // as the PDF counts a logo it cannot show
    return logo_;
}

// A diagram's SVG as the body draws it: Mermaid's, which is well-formed XML (the fuzz target `mermaid` holds it to
// that), in the Helvetica of its layout, grey for --black-text.
bool PictureStore::DiagramSvg(std::string_view source, std::string& svg) {
    if (!Mermaid::ToSvg(source, Raster().Host(), Mermaid::PaletteFor(options_.theme, options_.blackText), svg) ||
        svg.compare(0, 4, "<svg") != 0) {
        return false;
    }
    svg.insert(4, " font-family=\"Helvetica, Arial, sans-serif\"");
    if (options_.blackText) svg = GreySvgColors(svg);
    return true;
}

uint32_t PictureStore::Diagram(std::string_view source) {
    if (Cancelled()) return kNoPicture;
    std::string key(source);
    const auto found = diagrams_.find(key);
    if (found != diagrams_.end()) return found->second;
    uint32_t picture = kNoPicture;
    std::string svg;
    const auto ahead = aheadSvgs_.find(key);
    const bool made = ahead != aheadSvgs_.end();
    if (made) svg = std::move(ahead->second);
    if (diagramBytes_ < kMaxDiagramBytes && (made || DiagramSvg(source, svg)) &&
        diagramBytes_ + svg.size() <= kMaxDiagramBytes) {
        diagramBytes_ += svg.size();
        picture = AddSvg(std::move(svg), true);
    }
    if (Cancelled()) return kNoPicture;   // a cancelled drawing is no failure to keep
    diagrams_.emplace(std::move(key), picture);
    return picture;
}

void PictureStore::DrawDiagramsAhead(const std::vector<Block>& blocks) {
    if (!options_.diagrams || !FormRasterizer::CanDrawAhead()) return;
    std::vector<std::string_view> svgs;
    std::string scratch;
    size_t bytes = diagramBytes_;
    WalkBlocks(blocks, [&](const Block& block) {
        if (block.type != BlockType::Code || block.codeLanguage != kMermaidCode || bytes >= kMaxDiagramBytes) return;
        std::string source(CodeText(block, scratch));
        if (diagrams_.count(source) != 0 || aheadSvgs_.count(source) != 0) return;
        std::string svg;
        if (!DiagramSvg(source, svg)) return;
        bytes += svg.size();
        svgs.push_back(aheadSvgs_.emplace(std::move(source), std::move(svg)).first->second);
    });
    if (!svgs.empty() && !Cancelled()) Raster().DrawAhead(svgs, kPixelsPerPoint);
}

} // namespace TinyPdf::Internal
