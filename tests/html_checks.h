// SPDX-License-Identifier: Apache-2.0

#pragma once

// What every HTML page RayoMD writes is, for the core tests and the fuzz targets: every element
// closed in order, attributes quoted and unique, references a browser knows, no element an HTML
// parser would move or close early (a link in a link, a block in a paragraph), no script, no token
// or control byte left, every id once, and everything a "#..." names there.

#include "rayomd/tiny_pdf.h"

#include <cstring>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace HtmlChecks {

struct Page {
    std::set<std::string> ids;
    std::vector<std::string> links;     // <a href>, as a browser reads the attribute
    std::vector<std::string> uses;      // <use href>
    std::vector<std::string> sources;   // <img src>
};

inline bool IsNameByte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

inline bool IsOneOf(std::string_view name, const char* list) {
    const std::string item = " " + std::string(name) + " ";
    return std::strstr(list, item.c_str()) != nullptr;
}

// An attribute's value or text with its references replaced; false for one that is not written.
inline bool Decoded(std::string_view text, std::string& out) {
    out.clear();
    for (size_t at = 0; at < text.size(); at++) {
        if (text[at] != '&') {
            out += text[at];
            continue;
        }
        const size_t end = text.find(';', at);
        if (end == std::string_view::npos) return false;
        const std::string_view name = text.substr(at + 1, end - at - 1);
        if (name == "amp") out += '&';
        else if (name == "lt") out += '<';
        else if (name == "gt") out += '>';
        else if (name == "quot") out += '"';
        else if (name == "apos" || name == "#39") out += '\'';
        else return false;
        at = end;
    }
    return true;
}

inline std::string PercentDecoded(std::string_view text) {
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    std::string out;
    for (size_t at = 0; at < text.size(); at++) {
        if (text[at] == '%' && at + 2 < text.size() && digit(text[at + 1]) >= 0 && digit(text[at + 2]) >= 0) {
            out += static_cast<char>(digit(text[at + 1]) * 16 + digit(text[at + 2]));
            at += 2;
        } else {
            out += text[at];
        }
    }
    return out;
}

// Reads a page into `page`; what is wrong with it, or nothing.
inline std::string Read(std::string_view html, Page& page) {
    constexpr const char* kVoid = " meta link img br hr wbr ";
    constexpr const char* kBlocks = " address blockquote div figure footer form h1 h2 h3 h4 h5 h6 header hr main nav ol p pre section table ul ";
    constexpr std::string_view kStart = "<!DOCTYPE html>\n<html", kEnd = "</body>\n</html>\n";
    const auto near = [&html](size_t at) { return " at \"" + std::string(html.substr(at, 80)) + "\""; };
    if (html.substr(0, kStart.size()) != kStart) return "the page does not begin with its DOCTYPE";
    if (html.size() < kEnd.size() || html.substr(html.size() - kEnd.size()) != kEnd) return "the page does not end with </html>";
    for (size_t at = 0; at < html.size(); at++) {
        const unsigned char c = static_cast<unsigned char>(html[at]);
        if (c == 0x7F || (c < 0x20 && c != '\t' && c != '\n' && c != '\r')) return "a control byte" + near(at);
    }
    std::vector<std::string> open;
    size_t links = 0, paragraphs = 0, svgs = 0;
    std::string value;
    for (size_t at = 15; at < html.size();) {
        if (html[at] != '<') {
            const size_t end = std::min(html.find('<', at), html.size());
            const std::string_view text = html.substr(at, end - at);
            const bool style = !open.empty() && open.back() == "style";
            if (!style && !Decoded(text, value)) return "an unknown reference" + near(at);
            at = end;
            continue;
        }
        const bool closing = html.substr(at, 2) == "</";
        size_t to = at + (closing ? 2 : 1);
        const size_t nameAt = to;
        while (to < html.size() && IsNameByte(html[to])) to++;
        const std::string name(html.substr(nameAt, to - nameAt));
        if (name.empty()) return "a stray '<'" + near(at);
        if (name == "script" || name == "iframe" || name == "object" || name == "foreignObject") return "a <" + name + ">" + near(at);
        if (closing) {
            if (to >= html.size() || html[to] != '>') return "a malformed end tag" + near(at);
            if (open.empty() || open.back() != name) return "</" + name + "> closes <" + (open.empty() ? std::string() : open.back()) + ">" + near(at);
            open.pop_back();
            links -= name == "a";
            paragraphs -= name == "p";
            svgs -= name == "svg";
            at = to + 1;
            continue;
        }
        std::set<std::string> attributes;
        bool closed = false;
        for (;;) {
            const size_t before = to;
            while (to < html.size() && (html[to] == ' ' || html[to] == '\n')) to++;
            if (to >= html.size()) return "an open tag" + near(at);
            if (html[to] == '>') break;
            if (html.substr(to, 2) == "/>") {
                closed = true;
                to++;
                break;
            }
            if (to == before) return "a malformed tag" + near(at);
            const size_t equals = html.find("=\"", to);
            const size_t end = equals == std::string_view::npos ? equals : html.find('"', equals + 2);
            if (end == std::string_view::npos) return "a malformed attribute" + near(to);
            const std::string attribute(html.substr(to, equals - to));
            const std::string_view raw = html.substr(equals + 2, end - equals - 2);
            if (attribute.find_first_of(" <>\"'/") != std::string::npos) return "a malformed attribute name" + near(to);
            if (!attributes.insert(attribute).second) return "a repeated attribute" + near(to);
            if (attribute.compare(0, 2, "on") == 0) return "an event handler" + near(to);
            if (raw.find('<') != std::string_view::npos || !Decoded(raw, value)) return "a malformed attribute value" + near(to);
            if (attribute == "id" && !page.ids.insert(value).second) return "the id \"" + value + "\" twice";
            if (attribute == "href" && name == "a") page.links.push_back(value);
            if (attribute == "href" && name == "use") page.uses.push_back(value);
            if (attribute == "src") page.sources.push_back(value);
            to = end + 1;
        }
        if (svgs == 0) {
            if (name == "a" && links > 0) return "a link in a link" + near(at);
            if (paragraphs > 0 && IsOneOf(name, kBlocks)) return "a <" + name + "> in a paragraph" + near(at);
        }
        const bool empty = IsOneOf(name, kVoid);
        if (closed && !empty && svgs == 0) return "<" + name + "/> is no empty element" + near(at);
        if (!closed && !empty) {
            open.push_back(name);
            links += name == "a";
            paragraphs += name == "p";
            svgs += name == "svg";
        }
        at = to + 1;
    }
    if (!open.empty()) return "<" + open.back() + "> is not closed";
    for (const std::vector<std::string>* list : { &page.links, &page.uses }) {
        for (const std::string& link : *list) {
            if (link.empty() || link[0] != '#' || link == "#") continue;   // "#": the top of the page
            if (page.ids.count(PercentDecoded(std::string_view(link).substr(1))) == 0) return "nothing has the id " + link + " names";
        }
    }
    return std::string();
}

// The problem of a page complete in one file, which takes nothing from elsewhere; or nothing.
inline std::string Problems(std::string_view html) {
    Page page;
    const std::string problem = Read(html, page);
    if (!problem.empty()) return problem;
    for (const std::string& source : page.sources) {
        if (source.compare(0, 11, "data:image/") != 0) return "an image from outside: " + source.substr(0, 80);
    }
    return std::string();
}

// The problem of a site: a page, or an image or a link to a page that is not there (`links`: also a
// link to an id its page lacks; a document may write such a link itself).
inline std::string SiteProblems(const std::vector<TinyPdf::OutputFile>& files, bool links = true) {
    if (files.empty() || files[0].name != "index.html") return "the site does not begin with index.html";
    std::map<std::string, Page> pages;
    std::set<std::string> names, folded;
    for (const TinyPdf::OutputFile& file : files) {
        std::string lower = file.name;
        for (char& c : lower) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        }
        if (!folded.insert(lower).second) return file.name + " twice";
        if (file.name.find_first_of("\\<>:\"|?*") != std::string::npos || file.name[0] == '/' || file.name.find("..") == 0) {
            return "the name " + file.name;
        }
        names.insert(file.name);
        if (file.name.size() < 5 || file.name.compare(file.name.size() - 5, 5, ".html") != 0) continue;
        const std::string problem = Read(file.bytes, pages[file.name]);
        if (!problem.empty()) return file.name + ": " + problem;
    }
    if (names.count("style.css") == 0) return "no style.css";
    std::set<std::string> linked;
    for (const auto& [name, page] : pages) {
        for (const std::string& source : page.sources) {
            if (names.count(source) == 0) return name + ": no file " + source;
        }
        for (const std::string& link : page.links) {
            const size_t hash = link.find('#');
            const auto target = pages.find(PercentDecoded(std::string_view(link).substr(0, hash)));
            if (target == pages.end()) continue;
            if (name == "index.html") linked.insert(target->first);
            if (links && hash != std::string::npos && target->second.ids.count(PercentDecoded(std::string_view(link).substr(hash + 1))) == 0) {
                return name + ": nothing has the id " + link + " names";
            }
        }
    }
    if (linked.size() + 1 < pages.size()) return "the index does not list every page";
    return std::string();
}

} // namespace HtmlChecks
