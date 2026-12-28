// SPDX-License-Identifier: Apache-2.0

// Needs <algorithm>, <chrono>, <cmath>, <cstdlib>, <ctime>, <filesystem>, <fstream>, <iostream>, <string>, <thread>, <vector>, rayomd/tiny_pdf.h,
// src/common/file_io.h, src/common/file_pieces.h, src/core/flate.h, src/core/inflate.h, src/core/pdf_operators.h,
// src/core/pdf_page.h, src/core/rayomd_pdf_source.h and src/core/vault.h; uses ValidPdf and CountOccurrences.
// Pages of PDF files as images (pdf_page.cpp, docs/development/pdf_pages.md): what is copied and where it stands, what is
// left out, what is refused, and "#pages=". The files are written here. Included inside the anonymous namespace of
// tests/core_tests.cpp.

namespace pdf_pages_tests {

namespace fs = std::filesystem;
using TinyPdf::PdfOptions;

bool Fail(const std::string& what) {
    std::cerr << "pages of PDF files: " << what << std::endl;
    return false;
}

// A PDF file from the texts of its objects, which are numbered from 1. The first is the catalog.
struct Source {
    std::vector<std::string> objects;

    int Add(std::string text) {
        objects.push_back(std::move(text));
        return static_cast<int>(objects.size());
    }
    int AddStream(const std::string& entries, const std::string& data) {
        return Add("<<" + entries + "/Length " + std::to_string(data.size()) + ">>\nstream\n" + data + "\nendstream");
    }

    // With a cross-reference table.
    std::string Write(const std::string& trailer = std::string()) const {
        std::string pdf = "%PDF-1.7\n";
        std::vector<size_t> offsets;
        AppendObjects(pdf, offsets, objects.size());
        const size_t table = pdf.size();
        pdf += "xref\n0 " + std::to_string(objects.size() + 1) + "\n0000000000 65535 f \n";
        for (const size_t offset : offsets) {
            const std::string digits = std::to_string(offset);
            pdf += std::string(10 - digits.size(), '0') + digits + " 00000 n \n";
        }
        return pdf + "trailer\n<</Size " + std::to_string(objects.size() + 1) + "/Root 1 0 R" + trailer + ">>\nstartxref\n" +
            std::to_string(table) + "\n%%EOF\n";
    }

    // The objects but the streams in an object stream, found by a cross-reference stream: PDF 1.5.
    std::string WritePacked() const {
        std::string pdf = "%PDF-1.7\n";
        const size_t container = objects.size() + 1;
        std::string index, data, entries(1, '\0');
        entries.append(4, '\0');
        size_t packed = 0;
        const auto entry = [&entries](char type, size_t second, size_t third) {
            entries += type;
            entries += static_cast<char>(second >> 16);
            entries += static_cast<char>(second >> 8);
            entries += static_cast<char>(second);
            entries += static_cast<char>(third);
        };
        for (size_t i = 0; i < objects.size(); i++) {
            if (objects[i].find("stream\n") != std::string::npos) {
                entry(1, pdf.size(), 0);
                pdf += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
                continue;
            }
            index += std::to_string(i + 1) + " " + std::to_string(data.size()) + " ";
            data += objects[i] + " ";
            entry(2, container, packed++);
        }
        entry(1, pdf.size(), 0);
        pdf += std::to_string(container) + " 0 obj\n<</Type/ObjStm/N " + std::to_string(packed) + "/First " + std::to_string(index.size()) +
            Packed(index + data) + "\nendobj\n";
        const size_t table = pdf.size();
        entry(1, table, 0);
        pdf += std::to_string(container + 1) + " 0 obj\n<</Type/XRef/W[1 3 1]/Root 1 0 R/Size " + std::to_string(container + 2) +
            Packed(entries) + "\nendobj\nstartxref\n" + std::to_string(table) + "\n%%EOF\n";
        return pdf;
    }

private:
    static std::string Packed(const std::string& data) {
        std::string packed(RayoMd::Flate::ZlibBound(data.size()), '\0');
        RayoMd::Flate::Scratch scratch;
        packed.resize(RayoMd::Flate::ZlibCompress(data, reinterpret_cast<uint8_t*>(&packed[0]), scratch));
        return "/Filter/FlateDecode/Length " + std::to_string(packed.size()) + ">>\nstream\n" + packed + "\nendstream";
    }
    void AppendObjects(std::string& pdf, std::vector<size_t>& offsets, size_t count) const {
        for (size_t i = 0; i < count; i++) {
            offsets.push_back(pdf.size());
            pdf += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
        }
    }
};

// `count` pages with one font, the text of page N "page-N", and `more` in the dictionary of each.
Source Pages(int count, const std::string& more = "/MediaBox[0 0 200 100]") {
    Source source;
    source.Add("<</Type/Catalog/Pages 2 0 R>>");
    std::string kids;
    for (int i = 0; i < count; i++) kids += std::to_string(4 + 2 * i) + " 0 R ";
    source.Add("<</Type/Pages/Count " + std::to_string(count) + "/Kids[" + kids + "]/Resources<</Font<</F1 3 0 R>>>>>>");
    source.Add("<</Type/Font/Subtype/Type1/BaseFont/SharedFace>>");
    for (int i = 0; i < count; i++) {
        source.Add("<</Type/Page/Parent 2 0 R/Contents " + std::to_string(5 + 2 * i) + " 0 R" + more + ">>");
        source.AddStream("", "BT /F1 12 Tf 20 40 Td (page-" + std::to_string(i + 1) + ") Tj ET");
    }
    return source;
}

// One page of the entries `page`, whose resources are `resources` and content `content`, in a file whose catalog has the
// entries `catalog`. Objects of its own come from number 5 on.
Source OnePage(const std::string& resources, const std::string& content, const std::string& page = std::string(),
    const std::string& catalog = std::string()) {
    Source source;
    source.Add("<</Type/Catalog/Pages 2 0 R" + catalog + ">>");
    source.Add("<</Type/Pages/Count 1/Kids[3 0 R]>>");
    source.Add("<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents 4 0 R/Resources<<" + resources + ">>" + page + ">>");
    source.AddStream("", content);
    return source;
}

struct Folder {
    fs::path path = fs::temp_directory_path() / "rayomd-test-pdf-pages";
    Folder() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
        fs::create_directories(path);
    }
    ~Folder() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    // Under another name each time: what the process keeps of a file goes by its name.
    std::string Put(const std::string& bytes) {
        const std::string name = "f" + std::to_string(++files) + ".pdf";
        RayoMd::File::WriteAll((path / name).native(), bytes);
        return name;
    }
    PdfOptions Options() const {
        PdfOptions options;
        options.sourcePath = (path / "doc.md").u8string();
        return options;
    }
    int files = 0;
};

struct Built {
    std::string pdf;
    uint32_t failed = 0;
    TinyPdf::BuildError error = TinyPdf::BuildError::None;
    bool ok = false;
    bool Shows(std::string_view text) const { return pdf.find(text) != std::string::npos; }
};
Built Build(const std::string& markdown, const PdfOptions& options) {
    Built built;
    const TinyPdf::BuildResult result = TinyPdf::BuildPdf(markdown, options, built.pdf);
    built.ok = result.Ok() && ValidPdf(built.pdf);
    built.failed = result.failedImages;
    built.error = result.error;
    return built;
}

std::string Repeated(size_t count, const std::string& text) {
    std::string all;
    all.reserve(count * text.size());
    for (size_t i = 0; i < count; i++) all += text;
    return all;
}
std::string Deflated(const std::string& data) {
    std::string packed(RayoMd::Flate::ZlibBound(data.size()), '\0');
    RayoMd::Flate::Scratch scratch;
    packed.resize(RayoMd::Flate::ZlibCompress(data, reinterpret_cast<uint8_t*>(&packed[0]), scratch));
    return packed;
}
RayoMd::Inflate::Result Inflated(std::string_view data, std::string& out, size_t limit) {
    uint64_t work = UINT64_MAX;
    return RayoMd::Inflate::InflateAll(data, out, limit, work);
}

std::vector<double> Numbers(const std::string& pdf, size_t at, size_t count) {
    std::vector<double> numbers;
    const char* text = pdf.c_str() + at;
    for (size_t i = 0; i < count; i++) {
        char* end = nullptr;
        numbers.push_back(std::strtod(text, &end));
        text = end;
    }
    return numbers;
}

// The box of a page lies over the unit square, turned clockwise as /Rotate says, and the image is as large as the page.
bool CheckPlaces(Folder& folder) {
    const struct { const char* turned; double x, y; } cases[] = {
        { "", 0, 0 }, { "/Rotate 90", 0, 1 }, { "/Rotate 180", 1, 1 }, { "/Rotate -90", 1, 0 }, { "/Rotate 45", 0, 0 } };
    for (const auto& item : cases) {
        const Source source = Pages(1, std::string("/MediaBox[-10 5 400 300]/CropBox[210 120 10 20]/UserUnit 1.5") + item.turned);
        const Built built = Build("![p](" + folder.Put(source.Write()) + ")\n", folder.Options());
        const size_t box = built.pdf.find("/Subtype /Form /BBox [");
        const size_t matrix = built.pdf.find("/Matrix [", box);
        if (!built.ok || built.failed != 0 || matrix == std::string::npos) return Fail(std::string("a page with ") + item.turned);
        const std::vector<double> b = Numbers(built.pdf, box + 22, 4);
        const std::vector<double> m = Numbers(built.pdf, matrix + 9, 6);
        if (b != std::vector<double>{ 10, 20, 210, 120 }) return Fail("the box of a page");
        const auto at = [&](double x, double y, double& px, double& py) {
            px = m[0] * x + m[2] * y + m[4];
            py = m[1] * x + m[3] * y + m[5];
        };
        double x0, y0, x1, y1;
        at(b[0], b[1], x0, y0);
        at(b[2], b[3], x1, y1);
        const auto equal = [](double a, double c) { return std::fabs(a - c) < 1e-6; };
        if (!equal(x0, item.x) || !equal(y0, item.y) || !equal(x1, 1 - item.x) || !equal(y1, 1 - item.y)) {
            return Fail(std::string("where a page stands with ") + item.turned);
        }
        // 200 by 100 units of 1.5 points, on its side by a quarter turn.
        const bool side = item.x != item.y;
        if (!built.Shows(side ? "q 150 0 0 300 " : "q 300 0 0 150 ")) return Fail(std::string("the size of a page with ") + item.turned);
    }
    return true;
}

bool CheckShared(Folder& folder) {
    const Source source = Pages(6);
    for (const std::string& bytes : { source.Write(), source.WritePacked(), source.Write().substr(0, source.Write().rfind("xref\n0")) }) {
        const std::string name = folder.Put(bytes);
        const Built built = Build("![a](" + name + ")\n\n![b](" + name + "#page=3)\n\n![c](" + name + "#page=3)\n\n![d](" + name +
                                      "#page=5&zoom=50)\n",
            folder.Options());
        if (!built.ok || built.failed != 0 || CountOccurrences(built.pdf, "(page-1)") != 1 || CountOccurrences(built.pdf, "(page-3)") != 1 ||
            CountOccurrences(built.pdf, "(page-5)") != 1 || built.Shows("(page-2)")) {
            return Fail("the pages a document names");
        }
        if (CountOccurrences(built.pdf, "/BaseFont /SharedFace") != 1) return Fail("a font several pages share");
    }
    return true;
}

// The pages of a file are found as they are asked for, in any order, and only then.
bool CheckPageTree() {
    using namespace TinyPdf::Internal;
    // A tree of 2,000 pages in nodes of 10, with a node that is its own parent's and one page twice.
    constexpr int kPages = 2000;
    Source source;
    source.Add("<</Type/Catalog/Pages 2 0 R>>");
    source.Add("");
    std::string nodes = "[2 0 R ";
    for (int page = 0; page < kPages; page += 10) {
        const int node = source.Add("");
        std::string kids;
        for (int i = 0; i < 10; i++) {
            kids += std::to_string(source.Add("<</Type/Page/Parent " + std::to_string(node) + " 0 R>>")) + " 0 R ";
        }
        source.objects[static_cast<size_t>(node) - 1] = "<</Type/Pages/Parent 2 0 R/MediaBox[0 0 " + std::to_string(100 + page) + " 50]/Kids[" + kids +
            "2 0 R]>>";
        nodes += std::to_string(node) + " 0 R ";
    }
    source.objects[1] = "<</Type/Pages/Kids" + nodes + "4 0 R]>>";
    const std::string bytes = source.Write();
    const auto account = PdfFile::NewAccount();
    const auto file = PdfFile::Open(std::make_shared<const std::vector<uint8_t>>(bytes.begin(), bytes.end()), PdfPageRule::Any, account);
    double width = 0.0, height = 0.0;
    if (file == nullptr || !file->Look(0, width, height)) return Fail("the first page of a large tree");
    for (const int page : { 7, 1234, 1229, 0 }) {
        if (!file->Look(page, width, height) || width != 100 + page / 10 * 10) return Fail("page " + std::to_string(page) + " of a large tree");
    }
    const uint64_t before = account->work;
    if (file->PageCount() != kPages + 1) return Fail("the number of pages of a large tree");
    if (before - account->work < kPages / 3) return Fail("the pages of a large tree are read before they are asked for");
    // The page the tree has twice, and what is behind the last.
    return (file->Look(1999, width, height) && file->Look(kPages, width, height) && !file->Look(kPages + 1, width, height) &&
               !file->Look(-1, width, height)) || Fail("the last page of a large tree");
}

bool CheckRanges(Folder& folder) {
    const std::string name = folder.Put(Pages(6).Write());
    const PdfOptions options = folder.Options();
    const auto pages = [&](const std::string& markdown, const std::string& shown, uint32_t failed = 0) {
        const Built built = Build(markdown, options);
        std::string found;
        for (int page = 1; page <= 6; page++) if (built.Shows("(page-" + std::to_string(page) + ")")) found += std::to_string(page);
        return built.ok && built.failed == failed && found == shown;
    };
    const std::string file = "](" + name;
    if (!pages("![x" + file + "#pages=2-4)", "234") || !pages("![x" + file + "#pages=5-)", "56") || !pages("![x" + file + "#pages=2)", "2") ||
        !pages("![x" + file + "#page=5)\n\n![y" + file + "#page=2)\n\n![z" + file + "#pages=6-)\n", "256")) {
        return Fail("a range of pages");
    }
    if (!pages("- one\n\n  ![x" + file + "#pages=1-2)\n- two\n", "12") || !pages("> ![x" + file + "#pages=3-4)\n", "34") ||
        !pages("![x" + file + "#pages=1-2) ![y" + file + "#page=6)\n", "126") ||
        !pages("<img src=\"" + name + "#pages=1-3\" width=\"30%\">\n", "123")) {
        return Fail("a range of pages in a list, a quote, a row and HTML");
    }
    // One failure an image, its alt text once, and nothing of the pages that are there.
    for (const char* range : { "#pages=5-7", "#pages=7-", "#pages=0-2", "#pages=4-2", "#pages=2-x", "#pages=", "#page=0", "#page=7",
                               "#page=-1", "#page=99999999999", "#pages=1-1001" }) {
        const Built built = Build("![Annex A" + file + range + ")\n", options);
        if (!built.ok || built.failed != 1 || built.Shows("(page-") || CountOccurrences(built.pdf, "Annex A") != 1) {
            return Fail(std::string("a range that is not there: ") + range);
        }
    }
    std::string fragments;
    for (int i = 0; i < 200000; i++) fragments += "#page=1";
    if (!pages("![x" + file + fragments + ")\n", "", 1)) return Fail("a source of many fragments");
    if (!pages("![x" + file + "#pages=1-2) ![y](missing.png)\n", "", 1)) return Fail("a range in a row with a missing image");

    // A thousand pages, the most one image shows, and one more.
    if (Build(Repeated(25, "![x](" + folder.Put(Pages(900).Write()) + "#pages=1-)\n\n"), options).failed != 3) {
        return Fail("the most pages of a document");
    }
    const std::string large = folder.Put(Pages(1001).Write());
    const Built most = Build("![x](" + large + "#pages=2-)\n", options);
    const Built over = Build("![x](" + large + "#pages=1-)\n", options);
    if (!most.ok || most.failed != 0 || CountOccurrences(most.pdf, "(page-") != 1000 || over.failed != 1 || over.Shows("(page-")) {
        return Fail("the most pages of an image");
    }

    TinyPdf::Book book;
    book.directory = folder.path.u8string();
    for (const char* title : { "One", "Two" }) {
        TinyPdf::BookChapter chapter;
        chapter.markdown = "# " + std::string(title) + "\n\n![x](" + name + "#pages=" + (title[0] == 'O' ? "1-2" : "5-") + ")\n";
        chapter.path = (folder.path / (std::string(title) + ".md")).u8string();
        book.chapters.push_back(chapter);
    }
    std::string pdf;
    const TinyPdf::BuildResult result = TinyPdf::BuildBookPdf(book, PdfOptions(), pdf);
    if (!result.Ok() || result.failedImages != 0 || CountOccurrences(pdf, "(page-") != 4 || CountOccurrences(pdf, "/BaseFont /SharedFace") != 1) {
        return Fail("pages in a book");
    }
    return true;
}

// Every entry the tables of ISO 32000-1 give for what paints: a page that loses one is drawn wrong and nothing says so.
bool CheckKept(Folder& folder) {
    struct Kind {
        const char* resources;
        const char* entries;    // of object 5
        bool stream;
    };
    const Kind kinds[] = {
        { "/ColorSpace<</X[/Separation/Spot/DeviceRGB 5 0 R]>>",    // 7.10.2, a sampled function
            "/FunctionType 0/Domain[0 1]/Range[0 1 0 1 0 1]/Size[2]/BitsPerSample 8/Order 1/Encode[0 1]/Decode[0 1 0 1 0 1]", true },
        { "/ColorSpace<</X[/Separation/Spot/DeviceGray 5 0 R]>>",    // 7.10.4, a stitching function
            "/FunctionType 3/Domain[0 1]/Functions[<</FunctionType 2/Domain[0 1]/C0[0]/C1[1]/N 1>>]/Bounds[]/Encode[0 1]", false },
        { "/ColorSpace<</X[/ICCBased 5 0 R]>>", "/N 3/Alternate/DeviceRGB/Range[0 1 0 1 0 1]", true },    // 8.6.5
        { "/ColorSpace<</X[/CalRGB 5 0 R]>>", "/WhitePoint[1 1 1]/BlackPoint[0 0 0]/Gamma[1 1 1]/Matrix[1 0 0 0 1 0 0 0 1]", false },
        { "/ColorSpace<</X[/DeviceN[/Spot]/DeviceGray 6 0 R 5 0 R]>>",    // 8.6.6.5
            "/Subtype/NChannel/Colorants<</Spot[/Separation/Spot/DeviceGray 6 0 R]>>/Process<</ColorSpace/DeviceGray/Components[/Gray]>>"
            "/MixingHints<</Solidities<</Spot 1>>/PrintingOrder[/Spot]/DotGain<</Spot 6 0 R>>>>", false },
        { "/Pattern<</X 5 0 R>>", "/PatternType 1/PaintType 1/TilingType 1/BBox[0 0 9 9]/XStep 9/YStep 9/Matrix[1 0 0 1 0 0]/Resources<<>>", true },
        { "/Pattern<</X<</PatternType 2/Shading 5 0 R/Matrix[1 0 0 1 0 0]/ExtGState<</CA 1>>>>>>",    // 8.7.4.5, tables 78 to 84
            "/ShadingType 5/ColorSpace/DeviceGray/Background[1]/BBox[0 0 9 9]/AntiAlias true/BitsPerCoordinate 8/BitsPerComponent 8/BitsPerFlag 8"
            "/Decode[0 1 0 1 0 1]/VerticesPerRow 2/Function 6 0 R", true },
        { "/Shading<</X 5 0 R>>", "/ShadingType 3/ColorSpace/DeviceGray/Coords[0 0 1 0 0 2]/Domain[0 1]/Function 6 0 R/Extend[true true]", false },
        { "/XObject<</X 5 0 R>>",    // 8.9.5
            "/Subtype/Image/Width 1/Height 1/ColorSpace/DeviceGray/BitsPerComponent 8/Intent/Perceptual/Mask[0 0]/Decode[0 1]/Interpolate true"
            "/SMask<</Matte[0]>>/SMaskInData 0/Name/X", true },
        { "/XObject<</X 5 0 R>>",    // 7.4.6, a fax
            "/Subtype/Image/ImageMask true/Filter/CCITTFaxDecode/DecodeParms<</K -1/EndOfLine false/EncodedByteAlign false/Columns 9/Rows 9"
            "/EndOfBlock true/BlackIs1 false/DamagedRowsBeforeError 0/JBIG2Globals 6 0 R/ColorTransform 1/EarlyChange 1/Predictor 1/Colors 1>>", true },
        { "/XObject<</X 5 0 R>>",    // 11.6.6
            "/Subtype/Form/FormType 1/BBox[0 0 9 9]/Matrix[1 0 0 1 0 0]/Resources<<>>/Group<</S/Transparency/CS/DeviceGray/I true/K false>>", true },
        { "/ExtGState<</X 5 0 R>>",    // 8.4.5
            "/LW 1/LC 1/LJ 1/ML 1/D[[1]0]/RI/Perceptual/OP true/op true/OPM 1/BG 6 0 R/BG2/Default/UCR 6 0 R/UCR2/Default/TR 6 0 R/TR2/Default/FL 1"
            "/SM 1/SA true/BM/Multiply/CA 1/ca 1/AIS false/TK true/SMask<</S/Luminosity/G 6 0 R/BC[0]>>", false },
        { "/Font<</X 5 0 R>>",    // 9.6 and 9.8
            "/Subtype/TrueType/BaseFont/A/FirstChar 1/LastChar 1/Widths[1]/ToUnicode 6 0 R/Encoding<</BaseEncoding/WinAnsiEncoding/Differences[1/a]>>"
            "/FontDescriptor<</FontName/A/FontFamily(A)/FontStretch/Normal/FontWeight 400/Flags 4/FontBBox[0 0 1 1]/ItalicAngle 0/Ascent 1/Descent 0"
            "/Leading 0/CapHeight 1/XHeight 1/StemV 1/StemH 1/AvgWidth 1/MaxWidth 1/MissingWidth 1/FontFile 6 0 R/FontFile2 6 0 R/FontFile3 6 0 R>>", false },
        { "/Font<</X 5 0 R>>",    // 9.7
            "/Subtype/Type0/BaseFont/A/Encoding<</CMapName/B/WMode 0/UseCMap/C>>/DescendantFonts[<</Subtype/CIDFontType2/CIDSystemInfo<</Registry(R)"
            "/Ordering(O)/Supplement 0>>/DW 1/W[1[1]]/DW2[1 1]/W2[1[1 1 1]]/CIDToGIDMap/Identity>>]", false },
        { "/Font<</X 5 0 R>>",    // 9.6.5
            "/Subtype/Type3/FontBBox[0 0 1 1]/FontMatrix[1 0 0 1 0 0]/CharProcs<</a 6 0 R>>/Encoding<</Differences[1/a]>>/Resources<<>>", false },
    };
    for (const Kind& kind : kinds) {
        Source source = OnePage(kind.resources, "(painted) pop");
        if (kind.stream) source.AddStream(kind.entries, "");
        else source.Add(std::string("<<") + kind.entries + ">>");
        source.AddStream("/FunctionType 0/Length1 1/Length2 1/Length3 1/Subtype/Form", "");
        const Built built = Build("![p](" + folder.Put(source.Write()) + ")\n", folder.Options());
        if (!built.ok || built.failed != 0) return Fail(std::string("a page with ") + kind.entries);
        // The names of its entries and of its values alike, each with a blank after it as copies have it: /BG2 is no /BG.
        const std::string_view entries = kind.entries;
        for (size_t at = entries.find('/'); at != std::string_view::npos; at = entries.find('/', at + 1)) {
            const std::string name(entries.substr(at, entries.find_first_of("/[]<>() ", at + 1) - at));
            if (!built.Shows(name + ' ')) return Fail("a copy without " + name + " of " + kind.entries);
        }
    }
    return true;
}

// Scripts, actions, data in other files, PostScript and ways back into the document stay out, whatever leads to them.
bool CheckLeftOut(Folder& folder) {
    Source source = OnePage("/Font<</AA 5 0 R>>/XObject<</X 6 0 R/Y 7 0 R/Z 8 0 R/P 3 0 R>>/ExtGState<</G<</Up 9 0 R/Own 10 0 R/AA<</O 9 0 R>>>>>>"
                            "/Shading<</S 11 0 R>>/Pattern<</Q 12 0 R>>/Evil 9 0 R",
        "BT /AA 20 Tf (painted) Tj ET /X Do", "/AA<</O 9 0 R>>/Annots[13 0 R]", "/OpenAction 9 0 R/Names<</JavaScript<</Names[(a) 9 0 R]>>>>");
    source.Add("<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>");
    source.AddStream("/Type/XObject/Subtype/Form/BBox[0 0 9 9]/AA<</O 9 0 R>>/Resources<</XObject<</X 6 0 R>>>>", "/X Do");    // draws itself
    source.AddStream("/Type/XObject/Subtype/Image/Width 1/Height 1/F(//evil/share)", "");
    source.AddStream("/Type/XObject/Subtype/PS", "evil-showpage");
    source.Add("<</S/JavaScript/JS(app.alert\\(1\\))>>");
    source.Add("<</Type/Page/Contents 4 0 R/Marker(evil-page)>>");
    source.Add("<</ShadingType 2/ColorSpace/DeviceRGB/Coords[0 0 1 1]/JS(evil-script)/AA<</O 9 0 R>>/Function<</FunctionType 2/N 1/Domain[0 1]>>>>");
    source.Add("<</PatternType 2/Shading<</ShadingType 2/AA<</O 9 0 R>>/URI(evil-address)>>>>");
    source.Add("<</Type/Annot/Subtype/Link/Rect[0 0 9 9]/A<</S/Launch/F(evil.exe)>>>>");
    const Built built = Build("![p](" + folder.Put(source.Write()) + ")\n", folder.Options());
    if (!built.ok || built.failed != 0 || !built.Shows("(painted)") || !built.Shows("/FunctionType 2")) return Fail("a page with much to leave out");
    for (const char* word : { "JavaScript", "app.alert", "evil", "Launch", "/JS", "/URI" }) {
        if (built.Shows(word)) return Fail(std::string("a copy with ") + word);
    }
    // The font may be called so; nothing else has the key.
    if (CountOccurrences(built.pdf, "/AA ") != 2) return Fail("a copy with additional actions");

    // Whatever stands where fonts, pictures or states are expected, by reference or not: only these are copied.
    const char* const things[] = {
        "<</Type/Action/S/JavaScript/JS(evil)>>", "<</S/Launch/F(evil)/Win<</F(evil)>>/Next 7 0 R>>", "<</S/URI/URI(evil)>>", "<</S/Named/N/Print>>",
        "<</S/Hide/T(evil)/H true>>", "<</Type/Filespec/F(evil)/UF(evil)/EF<</F 6 0 R>>>>", "<</EF 5 0 R/JS 7 0 R/OpenAction 7 0 R/AA<</O 7 0 R>>>>",
        "<</Names<</JavaScript<</Names[(evil)7 0 R]>>>>/AcroForm<</XFA(evil)>>/URI<</Base(evil)>>>>", "[7 0 R(evil)]", "(evil)", "/JavaScript",
    };
    for (const char* category : { "Font", "XObject", "ExtGState", "ColorSpace", "Pattern", "Shading", "Properties" }) {
        for (const char* thing : things) {
            for (const std::string& resources : { std::string("/") + category + " 5 0 R", std::string("/") + category + thing,
                     std::string("/") + category + "<</X 5 0 R/Y 6 0 R/Z 1 0 R/P 3 0 R/Q 8 0 R>>" }) {
                Source page = OnePage(resources + "/Font<</F 5 0 R>>/XObject<</E 6 0 R/Q 8 0 R>>", "(painted) pop", "",
                    "/Names<</JavaScript<</Names[(evil)7 0 R]>>>>/AcroForm<</XFA(evil)>>");
                page.Add(thing);
                page.AddStream("/Type/EmbeddedFile/Subtype/application#2Foctet-stream", "evil attachment");
                page.Add("<</Type/Action/S/JavaScript/JS(evil)>>");
                page.AddStream("/Type/XObject/Subtype/PS", "evil showpage");
                const Built copy = Build("![p](" + folder.Put(page.Write()) + ")\n", folder.Options());
                if (!copy.ok || copy.failed != 0 || !copy.Shows("(painted)")) return Fail(std::string("a page with a wrong ") + category);
                for (const char* word : { "evil", "/JS", "JavaScript", "/Launch", "/EmbeddedFile", "/Filespec", "/OpenAction", "/URI", "/AA", "/Named ",
                                          "/Hide", "/XFA", "/AcroForm", "/PS" }) {
                    if (copy.Shows(word)) return Fail(std::string("a copy with ") + word + " by way of /" + category + ": " + thing);
                }
            }
        }
    }
    return true;
}

bool CheckAppearances(Folder& folder) {
    Source source = OnePage("", "0 0 9 9 re f", "/Annots[5 0 R 6 0 R 7 0 R]");
    source.Add("<</Type/Annot/Subtype/Widget/FT/Btn/AS/On/Rect[50 20 90 40]/AP<</N<</On 8 0 R/Off 9 0 R>>>>>>");
    source.Add("<</Type/Annot/Subtype/Stamp/F 2/Rect[0 0 9 9]/AP<</N 10 0 R>>>>");
    source.Add("<</Type/Annot/Subtype/Popup/Rect[0 0 9 9]/AP<</N 10 0 R>>>>");
    source.AddStream("/Subtype/Form/BBox[0 0 10 20]/Matrix[0 1 -1 0 0 0]", "(ticked) pop");    // a quarter turn: 20 wide, 10 high
    source.AddStream("/Subtype/Form/BBox[0 0 10 10]", "(empty) pop");
    source.AddStream("/Subtype/Form/BBox[0 0 10 10]", "(hidden) pop");
    const Built built = Build("![p](" + folder.Put(source.Write()) + ")\n", folder.Options());
    if (!built.ok || !built.Shows("(ticked)") || built.Shows("(empty)") || built.Shows("(hidden)")) return Fail("the fields of a page");
    // Compressed, as all content the copy writes itself.
    std::string packed;
    const size_t form = built.pdf.find("/Look0 ");
    const size_t data = built.pdf.find("stream\n", form) + 7;
    if (form == std::string::npos ||
        Inflated(std::string_view(built.pdf).substr(data, built.pdf.find("\nendstream", data) - data), packed, 1000) !=
            RayoMd::Inflate::Result::Ok) {
        packed = built.pdf.substr(data, 200);
    }
    if (packed.find("/Page Do\nq 2 0 0 2 90 20 cm /Look0 Do Q\n") == std::string::npos) return Fail("where a field stands");
    // Viewers draw a field whose picture is not called a form.
    source.objects[7] = "<</BBox[0 0 10 20]/Length 12>>\nstream\n(ticked) pop\nendstream";
    const Built unnamed = Build("![p](" + folder.Put(source.Write()) + ")\n", folder.Options());
    const size_t field = unnamed.pdf.find("(ticked)");
    return (unnamed.ok && field != std::string::npos && unnamed.pdf.rfind("/Subtype /Form", field) > unnamed.pdf.rfind(" obj", field)) ||
        Fail("a field whose picture is not called a form");
}

bool CheckRefused(Folder& folder) {
    const auto shows = [&](const Source& source, const std::string& trailer = std::string()) {
        const Built built = Build("![p](" + folder.Put(source.Write(trailer)) + ")\n", folder.Options());
        return built.ok && built.failed == 0 && built.Shows("(painted)");
    };
    if (shows(OnePage("", "(painted)"), "/Encrypt<</Filter/Standard/V 1/R 2/O()/U()/P -4>>")) return Fail("an encrypted file");

    const auto layered = [](const char* configuration, const char* properties) {
        Source source = OnePage(std::string("/Properties<</L ") + properties + ">>", "/OC /L BDC (painted) EMC", "",
            std::string("/OCProperties<</OCGs[5 0 R 6 0 R]/D<<") + configuration + ">>>>");
        source.Add("<</Type/OCG/Name(one)>>");
        source.Add("<</Type/OCG/Name(two)>>");
        source.Add("<</Type/OCMD/OCGs[5 0 R 6 0 R]>>");
        return source;
    };
    if (!shows(layered("", "5 0 R")) || !shows(layered("/OFF[6 0 R]", "5 0 R")) || !shows(layered("/BaseState/OFF/ON[5 0 R]", "5 0 R"))) {
        return Fail("a layer that is on");
    }
    if (shows(layered("/OFF[5 0 R]", "5 0 R")) || shows(layered("/BaseState/OFF", "5 0 R")) || shows(layered("/OFF[6 0 R]", "7 0 R"))) {
        return Fail("a layer that is off");
    }
    // Hidden by a policy, an expression or an automatic state, all layers on or not.
    for (const char* membership : { "<</Type/OCMD/OCGs[5 0 R]/P/AllOff>>", "<</Type/OCMD/OCGs 5 0 R/P/AnyOff>>", "<</Type/OCMD/VE[/Not 5 0 R]>>" }) {
        if (shows(layered("", membership))) return Fail(std::string("content of ") + membership);
    }
    if (shows(layered("/OFF[5 0 R]", "<</Type/OCMD/VE[/And 5 0 R]>>"))) return Fail("an expression of a layer that is off");
    if (!shows(layered("", "<</Type/OCMD/OCGs[5 0 R 6 0 R]/P/AnyOn>>"))) return Fail("a membership in layers that are on");
    Source renamed = layered("/OFF[5 0 R]", "8 0 R");
    renamed.Add("5 0 R");
    if (shows(renamed)) return Fail("a layer that is off, by another number");
    Source automatic = layered("/AS[<</Event/View/Category[/View]/OCGs[5 0 R]>>]", "5 0 R");
    automatic.objects[4] = "<</Type/OCG/Name(one)/Usage<</View<</ViewState/OFF>>>>>>";
    if (shows(automatic)) return Fail("a layer that viewers switch off");
    // A picture whose own layer hides it is left out, where that is certain, and the page shown without it.
    const auto pictured = [](const char* configuration, const char* layer) {
        Source source = OnePage("/XObject<</X 7 0 R>>", "(painted) /X Do", "",
            std::string("/OCProperties<</OCGs[5 0 R 6 0 R]/D<<") + configuration + ">>>>");
        source.Add("<</Type/OCG/Name(one)/Usage<</View<</ViewState/OFF>>>>>>");
        source.Add("<</Type/OCG/Name(two)>>");
        source.AddStream(std::string("/Subtype/Form/BBox[0 0 9 9]/OC ") + layer, "(layered)");
        return source;
    };
    const struct { const char* configuration; const char* layer; char expected; } pictures[] = {    // shown, left out, refused
        { "", "5 0 R", 's' }, { "/OFF[5 0 R]", "5 0 R", 'l' }, { "/OFF[6 0 R]", "5 0 R", 's' },
        { "", "<</OCGs[5 0 R]/P/AllOff>>", 'l' }, { "/OFF[6 0 R]", "<</OCGs[5 0 R 6 0 R]/P/AllOff>>", 'l' },
        { "", "<</OCGs 5 0 R/P/AnyOff>>", 'l' }, { "/OFF[6 0 R]", "<</OCGs[5 0 R 6 0 R]/P/AllOn>>", 'l' },
        { "/OFF[5 0 R 6 0 R]", "<</OCGs[5 0 R 6 0 R]>>", 'l' }, { "/OFF[5 0 R]", "<</OCGs[5 0 R]/P/AllOff>>", 'r' },
        { "", "<</OCGs[5 0 R]/VE[/Not 5 0 R]>>", 'r' }, { "/AS[<</Event/View>>]", "5 0 R", 'r' }, { "", "<</P/AllOff>>", 'r' },
    };
    for (const auto& item : pictures) {
        const Built built = Build("![p](" + folder.Put(pictured(item.configuration, item.layer).Write()) + ")\n", folder.Options());
        const char found = built.failed != 0 ? 'r' : built.Shows("(layered)") ? 's' : built.Shows("(painted)") ? 'l' : '?';
        if (!built.ok || found != item.expected) return Fail(std::string("a picture of the layer ") + item.layer + " with " + item.configuration);
    }
    // Lines before the header, as servers write them; and a picture that has the word in it.
    const std::string whole = OnePage("", "(painted)").Write();
    for (const size_t before : { size_t(0), size_t(867), size_t(2000) }) {
        const std::string warning = ("<br />\n<b>Warning</b>: " + std::string(2000, 'x')).substr(0, before);
        const Built built = Build("![p](" + folder.Put(warning + whole) + ")\n", folder.Options());
        if (!built.ok || built.Shows("(painted)") != (before < 1000)) return Fail("a file with text before its header");
    }
    const std::string drawing = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"9\" height=\"9\"><!-- %PDF-1.7 --><rect width=\"9\" height=\"9\"/></svg>";
    const Built svg = Build("![p](" + folder.Put(drawing) + ")\n", folder.Options());
    return (svg.ok && svg.failed == 0) || Fail("an SVG that speaks of a PDF");
}

// Nothing in a page's operators reaches the state around the form it becomes: what they leave open is closed, what closes
// nothing is blanked. A stream that is balanced lies in the copy as in its file.
bool CheckBalanced(Folder& folder) {
    const struct { std::string content, expected; } cases[] = {
        { "q Q Q Q 1 0 0 RG", "q Q     1 0 0 RG" },
        { "q q 0 g", "q q 0 g\n Q Q" },
        { "BT /F 9 Tf", "BT /F 9 Tf\n ET" },
        { "BX q /P <</MCID 0>> BDC BT", "BX q /P <</MCID 0>> BDC BT\n ET EMC EX Q" },
        { "/P BMC EMC EMC ET EX 0 g", "/P BMC EMC           0 g" },
        { "1 0 0 0Q 0 g", "1 0 0 0  0 g" },
        { "q (Q \\) Q) Tj <51> Tj /Q gs % Q\nQ 0 g", "q (Q \\) Q) Tj <51> Tj /Q gs % Q\nQ 0 g" },
        { "[q Q 1] 0 d Q 0 g", "[    1] 0 d   0 g" },
        { "q /P <</A Q /B [1 2", "q /P <</A   /B [1 2\n ] >> Q" },
        { "q (never", "q \n Q" },
        { "q <51 Q", "q \n Q" },
        { "q % Q", "q % Q\n Q" },
        { "BI /W 1 ID x Q EI Q 0 g", "BI /W 1 ID x Q EI   0 g" },
        { "0 g BI /W 1 ID x Q", "0 g BI /W 1 ID x Q\nEI" },
        { "q BI /W 1 ID xEI Q 1 0 0 rg", "q BI /W 1 ID xEI Q 1 0 0 rg" },    // the EI right behind the data
        { "q BI /W 1 ID xEI Q Q Q BI /W 1 ID yEI Q 0 g", "q BI /W 1 ID xEI Q     BI /W 1 ID yEI   0 g" },
        { "q BI /W Q", "q \n Q" },
    };
    for (const auto& item : cases) {
        // As the page's content, in one stream or two, and as each kind of stream it names.
        Source split = OnePage("", item.content);
        split.AddStream("", "");
        split.objects[2].replace(split.objects[2].find("4 0 R"), 5, "[4 0 R 5 0 R]");
        Source packed = OnePage("", "");
        const std::string data = Deflated(item.content);
        packed.objects[3] = "<</Filter/FlateDecode/DecodeParms<</Predictor 1>>/Length " + std::to_string(data.size()) + ">>\nstream\n" + data + "\nendstream";
        std::vector<Source> sources = { OnePage("", item.content), split, packed };
        const struct { const char* resources; const char* page; const char* entries; } places[] = {
            { "/XObject<</X 5 0 R>>", "", "/Subtype/Form/BBox[0 0 9 9]" },
            { "/Pattern<</X 5 0 R>>", "", "/PatternType 1/PaintType 1/TilingType 1/BBox[0 0 9 9]/XStep 9/YStep 9/Resources<<>>" },
            { "/Font<</X<</Subtype/Type3/FontBBox[0 0 1 1]/FontMatrix[1 0 0 1 0 0]/CharProcs<</a 5 0 R>>/Encoding<<>>/Resources<<>>>>>>", "", "" },
            { "", "/Annots[<</Subtype/Widget/Rect[0 0 9 9]/AP<</N 5 0 R>>>>]", "/BBox[0 0 9 9]" },
        };
        for (const auto& place : places) {
            sources.push_back(OnePage(place.resources, "0 g", place.page));
            sources.back().AddStream(place.entries, item.content);
            sources.push_back(OnePage(place.resources, "0 g", place.page));
            sources.back().AddStream(std::string(place.entries) + "/Filter/FlateDecode", data);
        }
        for (const Source& source : sources) {
            const Built built = Build("![p](" + folder.Put(source.Write()) + ")\n", folder.Options());
            const bool same = item.content == item.expected && built.Shows("stream\n" + data + "\nendstream");
            // But for line feeds, as the parts of a content have one before each.
            const auto plain = [](std::string text) {
                text.erase(std::remove(text.begin(), text.end(), '\n'), text.end());
                return text;
            };
            const bool own = plain(built.pdf).find("stream" + plain(item.expected) + "endstream") != std::string::npos;
            if (!built.ok || built.failed != 0 || (!same && !own)) {
                return Fail("the operators " + item.content + " in place " + std::to_string(&source - sources.data()));
            }
        }
    }
    return true;
}

// However the pass over the operators finds the bytes it stops at, it does the same to a text and charges as much for it.
bool CheckScanForms() {
    using namespace TinyPdf::Internal;
    const char* const parts[] = { "q", "Q", " ", "\n", "BT", "ET", "BX", "EX", "BMC", "BDC", "EMC", "BI", "ID", " ID ", "EI", " EI ", "(", ")",
        "\\", "<", ">", "<<", ">>", "[", "]", "%", "/", "1", "-.5", "F", "Tj", "k", "K", "PS", "Do", "I", "/I true", "/Artifact", "/Device#43MYK",
        "\xFF", "Y", "_", "\r", "{", "}", "x", "1 0 0 1 72 720 cm", "(a longer text without a way out of it, nor any need for one) Tj" };
    uint32_t state = 1;
    const auto next = [&state](size_t below) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state % below;
    };
    size_t changed = 0, refused = 0;
    for (int i = 0; i < 40000; i++) {
        std::string text;
        for (size_t left = next(i % 4 == 0 ? 120 : 12); left-- > 0;) text += parts[next(sizeof(parts) / sizeof(parts[0]))];
        for (const PdfPageRule rule : { PdfPageRule::Any, PdfPageRule::Archive, PdfPageRule::ArchiveTagged }) {
            const auto scan = [&](std::string& content, ScanForm form, uint64_t& work) {
                RayoPdf::Account account{ UINT64_MAX, SIZE_MAX, SIZE_MAX };
                RayoPdf::Budget budget(UINT64_MAX, SIZE_MAX, account, nullptr);
                const ScannedOperators scanned = ScanOperators(content, rule, budget, form);
                work = account.work;
                return scanned;
            };
            std::string expected = text;
            uint64_t expectedWork = 0;
            const ScannedOperators one = scan(expected, ScanForm::Scalar, expectedWork);
            changed += one.changed;
            refused += one.refused;
            for (const ScanForm form : { ScanForm::Sse2, ScanForm::Avx2 }) {
                if (form > BestScanForm()) break;
                std::string content = text;
                uint64_t work = 0;
                const ScannedOperators other = scan(content, form, work);
                if (content != expected || other.changed != one.changed || other.refused != one.refused || work != expectedWork) {
                    return Fail("the operators " + text + " read " + std::to_string(static_cast<int>(form)));
                }
            }
        }
    }
    return (changed > 10000 && refused > 10000) || Fail("operators that need nothing");
}

// PDF/A and PDF/UA take a page only from a file that says it is PDF/A, and only what they allow.
bool CheckArchive(Folder& folder) {
    struct Case {
        const char* what;
        std::string metadata;
        std::string content;
        std::string glyph;
        std::string state;
        bool archive, tagged;
    };
    const std::string a = "<pdfaid:part>2</pdfaid:part><pdfaid:conformance>U</pdfaid:conformance>";
    const std::string plain = "BT /F1 9 Tf (g) Tj ET";
    const Case cases[] = {
        { "a PDF/A-2u file", a, plain, "0 0 9 9 re f", "", true, true },
        { "a PDF/A-1b file", "<x pdfaid:part=\"1\" pdfaid:conformance='B'/>", plain, "", "", true, false },
        { "a PDF/UA file", "<x pdfaid:part=\"3\" pdfaid:conformance='B' pdfuaid:part='1'/>", plain, "", "", true, true },
        { "a file that says nothing", "", plain, "", "", false, false },
        { "a PDF/A-4 file", "<pdfaid:part>4</pdfaid:part>", plain, "", "", false, false },
        { "colours in CMYK", a, "0 0 0 1 k " + plain, "", "", false, false },
        { "a colour space in CMYK", a, "/DeviceCMYK cs " + plain, "", "", false, false },
        { "a k that is text", a, "BT /F1 9 Tf ( 1 k \\) k) Tj ET % k\n", "", "", true, true },
        { "a k in an inline image", a, "BI /W 1 /H 1 ID \xFF k \x01 EI " + plain, "", "", true, true },
        { "a glyph in CMYK", a, plain, "1 0 0 0 K", "", false, false },
        { "a transfer function", a, plain, "", "/TR/Identity", false, false },
        { "artifacts", a, "/Artifact BMC EMC " + plain, "", "", true, false },
        { "artifacts written otherwise", a, "/Art#69fact BMC EMC " + plain, "", "", true, false },
        { "a colour space written otherwise", a, "/Device#43MYK cs " + plain, "", "", false, false },
        { "an interpolated inline image", a, "BI /W 1 /H 1 /I true ID x EI " + plain, "", "", false, false },
        { "an inline image that is not", a, "BI /W 1 /I false /H 1 ID x EI /I true " + plain, "", "", true, true },
        { "an operator right behind its number", a, "1 0 0 0k " + plain, "", "", false, false },
        { "colours that look like an image's data", a, "ID 1 0 0 0 k 9 9 9 9 re f EI " + plain, "", "", false, false },
        { "an image's end that some see sooner", a, "/P <</X BI>> BDC EMC ID 1 0 0 0 k 9 9 9 9 re f EI " + plain, "", "", false, false },
        { "an image in an array", a, "[BI] ID 1 0 0 0 k 9 9 9 9 re f EI " + plain, "", "", false, false },
        { "an image's data with an end in it", a, "BI /W 1 /H 1 ID xEI 1 0 0 0 k 9 9 9 9 re f EI " + plain, "", "", false, false },
        { "artifacts that look like an image's data", a, "ID /Artifact BMC EMC EI " + plain, "", "", true, false },
    };
    for (const Case& item : cases) {
        Source source = OnePage("/Font<</F1 5 0 R>>/ExtGState<</G<</CA 1" + item.state + ">>>>", item.content + " (painted) pop", "", "/Metadata 6 0 R");
        source.Add("<</Type/Font/Subtype/Type3/FontBBox[0 0 9 9]/FontMatrix[.1 0 0 .1 0 0]/Encoding<</Differences[103/g]>>/FirstChar 103"
                   "/LastChar 103/Widths[9]/CharProcs<</g 7 0 R>>/Resources<<>>>>");
        source.AddStream("/Type/Metadata/Subtype/XML", item.metadata);
        source.AddStream("", "9 0 d0 " + item.glyph);
        const std::string markdown = "![p](" + folder.Put(source.Write()) + ")\n";
        // In this order: what one kind of document refuses, the next one in the process is not refused.
        PdfOptions options = folder.Options();
        for (const int kind : { 2, 1, 0, 2 }) {
            options.pdfa = kind == 1;
            options.pdfua = kind == 2;
            const Built built = Build(markdown, options);
            const bool expected = kind == 0 || (kind == 1 ? item.archive : item.tagged);
            if (built.error == TinyPdf::BuildError::PdfaFontUnavailable) {
                if (std::getenv("CI") != nullptr) return Fail("no font for PDF/A");
                std::cerr << "skipped the pages in a PDF/A: no font for it here" << std::endl;
                return true;
            }
            if (!built.ok) return Fail(std::string("no PDF/A or PDF/UA with ") + item.what);
            if (built.Shows("(painted)") != expected || built.failed != (expected ? 0u : 1u)) return Fail(std::string("PDF/A and ") + item.what);
        }
    }
    // Every font embedded, though the file says it is PDF/A, whether or not the font says it is one, and whatever else names it
    // first.
    for (const char* resources : { "/Font<</F1 5 0 R>>", "/ExtGState<</G<</Font[5 0 R 9]>>>>", "/ExtGState<</G<</CA 1/Function 5 0 R>>>>/Font<</F1 5 0 R>>" }) {
        for (const char* type : { "/Type/Font", "" }) {
            Source source = OnePage(resources, "(painted) pop", "", "/Metadata 6 0 R");
            source.Add(std::string("<<") + type + "/Subtype/Type1/BaseFont/Helvetica>>");
            source.AddStream("", a);
            PdfOptions options = folder.Options();
            options.pdfa = true;
            if (Build("![p](" + folder.Put(source.Write()) + ")\n", options).failed != 1) return Fail("PDF/A and a font that is not embedded");
        }
    }
    return true;
}

// The most memory the process had since the last call, in MiB, where Linux tells; else 0.
size_t PeakSinceLast() {
    size_t peak = 0;
#ifdef __linux__
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);) {
        if (line.compare(0, 6, "VmHWM:") == 0) peak = std::strtoull(line.c_str() + 6, nullptr, 10) >> 10;
    }
    std::ofstream("/proc/self/clear_refs") << "5";
#endif
    return peak;
}

// "N" in `text` is the number, from 1 on.
std::string Numbered(int count, const std::string& text, int first = 1) {
    std::string all;
    const size_t mark = text.find('N');
    for (int i = first; i < first + count; i++) all += text.substr(0, mark) + std::to_string(i) + text.substr(mark + 1);
    return all;
}

// Files made to have something done again and again: each took between seconds and hours, or gigabytes, before there was one
// budget for all of it (pdf_read/budget.h).
struct Hostile {
    const char* what;
    std::string bytes;
};
std::vector<Hostile> HostileFiles() {
    std::vector<Hostile> files;
    const std::string header = "%PDF-1.7\n";
    // Read to the end of the file for every object, or searched to it.
    files.push_back({ "streams without an end", header + Repeated(500000, "stream\n") });
    files.push_back({ "open strings", header + Numbered(100000, "N 0 obj(\n") });
    files.push_back({ "open hexadecimal strings", header + Numbered(100000, "N 0 obj<a\n") });
    files.push_back({ "open dictionaries", header + Numbered(100000, "N 0 obj<</A\n") });
    files.push_back({ "open comments", header + Numbered(100000, "N 0 obj<<>>%") });
    files.push_back({ "trailers in comments", header + "1 0 obj<<>>endobj\n" + Repeated(500000, "trailer%") });
    {
        std::string blanks = header + std::string(4 << 20, ' ') + "1 0 obj<<>>endobj\n";
        const size_t table = blanks.size();
        blanks += "xref\n0 100001\n0000000000 65535 f \n";
        for (int i = 0; i < 100000; i++) blanks += std::to_string(1000000009 + i).replace(0, 1, "0") + " 00000 n \n";
        files.push_back({ "objects behind blanks", blanks + "trailer<</Root 1 0 R>>\nstartxref\n" + std::to_string(table) + "\n%%EOF" });
    }
    files.push_back({ "subsections of one entry", header + "xref\n" + Numbered(300000, "N 1\n0000000009 00000 n \n") +
        "trailer<</Root 1 0 R>>\nstartxref\n9\n%%EOF" });

    // Streams decoded again and again, whose cost is not in what they give.
    const std::string zeros = Deflated(std::string(64 << 20, '\0'));
    const auto contents = [](const std::string& entries, const std::string& data) {
        Source source = OnePage("", "");
        const size_t at = source.objects[2].find("/Contents 4 0 R");
        source.objects[2].replace(at, 15, "/Contents[" + Repeated(200000, "5 0 R ") + "]");
        source.AddStream(entries, data);
        return source.Write();
    };
    files.push_back({ "a predictor of long rows",
        contents("/Filter/FlateDecode/DecodeParms<</Predictor 12/Columns 268435455/Colors 8/BitsPerComponent 1>>", Deflated("\0q Q")) });
    files.push_back({ "a filter that fails after another", contents("/Filter[/FlateDecode/FlateDecode]", zeros) });
    files.push_back({ "hexadecimal blanks", contents("/Filter/ASCIIHexDecode", std::string(4 << 20, ' ')) });
    {
        std::string tables = header + std::string(502, ' ');
        const size_t blanks = header.size();
        tables += "9 0 obj\n<</Type/XRef/W[1 0 0]/Size 9/Filter/FlateDecode/Index[1 67108864]/Length " + std::to_string(zeros.size()) + ">>\nstream\n" +
            zeros + "\nendstream\nendobj\n";
        size_t previous = 0;
        for (size_t i = 0; i < 500; i++) {
            const size_t at = tables.size();
            tables += "xref\n0 0\ntrailer\n<</Root 1 0 R/XRefStm " + std::to_string(blanks + i) +
                (i != 0 ? "/Prev " + std::to_string(previous) : std::string()) + ">>\n";
            previous = at;
        }
        files.push_back({ "tables with one stream", tables + "startxref\n" + std::to_string(previous) + "\n%%EOF" });
    }

    // Memory: a byte that is a value of 32, and one string for a thousand objects.
    const auto packed = [&](const std::string& states, int objects, const std::string& data, int pages) {
        std::string index;
        for (int i = 0; i < objects; i++) index += std::to_string(5000 + i) + " 0 ";
        std::string file = header + "1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj 2 0 obj<</Type/Pages/Resources<</ExtGState<<" + states +
            ">>>>/Kids[" + Numbered(pages, "N 0 R ", 10) + "]>>endobj\n" + Numbered(pages, "N 0 obj<</Type/Page/Parent 2 0 R>>endobj\n", 10);
        const std::string body = Deflated(index + data);
        return file + "4 0 obj\n<</Type/ObjStm/N " + std::to_string(objects) + "/First " + std::to_string(index.size()) + "/Filter/FlateDecode/Length " +
            std::to_string(body.size()) + ">>\nstream\n" + body + "\nendstream\nendobj\ntrailer<</Root 1 0 R>>";
    };
    files.push_back({ "an array of empty names", packed("/G 5000 0 R", 1, "[" + std::string(48 << 20, '/') + "]", 1) });
    files.push_back({ "objects with one string", packed(Numbered(1000, "/G N 0 R ", 5000), 1000, "(" + std::string(20 << 20, 'x') + ")", 1) });
    files.push_back({ "objects before one run of blanks", packed(Numbered(50000, "/G N 0 R ", 5000), 50000, "7" + std::string(8 << 20, ' '), 1) });
    files.push_back({ "pages with one large object", packed("/G 5000 0 R", 1, "<</LW(" + std::string(32 << 20, 'x') + ")>>", 1000) });

    // Dictionaries searched for everything that leads to them.
    const std::string large = "<<" + Numbered(100000, "/KN 0") + "/Type/Page/Contents 5 0 R/Subtype/Widget/Rect[0 0 1 1]>>";
    {
        Source source = Pages(1);
        source.objects[1] = "<</Type/Pages/Kids[" + Repeated(300000, "4 0 R ") + "]>>";
        source.objects[3] = large;
        files.push_back({ "a large page many times", source.Write() });
    }
    {
        Source source = OnePage("", "");
        const std::string images = Deflated(Repeated(1000000, "BI ID xEI\n"));
        source.objects[3] = "<</Filter/FlateDecode/Length " + std::to_string(images.size()) + ">>\nstream\n" + images + "\nendstream";
        files.push_back({ "a million images with no EI alone", source.Write() });
    }
    {
        Source source = OnePage("/Properties<<" + Numbered(100000, "/LN 7 0 R ") + ">>", "", "/Annots[" + Repeated(200000, "5 0 R ") + "]",
            "/OCProperties<</D<</OFF[8 0 R]>>>>");
        source.Add(large);
        source.Add("<</Type/OCG>>");
        source.Add("<</Type/OCMD/OCGs[" + Repeated(100000, "6 0 R ") + "]>>");
        source.Add("<</Type/OCG>>");
        files.push_back({ "fields and layers", source.Write() });
    }
    {
        Source source = OnePage("/ExtGState<<" + Numbered(8000, "/G N 0 R ", 6) + ">>", "");
        source.Add(large);
        for (int i = 0; i < 8000; i++) source.Add("5 0 R");
        files.push_back({ "many names of a large dictionary", source.Write() });
    }
    // Streams that lie in one another: each to the one endstream.
    files.push_back({ "streams in one another", header + "1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj 2 0 obj<</Type/Pages/Kids[3 0 R]>>endobj "
        "3 0 obj<</Type/Page/Resources<</XObject<<" + Numbered(20000, "/X N 0 R", 4) + ">>>>>>endobj\n" +
        Numbered(20000, "N 0 obj<</Subtype/Form/Length 9 0 R>>stream\n", 4) + "endstream endobj trailer<</Root 1 0 R>>" });
    files.push_back({ "deep arrays", OnePage("/ExtGState<</G<</D " + std::string(100000, '[') + std::string(100000, ']') + ">>>>", "").Write() });
    return files;
}

bool CheckHostile(Folder& folder) {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    constexpr double kSeconds = 60.0;
    constexpr size_t kMebibytes = 8192;
#else
    constexpr double kSeconds = 4.0;    // an export takes less than one; this is for a slow machine
    constexpr size_t kMebibytes = 250;  // at most 127
#endif
    for (const Hostile& file : HostileFiles()) {
        const std::string name = folder.Put(file.bytes);
        PeakSinceLast();
        const size_t before = PeakSinceLast();    // the list of files among it
        const std::clock_t start = std::clock();
        const Built built = Build("![p](" + name + "#pages=1-)\n\n![q](" + name + ")\n", folder.Options());
        const double seconds = static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC;
        const size_t peak = PeakSinceLast(), memory = peak - std::min(peak, before);
        if (!built.ok || seconds > kSeconds || memory > kMebibytes) {
            return Fail(std::string("a hostile file, ") + file.what + ": " + std::to_string(seconds) + " s, " + std::to_string(memory) + " MiB");
        }
    }
    return true;
}

// The files of a document share one account: many small ones cannot take together what one may not, whichever of them a
// process saw before, in a book too; and the limit on copies is no obstacle to honest text.
bool CheckAccount(Folder& folder) {
    // About 13 MiB of values, kept though they are found to be no graphics state, in 2 KB; the page is shown.
    const std::string index = "5000 0 ";
    const std::string body = Deflated(index + "[" + std::string(410000, '/') + "]");
    // An array that does not end, for which nothing is kept.
    const std::string open = Deflated(index + "[" + std::string(1000000, '/'));
    const auto bytes = [&](const std::string& values, int number) {
        Source source = OnePage("/ExtGState<</G 5000 0 R>>", "(file-" + std::to_string(number) + ")");
        source.Add("<</Type/ObjStm/N 1/First " + std::to_string(index.size()) + "/Filter/FlateDecode/Length " + std::to_string(values.size()) +
            ">>\nstream\n" + values + "\nendstream");
        const std::string whole = source.Write();
        return whole.substr(0, whole.rfind("xref\n0")) + "trailer<</Root 1 0 R>>";
    };
    const auto file = [&](const std::string& values, int number) { return folder.Put(bytes(values, number)); };
    constexpr int kFiles = 30;
    std::string markdown;
    std::string last;
    TinyPdf::Book book;
    book.directory = folder.path.u8string();
    for (int i = 1; i <= kFiles; i++) {
        last = "![p](" + file(body, i) + ")\n\n";
        markdown += last;
        TinyPdf::BookChapter chapter;
        chapter.markdown = last;
        chapter.path = (folder.path / ("c" + std::to_string(i) + ".md")).u8string();
        book.chapters.push_back(chapter);
    }
    markdown += "![p](" + folder.Put(OnePage("", "(small)").Write()) + ")\n";
    const Built built = Build(markdown, folder.Options());
    const int shown = kFiles - static_cast<int>(built.failed);
    if (!built.ok || shown < 15 || shown > 20 || !built.Shows("(small)")) return Fail("the memory of many files: " + std::to_string(shown) + " shown");
    for (int i = 1; i <= kFiles; i++) {
        if (built.Shows("(file-" + std::to_string(i) + ")") != (i <= shown)) return Fail("which of many files are shown");
    }
    if (Build(last, folder.Options()).failed != 0) return Fail("a file after a document that had no memory left for it");
    if (Build(markdown, folder.Options()).pdf != built.pdf) return Fail("many files a second time");
    std::string pdf;
    const TinyPdf::BuildResult result = TinyPdf::BuildBookPdf(book, PdfOptions(), pdf);
    if (!result.Ok() || static_cast<int>(result.failedImages) != kFiles - shown) return Fail("many files in a book");

#if defined(__linux__) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
    std::string opened;
    for (int i = 0; i < 40; i++) opened += "![p](" + file(open, 100 + i) + ")\n\n";
    PeakSinceLast();
    const size_t before = PeakSinceLast();
    const Built many = Build(opened, folder.Options());
    const size_t after = PeakSinceLast();
    if (!many.ok || !many.Shows("(file-109)") || after > before + 200) return Fail("arrays without an end: " + std::to_string(after - before) + " MiB");
#endif

    // Files that use up their work: the account ends before they do, and an honest one brings what it needs.
    using TinyPdf::Internal::PdfFile;
    const auto openFile = [](const std::string& bytesOf, const std::shared_ptr<RayoPdf::Account>& on) {
        return PdfFile::Open(std::make_shared<const std::vector<uint8_t>>(bytesOf.begin(), bytesOf.end()), TinyPdf::Internal::PdfPageRule::Any, on);
    };
    const auto account = PdfFile::NewAccount();
    Source spender = OnePage("", "");
    spender.objects[2] = "<</Type/Page/MediaBox[0 0 9 9]/Contents[" + Repeated(12000, "5 0 R ") + "]>>";
    spender.AddStream("/Filter/ASCII85Decode", std::string(3000, ' ') + "~>");
    double width = 0.0, height = 0.0;
    for (int i = 0; i < 30; i++) {
        const auto spent = openFile(spender.Write(), account);
        if (spent != nullptr && spent->Look(0, width, height)) return Fail("a file that uses up its work");
    }
    if (account->work > uint64_t(1) << 27) return Fail("the work of many files");
    // A stream of 8 KB that inflates to 8 MB and fails in its second filter, named again and again: a small file ends soon.
    const auto third = PdfFile::NewAccount();
    const uint64_t whole = third->work;
    Source again = OnePage("", "");
    again.objects[2] = "<</Type/Page/MediaBox[0 0 9 9]/Contents[" + Repeated(1000, "5 0 R ") + "]>>";
    again.AddStream("/Filter[/FlateDecode/FlateDecode]", Deflated(std::string(8 << 20, '\0')));
    const auto failing = openFile(again.Write(), third);
    if (failing != nullptr) failing->Look(0, width, height);
    if (third->work + (uint64_t(1) << 25) < whole) return Fail("the work of a small file");
    // So does each byte the scan of operators stops at, long before it is through with them.
    Source noted = OnePage("", "");
    noted.objects[3] = "<</Filter/FlateDecode/Length ";
    const std::string brackets = Deflated(std::string(5 << 20, '['));
    noted.objects[3] += std::to_string(brackets.size()) + ">>\nstream\n" + brackets + "\nendstream";
    const auto scanned = openFile(noted.Write(), PdfFile::NewAccount());
    if (scanned == nullptr || scanned->Look(0, width, height)) return Fail("the work of reading operators");
    // Values cost work, also those of an array that is given up: a byte is one here.
    const auto second = PdfFile::NewAccount();
    for (int i = 0; i < 20; i++) {
        const auto reader = openFile(bytes(open, i), second);
        if (reader != nullptr) reader->Look(0, width, height);
    }
    if (second->work > uint64_t(1) << 27) return Fail("the work of reading many values");
    const auto honest = openFile(Pages(20).Write(), account);
    for (int page = 0; page < 20; page++) {
        if (honest == nullptr || !honest->Look(page, width, height)) return Fail("an honest file after many that used up their work");
    }

    // Pages of text in parts that pack well: 24 MB of it in a file of under a tenth.
    Source text = Pages(12);
    for (int i = 0; i < 12; i++) {
        const std::string part = Deflated("(dense-" + std::to_string(i) + ") pop\n" + Numbered(60000, "1 0 0 1 40 N Tm T*\n", 100));
        const int first = text.AddStream("/Filter/FlateDecode", part);
        text.objects[3 + 2 * i] = "<</Type/Page/Parent 2 0 R/MediaBox[0 0 9 9]/Contents[" + std::to_string(first) + " 0 R " + std::to_string(first) + " 0 R]>>";
    }
    const Built dense = Build("![p](" + folder.Put(text.Write()) + "#pages=1-)\n", folder.Options());
    return (dense.ok && dense.failed == 0) || Fail("pages of dense text");
}

// Only a PDF shows a page. The others show its alt text and count it, a session builds what BuildPdf does, and the
// Markdown comes back out of a reversible PDF.
bool CheckElsewhere(Folder& folder) {
    const std::string name = folder.Put(Pages(3).Write());
    const std::string markdown = "# Title\n\n![Annex](" + name + "#pages=2-3)\n";
    PdfOptions options = folder.Options();
    std::string out;
    struct Ignored final : TinyPdf::PngPages {
        bool Page(size_t, size_t, const std::string&) override { return true; }
    } pages;
    const TinyPdf::BuildResult others[] = { TinyPdf::BuildEpub(markdown, options, out), TinyPdf::BuildDocx(markdown, options, out),
        TinyPdf::BuildPptx(markdown, options, out), TinyPdf::BuildOdt(markdown, options, out), TinyPdf::BuildHtml(markdown, options, out),
        TinyPdf::BuildPng(markdown, options, pages) };
    for (const TinyPdf::BuildResult& result : others) {
        if (result.error == TinyPdf::BuildError::FontUnavailable) continue;
        if (!result.Ok() || result.failedImages != 1) return Fail("a page of a PDF in another format");
    }
    // One page at two sizes and under two names is copied once, also with --image-dpi, which reads a photo for each size.
    const std::string sizes = "![a](" + name + ")\n\n<img src=\"" + name + "\" width=\"90\">\n\n![b](" + name + "#page=1)\n\n![c](" + name + "#page=2)\n";
    PdfOptions reduced = options;
    reduced.imageDpi = 96;
    for (const PdfOptions& kind : { options, reduced }) {
        const Built once = Build(sizes, kind);
        if (!once.ok || once.failed != 0 || CountOccurrences(once.pdf, "(page-1)") != 1 || CountOccurrences(once.pdf, "(page-2)") != 1 ||
            CountOccurrences(once.pdf, "/BaseFont /SharedFace") != 1) {
            return Fail("a page at two sizes");
        }
    }
    // Large streams are pieces of an output that takes them, in the order of their objects, not of the copy.
    Source large = OnePage("/XObject<</A 5 0 R/B 6 0 R>>", "/A Do /B Do " + Repeated(1000, "0 g 1 g "));
    large.AddStream("/Subtype/Form/BBox[0 0 9 9]/Resources<</XObject<</B 6 0 R>>>>", "/B Do " + Repeated(1000, "1 g 0 g "));
    large.AddStream("/Subtype/Form/BBox[0 0 9 9]", Repeated(1000, "1 g 1 g "));
    const std::string both = "![x](" + folder.Put(large.Write()) + ")\n\n![y](" + folder.Put(large.Write()) + ")\n\n" + markdown;
    std::string own, joined;
    RayoMd::File::Pieces pieces(own, true);
    const bool built = TinyPdf::BuildPdf(both, options, pieces).Ok();
    size_t from = 0;
    for (const RayoMd::File::Pieces::Piece& piece : pieces.pieces) {
        (joined += own.substr(from, piece.at - from)) += piece.Bytes();
        from = piece.at;
    }
    if (!built || pieces.pieces.size() != 6 || joined + own.substr(from) != Build(both, options).pdf) {
        return Fail("pages in an output in pieces: " + std::to_string(pieces.pieces.size()));
    }
    const Built deck = Build("---\nmarp: true\n---\n\n![bg right](" + name + "#page=2)\n\n# One\n\n---\n\n![Annex](" + name + "#page=3)\n", options);
    if (!deck.ok || deck.failed != 0 || !deck.Shows("(page-2)") || !deck.Shows("(page-3)")) return Fail("pages on slides");
    TinyPdf::BuildSession session;
    std::string again;
    for (const std::string& text : { markdown, markdown + "\nMore.\n", markdown }) {
        if (!session.Build(text, options, again).Ok() || again != Build(text, options).pdf) return Fail("a session");
    }
    options.embedSource = true;
    const Built reversible = Build(markdown, options);
    const RayoMd::PdfSource::Result read = RayoMd::PdfSource::Inspect(reversible.pdf, true);
    if (!reversible.Shows("(page-3)") || read.source != markdown) return Fail("a reversible PDF with pages");
    options.embedSource = false;
    options.compress = true;
    const Built packed = Build(markdown, options);
    if (!packed.ok || packed.failed != 0 || packed.pdf.size() >= Build(markdown, folder.Options()).pdf.size()) return Fail("a compressed PDF with pages");
    // Parameters of a filter that is not there are not made those of one that is added.
    Source plain = OnePage("", "");
    plain.objects[3] = "<</DecodeParms<</Predictor 12/Columns 4>>/Length 440>>\nstream\n" + Repeated(40, "(painted) p") + "\nendstream";
    const Built kept = Build("![p](" + folder.Put(plain.Write()) + ")\n", options);
    if (!kept.ok || !kept.Shows("(painted) p(painted)")) return Fail("a stream with parameters and no filter");
    // Those of one that is there go with it, also under their short name.
    const std::string rows = Deflated(Repeated(20, std::string(1, '\0') + "0 g\n"));
    plain.objects[3] = "<</Filter/FlateDecode/DP<</Predictor 12/Columns 4>>/Length " + std::to_string(rows.size()) + ">>\nstream\n" + rows + "\nendstream";
    const Built predicted = Build("![p](" + folder.Put(plain.Write()) + ")\n", options);
    return (predicted.ok && predicted.Shows(rows) && CountOccurrences(predicted.pdf, "/DP ") == 1) || Fail("the parameters of a page's filter");
}

// A later build takes the bytes of a file from the process while the file is the same, once it was not written to for the settle
// time, and makes the same PDF; at most 64 MiB of them are kept, the longest unused out first, and small ones of URLs alone.
bool CheckKeptFiles(Folder& folder) {
    using TinyPdf::Internal::KeepPdf;
    using TinyPdf::Internal::KeptPdf;
    using TinyPdf::Internal::PdfBytes;
#ifdef _WIN32
    constexpr uint64_t kShort = 500000, kDefault = 20000000;   // 50 ms, 2 s in 100 ns
#else
    constexpr uint64_t kShort = 50000000, kDefault = 2000000000;   // 50 ms, 2 s in ns
#endif
    struct SettleTime {
        explicit SettleTime(uint64_t ticks) { TinyPdf::Internal::SetNoteSettleTime(ticks); }
        ~SettleTime() { TinyPdf::Internal::SetNoteSettleTime(kDefault); }
    } settleTime(kShort);
    const auto settle = [] { std::this_thread::sleep_for(std::chrono::milliseconds(120)); };
    const auto paged = [](const std::string& text, size_t bytes) {
        Source source = OnePage("/XObject<</A 5 0 R>>", "(" + text + ") Tj");
        std::string noise;
        for (uint32_t i = 0, state = 5; i < bytes; i++) noise += static_cast<char>((state = state * 1103515245u + 12345u) >> 16);
        source.AddStream("/Subtype/Image/Width 1/Height 1/ColorSpace/DeviceGray/BitsPerComponent 8", noise);
        return source.Write();
    };
    const std::string large = folder.Put(paged("before", 100000)), small = folder.Put(paged("small", 1000));
    const std::string markdown = "![p](" + large + ")\n\n![q](" + large + "#page=1)\n\n![r](" + small + ")\n";
    PdfOptions logo = folder.Options();
    logo.theme.logoPath = (folder.path / large).u8string();
    logo.theme.headerLeft = "{logo}";
    settle();
    const Built first = Build(markdown, folder.Options()), second = Build(markdown, folder.Options());
    if (!first.ok || first.failed != 0 || !first.Shows("(before)") || second.pdf != first.pdf) return Fail("a file shown by two builds");
#ifndef _WIN32    // where a path has more than one spelling
    const auto key = [&](const std::string& name) { return "file:" + fs::canonical(folder.path / name).u8string(); };
    const auto stamp = [&](const std::string& name) { return RayoMd::File::StampOf((folder.path / name).native()); };
    if (KeptPdf(key(large), stamp(large)) == nullptr || KeptPdf(key(small), stamp(small)) != nullptr) return Fail("which file is kept for the next build");
    // The next builds show what is kept: here what the file does not have.
    const std::string planted = paged("kept", 100000);
    KeepPdf(key(large), stamp(large), std::make_shared<const std::vector<uint8_t>>(planted.begin(), planted.end()));
    PdfOptions reduced = folder.Options();
    reduced.imageDpi = 96;
    for (const PdfOptions& options : { folder.Options(), reduced, logo }) {
        const Built kept = Build(options.theme.logoPath.empty() ? markdown : "Text.\n", options);
        if (!kept.ok || kept.failed != 0 || !kept.Shows("(kept)") || kept.Shows("(before)")) return Fail("a file that is kept is read again");
    }
#endif
    RayoMd::File::WriteAll((folder.path / large).native(), paged("behind", 100000));    // as long as before
    const Built changed = Build(markdown, folder.Options());
    if (!changed.ok || !changed.Shows("(behind)") || changed.Shows("(before)")) return Fail("a file that changed between two builds");
#ifndef _WIN32
    if (KeptPdf(key(large), stamp(large)) != nullptr) return Fail("a file that may still be written to is kept");
#endif
    if (!Build("Text.\n", logo).Shows("(behind)")) return Fail("a logo that changed between two builds");
    fs::remove(folder.path / large);
    const Built gone = Build(markdown, folder.Options());
    if (!gone.ok || gone.failed != 2 || gone.Shows("(behind)")) return Fail("a file removed between two builds");
    const RayoMd::File::Stamp none;
    const PdfBytes half = std::make_shared<const std::vector<uint8_t>>(size_t(30) << 20);
    KeepPdf("a", none, half);
    KeepPdf("b", none, half);
    const bool both = KeptPdf("b", none) != nullptr && KeptPdf("a", none) != nullptr;
    KeepPdf("c", none, half);
    if (!both || KeptPdf("b", none) != nullptr || KeptPdf("a", none) == nullptr || KeptPdf("c", none) == nullptr) return Fail("which file goes when there are too many");
    RayoMd::File::Stamp other;
    other.size = 1;
    if (KeptPdf("a", other) != nullptr) return Fail("a file with another stamp");
    // A URL's are kept however small, 1,024 at most.
    const PdfBytes figure = std::make_shared<const std::vector<uint8_t>>(size_t(100));
    for (int url = 0; url < 1100; url++) KeepPdf("url:" + std::to_string(url), none, figure);
    size_t left = 0;
    for (int url = 0; url < 1100; url++) left += KeptPdf("url:" + std::to_string(url), none) != nullptr;
    return left == 1024 || Fail("small files of URLs: " + std::to_string(left));
}

// A result names the first image of the document that could not be shown, as the document has it: not one that a second look at
// its source shows, and not a theme's logo.
bool CheckFailedImage(Folder& folder) {
    const std::string pages = folder.Put(Pages(3).Write()) + "#pages=";
    const std::string gone = "![x](gone.png)\n\n![y](later.png)\n\n", heading = "# Title[^n]\n\n[^n]: Note.\n\n";
    const std::string data = "data:image/png;base64," + std::string(10000, 'A');
    const struct {
        std::string markdown;
        uint32_t count;
        std::string first;
        bool logo;
    } cases[] = {
        { heading + "![p](" + pages + "1-)\n", 0, "", false },
        { heading + "![p](" + pages + "1-)\n\n" + gone, 2, "gone.png", false },
        { heading + "![p](" + pages + "7-)\n\n" + gone, 3, pages + "7-", false },
        { heading + "![e](\xC3\xA9.png)\n", 1, "\xC3\xA9.png", false },
        { heading + "![a](\xC4\x85.png)\n", 1, "\xC4\x85.png", false },
        { "![d](" + data + ")\n", 1, data.substr(0, 4096), false },
        { "Text.\n", 1, "", true },
        { gone, 3, "gone.png", true },
    };
    for (const auto& item : cases) {
        for (const bool atFoot : { false, true }) {
            PdfOptions options = folder.Options();
            if (atFoot) options.footnotes = TinyPdf::FootnotePlacement::Page;
            if (item.logo) {
                options.theme.logoPath = (folder.path / "nologo.png").u8string();
                options.theme.headerLeft = "{logo}";
            }
            std::string pdf, first = "left from a build before";
            options.failedImage = &first;
            const TinyPdf::BuildResult result = TinyPdf::BuildPdf(item.markdown, options, pdf);
            if (!result.Ok() || result.failedImages != item.count || first != item.first) {
                return Fail("the first failed image of \"" + item.markdown.substr(0, 60) + "\": " + std::to_string(result.failedImages) + ", " + first);
            }
        }
    }
    std::string out;
    struct Ignored final : TinyPdf::PngPages {
        bool Page(size_t, size_t, const std::string&) override { return true; }
    } ignored;
    for (int format = 0; format < 6; format++) {
        std::string first;
        PdfOptions options = folder.Options();
        options.failedImage = &first;
        const TinyPdf::BuildResult result = format == 0 ? TinyPdf::BuildEpub(gone, options, out) : format == 1 ? TinyPdf::BuildDocx(gone, options, out)
            : format == 2 ? TinyPdf::BuildPptx(gone, options, out) : format == 3 ? TinyPdf::BuildOdt(gone, options, out)
            : format == 4 ? TinyPdf::BuildHtml(gone, options, out) : TinyPdf::BuildPng(gone, options, ignored);
        if (result.error == TinyPdf::BuildError::FontUnavailable) continue;
        if (!result.Ok() || result.failedImages != 2 || first != "gone.png") {
            return Fail("the first failed image in format " + std::to_string(format) + ": " + std::to_string(result.failedImages) + ", " + first);
        }
    }
    return true;
}

// Every filter asks on the way whether to go on, once in about 64 KB of what it reads or gives, and ends there; blocks of nothing but
// code tables too.
bool CheckAsked() {
    using namespace RayoPdf::Filters;
    struct Answers {
        int yes;
        int asked = 0;
    };
    const auto goesOn = [](void* who) {
        Answers& answers = *static_cast<Answers*>(who);
        return ++answers.asked <= answers.yes;
    };
    std::string text;
    for (uint32_t i = 0; i < (1u << 20); i++) text += static_cast<char>('a' + (i * i >> 7) % 13);
    std::string hex, runs, lzw, base85, rows;
    uint32_t bits = 0;
    unsigned have = 0;
    const auto code = [&](unsigned value) {    // of 9 bits: the table is cleared before they are too few
        bits = bits << 9 | value;
        for (have += 9; have >= 8; have -= 8) lzw += static_cast<char>(bits >> (have - 8));
    };
    for (size_t i = 0; i < text.size(); i++) {
        hex += "0123456789abcdef"[text[i] >> 4];
        hex += "0123456789abcdef"[text[i] & 15];
        if (i % 128 == 0) runs += static_cast<char>(127);
        runs += text[i];
        if (i % 200 == 0) code(256);
        code(static_cast<unsigned char>(text[i]));
        if (i % 4 == 0) {
            uint32_t word = 0;
            for (size_t k = 0; k < 4; k++) word = word << 8 | static_cast<unsigned char>(text[i + k]);
            for (uint32_t unit = 85 * 85 * 85 * 85; unit != 0; unit /= 85) base85 += static_cast<char>('!' + word / unit % 85);
        }
        if (i % 64 == 0) rows += '\0';
        rows += text[i];
    }
    code(257);
    lzw += static_cast<char>(bits << (8 - have));
    // 20,000 blocks of 91 bits that give nothing: 257 lengths for literals, of which 0 and 256 have a code of one bit, and one for distances.
    std::string blocks = "\x78\x9C";
    uint64_t low = 0;
    unsigned held = 0;
    const auto put = [&](uint32_t value, unsigned count) {
        low |= static_cast<uint64_t>(value) << held;
        for (held += count; held >= 8; held -= 8, low >>= 8) blocks += static_cast<char>(low);
    };
    for (int block = 0; block < 20000; block++) {
        put(2 << 1, 3);
        put(14 << 10, 14);
        for (int length = 0; length < 18; length++) put(length == 2 || length == 17 ? 1 : 0, 3);    // of the codes for "zeros" and "one"
        put(0, 1);
        put(1 | 127 << 1, 8);
        put(1 | 106 << 1, 8);
        put(4, 3);
    }
    put(3, 10);
    put(0, 7);
    Params png;
    png.predictor = 12;
    png.columns = 64;
    const struct {
        const char* name;
        Kind kind;
        const std::string data;
        Params params;
    } cases[] = {
        { "hexadecimal", Kind::AsciiHex, hex, {} }, { "base 85", Kind::Ascii85, base85, {} }, { "runs", Kind::RunLength, runs, {} },
        { "LZW", Kind::Lzw, lzw, {} }, { "Flate", Kind::Flate, Deflated(text), {} }, { "Flate, predicted", Kind::Flate, Deflated(rows), png },
    };
    for (const auto& one : cases) {
        for (const int yes : { 1000000, 3 }) {
            Answers answers{ yes };
            std::string out;
            uint64_t work = uint64_t(1) << 40;
            const RayoPdf::StreamStatus status = Decode(one.kind, one.params, one.data, out, text.size() * 2, work, { goesOn, &answers });
            const bool whole = status == RayoPdf::StreamStatus::Ok && out == text;
            const bool part = status == RayoPdf::StreamStatus::Salvaged && out.size() < text.size() && text.compare(0, out.size(), out) == 0;
            if (yes > 3 ? !whole || answers.asked < 14 : !part || answers.asked > 6) return Fail(std::string("a filter that asks: ") + one.name);
        }
    }
    for (const int yes : { 1000000, 3 }) {
        Answers answers{ yes };
        std::string out;
        uint64_t work = uint64_t(1) << 40;
        const RayoPdf::StreamStatus status = Decode(Kind::Flate, {}, blocks, out, text.size(), work, { goesOn, &answers });
        if (yes > 3 ? status != RayoPdf::StreamStatus::Ok || answers.asked < 300 : status != RayoPdf::StreamStatus::Corrupt || answers.asked > 6) {
            return Fail("blocks of nothing but code tables");
        }
    }
    return true;
}

// RayoMd::Inflate::InflateAll: all of the data, and of cut data all that comes before the cut.
bool CheckInflate() {
    using RayoMd::Inflate::Result;
    std::string text;
    for (uint32_t i = 0, state = 7; i < 300000; i++) {
        state = state * 1103515245u + 12345u;
        text += static_cast<char>('a' + (state >> 16) % (i % 5000 < 2500 ? 3 : 26));
    }
    std::string packed(RayoMd::Flate::ZlibBound(text.size()), '\0');
    RayoMd::Flate::Scratch scratch;
    packed.resize(RayoMd::Flate::ZlibCompress(text, reinterpret_cast<uint8_t*>(&packed[0]), scratch));
    const std::string_view whole = packed;
    std::string out;
    if (Inflated(whole, out, SIZE_MAX) != Result::Ok || out != text) return Fail("inflating");
    if (Inflated(whole.substr(2), out, SIZE_MAX) != Result::Ok || out != text) return Fail("inflating without a header");
    if (Inflated(whole.substr(0, whole.size() - 4), out, text.size()) != Result::Ok || out != text) return Fail("inflating without a checksum");
    const std::string zeros(8 << 20, '\0');    // a thousandth of it packed: the buffer grows
    if (Inflated(Deflated(zeros), out, SIZE_MAX) != Result::Ok || out != zeros) return Fail("inflating a thousandfold");
    for (const size_t limit : { size_t(0), size_t(1), size_t(4095), size_t(4096), size_t(100000), text.size() - 1 }) {
        if (Inflated(whole, out, limit) != Result::TooLarge || out != text.substr(0, limit)) return Fail("inflating up to a limit");
    }
    // A reader reads the code tables it may, and not one more.
    const auto reads = [&](uint32_t tables) {
        RayoMd::Inflate::ZlibReader reader;
        return reader.Start(reinterpret_cast<const uint8_t*>(whole.data()), whole.size(), text.size(), text.size(), tables) &&
            reader.Take(text.size()) != nullptr && reader.Finish();
    };
    uint32_t tables = 0;
    while (tables < 100 && !reads(tables)) tables++;
    if (tables < 2 || tables == 100 || !reads(tables + 1)) return Fail("the code tables of a reader");
    // What is left of data that ends before the caller's rows do.
    RayoMd::Inflate::ZlibReader early;
    if (!early.Start(reinterpret_cast<const uint8_t*>(whole.data()), whole.size(), text.size() + 1000, text.size()) || early.Left() != 0 ||
        early.Take(text.size() - 100) == nullptr || early.Take(1000) != nullptr || early.Left() != 100) {
        return Fail("what is left of the output where the data ends");
    }
    // Cut data has nothing left, also where zeros that are not there would be the end of a block of the fixed code.
    for (const size_t length : { 5, 20, 60 }) {
        const std::string little = Deflated(text.substr(0, length));
        for (size_t cut = 3; cut <= little.size(); cut++) {
            RayoMd::Inflate::ZlibReader reader;
            if (!reader.Start(reinterpret_cast<const uint8_t*>(little.data()), cut, length + 1, length + 1)) return Fail("short data");
            if (reader.Take(length + 1) != nullptr) continue;    // zeros were letters: up to 64 bits, which Finish tells
            const bool ends = Inflated(std::string_view(little).substr(0, cut), out, SIZE_MAX) == Result::Ok;
            if (reader.Left() != (ends ? length : 0)) return Fail("what is left of " + std::to_string(length) + " bytes cut after " + std::to_string(cut));
        }
    }
    size_t last = 0;
    for (size_t cut = 0; cut + 5 < whole.size(); cut += 1 + cut / 7) {
        const Result result = Inflated(whole.substr(0, cut), out, SIZE_MAX);
        if (result != (out.empty() ? Result::Corrupt : Result::Salvaged) || text.compare(0, out.size(), out) != 0 || out.size() < last) {
            return Fail("inflating cut data");
        }
        last = out.size();
    }
    return last > text.size() / 2 || Fail("what is left of cut data");
}

bool Check() {
    Folder folder;
    return CheckInflate() && CheckAsked() && CheckPlaces(folder) && CheckShared(folder) && CheckPageTree() && CheckRanges(folder) && CheckKept(folder) && CheckLeftOut(folder) &&
        CheckAppearances(folder) && CheckRefused(folder) && CheckBalanced(folder) && CheckScanForms() && CheckArchive(folder) && CheckHostile(folder) && CheckAccount(folder) &&
        CheckElsewhere(folder) && CheckFailedImage(folder) && CheckKeptFiles(folder);
}

} // namespace pdf_pages_tests
