// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string_view>

namespace TinyPdf::Internal {

// What tells an output from others: 128 bits of a hash of `body`, as 32 uppercase hex digits. A PDF's
// trailer has that of the file's body as its /ID, an EPUB's dc:identifier is made of its source's.
void FileIdentifier(std::string_view body, char (&hex)[32]);

} // namespace TinyPdf::Internal
