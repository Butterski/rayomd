// SPDX-License-Identifier: Apache-2.0

#pragma once

// EPUB 3.3 output (docs/development/native_epub.md): the same parse the PDF renderers draw,
// written as XHTML chapters, a package document, navigation, a style sheet and media, without
// any PDF layout. BuildEpub and BuildBookEpub (rayomd/tiny_pdf.h) zip what these give.

#include "rayomd/tiny_pdf.h"

#include <string>
#include <vector>

namespace TinyPdf::Internal {

struct EpubEntry {
    std::string name;
    std::string data;
    bool deflate = true;   // false: stored (mimetype, and images and fonts, which are compressed)
    bool shared = false;   // the same in every EPUB of these options: deflated once a thread
};

// Every entry of the EPUB in container order (mimetype first), uncompressed: BuildEpub zips them;
// the tests and the fuzz target read them.
BuildResult BuildEpubEntries(const std::string& markdown, const PdfOptions& options, std::vector<EpubEntry>& entries);
BuildResult BuildBookEpubEntries(const Book& book, const PdfOptions& options, std::vector<EpubEntry>& entries);

} // namespace TinyPdf::Internal
