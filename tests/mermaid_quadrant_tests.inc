// SPDX-License-Identifier: Apache-2.0

// Quadrant charts (docs/development/native_mermaid.md, Quadrant charts): what each statement gives,
// what is refused, the layout's invariants, golden digests and the limits. Included by
// mermaid_tests.inc inside namespace mermaid_tests.

constexpr const char* kQuadrantProjects =
    "quadrantChart\n title Effort and value of the next features\n x-axis Little effort --> Much effort\n"
    " y-axis Little value --> Much value\n quadrant-1 Plan with care\n quadrant-2 Do first\n quadrant-3 Fill the gaps\n"
    " quadrant-4 Leave out\n Search: [0.2, 0.8]\n Export: [0.38, 0.62]\n Themes: [0.72, 0.76]\n Login: [0.15, 0.3]\n"
    " Sync: [0.86, 0.2]\n Icons: [0.6, 0.42]\n";

constexpr const char* kQuadrantStyled =
    "quadrantChart\n x-axis Cheap --> Dear\n y-axis \"Rarely used\" --> Daily\n quadrant-1 Keep\n"
    " quadrant-2 Grow\n quadrant-3 Retire\n quadrant-4 Review\n Ruler: [0.9, 0.05] radius: 12\n"
    " Pencil:::warm: [0.75, 0.15] color: #c04020, radius: 9\n Lamp: [0.65, 0.25] radius: 22, color: #20c060, stroke-color: #2080c0\n"
    " Desk:::framed: [0.5, 0.45]\n Chair:::small: [0.35, 0.55] color: #3030d0\n classDef warm color: #e08000\n"
    " classDef framed color: #a09050, radius : 11, stroke-color: #402080, stroke-width: 8px\n classDef small color: #d040d0, radius : 4\n";

bool CheckQuadrantSyntax() {
    const std::vector<Accepted> cases = {
        { "a full chart", kQuadrantProjects,
          { ">Effort and value of the next features<", ">Plan with care<", ">Leave out<", ">Little effort<", ">Much value<",
            ">Icons<", "transform=\"matrix(0 -1 1 0 ", "<circle" } },
        { "styles and classes", kQuadrantStyled,
          { "fill=\"#c04020\"", " r=\"12\"", " r=\"22\"", "stroke=\"#402080\"", "fill=\"#a09050\"", "stroke-width=\"8\"",
            "fill=\"#3030d0\"", " r=\"4\"", ">Retire<" } },
        { "no points", "quadrantChart\n x-axis Soon --> Later\n quadrant-1 Wait\n", { ">Wait<", ">Later<" } },
        { "an arrow without its text", "quadrantChart\n x-axis \"Low, cheap\" -->\n quadrant-3 x\n", { ">Low, cheap \xE2\x9F\xB6<" } },
        { "read past", "quadrantChart\n %% a comment\n accTitle: Hidden\n accDescr: Also hidden\n p: [0.5, 0.5]\n", { ">p<" } },
    };
    if (!CheckAccepted(cases)) return false;
    std::string svg;
    Geometry g;
    // An outline colour without a width draws no outline, as in Mermaid.
    if (!Draw(kQuadrantStyled, svg) || Contains(svg, "#2080c0")) {
        std::cerr << "Mermaid quadrant drew an outline without its width\n" << svg << std::endl;
        return false;
    }
    // Points at their values: (0, 0) the bottom left corner, (1, 1) the top right, y upwards.
    if (!Draw("quadrantChart\n a: [0, 0]\n b: [1, 1]\n c: [0.5, 0.25]\n", svg, &g) || g.nodes.size() != 3 || g.clusters.size() != 4) {
        std::cerr << "Mermaid quadrant points not drawn\n" << svg << std::endl;
        return false;
    }
    const Geometry::Box& q1 = g.clusters[0];   // top right
    const Geometry::Box& q3 = g.clusters[2];   // bottom left
    const auto centre = [&](size_t k, double x, double y) {
        return std::fabs(g.nodes[k].x + g.nodes[k].width / 2.0 - x) < 0.01 && std::fabs(g.nodes[k].y + g.nodes[k].height / 2.0 - y) < 0.01;
    };
    if (!(q1.x > q3.x && q1.y < q3.y && q1.width == 200 && centre(0, q3.x, q3.y + q3.height) && centre(1, q1.x + q1.width, q1.y) &&
          centre(2, q3.x + q3.width, q3.y + q3.height / 2.0) && g.nodes[0].width == 10)) {
        std::cerr << "Mermaid quadrant points misplaced\n" << svg << std::endl;
        return false;
    }
    // Quadrant texts at the top of their quadrant with points, in the middle without; the y axis's
    // texts turned, left of the quadrants, from the bottom of their half with points.
    if (!Draw("quadrantChart\n quadrant-2 Top\n y-axis Up\n p: [0.9, 0.9]\n", svg, &g) || g.texts.size() != 3 || g.clusters.size() != 4) {
        std::cerr << "Mermaid quadrant texts not drawn\n" << svg << std::endl;
        return false;
    }
    const Geometry::Box& top = g.texts[0];
    const Geometry::Box& up = g.texts[1];
    const Geometry::Box& low = g.clusters[2];
    if (!(top.y > g.clusters[1].y && top.y < g.clusters[1].y + 15.0) ||
        !(up.width == 14 && std::fabs(up.height - 0.6 * 14 * 2) < 1e-9 && up.x + up.width < low.x && up.y > low.y &&
          std::fabs(up.y + up.height - (low.y + low.height - 5.0)) < 0.01)) {
        std::cerr << "Mermaid quadrant texts misplaced\n" << svg << std::endl;
        return false;
    }
    if (!Draw("quadrantChart\n quadrant-4 Low\n", svg, &g) || g.texts.size() != 1 ||
        std::fabs(g.texts[0].y + 0.5 * g.texts[0].height - (g.clusters[3].y + g.clusters[3].height / 2.0)) > 0.01) {
        std::cerr << "Mermaid quadrant text not centred\n" << svg << std::endl;
        return false;
    }
    // Colours: the quadrants from the node fill towards white, the points in the accent.
    TinyPdf::Internal::Mermaid::Palette palette = TinyPdf::Internal::Mermaid::kDefaultPalette;
    palette.nodeFill = 0x101010;
    palette.accent = 0x202020;
    if (!DrawWith("quadrantChart\n p: [0.5, 0.5]\n", palette, svg) || !Contains(svg, "fill=\"#101010\"") ||
        !Contains(svg, " r=\"5\" fill=\"#202020\"/>")) {
        std::cerr << "Mermaid quadrant colours wrong\n" << svg << std::endl;
        return false;
    }
    return true;
}

std::vector<std::pair<const char*, std::string>> RefusedQuadrants() {
    std::string points = "quadrantChart\n";
    for (int k = 0; k < 1001; k++) points += "p" + std::to_string(k) + ": [0.5, 0.5]\n";
    return {
        { "a header alone", "quadrantChart\n" },
        { "a title alone", "quadrantChart\n title Nothing\n" },
        { "text after the header", "quadrantChart LR\n quadrant-1 a\n" },
        { "a point past 1", "quadrantChart\n a: [1.5, 0.5]\n" },
        { "a negative point", "quadrantChart\n a: [-0.1, 0.5]\n" },
        { "one value", "quadrantChart\n a: [0.5]\n" },
        { "values without brackets", "quadrantChart\n a: 0.5, 0.5\n" },
        { "an unclosed bracket", "quadrantChart\n a: [0.5, 0.5\n" },
        { "an unknown style", "quadrantChart\n a: [0.5, 0.5] size: 3\n" },
        { "a colour that is no colour", "quadrantChart\n a: [0.5, 0.5] color: url(#x)\n" },
        { "a radius of 0", "quadrantChart\n a: [0.5, 0.5] radius: 0\n" },
        { "an unknown class", "quadrantChart\n a:::nope: [0.5, 0.5]\n" },
        { "a Markdown string", "quadrantChart\n quadrant-1 \"`**bold**`\"\n" },
        { "an empty quadrant text", "quadrantChart\n quadrant-1\n" },
        { "a fifth quadrant", "quadrantChart\n quadrant-5 x\n" },
        { "an unknown statement", "quadrantChart\n hello\n" },
        { "a multi-line accDescr", "quadrantChart\n accDescr {\n x\n }\n quadrant-1 a\n" },
        { "a label past 2,048 bytes", "quadrantChart\n " + std::string(2049, 'x') + ": [0.5, 0.5]\n" },
        { "1,001 points", points },
    };
}

bool CheckQuadrantLayout() {
    const std::pair<const char*, std::string> cases[] = {
        { "a full chart", kQuadrantProjects },
        { "no points", "quadrantChart\n title Choices\n x-axis Soon --> Later\n y-axis Small --> Large\n"
                       " quadrant-1 Wait\n quadrant-2 Start\n quadrant-3 Batch\n quadrant-4 Drop\n" },
    };
    for (const auto& [name, source] : cases) {
        if (!CheckInvariants(name, source)) return false;
    }
    // Points on the quadrants' edges straddle them, as in Mermaid; their names still clear the
    // axis texts and each other.
    std::string svg;
    Geometry g;
    if (!Draw("quadrantChart\n x-axis Cheap --> Dear\n y-axis Slow --> Fast\n first point: [0, 0]\n the last point: [1, 1]\n"
              " left: [0, 0.6]\n right: [1, 0.3]\n", svg, &g) || !Converts(svg) || g.texts.size() != 8) {
        std::cerr << "Mermaid quadrant points at the edges not drawn\n" << svg << std::endl;
        return false;
    }
    for (size_t a = 0; a < g.texts.size(); a++) {
        for (size_t b = a + 1; b < g.texts.size(); b++) {
            if (Overlap(g.texts[a], g.texts[b])) {
                std::cerr << "Mermaid quadrant texts overlap\n" << svg << std::endl;
                return false;
            }
        }
    }
    return true;
}

bool CheckQuadrantBounds() {
    using parse_limits_tests::Bounded;
    std::string svg;
    std::string source = "quadrantChart\n title Many\n";
    for (int k = 0; k < 1000; k++) {
        source += "point number " + std::to_string(k) + ": [0." + std::to_string(k % 10) + ", 0." + std::to_string(k / 100) + "] radius: 3\n";
    }
    if (!Bounded("Mermaid: a quadrant chart of 1,000 points", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "quadrantChart\n";
    for (int k = 0; k < 20000; k++) source += "p: [0.5, 0.5]\n";
    return Bounded("Mermaid: a quadrant chart of 20,000 points", 2.0, 64, [&]() { return !Draw(source, svg); });
}

bool CheckQuadrantGoldens() {
    const std::pair<const char*, const char*> goldens[] = {
        { kQuadrantProjects, "4c3533f8d9e34d86013fa0229e68a936f17249c56d777d363b7896983fb4e771" },
        { kQuadrantStyled, "72f5b7c942a248340355b2b78378026340c80f3c06a60eb26cd0e66c16376e53" },
    };
    bool ok = true;
    for (const auto& [source, sha256] : goldens) {
        std::string svg;
        if (!Draw(source, svg)) return false;
        const std::string digest = RayoMd::PdfSource::Sha256Hex(svg);
        if (digest != sha256) {
            std::cerr << "Mermaid quadrant golden changed: " << digest << " for\n" << source << std::endl;
            ok = false;
        }
    }
    return ok;
}

bool CheckQuadrants() {
    return CheckQuadrantSyntax() && CheckRefused(RefusedQuadrants()) && CheckQuadrantLayout() && CheckQuadrantBounds() &&
           CheckQuadrantGoldens();
}
