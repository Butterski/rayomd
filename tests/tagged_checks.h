// SPDX-License-Identifier: Apache-2.0

#pragma once

// What every tagged PDF RayoMD writes (PdfOptions::pdfua, pdfua2) must be, as the core tests (tagged_two_tests.inc) and the
// buildpdf and buildbook fuzz targets check it: a cross-reference table that is right, elements whose parents are elements,
// formulas with an /Alt whose MathML is a well-formed file, and in PDF/UA-2 no destination without the element it goes to and
// no /Ref to anything else.

#include "../src/core/xml_check.h"

#include <cstdlib>
#include <string>
#include <vector>

namespace TaggedChecks {

constexpr size_t npos = std::string::npos;

// Every object of `pdf` by its number, read at the offsets of its cross-reference table; empty when one is wrong. A stream
// that has "endobj" on a line of its own in its bytes ends there.
inline std::vector<std::string> Objects(const std::string& pdf) {
    const size_t start = pdf.rfind("startxref\n");
    if (start == npos) return {};
    const size_t xref = std::strtoull(pdf.c_str() + start + 10, nullptr, 10);
    if (xref >= pdf.size() || pdf.compare(xref, 7, "xref\n0 ") != 0) return {};
    const size_t count = std::strtoull(pdf.c_str() + xref + 7, nullptr, 10);
    const size_t table = pdf.find('\n', xref + 7) + 1;
    if (count == 0 || count > pdf.size() / 20 || table + count * 20 > pdf.size()) return {};
    std::vector<std::string> objects(1);
    for (size_t id = 1; id < count; id++) {
        const size_t at = std::strtoull(pdf.c_str() + table + id * 20, nullptr, 10);
        const std::string head = std::to_string(id) + " 0 obj\n";
        if (at >= pdf.size() || pdf.compare(at, head.size(), head) != 0) return {};
        const size_t end = pdf.find("\nendobj\n", at);
        if (end == npos) return {};
        objects.push_back(pdf.substr(at + head.size(), end - at - head.size()));
    }
    return objects;
}

// The references after `key` in `body`: "[5 0 R 7 0 R]", or "5 0 R" alone, or those a "[5 0 R /XYZ ...]" begins with.
inline std::vector<int> References(const std::string& body, const std::string& key) {
    std::vector<int> found;
    size_t at = body.find(key);
    if (at == npos) return found;
    at += key.size();
    const bool list = at < body.size() && body[at] == '[';
    if (list) at++;
    do {
        char* after = nullptr;
        const long id = std::strtol(body.c_str() + at, &after, 10);
        const size_t end = static_cast<size_t>(after - body.c_str());
        if (end == at || body.compare(end, 4, " 0 R") != 0) break;
        found.push_back(static_cast<int>(id));
        at = end + 4;
        if (at < body.size() && body[at] == ' ') at++;
    } while (list);
    return found;
}

// The parent of a structure element, whose dictionary begins with its type, which may be /P too; empty for an object that is
// none, as an action, which begins the same way.
inline std::vector<int> Parent(const std::string& body) {
    if (body.compare(0, 7, "<< /S /") != 0) return {};
    const size_t type = body.find(' ', 7);
    return type == npos ? std::vector<int>() : References(body.substr(type), " /P ");
}
inline bool IsElement(const std::string& body) { return !Parent(body).empty(); }

// The page an element begins on, by its first content; 0 for one without.
inline int PageOf(const std::vector<std::string>& objects, int element) {
    for (size_t steps = 0; steps < objects.size() && element > 0 && static_cast<size_t>(element) < objects.size(); steps++) {
        const std::string& body = objects[static_cast<size_t>(element)];
        const size_t kids = body.find(" /K ");
        if (kids == npos) return 0;
        const size_t first = body[kids + 4] == '[' ? kids + 5 : kids + 4;
        const std::vector<int> inside = References(body.substr(first), "");
        if (inside.empty()) {   // its own: an MCID, or one of another page than most
            const std::vector<int> page = References(body[first] == '<' ? body.substr(first) : body, "/Pg ");
            return page.empty() ? 0 : page[0];
        }
        element = inside[0];
    }
    return 0;
}

inline std::string Problems(const std::string& pdf) {
    const std::vector<std::string> objects = Objects(pdf);
    if (objects.empty()) return "the cross-reference table is wrong";
    const bool part2 = pdf.compare(0, 9, "%PDF-2.0\n") == 0;
    const auto at = [&](int id) -> const std::string& {
        static const std::string none;
        return id > 0 && static_cast<size_t>(id) < objects.size() ? objects[static_cast<size_t>(id)] : none;
    };
    size_t roots = 0;
    for (size_t id = 1; id < objects.size(); id++) {
        const std::string& body = objects[id];
        const std::string where = "object " + std::to_string(id) + ": ";
        if (body.compare(0, 26, "<< /Type /StructTreeRoot /") == 0) roots++;
        if (IsElement(body)) {
            const std::string& parent = at(Parent(body)[0]);
            if (!IsElement(parent) && parent.compare(0, 26, "<< /Type /StructTreeRoot /") != 0) {
                return where + "an element whose parent is none";
            }
            for (const int ref : References(body, " /Ref ")) {
                if (!IsElement(at(ref))) return where + "a /Ref to no element";
            }
            if (body.compare(0, 15, "<< /S /Formula ") == 0 && body.find(" /Alt ") == npos) {
                return where + "a formula without words";
            }
            for (const int file : References(body, " /AF ")) {
                const std::vector<int> stream = References(at(file), "/EF << /F ");
                if (stream.size() != 1) return where + "a formula's file specification";
                const std::string& mathml = at(stream[0]);
                const size_t from = mathml.find("stream\n"), to = mathml.rfind("\nendstream");
                if (mathml.find("/application#2Fmathml+xml") == npos || from == npos || to == npos || to < from + 7) {
                    return where + "a formula's file";
                }
                if (mathml.find("/FlateDecode") == npos &&
                    !TinyPdf::Internal::XmlWellFormed(mathml.substr(from + 7, to - from - 7))) {
                    return where + "a formula's MathML is not well-formed";
                }
            }
        }
        const size_t link = body.find("/S /GoTo");
        const bool place = body.compare(0, 31, "<< /Type /Annot /Subtype /Link ") == 0 || body.compare(0, 10, "<< /Title ") == 0;
        if (part2 && place && link == npos && body.find("/S /URI") == npos && References(body, " /A ").empty()) {
            return where + "a destination without an element";
        }
        if (place && link != npos) {
            const std::vector<int> element = References(body, " /SD ");
            if (element.size() != 1 || !IsElement(at(element[0]))) return where + "a destination of no element";
            const std::vector<int> page = References(body.substr(link), " /D ");
            const int begins = PageOf(objects, element[0]);
            if (page.size() != 1 || (begins != 0 && begins != page[0])) return where + "a destination on another page than its element";
        }
    }
    return roots == 1 ? std::string() : "not one structure tree";
}

} // namespace TaggedChecks
