// SPDX-License-Identifier: Apache-2.0

#pragma once

// The output formats of both command lines: which a build compiled in (RAYOMD_FORMATS), the
// extension and name of each, and which one an export writes (docs/development/native_epub.md):
// --format, else an output named .pdf or .epub, else the build's first format.

#include "rayomd/tiny_pdf.h"
#include "../common/path.h"

#include <cstdint>
#include <string>
#include <string_view>

#ifndef RAYOMD_FORMAT_PDF
#define RAYOMD_FORMAT_PDF 1
#endif
#ifndef RAYOMD_FORMAT_EPUB
#define RAYOMD_FORMAT_EPUB 1
#endif

namespace RayoMd::Cli {

enum class OutputFormat : uint8_t { Unset, Pdf, Epub };

inline const char* FormatExtension(OutputFormat format) {
    return format == OutputFormat::Epub ? ".epub" : ".pdf";
}

inline const char* FormatName(OutputFormat format) {
    return format == OutputFormat::Epub ? "EPUB" : "PDF";
}

// The format a file's extension names, in any letter case; Unset for any other.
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
    if (is(".pdf")) return OutputFormat::Pdf;
    if (is(".epub")) return OutputFormat::Epub;
    return OutputFormat::Unset;
}

inline bool FormatBuilt(OutputFormat format) {
    return format == OutputFormat::Pdf ? RAYOMD_FORMAT_PDF != 0 : format == OutputFormat::Epub && RAYOMD_FORMAT_EPUB != 0;
}

// The build's first format: PDF where it has it.
inline OutputFormat DefaultFormat() {
    return RAYOMD_FORMAT_PDF ? OutputFormat::Pdf : OutputFormat::Epub;
}

// "pdf,epub": the formats the build has (--doctor).
inline const char* BuiltFormats() {
    return RAYOMD_FORMAT_PDF && RAYOMD_FORMAT_EPUB ? "pdf,epub" : RAYOMD_FORMAT_PDF ? "pdf" : "epub";
}

// The format an export to `output` writes: `asked` (--format), else the one its name gives, else
// the build's first. Unset, `error` said, when `asked` contradicts the name or the build lacks the
// format.
inline OutputFormat ResolveFormat(OutputFormat asked, RayoMd::File::PathView output, std::string& error) {
    const OutputFormat named = FormatOfPath(output);
    if (asked != OutputFormat::Unset && named != OutputFormat::Unset && named != asked) {
        error = std::string("--format=") + (asked == OutputFormat::Epub ? "epub" : "pdf") + ", but the output is named " +
            FormatExtension(named) + ".";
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

// The build of `format` (resolved: ResolveFormat) of a document, and of a book.
inline TinyPdf::BuildResult BuildDocument(const std::string& markdown, const TinyPdf::PdfOptions& options,
    OutputFormat format, std::string& bytes) {
#if RAYOMD_FORMAT_PDF && RAYOMD_FORMAT_EPUB
    return format == OutputFormat::Epub ? TinyPdf::BuildEpub(markdown, options, bytes) : TinyPdf::BuildPdf(markdown, options, bytes);
#elif RAYOMD_FORMAT_PDF
    static_cast<void>(format);
    return TinyPdf::BuildPdf(markdown, options, bytes);
#else
    static_cast<void>(format);
    return TinyPdf::BuildEpub(markdown, options, bytes);
#endif
}

inline TinyPdf::BuildResult BuildBook(const TinyPdf::Book& book, const TinyPdf::PdfOptions& options, OutputFormat format,
    std::string& bytes) {
#if RAYOMD_FORMAT_PDF && RAYOMD_FORMAT_EPUB
    return format == OutputFormat::Epub ? TinyPdf::BuildBookEpub(book, options, bytes) : TinyPdf::BuildBookPdf(book, options, bytes);
#elif RAYOMD_FORMAT_PDF
    static_cast<void>(format);
    return TinyPdf::BuildBookPdf(book, options, bytes);
#else
    static_cast<void>(format);
    return TinyPdf::BuildBookEpub(book, options, bytes);
#endif
}

// "PDF file" or "EPUB file", for write errors.
inline std::string OutputFileWord(OutputFormat format) {
    return std::string(FormatName(format)) + " file";
}

} // namespace RayoMd::Cli
