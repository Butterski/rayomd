// SPDX-License-Identifier: Apache-2.0

// User journeys (docs/development/native_mermaid.md, User journeys): what each statement gives,
// what is refused, the layout's invariants, golden digests and the limits. Included by
// mermaid_tests.inc inside namespace mermaid_tests.

constexpr const char* kJourneyCommute =
    "journey\n title A morning commute\n section Leave home\n Wake up: 2: Me\n Make coffee: 5: Me, Partner\n Find the keys: 1: Me\n"
    " section Travel\n Catch the bus: 3: Me\n Arrive at work: 4: Me, Colleague\n";

constexpr const char* kJourneyShop =
    "journey\n title Checkout\n section Browse\n Find a product: 4: Shopper\n"
    " Read the reviews of other shoppers before deciding: 3: Shopper, Friend\n section Pay\n Enter card details: 2: Shopper\n"
    " Confirmation email: 4: Shopper, Shop\n";

bool CheckJourneySyntax() {
    const std::vector<Accepted> cases = {
        { "a full journey", kJourneyCommute,
          { ">A morning commute<", ">Leave home<", ">Travel<", ">Make coffee<", ">Arrive at work<", ">Me<", ">Partner<", ">Colleague<",
            "<circle", "<polygon" } },
        { "wrapped tasks", kJourneyShop, { ">Read the<", ">reviews of<", ">before deciding<", ">Shop<" } },
        { "tasks without actors or sections", "journey\n a: 3\n b: 4\n", { ">a<", ">b<" } },
        { "read past", "journey\n %% a comment\n # another\n accTitle: Hidden\n accDescr: Also hidden\n a: 2: x\n", { ">a<", ">x<" } },
    };
    if (!CheckAccepted(cases)) return false;
    std::string svg;
    Geometry g;
    // A column a task, left to right: its box, then its face, as high as its score is good.
    if (!Draw("journey\n section s\n a: 5\n b: 1\n c: 3\n", svg, &g) || g.nodes.size() != 6 || g.clusters.size() != 1) {
        std::cerr << "Mermaid journey not drawn\n" << svg << std::endl;
        return false;
    }
    const auto& n = g.nodes;
    if (!(n[0].y == n[2].y && n[2].x > n[0].x + n[0].width && n[4].x > n[2].x + n[2].width && n[1].y > n[0].y + n[0].height &&
          n[3].y == n[1].y + 4 * 30 && n[5].y == n[1].y + 2 * 30 && n[1].x + n[1].width / 2 == n[0].x + n[0].width / 2 &&
          g.clusters[0].x == n[0].x && g.clusters[0].x + g.clusters[0].width == n[4].x + n[4].width)) {
        std::cerr << "Mermaid journey misplaced\n" << svg << std::endl;
        return false;
    }
    // Faces: a smile above 3 (a mouth curving down), a straight mouth at 3, a frown below.
    if (!Draw("journey\n a: 4\n", svg) || Count(svg, " C") != 1 || !Draw("journey\n a: 3\n", svg) || Count(svg, " C") != 0 ||
        !Draw("journey\n a: 2\n", svg) || Count(svg, " C") != 1) {
        std::cerr << "Mermaid journey faces wrong\n" << svg << std::endl;
        return false;
    }
    // Colours: a series colour a section, its tasks lighter, the actors in the colours after the
    // sections'.
    TinyPdf::Internal::Mermaid::Palette palette = TinyPdf::Internal::Mermaid::kDefaultPalette;
    palette.series[0] = 0x101010;
    palette.series[1] = 0x202020;
    palette.series[2] = 0x303030;
    if (!DrawWith("journey\n section s\n a: 5: me\n section t\n b: 4: you, me\n", palette, svg) || !Contains(svg, "fill=\"#101010\"") ||
        !Contains(svg, "fill=\"#888888\"") || Count(svg, "fill=\"#303030\"") != 3 || Count(svg, "fill=\"#202020\"") != 1) {
        std::cerr << "Mermaid journey colours wrong\n" << svg << std::endl;
        return false;
    }
    return true;
}

std::vector<std::pair<const char*, std::string>> RefusedJourneys() {
    std::string tasks = "journey\n";
    for (int k = 0; k < 1001; k++) tasks += "t" + std::to_string(k) + ": 3\n";
    std::string actors = "journey\n a: 3: a0";
    for (int k = 1; k < 65; k++) actors += ", a" + std::to_string(k);
    actors += "\n";
    return {
        { "a header alone", "journey\n" },
        { "a title alone", "journey\n title Nothing\n" },
        { "text after the header", "journey LR\n a: 5\n" },
        { "a score of 0", "journey\n a: 0: me\n" },
        { "a score of 6", "journey\n a: 6\n" },
        { "a score with a fraction", "journey\n a: 4.5\n" },
        { "no score", "journey\n a\n" },
        { "an empty score", "journey\n a: : me\n" },
        { "an empty actor", "journey\n a: 5: me,\n" },
        { "a colon among the actors", "journey\n a: 5: me: you\n" },
        { "a hash in a task", "journey\n C# work: 5\n" },
        { "a section without a name", "journey\n section\n a: 5\n" },
        { "a colon in a section", "journey\n section a: b\n c: 5\n" },
        { "tasks before the first section", "journey\n a: 5\n section s\n b: 4\n" },
        { "a multi-line accDescr", "journey\n accDescr {\n x\n }\n a: 5\n" },
        { "a label past 2,048 bytes", "journey\n " + std::string(2049, 'x') + ": 3\n" },
        { "1,001 tasks", tasks },
        { "65 actors", actors },
    };
}

bool CheckJourneyLayout() {
    std::string many = "journey\n title A long journey\n";
    for (int k = 0; k < 12; k++) {
        if (k % 4 == 0) many += "section Part " + std::to_string(k / 4) + " of the way, told at length here\n";
        many += "Step " + std::to_string(k) + " with a few words to wrap: " + std::to_string(k % 5 + 1) + ": Walker";
        if (k % 3 == 0) many += ", Guide";
        many += "\n";
    }
    const std::pair<const char*, std::string> cases[] = {
        { "a full journey", kJourneyCommute },
        { "wrapped tasks", kJourneyShop },
        { "twelve steps", many },
    };
    for (const auto& [name, source] : cases) {
        if (!CheckInvariants(name, source)) return false;
    }
    return true;
}

bool CheckJourneyBounds() {
    using parse_limits_tests::Bounded;
    std::string svg;
    std::string source = "journey\n";
    for (int k = 0; k < 1000; k++) {
        if (k % 50 == 0) source += "section Section " + std::to_string(k / 50) + "\n";
        source += "task number " + std::to_string(k) + ": " + std::to_string(k % 5 + 1) + ": a" + std::to_string(k % 63) + ", b\n";
    }
    if (!Bounded("Mermaid: a journey of 1,000 tasks", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "journey\n";
    for (int k = 0; k < 20000; k++) source += "t: 3\n";
    return Bounded("Mermaid: a journey of 20,000 tasks", 2.0, 64, [&]() { return !Draw(source, svg); });
}

bool CheckJourneyGoldens() {
    const std::pair<const char*, const char*> goldens[] = {
        { kJourneyCommute, "6381a1b97b8e18d2de1da26c494c3b0943a2a13578f1f02ac0d8fc01442e6d2d" },
        { kJourneyShop, "c3308f3756ab7f851aef96fff90f16197a3f7910ddc8676b5d79cf22493fa16b" },
    };
    bool ok = true;
    for (const auto& [source, sha256] : goldens) {
        std::string svg;
        if (!Draw(source, svg)) return false;
        const std::string digest = RayoMd::PdfSource::Sha256Hex(svg);
        if (digest != sha256) {
            std::cerr << "Mermaid journey golden changed: " << digest << " for\n" << source << std::endl;
            ok = false;
        }
    }
    return ok;
}

bool CheckJourneys() {
    return CheckJourneySyntax() && CheckRefused(RefusedJourneys()) && CheckJourneyLayout() && CheckJourneyBounds() &&
           CheckJourneyGoldens();
}
