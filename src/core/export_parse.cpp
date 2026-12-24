// SPDX-License-Identifier: Apache-2.0

#include "export_parse.h"

#include "crossref.h"

#include "export_shared.h"
#include "math_plain.h"
#include "text_way.h"
#include "../common/file_io.h"
#include "../common/path.h"
#include "../common/process_end.h"
#include "../common/text_utils.h"

#include <algorithm>
#include <utility>

namespace TinyPdf::Internal {
namespace {

// The entries' formulas as text a line can show, where the PDF's table has their TeX.
void ShowFormulas(std::vector<ContentsEntry>& entries) {
    for (ContentsEntry& entry : entries) {
        if (entry.math) entry.text = PlainText(entry.heading);
    }
}

// The dots of a URL's path segment that is no name: 1 for ".", 2 for "..", each also as "%2e"; 0 for
// any other.
int DotSegment(std::string_view segment) {
    int dots = 0;
    for (size_t at = 0; at < segment.size(); dots++) {
        if (segment[at] == '.') at++;
        else if (segment.size() - at >= 3 && segment[at] == '%' && segment[at + 1] == '2' && (segment[at + 2] | 0x20) == 'e') at += 3;
        else return 0;
    }
    return dots <= 2 ? dots : 0;
}

// The writing of the first 64 KiB of `text` from its first letter of East Asia on: hiragana and katakana, hangul, else
// ideographs, which stand in the others too. The first two bytes of three tell them apart.
AsianText WritingOf(std::string_view text) {
    size_t kana = 0, hangul = 0, ideographs = 0, end = text.size();
    for (size_t at = 0; at + 1 < end; at++) {
#if RAYOMD_TEXT_SSE2
        // Such letters begin with E3 to ED; E2 is the last lead of dashes, quotes and signs.
        for (; at + 32 <= end; at += 32) {
            const __m128i* const from = reinterpret_cast<const __m128i*>(text.data() + at);
            const __m128i most = _mm_max_epu8(_mm_loadu_si128(from), _mm_loadu_si128(from + 1));
            const __m128i above = _mm_subs_epu8(most, _mm_set1_epi8(static_cast<char>(0xE2)));
            if (_mm_movemask_epi8(_mm_cmpeq_epi8(above, _mm_setzero_si128())) != 0xFFFF) break;
        }
        if (at + 1 >= end) break;
#endif
        while (at + 1 < end && static_cast<unsigned char>(text[at]) < 0xE3) at++;
        if (at + 1 >= end) break;
        const unsigned char lead = static_cast<unsigned char>(text[at]), next = static_cast<unsigned char>(text[at + 1]);
        if (lead > 0xED) continue;
        if (kana + hangul + ideographs == 0) end = std::min(end, at + (size_t(64) << 10));
        if (lead == 0xE3 && (next == 0x81 || next == 0x82 || next == 0x83)) kana++;   // U+3040 to U+30FF
        else if (lead >= 0xEB || (lead == 0xEA && next >= 0xB0)) hangul++;            // U+AC00 to U+D7A3
        else if (lead >= 0xE4 && lead <= 0xE9) ideographs++;
        at += 2;
    }
    if (kana + hangul + ideographs == 0) return AsianText::None;
    return kana == 0 && hangul == 0 ? AsianText::Simplified : kana >= hangul ? AsianText::Japanese : AsianText::Korean;
}

} // namespace

const AsianFont& FontOf(AsianText text) {
    static constexpr AsianFont kFonts[] = {
        { "Yu Gothic", "'Hiragino Sans', 'Noto Sans CJK JP', 'Noto Sans JP'", "ja", "JP" },
        { "Microsoft YaHei", "'PingFang SC', 'Noto Sans CJK SC', 'Noto Sans SC'", "zh", "CN" },
        { "Microsoft JhengHei", "'PingFang TC', 'Noto Sans CJK TC', 'Noto Sans TC'", "zh", "TW" },
        { "Malgun Gothic", "'Apple SD Gothic Neo', 'Noto Sans CJK KR', 'Noto Sans KR'", "ko", "KR" },
    };
    return kFonts[static_cast<size_t>(text) - 1];
}

ExportParse::ExportParse(const PdfOptions& options, bool navigation, bool pictures)
    : options_(options), navigation_(navigation), dialect_(options.dialect, options.hideTags), symbols_(true), pictures_(pictures) {}

// A parse is a string an item and cell: to free those of 160 KB of tables took 8 % of an HTML export's
// instructions, for a process about to end.
ExportParse::~ExportParse() {
    if (!RayoMd::Process::endsAfterBuild) return;
    // Static, so that a leak checker finds them reachable.
    [[maybe_unused]] static const auto* const blocks = new std::vector<Block>(std::move(blocks_));
    [[maybe_unused]] static const auto* const notes = new std::vector<Block>(std::move(notes_.notes));
}

AsianText ExportParse::Asian() const {
    std::string tag = front.lang + '-';
    for (char& c : tag) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    const std::string_view primary = std::string_view(tag).substr(0, tag.find('-'));
    if (primary == "ja") return AsianText::Japanese;
    if (primary == "ko") return AsianText::Korean;
    if (primary == "zh") {
        for (const char* const subtag : { "-hant-", "-tw-", "-hk-", "-mo-" }) {
            if (tag.find(subtag) != std::string::npos) return AsianText::Traditional;
        }
        return AsianText::Simplified;
    }
    if (documentText != nullptr) return WritingOf(*documentText);
    for (const ParsedFile& file : files) {
        const AsianText writing = WritingOf(book->chapters[file.bookIndex].markdown);
        if (writing != AsianText::None) return writing;
    }
    return AsianText::None;
}

bool ExportParse::Cancelled() const {
    return CancelSet(options_.cancel);
}

void ExportParse::Number(const std::vector<HeadingNumber>& headingNumbers) {
    NumberContents(contents, headingNumbers);
    if (navigation_) NumberContents(nav, headingNumbers);
    for (const HeadingNumber& number : headingNumbers) numbers.emplace(number.heading, number.number);
}

void ExportParse::Describe(const std::string& fallbackTitle) {
    title = HasText(front.title) ? front.title : fallbackTitle;
    TextWay way = WayOf(front);
    for (size_t index = 0; index < files.size() && way == TextWay::None; index++) way = WayOf(*files[index].blocks, false);
    fromRight = way == TextWay::Right;
}

BuildError ExportParse::Read(const std::string& markdown) {
    if (markdown.size() > kMaxPackageSourceBytes) return BuildError::SourceTooLarge;
    if (Cancelled()) return BuildError::Cancelled;
    // Obsidian's note embeds, which the parse splices in and whose images resolve from their notes'
    // folders while they are written.
    if (options_.dialect == MarkdownDialect::Obsidian && MayEmbedNotes(markdown, options_) &&
        ResolveEmbeds(markdown, options_, embeds_)) {
        embedScope_.reset(new EmbedScope(embeds_));
    }
    documentText = &markdown;
    blocks_ = ParseMarkdown(markdown, &notes_);
    if (options_.pageBreakBeforeLevel > 0) BreakBeforeHeadings(blocks_, options_.pageBreakBeforeLevel);
    if (NamesCrossReferences(blocks_, markdown)) CrossReference(blocks_, notes_, markdown, true, options_);
    contents = PlaceContents(blocks_, options_.toc, options_.tocDepth);
    if (navigation_) nav = ListContents(blocks_, options_.tocDepth);
    ShowFormulas(contents);
    ShowFormulas(nav);
    if (options_.numberHeadings > 0) Number(NumberHeadings(blocks_, options_.numberHeadings));
    if (Cancelled()) return BuildError::Cancelled;
    ParsedFile file;
    file.blocks = &blocks_;
    file.notes = &notes_;
    file.sourceBytes = markdown.size();
    files.push_back(std::move(file));
    front = FrontMatterMetadata(markdown);
    std::string fallbackTitle;
    if (!FirstHeading(blocks_, fallbackTitle)) fallbackTitle = std::string(RayoMd::File::StemOf(options_.sourcePath));
    Describe(fallbackTitle);
    return BuildError::None;
}

BuildError ExportParse::Read(const Book& source) {
    size_t total = 0;
    for (const BookChapter& chapter : source.chapters) total += chapter.markdown.size();
    if (total > kMaxPackageSourceBytes) return BuildError::SourceTooLarge;
    if (Cancelled()) return BuildError::Cancelled;
    book = &source;
    bookOptions_.reset(new PdfOptions(options_));
    bookOptions_->sourceMap = nullptr;
    bookOptions_->embedSource = false;
    bookOptions_->sourcePath = source.directory.empty() ? std::string() : source.directory + '/';
    bookOptions_->vaultRoot.clear();
    const size_t count = source.chapters.size();
    std::vector<std::string> texts;   // with backlinks only: the files' Markdown with theirs
    titles_.reserve(count);
    for (const BookChapter& chapter : source.chapters) titles_.push_back(chapter.title);
    if (options_.backlinks) {
        texts.reserve(count);
        for (const BookChapter& chapter : source.chapters) texts.push_back(chapter.markdown);
        AddBacklinks(source, texts);
    }
    ParseBookFiles(source.chapters, options_.backlinks ? &texts : nullptr, titles_, *bookOptions_, bookFiles_);
    if (Cancelled()) return BuildError::Cancelled;
    contents = bookFiles_.contents;
    ShowFormulas(contents);
    if (navigation_ || options_.numberHeadings > 0) {
        std::vector<BookContentsFile> listed(count);
        for (size_t index = 0; index < count; index++) {
            const BookChapter& chapter = source.chapters[index];
            listed[index] = { chapter.part ? nullptr : &bookFiles_.blocks[index], &titles_[index], std::max(0, chapter.depth) };
        }
        if (navigation_) nav = !contents.empty() ? contents : BookContents(listed, options_.tocDepth);
        ShowFormulas(nav);
        if (options_.numberHeadings > 0) Number(NumberBookHeadings(listed, options_.numberHeadings));
    }
    contentsPage = options_.toc && !contents.empty();
    bookPaths.resize(count);
    sourceOfBookFile.assign(count, kNoFile);
    bool first = true;
    for (size_t index = 0; index < count; index++) {
        const BookChapter& chapter = source.chapters[index];
        if (chapter.part) {
            if (!titles_[index].empty()) parts.push_back({ &titles_[index], files.size() });
            continue;
        }
        if (first) front = FrontMatterMetadata(chapter.markdown);
        first = false;
        std::string normal = chapter.path;
        RayoMd::File::Normalize(normal);
        bookPaths[index] = std::move(normal);
        ParsedFile file;
        file.blocks = &bookFiles_.blocks[index];
        file.notes = &bookFiles_.footnotes[index];
        file.path = chapter.path;
        file.bookIndex = index;
        file.sourceBytes = chapter.markdown.size();
        sourceOfBookFile[index] = static_cast<uint32_t>(files.size());
        files.push_back(std::move(file));
    }
    if (!source.title.empty()) front.title = source.title;
    std::string fallbackTitle;
    for (const std::vector<Block>& blocks : bookFiles_.blocks) {
        if (FirstHeading(blocks, fallbackTitle)) break;
    }
    Describe(fallbackTitle);
    return BuildError::None;
}

std::vector<BandPiece> BandPieces(std::string_view field, const ExportParse& parse, size_t limit) {
    std::vector<BandPiece> pieces;
    size_t shown = 0;
    // Appends what fits of `text`, cut before a character; false when it was cut.
    const auto append = [&](std::string_view text) {
        size_t take = std::min(text.size(), limit - std::min(shown, limit));
        if (take < text.size()) {
            while (take > 0 && (static_cast<unsigned char>(text[take]) & 0xC0) == 0x80) take--;
        }
        if (take > 0) {
            if (pieces.empty() || pieces.back().kind != BandPiece::Text) pieces.push_back({ BandPiece::Text, std::string() });
            pieces.back().text.append(text.data(), take);
        }
        shown += take;
        return take == text.size();
    };
    for (size_t at = 0; at < field.size();) {
        const size_t open = field.find('{', at);
        const size_t close = open == std::string_view::npos ? open : field.find('}', open);
        if (close == std::string_view::npos) {
            append(field.substr(at));
            break;
        }
        if (!append(field.substr(at, open - at))) break;
        const std::string_view name = field.substr(open + 1, close - open - 1);
        bool whole = true;
        if (name == "title") whole = append(parse.title);
        else if (name == "author") whole = append(parse.front.author);
        else if (name == "subject") whole = append(parse.front.subject);
        else if (name == "date") whole = append(parse.front.date);
        else if (name == "page" || name == "pages") {
            pieces.push_back({ name == "page" ? BandPiece::Page : BandPiece::Pages, std::string() });
            shown++;
        } else {
            whole = append(field.substr(open, close + 1 - open));
        }
        if (!whole || shown >= limit) break;
        at = close + 1;
    }
    return pieces;
}

std::string PathInBook(const std::string& path, const std::string& directory) {
    std::string root = directory.empty() ? "." : directory;
    RayoMd::File::Normalize(root);
    RayoMd::File::Path absolute;
    if (!RayoMd::File::IsAbsolute(std::string_view(root)) || RayoMd::File::IsAbsolute(std::string_view(path)) ||
        !RayoMd::File::Absolute(RayoMd::File::PathFromUtf8(path), absolute)) {
        return RayoMd::File::RelativePath(path, root);
    }
    std::string whole = RayoMd::File::PathToUtf8(absolute);
    RayoMd::File::Normalize(whole);
    return RayoMd::File::RelativePath(whole, root);
}

std::string ExportParse::LinkFolder(size_t bookIndex) const {
    const std::string path = PathInBook(bookPaths[bookIndex], book->directory);
    std::string url;
    for (const char c : RayoMd::File::ParentOf(std::string_view(path))) {
        if (c == '%') Lit(url, "%25");
        else if (c == '?') Lit(url, "%3F");
        else if (c == '#') Lit(url, "%23");
#ifdef _WIN32
        else if (c == '\\') url += '/';
#endif
        else url += c;
    }
    return url;
}

std::string UrlAboveFolder(std::string_view folder, std::string_view url) {
    const std::string_view path = url.substr(0, url.find_first_of("?#"));
    std::vector<std::string_view> segments;
    for (size_t at = 0; at <= folder.size();) {
        const size_t end = std::min(folder.find('/', at), folder.size());
        segments.push_back(folder.substr(at, end - at));
        at = end + 1;
    }
    for (size_t at = 0; at <= path.size();) {
        const size_t end = std::min(path.find('/', at), path.size());
        const std::string_view segment = path.substr(at, end - at);
        const int dots = DotSegment(segment);
        if (dots == 2 && !segments.empty() && DotSegment(segments.back()) != 2) segments.pop_back();
        else if (dots != 1) segments.push_back(segment);
        if (dots != 0 && end == path.size()) segments.push_back({});   // a folder: "x/.." is "./"
        at = end + 1;
    }
    std::string joined;
    joined.reserve(folder.size() + url.size() + 3);
    if (segments[0].empty() || segments[0].find(':') != std::string_view::npos) joined = "./";
    for (size_t k = 0; k < segments.size(); k++) {
        if (k > 0) joined += '/';
        joined += segments[k];
    }
    joined += url.substr(path.size());
    return joined;
}

std::string FileLink(std::string_view folder, std::string_view url) {
    const auto slash = [](char c) { return c == '/' || c == '\\'; };
    if (url.empty() || url[0] == '#' || url[0] == '?' || HasScheme(url) || (url.size() > 1 && slash(url[0]) && slash(url[1]))) {
        return std::string();
    }
    if (!folder.empty() && url[0] != '/') return UrlAboveFolder(folder, url);
    // A colon in the first segment would end a scheme.
    const size_t segment = url.find_first_of("/?#:");
    std::string link = segment != std::string_view::npos && url[segment] == ':' ? "./" : "";
    link += url;
    return link;
}

} // namespace TinyPdf::Internal
