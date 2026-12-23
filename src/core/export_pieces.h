// SPDX-License-Identifier: Apache-2.0

#pragma once

// The builds of include/rayomd/tiny_pdf.h that end in a file, as the command lines call them: the same bytes in
// pieces (RayoMd::File::Pieces), written without being put together. The public functions give one string.

#include "rayomd/tiny_pdf.h"
#include "../common/file_pieces.h"

#include <string>

namespace TinyPdf {

BuildResult BuildPdf(const std::string& markdown, const PdfOptions& options, RayoMd::File::Pieces& output);
BuildResult BuildBookPdf(const Book& book, const PdfOptions& options, RayoMd::File::Pieces& output);
BuildResult BuildEpub(const std::string& markdown, const PdfOptions& options, RayoMd::File::Pieces& output);
BuildResult BuildBookEpub(const Book& book, const PdfOptions& options, RayoMd::File::Pieces& output);
BuildResult BuildDocx(const std::string& markdown, const PdfOptions& options, RayoMd::File::Pieces& output);
BuildResult BuildBookDocx(const Book& book, const PdfOptions& options, RayoMd::File::Pieces& output);
BuildResult BuildPptx(const std::string& markdown, const PdfOptions& options, RayoMd::File::Pieces& output);
BuildResult BuildOdt(const std::string& markdown, const PdfOptions& options, RayoMd::File::Pieces& output);
BuildResult BuildBookOdt(const Book& book, const PdfOptions& options, RayoMd::File::Pieces& output);
BuildResult BuildHtml(const std::string& markdown, const PdfOptions& options, RayoMd::File::Pieces& output);
BuildResult BuildBookHtml(const Book& book, const PdfOptions& options, RayoMd::File::Pieces& output);

} // namespace TinyPdf
