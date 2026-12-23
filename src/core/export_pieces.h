// SPDX-License-Identifier: Apache-2.0

#pragma once

// The builds of include/rayomd/tiny_pdf.h that end in a file, as the command lines call them: the same bytes in
// pieces (RayoMd::File::Pieces), written without being put together. The public functions give one string.

#include "rayomd/tiny_pdf.h"
#include "../common/file_pieces.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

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

// A file of a site: its bytes, or with `keepFiles` the image file that has them.
struct SiteFile : OutputFile {
    SiteFile(OutputFile&& made, std::shared_ptr<const RayoMd::File::KeptFile> kept) : OutputFile(std::move(made)), file(std::move(kept)) {}

    std::shared_ptr<const RayoMd::File::KeptFile> file;

    uint64_t Size() const { return file ? file->identity.size : bytes.size(); }
};
BuildResult BuildBookSite(const Book& book, const PdfOptions& options, std::vector<SiteFile>& files, bool keepFiles);

} // namespace TinyPdf
