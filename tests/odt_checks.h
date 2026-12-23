// SPDX-License-Identifier: Apache-2.0

#pragma once

// What every ODT RayoMD writes must be, as the core tests (odt_tests.inc) and the buildodt fuzz
// target check it: mimetype first and stored, every XML file well-formed, the manifest and the
// package naming the same files, every style, font, list and master page a file names defined, every
// link and page reference to a bookmark, names once, lists that hold only what ODF lets them, notes
// numbered as a reader counts them and without the tables LibreOffice leaves out of them, and each
// formula an object whose root is <math>.

#include "docx_checks.h"

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace OdtChecks {

using DocxChecks::ElementValues;
using DocxChecks::EndsWith;
using DocxChecks::ForEachTag;
using DocxChecks::Part;
using DocxChecks::Tag;
using TinyPdf::Internal::PackageEntry;

// The labels of the numbered items of `content`, in order, as LibreOffice counts them: an item is one
// more than the one before it in its list, or its text:start-value; a list-header has none; a list
// that continues another goes on with its numbers, a list inside it with those of its level since the
// last item above; any other starts at 1. Each is indented by two blanks a level.
inline std::vector<std::string> ListLabels(std::string_view content) {
    struct List {
        std::string style;
        long long number;
    };
    struct Lists {
        std::vector<List> open;
        std::vector<long long> numbers;   // the last at each level
        std::string id;                   // the outermost's
        bool continued = false;
    };
    std::vector<std::string> labels;
    std::map<std::string, std::vector<long long>> last;   // by xml:id
    Lists lists;
    std::vector<Lists> outer;   // what a table's cell or a note's body sets aside
    ForEachTag(content, [&](const Tag& tag) {
        if (tag.name == "table:table-cell" || tag.name == "text:note-body") {
            if (!tag.end) {
                outer.push_back(std::move(lists));
                lists = Lists();
            } else if (!outer.empty()) {
                lists = std::move(outer.back());
                outer.pop_back();
            }
        } else if (tag.name == "text:list") {
            const size_t level = lists.open.size();
            if (tag.end) {
                if (level == 1) last[lists.id] = lists.numbers;
                if (level != 0) lists.open.pop_back();
                return;
            }
            if (level == 0) {
                lists.id = tag.Get("xml:id");
                lists.continued = tag.Has("text:continue-list");
                lists.numbers = lists.continued ? last[tag.Get("text:continue-list")] : std::vector<long long>();
            }
            lists.open.push_back({ tag.Get("text:style-name"), lists.continued && level < lists.numbers.size() ? lists.numbers[level] : 0 });
        } else if (tag.name == "text:list-item" && !tag.end && !lists.open.empty()) {
            List& list = lists.open.back();
            list.number = tag.Has("text:start-value") ? std::stoll(tag.Get("text:start-value")) : list.number + 1;
            lists.numbers.resize(lists.open.size() - 1);
            lists.numbers.push_back(list.number);
            if (list.style == "Numbers") labels.push_back(std::string((lists.open.size() - 1) * 2, ' ') + std::to_string(list.number));
        }
    });
    return labels;
}

// Empty when `entries` is an ODT as RayoMD writes them, else why not.
inline std::string Problems(const std::vector<PackageEntry>& entries) {
    if (entries.empty() || entries[0].name != "mimetype" || entries[0].deflate ||
        entries[0].Bytes() != "application/vnd.oasis.opendocument.text") {
        return "mimetype is not first and stored";
    }
    std::set<std::string> names;
    for (const PackageEntry& entry : entries) {
        if (!names.insert(entry.name).second) return "a file twice: " + entry.name;
        const bool xml = EndsWith(entry.name, ".xml");
        if (xml && !TinyPdf::Internal::XmlWellFormed(entry.Bytes())) return "not well-formed: " + entry.name;
        if (xml && entry.Bytes().find_first_of(std::string_view("\x01\x02\x03", 3)) != std::string::npos)
            return "a parser sentinel in " + entry.name;
    }
    const std::string* const content = Part(entries, "content.xml");
    const std::string* const styles = Part(entries, "styles.xml");
    const std::string* const manifest = Part(entries, "META-INF/manifest.xml");
    if (content == nullptr || styles == nullptr || manifest == nullptr || Part(entries, "meta.xml") == nullptr ||
        Part(entries, "settings.xml") == nullptr) {
        return "a file of the package is missing";
    }
    std::string problem;
    const auto fail = [&problem](std::string why) {
        if (problem.empty()) problem = std::move(why);
    };

    // The manifest: the package itself, each file but mimetype and the manifest once, a formula's
    // folder as an object.
    std::set<std::string> listed;
    ForEachTag(*manifest, [&](const Tag& tag) {
        if (tag.end || tag.name != "manifest:file-entry") return;
        const std::string path = tag.Get("manifest:full-path");
        if (!listed.insert(path).second) fail("the manifest names a file twice: " + path);
        if (tag.Get("manifest:media-type").empty()) fail("a file without a type: " + path);
        if (path == "/") return;
        const bool folder = EndsWith(path, "/");
        if (names.count(folder ? path + "content.xml" : path) == 0) fail("the manifest names no file: " + path);
        if (folder && tag.Get("manifest:media-type") != "application/vnd.oasis.opendocument.formula") fail("a folder that is no formula: " + path);
    });
    if (listed.count("/") == 0) fail("the manifest lacks the package");
    for (const std::string& name : names) {
        if (name != "mimetype" && name != "META-INF/manifest.xml" && listed.count(name) == 0) fail("not in the manifest: " + name);
    }
    if (!problem.empty()) return problem;

    // What styles.xml and content.xml define: styles by family and name, fonts, page layouts, master
    // pages. An automatic style of one file is not seen by the other.
    using Names = std::set<std::pair<std::string, std::string>>;
    Names shared, own[2];
    std::set<std::string> fonts[2];
    const std::string* const files[2] = { styles, content };
    for (int file = 0; file < 2; file++) {
        bool automatic = false;
        ForEachTag(*files[file], [&](const Tag& tag) {
            if (tag.name == "office:automatic-styles") automatic = !tag.end;
            if (tag.end) return;
            std::string family;
            if (tag.name == "style:style") family = tag.Get("style:family");
            else if (tag.name == "text:list-style") family = "list";
            else if (tag.name == "style:master-page") family = "master-page";
            else if (tag.name == "style:page-layout") family = "page-layout";
            else if (tag.name == "style:font-face") fonts[file].insert(tag.Get("style:name"));
            if (family.empty()) return;
            if (!(automatic ? own[file] : shared).insert({ family, tag.Get("style:name") }).second)
                fail("a style twice: " + tag.Get("style:name"));
        });
    }
    const auto family = [](const Tag& tag, std::string_view attribute) -> const char* {
        if (attribute == "text:style-name") {
            return tag.name == "text:list"                                                          ? "list"
                 : tag.name == "text:span" || tag.name == "text:a" || tag.name == "text:index-entry-link-start" ? "text"
                                                                                                    : "paragraph";
        }
        if (attribute == "text:visited-style-name" || attribute == "text:citation-style-name" ||
            attribute == "text:citation-body-style-name") {
            return "text";
        }
        if (attribute == "text:default-style-name" || attribute == "style:next-style-name") {
            return tag.name == "style:master-page" ? "master-page" : "paragraph";
        }
        if (attribute == "table:style-name") {
            return tag.name == "table:table" ? "table" : tag.name == "table:table-column" ? "table-column" : "table-cell";
        }
        if (attribute == "draw:style-name") return "graphic";
        if (attribute == "style:master-page-name" || attribute == "text:master-page-name") return "master-page";
        if (attribute == "style:page-layout-name") return "page-layout";
        return nullptr;
    };
    for (int file = 0; file < 2 && problem.empty(); file++) {
        ForEachTag(*files[file], [&](const Tag& tag) {
            if (tag.end || !problem.empty()) return;
            for (const auto& attribute : tag.attributes) {
                const std::string value(attribute.second);
                if (attribute.first == "style:font-name" && fonts[file].count(value) == 0) fail("a font of no face: " + value);
                const std::string of = attribute.first == "style:parent-style-name" ? tag.Get("style:family")
                                     : family(tag, attribute.first) != nullptr      ? family(tag, attribute.first)
                                                                                    : "";
                if (of.empty() || value.empty()) continue;
                if (shared.count({ of, value }) == 0 && own[file].count({ of, value }) == 0) fail("a style of no definition: " + of + " " + value);
            }
        });
    }
    if (!problem.empty()) return problem;

    // The text: bookmarks once each, links and references to one, pictures and formulas in the
    // package, names once, lists of nothing but paragraphs, headings and lists.
    std::set<std::string> bookmarks, ids, drawings;
    std::vector<std::string> targets;
    std::set<std::string> formulas;
    for (int file = 0; file < 2 && problem.empty(); file++) {
        std::vector<std::string> open;
        int paragraphs = 0, notes = 0;
        ForEachTag(*files[file], [&](const Tag& tag) {
            if (!problem.empty()) return;
            const bool paragraph = tag.name == "text:p" || tag.name == "text:h";
            if (tag.end) {
                if (paragraph) paragraphs--;
                if (tag.name == "text:note-body") notes--;
                if (!open.empty()) open.pop_back();
                return;
            }
            const std::string parent = open.empty() ? std::string() : open.back();
            open.emplace_back(tag.name);
            if (paragraph) paragraphs++;
            if (tag.name == "text:note-body") notes++;
            if (tag.name == "table:table" && notes > 0) return fail("a table in a note");
            if ((parent == "text:list-item" || parent == "text:list-header") && !paragraph && tag.name != "text:list")
                return fail("a list item holds " + std::string(tag.name));
            if (parent == "text:list" && tag.name != "text:list-item" && tag.name != "text:list-header")
                return fail("a list holds " + std::string(tag.name));
            if (tag.name == "text:bookmark" && !bookmarks.insert(tag.Get("text:name")).second)
                return fail("a bookmark twice: " + tag.Get("text:name"));
            if (tag.name == "text:bookmark-ref") targets.push_back(tag.Get("text:ref-name"));
            if ((tag.name == "text:span" || tag.name == "draw:frame") && paragraphs <= 0) return fail("text outside of a paragraph");
            for (const char* id : { "xml:id", "text:id" }) {
                if (tag.Has(id) && !ids.insert(tag.Get(id)).second) return fail("an id twice: " + tag.Get(id));
            }
            if (tag.Has("text:continue-list") && ids.count(tag.Get("text:continue-list")) == 0)
                return fail("a list goes on with none: " + tag.Get("text:continue-list"));
            if (tag.name == "draw:frame" && file == 1 && !drawings.insert(tag.Get("draw:name")).second)
                return fail("a frame's name twice: " + tag.Get("draw:name"));
            if (!tag.Has("xlink:href")) return;
            const std::string target = tag.Get("xlink:href");
            if (tag.name == "text:a" || tag.name == "draw:a") {
                if (target.empty()) return fail("a link to nothing");
                if (target[0] == '#') targets.push_back(target.substr(1));
            } else if (tag.name == "draw:object") {
                if (target.compare(0, 2, "./") != 0 || names.count(target.substr(2) + "/content.xml") == 0)
                    return fail("an object of no file: " + target);
                formulas.insert(target.substr(2) + "/content.xml");
            } else if (names.count(target) == 0) {
                return fail("a picture or font of no file: " + target);
            }
        });
        if (problem.empty() && (paragraphs != 0 || !open.empty())) fail("elements not closed");
    }
    constexpr std::string_view kCitation = "<text:note-citation>";
    size_t note = 0;
    for (size_t at = 0; (at = content->find(kCitation, at)) != std::string::npos;) {
        at += kCitation.size();
        const std::string number = std::to_string(++note) + "<";
        if (content->compare(at, number.size(), number) != 0) fail("note " + std::to_string(note) + " shows another number");
    }
    for (const std::string& target : targets)
        if (bookmarks.count(target) == 0) fail("a link to no bookmark: " + target);
    for (const std::string& name : names) {
        if (name.compare(0, 7, "Formula") != 0) continue;
        if (formulas.count(name) == 0) fail("a formula no frame shows: " + name);
        // A backslash in StarMath takes the quote after it for text.
        const std::string& formula = *Part(entries, name);
        if (formula.find('\\', formula.find("<annotation")) != std::string::npos) fail("a backslash in the StarMath of " + name);
        bool first = true;
        ForEachTag(*Part(entries, name), [&](const Tag& tag) {
            if (first && tag.name != "math") fail("a formula's root is " + std::string(tag.name));
            first = false;
        });
    }
    return problem;
}

} // namespace OdtChecks
