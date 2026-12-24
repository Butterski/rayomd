// SPDX-License-Identifier: Apache-2.0

#pragma once

// What a document's YAML front matter says about it: the PDF's /Info and /Lang, a theme's
// {date}, and an EPUB's metadata. Kept apart from the PDF engine so that every output format reads
// it the same way.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal {

// What the YAML front matter, which the parser skips, says about the document. Read are scalars
// on the key's line, plain (without a comment) or quoted, and lists, in brackets or as "- " lines
// under the key; block scalars ("|", ">") and maps are not. Several authors are joined with "; "
// and keywords with ", ", as Pandoc's PDF metadata has them, and the subject falls back to the
// description. All empty without a front matter.
struct DocumentMetadata {
    std::string title;
    std::string author;
    std::string subject;
    std::string keywords;
    std::string lang;   // a well-formed language tag, such as en-US
    std::string date;   // as written, for a theme's {date}
    std::string dir;    // the way of its text, "ltr" or "rtl" (WayOf in text_way.h)
};

DocumentMetadata FrontMatterMetadata(std::string_view markdown);

// Whether `tag` is a well-formed language tag (RFC 5646's Language-Tag: a language with its
// extended language, script, region, variant, extension and private use subtags; a private use
// tag; or one of the irregular grandfathered tags), as PDF's /Lang, xml:lang and dc:language
// take it.
bool IsLanguageTag(std::string_view tag);

// An entry of a YAML map (YamlEntries): `key`, of the map under `parent` or, without one, of the
// outer map, and its value; `list`: the items of a list, joined by ", ".
struct YamlEntry {
    std::string parent;
    std::string key;
    std::string value;
    bool list = false;
};

// The entries of `yaml`, the lines of a slide deck's front matter or of a comment's directives
// (deck.h), in their order, at most kMaxYamlEntries: plain and quoted scalars, block scalars (| with
// its lines, > folded), lists in brackets or as "- " lines, and maps one level down, whose key has an
// entry of its own before theirs. Other lines are passed over. With `loose` a value that begins with
// '#' is kept, as Marp takes a colour, not read as a comment.
constexpr size_t kMaxYamlEntries = 4096;
std::vector<YamlEntry> YamlEntries(std::string_view yaml, bool loose);

} // namespace TinyPdf::Internal
