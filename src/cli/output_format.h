// SPDX-License-Identifier: Apache-2.0

#pragma once

// The output formats of both command lines: which a build compiled in (RAYOMD_FORMATS), the
// extension and name of each, and which one an export writes (docs/development/native_epub.md,
// native_docx.md): --format, else an output named .pdf, .epub or .docx, else the build's first
// format.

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
#ifndef RAYOMD_FORMAT_DOCX
#define RAYOMD_FORMAT_DOCX 1
#endif

namespace RayoMd::Cli {

enum class OutputFormat : uint8_t { Unset, Pdf, Epub, Docx };

inline const char* FormatExtension(OutputFormat format) {
    return format == OutputFormat::Epub ? ".epub" : format == OutputFormat::Docx ? ".docx" : ".pdf";
}

inline const char* FormatName(OutputFormat format) {
    return format == OutputFormat::Epub ? "EPUB" : format == OutputFormat::Docx ? "DOCX" : "PDF";
}

// The word --format takes for it: "pdf", "epub" or "docx".
inline const char* FormatWord(OutputFormat format) {
    return format == OutputFormat::Epub ? "epub" : format == OutputFormat::Docx ? "docx" : "pdf";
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
    if (is(".docx")) return OutputFormat::Docx;
    return OutputFormat::Unset;
}

inline bool FormatBuilt(OutputFormat format) {
    switch (format) {
    case OutputFormat::Pdf: return RAYOMD_FORMAT_PDF != 0;
    case OutputFormat::Epub: return RAYOMD_FORMAT_EPUB != 0;
    case OutputFormat::Docx: return RAYOMD_FORMAT_DOCX != 0;
    case OutputFormat::Unset: break;
    }
    return false;
}

// The build's first format: PDF where it has it, else EPUB, else DOCX.
inline OutputFormat DefaultFormat() {
    return RAYOMD_FORMAT_PDF ? OutputFormat::Pdf : RAYOMD_FORMAT_EPUB ? OutputFormat::Epub : OutputFormat::Docx;
}

// "pdf,epub,docx": the formats the build has (--doctor).
inline std::string BuiltFormats() {
    std::string formats;
    for (const OutputFormat format : { OutputFormat::Pdf, OutputFormat::Epub, OutputFormat::Docx }) {
        if (!FormatBuilt(format)) continue;
        if (!formats.empty()) formats += ',';
        formats += FormatWord(format);
    }
    return formats;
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

// The build of `format` (resolved: ResolveFormat) of a document, and of a book.
inline TinyPdf::BuildResult BuildDocument(const std::string& markdown, const TinyPdf::PdfOptions& options,
    OutputFormat format, std::string& bytes) {
#if RAYOMD_FORMAT_EPUB
    if (format == OutputFormat::Epub) return TinyPdf::BuildEpub(markdown, options, bytes);
#endif
#if RAYOMD_FORMAT_DOCX
    if (format == OutputFormat::Docx) return TinyPdf::BuildDocx(markdown, options, bytes);
#endif
#if RAYOMD_FORMAT_PDF
    return TinyPdf::BuildPdf(markdown, options, bytes);
#elif RAYOMD_FORMAT_EPUB
    static_cast<void>(format);
    return TinyPdf::BuildEpub(markdown, options, bytes);
#else
    static_cast<void>(format);
    return TinyPdf::BuildDocx(markdown, options, bytes);
#endif
}

inline TinyPdf::BuildResult BuildBook(const TinyPdf::Book& book, const TinyPdf::PdfOptions& options, OutputFormat format,
    std::string& bytes) {
#if RAYOMD_FORMAT_EPUB
    if (format == OutputFormat::Epub) return TinyPdf::BuildBookEpub(book, options, bytes);
#endif
#if RAYOMD_FORMAT_DOCX
    if (format == OutputFormat::Docx) return TinyPdf::BuildBookDocx(book, options, bytes);
#endif
#if RAYOMD_FORMAT_PDF
    return TinyPdf::BuildBookPdf(book, options, bytes);
#elif RAYOMD_FORMAT_EPUB
    static_cast<void>(format);
    return TinyPdf::BuildBookEpub(book, options, bytes);
#else
    static_cast<void>(format);
    return TinyPdf::BuildBookDocx(book, options, bytes);
#endif
}

// "PDF file", "EPUB file" or "DOCX file", for write errors.
inline std::string OutputFileWord(OutputFormat format) {
    return std::string(FormatName(format)) + " file";
}

} // namespace RayoMd::Cli
