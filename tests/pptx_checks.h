// SPDX-License-Identifier: Apache-2.0

#pragma once

// What every PPTX RayoMD writes must be, as the core tests (pptx_tests.inc) and the builddeck fuzz
// target check it: the package complete (docx_checks.h), slide, master and layout ids unique and in
// their ranges, each slide's shapes with ids of their own, every relationship a part names there,
// Office Math only where an application that reads it is asked for and without what PowerPoint does not
// take, tables with as many cells a row as columns and of a style the package has, no size below zero, and every shape on its slide.

#include "docx_checks.h"

#include <algorithm>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

namespace PptxChecks {

using DocxChecks::EndsWith;
using DocxChecks::Part;
using DocxChecks::Tag;
using TinyPdf::Internal::PackageEntry;

// How far a shape may reach past its slide, in EMU: a line's rise above its box, a tile's edge.
constexpr long long kSlack = 12700 * 12;

inline std::string SlideProblems(const std::string& xml, const std::vector<std::string>& relationships, long long width, long long height) {
    std::string problem;
    // The ids of the slide's shapes; those in a fallback may be the choice's, which it stands for.
    std::set<std::string> ids, choice, fallback;
    int choices = 0, fallbacks = 0, office = 0, titles = 0;
    size_t columns = 0, cells = 0;
    long long x = 0, y = 0;
    bool place = false;
    DocxChecks::ForEachTag(xml, [&](const Tag& tag) {
        if (!problem.empty()) return;
        const auto fail = [&](std::string why) { problem = std::move(why); };
        if (tag.name.substr(0, 2) == "w:" || tag.name == "m:cGp" || tag.name == "m:cGpRule" || tag.name == "m:mcJc") {
            return fail("in Office Math of a slide: " + std::string(tag.name));
        }
        if (tag.name == "mc:Choice") {
            choices += tag.end ? -1 : 1;
            if (!tag.end) {
                choice.clear();
                fallback.clear();
                if (tag.Get("Requires") != "a14") return fail("a choice of nothing required");
            }
        } else if (tag.name == "mc:Fallback") {
            fallbacks += tag.end ? -1 : 1;
        } else if (tag.name == "a14:m") {
            office += tag.end ? -1 : 1;
            if (choices == 0) return fail("Office Math outside a choice");
        } else if (tag.name.substr(0, 2) == "m:" && office == 0) {
            return fail("Office Math outside a14:m");
        } else if (tag.name == "p:xfrm" || tag.name == "p:spPr") {
            place = !tag.end;
        }
        if (tag.name == "a:tr" && tag.end && cells != columns) return fail("a table row of another number of cells than columns");
        if (tag.end) return;
        for (const auto& attribute : tag.attributes) {
            if ((attribute.first == "r:id" || attribute.first == "r:embed") &&
                std::find(relationships.begin(), relationships.end(), attribute.second) == relationships.end()) {
                return fail("a relationship id of no relationship: " + std::string(attribute.second));
            }
            static const std::set<std::string> kSizes{ "w", "h", "cx", "cy", "marL", "marR", "marT", "marB", "lIns", "tIns", "rIns", "bIns" };
            if (attribute.second.substr(0, 1) == "-" && kSizes.count(std::string(attribute.first)) != 0) {
                return fail("a size below zero: " + std::string(tag.name) + " " + std::string(attribute.first) + " " + std::string(attribute.second));
            }
        }
        if (tag.name == "p:cNvPr") {
            const std::string id = tag.Get("id");
            if (std::atoll(id.c_str()) < 1 || std::atoll(id.c_str()) > 2147483647LL) return fail("a shape id out of range: " + id);
            if (fallbacks > 0) {
                if (!fallback.insert(id).second || (choice.count(id) == 0 && !ids.insert(id).second)) return fail("a shape id twice in a fallback: " + id);
            } else {
                if (choices > 0) choice.insert(id);
                if (!ids.insert(id).second) return fail("a shape id twice: " + id);
            }
        } else if (tag.name == "p:ph" && tag.Get("type") == "title" && fallbacks == 0 && ++titles > 1) {
            return fail("two titles");
        } else if (tag.name == "a:tblGrid") {
            columns = 0;
        } else if (tag.name == "a:gridCol") {
            columns++;
        } else if (tag.name == "a:tr") {
            cells = 0;
        } else if (tag.name == "a:tc") {
            cells++;
        } else if (tag.name == "a:buAutoNum" && tag.Has("startAt")) {
            const long long start = std::atoll(tag.Get("startAt").c_str());
            if (start < 1 || start > 32767) return fail("a list from " + tag.Get("startAt"));
        } else if ((tag.name == "a:rPr" || tag.name == "a:endParaRPr" || tag.name == "a:defRPr") && tag.Has("sz")) {
            const long long size = std::atoll(tag.Get("sz").c_str());
            if (size < 100 || size > 400000) return fail("text of size " + tag.Get("sz"));
        } else if (tag.name == "a:srcRect") {
            const auto share = [&tag](const char* side) { return tag.Has(side) ? std::atoll(tag.Get(side).c_str()) : 0; };
            if (share("l") + share("r") >= 100000 || share("t") + share("b") >= 100000) return fail("nothing left of a picture");
        } else if (tag.name == "a:off" && place) {
            x = std::atoll(tag.Get("x").c_str());
            y = std::atoll(tag.Get("y").c_str());
        } else if (tag.name == "a:ext" && place && tag.Has("cx")) {
            const long long cx = std::atoll(tag.Get("cx").c_str());
            const long long cy = std::atoll(tag.Get("cy").c_str());
            // Programs set text lower in its box than the PDF has it: boxes begin higher, by up to a tenth of a line.
            const long long above = kSlack + cy / 10;
            if (cx < 0 || cy < 0 || x < -kSlack || y < -above || x + cx > width + kSlack || y + cy > height + kSlack) {
                return fail("a shape outside its slide: " + std::to_string(x) + " " + std::to_string(y) + " " + std::to_string(cx) + " " + std::to_string(cy));
            }
        }
    });
    if (problem.empty() && (choices != 0 || fallbacks != 0 || office != 0)) return "a choice not closed";
    return problem;
}

// Empty when `entries` is a PPTX as RayoMD writes them, else why not.
inline std::string Problems(const std::vector<PackageEntry>& entries) {
    const std::string package = DocxChecks::PackageProblems(entries);
    if (!package.empty()) return package;
    const std::string* presentation = Part(entries, "ppt/presentation.xml");
    if (presentation == nullptr) return "no presentation";
    std::set<long long> slides, masters;
    long long width = 0, height = 0;
    std::string problem;
    const std::vector<std::string> named = DocxChecks::RelationshipIds(entries, "ppt/presentation.xml");
    DocxChecks::ForEachTag(*presentation, [&](const Tag& tag) {
        if (tag.end || !problem.empty()) return;
        if (tag.Has("r:id") && std::find(named.begin(), named.end(), tag.Get("r:id")) == named.end()) problem = "a part of no relationship: " + tag.Get("r:id");
        const long long id = std::atoll(tag.Get("id").c_str());
        if (tag.name == "p:sldId" && (id < 256 || id >= 2147483648LL || !slides.insert(id).second)) problem = "a slide id: " + tag.Get("id");
        if (tag.name == "p:sldMasterId" && (id < 2147483648LL || !masters.insert(id).second)) problem = "a master id: " + tag.Get("id");
        if (tag.name == "p:sldSz") {
            width = std::atoll(tag.Get("cx").c_str());
            height = std::atoll(tag.Get("cy").c_str());
        }
    });
    if (!problem.empty()) return problem;
    if (slides.empty()) return "a presentation without slides";
    if (width < 914400 || width > 51206400 || height < 914400 || height > 51206400) return "a slide size PowerPoint refuses";
    size_t parts = 0;
    for (const PackageEntry& entry : entries) {
        if (EndsWith(entry.name, ".rels") || entry.name.compare(0, 4, "ppt/") != 0 || !EndsWith(entry.name, ".xml")) continue;
        if (entry.name.compare(0, 17, "ppt/slideMasters/") == 0) {
            for (const std::string& id : DocxChecks::ElementValues(entry.Bytes(), "p:sldLayoutId", "id")) {
                if (!masters.insert(std::atoll(id.c_str())).second) return "a layout id twice: " + id;
            }
        }
        const bool slide = entry.name.compare(0, 11, "ppt/slides/") == 0;
        if (!slide && entry.name.compare(0, 8, "ppt/slid") != 0 && entry.name.compare(0, 9, "ppt/notes") != 0) continue;
        parts += slide;
        const std::string found = SlideProblems(entry.Bytes(), DocxChecks::RelationshipIds(entries, entry.name), slide ? width : 1LL << 40, slide ? height : 1LL << 40);
        if (!found.empty()) return entry.name + ": " + found;
        const std::string* styles = Part(entries, "ppt/tableStyles.xml");
        const std::string open = "<a:tableStyleId>";
        for (size_t at = entry.Bytes().find(open); at != std::string::npos; at = entry.Bytes().find(open, at + 1)) {
            const std::string id = entry.Bytes().substr(at + open.size(), 38);
            if (styles == nullptr || styles->find("<a:tblStyle styleId=\"" + id + "\"") == std::string::npos) return entry.name + ": a table of no style: " + id;
        }
    }
    return parts == slides.size() ? std::string() : "slides that are no parts";
}

} // namespace PptxChecks
