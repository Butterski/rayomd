// SPDX-License-Identifier: Apache-2.0

#pragma once

// What every DOCX RayoMD writes must be, as the core tests (docx_tests.inc) and the builddocx fuzz
// target check it: the package complete (content types, relationships), every part well-formed
// XML, bookmarks named as Word takes them and every link and page number of one resolved, tables as
// wide as their columns, ids unique, every style, list, note and relationship a part names defined, Office
// Math only inside paragraphs and never nested.

#include "../src/core/export_shared.h"
#include "../src/core/xml_check.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace DocxChecks {

using TinyPdf::Internal::PackageEntry;

inline const std::string* Part(const std::vector<PackageEntry>& entries, std::string_view name) {
    for (const PackageEntry& entry : entries)
        if (entry.name == name) return &entry.Bytes();
    return nullptr;
}

inline bool EndsWith(std::string_view text, std::string_view end) {
    return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

// A start, end or empty-element tag: its name and its attributes' values as written.
struct Tag {
    std::string_view name;
    bool end = false;
    std::vector<std::pair<std::string_view, std::string_view>> attributes;

    bool Has(std::string_view key) const {
        for (const auto& attribute : attributes)
            if (attribute.first == key) return true;
        return false;
    }
    std::string Get(std::string_view key) const {
        for (const auto& attribute : attributes)
            if (attribute.first == key) return std::string(attribute.second);
        return std::string();
    }
};

// Calls `visit(tag)` for each tag of `xml`, well-formed XML (XmlWellFormed), in order: an empty
// element gives its start and then its end. Text, comments, CDATA, processing instructions and a
// DOCTYPE are passed over; a quoted value may hold '>'.
template <typename Visit>
void ForEachTag(std::string_view xml, Visit visit) {
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    Tag tag;
    size_t at = 0;
    while ((at = xml.find('<', at)) != std::string_view::npos && at + 1 < xml.size()) {
        const auto skipTo = [&](std::string_view end) {
            const size_t found = xml.find(end, at + 1);
            at = found == std::string_view::npos ? xml.size() : found + end.size();
        };
        if (xml.compare(at, 4, "<!--") == 0) {
            skipTo("-->");
            continue;
        }
        if (xml.compare(at, 9, "<![CDATA[") == 0) {
            skipTo("]]>");
            continue;
        }
        if (xml[at + 1] == '?') {
            skipTo("?>");
            continue;
        }
        if (xml[at + 1] == '!') {
            skipTo(">");
            continue;
        }
        tag.attributes.clear();
        tag.end = xml[at + 1] == '/';
        size_t p = at + (tag.end ? 2 : 1);
        const size_t nameStart = p;
        while (p < xml.size() && !space(xml[p]) && xml[p] != '>' && xml[p] != '/') p++;
        tag.name = xml.substr(nameStart, p - nameStart);
        bool empty = false;
        while (p < xml.size()) {
            while (p < xml.size() && space(xml[p])) p++;
            if (p >= xml.size()) break;
            if (xml[p] == '>') {
                p++;
                break;
            }
            if (xml[p] == '/') {
                empty = true;
                p += 2;
                break;
            }
            const size_t keyStart = p;
            while (p < xml.size() && xml[p] != '=' && !space(xml[p])) p++;
            const std::string_view key = xml.substr(keyStart, p - keyStart);
            while (p < xml.size() && xml[p] != '"' && xml[p] != '\'') p++;
            if (p >= xml.size()) break;
            const size_t close = xml.find(xml[p], p + 1);
            if (close == std::string_view::npos) {
                p = xml.size();
                break;
            }
            tag.attributes.emplace_back(key, xml.substr(p + 1, close - p - 1));
            p = close + 1;
        }
        at = p;
        visit(static_cast<const Tag&>(tag));
        if (empty && !tag.end) {
            tag.end = true;
            tag.attributes.clear();
            visit(static_cast<const Tag&>(tag));
        }
    }
}

// The values of `attribute` on the start tags named `element`, in order.
inline std::vector<std::string> ElementValues(std::string_view xml, std::string_view element, std::string_view attribute) {
    std::vector<std::string> values;
    ForEachTag(xml, [&](const Tag& tag) {
        if (!tag.end && tag.name == element && tag.Has(attribute)) values.push_back(tag.Get(attribute));
    });
    return values;
}

inline std::string Lower(std::string text) {
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

// The part a relationship of `source` names by `target`, relative to the source's folder.
inline std::string ResolveTarget(std::string_view source, std::string_view target) {
    if (!target.empty() && target[0] == '/') return std::string(target.substr(1));
    const size_t slash = source.rfind('/');
    std::string path = (slash == std::string_view::npos ? std::string() : std::string(source.substr(0, slash + 1))) + std::string(target);
    // "a/../b" as a ZIP name.
    for (size_t at; (at = path.find("/../")) != std::string::npos;) {
        const size_t before = at == 0 ? std::string::npos : path.rfind('/', at - 1);
        const size_t from = before == std::string::npos ? 0 : before + 1;
        path.erase(from, at + 4 - from);
    }
    return path;
}

// Empty when `entries` is a package as the Open Packaging Conventions have it, else why not: every part
// once, well formed, of a content type, every relationship to one (also a PPTX's, pptx_checks.h).
inline std::string PackageProblems(const std::vector<PackageEntry>& entries) {
    if (entries.empty() || entries[0].name != "[Content_Types].xml") return "[Content_Types].xml is not first";
    std::set<std::string> names;
    for (const PackageEntry& entry : entries) {
        if (!names.insert(Lower(entry.name)).second) return "a part twice: " + entry.name;
        const bool xml = EndsWith(entry.name, ".xml") || EndsWith(entry.name, ".rels");
        if (xml && !TinyPdf::Internal::XmlWellFormed(entry.Bytes())) return "not well-formed: " + entry.name;
        if (xml && entry.Bytes().find_first_of(std::string_view("\x01\x02\x03", 3)) != std::string::npos)
            return "a parser sentinel in " + entry.name;
    }
    // Every part has a content type, by its extension or its name.
    const std::string& types = entries[0].Bytes();
    const std::vector<std::string> defaults = ElementValues(types, "Default", "Extension");
    const std::vector<std::string> overrides = ElementValues(types, "Override", "PartName");
    for (const std::string& name : overrides)
        if (name.empty() || name[0] != '/' || Part(entries, name.substr(1)) == nullptr) return "a content type of no part: " + name;
    for (const PackageEntry& entry : entries) {
        if (entry.name == "[Content_Types].xml") continue;
        bool typed = std::find(overrides.begin(), overrides.end(), "/" + entry.name) != overrides.end();
        const size_t dot = entry.name.rfind('.');
        for (const std::string& extension : defaults)
            typed = typed || (dot != std::string::npos && Lower(entry.name.substr(dot + 1)) == Lower(extension));
        if (!typed) return "no content type: " + entry.name;
    }
    // Every relationship names a part (or an external target), its id once in its part.
    for (const PackageEntry& entry : entries) {
        if (!EndsWith(entry.name, ".rels")) continue;
        const size_t rels = entry.name.find("_rels/");
        if (rels == std::string::npos) return "relationships outside a _rels folder: " + entry.name;
        const std::string source = entry.name.substr(0, rels) + entry.name.substr(rels + 6, entry.name.size() - rels - 11);
        std::set<std::string> ids;
        std::string problem;
        ForEachTag(entry.Bytes(), [&](const Tag& tag) {
            if (tag.end || tag.name != "Relationship" || !problem.empty()) return;
            if (!ids.insert(tag.Get("Id")).second) problem = "a relationship id twice in " + entry.name;
            else if (tag.Get("TargetMode") != "External" && Part(entries, ResolveTarget(source, tag.Get("Target"))) == nullptr)
                problem = "a relationship to no part in " + entry.name + ": " + tag.Get("Target");
        });
        if (!problem.empty()) return problem;
    }
    return std::string();
}

// The ids of the relationships of `part`.
inline std::vector<std::string> RelationshipIds(const std::vector<PackageEntry>& entries, const std::string& part) {
    const size_t slash = part.rfind('/');
    const std::string* rels = Part(entries, part.substr(0, slash + 1) + "_rels/" + part.substr(slash + 1) + ".rels");
    return rels != nullptr ? ElementValues(*rels, "Relationship", "Id") : std::vector<std::string>();
}

// Empty when `entries` is a DOCX as RayoMD writes them, else why not.
inline std::string Problems(const std::vector<PackageEntry>& entries) {
    const std::string package = PackageProblems(entries);
    if (!package.empty()) return package;
    const std::string* document = Part(entries, "word/document.xml");
    if (document == nullptr) return "no document";
    const std::string* footnotes = Part(entries, "word/footnotes.xml");
    const std::string* endnotes = Part(entries, "word/endnotes.xml");
    if (footnotes != nullptr && endnotes != nullptr) return "both footnotes and endnotes";
    const std::string* notes = footnotes != nullptr ? footnotes : endnotes;
    const std::string notesName = footnotes != nullptr ? "word/footnotes.xml" : "word/endnotes.xml";
    const auto relationshipsOf = [&](const std::string& part) { return RelationshipIds(entries, part); };
    const std::string* numbering = Part(entries, "word/numbering.xml");
    const std::vector<std::string> nums = numbering != nullptr ? ElementValues(*numbering, "w:num", "w:numId") : std::vector<std::string>();
    std::set<std::string> styles;
    if (const std::string* const sheet = Part(entries, "word/styles.xml")) {
        for (const std::string& id : ElementValues(*sheet, "w:style", "w:styleId"))
            if (!styles.insert(id).second) return "a style twice: " + id;
        for (const char* const element : { "w:basedOn", "w:next" })
            for (const std::string& id : ElementValues(*sheet, element, "w:val"))
                if (styles.count(id) == 0) return "a style based on none: " + id;
    }
    std::set<std::string> noteIds;
    if (notes != nullptr) {
        for (const std::string& id : ElementValues(*notes, footnotes != nullptr ? "w:footnote" : "w:endnote", "w:id"))
            if (!noteIds.insert(id).second) return "a note id twice: " + id;
    }

    // The stories (the document, the notes, the header and the footer): bookmarks (names Word
    // takes: at most 40 characters, a letter or '_' first, each once, each start ended, ids
    // unique), pictures (ids from 1, each once in all stories), lists, note references and
    // relationships defined, Office Math only in a paragraph and never in another.
    std::set<std::string> bookmarks, bookmarkIds, openBookmarks, drawings;
    std::vector<std::string> anchors;
    std::vector<std::vector<long>> tables;   // open ones: their width, less their columns', and the count of these
    const std::pair<const std::string*, std::string> stories[] = { { document, "word/document.xml" }, { notes, notesName },
        { Part(entries, "word/header1.xml"), "word/header1.xml" }, { Part(entries, "word/footer1.xml"), "word/footer1.xml" } };
    for (const auto& item : stories) {
        const std::string* story = item.first;
        if (story == nullptr) continue;
        const std::vector<std::string> relationships = relationshipsOf(item.second);
        std::string problem;
        int paragraphs = 0, math = 0;
        ForEachTag(*story, [&](const Tag& tag) {
            if (!problem.empty()) return;
            const auto fail = [&](std::string why) { problem = std::move(why); };
            if (tag.name == "w:p") paragraphs += tag.end ? -1 : 1;
            if (tag.name == "m:oMath") {
                if (tag.end) {
                    math--;
                    return;
                }
                if (paragraphs <= 0) return fail("Office Math outside a paragraph");
                if (++math > 1) return fail("Office Math inside Office Math");
            }
            if (tag.end && tag.name == "w:tbl" && !tables.empty()) tables.pop_back();
            if (tag.end) return;
            for (const auto& attribute : tag.attributes) {
                if ((attribute.first == "r:id" || attribute.first == "r:embed") &&
                    std::find(relationships.begin(), relationships.end(), attribute.second) == relationships.end())
                    return fail("a relationship id of no relationship: " + std::string(attribute.second));
            }
            if ((tag.name == "w:pStyle" || tag.name == "w:rStyle" || tag.name == "w:tblStyle") && styles.count(tag.Get("w:val")) == 0)
                return fail("a style of no definition: " + tag.Get("w:val"));
            if (tag.name == "w:bookmarkStart") {
                const std::string name = tag.Get("w:name");
                const char first = static_cast<char>(name.empty() ? 0 : name[0] | 0x20);
                if (name.empty() || name.size() > 40 || !(name[0] == '_' || (first >= 'a' && first <= 'z')))
                    return fail("a bookmark name Word refuses: " + name);
                if (!bookmarks.insert(name).second) return fail("a bookmark twice: " + name);
                const std::string id = tag.Get("w:id");
                if (!bookmarkIds.insert(id).second) return fail("a bookmark id twice: " + id);
                openBookmarks.insert(id);
            } else if (tag.name == "w:bookmarkEnd") {
                if (openBookmarks.erase(tag.Get("w:id")) == 0) return fail("a bookmark end of no start: " + tag.Get("w:id"));
            } else if (tag.name == "w:hyperlink" && tag.Has("w:anchor")) {
                anchors.push_back(tag.Get("w:anchor"));
            } else if (tag.name == "w:fldSimple" && tag.Get("w:instr").compare(0, 9, " PAGEREF ") == 0) {
                const std::string instruction = tag.Get("w:instr");
                anchors.push_back(instruction.substr(9, instruction.find(' ', 9) - 9));
            } else if (tag.name == "w:tblW") {
                tables.push_back({ std::atol(tag.Get("w:w").c_str()), 0 });
            } else if (tag.name == "w:gridCol") {
                const long width = std::atol(tag.Get("w:w").c_str());
                if (tables.empty() || width <= 0) return fail("a column of no table or width");
                tables.back()[0] -= width;
                tables.back()[1]++;
            } else if (tag.name == "w:tr") {
                if (tables.empty() || tables.back()[0] != 0) return fail("a table's columns do not fill it");
                if (tables.back()[1] > 63) return fail("more columns than Word opens");
            } else if (tag.name == "wp:docPr") {
                const std::string id = tag.Get("id");
                if (id.empty() || id == "0" || id[0] == '-' || !drawings.insert(id).second) return fail("a picture id 0 or twice: " + id);
            } else if (tag.name == "w:numId") {
                if (std::find(nums.begin(), nums.end(), tag.Get("w:val")) == nums.end())
                    return fail("a list of no numbering: " + tag.Get("w:val"));
            } else if (tag.name == "w:footnoteReference" || tag.name == "w:endnoteReference") {
                const std::string id = tag.Get("w:id");
                if (story != document || noteIds.count(id) == 0 || id == "0" || id == "-1" ||
                    (tag.name == "w:footnoteReference") != (footnotes != nullptr))
                    return fail("a reference to no note: " + id);
            }
        });
        if (!problem.empty()) return problem;
        if (paragraphs != 0 || math != 0) return "paragraphs or Office Math not closed";
        if (!openBookmarks.empty()) return "a bookmark without its end";
    }
    // The embedded fonts' relationships.
    if (const std::string* fonts = Part(entries, "word/fontTable.xml")) {
        const std::vector<std::string> relationships = relationshipsOf("word/fontTable.xml");
        std::string problem;
        ForEachTag(*fonts, [&](const Tag& tag) {
            if (!tag.end && tag.Has("r:id") && std::find(relationships.begin(), relationships.end(), tag.Get("r:id")) == relationships.end())
                problem = "a font of no relationship: " + tag.Get("r:id");
        });
        if (!problem.empty()) return problem;
    }
    for (const std::string& anchor : anchors)
        if (bookmarks.count(anchor) == 0) return "a link to no bookmark: " + anchor;
    return std::string();
}

} // namespace DocxChecks
