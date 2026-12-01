// SPDX-License-Identifier: Apache-2.0

#pragma once

// Mermaid diagrams without a browser: a bounded subset of fifteen of Mermaid's diagram types
// (flowcharts, sequence diagrams, pie charts, state, class and ER diagrams, XY and gantt charts,
// timelines, quadrant charts, user journeys, kanban boards, packet diagrams, mind maps, git
// graphs), laid out here and written as an SVG document that Internal::ConvertSvg draws as a
// form, so both renderers show a diagram as they show an SVG image, its text in the document's
// font. The contract (syntax, limits, what is drawn) is docs/development/native_mermaid.md. Built
// at -Os: a diagram is laid out once per document.

#include "rayomd/tiny_pdf.h"
#include "svg.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal::Mermaid {

// The colours a diagram is drawn in, each 0xRRGGBB.
struct Palette {
    uint32_t text;            // labels, titles, message text
    uint32_t line;            // edges, messages, lifelines, pie slice borders
    uint32_t nodeFill;        // node and participant boxes
    uint32_t nodeStroke;
    uint32_t clusterFill;     // subgraphs, edge label backgrounds, activations, block labels
    uint32_t clusterStroke;   // subgraphs, block frames
    uint32_t noteFill;        // sequence notes
    uint32_t accent;          // autonumber marks, derived series colours
    uint32_t muted;           // secondary text: axis ticks, dates, commit ids
    uint32_t critical;        // critical gantt tasks
    uint32_t series[8];       // pie slices, plots, sections, branches; kDerived: see SeriesColour
};

// A series colour the palette leaves to SeriesColour's derivation.
constexpr uint32_t kDerived = 0xFF000000u;

// Mermaid's default theme, for callers without a theme of their own.
constexpr Palette kDefaultPalette = { 0x333333, 0x333333, 0xECECFF, 0x9370DB, 0xFFFFDE, 0xAAAA33, 0xFFF5AD, 0x9370DB,
    0x666666, 0xFF8888, { kDerived, kDerived, kDerived, kDerived, kDerived, kDerived, kDerived, kDerived } };
// PdfOptions::blackText: black text and lines on light grey fills; the accent is mid grey, as
// autonumber marks show their numbers on it in the node fill. The series are eight greys of
// luminance 0.5 to 0.85, each at least 0.1 from the next: print_colors.cpp keeps them grey (it
// blackens below 0.5), so neighbouring pie slices and bars stay apart and black labels show on all.
constexpr Palette kPrintPalette = { 0x000000, 0x000000, 0xEEEEEE, 0x000000, 0xF7F7F7, 0xAAAAAA, 0xE0E0E0, 0x777777,
    0x555555, 0x999999, { 0x808080, 0xD9D9D9, 0xA6A6A6, 0xCCCCCC, 0x8C8C8C, 0xBFBFBF, 0x999999, 0xB3B3B3 } };

// The palette a build draws its diagrams in: kDefaultPalette, a theme's accent-color in the node
// borders and the accent, then the theme's --rayo-* colours (PdfTheme::palette); with blackText,
// kPrintPalette alone.
Palette PaletteFor(const PdfTheme& theme, bool blackText);

// The colour of series `index` (pie slices, plots, sections, branches): series[index % 8] where
// the palette sets it, from the ninth on tinted towards nodeFill; else derived from accent and
// clusterStroke, their channels rotated and tinted, as pie slices always were.
uint32_t SeriesColour(const Palette& palette, size_t index);

// The colour of text on `fill`: the palette's text colour where its luminance is at least as far
// from the fill's as the opposite extreme's, else that extreme (white for a dark text colour,
// black for a light one).
uint32_t TextOn(const Palette& palette, uint32_t fill);

// A Mermaid source (the fence's content) as an SVG document that Internal::ConvertSvg draws:
// sizes in px user units, text measured with host.TextWidth (the converter's own measure),
// arrowheads as polygons (the converter draws no <marker>), no foreignObject, no scripts,
// only presentation attributes. False when the type, the syntax or a limit is not supported.
bool ToSvg(std::string_view source, SvgHost& host, const Palette& palette, std::string& svg);

// Where ToSvg placed what it drew, in the SVG's user units before any scaling to fit: for the
// layout checks of tests/mermaid_tests.inc.
struct Geometry {
    struct Box {
        double x, y, width, height;
        int shape;   // a node's Shape, else -1
    };
    // Node shapes of flowcharts and mind maps; participants of sequence diagrams are kRect boxes.
    enum Shape { kRect, kRound, kStadium, kSubroutine, kCylinder, kCircle, kRhombus, kHexagon,
                 kLeanRight, kLeanLeft, kTrapezoid, kTrapezoidAlt, kCloud, kBang };
    struct End {
        double x, y;   // where the edge or message touches its node
        int node;      // the index into nodes, or -1 for a subgraph or a lifeline
    };
    std::vector<Box> nodes;      // flowchart nodes, the top row of participants
    std::vector<Box> clusters;   // subgraphs, sequence notes and blocks, the pie
    std::vector<Box> texts;      // each line of text as measured: baseline - 0.8 size to baseline + 0.2 size
    std::vector<int> textNode;   // per text, the node it labels, or -1
    std::vector<End> ends;       // each drawn edge's two ends, source first
};

// ToSvg that also fills `geometry`.
bool ToSvg(std::string_view source, SvgHost& host, const Palette& palette, std::string& svg, Geometry* geometry);

// How many diagrams the process has laid out for documents (tiny_pdf.cpp, ImageRegistry::AddDiagram),
// not counting those taken from its cache of drawn diagrams, and that cache dropped: for its tests.
uint64_t Layouts();
void ForgetDiagrams();

} // namespace TinyPdf::Internal::Mermaid
