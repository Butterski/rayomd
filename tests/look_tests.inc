// SPDX-License-Identifier: Apache-2.0

// Needs <iostream>, <string>, <vector>, ../src/core/math_plain.h, table_columns.h.
// What several outputs take to look right: formulas as a line of text, the widths of a table's columns.
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace look_tests {

bool Fail(const std::string& what) {
    std::cerr << "looks: " << what << std::endl;
    return false;
}

bool CheckPlainMath() {
    static constexpr const char* kPairs[][2] = {
        { "\\nabla \\cdot \\mathbf{E} = \\rho / \\varepsilon_0", "\xE2\x88\x87 \xE2\x8B\x85 E = \xCF\x81/\xCE\xB5\xE2\x82\x80" },
        { "ax^2 + bx + c = 0", "ax\xC2\xB2 + bx + c = 0" },
        { "e^{i\\pi} + 1 = 0", "e^(i\xCF\x80) + 1 = 0" },
        { "x_{n-1}", "x\xE2\x82\x99\xE2\x82\x8B\xE2\x82\x81" },
        { "x_i^2", "x\xE1\xB5\xA2\xC2\xB2" },
        { "\\frac{a+b}{2}", "(a + b)/2" },
        { "\\frac{n(n+1)}{2a}", "n(n + 1)/(2a)" },
        { "\\frac{dy}{dx}", "dy/dx" },
        { "\\sqrt{x} \\sqrt[3]{a+b}", "\xE2\x88\x9Ax\xE2\x88\x9B(a + b)" },
        { "\\sin x + \\cos(x)", "sin x + cos(x)" },
        { "\\left(1 + \\frac{1}{n}\\right)^n", "(1 + 1/n)\xE2\x81\xBF" },
        { "\\mathbb{R}^{m \\times m}", "\xE2\x84\x9D^(m \xC3\x97 m)" },
        { "a \\ne -b", "a \xE2\x89\xA0 \xE2\x88\x92" "b" },
        { "\\overline{z}, \\overline{ab}", "z\xCC\x85, ab" },
        { "\\begin{pmatrix} a & b \\\\ c & d \\end{pmatrix}", "(a, b; c, d)" },
        { "\\text{za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87} \\to \\infty", "za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87 \xE2\x86\x92 \xE2\x88\x9E" },
        { "", "" },
        { "{", "{" },   // nothing that shows: the source
    };
    for (const auto& pair : kPairs) {
        std::string text = ">";
        TinyPdf::Internal::AppendPlainMath(text, pair[0]);
        if (text != std::string(">") + pair[1]) return Fail(std::string("a formula as text: ") + pair[0] + " gives " + text);
    }
    // Hostile sources end, and what they give is no control and no broken UTF-8.
    std::string deep;
    for (int k = 0; k < 4000; k++) deep += "\\frac{x^{";
    for (const std::string& source : { deep, std::string(20000, '^'), std::string(5000, '\xFF'), std::string("\\hat{\\sqrt{\\frac{}{}}}") }) {
        std::string text;
        TinyPdf::Internal::AppendPlainMath(text, source);
        if (text.size() > 8 * source.size() + 16) return Fail("a hostile formula as text");
    }
    if (TinyPdf::Internal::PlainText("a \x01x^2\x02 b\x01\x03" "1\x02") != "a x\xC2\xB2 b") return Fail("a heading as text, without its note");
    return true;
}

bool CheckTableColumns() {
    using TinyPdf::Internal::TableColumns;
    using Rows = std::vector<std::vector<std::string>>;
    const auto widths = [](const Rows& rows, size_t columns, int total) {
        std::vector<int> ends = TableColumns(TableOf(rows), 0, columns).Ends(total, 10.0, 5.0);
        for (size_t k = ends.size(); k-- > 1;) ends[k] -= ends[k - 1];
        return ends;
    };
    // Short cells share what is left equally; sentences get the room short ones leave; words stay whole.
    std::vector<int> made = widths({ { "a", "b" }, { "c", "d" } }, 2, 400);
    if (made[0] != 200 || made[1] != 200) return Fail("two columns alike");
    const std::string prose = "a sentence of words that goes on for much longer than the line of any table has room for, and on";
    made = widths({ { "Name", "What it does", "Size" }, { "`incomprehensibilities`", prose, "1,480 KB" } }, 3, 400);
    if (made[0] < 21 * 6 + 10 || made[1] <= made[0] || made[2] < 36 || made[2] > 90 || made[0] + made[1] + made[2] != 400)
        return Fail("a column of sentences beside a word and a number");
    // Where that needs it, words are cut at their hyphens before a number is parted from its unit; bold ones are wider.
    const Rows files = { { "File", "1", "2", "3", "4", "5" }, { "`a-file-of-many-parts-and-more.tar.gz`", "1,039 KB", "1,039 KB", "1,039 KB", "1,039 KB", "**1,039 KB**" } };
    made = widths(files, 6, 400);
    for (size_t c = 1; c < 6; c++) if (made[c] < 52 || made[c] > made[0]) return Fail("a file's name beside sizes");
    // A few columns of a wide table, as a DOCX cuts it, are as wide as they are alone.
    std::vector<int> some = TableColumns(TableOf(files), 1, 2).Ends(400, 10.0, 5.0);
    if (some.size() != 2 || some[0] != 200 || some[1] != 400) return Fail("some columns of a table");
    // However many rows there are, the one long cell and the one long word among them count.
    Rows many(500, { "ab cd ef", "x" });
    many[300] = { "ab incomprehensibilities", "x" };
    many[400] = { "a sentence of words that goes on and on for a while, but no longer than that", "a cell" };
    made = widths(many, 2, 260);
    if (made[0] < 103 || made[1] < 34 || made[0] < 2 * made[1]) return Fail("a long cell among many short ones");
    // Syntax does not count: a link's target, a tag, marks.
    if (widths({ { "[a](https://example.org/a/very/long/address/of/a/page.html)", "**b**<br>" } }, 2, 400) != widths({ { "a", "b" } }, 2, 400))
        return Fail("Markdown's syntax in a column's width");
    // A digest is cut before other columns lose their words; too many words share the table.
    made = widths({ { std::string(300, 'f'), "extraordinary", "words" } }, 3, 300);
    if (made[1] < 70 || made[2] < 35 || made[0] + made[1] + made[2] != 300) return Fail("a digest beside words");
    // Words are whole before all else, in smaller text where they take that; numbers are cut after every word.
    using TinyPdf::Internal::kTableLooks;
    const auto fitted = [](const Rows& rows, size_t columns, size_t& look) {
        const TinyPdf::Internal::TableRows table = TableOf(rows);
        const TableColumns::Fitted fit = TableColumns(table, 0, columns).Fit(9740);
        look = fit.look;
        std::vector<int> columnWidths = fit.ends;
        for (size_t k = columnWidths.size(); k-- > 1;) columnWidths[k] -= columnWidths[k - 1];
        return columnWidths;
    };
    // What a cell of `units` thousandths of an em takes in a look, in twips.
    const auto takes = [](int units, size_t look) { return units * kTableLooks[look].size / 50.0 + kTableLooks[look].padding * 40.0; };
    size_t look = 9;
    const std::string number = "1,234,567.89";   // nine digits of 556, three signs of 278
    const std::string compound = "Donaudampfschifffahrtselektrizitaetenhauptbetriebswerkbauunterbeamtengesellschaft";
    made = fitted({ { "Function", "Code" }, { "Word", compound } }, 2, look);
    if (look != 0 || made[1] < takes(static_cast<int>(compound.size()) * 450, 0)) return Fail("a long word that the table has room for");
    made = fitted({ { "Date", "Amount", "Balance", "Tax", "Net", "Gross", "Fee", "Sum" },
                    { "2025-01-01", number, number, "234,567.89", "1,000,000.00", number, "12,345.67", number } }, 8, look);
    if (look != 1) return Fail("a table of eight columns in small text");
    for (const size_t c : { 1, 2, 4, 5, 7 }) if (made[c] < takes(5838, look)) return Fail("a number cut in a table of eight columns");
    Rows months = { { "Country", "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November" }, { "Germany" } };
    for (int month = 0; month < 11; month++) months[1].push_back("11,204.50");
    made = fitted(months, 12, look);
    if (look != 2 || made[9] < takes(5340, look)) return Fail("the name of a month cut in a table of twelve columns");
    for (size_t c = 1; c < 12; c++) if (made[c] < takes(4448, look)) return Fail("a number cut in a table of twelve columns");
    Rows crowded(2);
    for (size_t c = 0; c < 14; c++) {
        crowded[0].push_back(c % 2 == 0 ? "n" : "internationalization");
        crowded[1].push_back(c % 2 == 0 ? "**-1,234,567.89**" : "x");
    }
    made = fitted(crowded, 14, look);
    if (look != 2) return Fail("a table of too many words is in the smallest text");
    for (size_t c = 0; c < 14; c += 2) if (made[c] < takes(5838 + 333, look)) return Fail("a number cut before a word");
    // A path longer than the table is cut, and the text stays as it is.
    made = fitted({ { "File", "Bytes" }, { "`" + std::string(150, 'x') + "`", number } }, 2, look);
    if (look != 0 || made[1] < takes(5838, 0)) return Fail("a path no table has room for");
    for (const size_t columns : { size_t(1), size_t(7), size_t(100), size_t(1000) }) {
        for (const int total : { 1000, 4870 }) {
            Rows rows(3);
            for (size_t c = 0; c < columns; c++)
                for (size_t r = 0; r < 3; r++) if (c % (r + 2) != 1) rows[r].push_back(std::string((c * 7 + r) % 30, "ab \xE6\xBC\xA2"[c % 3]));
            made = widths(rows, columns, total);
            int sum = 0;
            for (const int width : made) {
                if (width < 1) return Fail("a column without a width");
                sum += width;
            }
            if (sum != total) return Fail("columns that do not fill the table");
        }
    }
    return true;
}

bool Check() {
    return CheckPlainMath() && CheckTableColumns();
}

} // namespace look_tests
