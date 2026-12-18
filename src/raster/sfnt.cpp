// SPDX-License-Identifier: Apache-2.0
// Table layouts from the OpenType specification 1.9 (head, hhea, hmtx, maxp, cmap formats 4 and
// 12, the table directory and the collection header).
#include "sfnt.h"

namespace RayoMd::Raster {
namespace {

constexpr uint32_t Tag(char a, char b, char c, char d) {
    return static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24 | static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16 |
        static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8 | static_cast<uint8_t>(d);
}

uint16_t U16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] << 8 | p[1]);
}
int16_t I16(const uint8_t* p) {
    return static_cast<int16_t>(U16(p));
}
uint32_t U32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
}

struct Directory {
    TableSpan head, hhea, hmtx, maxp, cmap, glyf, loca;
};

// The table records of face `faceIndex`. A table that reaches past the data is left absent.
bool ReadDirectory(const uint8_t* data, size_t size, uint32_t faceIndex, Directory& dir) {
    dir = Directory();
    if (data == nullptr || size < 12) return false;
    size_t faceOffset = 0;
    if (U32(data) == Tag('t', 't', 'c', 'f')) {
        const uint32_t faces = U32(data + 8);
        if (faceIndex >= faces || faceIndex >= kMaxCollectionFaces) return false;
        if (12 + 4 * (static_cast<size_t>(faceIndex) + 1) > size) return false;
        faceOffset = U32(data + 12 + 4 * static_cast<size_t>(faceIndex));
    } else if (faceIndex != 0) {
        return false;
    }
    if (faceOffset > size - 12) return false;
    const uint8_t* const face = data + faceOffset;
    const uint32_t version = U32(face);
    if (version != 0x00010000u && version != Tag('t', 'r', 'u', 'e')) return false;
    const size_t tables = U16(face + 4);
    if (tables * 16 > size - faceOffset - 12) return false;
    for (size_t i = 0; i < tables; i++) {
        const uint8_t* const record = face + 12 + i * 16;
        const uint32_t tag = U32(record);
        TableSpan span{U32(record + 8), U32(record + 12)};
        if (static_cast<uint64_t>(span.offset) + span.length > size || span.length == 0) continue;
        TableSpan* slot = nullptr;
        switch (tag) {
        case Tag('h', 'e', 'a', 'd'): slot = &dir.head; break;
        case Tag('h', 'h', 'e', 'a'): slot = &dir.hhea; break;
        case Tag('h', 'm', 't', 'x'): slot = &dir.hmtx; break;
        case Tag('m', 'a', 'x', 'p'): slot = &dir.maxp; break;
        case Tag('c', 'm', 'a', 'p'): slot = &dir.cmap; break;
        case Tag('g', 'l', 'y', 'f'): slot = &dir.glyf; break;
        case Tag('l', 'o', 'c', 'a'): slot = &dir.loca; break;
        default: break;
        }
        if (slot != nullptr && slot->length == 0) *slot = span;
    }
    return true;
}

} // namespace

bool FontFace::Open(const uint8_t* data, size_t size, uint32_t faceIndex) {
    *this = FontFace();
    Directory dir;
    if (!ReadDirectory(data, size, faceIndex, dir)) return false;
    if (dir.head.length < 54 || dir.maxp.length < 6) return false;
    const uint8_t* const head = data + dir.head.offset;
    const uint16_t unitsPerEm = U16(head + 18);
    if (unitsPerEm < 16 || unitsPerEm > 16384) return false;
    const uint16_t glyphCount = U16(data + dir.maxp.offset + 4);
    if (glyphCount == 0) return false;
    const int16_t locFormat = I16(head + 50);
    if (dir.glyf.length == 0 || dir.loca.length == 0 || (locFormat != 0 && locFormat != 1)) return false;

    FontFace face;
    face.data_ = data;
    face.size_ = size;
    face.unitsPerEm_ = unitsPerEm;
    face.glyphCount_ = glyphCount;
    face.glyf_ = dir.glyf;
    face.loca_ = dir.loca;
    face.longLoca_ = locFormat == 1;
    if (dir.hhea.length >= 36) {
        const uint8_t* const hhea = data + dir.hhea.offset;
        uint32_t metrics = U16(hhea + 34);
        if (metrics > dir.hmtx.length / 4) metrics = dir.hmtx.length / 4;
        if (metrics > glyphCount) metrics = glyphCount;
        face.hMetrics_ = static_cast<uint16_t>(metrics);
        face.hmtx_ = dir.hmtx;
    }

    if (dir.cmap.length >= 4) {
        const uint8_t* const cmap = data + dir.cmap.offset;
        size_t records = U16(cmap + 2);
        if (4 + records * 8 > dir.cmap.length) records = (dir.cmap.length - 4) / 8;
        static constexpr struct {
            uint16_t platform, encoding;
        } kPreference[] = {{3, 10}, {0, 4}, {0, 6}, {3, 1}, {0, 3}};
        const uint32_t cmapEnd = dir.cmap.offset + dir.cmap.length;
        for (const auto& want : kPreference) {
            for (size_t i = 0; i < records && face.cmapFormat_ == 0; i++) {
                const uint8_t* const r = cmap + 4 + i * 8;
                if (U16(r) != want.platform || U16(r + 2) != want.encoding) continue;
                const uint32_t offset = U32(r + 4);
                if (offset > dir.cmap.length || dir.cmap.length - offset < 16) continue;
                const uint32_t at = dir.cmap.offset + offset;
                const uint16_t format = U16(data + at);
                if (format == 4) {
                    const uint32_t segCount = U16(data + at + 6) / 2u;
                    if (segCount == 0 || static_cast<uint64_t>(at) + 16 + 8ull * segCount > cmapEnd) continue;
                    face.cmapCount_ = segCount;
                } else if (format == 12) {
                    const uint32_t groups = U32(data + at + 12);
                    if (static_cast<uint64_t>(at) + 16 + 12ull * groups > cmapEnd) continue;
                    face.cmapCount_ = groups;
                } else {
                    continue;
                }
                face.cmapFormat_ = format;
                face.cmapOffset_ = at;
                face.cmapEnd_ = cmapEnd;
            }
            if (face.cmapFormat_ != 0) break;
        }
    }
    *this = face;
    return true;
}

uint16_t FontFace::GlyphForCodePoint(uint32_t cp) const {
    const uint8_t* const base = data_ + cmapOffset_;
    uint32_t glyph = 0;
    if (cmapFormat_ == 4) {
        if (cp > 0xFFFF) return 0;
        const uint32_t segs = cmapCount_;
        const uint8_t* const ends = base + 14;
        uint32_t low = 0, high = segs;
        while (low < high) {
            const uint32_t mid = (low + high) / 2;
            if (U16(ends + 2 * mid) < cp) low = mid + 1;
            else high = mid;
        }
        if (low == segs) return 0;
        const uint32_t start = U16(base + 16 + 2 * segs + 2 * low);
        if (start > cp) return 0;
        const uint16_t delta = U16(base + 16 + 4 * segs + 2 * low);
        const uint32_t rangeAt = cmapOffset_ + 16 + 6 * segs + 2 * low;
        const uint16_t rangeOffset = U16(data_ + rangeAt);
        if (rangeOffset == 0) {
            glyph = (cp + delta) & 0xFFFF;
        } else {
            const uint64_t at = static_cast<uint64_t>(rangeAt) + rangeOffset + 2ull * (cp - start);
            if (at + 2 > cmapEnd_) return 0;
            const uint16_t value = U16(data_ + at);
            glyph = value == 0 ? 0 : (value + delta) & 0xFFFF;
        }
    } else if (cmapFormat_ == 12) {
        const uint8_t* const groups = base + 16;
        uint32_t low = 0, high = cmapCount_;
        while (low < high) {
            const uint32_t mid = low + (high - low) / 2;
            if (U32(groups + 12ull * mid + 4) < cp) low = mid + 1;
            else high = mid;
        }
        if (low == cmapCount_) return 0;
        const uint8_t* const g = groups + 12ull * low;
        const uint32_t start = U32(g);
        if (start > cp) return 0;
        const uint64_t value = static_cast<uint64_t>(U32(g + 8)) + (cp - start);
        glyph = value > 0xFFFF ? 0 : static_cast<uint32_t>(value);
    }
    return glyph < glyphCount_ ? static_cast<uint16_t>(glyph) : 0;
}

uint16_t FontFace::AdvanceWidth(uint16_t glyph) const {
    if (hMetrics_ == 0 || glyph >= glyphCount_) return 0;
    const uint32_t index = glyph < hMetrics_ ? glyph : hMetrics_ - 1u;
    return U16(data_ + hmtx_.offset + 4 * index);
}

} // namespace RayoMd::Raster
