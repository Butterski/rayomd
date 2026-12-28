// SPDX-License-Identifier: Apache-2.0

#pragma once

// Where a document's images may come from and their bytes: the policy for local files (relative
// to the document, inside its folder or vault, through no link out of it on Windows), the reads,
// and URL images (public addresses only, checked again on the address connected to, within a
// build's deadlines). Every output format reads images through it, so they all reach the same
// files; the PDF engine then decodes them, an EPUB stores them as they are.

#include "rayomd/tiny_pdf.h"
#include "../common/file_io.h"
#include "../common/file_pieces.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// The largest image file or download read.
constexpr size_t kMaxImageBytes = 32u * 1024u * 1024u;

// The images a build could not show: how many, and in PdfOptions::failedImage, if it is asked for, the source of the first
// that the document names.
class ImageFailures {
public:
    explicit ImageFailures(const PdfOptions& options) : first_(options.failedImage) {
        if (first_ != nullptr) first_->clear();
    }
    // `source`: none for an image the document does not name, as a theme's logo.
    void Add(std::string_view source = {}) {
        constexpr size_t kMaxSource = 4096;   // a path; a data: URI may have 32 MiB
        if (first_ != nullptr && first_->empty() && !source.empty()) {
            *first_ = source.substr(0, kMaxSource);
            firstAt_ = count_;
        }
        count_++;
    }
    uint32_t Count() const { return count_; }
    // Back to the first `count` of them.
    void Forget(uint32_t count) {
        if (first_ != nullptr && firstAt_ >= count) first_->clear();
        count_ = count;
    }

private:
    std::string* first_;
    uint32_t count_ = 0;
    uint32_t firstAt_ = 0;   // how many there were before the first
};

inline bool IsHttpUrl(std::string_view src) {
    return src.compare(0, 7, "http://") == 0 || src.compare(0, 8, "https://") == 0;
}

// the standard library's filesystem::canonical as libstdc++ makes it: on POSIX realpath(3) of the absolute path; on
// Windows, where it resolves no link, the path made normal and absolute (GetFullPathNameW), which
// must be there, then its root and each of its names joined again by '\', each found there
// (_wstat64, as libstdc++'s status and symlink_status call it). False when it names nothing.
bool TryCanonicalForPolicy(const RayoMd::File::Path& path, RayoMd::File::Path& normalized);

#ifdef _WIN32
// A local image opened by LocalImagePolicy::TryOpenDirect: its handle (a HANDLE), size and stamp.
struct WinLocalImageFile {
    void* handle;
    size_t size = 0;
    RayoMd::File::Stamp stamp;   // as RayoMd::File::StampOf gives it for a path

    WinLocalImageFile();
    ~WinLocalImageFile();
    WinLocalImageFile(const WinLocalImageFile&) = delete;
    WinLocalImageFile& operator=(const WinLocalImageFile&) = delete;
    void Reset();
};

enum class DirectLocalImageResult {
    NotApplicable,
    Rejected,
    Opened,
};

bool ReadLocalImageHandle(WinLocalImageFile& file, std::vector<uint8_t>& bytes);
#endif

class LocalImagePolicy {
public:
    // The source's directory is worked out on the first image only: most documents have none, and
    // parsing the path cost every export a few allocations.
    explicit LocalImagePolicy(const PdfOptions& options)
        : allowUnsafe(options.allowUnsafeLocalImages),
          hasSourcePath(!options.sourcePath.empty()),
          sourcePath(options.sourcePath),
          vaultRoot(options.dialect == MarkdownDialect::Obsidian ? &options.vaultRoot : nullptr) {}

    // A book's file (BuildBookPdf): its relative images resolve from its own directory, and must
    // still lie in the book's.
    void SetChapter(const std::string& pathUtf8);

#ifdef _WIN32
    DirectLocalImageResult TryOpenDirect(
        const std::string& src, std::string& key, WinLocalImageFile& file, uint32_t base);
#endif

    // `embedBase`: ImageSource::base, the folder of a note the document embeds that the image is of.
    // `stamp`: the file's (RayoMd::File::StampOf) as it is found, before anything reads it.
    bool Resolve(const std::string& src, std::string& key, std::string& pathUtf8, uint32_t embedBase,
        RayoMd::File::Stamp& stamp);

private:
    void PrepareBases();
    bool ResolveEmbedded(const std::string& src, std::string& key, std::string& pathUtf8, uint32_t base,
        RayoMd::File::Stamp& stamp);
    const RayoMd::File::Path& SafeRoot();
    bool ResolveUnsafe(const std::string& src, std::string& key, std::string& pathUtf8, RayoMd::File::Stamp& stamp);

    bool allowUnsafe = false;
    bool hasSourcePath = false;
    bool basesReady = false;
    bool safeRootReady = false;
    bool safeRootValid = false;
    bool safeRootDirect = false;
    bool chapterRootReady = false;
    bool chapterRootValid = false;
    const std::string& sourcePath;       // PdfOptions::sourcePath, which outlives the export
    const std::string* vaultRoot;        // PdfOptions::vaultRoot under Obsidian's dialect, else null
    RayoMd::File::Path sourceBase;
    RayoMd::File::Path safeBase;
    RayoMd::File::Path safeRoot;
    RayoMd::File::Path chapterBase;   // a book's file's directory, or empty
    RayoMd::File::Path chapterRoot;   // and canonical
    std::wstring safeRootNt;
};

// The image file at `pathUtf8`, a canonical path. `contained`: the policy found it inside its root
// (LocalImagePolicy::Resolve), which holds only while no directory on the way has been swapped for
// a link since; RayoMd::File::ReadCanonical refuses a file the opened descriptor finds elsewhere
// (on Windows TryOpenDirect checks the handle's final path).
bool ReadLocalImageFile(const std::string& pathUtf8, std::vector<uint8_t>& bytes, bool contained = false);

// The time a build's URL images have left (FetchUrlBytes).
struct UrlFetchBudget {
    std::chrono::steady_clock::time_point end{};
    bool started = false;
};

// The bytes at an http(s) URL `src` when `options` allow URL images: each at most 20 s, redirects
// included, and all of a build's together 60 s from the first (`budget`); after that, later URL
// images of the build show their alt text without a request. Ends early when options.cancel is
// set. False on Linux builds without curl.
bool FetchUrlBytes(const std::string& src, const PdfOptions& options, UrlFetchBudget& budget,
    std::vector<uint8_t>& bytes);

// A document image's source once the policy took it (ResolveImageSource): what tells the file or
// URL apart (`key`: the resolved path or the URL) and how to read it (ReadResolvedImage).
struct ResolvedImage {
    std::string key;
    std::string pathUtf8;   // a local file the policy resolved
    bool url = false;
#ifdef _WIN32
    WinLocalImageFile direct;   // the policy's direct open, when `opened`
    bool opened = false;
#endif
};

// The source of a document image as the PDF's ImageRegistry resolves it: an http(s) URL when
// options allow URL images, else a local file through `policy` (on Windows its direct open
// first). False when it is refused. Nothing is read: a caller that has the key's bytes already
// takes them instead (each spelling of a path, "a.png", "./a.png", resolves to one key).
bool ResolveImageSource(LocalImagePolicy& policy, const PdfOptions& options, const std::string& src, uint32_t embedBase,
    ResolvedImage& image);
// The bytes of `image` from `src`, at most kMaxImageBytes: a URL through FetchUrlBytes, a file
// as the policy allows, read into the string a package entry keeps (no copy, no zero fill). False
// when it cannot be read.
bool ReadResolvedImage(ResolvedImage& image, const PdfOptions& options, UrlFetchBudget& budget, const std::string& src,
    std::string& bytes);

// The first `most` bytes of a local image file of kKeptImageBytes to kMaxImageBytes in `head`, and which it is.
// False for a smaller one, which is read whole as fast, for a URL, and on Windows.
constexpr size_t kKeptImageBytes = size_t(32) << 10;
bool ReadImageHead(const ResolvedImage& image, const PdfOptions& options, size_t most, std::string& head, RayoMd::File::KeptFile& file);
// What the first bytes of an image file tell of it: all the caller needs, that perhaps with more of them, or nothing it asks.
enum class HeadTells : uint8_t { All, More, Nothing };
// A local image file whose bytes an output takes when it is written (RayoMd::File::Pieces). tells(head) is asked
// with its first bytes, then perhaps with more, what they tell. Null when they do not tell all,
// or as ReadImageHead: ReadResolvedImage then reads it all.
template <typename Fn>
std::shared_ptr<const RayoMd::File::KeptFile> KeepResolvedImage(const ResolvedImage& image, const PdfOptions& options, const Fn& tells) {
    std::string head;
    // A photo's thumbnail and profile stand before its size.
    for (const size_t most : { size_t(4) << 10, size_t(64) << 10 }) {
        auto file = std::make_shared<RayoMd::File::KeptFile>();
        if (!ReadImageHead(image, options, most, head, *file)) return nullptr;
        const HeadTells told = tells(std::string_view(head));
        if (told != HeadTells::More) return told == HeadTells::All ? file : nullptr;
    }
    return nullptr;
}

struct ImageSource;
// The size in points at which `source` shows a picture of `w` x `h`: an <img>'s width and height, of which one alone keeps the
// shape and a share is one of `roomW`; then no larger than the room, or with `covers` no larger than covers it.
void PlacePicture(const ImageSource& source, double roomW, double roomH, bool covers, double& w, double& h);

} // namespace TinyPdf::Internal
