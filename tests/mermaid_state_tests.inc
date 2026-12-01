// SPDX-License-Identifier: Apache-2.0

// State diagrams (docs/development/native_mermaid.md, *State diagrams*): what each form draws, what
// is refused, the layout's invariants, golden digests and limits. Included by mermaid_tests.inc
// inside namespace mermaid_tests.

const char* const kStateGoldenTB =
    "stateDiagram-v2\n [*] --> Still\n Still --> [*]\n Still --> Moving : push\n Moving --> Still : stop\n Moving --> Crash\n"
    " Crash --> [*]\n state \"Waiting for input\" as Wait\n Moving --> Wait\n Wait : second line\n Wait : third line\n"
    " note right of Moving : A note on the right\n note left of Crash\n Two lines\n of note\n end note\n";
const char* const kStateGoldenLR =
    "stateDiagram-v2\n direction LR\n [*] --> Active\n state Active {\n direction TB\n [*] --> Idle\n Idle --> Busy : job\n"
    " Busy --> Idle\n Busy --> [*]\n }\n Active --> Check\n state Check <<choice>>\n Check --> Done : ok\n Check --> Active : retry\n"
    " state fork1 <<fork>>\n state join1 <<join>>\n Done --> fork1\n fork1 --> A\n fork1 --> B\n A --> join1\n B --> join1\n"
    " join1 --> [*]\n note right of Done : finished\n classDef hot fill:#f96,stroke:#333\n class A hot\n B:::hot\n";

bool CheckStateSyntax() {
    const std::vector<Accepted> cases = {
        { "states and transitions", "stateDiagram-v2\n [*] --> Still\n Still --> Moving : push\n Moving --> [*]\n",
          { ">Still<", ">Moving<", ">push<", "<circle", "rx=\"5\"", "<polygon" } },
        { "the first header", "stateDiagram\n a --> b\n", { ">a<", ">b<" } },
        { "descriptions",
          "stateDiagram-v2\n state \"Waiting for input\" as W\n s2 : one line\n s3 : first\n s3: second\n W --> s2\n s2 --> s3\n",
          { ">Waiting for input<", ">one line<", ">s3<", ">first<", ">second<" } },
        { "composites",
          "stateDiagram-v2\n state Outer {\n direction LR\n [*] --> In\n state Inner {\n x --> y\n }\n In --> Inner\n }\n"
          " Outer --> Out\n state \"Named composite\" as N {\n z\n }\n",
          { ">Outer<", ">Inner<", ">Named composite<", "fill=\"#ffffde\"" } },
        { "choice, fork and join",
          "stateDiagram-v2\n state c <<choice>>\n state f <<fork>>\n state j <<join>>\n [*] --> c\n c --> f : yes\n c --> x : no\n"
          " f --> a\n f --> b\n a --> j\n b --> j\n",
          { "<polygon", "width=\"70\" height=\"7\"", ">yes<" } },
        { "notes",
          "stateDiagram-v2\n a --> b\n note left of a : left\n note right of b\n first\n two\n end note\n note right of b : more\n",
          { ">left<", ">first<", ">two<", ">more<", "fill=\"#fff5ad\"" } },
        { "styles",
          "stateDiagram-v2\n a --> b:::hot\n [*] --> c:::cool\n classDef hot fill:#f96,stroke:#333,stroke-width:3px\n"
          " classDef cool fill:#bbf,color:#123\n class a cool\n",
          { "fill=\"#f96\" stroke=\"#333\" stroke-width=\"3\"", "fill=\"#bbf\"", "fill=\"#123\">a<" } },
        { "comments and accessibility",
          "%% before\nstateDiagram-v2\n %% inside\n accTitle: A title\n accDescr: A description\n accDescr {\n more\n }\n a --> b\n",
          { ">a<", ">b<" } },
        { "a self transition", "stateDiagram-v2\n a --> a : again\n a --> a\n", { ">again<" } },
        { "a state alone", "stateDiagram-v2\n Lonely\n", { ">Lonely<" } },
        { "a declared state", "stateDiagram-v2\n state Lonely\n", { ">Lonely<" } },
        { "an empty composite", "stateDiagram-v2\n state Empty {\n }\n", { ">Empty<" } },
        { "start to end", "stateDiagram-v2\n [*] --> [*]\n", { "<circle" } },
        { "every direction", "stateDiagram-v2\n direction RL\n a --> b\n state C {\n direction BT\n x --> y\n }\n", { ">C<" } },
    };
    if (!CheckAccepted(cases)) return false;

    // One start and one end per scope; three circles for them here, five with the composite's.
    std::string svg;
    Geometry g;
    if (!Draw("stateDiagram-v2\n [*] --> a\n [*] --> b\n a --> [*]\n b --> [*]\n", svg, &g) || g.nodes.size() != 4 ||
        Count(svg, "<circle") != 3 ||
        !Draw("stateDiagram-v2\n [*] --> a\n a --> [*]\n state C {\n [*] --> b\n b --> [*]\n }\n a --> C\n", svg, &g) ||
        g.nodes.size() != 6 || g.clusters.size() != 1 || Count(svg, "<circle") != 6) {
        std::cerr << "Mermaid state start and end nodes wrong\n" << svg << std::endl;
        return false;
    }
    // The [*] nodes of a composite are inside it, the top level's outside.
    const Geometry::Box& composite = g.clusters[0];
    for (size_t k = 0; k < g.nodes.size(); k++) {
        if (Within(g.nodes[k], composite) != (k >= 3)) {
            std::cerr << "Mermaid state node " << k << " in the wrong scope" << std::endl;
            return false;
        }
    }
    // Directions; fork bars across the flow.
    if (!Draw("stateDiagram-v2\n direction LR\n a --> b\n", svg, &g) || g.nodes.size() != 2 || !(g.nodes[1].x > g.nodes[0].x + g.nodes[0].width) ||
        !Draw("stateDiagram-v2\n direction BT\n a --> b\n", svg, &g) || g.nodes.size() != 2 || !(g.nodes[1].y + g.nodes[1].height < g.nodes[0].y) ||
        !Draw("stateDiagram-v2\n direction LR\n state f <<fork>>\n a --> f\n", svg, &g) || g.nodes.size() != 2 ||
        g.nodes[0].width != 7 || g.nodes[0].height != 70) {
        std::cerr << "Mermaid state directions wrong\n" << svg << std::endl;
        return false;
    }
    // Notes beside their state on the order axis: left and right where the flow goes down,
    // above and below where it goes across; edges end on the state.
    struct NoteCase {
        const char* source;
        bool horizontal;
    };
    const NoteCase notes[] = {
        { "stateDiagram-v2\n a --> b\n b --> c\n note left of b : before\n note right of b : after\n", false },
        { "stateDiagram-v2\n direction LR\n a --> b\n b --> c\n note left of b : before\n note right of b : after\n", true },
    };
    for (const NoteCase& item : notes) {
        if (!Draw(item.source, svg, &g) || g.nodes.size() != 5) return false;
        const Geometry::Box& state = g.nodes[1];
        const Geometry::Box& before = g.nodes[3];
        const Geometry::Box& after = g.nodes[4];
        const bool placed = item.horizontal
            ? before.y + before.height < state.y && after.y > state.y + state.height
            : before.x + before.width < state.x && after.x > state.x + state.width;
        if (!placed || g.ends.size() != 4 || OffBorder(state, g.ends[1].x, g.ends[1].y) > 0.5 || OffBorder(state, g.ends[2].x, g.ends[2].y) > 0.5) {
            std::cerr << "Mermaid state notes misplaced\n" << svg << std::endl;
            return false;
        }
    }
    return true;
}

std::vector<std::pair<const char*, std::string>> RefusedStates() {
    std::string deep = "stateDiagram-v2\n";
    for (int k = 0; k < 13; k++) deep += "state s" + std::to_string(k) + " {\n";
    deep += "x\n";
    for (int k = 0; k < 13; k++) deep += "}\n";
    std::string many = "stateDiagram-v2\n";
    for (int k = 0; k < 1001; k++) many += "s" + std::to_string(k) + "\n";
    std::string transitions = "stateDiagram-v2\n";
    for (int k = 0; k < 2001; k++) transitions += "a --> b\n";
    return {
        { "a header alone", "stateDiagram-v2\n" },
        { "text after the header", "stateDiagram-v2 LR\n a --> b\n" },
        { "concurrent regions", "stateDiagram-v2\n state C {\n a --> b\n --\n c --> d\n }\n" },
        { "another stereotype", "stateDiagram-v2\n state n <<note>>\n" },
        { "an unclosed stereotype", "stateDiagram-v2\n state n <<fork\n" },
        { "a composite declared twice", "stateDiagram-v2\n state C {\n a\n }\n state C {\n b\n }\n" },
        { "a composite choice", "stateDiagram-v2\n state c <<choice>>\n state c {\n a\n }\n" },
        { "a choice composite", "stateDiagram-v2\n state c {\n a\n }\n state c <<fork>>\n" },
        { "an unclosed composite", "stateDiagram-v2\n state C {\n a --> b\n" },
        { "a stray brace", "stateDiagram-v2\n a --> b\n }\n" },
        { "a start alone", "stateDiagram-v2\n [*]\n" },
        { "a start with a description", "stateDiagram-v2\n [*] : x\n" },
        { "a short arrow", "stateDiagram-v2\n a -> b\n" },
        { "an arrow without a target", "stateDiagram-v2\n a -->\n" },
        { "two targets", "stateDiagram-v2\n a --> b c\n" },
        { "a note over", "stateDiagram-v2\n a\n note over a : x\n" },
        { "a note without of", "stateDiagram-v2\n a\n note left a : x\n" },
        { "an empty note", "stateDiagram-v2\n a\n note left of a :\n" },
        { "an empty note block", "stateDiagram-v2\n a\n note left of a\n end note\n" },
        { "an unterminated note", "stateDiagram-v2\n a\n note left of a\n text\n" },
        { "a floating note", "stateDiagram-v2\n a\n note \"x\" as N\n" },
        { "an empty description", "stateDiagram-v2\n a :\n" },
        { "an unclosed state text", "stateDiagram-v2\n state \"open as a\n" },
        { "state text without as", "stateDiagram-v2\n state \"text\" a\n" },
        { "hide empty description", "stateDiagram-v2\n hide empty description\n a\n" },
        { "a style statement", "stateDiagram-v2\n a\n style a fill:#f00\n" },
        { "an unknown direction", "stateDiagram-v2\n direction XY\n a\n" },
        { "a transition into its own composite", "stateDiagram-v2\n state C {\n x\n }\n C --> x\n" },
        { "a classDef without a name", "stateDiagram-v2\n a\n classDef\n" },
        { "a class without a name", "stateDiagram-v2\n a\n class a\n" },
        { "13 nested composites", deep },
        { "1,001 states", many },
        { "2,001 transitions", transitions },
        { "a description past 2,048 bytes", "stateDiagram-v2\n a : " + std::string(2049, 'x') + "\n" },
    };
}

bool CheckStateLayout() {
    const std::pair<const char*, const char*> cases[] = {
        { "states, notes and descriptions", kStateGoldenTB },
        { "composites, choice, fork and join", kStateGoldenLR },
        { "nested composites going up",
          "stateDiagram\n direction BT\n [*] --> First\n state First {\n [*] --> second\n second --> third : go\n state third {\n"
          " [*] --> deep\n deep --> deep : again\n deep --> [*]\n }\n third --> [*]\n }\n First --> Outside\n"
          " Outside --> First : back\n note left of First : composite note\n note right of deep : inner note<br>two lines\n"
          " Outside --> [*]\n" },
        { "notes going right to left",
          "stateDiagram-v2\n direction RL\n [*] --> a\n a --> b : first\n a --> c : second\n b --> d\n c --> d\n d --> [*]\n"
          " note left of a : above a\n note right of d : below d<br>in two lines\n note right of b : beside b\n" },
    };
    for (const auto& [name, source] : cases) {
        if (!CheckInvariants(name, source)) return false;
    }
    return true;
}

bool CheckStateGoldens() {
    const std::pair<const char*, const char*> goldens[] = {
        { kStateGoldenTB, "1d86769f606b3a8c443650d397d63df0f781129bf7068fe58d871b62dcf34191" },
        { kStateGoldenLR, "bf0a211eb2df1d98bf44b29404b7e30e430374438afa25c1fe354ff33bebc1e3" },
    };
    bool ok = true;
    for (const auto& [source, sha256] : goldens) {
        std::string svg;
        if (!Draw(source, svg)) return false;
        const std::string digest = RayoMd::PdfSource::Sha256Hex(svg);
        if (digest != sha256) {
            std::cerr << "Mermaid state golden changed: " << digest << " for\n" << source << std::endl;
            ok = false;
        }
    }
    return ok;
}

bool CheckStateBounds() {
    using parse_limits_tests::Bounded;
    std::string svg;
    std::string source = "stateDiagram-v2\n";
    for (int k = 0; k < 999; k++) source += "s" + std::to_string(k) + " --> s" + std::to_string(k + 1) + "\n";
    if (!Bounded("Mermaid: 1,000 states chained", 5.0, 256, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "stateDiagram-v2\n";
    for (int k = 0; k < 10000; k++) source += "state s" + std::to_string(k) + " {\n";
    if (!Bounded("Mermaid: 10,000 nested composites", 2.0, 64, [&]() { return !Draw(source, svg); })) return false;
    source = "stateDiagram-v2\n a : " + std::string(1 << 20, 'x') + "\n";
    if (!Bounded("Mermaid: a megabyte description", 2.0, 64, [&]() { return !Draw(source, svg); })) return false;
    source = "stateDiagram-v2\n a\n note left of a\n";
    for (int k = 0; k < 20000; k++) source += "line\n";
    source += "end note\n";
    if (!Bounded("Mermaid: a note of 20,000 lines", 2.0, 64, [&]() { return !Draw(source, svg); })) return false;
    source = "stateDiagram-v2\n";
    for (int k = 0; k < 2000; k++) source += "a --> b : step " + std::to_string(k) + "\n";
    if (!Bounded("Mermaid: 2,000 transitions between two states", 5.0, 128, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "stateDiagram-v2\n";
    uint32_t state = 5;
    for (int k = 0; k < 2000; k++) {
        state = state * 1103515245u + 12345u;
        const uint32_t a = (state >> 8) % 1000;
        state = state * 1103515245u + 12345u;
        source += "m" + std::to_string(a) + " --> m" + std::to_string((state >> 8) % 1000) + "\n";
    }
    return Bounded("Mermaid: 2,000 random transitions over 1,000 states", 5.0, 256, [&]() { Draw(source, svg); return true; });
}

bool CheckStates() {
    return CheckStateSyntax() && CheckRefused(RefusedStates()) && CheckStateLayout() && CheckStateGoldens() && CheckStateBounds();
}
