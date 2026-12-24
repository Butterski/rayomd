// SPDX-License-Identifier: Apache-2.0
// The JPEG decoder (see jpeg.h). Written from ITU-T T.81 (the marker syntax of annex B, the
// Huffman decoding of annex F and the progressive procedures of annex G), with libjpeg's
// conventions where T.81 leaves a choice: the Adobe APP14 colour transform, refusing a Huffman
// table that uses an all-ones code, quantization tables latched at a component's first scan.
#include "jpeg.h"

#include "jpeg_bits.h"
#include "jpeg_encode.h"
#include "jpeg_kernels.h"
#include "plane_scale.h"
#include "../common/compiler.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace RayoMd::Raster {
namespace {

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
constexpr int kMaxMcuBlocks = 10;    // T.81 B.2.3

// Where a block's coefficients go, by the place k of the next one in zigzag order: at[k] is the k-1st's. Behind an end of block, whose
// k has HuffmanTable::kEnds more, the same; those past the last place, by two runs of zeros at most, go to that.
struct Order {
    static constexpr int kMost = 64 + 2 * 16;
    uint8_t at[HuffmanTable::kEnds + kMost] = {};
    template <typename Place>
    constexpr explicit Order(const Place& place) {
        for (int k = 1; k < kMost; k++) at[k] = at[HuffmanTable::kEnds + k] = static_cast<uint8_t>(place(k < 64 ? k - 1 : 63));
    }
};
constexpr Order kZigzagOrder([](int k) { return k; });
constexpr Order kNaturalOrder([](int k) { return kNaturalPlaces[k]; });
constexpr Order kScalerOrder([](int k) { return PlaneScaler::Place(kNaturalPlaces[k]); });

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
    HuffmanTable* dcCodes = nullptr;   // of the current scan
    HuffmanTable* acCodes = nullptr;
    // Of a progressive file, or a photo that is turned: the levels of blocksW * blocksH blocks, 64 each in zigzag order; which of
    // a block's are there and not 0, a bit each (the others were never written); and the DCs, apart from them.
    std::vector<int16_t, Memory::LargeRoomAllocator<int16_t>> levels;
    std::vector<uint64_t> places;
    std::vector<int16_t> dcs;
    std::vector<uint8_t> plane;         // blocksW * side by blocksH * side samples
    PlaneScaler scaler;                 // for a photo that is reduced, instead of the plane
    bool scanned = false;               // by a sequential scan of a photo
    int shift = 0;                      // each block keeps side = 8 >> shift samples per axis

    int Side() const { return 8 >> shift; }
    size_t Index(int bx, int by) const { return static_cast<size_t>(by) * static_cast<size_t>(blocksW) + static_cast<size_t>(bx); }
    size_t PlaneStride() const { return static_cast<size_t>(blocksW) * static_cast<size_t>(Side()); }
};

enum class ScanMode { Sequential, DcFirst, DcRefine, AcFirst, AcRefine };

// Some rows of a scan's MCUs, whose bytes begin at `start`, behind so many restart markers.
struct StrandRows {
    int first;
    int end;
    size_t start;
    int restarts;
};
// What a thread knows while it reads such rows.
struct Strand {
    Strand(const uint8_t* data, size_t size) : bytes(data, size) {}

    StrandRows rows = {};
    ScanBytes bytes;
    bool cut = false;         // the file ended within the rows
    int eobRun = 0;
    int dcs[4] = {};          // the last DC of each component
    PlaneScaler::Part parts[4];
};

class Decoder {
public:
    Decoder(const uint8_t* data, size_t size, int shift) : data_(data), size_(size), shift_(shift) {}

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
    template <typename DecodeBlock>
    bool Scan(const DecodeBlock& decode);
    template <typename DecodeBlock>
    bool Rows(Strand& strand, const DecodeBlock& decode);
    bool Restart(const ScanBytes& bytes, int restarts, size_t& pos) const;
    bool Divide(std::vector<StrandRows>& all);
    static bool Difference(BitReader& in, const HuffmanTable& codes, int& dc);
    template <bool kKept, bool kRuns = false>
    bool Coefficients(BitReader& in, const HuffmanTable& codes, int k, int last, const Order& order, int16_t* block, uint64_t& places, int& eobRun) const;
    bool Refine(BitReader& in, const HuffmanTable& codes, int16_t* levels, uint64_t& places, int& eobRun) const;
    bool DecodeSequential();
    bool StartScaler(Component& c);
    bool Rgb() const { return componentCount_ == 3 && adobe_ && adobeTransform_ == 0; }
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

    std::string profile_;   // PhotoTarget::keepProfile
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
    // their `levels`, as a progressive file's do.
    const PhotoTarget* target_ = nullptr;
    bool keepLevels_ = false;
    bool Scales() const { return Photo() && !progressive_ && !keepLevels_; }
    bool Photo() const { return target_ != nullptr; }
    bool Cancelled() const { return target_ != nullptr && target_->cancel != nullptr && target_->cancel->load(std::memory_order_relaxed); }
    // Samples of RGB by their components' names alone, which this decoder takes for YCbCr.
    bool NamedRgb() const {
        return componentCount_ == 3 && !adobe_ && !jfif_ && components_[0].id == 'R' && components_[1].id == 'G' && components_[2].id == 'B';
    }

    // The current scan.
    int scanCount_ = 0;
    int scanComponents_[4] = {};
    int ss_ = 0;
    int se_ = 63;
    int ah_ = 0;
    int al_ = 0;
    ScanMode mode_ = ScanMode::Sequential;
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
        case 0xE2:  // APP2: of an ICC profile kept with its marker (iPhones write Display P3)
            if (target_ != nullptr && target_->keepProfile && !allocated_ && n >= 12 && std::memcmp(s, "ICC_PROFILE", 12) == 0) {
                profile_.append("\xFF\xE2", 2);
                profile_.append(reinterpret_cast<const char*>(s) - 2, n + 2);
            }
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
            quant_[slot][kNaturalPlaces[k]] =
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
        if (!(tableClass ? ac_ : dc_)[slot].Build(counts, counts + 16, total)) return false;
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
        const int dcSlot = s[2 + 2 * i] >> 4, acSlot = s[2 + 2 * i] & 15;
        if (dcSlot > 3 || acSlot > 3) return false;
        c.dcCodes = &dc_[dcSlot];
        c.acCodes = &ac_[acSlot];
        blocksPerMcu += c.h * c.v;
    }
    if (scanCount_ > 1 && blocksPerMcu > kMaxMcuBlocks) return false;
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
        if ((needsDc && !c.dcCodes->defined) || (needsAc && !c.acCodes->defined)) return false;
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
            c.levels.resize(count * 64);
            c.places.assign(count, 0);
            c.dcs.assign(count, 0);
        } else if (!Photo()) {
            c.plane.assign(count * static_cast<size_t>(c.Side() * c.Side()), 128);
        }
        maxWork_ += static_cast<uint64_t>(Photo() ? kMaxPhotoPasses : kMaxPasses) * 64 * count;
    }
    allocated_ = true;
    return true;
}

bool Decoder::DecodeScan() {
    // The coefficients this scan visits. A progressive scan costs its band in every block whatever
    // its data says (an end-of-band run of 32767 blocks is a few bits), so the sum over the scans is
    // what bounds the work, not the data size.
    uint64_t blocks = 0;
    for (int i = 0; i < scanCount_; i++) {
        Component& c = components_[scanComponents_[i]];
        blocks += scanCount_ == 1 ? static_cast<uint64_t>(c.widthBlocks) * static_cast<uint64_t>(c.heightBlocks)
                                  : static_cast<uint64_t>(c.blocksW) * static_cast<uint64_t>(c.blocksH);
        if (ss_ == 0 && ah_ == 0) c.dcCodes->MakeLook(HuffmanTable::Kind::Dc);
        if (se_ != 0) c.acCodes->MakeLook(ah_ != 0 ? HuffmanTable::Kind::Refining : progressive_ ? HuffmanTable::Kind::First : HuffmanTable::Kind::Ac);
    }
    work_ += blocks * static_cast<uint64_t>(se_ - ss_ + 1);
    if (work_ > maxWork_) return false;
    switch (mode_) {
    case ScanMode::Sequential:
        return DecodeSequential();
    case ScanMode::DcFirst:
        return Scan([this](Strand& strand, BitReader& in, int index, int bx, int by) {
            Component& c = components_[index];
            if (!Difference(in, *c.dcCodes, strand.dcs[index])) return false;
            c.dcs[c.Index(bx, by)] = Saturate16(strand.dcs[index] * (1 << al_));
            return true;
        });
    case ScanMode::DcRefine:
        return Scan([this](Strand&, BitReader& in, int index, int bx, int by) {
            Component& c = components_[index];
            in.Refill();
            int16_t& dc = c.dcs[c.Index(bx, by)];
            dc = static_cast<int16_t>(dc | static_cast<int>(in.Take(1)) << al_);
            return true;
        });
    case ScanMode::AcFirst:
        return Scan([this](Strand& strand, BitReader& in, int index, int bx, int by) {
            if (strand.eobRun > 0) {
                strand.eobRun--;
                return true;
            }
            Component& c = components_[index];
            const size_t at = c.Index(bx, by);
            return Coefficients<true, true>(in, *c.acCodes, ss_, se_, kZigzagOrder, c.levels.data() + at * 64, c.places[at], strand.eobRun);
        });
    default:
        return Scan([this](Strand& strand, BitReader& in, int index, int bx, int by) {
            Component& c = components_[index];
            const size_t at = c.Index(bx, by);
            return Refine(in, *c.acCodes, c.levels.data() + at * 64, c.places[at], strand.eobRun);
        });
    }
}

// The blocks of the current scan, each by decode(strand, in, component, column, row): on several threads where the photo has a
// crew and the scan's restart markers say where its rows begin.
template <typename DecodeBlock>
bool Decoder::Scan(const DecodeBlock& decode) {
    std::vector<StrandRows> all;
    if (Divide(all)) {
        struct Work {
            Decoder& decoder;
            const DecodeBlock& decode;
            const std::vector<StrandRows>& all;
            std::atomic<size_t> next{ 0 };
            std::atomic<bool> failed{ false };
        } work{ *this, decode, all };
        target_->crew->Run([](void* context) {
            Work& shared = *static_cast<Work*>(context);
            const std::unique_ptr<Strand> strand(new Strand(shared.decoder.data_, shared.decoder.size_));
            for (size_t i = shared.next++; i < shared.all.size() && !shared.failed; i = shared.next++) {
                strand->rows = shared.all[i];
                if (!shared.decoder.Rows(*strand, shared.decode)) shared.failed = true;
            }
        }, &work);
        return !work.failed;
    }
    Strand strand(data_, size_);
    strand.rows = { 0, scanCount_ == 1 ? components_[scanComponents_[0]].heightBlocks : mcusY_, pos_, 0 };
    if (!Rows(strand, decode)) return false;
    cut_ = strand.cut;
    pos_ = strand.bytes.Marker();
    return true;
}

// The rows of a scan in parts for several threads, by its restart markers, of which pos_ is then behind the last. False, with
// nothing done, for a scan that one has to read: one whose intervals are no whole rows, or that lacks a marker.
bool Decoder::Divide(std::vector<StrandRows>& all) {
    constexpr int kParts = 16;
    const Component& single = components_[scanComponents_[0]];
    const int across = scanCount_ == 1 ? single.widthBlocks : mcusX_, down = scanCount_ == 1 ? single.heightBlocks : mcusY_;
    if (!Photo() || target_->crew == nullptr || progressive_ || restartInterval_ == 0 || restartInterval_ % across != 0) return false;
    const int rows = restartInterval_ / across, intervals = (down + rows - 1) / rows;
    const int each = (intervals + kParts - 1) / kParts;
    size_t at = pos_;
    all.push_back({ 0, 0, at, 0 });
    for (int interval = 1;; interval++) {
        // The marker behind this interval, past fill bytes.
        const void* found = nullptr;
        while ((found = std::memchr(data_ + at, 0xFF, size_ - at)) != nullptr) {
            at = static_cast<size_t>(static_cast<const uint8_t*>(found) - data_);
            while (at < size_ && data_[at] == 0xFF) at++;
            if (at < size_ && data_[at] != 0) break;
        }
        if (found == nullptr || at >= size_) return false;
        if (interval == intervals) break;
        if (data_[at] != 0xD0 + ((interval - 1) & 7)) return false;
        at++;
        if (interval % each != 0) continue;
        all.back().end = interval * rows;
        all.push_back({ interval * rows, 0, at, interval });
    }
    all.back().end = down;
    pos_ = at - 1;
    return true;
}

// The MCUs of a strand's rows. True too where the file ends within them.
template <typename DecodeBlock>
bool Decoder::Rows(Strand& strand, const DecodeBlock& decode) {
    struct Unit {   // a block of an MCU
        int component;
        int across, down;   // blocks from one MCU to the next
        int x, y;
    };
    Unit units[kMaxMcuBlocks];
    int count = 0;
    int mcusX = mcusX_;
    for (int i = 0; i < scanCount_; i++) {
        const int index = scanComponents_[i];
        const Component& c = components_[index];
        const bool alone = scanCount_ == 1;   // a block an MCU, of the picture alone
        const int h = alone ? 1 : c.h, v = alone ? 1 : c.v, rows = alone ? c.heightBlocks : mcusY_;
        if (alone) mcusX = c.widthBlocks;
        for (int n = 0; n < h * v; n++) units[count++] = { index, h, v, n % h, n / h };
        strand.dcs[index] = 0;
        if (Scales()) strand.parts[index].Begin(c.scaler, strand.rows.first * v, strand.rows.end == rows ? c.blocksH : strand.rows.end * v, v);
    }
    strand.eobRun = 0;
    int restarts = strand.rows.restarts;
    BitReader in = strand.bytes.Start(strand.rows.start);
    int untilRestart = restartInterval_;
    // The rows of MCUs above `my` have come; at the end, all there are.
    const auto done = [&](int my) {
        for (int n = 0; Scales() && n < count; n++) {
            Component& c = components_[units[n].component];
            c.scaler.RowsDone(strand.parts[units[n].component], my < strand.rows.end ? my * units[n].down : c.blocksH);
        }
    };
    for (int my = strand.rows.first; my < strand.rows.end; my++) {
        if (Cancelled()) return false;
        done(my);
        for (int mx = 0; mx < mcusX; mx++) {
            if (restartInterval_ != 0 && untilRestart-- == 0) {
                size_t pos = 0;
                if (!Restart(strand.bytes, restarts++, pos)) {
                    strand.cut = strand.bytes.Marker() + 1 >= size_;
                    done(strand.rows.end);
                    return strand.cut;
                }
                in = strand.bytes.Start(pos);
                std::fill(strand.dcs, strand.dcs + 4, 0);
                strand.eobRun = 0;
                untilRestart = restartInterval_ - 1;
            }
            strand.bytes.Ready(in);
            bool decoded = true;
            for (const Unit* unit = units; decoded && unit != units + count; unit++) {
                decoded = decode(strand, in, unit->component, mx * unit->across + unit->x, my * unit->down + unit->y);
            }
            if (!decoded || strand.bytes.Left(in) < 0) {
                strand.cut = strand.bytes.CutShort(in);
                done(strand.rows.end);
                return strand.cut;
            }
        }
    }
    done(strand.rows.end);
    return true;
}

// Where the interval behind `bytes` begins; false where the marker before it is not the one that is due.
bool Decoder::Restart(const ScanBytes& bytes, int restarts, size_t& pos) const {
    pos = bytes.Marker();
    while (pos < size_ && data_[pos] == 0xFF) pos++;
    return pos < size_ && data_[pos++] == 0xD0 + (restarts & 7);
}

// The DC of a component's next block, `dc` its last one's.
RAYOMD_HOT_INLINE bool Decoder::Difference(BitReader& in, const HuffmanTable& codes, int& dc) {
    in.Refill();
    const HuffmanTable::Entry entry = codes.Look(in);
    if (HuffmanTable::Bits(entry) != 0) {
        in.Drop(HuffmanTable::Bits(entry));
        dc += HuffmanTable::Value(entry);
    } else {
        const int size = codes.Symbol(in, entry);
        if (size < 0 || size > 15) return false;
        if (size != 0) dc += in.TakeSigned(static_cast<uint32_t>(size));
    }
    return dc >= -32768 && dc <= 32767;
}

// The AC coefficients of a block from `k` to `last`, each to its place in `block` by `order`. kKept: of a block that is kept, those
// that are not 0 into `places` too; in others the places that have none may get a 0. kRuns: of a progressive file's first scan of
// them, times 2^al_, where an end of block may stand for those of the next eobRun blocks too. Zeros past the end are its end, as in
// libjpeg.
template <bool kKept, bool kRuns>
RAYOMD_HOT_INLINE bool Decoder::Coefficients(BitReader& in, const HuffmanTable& codes, int k, int last, const Order& order, int16_t* block,
    uint64_t& places, int& eobRun) const {
    uint64_t found = 0;
    uint64_t foundBefore = 0, bitsBefore = 0;   // the last entry
    HuffmanTable::Entry entry = 0;
    const auto put = [&](int value) RAYOMD_HOT_LAMBDA {
        int16_t& to = block[order.at[k]];
        // Other scans may have been at a progressive file's places, and have been at those behind the last.
        if (!kRuns) to = static_cast<int16_t>(value);
        else if (value != 0 && k % HuffmanTable::kEnds <= last + 1) to = Saturate16(value * (1 << al_));
        if (kKept) found |= uint64_t(value != 0) << ((k - 1) & 63);
    };
    // The next entry; false for one that takes no bits.
    const auto whole = [&]() RAYOMD_HOT_LAMBDA {
        entry = codes.Look(in);
        if (HuffmanTable::Bits(entry) == 0) return false;
        bitsBefore = in.bits;
        if (kKept) foundBefore = found;
        in.Drop(HuffmanTable::Bits(entry));
        // Without a second one its place is the first's, which is written last.
        const int first = k + HuffmanTable::Step(entry), second = first + HuffmanTable::SecondStep(entry);
        k = second;
        put(HuffmanTable::SecondValue(entry));
        k = first;
        put(HuffmanTable::Value(entry));
        k = second;
        return true;
    };
    bool good = true;
    for (bool one = false; k <= last;) {
        // The 56 bits are enough for two entries and a symbol that has none, with its value.
        in.Refill();
        if (!one && whole() && k <= last && whole() && k <= last && whole() && k <= last) continue;
        if (k > last) {
            // An end of the block's own, behind its coefficients, or its last place.
            if (k > HuffmanTable::kEnds ? k <= HuffmanTable::kEnds + last : k == last + 1) break;
            // The entry may have more in it than the block, whose last place no end follows: once more, a symbol at a time.
            k -= HuffmanTable::Step(entry) + HuffmanTable::SecondStep(entry);
            found = foundBefore;
            in.bits = bitsBefore;
            in.count += HuffmanTable::Bits(entry);
            entry = 0;
            one = true;
        }
        const int symbol = codes.Symbol(in, entry), zeros = symbol >> 4;
        const uint32_t extra = static_cast<uint32_t>(symbol) & 15;
        entry = 0;
        good = symbol >= 0;
        if (!good) break;
        if (extra != 0) {
            const int value = in.TakeSigned(extra);
            k += zeros + 1;
            good = k <= last + 1;
            if (!good) break;
            put(value);
        } else if (zeros == 15) {
            k += 16;
        } else {
            if (kRuns && zeros != 0) eobRun = (1 << zeros) - 1 + static_cast<int>(in.Take(static_cast<uint32_t>(zeros)));
            break;
        }
    }
    if (kKept) places |= found;
    return good;
}

// A further bit of a block's coefficients from ss_ to se_ (T.81 G.1.2.3): one for each that is there already, and new ones after
// so many places that have none.
RAYOMD_HOT_INLINE bool Decoder::Refine(BitReader& in, const HuffmanTable& codes, int16_t* levels, uint64_t& places, int& eobRun) const {
    const int last = se_, shift = al_;
    uint64_t there = places & ~uint64_t(0) >> (63 - last);
    int k = ss_;
    // A bit for each coefficient of `some`, whose lowest place is k.
    const auto correct = [&](uint64_t some) RAYOMD_HOT_LAMBDA {
        in.Refill();
        for (int n = 0; some != 0; some &= some - 1) {
            int16_t& level = levels[k + LowestBit(some)];
            const int sign = level >> 15;
            const int more = static_cast<int>(in.Take(1)) << shift & ~level;
            level = static_cast<int16_t>(level + ((more ^ sign) - sign));
            if (++n == 56) in.Refill();
        }
    };
    while (eobRun == 0 && k <= last) {
        in.Refill();
        const HuffmanTable::Entry entry = codes.Look(in);
        int zeros = HuffmanTable::Step(entry) - 1;
        int value = HuffmanTable::Value(entry) * (1 << shift);
        if (HuffmanTable::Bits(entry) != 0) {
            in.Drop(HuffmanTable::Bits(entry));
            if (zeros >= HuffmanTable::kEnds) {
                eobRun = 1;
                break;
            }
        } else {
            const int symbol = codes.Symbol(in, entry);
            if (symbol < 0 || (symbol & 15) > 1) return false;
            zeros = symbol >> 4;
            value = 0;
            if ((symbol & 15) != 0) {
                value = in.TakeSigned(1) * (1 << shift);
            } else if (zeros != 15) {
                eobRun = 1 << zeros;
                if (zeros != 0) eobRun += static_cast<int>(in.Take(static_cast<uint32_t>(zeros)));
                break;
            }
        }
        const uint64_t ahead = there >> k;
        int place = k + zeros;
        if ((ahead & ((uint64_t(2) << zeros) - 1)) != 0) {
            // Some of these places are taken.
            uint64_t empty = ~ahead;
            for (; zeros != 0; zeros--) empty &= empty - 1;
            place = empty != 0 ? k + LowestBit(empty) : 64;
            correct(ahead & ((empty & (~empty + 1)) - 1));
        }
        k = place + 1;
        if (value == 0) continue;
        if (place > last) return false;
        levels[place] = static_cast<int16_t>(value);
        there |= uint64_t(1) << place;
        places |= uint64_t(1) << place;
    }
    if (eobRun > 0) {
        if (there >> k != 0) correct(there >> k);
        eobRun--;
    }
    return true;
}

// The one scan of a sequential file that a component has; of a photo, whose scalers let the first rows go before the last come, no
// second one.
bool Decoder::DecodeSequential() {
    for (int i = 0; Photo() && i < scanCount_; i++) {
        Component& c = components_[scanComponents_[i]];
        if (c.scanned || (Scales() && !StartScaler(c))) return false;
        c.scanned = true;
    }
    if (keepLevels_) {
        return Scan([this](Strand& strand, BitReader& in, int index, int bx, int by) {
            Component& c = components_[index];
            if (!Difference(in, *c.dcCodes, strand.dcs[index])) return false;
            const size_t at = c.Index(bx, by);
            c.dcs[at] = static_cast<int16_t>(strand.dcs[index]);
            return Coefficients<true>(in, *c.acCodes, 1, 63, kZigzagOrder, c.levels.data() + at * 64, c.places[at], strand.eobRun);
        });
    }
    if (Photo()) {
        return Scan([this](Strand& strand, BitReader& in, int index, int bx, int by) {
            const Component& c = components_[index];
            alignas(32) int16_t block[64] = {};
            uint64_t none = 0;
            if (!Difference(in, *c.dcCodes, strand.dcs[index]) || !Coefficients<false>(in, *c.acCodes, 1, 63, kScalerOrder, block, none, strand.eobRun)) return false;
            block[0] = static_cast<int16_t>(strand.dcs[index]);
            c.scaler.Block(strand.parts[index], block, bx, by);
            return true;
        });
    }
    return Scan([this](Strand& strand, BitReader& in, int index, int bx, int by) {
        Component& c = components_[index];
        alignas(16) int16_t block[64] = {};
        uint64_t none = 0;
        if (!Difference(in, *c.dcCodes, strand.dcs[index]) || !Coefficients<false>(in, *c.acCodes, 1, 63, kNaturalOrder, block, none, strand.eobRun)) return false;
        block[0] = static_cast<int16_t>(strand.dcs[index]);
        Dequantize(block, c.quant);
        Store(c, block, bx, by);
        return true;
    });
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
        // Without a scan or with divisors no picture has, a photo's component stays grey.
        const bool shown = !Photo() || StartScaler(c);
        PlaneScaler::Part part;
        if (Photo() && shown) part.Begin(c.scaler, 0, c.blocksH, 1);
        if (!Photo()) c.plane.assign(c.PlaneStride() * static_cast<size_t>(c.blocksH) * static_cast<size_t>(c.Side()), 0);
        const int16_t* levels = c.levels.data();
        for (int by = 0; shown && by < c.blocksH && !Cancelled(); by++) {
            if (Photo()) c.scaler.RowsDone(part, by);
            for (int bx = 0; bx < c.blocksW; bx++, levels += 64) {
                const size_t at = c.Index(bx, by);
                alignas(32) int16_t block[64] = {};
                block[0] = c.dcs[at];
                const Order& order = Photo() ? kScalerOrder : kNaturalOrder;
                for (uint64_t left = c.places[at]; left != 0; left &= left - 1) {
                    const int k = LowestBit(left);
                    block[order.at[k + 1]] = levels[k];
                }
                if (Photo()) {
                    c.scaler.Block(part, block, bx, by);
                } else {
                    Dequantize(block, c.quant);
                    Store(c, block, bx, by);
                }
            }
        }
        if (Photo() && shown) c.scaler.RowsDone(part, c.blocksH);
        decltype(c.levels)().swap(c.levels);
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

RAYOMD_COLD bool Decoder::ToPhoto(const PhotoTarget& target, std::string& out) {
    target_ = &target;
    if (!Run() || componentCount_ == 4 || Cancelled()) return false;
    const uint8_t* planes[3] = {};
    for (int i = 0; i < componentCount_; i++) {
        PlaneScaler& scaler = components_[i].scaler;
        if (scaler.plane.empty() && !StartScaler(components_[i])) return false;   // the file ends before its scan
        scaler.Finish();
        if (target.orientation >= 5) {
            std::vector<uint8_t> turned(scaler.plane.size());
            TransposePlane(scaler.plane.data(), static_cast<size_t>(scaler.width), static_cast<size_t>(scaler.height), turned.data());
            scaler.plane.swap(turned);
        }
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
    return EncodeJpeg(planes, target.width, target.height, target.quality, profile_, out, target.cancel, own ? least : nullptr);
}

RAYOMD_COLD bool Decoder::ToTurned(const PhotoTarget& target, std::string& out) {
    target_ = &target;
    keepLevels_ = true;
    if (!Run() || cut_ || componentCount_ == 4 || Rgb()) return false;
    LevelPlane planes[3];
    for (int i = 0; i < componentCount_; i++) {
        const Component& c = components_[i];
        if (!c.latched) return false;   // no scan had it
        planes[i] = { c.levels.data(), c.places.data(), c.dcs.data(), c.quant, c.h, c.v, c.blocksW, c.blocksH };
    }
    return TurnLevels(planes, componentCount_, width_, height_, target.orientation, profile_, out, target.cancel);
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
