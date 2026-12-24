// SPDX-License-Identifier: Apache-2.0

#include "deck.h"

#include "crossref.h"

#include "deck_looks.h"
#include "embeds.h"
#include "html.h"
#include "inline_markdown.h"
#include "svg.h"
#include "vault.h"
#include "../common/exact_math.h"
#include "../common/path.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <array>
#include <memory>
#include <string_view>
#include <utility>

namespace TinyPdf::Internal {

namespace {

using namespace std::string_view_literals;
using RayoMd::Text::FindAny;

constexpr size_t kNone = std::string_view::npos;

constexpr size_t kMaxSlides = 10000;
constexpr size_t kMaxPictures = 16;                      // a slide
constexpr size_t kMaxNoteBytes = size_t(64) << 10;       // a slide
constexpr size_t kMaxBandBytes = 1000;                   // a header or footer
constexpr size_t kMaxContentsBytes = size_t(1) << 20;    // all of a deck's <Toc>
constexpr int kMaxImportDepth = 8;
constexpr size_t kMaxImports = 1000;
constexpr size_t kMaxImportBytes = size_t(32) << 20;
// Code fences longer than this count as this long: then a search for a fence that is not there
// fails for a few lengths only.
constexpr size_t kMaxFence = 64;
// Open list items kept: the parser nests eight.
constexpr size_t kMaxItems = 16;

// Ends the source of an image that has a size (Deck::imageSizes), followed by the size's number: the
// parser hands sources on as written, so an image keeps its size wherever it stands. In a paragraph, whose
// images are their alt texts, it does not show.
constexpr std::string_view kSizeMark = "#rayomd:";

bool IsBlank(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool IsDigit(char c) {
    return c >= '0' && c <= '9';
}

bool IsLetter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

std::string_view Trim(std::string_view text) {
    while (!text.empty() && IsBlank(text.front())) text.remove_prefix(1);
    while (!text.empty() && IsBlank(text.back())) text.remove_suffix(1);
    return text;
}

bool StartsWith(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}

bool IsTrue(std::string_view value) {
    return value == "true"sv || value == "True"sv || value == "TRUE"sv;
}

// Calls `fn` for each piece of `text` between the bytes of `separators`.
template <typename Fn>
void ForEachWord(std::string_view text, std::string_view separators, Fn fn) {
    for (size_t at = text.find_first_not_of(separators); at != kNone; at = text.find_first_not_of(separators, at)) {
        const size_t end = std::min(text.find_first_of(separators, at), text.size());
        fn(text.substr(at, end - at));
        at = end;
    }
}

// Whether `word` is one of `words`, which stand between single spaces, one before the first and
// after the last.
bool HasWord(std::string_view words, std::string_view word) {
    for (size_t at = words.find(word); at != kNone && !word.empty(); at = words.find(word, at + 1)) {
        if (at > 0 && words[at - 1] == ' ' && at + word.size() < words.size() && words[at + word.size()] == ' ') return true;
    }
    return false;
}

// `text` cut to `maximum` bytes at a character's start.
std::string_view Cut(std::string_view text, size_t maximum) {
    if (text.size() <= maximum) return text;
    while (maximum > 0 && (static_cast<unsigned char>(text[maximum]) & 0xC0) == 0x80) maximum--;
    return text.substr(0, maximum);
}

// The decimal number `text` begins with, taken off it.
bool TakeNumber(std::string_view& text, double& value) {
    size_t at = 0;
    size_t digits = 0;
    double number = 0.0;
    double place = 1.0;
    for (bool fraction = false; at < text.size(); at++) {
        if (text[at] == '.' && !fraction) {
            fraction = true;
            continue;
        }
        if (!IsDigit(text[at])) break;
        digits++;
        if (fraction) {
            place *= 0.1;
            number += (text[at] - '0') * place;
        } else {
            number = std::min(number * 10.0 + (text[at] - '0'), 1e9);
        }
    }
    if (digits == 0) return false;
    value = number;
    text.remove_prefix(at);
    return true;
}

// A CSS length in pixels, with `em` pixels an em, or a percentage below 0 ("50%" is -0.5), or 0 for
// "auto"; false for anything else.
bool CssLength(std::string_view text, double em, float& length) {
    length = 0.0f;
    if (text == "auto"sv) return true;
    double value = 0.0;
    if (!TakeNumber(text, value)) return false;
    double unit = 0.0;
    if (text.empty() || text == "px"sv) unit = 1.0;
    else if (text == "%"sv) unit = -0.01;
    else if (text == "em"sv || text == "rem"sv) unit = em;
    else if (text == "ex"sv || text == "ch"sv) unit = em * 0.5;
    else if (text == "pt"sv) unit = 4.0 / 3.0;
    else if (text == "pc"sv) unit = 16.0;
    else if (text == "in"sv) unit = 96.0;
    else if (text == "cm"sv) unit = 96.0 / 2.54;
    else if (text == "mm"sv) unit = 96.0 / 25.4;
    else return false;
    length = static_cast<float>(std::clamp(value * unit, -100.0, 100000.0));
    return true;
}

// CSS's background-size as a picture's fit.
void ReadFit(std::string_view value, double em, DeckPicture& picture) {
    picture.fit = DeckPicture::Fit::Cover;
    if (value.empty() || value == "cover"sv) return;
    if (value == "contain"sv || value == "fit"sv) {
        picture.fit = DeckPicture::Fit::Contain;
        return;
    }
    float sizes[2] = {};
    int count = 0;
    bool valid = true;
    ForEachWord(value, " \t"sv, [&](std::string_view word) {
        valid = valid && count < 2 && CssLength(word, em, sizes[count]);
        count++;
    });
    if (!valid) return;
    picture.fit = DeckPicture::Fit::Size;
    picture.width = sizes[0];
    picture.height = sizes[1];
}

// What "url(...)" names, with or without quotes; empty for anything else.
std::string_view CssUrl(std::string_view value) {
    value = Trim(value);
    if (!StartsWith(value, "url("sv) || value.back() != ')') return {};
    value = Trim(value.substr(4, value.size() - 5));
    if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'') && value.back() == value.front()) {
        value = value.substr(1, value.size() - 2);
    }
    return value;
}

// Finds a string from positions that only grow: each byte of the text is searched once.
class Finder {
public:
    Finder(std::string_view text, std::string_view what) : text_(text), what_(what) {}
    size_t Next(size_t from) {
        if (!searched_ || from > found_) {
            found_ = text_.find(what_, from);
            searched_ = true;
        }
        return found_;
    }

private:
    std::string_view text_;
    std::string_view what_;
    size_t found_ = 0;
    bool searched_ = false;
};

// The bytes of the list marker `text` begins with, "- " or "12. " without the blank; 0 for none.
size_t MarkerOf(std::string_view text) {
    size_t at = 0;
    if (!text.empty() && (text[0] == '-' || text[0] == '*' || text[0] == '+')) {
        at = 1;
    } else {
        while (at < text.size() && at < 9 && IsDigit(text[at])) at++;
        if (at == 0 || at == text.size() || (text[at] != '.' && text[at] != ')')) return 0;
        at++;
    }
    return at == text.size() || IsBlank(text[at]) ? at : 0;
}

// Whether `text`, which begins with no blank, is a rule or the line under a heading: one byte again and again.
bool IsRow(std::string_view text) {
    if (text.empty() || (text[0] != '-' && text[0] != '*' && text[0] != '_' && text[0] != '=')) return false;
    const char marks[4] = { text[0], ' ', '\t', '\r' };
    return text.find_first_not_of(std::string_view(marks, 4)) == kNone;
}

// How the parser takes a line that begins with `text`, which begins with no blank: as text, as a list item, or
// as the start of another block. Both end a paragraph before them.
enum class Start : uint8_t { None, Item, Block };

Start StartOf(std::string_view text) {
    switch (text.empty() ? '\0' : text[0]) {
    case '>': return Start::Block;
    case '#': {
        const size_t hashes = std::min(text.find_first_not_of('#'), text.size());
        return hashes <= 6 && (hashes == text.size() || IsBlank(text[hashes])) ? Start::Block : Start::None;
    }
    case '`':
    case '~': return text.find_first_not_of(text[0]) >= 3 && text.size() >= 3 ? Start::Block : Start::None;
    case '$': return StartsWith(text, "$$"sv) ? Start::Block : Start::None;
    case '<': {
        const int start = Html::HtmlBlockStart(Trim(text));
        return start != 0 && start != 7 ? Start::Block : Start::None;
    }
    case '!':
    case '[': {
        // An image alone on its line.
        if (!StartsWith(text, "!["sv) && !StartsWith(text, "[!["sv)) break;
        std::string alt;
        ImageSource image;
        return ParseImageAt(Trim(text), 0, alt, image) == Trim(text).size() ? Start::Block : Start::None;
    }
    default: break;
    }
    if (IsRow(text) && text[0] != '=' && std::count(text.begin(), text.end(), text[0]) >= 3) return Start::Block;
    return MarkerOf(text) != 0 ? Start::Item : Start::None;
}

// The columns of `line` before its text, a tab to the next fourth, and where that begins.
size_t ColumnsOf(std::string_view line, size_t* text = nullptr) {
    size_t columns = 0;
    size_t at = 0;
    for (; at < line.size() && (line[at] == ' ' || line[at] == '\t'); at++) columns += line[at] == '\t' ? 4 - columns % 4 : 1;
    if (text != nullptr) *text = at;
    return columns;
}

// The code fence a line opens or closes, as the parser reads it: three or more backticks or tildes, behind
// the markers of quotes and list items.
struct Fence {
    char marker = 0;
    bool quoted = false;
    bool item = false;       // behind a list marker: it opens one, and closes none
    bool bare = false;
    size_t length = 0;
};

Fence FenceOf(std::string_view line) {
    Fence fence;
    size_t at = 0;
    for (; at < line.size(); at++) {
        if (line[at] == '>') fence.quoted = true;
        else if (!IsBlank(line[at])) {
            const size_t marker = MarkerOf(line.substr(at));
            if (marker == 0) break;
            fence.item = true;
            at += marker - 1;
        }
    }
    if (at >= line.size() || (line[at] != '`' && line[at] != '~')) return {};
    size_t end = at;
    while (end < line.size() && line[end] == line[at]) end++;
    if (end - at < 3) return {};
    fence.marker = line[at];
    fence.length = end - at;
    fence.bare = Trim(line.substr(end)).empty();
    return fence;
}

bool Closes(const Fence& end, const Fence& open) {
    return end.marker == open.marker && end.bare && !end.item && end.length >= std::min(open.length, kMaxFence);
}

// "key: value" or "key:", as a line of a YAML map begins.
bool IsKeyLine(std::string_view line) {
    size_t at = 0;
    while (at < line.size() && (IsLetter(line[at]) || IsDigit(line[at]) || line[at] == '_' || line[at] == '-' || line[at] == '.')) at++;
    return at != 0 && at < line.size() && line[at] == ':' && (at + 1 == line.size() || IsBlank(line[at + 1]));
}

// The first line of `text` that is not blank, trimmed.
std::string_view FirstLine(std::string_view text) {
    text = Trim(text);
    return Trim(text.substr(0, text.find('\n')));
}

// The keys of a deck's front matter that Marp alone reads, that Slidev alone reads, and those Slidev reads of a
// slide's.
constexpr char kMarpDeckKeys[] =
    " marp paginate headingDivider header footer size style math backgroundColor backgroundImage backgroundSize backgroundPosition "
    "backgroundRepeat color _paginate _header _footer _class _backgroundColor _backgroundImage _color ";
constexpr char kSlidevDeckKeys[] =
    " layout transition mdc colorSchema canvasWidth aspectRatio routerMode drawings highlighter lineNumbers background class info "
    "fonts favicon addons defaults themeConfig codeCopy monaco presenter drawing exportFilename ";
constexpr char kSlidevSlideKeys[] =
    " layout layoutClass class background backgroundSize image imageForeground clicks clicksStart transition src hide "
    "disabled level title zoom routeAlias hideInToc preload url dragPos ";

bool HasKeyOf(const std::vector<YamlEntry>& entries, std::string_view keys) {
    return std::any_of(entries.begin(), entries.end(),
        [keys](const YamlEntry& entry) { return entry.parent.empty() && HasWord(keys, entry.key); });
}

// Whether `source` begins with a front matter as the parser skips one: a first line "---" and a later
// one "---" or "...". `yaml` is what stands between them, `after` where the text goes on.
bool FrontMatterOf(std::string_view source, std::string_view& yaml, size_t& after) {
    size_t end = source.find('\n');
    if (end == kNone || Trim(source.substr(0, end)) != "---"sv) return false;
    const size_t begin = end + 1;
    for (size_t at = begin; at < source.size(); at = end + 1) {
        end = std::min(source.find('\n', at), source.size());
        const std::string_view line = Trim(source.substr(at, end - at));
        if (line != "---"sv && line != "..."sv) continue;
        yaml = source.substr(begin, at - begin);
        after = std::min(end + 1, source.size());
        return true;
    }
    return false;
}

// "::name::" alone on a line, Slidev's mark of a slot: its name, else empty.
std::string_view SlotName(std::string_view line) {
    if (!StartsWith(line, "::"sv)) return {};
    line = Trim(line);
    if (line.size() < 5 || line.substr(line.size() - 2) != "::"sv) return {};
    const std::string_view name = Trim(line.substr(2, line.size() - 4));
    for (const char ch : name) {
        if (!IsLetter(ch) && !IsDigit(ch) && ch != '_' && ch != '.' && ch != '-' && ch != ':') return {};
    }
    return name;
}

bool IsSeparator(std::string_view line) {
    return StartsWith(line, "---"sv);
}

// The line of `source` that begins at `at`, without its end.
std::string_view LineOf(std::string_view source, size_t at) {
    std::string_view line = source.substr(at, source.find('\n', at) - at);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    return line;
}

// Where the line after the one `at` is in begins, or the text's end.
size_t NextLine(std::string_view source, size_t at) {
    return std::min(source.find('\n', at), source.size() - 1) + 1;
}

// The front matters of a Slidev text's separators, asked for from positions that only grow: the next line
// that is "---" and nothing else is searched for once, and lines before it that have no key Slidev knows are
// not read again from each separator among them.
class FrontMatters {
public:
    explicit FrontMatters(std::string_view source) : source_(source) {}

    // The one in the lines from `at` (> 0), the one after a separator, to a line that is "---" and nothing
    // else: they are one when the first is a key, or a comment with a key Slidev knows after it (`head`, the
    // deck's own: any key). Two separators in a row are one, with nothing in it.
    bool Read(size_t at, bool head, std::vector<YamlEntry>& entries, size_t& after) {
        if (at >= source_.size() || Trim(LineOf(source_, at)).empty()) return false;
        const size_t close = Close(at - 1);
        if (close == kNone) return false;
        after = NextLine(source_, close + 1);
        if (close + 1 == at) return true;
        const std::string_view yaml = source_.substr(at, close + 1 - at);
        const std::string_view first = FirstLine(yaml);
        const bool key = IsKeyLine(first);
        if (!key && (first[0] != '#' || close == barren_)) return false;
        entries = YamlEntries(yaml, false);
        if (key || head ? !entries.empty() : HasKeyOf(entries, kSlidevSlideKeys)) return true;
        entries.clear();
        barren_ = close;
        return false;
    }
    // Whether the lines from `at`, which begin with a key, are one with a key Slidev knows.
    bool Knows(size_t at) {
        const size_t close = Close(at - 1);
        if (close == kNone || close == barren_) return false;
        if (close + 1 > at && HasKeyOf(YamlEntries(source_.substr(at, close + 1 - at), false), kSlidevSlideKeys)) return true;
        barren_ = close;
        return false;
    }

private:
    // The line feed before the next line "---" at or after `from`.
    size_t Close(size_t from) {
        if (searched_ && from <= close_) return close_;
        searched_ = true;
        close_ = source_.find("\n---"sv, from);
        while (close_ != kNone && Trim(LineOf(source_, close_ + 1)) != "---"sv) close_ = source_.find("\n---"sv, close_ + 1);
        return close_;
    }

    const std::string_view source_;
    bool searched_ = false;
    size_t close_ = 0;
    size_t barren_ = kNone;    // the lines before this one have no key Slidev knows
};

// The syntax a deck shows: Marp's when its front matter has `marp`, another key of Marp's alone or one of its other
// themes; Slidev's with any other theme but `default`, which both have, a key Slidev alone reads, a slot's mark, or
// a slide's front matter with such a key; else Marp's.
SlideSyntax SyntaxOf(std::string_view source) {
    std::string_view yaml;
    size_t at = 0;
    if (FrontMatterOf(source, yaml, at)) {
        const std::vector<YamlEntry> entries = YamlEntries(yaml, true);
        if (HasKeyOf(entries, kMarpDeckKeys)) return SlideSyntax::Marp;
        for (const YamlEntry& entry : entries) {
            if (!entry.parent.empty() || entry.value.empty()) continue;
            if (entry.key == "theme"sv && entry.value != "default"sv) {
                return entry.value == "gaia"sv || entry.value == "uncover"sv ? SlideSyntax::Marp : SlideSyntax::Slidev;
            }
            // Marp's words for `class`, which Slidev's decks have no use for.
            bool marp = false;
            if (entry.key == "class"sv) ForEachWord(entry.value, " ,\t\n"sv, [&marp](std::string_view word) { marp = marp || word == "lead"sv || word == "invert"sv; });
            if (marp) return SlideSyntax::Marp;
        }
        if (HasKeyOf(entries, kSlidevDeckKeys)) return SlideSyntax::Slidev;
    }
    FrontMatters frontMatters(source);
    Fence open;
    for (; at < source.size(); at = NextLine(source, at)) {
        const std::string_view line = LineOf(source, at);
        const Fence fence = FenceOf(line);
        if (open.marker != 0) {
            if (Closes(fence, open)) open = Fence();
            continue;
        }
        open = fence;
        if (!SlotName(line).empty()) return SlideSyntax::Slidev;
        if (Trim(line) == "---"sv && IsKeyLine(LineOf(source, NextLine(source, at))) && frontMatters.Knows(NextLine(source, at))) {
            return SlideSyntax::Slidev;
        }
    }
    return SlideSyntax::Marp;
}

// The keywords of a Marp image's alt text, and the text without them.
struct ImageWords {
    DeckPicture picture;
    bool background = false;
    bool any = false;
    bool vertical = false;
    uint8_t side = 0;
    float share = 0.5f;
    std::string rest;
};

ImageWords ReadImageWords(std::string_view alt, double em) {
    ImageWords words;
    ForEachWord(alt, " \t"sv, [&](std::string_view word) { words.background = words.background || word == "bg"sv; });
    const auto keyword = [&](std::string_view word) {
        const size_t colon = word.find(':');
        const std::string_view name = word.substr(0, colon);
        const std::string_view value = colon == kNone ? std::string_view() : word.substr(colon + 1);
        if (colon != kNone && (name == "w"sv || name == "width"sv || name == "h"sv || name == "height"sv)) {
            float& size = name[0] == 'w' ? words.picture.width : words.picture.height;
            if (!CssLength(value, em, size)) return false;
            words.picture.fit = DeckPicture::Fit::Size;
            return true;
        }
        if (HasWord(" blur brightness contrast drop-shadow grayscale hue-rotate invert opacity saturate sepia ", name)) return true;
        if (!words.background) return false;
        if (word == "bg"sv || word == "horizontal"sv) return true;
        if (word == "vertical"sv) return words.vertical = true;
        if (name == "left"sv || name == "right"sv) {
            float share = -0.5f;
            if (colon != kNone && (!CssLength(value, em, share) || share >= 0.0f)) return false;
            words.side = name[0] == 'l' ? 1 : 2;
            words.share = std::min(-share, 1.0f);
            return true;
        }
        float percent = 0.0f;
        if (word == "auto"sv || (CssLength(word, em, percent) && percent < 0.0f)) {
            words.picture.fit = DeckPicture::Fit::Size;
            if (percent < 0.0f) words.picture.width = percent;
        } else if (word == "contain"sv || word == "fit"sv) {
            words.picture.fit = DeckPicture::Fit::Contain;
        } else if (word == "cover"sv) {
            words.picture.fit = DeckPicture::Fit::Cover;
        } else {
            return false;
        }
        return true;
    };
    ForEachWord(alt, " \t"sv, [&](std::string_view word) {
        if (keyword(word)) {
            words.any = true;
            return;
        }
        if (!words.rest.empty()) words.rest += ' ';
        words.rest += word;
    });
    return words;
}

DeckLook LookOf(std::string_view classes, DeckTheme theme) {
    DeckLook look = DeckLook::Normal;
    ForEachWord(classes, " ,\t\n"sv, [&](std::string_view word) {
        if (word == "invert"sv) look = DeckLook::Invert;
        else if (word == "gaia"sv && theme == DeckTheme::MarpGaia) look = DeckLook::Gaia;
    });
    return look;
}

// A header or footer: its Markdown without the marks and without images, on one line.
std::string BandText(std::string_view markdown) {
    markdown = Cut(markdown, kMaxBandBytes);
    std::string plain;
    for (size_t at = 0; at < markdown.size();) {
        const size_t image = std::min(markdown.find("!["sv, at), markdown.size());
        plain += markdown.substr(at, image - at);
        std::string alt;
        ImageSource source;
        at = image == markdown.size() ? 0 : ParseImageAt(markdown, image, alt, source);
        if (at != 0) continue;
        at = std::min(image + 2, markdown.size());
        plain += markdown.substr(image, at - image);
    }
    std::string text = StripInlineMarkdown(plain);
    for (char& ch : text) {
        if (static_cast<unsigned char>(ch) < 0x20) ch = ' ';
    }
    return std::string(Trim(text));
}

// A slide's title for <Toc>, where an emoji's mark (emoji.h) is one once more.
std::string TitleText(std::string_view markdown) {
    std::string title = StripInlineMarkdown(markdown);
    for (size_t at = title.find(kEmojiMark); at != std::string::npos; at = title.find(kEmojiMark, at + 2)) {
        title.insert(at, 1, '$');
        const size_t end = title.find_first_not_of("\x0E\x0F\x10\x11\x12\x13\x14\x15\x16\x17", at + 2);
        title.insert(std::min(end, title.size()), 1, '$');
    }
    return title;
}

// What the files of a deck share while they are read.
struct Reading {
    Deck& deck;
    const PdfOptions& options;
    const bool slidev;
    double em;                           // the theme's text size in CSS pixels
    uint32_t line = 0;                   // the lines deck.text has
    // What deck.text has open at its end, for the next Slidev separator to close: an HTML block, by
    // its start condition (Html::HtmlBlockStart), which from 6 on a blank line ends, and otherwise
    // the line that ends it: a code fence, "-->", "</style>".
    int html = 0;
    std::string closing = {};
    // Slidev's:
    std::vector<YamlEntry> head = {};    // the first slide's front matter, which is the deck's
    std::vector<YamlEntry> defaults = {};   // what it says of every slide
    std::unique_ptr<Vault> vault = nullptr;   // from the first `src` on
    std::string home = {};               // the deck's folder, resolved
    size_t imports = 0;
    size_t importedBytes = 0;
    struct Title {
        uint32_t number;
        int level;
        std::string text;
    };
    std::vector<Title> titles = {};      // the slides' titles, for <Toc>
    struct Contents {
        size_t at;                       // in deck.text
        int minimum;
        int maximum;
    };
    std::vector<Contents> contents = {};
};

// Whether a Slidev setting is given and on.
bool IsOn(const std::string* value) {
    return value != nullptr && IsTrue(*value);
}

SlideLayout LayoutOf(std::string_view name) {
    struct Named {
        char name[16];
        SlideLayout layout;
    };
    static constexpr Named kLayouts[] = {
        { "center", SlideLayout::Center }, { "cover", SlideLayout::Cover }, { "intro", SlideLayout::Intro },
        { "section", SlideLayout::Section }, { "statement", SlideLayout::Statement }, { "fact", SlideLayout::Fact },
        { "quote", SlideLayout::Quote }, { "end", SlideLayout::End }, { "none", SlideLayout::None },
        { "two-cols", SlideLayout::TwoCols }, { "two-cols-header", SlideLayout::TwoColsHeader },
        { "image", SlideLayout::Image }, { "image-left", SlideLayout::ImageLeft }, { "image-right", SlideLayout::ImageRight },
        { "iframe-left", SlideLayout::ImageLeft }, { "iframe-right", SlideLayout::ImageRight },
    };
    for (const Named& named : kLayouts) {
        if (name == named.name) return named.layout;
    }
    return SlideLayout::Default;
}

// One file of a deck: its own, or one that a Slidev slide's `src` names.
class FileReader {
public:
    FileReader(Reading& reading, std::string_view source, const FileReader* importer)
        : r_(reading), deck_(reading.deck), source_(source), importer_(importer), depth_(importer != nullptr ? importer->depth_ + 1 : 0),
          comments_(source, "-->"sv), frontMatters_(source) {}

    // False once the build is cancelled.
    bool Read();

private:
    // ---- The source, a line at a time, and the text.
    std::string_view Line(size_t at) const { return LineOf(source_, at); }
    bool Cancelled() const {
        return r_.options.cancel != nullptr && r_.options.cancel->load(std::memory_order_relaxed);
    }
    void EndLine(uint32_t sourceLine) {
        deck_.text += '\n';
        r_.line++;
        if (r_.slidev) deck_.lines.push_back(importer_ != nullptr ? importLine_ : sourceLine);
    }
    // The source line at at_ as it is.
    void Copy() {
        deck_.text += Line(at_);
        EndLine(sourceLine_);
        at_ = NextLine(source_, at_);
        sourceLine_++;
    }
    void SkipTo(size_t to) {
        for (; at_ < to; at_ = NextLine(source_, at_)) sourceLine_++;
    }
    // The source from where the text stops up to `to`, on the line being read.
    void Flush(size_t to) {
        deck_.text += source_.substr(copied_, to - copied_);
        copied_ = to;
    }
    size_t LineEnd(size_t at) const { return at + LineOf(source_, at).size(); }
    // TextLine's line ends where `to` stands, when a comment or tag led past its end.
    void Reach(size_t to) {
        if (to > end_) end_ = LineEnd(to);
    }
    size_t NextBlankLine(size_t from);

    // ---- Both syntaxes.
    bool IndentedCode(std::string_view line);
    bool EndsItem(size_t item, size_t column, Start start, bool blank) const;
    bool CodeFence(std::string_view line);
    size_t FenceEnd(size_t from, const Fence& fence);
    void ItemFence(const Fence& fence);
    void TextLine();
    bool DisplayMath(std::string_view line);
    size_t SkipCode(size_t at);
    size_t SkipMath(size_t at);
    size_t CommentAt(size_t at, bool block);
    void Comment(std::string_view text);
    size_t ImageAt(size_t at);
    void AppendImage(std::string_view alt, std::string_view path, const DeckPicture* size);

    // ---- Marp.
    void Directive(const YamlEntry& entry);
    bool KnowsDirective(std::string_view key) const;
    bool BreaksAfter(std::string_view line, std::string_view next) const;
    void FindSpans(size_t from, size_t to);
    void WriteBreak();

    // ---- Slidev.
    bool Separator(std::string_view line);
    std::vector<YamlEntry> SkipSeparator(bool head = false);
    bool BlockFrontMatter(std::string_view line);
    bool Slot(std::string_view line);
    size_t TagAt(size_t at);
    void WriteSeparator(uint32_t sourceLine);
    void BeginSlide(std::vector<YamlEntry>&& entries, uint32_t sourceLine);
    void FinishSlide(size_t end);
    void AddSlide(std::string_view note);
    void Rollback();
    bool Import(const std::string& source);
    void SetHead(const std::vector<YamlEntry>& entries);
    const std::string* Setting(std::string_view key, std::string_view* prefix = nullptr) const;
    bool Shows(uint32_t number) const;
    std::string Located(std::string_view path, std::string_view prefix) const;
    std::shared_ptr<const std::string> Shared(std::string&& source);

    Reading& r_;
    Deck& deck_;
    const std::string_view source_;
    const FileReader* const importer_;
    const int depth_;
    size_t at_ = 0;                      // where the next line begins
    uint32_t sourceLine_ = 0;            // and its number
    size_t copied_ = 0;                  // TextLine: the source the text has so far
    size_t end_ = 0;                     // the end of the line TextLine reads, a later one after a comment or tag over lines
    bool prose_ = false;                 // the line before is a paragraph's
    bool blankBefore_ = true;            // or blank
    bool table_ = false;                 // or a table's
    // The list items the line may be in, the innermost last: the columns of their markers and of their text.
    struct Item {
        size_t base;
        size_t content;
    };
    std::vector<Item> items_;
    size_t imageBudget_ = 0;             // the bytes ParseImageAt may still read of this line
    size_t mathOf_ = kNone;              // the end of the line whose last formulas' ends these are, 0 for none
    size_t lastDollar_ = 0;
    size_t lastDollars_ = 0;
    // Marp's: the code spans, formulas, tags and link targets over a line's end of the lines up to `spansTo_`, and
    // whether those lines have inline Markdown at all.
    size_t spansTo_ = 0;
    std::vector<std::pair<size_t, size_t>> spans_;
    size_t span_ = 0;                    // the first that ends after the last line's end asked for
    size_t breakAt_ = kNone;             // where in the text a <br> is due once a line with text follows
    bool marked_ = false;
    Finder comments_;
    FrontMatters frontMatters_;
    size_t blank_ = 0;                   // NextBlankLine's last answer
    size_t noFence_[2] = { kNone, kNone };   // the shortest fence of backticks and of tildes that nothing closes from here on
    size_t runsOf_ = kNone;              // the end of the line whose backtick runs `runs_` has
    std::array<size_t, kMaxFence> runs_ = {};   // by length, where the line's last run of it begins

    // Slidev's slide:
    struct Mark {
        size_t text;
        size_t lines;
        size_t slots;
        size_t contents;
        uint32_t line;
        int html;
        std::string closing;
    };
    Mark mark_ = {};                     // the deck before it
    std::vector<YamlEntry> entries_;     // its front matter
    uint32_t slideSource_ = 0;           // the source line of its separator
    uint32_t slideLine_ = 0;             // its first line of the text
    bool begun_ = false;                 // it has a front matter, or a line that is not blank
    uint32_t count_ = 0;                 // the file's slides so far
    std::string_view note_;              // its last comment
    size_t noteEnd_ = kNone;             // and where that ends
    std::string_view title_;             // its first heading
    int titleLevel_ = 0;
    // An imported file's:
    std::string path_;                   // resolved, as `folder_`
    std::string folder_;
    std::string prefix_;                 // from the deck's folder to its own, before its relative image paths
    uint32_t importLine_ = 0;            // the source line of the slide that imports it, for all of its lines
    struct Override {
        YamlEntry entry;
        std::string prefix;              // of the file that has it
    };
    std::vector<Override> overrides_;    // what the slides that import it say of theirs
    std::shared_ptr<const std::string> shared_;   // the last picture's source
    std::vector<std::pair<double, double>> range_;   // the slides taken, all when empty
    bool cancelled_ = false;
};

bool FileReader::Read() {
    if (r_.slidev) {
        // The separator that begins the deck has no slide before it.
        std::vector<YamlEntry> entries;
        const size_t first = std::min(source_.find_first_not_of(" \t\r\n"sv), source_.size());
        const size_t start = first == 0 ? 0 : source_.rfind('\n', first - 1) + 1;
        if (IsSeparator(Line(start))) {
            SkipTo(start);
            entries = SkipSeparator(true);
        }
        if (importer_ == nullptr) SetHead(entries);
        BeginSlide(std::move(entries), 0);
    } else {
        std::string_view yaml;
        size_t after = 0;
        if (FrontMatterOf(source_, yaml, after)) {
            // It stays in the text, which the parser skips.
            const std::vector<YamlEntry> entries = YamlEntries(yaml, true);
            deck_.plain = !HasKeyOf(entries, " marp ");
            for (const YamlEntry& entry : entries) Directive(entry);
            for (const DeckDirective& directive : deck_.directives) {
                if (directive.key == DeckDirective::Key::Class && !directive.spot) deck_.look = LookOf(directive.value, deck_.theme);
            }
            while (at_ < after) Copy();
            blankBefore_ = true;
        }
    }
    for (uint32_t steps = 0; at_ < source_.size() && !cancelled_; steps++) {
        if ((steps & 255) == 0 && Cancelled()) return false;
        const std::string_view line = Line(at_);
        if (r_.slidev && (Separator(line) || BlockFrontMatter(line) || Slot(line))) continue;
        if (!IndentedCode(line) && !CodeFence(line)) TextLine();
    }
    if (r_.slidev && !cancelled_) FinishSlide(source_.size());
    return !cancelled_;
}

// The start of the first blank line at or after `from`, which only grows, or the source's end.
size_t FileReader::NextBlankLine(size_t from) {
    if (from <= blank_ && blank_ != 0) return blank_;
    size_t at = from == 0 ? 0 : source_.find('\n', from - 1);
    if (from != 0) at = at == kNone ? source_.size() : at + 1;
    while (at < source_.size() && !Trim(Line(at)).empty()) at = NextLine(source_, at);
    return blank_ = at;
}

// Whether a line whose text begins at `column` as `start`, after a blank line or not, ends the open item `item`: as
// the parser takes the lines of a list item.
bool FileReader::EndsItem(size_t item, size_t column, Start start, bool blank) const {
    return (start == Start::Item && column < items_[item].content) || (column <= items_[item].base && (blank || start != Start::None));
}

// The list items `line` ends or begins; and the line as it is when it is indented code.
bool FileReader::IndentedCode(std::string_view line) {
    size_t at = 0;
    size_t column = ColumnsOf(line, &at);
    std::string_view text = line.substr(at);
    if (r_.html != 0 || Trim(text).empty()) return false;
    Start start = StartOf(text);
    for (size_t item = 0; item < items_.size(); item++) {
        if (!EndsItem(item, column, start, blankBefore_)) continue;
        items_.resize(item);
        break;
    }
    if (!prose_ && column >= (items_.empty() ? 0 : items_.back().content) + 4) {
        begun_ = true;
        blankBefore_ = false;
        Copy();
        return true;
    }
    // An item's text may begin with a marker too.
    while (start == Start::Item) {
        const size_t marker = MarkerOf(text);
        size_t blanks = 0;
        const size_t gap = ColumnsOf(text.substr(marker), &blanks);
        const bool empty = Trim(text.substr(marker)).empty();
        if (items_.size() < kMaxItems) items_.push_back({ column, column + marker + (empty || gap > 4 ? 1 : gap) });
        prose_ = false;
        if (empty) break;
        column += marker + gap;
        text.remove_prefix(marker + blanks);
        start = StartOf(text);
    }
    return false;
}

// Fenced code, up to its last line, as it is; false when `line` begins none.
bool FileReader::CodeFence(std::string_view line) {
    if (r_.html != 0) return false;
    const Fence fence = FenceOf(line);
    if (fence.marker == 0) return false;
    begun_ = true;
    prose_ = false;
    blankBefore_ = false;
    breakAt_ = kNone;
    if (fence.quoted) {
        // Its quote ends it too.
        Copy();
        while (at_ < source_.size()) {
            const std::string_view quoted = Line(at_);
            if (Trim(quoted).substr(0, 1) != ">"sv) break;
            Copy();
            if (Closes(FenceOf(quoted), fence)) break;
        }
        return true;
    }
    if (!items_.empty()) {
        ItemFence(fence);
        return true;
    }
    const size_t first = NextLine(source_, at_);
    const size_t close = FenceEnd(first, fence);
    if (close == kNone) {
        // Nothing closes it: code to the end, in Slidev, which cuts a deck into slides first, to the
        // next separator, which then closes it here.
        if (r_.slidev) r_.closing.assign(fence.length, fence.marker);
        do Copy();
        while (at_ < source_.size() && !(r_.slidev && IsSeparator(Line(at_))));
        return true;
    }
    if (r_.slidev && line.find("magic-move"sv) != kNone) {
        // The steps of an animation, each a code block: the last is what stays.
        size_t from = kNone;
        size_t to = kNone;
        for (size_t at = first; at < close;) {
            const Fence inner = FenceOf(Line(at));
            size_t end = NextLine(source_, at);
            if (inner.marker == 0) {
                at = end;
                continue;
            }
            while (end < close && !Closes(FenceOf(Line(end)), inner)) end = NextLine(source_, end);
            from = at;
            to = end;
            at = end < close ? NextLine(source_, end) : close;
        }
        if (from != kNone) {
            SkipTo(from);
            while (at_ < close && at_ <= to) Copy();
            if (to >= close) {
                deck_.text += std::string(FenceOf(Line(from)).length, FenceOf(Line(from)).marker);
                EndLine(sourceLine_);
            }
            SkipTo(NextLine(source_, close));
            return true;
        }
    }
    while (at_ <= close && at_ < source_.size()) Copy();
    return true;
}

// Where the line that closes `fence` begins, from `from` on. A search that fails is remembered, so that
// openers nothing closes do not each read to the end.
size_t FileReader::FenceEnd(size_t from, const Fence& fence) {
    size_t& none = noFence_[fence.marker == '~'];
    const size_t length = std::min(fence.length, kMaxFence);
    if (length >= none) return kNone;
    for (size_t at = from; at < source_.size(); at = NextLine(source_, at)) {
        const Fence end = FenceOf(Line(at));
        if (!end.quoted && Closes(end, fence)) return at;
    }
    none = length;
    return kNone;
}

// Fenced code inside of a list item, which ends with the item too.
void FileReader::ItemFence(const Fence& fence) {
    Copy();
    bool blank = false;
    while (at_ < source_.size()) {
        const std::string_view line = Line(at_);
        if (Trim(line).empty()) {
            blank = true;
            Copy();
            continue;
        }
        size_t text = 0;
        const size_t column = ColumnsOf(line, &text);
        const Start start = StartOf(line.substr(text));
        for (size_t item = 0; item < items_.size(); item++) {
            if (EndsItem(item, column, start, blank)) {
                blankBefore_ = blank;
                return;
            }
        }
        blank = false;
        Copy();
        if (Closes(FenceOf(line), fence)) return;
    }
}

// A line of text or HTML, and the lines a comment or tag it begins ends on: comments emptied,
// images, links and tags as the parser reads them.
void FileReader::TextLine() {
    const std::string_view line = Line(at_);
    const std::string_view trimmed = Trim(line);
    if (trimmed.empty()) {
        if (r_.html >= 6) r_.html = 0;
        prose_ = table_ = false;
        blankBefore_ = true;
        breakAt_ = kNone;
        Copy();
        return;
    }
    begun_ = true;
    blankBefore_ = false;
    if (r_.html != 0 && r_.html < 6) {
        // Raw HTML, a style sheet or script, to the line that ends it.
        if (Html::HtmlBlockEnds(line, r_.html)) {
            r_.html = 0;
            r_.closing.clear();
        }
        Copy();
        return;
    }
    const size_t indent = line.find_first_not_of(" \t"sv);
    const bool comment = StartsWith(trimmed, "<!--"sv);
    if (comment && r_.html == 0 && comments_.Next(at_ + indent + 2) == kNone) {
        // A comment that never ends hides the rest, in Slidev the rest of the slide.
        if (r_.slidev) r_.closing = "-->";
        do Copy();
        while (at_ < source_.size() && !(r_.slidev && IsSeparator(Line(at_))));
        return;
    }
    const auto startOf = [this](std::string_view text) {
        const int start = Html::HtmlBlockStart(text);
        return start == 2 || (start == 7 && prose_) ? 0 : start;
    };
    const bool markdown = r_.html == 0 && !(trimmed[0] == '<' && indent < 4 && startOf(trimmed) != 0);
    if (markdown && DisplayMath(line)) return;
    if (r_.slidev && markdown && trimmed[0] == '#' && titleLevel_ == 0) {
        const size_t hashes = std::min(trimmed.find_first_not_of('#'), trimmed.size());
        if (hashes <= 6 && hashes < trimmed.size() && IsBlank(trimmed[hashes])) {
            titleLevel_ = static_cast<int>(hashes);
            title_ = Trim(trimmed.substr(hashes));
        }
    }
    if (!r_.slidev && markdown && at_ >= spansTo_) FindSpans(at_, NextBlankLine(at_));
    size_t written = deck_.text.size();
    copied_ = at_;
    end_ = at_ + line.size();
    imageBudget_ = 16 * line.size() + (size_t(64) << 10);
    const size_t lineEnd = end_;
    const auto next = [this, markdown](size_t at) {
        const std::string_view text = source_.substr(0, end_);
        return markdown ? FindAny(text, at, '<', '`', '$', '\\', '!', ']') : text.find('<', at);
    };
    for (size_t at = at_ + indent; (at = next(at)) < end_;) {
        const char ch = source_[at];
        if (ch == '<') {
            const size_t after = source_.compare(at, 4, "<!--"sv) == 0 ? CommentAt(at, at == at_ + indent)
                : r_.slidev ? TagAt(at) : 0;
            at = after != 0 ? after : at + 1;
        } else if (!markdown) {
            at++;
        } else if (ch == '`') {
            at = SkipCode(at);
        } else if (ch == '$') {
            at = SkipMath(at);
        } else if (ch == '\\') {
            at += 2;
        } else if (ch == '!' && at + 1 < end_ && source_[at + 1] == '[') {
            at = ImageAt(at);
        } else if (ch == ']' && r_.slidev && end_ - at > 3 && source_.compare(at, 3, "](/"sv) == 0 && source_[at + 3] != '/') {
            // A link to a slide, "/3", or to a file of the public folder.
            size_t digits = at + 3;
            while (digits < end_ && IsDigit(source_[digits])) digits++;
            Flush(at + 2);
            if (digits > at + 3 && digits < end_ && source_[digits] == ')') {
                deck_.text += "#slide.";
                copied_ = at + 3;
            } else {
                deck_.text += "public";
            }
            at += 3;
        } else {
            at++;
        }
    }
    Flush(end_);
    const size_t lineStart = end_ == lineEnd ? at_ : source_.rfind('\n', end_ - 1) + 1;
    const std::string_view last = source_.substr(lineStart, end_ - lineStart);
    at_ = NextLine(source_, end_);
    if (!r_.slidev && markdown) {
        table_ = table_ || (prose_ && last.find('|') != kNone && last.find('-') != kNone && last.find_first_not_of(" \t|:-"sv) == kNone);
    }
    if (!Trim(std::string_view(deck_.text).substr(written)).empty()) {
        // The line before, broken only now that this one has text left, and this one if the next is to go on.
        if (breakAt_ != kNone) {
            deck_.text.insert(breakAt_, "<br>");
            written += 4;
            breakAt_ = kNone;
        }
        if (!r_.slidev && markdown && at_ < source_.size() && BreaksAfter(last, Line(at_))) WriteBreak();
    }
    // The HTML block the written line begins.
    std::string_view now = std::string_view(deck_.text).substr(written);
    now = Trim(now.substr(0, now.find('\n')));
    if (r_.html == 0 && indent < 4 && !now.empty() && now[0] == '<') {
        r_.html = startOf(now);
        if (r_.html != 0 && r_.html < 6) {
            if (Html::HtmlBlockEnds(now, r_.html)) {
                r_.html = 0;
            } else {
                r_.closing = r_.html == 1 ? "</style>" : r_.html == 3 ? "?>" : r_.html == 4 ? ">" : "]]>";
            }
        }
    }
    prose_ = r_.html == 0 && trimmed[0] != '#' && deck_.text.size() > written && deck_.text.back() != '\n' &&
        !(comment && now == "<!---->"sv);
    EndLine(sourceLine_);
    sourceLine_++;
}

// A display formula over lines, "$$" or "\\[" to the line that ends it, as it is but for Slidev's "$$ {1|3|all}", the
// steps in which its lines are shown; false when `line` begins none.
bool FileReader::DisplayMath(std::string_view line) {
    const std::string_view text = Trim(line);
    const bool dollars = StartsWith(text, "$$"sv);
    if (!dollars && text != "\\["sv) return false;
    const std::string_view steps = Trim(text.substr(2));
    const size_t stepsEnd = steps.find('}');
    const bool stepped = r_.slidev && dollars && !steps.empty() && steps[0] == '{' && text.back() == '}' && stepsEnd > 1 &&
        steps.find_first_not_of("0123456789,|-* allnonehide"sv, 1) == stepsEnd;
    if (dollars && !stepped && steps.find("$$"sv) != kNone) return false;
    size_t close = NextLine(source_, at_);
    for (;; close = NextLine(source_, close)) {
        if (close >= source_.size()) return false;
        const std::string_view next = Trim(Line(close));
        if (next.empty() || FenceOf(next).marker != 0 || (r_.slidev && IsSeparator(Line(close))) || (!dollars && next == "\\["sv)) return false;
        if (dollars ? next.find("$$"sv) != kNone : next.size() >= 2 && next.substr(next.size() - 2) == "\\]"sv) break;
    }
    if (stepped) {
        deck_.text += "$$";
        EndLine(sourceLine_);
        SkipTo(NextLine(source_, at_));
    }
    while (at_ <= close && at_ < source_.size()) Copy();
    prose_ = false;
    return true;
}

// Past the formula that the '$' at `at` begins within its line, or past it when the line has no end for one. Where
// the line's last ends are is found once.
size_t FileReader::SkipMath(size_t at) {
    const auto endsAt = [this](size_t dollar) {
        return !IsBlank(source_[dollar - 1]) && source_[dollar - 1] != '\\' && (dollar + 1 >= end_ || !IsDigit(source_[dollar + 1]));
    };
    if (mathOf_ != end_) {
        mathOf_ = end_;
        lastDollar_ = lastDollars_ = 0;
        for (size_t dollar = source_.find('$', at + 1); dollar < end_; dollar = source_.find('$', dollar + 1)) {
            if (endsAt(dollar)) lastDollar_ = dollar;
            if (source_[dollar - 1] == '$') lastDollars_ = dollar - 1;
        }
    }
    if (at + 1 < end_ && source_[at + 1] == '$') return lastDollars_ > at + 1 ? source_.find("$$"sv, at + 2) + 2 : at + 2;
    if (lastDollar_ <= at || at + 1 >= end_ || IsBlank(source_[at + 1])) return at + 1;
    size_t dollar = source_.find('$', at + 1);
    while (!endsAt(dollar)) dollar = source_.find('$', dollar + 1);
    return dollar + 1;
}

// Past the code span that the backticks at `at` begin, or past them when the line has no other run as
// long: found in one pass over the line, so that a line of unmatched runs stays linear.
size_t FileReader::SkipCode(size_t at) {
    const auto runEnd = [this](size_t from) {
        while (from < end_ && source_[from] == '`') from++;
        return from;
    };
    if (runsOf_ != end_) {
        runsOf_ = end_;
        runs_.fill(0);
        for (size_t run = at; run < end_; run = std::min(source_.find('`', run), end_)) {
            const size_t next = runEnd(run);
            if (next - run < runs_.size()) runs_[next - run] = run;
            run = next;
        }
    }
    const size_t end = runEnd(at);
    const size_t length = end - at;
    if (length >= runs_.size() || runs_[length] <= at) return end;
    for (size_t run = source_.find('`', end); run < end_; run = source_.find('`', run)) {
        const size_t next = runEnd(run);
        if (next - run == length) return next;
        run = next;
    }
    return end;
}

// The comment at `at` (`block`: its line begins with it), emptied in the text, with a '.' for each line
// between its first and its last, so that no blank line ends what it stands in. The position after it,
// or 0 when it is none: not closed, or in a line of text and over a blank line.
size_t FileReader::CommentAt(size_t at, bool block) {
    const size_t close = comments_.Next(at + 2);
    if (close == kNone || (!block && NextBlankLine(at) < close)) return 0;
    const size_t begin = std::min(at + 4, close);
    const std::string_view inside = source_.substr(begin, close - begin);
    Flush(at);
    deck_.text += "<!--";
    Comment(inside);
    for (size_t feed = inside.find('\n'); feed != kNone;) {
        EndLine(sourceLine_);
        sourceLine_++;
        feed = inside.find('\n', feed + 1);
        if (feed != kNone) deck_.text += '.';
    }
    deck_.text += "-->";
    copied_ = close + 3;
    Reach(copied_);
    if (r_.slidev) {
        note_ = Trim(inside);
        noteEnd_ = copied_;
    }
    return copied_;
}

// What a comment of a Marp deck is: directives, the mark of a heading as wide as its slide, a remark for
// another tool, or a note for the presenter.
void FileReader::Comment(std::string_view text) {
    text = Trim(text);
    if (r_.slidev || text.empty()) return;
    if (text == "fit"sv) {
        if (deck_.fitLines.empty() || deck_.fitLines.back() != r_.line) deck_.fitLines.push_back(r_.line);
        return;
    }
    if (StartsWith(text, "prettier-ignore"sv) || StartsWith(text, "markdownlint-"sv) || StartsWith(text, "lint "sv)) return;
    if (IsKeyLine(FirstLine(text))) {
        const std::vector<YamlEntry> entries = YamlEntries(text, true);
        if (std::any_of(entries.begin(), entries.end(), [this](const YamlEntry& entry) { return entry.parent.empty() && KnowsDirective(entry.key); })) {
            for (const YamlEntry& entry : entries) Directive(entry);
            return;
        }
    }
    deck_.notes.push_back({ r_.line, std::string(Cut(text, kMaxNoteBytes)) });
}

constexpr char kMarpLocals[] =
    " paginate header footer class backgroundColor backgroundImage backgroundSize backgroundPosition backgroundRepeat color "
    "transition ";
constexpr char kMarpGlobals[] =
    " theme size headingDivider lang title author description keywords style math url image marp ";

bool FileReader::KnowsDirective(std::string_view key) const {
    return HasWord(kMarpGlobals, key) || HasWord(kMarpLocals, StartsWith(key, "_"sv) ? key.substr(1) : key);
}

void FileReader::Directive(const YamlEntry& entry) {
    using Key = DeckDirective::Key;
    if (!entry.parent.empty()) return;
    std::string_view key = entry.key;
    const std::string& value = entry.value;
    if (key == "theme"sv) {
        deck_.theme = value == "gaia"sv ? DeckTheme::MarpGaia : value == "uncover"sv ? DeckTheme::MarpUncover : DeckTheme::MarpDefault;
        r_.em = DeckTextPixels(deck_.theme);
    } else if (key == "size"sv) {
        deck_.width = value == "4:3"sv ? 720.0 : 960.0;
    } else if (key == "headingDivider"sv) {
        int levels = 0;
        ForEachWord(value, " ,\t"sv, [&](std::string_view word) {
            if (word.size() != 1 || word[0] < '1' || word[0] > '6') return;
            const int bit = 1 << (word[0] - '0');
            levels |= entry.list ? bit : (bit - 1) * 2 & 0x7E;
        });
        deck_.dividers = static_cast<uint8_t>(levels);
    } else if (key == "title"sv) {
        deck_.meta.title = value;
    } else if (key == "author"sv) {
        deck_.meta.author = value;
    } else if (key == "description"sv) {
        deck_.meta.subject = value;
    } else if (key == "keywords"sv) {
        deck_.meta.keywords = value;
    } else if (key == "lang"sv) {
        if (IsLanguageTag(value)) deck_.meta.lang = value;
    } else {
        DeckDirective directive;
        directive.line = r_.line;
        directive.spot = StartsWith(key, "_"sv);
        if (directive.spot) key.remove_prefix(1);
        directive.value = value;
        uint32_t color = 0;
        if (key == "paginate"sv) directive.key = Key::Paginate;
        else if (key == "class"sv) directive.key = Key::Class;
        else if (key == "color"sv || key == "backgroundColor"sv) {
            directive.key = key == "color"sv ? Key::Color : Key::BackgroundColor;
            if (ParseCssColor(value, color)) directive.color = static_cast<int32_t>(color);
        } else if (key == "backgroundImage"sv) {
            directive.key = Key::BackgroundImage;
            const std::string_view url = CssUrl(value);
            if (!url.empty()) directive.url = std::make_shared<const std::string>(url);
        } else if (key == "backgroundSize"sv) directive.key = Key::BackgroundSize;
        else if (key == "header"sv || key == "footer"sv) {
            directive.key = key == "header"sv ? Key::Header : Key::Footer;
            directive.value = BandText(value);
            deck_.bands += directive.value;
            deck_.bands += '\n';
        } else {
            return;
        }
        deck_.directives.push_back(std::move(directive));
    }
}

// Whether Marp breaks the line after `line`: both are lines of one paragraph, of one quote, `line` maybe the first
// of a list item's.
bool FileReader::BreaksAfter(std::string_view line, std::string_view next) const {
    if (table_) return false;
    const auto prose = [](std::string_view text, bool first, int& quotes) {
        for (;;) {
            text = Trim(text);
            if (text.empty()) return false;
            const size_t marker = text[0] == '>' ? 1 : first ? MarkerOf(text) : 0;
            if (marker == 0) break;
            quotes += text[0] == '>';
            text.remove_prefix(marker);
        }
        // A row of a table; the row under its head may have no '|' before it.
        if (text[0] == '|' || (text.find('|') != kNone && text.find_first_not_of(" \t|:-"sv) == kNone)) return false;
        // The mark of an alert, and the definition of a link or a note, which are read by the line.
        if (text[0] == '[' && ((quotes > 0 && StartsWith(text, "[!"sv)) || text.compare(std::min(text.find(']'), text.size()), 2, "]:"sv) == 0)) return false;
        return StartOf(text) == Start::None && !IsRow(text);
    };
    int quotes = 0;
    int nextQuotes = 0;
    return prose(line, true, quotes) && prose(next, false, nextQuotes) && quotes == nextQuotes;
}

// Notes what a line's end may lie in, in the lines from `from` to the blank line `to`: code spans, formulas, tags and
// the targets of links, in which no line break can be written.
void FileReader::FindSpans(size_t from, size_t to) {
    spansTo_ = std::max(to, from + 1);
    spans_.clear();
    span_ = 0;
    const std::string_view text = source_.substr(0, to);
    marked_ = FindAny(text, from, '`', '$', '[', ']', '*', '_', '~', '<', '\\') != kNone;
    if (!marked_) return;
    // Where the last run of backticks of each length, "$$" and '$' begin: a search past them finds nothing.
    std::array<size_t, kMaxFence> runs{};
    size_t dollars = 0;
    size_t dollar = 0;
    for (size_t at = FindAny(text, from, '`', '$'); at != kNone; at = FindAny(text, at, '`', '$')) {
        const size_t end = std::min(text.find_first_not_of(text[at], at), to);
        if (text[at] == '`') {
            if (end - at < runs.size()) runs[end - at] = at;
        } else {
            (end - at > 1 ? dollars : dollar) = at;
        }
        at = end;
    }
    const auto note = [this, text](size_t begin, size_t end) {
        if (text.substr(begin, end - begin).find('\n') != kNone) spans_.emplace_back(begin, end);
        return end;
    };
    Html::QuoteCache quotes;
    Html::TagToken tag;
    size_t openTarget = 0;     // no ')' ends a target from here on
    for (size_t at = from; (at = FindAny(text, at, '\\', '`', '$', ']', '<')) < to;) {
        const char ch = text[at];
        if (ch == '\\') {
            at += 2;
        } else if (ch == '`' || ch == '$') {
            const size_t end = std::min(text.find_first_not_of(ch, at), to);
            const size_t length = end - at;
            const size_t last = ch == '`' ? length < runs.size() ? runs[length] : 0 : length > 1 ? dollars : dollar;
            size_t close = last >= end ? text.find(ch, end) : kNone;
            while (close != kNone && ch == '`' && std::min(text.find_first_not_of(ch, close), to) - close != length) {
                close = text.find(ch, std::min(text.find_first_not_of(ch, close), to));
            }
            at = close == kNone ? end : note(at, std::min(text.find_first_not_of(ch, close), to));
        } else if (ch == ']' && at + 1 < to && text[at + 1] == '(' && at >= openTarget) {
            const size_t close = text.find(')', at + 2);
            if (close == kNone) openTarget = to;
            at = close == kNone ? at + 2 : note(at + 1, close + 1);
        } else if (ch == '<') {
            const uint32_t length = Html::ScanTag(text, at, quotes, tag);
            at = length == 0 ? at + 1 : note(at, at + length);
        } else {
            at++;
        }
    }
}

// Breaks the line the text ends with, which ended at end_ in the source: with the two blanks that do in Markdown, or
// where a line's end may be within emphasis or a link, which they would part, with a <br> (breakAt_).
void FileReader::WriteBreak() {
    std::string& out = deck_.text;
    if (!marked_) {
        out += "  ";
        return;
    }
    while (span_ < spans_.size() && spans_[span_].second <= end_) span_++;
    if (span_ < spans_.size() && spans_[span_].first < end_) return;
    // A backslash at the end breaks it by itself, in Marp.
    size_t slashes = 0;
    while (slashes < out.size() && out[out.size() - 1 - slashes] == '\\') slashes++;
    if (slashes % 2 != 0) out.pop_back();
    breakAt_ = out.size();
}

// The image at `at`, as the text has it: a background's leaves it, one with a size gets its mark, one
// of a Slidev deck its path. The position after it.
size_t FileReader::ImageAt(size_t at) {
    std::string alt;
    ImageSource image;
    const size_t close = imageBudget_ == 0 ? 0 : ParseImageAt(source_.substr(0, end_), at, alt, image);
    imageBudget_ -= std::min(imageBudget_, (close == 0 ? end_ : close) - at);
    if (close == 0) return at + 2;
    const std::string_view label = source_.substr(at + 2, source_.find("](", at + 2) - at - 2);
    if (r_.slidev) {
        const std::string path = Located(image.src, prefix_);
        if (path != image.src) {
            Flush(at);
            AppendImage(label, path, nullptr);
            copied_ = close;
        }
        return close;
    }
    ImageWords words = ReadImageWords(label, r_.em);
    uint32_t color = 0;
    if (ParseCssColor(image.src, color)) {
        // "![bg](#123)" and "![](#fff)": colours of the slide.
        DeckDirective directive;
        directive.line = r_.line;
        directive.key = words.background ? DeckDirective::Key::BackgroundColor : DeckDirective::Key::Color;
        directive.spot = true;
        directive.color = static_cast<int32_t>(color);
        deck_.directives.push_back(std::move(directive));
    } else if (words.background) {
        words.picture.src = std::make_shared<const std::string>(std::move(image.src));
        deck_.backgrounds.push_back({ r_.line, std::move(words.picture), words.side, words.vertical, words.share });
    } else if (words.any) {
        Flush(at);
        AppendImage(words.rest, image.src, &words.picture);
    } else {
        return close;
    }
    if (copied_ < at) Flush(at);
    copied_ = close;
    return close;
}

void FileReader::AppendImage(std::string_view alt, std::string_view path, const DeckPicture* size) {
    std::string& out = deck_.text;
    out += "![";
    out += alt;
    out += "](";
    const bool angle = path.find_first_of(" \t"sv) != kNone;
    if (angle) out += '<';
    for (const char ch : path) {
        if (ch == '\\' || (!angle && (ch == '(' || ch == ')' || ch == '<' || ch == '>'))) out += '\\';
        out += ch;
    }
    if (size != nullptr && (size->width != 0.0f || size->height != 0.0f)) {
        out += kSizeMark;
        out += std::to_string(deck_.imageSizes.size());
        deck_.imageSizes.emplace_back(size->width, size->height);
    }
    if (angle) out += '>';
    out += ')';
}

// ---------------------------------------------------------------------------------------------
// Slidev

// The front matter of the separator at at_, both passed over.
std::vector<YamlEntry> FileReader::SkipSeparator(bool head) {
    const std::string_view line = Line(at_);
    SkipTo(NextLine(source_, at_));
    std::vector<YamlEntry> entries;
    size_t after = 0;
    if ((line.size() == 3 || line[3] != '-') && frontMatters_.Read(at_, head, entries, after)) SkipTo(after);
    return entries;
}

// The first slide's front matter as the deck's.
void FileReader::SetHead(const std::vector<YamlEntry>& entries) {
    r_.head = entries;
    r_.defaults.clear();
    for (const YamlEntry& entry : entries) {
        if (entry.parent == "defaults" && HasWord(kSlidevSlideKeys, entry.key)) r_.defaults.push_back(entry);
    }
}

bool FileReader::Separator(std::string_view line) {
    if (!IsSeparator(line)) return false;
    const uint32_t sourceLine = sourceLine_;
    if (deck_.slides.size() + 1 >= kMaxSlides) {
        // Past the limit the text goes on on the last slide.
        SkipSeparator();
        WriteSeparator(sourceLine);
        return true;
    }
    FinishSlide(at_);
    BeginSlide(SkipSeparator(), sourceLine);
    return true;
}

// The slide's front matter as a YAML code block before anything else of it.
bool FileReader::BlockFrontMatter(std::string_view line) {
    if (begun_) return false;
    const std::string_view info = Trim(line);
    if (info != "```yaml"sv && info != "```yml"sv) return false;
    const size_t first = NextLine(source_, at_);
    const size_t close = FenceEnd(first, FenceOf(line));
    if (close == kNone) return false;
    entries_ = YamlEntries(source_.substr(first, close - first), false);
    if (importer_ == nullptr && count_ == 0) SetHead(entries_);
    SkipTo(NextLine(source_, close));
    begun_ = true;
    return true;
}

bool FileReader::Slot(std::string_view line) {
    const std::string_view name = SlotName(line);
    if (name.empty()) return false;
    const SlideSlot slot = name == "left"sv ? SlideSlot::Left : name == "right"sv ? SlideSlot::Right
        : name == "bottom"sv ? SlideSlot::Bottom : SlideSlot::Main;
    deck_.slots.push_back({ r_.line, slot });
    begun_ = true;
    WriteSeparator(sourceLine_);
    SkipTo(NextLine(source_, at_));
    return true;
}

// Lines that end what the text has open: code or raw HTML with its last line, an HTML block with a blank one, a
// paragraph or list with a comment.
void FileReader::WriteSeparator(uint32_t sourceLine) {
    deck_.text += r_.closing;
    EndLine(sourceLine);
    deck_.text += "<!---->";
    EndLine(sourceLine);
    r_.closing.clear();
    r_.html = 0;
    prose_ = table_ = false;
    blankBefore_ = true;
    items_.clear();
}

void FileReader::BeginSlide(std::vector<YamlEntry>&& entries, uint32_t sourceLine) {
    entries_ = std::move(entries);
    begun_ = !entries_.empty();
    note_ = std::string_view();
    noteEnd_ = kNone;
    title_ = std::string_view();
    titleLevel_ = 0;
    slideSource_ = sourceLine;
    mark_ = { deck_.text.size(), deck_.lines.size(), deck_.slots.size(), r_.contents.size(), r_.line, r_.html, r_.closing };
    slideLine_ = r_.line;
    WriteSeparator(sourceLine);
}

// Takes the slide back out of the deck.
void FileReader::Rollback() {
    deck_.text.resize(mark_.text);
    deck_.lines.resize(mark_.lines);
    deck_.slots.resize(mark_.slots);
    r_.contents.resize(mark_.contents);
    r_.line = mark_.line;
    r_.html = mark_.html;
    r_.closing = mark_.closing;
}

// The slide that ends at `end` of the source: one of the deck's, unless it is hidden, not among those
// asked for, or stands for another file's.
void FileReader::FinishSlide(size_t end) {
    count_++;
    if (IsOn(Setting("hide"sv)) || IsOn(Setting("disabled"sv)) || !Shows(count_) || deck_.slides.size() >= kMaxSlides) {
        Rollback();
        return;
    }
    const std::string* const setting = Setting("src"sv);
    if (setting != nullptr && !setting->empty()) {
        std::string source = *setting;
        Rollback();
        if (Import(source)) return;
        // It cannot be read: its path in its place.
        WriteSeparator(slideSource_);
        source.erase(std::remove_if(source.begin(), source.end(), [](char ch) { return ch == '`' || ch == '\n' || ch == '\r'; }), source.end());
        deck_.text += '`';
        deck_.text += source;
        deck_.text += '`';
        EndLine(slideSource_);
        AddSlide(std::string_view());
        return;
    }
    const bool last = noteEnd_ != kNone && source_.find_first_not_of(" \t\r\n"sv, noteEnd_) >= end;
    AddSlide(last ? note_ : std::string_view());
}

// The value of `key` for the slide: of the slides that import its file, its own, the deck's default; and
// `prefix`, of the file that has it (Located).
const std::string* FileReader::Setting(std::string_view key, std::string_view* prefix) const {
    for (const Override& other : overrides_) {
        if (other.entry.key != key) continue;
        if (prefix != nullptr) *prefix = other.prefix;
        return &other.entry.value;
    }
    for (const YamlEntry& entry : entries_) {
        if (entry.key != key || !entry.parent.empty()) continue;
        if (prefix != nullptr) *prefix = prefix_;
        return &entry.value;
    }
    for (const YamlEntry& entry : r_.defaults) {
        if (entry.key != key) continue;
        if (prefix != nullptr) *prefix = std::string_view();
        return &entry.value;
    }
    return nullptr;
}

bool FileReader::Shows(uint32_t number) const {
    return range_.empty() || std::any_of(range_.begin(), range_.end(),
        [number](const std::pair<double, double>& part) { return number >= part.first && number <= part.second; });
}

// Where an image's path leads from the deck's folder: "/x" is a file of its folder `public`, and a
// relative path of an imported file begins at that file's folder, `prefix`.
std::string FileReader::Located(std::string_view path, std::string_view prefix) const {
    if (path.size() > 1 && path[0] == '/' && path[1] != '/') return "public" + std::string(path);
    if (prefix.empty() || path.empty() || path[0] == '/' || path[0] == '#') return std::string(path);
    const size_t colon = path.find(':');
    if (colon != kNone && path.find('/') > colon) return std::string(path);
    return std::string(prefix) + std::string(path);
}

// `source`, shared with the slide before that has the same: a default background may be a `data:` URI.
std::shared_ptr<const std::string> FileReader::Shared(std::string&& source) {
    if (shared_ == nullptr || *shared_ != source) shared_ = std::make_shared<const std::string>(std::move(source));
    return shared_;
}

void FileReader::AddSlide(std::string_view note) {
    Slide slide;
    slide.line = slideLine_;
    slide.notes = Cut(note, kMaxNoteBytes);
    std::string_view prefix;   // of the file the last setting asked for is in
    const auto setting = [this, &prefix](std::string_view key) {
        const std::string* const value = Setting(key, &prefix);
        return value != nullptr ? std::string_view(*value) : std::string_view();
    };
    std::string_view layout = setting("layout"sv);
    if (layout.empty()) layout = deck_.slides.empty() ? "cover"sv : "default"sv;
    slide.layout = LayoutOf(layout);
    ForEachWord(setting("class"sv), " ,\t\n"sv, [&](std::string_view word) {
        if (word == "text-left"sv) slide.align = 1;
        else if (word == "text-center"sv) slide.align = 2;
        else if (word == "text-right"sv) slide.align = 3;
    });
    std::string_view zoom = setting("zoom"sv);
    double factor = 1.0;
    if (TakeNumber(zoom, factor) && zoom.empty() && factor >= 0.1 && factor <= 5.0) slide.zoom = static_cast<float>(factor);

    const bool beside = slide.layout == SlideLayout::ImageLeft || slide.layout == SlideLayout::ImageRight;
    const auto picture = [&](std::string_view source) {
        const std::string_view url = CssUrl(source);
        if (!url.empty()) source = url;
        if (source.empty() || source == "none"sv || source.find("gradient("sv) != kNone) return;
        DeckPicture shown;
        shown.src = Shared(Located(source, prefix));
        ReadFit(setting("backgroundSize"sv), DeckTextPixels(DeckTheme::SlidevDefault), shown);
        slide.pictures.push_back(std::move(shown));
    };
    if (StartsWith(layout, "iframe"sv)) {
        slide.link = setting("url"sv);
        deck_.bands += slide.link;
        deck_.bands += '\n';
    } else if (beside || slide.layout == SlideLayout::Image) {
        picture(setting("image"sv));
    }
    if (beside) slide.side = slide.layout == SlideLayout::ImageLeft ? 1 : 2;
    const std::string_view background = setting("background"sv);
    uint32_t color = 0;
    if (ParseCssColor(background, color)) {
        slide.background = static_cast<int32_t>(color);
    } else if (slide.pictures.empty() && slide.link.empty() && !beside) {
        picture(background);
        slide.shade = !slide.pictures.empty() && (slide.layout == SlideLayout::Cover || slide.layout == SlideLayout::Intro);
    }
    slide.light = slide.shade || (slide.layout == SlideLayout::Image && setting("imageForeground"sv) != "dark"sv);

    deck_.slides.push_back(std::move(slide));
    if (!IsOn(Setting("hideInToc"sv))) {
        const std::string_view given = setting("title"sv);
        const std::string_view title = given.empty() ? title_ : given;
        if (!title.empty()) {
            const std::string_view level = setting("level"sv);
            r_.titles.push_back({ static_cast<uint32_t>(deck_.slides.size()),
                level.size() == 1 && IsDigit(level[0]) ? level[0] - '0' : std::max(titleLevel_, 1),
                TitleText(title.substr(0, SectionName(title))) });
        }
    }
}

// The slides of the file `source` names, "path#2,5-7", in the slide's place; false when it cannot be
// read: missing, outside the deck's folder, imported by itself, past a limit.
bool FileReader::Import(const std::string& source) {
    const size_t hash = source.find('#');
    std::string_view target = Trim(std::string_view(source).substr(0, hash));
    const std::string& deckPath = r_.options.sourcePath;
    if (deckPath.empty() || target.empty() || depth_ >= kMaxImportDepth || r_.imports >= kMaxImports) return false;
    if (r_.vault == nullptr) {
        r_.vault = std::make_unique<Vault>(r_.options.vaultRoot, deckPath);
        const std::string_view folder = RayoMd::File::ParentOf(deckPath);
        r_.home = CachedResolvedPath(folder.empty() ? "."sv : folder);
    }
    if (!r_.vault->Valid() || r_.home.empty()) return false;
    if (importer_ == nullptr && path_.empty()) {
        folder_ = r_.home;
        path_ = ResolvedFilePath(deckPath, r_.home);
    }
    std::string_view from = folder_;
    if (target[0] == '/') {
        target.remove_prefix(std::min(target.find_first_not_of('/'), target.size()));
        from = r_.vault->Root();
    }
    const std::string path = r_.vault->Find(from, target, false);
    if (path.empty()) return false;
    for (const FileReader* file = this; file != nullptr; file = file->importer_) {
        if (file->path_ == path) return false;
    }
    RayoMd::File::FileIdentity identity;
    const std::shared_ptr<const std::string> text = r_.vault->Read(path, kMaxImportBytes - r_.importedBytes, identity);
    if (text == nullptr) return false;
    r_.imports++;
    r_.importedBytes += text->size();
    std::string_view view = *text;
    std::string own;
    if (view.find("[^"sv) != kNone) {
        own = view;
        OwnFootnotes(own, "~s" + std::to_string(r_.imports));
        view = own;
    }
    if (StartsWith(view, "\xEF\xBB\xBF"sv)) view.remove_prefix(3);

    const auto file = std::make_unique<FileReader>(r_, view, this);
    file->path_ = path;
    file->folder_ = RayoMd::File::ParentOf(path);
    file->importLine_ = importer_ != nullptr ? importLine_ : slideSource_;
    file->prefix_ = RayoMd::File::RelativePath(file->folder_, r_.home);
    if (file->prefix_ == "."sv) file->prefix_.clear();
    if (!file->prefix_.empty()) {
        std::replace(file->prefix_.begin(), file->prefix_.end(), '\\', '/');
        file->prefix_ += '/';
    }
    file->overrides_ = overrides_;
    for (const YamlEntry& entry : entries_) {
        if (!entry.parent.empty() || entry.key == "src"sv || !HasWord(kSlidevSlideKeys, entry.key)) continue;
        if (std::none_of(file->overrides_.begin(), file->overrides_.end(), [&](const Override& other) { return other.entry.key == entry.key; })) {
            file->overrides_.push_back({ entry, prefix_ });
        }
    }
    if (hash != std::string::npos) {
        ForEachWord(std::string_view(source).substr(hash + 1), " ,;"sv, [&](std::string_view part) {
            double first = 0.0;
            if (!TakeNumber(part, first)) return;
            double last = first;
            if (!part.empty() && part[0] == '-') {
                part.remove_prefix(1);
                if (!TakeNumber(part, last)) last = 1e9;
            }
            file->range_.emplace_back(first, last);
        });
    }
    if (!file->Read()) cancelled_ = true;
    return true;
}

// Appends `text` for an HTML attribute or element, on one line.
void AppendEscaped(std::string& out, std::string_view text) {
    for (const char ch : text) {
        switch (ch) {
        case '\n':
        case '\r': out += ' '; break;
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out += ch;
        }
    }
}

// The tag at `at`, written as HTML the parser reads: a component's name and the names of a framework's
// attributes ("@click", "#default") with letters it takes, an image's path located, <template>, whose
// content HTML hides, as <span>, and links to slides, videos and posts as links. The position after it,
// or 0 when there is none.
size_t FileReader::TagAt(size_t at) {
    struct Attribute {
        std::string_view name;    // without a ':' before it, which binds its value
        std::string_view value;
    };
    const auto within = [this](std::string_view part) { return static_cast<size_t>(part.data() - source_.data()); };
    const size_t limit = std::min(source_.size(), at + Html::kMaxTagBytes);
    size_t p = at + 1;
    const bool closing = p < limit && source_[p] == '/';
    if (closing) p++;
    const size_t nameAt = p;
    if (p >= limit || !IsLetter(source_[p])) return 0;
    const auto named = [](char ch) { return IsLetter(ch) || IsDigit(ch) || ch == '-' || ch == '_' || ch == '.' || ch == ':'; };
    while (p < limit && named(source_[p])) p++;
    const std::string_view name = source_.substr(nameAt, p - nameAt);
    const auto ends = [&](size_t position) { return source_[position] == '>' || source_.compare(position, 2, "/>"sv) == 0; };
    if (p >= limit || (!IsBlank(source_[p]) && !ends(p))) return 0;
    std::vector<Attribute> attributes;
    for (;;) {
        while (p < limit && IsBlank(source_[p])) p++;
        if (p >= limit) return 0;
        if (ends(p)) break;
        if (closing || attributes.size() == Html::kMaxTagAttributes) return 0;
        const size_t start = p;
        while (p < limit && !IsBlank(source_[p]) && !ends(p) && source_[p] != '=' && source_[p] != '<' && source_[p] != '"' && source_[p] != '\'') p++;
        if (p == start) return 0;
        Attribute attribute;
        attribute.name = source_.substr(start, p - start);
        if (p < limit && source_[p] == '=') {
            const size_t valueAt = ++p;
            if (p < limit && (source_[p] == '"' || source_[p] == '\'')) {
                p = source_.substr(0, limit).find(source_[valueAt], valueAt + 1);
                if (p == kNone) return 0;
                attribute.value = source_.substr(valueAt + 1, p - valueAt - 1);
                p++;
            } else {
                while (p < limit && !IsBlank(source_[p]) && source_[p] != '>') p++;
                attribute.value = source_.substr(valueAt, p - valueAt);
            }
        }
        attributes.push_back(attribute);
    }
    const bool selfClosing = source_[p] == '/';
    p += selfClosing ? 2 : 1;
    if (NextBlankLine(at) < p) return 0;

    const auto valueOf = [&](std::string_view wanted) {
        for (const Attribute& attribute : attributes) {
            if (attribute.name == wanted || (attribute.name[0] == ':' && attribute.name.substr(1) == wanted)) return attribute.value;
        }
        return std::string_view();
    };
    std::string& out = deck_.text;
    Flush(at);
    // It is written on one line: the parser reads a '>' at the start of a line as a quote's.
    sourceLine_ += static_cast<uint32_t>(std::count(source_.begin() + at, source_.begin() + p, '\n'));
    if (name == "Link"sv) {
        if (closing) {
            out += "</a>";
        } else {
            std::string_view to = valueOf("to"sv);
            if (StartsWith(to, "/"sv)) to.remove_prefix(1);
            const bool slide = !to.empty() && std::all_of(to.begin(), to.end(), IsDigit);
            out += "<a";
            if (slide) {
                out += " href=\"#slide.";
                out += to;
                out += '"';
            }
            out += '>';
            if (selfClosing) {
                const std::string_view title = valueOf("title"sv);
                AppendEscaped(out, title.empty() ? to : title);
                out += "</a>";
            }
        }
    } else if (!closing && (name == "Youtube"sv || name == "Tweet"sv)) {
        std::string url = name == "Tweet"sv ? "https://x.com/i/status/" : "https://youtu.be/";
        AppendEscaped(url, valueOf("id"sv));
        out += "<a href=\"" + url + "\">" + url + "</a>";
    } else if (name == "Toc"sv) {
        if (!closing) {
            const auto level = [&](std::string_view key, int otherwise) {
                const std::string_view value = valueOf(key);
                return value.size() == 1 && IsDigit(value[0]) ? value[0] - '0' : otherwise;
            };
            r_.contents.push_back({ out.size(), level("minDepth"sv, 1), level("maxDepth"sv, 6) });
        }
    } else {
        size_t written = at;
        const auto flat = [&out](std::string_view piece) {
            for (const char ch : piece) out += ch == '\n' || ch == '\r' ? ' ' : ch;
        };
        const auto upTo = [&](size_t to) {
            if (written < to) flat(source_.substr(written, to - written));
            written = std::max(written, to);
        };
        const auto fixed = [&](std::string_view part, char with) {
            upTo(within(part));
            for (const char ch : part) out += (with == '-' ? IsLetter(ch) || IsDigit(ch) || ch == '-' : named(ch)) ? ch : with;
            written += part.size();
        };
        if (name == "template"sv) {
            upTo(nameAt);
            out += "span";
            written = nameAt + name.size();
        } else {
            fixed(name, '-');
        }
        for (const Attribute& attribute : attributes) {
            const char first = attribute.name[0];
            if (!IsLetter(first) && first != ':' && first != '_') {
                upTo(within(attribute.name));
                out += 'x';
                written++;
                fixed(attribute.name.substr(1), 'x');
            } else {
                fixed(attribute.name, 'x');
            }
            if (name == "img"sv && attribute.name == "src"sv && !attribute.value.empty()) {
                upTo(within(attribute.value));
                flat(Located(attribute.value, prefix_));
                written += attribute.value.size();
            }
        }
        upTo(p);
    }
    copied_ = p;
    Reach(p);
    return p;
}

// Fills the deck's <Toc>: a list, on one line of HTML, of its slides' titles.
void WriteContents(Reading& r) {
    if (r.contents.empty()) return;
    std::string out;
    size_t copied = 0;
    size_t room = kMaxContentsBytes;
    for (const Reading::Contents& contents : r.contents) {
        out.append(r.deck.text, copied, contents.at - copied);
        copied = contents.at;
        std::string list = "<ol>";
        for (const Reading::Title& title : r.titles) {
            if (title.level < contents.minimum || title.level > contents.maximum) continue;
            list += "<li><a href=\"#slide." + std::to_string(title.number) + "\">";
            AppendEscaped(list, title.text);
            list += "</a></li>";
            if (list.size() > room) break;
        }
        list += "</ol>";
        if (list.size() > room) {
            room = 0;
            continue;
        }
        room -= list.size();
        out += list;
    }
    out.append(r.deck.text, copied);
    r.deck.text = std::move(out);
}

// What the first slide's front matter says of a Slidev deck.
void ApplyHead(const std::vector<YamlEntry>& head, Deck& deck) {
    deck.theme = DeckTheme::SlidevDefault;
    double canvas = 980.0;
    double ratio = 16.0 / 9.0;
    for (const YamlEntry& entry : head) {
        if (!entry.parent.empty()) continue;
        std::string_view value = entry.value;
        if (entry.key == "theme"sv) {
            if (value == "seriph"sv || value == "@slidev/theme-seriph"sv) deck.theme = DeckTheme::SlidevSeriph;
        } else if (entry.key == "colorSchema"sv) {
            if (value == "dark"sv) deck.look = DeckLook::Invert;
        } else if (entry.key == "canvasWidth"sv) {
            double width = 0.0;
            if (TakeNumber(value, width) && width >= 100.0 && width <= 10000.0) canvas = width;
        } else if (entry.key == "aspectRatio"sv) {
            double width = 0.0;
            double height = 1.0;
            if (!TakeNumber(value, width)) continue;
            value = Trim(value);
            if (!value.empty()) {
                if (value[0] != '/' && value[0] != ':' && value[0] != 'x') continue;
                value = Trim(value.substr(1));
                if (!TakeNumber(value, height) || height <= 0.0) continue;
            }
            if (width / height >= 0.3 && width / height <= 4.0) ratio = width / height;
        }
    }
    // As a page box writes it, so that the background covers the page to its edge.
    deck.width = RayoMd::ExactMath::Floor(deck.height * ratio * 100.0 + 0.5) / 100.0;
    deck.pixel = deck.width / canvas;
}

// ---------------------------------------------------------------------------------------------
// After the parse

// What the text of an image's source says of its size.
void SettleImage(const Deck& deck, ImageSource& image) {
    const size_t mark = image.src.rfind(kSizeMark);
    if (mark == std::string::npos) return;
    size_t number = 0;
    for (size_t at = mark + kSizeMark.size(); at < image.src.size() && IsDigit(image.src[at]) && number < deck.imageSizes.size(); at++) {
        number = number * 10 + static_cast<size_t>(image.src[at] - '0');
    }
    image.src.resize(mark);
    if (number >= deck.imageSizes.size()) return;
    const auto [width, height] = deck.imageSizes[number];
    // As an <img>'s: points at 0.75 a pixel, or a share of the text's width.
    image.widthPercent = width < 0.0f;
    image.widthHint = width < 0.0f ? -width : width * 0.75f;
    image.heightHint = std::max(height, 0.0f) * 0.75f;
}

// A heading as the parse under SlideTextScope leaves it: its Markdown into Block::rows where it is more than its
// text, which then is what it shows, with formulas and the numbers of footnotes as the parser writes them.
void SettleHeading(const Footnotes& notes, Block& block) {
    if (!block.rows.empty() || !NeedsInlineParse(block.text, RayoMd::Text::kByteSymbolLead)) return;
    ScratchRuns scratch;
    const InlineRuns& runs = scratch.Runs();
    ParseInlineRuns(block.text, scratch.Runs());
    std::string shown;
    for (const InlineRun& run : runs.runs) {
        const std::string_view text = runs.Text(run);
        const bool boxed = run.math == InlineMath::Inline || run.math == InlineMath::Display || run.math == InlineMath::Note;
        if (boxed) shown += kMathTextOpen;
        if (run.math == InlineMath::Note) {
            const auto found = notes.numbers.find(NormalizeReferenceLabel(text));
            shown += kNoteMark;
            shown += std::to_string(found != notes.numbers.end() ? found->second : 0);
        } else {
            for (const char ch : text) {
                if (ch != kMathTextOpen && ch != kMathTextClose) shown += ch;
            }
        }
        if (boxed) shown += kMathTextClose;
        block.hasMath = block.hasMath || boxed;
    }
    const std::string_view plain = Trim(shown);
    if (runs.runs.size() == 1 && runs.runs[0].urlEnd == runs.runs[0].urlBegin && plain == block.text) return;
    block.rows = TableRows(1, {});
    block.rows.AddCell(block.text);
    block.text = std::string(plain);
}

// Sizes of images, page breaks within a block, headings' texts.
void SettleBlock(const Deck& deck, const Footnotes& notes, Block& block) {
    if (block.image != nullptr) {
        SettleImage(deck, *block.image);
        for (ImageSource& image : block.image->row) SettleImage(deck, image);
    }
    if (block.type == BlockType::Heading && InSlideText()) SettleHeading(notes, block);
    if (block.children.empty()) return;
    block.children.erase(std::remove_if(block.children.begin(), block.children.end(),
        [](const Block& child) { return child.type == BlockType::PageBreak; }), block.children.end());
    for (Block& child : block.children) SettleBlock(deck, notes, child);
}

// Lines of a text by number, asked in ascending order.
class LineFinder {
public:
    explicit LineFinder(const std::string& text) : text_(text) {}
    std::string_view Line(uint32_t number) {
        for (; line_ < number && at_ < text_.size(); line_++) at_ = NextLine(text_, at_);
        return at_ < text_.size() ? LineOf(text_, at_) : std::string_view();
    }

private:
    const std::string& text_;
    size_t at_ = 0;
    uint32_t line_ = 0;
};

// The slides of a deck in Marp's Markdown: parted by the rules of its top level, which `breaks` marks,
// and before the headings of deck.dividers.
void DivideMarp(Deck& deck, const std::vector<Block>& blocks, std::vector<bool>& breaks) {
    deck.slides.assign(1, Slide());
    LineFinder lines(deck.text);
    bool filled = false;
    uint32_t anchor = kNoSourceLine;    // the line of the link targets right before the block, which go with it
    for (size_t index = 0; index < blocks.size(); index++) {
        const Block& block = blocks[index];
        if (block.type == BlockType::Anchor) {
            if (anchor == kNoSourceLine) anchor = block.sourceLine;
            continue;
        }
        const uint32_t from = std::min(anchor, block.sourceLine);
        anchor = kNoSourceLine;
        if (block.type == BlockType::Rule && block.sourceLine != kNoSourceLine) {
            const std::string_view line = Trim(lines.Line(block.sourceLine));
            if (line.empty() || (line[0] != '-' && line[0] != '*' && line[0] != '_')) continue;
            breaks[index] = true;
            filled = false;
            // A first line "---" without another is a front matter's that nothing ends.
            if (block.sourceLine == 0 || deck.slides.size() >= kMaxSlides) continue;
            deck.slides.emplace_back().line = block.sourceLine;
            continue;
        }
        if (block.type == BlockType::PageBreak || block.type == BlockType::Contents) continue;
        if (block.type == BlockType::Heading && filled && (deck.dividers >> block.level & 1) != 0 && deck.slides.size() < kMaxSlides &&
            block.sourceLine != kNoSourceLine) {
            deck.slides.emplace_back().line = from;
        }
        filled = true;
    }
}

// What the slides of a Marp deck are, from its directives, backgrounds and notes.
void SettleMarp(Deck& deck) {
    using Key = DeckDirective::Key;
    struct State {
        const DeckDirective* set[8] = {};
    };
    State state;
    const double em = DeckTextPixels(deck.theme);
    for (DeckDirective& directive : deck.directives) {
        if (directive.key != Key::Class) continue;
        directive.look = LookOf(directive.value, deck.theme);
        ForEachWord(directive.value, " ,\t\n"sv, [&directive](std::string_view word) { directive.lead = directive.lead || word == "lead"sv; });
    }
    size_t directive = 0;
    size_t background = 0;
    size_t note = 0;
    uint32_t number = 0;
    for (size_t index = 0; index < deck.slides.size(); index++) {
        Slide& slide = deck.slides[index];
        const uint32_t end = index + 1 < deck.slides.size() ? deck.slides[index + 1].line : kNoSourceLine;
        const size_t first = directive;
        for (; directive < deck.directives.size() && deck.directives[directive].line < end; directive++) {
            const DeckDirective& set = deck.directives[directive];
            if (!set.spot) state.set[static_cast<size_t>(set.key)] = &set;
        }
        State here = state;
        for (size_t at = first; at < directive; at++) {
            const DeckDirective& set = deck.directives[at];
            if (set.spot) here.set[static_cast<size_t>(set.key)] = &set;
        }
        const auto directiveOf = [&here](Key key) { return here.set[static_cast<size_t>(key)]; };
        const auto value = [&directiveOf](Key key) {
            const DeckDirective* const set = directiveOf(key);
            return set != nullptr ? std::string_view(set->value) : std::string_view();
        };
        const std::string_view paginate = value(Key::Paginate);
        const bool hold = paginate == "hold"sv;
        if (!hold && paginate != "skip"sv) number++;
        slide.skipped = paginate == "skip"sv;
        slide.number = hold || IsTrue(paginate) ? std::max(number, 1u) : 0;
        slide.header = value(Key::Header);
        slide.footer = value(Key::Footer);
        if (const DeckDirective* const set = directiveOf(Key::Class); set != nullptr) {
            slide.look = set->look;
            if (set->lead) slide.layout = SlideLayout::Lead;
        }
        if (const DeckDirective* const set = directiveOf(Key::BackgroundColor); set != nullptr) slide.background = set->color;
        if (const DeckDirective* const set = directiveOf(Key::Color); set != nullptr) slide.color = set->color;
        for (; background < deck.backgrounds.size() && deck.backgrounds[background].line < end; background++) {
            const Deck::Background& found = deck.backgrounds[background];
            if (slide.pictures.size() == kMaxPictures) continue;
            slide.pictures.push_back(found.picture);
            slide.vertical = slide.vertical || found.vertical;
            if (found.side != 0) {
                slide.side = found.side;
                slide.share = found.share;
            }
        }
        const DeckDirective* const image = directiveOf(Key::BackgroundImage);
        if (slide.pictures.empty() && image != nullptr && image->url != nullptr) {
            DeckPicture picture;
            picture.src = image->url;
            ReadFit(value(Key::BackgroundSize), em, picture);
            slide.pictures.push_back(std::move(picture));
        }
        for (; note < deck.notes.size() && deck.notes[note].line < end; note++) {
            if (!slide.notes.empty()) slide.notes += "\n\n";
            slide.notes += deck.notes[note].text;
        }
        slide.notes.resize(Cut(slide.notes, kMaxNoteBytes).size());
    }
}

} // namespace

bool Deck::IsFit(uint32_t line) const {
    return std::binary_search(fitLines.begin(), fitLines.end(), line);
}

bool HasMarpFrontMatter(std::string_view source) {
    if (StartsWith(source, "\xEF\xBB\xBF"sv)) source.remove_prefix(3);
    if (!StartsWith(source, "---"sv)) return false;
    std::string_view yaml;
    size_t after = 0;
    if (!FrontMatterOf(source, yaml, after)) return false;
    for (size_t at = 0; at < yaml.size(); at = NextLine(yaml, at)) {
        std::string_view line = LineOf(yaml, at);
        if (!StartsWith(line, "marp"sv)) continue;
        line = Trim(line.substr(4));
        if (line.empty() || line[0] != ':') continue;
        line.remove_prefix(1);
        return IsTrue(Trim(line.substr(0, line.find(" #"))));
    }
    return false;
}

bool ReadDeck(const std::string& markdown, const PdfOptions& options, Deck& deck) {
    deck = Deck();
    std::string_view source = markdown;
    if (StartsWith(source, "\xEF\xBB\xBF"sv)) source.remove_prefix(3);
    deck.syntax = options.slides == SlideSyntax::Marp || options.slides == SlideSyntax::Slidev ? options.slides : SyntaxOf(source);
    const bool slidev = deck.syntax == SlideSyntax::Slidev;
    deck.meta = FrontMatterMetadata(markdown);
    deck.plain = !slidev;
    deck.text.reserve(source.size() + source.size() / 16 + 64);
    Reading reading{ deck, options, slidev, DeckTextPixels(DeckTheme::MarpDefault) };
    const auto file = std::make_unique<FileReader>(reading, source, nullptr);
    if (!file->Read()) return false;
    if (slidev) {
        ApplyHead(reading.head, deck);
        for (Slide& slide : deck.slides) slide.look = deck.look;
        WriteContents(reading);
        if (deck.slides.empty()) deck.slides.emplace_back();
    }
    return true;
}

void DivideDeck(Deck& deck, std::vector<Block>& blocks, Footnotes& notes) {
    {
        const FootnoteLabels labels(notes.numbers);
        for (Block& block : blocks) SettleBlock(deck, notes, block);
        for (Block& note : notes.notes) SettleBlock(deck, notes, note);
    }
    std::vector<bool> breaks;
    if (deck.syntax != SlideSyntax::Slidev) {
        breaks.assign(blocks.size(), false);
        DivideMarp(deck, blocks, breaks);
        if (deck.plain && deck.dividers == 0 && deck.slides.size() == 1 &&
            std::count_if(blocks.begin(), blocks.end(), [](const Block& block) { return block.type == BlockType::Heading && block.level <= 2; }) > 1) {
            deck.dividers = 1 << 1 | 1 << 2;
            DivideMarp(deck, blocks, breaks);
        }
        SettleMarp(deck);
    }

    // The blocks of each slide by its slots, those its layout has.
    size_t slide = 0;
    size_t slot = 0;
    SlideSlot current = SlideSlot::Main;
    for (Slide& each : deck.slides) each.columns.clear();
    for (uint32_t index = 0; index < blocks.size(); index++) {
        const Block& block = blocks[index];
        if (block.type == BlockType::PageBreak || block.type == BlockType::Contents || (!breaks.empty() && breaks[index])) continue;
        if (block.sourceLine != kNoSourceLine) {
            for (; slide + 1 < deck.slides.size() && deck.slides[slide + 1].line <= block.sourceLine; slide++) current = SlideSlot::Main;
            for (; slot < deck.slots.size() && deck.slots[slot].line <= block.sourceLine; slot++) {
                if (deck.slots[slot].line >= deck.slides[slide].line) current = deck.slots[slot].slot;
            }
        }
        const SlideLayout layout = deck.slides[slide].layout;
        SlideSlot place = SlideSlot::Main;
        if (layout == SlideLayout::TwoColsHeader) place = current;
        else if (layout == SlideLayout::TwoCols) place = current == SlideSlot::Right ? SlideSlot::Right : SlideSlot::Left;
        std::vector<SlideColumn>& columns = deck.slides[slide].columns;
        if (columns.empty() || columns.back().slot != place || columns.back().last != index) columns.push_back({ place, index, index });
        columns.back().last = index + 1;
    }

    deck.names.resize(deck.slides.size());
    deck.anchors.resize(deck.slides.size());
    for (size_t index = 0; index < deck.names.size(); index++) {
        deck.names[index] = std::to_string(index + 1);
        deck.anchors[index] = "slide." + deck.names[index];
    }
    deck.titled = HasTitleSlide(deck, blocks);
    deck.title = deck.meta.title;
    for (size_t index = 0; index < blocks.size() && deck.title.empty(); index++) {
        if (blocks[index].type != BlockType::Heading) continue;
        for (const char ch : blocks[index].text) {
            if (static_cast<unsigned char>(ch) >= 32) deck.title += ch;
        }
    }
}

} // namespace TinyPdf::Internal
