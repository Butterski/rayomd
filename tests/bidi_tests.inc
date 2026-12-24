// SPDX-License-Identifier: Apache-2.0

// Needs <algorithm>, <iostream>, <string>, <string_view>, <vector>, ../src/core/bidi.h, ../src/core/unicode_props.h;
// parse_limits_tests::Bounded, so it is included after parse_limits_tests.inc.
// The Bidirectional Algorithm (bidi.h) and the character properties it reads, against the test data of Unicode 18.0.0.
// Included inside the anonymous namespace of tests/core_tests.cpp.
//
// kPicked is taken from BidiCharacterTest.txt, Copyright (c) 1991-2026 Unicode, Inc., under the Unicode License v3: see
// NOTICE. For another version of Unicode: run BidiTest.txt and BidiCharacterTest.txt against Bidi line by line, compare
// Digest's cases with BidiTest.txt, run scripts/generate_unicode_props.py --check, then change the two digests here.

namespace bidi_tests {

using TinyPdf::Internal::Bidi;
using TinyPdf::Internal::BidiClass;

constexpr int kClasses = 23;

bool Fail(const std::string& what) {
    std::cerr << "bidi: " << what << std::endl;
    return false;
}

bool IsRemoved(BidiClass type) {     // by rule X9
    return type == BidiClass::BN || (type >= BidiClass::LRE && type <= BidiClass::PDF);
}

// Hashes what BidiTest.txt states of every sequence of one to four classes, B only at its end, in the paragraph directions
// left, right and automatic (0, 1, 2): the levels after rule L1 and the order, removed characters left out. `visit` is
// given each case's classes, their number and the direction.
template <typename Visit>
uint64_t Digest(Visit visit) {
    uint64_t hash = 14695981039346656037ull;
    const auto add = [&hash](uint32_t value) { hash = (hash ^ value) * 1099511628211ull; };
    Bidi bidi;
    std::vector<uint32_t> order;
    for (size_t size = 1; size <= 4; size++) {
        BidiClass classes[4] = {};
        for (bool more = true; more;) {
            for (int way = 0; way < 3; way++) {
                visit(classes, size, way);
                add(bidi.ResolveClasses(classes, nullptr, size, way == 2 ? Bidi::kAuto : static_cast<uint8_t>(way)));
                uint8_t levels[4];
                bidi.LineLevels(0, size, levels);
                Bidi::Order(levels, size, order);
                for (size_t at = 0; at < size; at++) add(IsRemoved(classes[at]) ? 0xFF : levels[at]);
                for (const uint32_t place : order) {
                    if (!IsRemoved(classes[place])) add(place);
                }
            }
            more = false;
            for (size_t at = size; at-- > 0 && !more;) {
                int next = static_cast<int>(classes[at]) + 1;
                if (next == static_cast<int>(BidiClass::B) && at + 1 < size) next++;
                more = next < kClasses;
                classes[at] = static_cast<BidiClass>(more ? next : 0);
            }
        }
    }
    return hash;
}

bool CheckClasses() {
    const uint64_t digest = Digest([](const BidiClass*, size_t, int) {});
    if (digest != 0xCA5F814FBE0BF38Eull) return Fail("sequences of classes resolve otherwise than in BidiTest.txt: " + std::to_string(digest));
    return true;
}

// Every property of every code point, as generate_unicode_props.py --check found them equal to the database's.
bool CheckProperties() {
    using namespace TinyPdf::Internal;
    uint64_t hash = 14695981039346656037ull;
    const auto add = [&hash](uint32_t value) { hash = (hash ^ value) * 1099511628211ull; };
    for (uint32_t point = 0; point < 0x110000; point++) {
        bool opens = false;
        uint32_t base = 0, mark = 0;
        add(static_cast<uint32_t>(BidiClassOf(point)) | static_cast<uint32_t>(JoiningTypeOf(point)) << 8 | uint32_t(CombiningClassOf(point)) << 16);
        add(BidiMirror(point));
        add(BidiBracket(point, opens));
        add(opens);
        for (unsigned form = 0; form < 4; form++) add(PresentationForm(point, form));
        if (!DecomposePair(point, base, mark)) continue;
        add(base);
        add(mark);
        if (ComposePair(base, mark) != point) return Fail("a decomposition does not compose");
    }
    for (uint32_t first = 0xFE80; first <= 0xFEFC; first++) {
        for (uint32_t second = 0xFE80; second <= 0xFEFC; second++) add(PresentationLigature(first, second));
        add(PresentationLigature(0x651, first - 0xFE80 + 0x600));
    }
    if (hash != 0xCCA7A455B12817A2ull) return Fail("the characters' properties differ from the database's: " + std::to_string(hash));
    return ComposePair(0xFB2A, 0x5BC) == 0xFB2C && ComposePair(0x5E9, 0x5C2) == 0xFB2B && ComposePair(0x627, 0x5BC) == 0 ? true
        : Fail("pairs of marks and letters");
}

// A line of BidiCharacterTest.txt. `text`: small letters, digits and signs are themselves, others as Character has them.
// `levels`: x is a removed character; `order`: places 0 to 9, then a to z.
struct Picked {
    const char* text;
    uint8_t way, base;
    const char* levels;
    const char* order;
};

uint32_t Character(char c) {
    static constexpr struct { char alias; uint32_t character; } kAliases[] = {
        { 'A', 0x5D0 }, { 'B', 0x5D1 }, { 'C', 0x5D2 }, { 'D', 0x5D3 }, { 'E', 0x5D4 }, { 'F', 0x5D5 },             // Hebrew
        { 'X', 0x627 }, { 'Y', 0x628 }, { 'Z', 0x62C }, { 'T', 0x62A }, { 'P', 0x661 }, { 'Q', 0x662 }, { 'N', 0x6F1 },   // Arabic, digits
        { '<', 0x202A }, { '>', 0x202B }, { ';', 0x202D }, { ':', 0x202E }, { '=', 0x202C },                        // LRE RLE LRO RLO PDF
        { 'L', 0x2066 }, { 'R', 0x2067 }, { 'S', 0x2068 }, { 'I', 0x2069 }, { 'G', 0x200F }, { 'H', 0x61C },        // LRI RLI FSI PDI RLM ALM
        { '~', 0x200D }, { '_', 0x200B }, { 'M', 0x331 }, { '#', 9 },                                               // BN, NSM, tab
        { 'U', 0x2329 }, { 'V', 0x232A }, { 'J', 0x3008 }, { 'K', 0x3009 },
    };
    for (const auto& entry : kAliases) {
        if (entry.alias == c) return entry.character;
    }
    return static_cast<unsigned char>(c);
}

bool CheckPicked() {
    static const Picked kPicked[] = {
        { "AB(CD[&ef].)gh", 0, 0, "11011000000000", "1024356789abcd" },
        { "AB(CD[&ef].)gh", 1, 1, "11111112211122", "cdba9786543210" },
        { "abc (def XYZ) ABC", 0, 0, "00000000011100111", "012345678ba9cdgfe" },
        { "abc (def XYZ) ABC", 1, 1, "22211222111111111", "gfedcba9856743012" },
        { "ABC (def XYZ) abc", 0, 0, "11100000011100000", "210345678ba9cdefg" },
        { "ABC (def XYZ) abc", 1, 1, "11111222111111222", "efgdcba9856743210" },
        { "abc (XYZ def) ABC", 0, 0, "00000111000000111", "0123476589abcdgfe" },
        { "abc (XYZ def) ABC", 1, 1, "22211111122211111", "gfedc9ab876543012" },
        { "ABC (XYZ def) abc", 0, 0, "11100111000000000", "2103476589abcdefg" },
        { "ABC (XYZ def) abc", 1, 1, "11111111122211222", "efgdc9ab876543210" },
        { "XYZ book(s)", 0, 0, "11100000000", "2103456789a" }, { "XYZ book(s)", 1, 1, "11112222222", "456789a3210" },
        { ":a<b=LcI<d=e=", 2, 0, "x1x2x121x2x1x", "b976531" }, { ":a<b=LcI<d=e=", 1, 1, "x3x4x343x4x3x", "b976531" },
        { ";A>B=SCI>D=E=", 2, 1, "x2x3x232x3x2x", "135679b" }, { "<A(B=;)", 2, 1, "x333xx2", "3216" },
        { "<A(B=;)=", 2, 1, "x333xx2x", "3216" }, { ">a(b=:)", 2, 0, "x222xx1", "6123" },
        { ">a(b=:)=", 2, 0, "x222xx1x", "6123" }, { "<:a=(A=;)=", 2, 0, "xx3x33xx2x", "5428" },
        { ">;A=(a=:)=", 2, 1, "xx4x44xx3x", "8245" }, { "<:a=([A=;])=", 2, 0, "xx3x333xx22x", "65429a" },
        { ">;A=([a=:])=", 2, 1, "xx4x444xx33x", "a92456" }, { ";(=<A)B", 2, 1, "x2xx333", "1654" },
        { ";(=<A)B=", 2, 1, "x2xx333x", "1654" }, { ":(=>a)b", 2, 0, "x1xx222", "4561" },
        { ":(=>a)b=", 2, 0, "x1xx222x", "4561" }, { ";:a=(=<A)B", 2, 0, "xx3x2xx333", "24987" },
        { ":;A=(=>a)b", 2, 1, "xx4x3xx444", "78942" }, { ";:a=([=<A])B", 2, 0, "xx3x22xx3333", "245ba98" },
        { ":;A=([=>a])b", 2, 1, "xx4x33xx4444", "89ab542" }, { "a(b)M", 1, 1, "22222", "01234" },
        { "a(Mb)M", 1, 1, "222222", "012345" }, { "A(B)M", 0, 0, "11111", "43210" }, { "A(MB)M", 0, 0, "111111", "543210" },
        { "P(Q)M", 0, 0, "21211", "43210" }, { "P(MQ)M", 0, 0, "211211", "543210" }, { "H", 0, 0, "1", "0" },
        { "T1/2", 2, 1, "1222", "1230" }, { "T1/2", 0, 0, "1222", "1230" }, { "T1/2", 1, 1, "1222", "1230" },
        { "AL<IB", 0, 0, "11x11", "4310" }, { "AL>IB", 0, 0, "11x11", "4310" }, { "AL=IB", 0, 0, "11x11", "4310" },
        { "AL;IB", 0, 0, "11x11", "4310" }, { "AL:IB", 0, 0, "11x11", "4310" }, { "aR<Ib", 1, 1, "22x22", "0134" },
        { "aR=:Ib", 1, 1, "22xx22", "0145" }, { "A)L>IX", 0, 0, "111x11", "54210" }, { "P-1", 0, 0, "200", "012" },
        { "a 1 2-3", 1, 1, "2222222", "0123456" }, { "A 1-2", 0, 0, "11222", "23410" }, { "H 1-2", 0, 0, "11212", "43210" },
        { "a;= 1 2-3", 1, 1, "2xx222222", "0345678" }, { "a;A= 1 2-3", 1, 1, "2x2x222222", "02456789" },
        { "a:= 1 2-3", 1, 1, "2xx222222", "0345678" }, { "a:b= 1 2-3", 1, 1, "2x3x121222", "78965402" },
        { "a:A= 1 2-3", 1, 1, "2x3x121222", "78965402" }, { "X<= 1-2", 0, 0, "1xx1212", "65430" },
        { "X>= 1-2", 0, 0, "1xx1212", "65430" }, { "A<b= 1 2", 0, 0, "1x2x0000", "204567" },
        { "A<B= 1 2", 0, 0, "1x3x0000", "204567" }, { "A<<== 1 2", 0, 0, "1xxxx1212", "87650" },
        { "A>b= 1 2", 0, 0, "1x2x1212", "765420" }, { "A>B= 1 2", 0, 0, "1x1x1212", "765420" },
        { "a<b= 1 2", 0, 0, "0x2x0000", "024567" }, { "a<B= 1 2", 0, 0, "0x3x0000", "024567" },
        { "a>b= 1 2", 0, 0, "0x2x1212", "076542" }, { "a>B= 1 2", 0, 0, "0x1x1212", "076542" },
        { "A<b= 1 2", 1, 1, "1x2x2222", "245670" }, { "A<B= 1 2", 1, 1, "1x3x2222", "245670" },
        { "A>b= 1 2", 1, 1, "1x4x1212", "765420" }, { "A>B= 1 2", 1, 1, "1x3x1212", "765420" },
        { "a<b= 1 2", 1, 1, "2x2x2222", "024567" }, { "a<B= 1 2", 1, 1, "2x3x2222", "024567" },
        { "a>b= 1 2", 1, 1, "2x4x1212", "765402" }, { "a>B= 1 2", 1, 1, "2x3x1212", "765402" },
        { "a>>== 1 2", 1, 1, "2xxxx2222", "05678" }, { "a(A[B]!)b", 0, 0, "001111000", "015432678" },
        { "a(A[B]!)b", 1, 1, "211111112", "876543210" }, { "A(a[b]!)B", 0, 0, "100000001", "012345678" },
        { "A(a[b]!)B", 1, 1, "112222111", "876234510" }, { "a(1)", 0, 0, "0000", "0123" }, { "a(1)", 1, 1, "2222", "0123" },
        { "a(P)", 0, 0, "0020", "0123" }, { "a(P)", 1, 1, "2121", "3210" }, { "1(a)", 0, 0, "0000", "0123" },
        { "1(a)", 1, 1, "2121", "3210" }, { "P(a)", 0, 0, "2000", "0123" }, { "P(a)", 1, 1, "2121", "3210" },
        { "(1)a", 0, 0, "0000", "0123" }, { "(1)a", 1, 1, "1212", "3210" }, { "(P)a", 0, 0, "0200", "0123" },
        { "(P)a", 1, 1, "1212", "3210" }, { "(a)1", 0, 0, "0000", "0123" }, { "(a)1", 1, 1, "1212", "3210" },
        { "(a)P", 0, 0, "0002", "0123" }, { "(a)P", 1, 1, "1212", "3210" }, { "A(1)", 0, 0, "1121", "3210" },
        { "A(1)", 1, 1, "1121", "3210" }, { "A(P)", 1, 1, "1121", "3210" }, { "1(A)", 0, 0, "0010", "0123" },
        { "1(A)", 1, 1, "2111", "3210" }, { "P(A)", 1, 1, "2111", "3210" }, { "(1)A", 0, 0, "0001", "0123" },
        { "(1)A", 1, 1, "1211", "3210" }, { "(P)A", 1, 1, "1211", "3210" }, { "(A)1", 0, 0, "0102", "0123" },
        { "(A)1", 1, 1, "1112", "3210" }, { "(A)P", 1, 1, "1112", "3210" }, { "(A) 1.2", 0, 0, "0100222", "0123456" },
        { "(A) 1*2", 0, 0, "0100212", "0123654" }, { "(A) 1-2", 0, 0, "0100222", "0123456" },
        { "(AX) 1-2", 0, 0, "01100212", "02134765" }, { "(AX) 1-2", 1, 1, "11111212", "76543210" },
        { "X(P)", 0, 0, "1121", "3210" }, { "X(N)", 0, 0, "1121", "3210" }, { "P(X)", 0, 0, "2111", "3210" },
        { "N(X)", 0, 0, "0010", "0123" }, { "(P)X", 0, 0, "0201", "0123" }, { "(N)X", 0, 0, "0001", "0123" },
        { "(X)P", 0, 0, "0102", "0123" }, { "(X)N", 0, 0, "0102", "0123" }, { "(X) 1.2", 0, 0, "0100222", "0123456" },
        { "(X) 1*2", 0, 0, "0100212", "0123654" }, { "(X) 1-2", 0, 0, "0100212", "0123654" },
        { "(XA) 1-2", 0, 0, "01100222", "02134567" }, { "(XA) 1-2", 1, 1, "11111222", "56743210" },
        { "1P(X)", 0, 0, "02111", "04321" }, { "+P(Q)", 2, 0, "02121", "04321" }, { "%P(Q)", 2, 0, "02121", "04321" },
        { "P#(Q)", 2, 0, "20121", "01432" }, { "P (Q)", 2, 0, "21121", "43210" }, { "A) (P)", 0, 0, "111121", "543210" },
        { "A)(M1)", 0, 0, "111121", "543210" }, { "A)(MP)", 0, 0, "111121", "543210" },
        { "X(P? )]", 0, 0, "1121110", "5432106" }, { "<P(A)", 2, 1, "x4333", "4321" }, { "<P(Q)", 2, 0, "x4343", "4321" },
        { "=P(Q)", 2, 0, "x2121", "4321" }, { "P=(A)", 0, 0, "2x111", "4320" }, { "P(A=)", 0, 0, "211x1", "4210" },
        { "PI(Q)", 2, 0, "21121", "43210" }, { "P(AI)", 0, 0, "21111", "43210" }, { "P(XI)", 0, 0, "21111", "43210" },
        { "A=(1)", 0, 0, "1x121", "4320" }, { "A=(P)", 0, 0, "1x121", "4320" }, { "AL;I1", 0, 0, "11x12", "4310" },
        { "A(]I1)", 0, 0, "111121", "543210" }, { "L))P(X)", 1, 1, "1224333", "1265430" },
        { "L))P(Q)", 1, 1, "1224343", "1265430" }, { "L)LP(A)", 1, 1, "1226555", "1265430" },
        { "a(b[cAd]e)f", 0, 0, "00000100000", "0123456789a" }, { "a(b[cAd]e)f", 1, 1, "21212121212", "a9876543210" },
        { "a(b[cSAId]e)f", 0, 0, "0000001000000", "0123456789abc" },
        { "a(b[cSAId]e)f", 1, 1, "2222223222222", "0123456789abc" }, { "A(B[CaD]E)F", 0, 0, "10101010101", "0123456789a" },
        { "A(B[CaD]E)F", 1, 1, "11111211111", "a9876543210" }, { "A(B[CSaID]E)F", 0, 0, "1111112111111", "cba9876543210" },
        { "A(B[CSaID]E)F", 1, 1, "1111112111111", "cba9876543210" }, { "a(b>=) 1 2", 1, 1, "222xx22222", "01256789" },
        { "a(b>=) A", 1, 1, "222xx211", "760125" }, { "a(b>A=) B", 1, 1, "222x3x111", "8760124" },
        { "a(b>A=) 1", 1, 1, "222x3x112", "8760124" }, { "a(b>c=) 1", 1, 1, "222x4x112", "8760124" },
        { "a(bRAfIE)F", 0, 0, "0000120101", "0123546789" }, { "a(bRAfIE)F", 1, 1, "2121341111", "9876543210" },
        { "a(bRA[BLcDIe]fIE)F", 0, 0, "000011112312120101", "0123dcba897654efgh" },
        { "a(bRA[BLcDIe]fIE)F", 1, 1, "212133334534341111", "hgfedcba8976543210" },
        { "a(bRA[BLc{d>} {=C}DIe]fIE)F", 0, 0, "00001111222x333x33312120101", "0123mlkj89aihgedc7654nopq" },
        { "a(bRA[BLc{d>} {=C}DIe]fIE)F", 1, 1, "21213333444x555x55534341111", "qponmlkj89aihgedc76543210" },
        { "A(B<=) 1 2", 0, 0, "111xx11212", "98765210" }, { "A(B<=) b", 0, 0, "111xx100", "521067" },
        { "A(B<a=) b", 0, 0, "111x2x000", "4210678" }, { "A(B<a=) 1", 0, 0, "111x2x000", "4210678" },
        { "A(B<C=) 1", 0, 0, "111x3x000", "4210678" }, { "A(BLaFIe)f", 0, 0, "1010230000", "0123456789" },
        { "A(BLaFIe)f", 1, 1, "1111231212", "9876453210" },
        { "A(BLa[bRCdIE]FIe)f", 0, 0, "101022223423230000", "0123456798abcdefgh" },
        { "A(BLa[bRCdIE]FIe)f", 1, 1, "111122223423231212", "hgfe456798abcd3210" },
        { "A(BLa[bRC{D<} {=c}dIE]FIe)f", 0, 0, "10102222333x444x44423230000", "01234567cdeghia98jklmnopq" },
        { "A(BLa[bRC{D<} {=c}dIE]FIe)f", 1, 1, "11112222333x444x44423231212", "qpon4567cdeghia98jklm3210" },
        { "a Ub.1V", 1, 1, "2222222", "0123456" }, { "a Jb.1K", 1, 1, "2222222", "0123456" },
        { "a Ub.1K", 1, 1, "2222222", "0123456" }, { "a Jb.1V", 1, 1, "2222222", "0123456" },
        { "A UB.1V", 0, 0, "1111121", "6543210" }, { "A JB.1K", 0, 0, "1111121", "6543210" },
        { "A UB.1K", 0, 0, "1111121", "6543210" }, { "A JB.1V", 0, 0, "1111121", "6543210" },
        { "A()(aB)b", 0, 0, "10000100", "01234567" }, { "(A())a", 0, 0, "010000", "012345" },
        { "(aA(b)B)", 0, 0, "00100010", "01234567" }, { "((A)aB)C", 0, 0, "00100101", "01234567" },
        { "a()[A]B", 0, 0, "0000101", "0123456" }, { "a(b)c[]d", 0, 0, "00000000", "01234567" },
        { "(a)A[Bb]", 0, 0, "00010100", "01234567" }, { "a([bAc])", 0, 0, "00001000", "01234567" },
        { "a(b(A)B", 0, 0, "0000101", "0123456" }, { "a()bA(", 0, 0, "000010", "012345" },
        { "[aA(B)b", 0, 0, "0011110", "0154326" }, { "A(a[B)", 0, 0, "100010", "012345" },
        { "A(a)b)B", 0, 0, "1000001", "0123456" }, { "(aA])B", 0, 0, "001001", "012345" },
        { "a(]AbB)", 0, 0, "0001010", "0123456" }, { "A(B]C)a", 0, 0, "1111110", "5432106" },
        { "((a)bA()", 0, 0, "00000100", "01234567" }, { "a((A)b(c)", 0, 0, "000100000", "012345678" },
        { "(([Aa])", 0, 0, "0001000", "0123456" }, { "((a[A])B", 0, 0, "00001001", "01234567" },
        { "(A([B])C", 0, 0, "01111111", "07654321" }, { "(([aA]bB)", 0, 0, "000010010", "012345678" },
        { "(A(a[]B)C", 0, 0, "010000101", "012345678" }, { "(Aa([b)B]", 0, 0, "010000010", "012345678" },
    };
    Bidi bidi;
    std::vector<uint32_t> text, order;
    std::vector<uint8_t> line;
    for (const Picked& item : kPicked) {
        text.clear();
        for (const char* at = item.text; *at != '\0'; at++) text.push_back(Character(*at));
        const uint8_t base = bidi.Resolve(text.data(), text.size(), item.way == 2 ? Bidi::kAuto : item.way);
        line.resize(text.size());
        bidi.LineLevels(0, text.size(), line.data());
        Bidi::Order(line.data(), line.size(), order);
        std::string levels, places;
        for (size_t at = 0; at < text.size(); at++) {
            levels += item.levels[at] == 'x' ? 'x' : static_cast<char>('0' + line[at]);
            if (item.levels[order[at]] != 'x') places += static_cast<char>(order[at] < 10 ? '0' + order[at] : 'a' + order[at] - 10);
        }
        if (base != item.base || levels != item.levels || places != item.order) {
            return Fail(std::string(item.text) + " in direction " + std::to_string(item.way) + ": levels " + levels + ", order " + places);
        }
    }
    // Its longest lines: a, 62, 63 and 64 brackets around a letter. One more than the stack holds and none pairs.
    for (size_t depth = 62; depth <= 64; depth++) {
        text.assign(1, 'a');
        text.insert(text.end(), depth, '(');
        text.push_back('b');
        text.insert(text.end(), depth, ')');
        bidi.Resolve(text.data(), text.size(), 1);
        for (size_t at = 0; at < text.size(); at++) {
            const uint8_t want = depth <= 63 || at <= depth + 1 ? 2 : 1;
            if (bidi.Levels()[at] != want) return Fail("brackets nested " + std::to_string(depth) + " deep");
        }
    }
    // Nor does the pair before them.
    text = { 'a', '(', 'b', ')' };
    text.insert(text.end(), 64, '[');
    bidi.Resolve(text.data(), text.size(), 1);
    if (bidi.Levels()[3] != 1) return Fail("a bracket pair before 64 open ones");
    return true;
}

// The characters a line shows from left to right, mirrored where they run from the right, without formatting characters.
std::u32string Shown(Bidi& bidi, const std::vector<uint32_t>& text, uint8_t base) {
    bidi.Resolve(text.data(), text.size(), base);
    std::vector<uint8_t> levels(text.size());
    std::vector<uint32_t> order;
    bidi.LineLevels(0, text.size(), levels.data());
    Bidi::Order(levels.data(), levels.size(), order);
    std::u32string shown;
    for (const uint32_t place : order) {
        const BidiClass type = TinyPdf::Internal::BidiClassOf(text[place]);
        if (IsRemoved(type) || type >= BidiClass::LRI || text[place] == 0x200F) continue;
        shown += static_cast<char32_t>((levels[place] & 1) != 0 ? TinyPdf::Internal::BidiMirror(text[place]) : text[place]);
    }
    return shown;
}

// The examples of UAX #9: capitals are letters that run from the right; > < = are RLI, LRI and PDI, { } RLE and PDF, | RLM.
bool CheckExamples() {
    static constexpr struct { const char* text; uint8_t base; const char* shown; } kExamples[] = {
        // 3.4, rule L2
        { "car means CAR.", 0, "car means RAC." },
        { ">car MEANS CAR.=", 0, ".RAC SNAEM car" },
        { "he said '>car MEANS CAR=.' '>IT DOES=,' she agreed.", 0, "he said 'RAC SNAEM car.' 'SEOD TI,' she agreed." },
        { "DID YOU SAY '<he said \">car MEANS CAR=\"='?", 1, "?'he said \"RAC SNAEM car\"' YAS UOY DID" },
        // 3.3.5, rules N0 and N1
        { "AB(CD[&ef]!)gh", 1, "gh(![ef&]DC)BA" },
        { "smith (fabrikam ARABIC) HEBREW", 1, "WERBEH (CIBARA fabrikam) smith" },
        { "ARABIC book(s)", 1, "book(s) CIBARA" },
        { "he said 'THE VALUES ARE 123, 456, 789, OK'.", 0, "he said 'KO ,789 ,456 ,123 ERA SEULAV EHT'." },
        { "IT IS A bmw 500, OK.", 1, ".KO ,bmw 500 A SI TI" },
        // 6.3 and 6.4
        { "he said 'I NEED WATER!', and expired.", 0, "he said 'RETAW DEEN I!', and expired." },
        { "he said '>I NEED WATER!=', and expired.", 0, "he said '!RETAW DEEN I', and expired." },
        { "he said 'I NEED WATER!|', and expired.", 0, "he said '!RETAW DEEN I', and expired." },
        { "it is called '>AN INTRODUCTION TO java=' - $19.95 in hardcover.", 0, "it is called 'java OT NOITCUDORTNI NA' - $19.95 in hardcover." },
        { "it is called '{AN INTRODUCTION TO java}' - $19.95 in hardcover.", 0, "it is called '$19.95 - 'java OT NOITCUDORTNI NA in hardcover." },
        { "ADVERTISING programs - business SOLUTIONS", 1, "SNOITULOS programs - business GNISITREVDA" },
    };
    Bidi bidi;
    for (const auto& example : kExamples) {
        std::vector<uint32_t> text;
        for (const char c : std::string_view(example.text)) {
            constexpr std::string_view kSigns = "><={}|";
            constexpr uint32_t kMeant[] = { 0x2067, 0x2066, 0x2069, 0x202B, 0x202C, 0x200F };
            const size_t sign = kSigns.find(c);
            text.push_back(sign != kSigns.npos ? kMeant[sign] : c >= 'A' && c <= 'Z' ? 0x5D0u + static_cast<uint32_t>(c - 'A') : static_cast<uint32_t>(c));
        }
        std::string shown;
        for (const char32_t c : Shown(bidi, text, example.base)) shown += static_cast<char>(c >= 0x5D0 ? c - 0x5D0 + 'A' : c);
        if (shown != example.shown) return Fail(std::string(example.text) + " is shown as " + shown);
    }
    return true;
}

// Sentences in pieces that run one way each. `order` has the pieces as the line shows them from left to right.
bool CheckSentences() {
    struct Piece {
        bool fromRight;
        std::u32string_view text;
    };
    struct Sentence {
        const char* name;
        uint8_t base;
        std::vector<Piece> pieces;
        const char* order;
    };
    const Sentence kSentences[] = {
        { "Persian with a name and brackets", 1,
            { { true, U"نسخهٔ " }, { false, U"۶٫۲" }, { true, U" برنامهٔ " }, { false, U"RayoMD" }, { true, U" (رایگان) منتشر شد." } }, "43210" },
        { "Persian with a telephone number", 1,
            { { true, U"تلفن: +" }, { false, U"98" }, { true, U" " }, { false, U"21" }, { true, U" " }, { false, U"1234" } }, "543210" },
        { "Arabic with names and a percentage", 1,
            { { true, U"يدعم " }, { false, U"Word 2019" }, { true, U" و " }, { false, U"PDF/A" }, { true, U" بنسبة " }, { false, U"٩٩" },
                { true, U"٪." } }, "6543210" },
        { "Arabic with a date", 1,
            { { true, U"في " }, { false, U"2026" }, { true, U"-" }, { false, U"12" }, { true, U"-" }, { false, U"23" }, { true, U" صدر" } }, "6543210" },
        { "Arabic with a percent sign", 1, { { true, U"خصم " }, { false, U"50" }, { true, U"% اليوم" } }, "210" },
        { "Hebrew with a percent sign", 1, { { true, U"הנחה " }, { false, U"50%" }, { true, U" היום" } }, "210" },
        { "Hebrew with file names", 1,
            { { true, U"הקובץ " }, { false, U"report.pdf (12 KB)" }, { true, U" נשמר ב-" }, { false, U"C:\\temp" }, { true, U"." } }, "43210" },
        { "Hebrew that starts with a number", 1,
            { { false, U"1" }, { true, U". פתח את (" }, { false, U"Settings" }, { true, U") ולחץ " }, { false, U"OK" }, { true, U"!" } }, "543210" },
        { "English with a Hebrew word", 0, { { false, U"The word " }, { true, U"שלום" }, { false, U" (peace) has 4 letters." } }, "012" },
        { "English with Persian in quotes", 0,
            { { false, U"He wrote «" }, { true, U"سلام دنیا" }, { false, U"» to ali@example.com." } }, "012" },
    };
    Bidi bidi;
    for (const Sentence& sentence : kSentences) {
        std::vector<uint32_t> text;
        for (const Piece& piece : sentence.pieces) text.insert(text.end(), piece.text.begin(), piece.text.end());
        std::u32string want;
        for (const char* place = sentence.order; *place != '\0'; place++) {
            const Piece& piece = sentence.pieces[static_cast<size_t>(*place - '0')];
            const size_t from = want.size();
            for (const char32_t c : piece.text) {
                // The brackets of these texts, written out: what turns the line's text round turns them too.
                want += !piece.fromRight ? c : c == U'(' ? U')' : c == U')' ? U'(' : c;
            }
            if (piece.fromRight) std::reverse(want.begin() + static_cast<std::ptrdiff_t>(from), want.end());
        }
        if (bidi.Resolve(text.data(), text.size(), Bidi::kAuto) != sentence.base) return Fail(std::string(sentence.name) + ": the paragraph's direction");
        if (Shown(bidi, text, Bidi::kAuto) != want) return Fail(std::string(sentence.name) + ": the order shown");
    }
    return true;
}

// Rule L1 and L2 of a paragraph's lines, and embeddings and isolates to depth 125 and past it.
bool CheckLinesAndDepth() {
    Bidi bidi;
    // A line that ends behind "de ": that blank goes to the line's end, on the left, though in the paragraph it stands
    // between words that run from the left.
    std::vector<uint32_t> text = { 0x5D0, 0x5D1, ' ', 'd', 'e', ' ', 'f', ' ', '1' };
    bidi.Resolve(text.data(), text.size(), 1);
    if (bidi.Levels() != std::vector<uint8_t>{ 1, 1, 1, 2, 2, 2, 2, 2, 2 }) return Fail("the levels of a paragraph");
    uint8_t line[6];
    bidi.LineLevels(0, 6, line);
    if (std::vector<uint8_t>(line, line + 6) != std::vector<uint8_t>{ 1, 1, 1, 2, 2, 1 }) return Fail("the space at a line's end");
    bidi.LineLevels(3, 9, line);
    if (std::vector<uint8_t>(line, line + 6) != std::vector<uint8_t>(6, 2)) return Fail("a line's levels");

    // What rule X9 removes has the level of the character before it.
    const BidiClass kRemoved[] = { BidiClass::BN, BidiClass::L, BidiClass::RLE, BidiClass::R, BidiClass::PDF, BidiClass::BN, BidiClass::L };
    bidi.ResolveClasses(kRemoved, nullptr, 7, 1);
    if (bidi.Levels() != std::vector<uint8_t>{ 1, 2, 2, 3, 3, 3, 2 }) return Fail("the levels of removed characters");

    // Each text between paragraph separators is resolved as if alone.
    const BidiClass kParts[] = { BidiClass::RLI, BidiClass::L, BidiClass::B, BidiClass::EN, BidiClass::ON, BidiClass::R, BidiClass::B, BidiClass::ON, BidiClass::EN };
    if (bidi.ResolveClasses(kParts, nullptr, 9, Bidi::kAuto) != 1) return Fail("the first strong character after a separator");
    bidi.ResolveClasses(kParts, nullptr, 9, 0);
    if (bidi.Levels() != std::vector<uint8_t>{ 0, 2, 0, 0, 0, 1, 0, 0, 0 }) return Fail("text with paragraph separators");

    // 140 embeddings, right and left by turns, reach level 125; the 15 past it are closed first. The same with isolates.
    for (const bool isolates : { false, true }) {
        std::vector<BidiClass> classes;
        std::vector<uint8_t> want;
        const auto letter = [&](size_t open) {
            classes.push_back(BidiClass::R);
            const size_t level = std::min<size_t>(open, 125);
            want.push_back(static_cast<uint8_t>(level + (level % 2 == 0 ? 1 : 0)));
        };
        size_t open = 0;
        for (; open < 140; letter(++open)) {
            const bool right = open % 2 == 0;
            classes.push_back(isolates ? (right ? BidiClass::RLI : BidiClass::LRI) : right ? BidiClass::RLE : BidiClass::LRE);
            want.push_back(0xFF);
        }
        while (open > 0) {
            classes.push_back(isolates ? BidiClass::PDI : BidiClass::PDF);
            want.push_back(0xFF);
            letter(--open);
        }
        bidi.ResolveClasses(classes.data(), nullptr, classes.size(), 0);
        for (size_t at = 0; at < want.size(); at++) {
            if (want[at] != 0xFF && bidi.Levels()[at] != want[at]) return Fail(isolates ? "isolates nested past depth 125" : "embeddings nested past depth 125");
        }
    }

    // What the depth limit leaves out, and what ends it: the level of an L after some LRE and these.
    const struct { size_t embeddings; std::vector<BidiClass> then; uint8_t level; } kOverflows[] = {
        { 62, { BidiClass::LRE, BidiClass::RLI }, 124 },    // level 125 is free, but not within what was left out
        { 62, { BidiClass::LRE, BidiClass::RLE }, 124 },
        { 61, { BidiClass::LRI, BidiClass::LRE, BidiClass::PDI, BidiClass::PDF }, 120 },
        { 62, { BidiClass::LRI, BidiClass::LRE, BidiClass::PDF, BidiClass::PDF, BidiClass::PDI, BidiClass::PDF }, 122 },
    };
    for (const auto& item : kOverflows) {
        std::vector<BidiClass> classes(item.embeddings, BidiClass::LRE);
        classes.insert(classes.end(), item.then.begin(), item.then.end());
        classes.push_back(BidiClass::L);
        bidi.ResolveClasses(classes.data(), nullptr, classes.size(), 0);
        if (bidi.Levels().back() != item.level) return Fail("embeddings and isolates past the depth limit: level " + std::to_string(bidi.Levels().back()));
    }
    return true;
}

// A megabyte of what each rule may go back, ahead or deeper for.
bool CheckLimits() {
    constexpr size_t kSize = size_t(1) << 20;
    static constexpr struct { const char* name; std::u32string_view start, repeated, end; } kHostile[] = {
        { "RLE", U"", U"\u202B", U"a" },
        { "RLE and PDF", U"", U"\u202Ba\u202C", U"" },
        { "RLI", U"", U"\u2067", U"a" },
        { "RLI and PDI", U"", U"\u2067a\u2069", U"" },
        { "FSI", U"", U"\u2068", U"\u05D0" },
        { "FSI and PDI", U"", U"\u2068\u05D0\u2069\u2069", U"" },
        { "opening brackets", U"", U"(", U"\u05D0)" },
        { "bracket pairs", U"\u05D0", U"(a)", U"" },
        { "empty bracket pairs", U"a", U"()", U"\u05D0" },
        { "closing brackets under a full stack", U"((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((((", U"]", U"" },
        { "marks behind brackets", U"\u05D0(a)", U"\u0301", U"" },
        { "terminators", U"\u05D0", U"%", U"1" },
        { "numbers and separators", U"\u0627", U"1,", U"" },
        { "levels up and down", U"\u202B\u202A\u202B\u202A\u202B\u202A\u202B\u202A", U"\u05D0a", U"" },
        { "paragraph separators", U"", U"\n", U"" },
    };
    Bidi bidi;
    std::vector<uint32_t> text, order;
    std::vector<uint8_t> levels;
    for (const auto& item : kHostile) {
        text.assign(item.start.begin(), item.start.end());
        while (text.size() < kSize) text.insert(text.end(), item.repeated.begin(), item.repeated.end());
        text.insert(text.end(), item.end.begin(), item.end.end());
        levels.resize(text.size());
        const std::string name = std::string("bidi: a megabyte of ") + item.name;
        if (!parse_limits_tests::Bounded(name.c_str(), 2.0, 96, [&]() {
                bidi.Resolve(text.data(), text.size(), Bidi::kAuto);
                bidi.LineLevels(0, text.size(), levels.data());
                Bidi::Order(levels.data(), levels.size(), order);
                return *std::max_element(levels.begin(), levels.end()) <= 126 && order.size() == text.size();
            })) {
            return false;
        }
    }
    // A line at every level down to the lowest odd one: each is reversed in turn.
    for (size_t at = 0; at < levels.size(); at++) levels[at] = static_cast<uint8_t>(1 + at % 126);
    return parse_limits_tests::Bounded("bidi: a line of 126 levels", 3.0, 16, [&]() {
        Bidi::Order(levels.data(), levels.size(), order);
        return order.size() == levels.size();
    });
}

bool Check() {
    return CheckProperties() && CheckClasses() && CheckPicked() && CheckExamples() && CheckSentences() && CheckLinesAndDepth() && CheckLimits();
}

} // namespace bidi_tests
