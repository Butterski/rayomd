// SPDX-License-Identifier: Apache-2.0

// Entity relationship diagrams (docs/development/native_mermaid.md, *ER diagrams*): what each form
// draws, what is refused, the layout's invariants, golden digests and limits. Included by
// mermaid_tests.inc inside namespace mermaid_tests.

const char* const kErGoldenTB =
    "erDiagram\n CUSTOMER ||--o{ ORDER : places\n ORDER ||--|{ LINE-ITEM : contains\n PRODUCT ||--o{ LINE-ITEM : \"appears in\"\n"
    " CUSTOMER }|..|{ DELIVERY-ADDRESS : uses\n CUSTOMER {\n string name PK \"The full name\"\n string email UK\n int age\n }\n"
    " ORDER {\n int id PK\n int customerId FK\n date placedAt\n string[] tags\n }\n LINE-ITEM {\n int quantity\n"
    " decimal(10) price\n }\n";
const char* const kErGoldenLR =
    "erDiagram\n direction LR\n p[Person] ||--o| a[\"Customer Account\"] : has\n p |o--|| EMPLOYEE : \"works as\"\n"
    " EMPLOYEE }o--o| EMPLOYEE : manages\n a {\n string email PK, FK \"login\"\n string? nickname\n }\n p {\n string *id\n }\n"
    " HOUSE:::bar\n p o{--|| HOUSE : owns\n classDef bar fill:#cfc,stroke:#393\n style EMPLOYEE fill:#ffd\n";

bool CheckErSyntax() {
    const std::vector<Accepted> cases = {
        { "entities and relationships", "erDiagram\n CUSTOMER ||--o{ ORDER : places\n ORDER ||--|{ LINE-ITEM : \"contains many\"\n",
          { ">CUSTOMER<", ">ORDER<", ">LINE-ITEM<", ">places<", ">contains many<", "<circle" } },
        { "attributes",
          "erDiagram\n CAR {\n string registrationNumber PK\n string(99) make \"Only 99\"\n string[] parts\n string? model\n"
          " int *id PK, FK\n int owner FK,UK \"the owner\"\n }\n",
          { ">string<", ">registrationNumber<", ">PK<", ">Only 99<", ">string(99)<", ">string[]<", ">string?<", ">*id<", ">PK, FK<",
            ">FK,UK<", ">the owner<" } },
        { "aliases", "erDiagram\n p[Person] ||--o| a[\"Customer Account\"] : has\n p {\n string name\n }\n",
          { ">Person<", ">Customer Account<", ">has<" } },
        { "every cardinality",
          "erDiagram\n A |o--o| B : a\n C ||--|| D : b\n E }o--o{ F : c\n G }|--|{ H : d\n I o|..|o J : e\n K |{--}| L : f\n M o{..}o N : g\n",
          { "stroke-dasharray=\"4 3\"", ">g<" } },
        { "an entity alone", "erDiagram\n HOUSE\n", { ">HOUSE<" } },
        { "an empty block", "erDiagram\n HOUSE {\n }\n ROOM {}\n", { ">HOUSE<", ">ROOM<" } },
        { "styles",
          "erDiagram\n A:::hot ||--|| B : x\n C:::cool,calm\n class B cool\n style C stroke:#333,stroke-width:3px\n"
          " classDef hot fill:#f96\n classDef cool fill:#bbf\n classDef calm color:#123\n style A,B stroke-dasharray:5 5\n",
          { "fill=\"#f96\"", "fill=\"#bbf\"", "fill=\"#123\">C<", "stroke=\"#333\" stroke-width=\"3\"", "stroke-dasharray=\"5 5\"" } },
        { "read past and an empty label",
          "%% before\nerDiagram\n %% inside\n accTitle: Title\n accDescr: Description\n A ||--|| B : \"\"\n", { ">A<", ">B<" } },
        { "a self relationship", "erDiagram\n EMPLOYEE }o--o| EMPLOYEE : manages\n", { ">manages<" } },
        { "directions", "erDiagram\n direction RL\n id1||--||id2 : label\n", { ">id1<", ">label<" } },
    };
    if (!CheckAccepted(cases)) return false;

    std::string svg;
    Geometry g;
    // A table: the name over a row per attribute, columns only where a row fills them.
    if (!Draw("erDiagram\n A {\n int x PK\n string yy\n }\n", svg, &g) || g.nodes.size() != 1 || g.texts.size() != 6 ||
        !(g.texts[1].y > g.texts[0].y && g.texts[4].y > g.texts[1].y && g.texts[2].x > g.texts[1].x && g.texts[3].x > g.texts[2].x) ||
        Count(svg, "<rect") != 3 || !Draw("erDiagram\n A {\n int x\n }\n", svg, &g) || g.texts.size() != 3) {
        std::cerr << "Mermaid ER table wrong\n" << svg << std::endl;
        return false;
    }
    // The rows alternate two tints of the node fill.
    if (!Draw("erDiagram\n A {\n int x\n int y\n int z\n }\n", svg) || Count(svg, "fill=\"#f7f7ff\"") != 2 || Count(svg, "fill=\"#fcfcff\"") != 1) {
        std::cerr << "Mermaid ER rows not alternating\n" << svg << std::endl;
        return false;
    }
    // Marks: zero a ring, one a bar, many a crow's foot; exactly one two bars.
    struct MarkCase {
        const char* source;
        size_t rings, paths;   // the line, then bars and prongs
    };
    const MarkCase marks[] = {
        { "erDiagram\n A ||--|| B : x\n", 0, 1 + 4 },
        { "erDiagram\n A |o--o| B : x\n", 2, 1 + 2 + 2 },
        { "erDiagram\n A }o--o{ B : x\n", 2, 1 + 4 + 2 },
        { "erDiagram\n A }|--|{ B : x\n", 0, 1 + 4 + 2 },
    };
    for (const MarkCase& item : marks) {
        if (!Draw(item.source, svg) || Count(svg, "<circle") != item.rings || Count(svg, "<path") != item.paths) {
            std::cerr << "Mermaid ER marks wrong for " << item.source << svg << std::endl;
            return false;
        }
    }
    if (!Draw("erDiagram\n direction LR\n A ||--|| B : x\n", svg, &g) || g.nodes.size() != 2 || !(g.nodes[1].x > g.nodes[0].x + g.nodes[0].width) ||
        !Draw("erDiagram\n direction BT\n A ||--|| B : x\n", svg, &g) || g.nodes.size() != 2 || !(g.nodes[1].y + g.nodes[1].height < g.nodes[0].y)) {
        std::cerr << "Mermaid ER directions wrong\n" << svg << std::endl;
        return false;
    }
    return true;
}

std::vector<std::pair<const char*, std::string>> RefusedErs() {
    std::string many = "erDiagram\n";
    for (int k = 0; k < 1001; k++) many += "E" + std::to_string(k) + "\n";
    std::string relations = "erDiagram\n";
    for (int k = 0; k < 2001; k++) relations += "A ||--|| B : x\n";
    std::string attributes = "erDiagram\n A {\n";
    for (int k = 0; k < 4001; k++) attributes += "int a" + std::to_string(k) + "\n";
    attributes += "}\n";
    return {
        { "a header alone", "erDiagram\n" },
        { "text after the header", "erDiagram LR\n A\n" },
        { "a word cardinality", "erDiagram\n CAR 1 to zero or more DRIVER : allows\n" },
        { "only one", "erDiagram\n A only one to B : x\n" },
        { "optionally to", "erDiagram\n A |o optionally to |o B : x\n" },
        { "a relationship without a label", "erDiagram\n A ||--|| B\n" },
        { "a relationship without a target", "erDiagram\n A ||--|| : x\n" },
        { "an unknown cardinality", "erDiagram\n A |x--|| B : x\n" },
        { "a single dash", "erDiagram\n A ||-|| B : x\n" },
        { "two words unquoted", "erDiagram\n A ||--|| B : two words\n" },
        { "an unclosed label", "erDiagram\n A ||--|| B : \"open\n" },
        { "a quoted entity name", "erDiagram\n \"name with space\"\n" },
        { "an unclosed block", "erDiagram\n A {\n int x\n" },
        { "a stray brace", "erDiagram\n A\n }\n" },
        { "an attribute without a name", "erDiagram\n A {\n int\n }\n" },
        { "an attribute starting with a digit", "erDiagram\n A {\n 1int x\n }\n" },
        { "an unknown key", "erDiagram\n A {\n int x PX\n }\n" },
        { "a dangling comma", "erDiagram\n A {\n int x PK,\n }\n" },
        { "an unclosed comment", "erDiagram\n A {\n int x \"open\n }\n" },
        { "text after a comment", "erDiagram\n A {\n int x \"c\" more\n }\n" },
        { "an unclosed alias", "erDiagram\n a[Person\n" },
        { "an empty alias", "erDiagram\n a[]\n" },
        { "a subgraph", "erDiagram\n subgraph S\n A\n end\n" },
        { "an unknown direction", "erDiagram\n direction XY\n A\n" },
        { "a class without a name", "erDiagram\n A\n class A\n" },
        { "1,001 entities", many },
        { "2,001 relationships", relations },
        { "4,001 attributes", attributes },
        { "a comment past 2,048 bytes", "erDiagram\n A {\n int x \"" + std::string(2049, 'x') + "\"\n }\n" },
    };
}

bool CheckErLayout() {
    const std::pair<const char*, const char*> cases[] = {
        { "an order model", kErGoldenTB },
        { "aliases, loops and styles across", kErGoldenLR },
        { "a school going up",
          "erDiagram\n direction BT\n SCHOOL ||--|{ CLASS : runs\n CLASS }o--o{ STUDENT : has\n TEACHER |o--o{ CLASS : teaches\n"
          " STUDENT {\n int id PK\n string name\n date born \"day of birth\"\n }\n TEACHER {\n int id PK\n string subject\n }\n"
          " STUDENT }o..o| STUDENT : mentors\n" },
    };
    for (const auto& [name, source] : cases) {
        if (!CheckInvariants(name, source)) return false;
    }
    return true;
}

bool CheckErGoldens() {
    const std::pair<const char*, const char*> goldens[] = {
        { kErGoldenTB, "742267996a25802d788ebbb7c67184057e6a1d0a1684438e0d69cc414ea960de" },
        { kErGoldenLR, "764807b5aab0cce114e87426a64ae5a7711ae1af82eca0a4768adae2ba53cfc6" },
    };
    bool ok = true;
    for (const auto& [source, sha256] : goldens) {
        std::string svg;
        if (!Draw(source, svg)) return false;
        const std::string digest = RayoMd::PdfSource::Sha256Hex(svg);
        if (digest != sha256) {
            std::cerr << "Mermaid ER golden changed: " << digest << " for\n" << source << std::endl;
            ok = false;
        }
    }
    return ok;
}

bool CheckErBounds() {
    using parse_limits_tests::Bounded;
    std::string svg;
    std::string source = "erDiagram\n";
    for (int k = 0; k < 999; k++) source += "E" + std::to_string(k) + " ||--o{ E" + std::to_string(k + 1) + " : next\n";
    if (!Bounded("Mermaid: 1,000 entities chained", 5.0, 256, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "erDiagram\n A {\n int x \"" + std::string(1 << 20, 'x') + "\"\n }\n";
    if (!Bounded("Mermaid: a megabyte comment", 2.0, 64, [&]() { return !Draw(source, svg); })) return false;
    source = "erDiagram\n";
    for (int k = 0; k < 10000; k++) source += "A {\n";
    if (!Bounded("Mermaid: 10,000 open blocks", 2.0, 64, [&]() { return !Draw(source, svg); })) return false;
    source = "erDiagram\n A {\n";
    for (int k = 0; k < 4000; k++) source += "int a" + std::to_string(k) + " PK \"c\"\n";
    source += "}\n";
    if (!Bounded("Mermaid: an entity of 4,000 attributes", 5.0, 256, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    // A class statement gives each of its classes to each of its entities: refused at once past
    // 8,000 such uses, never made one by one.
    source = "erDiagram\n A {}\n class ";
    for (int k = 0; k < 15000; k++) source += "A,";
    source += "A ";
    for (int k = 0; k < 15000; k++) source += "c,";
    source += "c\n";
    if (!Bounded("Mermaid: an ER class statement of 30,000 names and classes", 2.0, 64, [&]() { return !Draw(source, svg); })) return false;
    // A style of many entities reads its declarations once.
    source = "erDiagram\n A {}\n style ";
    for (int k = 0; k < 20000; k++) source += "A,";
    source += "A ";
    for (int k = 0; k < 6000; k++) source += "fill:#f9f,";
    source += "stroke:#333\n";
    if (!Bounded("Mermaid: an ER style of 20,000 names", 1.0, 64, [&]() { return Draw(source, svg); })) return false;
    source = "erDiagram\n";
    uint32_t state = 9;
    for (int k = 0; k < 2000; k++) {
        state = state * 1103515245u + 12345u;
        const uint32_t a = (state >> 8) % 1000;
        state = state * 1103515245u + 12345u;
        source += "M" + std::to_string(a) + " }o..|| M" + std::to_string((state >> 8) % 1000) + " : r\n";
    }
    return Bounded("Mermaid: 2,000 random relationships over 1,000 entities", 5.0, 256, [&]() { Draw(source, svg); return true; });
}

bool CheckErs() {
    return CheckErSyntax() && CheckRefused(RefusedErs()) && CheckErLayout() && CheckErGoldens() && CheckErBounds();
}
