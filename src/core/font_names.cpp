// SPDX-License-Identifier: Apache-2.0

#include "font_names.h"

#include "access_policy.h"
#include "export_shared.h"
#include "math_text.h"
#include "../common/file_io.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace TinyPdf::Internal {
namespace {

uint32_t Be16(std::string_view s, size_t at) {
    return static_cast<uint32_t>(static_cast<uint8_t>(s[at]) << 8 | static_cast<uint8_t>(s[at + 1]));
}

uint32_t Be32(std::string_view s, size_t at) {
    return Be16(s, at) << 16 | Be16(s, at + 2);
}

// The 'name' table of a TrueType or OpenType font (a collection's first face), at most 256 KiB of
// it, through `read(offset, count, out)`, which fails past the font's end; false for no font.
template <typename Read>
bool NameTable(const Read& read, std::string& table) {
    std::string head;
    uint64_t start = 0;
    if (!read(0, 12, head)) return false;
    if (head.compare(0, 4, "ttcf") == 0) {
        if (!read(12, 4, head)) return false;
        start = Be32(head, 0);
        if (!read(start, 12, head)) return false;
    }
    if (head.compare(0, 4, std::string_view("\0\1\0\0", 4)) != 0 && head.compare(0, 4, "true") != 0 &&
        head.compare(0, 4, "OTTO") != 0) {
        return false;
    }
    std::string directory;
    if (!read(start + 12, Be16(head, 4) * size_t(16), directory)) return false;
    for (size_t at = 0; at + 16 <= directory.size(); at += 16) {
        if (directory.compare(at, 4, "name") == 0) {
            return read(Be32(directory, at + 8), std::min<size_t>(Be32(directory, at + 12), size_t(256) << 10), table);
        }
    }
    return false;
}

// The family (name ID 1) of a font's name table, by which Word and LibreOffice find the font: the
// Windows Unicode record in US English, else another Windows Unicode one, else the Macintosh Roman
// one's ASCII; without control characters and the spaces around it, at most 31 characters, as
// Word's font names. Empty when there is none.
std::string FamilyName(std::string_view table) {
    std::string family;
    if (table.size() < 6) return family;
    const size_t count = Be16(table, 2);
    const size_t storage = Be16(table, 4);
    size_t record = 0;
    int rank = 0;   // 3: Windows, US English; 2: Windows; 1: Macintosh Roman
    for (size_t index = 0; index < count && 6 + index * 12 + 12 <= table.size(); index++) {
        const size_t at = 6 + index * 12;
        if (Be16(table, at + 6) != 1) continue;
        const uint32_t platform = Be16(table, at);
        const uint32_t encoding = Be16(table, at + 2);
        const int recordRank = platform == 3 && (encoding == 1 || encoding == 10) ? (Be16(table, at + 4) == 0x409 ? 3 : 2)
                             : platform == 1 && encoding == 0                     ? 1
                                                                                  : 0;
        if (recordRank > rank) {
            rank = recordRank;
            record = at;
        }
    }
    if (rank == 0) return family;
    const size_t length = Be16(table, record + 8);
    const size_t start = storage + Be16(table, record + 10);
    if (start > table.size() || length > table.size() - start) return family;
    const std::string_view text = table.substr(start, length);
    size_t characters = 0;
    for (size_t at = 0; at < text.size() && characters < 31;) {
        uint32_t cp = 0;
        if (rank == 1) {
            cp = static_cast<uint8_t>(text[at++]);
            if (cp >= 0x80) continue;
        } else {
            if (at + 1 >= text.size()) break;
            cp = Be16(text, at);
            at += 2;
            if (cp >= 0xD800 && cp < 0xDC00 && at + 1 < text.size() && Be16(text, at) >= 0xDC00 && Be16(text, at) < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (Be16(text, at) - 0xDC00);
                at += 2;
            }
            if (cp >= 0xD800 && cp < 0xE000) continue;
        }
        if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || cp == 0xFFFE || cp == 0xFFFF) continue;
        if (cp == ' ' && family.empty()) continue;
        AppendUtf8(family, cp);
        characters++;
    }
    while (!family.empty() && family.back() == ' ') family.pop_back();
    return family;
}

} // namespace

std::string FileFontFamily(const std::string& path) {
    std::string family;
#ifdef _WIN32
    if (!IsLocalThemeFile(path)) return family;
#endif
    std::FILE* file = RayoMd::File::Open(RayoMd::File::PathFromUtf8(path), "rb");
    if (file == nullptr) return family;
    const auto read = [file](uint64_t offset, size_t count, std::string& out) {
        out.resize(count);
        return RayoMd::File::SeekTo(file, static_cast<long long>(offset)) && std::fread(&out[0], 1, count, file) == count;
    };
    std::string table;
    if (NameTable(read, table)) family = FamilyName(table);
    std::fclose(file);
    return family;
}

std::string BytesFontFamily(std::string_view bytes) {
    const auto read = [bytes](uint64_t offset, size_t count, std::string& out) {
        if (offset > bytes.size() || count > bytes.size() - offset) return false;
        out.assign(bytes.data() + offset, count);
        return true;
    };
    std::string table;
    return NameTable(read, table) ? FamilyName(table) : std::string();
}

std::vector<ThemeFace> ReadThemeFaces(const PdfTheme& theme, const std::string& family) {
    const std::string* const paths[] = { &theme.fontPath, &theme.fontBoldPath, &theme.fontItalicPath, &theme.fontBoldItalicPath };
    std::vector<ThemeFace> faces;
    size_t total = 0;
    for (int face = 0; face < 4; face++) {
        const std::string& path = *paths[face];
        if (path.empty()) continue;
        std::string bytes;
        bool local = true;
#ifdef _WIN32
        local = IsLocalThemeFile(path);
#endif
        if (!local || !RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(path), kMaxFontBytes - total, bytes) || bytes.size() < 32 ||
            (bytes.compare(0, 4, std::string_view("\0\1\0\0", 4)) != 0 && bytes.compare(0, 4, "true") != 0) ||
            BytesFontFamily(bytes) != family) {
            if (face == 0) break;
            continue;
        }
        total += bytes.size();
        faces.push_back({ face, std::move(bytes) });
    }
    return faces;
}

} // namespace TinyPdf::Internal
