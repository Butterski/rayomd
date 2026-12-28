// SPDX-License-Identifier: Apache-2.0

#include "pdfa.h"

#include "rayomd_pdf_source.h"
#include "../common/text_utils.h"

#include <array>
#include <cstdint>
#include <cstring>

namespace TinyPdf::Internal {
namespace {

// sRGB as an ICC v4.2 display profile: D50 white, the IEC 61966-2-1 primaries adapted to D50
// (columns balanced to sum to the encoded white), a Bradford D65-to-D50 matrix and the sRGB
// curve as one shared parametric curve. Big-endian words; its profile ID is the MD5 of the
// profile as ICC.1 specifies. SHA-256 7e0e480dcef2bf947b70ee612fc51de4e26aae67f6b30aa79cc35529783cb568.
constexpr uint32_t kSrgbWords[120] = {
    0x000001e0, 0x00000000, 0x04200000, 0x6d6e7472, 0x52474220, 0x58595a20, 0x07ea0001, 0x00010000,
    0x00000000, 0x61637370, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x00000000, 0x0000f6d6, 0x00010000, 0x0000d32d, 0x00000000, 0xd7022a23, 0xc8617081, 0x733474da,
    0xcc7da7e2, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
    0x0000000a, 0x64657363, 0x000000fc, 0x00000024, 0x63707274, 0x00000120, 0x00000022, 0x77747074,
    0x00000144, 0x00000014, 0x63686164, 0x00000158, 0x0000002c, 0x7258595a, 0x00000184, 0x00000014,
    0x6758595a, 0x00000198, 0x00000014, 0x6258595a, 0x000001ac, 0x00000014, 0x72545243, 0x000001c0,
    0x00000020, 0x67545243, 0x000001c0, 0x00000020, 0x62545243, 0x000001c0, 0x00000020, 0x6d6c7563,
    0x00000000, 0x00000001, 0x0000000c, 0x656e5553, 0x00000008, 0x0000001c, 0x00730052, 0x00470042,
    0x6d6c7563, 0x00000000, 0x00000001, 0x0000000c, 0x656e5553, 0x00000006, 0x0000001c, 0x00430043,
    0x00300000, 0x58595a20, 0x00000000, 0x0000f6d6, 0x00010000, 0x0000d32d, 0x73663332, 0x00000000,
    0x00010c40, 0x000005dd, 0xfffff326, 0x00000791, 0x0000fd92, 0xfffffba1, 0xfffffda2, 0x000003dc,
    0x0000c071, 0x58595a20, 0x00000000, 0x00006fa0, 0x000038f2, 0x0000038f, 0x58595a20, 0x00000000,
    0x00006296, 0x0000b789, 0x000018da, 0x58595a20, 0x00000000, 0x000024a0, 0x00000f85, 0x0000b6c4,
    0x70617261, 0x00000000, 0x00030000, 0x00026666, 0x0000f2a7, 0x00000d59, 0x000013d0, 0x00000a5b,
};

constexpr std::array<char, 480> MakeSrgbProfile() {
    std::array<char, 480> bytes{};
    for (size_t word = 0; word < 120; word++) {
        for (size_t byte = 0; byte < 4; byte++) bytes[word * 4 + byte] = (char)((kSrgbWords[word] >> (24 - byte * 8)) & 0xFF);
    }
    return bytes;
}
constexpr std::array<char, 480> kSrgbProfile = MakeSrgbProfile();

constexpr size_t kMaxTextXmlBytes = 2048;

// What a character of PdfaText takes in XML: a reference for the five special ones.
size_t XmlBytes(uint32_t codePoint, size_t utf8Bytes) {
    switch (codePoint) {
    case '&': return 5;
    case '<': case '>': return 4;
    case '"': case '\'': return 6;
    default: return utf8Bytes;
    }
}

// PdfaText or RayoMD's own text in XML, with the special characters as references.
void AppendXml(std::string& out, std::string_view text) {
    for (const char ch : text) {
        switch (ch) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out += ch;
        }
    }
}

// One property of the reversible profile in the extension schema.
void AppendSchemaProperty(std::string& out, const char* name, const char* type, const char* description) {
    out += "<rdf:li rdf:parseType=\"Resource\"><pdfaProperty:name>";
    out += name;
    out += "</pdfaProperty:name><pdfaProperty:valueType>";
    out += type;
    out += "</pdfaProperty:valueType><pdfaProperty:category>internal</pdfaProperty:category><pdfaProperty:description>";
    out += description;
    out += "</pdfaProperty:description></rdf:li>";
}

} // namespace

std::string_view SrgbIccProfile() {
    return std::string_view(kSrgbProfile.data(), kSrgbProfile.size());
}

std::string PdfaText(std::string_view utf8) {
    std::string out;
    size_t xmlBytes = 0;
    for (size_t at = 0; at < utf8.size();) {
        uint32_t codePoint = (unsigned char)utf8[at];
        size_t length = 1;
        if (codePoint >= 0x80 && !RayoMd::Text::DecodeUtf8(utf8, at, codePoint, length)) {
            at++;   // a byte of no well-formed sequence
            continue;
        }
        // Controls, which an Info string drops, and what XML 1.0 has no character for.
        if (codePoint >= 0x20 && codePoint != 0x7F && codePoint != 0xFFFE && codePoint != 0xFFFF) {
            const size_t cost = XmlBytes(codePoint, length);
            if (xmlBytes + cost > kMaxTextXmlBytes) break;
            xmlBytes += cost;
            out.append(utf8.data() + at, length);
        }
        at += length;
    }
    return out;
}

std::string PdfaXmpMetadata(const PdfaMetadata& metadata) {
    std::string out;
    out.reserve(metadata.embedded ? 3584 : 2048);
    out += "<?xpacket begin=\"\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?><x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
        "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">";
    if (metadata.ua2) {
        if (metadata.pdfa) {
            out += "<rdf:Description rdf:about=\"\" xmlns:pdfaid=\"http://www.aiim.org/pdfa/ns/id/\" pdfaid:part=\"4\" pdfaid:rev=\"2020\"";
            out += metadata.attached ? " pdfaid:conformance=\"F\"/>" : "/>";
        }
        out += "<rdf:Description rdf:about=\"\" xmlns:pdfuaid=\"http://www.aiim.org/pdfua/ns/id/\" pdfuaid:part=\"2\" pdfuaid:rev=\"2024\"/>"
            "<rdf:Description rdf:about=\"\" xmlns:pdfd=\"http://pdfa.org/declarations/\"><pdfd:declarations><rdf:Bag>"
            "<rdf:li rdf:parseType=\"Resource\"><pdfd:conformsTo>http://pdfa.org/declarations/wtpdf#accessibility1.0</pdfd:conformsTo></rdf:li>"
            "<rdf:li rdf:parseType=\"Resource\"><pdfd:conformsTo>http://pdfa.org/declarations/wtpdf#reuse1.0</pdfd:conformsTo></rdf:li>"
            "</rdf:Bag></pdfd:declarations></rdf:Description>";
    } else {
        if (metadata.pdfa) {
            out += "<rdf:Description rdf:about=\"\" xmlns:pdfaid=\"http://www.aiim.org/pdfa/ns/id/\" pdfaid:part=\"3\" "
                "pdfaid:conformance=\"B\"/>";
        }
        if (metadata.pdfua) {
            out += "<rdf:Description rdf:about=\"\" xmlns:pdfuaid=\"http://www.aiim.org/pdfua/ns/id/\" pdfuaid:part=\"1\"/>";
        }
    }
    out += "<rdf:Description rdf:about=\"\" xmlns:pdf=\"http://ns.adobe.com/pdf/1.3/\" pdf:Producer=\"";
    AppendXml(out, metadata.producer);
    out += '"';
    if (!metadata.keywords.empty()) {
        out += " pdf:Keywords=\"";
        AppendXml(out, metadata.keywords);
        out += '"';
    }
    out += "/><rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmp:CreatorTool=\"RayoMD\"/>"
        "<rdf:Description rdf:about=\"\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">";
    if (!metadata.title.empty()) {
        out += "<dc:title><rdf:Alt><rdf:li xml:lang=\"x-default\">";
        AppendXml(out, metadata.title);
        out += "</rdf:li></rdf:Alt></dc:title>";
    }
    if (!metadata.author.empty()) {
        out += "<dc:creator><rdf:Seq><rdf:li>";
        AppendXml(out, metadata.author);
        out += "</rdf:li></rdf:Seq></dc:creator>";
    }
    if (!metadata.subject.empty()) {
        out += "<dc:description><rdf:Alt><rdf:li xml:lang=\"x-default\">";
        AppendXml(out, metadata.subject);
        out += "</rdf:li></rdf:Alt></dc:description>";
    }
    out += "</rdf:Description>";
    if (metadata.embedded) {
        // The reversible profile's properties, each once (Inspect reads them).
        out += "<rdf:Description rdf:about=\"\" xmlns:rayomd=\"https://rayomd.dev/ns/source/1.0/\" "
            "rayomd:profile=\"rayomd-source/1\" rayomd:producer=\"";
        AppendXml(out, metadata.version);
        out += "\" rayomd:encoding=\"UTF-8\" rayomd:length=\"" + std::to_string(metadata.source.size());
        out += "\" rayomd:sha256=\"" + RayoMd::PdfSource::Sha256Hex(metadata.source);
        out += "\" rayomd:attachment=\"source.md\"/>";
    }
    if (metadata.pdfa && !metadata.ua2 && (metadata.embedded || metadata.pdfua)) {
        // The extension schemas that declare to PDF/A-3 the properties it does not know.
        out += "<rdf:Description rdf:about=\"\" xmlns:pdfaExtension=\"http://www.aiim.org/pdfa/ns/extension/\" "
            "xmlns:pdfaSchema=\"http://www.aiim.org/pdfa/ns/schema#\" xmlns:pdfaProperty=\"http://www.aiim.org/pdfa/ns/property#\">"
            "<pdfaExtension:schemas><rdf:Bag>";
        if (metadata.embedded) {
            out += "<rdf:li rdf:parseType=\"Resource\">"
                "<pdfaSchema:schema>RayoMD reversible source</pdfaSchema:schema>"
                "<pdfaSchema:namespaceURI>https://rayomd.dev/ns/source/1.0/</pdfaSchema:namespaceURI>"
                "<pdfaSchema:prefix>rayomd</pdfaSchema:prefix><pdfaSchema:property><rdf:Seq>";
            AppendSchemaProperty(out, "profile", "Text", "RayoMD source profile identifier");
            AppendSchemaProperty(out, "producer", "Text", "RayoMD version that embedded the source");
            AppendSchemaProperty(out, "encoding", "Text", "Character encoding of the source");
            AppendSchemaProperty(out, "length", "Integer", "Size of the source in bytes");
            AppendSchemaProperty(out, "sha256", "Text", "SHA-256 of the source, hexadecimal");
            AppendSchemaProperty(out, "attachment", "Text", "File name of the embedded source");
            out += "</rdf:Seq></pdfaSchema:property></rdf:li>";
        }
        if (metadata.pdfua) {
            out += "<rdf:li rdf:parseType=\"Resource\">"
                "<pdfaSchema:schema>PDF/UA Universal Accessibility Schema</pdfaSchema:schema>"
                "<pdfaSchema:namespaceURI>http://www.aiim.org/pdfua/ns/id/</pdfaSchema:namespaceURI>"
                "<pdfaSchema:prefix>pdfuaid</pdfaSchema:prefix><pdfaSchema:property><rdf:Seq>";
            AppendSchemaProperty(out, "part", "Integer", "Part of ISO 14289 the file conforms to");
            out += "</rdf:Seq></pdfaSchema:property></rdf:li>";
        }
        out += "</rdf:Bag></pdfaExtension:schemas></rdf:Description>";
    }
    out += "</rdf:RDF></x:xmpmeta><?xpacket end=\"w\"?>";
    return out;
}

} // namespace TinyPdf::Internal
