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
struct ResolvedImage;

// The photos of one build. What it makes of a file depends on the file, its place and the photos before it in the
// document, never on what a cache holds: every photo is charged before a cache is asked.
class PhotoFitter {
public:
    // A picture's file as the writer reads it and knows it.
    class File {
    public:
        // Its bytes; false where it cannot be read. Asked at most once a Reduce.
        virtual bool Read(std::string& bytes) = 0;
        // Whether the writer has the reduced photo `key` already, of this build or in the process's cache.
        virtual bool Has(const std::string& key) = 0;

    protected:
        ~File() = default;
    };
    enum class Outcome : uint8_t {
        Whole,     // the file stands as it is, by its own key
        Known,     // reduced, and the writer has it
        Reduced,   // reduced now
        Unread,    // the file cannot be read
    };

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
    // What tells a source at the size it is shown from the same one at another.
    std::string SizeKey(const ImageSource& source) const;

    // Where photos are reduced: the picture `source` shows (null: at the room's size) of the file or URL `key`. A reduced
    // photo gets its size added to the key, `photo` is what was made. Whole for any other file, a photo small enough or that
    // would be no smaller, one of a kind raster/jpeg.h refuses, past the pixels a build may decode (Charge), and once
    // a file is in the document whole; `bytes` then has the file if it was read.
    Outcome Reduce(std::string& key, const ImageSource* source, File& file, std::string& bytes, FittedPhoto& photo);
    // The file `bytes` upright, once for each picture of the document: without loss, or encoded again. False where it is
    // upright, is no photo or stays as it is.
    bool Turn(std::string_view bytes, FittedPhoto& photo);

    // Reduces the local photos that `blocks` show on the process's helper threads, in their order, for the Reduce of each:
    // where photos are reduced, a CPU is to spare, and there are two or more. `policy` resolves them as it does for the
    // writer; `blocks` live as long as this, or until the next call. `known(image, key)`, if any, asked on the helpers:
    // whether the process has the reduced photo already.
    using Known = bool (*)(const ResolvedImage& image, const std::string& key);
    void FitAhead(const std::vector<Block>& blocks, LocalImagePolicy& policy, Known known = nullptr);

    // The pixels of the photos a build may decode, for the tests to set: what it was.
    static uint64_t SetMaxPixels(uint64_t pixels);

private:
    struct Facts;   // of a file
    struct Ahead;   // FitAhead's job
    Facts Look(std::string_view bytes) const;
    bool Target(const Facts& facts, const ImageSource* source, uint32_t& width, uint32_t& height) const;
    bool Charge(const Facts& facts);
    bool Make(std::string_view bytes, const Facts& facts, uint32_t width, uint32_t height, size_t coefficientBytes, std::string& out) const;
    double Share(const ImageSource* source, double width, double height) const;

    const PdfOptions& options_;
    double roomWidth_ = 0;
    double roomHeight_ = 0;
    uint64_t pixels_;   // left to decode
    std::vector<Facts> facts_;
    // The facts of each file, by its key; and by its key with a size, what was charged.
    std::unordered_map<std::string, uint32_t> known_;
    std::unique_ptr<Ahead> ahead_;
};

struct PhotoFitter::Facts {
    uint32_t width = 0;        // upright
    uint32_t height = 0;
    uint8_t orientation = 0;   // 0: no photo
    bool whole = false;        // the document has the file as it is: it takes no second one
};

} // namespace TinyPdf::Internal
