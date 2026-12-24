// SPDX-License-Identifier: Apache-2.0

#pragma once

// The pictures of a package that keeps them as files (DOCX, PPTX, ODT): a document's images, read
// once each however their paths are spelled, its diagrams, an SVG with the PNG of it beside
// (form_raster.h), a theme's logo; what the files are called and where they stand is each
// writer's. Built at -Os.

#include "rayomd/tiny_pdf.h"
#include "export_shared.h"
#include "form_raster.h"
#include "image_source.h"
#include "markdown_parser.h"
#include "photo_fit.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal {

constexpr uint32_t kNoPicture = 0xFFFFFFFFu;

// A picture file: its bytes in `data`, or in `held` where the process keeps them too (a PNG of an
// SVG, FormRasterizer::DrawSvg).
struct Picture {
    std::string data;
    std::shared_ptr<const std::string> held;
    std::shared_ptr<const RayoMd::File::KeptFile> file;   // read when the package is written (PictureStore::keepFiles)
    const char* extension = "";    // "png", "jpg", "gif", "svg"
    const char* type = "";         // its media type
    uint32_t width = 0;            // pixels; 0 for an SVG
    uint32_t height = 0;
    // How a writer that turns frames (PictureStore::turnsFrames) turns this one: a JPEG's EXIF orientation. Width and
    // height are the upright picture's.
    uint8_t orientation = 1;
    uint32_t svg = kNoPicture;     // a PNG of an SVG: the SVG's index, if it is stored
    double pointWidth = 0;         // a PNG of an SVG: the SVG's size in points, which sizes the picture
    double pointHeight = 0;
};

// The attributes of an <a:xfrm> that turn a frame as an orientation says: DrawingML mirrors it, then turns it
// clockwise about its centre. Its sides are the file's, so from 5 on its width is the upright picture's height.
void AppendTurn(std::string& out, uint8_t orientation);

// The size in points of `picture` as `source` shows it, the PDF's: 96 pixels to the inch (an SVG's
// own size), placed as every picture (PlacePicture).
void FitPicture(const Picture& picture, const ImageSource& source, double maxWidth, double maxHeight, double& width,
    double& height);

// A build's pictures, within 256 MiB in all, 64 MiB of them diagrams, and the package's media files
// (kMaxMediaFiles). What cannot be shown is kNoPicture: its alt text, a diagram's code.
class PictureStore {
public:
    // Reads what `options` admit, which outlive the store; diagrams take their theme's palette.
    explicit PictureStore(const PdfOptions& options);
    PictureStore(const PictureStore&) = delete;
    PictureStore& operator=(const PictureStore&) = delete;

    // The book's file whose images follow: they resolve from its folder.
    void SetChapter(const std::string& path);
    // The picture of an image the document shows (`folder` its file's, in a book), read the first
    // time; each time it cannot be shown counts in `failed`.
    uint32_t Show(const ImageSource& source, std::string_view folder);
    // A ```mermaid block's diagram, drawn once a source, as an SVG with its PNG; with `colors`, a slide's,
    // in those instead of the theme's, once each.
    uint32_t Diagram(std::string_view source, const PdfTheme::Palette* colors = nullptr);
    // A PNG, JPEG or GIF of a size its header tells, or an SVG (AddSvg). A photo is turned upright where the writer
    // does not turn frames (PhotoFitter::Turn).
    // `key` and `source`: what the file was read as and shown by, for a photo that was turned ahead.
    uint32_t AddBytes(std::string&& bytes, const std::string& key = {}, const ImageSource* source = nullptr);
    // An SVG as the PNG of the form ConvertSvg makes of it, two pixels a point, naming the SVG, which
    // is stored beside it where it is `wellFormed` XML (XmlWellFormed).
    uint32_t AddSvg(std::string&& svg, bool wellFormed);
    // The theme's logo (PdfTheme::logoPath), read once; none without one. One that cannot be shown
    // counts in `failed`.
    uint32_t Logo();
    // Turns and reduces the photos of `blocks` ahead (PhotoFitter::FitAhead).
    void FitPhotosAhead(const std::vector<Block>& blocks) {
        photos.FitAhead(blocks, policy_, !turnsFrames);
    }
    // Draws the diagrams of `blocks` ahead on the helper threads (FormRasterizer::DrawAhead) while
    // the body is written, their SVGs made here once, which Diagram then takes. Only where the
    // process has a CPU to spare: else each is drawn in its turn.
    void DrawDiagramsAhead(const std::vector<Block>& blocks);
    // The same of blocks each in its slide's colours.
    void DrawDiagramsAhead(const std::vector<std::pair<const Block*, PdfTheme::Palette>>& diagrams);

    // The bytes of all pictures.
    size_t Bytes() const { return bytes_; }
    // Whether the package may have `files` media files more.
    bool Room(size_t files) const { return all.size() + otherFiles + files <= kMaxMediaFiles; }

    bool keepFiles = false;   // image files may stay unread until the package is written (EntriesFor::Filing)
    bool turnsFrames = false;   // the writer turns a picture's frame by its orientation
    PhotoFitter photos;
    std::vector<Picture> all;
    size_t otherFiles = 0;   // the package's media files that are no pictures (an ODT's formulas)
    ImageFailures failures;

private:
    bool Cancelled() const;
    FormRasterizer& Raster();
    bool DiagramSvg(std::string_view source, const PdfTheme::Palette* colors, std::string& svg);
    void DrawAhead(const std::vector<std::pair<const Block*, const PdfTheme::Palette*>>& diagrams);
    // Of `size` bytes, of which `charge` count for kMaxAllImageBytes.
    uint32_t New(size_t size, size_t charge, const char* extension, const char* type, uint32_t width, uint32_t height);
    uint32_t Resolve(const ImageSource& source, std::string_view folder);
    // Of the source `src`, `bytes` its file where that was read already.
    uint32_t Read(ResolvedImage& image, const std::string& src, std::string&& bytes, const ImageSource* source);
    // A photo upright, for which the package has room: `size` bytes are charged.
    uint32_t AddPhoto(FittedPhoto&& photo, size_t size);
    class PhotoFile;

    const PdfOptions& options_;
    LocalImagePolicy policy_;
    UrlFetchBudget urlBudget_;
    // By what the pictures were read as (the resolved path or URL; kNoPicture those that cannot be
    // shown), and by source as a document names them.
    std::unordered_map<std::string, uint32_t> byKey_;
    std::unordered_map<std::string, uint32_t> bySource_;
    std::unordered_map<std::string, uint32_t> diagrams_;       // by source; kNoPicture: code
    std::unordered_map<std::string, std::string> aheadSvgs_;   // SVGs drawn ahead, by source
    std::unique_ptr<FormRasterizer> raster_;                   // made on first use
    size_t bytes_ = 0;
    // What counts for kMaxAllImageBytes: of a photo that was turned its file's size, so that the package has room for the
    // pictures it has without turning.
    size_t charged_ = 0;
    size_t diagramBytes_ = 0;
    uint32_t logo_ = kNoPicture;
    bool logoRead_ = false;
};

} // namespace TinyPdf::Internal
