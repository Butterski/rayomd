// SPDX-License-Identifier: Apache-2.0

#pragma once

// JPEG photos as a document takes them: reduced to the pixels their place on the page needs at
// PdfOptions::imageDpi (--image-dpi), and upright, as EXIF's orientation says, where an output cannot turn a
// picture itself (a DOCX, an ODT). The pixels are raster/jpeg.h's work. Contract: native_photos.md. Built at -Os.

#include "rayomd/tiny_pdf.h"
#include "markdown_parser.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal {

// ImageSource::heightHint of a slide's background, as no document gives one: it covers its part of the slide and is cut
// there, or has a size of its own, which may reach past the slide, and keeps its pixels.
constexpr float kCoversRoom = -1.0f;
constexpr float kKeepsPixels = -2.0f;

// A photo's file as the document takes it.
struct FittedPhoto {
    std::string bytes;
    uint32_t width = 0;    // the picture's size before it was reduced, upright: what its place is measured by
    uint32_t height = 0;
};

class LocalImagePolicy;

// The photos of one build.
class PhotoFitter {
public:
    // The room pictures are fitted to is a page's text, for slides (SlideSyntax::On) the whole page.
    explicit PhotoFitter(const PdfOptions& options);
    ~PhotoFitter();
    PhotoFitter(const PhotoFitter&) = delete;
    PhotoFitter& operator=(const PhotoFitter&) = delete;
    // Another room, in points.
    void SetRoom(double width, double height) {
        roomWidth_ = width;
        roomHeight_ = height;
    }
    double RoomWidth() const { return roomWidth_; }
    double RoomHeight() const { return roomHeight_; }

    // Whether photos are reduced.
    bool Reduces() const { return options_.imageDpi > 0; }
    // What tells a picture at the size `source` shows it from the same file's at another.
    std::string SizeKey(const ImageSource& source) const;
    // Of the file or URL `key` whose picture `source` shows: adds the size to the key, and gives `source`, or null
    // where the file came in many sizes already (kMaxPhotoSizes), and this one takes the room's.
    const ImageSource* TakeSize(std::string& key, const ImageSource& source);

    // Reduces the local photos that `blocks` show on the process's helper threads, in their order, for the Fit of each with
    // the same `turn`: where photos are reduced, a CPU is to spare, and there are two or more. `policy` resolves them as
    // it does for the writer; `blocks` live as long as this, or until the next call. `known(context, key, path)`, if any:
    // whether the writer has the picture already.
    using Known = bool (*)(const void* context, const std::string& key, const std::string& path);
    void FitAhead(const std::vector<Block>& blocks, LocalImagePolicy& policy, bool turn, Known known = nullptr,
        const void* context = nullptr);

    // The file `bytes`, read as `key` (TakeSize), reduced for `source` (null: for the room), or, with `turn`, upright; a
    // reduced one is upright always. False where it stays as it is: no JPEG, small enough, of a kind raster/jpeg.h refuses, or past what
    // a build may spend on files that claim more pixels than their bytes hold (Admit).
    bool Fit(std::string_view key, std::string_view bytes, const ImageSource* source, bool turn, FittedPhoto& photo);
    // Whether the last Fit stopped at that: another build may take the file.
    bool Refused() const { return refused_; }

private:
    struct Plan;    // what is to be made of a file
    struct Ahead;   // FitAhead's job
    bool MakePlan(std::string_view bytes, const ImageSource* source, bool turn, Plan& plan) const;
    bool Make(std::string_view bytes, const Plan& plan, std::string& out) const;
    double Share(const ImageSource* source, double width, double height) const;
    bool Admit(uint64_t pixels, uint64_t bytes);

    const PdfOptions& options_;
    double roomWidth_ = 0;
    double roomHeight_ = 0;
    uint64_t emptyPixels_ = 0;
    bool refused_ = false;
    std::unordered_map<std::string, uint32_t> sizes_;   // how many of each file, and with its size each of them
    std::unique_ptr<Ahead> ahead_;
};

} // namespace TinyPdf::Internal
