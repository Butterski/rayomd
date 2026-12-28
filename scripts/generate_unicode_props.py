#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generates src/core/unicode_props.inc, the tables of src/core/unicode_props.cpp, from the Unicode Character Database.

    python3 scripts/generate_unicode_props.py --ucd DIR [--fetch] [--check]

DIR holds the files of PINNED_INPUTS; --fetch downloads the missing ones into it. Each must have the SHA-256 named here.
With --check nothing is written: the file on disk must be what would be generated, and a small C++ program, compiled here
with src/core/unicode_props.cpp by $CXX (else c++, g++ or clang++), must give for every code point from 0 to 10FFFF, and
for every pair of a character and a mark, what the database says.

For another Unicode version change VERSION and the sums, then the test data of bidi_tests.inc (its first comment says how).

This is a developer tool: the generated file is committed and no build step runs it. Python 3 standard library only.

Exit status: 0 success; 1 --check found a difference; 2 an input was rejected, the data does not fit the tables, or there
is no compiler (nothing is written then).
"""
from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
CORE = ROOT / "src" / "core"
OUTPUT = CORE / "unicode_props.inc"

VERSION = "18.0.0"
BASE_URL = "https://www.unicode.org/Public/%s/ucd/" % VERSION
# File name -> (path under BASE_URL, SHA-256)
PINNED_INPUTS = {
    "UnicodeData.txt": ("UnicodeData.txt", "0736451de439ae7baf1425136617da495e09ee5afbe6e394374db7009ea08950"),
    "DerivedBidiClass.txt": ("extracted/DerivedBidiClass.txt",
                             "d9e23222522551348ea1ccfbb4f62efbf98982afb95840f8959c08ed992c5607"),
    "BidiMirroring.txt": ("BidiMirroring.txt", "cd54810ebf52f0e61a730c8b9cb25975de6c85f6d788a559b416afd548923fd6"),
    "BidiBrackets.txt": ("BidiBrackets.txt", "4b3b62e4a14b84ee752808c810c602534921c09a4a1bf78cfbee566d66c125b3"),
    "ArabicShaping.txt": ("ArabicShaping.txt", "8ccde4ebd070500a68e8bcb9d5514522fb0bebe57b9ebad3ff925b8e1e669f83"),
    "DerivedJoiningType.txt": ("extracted/DerivedJoiningType.txt",
                               "e2408ff2c92b175b0f7bf62c989bbb54c7b077528fe31f8d69b96fa09e7d61ed"),
    "Scripts.txt": ("Scripts.txt", "0071fd81b6aeae25f6e8bce8efec3066a6476a91b49bdb2f52dc76e817862a6a"),
    "ScriptExtensions.txt": ("ScriptExtensions.txt", "5c9d34a922f687726f2a8bcf57d49f905987e51f1b21b58c95a00fbe255cec23"),
    "emoji-data.txt": ("emoji/emoji-data.txt", "80d00f8e616a0ef27fd6b8de3b758c06383b5d917e2977709578e68baf733bf1"),
}

CODE_POINTS = 0x110000
TABLE_END = 0x20000             # kTableEnd in unicode_props.cpp
LEAF, MIDDLE = 16, 8            # characters a leaf, leaves a middle block

# In the order of the enums of unicode_props.h.
CLASSES = ("L", "R", "AL", "EN", "ES", "ET", "AN", "CS", "NSM", "BN", "B", "S", "WS", "ON", "LRE", "LRO", "RLE", "RLO",
           "PDF", "LRI", "RLI", "FSI", "PDI")
JOINING = ("U", "R", "L", "D", "C", "T")
LONG_CLASSES = {"Left_To_Right": "L", "Right_To_Left": "R", "Arabic_Letter": "AL", "European_Terminator": "ET"}

# The scripts whose marks and compositions the tables hold: Script value -> its short name in ScriptExtensions.txt.
SCRIPTS = {"Hebrew": "Hebr", "Arabic": "Arab", "Syriac": "Syrc", "Thaana": "Thaa", "Nko": "Nkoo", "Samaritan": "Samr",
           "Mandaic": "Mand", "Adlam": "Adlm", "Hanifi_Rohingya": "Rohg"}
COMMON_MARKS = range(0x300, 0x370)

# Arabic presentation forms: the kinds of forms in the order of PresentationForm's `form`, the letters that have some in the
# tables, and the ligatures: those of two letters or of a shadda and a vowel that HarfBuzz makes for fonts without features.
FORMS = ("<isolated>", "<final>", "<initial>", "<medial>")
FORM_LETTERS = range(0x621, 0x6D4)
LIGATURES = (
    0xFC08, 0xFC0E, 0xFC12, 0xFC32, 0xFC3F, 0xFC40, 0xFC41, 0xFC42, 0xFC43, 0xFC44, 0xFC4E, 0xFC5E, 0xFC60, 0xFC61, 0xFC62,
    0xFC6A, 0xFC6D, 0xFC6F, 0xFC70, 0xFC73, 0xFC75, 0xFC86, 0xFC8F, 0xFC91, 0xFC94, 0xFC9C, 0xFC9D, 0xFC9E, 0xFC9F, 0xFCA1,
    0xFCA2, 0xFCA3, 0xFCA4, 0xFCA8, 0xFCAA, 0xFCAC, 0xFCB0, 0xFCC9, 0xFCCA, 0xFCCB, 0xFCCC, 0xFCCD, 0xFCCE, 0xFCCF, 0xFCD0,
    0xFCD1, 0xFCD2, 0xFCD3, 0xFCD5, 0xFCDA, 0xFCDB, 0xFCDC, 0xFCDD, 0xFD30, 0xFEF5, 0xFEF6, 0xFEF7, 0xFEF8, 0xFEF9, 0xFEFA,
    0xFEFB, 0xFEFC)

TURNS, OPENS, CLOSES, MOST = 0x20, 0x40, 0x80, 0x1F     # MirrorKind in unicode_props.cpp


class Failure(Exception):
    """An input was rejected, or the data does not fit the tables."""


def expect(condition: bool, what: str) -> None:
    if not condition:
        raise Failure(what)


# ---- the database ---------------------------------------------------------------------------------------------------

def read_inputs(folder: Path, fetch: bool) -> dict[str, str]:
    texts = {}
    for name, (path, digest) in PINNED_INPUTS.items():
        file = folder / name
        if not file.exists() and fetch:
            folder.mkdir(parents=True, exist_ok=True)
            with urllib.request.urlopen(BASE_URL + path) as reply:
                file.write_bytes(reply.read())
        expect(file.exists(), "%s is missing: fetch %s%s, or pass --fetch" % (file, BASE_URL, path))
        data = file.read_bytes()
        expect(hashlib.sha256(data).hexdigest() == digest, "%s is not the pinned file of Unicode %s" % (file, VERSION))
        texts[name] = data.decode("utf-8")
    return texts


def records(text: str):
    """The fields of each line that is data, the first as a range of code points."""
    for line in text.splitlines():
        line = line.split("#")[0].strip()
        if line:
            fields = [field.strip() for field in line.split(";")]
            yield span(fields[0]), fields[1:]


def span(field: str) -> range:
    ends = field.split("..")
    return range(int(ends[0], 16), int(ends[-1], 16) + 1)


class Database:
    def __init__(self, texts: dict[str, str]) -> None:
        self.bidi = ["L"] * CODE_POINTS
        for line in texts["DerivedBidiClass.txt"].splitlines():
            missing = re.match(r"# @missing: (\S+); (\S+)", line)
            if missing:
                for point in span(missing[1]):
                    self.bidi[point] = LONG_CLASSES[missing[2]]
        for points, fields in records(texts["DerivedBidiClass.txt"]):
            for point in points:
                self.bidi[point] = fields[0]

        # 2 for the emoji that are shown in colour without a selector (Emoji_Presentation), 1 for the others.
        self.emoji: dict[int, int] = {}
        for wanted, kind in (("Emoji", 1), ("Emoji_Presentation", 2)):
            for points, fields in records(texts["emoji-data.txt"]):
                if fields[0] == wanted:
                    self.emoji.update(dict.fromkeys(points, kind))

        category = ["Cn"] * CODE_POINTS
        self.combining = [0] * CODE_POINTS
        self.decompositions: dict[int, tuple[int, ...]] = {}
        self.presentations: dict[int, tuple[str, tuple[int, ...]]] = {}      # of the blocks of Arabic presentation forms
        first = 0
        for points, fields in records(texts["UnicodeData.txt"]):
            if fields[0].endswith(", First>"):
                first = points[0]
                continue
            if fields[0].endswith(", Last>"):
                points = range(first, points[0] + 1)
            for point in points:
                category[point] = fields[1]
                self.combining[point] = int(fields[2])
            if fields[4] and not fields[4].startswith("<"):
                self.decompositions[points[0]] = tuple(int(part, 16) for part in fields[4].split())
            elif 0xFB50 <= points[0] <= 0xFEFC and fields[4].split()[0:1] and fields[4].split()[0] in FORMS:
                kind, *parts = fields[4].split()
                self.presentations[points[0]] = kind, tuple(int(part, 16) for part in parts)

        # What ArabicShaping.txt does not list is T with the categories Mn, Me and Cf, else U.
        self.joining = ["T" if kind in ("Mn", "Me", "Cf") else "U" for kind in category]
        for points, fields in records(texts["ArabicShaping.txt"]):
            self.joining[points[0]] = fields[1]
        derived = ["U"] * CODE_POINTS
        for points, fields in records(texts["DerivedJoiningType.txt"]):
            for point in points:
                derived[point] = fields[0]
        expect(derived == self.joining, "DerivedJoiningType.txt is not what ArabicShaping.txt's rule gives")

        self.mirrors = {points[0]: int(fields[0], 16) for points, fields in records(texts["BidiMirroring.txt"])}
        self.brackets = {points[0]: (int(fields[0], 16), fields[1])
                         for points, fields in records(texts["BidiBrackets.txt"])}

        self.own = set()        # the characters of SCRIPTS
        for points, fields in records(texts["Scripts.txt"]):
            if fields[0] in SCRIPTS:
                self.own.update(points)
        used = set(self.own)    # and those used with them
        for points, fields in records(texts["ScriptExtensions.txt"]):
            if set(SCRIPTS.values()) & set(fields[0].split()):
                used.update(points)
        used.update(COMMON_MARKS)
        self.marks = {point: self.combining[point] for point in sorted(used) if self.combining[point]}

    def normal(self, points) -> tuple[int, ...]:
        """Normalization Form D."""
        whole: list[int] = []
        for point in points:
            whole += self.normal(self.decompositions[point]) if point in self.decompositions else [point]
        for end in range(len(whole), 1, -1):
            for at in range(1, end):
                if 0 < self.combining[whole[at]] < self.combining[whole[at - 1]]:
                    whole[at - 1], whole[at] = whole[at], whole[at - 1]
        return tuple(whole)

    def forms(self) -> dict[tuple[int, int], int]:
        """(letter, form) of the letters' presentation forms."""
        return {(parts[0], FORMS.index(kind)): point for point, (kind, parts) in self.presentations.items()
                if len(parts) == 1 and parts[0] in FORM_LETTERS}

    def ligatures(self) -> list[tuple[int, int, int]]:
        """(ligature, first, second) with the forms its two letters have; a shadda comes before its vowel."""
        forms, out = self.forms(), []
        for point in LIGATURES:
            kind, parts = self.presentations[point]
            if parts[0] == 0x20:
                expect(len(parts) == 3 and parts[2] == 0x651, "U+%04X is no shadda and vowel" % point)
                out.append((point, 0x651, parts[1]))
                continue
            expect(len(parts) == 2, "U+%04X is no ligature of two letters" % point)
            joined_before, joined_after = kind in ("<final>", "<medial>"), kind in ("<initial>", "<medial>")
            out.append((point, forms[parts[0], 3 if joined_before else 2], forms[parts[1], 3 if joined_after else 1]))
        return out

    def pairs(self) -> tuple[list[tuple[int, int, int]], list[tuple[int, int, int]]]:
        """(composed, base, mark) of the decompositions, then of the other pairs equivalent to a composed character."""
        listed = {point: parts for point, parts in self.decompositions.items() if point in self.own}
        expect(all(len(parts) == 2 for parts in listed.values()), "a decomposition is no pair")
        decompositions = [(point, *listed[point]) for point in sorted(listed)]
        composed = {self.normal([point]): point for point in listed}
        expect(len(composed) == len(listed), "two characters have one decomposition")
        bases = sorted(set(listed) | {part for parts in composed for part in parts})
        marks = sorted({part for parts in composed for part in parts if self.combining[part]})
        others = []
        for base in bases:
            for mark in marks:
                point = composed.get(self.normal([base, mark]))
                if point is not None and (point, base, mark) not in decompositions:
                    others.append((point, base, mark))
        return decompositions, sorted(others)


# ---- the tables -----------------------------------------------------------------------------------------------------

def overlapped(blocks: set[tuple[int, ...]]) -> tuple[list[int], dict[tuple[int, ...], int]]:
    """One list that has every block somewhere, each where its start repeats most of the end of those before it."""
    order = sorted(blocks, key=lambda block: (-len(set(block)), block))
    size = len(order[0])
    whole: list[int] = []
    places: dict[tuple[int, ...], int] = {}
    while len(places) < len(order):
        shared = size - 1
        while True:
            tail = tuple(whole[len(whole) - shared:]) if shared else ()
            block = next((block for block in order if block not in places and block[:shared] == tail), None)
            if block is not None:
                break
            shared -= 1
        start = max(0, len(whole) - size + 1)
        whole += block[shared:]
        for at in range(start, len(whole) - size + 1):
            places.setdefault(tuple(whole[at:at + size]), at)
        places = {block: at for block, at in places.items() if block in blocks}
    return whole, places


def split(values: list[int], size: int) -> list[tuple[int, ...]]:
    return [tuple(values[at:at + size]) for at in range(0, len(values), size)]


def far_properties(point: int) -> tuple[str, str]:
    """FarProperties of unicode_props.cpp."""
    if point & 0xFFFE == 0xFFFE:
        return "BN", "U"
    if not 0xE0000 <= point <= 0xE0FFF:
        return "L", "U"
    if 0xE0100 <= point <= 0xE01EF:
        return "NSM", "T"
    return "BN", "T" if point == 0xE0001 or 0xE0020 <= point <= 0xE007F else "U"


def property_tables(data: Database) -> dict[str, tuple[str, list[int]]]:
    values = [CLASSES.index(data.bidi[point]) | JOINING.index(data.joining[point]) << 5 for point in range(TABLE_END)]
    expect(all((data.bidi[point], data.joining[point]) == far_properties(point) for point in range(TABLE_END, CODE_POINTS)),
           "FarProperties of unicode_props.cpp is not what the database has past the tables")
    leaves = split(values, LEAF)
    whole, places = overlapped(set(leaves))
    blocks = split([places[leaf] for leaf in leaves], MIDDLE)
    numbers: dict[tuple[int, ...], int] = {}
    top = [numbers.setdefault(block, len(numbers)) for block in blocks]
    expect(len(numbers) <= 256, "more than 256 middle blocks")
    return {
        "kPropertyTop": ("uint8_t", top),
        "kPropertyMiddle": ("uint16_t", [place for block in numbers for place in block]),
        "kPropertyLeaves": ("uint8_t", whole),
    }


def mirror_tables(data: Database) -> dict[str, tuple[str, list[int]]]:
    expect(all(data.mirrors.get(other) == point for point, other in data.mirrors.items()), "a mirror is not mutual")
    expect(all(data.mirrors.get(point) == other for point, (other, _) in data.brackets.items()),
           "a bracket's pair is not its mirror")
    # What is in U+1D800 to U+1DFFF goes where the surrogates are, as FindMirror looks for it.
    expect(all(point <= 0xFFFF or 0x1D800 <= point <= 0x1DFFF for point in data.mirrors), "a mirror is elsewhere past U+FFFF")
    mirrors = {point & 0xFFFF: other & 0xFFFF for point, other in data.mirrors.items()}
    brackets = {point & 0xFFFF: kind for point, (_, kind) in data.brackets.items()}
    expect(len(mirrors) == len(data.mirrors), "a surrogate is mirrored")

    def bracket(point: int) -> int:
        return {"o": OPENS, "c": CLOSES}[brackets[point]] if point in brackets else 0

    points = sorted(mirrors)
    first, other, kinds = [], [], []
    at = 0
    while at < len(points):
        start, mirror, kind = points[at], mirrors[points[at]], bracket(points[at])
        count = 0
        if mirror == start + 1 and kind != CLOSES:
            closing = CLOSES if kind else 0
            while (count + 2 <= MOST and at + count + 1 < len(points) and points[at + count] == start + count and
                   mirrors[start + count] == start + count + 1 and bracket(start + count) == kind and
                   bracket(start + count + 1) == closing):
                count += 2
            expect(count > 0, "a bracket mirrors what is none")
            kind |= TURNS
        else:
            while (count < MOST and at + count < len(points) and points[at + count] == start + count and
                   mirrors[start + count] == mirror + count and bracket(start + count) == kind):
                count += 1
        first.append(start)
        other.append(mirror)
        kinds.append(kind | count)
        at += count
    return {
        "kMirrorFirst": ("uint16_t", first),
        "kMirrorOf": ("uint16_t", other),
        "kMirrorKinds": ("uint8_t", kinds),
    }


def mark_table(data: Database) -> dict[str, tuple[str, list[int]]]:
    runs: list[list[int]] = []
    for point, combining in data.marks.items():
        if runs and runs[-1][0] + runs[-1][1] + 1 == point and runs[-1][2] == combining and runs[-1][1] < 0x7F:
            runs[-1][1] += 1
        else:
            runs.append([point, 0, combining])
    expect(runs[-1][0] < TABLE_END, "a mark is past the tables")
    return {"kMarks": ("uint32_t", [point << 15 | more << 8 | combining for point, more, combining in runs])}


def emoji_table(data: Database) -> dict[str, tuple[str, list[int]]]:
    runs: list[list[int]] = []
    for point, kind in sorted(data.emoji.items()):
        if runs and runs[-1][0] + runs[-1][1] + 1 == point and runs[-1][2] == kind and runs[-1][1] < 0x7F:
            runs[-1][1] += 1
        else:
            runs.append([point, 0, kind])
    return {"kEmoji": ("uint32_t", [point << 8 | more << 1 | kind - 1 for point, more, kind in runs])}


def form_table(data: Database) -> dict[str, tuple[str, list[int]]]:
    forms = data.forms()
    runs: list[list[int]] = []
    for (letter, form), point in sorted(forms.items()):
        if runs and runs[-1][0] == letter and runs[-1][1] + runs[-1][3] == form and runs[-1][2] + runs[-1][3] == point:
            runs[-1][3] += 1
        else:
            runs.append([letter, form, point, 1])
    return {"kForms": ("uint32_t", [(letter - 0x600) << 24 | form << 22 | count << 16 | point for letter, form, point, count in runs])}


WIDTHS = {"uint8_t": 1, "uint16_t": 2, "uint32_t": 4}


def generate(data: Database) -> tuple[str, int]:
    """The text of the file and the size of its tables in bytes."""
    lines = [
        "// Generated by scripts/generate_unicode_props.py; do not edit.",
        "//",
        "// Derived from data files of the Unicode Character Database %s (%s)," % (VERSION, BASE_URL),
        "// Copyright (c) 1991-2026 Unicode, Inc., under the Unicode License v3: see NOTICE.",
        "// Their SHA-256:",
    ]
    lines += ["//   %s  %s" % (digest, name) for name, (_, digest) in PINNED_INPUTS.items()]
    lines += ["", "// Included once, by unicode_props.cpp, inside its unnamed namespace.", ""]
    size = 0

    def add(name: str, kind: str, texts: list[str], count: int, each: int, comment: str) -> None:
        nonlocal size
        size += count * each
        lines.append("// " + comment)
        lines.append("constexpr %s %s[%d] = {" % (kind, name, count))
        line = "   "
        for text in texts:
            if len(line) + len(text) + 2 > 124:
                lines.append(line)
                line = "   "
            line += " " + text + ","
        lines.append(line)
        lines.append("};")

    comments = {
        "kPropertyTop": "The block of kPropertyMiddle, 8 entries each, for 128 characters.",
        "kPropertyMiddle": "Where in kPropertyLeaves the 16 characters are.",
        "kPropertyLeaves": "A character's BidiClass in the low 5 bits, its JoiningType above.",
        "kMirrorFirst": "Characters that have a mirror, in runs: the first one,",
        "kMirrorOf": "the one that mirrors it,",
        "kMirrorKinds": "and MirrorKind's bits with the number of characters.",
        "kMarks": "Runs of marks of one class: the first << 15 | how many more << 8 | Canonical_Combining_Class.",
        "kEmoji": "Runs of emoji: the first << 8 | how many more << 1 | whether Emoji_Presentation is theirs.",
        "kForms": "Presentation forms: a letter less 0x600 << 24 | a form << 22 | how many from it on << 16 | the character of the first.",
    }
    for tables in (property_tables(data), mirror_tables(data), mark_table(data), emoji_table(data), form_table(data)):
        for name, (kind, values) in tables.items():
            expect(max(values) < 256 ** WIDTHS[kind], "%s does not fit %s" % (name, kind))
            wide = max(values) > 0xFF
            add(name, kind, ["0x%X" % value if wide else str(value) for value in values], len(values), WIDTHS[kind],
                comments[name])
    decompositions, others = data.pairs()
    expect(max(max(pair) for pair in decompositions + others) <= 0xFFFF, "a pair does not fit uint16_t")
    lines.append("constexpr size_t kDecompositions = %d;" % len(decompositions))
    add("kPairs", "CharacterPair", ["{ 0x%X, 0x%X, 0x%X }" % pair for pair in decompositions + others],
        len(decompositions) + len(others), 6,
        "Decompositions by character, then what else composes.")
    ligatures = data.ligatures()
    add("kLigatures", "CharacterPair", ["{ 0x%X, 0x%X, 0x%X }" % entry for entry in ligatures], len(ligatures), 6,
        "Presentation forms of two letters, of the forms of those.")
    return "\n".join(lines) + "\n", size


# ---- the check ------------------------------------------------------------------------------------------------------

DUMP = r"""
#include "unicode_props.h"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>

using namespace TinyPdf::Internal;

// For every code point ten uint32_t: class, joining type, combining class, mirror, bracket, opens, the decomposition
// (whether, base, mark) and what it is as an emoji. Then for each argument, a mark, and each code point U that composes with it: mark, U, composed.
// Then the same for U+0627 and U+05E9 before every code point, the arguments' order turned round. Last, after three zeros,
// each letter, form and its presentation form, and each two of the characters of a ligature and the ligature.
int main(int count, char** marks) {
    for (uint32_t point = 0; point < 0x110000; point++) {
        bool opens = false;
        uint32_t base = 0, mark = 0;
        const uint32_t bracket = BidiBracket(point, opens);
        const bool parts = DecomposePair(point, base, mark);
        const uint32_t values[10] = { static_cast<uint32_t>(BidiClassOf(point)), static_cast<uint32_t>(JoiningTypeOf(point)),
            CombiningClassOf(point), BidiMirror(point), bracket, opens, parts, base, mark,
            static_cast<uint32_t>(EmojiKindOf(point)) };
        std::fwrite(values, 4, 10, stdout);
    }
    for (int index = 1; index < count; index++) {
        const uint32_t mark = static_cast<uint32_t>(std::atoi(marks[index]));
        for (uint32_t point = 0; point < 0x110000; point++) {
            const uint32_t values[3] = { point, mark, ComposePair(point, mark) };
            if (values[2] != 0) std::fwrite(values, 4, 3, stdout);
        }
    }
    for (const uint32_t base : { 0x627u, 0x5E9u }) {
        for (uint32_t point = 0; point < 0x110000; point++) {
            const uint32_t values[3] = { base, point, ComposePair(base, point) };
            if (values[2] != 0) std::fwrite(values, 4, 3, stdout);
        }
    }
    const uint32_t end[3] = {};
    std::fwrite(end, 4, 3, stdout);
    for (uint32_t point = 0; point < 0x110000; point++) {
        for (uint32_t form = 0; form < 4; form++) {
            const uint32_t values[3] = { point, form, PresentationForm(point, form) };
            if (values[2] != 0) std::fwrite(values, 4, 3, stdout);
        }
    }
    for (uint32_t first = 0x600; first < 0x10000; first = first == 0x6FF ? 0xFB50 : first + 1) {
        for (uint32_t second = 0x600; second < 0x10000; second = second == 0x6FF ? 0xFB50 : second + 1) {
            const uint32_t values[3] = { first, second, PresentationLigature(first, second) };
            if (values[2] != 0) std::fwrite(values, 4, 3, stdout);
        }
    }
    return 0;
}
"""


def expected_record(data: Database, point: int, parts: dict[int, tuple[int, int]]) -> tuple[int, ...]:
    bracket, kind = data.brackets.get(point, (0, "n"))
    base, mark = parts.get(point, (0, 0))
    return (CLASSES.index(data.bidi[point]), JOINING.index(data.joining[point]), data.marks.get(point, 0),
            data.mirrors.get(point, point), {0x2329: 0x3008, 0x232A: 0x3009}.get(bracket, bracket), int(kind == "o"),
            int(point in parts), base, mark, data.emoji.get(point, 0))


def check_lookups(data: Database) -> list[str]:
    compiler = os.environ.get("CXX") or next((name for name in ("c++", "g++", "clang++") if shutil.which(name)), None)
    expect(compiler is not None, "--check needs a C++ compiler: set CXX")
    decompositions, others = data.pairs()
    marks = sorted({mark for _, _, mark in decompositions + others})
    with tempfile.TemporaryDirectory() as folder:
        source, program = Path(folder) / "dump.cpp", Path(folder) / "dump"
        source.write_text(DUMP, encoding="ascii")
        subprocess.run([compiler, "-std=c++17", "-O2", "-I", str(CORE), str(source), str(CORE / "unicode_props.cpp"),
                        "-o", str(program)], check=True)
        dump = subprocess.run([str(program), *map(str, marks)], check=True, stdout=subprocess.PIPE).stdout

    differences = []
    parts = {composed: (base, mark) for composed, base, mark in decompositions}
    end = CODE_POINTS * 40
    for point, got in enumerate(struct.iter_unpack("=10I", dump[:end])):
        if got != expected_record(data, point, parts):
            differences.append("U+%04X: %s, not %s" % (point, got, expected_record(data, point, parts)))
    # Every pair, by the definition: Normalization Form D of both is the same.
    composed = {data.normal([point]): point for point in parts}
    candidates = range(CODE_POINTS)
    want = set()
    for mark in marks:
        for base in candidates:
            if base in data.own or base in data.decompositions:
                point = composed.get(data.normal([base, mark]))
                if point is not None:
                    want.add((base, mark, point))
    triples = list(struct.iter_unpack("=3I", dump[end:]))
    zeros = triples.index((0, 0, 0))
    got = set(triples[:zeros])
    differences += ["U+%04X U+%04X: composed U+%04X in one only" % pair for pair in sorted(want ^ got)]
    shown = {(letter, form, point) for (letter, form), point in data.forms().items()}
    shown |= {(first, second, point) for point, first, second in data.ligatures()}
    differences += ["U+%04X U+%04X: presentation form U+%04X in one only" % entry for entry in sorted(shown ^ set(triples[zeros + 1:]))]
    return differences


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate src/core/unicode_props.inc from the Unicode Character Database "
                                     "%s (files pinned by SHA-256)." % VERSION)
    parser.add_argument("--ucd", required=True, type=Path, help="directory with the database's files")
    parser.add_argument("--fetch", action="store_true", help="download the files it lacks from %s" % BASE_URL)
    parser.add_argument("--check", action="store_true",
                        help="write nothing; compare the file on disk and, with a C++ compiler, every code point")
    args = parser.parse_args()
    try:
        data = Database(read_inputs(args.ucd, args.fetch))
        text, size = generate(data)
        if not args.check:
            OUTPUT.write_text(text, encoding="ascii", newline="\n")
            print("%s: %d bytes of tables, Unicode %s" % (OUTPUT.relative_to(ROOT), size, VERSION))
            return 0
        if not OUTPUT.exists() or OUTPUT.read_text(encoding="ascii") != text:
            print("%s differs: run this script without --check" % OUTPUT.relative_to(ROOT), file=sys.stderr)
            return 1
        differences = check_lookups(data)
    except (Failure, OSError, subprocess.CalledProcessError) as failure:
        print(failure, file=sys.stderr)
        return 2
    for difference in differences[:20]:
        print(difference, file=sys.stderr)
    print("%s: %d bytes of tables, Unicode %s, %d of %d code points and pairs differ" %
          (OUTPUT.relative_to(ROOT), size, VERSION, len(differences), CODE_POINTS))
    return 1 if differences else 0


if __name__ == "__main__":
    raise SystemExit(main())
