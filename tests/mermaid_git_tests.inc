// SPDX-License-Identifier: Apache-2.0

// Git graphs (docs/development/native_mermaid.md, "Git graphs"): the syntax, what is refused, the
// layout's invariants, golden digests and the limits. Included by mermaid_tests.inc inside
// namespace mermaid_tests.

bool CheckGitSyntax() {
    const std::vector<Accepted> cases = {
        { "commits", "gitGraph\n commit\n commit id: \"two\"\n", { ">main<", ">two<", "<circle" } },
        { "gitGraph:", "gitGraph:\n commit\n", { ">main<" } },
        { "LR", "gitGraph LR:\n commit\n", { ">main<" } },
        { "TB", "gitGraph TB:\n commit\n", { ">main<" } },
        { "BT", "gitGraph BT :\n commit\n", { ">main<" } },
        { "options in any order",
          "gitGraph\n commit tag: \"v1\" id: \"a\" type: HIGHLIGHT\n commit type:REVERSE id:'b'\n commit id: \"c\" tag: \"t1\" tag: \"t2\"\n"
          " commit type: NORMAL\n",
          { ">v1<", ">a<", ">b<", ">t1<", ">t2<", "width=\"20\" height=\"20\"", "stroke-width=\"3\"" } },
        { "branches",
          "gitGraph\n commit\n branch develop order: 2\n commit\n branch \"release 1.0\"\n commit\n checkout main\n branch fix-1.x/y_z\n"
          " commit\n switch develop\n commit\n",
          { ">develop<", ">release 1.0<", ">fix-1.x/y_z<" } },
        { "merges",
          "gitGraph\n commit id: \"a\"\n branch b\n commit id: \"b1\"\n checkout main\n commit\n merge b id: \"m\" tag: \"v1\" type: REVERSE\n"
          " checkout b\n commit\n checkout main\n merge b\n",
          { ">m<", ">v1<", " r=\"6\"" } },
        { "cherry-picks",
          "gitGraph\n commit id: \"a\"\n branch b\n commit id: \"pick\"\n commit id: \"more\"\n checkout main\n commit\n"
          " cherry-pick id: \"pick\"\n merge b id: \"m\"\n branch c\n commit\n cherry-pick id: \"m\" parent: \"more\"\n"
          " cherry-pick id: \"pick\" tag: \"own\"\n cherry-pick id: \"a\" tag: \"\"\n",
          { ">cherry-pick:pick<", ">cherry-pick:m|parent:more<", ">own<", " r=\"2.75\"" } },
        { "comments and accessibility",
          "%%{init: { 'gitGraph': {'mainBranchName': 'trunk'}}}%%\ngitGraph\n accTitle: x\n accDescr: y\n accDescr {\n two\n lines }\n"
          " commit %% trailing\n %% a line\n commit id: \"x\" %% after\n",
          { ">x<", ">main<" } },
        { "front matter", "---\ntitle: G\n---\ngitGraph\n commit\n", { ">main<" } },
    };
    if (!CheckAccepted(cases)) return false;

    // Commits in source order along the lanes, lanes across: LR, TB, BT.
    const struct {
        const char* header;
        int axis;   // 0: commits go along x
        int sign;
    } directions[] = { { "gitGraph", 0, 1 }, { "gitGraph LR:", 0, 1 }, { "gitGraph TB:", 1, 1 }, { "gitGraph BT:", 1, -1 } };
    std::string svg;
    Geometry g;
    for (const auto& item : directions) {
        const std::string source = std::string(item.header) + "\n commit\n branch b\n commit\n checkout main\n commit\n merge b\n";
        if (!Draw(source, svg, &g) || g.nodes.size() != 4 || g.ends.size() != 8) return false;
        for (size_t k = 1; k < 4; k++) {
            const double step = item.axis == 0 ? g.nodes[k].x - g.nodes[k - 1].x : g.nodes[k].y - g.nodes[k - 1].y;
            if (step * item.sign < 50.0 - 0.01) {
                std::cerr << "Mermaid git commits out of order: " << item.header << std::endl;
                return false;
            }
        }
        const double across = item.axis == 0 ? g.nodes[1].y - g.nodes[0].y : g.nodes[1].x - g.nodes[0].x;
        const double same = item.axis == 0 ? g.nodes[2].y - g.nodes[0].y : g.nodes[2].x - g.nodes[0].x;
        if (across < 50.0 - 0.01 || std::fabs(same) > 0.01) {
            std::cerr << "Mermaid git lanes misplaced: " << item.header << std::endl;
            return false;
        }
    }
    // Lanes: main, then by order, branches of one order as made; colours by lane.
    if (!Draw("gitGraph\n commit\n branch z order: 2\n commit\n checkout main\n branch y order: 1\n commit\n checkout main\n branch x\n commit\n",
              svg, &g) || g.nodes.size() != 4 || !(g.nodes[0].y < g.nodes[3].y && g.nodes[3].y < g.nodes[2].y && g.nodes[2].y < g.nodes[1].y) ||
        !Contains(svg, "fill=\"#ffffff\">main<") || Count(svg, "fill=\"#aaaa33\"") != 2) {
        std::cerr << "Mermaid git lane order or colours wrong\n" << svg << std::endl;
        return false;
    }
    // Ids where the source gives them, none of Mermaid's random ones; merge links in the merged
    // branch's colour.
    if (!Draw("gitGraph\n commit\n commit id: \"x\"\n branch b\n commit\n checkout main\n commit\n merge b\n", svg, &g) ||
        Count(svg, "fill=\"#666666\"") != 1 || Count(svg, "stroke=\"#aaaa33\" stroke-width=\"4\"") != 2) {
        std::cerr << "Mermaid git ids or link colours wrong\n" << svg << std::endl;
        return false;
    }
    return true;
}

std::vector<std::pair<const char*, std::string>> RefusedGitGraphs() {
    std::string commits = "gitGraph\n";
    for (int k = 0; k < 2001; k++) commits += "commit\n";
    std::string branches = "gitGraph\n commit\n";
    for (int k = 0; k < 64; k++) branches += "branch b" + std::to_string(k) + "\n";
    return {
        { "a header alone", "gitGraph\n" },
        { "branches only", "gitGraph\n branch b\n" },
        { "RL", "gitGraph RL:\n commit\n" },
        { "a direction without a colon", "gitGraph LR\n commit\n" },
        { "text after the header", "gitGraph x\n commit\n" },
        { "a title", "gitGraph\n title T\n commit\n" },
        { "a message", "gitGraph\n commit msg: \"x\"\n" },
        { "a bare message", "gitGraph\n commit \"x\"\n" },
        { "an unknown type", "gitGraph\n commit type: MERGE\n" },
        { "an option without a value", "gitGraph\n commit id:\n" },
        { "an unknown statement", "gitGraph\n commit\n rebase main\n" },
        { "a semicolon", "gitGraph\n commit; commit\n" },
        { "checking out an unknown branch", "gitGraph\n commit\n checkout dev\n" },
        { "a branch made twice", "gitGraph\n commit\n branch b\n branch b\n" },
        { "main made again", "gitGraph\n commit\n branch main\n" },
        { "merging a branch into itself", "gitGraph\n commit\n merge main\n" },
        { "merging an unknown branch", "gitGraph\n commit\n merge dev\n" },
        { "merging the same head", "gitGraph\n commit\n branch b\n checkout main\n merge b\n" },
        { "merging the branch made from", "gitGraph\n commit\n branch b\n merge main\n" },
        { "merging a branch left at an older commit", "gitGraph\n commit\n branch b\n checkout main\n commit\n merge b\n" },
        { "merging a branch without commits", "gitGraph\n branch b\n checkout main\n commit\n merge b\n" },
        { "merging into a branch without commits", "gitGraph\n branch b\n commit\n checkout main\n merge b\n" },
        { "a duplicate id", "gitGraph\n commit id: \"a\"\n commit id: \"a\"\n" },
        { "a merge id taken", "gitGraph\n commit id: \"a\"\n branch b\n commit\n checkout main\n merge b id: \"a\"\n" },
        { "cherry-picking an unknown commit", "gitGraph\n commit\n branch b\n commit\n cherry-pick id: \"x\"\n" },
        { "cherry-picking without an id", "gitGraph\n commit\n branch b\n commit\n cherry-pick\n" },
        { "cherry-picking from the current branch", "gitGraph\n commit id: \"a\"\n commit\n cherry-pick id: \"a\"\n" },
        { "cherry-picking a merge without a parent",
          "gitGraph\n commit id: \"a\"\n branch b\n commit id: \"b1\"\n checkout main\n merge b id: \"m\"\n checkout b\n cherry-pick id: \"m\"\n" },
        { "cherry-picking with a parent that is not one",
          "gitGraph\n commit id: \"a\"\n branch b\n commit id: \"b1\"\n checkout main\n merge b id: \"m\"\n checkout b\n"
          " cherry-pick id: \"m\" parent: \"zz\"\n" },
        { "cherry-picking onto a branch without commits", "gitGraph\n branch b\n commit id: \"x\"\n checkout main\n cherry-pick id: \"x\"\n" },
        { "a type on a cherry-pick", "gitGraph\n commit id: \"a\"\n branch b\n commit\n cherry-pick id: \"a\" type: REVERSE\n" },
        { "an unclosed string", "gitGraph\n commit id: \"a\n" },
        { "an escape in a string", "gitGraph\n commit id: \"a\\\"b\"\n" },
        { "a name ending in a slash", "gitGraph\n commit\n branch feature/\n" },
        { "a zero-padded order", "gitGraph\n commit\n branch b order: 01\n" },
        { "a word for an order", "gitGraph\n commit\n branch b order: x\n" },
        { "an id past 2,048 bytes", "gitGraph\n commit id: \"" + std::string(2049, 'x') + "\"\n" },
        { "2,001 commits", commits },
        { "65 branches", branches },
    };
}

const char* const kGitExample =
    "gitGraph\n  commit id: \"init\"\n  commit\n  branch develop\n  checkout develop\n  commit id: \"feat-a\" tag: \"alpha\"\n  commit\n"
    "  checkout main\n  commit type: HIGHLIGHT\n  branch hotfix order: 3\n  commit type: REVERSE id: \"revert\"\n  checkout main\n"
    "  merge hotfix tag: \"v1.0.1\"\n  checkout develop\n  merge main\n  branch feature/x\n  commit id: \"x1\"\n  checkout develop\n"
    "  commit\n  merge feature/x id: \"mx\" tag: \"v2\" tag: \"beta\"\n  checkout main\n  cherry-pick id: \"x1\"\n  merge develop tag: \"v2.0\"\n";

bool CheckGitLayout() {
    const std::string example = kGitExample;
    const std::string tb = "gitGraph TB:" + example.substr(8), bt = "gitGraph BT:" + example.substr(8);
    // A cherry-pick with commits on both lanes between: along the channel between the lanes.
    const char* channel = "gitGraph\n commit id: \"a\"\n branch dev\n commit id: \"d1\"\n checkout main\n commit id: \"m1\"\n"
                          " checkout dev\n commit id: \"d2\"\n checkout main\n cherry-pick id: \"d1\"\n";
    const std::string tall = "gitGraph\n commit id: \"first<br>second line\" tag: \"one<br>two\" tag: \"a much longer tag\"\n"
                             " commit id: \"a rather long commit id\"\n branch b order: 1\n commit id: \"x\" tag: \"wide tag on b\"\n"
                             " checkout main\n commit tag: \"t\"\n";
    const std::pair<const char*, std::string> cases[] = {
        { "the example LR", example }, { "the example TB", tb }, { "the example BT", bt },
        { "a channel", channel },      { "a channel TB", "gitGraph TB:" + std::string(channel).substr(8) },
        { "tall labels", tall },       { "tall labels TB", "gitGraph TB:" + tall.substr(8) },
    };
    for (const auto& [name, source] : cases) {
        if (!CheckInvariants(name, source)) return false;
    }
    std::string svg;
    Geometry g;
    // The channel route: three straight runs and two turns, between the two lanes.
    if (!Draw(channel, svg, &g) || g.ends.size() != 10 || std::fabs(g.ends[8].x - g.nodes[1].x - 10.0) > 0.01 ||
        std::fabs(g.ends[9].y - g.nodes[4].y - 20.0) > 0.01) {
        std::cerr << "Mermaid git cherry-pick not routed between the lanes\n" << svg << std::endl;
        return false;
    }
    return true;
}

bool CheckGitGoldens() {
    const struct {
        std::string source;
        const char* sha256;
    } goldens[] = {
        { kGitExample, "f96287744cfbef0ff493e6b0d68f389836de3c53c9a6ef594e4b4259768ff81f" },
        { "gitGraph TB:\n commit id: \"a\"\n branch b\n commit tag: \"v1\"\n checkout main\n merge b\n", "be903e303f13f55be458855c074c2e0f3eeadd210ceb75502c6c91210ceabce1" },
    };
    bool ok = true;
    for (const auto& golden : goldens) {
        std::string svg;
        if (!Draw(golden.source, svg)) return false;
        const std::string digest = RayoMd::PdfSource::Sha256Hex(svg);
        if (digest != golden.sha256) {
            std::cerr << "Mermaid git graph golden changed: " << digest << " for\n" << golden.source << std::endl;
            ok = false;
        }
    }
    return ok;
}

bool CheckGitBounds() {
    using parse_limits_tests::Bounded;
    std::string svg;
    // 2,000 commits over 64 branches, merges among them.
    std::string source = "gitGraph\n commit\n";
    for (int k = 1; k < 64; k++) source += " branch b" + std::to_string(k) + "\n commit\n";
    int commits = 64;
    uint32_t state = 3;
    auto name = [](uint32_t k) { return k == 0 ? std::string("main") : "b" + std::to_string(k); };
    while (commits < 2000) {
        state = state * 1103515245u + 12345u;
        const uint32_t branch = (state >> 8) % 64;
        source += " checkout " + name(branch) + "\n commit\n";
        commits++;
        state = state * 1103515245u + 12345u;
        const uint32_t other = (state >> 8) % 64;
        if (commits < 2000 && other != branch && (state >> 20) % 4 == 0) {
            source += " merge " + name(other) + "\n";
            commits++;
        }
    }
    if (!Bounded("Mermaid: 2,000 commits over 64 branches", 2.0, 128, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    for (const char* header : { "gitGraph TB:\n", "gitGraph BT:\n" }) {
        const std::string turned = header + source.substr(9);
        if (!Bounded("Mermaid: 2,000 commits going down", 2.0, 128, [&]() { return Draw(turned, svg) && Converts(svg); })) return false;
    }
    source = "gitGraph\n";
    for (int k = 0; k < 10000; k++) source += " commit\n";
    if (!Bounded("Mermaid: 10,000 commits", 2.0, 64, [&]() { return !Draw(source, svg); })) return false;
    source = "gitGraph\n";
    for (int k = 0; k < 40; k++) source += " commit id: \"" + std::to_string(k) + std::string(2000, 'x') + "\" tag: \"" + std::string(500, 't') + "\"\n";
    if (!Bounded("Mermaid: long ids and tags", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "gitGraph\n commit";
    for (int k = 0; k < 5000; k++) source += " tag: \"t\"";
    source += "\n";
    if (!Bounded("Mermaid: 5,000 tags on a commit", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "gitGraph\n commit id: \"" + std::string(120 << 10, 'x') + "\n";
    return Bounded("Mermaid: an unterminated git string", 2.0, 64, [&]() { return !Draw(source, svg); });
}

bool CheckGitGraphs() {
    return CheckGitSyntax() && CheckRefused(RefusedGitGraphs()) && CheckGitLayout() && CheckGitGoldens() && CheckGitBounds();
}
