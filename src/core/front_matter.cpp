// SPDX-License-Identifier: Apache-2.0

#include "front_matter.h"

#include <algorithm>
#include <vector>

namespace TinyPdf::Internal {

namespace {

std::string_view TrimYamlSpace(std::string_view text) {
    const auto space = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\r'; };
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
    while (!text.empty() && space(text.back())) text.remove_suffix(1);
    return text;
}

// A quoted scalar from its opening quote: "\x" in double quotes is x, '' in single quotes is ',
// and it ends at its closing quote. `end` is set past that quote.
std::string YamlQuoted(std::string_view value, size_t& end) {
    const char quote = value.front();
    std::string text;
    size_t index = 1;
    for (; index < value.size(); index++) {
        char ch = value[index];
        if (quote == '"' && ch == '\\' && index + 1 < value.size()) {
            ch = value[++index];
        } else if (ch == quote) {
            if (quote == '"' || index + 1 >= value.size() || value[index + 1] != '\'') break;
            index++;
        }
        text += ch;
    }
    end = std::min(index + 1, value.size());
    return text;
}

std::string YamlScalar(std::string_view value) {
    value = TrimYamlSpace(value);
    if (value.empty() || value.front() == '|' || value.front() == '>') return std::string();
    if (value.front() == '"' || value.front() == '\'') {
        size_t end = 0;
        return YamlQuoted(value, end);
    }
    return std::string(TrimYamlSpace(value.substr(0, value.find(" #"))));
}

// The items of a flow sequence, "[a, 'b, c']".
void YamlFlowItems(std::string_view value, std::vector<std::string>& items) {
    size_t at = 1;
    while (at < value.size()) {
        while (at < value.size() && (value[at] == ' ' || value[at] == '\t')) at++;
        if (at >= value.size() || value[at] == ']') return;
        std::string item;
        if (value[at] == '"' || value[at] == '\'') {
            size_t end = 0;
            item = YamlQuoted(value.substr(at), end);
            at += end;
        } else {
            const size_t end = std::min(value.find_first_of(",]", at), value.size());
            item = std::string(TrimYamlSpace(value.substr(at, end - at)));
            at = end;
        }
        if (!item.empty()) items.push_back(std::move(item));
        const size_t next = value.find_first_of(",]", at);
        if (next == std::string_view::npos || value[next] == ']') return;
        at = next + 1;
    }
}

// `entry` as a map entry, "key: value", when it is not a quoted scalar or a flow sequence.
bool YamlMapEntry(std::string_view entry, std::string_view& key, std::string_view& value) {
    if (entry.empty() || entry.front() == '"' || entry.front() == '\'' || entry.front() == '[') return false;
    for (size_t colon = entry.find(':'); colon != std::string_view::npos; colon = entry.find(':', colon + 1)) {
        if (colon + 1 == entry.size() || entry[colon + 1] == ' ' || entry[colon + 1] == '\t') {
            key = entry.substr(0, colon);
            value = entry.substr(colon + 1);
            return colon != 0;
        }
    }
    return false;
}

bool EqualNoCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t at = 0; at < a.size(); at++) {
        const char x = a[at] >= 'A' && a[at] <= 'Z' ? static_cast<char>(a[at] | 0x20) : a[at];
        const char y = b[at] >= 'A' && b[at] <= 'Z' ? static_cast<char>(b[at] | 0x20) : b[at];
        if (x != y) return false;
    }
    return true;
}

} // namespace

bool IsLanguageTag(std::string_view tag) {
    static constexpr std::string_view kIrregular[] = { "en-gb-oed", "i-ami", "i-bnn", "i-default", "i-enochian",
        "i-hak", "i-klingon", "i-lux", "i-mingo", "i-navajo", "i-pwn", "i-tao", "i-tay", "i-tsu", "sgn-be-fr",
        "sgn-be-nl", "sgn-ch-de" };
    for (const std::string_view irregular : kIrregular) {
        if (EqualNoCase(tag, irregular)) return true;
    }
    // The subtags in their order, each optional after the language: up to three extended
    // languages (after one of 2 or 3 letters), a script, a region, variants, extensions (a
    // singleton and subtags of 2 to 8), private use ("x" and subtags of 1 to 8).
    enum Stage { Language, Extlang, Script, Region, Variant, Extension, Private };
    Stage stage = Language;
    int extlangs = 0;
    bool open = false;   // a singleton waits for its first subtag
    size_t start = 0;
    for (;;) {
        size_t end = tag.find('-', start);
        if (end == std::string_view::npos) end = tag.size();
        const std::string_view subtag = tag.substr(start, end - start);
        const size_t size = subtag.size();
        if (size == 0 || size > 8) return false;
        size_t letters = 0, digits = 0;
        for (const char ch : subtag) {
            if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')) letters++;
            else if (ch >= '0' && ch <= '9') digits++;
            else return false;
        }
        const bool alpha = letters == size;
        if (stage == Private) {
            open = false;
        } else if (size == 1) {
            const bool x = (subtag[0] | 0x20) == 'x';
            if (open || (stage == Language && !x)) return false;
            stage = x ? Private : Extension;
            open = true;
        } else if (stage == Language) {
            if (!alpha) return false;
            stage = size <= 3 ? Extlang : Script;
        } else if (stage == Extension) {
            open = false;
        } else if (stage == Extlang && size == 3 && alpha && extlangs < 3) {
            extlangs++;
        } else if (stage <= Script && size == 4 && alpha) {
            stage = Region;
        } else if (stage <= Region && ((size == 2 && alpha) || (size == 3 && digits == 3))) {
            stage = Variant;
        } else if (size >= 5 || (size == 4 && subtag[0] >= '0' && subtag[0] <= '9')) {
            stage = Variant;
        } else {
            return false;
        }
        if (end == tag.size()) return !open;
        start = end + 1;
    }
}

DocumentMetadata FrontMatterMetadata(std::string_view markdown) {
    DocumentMetadata metadata;
    size_t at = markdown.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    const size_t dashes = markdown.find_first_not_of(" \t", at);
    if (dashes == std::string_view::npos || markdown.compare(dashes, 3, "---") != 0) return metadata;
    constexpr std::string_view kKeys[] = { "title", "author", "subject", "keywords", "lang", "description", "date", "dir" };
    constexpr size_t kKeyCount = sizeof(kKeys) / sizeof(kKeys[0]);
    std::vector<std::string> items[kKeyCount];
    bool found[kKeyCount] = {};
    size_t listKey = kKeyCount;   // the key whose "- " lines follow, if any
    bool nameWanted = false;      // the list's last item is a map that has shown no name yet
    bool closed = false;
    for (bool first = true; at < markdown.size() && !closed; first = false) {
        size_t end = markdown.find('\n', at);
        if (end == std::string_view::npos) end = markdown.size();
        const std::string_view line = markdown.substr(at, end - at);
        at = end + 1;
        const std::string_view trimmed = TrimYamlSpace(line);
        std::string_view entryKey;
        std::string_view entryValue;
        if (first) {
            if (trimmed != "---") return metadata;
        } else if (trimmed == "---" || trimmed == "...") {
            closed = true;
        } else if (trimmed.empty() || trimmed.front() == '#') {
            // A blank or comment line changes nothing, also within a list.
        } else if (listKey < kKeyCount && (trimmed == "-" || trimmed.compare(0, 2, "- ") == 0)) {
            // An item: a scalar, or a map, such as Pandoc's authors with a name and an
            // affiliation, of which the name counts.
            const std::string_view entry = TrimYamlSpace(trimmed.substr(1));
            std::string item;
            nameWanted = entry.empty();
            if (!YamlMapEntry(entry, entryKey, entryValue)) {
                item = YamlScalar(entry);
            } else if (entryKey == "name") {
                item = YamlScalar(entryValue);
            } else {
                nameWanted = true;
            }
            if (!item.empty()) items[listKey].push_back(std::move(item));
        } else if (listKey < kKeyCount && (line.front() == ' ' || line.front() == '\t')) {
            // A further line of the item above: the name of a map that had none yet.
            if (nameWanted && YamlMapEntry(trimmed, entryKey, entryValue) && entryKey == "name") {
                if (std::string item = YamlScalar(entryValue); !item.empty()) items[listKey].push_back(std::move(item));
                nameWanted = false;
            }
        } else {
            listKey = kKeyCount;
            for (size_t key = 0; key < kKeyCount; key++) {
                const std::string_view name = kKeys[key];
                if (found[key] || line.size() <= name.size() || line.compare(0, name.size(), name) != 0 ||
                    line[name.size()] != ':') {
                    continue;
                }
                const std::string_view rest = line.substr(name.size() + 1);
                if (!rest.empty() && rest.front() != ' ' && rest.front() != '\t' && rest.front() != '\r') continue;
                found[key] = true;
                const std::string_view value = TrimYamlSpace(rest);
                if (value.empty() || value.front() == '#') {
                    listKey = key;
                } else if (value.front() == '[') {
                    YamlFlowItems(value, items[key]);
                } else if (std::string item = YamlScalar(value); !item.empty()) {
                    items[key].push_back(std::move(item));
                }
                break;
            }
        }
    }
    // Without its closing line it is no front matter.
    if (!closed) return metadata;
    const auto join = [](const std::vector<std::string>& parts, std::string_view separator) {
        std::string joined;
        for (const std::string& part : parts) {
            if (!joined.empty()) joined += separator;
            joined += part;
        }
        return joined;
    };
    metadata.title = join(items[0], ", ");
    metadata.author = join(items[1], "; ");
    metadata.subject = join(items[2].empty() ? items[5] : items[2], ", ");
    metadata.keywords = join(items[3], ", ");
    if (items[4].size() == 1 && IsLanguageTag(items[4].front())) metadata.lang = items[4].front();
    metadata.date = join(items[6], ", ");
    if (items[7].size() == 1 && (items[7].front() == "ltr" || items[7].front() == "rtl")) metadata.dir = items[7].front();
    return metadata;
}

std::vector<YamlEntry> YamlEntries(std::string_view yaml, bool loose) {
    constexpr size_t kNone = std::string_view::npos;
    std::vector<YamlEntry> entries;
    std::string parent;          // the key whose value is a map, once a line further in follows it
    size_t outer = kNone;        // where the outer map's keys begin
    size_t inner = kNone;        // where those of `parent`'s map do
    bool list = false;           // "- " lines are items of the last entry
    size_t at = 0;
    const auto nextLine = [&]() {
        const size_t end = std::min(yaml.find('\n', at), yaml.size());
        const std::string_view line = yaml.substr(at, end - at);
        at = end + 1;
        return line;
    };
    const auto scalar = [loose](std::string_view value) {
        value = TrimYamlSpace(value);
        if (value.empty() || (value.front() == '#' && !loose)) return std::string();
        if (value.front() == '"' || value.front() == '\'') {
            size_t end = 0;
            return YamlQuoted(value, end);
        }
        return std::string(TrimYamlSpace(value.substr(0, value.find(" #", 1))));
    };
    const auto addItem = [&entries](const std::string& item) {
        YamlEntry& entry = entries.back();
        entry.list = true;
        if (item.empty()) return;
        if (!entry.value.empty()) entry.value += ", ";
        entry.value += item;
    };
    while (at < yaml.size()) {
        const std::string_view line = nextLine();
        const std::string_view trimmed = TrimYamlSpace(line);
        if (trimmed.empty() || trimmed.front() == '#') continue;
        if (trimmed == "-" || trimmed.compare(0, 2, "- ") == 0) {
            if (list) addItem(scalar(trimmed.substr(1)));
            continue;
        }
        std::string_view key, value;
        if (!YamlMapEntry(trimmed, key, value)) continue;
        if (entries.size() == kMaxYamlEntries) break;
        const size_t indent = line.find_first_not_of(" \t");
        if (outer == kNone) outer = indent;
        if (indent <= outer) {
            parent.clear();
            inner = kNone;
        } else if (inner == kNone) {
            // The first line further in: the map of the entry before it.
            parent = entries.back().key;
            inner = indent;
        } else if (indent != inner) {
            continue;   // a map further down
        }
        YamlEntry& entry = entries.emplace_back();
        entry.parent = parent;
        entry.key = std::string(TrimYamlSpace(key));
        value = TrimYamlSpace(value);
        list = false;
        if (value.empty() || (value.front() == '#' && !loose)) {
            list = true;
        } else if (value.front() == '[') {
            std::vector<std::string> items;
            YamlFlowItems(value, items);
            entry.list = true;
            for (const std::string& item : items) addItem(item);
        } else if (value.front() == '|' || value.front() == '>') {
            // The lines after it that are further in, without the indentation they share.
            const char separator = value.front() == '|' ? '\n' : ' ';
            size_t shared = kNone;
            while (at < yaml.size()) {
                const size_t before = at;
                const std::string_view next = nextLine();
                const size_t start = next.find_first_not_of(" \t\r");
                if (start == kNone) {
                    entry.value += '\n';
                    continue;
                }
                if (start <= indent) {
                    at = before;
                    break;
                }
                shared = std::min(shared, start);
                if (!entry.value.empty() && entry.value.back() != '\n') entry.value += separator;
                const std::string_view content = next.substr(shared);
                entry.value += content.substr(0, content.find_last_not_of('\r') + 1);
            }
            while (!entry.value.empty() && (entry.value.back() == '\n' || entry.value.back() == ' ')) entry.value.pop_back();
        } else {
            entry.value = scalar(value);
        }
    }
    return entries;
}

} // namespace TinyPdf::Internal
