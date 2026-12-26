// SPDX-License-Identifier: Apache-2.0

#pragma once

// EPUB 3.3 output (docs/development/native_epub.md): the same parse the PDF renderers draw,
// written as XHTML chapters, a package document, navigation, a style sheet and media, without
// any PDF layout. BuildEpub and BuildBookEpub (rayomd/tiny_pdf.h) zip what these give.

#include "rayomd/tiny_pdf.h"
#include "export_shared.h"

#include <vector>

namespace TinyPdf::Internal {

// Every entry of the EPUB in container order (mimetype first, stored): BuildEpub zips them (ZipPackage).
// Uncompressed for the tests and the fuzz target; its chapters and media packed as they come with `ahead`.
BuildResult BuildEpubEntries(const std::string& markdown, const PdfOptions& options, std::vector<PackageEntry>& entries,
    PackAhead* ahead = nullptr, EntriesFor use = EntriesFor::Reading);
BuildResult BuildBookEpubEntries(const Book& book, const PdfOptions& options, std::vector<PackageEntry>& entries,
    PackAhead* ahead = nullptr, EntriesFor use = EntriesFor::Reading);

// A top-level block of the Markdown (of a list, each item) and its markup in an EPUB.
struct EpubBlock {
    uint32_t line = 0;      // its lines: [line, line + lines), counted from 0
    uint32_t lines = 0;
    uint32_t entry = 0;     // the chapter: an index of the entries
    size_t begin = 0;       // its markup: bytes [begin, end) of that entry
    size_t end = 0;
};

// BuildEpubEntries, with where the chapters' markup comes from in the Markdown, in document order, for
// a viewer that keeps an editor and the EPUB together (rayomd-gui). Its formulas are their <svg> elements
// without the drawing, label and size alone. Only the engine library has it.
BuildResult BuildEpubEntriesWithSource(const std::string& markdown, const PdfOptions& options,
    std::vector<PackageEntry>& entries, std::vector<EpubBlock>& blocks);

} // namespace TinyPdf::Internal
