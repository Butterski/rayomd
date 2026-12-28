// SPDX-License-Identifier: Apache-2.0

#include "embeds.h"

#include "dialect.h"
#include "footnotes.h"
#include "inline_markdown.h"
#include "label.h"
#include "math_layout.h"
#include "vault.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <string_view>
#include <unordered_map>

namespace TinyPdf::Internal {

using RayoMd::File::ParentOf;

namespace {

using namespace std::string_view_literals;   // per-line tests: no strlen a literal at -Os

constexpr size_t kNone = std::string_view::npos;

thread_local const EmbedSet* tEmbeds = nullptr;

bool IsBlank(char c) {
    return c == ' ' || c == '\t' || c == '\r';
}

std::string_view Trim(std::string_view text) {
    while (!text.empty() && IsBlank(text.front())) text.remove_prefix(1);
    while (!text.empty() && IsBlank(text.back())) text.remove_suffix(1);
    return text;
}

char LowerAscii(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

bool EqualsIgnoringCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t index = 0; index < a.size(); index++) {
        if (LowerAscii(a[index]) != LowerAscii(b[index])) return false;
    }
    return true;
}

// Where a text's first line begins: after a byte order mark, which is no part of it.
size_t FirstLine(std::string_view text) {
    return text.substr(0, 3) == "\xEF\xBB\xBF" ? 3 : 0;
}

// The lines of `text` from offset `at` (a line's start) on, as the parser counts them: each up to
// a '\n', the last one too when it is empty; none when `at` is past the end.
struct LineReader {
    std::string_view text;
    size_t at;

    bool Next(std::string_view& line) {
        if (at > text.size()) return false;
        const size_t end = std::min(text.find('\n', at), text.size());
        line = text.substr(at, end - at);
        at = end + 1;
        return true;
    }
    // Where `line`, one this gave, begins.
    size_t Start(std::string_view line) const { return (size_t)(line.data() - text.data()); }
};

// The start of the line before the one at `start` (> 0).
size_t LineBefore(std::string_view text, size_t start) {
    const size_t end = start >= 2 ? text.rfind('\n', start - 2) : kNone;
    return end == kNone ? 0 : end + 1;
}

// The fence a line opens or closes, after blanks and quote markers, as Obsidian's rewrite reads
// it (dialect_rewrite.cpp's FenceOf): three or more backticks, with no backtick after them, or
// tildes.
struct Fence {
    char marker = 0;
    size_t length = 0;
    bool bare = false;
};

Fence FenceOf(std::string_view line) {
    size_t at = 0;
    while (at < line.size() && (IsBlank(line[at]) || line[at] == '>')) at++;
    if (at == line.size() || (line[at] != '`' && line[at] != '~')) return {};
    const char marker = line[at];
    size_t end = at;
    while (end < line.size() && line[end] == marker) end++;
    if (end - at < 3) return {};
    const std::string_view rest = line.substr(end);
    if (marker == '`' && rest.find('`') != kNone) return {};
    return { marker, end - at, Trim(rest).empty() };
}

// Fenced code, read a line at a time.
struct FenceState {
    Fence fence;

    // Whether `line` opens, closes or is in fenced code.
    bool Skip(std::string_view line) {
        const Fence found = FenceOf(line);
        if (fence.marker != 0) {
            if (found.marker == fence.marker && found.length >= fence.length && found.bare) fence = {};
            return true;
        }
        if (found.marker == 0) return false;
        fence = found;
        return true;
    }
};

// Reads lines in turn after the front matter, as the rewrite and the parser see them: which are
// fenced code, display math or an Obsidian or HTML comment, none of which holds an embed.
class LineState {
public:
    // Whether `line` is ordinary Markdown outside all of those.
    bool Outside(std::string_view line) {
        if (htmlComment) {
            htmlComment = line.find("-->"sv) == kNone;
            return false;
        }
        if (comment) {
            comment = (Pairs(line) & 1) == 0;
            return false;
        }
        // While a fence is open no formula is (each opens only outside the other), so fences are
        // read after the formulas.
        if (displayMath) {
            if (line.find("$$"sv) != kNone || Trim(line).empty()) displayMath = false;
            return false;
        }
        if (bracketMath) {
            const std::string_view text = Trim(line);
            if (text.empty() || (text.size() >= 2 && text.substr(text.size() - 2) == "\\]"sv)) bracketMath = false;
            return false;
        }
        if (fences.Skip(line)) return false;
        size_t at = 0;
        while (at < line.size() && (IsBlank(line[at]) || line[at] == '>')) at++;
        if (line.substr(at, 2) == "$$"sv && line.find("$$"sv, at + 2) == kNone) {
            displayMath = true;
            return false;
        }
        const std::string_view trimmed = Trim(line);
        if (trimmed == "\\["sv) {
            bracketMath = true;
            return false;
        }
        if (trimmed.substr(0, 4) == "<!--"sv && trimmed.find("-->"sv, 4) == kNone) {
            htmlComment = true;
            return false;
        }
        if ((Pairs(line) & 1) != 0) {
            comment = true;
            return false;
        }
        return true;
    }

private:
    // How many "%%" the line has.
    static size_t Pairs(std::string_view line) {
        size_t count = 0;
        for (size_t at = line.find("%%"sv); at != kNone; at = line.find("%%"sv, at + 2)) count++;
        return count;
    }

    FenceState fences;
    bool displayMath = false;
    bool bracketMath = false;
    bool comment = false;
    bool htmlComment = false;
};

// "![[inner]]" alone on a line from its first column: the inner text, else empty. As the rewrite
// reads an embed (Converter::Convert): it ends at the first "]]", with no '[' before it. An
// indented one is in a list item or a quote's lazy text, where an embed stays a link.
std::string_view StandaloneEmbed(std::string_view line) {
    if (line.substr(0, 3) != "![["sv) return {};
    const size_t close = line.find("]]"sv, 3);
    if (close == kNone || close == 3 || !Trim(line.substr(close + 2)).empty()) return {};
    const std::string_view inner = line.substr(3, close - 3);
    if (inner.find('[') != kNone || inner.find("%%"sv) != kNone) return {};
    return inner;
}

// What an embed names: a note, and in it a heading's section or a block.
struct EmbedTarget {
    std::string_view note;
    std::string_view anchor;   // a heading, or a block's id without its '^'
    bool block = false;
};

// Files an embed shows as what they are, not as notes: images, PDFs, audio and video.
bool IsMediaName(std::string_view note) {
    const size_t dot = note.rfind('.');
    if (dot == kNone) return false;
    const size_t slash = note.find_last_of("/\\"sv);
    if (slash != kNone && dot < slash) return false;
    const std::string_view extension = note.substr(dot + 1);
    for (const std::string_view media : { "png"sv, "jpg"sv, "jpeg"sv, "svg"sv, "gif"sv, "webp"sv, "bmp"sv, "tif"sv, "tiff"sv,
             "avif"sv, "pdf"sv, "mp3"sv, "wav"sv, "m4a"sv, "ogg"sv, "3gp"sv, "flac"sv, "mp4"sv, "webm"sv, "ogv"sv, "mov"sv, "mkv"sv }) {
        if (EqualsIgnoringCase(extension, media)) return true;
    }
    return false;
}

bool ParseTarget(std::string_view inner, EmbedTarget& target) {
    std::string_view name = inner.substr(0, inner.find('|'));
    if (!name.empty() && name.back() == '\\') name.remove_suffix(1);
    name = Trim(name);
    const size_t hash = name.find('#');
    target.note = Trim(name.substr(0, hash));
    if (target.note.empty() || IsMediaName(target.note)) return false;
    if (hash != kNone) {
        const std::string_view headings = name.substr(hash + 1);
        const size_t last = headings.rfind('#');
        target.anchor = Trim(last == kNone ? headings : headings.substr(last + 1));
        target.block = !target.anchor.empty() && target.anchor[0] == '^';
        if (target.block) target.anchor.remove_prefix(1);
    }
    return true;
}

// The level of an ATX heading line and its text, 0 for none.
int HeadingOf(std::string_view line, std::string_view& text) {
    size_t at = 0;
    while (at < line.size() && line[at] == ' ') at++;
    if (at > 3) return 0;
    size_t level = 0;
    while (at + level < line.size() && line[at + level] == '#') level++;
    if (level == 0 || level > 6) return 0;
    if (at + level < line.size() && line[at + level] != ' ' && line[at + level] != '\t') return 0;
    text = Trim(line.substr(at + level));
    while (!text.empty() && text.back() == '#') text.remove_suffix(1);
    text = Trim(text);
    return (int)level;
}

// The section a heading begins, in the lines of `text` from offset `first` on: up to the next
// heading of its level or a higher one, outside fenced code, each line ended by '\n'. Empty when
// the note has no such heading.
std::string Section(std::string_view text, size_t first, std::string_view heading) {
    FenceState fences;
    size_t start = kNone;
    int level = 0;
    LineReader lines{ text, first };
    for (std::string_view line; lines.Next(line);) {
        if (fences.Skip(line)) continue;
        std::string_view title;
        const int found = HeadingOf(line, title);
        if (found == 0) continue;
        if (start == kNone) {
            if (EqualsIgnoringCase(title, heading)) {
                start = lines.Start(line);
                level = found;
            }
        } else if (found <= level) {
            return std::string(text.substr(start, lines.Start(line) - start));
        }
    }
    if (start == kNone) return std::string();
    std::string out(text.substr(start));
    out += '\n';
    return out;
}

// Where " ^id" ends `line` (or `line` is "^id" alone): the position of its '^', else kNone.
size_t BlockIdAt(std::string_view line, std::string_view id) {
    std::string_view text = line;
    while (!text.empty() && IsBlank(text.back())) text.remove_suffix(1);
    if (text.size() < id.size() + 1 || text.substr(text.size() - id.size()) != id || text[text.size() - id.size() - 1] != '^') {
        return kNone;
    }
    const size_t caret = text.size() - id.size() - 1;
    if (caret > 0 && !IsBlank(text[caret - 1])) return kNone;
    return caret;
}

bool IsBlankLine(std::string_view line) {
    return Trim(line).empty();
}

bool IsListLine(std::string_view line) {
    const std::string_view text = Trim(line);
    if (text.size() >= 2 && (text[0] == '-' || text[0] == '*' || text[0] == '+') && (text[1] == ' ' || text[1] == '\t')) return true;
    size_t digits = 0;
    while (digits < text.size() && text[digits] >= '0' && text[digits] <= '9') digits++;
    return digits > 0 && digits + 1 < text.size() && (text[digits] == '.' || text[digits] == ')') &&
        (text[digits + 1] == ' ' || text[digits + 1] == '\t');
}

// The block "^id" marks (Obsidian's block reference), in the lines of `text` from offset `first`
// on: the paragraph or list line that ends in " ^id", or the block a line of "^id" alone follows;
// the id left out, each line ended by '\n'. Empty without one.
std::string BlockText(std::string_view text, size_t first, std::string_view id) {
    FenceState fences;
    LineReader lines{ text, first };
    const auto lineBefore = [text](size_t start) { return text.substr(LineBefore(text, start), start - 1 - LineBefore(text, start)); };
    for (std::string_view line; lines.Next(line);) {
        if (fences.Skip(line)) continue;
        const size_t caret = BlockIdAt(line, id);
        if (caret == kNone) continue;
        const size_t at = lines.Start(line);
        if (Trim(line.substr(0, caret)).empty()) {
            // The block before the id's line, blank lines between them skipped.
            size_t end = at;
            while (end > first && IsBlankLine(lineBefore(end))) end = LineBefore(text, end);
            size_t start = end;
            while (start > first && !IsBlankLine(lineBefore(start))) start = LineBefore(text, start);
            return std::string(text.substr(start, end - start));
        }
        size_t start = at;
        if (!IsListLine(line)) {
            for (std::string_view heading; start > first; start = LineBefore(text, start)) {
                const std::string_view before = lineBefore(start);
                if (IsBlankLine(before) || IsListLine(before) || HeadingOf(before, heading) != 0) break;
            }
        }
        std::string out(text.substr(start, at - start));
        out.append(Trim(line.substr(0, caret)));
        out += '\n';
        return out;
    }
    return std::string();
}

// Where a note's body begins: after its byte order mark and its front matter (the first line
// "---" up to a line "---" or "..."); past the end (text.size() + 1) when no line follows that.
size_t BodyOffset(std::string_view text) {
    const size_t start = text.substr(0, 3) == "\xEF\xBB\xBF" ? 3 : 0;
    size_t end = text.find('\n', start);
    if (end == kNone || Trim(text.substr(start, end - start)) != "---") return start;
    for (size_t at = end + 1;; at = end + 1) {
        end = text.find('\n', at);
        const std::string_view line = Trim(text.substr(at, end == kNone ? kNone : end - at));
        if (line == "---" || line == "...") return end == kNone ? text.size() + 1 : end + 1;
        if (end == kNone) return start;
    }
}

// The end of the footnote label at value[2...], as a definition "[^label]:" has it: up to ']',
// without white space, at most 999 bytes; kNone for none.
size_t LabelEnd(std::string_view value, size_t from) {
    size_t end = from;
    for (; end < value.size() && value[end] != ']'; end++) {
        const char ch = value[end];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\0' || ch == '[' || end - from >= 999) return kNone;
    }
    return end > from && end < value.size() ? end : kNone;
}

} // namespace

void OwnFootnotes(std::string& text, std::string_view suffix) {
    if (text.find("[^") == std::string::npos || text.find("]:") == std::string::npos) return;
    const std::string_view source = text;
    // The labels defined (a value each, which nothing reads: this map type is the one the
    // parser's footnotes and the image registry use, so it adds no code).
    std::unordered_map<std::string, int> defined;
    FenceState fences;
    LineReader lines{ source, FirstLine(source) };
    for (std::string_view line; lines.Next(line);) {
        if (fences.Skip(line)) continue;
        size_t at = 0;
        while (at < line.size() && (IsBlank(line[at]) || line[at] == '>')) at++;
        if (line.substr(at, 2) != "[^") continue;
        const size_t end = LabelEnd(line, at + 2);
        if (end != kNone && end + 1 < line.size() && line[end + 1] == ':') {
            const std::string label = NormalizeReferenceLabel(line.substr(at + 2, end - at - 2));
            defined[label] = 1;
        }
    }
    if (defined.empty()) return;
    std::string out;
    out.reserve(text.size() + text.size() / 16);
    struct Run {
        size_t at;
        size_t length;
        size_t close;   // the run that closes its code span, kNone for none
    };
    std::vector<Run> runs;
    std::vector<size_t> nextOfLength;
    fences = FenceState();
    lines.at = FirstLine(source);
    for (std::string_view line; lines.Next(line);) {
        if (lines.Start(line) > FirstLine(source)) out += '\n';
        if (fences.Skip(line) || line.find("[^"sv) == kNone) {
            out.append(line);
            continue;
        }
        // The line's backtick runs, each with the next run as long, which closes its code span:
        // found in one pass back over them, so a line of unmatched runs stays linear.
        runs.clear();
        size_t longest = 0;
        for (size_t at = 0; at < line.size();) {
            if (line[at] != '`') {
                at++;
                continue;
            }
            size_t end = at;
            while (end < line.size() && line[end] == '`') end++;
            runs.push_back({ at, end - at, kNone });
            longest = std::max(longest, end - at);
            at = end;
        }
        nextOfLength.assign(runs.empty() ? 0 : longest + 1, kNone);
        for (size_t run = runs.size(); run-- > 0;) {
            runs[run].close = nextOfLength[runs[run].length];
            nextOfLength[runs[run].length] = run;
        }
        size_t run = 0;
        for (size_t at = 0; at < line.size();) {
            if (run < runs.size() && runs[run].at == at) {
                const Run& open = runs[run];
                const size_t end = open.close == kNone ? at + open.length : runs[open.close].at + open.length;
                run = open.close == kNone ? run + 1 : open.close + 1;
                out.append(line.substr(at, end - at));
                at = end;
                continue;
            }
            if (line[at] == '[' && at + 1 < line.size() && line[at + 1] == '^') {
                const size_t end = LabelEnd(line, at + 2);
                const std::string label = end == kNone ? std::string() : NormalizeReferenceLabel(line.substr(at + 2, end - at - 2));
                if (end != kNone && (run >= runs.size() || runs[run].at > end) && defined.find(label) != defined.end()) {
                    out.append(line.substr(at, end - at));
                    out += suffix;
                    at = end;
                    continue;
                }
            }
            out += line[at++];
        }
    }
    text = std::move(out);
}

namespace {

// The standalone embeds of a text, in line order: each one's line and what it names (Next).
class StandaloneEmbeds {
public:
    // No line is read of a text without "![[".
    explicit StandaloneEmbeds(std::string_view text) : lines{ text, text.size() + 1 } {
        if (text.find("![[") == kNone) return;
        lines.at = FirstLine(text);
        body = BodyOffset(text);
    }

    bool Next(uint32_t& index, std::string_view& inner) {
        for (std::string_view line; line_ < UINT32_MAX && lines.Next(line);) {
            index = line_++;
            // The front matter's lines: those before the body (BodyOffset).
            if (lines.Start(line) < body || !state.Outside(line)) continue;
            inner = StandaloneEmbed(line);
            if (!inner.empty()) return true;
        }
        return false;
    }

private:
    LineReader lines;
    size_t body = 0;
    uint32_t line_ = 0;
    LineState state;
};

// Reads the notes of a document's embeds, depth first, within EmbedSet's limits.
class Resolver {
public:
    Resolver(const PdfOptions& buildOptions, EmbedSet& embedSet)
        : options(buildOptions), set(embedSet), vault(buildOptions.vaultRoot, buildOptions.sourcePath) {}

    bool Run(const std::string& markdown) {
        if (!vault.Valid()) return false;
        // The document's folder, which is the vault's root unless --vault names one.
        std::string folder = vault.Root();
        if (!options.vaultRoot.empty()) {
            const std::string_view parent = ParentOf(options.sourcePath);
            folder = CachedResolvedPath(parent.empty() ? std::string_view(".") : parent);
            if (folder.empty()) return false;
        }
        FolderIndex(folder);
        // Note 0 is the document, by its resolved path: never read, always on the chain.
        NoteOf(ResolvedFilePath(options.sourcePath, folder));
        chain.push_back(0);
        // No reallocation while Expand holds an entry's text.
        set.entries.reserve(EmbedSet::kMaxEmbeds + 1);
        set.entries.emplace_back();
        Expand(0, markdown, 0, 0);
        if (set.entries.size() <= 1) return false;
        size_t total = markdown.size();
        for (const EmbedEntry& entry : set.entries) total += entry.text.size() + 1;
        set.all.reserve(total);
        set.all = markdown;
        for (const EmbedEntry& entry : set.entries) {
            set.all += '\n';
            set.all += entry.text;
        }
        return true;
    }

private:
    // At most this many lookups of a note a build: a document of many embeds of missing notes
    // costs a few file system calls each, and no more of them. Notes read come to at most
    // kMaxReadBytes, and the sections and blocks looked for in them read at most kMaxScanBytes
    // (one note's section embedded a thousand times, each looked for again).
    static constexpr size_t kMaxLookups = 4 * EmbedSet::kMaxEmbeds;
    static constexpr size_t kMaxReadBytes = 4 * EmbedSet::kMaxBytes;
    static constexpr size_t kMaxScanBytes = 8 * EmbedSet::kMaxBytes;
    static constexpr uint32_t kNoNote = UINT32_MAX;

    // A note found, by its path (each path once, whatever names it), read on its first embed.
    struct Note {
        explicit Note(const std::string* key) : path(key) {}
        const std::string* path;                   // its key in `paths`
        std::shared_ptr<const std::string> text;   // whole, from the vault (its process's cache)
        RayoMd::File::FileIdentity identity;
        size_t body = 0;                           // BodyOffset
        uint32_t folder = 0;                       // EmbedSet::folders
        bool tried = false;
    };

    bool Cancelled() const {
        return options.cancel != nullptr && options.cancel->load(std::memory_order_relaxed);
    }

    // The embeds of entry `index`, whose text is `text`, in the note in EmbedSet::folders[folder],
    // `depth` embeds down from the document.
    void Expand(uint32_t index, std::string_view text, uint32_t folder, int depth) {
        StandaloneEmbeds embeds(text);
        uint32_t line = 0;
        for (std::string_view inner; embeds.Next(line, inner);) {
            if (stopped || set.entries.size() > EmbedSet::kMaxEmbeds) {
                stopped = true;
                return;
            }
            EmbedTarget target;
            if (depth >= EmbedSet::kMaxDepth || !ParseTarget(inner, target)) continue;
            const uint32_t id = Find(folder, target.note);
            if (id == kNoNote || std::find(chain.begin(), chain.end(), id) != chain.end()) continue;
            if (Cancelled()) {
                stopped = true;
                return;
            }
            // No note is added before the recursion below: the reference stays valid until then.
            Note& note = notes[id];
            if (!Load(note, folder)) continue;
            // The same file under another path (a hard link) is a cycle too; the document is known
            // by its path only.
            bool cycle = false;
            for (size_t at = 1; at < chain.size(); at++) {
                const RayoMd::File::FileIdentity& other = notes[chain[at]].identity;
                cycle = cycle || (other.volume == note.identity.volume && other.index == note.identity.index);
            }
            if (cycle) continue;
            std::string entryText;
            if (target.anchor.empty()) {
                if (note.text->size() > EmbedSet::kMaxBytes - bytes) continue;
                // Its lines from the body on, each ended by '\n', as the parser reads them.
                if (note.body <= note.text->size()) {
                    entryText.reserve(note.text->size() - note.body + 1);
                    entryText.assign(*note.text, note.body, std::string::npos);
                    entryText += '\n';
                }
            } else if (note.text->size() <= kMaxScanBytes - scanned) {
                scanned += note.text->size();
                // From the body's first line on.
                entryText = target.block ? BlockText(*note.text, note.body, target.anchor) : Section(*note.text, note.body, target.anchor);
            }
            if (entryText.empty() || entryText.size() > EmbedSet::kMaxBytes - bytes) continue;
            const uint32_t child = (uint32_t)set.entries.size();
            OwnFootnotes(entryText, "~e" + std::to_string(child));
            // A first line "---" would begin a front matter again.
            const std::string_view first = std::string_view(entryText).substr(0, entryText.find('\n'));
            if (Trim(first) == "---"sv) entryText.insert(0, "\n");
            EmbedEntry& entry = set.entries.emplace_back();
            entry.text = std::move(entryText);
            entry.folder = note.folder;
            bytes += entry.text.size();
            set.entries[index].embeds.emplace_back(line, child);
            chain.push_back(id);
            Expand(child, entry.text, entry.folder, depth + 1);
            chain.pop_back();
        }
    }

    // The note `name` names from EmbedSet::folders[folder], kNoNote for none; each folder and name
    // looked up once.
    uint32_t Find(uint32_t folder, std::string_view name) {
        key.assign(reinterpret_cast<const char*>(&folder), sizeof(folder));
        key.append(name);
        // The note's number plus one, -1 for none; 0 when not looked up yet (or past the lookups).
        int& known = found[key];
        if (known == 0 && lookups < kMaxLookups) {
            lookups++;
            std::string path = vault.Find(set.folders[folder], name, true);
            known = path.empty() ? -1 : (int)NoteOf(std::move(path)) + 1;
        }
        return known > 0 ? (uint32_t)known - 1 : kNoNote;
    }

    uint32_t NoteOf(std::string path) {
        int next = (int)notes.size();   // an lvalue: the emplace the image registry instantiates
        const auto added = paths.emplace(std::move(path), next);
        if (added.second) notes.emplace_back(&added.first->first);
        return (uint32_t)added.first->second;
    }

    // Whether `note` could be read: once a build, within the bytes left. `from`: the folder it was
    // found from, most often its own.
    bool Load(Note& note, uint32_t from) {
        if (!note.tried) {
            note.tried = true;
            note.text = vault.Read(*note.path, std::min(EmbedSet::kMaxBytes, kMaxReadBytes - read), note.identity);
            if (note.text != nullptr) {
                read += note.text->size();
                note.body = BodyOffset(*note.text);
                const std::string_view parent = ParentOf(*note.path);
                note.folder = parent == set.folders[from] ? from : FolderIndex(parent);
            } else {
                note.identity.opened = false;
            }
        }
        return note.identity.opened;
    }

    uint32_t FolderIndex(std::string_view folder) {
        key.assign(folder);
        int& index = folders[key];
        if (index == 0) {
            set.folders.emplace_back(folder);
            index = (int)set.folders.size();
        }
        return (uint32_t)index - 1;
    }

    const PdfOptions& options;
    EmbedSet& set;
    Vault vault;
    // Every map is the unordered_map<std::string, int> the parser's footnotes and the image
    // registry use, so it adds no code; `found` and `folders` hold numbers plus one, 0 for a key just added.
    std::unordered_map<std::string, int> paths;     // the notes by path (keys stay put)
    std::vector<Note> notes;                        // and by number; [0]: the document
    std::vector<uint32_t> chain;                    // the notes embedding the one being read
    std::unordered_map<std::string, int> found;     // the notes by folder and name (-1: none)
    std::unordered_map<std::string, int> folders;   // EmbedSet::folders by path
    std::string key;                                     // a lookup's key, its storage reused
    size_t bytes = 0;     // embedded text
    size_t read = 0;      // notes read
    size_t scanned = 0;   // notes looked through for a section or block
    size_t lookups = 0;
    bool stopped = false;
};

// Every image of `blocks` not yet given a folder resolves from EmbedSet::folders[base - 1].
void SetImageBase(std::vector<Block>& blocks, uint32_t base) {
    for (Block& block : blocks) {
        if (block.image != nullptr) {
            // emplace: an image of a nested note keeps its own folder.
            tEmbeds->imageBases.emplace(block.image.get(), base);
            for (const ImageSource& image : block.image->row) tEmbeds->imageBases.emplace(&image, base);
        } else if (block.type == BlockType::Paragraph && block.number == 0 && LabelEnds(block.text).kind == Label::Figure) {
            block.number = static_cast<int>(base);   // a figure that CrossReference makes an image of
        }
        if (!block.children.empty()) SetImageBase(block.children, base);
    }
}

// `text` with the lines of `entry`'s embeds as empty HTML comments ("<!---->"): each ends the
// paragraph, list, quote or table before it as any comment line does, and gives no block, so the
// blocks of a later line follow it. Lines stay where they were. Done before the rewrite from
// Obsidian's dialect, which leaves such a line as it is and then has no embed to turn into a link.
std::string Blank(std::string_view text, const EmbedEntry& entry) {
    std::string out;
    out.reserve(text.size());
    size_t start = text.substr(0, 3) == "\xEF\xBB\xBF" ? 3 : 0;
    size_t line = 0;
    size_t copied = 0;
    for (const auto& embed : entry.embeds) {
        for (; line < embed.first && start <= text.size(); line++) {
            const size_t next = text.find('\n', start);
            start = next == std::string_view::npos ? text.size() + 1 : next + 1;
        }
        if (start > text.size()) break;
        const size_t end = std::min(text.find('\n', start), text.size());
        out.append(text.substr(copied, start - copied));
        out += "<!---->";
        copied = end;
    }
    out.append(text.substr(copied));
    return out;
}

// The blocks of entry `index` of the thread's set (see SpliceEmbeds), appended to `out`.
void AppendEntry(std::vector<Block>& out, uint32_t index, FootnoteParse* notes) {
    const EmbedEntry& entry = tEmbeds->entries[index];
    std::string blanked;
    if (!entry.embeds.empty()) blanked = Blank(entry.text, entry);
    const std::string& source = entry.embeds.empty() ? entry.text : blanked;
    std::string rewritten;
    bool changed = RewriteObsidian(source, rewritten);
    if (CurrentPictures() != nullptr) {
        rewritten = ShowMarks(changed ? rewritten : source);
        changed = true;
    }
    const std::string& text = changed ? rewritten : source;
    // Its own parse at the top level reads whether it may have footnotes; the document's stays.
    const bool possible = notes != nullptr && notes->possible;
    std::vector<Block> parsed = ParseMarkdownLevel(text, 0, notes);
    if (notes != nullptr) notes->possible = possible;
    SpliceEmbeds(parsed, entry, notes);
    SetImageBase(parsed, entry.folder + 1);
    for (Block& block : parsed) out.push_back(std::move(block));
}

} // namespace

bool IsNoteTarget(std::string_view name) {
    return !IsMediaName(name);
}

bool MayEmbedNotes(const std::string& markdown, const PdfOptions& options) {
    return !options.embedsAsLinks && !options.sourcePath.empty() && markdown.find("![[") != std::string::npos;
}

bool ResolveEmbeds(const std::string& markdown, const PdfOptions& options, EmbedSet& set) {
    return Resolver(options, set).Run(markdown);
}

EmbedScope::EmbedScope(const EmbedSet& set) : previous(tEmbeds) {
    tEmbeds = &set;
}

EmbedScope::~EmbedScope() {
    tEmbeds = previous;
}

const EmbedSet* CurrentEmbeds() {
    return tEmbeds;
}

const std::string* EmbedFolder(uint32_t base) {
    if (tEmbeds == nullptr || base == 0 || base > tEmbeds->folders.size()) return nullptr;
    return &tEmbeds->folders[base - 1];
}

bool EmbedsActive() {
    return tEmbeds != nullptr;
}

uint32_t EmbedImageBase(const ImageSource& image) {
    if (tEmbeds == nullptr) return 0;
    const auto found = tEmbeds->imageBases.find(&image);
    return found == tEmbeds->imageBases.end() ? 0 : found->second;
}

void KeepImageBase(const ImageSource& image, uint32_t base) {
    if (tEmbeds != nullptr && base != 0) tEmbeds->imageBases.emplace(&image, base);
}

void ForgetImageBase(const ImageSource& image) {
    if (tEmbeds != nullptr) tEmbeds->imageBases.erase(&image);
}

bool RewritesDocument() { return ObsidianDialect() || CurrentPictures() != nullptr; }

static bool RewriteDialect(std::string_view markdown, std::string& out) {
    if (tEmbeds == nullptr) return RewriteObsidian(markdown, out);
    std::string blanked = Blank(markdown, tEmbeds->entries[0]);
    if (!RewriteObsidian(blanked, out)) out = std::move(blanked);
    return true;
}

bool RewriteDocument(std::string_view markdown, std::string& out) {
    if (CurrentPictures() == nullptr) return RewriteDialect(markdown, out);
    // After the dialect's pass, which looks for formulas too, the emoji's marks (emoji.h) get their dollar signs.
    std::string converted;
    out = ShowMarks(ObsidianDialect() && RewriteDialect(markdown, converted) ? converted : markdown);
    return true;
}

std::vector<Block> ParseWithEmbeds(const std::string& markdown, Footnotes& footnotes) {
    // A build parses again (another font): the images of the last parse are gone.
    tEmbeds->imageBases.clear();
    // The document's budget covers what it embeds.
    const ParseBudget budget(markdown.size() + tEmbeds->all.size());
    return ParseWithFootnotes(markdown, footnotes, &tEmbeds->entries[0]);
}

void SpliceEmbeds(std::vector<Block>& blocks, const EmbedEntry& entry, FootnoteParse* notes) {
    if (entry.embeds.empty()) return;
    std::vector<Block> out;
    out.reserve(blocks.size() + 4 * entry.embeds.size());
    size_t at = 0;
    for (const auto& [line, child] : entry.embeds) {
        while (at < blocks.size() && blocks[at].sourceLine < line) out.push_back(std::move(blocks[at++]));
        const size_t first = out.size();
        AppendEntry(out, child, notes);
        // The embed's line in the source map, for each of its blocks.
        for (size_t index = first; index < out.size(); index++) {
            out[index].sourceLine = line;
            out[index].sourceLines = 1;
        }
    }
    while (at < blocks.size()) out.push_back(std::move(blocks[at++]));
    blocks = std::move(out);
}

} // namespace TinyPdf::Internal
