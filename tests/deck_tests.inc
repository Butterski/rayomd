// SPDX-License-Identifier: Apache-2.0

// Needs <filesystem>, <fstream>, <string>, <vector>, ../src/core/deck.h, deck_looks.h; uses
// parse_limits_tests::Bounded and math_markdown_tests::Repeat, embeds_tests::WriteNote.
// Slide decks as they are read (deck.h): what parts slides in Marp's and in Slidev's Markdown and what
// does not, directives and front matters, backgrounds, image sizes, slots, notes, components, imported
// files, limits and hostile input. Included inside the anonymous namespace of tests/core_tests.cpp.

namespace deck_tests {

namespace fs = std::filesystem;
using TinyPdf::SlideSyntax;
using TinyPdf::Internal::Block;
using TinyPdf::Internal::BlockType;
using TinyPdf::Internal::Deck;
using TinyPdf::Internal::DeckLook;
using TinyPdf::Internal::DeckPicture;
using TinyPdf::Internal::DeckTheme;
using TinyPdf::Internal::Slide;
using TinyPdf::Internal::SlideLayout;
using TinyPdf::Internal::SlideSlot;

bool Fail(const std::string& what) {
    std::cerr << "decks: " << what << std::endl;
    return false;
}

// A deck read, parsed and divided, as the builders do.
struct Slides {
    Deck deck;
    std::vector<Block> blocks;
    TinyPdf::Internal::Footnotes notes;

    explicit Slides(const std::string& markdown, SlideSyntax syntax = SlideSyntax::On, const std::string& path = std::string()) {
        TinyPdf::PdfOptions options;
        options.slides = syntax;
        options.sourcePath = path;
        TinyPdf::Internal::ReadDeck(markdown, options, deck);
        blocks = TinyPdf::Internal::ParseMarkdown(deck.text, &notes);
        TinyPdf::Internal::DivideDeck(deck, blocks, notes);
    }

    // The slides' blocks: "h1 Title, p Text, - item; ..." with "<", ">" and "_" where Left, Right
    // and Bottom begin.
    std::string Outline() const {
        std::string text;
        for (const Slide& slide : deck.slides) {
            if (&slide != &deck.slides.front()) text += "; ";
            const char* comma = "";
            for (const auto& column : slide.columns) {
                text += comma;
                comma = "";
                text += column.slot == SlideSlot::Left ? "<" : column.slot == SlideSlot::Right ? ">" : column.slot == SlideSlot::Bottom ? "_" : "";
                for (uint32_t index = column.first; index < column.last; index++) {
                    const Block& block = blocks[index];
                    text += comma;
                    comma = ", ";
                    switch (block.type) {
                    case BlockType::Heading: text += "h" + std::to_string(block.level) + " "; break;
                    case BlockType::Paragraph: text += "p "; break;
                    case BlockType::Bullet: case BlockType::Numbered: text += "- "; break;
                    case BlockType::Code: text += "code "; break;
                    case BlockType::Table: text += "table"; break;
                    case BlockType::Rule: text += "rule"; break;
                    case BlockType::Image:
                        text += "image " + block.image->src;
                        for (const auto& image : block.image->row) text += " " + image.src;
                        continue;
                    default: text += "? "; break;
                    }
                    text += block.text;
                    while (text.back() == '\n') text.pop_back();
                }
            }
        }
        return text;
    }
};

bool Same(const char* what, const std::string& got, const std::string& wanted) {
    if (got == wanted) return true;
    return Fail(std::string(what) + ":\n  got    " + got + "\n  wanted " + wanted);
}

bool CheckSyntax() {
    using TinyPdf::Internal::BuildsDeck;
    TinyPdf::PdfOptions options;
    const struct { const char* markdown; bool deck; } documents[] = {
        { "---\nmarp: true\n---\n# A\n", true }, { "\xEF\xBB\xBF---\nmarp: true # yes\ntheme: gaia\n---\n", true },
        { "---\ntitle: T\nmarp: true\n...\n", true }, { "---\nmarp: false\n---\n# A\n", false }, { "---\nmarp: true\n# A\n", false },
        { "# A\n\n---\nmarp: true\n---\n", false }, { "---\ntheme: marp\n---\n", false }, { "", false }, { "---", false },
        { "---\nlayout: cover\n---\n", false },
    };
    for (const auto& document : documents) {
        if (BuildsDeck(document.markdown, options) != document.deck) return Fail(std::string("BuildsDeck of ") + document.markdown);
    }
    options.slides = SlideSyntax::Off;
    if (BuildsDeck(documents[0].markdown, options)) return Fail("--no-slides");
    options.slides = SlideSyntax::On;
    if (!BuildsDeck("# A\n", options)) return Fail("--slides");
    options.pdfua = true;
    if (BuildsDeck(documents[0].markdown, options)) return Fail("PDF/UA has no slides");

    const struct { const char* markdown; SlideSyntax syntax; } decks[] = {
        { "---\nmarp: true\nlayout: x\n---\n", SlideSyntax::Marp }, { "---\nlayout: cover\n---\n", SlideSyntax::Slidev },
        { "---\ntheme: gaia\n---\n# A\n", SlideSyntax::Marp }, { "# A\n\n::right::\n", SlideSyntax::Slidev },
        { "# A\n\n---\nlayout: center\n---\n\n# B\n", SlideSyntax::Slidev }, { "# A\n\n---\n\n# B\n", SlideSyntax::Marp },
        { "```\n::right::\n---\nlayout: center\n---\n```\n", SlideSyntax::Marp }, { "# A\n\n---\nNote: this\n---\n", SlideSyntax::Marp },
        { "", SlideSyntax::Marp },
    };
    for (const auto& deck : decks) {
        if (Slides(deck.markdown).deck.syntax != deck.syntax) return Fail(std::string("the syntax of ") + deck.markdown);
    }
    return true;
}

// What begins a slide in each syntax.
bool CheckBreaks() {
    const auto marp = [](const char* what, const std::string& markdown, const std::string& outline) {
        return Same(what, Slides(markdown, SlideSyntax::Marp).Outline(), outline);
    };
    const auto slidev = [](const char* what, const std::string& markdown, const std::string& outline) {
        return Same(what, Slides(markdown, SlideSyntax::Slidev).Outline(), outline);
    };
    return marp("rules part Marp's slides", "---\nmarp: true\n---\n# A\n\n---\n# B\n***\n___\n\nc\n", "h1 A; h1 B; ; p c") &&
        marp("a line over dashes is a heading", "A\n---\nb\n", "h2 A, p b") &&
        slidev("and a slide of Slidev's", "A\n---\n\nb\n", "p A; p b") &&
        marp("dashes in code and comments", "a\n\n```\n---\n```\n\n<!--\n---\n-->\n\n- b\n\n  ---\n", "p a, code ---, - b") &&
        slidev("the same in Slidev's", "a\n\n```\n---\n```\n\n<!--\n---\n-->\n\nb\n", "p a, code ---, p b") &&
        marp("a rule of HTML", "a\n\n<hr>\n\nb\n", "p a, rule, p b") &&
        slidev("a row of dashes", "| a | b |\n--- | ---\n", "p | a | b |; ") &&
        slidev("rules that are none", "a\n\n***\n\n ---\n\nb\n", "p a, rule, rule, p b") &&
        marp("headingDivider", "---\nheadingDivider: 2\n---\n# A\n## B\nb\n### C\n# D\n", "h1 A; h2 B, p b, h3 C; h1 D") &&
        marp("a list of levels", "<!-- headingDivider: [2] -->\n# A\n## B\n# C\n## D\n", "h1 A; h2 B, h1 C; h2 D") &&
        marp("an ordinary document", "# A\n\na\n\n## B\n\nb\n\n### C\n", "h1 A, p a; h2 B, p b, h3 C") &&
        marp("one with a rule", "# A\n\n## B\n\n---\n\n## C\n", "h1 A, h2 B; h2 C") &&
        marp("a deck of one slide", "---\nmarp: true\n---\n# A\n\n## B\n", "h1 A, h2 B") &&
        marp("an empty document", "", "") && slidev("an empty document in Slidev's", "", "") &&
        marp("a front matter without an end", "---\nmarp: true\n\n# A\n", "p marp: true, h1 A") &&
        slidev("a last slide without an empty line", "# A\n\n---\n# Thanks\n", "h1 A; h1 Thanks") &&
        slidev("a comment is no front matter", "# A\n\n---\n# Thanks\nword: x\n\n---\n\nc\n", "h1 A; h1 Thanks, p word: x; p c") &&
        slidev("one with a key Slidev knows", "# A\n\n---\n# in the middle\nlayout: center\n---\n\nc\n", "h1 A; p c") &&
        slidev("two separators", "a\n\n---\n---\n\nb\n\n---\n\n---\n\nc\n", "p a; p b; ; p c") &&
        slidev("a separator longer than three dashes", "a\n\n----\nlayout: b\n\n---\n\nc\n", "p a; p layout: b; p c") &&
        slidev("lines before the first", "\n\n---\nlayout: center\n---\n\na\n", "p a") &&
        slidev("page breaks and contents", "a\n\n\\pagebreak\n\nb\n\n- c\n\n  \\pagebreak\n\n  d\n", "p a, p b, - c") &&
        slidev("code nothing closes", "a\n\n```js\nx\n\n---\n\nb\n\n~~~\ny\n", "p a, code x; p b, code y") &&
        slidev("a comment nothing closes", "a\n\n<!-- x\n\n---\n\nb\n", "p a; p b") &&
        slidev("HTML an empty line ends", "<div>\na\n---\n\n<style>\n.x {}\n\n---\n\nb\n", "p a; ; p b") &&
        marp("code nothing closes in Marp's", "a\n\n```\nx\n\n---\n<!-- paginate: true -->\n", "p a, code x\n\n---\n<!-- paginate: true -->");
}

bool CheckMarp() {
    // Directives: global, from a slide on, for one slide.
    const Slides deck("---\nmarp: true\npaginate: true\nheader: '**Head** [x](y)'\n---\n<!-- _paginate: skip -->\n# 1\n\n---\n# 2\n\n---\n"
        "<!--\nclass: invert\ncolor: '#123456'\n-->\n# 3\n\n---\n<!-- _class: lead -->\n<!-- _header: '' -->\n# 4\n\n---\n<!-- paginate: hold -->\n# 5\n\n---\n"
        "<!-- paginate: false -->\n<!-- theme: gaia -->\n<!-- size: 4:3 -->\n<!-- _backgroundColor: red -->\n# 6\n");
    const auto& slides = deck.deck.slides;
    if (slides.size() != 6) return Fail("Marp's slides");
    const uint32_t numbers[] = { 0, 1, 2, 3, 3, 0 };
    for (size_t index = 0; index < 6; index++) {
        if (slides[index].number != numbers[index]) return Fail("the page number of slide " + std::to_string(index + 1));
    }
    if (slides[0].header != "Head x" || !slides[3].header.empty() || slides[4].header != "Head x") return Fail("headers");
    if (slides[1].look != DeckLook::Normal || slides[2].look != DeckLook::Invert || slides[4].look != DeckLook::Invert) return Fail("class from a slide on");
    if (slides[3].look != DeckLook::Normal || slides[3].layout != SlideLayout::Lead || slides[4].layout != SlideLayout::Default) return Fail("class of one slide");
    if (slides[1].color != -1 || slides[2].color != 0x123456 || slides[5].color != 0x123456) return Fail("color");
    if (slides[4].background != -1 || slides[5].background != 0xFF0000) return Fail("backgroundColor");
    if (deck.deck.theme != DeckTheme::MarpGaia || deck.deck.width != 720.0 || deck.deck.height != 540.0) return Fail("theme and size");
    if (deck.deck.look != DeckLook::Normal) return Fail("the look of the deck is its front matter's");

    // Notes, and comments that are none.
    const Slides notes("---\nmarp: true\n---\n# A <!-- fit -->\n\n<!-- First\n\nnote -->\n\ntext <!-- second --> more\n\n<!-- prettier-ignore -->\n"
        "<!-- Remember: say this\ncolor: is a word here too -->\n\n<!--\nTell them\ncolor: red\n-->\n\n---\n<!-- _class: lead\ncolor: blue -->\n");
    if (notes.deck.slides[0].notes != "First\n\nnote\n\nsecond\n\nTell them\ncolor: red" || !notes.deck.slides[1].notes.empty()) {
        return Fail("notes: " + notes.deck.slides[0].notes);
    }
    if (notes.deck.slides[0].color != 0 && notes.deck.slides[0].color != -1) return Fail("a note is no directive");
    if (!notes.deck.IsFit(notes.blocks[0].sourceLine) || notes.deck.fitLines.size() != 1) return Fail("a heading that fits");
    if (!Same("the text around a comment", notes.Outline(), "h1 A, p text <!----> more; ")) return false;

    // Backgrounds and image sizes.
    const Slides images("---\nmarp: true\n---\n![bg left:40%](a.png)\n![bg contain opacity:.5](b.png)\n\n![w:200 h:3em A cat](c.png)\n*Caption*\n\n- x\n\n"
        "  ![width:50%](d.png)\n\n---\n![bg 80%](<my file.png>) text ![h:1in](e.png)\n\n---\n<!-- backgroundImage: url('f.png') -->\n<!-- backgroundSize: 50% auto -->\n"
        "![bg](#abc) ![](white) text\n\n---\n`![bg](g.png)`\n\n<div>\n![bg](h.png)\n</div>\n\n![bg vertical right:120%](i.png)\n");
    const auto& s = images.deck.slides;
    if (s[0].pictures.size() != 2 || s[0].side != 1 || std::fabs(s[0].share - 0.4f) > 1e-6 || *s[0].pictures[0].src != "a.png" ||
        s[0].pictures[0].fit != DeckPicture::Fit::Cover || s[0].pictures[1].fit != DeckPicture::Fit::Contain) {
        return Fail("backgrounds beside the text");
    }
    if (!Same("images in place", images.Outline(), "image c.png, p *Caption*, - x; p text ![](e.png#rayomd:2); p text; p `![bg](g.png)`, p \\!\\[bg\\](h.png)")) return false;
    const TinyPdf::Internal::ImageSource& sized = *images.blocks[0].image;
    if (sized.widthHint != 150.0f || sized.heightHint != 3.0f * 29.0f * 0.75f || sized.widthPercent || images.blocks[0].text != "A cat") return Fail("an image's size");
    const TinyPdf::Internal::ImageSource& nested = *images.blocks[2].children[0].image;
    if (nested.src != "d.png" || !nested.widthPercent || nested.widthHint != 0.5f) return Fail("the size of an image in a list");
    if (s[1].pictures.size() != 1 || *s[1].pictures[0].src != "my file.png" || s[1].pictures[0].width != -0.8f || s[1].side != 0) return Fail("a background in percent");
    if (s[2].pictures.size() != 1 || *s[2].pictures[0].src != "f.png" || s[2].pictures[0].width != -0.5f || s[2].background != 0xAABBCC || s[2].color != 0xFFFFFF) return Fail("backgroundImage and colours");
    if (s[3].pictures.size() != 1 || *s[3].pictures[0].src != "i.png" || !s[3].vertical || s[3].side != 2 || s[3].share != 1.0f) return Fail("backgrounds in code and HTML");

    // Marp keeps the lines of a paragraph.
    const Slides lines("---\nmarp: true\n---\none\ntwo\n\nthree\n===\n\n> a\n> b\n\n| x | y |\n|---|---|\n| 1 | 2 |\n\nfour\n- five\n");
    if (lines.blocks[2].children[0].text != "a\nb" || lines.blocks[3].rows[1][1] != "2") return Fail("line breaks in a quote, none in a table");
    return Same("line breaks", lines.Outline(), "p one\ntwo, h1 three, ? , table, p four, - five");
}

bool CheckSlidev() {
    const Slides deck("---\ntheme: seriph\naspectRatio: 4/3\ncanvasWidth: 720\ncolorSchema: dark\ndefaults:\n  layout: center\n  class: text-right\n---\n# 1\n\n"
        "<!-- no note -->\n\ntext\n\n<!-- a note\n\nof two -->\n\n---\nlayout: two-cols\nclass: a text-center\n---\nleft\n\n::right::\n\nright\n\n:: default ::\n\nleft too\n\n"
        "---\nlayout: two-cols-header\nzoom: 0.5\n---\nover\n::left::\nl\n::right::\nr\n::bottom::\nb\n\n---\nlayout: none\nzoom: 0\nhide: true\n---\nhidden\n\n"
        "---\n\n```yaml\nlayout: image-right\nimage: /x y.png\nbackgroundSize: contain\n```\n\nbeside\n\n---\nlayout: cover\nbackground: 'https://example.com/a.jpg'\n---\nover\n\n"
        "---\nbackground: '#010203'\nlayout: unknown\n---\n\n---\nlayout: iframe-left\nurl: https://example.com\n---\n");
    const auto& s = deck.deck.slides;
    if (deck.deck.theme != DeckTheme::SlidevSeriph || deck.deck.width != 720.0 || deck.deck.pixel != 1.0 || deck.deck.look != DeckLook::Invert) return Fail("Slidev's deck");
    if (!Same("Slidev's slots", deck.Outline(), "h1 1, p text; <p left, >p right, <p left too; p over, <p l, >p r, _p b; p beside; p over; ; ")) return false;
    if (s.size() != 7 || s[0].layout != SlideLayout::Center || s[0].align != 3 || s[1].layout != SlideLayout::TwoCols || s[1].align != 2) return Fail("layouts and defaults");
    if (s[0].notes != "a note\n\nof two" || !s[1].notes.empty()) return Fail("Slidev's notes");
    if (s[2].zoom != 0.5f || s[3].layout != SlideLayout::ImageRight || s[3].side != 2 || s[3].pictures.size() != 1 || *s[3].pictures[0].src != "public/x y.png" ||
        s[3].pictures[0].fit != DeckPicture::Fit::Contain) {
        return Fail("zoom, a block front matter");
    }
    if (!s[4].shade || !s[4].light || s[4].pictures.size() != 1 || s[5].background != 0x010203 || !s[5].pictures.empty() || s[5].layout != SlideLayout::Default) return Fail("backgrounds");
    if (s[6].layout != SlideLayout::ImageLeft || s[6].link != "https://example.com" || s[6].side != 1 || !s[6].pictures.empty()) return Fail("an embedded page");
    if (Slides("---\ntransition: none\n---\n# A\n\n---\n\nb\n").deck.slides[0].layout != SlideLayout::Cover) return Fail("the first slide is a cover");
    const Slides odd("---\ncanvasWidth: 0\naspectRatio: 99\nzoom: 0\n---\n", SlideSyntax::Slidev);
    if (odd.deck.width != 960.0 || odd.deck.pixel != 960.0 / 980.0 || odd.deck.slides[0].zoom != 1.0f) return Fail("values past their limits");

    // What its Markdown has of its own.
    const Slides words("# A\n\n<v-click at=\"2\">\n\nshown\n\n</v-click>\n\n<div @click=\"next\" #slot :class=\"[1 > 0]\">in</div>\n\n<template v-slot:x>\nT\n</template>\n\n"
        "<carbon:logo-github /> icon\n\n[a](/2) [b](/doc.pdf) [c](//x.org) ![](/i.png)\n\n![d](/pics/d.png)\n\n<Tweet\n  id=\"20\"\n/>\n\n<https://a.b>\n\n$$ {1|2-3|all}{at:1}\nx\n$$\n\n"
        "````md magic-move\n```js\nold\n```\n\n```js\nnew\n```\n````\n\n---\n\n## B & C\n\n<Toc maxDepth=\"1\"/>\n", SlideSyntax::Slidev);
    if (!Same("Slidev's components", words.Outline(), "h1 A, p shown, p in, p <span v-slot:x> T </span>, p <carbon-logo-github /> icon, "
            "p [a](#slide.2) [b](public/doc.pdf) [c](//x.org) ![](public/i.png), image public/pics/d.png, "
            "p <a href=\"https://x.com/i/status/20\">https://x.com/i/status/20</a>, p <https://a.b>, ? x, code new; h2 B & C, - <a href=\"#slide.1\">A</a>")) {
        return false;
    }
    // The lines of the text in the source.
    const Slides lines("---\ntransition: x\n---\n\n# A\n\n---\nlayout: center\n---\n\n<!--\n\n-->\n# B\n");
    if (lines.deck.SourceLine(lines.blocks[0].sourceLine) != 4 || lines.deck.SourceLine(lines.blocks[1].sourceLine) != 13) return Fail("source lines");
    return true;
}

// What reviewers' decks lost (2026-12-22): emphasis over line ends, code in list items, tags over lines and more.
bool CheckReviewed() {
    const auto marp = [](const char* what, const std::string& markdown, const std::string& outline) {
        return Same(what, Slides("---\nmarp: true\n---\n" + markdown).Outline(), outline);
    };
    const auto slidev = [](const char* what, const std::string& markdown, const std::string& outline) {
        return Same(what, Slides(markdown, SlideSyntax::Slidev).Outline(), outline);
    };
    if (!(marp("breaks within emphasis and links", "A **very simple\nsyntax**, see [the\npage](https://marp.app)\n", "p A **very simple<br> syntax**, see [the<br> page](https://marp.app)") &&
            marp("none within code, formulas, tags and targets", "`a\nb` $x\ny$ <span\nclass=x>t</span> [u](v\n'w') *z*\n", "p `a b` $x y$ <span class=x>t</span> [u](v 'w') *z*") &&
            marp("lines that are broken and that are not", "- first\n  second *a*\n\nmail\n<jan@example.com>\n#tag\n\na | b\n--- | ---\n*1* | 2\n*3* | 4\n\nend\\\n*e*\n\ntext *x*\n![bg](a.png) ![bg](b.png)\n",
                "- first<br> second *a*, p mail<br> <jan@example.com><br> #tag, table, p end<br> *e*, p text *x*") &&
            marp("the marks of alerts and definitions", "> [!NOTE]\n> *text*\n\n[ref]\n\n[ref]: https://example.com\n", "? , p [ref](<https://example.com>)") &&
            slidev("code behind a list marker", "# A\n\n- ```js\n  x\n  ```\n\n---\n\n# B\n\ntext\n\n---\n\n# C\n", "h1 A, - ; h1 B, p text; h1 C") &&
            marp("code that ends with its item", "- ```\n  x\n\n# H\n\n1. a\n\n   ```\n   y\n2. b\n", "- , h1 H, - a, - b") &&
            slidev("a source over lines", "<img src=\"data:image/png;base64,\nAAAA\nBBBB\">\n\na\n\n---\n\nb\n\n---\n\nc\n", "image data:image/png;base64, AAAA BBBB, p a; p b; p c") &&
            slidev("a tag that ends on a line of its own", "<v-drag\n  pos=\"1,2,3\"\n  text-3xl\n>\n\ncontent\n\n</v-drag>\n", "p content") &&
            slidev("a separator right under contents", "<Toc />\n---\n# Next\ntext\n", "- <a href=\"#slide.2\">Next</a>; h1 Next, p text") &&
            slidev("and under a closing tag", "a\n\n| 1 | 2 |\n</v-click>\n---\n# Next\ntext\n", "p a, p | 1 | 2 | </v-click>; h1 Next, p text") &&
            slidev("formulas with a '<'", "$<a_i b_j>$ and $5\n\n$$\n<a_i b_j>\n$$\n\n\\[\n<c d>\n\\]\n", "p $<a_i b_j>$ and $5, ? <a_i b_j>, ? <c d>") &&
            marp("an ordinary document's link targets", "<a id=\"top\"></a>\n\n# A\n\ntext\n", "? top, h1 A, p text"))) {
        return false;
    }
    const Slides anchors("<a id=\"top\"></a>\n\n# A\n\ntext\n\n<a id=\"b\"></a>\n\n# B\n");
    if (!Same("link targets go with their heading", anchors.Outline(), "? top, h1 A, p text; ? b, h1 B")) return false;
    const auto look = [](const char* markdown) { return Slides(markdown, SlideSyntax::Marp).deck.slides[0].look; };
    if (look("1. ```bash\n   x\n   ```\n\n<!-- _class: invert -->\n\ntext\n") != DeckLook::Invert) return Fail("a directive after code in an item");
    if (look("- a\n\n  - b\n\n      ~~~\n      <!-- _class: invert -->\n      ~~~\n") != DeckLook::Normal) return Fail("a directive in tildes");
    const Slides indented("text\n\n    <!-- _class: invert -->\n\nmore\n", SlideSyntax::Marp);
    if (indented.deck.slides[0].look != DeckLook::Normal || !Same("indented code", indented.Outline(), "p text, code <!-- _class: invert -->, p more")) return Fail("a directive in indented code");
    const Slides head("---\n# my deck\ntheme: seriph\ncolorSchema: dark\naspectRatio: 4/3\n---\n\n# A\n", SlideSyntax::Slidev);
    if (head.deck.theme != DeckTheme::SlidevSeriph || head.deck.look != DeckLook::Invert || head.deck.width != 720.0 || head.deck.slides.size() != 1) return Fail("a front matter that begins with a comment");
    const Slides notes("x[^1]\n\n[^1]: y\n\n    \\pagebreak\n\n    ![w:100](a.png)\n\n    - z\n\n      \\pagebreak\n", SlideSyntax::Marp);
    if (notes.notes.notes.size() != 1 || notes.notes.notes[0].children.size() != 2 || notes.notes.notes[0].children[0].image->src != "a.png" ||
        !notes.notes.notes[0].children[1].children.empty()) {
        return Fail("page breaks and images in a footnote");
    }
    const Slides bands("---\nmarp: true\nheader: '![height:30px](logo.png)'\nfooter: '![x](y.png) **Text**'\n---\na\n");
    if (!bands.deck.slides[0].header.empty() || bands.deck.slides[0].footer != "Text") return Fail("images in a header and footer");
    const Slides frame("---\nlayout: iframe\nurl: https://example.com/\xCE\xA9\ntitle: |\n  one\n  two\n---\n\n---\n\n<Toc/>\n\n---\n\nb\n", SlideSyntax::Slidev);
    if (frame.deck.bands.find("\xCE\xA9") == std::string::npos) return Fail("an address in the choice of fonts");
    return Same("a title over lines", frame.Outline(), "; - <a href=\"#slide.1\">one two</a>; p b");
}

bool CheckImports() {
    const fs::path root = fs::temp_directory_path() / "rayomd-test-decks";
    fs::remove_all(root);
    const fs::path deck = root / "deck";
    embeds_tests::WriteNote(deck / "parts" / "two.md", "---\nlayout: center\n---\n# T1\n\n![x](img/x.png) ![y](/y.png)\n\n---\nclass: text-right\n---\n# T2 [^1]\n\n[^1]: Two's.\n\n---\n# T3\n");
    embeds_tests::WriteNote(deck / "parts" / "cycle.md", "# C1\n\n---\nsrc: ./cycle.md\n---\n\n---\nsrc: ../main.md\n---\n");
    embeds_tests::WriteNote(deck / "parts" / "deep.md", "# D\n\n---\nsrc: ./two.md#3\n---\n");
    embeds_tests::WriteNote(root / "outside.md", "# Out\n");
    embeds_tests::WriteNote(deck / "main.md", "");
    const std::string path = RayoMd::File::PathToUtf8(deck / "main.md");
    const auto check = [&](const char* what, const std::string& markdown, const std::string& outline) {
        return Same(what, Slides(markdown, SlideSyntax::Slidev, path).Outline(), outline);
    };
    const bool passed =
        check("a file in a slide's place", "# M [^1]\n\n[^1]: Mine.\n\n---\nsrc: ./parts/two.md\nlayout: fact\n---\n\ngone\n\n---\n\nend\n",
            "h1 M \x01\x03" "1\x02; h1 T1, image parts/img/x.png public/y.png; h1 T2 \x01\x03" "2\x02; h1 T3; p end") &&
        check("a range of it", "a\n\n---\nsrc: parts/two.md#2,3-9\n---\n", "p a; h1 T2 \x01\x03" "1\x02; h1 T3") &&
        check("a file that imports another", "a\n\n---\nsrc: /parts/deep.md\n---\n", "p a; h1 D; h1 T3") &&
        check("a cycle", "a\n\n---\nsrc: parts/cycle.md\n---\n", "p a; h1 C1; p `./cycle.md`; p `../main.md`") &&
        check("a missing file and one outside", "a\n\n---\nsrc: no.md\n---\n\n---\nsrc: ../outside.md\n---\n", "p a; p `no.md`; p `../outside.md`") &&
        Same("a deck without a path", Slides("a\n\n---\nsrc: parts/two.md\n---\n", SlideSyntax::Slidev).Outline(), "p a; p `parts/two.md`");
    if (passed) {
        const Slides imported("a\n\n---\nsrc: parts/two.md\nlayout: fact\nclass: text-left\n---\n\nb\n", SlideSyntax::Slidev, path);
        if (imported.deck.slides[1].layout != SlideLayout::Fact || imported.deck.slides[2].align != 1) return Fail("the importing slide's settings win");
        if (imported.deck.SourceLine(imported.blocks[1].sourceLine) != 2) return Fail("the source line of an imported slide");
        if (imported.deck.fitLines.size() != 0 || imported.notes.notes.size() != 1) return Fail("imported footnotes");
        // A picture is looked for beside the file that names it.
        embeds_tests::WriteNote(deck / "parts" / "own.md", "---\nlayout: center\nbackground: own.png\n---\n\n---\nlayout: center\n---\n");
        const Slides given("---\ndefaults:\n  background: all.png\n---\na\n\n---\nsrc: parts/two.md#1\nbackground: bg.png\n---\n\n---\nsrc: parts/own.md\n---\n", SlideSyntax::Slidev, path);
        const char* const pictures[] = { "all.png", "bg.png", "parts/own.png", "all.png" };
        for (size_t index = 0; index < 4; index++) {
            if (given.deck.slides.size() != 4 || given.deck.slides[index].pictures.size() != 1 || *given.deck.slides[index].pictures[0].src != pictures[index]) return Fail("where a background is looked for");
        }
    }
    std::error_code ignored;
    fs::remove_all(root, ignored);
    return passed;
}

// Every slide keeps its parts on itself, with room for text; the colours a theme, a slide and a printer
// ask for.
bool CheckLooks() {
    using namespace TinyPdf::Internal;
    const TinyPdf::PdfOptions plain;
    for (const char* theme : { "default", "gaia", "uncover" }) {
        for (const char* share : { "10%", "40%", "90%" }) {
            const Slides deck(std::string("---\nmarp: true\ntheme: ") + theme + "\npaginate: true\nheader: H\nfooter: F\nsize: 4:3\n---\n![bg right:" + share +
                "](a.png)\n![bg](b.png)\n");
            const Slide& slide = deck.deck.slides[0];
            const SlideFrame frame = FrameOf(deck.deck, slide, ColorsOf(deck.deck, slide, plain));
            if (frame.main.width < 72.0 - 1e-6 || frame.main.x < 0.0 || frame.pictures.size() != 2 || frame.pictures[1].x + frame.pictures[1].width > 720.0 + 1e-6 ||
                frame.main.x + frame.main.width > frame.pictures[0].x + 1e-6 || frame.number.text != "1" || frame.header.text != "H" || frame.footer.baseline > 540.0) {
                return Fail(std::string("the parts of a slide of ") + theme + " with a picture of " + share);
            }
        }
    }
    const Slides columns("---\nlayout: two-cols\naspectRatio: 0.3\n---\na\n", SlideSyntax::Slidev);
    const SlideFrame narrow = FrameOf(columns.deck, columns.deck.slides[0], ColorsOf(columns.deck, columns.deck.slides[0], plain));
    if (std::fabs(columns.deck.width - 162.0) > 1e-9 || !narrow.columns || narrow.right.x < narrow.left.x + narrow.left.width || narrow.right.x + narrow.right.width > 162.0) return Fail("columns");

    const Slides deck("---\nmarp: true\n---\na\n\n---\n<!-- class: invert -->\nb\n\n---\n<!-- _color: red -->\n<!-- _backgroundColor: blue -->\nc\n");
    TinyPdf::PdfOptions options;
    options.theme.linkColor = 0x123456;
    options.theme.palette.surface = 0xABCDEF;
    const DeckColors normal = ColorsOf(deck.deck, deck.deck.slides[0], options);
    const DeckColors dark = ColorsOf(deck.deck, deck.deck.slides[1], options);
    const DeckColors own = ColorsOf(deck.deck, deck.deck.slides[2], options);
    if (normal.background != 0xFFFFFF || normal.roles.link != 0x123456 || normal.roles.codeTile != 0xABCDEF || normal.roles.quoteFill != 0xFFFFFF) return Fail("a company theme's colours");
    if (dark.background != 0x0D1117 || dark.roles.link != 0x4493F8 || dark.roles.tokens[4] != 0xFF7B72 || dark.roles.quoteFill != 0x0D1117) return Fail("the dark look keeps its colours");
    if (own.background != 0x0000FF || own.roles.text != 0xFF0000 || own.title != 0xFF0000 || own.roles.mathTile != 0x0000FF) return Fail("a slide's own colours");
    options.blackText = true;
    for (const Slide& slide : deck.deck.slides) {
        const DeckColors black = ColorsOf(deck.deck, slide, options);
        if (black.background != 0xFFFFFF || black.roles.text != 0 || black.roles.link != 0) return Fail("--black-text");
    }
    return true;
}

// A megabyte of each opener that nothing closes, and of slides: linear time.
bool CheckLimits() {
    using math_markdown_tests::Repeat;
    const auto reads = [](const char* what, const std::string& markdown, size_t slides = 0) {
        for (const SlideSyntax syntax : { SlideSyntax::Marp, SlideSyntax::Slidev, SlideSyntax::On }) {
            if (!parse_limits_tests::Bounded(what, 3.0, 1024, [&]() {
                    TinyPdf::PdfOptions options;
                    options.slides = syntax;
                    Deck deck;
                    if (!TinyPdf::Internal::ReadDeck(markdown, options, deck)) return false;
                    TinyPdf::Internal::Footnotes notes;
                    std::vector<Block> blocks = TinyPdf::Internal::ParseMarkdown(deck.text, &notes);
                    TinyPdf::Internal::DivideDeck(deck, blocks, notes);
                    return deck.slides.size() == deck.names.size() && (slides == 0 || deck.slides.size() == slides);
                })) {
                return false;
            }
        }
        return true;
    };
    const auto repeated = [](const std::string& unit) { return Repeat(unit, (size_t(1) << 20) / unit.size()); };
    std::string fences;
    for (size_t length = 1400; length > 2; length--) fences += std::string(length, '`') + "x\n\n---\n\n";
    std::string dashes = "a\n\n" + repeated("---\nlayout: center\n");
    return reads("comments", repeated("<!--")) && reads("comments in text", "a " + repeated("<!--")) &&
        reads("comments on lines", repeated("a <!--\n")) && reads("backgrounds", repeated("![bg](")) && reads("backgrounds on lines", repeated("![bg](\n")) &&
        reads("images", repeated("![](a)")) && reads("fences", fences) && reads("fences of one length", repeated("```x\n\n---\n\n")) &&
        reads("runs of backticks", repeated("`a``b```c````d")) && reads("tags", repeated("<a x='\" ")) && reads("component tags", repeated("<A b=\"")) &&
        reads("separators", dashes) && reads("contents", repeated("# a\n\n<Toc/>\n\n---\n\n")) && reads("slides", repeated("\n---\n"), 10000) &&
        reads("keys", "---\n" + repeated("a:\n") + "---\n") && reads("a note of a megabyte", "a\n\n<!--" + std::string(1 << 20, 'x') + "-->\n") &&
        reads("separators and a far front matter's end", repeated("---x\n# a\n") + "---\n") && reads("rules and one", repeated(" ---\nk: v\n") + "---\n") &&
        reads("tags on a line", repeated("<b>")) && reads("items", repeated("- a\n  - b\n")) && reads("items in items", "a\n\n" + repeated("- ")) &&
        reads("a paragraph of code over lines", repeated("`a\nb`\n")) && reads("a paragraph of dollars", repeated("$a\n")) &&
        reads("formulas nothing ends", repeated("\\[\na\n")) && reads("targets nothing ends", repeated("*[a](b\n")) &&
        reads("a class of all slides", "---\nmarp: true\nclass: " + std::string(100000, 'x') + "\n---\n" + Repeat("a\n\n---\n\n", 9000)) &&
        reads("a background of all slides", "---\ndefaults:\n  background: data:" + std::string(100000, 'x') + "\n---\n" + Repeat("a\n\n---\n\n", 9000));
}

bool CheckDecks() {
    return CheckSyntax() && CheckBreaks() && CheckMarp() && CheckSlidev() && CheckReviewed() && CheckImports() && CheckLooks() && CheckLimits();
}

} // namespace deck_tests
