// SPDX-License-Identifier: Apache-2.0

#pragma once

// ODT output (docs/development/native_odt.md): the same parse the PDF renderers draw, written as
// OpenDocument 1.3 text in named styles, with lists, notes, links, pictures, formulas as embedded
// MathML and a table of contents, without any PDF layout. BuildOdt and BuildBookOdt
// (rayomd/tiny_pdf.h) zip what these give.

#include "rayomd/tiny_pdf.h"
#include "export_shared.h"

#include <vector>

namespace TinyPdf::Internal {

// Every file of the ODT in package order (mimetype first), uncompressed: BuildOdt zips them
// (ZipPackage); the tests and the fuzz target read them.
BuildResult BuildOdtEntries(const std::string& markdown, const PdfOptions& options, std::vector<PackageEntry>& entries);
BuildResult BuildBookOdtEntries(const Book& book, const PdfOptions& options, std::vector<PackageEntry>& entries);

} // namespace TinyPdf::Internal
