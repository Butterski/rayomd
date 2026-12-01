// SPDX-License-Identifier: Apache-2.0

// Class diagrams (docs/development/native_mermaid.md, *Class diagrams*): what each form draws, what
// is refused, the layout's invariants, golden digests and limits. Included by mermaid_tests.inc
// inside namespace mermaid_tests.

const char* const kClassGoldenLR =
    "classDiagram\n direction LR\n class Shape {\n <<interface>>\n +area() double*\n +count$\n }\n class Square~T~ {\n"
    " -List~int~ sides\n +getSides() List~List~int~~\n +create()$ Square\n }\n Shape <|.. Square\n"
    " Customer \"1\" --> \"*\" Ticket : buys\n Customer *-- Address\n Library o-- Book : holds\n Book ..> Author\n Car -- Wheel\n"
    " Car .. Garage\n A <|--|> B\n note \"A free note\"\n note for Customer \"Pays<br>on time\"\n namespace Shop {\n class Ticket\n"
    " class Address\n }\n class Empty\n style Book fill:#f9f,stroke:#333\n";
const char* const kClassGoldenTB =
    "classDiagram\n Company \"1\" *-- \"1..*\" Employee : employs\n Company \"0..1\" o-- \"*\" Department\n"
    " Employee \"*\" --> \"0..1\" Employee : manages\n Department \"1\" --> \"1..*\" Employee\n Employee ..|> Person\n"
    " Person <|-- Contractor\n class Person {\n <<abstract>>\n +String name\n +greet()*\n }\n";

bool CheckClassSyntax() {
    const std::vector<Accepted> cases = {
        { "members",
          "classDiagram\n class Animal\n Animal : +int age\n Animal: +isMammal() bool\n class Duck{\n +String beakColor\n +swim()\n }\n"
          " Animal <|-- Duck\n",
          { ">Animal<", ">+int age<", ">+isMammal() bool<", ">+String beakColor<", ">+swim()<", "<polygon" } },
        { "generics",
          "classDiagram\n class Square~Shape~{\n int id\n List~int~ position\n getPoints() List~List~int~~\n ~int package\n }\n"
          " Square : +setMessages(List~string~ messages)\n",
          { ">Square&lt;Shape&gt;<", ">List&lt;int&gt; position<", ">getPoints() List&lt;List&lt;int&gt;&gt;<", ">~int package<",
            ">+setMessages(List&lt;string&gt; messages)<" } },
        { "classifiers",
          "classDiagram\n class A {\n +count$\n +area()*\n +make()$ A\n +size() int*\n String field$\n }\n",
          { ">+count<", ">+area()<", ">+make() A<", ">+size() int<", ">String field<", " stroke-width=\"1\"/>" } },
        { "annotations",
          "classDiagram\n class A {\n <<interface>>\n }\n class B\n <<enumeration>> B\n class C <<service>>\n",
          { ">\xC2\xABinterface\xC2\xBB<", ">\xC2\xAB" "enumeration\xC2\xBB<", ">\xC2\xABservice\xC2\xBB<" } },
        { "every relation",
          "classDiagram\n a <|-- b\n c *-- d\n e o-- f\n g --> h\n i -- j\n k ..> l\n m ..|> n\n o .. p\n q --|> r\n s --* t\n u --o v\n"
          " w <.. x\n y <|--|> z\n",
          { "stroke-dasharray=\"4 3\"", "fill=\"none\" stroke=\"#333333\" stroke-width=\"1.5\"" } },
        { "cardinalities and labels",
          "classDiagram\n Customer \"1\" --> \"*\" Ticket : buys\n Student \"0..1\" -- \"1..*\" Course\n A --> B : uses it\n",
          { ">1<", ">*<", ">0..1<", ">1..*<", ">buys<", ">uses it<" } },
        { "labels of classes", "classDiagram\n class Animal[\"An animal\"]\n class Car[\"Car with *! symbols\"]\n Animal --> Car\n",
          { ">An animal<", ">Car with *! symbols<" } },
        { "namespaces",
          "classDiagram\n namespace Shapes {\n class Triangle\n class Rectangle {\n double width\n }\n }\n namespace Shapes {\n class Circle\n }\n"
          " Triangle --> Circle\n",
          { ">Shapes<", ">Triangle<", ">Circle<", "fill=\"#ffffde\"" } },
        { "notes", "classDiagram\n note \"A general note\"\n note for A \"About A\\nin two lines\"\n class A\n",
          { ">A general note<", ">About A<", ">in two lines<", "fill=\"#fff5ad\"" } },
        { "styles",
          "classDiagram\n class A:::hot\n B --> C\n C:::cool\n cssClass \"B,C\" calm;\n style A stroke:#333,stroke-width:3px\n"
          " classDef hot fill:#f96\n classDef cool fill:#bbf\n classDef calm color:#123\n",
          { "fill=\"#f96\" stroke=\"#333\" stroke-width=\"3\"", "fill=\"#bbf\"", "fill=\"#123\">B<" } },
        { "read past",
          "%% before\nclassDiagram\n %% inside\n accTitle: Title\n accDescr: Description\n class A\n click A call callback()\n"
          " click A href \"https://example.com\"\n link A \"https://example.com\"\n callback A \"fn\"\n",
          { ">A<" } },
        { "directions and empty bodies", "classDiagram\n direction RL\n class A {}\n class B{\n }\n A --> B;\n", { ">A<", ">B<" } },
        { "a self relation", "classDiagram\n A \"1\" --> \"*\" A : parent\n", { ">parent<", ">*<" } },
    };
    if (!CheckAccepted(cases)) return false;

    std::string svg;
    Geometry g;
    // Compartments: the name, the attributes, then the methods, each inside the box.
    if (!Draw("classDiagram\n class A {\n +x\n +m()\n +y\n }\n", svg, &g) || g.nodes.size() != 1 || g.texts.size() != 4 ||
        !(g.texts[0].y < g.texts[1].y && g.texts[1].y < g.texts[2].y && g.texts[2].y < g.texts[3].y) || !Contains(svg, ">+y<") ||
        svg.find(">+y<") > svg.find(">+m()<")) {
        std::cerr << "Mermaid class compartments wrong\n" << svg << std::endl;
        return false;
    }
    // Empty compartments keep a small height; a note joined to its class by a dashed line.
    if (!Draw("classDiagram\n class A\n", svg, &g) || g.nodes.size() != 1 || !(g.nodes[0].height > 50 && g.nodes[0].height < 60) ||
        !Draw("classDiagram\n class A\n note for A \"n\"\n", svg, &g) || g.nodes.size() != 2 || g.ends.size() != 2 ||
        !Contains(svg, "stroke-dasharray=\"4 3\"")) {
        std::cerr << "Mermaid class boxes or notes wrong\n" << svg << std::endl;
        return false;
    }
    // Marks: a hollow triangle at each end of a two-way relation; a filled diamond for
    // composition, a hollow one for aggregation.
    if (!Draw("classDiagram\n A <|--|> B\n", svg) || Count(svg, "<polygon") != 2 || Count(svg, "fill=\"none\" stroke=\"#333333\" stroke-width=\"1.5\"") != 3 ||
        !Draw("classDiagram\n A *-- B\n C o-- D\n", svg) || Count(svg, "<polygon") != 2 || !Contains(svg, "\" fill=\"#333333\" stroke=\"#333333\"")) {
        std::cerr << "Mermaid class marks wrong\n" << svg << std::endl;
        return false;
    }
    // A member's static mark draws a line under it, its abstract mark nothing.
    if (!Draw("classDiagram\n class A {\n +s()$\n }\n", svg) || Count(svg, "<path") != 3 || !Draw("classDiagram\n class A {\n +s()*\n }\n", svg) ||
        Count(svg, "<path") != 2) {
        std::cerr << "Mermaid class static member wrong\n" << svg << std::endl;
        return false;
    }
    // Directions.
    if (!Draw("classDiagram\n direction LR\n A --> B\n", svg, &g) || g.nodes.size() != 2 || !(g.nodes[1].x > g.nodes[0].x + g.nodes[0].width) ||
        !Draw("classDiagram\n direction BT\n A --> B\n", svg, &g) || g.nodes.size() != 2 || !(g.nodes[1].y + g.nodes[1].height < g.nodes[0].y)) {
        std::cerr << "Mermaid class directions wrong\n" << svg << std::endl;
        return false;
    }
    return true;
}

std::vector<std::pair<const char*, std::string>> RefusedClasses() {
    std::string many = "classDiagram\n";
    for (int k = 0; k < 1001; k++) many += "class C" + std::to_string(k) + "\n";
    std::string relations = "classDiagram\n";
    for (int k = 0; k < 2001; k++) relations += "A --> B\n";
    std::string members = "classDiagram\n class A {\n";
    for (int k = 0; k < 4001; k++) members += "+m" + std::to_string(k) + "\n";
    members += "}\n";
    return {
        { "a header alone", "classDiagram\n" },
        { "text after the header", "classDiagram LR\n class A\n" },
        { "a lollipop", "classDiagram\n A ()-- B\n" },
        { "a lollipop at the end", "classDiagram\n A --() B\n" },
        { "a short arrow", "classDiagram\n A -> B\n" },
        { "a relation without a target", "classDiagram\n A <|--\n" },
        { "two targets", "classDiagram\n A --> B C\n" },
        { "a style class on a relation", "classDiagram\n A --> B:::x\n" },
        { "a bare name", "classDiagram\n A\n" },
        { "class without a name", "classDiagram\n class\n" },
        { "an unclosed body", "classDiagram\n class A {\n +x\n" },
        { "text after a body's brace", "classDiagram\n class A { +x\n }\n" },
        { "a stray brace", "classDiagram\n class A\n }\n" },
        { "an unclosed namespace", "classDiagram\n namespace N {\n class A\n" },
        { "a nested namespace", "classDiagram\n namespace N {\n namespace M {\n class A\n }\n }\n" },
        { "a relation in a namespace", "classDiagram\n namespace N {\n A --> B\n }\n" },
        { "a namespace without a brace", "classDiagram\n namespace N\n class A\n" },
        { "an unquoted note", "classDiagram\n note hello\n" },
        { "a note for a class without text", "classDiagram\n class A\n note for A\n" },
        { "an empty note", "classDiagram\n note \"\"\n" },
        { "a css class for an unknown class", "classDiagram\n class A\n cssClass \"B\" x\n" },
        { "an unclosed annotation", "classDiagram\n <<interface A\n" },
        { "an annotation without a class", "classDiagram\n <<interface>>\n" },
        { "an unclosed generic", "classDiagram\n class A~T\n" },
        { "an unclosed label", "classDiagram\n class A[\"label\n" },
        { "a backtick name", "classDiagram\n class `A b`\n" },
        { "an empty member", "classDiagram\n A :\n" },
        { "an unknown direction", "classDiagram\n direction XY\n class A\n" },
        { "1,001 classes", many },
        { "2,001 relations", relations },
        { "4,001 members", members },
        { "a member past 2,048 bytes", "classDiagram\n A : " + std::string(2049, 'x') + "\n" },
    };
}

bool CheckClassLayout() {
    const std::pair<const char*, const char*> cases[] = {
        { "everything across", kClassGoldenLR },
        { "cardinalities and a loop", kClassGoldenTB },
        { "inheritance",
          "classDiagram\n Animal <|-- Duck\n Animal <|-- Fish\n Animal <|-- Zebra\n Animal : +int age\n Animal : +String gender\n"
          " Animal: +isMammal() bool\n Animal: +mate()\n class Duck{\n +String beakColor\n +swim()\n +quack()\n }\n"
          " class Fish{\n -int sizeInFeet\n -canEat()\n }\n class Zebra{\n +bool is_wild\n +run()\n }\n" },
        { "cardinalities going left",
          "classDiagram\n direction RL\n Order \"1\" *-- \"1..*\" Line : has\n Order \"*\" --> \"1\" Customer : placed by\n"
          " Customer \"1\" o-- \"0..*\" Address\n Line \"*\" --> \"1\" Product\n Product \"0..1\" -- \"0..1\" Product : replaces\n"
          " namespace Catalogue {\n class Product\n }\n" },
    };
    for (const auto& [name, source] : cases) {
        if (!CheckInvariants(name, source)) return false;
    }
    return true;
}

bool CheckClassGoldens() {
    const std::pair<const char*, const char*> goldens[] = {
        { kClassGoldenLR, "f516fd933a080c607f47273549c4de15fb0f7c1ebe1aad6445294401f9da811d" },
        { kClassGoldenTB, "596ac83ab600234901e953b168155e7b10c5a61825a1309b774191fb4cf02825" },
    };
    bool ok = true;
    for (const auto& [source, sha256] : goldens) {
        std::string svg;
        if (!Draw(source, svg)) return false;
        const std::string digest = RayoMd::PdfSource::Sha256Hex(svg);
        if (digest != sha256) {
            std::cerr << "Mermaid class golden changed: " << digest << " for\n" << source << std::endl;
            ok = false;
        }
    }
    return ok;
}

bool CheckClassBounds() {
    using parse_limits_tests::Bounded;
    std::string svg;
    std::string source = "classDiagram\n";
    for (int k = 0; k < 999; k++) source += "C" + std::to_string(k) + " <|-- C" + std::to_string(k + 1) + "\n";
    if (!Bounded("Mermaid: 1,000 classes chained", 5.0, 256, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "classDiagram\n";
    for (int k = 0; k < 10000; k++) source += "namespace N" + std::to_string(k) + " {\n";
    if (!Bounded("Mermaid: 10,000 nested namespaces", 2.0, 64, [&]() { return !Draw(source, svg); })) return false;
    source = "classDiagram\n A : " + std::string(1 << 20, 'x') + "\n";
    if (!Bounded("Mermaid: a megabyte member", 2.0, 64, [&]() { return !Draw(source, svg); })) return false;
    source = "classDiagram\n";
    for (int k = 0; k < 2000; k++) source += "Hub \"" + std::to_string(k) + "\" --> \"many\" Hub\n";
    if (!Bounded("Mermaid: 2,000 self relations with cardinalities", 5.0, 256, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "classDiagram\n";
    for (int k = 0; k < 1999; k++) source += "Hub \"1\" --> \"*\" C" + std::to_string(k % 999) + "\n";
    if (!Bounded("Mermaid: a class with 1,999 relations", 5.0, 256, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "classDiagram\n";
    uint32_t state = 3;
    for (int k = 0; k < 2000; k++) {
        state = state * 1103515245u + 12345u;
        const uint32_t a = (state >> 8) % 1000;
        state = state * 1103515245u + 12345u;
        source += "M" + std::to_string(a) + " \"1\" o-- \"*\" M" + std::to_string((state >> 8) % 1000) + "\n";
    }
    return Bounded("Mermaid: 2,000 random relations over 1,000 classes", 5.0, 256, [&]() { Draw(source, svg); return true; });
}

bool CheckClasses() {
    return CheckClassSyntax() && CheckRefused(RefusedClasses()) && CheckClassLayout() && CheckClassGoldens() && CheckClassBounds();
}
