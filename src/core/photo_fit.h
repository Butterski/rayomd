// SPDX-License-Identifier: Apache-2.0

#pragma once

// JPEG photos as a document takes them: reduced to the pixels their place on the page needs at
// PdfOptions::imageDpi (--image-dpi), and upright, as EXIF's orientation says, where an output cannot turn a
// picture itself (a DOCX, an ODT). The pixels are raster/jpeg.h's work. Contract: native_photos.md. Built at -Os.

#include "rayomd/tiny_pdf.h"
#include "image_source.h"
#include "markdown_parser.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace TinyPdf::Internal {

// ImageSource::heightHint of a slide's background, as no document gives one: it covers its part of the slide and is cut
// there, or has a size of its own, which may reach past the slide, and keeps its pixels.
constexpr float kCoversRoom = -1.0f;
constexpr float kKeepsPixels = -2.0f;

// The pixels of a JPEG that a byte of it stands for: cameras write 2 to 25. Decoding those costs what the bytes do, and is not
// charged to a build (PhotoFitter::Charge).
constexpr uint64_t kPhotoPixelsPerByte = 32;

// A photo's file as the document takes it.
struct FittedPhoto {
    std::string bytes;
    uint32_t width = 0;    // the picture's size before it was reduced, upright: what its place is measured by
    uint32_t height = 0;
};

// The photos of one build. What it makes of a file depends on the file, its place and the photos before it in the
// document, never on what a cache holds: every photo is charged before a cache is asked.
class PhotoFitter {
public:
    // A picture's file as the writer reads it and knows it.
    class File {
    public:
        // Its bytes; false where it cannot be read. Asked at most once a Reduce.
        virtual bool Read(std::string& bytes) = 0;
        // Where its first bytes can be had without the rest (KeepResolvedImage).
        virtual const ResolvedImage* Source() const { return nullptr; }
        // Whether the writer has the reduced photo `key` already, of this build or, with its size in `keptBytes`, in the
        // process's cache.
        virtual bool Has(const std::string& key, size_t& keptBytes) = 0;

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
    // would be no smaller, one of a kind raster/jpeg.h refuses, past the pixels a build may decode (Charge), once a file is
    // in the document whole, and once its reduced photos together take what it does; `bytes` then has the file if it was
    // read.
    Outcome Reduce(std::string& key, const ImageSource* source, File& file, std::string& bytes, FittedPhoto& photo);
    // The file `bytes` of `key`, which `source` shows (null: a logo), upright, once a document: without loss, or encoded again
    // with its own divisors. False where it is upright, is no photo or stays as it is.
    bool Turn(const std::string& key, const ImageSource* source, std::string_view bytes, FittedPhoto& photo);
    // How many photos stay as their files are, which a reader is told: on their side in an output that turns files, or whole
    // past the pixels a build may decode. Leave: that of the file `key`, whose `bytes` are, once.
    uint32_t asTheyAre = 0;
    void Leave(const std::string& key, std::string_view bytes);

    // Makes the local photos that `blocks` show ahead on the process's helper threads, in their order, for the Reduce and,
    // with `turn`, the Turn of each: from here on where photos are reduced, else from the first that is turned, so that
    // other documents do not look for any. `policy` resolves them as it does for the writer; it and `blocks` live as long as
    // this, or until the next call. `known(image, key)`, if any, asked on the helpers: whether the process has the reduced
    // photo already.
    using Known = bool (*)(const ResolvedImage& image, const std::string& key);
    void FitAhead(const std::vector<Block>& blocks, LocalImagePolicy& policy, bool turn, Known known = nullptr);

    // The pixels a build may decode past those its files' bytes stand for, for the tests to set: what it was.
    static uint64_t SetMaxPixels(uint64_t pixels);

private:
    struct Facts;   // of a file
    struct Ahead;   // FitAhead's job
    static Facts Look(std::string_view bytes);
    static bool LookAtHead(const ResolvedImage& image, const PdfOptions& options, Facts& facts);
    bool Target(const Facts& facts, const ImageSource* source, uint32_t& width, uint32_t& height) const;
    static uint64_t Cost(const Facts& facts, bool again);
    bool Charge(Facts& facts);
    void StartAhead();
    uint32_t Look(const std::string& key, std::string_view bytes);
    bool Make(std::string_view bytes, const Facts& facts, uint32_t width, uint32_t height, size_t coefficientBytes, std::string& out) const;
    double Share(const ImageSource* source, double width, double height) const;

    const PdfOptions& options_;
    double roomWidth_ = 0;
    double roomHeight_ = 0;
    uint64_t pixels_;   // left to decode
    std::vector<Facts> facts_;
    std::unordered_map<std::string, uint32_t> known_;   // where in facts_ a file's are, by its key
    std::unordered_set<std::string> charged_;           // the keys with a size of what was charged
    std::unique_ptr<Ahead> ahead_;
    const std::vector<Block>* blocks_ = nullptr;   // to make photos ahead of, until StartAhead
    LocalImagePolicy* policy_ = nullptr;
    Known has_ = nullptr;
    bool turns_ = false;
};

// The file of a picture that a document names.
class ResolvedPhotoFile : public PhotoFitter::File {
public:
    ResolvedPhotoFile(const PdfOptions& options, UrlFetchBudget& budget, ResolvedImage& image, const std::string& src)
        : options_(options), budget_(budget), image_(image), src_(src) {}
    bool Read(std::string& bytes) override { return ReadResolvedImage(image_, options_, budget_, src_, bytes); }
    const ResolvedImage* Source() const override { return &image_; }

protected:
    ~ResolvedPhotoFile() = default;

private:
    const PdfOptions& options_;
    UrlFetchBudget& budget_;
    ResolvedImage& image_;
    const std::string& src_;
};

struct PhotoFitter::Facts {
    uint32_t width = 0;        // upright
    uint32_t height = 0;
    uint64_t bytes = 0;        // of the file
    uint64_t taken = 0;        // by its reduced photos in the document
    uint8_t orientation = 0;   // 0: no photo
    bool whole = false;        // the document has the file as it is: it takes no second one
    bool decoded = false;      // once at least
    bool counted = false;      // in PhotoFitter::asTheyAre

    // Whether a file is still the one that was looked at.
    bool SameAs(const Facts& now) const {
        return now.width == width && now.height == height && now.orientation == orientation && now.bytes == bytes;
    }
};

} // namespace TinyPdf::Internal
