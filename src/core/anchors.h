// SPDX-License-Identifier: Apache-2.0

#pragma once

// The anchors GitHub gives headings, which "#fragment" links name, for every output format.

#include <string>
#include <string_view>

namespace TinyPdf::Internal {

// The anchor GitHub gives a heading, so that "[see](#getting-started)" reaches "## Getting
// Started": lower case, a space as '-', and no punctuation, signs or emoji. `text` is UTF-8;
// bytes that are not are dropped.
std::string HeadingSlug(std::string_view text);

// `text` (UTF-8) in the lower case HeadingSlug gives letters, nothing dropped: file names that differ
// in letter case alone are one file on Windows and macOS.
std::string LowerCase(std::string_view text);

// `text` with its %XX escapes decoded, as a browser reads the fragment of a link.
std::string PercentDecoded(std::string_view text);

} // namespace TinyPdf::Internal
