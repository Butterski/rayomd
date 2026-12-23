// SPDX-License-Identifier: Apache-2.0

#include "opc.h"

#ifndef RAYOMD_VERSION
#define RAYOMD_VERSION "0.0.0"
#endif

namespace TinyPdf::Internal {
namespace {

// "<Relationship Id="rIdN" Type="...`type`" Target="".
void Begin(std::string& xml, uint32_t id, const char* type) {
    XmlTail w(xml);
    w.Lit("<Relationship Id=\"rId");
    w.Unsigned(id);
    w.Lit("\" Type=\"");
    w.Lit(kRelationshipTypes);
    w.Bytes(type);
    w.Lit("\" Target=\"");
}

} // namespace

uint32_t Relationships::Link(std::string_view url) {
    key_.assign(url.data(), url.size());   // a look-up copies the URL into kept room, not a new string
    const auto found = links_.find(key_);
    if (found != links_.end()) return found->second;
    const uint32_t id = ++count;
    links_.emplace(key_, id);
    Begin(xml, id, "hyperlink");
    AppendExternalUrl(xml, url);
    Lit(xml, "\" TargetMode=\"External\"/>");
    return id;
}

uint32_t Relationships::Media(uint32_t index, const char* folder, const char* extension) {
    const auto found = media_.find(index);
    if (found != media_.end()) return found->second;
    const uint32_t id = ++count;
    media_.emplace(index, id);
    Begin(xml, id, "image");
    xml += folder;
    AppendMediaName(xml, index, extension);
    Lit(xml, "\"/>");
    return id;
}

uint32_t Relationships::Part(const char* type, std::string_view target) {
    const uint32_t id = ++count;
    Begin(xml, id, type);
    xml.append(target.data(), target.size());
    Lit(xml, "\"/>");
    return id;
}

void AppendMediaName(std::string& out, uint32_t index, const char* extension) {
    Lit(out, "image");
    AppendUnsigned(out, static_cast<uint64_t>(index) + 1);
    out += '.';
    out += extension;
}

void AppendBlip(std::string& s, uint32_t relationship, uint32_t svg) {
    Lit(s, "<a:blip r:embed=\"rId");
    AppendUnsigned(s, relationship);
    if (svg == 0) {
        Lit(s, "\"/>");
        return;
    }
    Lit(s, "\"><a:extLst><a:ext uri=\"{96DAC541-7B7A-43D3-8B79-37D633B846F1}\"><asvg:svgBlip "
           "xmlns:asvg=\"http://schemas.microsoft.com/office/drawing/2016/SVG/main\" r:embed=\"rId");
    AppendUnsigned(s, svg);
    Lit(s, "\"/></a:ext></a:extLst></a:blip>");
}

void AppendRelationship(std::string& s, const char* id, const char* type, const char* target) {
    Lit(s, "<Relationship Id=\"");
    s += id;
    Lit(s, "\" Type=\"");
    s += kRelationshipTypes;
    s += type;
    Lit(s, "\" Target=\"");
    s += target;
    Lit(s, "\"/>");
}

std::string RelationshipsPart(const std::string& xml) {
    std::string s = kRelationshipsStart;
    s += xml;
    Lit(s, "</Relationships>");
    return s;
}

PackageEntry PackageRelationships(KnownPart known, const char* mainPart, bool whole) {
    PartWriter part("_rels/.rels", whole);
    std::string& s = part.Text();
    part.KnownEnd(known, [&] {
        s += kRelationshipsStart;
        AppendRelationship(s, "rId1", "officeDocument", mainPart);
        Lit(s, "<Relationship Id=\"rId2\" "
               "Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" "
               "Target=\"docProps/core.xml\"/>");
        AppendRelationship(s, "rId3", "extended-properties", "docProps/app.xml");
        Lit(s, "</Relationships>");
    });
    return part.Take();
}

PackageEntry CoreProperties(const DocumentMetadata& front, const std::string& title, const std::string& date, bool whole) {
    PartWriter part("docProps/core.xml", whole);
    std::string& s = part.Text();
    part.Known(KnownPart::PackageCore, [&] {
        s += "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
             "<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
             "xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:dcterms=\"http://purl.org/dc/terms/\" "
             "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">";
    });
    const auto element = [&s](const char* open, const std::string& text, const char* close) {
        if (!HasText(text)) return;
        s += open;
        AppendXmlText(s, text);
        s += close;
    };
    element("<dc:title>", title, "</dc:title>");
    element("<dc:subject>", front.subject, "</dc:subject>");
    element("<dc:creator>", front.author, "</dc:creator>");
    element("<cp:keywords>", front.keywords, "</cp:keywords>");
    element("<dc:language>", front.lang, "</dc:language>");
    const auto dates = [&] {
        Lit(s, "<dcterms:created xsi:type=\"dcterms:W3CDTF\">");
        s += date;
        Lit(s, "</dcterms:created><dcterms:modified xsi:type=\"dcterms:W3CDTF\">");
        s += date;
        Lit(s, "</dcterms:modified></cp:coreProperties>");
    };
    if (date == kNoDate) part.KnownEnd(KnownPart::PackageCoreDates, dates);
    else dates();
    return part.Take();
}

PackageEntry AppProperties(bool whole) {
    PartWriter part("docProps/app.xml", whole);
    part.Known(KnownPart::PackageApp, [&] {
        part.Text() += "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                     "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\"><Application>RayoMD ";
    });
    Lit(part.Text(), RAYOMD_VERSION "</Application></Properties>");
    return part.Take();
}

} // namespace TinyPdf::Internal
