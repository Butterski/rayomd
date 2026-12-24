// SPDX-License-Identifier: Apache-2.0

// The targets on the engine's own interfaces: BuildPdf, PdfSource::Inspect, ParseTheme, the
// CFF reader and Mermaid diagrams. Each aborts when an invariant the engine promises does not
// hold, so the fuzzer reports it as it reports a sanitizer's finding.

#include "fuzz_targets.h"
#include "../docx_checks.h"
#include "../pptx_checks.h"
#include "../html_checks.h"
#include "../odt_checks.h"
#include "../tagged_checks.h"

#include "rayomd/tiny_pdf.h"
#include "core/cff.h"
#include "core/docx.h"
#include "core/epub.h"
#include "core/xml_check.h"
#include "core/export_options.h"
#include "core/image_info.h"
#include "core/math_parser.h"
#include "core/mathml.h"
#include "core/mermaid.h"
#include "core/png_codec.h"
#include "core/pptx.h"
#include "core/odt.h"
#include "core/photo_fit.h"
#include "core/rayomd_pdf_source.h"
#include "core/shaping.h"
#include "core/spoken_math.h"
#include "core/svg.h"
#include "raster/jpeg.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace RayoMdFuzz {
namespace {

[[noreturn]] void Fail(const char* what) {
    std::fprintf(stderr, "rayomd-fuzz: %s\n", what);
    std::abort();
}

std::string ScratchFile(const char* name) {
    return ScratchDir() + "/" + name;
}

// Byte 0: bits 0-1 the style (mod 3), 2-3 the margin (compact, normal, wide, custom 18 pt), 4-6
// the page size (A4, A3, A5, Letter, Legal, 200 x 14400 pt, 14400 x 144 pt, A4 landscape),
// 7 a table of contents. Byte 1: bit 0 page numbers, 1 no highlighting, 2 PDF/A, 3 PDF/UA,
// 4 compress, 5 embed the source, 6 fast images, 7 a table of contents six levels deep and with bit 3 PDF/UA-2.
TinyPdf::PdfOptions OptionsFrom(uint8_t first, uint8_t second) {
    TinyPdf::PdfOptions options;
    options.style = static_cast<TinyPdf::PdfStyle>((first & 3) % 3);
    switch ((first >> 2) & 3) {
    case 0: options.margin = TinyPdf::PdfMargin::Compact(); break;
    case 1: options.margin = TinyPdf::PdfMargin::Normal(); break;
    case 2: options.margin = TinyPdf::PdfMargin::Wide(); break;
    default: options.margin = TinyPdf::PdfMargin::CustomPoints(18.0); break;
    }
    switch ((first >> 4) & 7) {
    case 0: options.pageSize = TinyPdf::PdfPageSize::A4(); break;
    case 1: options.pageSize = TinyPdf::PdfPageSize::A3(); break;
    case 2: options.pageSize = TinyPdf::PdfPageSize::A5(); break;
    case 3: options.pageSize = TinyPdf::PdfPageSize::Letter(); break;
    case 4: options.pageSize = TinyPdf::PdfPageSize::Legal(); break;
    case 5: options.pageSize = { 200.0, 14400.0 }; break;
    case 6: options.pageSize = { 14400.0, 144.0 }; break;
    default: options.pageSize = { 842.0, 595.0 }; break;
    }
    options.toc = (first & 0x80) != 0;
    options.pageNumbers = (second & 1) != 0;
    options.highlightCode = (second & 2) == 0;
    options.pdfa = (second & 4) != 0;
    options.pdfua = (second & 8) != 0;
    options.pdfua2 = options.pdfua && (second & 128) != 0;
    options.compress = (second & 16) != 0;
    options.embedSource = (second & 32) != 0;
    options.fastImages = (second & 64) != 0;
    options.tocDepth = (second & 128) ? 6 : 3;
    options.sourcePath = ScratchFile("doc.md");
    return options;
}

void CheckPdf(const std::string& pdf, const TinyPdf::PdfOptions& options) {
    if (pdf.compare(0, 5, "%PDF-") != 0) Fail("BuildPdf succeeded without a PDF header");
    if (pdf.size() < 7 || pdf.compare(pdf.size() - 7, 7, "\n%%EOF\n") != 0) Fail("BuildPdf succeeded without %%EOF");
    if (!options.pdfua) return;
    const std::string problem = TaggedChecks::Problems(pdf);
    if (!problem.empty()) {
        std::fprintf(stderr, "rayomd-fuzz: tagged PDF: %s\n", problem.c_str());
        std::abort();
    }
}

// An error a build may give for its options alone: an embedded source that is no UTF-8, a theme
// font that does not load, and PDF/A or PDF/UA on a system without a TrueType or OpenType font.
bool AllowedError(const TinyPdf::PdfOptions& options, TinyPdf::BuildError error) {
    if (options.embedSource && error == TinyPdf::BuildError::InvalidSourceUtf8) return true;
    if (!options.theme.fontPath.empty() && error == TinyPdf::BuildError::ThemeFontUnavailable) return true;
    return (options.pdfa || options.pdfua) && error == TinyPdf::BuildError::PdfaFontUnavailable;
}

// A build with `options` that must give a PDF unless the source is invalid for it.
void Build(const std::string& markdown, const TinyPdf::PdfOptions& options) {
    std::string pdf;
    const TinyPdf::BuildResult result = TinyPdf::BuildPdf(markdown, options, pdf);
    if (!result.Ok()) {
        if (AllowedError(options, result.error)) return;
        std::fprintf(stderr, "rayomd-fuzz: BuildPdf error %d\n", static_cast<int>(result.error));
        std::abort();
    }
    CheckPdf(pdf, options);
    if (result.pages == 0) Fail("BuildPdf made a PDF of no pages");
    // The reversible profile: the source comes back byte for byte.
    if (options.embedSource) {
        const RayoMd::PdfSource::Result recovered = RayoMd::PdfSource::Inspect(pdf, true);
        if (!recovered.Ok()) {
            std::fprintf(stderr, "rayomd-fuzz: Inspect of an embedded source: %s\n",
                RayoMd::PdfSource::StatusMessage(recovered.status));
            std::abort();
        }
        if (recovered.source != markdown) Fail("the recovered source differs from the document");
    }
}

// What every EPUB is: mimetype first and stored, every XML entry well formed.
void CheckEpubEntries(const std::vector<TinyPdf::Internal::PackageEntry>& entries) {
    if (entries.empty() || entries[0].name != "mimetype" || entries[0].deflate) Fail("the EPUB does not begin with mimetype");
    for (const TinyPdf::Internal::PackageEntry& entry : entries) {
        const std::string& name = entry.name;
        const auto ends = [&name](const char* end) {
            const std::string tail(end);
            return name.size() >= tail.size() && name.compare(name.size() - tail.size(), tail.size(), tail) == 0;
        };
        if ((ends(".xhtml") || ends(".opf") || ends(".ncx") || ends(".xml") || ends(".svg")) &&
            !TinyPdf::Internal::XmlWellFormed(entry.Bytes())) {
            std::fprintf(stderr, "rayomd-fuzz: %s is not well-formed XML\n", name.c_str());
            std::abort();
        }
    }
}

// What every DOCX is (docx_checks.h): the package complete, every part well formed, bookmarks,
// links, lists, notes, pictures and Office Math as Word takes them.
void CheckDocxEntries(const std::vector<TinyPdf::Internal::PackageEntry>& entries) {
    const std::string problems = DocxChecks::Problems(entries);
    if (!problems.empty()) {
        std::fprintf(stderr, "rayomd-fuzz: DOCX: %s\n", problems.c_str());
        std::abort();
    }
}

// A build's PNG pages: each given once and a picture.
class CheckedPages final : public TinyPdf::PngPages {
public:
    bool Page(size_t index, size_t pages, const std::string& png) override {
        RayoMd::Raster::Image image;
        uint64_t budget = uint64_t(1) << 27;
        if (!TinyPdf::Internal::DecodePng(png, image, budget)) Fail("a page's PNG does not decode");
        std::lock_guard<std::mutex> lock(mutex);
        if (given.empty()) given.resize(pages);
        if (index >= given.size() || given.size() != pages || given[index]) Fail("a page given twice, or past the last");
        given[index] = true;
        count++;
        return true;
    }

    std::mutex mutex;
    std::vector<bool> given;
    size_t count = 0;
};

// What every HTML page is (html_checks.h): each element closed, each id once, each "#..." link at one.
void CheckHtml(const std::string& problem) {
    if (!problem.empty()) {
        std::fprintf(stderr, "rayomd-fuzz: HTML: %s\n", problem.c_str());
        std::abort();
    }
}

// What every ODT is (odt_checks.h): the package and its manifest, every part well formed, styles,
// links, lists and formulas as ODF has them.
void CheckOdtEntries(const std::vector<TinyPdf::Internal::PackageEntry>& entries) {
    const std::string problems = OdtChecks::Problems(entries);
    if (!problems.empty()) {
        std::fprintf(stderr, "rayomd-fuzz: ODT: %s\n", problems.c_str());
        std::abort();
    }
}

} // namespace

// Byte 0 and 1 choose the options of OptionsFrom; the options added since are chosen by the
// document's last byte, which stays in the document, so earlier seeds keep their text. Its bits
// 0-2: the page-break level (mod 7); bits 3-5: the heading numbers' depth (mod 7); bit 6:
// Obsidian's dialect; bit 7: diagrams off (```mermaid blocks as code). Byte 2, the document's
// first byte (read, not taken from it, so earlier seeds keep their text): bit 0 black text, bit 1
// hidden tags, bit 2 a long page (PdfPageSize::autoHeight) of byte 0's width, bit 3 footnotes at
// the foot of the page, bit 4 note embeds as links, bit 5 backlinks, bit 6 the scratch directory
// as the vault.
TinyPdf::PdfOptions DocumentOptions(const uint8_t* data, size_t size) {
    TinyPdf::PdfOptions options = OptionsFrom(data[0], data[1]);
    const uint8_t extra = size > 2 ? data[2] : 0;
    options.pageSize.autoHeight = (extra & 4) != 0;
    if ((extra & 8) != 0) options.footnotes = TinyPdf::FootnotePlacement::Page;
    options.embedsAsLinks = (extra & 0x10) != 0;
    options.backlinks = (extra & 0x20) != 0;
    if ((extra & 0x40) != 0) options.vaultRoot = ScratchDir();
    const uint8_t last = data[size - 1];
    options.pageBreakBeforeLevel = (last & 7) % 7;
    options.numberHeadings = ((last >> 3) & 7) % 7;
    if ((last & 0x40) != 0) options.dialect = TinyPdf::MarkdownDialect::Obsidian;
    if ((last & 0x80) != 0) options.diagrams = false;
    options.blackText = (extra & 1) != 0;
    options.hideTags = (extra & 2) != 0;
    return options;
}

int BuildPdf(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    const std::string markdown(reinterpret_cast<const char*>(data) + 2, size - 2);
    Build(markdown, DocumentOptions(data, size));
    return 0;
}

// BuildPdf's input and options as an EPUB (the PDF-only options do nothing there).
int BuildEpub(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    const std::string markdown(reinterpret_cast<const char*>(data) + 2, size - 2);
    const TinyPdf::PdfOptions options = DocumentOptions(data, size);
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    const TinyPdf::BuildResult result = TinyPdf::Internal::BuildEpubEntries(markdown, options, entries);
    if (!result.Ok()) {
        std::fprintf(stderr, "rayomd-fuzz: BuildEpubEntries error %d\n", static_cast<int>(result.error));
        std::abort();
    }
    CheckEpubEntries(entries);
    if (result.pages == 0) Fail("an EPUB of no chapters");
    std::string epub;
    if (!TinyPdf::BuildEpub(markdown, options, epub).Ok()) Fail("BuildEpub failed where BuildEpubEntries succeeded");
    if (epub.compare(0, 4, "PK\x03\x04") != 0 || epub.size() < 22 || epub.compare(epub.size() - 22, 4, "PK\x05\x06") != 0) {
        Fail("the EPUB's ZIP does not end in its end record");
    }
    return 0;
}

// BuildPdf's input and options as a DOCX (the PDF-only options do nothing there).
int BuildDocx(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    const std::string markdown(reinterpret_cast<const char*>(data) + 2, size - 2);
    const TinyPdf::PdfOptions options = DocumentOptions(data, size);
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    const TinyPdf::BuildResult result = TinyPdf::Internal::BuildDocxEntries(markdown, options, entries);
    if (!result.Ok()) {
        std::fprintf(stderr, "rayomd-fuzz: BuildDocxEntries error %d\n", static_cast<int>(result.error));
        std::abort();
    }
    CheckDocxEntries(entries);
    std::string docx;
    if (!TinyPdf::BuildDocx(markdown, options, docx).Ok()) Fail("BuildDocx failed where BuildDocxEntries succeeded");
    if (docx.compare(0, 4, "PK\x03\x04") != 0 || docx.size() < 22 || docx.compare(docx.size() - 22, 4, "PK\x05\x06") != 0) {
        Fail("the DOCX's ZIP does not end in its end record");
    }
    return 0;
}

int BuildDeck(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    const std::string markdown(reinterpret_cast<const char*>(data) + 2, size - 2);
    TinyPdf::PdfOptions options = DocumentOptions(data, size);
    options.pdfua = false;   // no slides there
    static constexpr TinyPdf::SlideSyntax kSyntaxes[4] = { TinyPdf::SlideSyntax::On, TinyPdf::SlideSyntax::Marp, TinyPdf::SlideSyntax::Slidev,
        TinyPdf::SlideSyntax::On };
    options.slides = kSyntaxes[data[0] >> 4 & 3];
    Build(markdown, options);
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    const TinyPdf::BuildResult result = TinyPdf::Internal::BuildPptxEntries(markdown, options, entries);
    if (!result.Ok()) {
        std::fprintf(stderr, "rayomd-fuzz: BuildPptxEntries error %d\n", static_cast<int>(result.error));
        std::abort();
    }
    const std::string problems = PptxChecks::Problems(entries);
    if (!problems.empty()) {
        std::fprintf(stderr, "rayomd-fuzz: PPTX: %s\n", problems.c_str());
        std::abort();
    }
    return 0;
}

// BuildPdf's input and options as an HTML page (the PDF-only options do nothing there).
int BuildHtml(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    const std::string markdown(reinterpret_cast<const char*>(data) + 2, size - 2);
    std::string html;
    const TinyPdf::BuildResult result = TinyPdf::BuildHtml(markdown, DocumentOptions(data, size), html);
    if (!result.Ok()) {
        std::fprintf(stderr, "rayomd-fuzz: BuildHtml error %d\n", static_cast<int>(result.error));
        std::abort();
    }
    CheckHtml(HtmlChecks::Problems(html));
    return 0;
}

int BuildPng(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    const std::string markdown(reinterpret_cast<const char*>(data) + 2, size - 2);
    TinyPdf::PdfOptions options = DocumentOptions(data, size);
    options.dpi = 36;
    if (data[1] & 64) options.slides = TinyPdf::SlideSyntax::On;
    CheckedPages pages;
    const TinyPdf::BuildResult result = TinyPdf::BuildPng(markdown, options, pages);
    // A system without fonts draws no text; a theme's may not load.
    if (!result.Ok() && result.error != TinyPdf::BuildError::FontUnavailable && !AllowedError(options, result.error)) {
        std::fprintf(stderr, "rayomd-fuzz: BuildPng error %d\n", static_cast<int>(result.error));
        std::abort();
    }
    if (result.Ok() && (pages.count == 0 || pages.count != result.pages)) Fail("BuildPng gave fewer pages than it says");
    return 0;
}

int Jpeg(const uint8_t* data, size_t size) {
    for (const int shift : { 0, static_cast<int>(size & 3) }) {
        RayoMd::Raster::Image image;
        if (!RayoMd::Raster::DecodeJpeg(data, size, image, shift)) continue;
        if (image.width <= 0 || image.height <= 0 || image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
            Fail("a decoded JPEG of no size or the wrong number of pixels");
        }
    }
    return 0;
}

namespace {

void CheckPhoto(const std::string& file, uint32_t width, uint32_t height, const char* what) {
    uint32_t wide = 0, high = 0;
    uint8_t orientation = 0;
    if (!TinyPdf::Internal::ImagePixelSize(file, wide, high, orientation) || orientation != 1 || wide != width || high != height) Fail(what);
    RayoMd::Raster::Image image;
    if (!RayoMd::Raster::DecodeJpeg(reinterpret_cast<const uint8_t*>(file.data()), file.size(), image)) Fail(what);
}

} // namespace

int Photo(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    const uint8_t first = data[size - 2], second = data[size - 1];
    std::string file(reinterpret_cast<const char*>(data), size);
    // Behind the picture, a marker that says that its samples are RGB: the reader has settled that before.
    if ((second & 128) != 0) {
        const size_t end = file.rfind("\xFF\xD9");
        file.insert(end == std::string::npos ? file.size() : end, std::string("\xFF\xEE\0\x0E" "Adobe\0\x64\0\0\0\0\0", 16));
    }
    const auto* const bytes = reinterpret_cast<const uint8_t*>(file.data());
    uint32_t width = 0, height = 0;
    uint8_t orientation = 1;
    if (!TinyPdf::Internal::ImagePixelSize(file, width, height, orientation)) return 0;
    if (orientation < 1 || orientation > 8) Fail("an orientation that is none");

    std::string out;
    RayoMd::Raster::PhotoTarget target;
    target.orientation = 1 + (first & 7);
    const bool sides = target.orientation >= 5;
    if (RayoMd::Raster::TurnPhoto(bytes, file.size(), target, out)) CheckPhoto(out, sides ? height : width, sides ? width : height, "a turned photo");
    target.width = static_cast<int>(1 + (sides ? height : width) * (first >> 3) / 32);
    target.height = static_cast<int>(1 + (sides ? width : height) * (second & 31) / 32);
    if (static_cast<uint64_t>(target.width) * static_cast<uint64_t>(target.height) < (1u << 20) &&
        RayoMd::Raster::ShrinkPhoto(bytes, file.size(), target, out)) {
        CheckPhoto(out, static_cast<uint32_t>(target.width), static_cast<uint32_t>(target.height), "a reduced photo");
    }

    // The photo in a document: in a DOCX, which turns the file, and a PDF, reduced on a page of a few points or as it is.
    const std::string path = ScratchFile("photo.jpg");
    std::FILE* const written = std::fopen(path.c_str(), "wb");
    if (written == nullptr || std::fwrite(file.data(), 1, file.size(), written) != file.size() || std::fclose(written) != 0) Fail("a photo is not written");
    TinyPdf::PdfOptions options;
    options.sourcePath = ScratchFile("doc.md");
    options.imageDpi = (second & 32) != 0 ? 96 : 0;
    const std::string markdown = "<img src=\"photo.jpg\" width=\"" + std::to_string(1 + first) + "\">\n\n![](photo.jpg)\n";
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    if (!TinyPdf::Internal::BuildDocxEntries(markdown, options, entries).Ok()) Fail("a DOCX of a photo");
    RayoMd::Raster::Image image;
    const bool shown = RayoMd::Raster::DecodeJpeg(bytes, file.size(), image);
    for (const TinyPdf::Internal::PackageEntry& entry : entries) {
        const std::string_view name = entry.name;
        if (name.size() < 4 || name.substr(name.size() - 4) != ".jpg" || entry.data == file) continue;
        if (!RayoMd::Raster::DecodeJpeg(reinterpret_cast<const uint8_t*>(entry.data.data()), entry.data.size(), image)) Fail("a photo in a DOCX is not read");
        if (!shown) Fail("a DOCX has a new photo of a file that is not read");
    }
    std::string pdf;
    if ((second & 64) != 0 && !TinyPdf::BuildPdf(markdown, options, pdf).Ok()) Fail("a PDF of a photo");
    return 0;
}

namespace {

// A font whose glyphs are the places of its characters in this list, from 1 on; Arabic presentation forms come after them.
constexpr uint32_t kShapedCharacters[] = {
    0x628, 0x644, 0x645, 0x647, 0x627, 0x631, 0x633, 0x621, 0x640, 0x622, 0x623, 0x6CC, 0x64B, 0x64E, 0x650, 0x651, 0x652, 0x653, 0x654,
    0x655, 0x670, 0x6DC, 0x6E3, 0x200C, 0x200D, 0x200E, 0x34F, ' ', '1', '2', 'f', 'i', '(', ')', 0x660, 0x661, 0x5D0, 0x5D1, 0x5E9, 0x5D9,
    0x5B0, 0x5B4, 0x5B7, 0x5B8, 0x5BC, 0x5BD, 0x5C1, 0x591, 0xFB2A, 0xFB2C, 0x710, 0x712, 0x715, 0x730, 0x7CA, 0x7CB, 0x7EB, 0x10ED9, 0xA0,
    0x2011, 0x2010, 0x780, 0x7A6, 0x2208,
};
static_assert(std::size(kShapedCharacters) == 64, "a character takes six bits");

struct ShapedFont {
    std::unique_ptr<uint8_t[]> tables[3];
    size_t sizes[3] = {};
    bool presentation = false;
    bool changes = false;       // a byte of a table with every question
    mutable uint32_t asked = 1;

    void Ask() const {
        if (!changes) return;
        asked = asked * 1664525u + 1013904223u;
        const size_t table = asked >> 28 & 1;
        if (sizes[table] != 0) tables[table][(asked >> 8) % sizes[table]] = static_cast<uint8_t>(asked >> 20);
    }
};

TinyPdf::Internal::ShapeFont ShapeFontOf(const ShapedFont& font, uint8_t flags) {
    const auto view = [&font](size_t table) {
        return std::string_view(reinterpret_cast<const char*>(font.tables[table].get()), font.sizes[table]);
    };
    TinyPdf::Internal::ShapeFont out;
    out.gsub = view(0);
    out.gpos = view(1);
    out.gdef = view(2);
    out.glyphCount = 512;
    out.language = (flags & 0x10) != 0 ? 0x46415220 : 0;     // 'FAR '
    out.font = &font;
    out.glyph = [](const void* asked, uint32_t character) -> uint16_t {
        const ShapedFont& own = *static_cast<const ShapedFont*>(asked);
        own.Ask();
        for (size_t index = 0; index < std::size(kShapedCharacters); index++) {
            if (kShapedCharacters[index] == character) return static_cast<uint16_t>(index + 1);
        }
        return own.presentation && character >= 0xFE70 && character <= 0xFEFC ? static_cast<uint16_t>(character - 0xFE70 + 100) : uint16_t(0);
    };
    out.advance = [](const void* asked, uint16_t glyph) -> uint16_t {
        static_cast<const ShapedFont*>(asked)->Ask();
        if (glyph >= 512) Fail("an advance of a glyph the font has not");
        return static_cast<uint16_t>(glyph * 129);
    };
    if ((flags & 4) != 0) {
        out.box = [](const void*, uint16_t glyph, int16_t (&box)[4]) {
            if (glyph >= 512) Fail("a box of a glyph the font has not");
            for (int side = 0; side < 4; side++) box[side] = static_cast<int16_t>((glyph + side) * 7919);
            return glyph % 5 != 0;
        };
    }
    return out;
}

} // namespace

int Shaping(const uint8_t* data, size_t size) {
    using namespace TinyPdf::Internal;
    if (size < 2) return 0;
    const uint8_t flags = data[0];
    const size_t characters = (data[1] & 63) + 1;
    constexpr size_t kTimes[] = { 1, 1, 2, 16 };
    const size_t times = kTimes[data[1] >> 6];
    if (size < 2 + characters + 4) return 0;
    std::vector<uint32_t> text;
    for (size_t index = 0; index < characters * times; index++) text.push_back(kShapedCharacters[data[2 + index % characters] & 63]);
    const uint8_t* const sizes = data + 2 + characters;
    const uint8_t* at = sizes + 4;
    size_t left = size - (2 + characters + 4);
    ShapedFont font;
    font.presentation = (flags & 2) != 0;
    for (size_t table = 0; table < 3; table++) {
        const size_t own = table < 2 ? std::min<size_t>(left, static_cast<size_t>(sizes[table * 2] << 8 | sizes[table * 2 + 1])) : left;
        font.tables[table] = std::make_unique<uint8_t[]>(own);      // of its very size: a read past its end is an overflow
        std::copy(at, at + own, font.tables[table].get());
        font.sizes[table] = own;
        at += own;
        left -= own;
    }

    const bool fromRight = (flags & 1) == 0;
    const uint32_t before = (flags & 0x40) != 0 ? 0x628 : 0, after = (flags & 0x80) != 0 ? 0x628 : 0;
    std::vector<ShapedGlyph> glyphs, other, again;
    {
        Shaper shaper(ShapeFontOf(font, flags));
        shaper.Shape(text.data(), text.size(), before, after, fromRight, glyphs);
        shaper.Shape(text.data() + text.size() / 2, text.size() - text.size() / 2, 0, 0, !fromRight, other);
        shaper.Shape(text.data(), text.size(), before, after, fromRight, again);
    }
    uint32_t last = 0;
    for (size_t index = 0; index < glyphs.size(); index++) {
        const ShapedGlyph& glyph = glyphs[fromRight ? glyphs.size() - 1 - index : index];
        if (glyph.glyph >= 512) Fail("a shaped glyph the font has not");
        if (glyph.cluster < last || glyph.cluster >= text.size() || (index == 0 && glyph.cluster != 0)) Fail("clusters out of order");
        last = glyph.cluster;
    }
    const auto same = [](const ShapedGlyph& one, const ShapedGlyph& two) {
        return one.glyph == two.glyph && one.cluster == two.cluster && one.advance == two.advance && one.x == two.x && one.y == two.y;
    };
    if (!std::equal(glyphs.begin(), glyphs.end(), again.begin(), again.end(), same)) Fail("a word shaped otherwise the second time");

    if ((flags & 0x20) != 0) {
        font.changes = true;
        Shaper shaper(ShapeFontOf(font, flags));
        for (int round = 0; round < 3; round++) shaper.Shape(text.data(), text.size(), before, after, fromRight, other);
    }
    return 0;
}

// BuildPdf's input and options as an ODT (the PDF-only options do nothing there).
int BuildOdt(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    const std::string markdown(reinterpret_cast<const char*>(data) + 2, size - 2);
    const TinyPdf::PdfOptions options = DocumentOptions(data, size);
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    const TinyPdf::BuildResult result = TinyPdf::Internal::BuildOdtEntries(markdown, options, entries);
    if (!result.Ok()) {
        std::fprintf(stderr, "rayomd-fuzz: BuildOdtEntries error %d\n", static_cast<int>(result.error));
        std::abort();
    }
    CheckOdtEntries(entries);
    std::string odt;
    if (!TinyPdf::BuildOdt(markdown, options, odt).Ok()) Fail("BuildOdt failed where BuildOdtEntries succeeded");
    if (odt.compare(0, 4, "PK\x03\x04") != 0 || odt.size() < 22 || odt.compare(odt.size() - 22, 4, "PK\x05\x06") != 0) {
        Fail("the ODT's ZIP does not end in its end record");
    }
    return 0;
}

int BuildBook(const uint8_t* data, size_t size) {
    if (size < 2) return 0;
    TinyPdf::PdfOptions options = DocumentOptions(data, size);
    options.embedSource = false;   // books embed no source: the command lines refuse it
    TinyPdf::Book book;
    book.directory = ScratchDir();
    if ((data[1] & 0x80) != 0) book.title = "Book";
    std::string_view rest(reinterpret_cast<const char*>(data) + 2, size - 2);
    for (size_t index = 0; index < 8; index++) {
        const size_t end = rest.find('\0');
        const std::string_view text = rest.substr(0, end);
        TinyPdf::BookChapter chapter;
        if (!text.empty() && text[0] == '\x01') {
            chapter.part = true;
            chapter.title = std::string(text.substr(1, 200));
        } else {
            chapter.markdown = std::string(text);
            chapter.path = book.directory + (index % 3 == 2 ? "/sub/f" : "/f") + std::to_string(index) + ".md";
            chapter.depth = static_cast<int>(index % 3);
        }
        book.chapters.push_back(std::move(chapter));
        if (end == std::string_view::npos) break;
        rest.remove_prefix(end + 1);
    }
    std::string pdf;
    const TinyPdf::BuildResult built = TinyPdf::BuildBookPdf(book, options, pdf);
    if (built.Ok()) {
        CheckPdf(pdf, options);
    } else if (!AllowedError(options, built.error)) {
        std::fprintf(stderr, "rayomd-fuzz: BuildBookPdf error %d\n", static_cast<int>(built.error));
        std::abort();
    }
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    const TinyPdf::BuildResult epub = TinyPdf::Internal::BuildBookEpubEntries(book, options, entries);
    if (!epub.Ok()) {
        std::fprintf(stderr, "rayomd-fuzz: BuildBookEpubEntries error %d\n", static_cast<int>(epub.error));
        std::abort();
    }
    CheckEpubEntries(entries);
    const TinyPdf::BuildResult docx = TinyPdf::Internal::BuildBookDocxEntries(book, options, entries);
    if (!docx.Ok()) {
        std::fprintf(stderr, "rayomd-fuzz: BuildBookDocxEntries error %d\n", static_cast<int>(docx.error));
        std::abort();
    }
    CheckDocxEntries(entries);
    std::string html;
    if (!TinyPdf::BuildBookHtml(book, options, html).Ok()) Fail("BuildBookHtml failed");
    CheckHtml(HtmlChecks::Problems(html));
    std::vector<TinyPdf::OutputFile> site;
    if (!TinyPdf::BuildBookSite(book, options, site).Ok()) Fail("BuildBookSite failed");
    CheckHtml(HtmlChecks::SiteProblems(site, false));
    const TinyPdf::BuildResult odt = TinyPdf::Internal::BuildBookOdtEntries(book, options, entries);
    if (!odt.Ok()) {
        std::fprintf(stderr, "rayomd-fuzz: BuildBookOdtEntries error %d\n", static_cast<int>(odt.error));
        std::abort();
    }
    CheckOdtEntries(entries);
    return 0;
}

int PdfSource(const uint8_t* data, size_t size) {
    const std::string_view bytes(reinterpret_cast<const char*>(data), size);
    const RayoMd::PdfSource::Result recovered = RayoMd::PdfSource::Inspect(bytes, true);
    const RayoMd::PdfSource::Result inspected = RayoMd::PdfSource::Inspect(bytes, false);
    if (recovered.Ok()) {
        if (!inspected.Ok()) Fail("Inspect recovers a source it does not accept without recovering");
        if (!recovered.info.digestValid) Fail("Inspect recovered a source whose digest does not match");
        if (!RayoMd::PdfSource::IsValidUtf8(recovered.source)) Fail("Inspect recovered a source that is not UTF-8");
        if (recovered.source.size() != recovered.info.sourceBytes) Fail("Inspect's sourceBytes is not the source's size");
    }
    if (RayoMd::PdfSource::StatusMessage(recovered.status) == nullptr) Fail("no status message");
    if (size <= 4096 && RayoMd::PdfSource::Sha256Hex(bytes) != RayoMd::PdfSource::Sha256HexPortable(bytes)) {
        Fail("SHA-256 differs between the SHA-NI and the portable code");
    }
    return 0;
}

int Theme(const uint8_t* data, size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);
    TinyPdf::PdfOptions options;
    options.sourcePath = ScratchFile("doc.md");
    options.pageNumbers = (size & 1) != 0;
    std::string error;
    if (!TinyPdf::Internal::ParseTheme(text, ScratchDir(), options.theme, error)) {
        if (error.empty()) Fail("ParseTheme failed without an error");
        return 0;
    }
    // The files a theme names are the user's own configuration: the paths the fuzzer writes stay
    // in the scratch folder's fonts and images (or a missing file), a fixed set, as the engine
    // keeps each theme font it loads for the life of the process.
    static const char* const kFonts[] = { "tiny.ttf", "tiny.otf", "missing.ttf" };
    static const char* const kLogos[] = { "rgba.png", "rgb.png", "gray.jpg", "color.jpg", "basic.svg", "missing.png" };
    const auto pick = [](const std::string& path, const char* const* names, size_t count) {
        size_t hash = 0;
        for (const char ch : path) hash = hash * 31 + static_cast<unsigned char>(ch);
        return ScratchFile(names[hash % count]);
    };
    for (std::string* font : { &options.theme.fontPath, &options.theme.fontBoldPath, &options.theme.fontItalicPath,
             &options.theme.fontBoldItalicPath }) {
        if (!font->empty()) *font = pick(*font, kFonts, 3);
    }
    if (!options.theme.logoPath.empty()) options.theme.logoPath = pick(options.theme.logoPath, kLogos, 6);
    static const std::string kDocument =
        "---\ntitle: A theme\nauthor: Fuzz\nsubject: Themes\ndate: 2026-10-15\n---\n\n# Heading\n\n"
        "Text with **bold**, *italic* and ***both***, a [link](https://example.com).\n\n> A quote\n\n"
        "\\newpage\n\nSecond page with `code`.\n";
    Build(kDocument, options);
    // The same as a DOCX and as an ODT: the theme's header, footer, cover, logo and fonts (embedded or not).
    options.embedFonts = (size & 2) != 0;
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    if (!TinyPdf::Internal::BuildDocxEntries(kDocument, options, entries).Ok()) Fail("BuildDocxEntries failed on a theme");
    CheckDocxEntries(entries);
    if (!TinyPdf::Internal::BuildOdtEntries(kDocument, options, entries).Ok()) Fail("BuildOdtEntries failed on a theme");
    CheckOdtEntries(entries);
    return 0;
}

int Cff(const uint8_t* data, size_t size) {
    using namespace TinyPdf::Internal;
    if (size < 2) return 0;
    const uint16_t glyphCount = static_cast<uint16_t>(data[0] << 8 | data[1]);
    Cff::CffFont font;
    if (!Cff::ParseCff(data + 2, size - 2, glyphCount, font)) return 0;
    if (font.glyphCount != glyphCount) Fail("ParseCff kept another glyph count");
    std::string program;
    std::vector<Cff::CidGlyph> glyphs;
    const uint16_t shown = glyphCount < 64 ? glyphCount : 64;
    for (uint16_t glyph = 0; glyph < shown; glyph++) {
        if (font.FdFor(glyph) >= font.fds.size() && !font.fds.empty()) Fail("FdFor past the font DICTs");
        program.clear();
        Cff::Desubroutinize(font, glyph, program);
        if (glyph > 0) glyphs.push_back({ static_cast<uint16_t>(glyph * 3), glyph });
    }
    std::string subset;
    if (Cff::WriteCidKeyedSubset(font, "RayoMDFuzz", glyphs, subset)) {
        // A subset is a CFF font of its own, of .notdef and those glyphs.
        Cff::CffFont reread;
        if (!Cff::ParseCff(reinterpret_cast<const uint8_t*>(subset.data()), subset.size(),
                static_cast<uint16_t>(glyphs.size() + 1), reread)) {
            Fail("the engine cannot read the CFF subset it wrote");
        }
    }
    return 0;
}

namespace {

// Text 0.6 em a character: the layout's measure without a font.
class FixedWidthHost : public TinyPdf::Internal::SvgHost {
public:
    double TextWidth(std::string_view text, double size, bool) override {
        size_t characters = 0;
        for (char ch : text) characters += (static_cast<unsigned char>(ch) & 0xC0) != 0x80;
        return 0.6 * size * static_cast<double>(characters);
    }
    void AppendText(std::string& out, std::string_view text, bool, double) override {
        out += '(';
        for (char ch : text) {
            if (ch == '(' || ch == ')' || ch == '\\') out += '\\';
            out += ch;
        }
        out += ')';
    }
    bool HasBoldFace() const override { return false; }
    int AddImage(std::string_view, int&, int&) override { return -1; }
};

} // namespace

int Mermaid(const uint8_t* data, size_t size) {
    const std::string_view source(reinterpret_cast<const char*>(data), size);
    FixedWidthHost host;
    std::string svg;
    if (!TinyPdf::Internal::Mermaid::ToSvg(source, host, TinyPdf::Internal::Mermaid::kDefaultPalette, svg)) {
        if (!svg.empty()) Fail("a refused Mermaid diagram left an SVG");
        return 0;
    }
    if (!TinyPdf::Internal::XmlWellFormed(svg)) Fail("the SVG of a Mermaid diagram is not well-formed XML");
    TinyPdf::Internal::SvgForm form;
    if (!TinyPdf::Internal::ConvertSvg(svg, host, form) || form.content.empty()) Fail("the SVG of a Mermaid diagram does not convert");
    return 0;
}

int Math(const uint8_t* data, size_t size) {
    const std::string_view tex(reinterpret_cast<const char*>(data), size);
    TinyPdf::Internal::MathParseResult parsed;
    std::string star;
    for (const bool display : { false, true }) {
        TinyPdf::Internal::ParseMath(tex, display, true, parsed);
        std::string words, again, mathml;
        const bool said = TinyPdf::Internal::AppendSpokenMath(words, parsed);
        if (said == words.empty() || (said && parsed.sourceFallback)) Fail("a formula's words and what is told of them");
        TinyPdf::Internal::AppendSpokenMath(again, parsed);
        if (again != words) Fail("a formula said in two ways");
        if (TinyPdf::Internal::AppendPlainMathMl(mathml, parsed, display, star) != !mathml.empty()) {
            Fail("a formula's MathML and what is told of it");
        }
        if (!mathml.empty() && !TinyPdf::Internal::XmlWellFormed(mathml)) Fail("a formula's MathML is not well-formed XML");
    }
    return 0;
}

} // namespace RayoMdFuzz
