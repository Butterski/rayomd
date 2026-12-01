// SPDX-License-Identifier: Apache-2.0

// XY charts (docs/development/native_mermaid.md, XY charts): what each statement gives, what is
// refused, the layout's invariants, golden digests and the limits. Included by mermaid_tests.inc
// inside namespace mermaid_tests.

// README.md's chart (Performance, Against other tools).
constexpr const char* kReadmeXyChart =
    "%%{init: {\"themeVariables\": {\"xyChart\": {\"plotColorPalette\": \"#2ea44f\"}}}}%%\n"
    "xychart-beta\n"
    "    title \"tester.md without images, in ms (lower is better)\"\n"
    "    x-axis [\"RayoMD\", \"glu\", \"Qt 6\", \"Pandoc + Typst\", \"Pandoc + WeasyPrint\", \"md-to-pdf\", \"Pandoc + XeLaTeX\"]\n"
    "    y-axis \"Milliseconds\" 0 --> 2200\n"
    "    bar [1.3, 55, 71, 357, 987, 1821, 2147]\n";

constexpr const char* kMixedXyChart =
    "xychart\n title \"Orders and returns by quarter\"\n x-axis Quarter [Q1, Q2, Q3, Q4, \"Q1 next year\"]\n y-axis \"Units\"\n"
    " bar \"Orders\" [420, 515.5, 610, 580, 702]\n bar \"Returns\" [-35, -42, -60, -51, -48]\n line \"Net\" [385, 473.5, 550, 529, 654]\n";

bool CheckXyChartSyntax() {
    const std::vector<Accepted> cases = {
        { "README's chart", kReadmeXyChart,
          { ">tester.md without images, in ms (lower is better)<", ">Milliseconds<", ">RayoMD<", ">Pandoc +<", ">WeasyPrint<",
            ">2000<", ">0<", "fill=\"#9370db\"" } },
        { "bars and lines with names", kMixedXyChart, { ">Orders<", ">Returns<", ">Net<", ">-100<", ">Q1 next year<", ">Quarter<", "<path" } },
        { "horizontal", "xychart-beta horizontal\n title Reading\n x-axis [Alice, \"Bob B\"]\n y-axis Pages 0 --> 90\n bar [42, 66.5]\n",
          { ">Reading<", ">Bob B<", ">Pages<", ">90<" } },
        { "vertical, unquoted title words", "xychart-beta vertical\n title Plain words here\n bar [1, 2]\n", { ">Plain words here<" } },
        { "numbered without an x-axis", "xychart\n line [+1.3, .6, 2.4, -.34]\n", { ">1<", ">4<", ">-0.5<", ">2.5<" } },
        { "a number range", "xychart-beta\n x-axis \"Temperature\" -10 --> 35\n line [1, 2, 3]\n line [3, 2, 1]\n", { ">-10<", ">35<", ">Temperature<" } },
        { "a range without a title", "xychart-beta\n x-axis 0-->1\n y-axis -1 --> 1\n bar [0.5, -0.5]\n", { ">0.4<", ">-1.0<" } },
        { "a title alone", "xychart-beta\n x-axis Month\n y-axis Count\n bar [3, 4]\n", { ">Month<", ">Count<", ">2<" } },
        { "comments and accessibility", "xychart-beta\n %% a comment\n accTitle: Hidden\n accDescr: Also hidden\n bar [1]\n", { ">1<" } },
        { "one point of a line", "xychart-beta\n x-axis [only]\n line [5]\n", { "<circle", ">only<" } },
    };
    if (!CheckAccepted(cases)) return false;
    std::string svg;
    if (!Draw("xychart-beta\n accTitle: x\n line [1]\n", svg) || Contains(svg, ">x<")) return false;

    // README's bars: from the axis's 0, as tall as their values over the range.
    Geometry g;
    if (!Draw(kReadmeXyChart, svg, &g) || g.nodes.size() != 7 || g.clusters.size() != 1) return false;
    const Geometry::Box& plot = g.clusters[0];
    const double values[] = { 1.3, 55, 71, 357, 987, 1821, 2147 };
    for (size_t k = 0; k < 7; k++) {
        const Geometry::Box& bar = g.nodes[k];
        if (std::fabs(bar.y + bar.height - (plot.y + plot.height)) > 0.01 || std::fabs(bar.height - values[k] / 2200 * plot.height) > 0.01 ||
            (k > 0 && !(bar.x > g.nodes[k - 1].x + g.nodes[k - 1].width))) {
            std::cerr << "Mermaid xychart README bar " << k << " misplaced\n" << svg << std::endl;
            return false;
        }
    }
    // Without a range: from 0 where there are bars, from the data for lines alone.
    if (!Draw("xychart-beta\n bar [10, 20, 30]\n", svg, &g) || !Contains(svg, ">0<") || g.nodes.size() != 3 || !(g.nodes[0].height > 0)) {
        std::cerr << "Mermaid xychart bars do not start at 0\n" << svg << std::endl;
        return false;
    }
    if (!Draw("xychart-beta\n x-axis [a, b]\n line [10, 20]\n", svg) || Contains(svg, ">0<") || !Contains(svg, ">10<") || !Contains(svg, ">20<")) {
        std::cerr << "Mermaid xychart line range wrong\n" << svg << std::endl;
        return false;
    }
    // Two bar series side by side; on its side, categories go down and bars grow right.
    if (!Draw("xychart-beta\n x-axis [a, b]\n bar [1, 2]\n bar [3, 4]\n", svg, &g) || g.nodes.size() != 4 ||
        !(g.nodes[2].x >= g.nodes[0].x + g.nodes[0].width - 0.01) || !(g.nodes[1].x > g.nodes[2].x + g.nodes[2].width)) {
        std::cerr << "Mermaid xychart bars not side by side\n" << svg << std::endl;
        return false;
    }
    if (!Draw("xychart-beta horizontal\n x-axis [a, b]\n bar [1, 2]\n", svg, &g) || g.nodes.size() != 2 ||
        !(g.nodes[1].y > g.nodes[0].y + g.nodes[0].height) || std::fabs(g.nodes[1].width - 2 * g.nodes[0].width) > 0.01) {
        std::cerr << "Mermaid xychart horizontal bars wrong\n" << svg << std::endl;
        return false;
    }
    // Series colours in source order across bars and lines.
    TinyPdf::Internal::Mermaid::Palette palette = TinyPdf::Internal::Mermaid::kDefaultPalette;
    palette.series[0] = 0x111111;
    palette.series[1] = 0x222222;
    palette.series[2] = 0x333333;
    if (!DrawWith("xychart-beta\n bar [1, 2]\n line [2, 1]\n bar [3, 3]\n", palette, svg) || !Contains(svg, "fill=\"#111111\"") ||
        !Contains(svg, "stroke=\"#222222\"") || !Contains(svg, "fill=\"#333333\"")) {
        std::cerr << "Mermaid xychart series colours wrong\n" << svg << std::endl;
        return false;
    }
    return true;
}

std::vector<std::pair<const char*, std::string>> RefusedXyCharts() {
    std::string manySeries = "xychart-beta\n";
    for (int k = 0; k < 17; k++) manySeries += "line [1, 2]\n";
    std::string manyCategories = "xychart-beta\n x-axis [c0";
    for (int k = 1; k < 1001; k++) manyCategories += ", c" + std::to_string(k);
    manyCategories += "]\n line [1]\n";
    std::string manyNumbered = "xychart-beta\n bar [1";
    for (int k = 1; k < 1001; k++) manyNumbered += ", 1";
    manyNumbered += "]\n";
    std::string manyValues = "xychart-beta\n x-axis 0 --> 1\n";
    for (int s = 0; s < 11; s++) {
        manyValues += "line [0";
        for (int k = 1; k < 1000; k++) manyValues += ", 1";
        manyValues += "]\n";
    }
    return {
        { "no series", "xychart-beta\n title Empty\n x-axis [a, b]\n" },
        { "a series shorter than the categories", "xychart-beta\n x-axis [a, b, c]\n bar [1, 2]\n" },
        { "a series longer than the categories", "xychart-beta\n x-axis [a]\n bar [1, 2]\n" },
        { "series of different lengths", "xychart-beta\n line [1, 2]\n line [1, 2, 3]\n" },
        { "different lengths along a range", "xychart-beta\n x-axis 0 --> 10\n line [1, 2]\n bar [1]\n" },
        { "a word as a value", "xychart-beta\n bar [1, many]\n" },
        { "an exponent", "xychart-beta\n bar [1e5]\n" },
        { "a quoted value", "xychart-beta\n bar [\"1\"]\n" },
        { "a point label", "xychart-beta\n line [540 \"PaLM\", 65]\n" },
        { "thirteen digits", "xychart-beta\n bar [1234567890123]\n" },
        { "seven decimals", "xychart-beta\n bar [0.1234567]\n" },
        { "an empty list", "xychart-beta\n bar []\n" },
        { "an empty value", "xychart-beta\n bar [1,,2]\n" },
        { "an unclosed list", "xychart-beta\n bar [1, 2\n" },
        { "text after the list", "xychart-beta\n bar [1, 2] more\n" },
        { "an unclosed quote", "xychart-beta\n x-axis [\"a, b]\n bar [1]\n" },
        { "an equal range", "xychart-beta\n y-axis 5 --> 5\n bar [1]\n" },
        { "a reversed range", "xychart-beta\n x-axis 10 --> 1\n bar [1]\n" },
        { "half a range", "xychart-beta\n y-axis Count 0 -->\n bar [1]\n" },
        { "categories on the y-axis", "xychart-beta\n y-axis [a, b]\n bar [1, 2]\n" },
        { "an empty axis", "xychart-beta\n x-axis\n bar [1]\n" },
        { "a series without a list", "xychart-beta\n bar Sales\n" },
        { "an unknown statement", "xychart-beta\n area [1, 2]\n" },
        { "an unknown header option", "xychart-beta sideways\n bar [1]\n" },
        { "17 series", manySeries },
        { "1,001 categories", manyCategories },
        { "1,001 values numbered without an x-axis", manyNumbered },
        { "10,001 values", manyValues },
    };
}

bool CheckXyChartLayout() {
    std::string many = "xychart-beta\n x-axis [";
    for (int k = 0; k < 40; k++) many += std::string(k ? ", " : "") + "\"category " + std::to_string(k) + "\"";
    many += "]\n bar [";
    for (int k = 0; k < 40; k++) many += std::string(k ? ", " : "") + std::to_string(k * 7 % 13);
    many += "]\n";
    const std::pair<const char*, std::string> cases[] = {
        { "README's chart", kReadmeXyChart },
        { "bars and lines with names", kMixedXyChart },
        { "horizontal with long labels", "xychart-beta horizontal\n title Reading speed\n x-axis \"Reader\" [Alice, \"Bob the builder\", Carol,"
                                         " \"Dan with a very long name that wraps\"]\n y-axis \"Pages per hour\" 0 --> 90\n bar [42, 66.5, 31, 87]\n"
                                         " line [40, 60, 35, 80]\n" },
        { "a number range with bars", "xychart-beta\n x-axis \"Year\" 2000 --> 2030\n bar \"a\" [1, 5, 3, 9]\n bar \"b\" [2, 2, 2, 2]\n" },
        { "values past a given range", "xychart-beta horizontal\n y-axis 10 --> 20\n bar [5, 15, 25]\n line [0, 30, 12]\n" },
        { "forty categories", many },
    };
    for (const auto& [name, source] : cases) {
        if (!CheckInvariants(name, source)) return false;
        // Bars stay inside the plot.
        Geometry g;
        std::string svg;
        Draw(source, svg, &g);
        for (const Geometry::Box& bar : g.nodes) {
            if (!Within(bar, g.clusters[0])) {
                std::cerr << "Mermaid xychart bar outside the plot: " << name << std::endl;
                return false;
            }
        }
    }
    return true;
}

bool CheckXyChartBounds() {
    using parse_limits_tests::Bounded;
    std::string svg;
    std::string source = "xychart-beta\n x-axis [";
    for (int k = 0; k < 1000; k++) source += std::string(k ? ", " : "") + "\"" + std::string(40, 'w') + " " + std::to_string(k) + "\"";
    source += "]\n bar [";
    for (int k = 0; k < 1000; k++) source += std::string(k ? ", " : "") + std::to_string(k);
    source += "]\n";
    if (!Bounded("Mermaid: an XY chart of 1,000 long categories", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "xychart-beta\n x-axis 0 --> 1\n";
    for (int s = 0; s < 10; s++) {
        source += "line [0";
        for (int k = 1; k < 1000; k++) source += ", " + std::to_string((k * 37 + s) % 101) + ".5";
        source += "]\n";
    }
    if (!Bounded("Mermaid: an XY chart of 10,000 values", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "xychart-beta\n bar [";
    for (int k = 0; k < 20000; k++) source += k ? ",1" : "1";
    source += "]\n";
    if (!Bounded("Mermaid: an XY chart of 20,000 values", 2.0, 64, [&]() { return !Draw(source, svg); })) return false;
    source = "xychart-beta\n bar [1";
    for (int k = 1; k < 1000; k++) source += ", " + std::to_string(k % 17);
    source += "]\n";
    if (!Bounded("Mermaid: an XY chart of 1,000 values numbered", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "xychart-beta\n x-axis [\"" + std::string(2000, 'x') + "\", \"" + std::string(1000, 'y') + " " + std::string(1000, 'z') + "\"]\n bar [1, 2]\n";
    if (!Bounded("Mermaid: XY chart labels of 2,000 bytes", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "xychart-beta\n y-axis -999999999999 --> 999999999999\n x-axis -0.000001 --> 0.000001\n line [-999999999999, 999999999999]\n";
    return Bounded("Mermaid: XY chart ranges at their limits", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); });
}

bool CheckXyChartGoldens() {
    const std::pair<const char*, const char*> goldens[] = {
        { kReadmeXyChart, "6ea0a1d38662264c42820e50b4017551802d3a8cfdf2b063311bd90a5107b6ce" },
        { kMixedXyChart, "fe242ae932732043d2002177b98e7e5bf41661b333b23c1a62d502b00790f0bb" },
    };
    bool ok = true;
    for (const auto& [source, sha256] : goldens) {
        std::string svg;
        if (!Draw(source, svg)) return false;
        const std::string digest = RayoMd::PdfSource::Sha256Hex(svg);
        if (digest != sha256) {
            std::cerr << "Mermaid xychart golden changed: " << digest << " for\n" << source << std::endl;
            ok = false;
        }
    }
    return ok;
}

bool CheckXyCharts() {
    return CheckXyChartSyntax() && CheckRefused(RefusedXyCharts()) && CheckXyChartLayout() && CheckXyChartBounds() &&
           CheckXyChartGoldens();
}
