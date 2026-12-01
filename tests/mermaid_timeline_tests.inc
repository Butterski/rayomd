// SPDX-License-Identifier: Apache-2.0

// Timelines (docs/development/native_mermaid.md, Timelines): what each statement gives, what is
// refused, the layout's invariants, golden digests and the limits. Included by
// mermaid_tests.inc inside namespace mermaid_tests.

constexpr const char* kTimelineTown =
    "timeline\n title History of a small town\n 1850 : Founded by the river\n 1872 : Railway station : First school\n"
    " 1901 : Town hall built\n : Electric light on the main street\n : Fire brigade\n 1950 : New bridge\n 2001\n";

constexpr const char* kTimelineProduct =
    "timeline\n title Product history\n section Early days<br>(garage)\n 2019 Q1 : Idea : Prototype made of cardboard and tape\n"
    " 2019 Q3 : First customer\n section Growth\n 2020 : Ten people : An office downtown, near the station: crowded\n"
    " 2021 : A second product line with a rather long name that wraps\n : Funding\n section Today\n"
    " 2024 : Supercalifragilisticexpialidocious-sized-word\n";

bool CheckTimelineSyntax() {
    const std::vector<Accepted> cases = {
        { "periods and events", kTimelineTown, { ">History of a small town<", ">1850<", ">First school<", ">Fire brigade<", ">2001<", "<polygon" } },
        { "sections", kTimelineProduct, { ">Early days<", ">(garage)<", ">Growth<", ">crowded<", ">An office<" } },
        { "LR, comments, read past", "timeline LR\n %% a comment\n # another\n accTitle: Hidden\n accDescr: Also hidden\n 2020 : x\n",
          { ">2020<", ">x<" } },
        { "a colon inside an event", "timeline\n Monday : At 10:30\n", { ">At 10:30<" } },
        { "a period alone", "timeline\n Someday\n", { ">Someday<" } },
        { "an empty section", "timeline\n section Nothing\n section Something\n 2020 : x\n", { ">Something<" } },
    };
    if (!CheckAccepted(cases)) return false;
    std::string svg;
    Geometry g;
    if (!Draw("timeline\n section Nothing\n section Something\n 2020 : x\n", svg) || Contains(svg, ">Nothing<")) return false;
    // A column a period, its events stacked under it in order; boxes in source order.
    if (!Draw("timeline\n a : one : two\n b\n : three\n", svg, &g) || g.nodes.size() != 5) return false;
    const auto& n = g.nodes;
    if (!(n[1].y > n[0].y + n[0].height && n[2].y > n[1].y + n[1].height && n[1].x == n[0].x && n[2].x == n[0].x &&
          n[3].x > n[0].x + n[0].width && n[4].x == n[3].x && n[4].y == n[1].y && n[3].y == n[0].y)) {
        std::cerr << "Mermaid timeline boxes misplaced\n" << svg << std::endl;
        return false;
    }
    // Text wraps into the column; a longer word widens its column alone.
    if (!Draw("timeline\n a : one two three four five six seven eight nine ten\n b : " + std::string(40, 'w') + "\n c\n", svg, &g) ||
        g.nodes.size() != 5 || g.nodes[0].width != 150 || !(g.nodes[1].height > 40) || !(g.nodes[3].width > 150) || g.nodes[4].width != 150) {
        std::cerr << "Mermaid timeline wrapping wrong\n" << svg << std::endl;
        return false;
    }
    // Colours: a series colour a period without sections, a section's for its periods with
    // them; events lighter.
    TinyPdf::Internal::Mermaid::Palette palette = TinyPdf::Internal::Mermaid::kDefaultPalette;
    palette.series[0] = 0x101010;
    palette.series[1] = 0x202020;
    palette.series[2] = 0x303030;
    if (!DrawWith("timeline\n a : x\n b\n c\n", palette, svg) || !Contains(svg, "fill=\"#101010\"") || !Contains(svg, "fill=\"#202020\"") ||
        !Contains(svg, "fill=\"#303030\"") || !Contains(svg, "fill=\"#9f9f9f\"")) {
        std::cerr << "Mermaid timeline colours wrong\n" << svg << std::endl;
        return false;
    }
    if (!DrawWith("timeline\n section s\n a\n b\n section t\n c\n", palette, svg) || Count(svg, "fill=\"#101010\"") != 3 ||
        Count(svg, "fill=\"#202020\"") != 2 || Contains(svg, "fill=\"#303030\"")) {
        std::cerr << "Mermaid timeline section colours wrong\n" << svg << std::endl;
        return false;
    }
    return true;
}

std::vector<std::pair<const char*, std::string>> RefusedTimelines() {
    std::string periods = "timeline\n";
    for (int k = 0; k < 257; k++) periods += "p" + std::to_string(k) + "\n";
    std::string events = "timeline\n p";
    for (int k = 0; k < 2001; k++) events += " : e";
    events += "\n";
    return {
        { "a header alone", "timeline\n" },
        { "a title alone", "timeline\n title Nothing\n" },
        { "top down", "timeline TD\n 2020 : x\n" },
        { "an unknown direction", "timeline XY\n 2020 : x\n" },
        { "an event before any period", "timeline\n : x\n 2020 : y\n" },
        { "an event before any period in a section", "timeline\n section s\n : x\n" },
        { "an empty event", "timeline\n 2020 :\n" },
        { "an empty event between", "timeline\n 2020 : a :  : b\n" },
        { "a colon without a blank", "timeline\n 2020 :x\n" },
        { "a hash in a period", "timeline\n C# : a language\n" },
        { "a colon in a section", "timeline\n section a: b\n 2020 : x\n" },
        { "a section without a name", "timeline\n section\n 2020 : x\n" },
        { "periods before the first section", "timeline\n 2019 : x\n section s\n 2020 : y\n" },
        { "a multi-line accDescr", "timeline\n    accDescr {\n    x\n    }\n    2001 : a\n" },
        { "a label past 2,048 bytes", "timeline\n " + std::string(2049, 'x') + "\n" },
        { "257 periods", periods },
        { "2,001 events", events },
    };
}

bool CheckTimelineLayout() {
    std::string many = "timeline\n";
    for (int k = 0; k < 12; k++) {
        if (k % 4 == 0) many += "section Part " + std::to_string(k / 4) + " of the long story told here\n";
        many += "Year " + std::to_string(2000 + k) + " : " + std::string(static_cast<size_t>(k + 1), 'e') + " event with words";
        for (int e = 0; e < k % 3; e++) many += " : another event<br>on two lines";
        many += "\n";
    }
    const std::pair<const char*, std::string> cases[] = {
        { "periods and events", kTimelineTown },
        { "sections", kTimelineProduct },
        { "twelve periods", many },
    };
    for (const auto& [name, source] : cases) {
        if (!CheckInvariants(name, source)) return false;
    }
    return true;
}

bool CheckTimelineBounds() {
    using parse_limits_tests::Bounded;
    std::string svg;
    std::string source = "timeline\n p";
    for (int k = 0; k < 2000; k++) source += " : event number " + std::to_string(k);
    source += "\n";
    if (!Bounded("Mermaid: a timeline of 2,000 events", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "timeline\n";
    for (int k = 0; k < 256; k++) source += "section " + std::string(150, 's') + "\n" + std::string(200, 'p') + " : " + std::string(100, 'e') + "\n";
    if (!Bounded("Mermaid: a timeline of 256 long periods", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "timeline\n p";
    for (int k = 0; k < 20000; k++) source += " : e";
    source += "\n";
    return Bounded("Mermaid: a timeline of 20,000 events", 2.0, 64, [&]() { return !Draw(source, svg); });
}

bool CheckTimelineGoldens() {
    const std::pair<const char*, const char*> goldens[] = {
        { kTimelineTown, "eae4e051ca311a6fd5907c261fac6095e3670600b0861e165a867ca78ca82f3b" },
        { kTimelineProduct, "1bfb454e3e51caae591299e9a8ed8e67839f7ae4f5826b90b91ec2fdfd4441e9" },
    };
    bool ok = true;
    for (const auto& [source, sha256] : goldens) {
        std::string svg;
        if (!Draw(source, svg)) return false;
        const std::string digest = RayoMd::PdfSource::Sha256Hex(svg);
        if (digest != sha256) {
            std::cerr << "Mermaid timeline golden changed: " << digest << " for\n" << source << std::endl;
            ok = false;
        }
    }
    return ok;
}

bool CheckTimelines() {
    return CheckTimelineSyntax() && CheckRefused(RefusedTimelines()) && CheckTimelineLayout() && CheckTimelineBounds() &&
           CheckTimelineGoldens();
}
