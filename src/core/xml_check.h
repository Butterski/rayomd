// SPDX-License-Identifier: Apache-2.0

#pragma once

// Whether text is well-formed XML 1.0, as far as the documents RayoMD writes and stores need: an
// optional declaration, comments, processing instructions and CDATA sections, a DOCTYPE without
// an internal subset, one root element, matching tags at most 256 deep, quoted attribute values
// without '<', each attribute name once in an element (at most 64), only the five predefined and
// numeric character references, no "]]>" in text, valid UTF-8 without the characters XML
// forbids. Linear in the input; at most 32 MiB. Built at -Os.

#include <string_view>

namespace TinyPdf::Internal {

// `rootIsSvg`, when given, tells whether the root element is SVG's <svg> (its local name "svg" in
// the namespace http://www.w3.org/2000/svg).
bool XmlWellFormed(std::string_view xml, bool* rootIsSvg = nullptr);

} // namespace TinyPdf::Internal
