// SPDX-License-Identifier: Apache-2.0

// Included by mermaid.cpp inside its anonymous namespace: packet diagrams, the fields of a packet
// over rows of 32 bits, each with its first and last bit's number.

constexpr size_t kMaxPacketFields = 1000;
constexpr long long kMaxPacketBits = 32 * 256;   // 256 rows
constexpr long long kPacketRowBits = 32;
constexpr double kPacketBit = 32.0;       // a bit's width
constexpr double kPacketRow = 32.0;       // a row's height
constexpr double kPacketGap = 15.0;       // over each row, for the bit numbers
constexpr double kPacketBitSize = 10.0;   // the bit numbers' font size, as Mermaid's

struct PacketField {
    std::string_view name;
    long long first = 0, last = 0;   // bits
};

// A bit number: at most nine digits, blanks around them.
bool PacketNumber(std::string_view text, long long& value) {
    text = Trim(text);
    if (text.empty() || text.size() > 9) return false;
    value = 0;
    for (char ch : text) {
        if (!IsDigit(ch)) return false;
        value = value * 10 + (ch - '0');
    }
    return true;
}

// "0-15: "Source Port"", "106: 'URG'" or "+16: "Window"" (the next 16 bits), blanks allowed
// between them and a "%%" comment after the name; each field where the one before ends.
bool PacketLine(std::string_view line, long long next, PacketField& field) {
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos) return false;
    const std::string_view bits = Trim(line.substr(0, colon));
    const std::string_view rest = Trim(line.substr(colon + 1));
    if (rest.size() < 2 || (rest.front() != '"' && rest.front() != '\'')) return false;
    const size_t close = rest.find(rest.front(), 1);
    if (close == std::string_view::npos) return false;
    const std::string_view after = Trim(rest.substr(close + 1));
    if (!after.empty() && after.substr(0, 2) != "%%") return false;
    field.name = rest.substr(1, close - 1);
    long long count;
    if (!bits.empty() && bits[0] == '+') {
        if (!PacketNumber(bits.substr(1), count) || count == 0) return false;
        field.first = next;
        field.last = next + count - 1;
        return true;
    }
    const size_t dash = bits.find('-');
    if (!PacketNumber(bits.substr(0, dash), field.first)) return false;
    field.last = field.first;
    if (dash != std::string_view::npos && (!PacketNumber(bits.substr(dash + 1), field.last) || field.last < field.first)) return false;
    return field.first == next;
}

bool DrawPacket(Canvas& canvas, Cursor cursor, double& width, double& height) {
    SvgHost& host = canvas.host;
    const Palette& pal = canvas.palette;
    cursor.SkipBlanks();
    if (!cursor.AtStatementEnd(false)) return false;
    std::string_view titleText;
    std::vector<PacketField> fields;
    long long next = 0;
    std::string_view line;
    while (ChartStatement(cursor, line, titleText)) {
        PacketField field;
        if (fields.size() >= kMaxPacketFields || !PacketLine(line, next, field) || field.last >= kMaxPacketBits) return false;
        fields.push_back(field);
        next = field.last + 1;
    }
    if (fields.empty()) return false;

    // A row a 32 bits; a field over a row's end goes on in the next. The title under the rows, as
    // Mermaid draws it.
    Label title;
    if (!SetLabel(titleText, kTitleSize, host, title)) return false;
    const long long rows = (next + kPacketRowBits - 1) / kPacketRowBits;
    const double top = kMargin, bottom = top + static_cast<double>(rows) * (kPacketGap + kPacketRow);
    width = std::max(2.0 * kMargin + static_cast<double>(kPacketRowBits) * kPacketBit, title.width + 2.0 * kMargin);
    height = bottom + (title.text.empty() ? 0.0 : 10.0 + title.height) + kMargin;
    std::string& out = canvas.body;
    canvas.painted = true;
    LabelLines(canvas, title, width / 2.0, bottom + 10.0, kMiddle, pal.text);
    Label name, number;
    const auto bitText = [&](long long bit, double x, Anchor anchor, double rowTop) {
        if (!SetLabel(std::to_string(bit), kPacketBitSize, host, number)) return false;
        LabelLines(canvas, number, x, rowTop - kPacketGap, anchor, pal.muted);
        return true;
    };
    const uint32_t textColour = TextOn(pal, pal.nodeFill);
    for (size_t k = 0; k < fields.size(); k++) {
        const PacketField& field = fields[k];
        if (!SetLabel(field.name, kEdgeFontSize, host, name)) return false;
        for (long long first = field.first; first <= field.last;) {
            const long long row = first / kPacketRowBits, last = std::min(field.last, (row + 1) * kPacketRowBits - 1);
            const double x = kMargin + static_cast<double>(first - row * kPacketRowBits) * kPacketBit;
            const double w = static_cast<double>(last - first + 1) * kPacketBit;
            const double y = top + static_cast<double>(row) * (kPacketGap + kPacketRow) + kPacketGap;
            Rect(out, x, y, w, kPacketRow);
            PaintAttr(out, "fill", pal.nodeFill);
            PaintAttr(out, "stroke", pal.nodeStroke);
            out.append("/>\n", 3);
            Geometry* geometry = canvas.geometry;
            const int node = geometry ? static_cast<int>(geometry->nodes.size()) : -1;
            CentredLabel(canvas, name, x + w / 2.0, y + kPacketRow / 2.0, textColour, {}, node);
            AddNode(canvas, x, y, w, kPacketRow, Geometry::kRect);
            if (first == last) {
                if (!bitText(first, x + w / 2.0, kMiddle, y)) return false;
            } else if (!bitText(first, x + 2.0, kStart, y) || !bitText(last, x + w - 2.0, kEnd, y)) {
                return false;
            }
            first = last + 1;
        }
        if ((k & 63) == 63 && host.Cancelled()) return false;
    }
    return true;
}
