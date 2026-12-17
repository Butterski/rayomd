// SPDX-License-Identifier: Apache-2.0

#pragma once

// Whether text is XML an EPUB may hold: well-formed XML 1.0 with namespaces, as far as the
// documents RayoMD writes and stores need. An optional declaration (version 1.0, UTF-8), comments,
// processing instructions and CDATA sections; a DOCTYPE with a qualified name and no internal
// subset, whose only external identifier may be SVG 1.1's (EPUB allows no other); one root
// element, matching tags at most 256 deep; ASCII names (letters, digits, '_', '-', '.', ':'; the
// expat of many reading systems refuses much of XML 1.0's fifth edition), qualified names of two
// NCNames with a bound prefix (at most 64 namespace declarations in scope, none undeclaring a
// prefix, none whose value holds a reference or a tab, CR or LF, which are compared as written);
// quoted attribute values without '<', each attribute once in an element by its name and by its
// namespace and local name (at most 64); only the five predefined and numeric character
// references; no "]]>" in text; valid UTF-8 without the characters XML forbids. At most 32 MiB.
// Built at -Os.

#include <string_view>

namespace TinyPdf::Internal {

// `rootIsSvg`, when given, tells whether the root element is SVG's <svg> (its local name "svg" in
// the namespace http://www.w3.org/2000/svg).
bool XmlWellFormed(std::string_view xml, bool* rootIsSvg = nullptr);

} // namespace TinyPdf::Internal
