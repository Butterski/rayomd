// SPDX-License-Identifier: Apache-2.0

#include "xml_check.h"

#include "../common/text_utils.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#if defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__))
#include <emmintrin.h>
#define RAYOMD_XML_SSE2 1
#else
#define RAYOMD_XML_SSE2 0
#endif

namespace TinyPdf::Internal {
namespace {

constexpr size_t kMaxXmlBytes = size_t(32) << 20;
constexpr int kMaxDepth = 256;
constexpr int kMaxAttributes = 64;
// Namespace declarations in scope at once: a lookup reads them all, so a document of nothing but
// declared prefixes stays linear.
constexpr size_t kMaxBindings = 64;

constexpr std::string_view kXmlNamespace = "http://www.w3.org/XML/1998/namespace";
constexpr std::string_view kXmlnsNamespace = "http://www.w3.org/2000/xmlns/";
constexpr std::string_view kSvgNamespace = "http://www.w3.org/2000/svg";

bool IsXmlChar(uint32_t c) {
    return c == 0x9 || c == 0xA || c == 0xD || (c >= 0x20 && c <= 0xD7FF) || (c >= 0xE000 && c <= 0xFFFD) ||
        (c >= 0x10000 && c <= 0x10FFFF);
}

// The bytes from `at` on that are printable ASCII (0x20 to 0x7F), 16 a step: as many as the
// steps found, so the byte loops below meet only the others and the last few.
size_t PlainRun(std::string_view text, size_t at) {
    const size_t from = at;
#if RAYOMD_XML_SSE2
    const __m128i space = _mm_set1_epi8(0x20);
    for (; at + 16 <= text.size(); at += 16) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text.data() + at));
        // Signed: bytes from 0x80 are below the space too.
        const unsigned mask = static_cast<unsigned>(_mm_movemask_epi8(_mm_cmplt_epi8(v, space)));
        if (mask != 0) return at - from + static_cast<size_t>(__builtin_ctz(mask));
    }
#endif
    return at - from;
}

// The first of the bytes `a`, `b` and `c` at or after `from`, or npos.
size_t FindAny(std::string_view text, size_t from, char a, char b, char c) {
    size_t at = from;
#if RAYOMD_XML_SSE2
    const __m128i va = _mm_set1_epi8(a);
    const __m128i vb = _mm_set1_epi8(b);
    const __m128i vc = _mm_set1_epi8(c);
    for (; at + 16 <= text.size(); at += 16) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text.data() + at));
        const __m128i hit = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, va), _mm_cmpeq_epi8(v, vb)), _mm_cmpeq_epi8(v, vc));
        const unsigned mask = static_cast<unsigned>(_mm_movemask_epi8(hit));
        if (mask != 0) return at + static_cast<size_t>(__builtin_ctz(mask));
    }
#endif
    for (; at < text.size(); at++) {
        if (text[at] == a || text[at] == b || text[at] == c) return at;
    }
    return std::string_view::npos;
}

// Valid UTF-8 of characters XML allows.
bool CharactersAllowed(std::string_view text) {
    for (size_t at = 0; at < text.size();) {
        at += PlainRun(text, at);
        if (at >= text.size()) break;
        const unsigned char b = static_cast<unsigned char>(text[at]);
        if (b < 0x80) {
            if (b < 0x20 && b != 0x9 && b != 0xA && b != 0xD) return false;
            at++;
            continue;
        }
        uint32_t c = 0;
        size_t length = 0;
        if (!RayoMd::Text::DecodeUtf8(text, at, c, length) || !IsXmlChar(c)) return false;
        at += length;
    }
    return true;
}

bool IsSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

// XML 1.0 (fifth edition)'s NameStartChar and NameChar.
bool IsNameStart(uint32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == ':' || (c >= 0xC0 && c <= 0xD6) ||
        (c >= 0xD8 && c <= 0xF6) || (c >= 0xF8 && c <= 0x2FF) || (c >= 0x370 && c <= 0x37D) ||
        (c >= 0x37F && c <= 0x1FFF) || (c >= 0x200C && c <= 0x200D) || (c >= 0x2070 && c <= 0x218F) ||
        (c >= 0x2C00 && c <= 0x2FEF) || (c >= 0x3001 && c <= 0xD7FF) || (c >= 0xF900 && c <= 0xFDCF) ||
        (c >= 0xFDF0 && c <= 0xFFFD) || (c >= 0x10000 && c <= 0xEFFFF);
}

bool IsNameChar(uint32_t c) {
    return IsNameStart(c) || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == 0xB7 || (c >= 0x300 && c <= 0x36F) ||
        (c >= 0x203F && c <= 0x2040);
}

// The ASCII part of NameStartChar (bit 1) and NameChar (bit 2): letters, '_' and ':' start a name,
// and digits, '-' and '.' continue one.
constexpr std::array<uint8_t, 128> MakeAsciiNames() {
    std::array<uint8_t, 128> names{};
    for (int c = 0; c < 128; c++) {
        const bool start = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == ':';
        const bool other = (c >= '0' && c <= '9') || c == '-' || c == '.';
        names[c] = static_cast<uint8_t>((start ? 3 : 0) | (other ? 2 : 0));
    }
    return names;
}
constexpr std::array<uint8_t, 128> kAsciiNames = MakeAsciiNames();

// The character at `at` of text CharactersAllowed took, and its length in bytes.
uint32_t Decode(std::string_view text, size_t at, size_t& length) {
    const unsigned char b = static_cast<unsigned char>(text[at]);
    if (b < 0x80) {
        length = 1;
        return b;
    }
    uint32_t c = 0;
    RayoMd::Text::DecodeUtf8(text, at, c, length);
    return c;
}

bool EqualsIgnoringCase(std::string_view text, std::string_view lower) {
    if (text.size() != lower.size()) return false;
    for (size_t k = 0; k < text.size(); k++) {
        const char c = text[k] >= 'A' && text[k] <= 'Z' ? static_cast<char>(text[k] | 0x20) : text[k];
        if (c != lower[k]) return false;
    }
    return true;
}

// A qualified name: at most one colon, with a prefix and a local part around it.
bool SplitQName(std::string_view name, std::string_view& prefix, std::string_view& local) {
    const size_t colon = name.find(':');
    if (colon == std::string_view::npos) {
        prefix = std::string_view();
        local = name;
        return true;
    }
    if (colon == 0 || colon + 1 == name.size() || name.find(':', colon + 1) != std::string_view::npos) return false;
    prefix = name.substr(0, colon);
    local = name.substr(colon + 1);
    return true;
}

class Checker {
public:
    explicit Checker(std::string_view text) : s(text) {}

    bool Document(bool* rootIsSvg) {
        if (s.substr(0, 3) == "\xEF\xBB\xBF") at = 3;
        if (s.compare(at, 5, "<?xml") == 0 && at + 5 < s.size() && IsSpace(s[at + 5])) {
            if (!Declaration()) return false;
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
    struct Binding {
        std::string_view prefix;   // empty: the default namespace
        std::string_view uri;
    };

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
        while (at < s.size()) {
            const unsigned char b = static_cast<unsigned char>(s[at]);
            if (b < 0x80) {
                if ((kAsciiNames[b] & (at == start ? 1 : 2)) == 0) break;
                at++;
                continue;
            }
            size_t length = 0;
            const uint32_t c = Decode(s, at, length);
            if (at == start ? !IsNameStart(c) : !IsNameChar(c)) break;
            at += length;
        }
        if (at == start) return false;
        name = s.substr(start, at - start);
        return true;
    }

    // A quoted literal after white space, false without either.
    bool LiteralAfterSpace(std::string_view& value) {
        const size_t start = at;
        SkipSpace();
        if (at == start || at >= s.size() || (s[at] != '"' && s[at] != '\'')) return false;
        const size_t end = s.find(s[at], at + 1);
        if (end == std::string_view::npos) return false;
        value = s.substr(at + 1, end - at - 1);
        at = end + 1;
        return true;
    }

    // ` name="value"` in the XML declaration; false, and nothing read, when `name` does not come.
    bool PseudoAttribute(std::string_view name, std::string_view& value) {
        const size_t start = at;
        SkipSpace();
        if (at == start || s.compare(at, name.size(), name) != 0) {
            at = start;
            return false;
        }
        at += name.size();
        SkipSpace();
        if (at >= s.size() || s[at] != '=') {
            at = start;
            return false;
        }
        at++;
        SkipSpace();
        if (at >= s.size() || (s[at] != '"' && s[at] != '\'')) {
            at = start;
            return false;
        }
        const size_t end = s.find(s[at], at + 1);
        if (end == std::string_view::npos) {
            at = start;
            return false;
        }
        value = s.substr(at + 1, end - at - 1);
        at = end + 1;
        return true;
    }

    // <?xml version="1.0" encoding="UTF-8" standalone="yes"?>: XML 1.0 in UTF-8, the bytes it is.
    bool Declaration() {
        at += 5;
        std::string_view value;
        if (!PseudoAttribute("version", value) || value != "1.0") return false;
        if (PseudoAttribute("encoding", value) && !EqualsIgnoringCase(value, "utf-8")) return false;
        if (PseudoAttribute("standalone", value) && value != "yes" && value != "no") return false;
        SkipSpace();
        if (s.compare(at, 2, "?>") != 0) return false;
        at += 2;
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
        if (!Name(target) || target.find(':') != std::string_view::npos) return false;
        if (target.size() == 3 && (target[0] | 0x20) == 'x' && (target[1] | 0x20) == 'm' && (target[2] | 0x20) == 'l')
            return false;
        if (s.compare(at, 2, "?>") != 0 && (at >= s.size() || !IsSpace(s[at]))) return false;
        return Skip("?>");
    }

    // <!DOCTYPE name> or SVG 1.1's identifier, the only one EPUB allows; no internal subset.
    bool Doctype() {
        at += 9;
        const size_t space = at;
        SkipSpace();
        std::string_view name;
        if (at == space || !Name(name)) return false;
        const size_t afterName = at;
        SkipSpace();
        if (at < s.size() && s[at] != '>') {
            std::string_view publicId, systemId;
            if (at == afterName || s.compare(at, 6, "PUBLIC") != 0) return false;
            at += 6;
            if (!LiteralAfterSpace(publicId) || !LiteralAfterSpace(systemId) || publicId != "-//W3C//DTD SVG 1.1//EN" ||
                systemId != "http://www.w3.org/Graphics/SVG/1.1/DTD/svg11.dtd")
                return false;
            SkipSpace();
        }
        if (at >= s.size() || s[at] != '>') return false;
        at++;
        return true;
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

    // The namespace a prefix is bound to in scope (empty: the default one); false for none.
    bool Lookup(std::string_view prefix, std::string_view& uri) const {
        if (prefix == "xml") {
            uri = kXmlNamespace;
            return true;
        }
        for (size_t k = bindings.size(); k-- > 0;) {
            if (bindings[k].prefix == prefix) {
                uri = bindings[k].uri;
                return true;
            }
        }
        uri = std::string_view();
        return prefix.empty();   // no default namespace: none
    }

    // The namespace declarations of a start tag's attributes, then its names: every prefix bound,
    // each attribute once by namespace and local name. Sets the element's namespace in `uri`.
    bool Namespaces(std::string_view name, const std::string_view* names, const std::string_view* values, int count,
                    std::string_view& local, std::string_view& uri) {
        for (int k = 0; k < count; k++) {
            if (names[k] == "xmlns") {
                if (values[k] == kXmlNamespace || values[k] == kXmlnsNamespace) return false;
                bindings.push_back({ std::string_view(), values[k] });
            } else if (names[k].substr(0, 6) == "xmlns:") {
                const std::string_view prefix = names[k].substr(6);
                if (prefix == "xmlns" || values[k].empty() || prefix.find(':') != std::string_view::npos) return false;
                if ((prefix == "xml") != (values[k] == kXmlNamespace) || values[k] == kXmlnsNamespace) return false;
                if (prefix != "xml") bindings.push_back({ prefix, values[k] });
            }
            if (bindings.size() > kMaxBindings) return false;
        }
        std::string_view prefix;
        if (!SplitQName(name, prefix, local) || prefix == "xmlns" || !Lookup(prefix, uri)) return false;
        std::string_view uris[kMaxAttributes];
        std::string_view locals[kMaxAttributes];
        for (int k = 0; k < count; k++) {
            std::string_view attributePrefix, attributeLocal, attributeUri;
            if (names[k] == "xmlns" || names[k].substr(0, 6) == "xmlns:") continue;
            if (!SplitQName(names[k], attributePrefix, attributeLocal)) return false;
            if (attributePrefix.empty()) continue;   // in no namespace: its name was unique
            if (attributePrefix == "xmlns" || !Lookup(attributePrefix, attributeUri)) return false;
            uris[k] = attributeUri;
            locals[k] = attributeLocal;
            for (int other = 0; other < k; other++) {
                if (!uris[other].empty() && uris[other] == attributeUri && locals[other] == attributeLocal) return false;
            }
        }
        return true;
    }

    bool Element(bool* rootIsSvg) {
        struct Open {
            size_t name;
            size_t length;
            size_t bindings;   // how many were in scope before it
        };
        Open stack[kMaxDepth];
        int depth = 0;
        for (;;) {
            // s[at] == '<' opening a start tag.
            at++;
            std::string_view name;
            if (!Name(name)) return false;
            std::string_view names[kMaxAttributes];
            std::string_view values[kMaxAttributes];
            int attributes = 0;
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
                SkipSpace();
                if (at >= s.size() || s[at] != '=') return false;
                at++;
                SkipSpace();
                if (at >= s.size() || (s[at] != '"' && s[at] != '\'')) return false;
                const char quote = s[at++];
                const size_t valueStart = at;
                for (;;) {
                    const size_t stop = FindAny(s, at, quote, '<', '&');
                    if (stop == std::string_view::npos || s[stop] == '<') return false;
                    at = stop;
                    if (s[at] == quote) break;
                    if (!Reference()) return false;
                }
                names[attributes] = attribute;
                values[attributes++] = s.substr(valueStart, at - valueStart);
                at++;
            }
            const size_t scope = bindings.size();
            std::string_view local, uri;
            if (!Namespaces(name, names, values, attributes, local, uri)) return false;
            if (depth == 0 && rootIsSvg) *rootIsSvg = local == "svg" && uri == kSvgNamespace;
            if (empty) {
                bindings.resize(scope);
            } else {
                if (depth == kMaxDepth) return false;
                stack[depth++] = { (size_t)(name.data() - s.data()), name.size(), scope };
            }
            if (depth == 0) return true;
            // Content up to the next start tag, or close tags down to the root's.
            for (;;) {
                const size_t lt = FindAny(s, at, '<', '&', ']');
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
                    if (close != s.substr(stack[depth].name, stack[depth].length)) return false;
                    bindings.resize(stack[depth].bindings);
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
    std::vector<Binding> bindings;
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
