// SPDX-License-Identifier: Apache-2.0

#pragma once

// What every tagged PDF RayoMD writes (PdfOptions::pdfua, pdfua2) must be, as the core tests (tagged_two_tests.inc) and the
// buildpdf and buildbook fuzz targets check it: a cross-reference table that is right, elements whose parents are elements,
// parts of tables that hold nothing but rows and cells, formulas with an /Alt whose MathML is a well-formed file, and in
// PDF/UA-2 no destination without the element it goes to, on its page, and no /Ref to anything else.

#include "../src/core/xml_check.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <utility>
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

// The type of a structure element.
inline std::string Type(const std::string& body) { return body.substr(7, body.find(' ', 7) - 7); }

// What an element holds, in order: elements, and the pages of its own marked content as negative object numbers. The
// annotations of a link are left out.
inline std::vector<int> Kids(const std::string& body) {
    std::vector<int> kids;
    // After the parent, before the attributes; the text of an /Alt is one of those.
    size_t at = body.find(" /K ", body.find(" /P ", body.find(' ', 7)));
    if (at == npos) return kids;
    at += 4;
    const std::vector<int> own = References(body, " /Pg ");
    const bool list = body[at] == '[';
    if (list) at++;
    while (at < body.size() && body[at] != ']') {
        if (body[at] == '<') {   // <</Type /MCR /Pg 5 0 R /MCID 3 >>, <</Type /OBJR /Obj 7 0 R >>
            const size_t end = body.find(">>", at);
            const std::vector<int> page = References(body.substr(at, end - at), "/Pg ");
            if (!page.empty()) kids.push_back(-page[0]);
            at = end + 2;
        } else {
            char* after = nullptr;
            const int number = static_cast<int>(std::strtol(body.c_str() + at, &after, 10));
            const size_t end = static_cast<size_t>(after - body.c_str());
            if (end == at) break;
            const bool element = body.compare(end, 4, " 0 R") == 0;
            if (element) kids.push_back(number);
            else if (!own.empty()) kids.push_back(-own[0]);
            at = element ? end + 4 : end;
        }
        if (!list) break;
        while (at < body.size() && body[at] == ' ') at++;
    }
    return kids;
}

// The first and the last page, as positions in `pages`, that each object that is an element has content on; -1 for none.
// Elements are written after their parents.
inline std::vector<std::pair<int, int>> PagesOf(const std::vector<std::string>& objects, const std::vector<int>& pages) {
    std::vector<int> place(objects.size(), -1);
    for (size_t index = 0; index < pages.size(); index++) {
        if (static_cast<size_t>(pages[index]) < place.size()) place[static_cast<size_t>(pages[index])] = static_cast<int>(index);
    }
    std::vector<std::pair<int, int>> found(objects.size(), { -1, -1 });
    for (size_t id = objects.size(); id-- > 1;) {
        if (!IsElement(objects[id])) continue;
        for (const int kid : Kids(objects[id])) {
            const size_t target = static_cast<size_t>(kid < 0 ? -kid : kid);
            if (target >= objects.size()) continue;
            const std::pair<int, int> on = kid < 0 ? std::make_pair(place[target], place[target]) : found[target];
            if (on.first < 0) continue;
            found[id].first = found[id].first < 0 ? on.first : std::min(found[id].first, on.first);
            found[id].second = std::max(found[id].second, on.second);
        }
    }
    return found;
}

// `body` with blanks for its literal strings, as a heading's text may hold what looks like an entry.
inline std::string WithoutStrings(std::string body) {
    int depth = 0;
    for (size_t at = 0; at < body.size(); at++) {
        const char c = body[at];
        if (c == '(') depth++;
        if (depth == 0) continue;
        if (c == ')') depth--;
        body[at] = ' ';
        if (c == '\\' && ++at < body.size()) body[at] = ' ';
    }
    return body;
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
    std::vector<int> pages;
    for (const std::string& body : objects) {
        if (body.compare(0, 16, "<< /Type /Pages ") == 0) pages = References(body, " /Kids ");
    }
    const std::vector<std::pair<int, int>> spans = PagesOf(objects, pages);
    for (size_t id = 1; id < objects.size(); id++) {
        const std::string& body = objects[id];
        const std::string where = "object " + std::to_string(id) + ": ";
        if (body.compare(0, 26, "<< /Type /StructTreeRoot /") == 0) roots++;
        if (IsElement(body)) {
            const std::string& parent = at(Parent(body)[0]);
            if (!IsElement(parent) && parent.compare(0, 26, "<< /Type /StructTreeRoot /") != 0) {
                return where + "an element whose parent is none";
            }
            const std::string type = Type(body);
            if (type == "Table" || type == "THead" || type == "TBody" || type == "TR") {
                for (const int kid : Kids(body)) {
                    const std::string held = kid > 0 ? Type(at(kid)) : std::string("content");
                    const bool cell = held == "TH" || held == "TD", row = held == "TR", part = held == "THead" || held == "TBody";
                    if (!(type == "TR" ? cell : row || (type == "Table" && part))) return where + "a " + type + " that holds " + held;
                }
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
        const bool place = body.compare(0, 31, "<< /Type /Annot /Subtype /Link ") == 0 || body.compare(0, 10, "<< /Title ") == 0;
        if (!place) continue;
        const std::string entries = WithoutStrings(body);
        const size_t link = entries.find("/S /GoTo");
        if (part2 && link == npos && entries.find("/S /URI") == npos && References(entries, " /A ").empty()) {
            return where + "a destination without an element";
        }
        if (link != npos) {
            const std::vector<int> element = References(entries, " /SD ");
            if (element.size() != 1 || !IsElement(at(element[0]))) return where + "a destination of no element";
            // The Document stands for a page without content.
            const std::vector<int> page = References(entries.substr(link), " /D ");
            const auto on = page.empty() ? pages.end() : std::find(pages.begin(), pages.end(), page[0]);
            const std::pair<int, int> span = spans[static_cast<size_t>(element[0])];
            const int shown = static_cast<int>(on - pages.begin());
            if (on == pages.end() || (Type(at(element[0])) != "Document" && (shown < span.first || shown > span.second))) {
                return where + "a destination on another page than its element";
            }
        }
    }
    return roots == 1 ? std::string() : "not one structure tree";
}

} // namespace TaggedChecks
