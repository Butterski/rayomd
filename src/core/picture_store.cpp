// SPDX-License-Identifier: Apache-2.0

#include "picture_store.h"

#include "access_policy.h"
#include "embeds.h"
#include "export_shared.h"
#include "highlight.h"
#include "image_info.h"
#include "mermaid.h"
#include "svg.h"
#include "xml_text.h"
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

void AppendTurn(std::string& out, uint8_t orientation) {
    static constexpr uint8_t kQuarters[9] = { 0, 0, 0, 2, 2, 3, 1, 1, 3 };
    static constexpr bool kMirrored[9] = { false, false, true, false, true, true, false, true, false };
    if (kQuarters[orientation] != 0) {
        out += " rot=\"";
        AppendUnsigned(out, kQuarters[orientation] * uint64_t(5400000));
        out += '"';
    }
    if (kMirrored[orientation]) out += " flipH=\"1\"";
}

PictureStore::PictureStore(const PdfOptions& options) : photos(options), failures(options), options_(options), policy_(options) {}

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
    if (picture == kNoPicture) failures.Add(source.src);
    return picture;
}

class PictureStore::PhotoFile final : public PhotoFitter::File {
public:
    PhotoFile(PictureStore& store, ResolvedImage& image, const std::string& src) : store_(store), image_(image), src_(src) {}
    bool Read(std::string& bytes) override { return ReadResolvedImage(image_, store_.options_, store_.urlBudget_, src_, bytes); }
    size_t Has(const std::string& key) override { return store_.byKey_.count(key); }

private:
    PictureStore& store_;
    ResolvedImage& image_;
    const std::string& src_;
};

// A file is read once a build however its path is spelled, as in the EPUB.
uint32_t PictureStore::Resolve(const ImageSource& source, std::string_view folder) {
    const uint32_t base = EmbedImageBase(source);
    std::string sourceKey = std::to_string(base);
    sourceKey += '\0';
    if (!IsHttpUrl(source.src)) sourceKey += folder;
    sourceKey += '\0';
    sourceKey += source.src;
    if (photos.Reduces()) sourceKey += photos.SizeKey(source);
    const auto known = bySource_.find(sourceKey);
    if (known != bySource_.end()) return known->second;
    uint32_t index = kNoPicture;
    ResolvedImage resolved;
    if (ResolveImageSource(policy_, options_, source.src, base, resolved)) {
        std::string bytes;
        FittedPhoto photo;
        PhotoFitter::Outcome outcome = PhotoFitter::Outcome::Whole;
        if (photos.Reduces()) {
            // A URL is fetched once: its photo has one size, the room's.
            PhotoFile file(*this, resolved, source.src);
            outcome = photos.Reduce(resolved.key, resolved.url ? nullptr : &source, file, bytes, photo);
        }
        const auto added = byKey_.find(resolved.key);
        if (added != byKey_.end()) {
            index = added->second;
        } else {
            if (outcome == PhotoFitter::Outcome::Reduced) {
                const size_t size = photo.bytes.size();
                index = AddPhoto(std::move(photo), size);
            } else if (outcome != PhotoFitter::Outcome::Unread) {
                index = Read(resolved, source.src, std::move(bytes), &source);
            }
            if (Cancelled()) return kNoPicture;   // a cancelled read is no failure to keep
            byKey_.emplace(resolved.key, index);
        }
    }
    bySource_.emplace(std::move(sourceKey), index);
    return index;
}

uint32_t PictureStore::Read(ResolvedImage& image, const std::string& src, std::string&& bytes, const ImageSource* source) {
    const char* extension = "";
    const char* type = nullptr;
    uint32_t width = 0, height = 0;
    uint8_t orientation = 1;
    if (keepFiles) {
        auto file = KeepResolvedImage(image, options_, [&](std::string_view head) {
            bool stored = false;
            const bool told = ImagePixelSize(head, width, height, orientation) && (orientation == 1 || turnsFrames) &&
                (type = ImageType(head, extension, stored)) != nullptr;
            return told ? HeadTells::All : HeadTells::More;
        });
        if (file != nullptr && charged_ + file->identity.size <= kMaxAllImageBytes && Room(1)) {
            if (orientation >= 5) std::swap(width, height);
            const uint32_t index = New(file->identity.size, extension, type, width, height);
            all[index].orientation = orientation;
            all[index].file = std::move(file);
            return index;
        }
    }
    if (bytes.empty() && !ReadResolvedImage(image, options_, urlBudget_, src, bytes)) return kNoPicture;
    return Cancelled() ? kNoPicture : AddBytes(std::move(bytes), image.key, source);
}

uint32_t PictureStore::New(size_t size, const char* extension, const char* type, uint32_t width, uint32_t height) {
    bytes_ += size;
    charged_ += size;
    all.emplace_back();
    Picture& picture = all.back();
    picture.extension = extension;
    picture.type = type;
    picture.width = width;
    picture.height = height;
    return static_cast<uint32_t>(all.size() - 1);
}

uint32_t PictureStore::AddPhoto(FittedPhoto&& photo, size_t size) {
    if (charged_ + size > kMaxAllImageBytes || !Room(1)) return kNoPicture;
    const size_t charged = charged_ + size;
    const uint32_t index = New(photo.bytes.size(), "jpg", "image/jpeg", photo.width, photo.height);
    charged_ = charged;
    all[index].data = std::move(photo.bytes);
    return index;
}

uint32_t PictureStore::AddBytes(std::string&& bytes, const std::string& key, const ImageSource* source) {
    FittedPhoto photo;
    const size_t size = bytes.size();
    // Not where the file itself has no room.
    if (!turnsFrames && charged_ + size <= kMaxAllImageBytes && Room(1) && photos.Turn(key, source, bytes, photo)) return AddPhoto(std::move(photo), size);
    const char* extension = "";
    bool stored = true;
    const char* type = ImageType(bytes, extension, stored);
    if (type == nullptr ? LooksLikeSvg(bytes) : std::strcmp(extension, "svg") == 0)
        return AddSvg(std::move(bytes), type != nullptr);
    uint32_t width = 0, height = 0;
    uint8_t orientation = 1;
    if (type == nullptr || std::strcmp(extension, "webp") == 0 || !ImagePixelSize(bytes, width, height, orientation) ||
        charged_ + bytes.size() > kMaxAllImageBytes || !Room(1)) {
        return kNoPicture;
    }
    if (!turnsFrames && orientation > 1) {   // a file that cannot be turned stands as it is
        photos.Leave(key, bytes);
        orientation = 1;
    }
    if (orientation >= 5) std::swap(width, height);
    const uint32_t index = New(bytes.size(), extension, type, width, height);
    all[index].orientation = orientation;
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
    if (charged_ + svg.size() + png->size() > kMaxAllImageBytes || !Room(2)) return kNoPicture;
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
        logo_ = AddBytes(std::move(bytes), "logo");
    }
    if (logo_ == kNoPicture) failures.Add();   // as the PDF counts a logo it cannot show
    return logo_;
}

// A diagram's SVG as the body draws it: Mermaid's, which is well-formed XML (the fuzz target `mermaid` holds it to
// that), in the Helvetica of its layout, grey for --black-text.
bool PictureStore::DiagramSvg(std::string_view source, const PdfTheme::Palette* colors, std::string& svg) {
    PdfTheme theme;
    if (colors != nullptr) {
        theme.accentColor = options_.theme.accentColor;
        theme.palette = *colors;
    }
    if (!Mermaid::ToSvg(source, Raster().Host(), Mermaid::PaletteFor(colors != nullptr ? theme : options_.theme, options_.blackText), svg) ||
        svg.compare(0, 4, "<svg") != 0) {
        return false;
    }
    svg.insert(4, " font-family=\"Helvetica, Arial, sans-serif\"");
    if (options_.blackText) svg = GreySvgColors(svg);
    return true;
}

namespace {

// What a diagram is known by: its source, after the colours of its own it is drawn in.
std::string DiagramKey(std::string_view source, const PdfTheme::Palette* colors) {
    std::string key;
    if (colors != nullptr) key.assign(reinterpret_cast<const char*>(colors), sizeof(*colors));
    key += source;
    return key;
}

} // namespace

uint32_t PictureStore::Diagram(std::string_view source, const PdfTheme::Palette* colors) {
    static_assert(std::has_unique_object_representations_v<PdfTheme::Palette>, "a key of its bytes");
    if (Cancelled()) return kNoPicture;
    std::string key = DiagramKey(source, colors);
    const auto found = diagrams_.find(key);
    if (found != diagrams_.end()) return found->second;
    uint32_t picture = kNoPicture;
    std::string svg;
    const auto ahead = aheadSvgs_.find(key);
    const bool made = ahead != aheadSvgs_.end();
    if (made) svg = std::move(ahead->second);
    if (diagramBytes_ < kMaxDiagramBytes && (made || DiagramSvg(source, colors, svg)) &&
        diagramBytes_ + svg.size() <= kMaxDiagramBytes) {
        diagramBytes_ += svg.size();
        picture = AddSvg(std::move(svg), true);
    }
    if (Cancelled()) return kNoPicture;   // a cancelled drawing is no failure to keep
    diagrams_.emplace(std::move(key), picture);
    return picture;
}

void PictureStore::DrawDiagramsAhead(const std::vector<Block>& blocks) {
    std::vector<std::pair<const Block*, const PdfTheme::Palette*>> diagrams;
    WalkBlocks(blocks, [&diagrams](const Block& block) {
        if (block.type == BlockType::Code && block.codeLanguage == kMermaidCode) diagrams.emplace_back(&block, nullptr);
    });
    DrawAhead(diagrams);
}

void PictureStore::DrawDiagramsAhead(const std::vector<std::pair<const Block*, PdfTheme::Palette>>& diagrams) {
    std::vector<std::pair<const Block*, const PdfTheme::Palette*>> views;
    for (const auto& [block, colors] : diagrams) views.emplace_back(block, &colors);
    DrawAhead(views);
}

void PictureStore::DrawAhead(const std::vector<std::pair<const Block*, const PdfTheme::Palette*>>& diagrams) {
    if (diagrams.empty() || !options_.diagrams || !FormRasterizer::CanDrawAhead()) return;
    std::vector<std::string_view> svgs;
    std::string scratch;
    size_t bytes = diagramBytes_;
    for (const auto& [block, colors] : diagrams) {
        if (bytes >= kMaxDiagramBytes) break;
        const std::string_view source = CodeText(*block, scratch);
        std::string key = DiagramKey(source, colors);
        if (diagrams_.count(key) != 0 || aheadSvgs_.count(key) != 0) continue;
        std::string svg;
        if (!DiagramSvg(source, colors, svg)) continue;
        bytes += svg.size();
        svgs.push_back(aheadSvgs_.emplace(std::move(key), std::move(svg)).first->second);
    }
    if (!svgs.empty() && !Cancelled()) Raster().DrawAhead(svgs, kPixelsPerPoint);
}

} // namespace TinyPdf::Internal
