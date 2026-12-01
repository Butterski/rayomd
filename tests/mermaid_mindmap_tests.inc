// SPDX-License-Identifier: Apache-2.0

// Mind maps (docs/development/native_mermaid.md, "Mind maps"): the syntax, what is refused, the
// layout's invariants, golden digests and the limits. Included by mermaid_tests.inc inside
// namespace mermaid_tests.

// The pairs of nodes the edges join, parent first, as "0-1 1-2".
std::string MindEdges(const Geometry& g) {
    std::string pairs;
    for (size_t k = 0; k + 1 < g.ends.size(); k += 2) {
        if (!pairs.empty()) pairs += ' ';
        pairs += std::to_string(g.ends[k].node) + "-" + std::to_string(g.ends[k + 1].node);
    }
    return pairs;
}

bool CheckMindmapSyntax() {
    const std::vector<Accepted> cases = {
        { "plain text", "mindmap\n  Root\n    Child one\n    Child two\n", { ">Root<", ">Child one<", ">Child two<" } },
        { "every shape",
          "mindmap\n root((circle))\n  a[square]\n  b(rounded)\n  c))bang((\n  d)cloud(\n  e{{hexagon}}\n  f plain\n",
          { ">circle<", ">square<", ">rounded<", ">bang<", ">cloud<", ">hexagon<", ">f plain<", "<circle", "<polygon", " C" } },
        { "shapes without ids", "mindmap\n ((Hub))\n  [Box]\n  (Soft)\n", { ">Hub<", ">Box<", ">Soft<" } },
        { "quoted text", "mindmap\n r[\"a (b) [c] {d}\"]\n  s(\"x < y & z\")\n", { ">a (b) [c] {d}<", ">x &lt; y &amp; z<" } },
        { "line breaks", "mindmap\n r[first<br>second<br/>third]\n", { ">first<", ">second<", ">third<" } },
        { "icons, classes and comments",
          "%% before\nmindmap\n Root\n %% a comment\n  A\n  ::icon(fa fa-book)\n  B\n  :::urgent large\n\n  C\n",
          { ">A<", ">B<", ">C<" } },
        { "tabs and carriage returns", "mindmap\r\n\tRoot\r\n\t\tA\r\n\t\tB\r\n", { ">Root<", ">A<", ">B<" } },
        { "a root alone", "mindmap\n Alone\n", { ">Alone<" } },
        { "front matter", "---\ntitle: x\n---\nmindmap\n R\n  S\n", { ">S<" } },
    };
    if (!CheckAccepted(cases)) return false;

    // The tree: a node's parent is the nearest node above it that is less indented, tabs and
    // spaces each one column.
    const struct {
        const char* source;
        const char* edges;
    } trees[] = {
        { "mindmap\n r\n  a\n   b\n  c\n", "0-1 1-2 0-3" },
        { "mindmap\n r\n     a\n   b\n      c\n  d\n", "0-1 0-2 2-3 0-4" },
        { "mindmap\n\tr\n\t\ta\n  b\n   c\n", "0-1 0-2 2-3" },
        { "mindmap\n    r\n      a\n     b\n", "0-1 0-2" },
    };
    std::string svg;
    Geometry g;
    for (const auto& tree : trees) {
        if (!Draw(tree.source, svg, &g) || MindEdges(g) != tree.edges) {
            std::cerr << "Mermaid mind map tree wrong: " << MindEdges(g) << " for\n" << tree.source << std::endl;
            return false;
        }
    }
    // The shapes, as nodes report them.
    if (!Draw("mindmap\n p\n  a[x]\n  b(x)\n  c((x))\n  d))x((\n  e)x(\n  f{{x}}\n", svg, &g) || g.nodes.size() != 7) return false;
    const int shapes[] = { Geometry::kRound, Geometry::kRect, Geometry::kRound, Geometry::kCircle, Geometry::kBang, Geometry::kCloud,
                           Geometry::kHexagon };
    for (size_t k = 0; k < 7; k++) {
        if (g.nodes[k].shape != shapes[k]) {
            std::cerr << "Mermaid mind map shape " << k << " read as " << g.nodes[k].shape << std::endl;
            return false;
        }
    }
    // Two branches of one size: one on each side, the first on the right; each branch in its
    // series colour, the text on it by TextOn, the root in the node colours.
    using TinyPdf::Internal::Mermaid::kDefaultPalette;
    using TinyPdf::Internal::Mermaid::SeriesColour;
    if (!Draw("mindmap\n Root\n  East\n  West\n", svg, &g) || g.nodes.size() != 3 || !(g.nodes[1].x > g.nodes[0].x + g.nodes[0].width) ||
        !(g.nodes[2].x + g.nodes[2].width < g.nodes[0].x) || SeriesColour(kDefaultPalette, 0) != 0x9370DB ||
        !Contains(svg, "fill=\"#9370db\"") || !Contains(svg, "fill=\"#aaaa33\"") || !Contains(svg, "fill=\"#ffffff\">East<") ||
        !Contains(svg, "fill=\"#ececff\" stroke=\"#9370db\"")) {
        std::cerr << "Mermaid mind map sides or colours wrong\n" << svg << std::endl;
        return false;
    }
    // Branches split where the sides' heights come closest: three of one size, two on the right.
    if (!Draw("mindmap\n R\n  a\n  b\n  c\n", svg, &g) || g.nodes.size() != 4 || !(g.nodes[1].x > g.nodes[0].x) ||
        !(g.nodes[2].x > g.nodes[0].x) || !(g.nodes[3].x < g.nodes[0].x) || !(g.nodes[1].y < g.nodes[2].y)) {
        std::cerr << "Mermaid mind map branches not balanced" << std::endl;
        return false;
    }
    // A parent is centred on its children; deeper nodes lighter.
    if (!Draw("mindmap\n R\n  P\n   x\n   y\n   z\n", svg, &g) || g.nodes.size() != 5 ||
        std::fabs((g.nodes[1].y + g.nodes[1].height / 2) - (g.nodes[2].y + g.nodes[4].y + g.nodes[4].height) / 2) > 0.01 ||
        !Contains(svg, "fill=\"#c4b0eb\"")) {
        std::cerr << "Mermaid mind map parent not centred or tint wrong\n" << svg << std::endl;
        return false;
    }
    // Long text wraps at spaces near 200 px; a long word keeps its line.
    if (!Draw("mindmap\n R\n  one two three four five six seven eight nine ten eleven twelve\n  " + std::string(40, 'w') + "\n", svg, &g) ||
        g.texts.size() != 5 || g.texts[1].width > 200.0 || g.texts[4].width < 300.0) {
        std::cerr << "Mermaid mind map text not wrapped" << std::endl;
        return false;
    }
    return true;
}

std::vector<std::pair<const char*, std::string>> RefusedMindmaps() {
    std::string many = "mindmap\n root\n";
    for (int k = 0; k < 1000; k++) many += "  n" + std::to_string(k) + "\n";
    return {
        { "a header alone", "mindmap\n" },
        { "text on the header line", "mindmap root\n" },
        { "a second root", "mindmap\n  a\n    b\n  c\n" },
        { "a second root less indented", "mindmap\n  a\n    b\n c\n" },
        { "a Markdown string", "mindmap\n r[\"`**bold**`\"]\n" },
        { "an unclosed shape", "mindmap\n r[open\n" },
        { "mismatched brackets", "mindmap\n r[text)\n" },
        { "text after a shape", "mindmap\n r[text] more\n" },
        { "a class on the node's line", "mindmap\n r[text] :::urgent\n" },
        { "an empty shape", "mindmap\n r[ ]\n" },
        { "a lone brace", "mindmap\n r{text}\n" },
        { "a cloud opened the wrong way", "mindmap\n r(text(\n" },
        { "exploding forms", "mindmap\n r(-text-)\n" },
        { "an unclosed quote", "mindmap\n r[\"text]\n" },
        { "an icon before any node", "mindmap\n ::icon(fa fa-book)\n r\n" },
        { "an unclosed icon", "mindmap\n r\n ::icon(fa fa-book\n" },
        { "a label past 2,048 bytes", "mindmap\n r[" + std::string(2049, 'x') + "]\n" },
        { "1,001 nodes", many },
    };
}

bool CheckMindmapLayout() {
    const std::pair<const char*, const char*> cases[] = {
        { "a launch plan",
          "mindmap\n  root((Product launch))\n    Research\n      Interviews with early customers\n      Survey\n        Online\n"
          "        In shops\n    Design\n      Sketches\n      [Prototype]\n      (Usability tests)\n    Build\n      {{Backend}}\n"
          "      )Frontend(\n      ))Integration((\n    Release\n      Marketing plan\n      Press kit\n      Launch event<br>in Warsaw\n"
          "    Support\n      Help desk\n" },
        { "tall and wide nodes",
          "mindmap\n Plain root with a rather long title that wraps over two lines at least\n  A\n   A1\n    A11\n     A111\n"
          "  B[\"quoted (with) [brackets]\"]\n  C\n  D\n  E\n  id1))A bang shaped node with a long description that should wrap((\n"
          "  )a<br>tall<br>cloud<br>here(\n   ((x))\n   ((y<br>z))\n" },
        { "one branch, deep", "mindmap\n r\n  a\n   b\n    c\n     d1\n     d2\n     d3\n    e\n   f\n" },
        { "lopsided branches", "mindmap\n r\n  big\n   1\n   2\n   3\n   4\n   5\n   6\n   7\n   8\n  s1\n  s2\n  s3\n" },
    };
    for (const auto& [name, source] : cases) {
        if (!CheckInvariants(name, source)) return false;
    }
    return true;
}

bool CheckMindmapGoldens() {
    const struct {
        const char* source;
        const char* sha256;
    } goldens[] = {
        { "mindmap\n  root((Product launch))\n    Research\n      Interviews\n      Survey\n    Design\n      [Prototype]\n"
          "      (Tests)\n    Build\n      {{Backend}}\n      )Frontend(\n      ))Integration((\n",
          "7fcdedd2eaccb8a052458eb42fe80a6c41692f3e0ff853ef57b5706fb07de07e" },
    };
    bool ok = true;
    for (const auto& golden : goldens) {
        std::string svg;
        if (!Draw(golden.source, svg)) return false;
        const std::string digest = RayoMd::PdfSource::Sha256Hex(svg);
        if (digest != golden.sha256) {
            std::cerr << "Mermaid mind map golden changed: " << digest << " for\n" << golden.source << std::endl;
            ok = false;
        }
    }
    return ok;
}

bool CheckMindmapBounds() {
    using parse_limits_tests::Bounded;
    std::string svg;
    // 1,000 nodes in a random tree.
    std::string source = "mindmap\n root\n";
    std::vector<int> depth{ 1 };
    uint32_t state = 5;
    for (int k = 1; k < 1000; k++) {
        state = state * 1103515245u + 12345u;
        const int parent = static_cast<int>((state >> 8) % static_cast<uint32_t>(k));
        depth.push_back(depth[static_cast<size_t>(parent)] + 1);
        source += std::string(static_cast<size_t>(depth.back()), ' ') + "Node " + std::to_string(k) + "\n";
    }
    // Indentation alone decides the tree: the random parents become the nearest less indented line.
    if (!Bounded("Mermaid: a mind map of 1,000 nodes", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    // 1,000 deep needs half a megabyte of indentation: refused; 400 deep is drawn.
    for (int levels : { 1000, 400 }) {
        source = "mindmap\n";
        for (int k = 0; k < levels; k++) source += std::string(static_cast<size_t>(k + 1), ' ') + "d" + std::to_string(k) + "\n";
        const bool drawn = levels < 500;
        if (!Bounded("Mermaid: a deep mind map", 2.0, 64, [&]() { return Draw(source, svg) == drawn && (!drawn || Converts(svg)); })) return false;
    }
    source = "mindmap\n root\n";
    for (int k = 0; k < 10000; k++) source += "  n\n";
    if (!Bounded("Mermaid: 10,000 mind map nodes", 2.0, 64, [&]() { return !Draw(source, svg); })) return false;
    source = "mindmap\n root\n  " + std::string(2000, 'x') + "\n  " + std::string(1000, 'y') + " " + std::string(999, 'z') + "\n";
    for (int k = 0; k < 40; k++) source += "  " + std::string(2000, k % 2 ? 'a' : ' ') + "b\n";
    if (!Bounded("Mermaid: long mind map labels", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "mindmap\n r[\"" + std::string(120 << 10, '(') + "\n";
    return Bounded("Mermaid: an unterminated mind map label", 2.0, 64, [&]() { return !Draw(source, svg); });
}

bool CheckMindmaps() {
    return CheckMindmapSyntax() && CheckRefused(RefusedMindmaps()) && CheckMindmapLayout() && CheckMindmapGoldens() && CheckMindmapBounds();
}
