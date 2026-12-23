#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate src/hot.ld, the GNU ld script that groups the code and the data a fresh export touches.

A one-shot `rayomd --export` faults its code in by 64 KB windows of the executable, about 12,000
cycles each, and its zeroed data by pages of 4 KB, about 7,000 each. Release builds put every
function and every variable in a section of its own (-ffunction-sections, -fdata-sections); this
script finds the sections a set of documents executes and writes a linker script that places them
in one output section before .text, and the few large arrays of .bss behind the many small variables:

  SECTIONS { .text.hot : { *(.text._ZN...) ... *libc.a:malloc.o(.text) ... } } INSERT BEFORE .text;
  SECTIONS { .bss.large (NOLOAD) : { *(.bss._ZZN...) ... } } INSERT AFTER .bss;

CMake passes the script to GNU ld for Release builds on Linux (dynamic and RAYOMD_STATIC).
Placement changes no output byte. A name that no longer exists matches nothing and is ignored, so a
stale list is harmless; it only stops helping. Regenerate it after larger changes to the code that
every export runs:

  cmake -S . -B build/linux -DCMAKE_BUILD_TYPE=Release && cmake --build build/linux
  cmake -S . -B build/static -DCMAKE_BUILD_TYPE=Release -DRAYOMD_STATIC=ON && cmake --build build/static
  python3 scripts/hot_sections.py --build-dir build/linux --build-dir build/static

For each build directory the script relinks rayomd from its objects without -s and without the
current hot.ld (CMakeFiles/rayomd.dir/link.txt, or the Ninja rule), with a link map, runs
`valgrind --tool=callgrind --dump-instr=yes` on a fresh --export of every document in every
format, and maps each executed instruction to the input section that holds it. Sections that the same
formats ran, for the script's own two notes and for the larger documents, form a group, whose order is
by how many exports ran them, then by their place in the default layout. The groups are put in the
order in which the exports of each format touch the fewest windows (arrange): simulated annealing with
a fixed seed, so the same profiles give the same file. A note counts twice a larger document, as page
faults are most of what a short export takes, and PDF three times another format. What fewer than two
larger documents ran comes last. (Ordered by the first format that ran them, a note's DOCX touched 15
windows, its HTML 14, where the PDF took 6 or 7; so they take 6 each.) Archive members without
function sections (glibc's in the static build) and generic section names of single objects are named
with their file.

Documents: the repository's README.md, tester.md, both sample decks and three of docs/development, plus a
short ASCII note and a short Polish note written by the script; or those given with --doc; formats: all
seven, or those given with --format. Exports use the font in RAYOMD_FONT, as usual, and an image cache
of their own that starts empty, so that images are converted and stored. Needs
valgrind and the compiler the build directory was configured with; Python 3 standard library only.
"""
from __future__ import annotations

import argparse
import math
import os
from pathlib import Path
import random
import re
import shlex
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
FORMATS = ("pdf", "epub", "docx", "pptx", "odt", "html", "png")
WINDOW = 64 * 1024        # what one fault maps of a file (fault_around_bytes)
LARGE_BSS = 1024          # bytes from which a zeroed variable goes behind the others

NOTE = """# Meeting notes

Short notes with a [link](https://example.com), `code`, **bold** and *italic* text.

- First item
- Second item with a longer line of text that wraps once it reaches the margin of the page.
  - [x] Done
  - [ ] Not yet

1. One
2. Two

> A quote, and a note[^1].

| Day | Hours |
|:----|------:|
| Monday | 3 |

```sh
cmake --build build
```

[^1]: The note.
"""

POLISH = """# Notatki ze spotkania

Zażółć gęślą jaźń. Pchnąć w tę łódź jeża lub ośm skrzyń fig.

- Pierwszy punkt
- Drugi punkt z dłuższym zdaniem, które zawija się na końcu wiersza.
"""

# Section names that more than one object uses: only with their file they name one section.
GENERIC = {".text", ".text.unlikely", ".text.hot", ".text.startup", ".text.exit"}


def parse_map(path: Path, kind: str = "text"):
    """The executable's input sections of `kind` (text, bss): (name, address, size, file)."""
    sections = []
    pending = None
    started = False
    for line in path.read_text(errors="replace").splitlines():
        if not started:
            started = line.startswith("Linker script and memory map")
            continue
        if pending is not None:
            m = re.match(r"\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S.*)$", line)
            if m:
                sections.append((pending, int(m.group(1), 16), int(m.group(2), 16), m.group(3).strip()))
            pending = None
            continue
        m = re.match(rf" (\.{kind}\S*)\s*$", line)
        if m:
            pending = m.group(1)
            continue
        m = re.match(rf" (\.{kind}\S*)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S.*)$", line)
        if m:
            sections.append((m.group(1), int(m.group(2), 16), int(m.group(3), 16), m.group(4).strip()))
    return [s for s in sections if s[2] > 0]


def pattern(name: str, file: str) -> str:
    """The input section description of one section in a GNU ld script."""
    m = re.match(r"(.*/)?([^/]+\.a)\(([^)]+)\)$", file)
    if m:
        archive = re.sub(r"-\d+(\.\d+)*\.a$", "-*.a", m.group(2))   # libm-2.39.a: any glibc
        return f"*{archive}:{m.group(3)}({name})"
    if name in GENERIC:
        return f"*{os.path.basename(file)}({name})"
    return f"*({name})"


def executed_addresses(callgrind_out: Path, binary: Path):
    """The instruction addresses the profiled binary itself executed, and main's lowest one."""
    addresses = set()
    in_binary = False
    current_fn = ""
    main_low = None
    for line in callgrind_out.read_text(errors="replace").splitlines():
        if line.startswith("ob="):
            in_binary = Path(line[3:].strip()).name == binary.name
        elif line.startswith("fn="):
            current_fn = line[3:].strip()
        elif in_binary and line.startswith("0x"):
            address = int(line.split()[0], 16)
            addresses.add(address)
            if current_fn == "main" and (main_low is None or address < main_low):
                main_low = address
    return addresses, main_low


def symbol_address(binary: Path, name: str) -> int:
    out = subprocess.run(["nm", "--defined-only", str(binary)], capture_output=True, text=True, check=True).stdout
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] == name and parts[1] in "Tt":
            return int(parts[0], 16)
    raise SystemExit(f"no symbol {name} in {binary}")


def link_command(build: Path) -> list[str]:
    """rayomd's link command in a Makefile tree (link.txt) or a Ninja tree."""
    link_txt = build / "CMakeFiles" / "rayomd.dir" / "link.txt"
    if link_txt.exists():
        return shlex.split(link_txt.read_text().strip())
    commands = subprocess.run(["ninja", "-C", str(build), "-t", "commands", "rayomd"], capture_output=True, text=True,
                              check=True).stdout.strip().splitlines()
    words = shlex.split(commands[-1])
    while words and words[0] in (":", "&&"):   # CMake's rule: ": && <link> && :"
        words.pop(0)
    return words[:words.index("&&")] if "&&" in words else words


def relink(build: Path, work: Path) -> tuple[Path, Path]:
    args = [a for a in link_command(build) if a != "-s" and not re.match(r"-Wl,-T,.*hot\.ld$", a)]
    out = args.index("-o")
    binary, map_file = work / f"{build.name}-rayomd", work / f"{build.name}.map"
    args[out + 1] = str(binary)
    args.insert(1, f"-Wl,-Map={map_file}")
    subprocess.run(args, cwd=build, check=True)
    return binary, map_file


def arrange(groups, sizes, formats):
    """The order of `groups`, each (formats whose notes ran it, formats whose larger documents did), of the least
    weighted sum of windows the exports touch, over four places of the group in its window: annealing from the order
    of the formats."""
    kinds = []   # weight, the groups its exports run
    for fmt in formats:
        weight = 3.0 if fmt == "pdf" else 1.0
        kinds.append((weight, [fmt in notes for notes, _ in groups]))
        kinds.append((weight / 2, [fmt in notes or fmt in larger for notes, larger in groups]))
    users = [[k for k, (_, runs) in enumerate(kinds) if runs[g]] for g in range(len(groups))]
    places = [WINDOW * p // 4 for p in range(4)]

    def cost(order):
        last = [-1] * (len(kinds) * len(places))
        touched = [0] * len(kinds)
        at = 0
        for g in order:
            end = at + sizes[g] - 1
            for p, place in enumerate(places):
                first, final = (at + place) // WINDOW, (end + place) // WINDOW
                for k in users[g]:
                    seen = last[k * len(places) + p]
                    if final > seen:
                        touched[k] += final - max(first, seen + 1) + 1
                        last[k * len(places) + p] = final
            at = end + 1
        return sum(count * weight for count, (weight, _) in zip(touched, kinds)) / len(places)

    chance = random.Random(1)
    rounds = 40000 if len(groups) > 1 else 0
    best = None
    for _ in range(2):
        order = sorted(range(len(groups)), key=lambda g: (formats.index((groups[g][0] or groups[g][1])[0]),
                                                          not groups[g][0], -len(groups[g][0]), g))
        now = cost(order)
        if best is None:
            best = (now, order)
        for step in range(rounds):
            heat = 2.0 * (1 - step / rounds) ** 2 + 0.005
            i, j = sorted((chance.randrange(len(order)), chance.randrange(len(order))))
            trial = order[:]
            move = chance.random()
            if move < 0.4:
                trial.insert(j, trial.pop(i))
            elif move < 0.6:
                trial.insert(i, trial.pop(j))
            elif move < 0.8:
                trial[i:j + 1] = trial[i:j + 1][::-1]
            else:
                part = trial[i:min(j, i + 8)]
                del trial[i:i + len(part)]
                to = chance.randrange(len(trial) + 1)
                trial[to:to] = part
            then = cost(trial)
            if then < now or chance.random() < math.exp((now - then) / heat):
                order, now = trial, then
                if now < best[0]:
                    best = (now, order)
    return best[1]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--build-dir", action="append", required=True, type=Path,
                        help="a configured and built Release tree; repeat for the dynamic and the static build")
    parser.add_argument("--doc", action="append", type=Path, help="a Markdown document to export (repeatable)")
    parser.add_argument("--format", action="append", choices=FORMATS,
                        help="an output format to export in (repeatable; default all)")
    parser.add_argument("--out", type=Path, default=ROOT / "src" / "hot.ld")
    parser.add_argument("--valgrind", default="valgrind")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix="rayomd-hot-") as temp:
        work = Path(temp)
        docs = args.doc
        notes = [work / "notes.md", work / "polish.md"]
        if not docs:
            notes[0].write_text(NOTE, encoding="utf-8")
            notes[1].write_text(POLISH, encoding="utf-8")
            docs = [*notes, ROOT / "README.md", ROOT / "tester.md", ROOT / "docs" / "slides_marp.md",
                    ROOT / "docs" / "slides_slidev.md"]
            docs += [ROOT / "docs" / "development" / f"native_{name}.md" for name in ("math", "mermaid", "html")]
        formats = args.format or list(FORMATS)
        uses: dict[str, set[tuple[Path, str]]] = {}   # a section's pattern: the exports that ran it
        size: dict[str, int] = {}
        order: dict[str, tuple[int, int]] = {}
        large: dict[str, int] = {}                    # large zeroed variables
        for index, build in enumerate(args.build_dir):
            build = build.resolve()
            binary, map_file = relink(build, work)
            sections = sorted(parse_map(map_file), key=lambda s: s[1])
            for name, _, bytes_, _ in parse_map(map_file, "bss"):
                if bytes_ >= LARGE_BSS and name != ".bss":
                    large[f"*({name})"] = bytes_
            starts = [s[1] for s in sections]
            main_link = symbol_address(binary, "main")
            for doc, fmt in [(doc, fmt) for doc in docs for fmt in formats]:
                out = work / "cg.out"
                shutil.rmtree(work / "cache", ignore_errors=True)
                subprocess.run([args.valgrind, "--tool=callgrind", "--dump-instr=yes", "--compress-pos=no",
                                "--compress-strings=no", f"--callgrind-out-file={out}", str(binary), "--export",
                                str(doc.resolve()), str(work / f"out.{fmt}")],
                               cwd=doc.resolve().parent, env={**os.environ, "XDG_CACHE_HOME": str(work / "cache")},
                               check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                addresses, main_low = executed_addresses(out, binary)
                if main_low is None:
                    raise SystemExit(f"main not found in the profile of {doc}")
                bias = main_low - main_link   # where the loader put a PIE
                hit = set()
                for address in addresses:
                    address -= bias
                    lo, hi = 0, len(starts)
                    while lo < hi:
                        mid = (lo + hi) // 2
                        if starts[mid] <= address:
                            lo = mid + 1
                        else:
                            hi = mid
                    if lo and address < sections[lo - 1][1] + sections[lo - 1][2]:
                        hit.add(lo - 1)
                for at in hit:
                    name, address, bytes_, file = sections[at]
                    key = pattern(name, file)
                    uses.setdefault(key, set()).add((doc, fmt))
                    size[key] = max(size.get(key, 0), bytes_)
                    order.setdefault(key, (index, address))
                print(f"{build.name}: {doc.name} ({fmt}): {len(hit)} sections", file=sys.stderr)

    groups: dict[tuple[tuple[str, ...], tuple[str, ...]], list[str]] = {}
    seldom: list[str] = []
    for key, exports in uses.items():
        short = tuple(f for f in formats if any((note, f) in exports for note in notes))
        longer = tuple(f for f in formats if f not in short
                       and sum(1 for doc, fmt in exports if fmt == f and doc not in notes) >= min(2, len(docs)))
        if short or longer:
            groups.setdefault((short, longer), []).append(key)
        else:
            seldom.append(key)

    def rank(key: str):
        return (-sum(1 for doc, _ in uses[key] if doc in notes), -len(uses[key]), order[key])

    def runners(key: str):
        exports = uses[key]
        in_docs = tuple(docs.index(doc) for doc in docs if any(doc == d for d, _ in exports))
        return (-len(in_docs), in_docs, -len(exports), order[key])

    names = sorted(groups)
    sizes = [sum((size[key] + 15) & ~15 for key in groups[name]) for name in names]
    ranked = [key for g in arrange(names, sizes, formats) for key in sorted(groups[names[g]], key=rank)]
    ranked += sorted(seldom, key=runners)
    lines = [
        "/* The code fresh exports run, grouped before .text so that they fault in fewer pages, and the",
        "   large zeroed arrays behind the small variables, which then share a page or two.",
        "   Generated by scripts/hot_sections.py; regenerate it with that script, never by hand.",
        "   Names that no longer exist match nothing. */",
        "SECTIONS",
        "{",
        "  .text.hot :",
        "  {",
    ]
    lines += [f"    {key}" for key in ranked]
    lines += ["  }", "}", "INSERT BEFORE .text;", "SECTIONS", "{", "  .bss.large (NOLOAD) :", "  {"]
    lines += [f"    {key}" for key in sorted(large, key=lambda key: (-large[key], key))]
    lines += ["  }", "}", "INSERT AFTER .bss;", ""]
    args.out.write_text("\n".join(lines))
    print(f"{args.out}: {len(ranked)} sections", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
