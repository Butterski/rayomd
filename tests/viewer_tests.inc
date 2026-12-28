// SPDX-License-Identifier: Apache-2.0

// Needs docx_tests (docx_tests.inc) and src/core/docx.h, inline_trace.h, reference_trace.h and form_raster.h.
// What the engine library has for a viewer in which a document is edited where it is shown
// (RAYOMD_VIEWER; core check 143): the inline parse that says which bytes its text stands for, a
// DOCX's parts with where their text comes from in the Markdown, and pictures drawn into pixels.
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace viewer_tests {

using TinyPdf::Internal::DocxBlock;
using TinyPdf::Internal::DocxSource;
using TinyPdf::Internal::InlinePiece;
using TinyPdf::Internal::PackageEntry;

bool Fail(const std::string& what) {
    std::cerr << "viewer: " << what << std::endl;
    return false;
}

// ---- the traced inline parse ----------------------------------------------------------------------
// `input`'s runs are ParseInlineRuns', and the pieces cover their text in order, what is copied byte
// for byte. The text with each thing that is not copied as "<source=shown>".
bool Traced(const std::string& input, std::string& shown) {
    TinyPdf::Internal::InlineRuns plain, traced;
    std::vector<InlinePiece> pieces;
    {
        const TinyPdf::Internal::KeepSymbolsScope symbols(true);
        const TinyPdf::Internal::KeepPicturesScope pictures(true);
        TinyPdf::Internal::ParseInlineRuns(input, plain);
    }
    TinyPdf::Internal::TraceInlineRuns(input, traced, pieces);
    TinyPdf::Internal::InlineRuns words = traced;
    std::vector<InlinePiece> places = pieces;
    TinyPdf::Internal::DropWordless(words, places);
    bool same = words.text == plain.text && words.urls == plain.urls && words.runs.size() == plain.runs.size();
    for (size_t k = 0; same && k < plain.runs.size(); k++) same = words.Text(words.runs[k]) == plain.Text(plain.runs[k]);
    size_t covered = 0;
    for (const InlinePiece& place : places) {
        same &= place.at == covered;
        covered += place.length;
    }
    if (!same || covered != words.text.size()) return Fail("the traced parse differs: " + input);
    shown.clear();
    size_t at = 0, from = 0;
    for (const InlinePiece& piece : pieces) {
        if (piece.at != at || piece.length == 0 || piece.from < from || piece.from + size_t(piece.size) > input.size()) {
            return Fail("pieces in order without a gap: " + input);
        }
        const std::string text = traced.text.substr(piece.at, piece.length), source = input.substr(piece.from, piece.size);
        if (piece.copied) {
            for (size_t k = 0; k < piece.length; k++) {
                if (piece.size != piece.length || (text[k] != source[k] && !(text[k] == ' ' && source[k] == '\n'))) {
                    return Fail("a copied piece is the input's bytes: " + input);
                }
            }
            shown += text;
        } else {
            shown += "<" + source + "=" + text + ">";
        }
        at += piece.length;
        from = piece.from + size_t(piece.size);
    }
    return at == traced.text.size() || Fail("pieces cover the text: " + input);
}

bool CheckTrace() {
    const struct {
        const char* input;
        const char* shown;
    } cases[] = {
        { "plain text", "plain text" },
        { "a **b** *c* ~~d~~ `e` __f__", "a b c d e f" },
        { "\\*x\\* &amp; &copy;", "<\\*=*>x<\\*=*> <&amp;=&> <&copy;=\xC2\xA9>" },
        { "[a **b** c](https://e.com \"t\") d", "a b c d" },
        { "[x](y) <https://e.com> https://f.org/a, me@g.com", "x https://e.com https://f.org/a, me@g.com" },
        { "`` a ` b `` and ` c `", "a ` b and c" },
        { "H<sub>2</sub>O<sup>a&lt;b</sup> <u>u</u>", "H2Oa<&lt;=<>b u" },
        { "$x$ and $$y$$ 5$", "<$x$=x> and <$$y$$=y> 5$" },
        { "![alt](a.png) z", "<![alt](a.png)=alt> z" },
        { "[![alt](a.png)](b) z", "<![alt](a.png)=alt> z" },
        { "one<br>two<!-- no -->three", "one<<br>= >twothree" },
        { "<q>z</q> \xE2\x9C\x85", "<<q>=\xE2\x80\x9C>z<</q>=\xE2\x80\x9D> \xE2\x9C\x85" },
        { "un**believ**able *open", "unbelievable *open" },
    };
    std::string shown;
    for (const auto& item : cases) {
        if (!Traced(item.input, shown)) return false;
        if (shown != item.shown) return Fail(std::string("traced \"") + item.input + "\" as \"" + shown + "\"");
    }
    // Any text: syntax in random order.
    static const char* const kParts[] = { "a", "b c", " ", "*", "**", "_", "`", "``", "~~", "[", "](u)", "](", "![", "<b>", "</b>",
        "<sup>", "</sup>", "$", "$$", "\\(", "\\)", "\\", "&lt;", "&", "https://x.y/z", "q@r.st", "<br>", "<!--", "-->", "\n",
        "\xC4\x85", "\xE2\x9C\x85", "<a href=\"https://e.com\">", "</a>", "<https://k.lm>" };
    uint32_t seed = 1;
    const auto next = [&seed](uint32_t below) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) % below;
    };
    for (int round = 0; round < 20000; round++) {
        std::string input;
        for (uint32_t k = 1 + next(12); k > 0; k--) input += kParts[next(sizeof(kParts) / sizeof(kParts[0]))];
        if (!Traced(input, shown)) return false;
    }
    return true;
}

// ---- a DOCX's text and its Markdown ---------------------------------------------------------------
std::string Unescaped(std::string_view text) {
    std::string out;
    for (size_t at = 0; at < text.size();) {
        if (text[at] != '&') {
            out += text[at++];
            continue;
        }
        const size_t end = text.find(';', at);
        const std::string_view name = text.substr(at + 1, end - at - 1);
        out += name == "amp" ? '&' : name == "lt" ? '<' : name == "gt" ? '>' : '"';
        at = end + 1;
    }
    return out;
}

// The paragraphs of a part, a line each, as "text"; with `source`, each with its range in braces, an empty
// one as the line it is on, a thing as "<source=shown>", a mark before a formula, picture or note as "<<source>>", text without
// a source as "?text?". Every copied text is checked, and that no two paragraphs with text have one place: it would be a twin's.
bool Paragraphs(const std::string& xml, const std::vector<DocxBlock>* source, const std::string& markdown, std::string& out) {
    size_t block = 0;
    out.clear();
    std::set<std::pair<size_t, size_t>> places;
    const auto attribute = [](std::string_view tag, const char* name, size_t& value) {
        const std::string key = std::string(" ") + name + "=\"";
        const size_t at = tag.find(key);
        if (at == std::string_view::npos) return false;
        value = std::strtoull(tag.data() + at + key.size(), nullptr, 10);
        return true;
    };
    for (size_t at = xml.find('<'); at != std::string::npos; at = xml.find('<', at + 1)) {
        const size_t end = xml.find('>', at);
        const std::string_view tag(xml.data() + at, end - at + 1);
        size_t base = 0, limit = 0;
        if (source != nullptr) {
            while (block < source->size() && (*source)[block].end <= at) block++;
            if (block < source->size() && (*source)[block].begin <= at) {
                base = (*source)[block].source;
                limit = (*source)[block].sourceEnd;
            }
        }
        size_t s = 0, e = 0;
        const bool placed = attribute(tag, "s", s);
        const bool thing = attribute(tag, "e", e);
        if (placed && (source == nullptr || base + std::max(s, e) > limit || (thing && s > e))) return Fail("a range in its block");
        const std::string from = thing ? markdown.substr(base + s, e - s) : std::string();
        if (tag == "<w:p>" || tag.compare(0, 5, "<w:p ") == 0) {
            if (thing) {
                if (s != e && !places.emplace(base + s, base + e).second) return Fail("two paragraphs with the place of \"" + from + "\"");
                const auto place = markdown.begin() + static_cast<std::ptrdiff_t>(base + s);
                out += "{" + (s != e ? from : "line " + std::to_string(1 + std::count(markdown.begin(), place, '\n'))) + "} ";
            }
        } else if (tag == "</w:p>") {
            out += "\n";
        } else if (tag == "<w:t>" || tag.compare(0, 5, "<w:t ") == 0) {
            const std::string text = Unescaped(std::string_view(xml).substr(end + 1, xml.find("</w:t>", end) - end - 1));
            if (source == nullptr) {
                out += text;
            } else if (!placed) {
                out += "?" + text + "?";
            } else if (thing) {
                out += "<" + from + "=" + text + ">";
            } else {
                std::string copied = markdown.substr(base + s, text.size());
                std::replace(copied.begin(), copied.end(), '\n', ' ');   // a code span's
                if (copied != text) return Fail("copied text: \"" + text + "\" is \"" + copied + "\"");
                out += text;
            }
        } else if (tag.compare(0, 5, "<w:br") == 0 || tag.compare(0, 7, "<w:tab/") == 0 || tag.compare(0, 7, "<w:tab ") == 0) {
            out += source != nullptr && placed ? (thing ? "<" + from + "=/>" : std::string("/")) : std::string("/");
        } else if (tag.compare(0, 7, "<w:src ") == 0) {
            out += "<<" + from + ">>";
        }
    }
    return true;
}

// The body and notes of `markdown` built with source positions, as Paragraphs writes them; its text
// is that of the DOCX BuildDocx writes.
bool Sourced(const std::string& markdown, const TinyPdf::PdfOptions& options, std::string& body, std::string& notes) {
    std::vector<PackageEntry> plain, entries;
    DocxSource source;
    if (!TinyPdf::Internal::BuildDocxEntries(markdown, options, plain).Ok() ||
        !TinyPdf::Internal::BuildDocxEntriesWithSource(markdown, options, entries, source).Ok() || plain.size() != entries.size()) {
        return Fail("a DOCX with source positions is built");
    }
    body.clear();
    notes.clear();
    for (size_t k = 0; k < entries.size(); k++) {
        const bool document = entries[k].name == "word/document.xml";
        const bool isNotes = entries[k].name == "word/endnotes.xml" || entries[k].name == "word/footnotes.xml";
        if (!document && !isNotes) {
            if (entries[k].Bytes() != plain[k].Bytes()) return Fail("only the texts' parts differ: " + entries[k].name);
            continue;
        }
        std::string without, with;
        if (!Paragraphs(plain[k].Bytes(), nullptr, markdown, without)) return false;
        std::string bare = entries[k].Bytes();
        for (const char* attribute : { " s=\"", " e=\"" }) {
            for (size_t at = bare.find(attribute); at != std::string::npos; at = bare.find(attribute, at)) {
                bare.erase(at, bare.find('"', at + 4) + 1 - at);
            }
        }
        if (!Paragraphs(bare, nullptr, markdown, with)) return false;
        if (with != without) return Fail("the text shown is the DOCX's: \"" + with + "\" for \"" + without + "\"");
        if (!Paragraphs(entries[k].Bytes(), document ? &source.body : &source.notes, markdown, document ? body : notes)) return false;
        size_t end = 0;
        for (const DocxBlock& block : document ? source.body : source.notes) {
            if (block.begin < end || block.end < block.begin || block.source > block.sourceEnd || block.sourceEnd > markdown.size())
                return Fail("blocks in order");
            end = block.end;
        }
    }
    return true;
}

bool CheckSource() {
    const struct {
        const char* markdown;
        const char* body;
        const char* notes;
        bool obsidian;
    } cases[] = {
        { "One *two*\nthree  \nfour\n", "{One *two*\nthree  \nfour} One two<\n= >three<  \n=/>four\n", "", false },
        { "# A *b* ##\n\nC\n===\n", "{A *b*} A b\n{C} C\n", "", false },
        { "> a\n> b\n>\n> - c\n>   d\n", "{a\n> b} a<\n> = >b\n{c\n>   d} c<\n>   = >d\n", "", false },
        { "- a\n  - b\n    1. c\n\n    more\n- [x] d\n- \n", "{a} a\n{b} b\n{c} c\n{more} more\n{d} ?\xE2\x98\x91 ?d\n{line 7} \n", "", false },
        { "> [!NOTE]\n> text\n", "?Note?\n{text} text\n", "", false },
        { "| a | b\\|c |\n|---|---|\n| | *d* |\n| e |\n", "{a} a\n{b\\|c} b<\\|=|>c\n{line 3} \n{*d*} d\n{e} e\n\n", "", false },
        { "| a |\n|--|--|\n", "{| a |\n|--|--|} | a |<\n= >|--|--|\n", "", false },
        { "```mathematica\nx\n```\n\n``` Math\ny\n```\n", "{x} x\n{``` Math\ny\n```} <<``` Math\ny\n```>>\n", "", false },
        { "```c\nint  a;\n\n  b\n```\n", "{int  a;} int  a;\n{line 3} \n{  b}   b\n", "", false },
        { "1. x\n   ```\n   y\n   ```\n", "{x} x\n{y} y\n", "", false },
        { "```\na\n\n>\n> b\n```\n", "{a} a\n{line 3} \n{>} >\n{> b} > b\n", "", false },
        { "> ```\n> >\n>\n> c\n> ```\n", "{>} >\n{line 3} \n{c} c\n", "", false },
        { "- >*\n- > -\n", "\n{*} *\n\n{-} -\n", "", false },
        { "    code\n", "{code} code\n", "", false },
        { "$$\nx\n$$\n\na $y$\n", "{$$\nx\n$$} <<$$\nx\n$$>>\n{a $y$} a <<$y$>>\n", "", false },
        { "---\n\n[a][r] and [r] ![p][r]\n\n[r]: https://e.com\n",
          "{---} \n{[a][r] and [r] ![p][r]} a and r <![p][r]=p>\n", "", false },
        { "a[^1] b[^1]\n\n[^1]: Note *text*\n    \n    more\n",
          "{a[^1] b[^1]} a<<[^1]>> b<<[^1]>>?1?\n", "\n\n{Note *text*} ? ?Note text\n{more} more\n", false },
        { "# H[^n]\n\n[^n]: N\n", "{H[^n]} H<<[^n]>>\n", "\n\n{N} ? ?N\n", false },
        { "<div>x <b>y</b></div>\n\nz\n", "?x ??y?\n{z} z\n", "", false },
        { "a \xFF" "b\x01" "c\n", "{a \xFF" "b\x01" "c} a <\xFF=\xEF\xBF\xBD>b<\x01=>c\n", "", false },
        { "a ==b== %%c%% [[N|d_e]] [[N]]\n", "{a ==b== %%c%% [[N|d_e]] [[N]]} a b d<_=_>e N\n", "", true },
        { "a [[\xC5\xBC\xC3\xB3]] b\n", "{a [[\xC5\xBC\xC3\xB3]] b} a \xC5\xBC\xC3\xB3 b\n", "", true },
        { "a\tb  c `d  e`\n", "{a\tb  c `d  e`} a<\t= >b c d  e\n", "", false },
        { "x $$y$$ z\n", "{x $$y$$ z} x \n<<$$y$$>>\nz\n", "", false },
        { "> [!tip]- T *i*\n> x ^id\n", "{T *i*} T i\n{x ^id} x\n", "", true },
        { "> a\n>\n> - \n>\n> - b\n", "{a} a\n{line 3} \n{b} b\n", "", false },
        { "> [!NOTE]\n> - \n", "?Note?\n{line 2} \n", "", false },
        { "> \n> - ```\n>   x\n>   ```\n", "\n{x} x\n", "", false },
        // Names, captions and references (reference_trace.h).
        { "![A *b* @tbl:t](gone.png){#fig:x}\n\nsee @fig:x, **@fig:x**\nand \\@fig:x[^1] wow!@fig:x\n\n"
          ": C {#tbl:t}\n\n| @fig:x |\n|---|\n| [@fig:x; @tbl:t] |\n\n[^1]: In @tbl:t.\n",
          "{![A *b* @tbl:t](gone.png){#fig:x}} <<![A *b* @tbl:t](gone.png){#fig:x}>>?A b tbl.\xC2\xA0""1?\n"
          "{A *b* @tbl:t} ?Figure\xC2\xA0""1: ?A b <@tbl:t=tbl.\xC2\xA0""1>\n{see @fig:x, **@fig:x**\n"
          "and \\@fig:x[^1] wow!@fig:x} see <@fig:x=fig.\xC2\xA0""1>, <@fig:x=fig.\xC2\xA0""1><\n"
          "= >and <\\@=@>fig:x<<[^1]>> wow<!=!><@fig:x=fig.\xC2\xA0""1>\n{C} ?Table\xC2\xA0""1: ?C\n{@fig:x} <@fig:x=fig.\xC2\xA0""1>\n"
          "{[@fig:x; @tbl:t]} <[@fig:x; @tbl:t]=fig.\xC2\xA0""1><[@fig:x; @tbl:t]=, ><[@fig:x; @tbl:t]=tbl.\xC2\xA0""1>\n",
          "\n\n{In @tbl:t.} ? ?In <@tbl:t=tbl.\xC2\xA0""1>.\n", false },
        { "# One {#sec:a}\n\n## See @sec:a *it* {#sec:b} ##\n\n- [ ] ![C](gone.png){#fig:y}\n\n> q\n> [@fig:y;\n"
          "> @sec:a]\n",
          "{One} One\n{See @sec:a *it*} See <@sec:a=sec.\xC2\xA0""1> it\n?\xE2\x98\x90 ?\n{![C](gone.png){#fig:y}} <<![C](gone.png){#fig:y}>>?C?\n"
          "{C} ?Figure\xC2\xA0""1: ?C\n{q\n> [@fig:y;\n> @sec:a]} q<\n> = ><[@fig:y;\n> @sec:a]=fig.\xC2\xA0""1><[@fig:y;\n"
          "> @sec:a]=, ><[@fig:y;\n> @sec:a]=sec.\xC2\xA0""1>\n",
          "", false },
        { "| a |\n|---|\n| b |\n\n: After *it* {#tbl:t}\n\nListing: Words {#lst:l}\n\n```c\nx\n```\n\n"
          "```{#lst:m .c caption=\"Cap *z*\"}\ny\n```\n\n```{#lst:n}\nz\n```\n\n: Beside\n",
          "{After *it*} ?Table\xC2\xA0""1: ?After it\n{a} a\n{b} b\n{Words} ?Listing\xC2\xA0""1: ?Words\n{x} x\n"
          "{Cap *z*} ?Listing\xC2\xA0""2: ?Cap z\n{y} y\n{Beside} ?Listing\xC2\xA0""3: ?Beside\n{z} z\n",
          "", false },
        { "a $$ y $$ {#eq:b} and *c*.\n\n- $$ w $$ {#eq:d}\n\n> a\n>\n> b $$ v $$ {#eq:f}\n>\n> a\n",
          "{a} a\n{$$ y $$ {#eq:b}} <<$$ y $$ {#eq:b}>>\n{and *c*.} and c.\n\n"
          "{$$ w $$ {#eq:d}} <<$$ w $$ {#eq:d}>>\n{a} a\n{b} b\n{$$ v $$ {#eq:f}} <<$$ v $$ {#eq:f}>>\n{a} a\n",
          "", false },
        { "> ![One\n> two](gone.png){#fig:x}\n>\n> : T {#tbl:x}\n>\n> | a |\n> |---|\n> | b |\n>\n> | c |\n> |---|\n"
          "> | d |\n>\n> : T {#tbl:x}\n>\n> @tbl:nope @Fig:x\n\n![](gone.png){#fig:z}\n",
          "{![One\n> two](gone.png){#fig:x}} <<![One\n> two](gone.png){#fig:x}>>?One two?\n{One\n> two} ?Figure\xC2\xA0""1: ?One<\n> = >two\n"
          "{T} ?Table\xC2\xA0""1: ?T\n{a} a\n{b} b\n{T} ?Table\xC2\xA0""2: ?T\n{c} c\n{d} d\n"
          "{@tbl:nope @Fig:x} @tbl:nope <@Fig:x=Fig.\xC2\xA0""1>\n{![](gone.png){#fig:z}} <<![](gone.png){#fig:z}>>?gone.png?\n"
          "{line 18} ?Figure\xC2\xA0""2: ?\n",
          "", false },
        // Pictures without words, there or not, and one that is a block and missing.
        { "a ![](gone.png) b ![](gone.png)c\n\n![](gone.png)\n\n![A](gone.png)\n\n## H ![](gone.png) i ![](gone.png)\n\n| x ![](gone.png) |\n|---|\n",
          "{a ![](gone.png) b ![](gone.png)c} a <<![](gone.png)>>?gone.png? b <<![](gone.png)>>?gone.png?c\n"
          "{![](gone.png)} <<![](gone.png)>>?gone.png?\n{![A](gone.png)} <<![A](gone.png)>>?A?\n"
          "{H ![](gone.png) i ![](gone.png)} H i\n{x ![](gone.png)} x <<![](gone.png)>>?gone.png?\n", "", false },
        // Text behind a comment, and markers without text.
        { "- <!--c--> a\n\n>\n> b\n", "{a} a\n{b} b\n", "", false },
        // A block of blank lines, and a paragraph with the words of a picture below it.
        { "a\n\n```\n\n\n```\n\nSame\n\n![Same](gone.png){#fig:a}\n",
          "{a} a\n{line 4} \n{line 5} \n{Same} Same\n{![Same](gone.png){#fig:a}} <<![Same](gone.png){#fig:a}>>?Same?\n"
          "{Same} ?Figure\xC2\xA0""1: ?Same\n", "", false },
        // Twins, each with its own place.
        { "```{#lst:l .c caption=\"Same x\"}\ny\n```\n\n```{.c caption=\"Same\"}\nx\n```\n\n```{#lst:n .c caption=\"Same\"}\nz\n```\n",
          "{Same x} ?Listing\xC2\xA0""1: ?Same x\n{y} y\n\n{x} x\n{Same} ?Listing\xC2\xA0""2: ?Same\n{z} z\n", "", false },
        { "```{#lst:l .c caption=\"Same\"}\nx\n```\n\n```{#lst:m .c caption=\"Same\"}\nx\n```\n\n![Same](gone.png){#fig:a}\n\n![Same](gone.png){#fig:b}\n\n"
          "@fig:a\n\n@fig:a\n\n: Same {#tbl:t}\n\n| a |\n|---|\n\n: Same {#tbl:u}\n\n| a |\n|---|\n",
          "{Same} ?Listing\xC2\xA0""1: ?Same\n{x} x\n{Same} ?Listing\xC2\xA0""2: ?Same\n{x} x\n{![Same](gone.png){#fig:a}} <<![Same](gone.png){#fig:a}>>?Same?\n"
          "{Same} ?Figure\xC2\xA0""1: ?Same\n{![Same](gone.png){#fig:b}} <<![Same](gone.png){#fig:b}>>?Same?\n{Same} ?Figure\xC2\xA0""2: ?Same\n"
          "{@fig:a} <@fig:a=fig.\xC2\xA0""1>\n{@fig:a} <@fig:a=fig.\xC2\xA0""1>\n"
          "{Same} ?Table\xC2\xA0""1: ?Same\n{a} a\n{Same} ?Table\xC2\xA0""2: ?Same\n{a} a\n",
          "", false },
        // An empty listing below its caption, an empty line of code in a quote, a picture that is a link.
        { "Listing: W {#lst:x}\n\n```c\n\n```\n\n> ```\n> \n> ```\n\n[![A](gone.png)](u)\n",
          "{W} ?Listing\xC2\xA0""1: ?W\n{line 4} \n{line 8} \n{[![A](gone.png)](u)} <<[![A](gone.png)](u)>>?A?\n", "", false },
    };
    std::string body, notes;
    for (const auto& item : cases) {
        TinyPdf::PdfOptions options;
        if (item.obsidian) options.dialect = TinyPdf::MarkdownDialect::Obsidian;
        if (!Sourced(item.markdown, options, body, notes)) return false;
        if (body != item.body) return Fail(std::string("the body of \"") + item.markdown + "\":\n" + body + "for\n" + item.body);
        if (notes != item.notes) return Fail(std::string("the notes of \"") + item.markdown + "\":\n" + notes + "for\n" + item.notes);
    }
    // The smoke document, with every option that adds blocks, line ends of Windows, in both dialects.
    std::string tester;
    if (!RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(std::string(RAYOMD_TEST_SOURCE_DIR) + "/tester.md"), 1 << 20, tester)) {
        return Fail("tester.md");
    }
    std::string windows;
    for (const char c : tester) {
        if (c == '\n') windows += '\r';
        windows += c;
    }
    for (const std::string* markdown : { &tester, &windows }) {
        for (const auto dialect : { TinyPdf::MarkdownDialect::GitHub, TinyPdf::MarkdownDialect::Obsidian }) {
            TinyPdf::PdfOptions options;
            options.dialect = dialect;
            options.toc = true;
            options.numberHeadings = 3;
            options.pageBreakBeforeLevel = 2;
            options.sourcePath = std::string(RAYOMD_TEST_SOURCE_DIR) + "/tester.md";
            if (!Sourced(*markdown, options, body, notes)) return false;
            size_t unplaced = 0;
            for (size_t at = body.find('?'); at != std::string::npos; at = body.find('?', at + 1)) unplaced++;
            // The table of contents, the headings' numbers, the images that cannot be shown.
            if (unplaced > 160) return Fail("tester.md's text has a source: " + std::to_string(unplaced));
        }
    }
    return true;
}

// ---- a session's builds -----------------------------------------------------------------------------
// Each build of a document that is edited is, part by part, the one without a session.
bool SameBuild(const std::string& markdown, const TinyPdf::PdfOptions& options, TinyPdf::Internal::DocxSession& session,
    const std::string& edit) {
    std::vector<PackageEntry> plain, entries;
    DocxSource plainSource, source;
    if (!TinyPdf::Internal::BuildDocxEntriesWithSource(markdown, options, plain, plainSource).Ok() ||
        !TinyPdf::Internal::BuildDocxEntriesWithSource(markdown, options, entries, source, &session).Ok()) {
        return Fail("a session's build");
    }
    bool same = plain.size() == entries.size();
    if (!same) {
        for (const PackageEntry& entry : plain) std::cerr << entry.name << ' ';
        std::cerr << "for ";
        for (const PackageEntry& entry : entries) std::cerr << entry.name << ' ';
        std::cerr << std::endl;
    }
    for (size_t k = 0; same && k < plain.size(); k++) {
        if (entries[k].name == plain[k].name && entries[k].Bytes() == plain[k].Bytes()) continue;
        same = false;
        const std::string& a = entries[k].Bytes();
        const std::string& b = plain[k].Bytes();
        size_t at = 0;
        while (at < a.size() && at < b.size() && a[at] == b[at]) at++;
        std::cerr << plain[k].name << " at " << at << ": " << a.substr(at < 60 ? 0 : at - 60, 200) << "\nfor " <<
            b.substr(at < 60 ? 0 : at - 60, 200) << std::endl;
    }
    const auto blocks = [](const std::vector<DocxBlock>& x, const std::vector<DocxBlock>& y) {
        for (size_t k = 0; k < std::max(x.size(), y.size()); k++) {
            const DocxBlock p = k < x.size() ? x[k] : DocxBlock(), q = k < y.size() ? y[k] : DocxBlock();
            if (p.source == q.source && p.sourceEnd == q.sourceEnd && p.begin == q.begin && p.end == q.end) continue;
            std::cerr << "block " << k << ": " << p.source << '-' << p.sourceEnd << " at " << p.begin << '-' << p.end << " for " <<
                q.source << '-' << q.sourceEnd << " at " << q.begin << '-' << q.end << std::endl;
            return false;
        }
        return true;
    };
    same = same && blocks(source.body, plainSource.body) && blocks(source.notes, plainSource.notes);
    return same || Fail("a session's build differs after " + edit + "\n" + markdown);
}

bool CheckSession() {
    std::string tester;
    if (!RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(std::string(RAYOMD_TEST_SOURCE_DIR) + "/tester.md"), 1 << 20, tester)) {
        return Fail("tester.md");
    }
    static const char* const kPieces[] = { "Text *a* b.\n\n", "Two\nlines [l](https://e.com/1) [m](https://e.com/2).\n\n",
        "[l](https://e.com/2) again, [n](#head) and [o](#gone)\n\n", "# Head\n\n", "## Head\n\n", "- a\n- b\n  - c\n\n", "- d\n",
        "1. x\n2. y\n\n", "4. z\n\n", "- [ ] t\n- [x] u\n\n", "> q\n\n", "> - in\n>\n> more\n\n", "> [!NOTE]\n> n\n\n",
        "| a | b |\n|---|---|\n| $x$ | [p](https://e.com/3) |\n\n", "```c\nint x;\n```\n\n", "    code\n\n", "$$\ny\n$$\n\n", "$z^2$\n\n", "---\n\n",
        "a[^1] b[^2]\n\n", "[^1]: one\n\n", "[^2]: two [q](https://e.com/4)\n\n", "<a id=\"here\"></a>\n\n", "[r][s]\n\n",
        "[s]: https://e.com/5\n\n", "\\pagebreak\n\n", "<div align=\"center\">\n\nmiddle\n\n</div>\n\n", "![gone](gone.png)\n\n",
        "```mermaid\ngraph TD; A-->B\n```\n\n", "[TOC]\n\n", "x",
        "![Fig @tbl:t](gone.png){#fig:x}\n\n", ": Tab {#tbl:t}\n\n| a |\n|---|\n| @fig:x |\n\n", "| a |\n|---|\n| b |\n\n: Tab {#tbl:u}\n\n",
        "See @fig:x and [@tbl:t; @eq:e].\n\n", "A $$x$$ {#eq:e} *b*\n\n", "# Sec @fig:x {#sec:s}\n\n",
        "```{#lst:l caption=\"L @eq:e\"}\ncode\n```\n\n", "> ![Q](gone.png){#fig:q}\n\n" };
    uint32_t seed = 7;
    const auto next = [&seed](size_t below) {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<size_t>(seed >> 8) % below;
    };
    for (int round = 0; round < 60; round++) {
        TinyPdf::Internal::DocxSession session;
        TinyPdf::PdfOptions options;
        options.sourcePath = std::string(RAYOMD_TEST_SOURCE_DIR) + "/tester.md";
        if (round % 5 == 1) options.dialect = TinyPdf::MarkdownDialect::Obsidian;
        if (round % 7 == 2) options.numberHeadings = 3;
        if (round % 7 == 3) options.toc = true;
        if (round % 7 == 4) options.footnotes = TinyPdf::FootnotePlacement::Page;
        if (round % 7 == 5) options.pageBreakBeforeLevel = 1;
        std::string text = round % 4 == 0 ? tester : std::string();
        for (size_t k = round % 4 == 0 ? 0 : 12; k > 0; k--) text += kPieces[next(sizeof(kPieces) / sizeof(kPieces[0]))];
        for (int edit = 0; edit < 12; edit++) {
            if (edit == 6 && round % 3 == 0) options.style = TinyPdf::PdfStyle::Tech;
            const size_t at = next(text.size() + 1);
            std::string what;
            switch (next(4)) {
            case 0: what = kPieces[next(sizeof(kPieces) / sizeof(kPieces[0]))]; text.insert(at, what); break;
            case 1: what = "x"; text.insert(at, what); break;
            case 2: {
                // A piece between two blocks.
                const size_t line = text.find("\n\n", at);
                what = kPieces[next(sizeof(kPieces) / sizeof(kPieces[0]))];
                text.insert(line == std::string::npos ? text.size() : line + 2, what);
                break;
            }
            default: {
                const size_t size = std::min(text.size() - at, 1 + next(60));
                what = "less " + text.substr(at, size);
                text.erase(at, size);
                break;
            }
            }
            if (!SameBuild(text, options, session, what)) return false;
        }
    }
    // What stays is taken, not written again.
    TinyPdf::Internal::DocxSession session;
    std::string text;
    for (int k = 0; k < 200; k++) text += "Paragraph " + std::to_string(k) + " with [a link](https://e.com/" + std::to_string(k % 9) + ").\n\n";
    if (!SameBuild(text, {}, session, "the first build")) return false;
    text.insert(text.find("100"), "x");
    std::vector<PackageEntry> entries;
    DocxSource source;
    TinyPdf::Internal::BuildDocxEntriesWithSource(text, {}, entries, source, &session);
    if (!session.kept) return Fail("a session keeps its build");
    return SameBuild(text, {}, session, "no edit");
}

// ---- pictures into pixels -------------------------------------------------------------------------
// Each block of an EPUB is the markup of its lines: a chapter's name counts in it as in the entry.
bool CheckEpubBlocks() {
    const std::string markdown =
        "---\ntitle: T\n---\n# One\n\nTo [two](#two) and [one](#one)[^n].\n\n- a [two](#two)\n- b\n  - c\n\n> q\n\n"
        "\\pagebreak\n\n## Two\n\n```\ncode\n```\n\n[^n]: Note.\n";
    TinyPdf::PdfOptions options;
    std::vector<TinyPdf::Internal::PackageEntry> entries, plain;
    std::vector<TinyPdf::Internal::EpubBlock> blocks;
    if (!TinyPdf::Internal::BuildEpubEntriesWithSource(markdown, options, entries, blocks).Ok()) return false;
    if (!TinyPdf::Internal::BuildEpubEntries(markdown, options, plain).Ok() || plain.size() != entries.size()) return false;
    for (size_t k = 0; k < plain.size(); k++) {
        if (plain[k].name != entries[k].name || plain[k].Bytes() != entries[k].Bytes()) return false;
    }
    std::string got;
    for (const TinyPdf::Internal::EpubBlock& block : blocks) {
        const std::string_view markup =
            std::string_view(entries[block.entry].Bytes()).substr(block.begin, block.end - block.begin);
        got += std::to_string(block.line) + "+" + std::to_string(block.lines) + " " + entries[block.entry].name.substr(6, 5) + " " +
               std::string(markup.substr(0, 3)) + ".." + std::string(markup.substr(markup.size() - 5));
    }
    const std::string expected =
        "3+1 c0001 <h1../h1>\n5+1 c0001 <p>..</p>\n7+1 c0001 <li../li>\n8+3 c0001 <li../li>\n11+1 c0001 <bl..ote>\n"
        "15+1 c0002 <h2../h2>\n17+3 c0002 <pr..pre>\n";
    if (got != expected) std::cerr << "EPUB blocks:\n" << got << "for\n" << expected;
    return got == expected;
}

// A viewer's formulas are the EPUB's without their drawings, also where 64 MiB of them have been shown.
bool CheckEpubFormulas() {
    std::string markdown = "# $a$\n\nText $\\frac{x}{y}$ and $x$[^n] and $\\unknown$.\n\n$$\n\\sum_{i=1}^n i\n$$\n\n[^n]: $n$\n\n";
    for (int k = 0; k < 3000; k++) markdown += "$abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz$\n\n";
    std::vector<TinyPdf::Internal::PackageEntry> entries, plain;
    std::vector<TinyPdf::Internal::EpubBlock> blocks;
    if (!TinyPdf::Internal::BuildEpubEntriesWithSource(markdown, {}, entries, blocks).Ok() ||
        !TinyPdf::Internal::BuildEpubEntries(markdown, {}, plain).Ok() || plain.size() != entries.size()) {
        return Fail("an EPUB of formulas");
    }
    size_t drawn = 0, sources = 0;
    for (size_t k = 0; k < plain.size(); k++) {
        const std::string_view text = plain[k].Bytes();
        std::string expected;
        size_t at = 0;
        for (size_t next; (next = text.find("<svg class=\"mi", at)) != std::string_view::npos; drawn++) {
            const size_t end = text.find('"', text.find("margin:0 ", next)) + 1;
            expected.append(text, at, end - at);
            expected += "/>";
            at = text.find("</svg>", end) + 6;
        }
        expected.append(text, at, std::string_view::npos);
        if (entries[k].name != plain[k].name || entries[k].Bytes() != expected) return Fail("formulas without their drawings: " + plain[k].name);
        for (size_t next = 0; (next = expected.find("<p><code>$abc", next)) != std::string::npos; next++) sources++;
    }
    return (drawn > 1000 && sources > 100) || Fail("formulas drawn " + std::to_string(drawn) + ", as source " + std::to_string(sources));
}

bool CheckPixels() {
    TinyPdf::PdfOptions options;
    TinyPdf::Internal::FormRasterizer rasterizer(options);
    TinyPdf::Internal::SvgForm form;
    const std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"20\">"
                            "<rect x=\"4\" y=\"4\" width=\"16\" height=\"8\" fill=\"#ff0000\"/><circle cx=\"30\" cy=\"10\" r=\"6\" "
                            "fill=\"#0000ff\" fill-opacity=\"0.5\"/></svg>";
    if (!TinyPdf::Internal::ConvertSvg(svg, rasterizer.Host(), form)) return Fail("an SVG converts");
    std::string png;
    RayoMd::Raster::Image drawn, decoded;
    uint64_t budget = 1 << 20;
    if (!rasterizer.Draw(form, 2.0, png) || !TinyPdf::Internal::DecodePngPixels(png, decoded, budget) ||
        !rasterizer.DrawPixels(form, decoded.width, decoded.height, drawn) || drawn.width != decoded.width || drawn.opaque) {
        return Fail("a form drawn into pixels");
    }
    // The PNG's pixels are the drawn ones, but for a palette's 32 steps at an edge (raster/palette.h) and the rounding
    // of straight alpha.
    for (size_t k = 0; k < drawn.pixels.size(); k++) {
        for (int shift = 0; shift < 32; shift += 8) {
            const int a = static_cast<int>(drawn.pixels[k] >> shift & 0xFF), b = static_cast<int>(decoded.pixels[k] >> shift & 0xFF);
            if (a - b > 7 || b - a > 7) return Fail("the pixels are the PNG's");
        }
    }
    return !rasterizer.DrawPixels(form, 0, 5, drawn) && !rasterizer.DrawPixels(form, 20000, 5, drawn) ? true
                                                                                                     : Fail("a size out of range");
}

// The SVG of the pieces a MathPainter gets.
class SvgPainter final : public TinyPdf::Internal::MathPainter {
public:
    std::string svg;

    void Glyph(int face, unsigned code, const TinyPdf::Internal::MathGlyphLook& look, double x, double y, double size) override {
        std::string d;
        if (!TinyPdf::Internal::MathGlyphSvgPath(face, code, d)) return;
        svg += "<path transform=\"matrix(" + std::to_string(look.a) + " " + std::to_string(look.b) + " " + std::to_string(look.c) +
               " " + std::to_string(look.d) + " " + std::to_string(x) + " " + std::to_string(y) + ") scale(" +
               std::to_string(size / 1000.0) + ")\"";
        if (!look.filled) svg += " fill=\"none\"";
        if (look.stroke > 0) svg += " stroke=\"#000000\" stroke-width=\"" + std::to_string(look.stroke) + "\"";
        svg += " d=\"" + d + "\"/>";
    }
    void Rule(double x, double y, double width, double height) override {
        svg += "<rect x=\"" + std::to_string(x) + "\" y=\"" + std::to_string(y) + "\" width=\"" + std::to_string(width) +
               "\" height=\"" + std::to_string(height) + "\"/>";
    }
    void Shape(std::string_view path, double x, double y, double stroke, bool round) override {
        svg += "<path transform=\"translate(" + std::to_string(x) + " " + std::to_string(y) + ")\"";
        if (stroke > 0) svg += " fill=\"none\" stroke=\"#000000\" stroke-width=\"" + std::to_string(stroke) + "\"";
        if (round) svg += " stroke-linecap=\"round\"";
        svg += " d=\"" + std::string(path) + "\"/>";
    }
    void Text(std::string_view utf8, double, double, double) override { text += utf8; }

    std::string text;
};

// A formula's pieces, put together, are its SVG.
bool CheckMathPainter() {
    static const char* const kFormulas[] = {
        "x^2 + \\alpha_i", "\\frac{a}{b} + \\sqrt{x^2+y^2} + \\sqrt[3]{\\frac{\\frac{a}{b}}{c}}",
        "\\left( \\begin{matrix} a & b \\\\ c & d \\end{matrix} \\right] \\widehat{abc} \\widetilde{xyz} \\vec{v}",
        "\\overrightarrow{AB} \\underbrace{a+b+c}_n \\overline{z} \\boxed{E=mc^2} \\cancel{x}",
        "\\mathbb{R} \\mathbf{\\Omega} \\mathcal{L} \\int_0^\\infty \\sum_{k=1}^n \\langle x | y \\rangle \\Longrightarrow \\nearrow",
        "\\Biggl\\{ \\left\\lfloor \\frac{1}{2} \\right\\rfloor \\left\\| \\frac{1}{2} \\right\\| \\iiint \\bigodot \\biguplus" };
    TinyPdf::PdfOptions options;
    TinyPdf::Internal::FormRasterizer rasterizer(options);
    for (const char* tex : kFormulas) {
        const auto formula = TinyPdf::Internal::MathFormula::Layout(tex, 10.0, true, nullptr, 0.0, false, 0.0);
        std::string whole;
        SvgPainter painter;
        if (!formula.EmitSvg(whole, 0) || !formula.Paint(painter)) return Fail("a formula's pieces");
        const std::string pieces = whole.substr(0, whole.find('>') + 1) + "<g transform=\"matrix(1 0 0 -1 0 0)\">" + painter.svg + "</g></svg>";
        RayoMd::Raster::Image images[2];
        for (int k = 0; k < 2; k++) {
            TinyPdf::Internal::SvgForm form;
            if (!TinyPdf::Internal::ConvertSvg(k == 0 ? whole : pieces, rasterizer.Host(), form) ||
                !rasterizer.DrawPixels(form, 400, 120, images[k])) {
                return Fail("a formula's drawing");
            }
        }
        size_t different = 0;
        for (size_t k = 0; k < images[0].pixels.size(); k++) {
            const int a = static_cast<int>(images[0].pixels[k] >> 24), b = static_cast<int>(images[1].pixels[k] >> 24);
            if (a - b > 24 || b - a > 24) different++;
        }
        if (different > 40) {
            std::cerr << tex << ": " << different << " pixels differ\n";
            return Fail("a formula's pieces are its SVG");
        }
    }
    // Characters the formula fonts lack go to the painter as text.
    static const TinyPdf::Internal::MathFallbackFont kFallback = {
        nullptr, [](void*, std::string_view text, double size) { return 0.5 * size * static_cast<double>(text.size()); }, nullptr, 0.8, 0.2 };
    SvgPainter painter;
    const auto formula = TinyPdf::Internal::MathFormula::Layout("\\text{za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87} + x", 10.0, false, &kFallback, 0.0, false, 0.0);
    return formula.Paint(painter) && painter.text.find("\xC5\xBC") != std::string::npos ? true : Fail("a formula's fallback text");
}

// The references of a paragraph are written as the build wrote them, with what each comes from.
bool CheckReferences() {
    std::vector<PackageEntry> entries;
    DocxSource source;
    const std::string markdown = "---\nfigPrefix: [Abb., Abb.]\n---\n\n![A](gone.png){#fig:a}\n\n![B](gone.png){#fig:b}\n\n$$ x \\tag{*} $$ {#eq:e}\n";
    if (!TinyPdf::Internal::BuildDocxEntriesWithSource(markdown, {}, entries, source).Ok() || source.references == nullptr) return Fail("a document's names");
    static const char* const kCases[][2] = {
        { "none here", "none here" },
        { "see @fig:b, *@fig:c* and [@fig:b; @fig:a] at a@fig:a", "see <@fig:b=[Abb.~2](#fig:b)>, *@fig:c* and <[@fig:b; @fig:a]=Abb.~[1](#fig:a), [2](#fig:b)> at a@fig:a" },
        { "[M @fig:b", "<[=&#91;>M <@fig:b=[Abb.~2](#fig:b)>" },
        { "!@eq:e `@fig:a` \\@fig:a", "<!=\\!><@eq:e=[eq.~&#42;](#eq:e)> `@fig:a` <\\@=@>fig:a" },
    };
    for (const auto& item : kCases) {
        std::vector<InlinePiece> pieces;
        const std::string input = item[0], written = source.references->Write(input, &pieces);
        std::string shown;
        size_t at = 0;
        for (const InlinePiece& piece : pieces) {
            if (piece.at != at) return Fail("a reference's pieces: " + input);
            const std::string text = written.substr(piece.at, piece.length), from = input.substr(piece.from, piece.size);
            shown += piece.copied ? text : "<" + from + "=" + text + ">";
            if (piece.copied && text != from) return Fail("a copied piece: " + input);
            at += piece.length;
        }
        for (size_t blank = shown.find("\xC2\xA0"); blank != std::string::npos; blank = shown.find("\xC2\xA0")) shown.replace(blank, 2, "~");
        if (at != written.size() || shown != item[1]) return Fail("references of \"" + input + "\": " + shown);
    }
    // A heading's are looked for in the text it shows, and stay text.
    if (source.references->Write("On `@fig:a`, \\@fig:a", nullptr, true) != "On `Abb.\xC2\xA0""1`, @fig:a") return Fail("references of a heading");
    return TinyPdf::Internal::BuildDocxEntriesWithSource("no names, @fig:a\n", {}, entries, source).Ok() && source.references == nullptr
        ? true : Fail("a document without names");
}

bool CheckViewer() {
    return CheckTrace() && CheckSource() && CheckReferences() && CheckSession() && CheckEpubBlocks() && CheckEpubFormulas() && CheckMathPainter() && CheckPixels();
}

} // namespace viewer_tests
