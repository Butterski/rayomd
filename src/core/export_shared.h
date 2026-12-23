// SPDX-License-Identifier: Apache-2.0

#pragma once

// What the outputs without pages of RayoMD's own share (EPUB, DOCX, PPTX, ODT, HTML;
// docs/development/native_*.md): colours as they are written, a file's anchors and the external
// links a reader takes, image types by their bytes, a package's date and identifier, and the ZIP of
// a package's entries, deflated on the helper threads. Built at -Os.

#include "rayomd/tiny_pdf.h"
#include "anchors.h"
#include "contents.h"
#include "front_matter.h"
#include "markdown_parser.h"
#include "packed_parts.h"
#include "style_colors.h"
#include "xml_text.h"
#include "zip_writer.h"
#include "../common/file_pieces.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal {

// What a package may hold: its entries' bytes before the ZIP (BuildError::OutputTooLarge past it),
// and its media files (images, diagrams, formulas, fonts; past it a formula shows its source, a
// diagram its code and an image its alt text), within the ZIP's 65,000 entries.
constexpr size_t kMaxOutputBytes = size_t(1) << 30;
constexpr size_t kMaxMediaFiles = 50000;

// Whether a build's cancel flag (PdfOptions::cancel) is set.
inline bool CancelSet(const std::atomic<bool>* cancel) {
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

// ---- colours ----------------------------------------------------------------------------------
// "#rrggbb".
void AppendColor(std::string& out, uint32_t rgb);
// "RRGGBB", as WordprocessingML's colour values.
void AppendHexColor(std::string& out, uint32_t rgb);
// --black-text: the "#rrggbb" and "#rgb" colours in a diagram's attribute values as greys.
std::string GreySvgColors(const std::string& svg);
// The colour a formula is given in text of `rgb`: 0, for none, where that is as good as black, which
// formulas are.
uint32_t FormulaColor(uint32_t rgb);
// What the styles of alerts and callouts are called in a DOCX and an ODT, by Block::alert.
inline constexpr char kAlertStyles[][10] = { "", "Note", "Tip", "Important", "Warning", "Caution", "Hint", "Cite" };
// What the widest number of the list items [begin, end) of `blocks` takes with its full stop and a blank in text of `size`.
double NumberRoom(const std::vector<Block>& blocks, size_t begin, size_t end, const PdfOptions& options, double size);

// ---- text -------------------------------------------------------------------------------------
// A heading's text without footnote marks and formula delimiters: what its slug and a package's
// fallback title are made of.
std::string HeadingText(const Block& block);
// Whether `text` keeps a character other than white space once written as XML (AppendXmlText
// drops controls): a title, creator or subject may not be empty.
bool HasText(std::string_view text);
// The text of the first heading at any depth (HeadingText) that has some.
bool FirstHeading(const std::vector<Block>& blocks, std::string& out);
// The note number of a heading or cell formula that is kNoteMark and digits, 0 for none.
size_t NoteMarkNumber(std::string_view segment);
// fn(block) for each of `blocks` and, after each, its children, at any depth.
template <typename Fn>
void WalkBlocks(const std::vector<Block>& blocks, const Fn& fn) {
    for (const Block& block : blocks) {
        fn(block);
        WalkBlocks(block.children, fn);
    }
}

// A code block's text as it is written: without a byte order mark, a CR before a LF (a copy into
// `scratch`, only of code that has one) and the last line's LF.
std::string_view CodeText(const Block& block, std::string& scratch);

// The first byte of `text` from `from` on that is not character data as it stands: a tab, LF or CR,
// and a blank after a blank (`blank`: the byte before `from` is one); else its size.
size_t TextBreak(std::string_view text, size_t from, bool blank);

// Text that is no code as Markdown's readers show it: a blank for each run of blanks, tabs and CRs, none
// where `blank` says that the line begins or a blank stands before it. LFs stay, for line breaks.
// `blank` is then that of what follows. A view of `text` when that has nothing to change and no LF,
// else `scratch`.
std::string_view FlowingText(std::string_view text, bool& blank, std::string& scratch);

// The first paragraph's text of note `number` (footnotes.cpp) without its number, "[N.](#^rN) ",
// for which an output's own note number stands.
std::string_view NoteBody(const Block& note, size_t number);

// ---- links ------------------------------------------------------------------------------------
// Whether a URL names its scheme ("https:", "mailto:"): one that does not is relative, and in a
// package would name a part of it.
bool HasScheme(std::string_view url);
// Whether a URL's authority is one epubcheck's URL parser takes: a host without the bytes a host may not
// hold, also percent-encoded (an IPv6 address in brackets), a port up to 65535, at most one '@'; a host
// without empty labels for a special scheme ("http://"), and something after any other's colon. Checkers
// refuse others ("http://localhost:PORT/" is no URL), so such a target stays text.
bool UsableAuthority(std::string_view url);
// An external URL as an attribute value: what a URL may not hold percent-encoded (white space,
// controls, bytes from 0x80, "<>\^`{|}", brackets after the authority, a '%' that starts no
// escape, a second '#').
void AppendExternalUrl(XmlTail& out, std::string_view url);
void AppendExternalUrl(std::string& out, std::string_view url);
// How many characters the URL has as AppendExternalUrl writes it, an "&amp;" counted as the one it is.
size_t ExternalUrlSize(std::string_view url);
// What "#fragment" names in a file, by the PDF's rules (HeadingTargets::ReserveFragment): "^N" its
// note N and "^rN" that note's first reference, "\x01N" entry N of the table of contents
// (`contents`, whose heading `headingTarget` gives), a heading's slug or an HTML id (as written,
// else as a slug), "" and "top" the file's top; `none` for anything else. `File` has `anchors` (by
// slug and id), `noteTargets`, `referenceTargets` and `top`.
template <typename File, typename HeadingTargetOf>
uint32_t FragmentTarget(const File& f, const std::vector<ContentsEntry>* contents, std::string_view written,
    const HeadingTargetOf& headingTarget, uint32_t none) {
    const std::string fragment = PercentDecoded(written);
    if (!f.noteTargets.empty() && !fragment.empty() && fragment[0] == '^') {
        const bool back = fragment.size() > 1 && fragment[1] == 'r';
        const std::string_view digits = std::string_view(fragment).substr(back ? 2 : 1);
        size_t number = 0;
        for (const char c : digits) {
            if (c < '0' || c > '9' || number > 1000000) return none;
            number = number * 10 + static_cast<size_t>(c - '0');
        }
        if (digits.empty() || number == 0 || number > f.noteTargets.size()) return none;
        return back ? f.referenceTargets[number - 1] : f.noteTargets[number - 1];
    }
    if (contents != nullptr && !fragment.empty() && fragment[0] == '\x01') {
        size_t entry = 0;
        for (size_t at = 1; at < fragment.size() && fragment[at] >= '0' && fragment[at] <= '9' && entry < 100000000; at++) {
            entry = entry * 10 + static_cast<size_t>(fragment[at] - '0');
        }
        return entry < contents->size() ? headingTarget((*contents)[entry].heading) : none;
    }
    auto found = f.anchors.find(fragment);
    if (found == f.anchors.end()) found = f.anchors.find(HeadingSlug(fragment));
    if (found != f.anchors.end()) return found->second;
    const bool top = fragment.empty() || (fragment.size() == 3 && (fragment[0] | 0x20) == 't' &&
        (fragment[1] | 0x20) == 'o' && (fragment[2] | 0x20) == 'p');
    return top ? f.top : none;
}

// What links may name in file `f`, as the PDF's HeadingTargets::Index finds it: every heading's
// anchor by GitHub's rules, a repeated one numbered "-1", "-2", ... skipping one another heading
// has; then every HTML id no heading has; then the notes and their first references. `make(kind,
// block, anchor)` gives the writer's target of each, in that order: 'h' a heading and 'a' an HTML
// id under their anchor, 'n' note N and 'r' its first reference (`block` the note, no anchor).
// `File` is FragmentTarget's, with `blocks` and `notes`; a heading of no letters or digits has the
// anchor `unnamed`.
template <typename File, typename Make>
void IndexAnchors(File& f, const Make& make, std::string_view unnamed = {}) {
    std::unordered_map<std::string, int> repeats;
    const auto heading = [&](const Block& block) {
        if (block.type != BlockType::Heading) return;
        std::string anchor = HeadingSlug(HeadingText(block));
        if (anchor.empty()) anchor = unnamed;
        auto added = f.anchors.try_emplace(std::move(anchor), 0);   // moves `anchor` only when it takes it
        if (!added.second) {
            const std::string base = std::move(anchor);
            int& repeat = repeats[base];
            do {
                added = f.anchors.try_emplace(base + '-' + std::to_string(++repeat), 0);
            } while (!added.second);
        }
        added.first->second = make('h', block, added.first->first);
    };
    const auto anchor = [&](const Block& block) {
        if (block.type != BlockType::Anchor || block.text.empty()) return;
        const auto added = f.anchors.try_emplace(block.text, 0);
        if (added.second) added.first->second = make('a', block, block.text);
    };
    WalkBlocks(*f.blocks, heading);
    if (f.notes == nullptr) {
        WalkBlocks(*f.blocks, anchor);
        return;
    }
    WalkBlocks(f.notes->notes, heading);
    WalkBlocks(*f.blocks, anchor);
    WalkBlocks(f.notes->notes, anchor);
    for (const Block& note : f.notes->notes) {
        f.noteTargets.push_back(make('n', note, std::string()));
        f.referenceTargets.push_back(make('r', note, std::string()));
    }
}

// ---- images -----------------------------------------------------------------------------------
// The media type and extension of image bytes by their magic bytes (SVG: well-formed XML with an
// <svg> root, XmlWellFormed), or null for none a package can show. `stored`: compressed already.
const char* ImageType(std::string_view bytes, const char*& extension, bool& stored);
// What stands for an image that cannot be shown: its alt text, else its source, else "image".
std::string_view ImageFallbackText(const ImageSource& source, const std::string& alt);

// ---- metadata ---------------------------------------------------------------------------------
// A package's date, YYYY-MM-DDThh:mm:ssZ: the front matter's when it reads as a date, else
// SOURCE_DATE_EPOCH, else kNoDate. No clock enters a package.
constexpr char kNoDate[] = "2000-01-01T00:00:00Z";
std::string PackageDate(const DocumentMetadata& front);
// A version-5-style UUID of `source`'s SHA-256, "xxxxxxxx-xxxx-5xxx-[89ab]xxx-xxxxxxxxxxxx": the
// same source, the same identifier.
std::string NameBasedUuid(std::string_view source);
// A version-8 UUID (RFC 9562: made in a way of its own) of FileIdentifier's hash of `source`, "xxxxxxxx-xxxx-
// 8xxx-[89ab]xxx-xxxxxxxxxxxx": tells documents apart as a PDF's /ID does, 100 times faster than SHA-256
// without the CPU's help.
std::string ContentUuid(std::string_view source);

// --embed-fonts: a theme's font files, at most this much in all (EPUB, DOCX and ODT).
constexpr size_t kMaxFontBytes = size_t(32) << 20;

// ---- the ZIP ----------------------------------------------------------------------------------
// An entry deflated on a helper thread while its builder still writes it (a DOCX's document.xml,
// its largest): the builder hands over what it has written as it goes, the helper puts the pieces
// together and compresses each DEFLATE block once its bytes have come (RayoMd::Flate::
// PartStream), and the package takes the entry packed as ZipWriter::Pack packs it, the same
// bytes on any number of CPUs. Writing and deflating then overlap instead of following each other.
class EntryStream {
public:
    // A stream of about `expectedBytes`, when the process has a CPU to spare (one besides the
    // building thread for each stream, within the helper pool); else nullptr, and the entry is
    // packed with the others, or in a stream of this thread. Either kind forgets what it has compressed, so that
    // the entry takes some 450 KB of memory, whatever its size; with `whole` it keeps the bytes for Whole, for which
    // the helper takes the expected room at once.
    static std::unique_ptr<EntryStream> Start(size_t expectedBytes, const std::atomic<bool>* cancel, bool whole);
    // A stream that compresses each block on the building thread as its bytes come. No other part may be packed on
    // the thread before Complete.
    static std::unique_ptr<EntryStream> Here(const std::atomic<bool>* cancel, bool whole);
    virtual ~EntryStream() = default;

    // Takes what `written` holds but its last kKeepBytes, which stay for the builder to read back:
    // those taken are final. Swaps the buffer out: nothing is copied but the bytes kept. One of this thread
    // (Here) reads them where they are and leaves, besides, what the next block looks back at. Returns
    // the size `written` is to have at the next offer.
    virtual size_t Offer(std::string& written) = 0;
    // The rest of the entry, all of `rest`, which is left empty. Returns at once; the helper goes on. `head`: what
    // stands before all that was offered, where that is known only now (an ODT's automatic styles): DEFLATE blocks
    // of its own.
    virtual void Complete(std::string& rest, std::string&& head = std::string()) = 0;
    // The bytes handed over: the builder's count, without waiting.
    virtual size_t Size() const = 0;
    // The whole entry once complete: waits until it is packed (packs it here if no
    // helper took the stream). Not of a stream that forgets it.
    virtual const std::string& Whole() = 0;
    // The entry packed, compressed here if no helper took it; waits for the helper. False once
    // the build was cancelled.
    virtual bool Packed(ZipPacked& packed) = 0;

    // From here an entry has blocks enough to deflate before its end to pay for the helper: on
    // four CPUs fresh exports of 470 KB to 2.3 MB bodies took 7 to 26 % less time, while bodies of
    // about 220 KB that compress 20 to 37 times took up to 10 % more (2026-12-21).
    static constexpr size_t kStreamFromBytes = size_t(128) << 10;
    // What a builder writes between offers.
    static constexpr size_t kOfferStep = size_t(32) << 10;
    // What a builder writes between offers to a stream of its own thread (Here), several blocks: each turn from writing to
    // deflating and back finds the caches cold, which with every block took 3 % more cycles than the memory saved.
    static constexpr size_t kHereStep = size_t(256) << 10;
    // The most a builder's buffer needs until it goes to a stream: with room for as much it does not move.
    static constexpr size_t kBuilderRoom = kHereStep + (size_t(224) << 10);
    // What an offer leaves the builder: the end of a paragraph or a table it may still test.
    static constexpr size_t kKeepBytes = 16;
};

// A known piece of an entry's text (packed_parts.h): bytes [at, end) of its data, or, where at == end, left out of them.
struct KnownSpan {
    KnownPart part;
    bool copied;   // what follows is deflated copying from it (StartsWith): the package's entry has it too
    uint32_t at;
    uint32_t end;
};

// An entry's bytes on their way into the package (PackAhead): their packed form in the end.
struct AheadPart {
    std::string bytes;
    std::vector<KnownSpan> known;
    ZipPacked packed;
    size_t size = 0;
    bool valid = false;
};

// What a package's entries are made for.
enum class EntriesFor : uint8_t {
    Reading,   // a test, a viewer or the fuzz target reads each entry's bytes
    Packing,   // ZipPackage alone: a stream may forget what it has deflated
    Filing,    // the same, into a file: images may be read when that is written (PackageEntry::file)
};
inline EntriesFor EntriesOf(const RayoMd::File::Pieces& output) {
    return output.files ? EntriesFor::Filing : EntriesFor::Packing;
}

// A file of a package, before the ZIP: its bytes in `data`, or in `held` where something else keeps
// them too (a DOCX picture the process keeps, FormRasterizer::DrawSvg), which Bytes() reads alike,
// or unread in `file`, or in `stream`, which deflated them while they were written and gives the package their packed
// form (Bytes() waits for them there), or, for the package alone, with a PackAhead in `ahead`.
struct PackageEntry {
    PackageEntry() = default;
    PackageEntry(std::string entryName, std::string entryData, bool deflated = true, bool sharedAlike = false)
        : name(std::move(entryName)), data(std::move(entryData)), deflate(deflated), shared(sharedAlike) {}

    std::string name;
    std::string data;
    bool deflate = true;   // false: stored (EPUB's mimetype, and images and fonts, which are compressed)
    bool shared = false;   // the same in every package of these options: deflated once a thread
    std::vector<KnownSpan> known;   // its pieces deflated ahead, in order (PartWriter)
    uint32_t omitted = 0;           // the bytes of those not in `data`
    std::shared_ptr<const std::string> held;
    std::shared_ptr<const RayoMd::File::KeptFile> file;
    std::unique_ptr<EntryStream> stream;
    AheadPart* ahead = nullptr;

    // Its text's first `end` bytes are the piece `part`. A long text is deflated as if it were not known: what
    // that saves is little then, and helpers and a cancelled build have a long one by its blocks.
    void StartsWith(KnownPart part, size_t end) {
        if (data.size() < kLongText) known.push_back({ part, true, 0, static_cast<uint32_t>(end) });
    }
    static constexpr size_t kLongText = size_t(32) << 10;

    const std::string& Bytes() const { return held ? *held : stream ? StreamBytes() : data; }
    size_t Size() const {
        return stream ? stream->Size() : ahead ? ahead->size : file ? static_cast<size_t>(file->identity.size) : Bytes().size() + omitted;
    }

private:
    const std::string& StreamBytes() const;   // out of line: the usual entry's Bytes() stays small
};

// Whether all that a known part is made of is what its text in the table was made of: a value that is compared whole, so
// that a member added to it cannot be forgotten. One without padding, whose bytes are any: its type asserts that.
template <typename Inputs>
bool SameInputs(const Inputs& a, const Inputs& b) {
    static_assert(std::is_trivially_copyable_v<Inputs>);
    return std::memcmp(&a, &b, sizeof(Inputs)) == 0;
}

// Writes an entry that has known pieces, for a package or, `whole`, its text for tests and viewers.
class PartWriter {
public:
    PartWriter(std::string name, bool whole, bool shared = false);

    std::string& Text() { return entry_.data; }
    // The piece `part`, which `write` appends to Text(): not called where the package takes it deflated. What decides
    // that this piece comes here is all that its text may depend on.
    template <typename Write>
    void Known(KnownPart part, const Write& write) { Piece(part, write, false); }
    // The same for a piece that ends the entry.
    template <typename Write>
    void KnownEnd(KnownPart part, const Write& write) { Piece(part, write, true); }
    PackageEntry Take() { return std::move(entry_); }

private:
    template <typename Write>
    void Piece(KnownPart part, const Write& write, bool ends) {
        const size_t at = entry_.data.size();
        if (Omit(part, ends)) return;
        write();
        Mark(part, at);
    }
    bool Omit(KnownPart part, bool ends);
    void Mark(KnownPart part, size_t at);

    PackageEntry entry_;
    const bool whole_;
};

// Deflates the parts of a package that are whole while the builder writes the others: on the process's
// helpers where it has a CPU to spare, else at once, while the bytes are in the cache. A part's buffer
// takes the bytes of a later one, so a package of many parts touches the memory of a few. The package's
// bytes are those it has without this, on any number of CPUs. Lives until the package is zipped.
class PackAhead {
public:
    explicit PackAhead(const std::atomic<bool>* cancel);
    ~PackAhead();
    PackAhead(const PackAhead&) = delete;
    PackAhead& operator=(const PackAhead&) = delete;

    // Whether helpers pack what it takes; else Take does, before it returns.
    bool HasHelpers() const;
    // An empty buffer for a part's bytes, one that a part before had when one is free.
    std::string Buffer();
    // Takes the bytes of `entry`, which are final; those of small entries stay (ZipPackage knows equal ones).
    void Take(PackageEntry& entry);
    // Packs what no helper has begun and waits for the rest; false once the build was cancelled.
    bool Finish();

private:
    class Job;
    std::unique_ptr<Job> job_;
};

// `entries` zipped into `output`, in their order, when `result` is Ok: those to deflate deflated
// where that is smaller, on the helper threads (helper_pool.h) when there is enough of them, the
// shared ones taken packed from the thread's last build that had them, until `cancel` is set
// (Cancelled, no bytes). The bytes are the same on any number of CPUs. Each entry's data is let go
// once it is in, or goes to the output where that takes pieces. OutputTooLarge past kMaxOutputBytes. `ahead` has
// the parts it took.
BuildResult ZipPackage(BuildResult result, std::vector<PackageEntry>& entries, RayoMd::File::Pieces& output,
    const std::atomic<bool>* cancel, PackAhead* ahead = nullptr);

} // namespace TinyPdf::Internal
