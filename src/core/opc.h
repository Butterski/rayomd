// SPDX-License-Identifier: Apache-2.0

#pragma once

// What the Office packages share (DOCX: docx.cpp, PPTX: pptx.cpp), the Open Packaging
// Conventions' parts: relationships, the package's own, the document's properties. Built at -Os.

#include "front_matter.h"
#include "xml_text.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace TinyPdf::Internal {

constexpr char kXmlHead[] = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
constexpr char kRelationshipTypes[] = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/";
constexpr char kRelationshipsStart[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";

// The relationships of a part (a document's, its notes', a slide's): ids "rId1", "rId2", ... in
// the order they were asked for, a link target or a media file once each.
struct Relationships {
    std::string xml;   // the <Relationship/> elements
    uint32_t count = 0;

    // The number of the id to the external address `url`.
    uint32_t Link(std::string_view url);
    // The one Link gave it, 0 for none so far.
    uint32_t LinkGiven(const std::string& url) const {
        const auto known = links_.find(url);
        return known != links_.end() ? known->second : 0;
    }
    // To media file `index`, "imageN.ext" (N from 1) in `folder` ("media/", "../media/").
    uint32_t Media(uint32_t index, const char* folder, const char* extension);
    // To another part, new each time: `type` the last word of its relationship type.
    uint32_t Part(const char* type, std::string_view target);

private:
    std::unordered_map<std::string, uint32_t> links_;
    std::unordered_map<uint32_t, uint32_t> media_;
    std::string key_;   // Link's look-up key, its room kept
};

// "imageN.ext": the name of media file `index` (from 0) of a package.
void AppendMediaName(std::string& out, uint32_t index, const char* extension);

// The <a:blip> of the picture under relationship rId`relationship`; with `svg` (0 for none) its
// extension naming the SVG under rId`svg`, which Office draws instead (MS-ODRAWXML, CT_SVGBlip).
void AppendBlip(std::string& s, uint32_t relationship, uint32_t svg);

// A <Relationship/> of a type of the Office vocabulary under an id of its own ("rIdStyles").
void AppendRelationship(std::string& s, const char* id, const char* type, const char* target);
// A part's relationships file of its <Relationship/> elements.
std::string RelationshipsPart(const std::string& xml);
// _rels/.rels: the package's main part (`mainPart`, "word/document.xml") and its properties.
std::string PackageRelationships(const char* mainPart);

// The start of docProps/core.xml and docProps/app.xml, alike in every package (PackageEntry::head).
constexpr char kCoreStart[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
    "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:dcterms=\"http://purl.org/dc/terms/\" "
    "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">";
constexpr char kAppStart[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\"><Application>RayoMD ";

// docProps/core.xml: what the front matter says, as the PDF's /Info has it; `date`, the package's
// (PackageDate), as its dates.
std::string CoreProperties(const DocumentMetadata& front, const std::string& title, const std::string& date);
// docProps/app.xml: the application that wrote the package.
std::string AppProperties();

} // namespace TinyPdf::Internal
