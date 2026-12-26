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
#include "core/color_font.h"
#include "core/color_tile.h"
#include "core/emoji.h"
#include "core/emoji_fonts.h"
#include "core/crossref.h"
#include "core/label.h"
#include "core/docx.h"
#include "core/epub.h"
#include "core/inline_markdown.h"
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
#include "core/pdf_page.h"
#include "core/pdf_read/document.h"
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
// as the vault, bit 7 emoji as text, else in colour.
TinyPdf::PdfOptions DocumentOptions(const uint8_t* data, size_t size) {
    TinyPdf::PdfOptions options = OptionsFrom(data[0], data[1]);
    const uint8_t extra = size > 2 ? data[2] : 0;
    options.pageSize.autoHeight = (extra & 4) != 0;
    if ((extra & 8) != 0) options.footnotes = TinyPdf::FootnotePlacement::Page;
    options.embedsAsLinks = (extra & 0x10) != 0;
    options.backlinks = (extra & 0x20) != 0;
    if ((extra & 0x40) != 0) options.vaultRoot = ScratchDir();
    if ((extra & 0x80) == 0) options.emoji = TinyPdf::EmojiStyle::Color;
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
        // Its rows in parts, where it has restart markers.
        struct Alone final : RayoMd::Raster::PhotoCrew {
            void Run(void (*work)(void*), void* context) override { work(context); }
        } crew;
        target.crew = &crew;
        std::string parts;
        if (!RayoMd::Raster::ShrinkPhoto(bytes, file.size(), target, parts) || parts != out) Fail("a photo read in parts is another one");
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

int ColorFont(const uint8_t* data, size_t size) {
    using namespace TinyPdf::Internal;
    const std::string path = ScratchFile("input-color-font");
    FILE* const file = std::fopen(path.c_str(), "wb");
    if (!file) Fail("cannot write the font file");
    const bool written = std::fwrite(data, 1, size, file) == size;
    if (std::fclose(file) != 0 || !written) Fail("cannot write the font file");
    const std::unique_ptr<const TinyPdf::Internal::ColorFont> opened = TinyPdf::Internal::ColorFont::Open(path);
    if (opened == nullptr) return 0;
    const TinyPdf::Internal::ColorFont& font = *opened;

    EmojiSet emoji(font);
    std::string marked, content;
    emoji.Restart();
    emoji.Mark("\xE2\x9C\x85 \xF0\x9F\x9A\x80 \xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB \xF0\x9F\x87\xB5\xF0\x9F\x87\xB1 \xF0\x9F\x91\xA9 \xF0\x9F\x92\xBB", marked);
    marked = TinyPdf::Internal::ShowMarks(marked);
    for (size_t at = marked.find("$\x04"); at != std::string::npos; at = marked.find("$\x04", at)) {
        const size_t end = marked.find('$', at + 1);
        uint32_t picture = 0;
        double width = 0;
        if (!emoji.Measure(std::string_view(marked).substr(at + 1, end - at - 1), picture, width) || !(width > 0 && width <= 4)) Fail("an emoji without a width");
        emoji.Show(content, picture, 10, 0, 0);
        const uint16_t glyph = emoji.Glyphs()[picture].glyph;
        const ColorFont::Glyph& look = font.Look(glyph);
        if (!look.drawable) Fail("an emoji that cannot be drawn");
        RayoMd::Raster::Image tile;
        tile.width = tile.height = 40;
        const double scale = 20.0 / font.UnitsPerEm();
        static TileRoom room;       // of the inputs before too
        if (DrawColorTile(font, glyph, scale, look.left * scale, -look.top * scale, room, tile) != look.png.empty()) Fail("a tile where a picture is, or none");
        at = end + 1;
    }
    if (!emoji.Whole()) Fail("a mark that is no box");
    const EmojiFonts fonts = MakeEmojiFonts(emoji, 7);
    if (fonts.fonts.size() != (emoji.Shown().empty() ? 0u : 1u)) Fail("the fonts of the emoji");
    return 0;
}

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

namespace {

// The texts of the blocks and of their children and cells, each with its type.
void AppendTexts(const std::vector<TinyPdf::Internal::Block>& blocks, std::string& out) {
    for (const TinyPdf::Internal::Block& block : blocks) {
        out += static_cast<char>('A' + static_cast<int>(block.type));
        out += block.text;
        out += '\n';
        out += block.rows.Text();
        AppendTexts(block.children, out);
    }
}

// References that nothing answers, and text without any, are left alone.
void CheckUntouched(std::string text) {
    for (char& c : text) {
        if (c == '{') c = '(';   // no names but the one below
    }
    if (text.find("\\@") != std::string::npos || text.find("sec:0") != std::string::npos) return;   // "\@fig:x" loses its backslash
    text = "# H {#sec:0}\n\n" + text;
    TinyPdf::Internal::Footnotes notes;
    std::vector<TinyPdf::Internal::Block> blocks = TinyPdf::Internal::ParseMarkdown(text, &notes);
    std::string before, after;
    // The heading loses its label, and an anchor stands before it.
    if (blocks.empty() || blocks[0].text != "H {#sec:0}") return;
    blocks[0].text = "H {#sec:0}";
    AppendTexts(blocks, before);
    AppendTexts(notes.notes, before);
    if (!notes.named) Fail("a named heading was not found");
    TinyPdf::Internal::CrossReference(blocks, notes, text, true, TinyPdf::PdfOptions());
    AppendTexts(blocks, after);
    AppendTexts(notes.notes, after);
    const size_t first = before.find('\n'), second = after.find('\n', after.find('\n') + 1);
    if (before.substr(first) != after.substr(second)) Fail("text without references to a name changed");
}

// Whether a block down to the parser's deepest level has a label for CrossReference.
bool HasLabel(const std::vector<TinyPdf::Internal::Block>& blocks, int depth) {
    using TinyPdf::Internal::BlockType;
    for (const TinyPdf::Internal::Block& block : blocks) {
        const bool item = block.type == BlockType::Bullet || block.type == BlockType::Numbered;
        if (!item && block.type != BlockType::Table && block.type != BlockType::Quote && block.task != 0) return true;
        if ((item || block.type == BlockType::Paragraph) && TinyPdf::Internal::LabelEnds(block.text).kind != TinyPdf::Internal::Label::None) return true;
        if (depth < 7 && HasLabel(block.children, depth + 1)) return true;
    }
    return false;
}

// The parser notes every label that the pass would take, as it takes none without a note.
void CheckNoted(const std::string& text) {
    if (text.find("]:") != std::string::npos) return;   // a link's destination may end a quotation in front of a name
    TinyPdf::Internal::Footnotes notes;
    if (HasLabel(TinyPdf::Internal::ParseMarkdown(text, &notes), 0) && !notes.named) Fail("a label was not noted");
}

} // namespace

int Crossref(const uint8_t* data, size_t size) {
    if (size < 1) return 0;
    const bool several = (data[0] & 1) != 0;
    std::string rest(reinterpret_cast<const char*>(data) + 1, size - 1);
    CheckUntouched(rest);
    CheckNoted(rest);
    TinyPdf::PdfOptions options;
    options.numberHeadings = (data[0] & 4) != 0 ? 3 : 0;
    options.sourcePath = ScratchDir() + "/doc.md";
    options.pdfua = (data[0] & 32) != 0;
    options.pdfua2 = (data[0] & 64) != 0;
    TinyPdf::ReferenceFaults faults;
    options.referenceFaults = &faults;
    const std::string names = std::string((data[0] & 2) != 0 ? "---\nchapters: true\n---\n" : "") +
        "# S {#sec:s}\n\n![A *b*](rgba.png){#fig:a width=20%}\n\n![C](rgb.png){.c #fig:b}\n\n: T {#tbl:t}\n\n| a | b |\n|---|---|\n| 1 | @fig:a |\n\n"
        "$$ x^2 $$ {#eq:e}\n\n```{#lst:l .python caption=\"L\"}\nx = 1\n```\n\n";
    std::string html, pdf;
    std::vector<TinyPdf::Internal::PackageEntry> entries;
    if (!several) {
        const std::string markdown = names + rest;
        if (!TinyPdf::BuildHtml(markdown, options, html).Ok()) Fail("BuildHtml failed");
        CheckHtml(HtmlChecks::Problems(html));
        if ((data[0] & 8) != 0) {
            const TinyPdf::BuildResult result = TinyPdf::BuildPdf(markdown, options, pdf);
            if (result.Ok()) CheckPdf(pdf, options);
            else if (!AllowedError(options, result.error)) Fail("BuildPdf failed");
        }
        if ((data[0] & 16) != 0) {
            if (!TinyPdf::Internal::BuildDocxEntries(markdown, options, entries).Ok()) Fail("BuildDocxEntries failed");
            CheckDocxEntries(entries);
        }
        return 0;
    }
    TinyPdf::Book book;
    book.directory = ScratchDir();
    rest = names + '\0' + rest;
    for (size_t index = 0, at = 0; index < 5 && at <= rest.size(); index++) {
        const size_t end = std::min(rest.find('\0', at), rest.size());
        TinyPdf::BookChapter chapter;
        chapter.markdown = rest.substr(at, end - at);
        chapter.path = book.directory + (index % 2 == 1 ? "/sub/a (b)#" : "/f") + std::to_string(index) + ".md";
        chapter.depth = static_cast<int>(index % 3);
        book.chapters.push_back(std::move(chapter));
        at = end + 1;
    }
    std::vector<TinyPdf::OutputFile> site;
    if (!TinyPdf::BuildBookSite(book, options, site).Ok()) Fail("BuildBookSite failed");
    CheckHtml(HtmlChecks::SiteProblems(site, false));
    if ((data[0] & 8) != 0) {
        const TinyPdf::BuildResult result = TinyPdf::BuildBookPdf(book, options, pdf);
        if (result.Ok()) CheckPdf(pdf, options);
        else if (!AllowedError(options, result.error)) Fail("BuildBookPdf failed");
    }
    if ((data[0] & 16) != 0) {
        if (!TinyPdf::Internal::BuildBookDocxEntries(book, options, entries).Ok()) Fail("BuildBookDocxEntries failed");
        CheckDocxEntries(entries);
    }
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

namespace {

// The objects PdfPageCopies gives, as a PDF of one page for each copy.
class CopiedPages final : public TinyPdf::Internal::PdfObjectSink {
public:
    int Reserve() override {
        objects.emplace_back();
        return static_cast<int>(objects.size());
    }
    void Object(int id, std::string&& text) override { Give(id, std::move(text)); }
    void Stream(int id, std::string&& head, std::string_view data) override { Give(id, head + std::string(data) + "\nendstream"); }

    size_t Count() const { return objects.size(); }
    std::string Write(const std::vector<int>& forms) {
        const int pages = Reserve();
        std::string kids;
        for (const int form : forms) {
            const int content = Reserve();
            Give(content, "<< /Length 5 >>\nstream\n/P Do\nendstream");
            const int page = Reserve();
            Give(page, "<< /Type /Page /Parent " + std::to_string(pages) + " 0 R /MediaBox [0 0 9 9] /Contents " + std::to_string(content) +
                " 0 R /Resources << /XObject << /P " + std::to_string(form) + " 0 R >> >> >>");
            kids += std::to_string(page) + " 0 R ";
        }
        Give(pages, "<< /Type /Pages /Count " + std::to_string(forms.size()) + " /Kids [" + kids + "] >>");
        const int catalog = Reserve();
        Give(catalog, "<< /Type /Catalog /Pages " + std::to_string(pages) + " 0 R >>");
        std::string pdf = "%PDF-1.7\n", table;
        for (size_t i = 0; i < objects.size(); i++) {
            if (objects[i].empty()) Fail("a copied page names an object that is not there");
            char entry[24];
            std::snprintf(entry, sizeof(entry), "%010zu 00000 n \n", pdf.size());
            table += entry;
            pdf += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
        }
        const std::string at = std::to_string(pdf.size()), count = std::to_string(objects.size() + 1);
        return pdf + "xref\n0 " + count + "\n0000000000 65535 f \n" + table + "trailer\n<< /Size " + count + " /Root " +
            std::to_string(catalog) + " 0 R >>\nstartxref\n" + at + "\n%%EOF\n";
    }

private:
    void Give(int id, std::string&& text) {
        if (id < 1 || static_cast<size_t>(id) > objects.size() || !objects[static_cast<size_t>(id) - 1].empty() || text.empty()) {
            Fail("an object of a copied page is given twice or never reserved");
        }
        objects[static_cast<size_t>(id) - 1] = std::move(text);
    }
    std::vector<std::string> objects;
};

bool OneOf(std::string_view word, std::initializer_list<const char*> words) {
    return std::any_of(words.begin(), words.end(), [&](const char* other) { return word == other; });
}

// Aborts when a copied object leads out of a page's painting. `chosen`: its keys are names a page or a font chose, not the
// format's. Written on its own, not from what pdf_page.cpp has.
void CheckNoWayOut(const RayoPdf::Document& copy, const RayoPdf::PdfValue& value, bool resources, bool chosen, int depth) {
    if (depth > 70) return;
    for (const RayoPdf::PdfValue& item : value.Array()) CheckNoWayOut(copy, item, false, false, depth + 1);
    for (const RayoPdf::PdfDictEntry& entry : value.Entries()) {
        if (!chosen) {
            if (OneOf(entry.key, { "A", "AA", "AF", "AcroForm", "Annots", "Dest", "EF", "EmbeddedFiles", "F", "JS", "JavaScript", "Launch", "Metadata",
                                   "Names", "Next", "OC", "OpenAction", "Parent", "Pg", "PieceInfo", "StructParent", "StructParents", "UF", "URI", "XFA" })) {
                Fail("a copied page has a key that leads out of it");
            }
            if (entry.key == "Type" && OneOf(entry.value.Name(), { "Action", "Annot", "Catalog", "EmbeddedFile", "Filespec", "Page", "Pages",
                                                                   "StructElem", "StructTreeRoot" })) {
                Fail("a copied page has an object of the document");
            }
            if (entry.key == "S" && !OneOf(entry.value.Name(), { "Transparency", "Alpha", "Luminosity" })) Fail("a copied page has an action");
        }
        const bool category = resources && OneOf(entry.key, { "Font", "XObject", "ExtGState", "ColorSpace", "Pattern", "Shading", "Properties" });
        const bool names = category || (!chosen && OneOf(entry.key, { "CharProcs", "Colorants" }));
        // What is named in a dictionary of its own is met there without its key.
        if (entry.value.IsRef()) continue;
        CheckNoWayOut(copy, entry.value, !chosen && entry.key == "Resources", names, depth + 1);
    }
}

} // namespace

int PdfPage(const uint8_t* data, size_t size) {
    using namespace TinyPdf::Internal;
    if (size < 1) return 0;
    const std::shared_ptr<PdfFile> file = PdfFile::Open(std::make_shared<const std::vector<uint8_t>>(data + 1, data + size),
        static_cast<PdfPageRule>((data[0] & 0x7F) % 3), PdfFile::NewAccount());
    if (file == nullptr) return 0;
    CopiedPages copied;
    PdfPageCopies copies(copied, (data[0] & 0x80) != 0);
    std::vector<int> forms;
    const int count = file->PageCount();
    if (count < 1) Fail("a PDF file without a page is open");
    for (const int page : { 0, 1, 2, count - 1, count }) {
        double width = 0.0, height = 0.0;
        if (!file->Look(page, width, height)) continue;
        if (page >= count || !(width > 0.0 && height > 0.0)) Fail("a page that is not there, or without a size");
        PdfPageForm form;
        form.file = file;
        form.page = page;
        forms.push_back(copies.Add(form));
        if (forms.back() == 0) Fail("a page that was looked at is not copied");
    }
    if (forms.empty()) return 0;
    const size_t objects = copied.Count();
    const std::string written = copied.Write(forms);
    {
        RayoPdf::Account account{ UINT64_MAX, SIZE_MAX, SIZE_MAX };
        RayoPdf::Budget budget(UINT64_MAX, SIZE_MAX, account, nullptr);
        std::unique_ptr<RayoPdf::Document> copy;
        if (!RayoPdf::Document::Open(written, budget, copy)) Fail("the copy of a page is no PDF");
        // Dictionaries of chosen names that are objects of their own: found by who names them.
        std::vector<char> chosen(objects + 1, 0), resources(objects + 1, 0);
        const auto note = [&](const RayoPdf::PdfValue& dictionary, bool ofResources) {
            for (const RayoPdf::PdfDictEntry& entry : dictionary.Entries()) {
                if (!entry.value.IsRef() || entry.value.refNum > objects) continue;
                if (entry.key == "Resources") resources[entry.value.refNum] = 1;
                if (entry.key == "CharProcs" || entry.key == "Colorants" ||
                    (ofResources && OneOf(entry.key, { "Font", "XObject", "ExtGState", "ColorSpace", "Pattern", "Shading", "Properties" }))) {
                    chosen[entry.value.refNum] = 1;
                }
            }
        };
        for (int pass = 0; pass < 2; pass++) {
            for (uint32_t number = 1; number <= objects; number++) {
                const RayoPdf::PdfValue& object = copy->Object(number);
                note(object, resources[number] != 0);
                note(copy->Get(object, "Resources"), true);
            }
        }
        for (uint32_t number = 1; number <= objects; number++) {
            CheckNoWayOut(*copy, copy->Object(number), resources[number] != 0, chosen[number] != 0, 0);
        }
    }
    const std::shared_ptr<PdfFile> again = PdfFile::Open(std::make_shared<const std::vector<uint8_t>>(written.begin(), written.end()), PdfPageRule::Any, PdfFile::NewAccount());
    double width = 0.0, height = 0.0;
    if (again == nullptr || again->PageCount() != static_cast<int>(forms.size()) || !again->Look(0, width, height)) {
        Fail("the copy of a page does not open");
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
    for (const bool display : { false, true }) {
        TinyPdf::Internal::ParseMath(tex, display, true, parsed);
        std::string words, again, mathml;
        size_t number = 0;
        const bool said = TinyPdf::Internal::AppendSpokenMath(words, parsed, number);
        if (said == words.empty() || (said && parsed.sourceFallback)) Fail("a formula's words and what is told of them");
        if (number > words.size()) Fail("the place of an equation's number in its words");
        TinyPdf::Internal::AppendSpokenMath(again, parsed, number);
        if (again != words) Fail("a formula said in two ways");
        if (TinyPdf::Internal::AppendPlainMathMl(mathml, parsed, display) != !mathml.empty()) {
            Fail("a formula's MathML and what is told of it");
        }
        if (!mathml.empty() && !TinyPdf::Internal::XmlWellFormed(mathml)) Fail("a formula's MathML is not well-formed XML");
    }
    return 0;
}

} // namespace RayoMdFuzz
