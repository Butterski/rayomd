// SPDX-License-Identifier: Apache-2.0

#pragma once

// The bytes of PDF files whose pages this process's builds show, for the builds after them: a preview that is built at every
// key, --serve, a batch. By the key of an image and the stamp of its file, as decoded images are kept (ImageRegistry), so a
// file that changed is read anew. The bytes alone: each build opens the file and pays for what reading it takes, and its PDF
// is the one it makes of a file just read. Built at -Os.

#include "../common/file_io.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace TinyPdf::Internal {

using PdfBytes = std::shared_ptr<const std::vector<uint8_t>>;

// Whether any file was kept so far: until then nobody asks for one.
bool HasKeptPdfs();
// Null when `key` is not kept, or its file has changed.
PdfBytes KeptPdf(const std::string& key, const RayoMd::File::Stamp& stamp);
// Read from a file that was settled (vault.h's IsSettled). At most 64 MiB of files together, the longest unused out first; none
// under 64 KiB, which is read as fast, but from a URL, which has no stamp.
void KeepPdf(const std::string& key, const RayoMd::File::Stamp& stamp, const PdfBytes& bytes);

} // namespace TinyPdf::Internal
