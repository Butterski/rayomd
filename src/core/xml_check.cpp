// SPDX-License-Identifier: Apache-2.0

#include "xml_check.h"

#include <cstddef>
#include <cstdint>

namespace TinyPdf::Internal {
namespace {

constexpr size_t kMaxXmlBytes = size_t(32) << 20;
constexpr int kMaxDepth = 256;
constexpr int kMaxAttributes = 64;

bool IsXmlChar(uint32_t c) {
    return c == 0x9 || c == 0xA || c == 0xD || (c >= 0x20 && c <= 0xD7FF) || (c >= 0xE000 && c <= 0xFFFD) ||
        (c >= 0x10000 && c <= 0x10FFFF);
}

// Valid UTF-8 of characters XML allows.
bool CharactersAllowed(std::string_view text) {
    const auto* p = reinterpret_cast<const unsigned char*>(text.data());
    const auto* end = p + text.size();
    while (p < end) {
        const unsigned char b = *p;
        if (b < 0x80) {
            if (b < 0x20 && b != 0x9 && b != 0xA && b != 0xD) return false;
            p++;
            continue;
        }
        int extra;
        uint32_t c;
        uint32_t min;
        if (b >= 0xC2 && b <= 0xDF) { extra = 1; c = b & 0x1F; min = 0x80; }
        else if (b >= 0xE0 && b <= 0xEF) { extra = 2; c = b & 0x0F; min = 0x800; }
        else if (b >= 0xF0 && b <= 0xF4) { extra = 3; c = b & 0x07; min = 0x10000; }
        else return false;
        if (end - p <= extra) return false;
        for (int k = 1; k <= extra; k++) {
            if ((p[k] & 0xC0) != 0x80) return false;
            c = (c << 6) | (p[k] & 0x3F);
        }
        if (c < min || !IsXmlChar(c)) return false;
        p += extra + 1;
    }
    return true;
}

bool IsSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool IsNameStart(char c) {
    const unsigned char u = (unsigned char)c;
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || u == '_' || u == ':' || u >= 0x80;
}

bool IsNameChar(char c) {
    const unsigned char u = (unsigned char)c;
    return IsNameStart(c) || (u >= '0' && u <= '9') || u == '-' || u == '.';
}

class Checker {
public:
    explicit Checker(std::string_view text) : s(text) {}

    bool Document(bool* rootIsSvg) {
        if (s.substr(0, 3) == "\xEF\xBB\xBF") at = 3;
        if (s.compare(at, 5, "<?xml") == 0 && at + 5 < s.size() && IsSpace(s[at + 5])) {
            if (!Skip("?>")) return false;
        }
        bool doctype = false;
        bool root = false;
        for (;;) {
            SkipSpace();
            if (at >= s.size()) return root;
            if (s[at] != '<') return false;
            if (s.compare(at, 4, "<!--") == 0) {
                if (!Comment()) return false;
            } else if (s.compare(at, 2, "<?") == 0) {
                if (!Instruction()) return false;
            } else if (s.compare(at, 9, "<!DOCTYPE") == 0) {
                if (doctype || root || !Doctype()) return false;
                doctype = true;
            } else {
                if (root || !Element(rootIsSvg)) return false;
                root = true;
            }
        }
    }

private:
    void SkipSpace() {
        while (at < s.size() && IsSpace(s[at])) at++;
    }

    // Past the next `end`, false without one.
    bool Skip(std::string_view end) {
        const size_t found = s.find(end, at);
        if (found == std::string_view::npos) return false;
        at = found + end.size();
        return true;
    }

    bool Name(std::string_view& name) {
        const size_t start = at;
        if (at >= s.size() || !IsNameStart(s[at])) return false;
        while (at < s.size() && IsNameChar(s[at])) at++;
        name = s.substr(start, at - start);
        return true;
    }

    bool Comment() {
        at += 4;
        const size_t found = s.find("--", at);
        if (found == std::string_view::npos || s.compare(found, 3, "-->") != 0) return false;
        at = found + 3;
        return true;
    }

    bool Instruction() {
        at += 2;
        std::string_view target;
        if (!Name(target)) return false;
        if (target.size() == 3 && (target[0] | 0x20) == 'x' && (target[1] | 0x20) == 'm' && (target[2] | 0x20) == 'l')
            return false;
        if (s.compare(at, 2, "?>") != 0 && (at >= s.size() || !IsSpace(s[at]))) return false;
        return Skip("?>");
    }

    bool Doctype() {
        at += 9;
        if (at >= s.size() || !IsSpace(s[at])) return false;
        char quote = 0;
        for (; at < s.size(); at++) {
            const char c = s[at];
            if (quote) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '[') {
                return false;
            } else if (c == '>') {
                at++;
                return true;
            }
        }
        return false;
    }

    // A reference at s[at] == '&'.
    bool Reference() {
        at++;
        if (at < s.size() && s[at] == '#') {
            at++;
            const bool hex = at < s.size() && s[at] == 'x';
            if (hex) at++;
            uint32_t value = 0;
            int digits = 0;
            for (; at < s.size() && s[at] != ';'; at++) {
                const char c = s[at];
                uint32_t d;
                if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
                else if (hex && c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a' + 10);
                else if (hex && c >= 'A' && c <= 'F') d = (uint32_t)(c - 'A' + 10);
                else return false;
                if (++digits > 8) return false;
                value = value * (hex ? 16 : 10) + d;
            }
            if (at >= s.size() || digits == 0 || !IsXmlChar(value)) return false;
            at++;
            return true;
        }
        std::string_view name;
        if (!Name(name) || at >= s.size() || s[at] != ';') return false;
        at++;
        return name == "amp" || name == "lt" || name == "gt" || name == "quot" || name == "apos";
    }

    bool Element(bool* rootIsSvg) {
        size_t stack[kMaxDepth][2];
        int depth = 0;
        for (;;) {
            // s[at] == '<' opening a start tag.
            at++;
            std::string_view name;
            if (!Name(name)) return false;
            std::string_view names[kMaxAttributes];
            int attributes = 0;
            std::string_view xmlns;
            bool hasXmlns = false;
            const size_t colon = name.rfind(':');
            const std::string_view prefix = colon == std::string_view::npos ? std::string_view() : name.substr(0, colon);
            bool empty = false;
            for (;;) {
                const size_t before = at;
                SkipSpace();
                if (at >= s.size()) return false;
                if (s[at] == '>') {
                    at++;
                    break;
                }
                if (s[at] == '/') {
                    if (s.compare(at, 2, "/>") != 0) return false;
                    at += 2;
                    empty = true;
                    break;
                }
                if (at == before) return false;   // attributes are separated by white space
                std::string_view attribute;
                if (!Name(attribute)) return false;
                for (int k = 0; k < attributes; k++)
                    if (names[k] == attribute) return false;
                if (attributes == kMaxAttributes) return false;
                names[attributes++] = attribute;
                SkipSpace();
                if (at >= s.size() || s[at] != '=') return false;
                at++;
                SkipSpace();
                if (at >= s.size() || (s[at] != '"' && s[at] != '\'')) return false;
                const char quote = s[at++];
                const size_t valueStart = at;
                while (at < s.size() && s[at] != quote) {
                    if (s[at] == '<') return false;
                    if (s[at] == '&') {
                        if (!Reference()) return false;
                    } else {
                        at++;
                    }
                }
                if (at >= s.size()) return false;
                if (depth == 0 && rootIsSvg &&
                    (prefix.empty() ? attribute == "xmlns"
                                    : attribute.size() == prefix.size() + 6 && attribute.substr(0, 6) == "xmlns:" &&
                                          attribute.substr(6) == prefix)) {
                    xmlns = s.substr(valueStart, at - valueStart);
                    hasXmlns = true;
                }
                at++;
            }
            if (depth == 0 && rootIsSvg) {
                const std::string_view local = colon == std::string_view::npos ? name : name.substr(colon + 1);
                *rootIsSvg = local == "svg" && hasXmlns && xmlns == "http://www.w3.org/2000/svg";
            }
            if (!empty) {
                if (depth == kMaxDepth) return false;
                stack[depth][0] = (size_t)(name.data() - s.data());
                stack[depth][1] = name.size();
                depth++;
            }
            if (depth == 0) return true;
            // Content up to the next start tag, or close tags down to the root's.
            for (;;) {
                const size_t lt = s.find_first_of("<&]", at);
                if (lt == std::string_view::npos) return false;
                at = lt;
                if (s[at] == ']') {
                    if (s.compare(at, 3, "]]>") == 0) return false;
                    at++;
                    continue;
                }
                if (s[at] == '&') {
                    if (!Reference()) return false;
                    continue;
                }
                if (s.compare(at, 4, "<!--") == 0) {
                    if (!Comment()) return false;
                } else if (s.compare(at, 9, "<![CDATA[") == 0) {
                    at += 9;
                    if (!Skip("]]>")) return false;
                } else if (s.compare(at, 2, "<?") == 0) {
                    if (!Instruction()) return false;
                } else if (s.compare(at, 2, "</") == 0) {
                    at += 2;
                    std::string_view close;
                    if (!Name(close)) return false;
                    depth--;
                    if (close != s.substr(stack[depth][0], stack[depth][1])) return false;
                    SkipSpace();
                    if (at >= s.size() || s[at] != '>') return false;
                    at++;
                    if (depth == 0) return true;
                } else {
                    break;   // a start tag
                }
            }
        }
    }

    std::string_view s;
    size_t at = 0;
};

} // namespace

bool XmlWellFormed(std::string_view xml, bool* rootIsSvg) {
    if (rootIsSvg) *rootIsSvg = false;
    if (xml.size() > kMaxXmlBytes || !CharactersAllowed(xml)) return false;
    bool svg = false;
    if (!Checker(xml).Document(rootIsSvg ? &svg : nullptr)) return false;
    if (rootIsSvg) *rootIsSvg = svg;
    return true;
}

} // namespace TinyPdf::Internal
