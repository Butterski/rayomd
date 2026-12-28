// SPDX-License-Identifier: Apache-2.0

#include "tagged.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <utility>

#include "../common/text_utils.h"
#include "text_string.h"

namespace TinyPdf::Internal {
namespace {

// The /S names of StructType, in its order; arrays of characters, not pointers, so that the
// table needs no relocation.
constexpr char kTypeNames[][11] = {
    "Document", "P", "H1", "H2", "H3", "H4", "H5", "H6", "L", "LI", "Lbl", "LBody", "BlockQuote", "Div",
    "Code", "Table", "THead", "TBody", "TR", "TH", "TD", "Figure", "Formula", "Link", "Reference", "Note", "TOC",
    "TOCI", "Caption", "Sect",
};
static_assert(sizeof(kTypeNames) / sizeof(kTypeNames[0]) == static_cast<size_t>(StructType::Sect) + 1);

// Their lengths, so that writing a name measures nothing.
constexpr std::array<uint8_t, sizeof(kTypeNames) / sizeof(kTypeNames[0])> MakeTypeNameLengths() {
    std::array<uint8_t, sizeof(kTypeNames) / sizeof(kTypeNames[0])> lengths{};
    for (size_t type = 0; type < lengths.size(); type++) {
        while (kTypeNames[type][lengths[type]] != '\0') lengths[type]++;
    }
    return lengths;
}
constexpr auto kTypeNameLengths = MakeTypeNameLengths();

const char* TypeName(StructType type) {
    return kTypeNames[static_cast<size_t>(type)];
}

// The decimal digits of `value` at `at`; returns their end. A tenth by a multiply: at -Os GCC
// divides, and std::to_chars is a library loop several times as long.
char* WriteUnsigned(char* at, uint32_t value) {
    char digits[10];
    int count = 0;
    do {
        const uint32_t tenth = static_cast<uint32_t>((static_cast<uint64_t>(value) * 0xCCCCCCCDu) >> 35);
        digits[count++] = static_cast<char>('0' + (value - tenth * 10));
        value = tenth;
    } while (value != 0);
    while (count > 0) *at++ = digits[--count];
    return at;
}

void AppendUnsigned(std::string& out, size_t value) {
    char digits[10];
    out.append(digits, static_cast<size_t>(WriteUnsigned(digits, static_cast<uint32_t>(value)) - digits));
}

// Appends to a string through a pointer, room made ahead (Room) for what follows; Finish trims
// the string to what was written.
class Writer {
public:
    explicit Writer(std::string& text) : text_(text), at_(text.data()), end_(text.data() + text.size()) {}
    void Room(size_t bytes) {
        if (static_cast<size_t>(end_ - at_) < bytes) Grow(bytes);
    }
    template <size_t N>
    void Lit(const char (&literal)[N]) {
        memcpy(at_, literal, N - 1);
        at_ += N - 1;
    }
    void Bytes(const char* bytes, size_t length) {
        memcpy(at_, bytes, length);
        at_ += length;
    }
    void Char(char ch) { *at_++ = ch; }
    void Number(size_t value) { at_ = WriteUnsigned(at_, static_cast<uint32_t>(value)); }
    void Reference(int id) {
        Number(static_cast<size_t>(id));
        Lit(" 0 R");
    }
    // A footnote's /ID: "(note" and its element's index in ten digits, unique also in a book,
    // where each file numbers its notes from 1, and in the byte order of a name tree when in
    // index order.
    void NoteId(size_t element) {
        Lit("(note");
        for (int digit = 9; digit >= 0; digit--, element /= 10) at_[digit] = static_cast<char>('0' + element % 10);
        at_ += 10;
        Char(')');
    }
    size_t Size() const { return static_cast<size_t>(at_ - text_.data()); }
    void Finish() { text_.resize(Size()); }

private:
    void Grow(size_t bytes) {
        const size_t used = Size();
        text_.resize(std::max(text_.size() * 2, used + bytes + 4096));
        at_ = &text_[used];
        end_ = text_.data() + text_.size();
    }
    std::string& text_;
    char* at_;
    char* end_;
};

} // namespace

StructTree::StructTree(std::string& content) : out(content), parentTree(1), linkRects(1), formulaTexts(pool) {
    elements.emplace_back();   // the Document, element 0
    stack.push_back(0);
}

StructTree::~StructTree() = default;

void StructTree::AddKid(int element, Kid::Kind kind, int value, int page) {
    const int index = static_cast<int>(kids.size());
    kids.push_back({ kind, value, page, -1 });
    Element& parent = elements[static_cast<size_t>(element)];
    if (parent.lastKid >= 0) kids[static_cast<size_t>(parent.lastKid)].next = index;
    else parent.firstKid = index;
    parent.lastKid = index;
}

int StructTree::Begin(StructType type) {
    const int parent = stack.back();
    const int index = static_cast<int>(elements.size());
    Element& element = elements.emplace_back();
    element.type = type;
    element.parent = parent;
    AddKid(parent, Kid::Element, index, 0);
    stack.push_back(index);
    if (!now.waitingIds.empty()) PlaceIds(index);
    return index;
}

void StructTree::PlaceIds(int element) {
    for (const size_t id : now.waitingIds) idElements[id] = element;
    now.waitingIds.clear();
}

int StructTree::BeginHeading(int level) {
    // A note of PDF/UA-2 holds no heading, and the levels of the text go on past it.
    if (part2 && InNote(stack.back())) return BeginBlock(StructType::P);
    heading = std::clamp(std::min(level, heading + 1), 1, 6);
    return BeginBlock(static_cast<StructType>(static_cast<int>(StructType::H1) + heading - 1));
}

int StructTree::BeginBlock(StructType type) {
    const int element = Begin(type);
    if (way != 0) SetWritingMode(element, way == 2);
    return element;
}

int StructTree::BeginParagraph() {
    const Element& top = elements[static_cast<size_t>(stack.back())];
    if (top.type == StructType::LBody && top.firstKid < 0) {
        PlaceIds(stack.back());
        return -1;
    }
    return BeginBlock(StructType::P);
}

void StructTree::Resume(int element) {
    if (element > 0) stack.push_back(element);
}

void StructTree::End(int element) {
    if (element <= 0 || std::find(stack.begin(), stack.end(), element) == stack.end()) return;
    while (true) {
        const int top = stack.back();
        if (open == top) Close();
        stack.pop_back();
        if (elements[static_cast<size_t>(top)].type == StructType::L) {
            lists.erase(std::remove_if(lists.begin(), lists.end(), [top](const OpenList& entry) { return entry.list == top; }),
                lists.end());
        }
        for (OpenList& entry : lists) {
            if (entry.item == top) entry.item = -1;
        }
        if (top == now.label) now.label = -1;
        if (top == element) return;
    }
}

int StructTree::BeginUnder(int parent, StructType type) {
    std::swap(now, kept);
    now = {};
    const int index = static_cast<int>(elements.size());
    Element& element = elements.emplace_back();
    element.type = type;
    element.parent = parent;
    AddKid(parent, Kid::Element, index, 0);
    stack.push_back(index);
    return index;
}

void StructTree::EndUnder(int element) {
    End(element);
    std::swap(now, kept);
}

StructType StructTree::TypeOf(int element) const {
    return elements[static_cast<size_t>(element)].type;
}

// Adds dictionary entries to `element`'s, which stay one range of `pool`: moved to its end when
// another element's entries came after them.
void StructTree::AppendAttributes(int element, std::string_view entries) {
    Element& target = elements[static_cast<size_t>(element)];
    if (target.attributes == target.attributesEnd) {
        target.attributes = static_cast<uint32_t>(pool.size());
    } else if (target.attributesEnd != pool.size()) {
        const std::string earlier = pool.substr(target.attributes, target.attributesEnd - target.attributes);
        target.attributes = static_cast<uint32_t>(pool.size());
        pool += earlier;
    }
    pool.append(entries.data(), entries.size());
    target.attributesEnd = static_cast<uint32_t>(pool.size());
}

void StructTree::SetAlt(int element, std::string_view utf8) {
    std::string entries = " /Alt ";
    AppendTextString(entries, Utf16(utf8));
    AppendAttributes(element, entries);
}

void StructTree::SetActualText(int element, std::u16string_view text) {
    std::string entries = " /ActualText ";
    AppendTextString(entries, text);
    AppendAttributes(element, entries);
}

void StructTree::SetBox(int element, double left, double bottom, double right, double top) {
    std::string entries = " /A << /O /Layout /BBox [";
    for (const double value : { left, bottom, right, top }) {
        RayoMd::Text::AppendFixed2(entries, value);
        entries += ' ';
    }
    entries.back() = ']';
    entries += " >>";
    AppendAttributes(element, entries);
}

void StructTree::SetColumnScope(int element) {
    AppendAttributes(element, " /A << /O /Table /Scope /Column >>");
}

void StructTree::SetBlockPlacement(int element) {
    AppendAttributes(element, " /A << /O /Layout /Placement /Block >>");
}

void StructTree::SetWritingMode(int element, bool fromRight) {
    AppendAttributes(element, fromRight ? " /A << /O /Layout /WritingMode /RlTb >>" : " /A << /O /Layout /WritingMode /LrTb >>");
}

StructTree::NoteElements& StructTree::NoteOf(int number) {
    if (noteElements.size() <= file) noteElements.resize(file + 1);
    std::vector<NoteElements>& ofFile = noteElements[file];
    if (ofFile.size() < static_cast<size_t>(number)) ofFile.resize(static_cast<size_t>(number));
    return ofFile[static_cast<size_t>(number) - 1];
}

void StructTree::MarkNote(int element, int note) {
    elements[static_cast<size_t>(element)].note = true;
    notes = true;
    if (part2) NoteOf(note).note = element;
}

int StructTree::BeginNote(int note) {
    now.waitingIds.clear();
    const int element = Begin(StructType::Note);
    MarkNote(element, note);
    return element;
}

void StructTree::MarkHeading() {
    if (part2) headingElements.push_back(stack.back());
}

void StructTree::MarkReference(int element, int note, bool first) {
    if (!part2) return;
    NoteElements& marks = NoteOf(note);
    marks.references.push_back(element);
    if (first && marks.first < 0) marks.first = element;
}

void StructTree::MarkId() {
    if (!part2) return;
    now.waitingIds.push_back(idElements.size());
    idElements.push_back(parentTree.back().empty() ? -1 : parentTree.back().back());
}

void StructTree::BeginFile(size_t index) {
    file = static_cast<uint32_t>(index);
    now.waitingIds.clear();
}

int StructTree::BeginFormula(std::string_view tex, bool display, const MathParseResult& parsed) {
    return OpenFormula(formulaTexts.Of(tex, display, parsed));
}

void StructTree::KeepFormula(int index, std::string_view tex, bool display, const MathParseResult& parsed) {
    if (index < 0) return;
    if (now.formulas.size() <= static_cast<size_t>(index)) now.formulas.resize(static_cast<size_t>(index) + 1);
    now.formulas[static_cast<size_t>(index)] = &formulaTexts.Of(tex, display, parsed);
}

int StructTree::BeginFormula(int index) {
    EndLinkRun();
    return OpenFormula(*now.formulas[static_cast<size_t>(index)]);
}

int StructTree::OpenFormula(FormulaTexts::Text& text) {
    if (now.artifacts) return -1;   // a repeated table header
    const int element = Begin(StructType::Formula);
    Element& formula = elements[static_cast<size_t>(element)];
    // One entry for all formulas of the TeX: AppendAttributes moves a range that it extends.
    formula.attributes = text.alt;
    formula.attributesEnd = text.altEnd;
    formula.file = formulaTexts.FileOf(text);
    // In a link (of the contents), a part of what that says.
    if (const int link = LinkTextOf(formula.parent); link >= 0) {
        std::u16string& said = links[static_cast<size_t>(link)].text;
        said += First(formulaTexts.Said(text), kMaxTextUnits - std::min(kMaxTextUnits, said.size()));
    }
    return element;
}

int StructTree::ElementOf(const StructTarget& target, size_t page) const {
    int found = -1;
    if (target.kind == StructTarget::Heading) {
        if (target.index < headingElements.size()) found = headingElements[target.index];
    } else if (target.kind == StructTarget::Id) {
        if (target.index < idElements.size()) found = idElements[target.index];
    } else if (target.kind != StructTarget::Page) {
        if (target.file < noteElements.size() && target.index < noteElements[target.file].size()) {
            const NoteElements& note = noteElements[target.file][target.index];
            found = target.kind == StructTarget::Note ? note.note : note.first;
        }
    }
    if (found >= 0) return found;
    // The first of the Document's own elements that has content on the page; of a blank one the Document.
    if (page >= parentTree.size() || parentTree[page].empty()) return 0;
    found = parentTree[page].front();
    while (elements[static_cast<size_t>(found)].parent > 0) found = elements[static_cast<size_t>(found)].parent;
    return found;
}

// An element is made after its parent, so from the last to the first each one's kids are known before it.
void StructTree::FindPages() {
    begins.assign(elements.size(), -1);
    for (size_t index = elements.size(); index-- > 0;) {
        for (int at = elements[index].firstKid; at >= 0 && begins[index] < 0; at = kids[static_cast<size_t>(at)].next) {
            const Kid& kid = kids[static_cast<size_t>(at)];
            if (kid.kind == Kid::Mcid) begins[index] = kid.page;
            else if (kid.kind == Kid::Element) begins[index] = begins[static_cast<size_t>(kid.value)];
        }
    }
}

bool StructTree::InNote(int element) const {
    for (; element > 0; element = elements[static_cast<size_t>(element)].parent) {
        if (elements[static_cast<size_t>(element)].note) return true;
    }
    return false;
}

bool StructTree::CanHoldContent(StructType type) const {
    switch (type) {
    case StructType::Document:
    case StructType::L:
    case StructType::LI:
    case StructType::Div:
    case StructType::Sect:
    case StructType::Table:
    case StructType::THead:
    case StructType::TBody:
    case StructType::TR:
    case StructType::Note:
    case StructType::TOC:
        return false;
    default:
        return true;
    }
}

void StructTree::Open(int element) {
    if (open == element) return;
    Close();
    const StructType type = elements[static_cast<size_t>(element)].type;
    // Content where only elements may go is a renderer that did not open its element.
    assert(CanHoldContent(type));
    if (!CanHoldContent(type)) {
        Artifact();
        return;
    }
    const int page = static_cast<int>(parentTree.size()) - 1;
    std::vector<int>& mcids = parentTree.back();
    const int mcid = static_cast<int>(mcids.size());
    mcids.push_back(element);
    Element& target = elements[static_cast<size_t>(element)];
    if (target.page < 0) target.page = page;
    AddKid(element, Kid::Mcid, mcid, page);
    // "/P <</MCID 3>> BDC" in one append.
    char text[48];
    char* at = text;
    if (!out.empty() && out.back() != '\n') *at++ = '\n';
    *at++ = '/';
    const size_t length = kTypeNameLengths[static_cast<size_t>(type)];
    memcpy(at, TypeName(type), length);
    at += length;
    memcpy(at, " <</MCID ", 9);
    at = WriteUnsigned(at + 9, static_cast<uint32_t>(mcid));
    memcpy(at, ">> BDC\n", 7);
    out.append(text, static_cast<size_t>(at + 7 - text));
    open = element;
}

void StructTree::Close() {
    if (open >= 0 || artifactOpen) {
        NewLine();
        out += "EMC\n";
    }
    open = -1;
    artifactOpen = false;
}

int StructTree::LinkTextOf(int element) {
    Element& target = elements[static_cast<size_t>(element)];
    if (part2 && target.link < 0 && target.type == StructType::Link) {   // of the contents, of a note's number
        target.link = static_cast<int>(links.size());
        links.emplace_back();
    }
    return target.link;
}

void StructTree::Content(std::wstring_view text) {
    if (now.artifacts) {
        Artifact();
        return;
    }
    const int element = stack.back();
    Open(element);
    const int link = LinkTextOf(element);
    if (link < 0) return;
    std::u16string& linkText = links[static_cast<size_t>(link)].text;
    for (const wchar_t ch : text) {
        // wchar_t is UTF-16 on Windows: a surrogate is kept as it is.
        AppendUnit(linkText, static_cast<uint32_t>(ch));
    }
}

void StructTree::Artifact() {
    if (artifactOpen) return;
    Close();
    NewLine();
    out += "/Artifact BMC\n";
    artifactOpen = true;
}

void StructTree::BeginReversed() {
    Close();
    NewLine();
    out += "/ReversedChars BMC\n";
}

void StructTree::EndReversed() {
    Close();
    NewLine();
    out += "EMC\n";
}

void StructTree::PageBreak() {
    Close();
    parentTree.emplace_back();
    linkRects.emplace_back();
}

void StructTree::BeginCaptioned() {
    EndCaptioned();
    CloseLists(-1);
    now.group = { Begin(StructType::Sect), -1, 2 };
}

void StructTree::Captioned(bool caption) {
    if (now.group.sect < 0) return;
    End(now.group.caption);
    now.group.caption = -1;
    if (now.group.blocks-- == 0) EndCaptioned();
    else if (caption) now.group.caption = Begin(StructType::Caption);
}

void StructTree::EndCaptioned() {
    End(now.group.sect);
    now.group = {};
}

void StructTree::EnterBlocks() {
    scope++;
}

void StructTree::LeaveBlocks() {
    EndCaptioned();
    CloseLists(-1);
    scope--;
}

void StructTree::CloseLists(int level) {
    while (!lists.empty() && lists.back().scope == scope && lists.back().level > level) End(lists.back().list);
}

void StructTree::Block(bool listItem, ListKind kind, int level, int depth) {
    if (!listItem) {
        CloseLists(-1);
        return;
    }
    CloseLists(level);
    if (!lists.empty() && lists.back().scope == scope && lists.back().level == level) {
        // A numbered item after bullets begins a list of its own; task items join bullets, as on
        // GitHub.
        if ((lists.back().kind == ListKind::Ordered) != (kind == ListKind::Ordered)) {
            End(lists.back().list);
        } else if (lists.back().item >= 0) {
            End(lists.back().item);
        }
    }
    if (lists.empty() || lists.back().scope != scope || lists.back().level < level) {
        const int list = Begin(StructType::L);
        // A bullet list's markers are drawn by depth: a disc, a circle, then squares.
        AppendAttributes(list, kind == ListKind::Ordered ? " /A << /O /List /ListNumbering /Decimal >>"
            : kind == ListKind::Task && part2 ? " /A << /O /List /ListNumbering /Unordered >>"   // PDF 2.0: labels have a kind
            : kind == ListKind::Task ? " /A << /O /List /ListNumbering /None >>"
            : depth == 0 ? " /A << /O /List /ListNumbering /Disc >>"
            : depth == 1 ? " /A << /O /List /ListNumbering /Circle >>" : " /A << /O /List /ListNumbering /Square >>");
        lists.push_back({ scope, level, kind, list, -1 });
    }
    lists.back().item = Begin(StructType::LI);
    const int lbl = Begin(StructType::Lbl);
    End(lbl);
    now.label = lbl;
    now.labelCharacters = 0;
    Begin(StructType::LBody);
}

size_t StructTree::TakeLabel() {
    return now.label < 0 ? 0 : std::exchange(now.labelCharacters, 0);
}

void StructTree::LabelContent(std::u16string_view actualText) {
    if (now.label < 0) {
        Content();
        return;
    }
    if (!actualText.empty()) SetActualText(now.label, actualText);
    Open(now.label);
    now.label = -1;
}

void StructTree::EndLinkRun() {
    const Element& around = elements[static_cast<size_t>(stack.back())];
    if (around.link >= 0 && !links[static_cast<size_t>(around.link)].url.empty()) LinkRun({});
}

void StructTree::LinkRun(std::string_view url) {
    if (now.artifacts) return;   // a repeated table header: its links are left out
    const int top = stack.back();
    const Element& current = elements[static_cast<size_t>(top)];
    if (current.type == StructType::Link) {
        if (!url.empty() && links[static_cast<size_t>(current.link)].url == url) return;
        End(top);
    }
    if (url.empty()) return;
    const int link = Begin(StructType::Link);
    elements[static_cast<size_t>(link)].link = static_cast<int>(links.size());
    links.push_back({ {}, std::string(url) });
}

void StructTree::LinkRect() {
    const int top = stack.back();
    linkRects.back().push_back(elements[static_cast<size_t>(top)].type == StructType::Link ? top : -1);
}

void StructTree::SetText(int element, std::string_view utf8) {
    Element& target = elements[static_cast<size_t>(element)];
    if (target.link < 0) {
        target.link = static_cast<int>(links.size());
        links.emplace_back();
    }
    links[static_cast<size_t>(target.link)].text = Utf16(utf8);
}

void StructTree::TableBegin(size_t rows) {
    now.table = BeginBlock(StructType::Table);
    now.tableSection = -1;
    now.tableHead = rows > 1;
}

void StructTree::TableRow(size_t row, size_t columns, bool repeated) {
    if (repeated) {
        now.tableRow = -1;
        now.artifacts = true;
        return;
    }
    if (now.tableHead && row == 0) {
        now.tableSection = Begin(StructType::THead);
    } else if (now.tableHead && now.tableSection >= 0 && TypeOf(now.tableSection) == StructType::THead) {
        End(now.tableSection);
        now.tableSection = Begin(StructType::TBody);
    }
    now.tableRow = Begin(StructType::TR);
    now.tableCells.resize(columns);
    for (size_t column = 0; column < columns; column++) {
        const int cell = Begin(row == 0 ? StructType::TH : StructType::TD);
        if (row == 0) SetColumnScope(cell);
        End(cell);
        now.tableCells[column] = cell;
    }
}

void StructTree::TableCell(size_t column, bool openCell) {
    if (now.tableRow < 0 || column >= now.tableCells.size()) return;
    if (openCell) Resume(now.tableCells[column]);
    else End(now.tableCells[column]);
}

void StructTree::TableRowEnd() {
    if (now.tableRow < 0) now.artifacts = false;
    else End(now.tableRow);
}

void StructTree::TableEnd() {
    End(now.table);
}

void StructTree::Finish() {
    Close();
    lists.clear();
    stack.resize(1);
}

void StructTree::AddAnnotation(int element, int objectId) {
    annotations.push_back(element);
    annotationObjects.push_back(objectId);
    AddKid(element, Kid::Annotation, objectId, 0);
}

void StructTree::AppendLinkContents(std::string& entries, int element) const {
    const int link = elements[static_cast<size_t>(element)].link;
    const std::u16string_view text = link >= 0 ? std::u16string_view(links[static_cast<size_t>(link)].text) : u"";
    AppendTextString(entries, text.empty() ? std::u16string_view(u"Link") : text);
}

std::string StructTree::AnnotationEntries(int objectId) const {
    const auto found = std::lower_bound(annotationObjects.begin(), annotationObjects.end(), objectId);
    if (found == annotationObjects.end() || *found != objectId) return {};
    const size_t index = static_cast<size_t>(found - annotationObjects.begin());
    std::string entries = " /StructParent ";
    AppendUnsigned(entries, parentTree.size() + index);
    entries += " /Contents ";
    AppendLinkContents(entries, annotations[index]);
    return entries;
}

size_t StructTree::ObjectCount() const {
    return elements.size() + 2 + (notes ? 1 : 0) + (part2 ? 1 : 0);
}

std::string_view StructTree::Object(size_t index) const {
    const size_t start = index == 0 ? 0 : objectEnds[index - 1];
    return std::string_view(written).substr(start, objectEnds[index] - start);
}

void StructTree::Write(int rootId, const std::vector<int>& pageIds) {
    const auto id = [rootId](int element) { return rootId + 1 + element; };
    const int parentTreeId = rootId + 1 + static_cast<int>(elements.size());
    const int namespaceId = parentTreeId + (notes ? 2 : 1);
    root = rootId;
    // PDF/UA-2: the /Ref entries, and by element the number of its own among them, from 1.
    struct Ref {
        const int* targets;
        size_t count;
    };
    std::vector<Ref> refs;
    std::vector<uint32_t> refOf;
    if (part2) {
        FindPages();
        refOf.resize(elements.size());
        const auto refer = [&](int element, const int* targets, size_t count) {
            refs.push_back({ targets, count });
            refOf[static_cast<size_t>(element)] = static_cast<uint32_t>(refs.size());
        };
        for (const std::vector<NoteElements>& ofFile : noteElements) {
            for (const NoteElements& note : ofFile) {
                if (note.note < 0 || note.references.empty()) continue;
                refer(note.note, note.references.data(), note.references.size());
                for (const int reference : note.references) refer(reference, &note.note, 1);
            }
        }
        size_t entry = 0;
        for (size_t index = 0; contents != nullptr && index < elements.size(); index++) {
            if (elements[index].type != StructType::TOCI) continue;
            const size_t mark = entry < contents->size() ? (*contents)[entry] : std::string::npos;
            entry++;
            if (mark < headingElements.size()) refer(static_cast<int>(index), &headingElements[mark], 1);
        }
    }
    written.clear();
    objectEnds.clear();
    objectEnds.reserve(ObjectCount());
    Writer w(written);

    w.Room(160);
    w.Lit("<< /Type /StructTreeRoot /K ");
    w.Reference(id(0));
    w.Lit(" /ParentTree ");
    w.Reference(parentTreeId);
    w.Lit(" /ParentTreeNextKey ");
    w.Number(parentTree.size() + annotations.size());
    if (notes) {
        w.Lit(" /IDTree ");
        w.Reference(parentTreeId + 1);
    }
    if (part2) {
        w.Lit(" /Namespaces [");
        w.Reference(namespaceId);
        w.Char(']');
    }
    w.Lit(" >>");
    objectEnds.push_back(w.Size());

    for (size_t index = 0; index < elements.size(); index++) {
        // /Type /StructElem is optional (ISO 32000-1, Table 323); left out, as a tagged document
        // has an element for every paragraph and table cell.
        const Element& element = elements[index];
        w.Room(160 + (element.attributesEnd - element.attributes));
        w.Lit("<< /S /");
        if (part2 && element.note) {
            w.Lit("FENote");
        } else {
            const char* name = TypeName(element.type);
            w.Bytes(name, kTypeNameLengths[static_cast<size_t>(element.type)]);
        }
        if (part2 && (index == 0 || element.note)) {
            w.Lit(" /NS ");
            w.Reference(namespaceId);
        }
        if (element.file >= 0) {
            w.Lit(" /AF [");
            w.Reference(firstFile + element.file * 2);
            w.Char(']');
        }
        if (part2 && refOf[index] != 0) {
            const Ref& ref = refs[refOf[index] - 1];
            w.Room(ref.count * 16 + 160);
            for (size_t target = 0; target < ref.count; target++) {
                if (target == 0) w.Lit(" /Ref [");
                else w.Char(' ');
                w.Reference(id(ref.targets[target]));
            }
            w.Char(']');
        }
        w.Lit(" /P ");
        w.Reference(element.parent < 0 ? rootId : id(element.parent));
        if (element.page >= 0) {
            w.Lit(" /Pg ");
            w.Reference(pageIds[static_cast<size_t>(element.page)]);
        }
        if (element.note) {
            w.Lit(" /ID ");
            w.NoteId(index);
        }
        if (element.firstKid >= 0) {
            const bool many = element.firstKid != element.lastKid;
            if (many) w.Lit(" /K [");
            else w.Lit(" /K ");
            for (int at = element.firstKid; at >= 0;) {
                const Kid& kid = kids[static_cast<size_t>(at)];
                w.Room(56);
                if (kid.kind == Kid::Element) {
                    w.Reference(id(kid.value));
                } else if (kid.kind == Kid::Annotation) {
                    w.Lit("<< /Type /OBJR /Obj ");
                    w.Reference(kid.value);
                    w.Lit(" >>");
                } else if (kid.page == element.page) {
                    w.Number(static_cast<size_t>(kid.value));
                } else {
                    w.Lit("<< /Type /MCR /Pg ");
                    w.Reference(pageIds[static_cast<size_t>(kid.page)]);
                    w.Lit(" /MCID ");
                    w.Number(static_cast<size_t>(kid.value));
                    w.Lit(" >>");
                }
                at = kid.next;
                if (at >= 0) w.Char(' ');
            }
            if (many) w.Char(']');
        }
        w.Room(4 + (element.attributesEnd - element.attributes));
        w.Bytes(pool.data() + element.attributes, element.attributesEnd - element.attributes);
        w.Lit(" >>");
        objectEnds.push_back(w.Size());
    }

    // Each page's elements by MCID, then each annotation's Link by its key.
    w.Room(16);
    w.Lit("<< /Nums [");
    for (size_t page = 0; page < parentTree.size(); page++) {
        const std::vector<int>& elementsOfPage = parentTree[page];
        w.Room(24 + elementsOfPage.size() * 16);
        if (page != 0) w.Char(' ');
        w.Number(page);
        w.Lit(" [");
        for (size_t mcid = 0; mcid < elementsOfPage.size(); mcid++) {
            if (mcid != 0) w.Char(' ');
            w.Reference(id(elementsOfPage[mcid]));
        }
        w.Char(']');
    }
    for (size_t index = 0; index < annotations.size(); index++) {
        w.Room(32);
        w.Char(' ');
        w.Number(parentTree.size() + index);
        w.Char(' ');
        w.Reference(id(annotations[index]));
    }
    w.Room(8);
    w.Lit("] >>");
    objectEnds.push_back(w.Size());

    if (notes) {
        w.Room(16);
        w.Lit("<< /Names [");
        bool first = true;
        for (size_t index = 0; index < elements.size(); index++) {
            if (!elements[index].note) continue;
            w.Room(48);
            if (!first) w.Char(' ');
            first = false;
            w.NoteId(index);
            w.Char(' ');
            w.Reference(id(static_cast<int>(index)));
        }
        w.Room(8);
        w.Lit("] >>");
        objectEnds.push_back(w.Size());
    }
    if (part2) {
        w.Room(80);
        w.Lit("<< /Type /Namespace /NS (http://iso.org/pdf2/ssn) >>");
        objectEnds.push_back(w.Size());
    }
    w.Finish();
}

} // namespace TinyPdf::Internal
