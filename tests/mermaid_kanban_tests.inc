// SPDX-License-Identifier: Apache-2.0

// Kanban boards (docs/development/native_mermaid.md, Kanban boards): what each line gives, what is
// refused, the layout's invariants, golden digests and the limits. Included by mermaid_tests.inc
// inside namespace mermaid_tests.

constexpr const char* kKanbanRelease =
    "kanban\n  Backlog\n    [Write the release notes]\n    docs[Document the new diagram types]@{ assigned: 'Ana', priority: 'High' }\n"
    "  doing[In progress]\n    id1[Quadrant charts]@{ ticket: RAY-12, assigned: Ben, priority: 'Very High' }\n"
    "    id2[User journeys]@{ ticket: RAY-13, priority: 'Low' }\n  done[Done]\n    id3[Kanban boards]@{ priority: 'Very Low' }\n";

bool CheckKanbanSyntax() {
    const std::vector<Accepted> cases = {
        { "a board", kKanbanRelease,
          { ">Backlog<", ">In progress<", ">Done<", ">Write the release<", ">notes<", ">Quadrant charts<", ">RAY-12<", ">Ben<", ">Ana<" } },
        { "columns from the first column", "kanban\ntodo[To do]\n  a[Task a]\nlater\n  b\n", { ">To do<", ">Task a<", ">later<", ">b<" } },
        { "a column without cards", "kanban\n  empty[Nothing yet]\n", { ">Nothing yet<" } },
        { "quoted values with commas", "kanban\n c\n  t@{ assigned: \"Ana, Ben\" }\n", { ">Ana, Ben<" } },
        { "quotes inside values", "kanban\n c\n  t@{ assigned: O'Brien, ticket: \"It's 7\" }\n", { ">O'Brien<", ">It's 7<" } },
        { "a label in the metadata", "kanban\n c\n  t[Old]@{ label: 'New text', priority: Low }\n", { ">New text<" } },
        { "read past", "kanban\n %% a comment\n accTitle: Hidden\n accDescr: Also hidden\n c\n  t\n", { ">c<", ">t<" } },
    };
    if (!CheckAccepted(cases)) return false;
    std::string svg;
    Geometry g;
    // Columns side by side, as tall as the tallest; cards stacked in their column in order.
    if (!Draw("kanban\n a\n  one\n  two\n b\n  three\n", svg, &g) || g.clusters.size() != 2 || g.nodes.size() != 3) {
        std::cerr << "Mermaid kanban not drawn\n" << svg << std::endl;
        return false;
    }
    const auto& c = g.clusters;
    const auto& n = g.nodes;
    if (!(c[1].x == c[0].x + 210 && c[0].height == c[1].height && n[0].x == c[0].x + 10 && n[1].x == n[0].x &&
          n[1].y == n[0].y + n[0].height + 10 && n[2].x == c[1].x + 10 && n[2].y == n[0].y && n[0].width == 180)) {
        std::cerr << "Mermaid kanban misplaced\n" << svg << std::endl;
        return false;
    }
    // Priorities: a bar on the card's left edge, Very High in the critical colour.
    TinyPdf::Internal::Mermaid::Palette palette = TinyPdf::Internal::Mermaid::kDefaultPalette;
    palette.critical = 0x101010;
    if (!DrawWith("kanban\n c\n  t@{ priority: 'Very High' }\n", palette, svg) || !Contains(svg, "width=\"4\" height=\"") ||
        !Contains(svg, "fill=\"#101010\"/>") || !DrawWith("kanban\n c\n  t\n", palette, svg) || Contains(svg, "width=\"4\"")) {
        std::cerr << "Mermaid kanban priority wrong\n" << svg << std::endl;
        return false;
    }
    return true;
}

std::vector<std::pair<const char*, std::string>> RefusedKanbans() {
    std::string columns = "kanban\n";
    for (int k = 0; k < 65; k++) columns += "c" + std::to_string(k) + "\n";
    std::string cards = "kanban\n c\n";
    for (int k = 0; k < 1001; k++) cards += "  t" + std::to_string(k) + "\n";
    return {
        { "a header alone", "kanban\n" },
        { "text after the header", "kanban LR\n c\n" },
        { "an empty text", "kanban\n c[]\n" },
        { "an id with a space", "kanban\n my column[Text]\n" },
        { "an unclosed bracket", "kanban\n c[Text\n" },
        { "a bracket in plain text", "kanban\n c]\n" },
        { "metadata on a column", "kanban\n c@{ priority: 'High' }\n" },
        { "an unknown key", "kanban\n c\n  t@{ colour: red }\n" },
        { "an unknown priority", "kanban\n c\n  t@{ priority: 'Urgent' }\n" },
        { "a key twice", "kanban\n c\n  t@{ ticket: A, ticket: B }\n" },
        { "an unclosed quote", "kanban\n c\n  t@{ assigned: 'Ana }\n" },
        { "text after a quoted value", "kanban\n c\n  t@{ assigned: 'Ana' Ben }\n" },
        { "a label twice", "kanban\n c\n  t@{ label: a, label: b }\n" },
        { "an empty value", "kanban\n c\n  t@{ assigned: }\n" },
        { "unclosed metadata", "kanban\n c\n  t@{ assigned: Ana\n" },
        { "a label past 2,048 bytes", "kanban\n " + std::string(2049, 'x') + "\n" },
        { "65 columns", columns },
        { "1,001 cards", cards },
    };
}

bool CheckKanbanLayout() {
    std::string many = "kanban\n";
    for (int c = 0; c < 5; c++) {
        many += "  col" + std::to_string(c) + "[Column " + std::to_string(c) + " with a longer name than fits]\n";
        for (int k = 0; k < c + 2; k++) {
            many += "    t" + std::to_string(c) + "_" + std::to_string(k) + "[Card " + std::to_string(k) + " with words to wrap here]";
            if (k % 2 == 0) many += "@{ ticket: T-" + std::to_string(k) + ", assigned: Al }";
            many += "\n";
        }
    }
    const std::pair<const char*, std::string> cases[] = {
        { "a board", kKanbanRelease },
        { "five columns", many },
        // Too wide to share a line: the ticket over the one it is assigned to, each wrapped.
        { "long metadata", "kanban\n c\n  t@{ ticket: Ticket number one two three, assigned: Somebody With A Long Name }\n"
                           "  u@{ ticket: Short, assigned: Somebody With A Long Name }\n" },
    };
    for (const auto& [name, source] : cases) {
        if (!CheckInvariants(name, source)) return false;
    }
    return true;
}

bool CheckKanbanBounds() {
    using parse_limits_tests::Bounded;
    std::string svg;
    std::string source = "kanban\n";
    for (int k = 0; k < 1000; k++) {
        if (k % 16 == 0) source += "col" + std::to_string(k / 16) + "[Column " + std::to_string(k / 16) + "]\n";
        source += "  card" + std::to_string(k) + "[Card number " + std::to_string(k) + "]@{ ticket: T-" + std::to_string(k) + " }\n";
    }
    if (!Bounded("Mermaid: a kanban board of 1,000 cards", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "kanban\n c\n";
    for (int k = 0; k < 20000; k++) source += "  t\n";
    return Bounded("Mermaid: a kanban board of 20,000 cards", 2.0, 64, [&]() { return !Draw(source, svg); });
}

bool CheckKanbanGoldens() {
    std::string svg;
    if (!Draw(kKanbanRelease, svg)) return false;
    const std::string digest = RayoMd::PdfSource::Sha256Hex(svg);
    if (digest != "ee135966ef729f1a243e945af7ab9567c9b0960965233b8ac0bb1b27e0bc01e9") {
        std::cerr << "Mermaid kanban golden changed: " << digest << std::endl;
        return false;
    }
    return true;
}

bool CheckKanbans() {
    return CheckKanbanSyntax() && CheckRefused(RefusedKanbans()) && CheckKanbanLayout() && CheckKanbanBounds() && CheckKanbanGoldens();
}
