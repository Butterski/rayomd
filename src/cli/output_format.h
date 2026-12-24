// SPDX-License-Identifier: Apache-2.0

#pragma once

// The output formats of both command lines, one table (kFormats): which a build compiled in
// (RAYOMD_FORMATS), the extension, name and --format word of each and how a complete file of it
// ends; which one an export writes: --format, else the one its output is named after, else the
// build's first; and the options a format or a book refuses. Contracts: docs/development/native_*.md.

#include "rayomd/tiny_pdf.h"
#include "../common/batch_report.h"
#include "../common/file_pieces.h"
#include "../common/path.h"
#include "../core/export_pieces.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#ifndef RAYOMD_FORMAT_PDF
#define RAYOMD_FORMAT_PDF 1
#endif
#ifndef RAYOMD_FORMAT_EPUB
#define RAYOMD_FORMAT_EPUB 1
#endif
#ifndef RAYOMD_FORMAT_DOCX
#define RAYOMD_FORMAT_DOCX 1
#endif
#ifndef RAYOMD_FORMAT_PPTX
#define RAYOMD_FORMAT_PPTX 1
#endif
#ifndef RAYOMD_FORMAT_ODT
#define RAYOMD_FORMAT_ODT 1
#endif
#ifndef RAYOMD_FORMAT_HTML
#define RAYOMD_FORMAT_HTML 1
#endif
#ifndef RAYOMD_FORMAT_PNG
#define RAYOMD_FORMAT_PNG 1
#endif

namespace RayoMd::Cli {

enum class OutputFormat : uint8_t { Unset, Pdf, Epub, Docx, Pptx, Odt, Html, Png };

// A format: the extension of its files, its name in messages, the word --format takes for it, how a
// complete file of it ends (--skip-unchanged) and whether this build makes it.
struct FormatSpec {
    OutputFormat format;
    const char* extension;
    const char* name;
    const char* word;
    RayoMd::Batch::FileEnd end;
    bool built;
};

// In the order they are listed in, which is OutputFormat's (SpecOf).
inline constexpr FormatSpec kFormats[] = {
    { OutputFormat::Pdf, ".pdf", "PDF", "pdf", RayoMd::Batch::FileEnd::Pdf, RAYOMD_FORMAT_PDF != 0 },
    { OutputFormat::Epub, ".epub", "EPUB", "epub", RayoMd::Batch::FileEnd::Zip, RAYOMD_FORMAT_EPUB != 0 },
    { OutputFormat::Docx, ".docx", "DOCX", "docx", RayoMd::Batch::FileEnd::Zip, RAYOMD_FORMAT_DOCX != 0 },
    { OutputFormat::Pptx, ".pptx", "PPTX", "pptx", RayoMd::Batch::FileEnd::Zip, RAYOMD_FORMAT_PPTX != 0 },
    { OutputFormat::Odt, ".odt", "ODT", "odt", RayoMd::Batch::FileEnd::Zip, RAYOMD_FORMAT_ODT != 0 },
    { OutputFormat::Html, ".html", "HTML", "html", RayoMd::Batch::FileEnd::Html, RAYOMD_FORMAT_HTML != 0 },
    { OutputFormat::Png, ".png", "PNG", "png", RayoMd::Batch::FileEnd::Png, RAYOMD_FORMAT_PNG != 0 },
};

constexpr bool FormatsInOrder() {
    size_t index = 0;
    for (const FormatSpec& spec : kFormats) {
        if (static_cast<size_t>(spec.format) != ++index) return false;
    }
    return true;
}
static_assert(FormatsInOrder(), "SpecOf finds a format by its place in the table");

// The build's first format, which an export writes when nothing names another.
constexpr OutputFormat DefaultFormat() {
    for (const FormatSpec& spec : kFormats) {
        if (spec.built) return spec.format;
    }
    return OutputFormat::Unset;
}
static_assert(DefaultFormat() != OutputFormat::Unset, "a build has a format");

constexpr const FormatSpec& SpecOf(OutputFormat format) {
    return kFormats[static_cast<size_t>(format != OutputFormat::Unset ? format : DefaultFormat()) - 1];
}

inline const char* FormatExtension(OutputFormat format) { return SpecOf(format).extension; }
inline const char* FormatName(OutputFormat format) { return SpecOf(format).name; }
inline const char* FormatWord(OutputFormat format) { return SpecOf(format).word; }
inline bool FormatBuilt(OutputFormat format) { return format != OutputFormat::Unset && SpecOf(format).built; }

// The format whose word --format gives as `word` (lower case); Unset for any other.
inline OutputFormat FormatOfWord(std::string_view word) {
    for (const FormatSpec& spec : kFormats) {
        if (word == spec.word) return spec.format;
    }
    return OutputFormat::Unset;
}

// The format a file's extension names, in any letter case (.htm too); Unset for any other.
inline OutputFormat FormatOfPath(RayoMd::File::PathView path) {
    const RayoMd::File::PathView extension = RayoMd::File::ExtensionOf(path);
    const auto is = [&extension](std::string_view known) {
        if (extension.size() != known.size()) return false;
        for (size_t at = 0; at < known.size(); at++) {
            const auto c = extension[at];
            if (c != known[at] && !(known[at] >= 'a' && known[at] <= 'z' && c == known[at] - 'a' + 'A')) return false;
        }
        return true;
    };
    for (const FormatSpec& spec : kFormats) {
        if (is(spec.extension)) return spec.format;
    }
    return is(".htm") ? OutputFormat::Html : OutputFormat::Unset;
}

// "pdf,epub,docx": the formats the build has (--doctor).
inline std::string BuiltFormats() {
    std::string formats;
    for (const FormatSpec& spec : kFormats) {
        if (!spec.built) continue;
        if (!formats.empty()) formats += ',';
        formats += spec.word;
    }
    return formats;
}

// "--format must be pdf, epub, ... or png", for a word that names no format.
inline std::string FormatWordError() {
    std::string error = "--format must be ";
    constexpr size_t count = sizeof(kFormats) / sizeof(kFormats[0]);
    for (size_t index = 0; index < count; index++) {
        if (index > 0) error += index + 1 < count ? ", " : " or ";
        error += kFormats[index].word;
    }
    return error;
}

// "<output.pdf|.epub|...>": the output's place in a usage error.
inline std::string OutputForms() {
    std::string forms = "<output";
    for (const FormatSpec& spec : kFormats) {
        if (&spec != kFormats) forms += '|';
        forms += spec.extension;
    }
    forms += '>';
    return forms;
}

// The format an export to `output` writes: `asked` (--format), else the one its name gives, else
// the build's first. Unset, `error` said, when `asked` contradicts the name or the build lacks the
// format.
inline OutputFormat ResolveFormat(OutputFormat asked, RayoMd::File::PathView output, std::string& error) {
    const OutputFormat named = FormatOfPath(output);
    if (asked != OutputFormat::Unset && named != OutputFormat::Unset && named != asked) {
        error = std::string("--format=") + FormatWord(asked) + ", but the output is named " + FormatExtension(named) + ".";
        return OutputFormat::Unset;
    }
    const OutputFormat format = asked != OutputFormat::Unset ? asked : named != OutputFormat::Unset ? named : DefaultFormat();
    if (!FormatBuilt(format)) {
        error = std::string("this build has no ") + FormatName(format) + " output (built with RAYOMD_FORMATS=" +
            BuiltFormats() + ").";
        return OutputFormat::Unset;
    }
    return format;
}

// Why an export in `format` cannot be made with these options, of a `book` (--book,
// --follow-links) or of one file; nothing when it can.
inline const char* OptionConflict(OutputFormat format, TinyPdf::SlideSyntax slides, bool pdfua, bool book) {
    const bool deck = slides != TinyPdf::SlideSyntax::Auto && slides != TinyPdf::SlideSyntax::Off;
    if (deck && book) return "--slides takes one file, not a book.";
    if (deck && format != OutputFormat::Pdf && format != OutputFormat::Pptx && format != OutputFormat::Png) {
        return "--slides is for PDF, PPTX and PNG output.";
    }
    if (deck && pdfua) return "--pdfua cannot tag slides.";
    if (book && format == OutputFormat::Pptx) return "PPTX is written from one file, not a book.";
    return nullptr;
}

// The format of an export to `output` (empty for a folder's) of a `book` or one file into
// `options.format`, of a command line's options; false, `error` said, when the build lacks it or the
// options contradict it.
template <class Options>
bool SettleFormat(Options& options, RayoMd::File::PathView output, bool book, std::string& error) {
    options.format = ResolveFormat(options.format, output, error);
    if (options.format == OutputFormat::Unset) return false;
    const char* const conflict = OptionConflict(options.format, options.slides, options.pdfua, book);
    if (conflict != nullptr) error = conflict;
    return conflict == nullptr;
}

// Where --book's output stands in its arguments (from 2 on): the last path before the options, which
// begin at the first "--name" or at the style and margin words before it; below 3 without one after an
// input. `isOption` tells such words.
template <class Char, class IsOption>
int BookOutput(int argc, const Char* const* argv, const IsOption& isOption) {
    int end = 2;
    while (end < argc && !(argv[end][0] == '-' && argv[end][1] == '-')) end++;
    while (end > 2 && isOption(argv[end - 1])) end--;
    return end - 1;
}

// --dpi=N: 36 to 600.
constexpr char kDpiError[] = "--dpi must be 36 to 600";
inline bool ParseDpi(std::string_view text, int& dpi) {
    int value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9' || value > 600) return false;
        value = value * 10 + (c - '0');
    }
    if (value < 36 || value > 600) return false;
    dpi = value;
    return true;
}

// --image-dpi[=N]: 96 to 600, alone 150. False for no such option; a value out of range is 0.
constexpr char kImageDpiError[] = "--image-dpi must be 96 to 600, or stand alone for 150";
inline bool TakeImageDpi(std::string_view argument, int& dpi) {
    constexpr std::string_view kName = "--image-dpi";
    if (argument.substr(0, kName.size()) != kName) return false;
    if (argument.size() == kName.size()) dpi = 150;
    else if (argument[kName.size()] != '=') return false;
    else if (!ParseDpi(argument.substr(kName.size() + 1), dpi) || dpi < 96) dpi = 0;
    return true;
}

// --emoji[=color|text], in lower case, alone color. False for no such option; `error` for a value that is none, and in a build
// without it.
inline bool TakeEmoji(std::string_view argument, TinyPdf::EmojiStyle& emoji, const char*& error) {
    constexpr std::string_view kName = "--emoji";
    if (argument.substr(0, kName.size()) != kName) return false;
#if RAYOMD_EMOJI
    const std::string_view value = argument.substr(kName.size());
    if (value.empty() || value == "=color") emoji = TinyPdf::EmojiStyle::Color;
    else if (value == "=text") emoji = TinyPdf::EmojiStyle::Text;
    else error = "--emoji must be color or text, or stand alone for color";
#else
    (void)emoji;
    error = "this build has no --emoji (built with RAYOMD_EMOJI=OFF)";
#endif
    return true;
}

#if RAYOMD_FORMAT_PNG
// The pages of a PNG that no one writes (--bench, --doctor): the first kept in `first`, all counted.
class CountedPages final : public TinyPdf::PngPages {
public:
    explicit CountedPages(std::string& firstPage) : first(firstPage) {}
    bool Page(size_t index, size_t, const std::string& png) override {
        if (index == 0) first = png;
        bytes.fetch_add(png.size(), std::memory_order_relaxed);
        return true;
    }
    std::string& first;
    std::atomic<uint64_t> bytes{ 0 };
};
#endif

// The bytes of a build's output that are one string.
inline std::string& OwnBytes(std::string& output) { return output; }
inline std::string& OwnBytes(RayoMd::File::Pieces& output) { return output.bytes; }

// The build of `format` (resolved: ResolveFormat) of a document into `output`, one string or
// RayoMd::File::Pieces; `written`, when given, its size. A PNG's first page alone goes there, and `written`
// counts all of them: an export writes its pages as they come instead (PngFiles, output_files.h).
template <class Output>
TinyPdf::BuildResult BuildDocument(const std::string& markdown, const TinyPdf::PdfOptions& options,
    OutputFormat format, Output& output, uint64_t* written = nullptr) {
    TinyPdf::BuildResult result;
    switch (format) {
#if RAYOMD_FORMAT_PDF
    case OutputFormat::Pdf: result = TinyPdf::BuildPdf(markdown, options, output); break;
#endif
#if RAYOMD_FORMAT_EPUB
    case OutputFormat::Epub: result = TinyPdf::BuildEpub(markdown, options, output); break;
#endif
#if RAYOMD_FORMAT_DOCX
    case OutputFormat::Docx: result = TinyPdf::BuildDocx(markdown, options, output); break;
#endif
#if RAYOMD_FORMAT_PPTX
    case OutputFormat::Pptx: result = TinyPdf::BuildPptx(markdown, options, output); break;
#endif
#if RAYOMD_FORMAT_ODT
    case OutputFormat::Odt: result = TinyPdf::BuildOdt(markdown, options, output); break;
#endif
#if RAYOMD_FORMAT_HTML
    case OutputFormat::Html: result = TinyPdf::BuildHtml(markdown, options, output); break;
#endif
#if RAYOMD_FORMAT_PNG
    case OutputFormat::Png: {
        CountedPages pages(OwnBytes(output));
        result = TinyPdf::BuildPng(markdown, options, pages);
        if (written != nullptr) *written = pages.bytes.load(std::memory_order_relaxed);
        return result;
    }
#endif
    default: break;   // ResolveFormat gives a format the build has
    }
    if (written != nullptr) *written = OwnBytes(output).size();
    return result;
}

// The same of a book as one file. PPTX takes no book (OptionConflict), a PNG's pages go to PngFiles.
inline TinyPdf::BuildResult BuildBook(const TinyPdf::Book& book, const TinyPdf::PdfOptions& options, OutputFormat format,
    RayoMd::File::Pieces& output) {
    static_cast<void>(book);
    static_cast<void>(options);
    static_cast<void>(output);
    switch (format) {
#if RAYOMD_FORMAT_PDF
    case OutputFormat::Pdf: return TinyPdf::BuildBookPdf(book, options, output);
#endif
#if RAYOMD_FORMAT_EPUB
    case OutputFormat::Epub: return TinyPdf::BuildBookEpub(book, options, output);
#endif
#if RAYOMD_FORMAT_DOCX
    case OutputFormat::Docx: return TinyPdf::BuildBookDocx(book, options, output);
#endif
#if RAYOMD_FORMAT_ODT
    case OutputFormat::Odt: return TinyPdf::BuildBookOdt(book, options, output);
#endif
#if RAYOMD_FORMAT_HTML
    case OutputFormat::Html: return TinyPdf::BuildBookHtml(book, options, output);
#endif
    default: break;
    }
    return {};
}

// "PDF file", "EPUB file", ...: for write errors.
inline std::string OutputFileWord(OutputFormat format) {
    return std::string(FormatName(format)) + " file";
}

} // namespace RayoMd::Cli
