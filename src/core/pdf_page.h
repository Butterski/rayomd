// SPDX-License-Identifier: Apache-2.0

#pragma once

// A page of a PDF file as an image (docs/development/pdf_pages.md): copied into the PDF being written as a form
// XObject over the unit square, as an SVG's is (tiny_pdf.cpp's AddSvgForms), with the fonts, pictures and colours
// its content names. Its content is copied, not drawn, so its text stays text. What leads out of the page is not
// copied: actions, scripts, links, structure, metadata, attachments, data in other files. The files are read by
// pdf_read/. Built at -Os.

#include "svg.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace RayoPdf { struct Account; }

namespace TinyPdf::Internal {

struct Block;
struct ImageSource;

// The objects of the PDF being written.
class PdfObjectSink {
public:
    virtual ~PdfObjectSink() = default;
    // The number of a new object, which one of the others gives its content later.
    virtual int Reserve() = 0;
    virtual void Object(int id, std::string&& text) = 0;
    // A stream: `head`, its dictionary up to "stream\n", and its data, which stays valid as long as the source file does.
    virtual void Stream(int id, std::string&& head, std::string_view data) = 0;
};

// What the PDF being written promises (PdfOptions::pdfa, pdfua) and so asks of the pages it takes.
enum class PdfPageRule : uint8_t {
    Any,
    Archive,          // PDF/A
    ArchiveTagged,    // PDF/UA
};

// A source file, open. Used by one thread at a time.
class PdfFile {
public:
    // Null for bytes that are no PDF, damaged beyond repair or encrypted, for a file `rule` refuses whole, and for one that
    // takes more work or memory than its size can ask for, or than `account` has left, which the files of a build share.
    // `cancelled`, if any, is asked now and then whether to give up.
    static std::shared_ptr<PdfFile> Open(std::string&& bytes, PdfPageRule rule, std::shared_ptr<RayoPdf::Account> account,
        bool (*cancelled)() = nullptr);
    static std::shared_ptr<RayoPdf::Account> NewAccount();
    ~PdfFile();
    PdfFile(const PdfFile&) = delete;
    PdfFile& operator=(const PdfFile&) = delete;

    int PageCount() const;
    // Whether page `page` (from 0) can be copied, and its size in points: false for a page that is not there, has a
    // layer its author switched off (a copy would show it), is refused by the rule or goes past a limit.
    bool Look(int page, double& width, double& height);
    // Whether the budget is used up: no other page can be looked at.
    bool IsSpent() const;

private:
    friend class PdfPageCopier;
    friend class PdfPageCopies;
    struct Impl;
    explicit PdfFile(std::unique_ptr<Impl> state);
    std::unique_ptr<Impl> impl;
};

// A page as the form of an image, in place of an SVG's: `pdfPage` is set, and the size.
struct PdfPageForm : SvgForm {
    std::shared_ptr<PdfFile> file;
    int page = 0;
};

// Copies pages into one PDF; pages of one file share what they have in common. `compress`: streams a file has as plain
// text are compressed (PdfOptions::compress).
class PdfPageCopies {
public:
    PdfPageCopies(PdfObjectSink& target, bool compress);
    ~PdfPageCopies();
    // The number of the page's form XObject.
    int Add(const PdfPageForm& form);

private:
    friend class PdfPageCopier;
    class Impl;
    std::unique_ptr<Impl> impl;
};

// The PDF files whose pages a document shows, by a name the caller chooses: each read and opened once, all on one account.
class PdfFiles {
public:
    PdfFiles(PdfPageRule asked, bool (*asks)());
    ~PdfFiles();
    bool HasAny() const { return !files.empty(); }
    bool Has(const std::string& name) const;
    // Opens `bytes` under `name`. One that cannot be used is remembered too.
    void Open(const std::string& name, std::string_view bytes);
    // Page `page`, from 0, of the file; null when it cannot be shown.
    std::shared_ptr<const PdfPageForm> Show(const std::string& name, int page);

private:
    const PdfPageRule rule;
    bool (*const cancelled)();
    std::shared_ptr<RayoPdf::Account> account;    // from the first file on
    std::vector<std::pair<std::string, std::shared_ptr<PdfFile>>> files;
};

// Whether a PDF's header is in the first 1,024 bytes, as readers take it: servers and mailers write lines before it.
bool LooksLikePdf(std::string_view bytes);

// The page or pages an image's source names after the file: "annex.pdf#page=3", "annex.pdf#pages=2-9" and
// "annex.pdf#pages=2-", to the last one. From 1.
struct PdfPageRange {
    size_t pathLength = 0;    // of the source, before the '#'
    uint32_t first = 0;
    uint32_t last = 0;        // kToTheEnd without an end
    bool several = false;     // "#pages="

    static constexpr uint32_t kToTheEnd = UINT32_MAX;
};
// False for a source that names no page, or none that could be: page 0, an end before the start.
bool ReadPdfPageRange(std::string_view source, PdfPageRange& range);

// The most pages one image shows, and all those of a document that name several: a line of Markdown is a thousand pages.
constexpr uint32_t kMaxPdfPagesOfAnImage = 1000;
constexpr uint32_t kMaxPdfPagesInRows = 20000;

// For an image that names several pages, `first`: the same of the first one, to measure. Until ForgetImageBase(first) it is
// found where `source` is.
bool FirstOfPages(const ImageSource& source, ImageSource& first);

// What ShowPagesAsRow asks of a renderer, by functions as it has two.
struct PageRowHost {
    void* renderer;
    bool winAnsi;    // its blocks' text is, not UTF-8
    // Whether it can show `image`, whose source is `utf8` in UTF-8. `pages` gets the page count of the file when the image
    // is a page of a PDF.
    bool (*canShow)(void* renderer, const std::string& utf8, const ImageSource& image, uint32_t& pages);
    void (*showRow)(void* renderer, const Block& row);
};

// Shows `block`, an image or a row of images of which one or more name several pages, with an image for each page: a row,
// as the images of one paragraph are, so that as many stand side by side as their width allows, and pages as wide as the
// text one below the other. False, with nothing shown, when none names several pages or an image cannot be shown.
bool ShowPagesAsRow(const Block& block, const PageRowHost& host);

} // namespace TinyPdf::Internal
