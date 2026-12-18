// SPDX-License-Identifier: Apache-2.0

#pragma once

// DOCX output (docs/development/native_docx.md): the same parse the PDF renderers draw, written as
// WordprocessingML in named styles, with lists, notes, links, pictures and a table of contents,
// without any PDF layout. BuildDocx and BuildBookDocx (rayomd/tiny_pdf.h) zip what these give.

#include "rayomd/tiny_pdf.h"
#include "export_shared.h"

#include <vector>

namespace TinyPdf::Internal {

// Every part of the DOCX in package order ([Content_Types].xml first), uncompressed: BuildDocx
// zips them (ZipPackage); the tests and the fuzz target read them.
BuildResult BuildDocxEntries(const std::string& markdown, const PdfOptions& options, std::vector<PackageEntry>& entries);
BuildResult BuildBookDocxEntries(const Book& book, const PdfOptions& options, std::vector<PackageEntry>& entries);

} // namespace TinyPdf::Internal
