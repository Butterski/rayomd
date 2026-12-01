// SPDX-License-Identifier: Apache-2.0

// Packet diagrams (docs/development/native_mermaid.md, Packet diagrams): what each line gives, what
// is refused, the layout's invariants, golden digests and the limits. Included by
// mermaid_tests.inc inside namespace mermaid_tests.

constexpr const char* kPacketHeader =
    "packet-beta\ntitle A small header\n0-15: \"Source Port\"\n16-31: \"Destination Port\"\n32-63: \"Sequence Number\"\n"
    "64-67: \"Offset\"\n68-73: \"Reserved\"\n74: \"URG\"\n75: \"ACK\"\n76-95: \"Window\" %% a comment\n+16: \"Checksum\"\n"
    "+48: \"Options and padding\"\n";

bool CheckPacketSyntax() {
    const std::vector<Accepted> cases = {
        { "a header", kPacketHeader,
          { ">A small header<", ">Source Port<", ">URG<", ">Window<", ">Options and padding<", ">0<", ">15<", ">74<", ">159<" } },
        { "packet", "packet\n+8: \"Type\"\n+8: \"Code\"\n", { ">Type<", ">Code<", ">7<", ">8<" } },
        { "an empty name", "packet\n0-3: \"\"\n4-7: \"x\"\n", { ">x<" } },
    };
    if (!CheckAccepted(cases)) return false;
    std::string svg;
    Geometry g;
    // Fields left to right in rows of 32 bits, a field over a row's end split in two.
    if (!Draw("packet\n0-15: \"a\"\n16-47: \"b\"\n48: \"c\"\n", svg, &g) || g.nodes.size() != 4) {
        std::cerr << "Mermaid packet not drawn\n" << svg << std::endl;
        return false;
    }
    const auto& n = g.nodes;
    if (!(n[0].width == 16 * 32 && n[1].x == n[0].x + n[0].width && n[1].width == 16 * 32 && n[2].x == n[0].x && n[2].y > n[0].y &&
          n[2].width == 16 * 32 && n[3].x == n[2].x + n[2].width && n[3].width == 32 && n[3].y == n[2].y)) {
        std::cerr << "Mermaid packet misplaced\n" << svg << std::endl;
        return false;
    }
    return true;
}

std::vector<std::pair<const char*, std::string>> RefusedPackets() {
    std::string fields = "packet\n";
    for (int k = 0; k < 1001; k++) fields += "+1: \"f\"\n";
    return {
        { "a header alone", "packet\n" },
        { "a title alone", "packet\ntitle Nothing\n" },
        { "text after the header", "packet LR\n0: \"a\"\n" },
        { "a gap", "packet\n0-7: \"a\"\n9-15: \"b\"\n" },
        { "an overlap", "packet\n0-7: \"a\"\n7-15: \"b\"\n" },
        { "a first field past 0", "packet\n1-7: \"a\"\n" },
        { "a range backwards", "packet\n0-7: \"a\"\n15-8: \"b\"\n" },
        { "no bits", "packet\n+0: \"a\"\n" },
        { "a name without quotes", "packet\n0-7: a\n" },
        { "an unclosed quote", "packet\n0-7: \"a\n" },
        { "text after the name", "packet\n0-7: \"a\" b\n" },
        { "a bit number of ten digits", "packet\n0-1000000000: \"a\"\n" },
        { "past 8,192 bits", "packet\n+8192: \"a\"\n+1: \"b\"\n" },
        { "1,001 fields", fields },
    };
}

bool CheckPacketLayout() {
    std::string many = "packet\ntitle Registers\n";
    for (int k = 0; k < 40; k++) many += "+" + std::to_string(4 + k % 5 * 4) + ": \"f" + std::to_string(k) + "\"\n";
    const std::pair<const char*, std::string> cases[] = {
        { "a header", kPacketHeader },
        { "forty fields", many },
    };
    for (const auto& [name, source] : cases) {
        if (!CheckInvariants(name, source)) return false;
    }
    return true;
}

bool CheckPacketBounds() {
    using parse_limits_tests::Bounded;
    std::string svg;
    std::string source = "packet\n";
    for (int k = 0; k < 1000; k++) source += "+8: \"field " + std::to_string(k) + "\"\n";
    if (!Bounded("Mermaid: a packet of 1,000 fields", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "packet\n";
    for (int k = 0; k < 20000; k++) source += "+1: \"f\"\n";
    return Bounded("Mermaid: a packet of 20,000 fields", 2.0, 64, [&]() { return !Draw(source, svg); });
}

bool CheckPacketGoldens() {
    std::string svg;
    if (!Draw(kPacketHeader, svg)) return false;
    const std::string digest = RayoMd::PdfSource::Sha256Hex(svg);
    if (digest != "a74f7ea124df59cd67b33f2bb2b2711047f71cbcacdd3c73af7832f2be54409b") {
        std::cerr << "Mermaid packet golden changed: " << digest << std::endl;
        return false;
    }
    return true;
}

bool CheckPackets() {
    return CheckPacketSyntax() && CheckRefused(RefusedPackets()) && CheckPacketLayout() && CheckPacketBounds() && CheckPacketGoldens();
}
