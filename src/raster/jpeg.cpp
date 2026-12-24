// SPDX-License-Identifier: Apache-2.0
// The JPEG decoder (see jpeg.h). Written from ITU-T T.81 (the marker syntax of annex B, the
// Huffman decoding of annex F and the progressive procedures of annex G), with libjpeg's
// conventions where T.81 leaves a choice: the Adobe APP14 colour transform, refusing a Huffman
// table that uses an all-ones code, quantization tables latched at a component's first scan.
#include "jpeg.h"

#include "jpeg_encode.h"
#include "jpeg_kernels.h"
#include "plane_scale.h"
#include "../common/compiler.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace RayoMd::Raster {
namespace {

// The natural (row-major) index of the k-th coefficient in zigzag order.
constexpr uint8_t kNaturalOrder[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

constexpr int kMaxDimension = 65535;
constexpr uint64_t kMaxPixels = uint64_t(1) << 28;
// The planes of a frame, or for a progressive one its coefficients (two bytes each) with them.
constexpr uint64_t kMaxFrameBytes = uint64_t(1) << 29;
// More scans than any encoder writes (a fully successive-approximated progressive image has a
// few dozen).
constexpr int kMaxScans = 1000;
// The scans of a frame together visit at most this many times each of its coefficients (a
// sequential frame visits each once, libjpeg's progressive script about 4 times): progressive
// scans cost their band in every block whatever their data size, which bounds the work of a
// hostile file.
constexpr int kMaxPasses = 32;
constexpr int kMaxPhotoPasses = 8;   // of a document's photo
constexpr int kLookupBits = 9;
constexpr int kWholeBits = 11;   // of CoefficientTable

int16_t Saturate16(int32_t v) {
    return static_cast<int16_t>(v < -32768 ? -32768 : (v > 32767 ? 32767 : v));
}

// T.81 F.2.2.1 EXTEND: the s-bit magnitude v as a signed value.
int Extend(int v, int s) {
    return v < (1 << (s - 1)) ? v - (1 << s) + 1 : v;
}

struct HuffmanTable {
    bool defined = false;
    int total = 0;
    // (length << 8) | symbol for every 9-bit prefix that starts with a code of length <= 9;
    // 0 where the code is longer.
    uint16_t lookup[1 << kLookupBits] = {};
    int32_t maxCode[17] = {};      // the largest code of each length, -1 when there is none
    int32_t valueOffset[17] = {};  // values[code + valueOffset[length]]
    uint8_t values[256] = {};
};

// Builds the canonical code of T.81 C.2 from the 16 counts. False for a table whose codes do
// not fit their lengths or use an all-ones code (libjpeg refuses those too).
bool BuildHuffman(const uint8_t* counts, const uint8_t* symbols, int total, HuffmanTable& table) {
    table = HuffmanTable{};
    int32_t code = 0;
    int k = 0;
    for (int length = 1; length <= 16; length++) {
        const int n = counts[length - 1];
        table.valueOffset[length] = k - code;
        table.maxCode[length] = n ? code + n - 1 : -1;
        for (int i = 0; i < n; i++, k++, code++) {
            if (length <= kLookupBits) {
                const int shift = kLookupBits - length;
                const int base = code << shift;
                if (base + (1 << shift) > (1 << kLookupBits)) return false;
                for (int j = 0; j < (1 << shift); j++) {
                    table.lookup[base + j] = static_cast<uint16_t>((length << 8) | symbols[k]);
                }
            }
        }
        if (code >= (int32_t(1) << length)) return false;
        code <<= 1;
    }
    std::memcpy(table.values, symbols, static_cast<size_t>(total));
    table.total = total;
    table.defined = true;
    return true;
}

// For each prefix of kWholeBits that holds an AC code and the extra bits after it: the coefficient << 16, how many zeros
// come before it << 8, and the bits of both. 0 where they are longer. An end of block skips more coefficients than
// a block has, kEndOfBlock, as no run of zeros does.
using CoefficientTable = std::vector<int32_t>;
constexpr int kEndOfBlock = 80;

RAYOMD_COLD void MakeCoefficientTable(const HuffmanTable& codes, CoefficientTable& table) {
    table.assign(size_t(1) << kWholeBits, 0);
    for (int prefix = 0; prefix < (1 << kWholeBits); prefix++) {
        const uint16_t entry = codes.lookup[prefix >> (kWholeBits - kLookupBits)];
        const int length = entry >> 8, symbol = entry & 0xFF, extra = symbol & 15;
        if (length == 0 || length + extra > kWholeBits) continue;
        const int bits = (prefix >> (kWholeBits - length - extra)) & ((1 << extra) - 1);
        const int zeros = symbol == 0xF0 ? 15 : extra == 0 ? kEndOfBlock : symbol >> 4;
        const uint32_t value = static_cast<uint32_t>(extra == 0 ? 0 : Extend(bits, extra));
        table[static_cast<size_t>(prefix)] = static_cast<int32_t>(value << 16 | static_cast<uint32_t>(zeros << 8 | (length + extra)));
    }
}

// Reads the entropy-coded data of a scan: removes the stuffed zero after each 0xFF and stops at
// a marker. Past the marker (or the end of the data) it supplies zero bits and counts them; a
// decoder that consumed any of them ran past its data.
struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;     // the next byte to read; at the 0xFF of the marker once `marker` is set
    uint64_t buffer = 0;  // left-aligned
    int count = 0;        // valid bits in `buffer`
    int fake = 0;         // how many of them, at the end, are padding past the data
    bool marker = false;

    void Start(size_t at) {
        pos = at;
        buffer = 0;
        count = 0;
        fake = 0;
        marker = false;
    }

    void Fill() {
        while (count <= 56) {
            uint32_t byte = 0;
            if (!marker && pos < size) {
                byte = data[pos];
                if (byte == 0xFF) {
                    size_t next = pos + 1;
                    while (next < size && data[next] == 0xFF) next++;
                    if (next < size && data[next] == 0x00) {
                        pos = next + 1;
                    } else {
                        marker = next < size;
                        pos = marker ? next - 1 : size;
                        byte = 0;
                        fake += 8;
                    }
                } else {
                    pos++;
                }
            } else {
                fake += 8;
            }
            buffer |= static_cast<uint64_t>(byte) << (56 - count);
            count += 8;
        }
    }

    // At least 32 bits: Fill, by eight bytes where none of them is 0xFF.
    void Refill() {
        if (count >= 32) return;
#if defined(__GNUC__) || defined(__clang__)
        if (!marker && pos <= size && size - pos >= 8) {
            uint64_t eight = 0;
            std::memcpy(&eight, data + pos, sizeof(eight));
            eight = __builtin_bswap64(eight);
            constexpr uint64_t kOnes = 0x0101010101010101u, kHighs = 0x8080808080808080u;
            if (((~eight - kOnes) & eight & kHighs) == 0) {
                const int bytes = (63 - count) >> 3;
                buffer |= eight >> count;
                count += bytes * 8;
                pos += static_cast<size_t>(bytes);
                buffer &= ~uint64_t(0) << (64 - count);   // no bits past `count`, to which Fill adds
                return;
            }
        }
#endif
        Fill();
    }

    bool Overrun() const { return count < fake; }
    // The file ends here, without a marker: what fails now does so for want of data.
    bool AtEnd() const { return !marker && pos >= size && count < fake + 16; }

    uint32_t Peek16() {
        if (count < 16) Fill();
        return static_cast<uint32_t>(buffer >> 48);
    }

    void Consume(int n) {
        buffer <<= n;
        count -= n;
    }

    // n in [0, 16].
    int Bits(int n) {
        if (n == 0) return 0;
        if (count < n) Fill();
        const int v = static_cast<int>(buffer >> (64 - n));
        Consume(n);
        return v;
    }

    int Bit() { return Bits(1); }

    // The symbol of the next code, -1 for a code the table does not have.
    int Decode(const HuffmanTable& table) {
        const uint32_t bits16 = Peek16();
        const uint16_t entry = table.lookup[bits16 >> (16 - kLookupBits)];
        if (entry) {
            Consume(entry >> 8);
            return entry & 0xFF;
        }
        for (int length = kLookupBits + 1; length <= 16; length++) {
            const int32_t code = static_cast<int32_t>(bits16 >> (16 - length));
            if (code <= table.maxCode[length]) {
                const int32_t index = code + table.valueOffset[length];
                if (index < 0 || index >= table.total) return -1;
                Consume(length);
                return table.values[index];
            }
        }
        return -1;
    }
};

struct Component {
    int id = 0;
    int h = 1;
    int v = 1;
    int quantSlot = 0;
    int widthBlocks = 0;   // blocks a non-interleaved scan codes: ceil(component width / 8)
    int heightBlocks = 0;
    int blocksW = 0;       // blocks of the MCU-padded component (planes and coefficients)
    int blocksH = 0;
    bool latched = false;  // quantization table taken (at the component's first scan)
    uint16_t quant[64] = {};  // natural order
    int dcTable = 0;
    int acTable = 0;
    int dcPredictor = 0;
    std::vector<int16_t> coefficients;  // progressive: blocksW * blocksH blocks of 64
    std::vector<uint8_t> plane;         // blocksW * side by blocksH * side samples
    PlaneScaler scaler;                 // for a photo that is reduced, instead of the plane
    bool scanned = false;               // by a sequential scan of a photo
    int shift = 0;                      // each block keeps side = 8 >> shift samples per axis

    int Side() const { return 8 >> shift; }
    size_t PlaneStride() const { return static_cast<size_t>(blocksW) * static_cast<size_t>(Side()); }
};

enum class ScanMode { Sequential, DcFirst, DcRefine, AcFirst, AcRefine };

class Decoder {
public:
    Decoder(const uint8_t* data, size_t size, int shift) : data_(data), size_(size), shift_(shift) {
        bits_.data = data;
        bits_.size = size;
    }

    bool Run();

    void ToImage(Image& out);
    bool ToPhoto(const PhotoTarget& target, std::string& out);
    bool ToTurned(const PhotoTarget& target, std::string& out);

private:
    bool NextMarker(int& marker);
    bool Segment(const uint8_t*& segment, size_t& length);
    bool ReadFrame(int marker, const uint8_t* s, size_t n);
    bool ReadQuant(const uint8_t* s, size_t n);
    bool ReadHuffman(const uint8_t* s, size_t n);
    bool ReadScan(const uint8_t* s, size_t n);
    bool Allocate();
    bool DecodeScan();
    bool Restart();
    bool FinishScan();
    bool DecodeBlock(Component& c, int bx, int by);
    bool DecodeSequential(Component& c, int bx, int by);
    bool DecodeLevels(Component& c, int16_t (&block)[64], int& rows);
    bool DecodePhotoBlock(Component& c, int bx, int by);
    bool StartPhotoScan();
    bool StartScaler(Component& c);
    bool Rgb() const { return componentCount_ == 3 && adobe_ && adobeTransform_ == 0; }
    bool DecodeDcFirst(Component& c, int16_t* block);
    bool DecodeDcRefine(int16_t* block);
    bool DecodeAcFirst(const Component& c, int16_t* block);
    bool DecodeAcRefine(const Component& c, int16_t* block);
    void InverseTransformAll();
    // The dequantized block at (bx, by) of `c` transformed into its plane, reduced by c.shift.
    static void Store(Component& c, const int16_t* block, int bx, int by);

    const uint8_t* data_;
    size_t size_;
    size_t pos_ = 0;

    bool frame_ = false;
    bool progressive_ = false;
    int width_ = 0;
    int height_ = 0;
    int componentCount_ = 0;
    int hMax_ = 1;
    int vMax_ = 1;
    int mcusX_ = 0;
    int mcusY_ = 0;
    Component components_[4];
    bool allocated_ = false;
    int scans_ = 0;
    // Coefficients the scans visit, each scan its blocks times its band (Se - Ss + 1), and the
    // most allowed: kMaxPasses passes over every coefficient of the frame.
    uint64_t work_ = 0;
    uint64_t maxWork_ = 0;
    int shift_ = 0;  // samples kept: one per 2^shift x 2^shift block of the frame (their mean)

    bool jfif_ = false;
    bool adobe_ = false;
    int adobeTransform_ = -1;

    bool quantDefined_[4] = {};
    uint16_t quant_[4][64] = {};  // natural order
    HuffmanTable dc_[4];
    HuffmanTable ac_[4];
    int restartInterval_ = 0;

    bool cut_ = false;   // the file ended within a scan

    // For a document's photo the blocks go to the components' scalers, or for one that is turned stay as levels in
    // their `coefficients`, as a progressive file's do.
    const PhotoTarget* target_ = nullptr;
    bool keepLevels_ = false;
    bool Photo() const { return target_ != nullptr; }
    bool Cancelled() const { return target_ != nullptr && target_->cancel != nullptr && target_->cancel->load(std::memory_order_relaxed); }
    // Samples of RGB by their components' names alone, which this decoder takes for YCbCr.
    bool NamedRgb() const {
        return componentCount_ == 3 && !adobe_ && !jfif_ && components_[0].id == 'R' && components_[1].id == 'G' && components_[2].id == 'B';
    }
    CoefficientTable coefficientTables_[4];   // of ac_

    // The current scan.
    int scanCount_ = 0;
    int scanComponents_[4] = {};
    int ss_ = 0;
    int se_ = 63;
    int ah_ = 0;
    int al_ = 0;
    ScanMode mode_ = ScanMode::Sequential;
    int eobRun_ = 0;
    int nextRestart_ = 0;
    BitReader bits_;
};

bool Decoder::NextMarker(int& marker) {
    // Skip anything before the 0xFF (libjpeg does the same, with a warning), then fill bytes.
    while (pos_ < size_ && data_[pos_] != 0xFF) pos_++;
    while (pos_ < size_ && data_[pos_] == 0xFF) pos_++;
    if (pos_ >= size_) return false;
    marker = data_[pos_++];
    return true;
}

bool Decoder::Segment(const uint8_t*& segment, size_t& length) {
    if (size_ - pos_ < 2) return false;
    const size_t total = (static_cast<size_t>(data_[pos_]) << 8) | data_[pos_ + 1];
    if (total < 2) return false;
    if (size_ - pos_ < total) return false;
    segment = data_ + pos_ + 2;
    length = total - 2;
    pos_ += total;
    return true;
}

bool Decoder::Run() {
    if (size_ < 4 || data_[0] != 0xFF || data_[1] != 0xD8) return false;
    pos_ = 2;
    for (;;) {
        int marker = 0;
        // The end of the file ends the image too, once it had a scan.
        if (cut_ || !NextMarker(marker) || marker == 0xD9) {
            if (!frame_) return false;
            if (scans_ == 0) return false;
            if (progressive_ && !keepLevels_) InverseTransformAll();
            return true;
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;  // TEM, stray RSTn
        if (marker == 0xD8) return false;
        if (marker == 0xDC) return false;
        if (marker == 0xCC) return false;  // DAC
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4) {
            if (marker >= 0xC9) return false;
            if (marker == 0xC3 || marker == 0xC7) return false;
            if (marker >= 0xC5) return false;
            if (marker == 0xC8) return false;
        }
        const uint8_t* s = nullptr;
        size_t n = 0;
        if (!Segment(s, n)) return false;
        switch (marker) {
        case 0xC0:
        case 0xC1:
        case 0xC2:
            if (!ReadFrame(marker, s, n)) return false;
            break;
        case 0xC4:
            if (!ReadHuffman(s, n)) return false;
            break;
        case 0xDB:
            if (!ReadQuant(s, n)) return false;
            break;
        case 0xDD:
            if (n != 2) return false;
            restartInterval_ = (s[0] << 8) | s[1];
            break;
        case 0xDA:
            if (!ReadScan(s, n)) return false;
            if (!Allocate() || !DecodeScan()) return false;
            break;
        case 0xE0:
            jfif_ = jfif_ || (n >= 5 && std::memcmp(s, "JFIF", 5) == 0);
            break;
        case 0xEE:  // APP14, which tells the colour model until the first scan settles it, as in libjpeg
            if (!allocated_ && n >= 12 && std::memcmp(s, "Adobe", 5) == 0) {
                adobe_ = true;
                adobeTransform_ = s[11];
            }
            break;
        default:  // APPn, COM and reserved markers: skipped
            break;
        }
    }
}

bool Decoder::ReadFrame(int marker, const uint8_t* s, size_t n) {
    if (frame_) return false;
    if (n < 6) return false;
    if (s[0] == 12) return false;
    if (s[0] != 8) return false;
    height_ = (s[1] << 8) | s[2];
    width_ = (s[3] << 8) | s[4];
    componentCount_ = s[5];
    if (height_ == 0) return false;  // the height comes in a DNL marker
    if (width_ == 0 || width_ > kMaxDimension || height_ > kMaxDimension) return false;
    if (static_cast<uint64_t>(width_) * static_cast<uint64_t>(height_) > kMaxPixels) return false;
    if (componentCount_ != 1 && componentCount_ != 3 && componentCount_ != 4) return false;
    if (n != 6 + 3 * static_cast<size_t>(componentCount_)) return false;
    progressive_ = marker == 0xC2;
    hMax_ = 1;
    vMax_ = 1;
    for (int i = 0; i < componentCount_; i++) {
        Component& c = components_[i];
        c.id = s[6 + 3 * i];
        c.h = s[7 + 3 * i] >> 4;
        c.v = s[7 + 3 * i] & 15;
        c.quantSlot = s[8 + 3 * i];
        if (c.h < 1 || c.h > 4 || c.v < 1 || c.v > 4) return false;
        if (c.quantSlot > 3) return false;
        for (int j = 0; j < i; j++) {
            if (components_[j].id == c.id) return false;
        }
        if (c.h > hMax_) hMax_ = c.h;
        if (c.v > vMax_) vMax_ = c.v;
    }
    for (int i = 0; i < componentCount_; i++) {
        if (hMax_ % components_[i].h != 0 || vMax_ % components_[i].v != 0) return false;   // as libjpeg
    }
    mcusX_ = (width_ + 8 * hMax_ - 1) / (8 * hMax_);
    mcusY_ = (height_ + 8 * vMax_ - 1) / (8 * vMax_);
    for (int i = 0; i < componentCount_; i++) {
        Component& c = components_[i];
        const int w = (width_ * c.h + hMax_ - 1) / hMax_;
        const int h = (height_ * c.v + vMax_ - 1) / vMax_;
        c.widthBlocks = (w + 7) / 8;
        c.heightBlocks = (h + 7) / 8;
        c.blocksW = mcusX_ * c.h;
        c.blocksH = mcusY_ * c.v;
    }
    frame_ = true;
    return true;
}

bool Decoder::ReadQuant(const uint8_t* s, size_t n) {
    size_t i = 0;
    while (i < n) {
        const int precision = s[i] >> 4;
        const int slot = s[i] & 15;
        if (precision > 1 || slot > 3) return false;
        const size_t bytes = precision ? 128 : 64;
        if (n - i - 1 < bytes) return false;
        const uint8_t* q = s + i + 1;
        for (int k = 0; k < 64; k++) {
            quant_[slot][kNaturalOrder[k]] =
                precision ? static_cast<uint16_t>((q[2 * k] << 8) | q[2 * k + 1]) : q[k];
        }
        quantDefined_[slot] = true;
        i += 1 + bytes;
    }
    return true;
}

bool Decoder::ReadHuffman(const uint8_t* s, size_t n) {
    size_t i = 0;
    while (i < n) {
        const int tableClass = s[i] >> 4;
        const int slot = s[i] & 15;
        if (tableClass > 1 || slot > 3) return false;
        if (n - i - 1 < 16) return false;
        const uint8_t* counts = s + i + 1;
        int total = 0;
        for (int k = 0; k < 16; k++) total += counts[k];
        if (total > 256 || n - i - 17 < static_cast<size_t>(total)) return false;
        HuffmanTable& table = tableClass ? ac_[slot] : dc_[slot];
        if (!BuildHuffman(counts, counts + 16, total, table)) return false;
        i += 17 + static_cast<size_t>(total);
    }
    return true;
}

bool Decoder::ReadScan(const uint8_t* s, size_t n) {
    if (!frame_) return false;
    if (++scans_ > kMaxScans) return false;
    if (n < 1) return false;
    scanCount_ = s[0];
    if (scanCount_ < 1 || scanCount_ > componentCount_ || n != 4 + 2 * static_cast<size_t>(scanCount_)) {
        return false;
    }
    int blocksPerMcu = 0;
    for (int i = 0; i < scanCount_; i++) {
        const int id = s[1 + 2 * i];
        int index = -1;
        for (int j = 0; j < componentCount_; j++) {
            if (components_[j].id == id) index = j;
        }
        if (index < 0) return false;
        for (int j = 0; j < i; j++) {
            if (scanComponents_[j] == index) return false;
        }
        scanComponents_[i] = index;
        Component& c = components_[index];
        c.dcTable = s[2 + 2 * i] >> 4;
        c.acTable = s[2 + 2 * i] & 15;
        if (c.dcTable > 3 || c.acTable > 3) return false;
        blocksPerMcu += c.h * c.v;
    }
    if (scanCount_ > 1 && blocksPerMcu > 10) return false;
    const uint8_t* p = s + 1 + 2 * scanCount_;
    ss_ = p[0];
    se_ = p[1];
    ah_ = p[2] >> 4;
    al_ = p[2] & 15;
    if (!progressive_) {
        // libjpeg ignores Ss, Se, Ah and Al of a sequential scan; so do we.
        ss_ = 0;
        se_ = 63;
        ah_ = 0;
        al_ = 0;
        mode_ = ScanMode::Sequential;
    } else {
        if (ss_ > se_ || se_ > 63 || al_ > 13) return false;
        if (ss_ == 0 && se_ != 0) return false;
        if (ss_ > 0 && scanCount_ != 1) return false;
        if (ah_ != 0 && al_ != ah_ - 1) return false;
        if (ss_ == 0) {
            mode_ = ah_ == 0 ? ScanMode::DcFirst : ScanMode::DcRefine;
        } else {
            mode_ = ah_ == 0 ? ScanMode::AcFirst : ScanMode::AcRefine;
        }
    }
    for (int i = 0; i < scanCount_; i++) {
        Component& c = components_[scanComponents_[i]];
        const bool needsDc = mode_ == ScanMode::Sequential || mode_ == ScanMode::DcFirst;
        const bool needsAc = mode_ == ScanMode::Sequential || mode_ == ScanMode::AcFirst ||
                             mode_ == ScanMode::AcRefine;
        if (needsDc && !dc_[c.dcTable].defined) return false;
        if (needsAc && !ac_[c.acTable].defined) return false;
        if (!c.latched) {
            if (!quantDefined_[c.quantSlot]) return false;
            std::memcpy(c.quant, quant_[c.quantSlot], sizeof(c.quant));
            c.latched = true;
        }
    }
    return true;
}

bool Decoder::Allocate() {
    if (allocated_) return true;
    // Every block of every component is coded by at least one Huffman code of at least one bit
    // (a sequential scan or the first DC scan), so a frame cannot have more blocks than eight
    // times the bytes after its first scan header. This refuses a forged size before the buffers
    // it would need are allocated.
    uint64_t blocks = 0, padded = 0;
    for (int i = 0; i < componentCount_; i++) {
        blocks += static_cast<uint64_t>(components_[i].widthBlocks) * static_cast<uint64_t>(components_[i].heightBlocks);
        padded += static_cast<uint64_t>(components_[i].blocksW) * static_cast<uint64_t>(components_[i].blocksH);
    }
    if (blocks > 8 * static_cast<uint64_t>(size_ - pos_)) return false;
    const bool levels = progressive_ || keepLevels_;
    if (Photo() && (NamedRgb() || (levels && padded * 128 > target_->coefficientBytes))) return false;
    if (padded * ((levels ? 128 : 0) + (64u >> (2 * shift_))) > kMaxFrameBytes) return false;
    for (int i = 0; i < componentCount_; i++) {
        Component& c = components_[i];
        c.shift = shift_;
        const size_t count = static_cast<size_t>(c.blocksW) * static_cast<size_t>(c.blocksH);
        if (levels) {
            c.coefficients.assign(count * 64, 0);
        } else if (!Photo()) {
            c.plane.assign(count * static_cast<size_t>(c.Side() * c.Side()), 128);
        }
        maxWork_ += static_cast<uint64_t>(Photo() ? kMaxPhotoPasses : kMaxPasses) * 64 * count;
    }
    allocated_ = true;
    return true;
}

// Leaves the entropy-coded data of an interval at its marker: what is left in the bit buffer is
// padding. Bytes before the marker that no MCU used are skipped (libjpeg does the same).
static size_t SkipToMarker(const uint8_t* data, size_t size, BitReader& bits) {
    size_t pos = bits.pos;
    if (!bits.marker) {
        while (pos + 1 < size && !(data[pos] == 0xFF && data[pos + 1] != 0x00 && data[pos + 1] != 0xFF)) pos++;
    }
    return pos;
}

bool Decoder::DecodeScan() {
    int mcusX = mcusX_;
    int mcusY = mcusY_;
    if (scanCount_ == 1) {
        const Component& c = components_[scanComponents_[0]];
        mcusX = c.widthBlocks;
        mcusY = c.heightBlocks;
    }
    // The coefficients this scan visits. A progressive scan costs its band in every block whatever
    // its data says (an end-of-band run of 32767 blocks is a few bits), so the sum over the scans is
    // what bounds the work, not the data size.
    uint64_t blocks = static_cast<uint64_t>(mcusX) * static_cast<uint64_t>(mcusY);
    if (scanCount_ > 1) {
        uint64_t perMcu = 0;
        for (int i = 0; i < scanCount_; i++) perMcu += static_cast<uint64_t>(components_[scanComponents_[i]].h * components_[scanComponents_[i]].v);
        blocks *= perMcu;
    }
    work_ += blocks * static_cast<uint64_t>(se_ - ss_ + 1);
    if (work_ > maxWork_) return false;
    for (int i = 0; i < scanCount_; i++) components_[scanComponents_[i]].dcPredictor = 0;
    eobRun_ = 0;
    nextRestart_ = 0;
    bits_.Start(pos_);
    int restartsLeft = restartInterval_;
    const bool photo = Photo() && !progressive_;
    if (photo && !StartPhotoScan()) return false;
    for (int my = 0; my < mcusY; my++) {
        if (Cancelled()) return false;
        for (int i = 0; photo && !keepLevels_ && i < scanCount_; i++) {
            Component& c = components_[scanComponents_[i]];
            c.scaler.RowsDone(scanCount_ == 1 ? my : my * c.v);
        }
        for (int mx = 0; mx < mcusX; mx++) {
            if (restartInterval_) {
                if (restartsLeft == 0) {
                    if (!Restart()) {
                        cut_ = SkipToMarker(data_, size_, bits_) + 1 >= size_;
                        return cut_;
                    }
                    restartsLeft = restartInterval_;
                }
                restartsLeft--;
            }
            bool decoded = true;
            if (scanCount_ == 1) {
                decoded = DecodeBlock(components_[scanComponents_[0]], mx, my);
            } else {
                for (int i = 0; i < scanCount_ && decoded; i++) {
                    Component& c = components_[scanComponents_[i]];
                    for (int y = 0; y < c.v && decoded; y++) {
                        for (int x = 0; x < c.h && decoded; x++) decoded = DecodeBlock(c, mx * c.h + x, my * c.v + y);
                    }
                }
            }
            if (!decoded || bits_.Overrun()) {
                cut_ = bits_.AtEnd();
                return cut_;
            }
        }
    }
    return FinishScan();
}

bool Decoder::Restart() {
    if (bits_.Overrun()) return false;
    size_t pos = SkipToMarker(data_, size_, bits_);
    while (pos < size_ && data_[pos] == 0xFF) pos++;
    if (pos >= size_) return false;
    if (data_[pos] != 0xD0 + (nextRestart_ & 7)) return false;
    nextRestart_++;
    for (int i = 0; i < scanCount_; i++) components_[scanComponents_[i]].dcPredictor = 0;
    eobRun_ = 0;
    bits_.Start(pos + 1);
    return true;
}

bool Decoder::FinishScan() {
    if (bits_.Overrun()) return false;
    pos_ = SkipToMarker(data_, size_, bits_);
    return true;
}

bool Decoder::DecodeBlock(Component& c, int bx, int by) {
    if (mode_ == ScanMode::Sequential) return Photo() ? DecodePhotoBlock(c, bx, by) : DecodeSequential(c, bx, by);
    int16_t* block = c.coefficients.data() +
                     (static_cast<size_t>(by) * static_cast<size_t>(c.blocksW) + static_cast<size_t>(bx)) * 64;
    switch (mode_) {
    case ScanMode::DcFirst: return DecodeDcFirst(c, block);
    case ScanMode::DcRefine: return DecodeDcRefine(block);
    case ScanMode::AcFirst: return DecodeAcFirst(c, block);
    default: return DecodeAcRefine(c, block);
    }
}

// A sequential block: decoded, dequantized and transformed into the component plane.
bool Decoder::DecodeSequential(Component& c, int bx, int by) {
    int16_t block[64] = {};
    const int s = bits_.Decode(dc_[c.dcTable]);
    if (s < 0 || s > 15) return false;
    const int diff = s ? Extend(bits_.Bits(s), s) : 0;
    const int dc = c.dcPredictor + diff;
    if (dc < -32768 || dc > 32767) return false;
    c.dcPredictor = dc;
    block[0] = Saturate16(dc * static_cast<int32_t>(c.quant[0]));
    const HuffmanTable& ac = ac_[c.acTable];
    for (int k = 1; k < 64; k++) {
        const int rs = bits_.Decode(ac);
        if (rs < 0) return false;
        const int r = rs >> 4;
        const int size = rs & 15;
        if (size == 0) {
            if (r != 15) break;
            k += 15;
            continue;
        }
        k += r;
        if (k > 63) return false;
        const int natural = kNaturalOrder[k];
        block[natural] = Saturate16(Extend(bits_.Bits(size), size) * static_cast<int32_t>(c.quant[natural]));
    }
    Store(c, block, bx, by);
    return true;
}

// The levels of a sequential block, not dequantized, and how many of its rows hold any: a coefficient is one look into
// the scan's CoefficientTable where that has it whole.
bool Decoder::DecodeLevels(Component& c, int16_t (&block)[64], int& rows) {
    const int s = bits_.Decode(dc_[c.dcTable]);
    if (s < 0 || s > 15) return false;
    const int dc = c.dcPredictor + (s ? Extend(bits_.Bits(s), s) : 0);
    if (dc < -32768 || dc > 32767) return false;
    c.dcPredictor = dc;
    block[0] = static_cast<int16_t>(dc);
    const HuffmanTable& codes = ac_[c.acTable];
    const int32_t* const table = coefficientTables_[c.acTable].data();
    BitReader bits = bits_;   // a copy the compiler keeps in registers
    int k = 1;
    int places = 0;           // of all coefficients, ORed: the last row that has one is below 8, 16, 32 or 64
    // Puts a coefficient after its zeros; false once the block is full.
    const auto put = [&](int zeros, int value) {
        k += zeros;
        if (k > 63) {
            k++;   // no coefficient's place: told from a block that its last one fills
            return false;
        }
        const int place = kNaturalOrder[k++];
        places |= place;
        block[place] = static_cast<int16_t>(value);
        return k <= 63;
    };
    for (;;) {
        // Two coefficients a turn: the first from the table, the second from it or bit by bit, within the 32 bits.
        bits.Refill();
        const int32_t first = table[bits.buffer >> (64 - kWholeBits)];
        if (first != 0) {
            bits.Consume(first & 0xFF);
            if (!put(first >> 8 & 0xFF, first >> 16)) break;
        }
        const int32_t second = table[bits.buffer >> (64 - kWholeBits)];
        if (second != 0) {
            bits.Consume(second & 0xFF);
            if (!put(second >> 8 & 0xFF, second >> 16)) break;
            continue;
        }
        const int symbol = bits.Decode(codes);
        if (symbol < 0) return false;
        const int extra = symbol & 15;
        const int zeros = symbol == 0xF0 ? 15 : extra == 0 ? kEndOfBlock : symbol >> 4;
        if (!put(zeros, extra == 0 ? 0 : Extend(bits.Bits(extra), extra))) break;
    }
    if (k > 64 && k < kEndOfBlock) return false;   // zeros past the block
    bits_ = bits;
    rows = places >= 32 ? 8 : places >= 16 ? 4 : places >= 8 ? 2 : 1;
    return true;
}

bool Decoder::DecodePhotoBlock(Component& c, int bx, int by) {
    alignas(16) int16_t block[64] = {};
    int rows = 0;
    if (!DecodeLevels(c, block, rows)) return false;
    if (keepLevels_) {
        std::copy(block, block + 64, c.coefficients.begin() + (static_cast<std::ptrdiff_t>(by) * c.blocksW + bx) * 64);
    } else {
        c.scaler.Block(block, bx, by, rows);
    }
    return true;
}

// Before a sequential scan of a photo. A component comes once: its scaler has let the first rows go when the scan ends.
RAYOMD_COLD bool Decoder::StartPhotoScan() {
    for (int i = 0; i < scanCount_; i++) {
        Component& c = components_[scanComponents_[i]];
        if (c.scanned || (!keepLevels_ && !StartScaler(c))) return false;
        c.scanned = true;
        MakeCoefficientTable(ac_[c.acTable], coefficientTables_[c.acTable]);
    }
    return true;
}

RAYOMD_COLD bool Decoder::StartScaler(Component& c) {
    const bool turned = target_->orientation >= 5;
    const int width = turned ? target_->height : target_->width, height = turned ? target_->width : target_->height;
    if (width < 1 || height < 1 || width > width_ || height > height_) return false;
    PlaneScaler::Side x, y;
    x.samples = (width_ * c.h + hMax_ - 1) / hMax_;
    y.samples = (height_ * c.v + vMax_ - 1) / vMax_;
    x.blocks = c.blocksW;
    y.blocks = c.blocksH;
    x.pixels = width;
    y.pixels = height;
    x.perPixel = static_cast<double>(width_) / width * c.h / hMax_;
    y.perPixel = static_cast<double>(height_) / height * c.v / vMax_;
    x.step = y.step = &c != &components_[0] && !Rgb() ? 2 : 1;
    x.mirrored = MirrorsX(target_->orientation);
    y.mirrored = MirrorsY(target_->orientation);
    return c.scaler.Start(x, y) && c.scaler.SetDivisors(c.quant);
}

bool Decoder::DecodeDcFirst(Component& c, int16_t* block) {
    const int s = bits_.Decode(dc_[c.dcTable]);
    if (s < 0 || s > 15) return false;
    const int diff = s ? Extend(bits_.Bits(s), s) : 0;
    const int dc = c.dcPredictor + diff;
    if (dc < -32768 || dc > 32767) return false;
    c.dcPredictor = dc;
    block[0] = Saturate16(dc * (int32_t(1) << al_));
    return true;
}

bool Decoder::DecodeDcRefine(int16_t* block) {
    if (bits_.Bit()) block[0] = static_cast<int16_t>(block[0] | (1 << al_));
    return true;
}

bool Decoder::DecodeAcFirst(const Component& c, int16_t* block) {
    if (eobRun_ > 0) {
        eobRun_--;
        return true;
    }
    const HuffmanTable& ac = ac_[c.acTable];
    for (int k = ss_; k <= se_; k++) {
        const int rs = bits_.Decode(ac);
        if (rs < 0) return false;
        const int r = rs >> 4;
        const int s = rs & 15;
        if (s == 0) {
            if (r < 15) {
                eobRun_ = (1 << r) - 1;
                if (r) eobRun_ += bits_.Bits(r);
                break;
            }
            k += 15;
            continue;
        }
        k += r;
        if (k > se_) return false;
        block[kNaturalOrder[k]] = Saturate16(Extend(bits_.Bits(s), s) * (int32_t(1) << al_));
    }
    return true;
}

// T.81 G.1.2.3, in libjpeg's formulation (decode_mcu_AC_refine).
bool Decoder::DecodeAcRefine(const Component& c, int16_t* block) {
    const int p1 = 1 << al_;
    const int m1 = -p1;
    int k = ss_;
    auto refine = [&](int16_t& coefficient) {
        if (bits_.Bit() && (coefficient & p1) == 0) {
            coefficient = Saturate16(coefficient + (coefficient >= 0 ? p1 : m1));
        }
    };
    if (eobRun_ == 0) {
        const HuffmanTable& ac = ac_[c.acTable];
        for (; k <= se_; k++) {
            const int rs = bits_.Decode(ac);
            if (rs < 0) return false;
            int r = rs >> 4;
            int s = rs & 15;
            if (s) {
                if (s != 1) return false;
                s = bits_.Bit() ? p1 : m1;
            } else if (r != 15) {
                eobRun_ = 1 << r;
                if (r) eobRun_ += bits_.Bits(r);
                break;  // the rest of this block is handled with the end-of-band run below
            }
            // Skip r zero coefficients (refining the nonzero ones passed on the way), then
            // place the new coefficient, if any.
            for (; k <= se_; k++) {
                int16_t& coefficient = block[kNaturalOrder[k]];
                if (coefficient != 0) {
                    refine(coefficient);
                } else {
                    if (r == 0) break;
                    r--;
                }
            }
            if (s) {
                if (k > se_) return false;
                block[kNaturalOrder[k]] = static_cast<int16_t>(s);
            }
        }
    }
    if (eobRun_ > 0) {
        for (; k <= se_; k++) {
            int16_t& coefficient = block[kNaturalOrder[k]];
            if (coefficient != 0) refine(coefficient);
        }
        eobRun_--;
    }
    return true;
}

void Decoder::Store(Component& c, const int16_t* block, int bx, int by) {
    const size_t stride = c.PlaneStride();
    const int side = c.Side();
    uint8_t* out = c.plane.data() + static_cast<size_t>(by) * static_cast<size_t>(side) * stride +
                   static_cast<size_t>(bx) * static_cast<size_t>(side);
    if (c.shift == 0) {
        IdctBlock(block, out, stride);
        return;
    }
    // The block at full size, then the mean of each 2^shift square, rounded.
    uint8_t full[64];
    IdctBlock(block, full, 8);
    const int f = 1 << c.shift;
    const int half = (f * f) / 2;
    for (int y = 0; y < side; y++) {
        for (int x = 0; x < side; x++) {
            int sum = 0;
            for (int v = 0; v < f; v++) {
                for (int u = 0; u < f; u++) sum += full[(y * f + v) * 8 + x * f + u];
            }
            out[static_cast<size_t>(y) * stride + static_cast<size_t>(x)] = static_cast<uint8_t>((sum + half) >> (2 * c.shift));
        }
    }
}

void Decoder::InverseTransformAll() {
    for (int i = 0; i < componentCount_; i++) {
        Component& c = components_[i];
        if (Photo()) {
            // Without a scan or with divisors no picture has, the component stays grey.
            const bool started = StartScaler(c);
            for (int by = 0; started && by < c.blocksH && !Cancelled(); by++) {
                c.scaler.RowsDone(by);
                const int16_t* levels = c.coefficients.data() + static_cast<size_t>(by) * static_cast<size_t>(c.blocksW) * 64;
                for (int bx = 0; bx < c.blocksW; bx++, levels += 64) c.scaler.Block(levels, bx, by, 8);
            }
            std::vector<int16_t>().swap(c.coefficients);
            continue;
        }
        const size_t stride = c.PlaneStride();
        c.plane.assign(stride * static_cast<size_t>(c.blocksH) * static_cast<size_t>(c.Side()), 0);
        if (c.coefficients.empty()) continue;  // allocated with the first scan, always there
        int16_t block[64];
        for (int by = 0; by < c.blocksH; by++) {
            for (int bx = 0; bx < c.blocksW; bx++) {
                const int16_t* in = c.coefficients.data() +
                                    (static_cast<size_t>(by) * static_cast<size_t>(c.blocksW) + static_cast<size_t>(bx)) * 64;
                for (int k = 0; k < 64; k++) block[k] = Saturate16(in[k] * static_cast<int32_t>(c.quant[k]));
                Store(c, block, bx, by);
            }
        }
        std::vector<int16_t>().swap(c.coefficients);
    }
}

void Decoder::ToImage(Image& out) {
    // The output: ceil(size / 2^shift) per axis.
    const int outWidth = (width_ + (1 << shift_) - 1) >> shift_;
    const int outHeight = (height_ + (1 << shift_) - 1) >> shift_;
    const size_t width = static_cast<size_t>(outWidth);
    PixelVector pixels(width * static_cast<size_t>(outHeight));
    // Rows of the components at full width: the plane row itself, or a replicated copy.
    std::vector<uint8_t> expanded[4];
    for (int i = 0; i < componentCount_; i++) {
        if (components_[i].h != hMax_) expanded[i].resize(width);
    }
    enum class Model { Gray, YCbCr, Rgb, Cmyk, Ycck } model = Model::Gray;
    if (componentCount_ == 3) model = adobe_ && adobeTransform_ == 0 ? Model::Rgb : Model::YCbCr;
    if (componentCount_ == 4) model = adobe_ && adobeTransform_ == 2 ? Model::Ycck : Model::Cmyk;
    // Adobe writes CMYK inverted (255 - ink); plain CMYK stores the ink.
    const uint32_t ink = model == Model::Cmyk && !adobe_ ? 255 : 0;
    for (int y = 0; y < outHeight; y++) {
        const uint8_t* rows[4] = {};
        for (int i = 0; i < componentCount_; i++) {
            const Component& c = components_[i];
            const int row = y / (vMax_ / c.v);
            const uint8_t* src = c.plane.data() + static_cast<size_t>(row) * c.PlaneStride();
            const size_t across = static_cast<size_t>(hMax_ / c.h);
            if (across == 1) {
                rows[i] = src;
            } else {
                uint8_t* e = expanded[i].data();
                if (across == 2) {
                    for (size_t x = 0; x < width; x++) e[x] = src[x >> 1];
                } else {
                    for (size_t x = 0; x < width; x++) e[x] = src[x / across];
                }
                rows[i] = e;
            }
        }
        uint32_t* dst = pixels.data() + static_cast<size_t>(y) * width;
        switch (model) {
        case Model::Gray:
            for (size_t x = 0; x < width; x++) dst[x] = 0xFF000000u | (uint32_t(rows[0][x]) * 0x010101u);
            break;
        case Model::YCbCr:
            YccRow(rows, dst, width);
            break;
        case Model::Rgb:
            for (size_t x = 0; x < width; x++) dst[x] = PackArgb(255, rows[0][x], rows[1][x], rows[2][x]);
            break;
        case Model::Cmyk:
            for (size_t x = 0; x < width; x++) {
                const uint32_t k = rows[3][x] ^ ink;
                dst[x] = PackArgb(255, static_cast<uint8_t>(Mul255(rows[0][x] ^ ink, k)),
                                       static_cast<uint8_t>(Mul255(rows[1][x] ^ ink, k)),
                                       static_cast<uint8_t>(Mul255(rows[2][x] ^ ink, k)));
            }
            break;
        case Model::Ycck:
            YccRow(rows, dst, width);
            for (size_t x = 0; x < width; x++) {
                const uint32_t k = rows[3][x];
                const uint32_t p = dst[x];
                dst[x] = PackArgb(255, static_cast<uint8_t>(Mul255(255 - ((p >> 16) & 255), k)),
                                       static_cast<uint8_t>(Mul255(255 - ((p >> 8) & 255), k)),
                                       static_cast<uint8_t>(Mul255(255 - (p & 255), k)));
            }
            break;
        }
    }
    out.width = outWidth;
    out.height = outHeight;
    out.pixels = std::move(pixels);
    out.opaque = true;
}

// RGB samples of `width` x `height` as YCbCr (libjpeg's factors), chrominance at half the size: the means of four.
RAYOMD_COLD void ConvertRgb(const uint8_t* const (&rgb)[3], int width, int height, std::vector<uint8_t> (&ycc)[3]) {
    const int halfWidth = (width + 1) / 2, halfHeight = (height + 1) / 2;
    const size_t pixels = static_cast<size_t>(width) * static_cast<size_t>(height);
    ycc[0].resize(pixels);
    for (size_t i = 0; i < pixels; i++) ycc[0][i] = static_cast<uint8_t>((19595 * rgb[0][i] + 38470 * rgb[1][i] + 7471 * rgb[2][i] + 32768) >> 16);
    for (int k = 1; k < 3; k++) ycc[k].reserve(static_cast<size_t>(halfWidth) * static_cast<size_t>(halfHeight));
    for (int y = 0; y < height; y += 2) {
        for (int x = 0; x < width; x += 2) {
            int sum[3] = {};
            int count = 0;
            for (int v = y; v < std::min(height, y + 2); v++) {
                for (int u = x; u < std::min(width, x + 2); u++, count++) {
                    for (int k = 0; k < 3; k++) sum[k] += rgb[k][static_cast<size_t>(v) * static_cast<size_t>(width) + static_cast<size_t>(u)];
                }
            }
            const int whole = count * 65536;
            const auto mean = [whole](int value) { return static_cast<uint8_t>(std::min(255, (value + 128 * whole + whole / 2) / whole)); };
            ycc[1].push_back(mean(-11059 * sum[0] - 21709 * sum[1] + 32768 * sum[2]));
            ycc[2].push_back(mean(32768 * sum[0] - 27439 * sum[1] - 5329 * sum[2]));
        }
    }
}

// The rows of a plane as its columns, a tile at a time.
RAYOMD_COLD void Transpose(int width, int height, std::vector<uint8_t>& plane) {
    constexpr int kTile = 32;
    std::vector<uint8_t> turned(plane.size());
    for (int top = 0; top < height; top += kTile) {
        for (int left = 0; left < width; left += kTile) {
            for (int y = top; y < std::min(height, top + kTile); y++) {
                const uint8_t* const in = plane.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
                for (int x = left; x < std::min(width, left + kTile); x++) turned[static_cast<size_t>(x) * static_cast<size_t>(height) + static_cast<size_t>(y)] = in[x];
            }
        }
    }
    plane.swap(turned);
}

RAYOMD_COLD bool Decoder::ToPhoto(const PhotoTarget& target, std::string& out) {
    target_ = &target;
    if (!Run() || componentCount_ == 4 || Cancelled()) return false;
    const uint8_t* planes[3] = {};
    for (int i = 0; i < componentCount_; i++) {
        PlaneScaler& scaler = components_[i].scaler;
        if (scaler.plane.empty() && !StartScaler(components_[i])) return false;   // the file ends before its scan
        scaler.Finish();
        if (target.orientation >= 5) Transpose(scaler.width, scaler.height, scaler.plane);
        planes[i] = scaler.plane.data();
    }
    std::vector<uint8_t> ycc[3];
    if (Rgb()) {
        ConvertRgb(planes, target.width, target.height, ycc);
        for (int i = 0; i < 3; i++) planes[i] = ycc[i].data();
    }
    // The file's divisors as the upright picture has them; those of Cb and Cr where both are as coarse.
    uint16_t least[2][64] = {};
    const bool own = target.ownDivisors && !Rgb();
    for (int i = 0; own && i < 64; i++) {
        const int at = target.orientation >= 5 ? i % 8 * 8 + i / 8 : i;
        least[0][i] = components_[0].quant[at];
        if (componentCount_ == 3) least[1][i] = std::min(components_[1].quant[at], components_[2].quant[at]);
    }
    return EncodeJpeg(planes, target.width, target.height, target.quality, target.segments, out, target.cancel, own ? least : nullptr);
}

RAYOMD_COLD bool Decoder::ToTurned(const PhotoTarget& target, std::string& out) {
    target_ = &target;
    keepLevels_ = true;
    if (!Run() || cut_ || componentCount_ == 4 || Rgb()) return false;
    LevelPlane planes[3];
    for (int i = 0; i < componentCount_; i++) {
        const Component& c = components_[i];
        if (!c.latched) return false;   // no scan had it
        planes[i] = { c.coefficients.data(), c.quant, c.h, c.v, c.blocksW, c.blocksH };
    }
    return TurnLevels(planes, componentCount_, width_, height_, target.orientation, target.segments, out, target.cancel);
}

} // namespace

bool ShrinkPhoto(const uint8_t* data, size_t size, const PhotoTarget& target, std::string& out) {
    return Decoder(data, size, 0).ToPhoto(target, out);
}

bool TurnPhoto(const uint8_t* data, size_t size, const PhotoTarget& target, std::string& out) {
    return Decoder(data, size, 0).ToTurned(target, out);
}

bool DecodeJpeg(const uint8_t* data, size_t size, Image& out, int shift) {
    Decoder decoder(data, size, shift < 0 || shift > 3 ? 0 : shift);
    if (!decoder.Run()) return false;
    decoder.ToImage(out);
    return true;
}

} // namespace RayoMd::Raster
