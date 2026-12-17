// SPDX-License-Identifier: Apache-2.0

#pragma once

// What a document's YAML front matter says about it: the PDF's /Info and /Lang, a theme's
// {date}, and an EPUB's metadata. Kept apart from the PDF engine so that every output format reads
// it the same way.

#include <string>
#include <string_view>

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
};

DocumentMetadata FrontMatterMetadata(std::string_view markdown);

// Whether `tag` is a well-formed language tag (RFC 5646's Language-Tag: a language with its
// extended language, script, region, variant, extension and private use subtags; a private use
// tag; or one of the irregular grandfathered tags), as PDF's /Lang, xml:lang and dc:language
// take it.
bool IsLanguageTag(std::string_view tag);

} // namespace TinyPdf::Internal
