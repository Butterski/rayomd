#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Cross-platform black-box CLI verification for an already-built RayoMD binary."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import posixpath
from pathlib import Path
import random
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ElementTree
import zipfile
import zlib


def run(
    binary: Path, *args: str, stdin: str | None = None, expect: int = 0, timeout: float | None = None
) -> subprocess.CompletedProcess[bytes]:
    proc = subprocess.run(
        [str(binary), *args],
        input=None if stdin is None else stdin.encode("utf-8"),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        check=False,
        timeout=timeout,
    )
    if proc.returncode != expect:
        output = proc.stdout.decode("utf-8", errors="replace")
        raise AssertionError(f"expected exit {expect}, got {proc.returncode}: {binary} {' '.join(args)}\n{output}")
    return proc


def run_raw_windows(binary: Path, command_line: str, expect: int = 0) -> subprocess.CompletedProcess[bytes]:
    proc = subprocess.run(
        command_line,
        executable=str(binary),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        check=False,
        timeout=10,
    )
    if proc.returncode != expect:
        output = proc.stdout.decode("utf-8", errors="replace")
        raise AssertionError(f"expected exit {expect}, got {proc.returncode}: {command_line}\n{output}")
    return proc


def require_pdf(path: Path, *needles: bytes) -> bytes:
    data = path.read_bytes()
    if not data.startswith(b"%PDF-") or len(data) < 100:
        raise AssertionError(f"invalid or empty PDF: {path}")
    for needle in needles:
        if needle not in data:
            raise AssertionError(f"{needle!r} missing from {path}")
    return data


def report_records(text: str) -> dict[str, dict]:
    """The JSON lines of a batch report by input file name (either path separator)."""
    records = {}
    for line in text.splitlines():
        if line.startswith("{"):
            record = json.loads(line)
            records[record["input"].replace("\\", "/").rsplit("/", 1)[-1]] = record
    return records


def verify_batch(binary: Path, root: Path) -> None:
    batch_in = root / "batch in"
    (batch_in / "sub" / "deeper").mkdir(parents=True)
    (batch_in / ".hidden").mkdir()
    (batch_in / "a.md").write_text("# A\n\n![x](missing.png)\n", encoding="utf-8")
    (batch_in / "sub" / "b.md").write_text("# B\n", encoding="utf-8")
    (batch_in / "sub" / "deeper" / "c.md").write_text("# C\n", encoding="utf-8")
    (batch_in / ".hidden" / "h.md").write_text("# H\n", encoding="utf-8")
    batch_out = root / "batch out"
    report_path = root / "report.jsonl"
    run(binary, "--batch", str(batch_in), str(batch_out), "native", "modern", "normal", "--recursive",
        f"--report={report_path}")
    made = {path.relative_to(batch_out).as_posix() for path in batch_out.rglob("*.pdf")}
    if made != {"a.pdf", "sub/b.pdf", "sub/deeper/c.pdf"}:
        raise AssertionError(f"--recursive wrote {sorted(made)}")
    records = report_records(report_path.read_text(encoding="utf-8"))
    if sorted(records) != ["a.md", "b.md", "c.md"] or any(
        record["status"] != "ok" or record["pages"] != 1 or record["bytes"] <= 0 for record in records.values()
    ) or records["a.md"]["failed_images"] != 1:
        raise AssertionError(f"unexpected batch report: {records}")
    # Nothing changed, so the next run skips every document, except a PDF that was cut short.
    cut = batch_out / "sub" / "b.pdf"
    cut.write_bytes(cut.read_bytes()[:100])
    rerun = run(binary, "--batch", str(batch_in), str(batch_out), "--recursive", "--skip-unchanged", "--report=-")
    statuses = {name: record["status"] for name, record in report_records(rerun.stdout.decode("utf-8")).items()}
    if statuses != {"a.md": "skipped", "b.md": "ok", "c.md": "skipped"}:
        raise AssertionError(f"--skip-unchanged gave {statuses}")
    missing = batch_in / "missing.md"
    listed = run(binary, "--stdin-batch", str(root / "stdin batch out"), "--report=-",
                 stdin=f"{batch_in / 'a.md'}\n{missing}\n", expect=3)
    records = report_records(listed.stdout.decode("utf-8"))
    if records.get("a.md", {}).get("status") != "ok" or records.get("missing.md", {}).get("code") != 3:
        raise AssertionError(f"unexpected stdin batch report: {records}")


def verify_batch_names(binary: Path, root: Path) -> None:
    """--batch takes .md and .markdown files in any letter case and no others; two that would
    write one PDF fail the second with exit 12; a folder without Markdown files says so, exit 0."""
    folder = root / "batch names"
    folder.mkdir()
    for name in ("a.md", "B.MD", "c.markdown", "d.txt", "dup.markdown", "dup.md"):
        (folder / name).write_text(f"# {name}\n", encoding="utf-8")
    out = root / "batch names out"
    proc = subprocess.run([str(binary), "--batch", str(folder), str(out), "--report=-"], capture_output=True,
                          check=False, timeout=120)
    made = sorted(path.name for path in out.iterdir())
    records = report_records(proc.stdout.decode("utf-8"))
    if (proc.returncode != 12 or made != ["B.pdf", "a.pdf", "c.pdf", "dup.pdf"] or "d.txt" in records
            or [records[name]["status"] for name in ("a.md", "B.MD", "c.markdown", "dup.markdown")] != ["ok"] * 4
            or records.get("dup.md", {}).get("code") != 12 or b"multiple inputs map to the same output PDF" not in proc.stderr):
        raise AssertionError(f"--batch took {made}, reported {records}: {proc!r}")
    empty = root / "batch empty"
    empty.mkdir()
    nothing = subprocess.run([str(binary), "--batch", str(empty), str(root / "batch empty out")], capture_output=True,
                             check=False, timeout=60)
    if nothing.returncode != 0 or b"holds no Markdown files" not in nothing.stderr or b"--recursive" not in nothing.stderr:
        raise AssertionError(f"an empty batch folder was not warned of: {nothing!r}")


def verify_theme(binary: Path, root: Path) -> None:
    """--theme reads a theme file whose relative paths are its folder's: a logo in the header and
    on a cover page, page numbers in the footer; an unknown key fails with exit 2."""
    theme_dir = root / "theme dir"
    theme_dir.mkdir()
    shutil.copyfile(Path(__file__).resolve().parents[1] / "docs" / "assets" / "branding" / "rayomd.png",
                    theme_dir / "logo.png")
    theme = theme_dir / "acme.theme"
    theme.write_text("# ACME\nlogo = logo.png\nheader-left = {logo}\nheader-right = {title}\n"
                     "footer-center = {page} / {pages}\nheading-color = #0B3D91\ncover = yes\n", encoding="utf-8")
    source = root / "themed.md"
    source.write_text("---\ntitle: Report\nauthor: Ann\n---\n\n# Results\n\nText.\n", encoding="utf-8")
    themed_pdf = root / "themed.pdf"
    run(binary, "--export", str(source), str(themed_pdf), f"--theme={theme}")
    require_pdf(themed_pdf, b"/PageLabels", b"/Im1 Do Q", b"(Report) Tj", b"(1 / 1) Tj", b"0.04 0.24 0.57 rg")
    bad = theme_dir / "bad.theme"
    bad.write_text("colour = red\n", encoding="utf-8")
    rejected = run(binary, "--export", str(source), str(root / "bad-theme.pdf"), f"--theme={bad}", expect=2)
    if b"unknown key 'colour'" not in rejected.stdout:
        raise AssertionError("an unknown theme key was not reported")


def verify_pdfa(binary: Path, root: Path) -> None:
    """--pdfa: PDF 1.7 with every font embedded (formulas typeset in the embedded math fonts),
    printable links, an sRGB output intent, PDF/A-3b XMP and a file identifier; with
    --embed-source too, still PDF 1.7, and the source recovers byte for byte."""
    source = root / "archive.md"
    source.write_text("---\ntitle: Archive & <Co>\n---\n\n# Archive\n\nSee [site](https://example.com) and $x^2$.\n",
                      encoding="utf-8")
    archive_pdf = root / "archive.pdf"
    run(binary, "--export", str(source), str(archive_pdf), "--pdfa", "--page-numbers")
    archive = require_pdf(archive_pdf, b"/S /GTS_PDFA1", b'pdfaid:part="3"', b"/FontFile2", b"/Subtype /Link /F 4 ",
                          b"Archive &amp; &lt;Co&gt;", b"/Subtype /Type1C", b" /M2 ")
    if (not archive.startswith(b"%PDF-1.7\n") or b"x^2" in archive or
            archive.count(b"/Subtype /Type1 ") != archive.count(b"/Subtype /Type1C") or
            not re.search(rb"/ID \[<([0-9A-F]{32})> <\1>\]", archive)):
        raise AssertionError("--pdfa did not write a PDF/A-3b file")
    reversible_pdf = root / "archive-source.pdf"
    run(binary, "--export", str(source), str(reversible_pdf), "--pdfa", "--embed-source")
    if not require_pdf(reversible_pdf, b"rayomd-source/1", b"<pdfaExtension:schemas>").startswith(b"%PDF-1.7\n"):
        raise AssertionError("--pdfa --embed-source did not stay PDF 1.7")
    recovered = root / "archive-recovered.md"
    run(binary, "--recover-source", str(reversible_pdf), str(recovered))
    if recovered.read_bytes() != source.read_bytes():
        raise AssertionError("--pdfa --embed-source did not recover the source")


def verify_footnotes(binary: Path, root: Path) -> None:
    """Footnotes: a reference links to its note after the text and the note's number back to it;
    a reference to no note and the definition's own line are not links."""
    source = root / "notes.md"
    source.write_text("Claim[^a] and [^none].\n\n[^a]: The note.\n", encoding="utf-8")
    notes_pdf = root / "notes.pdf"
    run(binary, "--export", str(source), str(notes_pdf))
    if require_pdf(notes_pdf, b"/Dest [").count(b"/Dest [") != 2:
        raise AssertionError("footnotes: expected a link to the note and one back")


def verify_highlight(binary: Path, root: Path) -> None:
    """Fenced code in a language GitHub knows takes its token colours, each run after its colour in
    one text object; --no-highlight shows it in one colour, as is a block in no known language."""
    source = root / "code.md"
    source.write_text("```python\ndef f(x): return 'a'  # note\n```\n\n```text\ndef plain(): pass\n```\n",
                      encoding="utf-8")
    colored_pdf = root / "code.pdf"
    run(binary, "--export", str(source), str(colored_pdf))
    colored = require_pdf(colored_pdf, b"Tm (def ) Tj .4 .224 .729 rg (f) Tj ", b".349 .388 .431 rg (# note) Tj",
                          b"0.12 0.12 0.12 rg BT /F3 9.5 Tf 1 0 0 1 ")
    if colored.count(b".812 .133 .18 rg") != 2:   # def and return; the text block has none
        raise AssertionError("highlighting: expected two keyword runs")
    plain_pdf = root / "code-plain.pdf"
    run(binary, "--export", str(source), str(plain_pdf), "--no-highlight")
    plain = require_pdf(plain_pdf, b"(def f\\(x\\): return 'a'  # note) Tj")
    if b".812 .133 .18 rg" in plain:
        raise AssertionError("--no-highlight still coloured the code")


def verify_contents(binary: Path, root: Path) -> None:
    """--toc: a table of contents after the title heading, its entries linked to the headings to
    --toc-depth levels; a depth outside 1-6 fails with exit 2."""
    source = root / "manual.md"
    source.write_text("# Manual\n\n## Install\n\nText.\n\n### Linux\n\nText.\n", encoding="utf-8")
    shallow_pdf = root / "manual-shallow.pdf"
    run(binary, "--export", str(source), str(shallow_pdf), "--toc", "--toc-depth=1")
    deep_pdf = root / "manual-deep.pdf"
    run(binary, "--export", str(source), str(deep_pdf), "--toc")
    # Three bookmarks, and one or two entries' links.
    if (require_pdf(shallow_pdf, b"(Contents) Tj").count(b"/Dest [") != 4 or
            require_pdf(deep_pdf, b"(Contents) Tj").count(b"/Dest [") != 5):
        raise AssertionError("--toc: unexpected table of contents links")
    run(binary, "--export", str(source), str(root / "manual-bad.pdf"), "--toc-depth=7", expect=2)


def verify_book(binary: Path, root: Path) -> None:
    """--book: the files a SUMMARY.md lists as one PDF, each from a new page, a link between them
    internal; a file it lists that is missing, and --embed-source, fail."""
    book = root / "book"
    (book / "part").mkdir(parents=True)
    (book / "SUMMARY.md").write_text(
        "# Summary\n\n- [One](one.md)\n- [Two](part/two%20b.md)\n", encoding="utf-8")
    (book / "one.md").write_text("# One\n\nSee [two](part/two%20b.md#later).\n", encoding="utf-8")
    (book / "part" / "two b.md").write_text("Text.\n\n## Later\n\nBack to [one](../one.md).\n", encoding="utf-8")
    pdf = root / "book.pdf"
    run(binary, "--book", str(book), str(pdf), "--toc")
    data = require_pdf(pdf, b"(Contents) Tj")
    # The table, one and two (titled from SUMMARY.md) on pages of their own; no link left as a URI.
    if data.count(b"/Type /Page ") != 3 or b"(Two) Tj" not in data or b"/URI" in data:
        raise AssertionError("--book: unexpected pages or links")
    (book / "SUMMARY.md").write_text("- [Gone](gone.md)\n", encoding="utf-8")
    run(binary, "--book", str(book), str(root / "book-missing.pdf"), expect=3)
    run(binary, "--book", str(book / "one.md"), str(root / "book-embed.pdf"), "--embed-source", expect=2)


def verify_notes(binary: Path, root: Path) -> None:
    """Obsidian note embeds (--embeds, --vault) and books of linked notes (--follow-links,
    --backlinks): an embedded note is printed, a link with --embeds=link; a note above the input's
    folder only with --vault; linked notes each on a page of their own with their backlinks."""
    vault = root / "vault"
    (vault / "sub").mkdir(parents=True)
    (vault / "Shared.md").write_text("# Shared\n\nShared text.\n", encoding="utf-8")
    (vault / "sub" / "Note.md").write_text("# Note\n\n![[Shared]]\n\nSee [[Other]].\n", encoding="utf-8")
    (vault / "sub" / "Other.md").write_text("# Other\n\nBack to [[Note]].\n", encoding="utf-8")
    note = vault / "sub" / "Note.md"
    pdf = root / "note.pdf"
    run(binary, "--export", str(note), str(pdf), "--dialect=obsidian")
    if b"(Shared text.) Tj" in require_pdf(pdf):
        raise AssertionError("a note outside the input's folder was embedded without --vault")
    run(binary, "--export", str(note), str(pdf), "--dialect=obsidian", f"--vault={vault}")
    if b"(Shared text.) Tj" not in require_pdf(pdf):
        raise AssertionError("--vault: the embedded note is missing")
    run(binary, "--export", str(note), str(pdf), "--dialect=obsidian", f"--vault={vault}", "--embeds=link")
    data = require_pdf(pdf)
    if b"(Shared text.) Tj" in data or b"/URI (Shared.md)" not in data:
        raise AssertionError("--embeds=link: the embed is not a link")
    run(binary, "--export", str(note), str(pdf), "--dialect=obsidian", "--follow-links=1", "--backlinks")
    data = require_pdf(pdf, b"(Other) Tj", b"(Linked from:) Tj")
    if data.count(b"/Type /Page ") != 2 or b"/URI (Other.md)" in data or b"/URI (Note.md)" in data:
        raise AssertionError("--follow-links: unexpected pages or links")
    run(binary, "--stdin", str(pdf), "--follow-links", expect=2)
    run(binary, "--export", str(note), str(pdf), "--follow-links=7", expect=2)


def verify_svg(binary: Path, root: Path) -> None:
    """An SVG image is drawn as a form XObject, its text in the document's font."""
    (root / "chart.svg").write_text(
        '<svg xmlns="http://www.w3.org/2000/svg" width="120" height="60">'
        '<rect width="120" height="60" fill="#36c"/><text x="10" y="40">Chart</text></svg>', encoding="utf-8")
    source = root / "figure.md"
    source.write_text("# Figure\n\n![chart](chart.svg)\n", encoding="utf-8")
    pdf = root / "figure.pdf"
    run(binary, "--export", str(source), str(pdf))
    data = require_pdf(pdf, b"/Subtype /Form", b"(Chart) Tj")
    if b"/Subtype /Image" in data:
        raise AssertionError("SVG image: drawn as a raster image")


def verify_pdfua(binary: Path, root: Path) -> None:
    """--pdfua: a tagged PDF 1.7, its link annotation in a Link element of its structure tree."""
    source = root / "tagged.md"
    source.write_text("# Tagged\n\nA [link](https://example.com).\n\n- item\n", encoding="utf-8")
    pdf = root / "tagged.pdf"
    run(binary, "--export", str(source), str(pdf), "--pdfua")
    data = require_pdf(pdf, b"/StructTreeRoot", b"/MarkInfo << /Marked true >>", b"pdfuaid:part=\"1\"",
                       b"/S /Link", b"/Type /OBJR", b"/StructParent ", b"/Tabs /S")
    if not data.startswith(b"%PDF-1.7") or data.count(b"BDC\n") + data.count(b"BMC\n") != data.count(b"EMC\n"):
        raise AssertionError("--pdfua: unbalanced marked content or wrong version")


def pdf_streams(data: bytes) -> list[tuple[bytes, bytes]]:
    """The dictionary and payload of every stream of a PDF, in file order."""
    streams = []
    at = 0
    while (at := data.find(b" 0 obj\n", at)) != -1:
        at += 7
        start = data.find(b"\nstream\n", at)
        if start == -1 or data.find(b"\nendobj\n", at) < start:
            continue
        dictionary = data[at:start]
        length = int(re.search(rb"/Length (\d+)", dictionary).group(1))
        streams.append((dictionary, data[start + 8:start + 8 + length]))
        at = start + 8 + length
    return streams


def verify_compression(binary: Path, root: Path) -> None:
    """--compress: what changes is FlateDecode and inflates (strict zlib: header and Adler-32)
    to exactly the stream of the uncompressed export, and the file is smaller."""
    source = root / "compress.md"
    lines = "".join(f"Line {n} of the same words, Za\u017c\u00f3\u0142\u0107.\n\n" for n in range(150))
    source.write_text("# Compressed\n\n" + lines, encoding="utf-8")
    plain_pdf = root / "plain.pdf"
    packed_pdf = root / "packed.pdf"
    run(binary, "--export", str(source), str(plain_pdf), "--page-numbers")
    run(binary, "--export", str(source), str(packed_pdf), "--page-numbers", "--compress")
    plain = require_pdf(plain_pdf)
    packed = require_pdf(packed_pdf, b"/Filter /FlateDecode")
    plain_streams = pdf_streams(plain)
    packed_streams = pdf_streams(packed)
    if len(plain_streams) != len(packed_streams):
        raise AssertionError("--compress changed the number of streams")
    compressed = 0
    for (plain_dict, plain_data), (packed_dict, packed_data) in zip(plain_streams, packed_streams):
        if packed_dict == plain_dict:
            if packed_data != plain_data:
                raise AssertionError("--compress changed an uncompressed stream")
            continue
        if b"/Filter /FlateDecode" not in packed_dict or zlib.decompress(packed_data) != plain_data:
            raise AssertionError(f"a compressed stream does not inflate to the original: {packed_dict!r}")
        compressed += 1
    if compressed < 2 or len(packed) * 2 > len(plain):
        raise AssertionError(f"--compress: {compressed} streams compressed, {len(plain)} -> {len(packed)} bytes")


def paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def png_predict(row: bytes, prev: bytes, bpp: int, kind: int, sign: int) -> bytes:
    """A PNG row filter (sign -1) or its inverse (sign 1), as the specification writes them."""
    out = bytearray(len(row))
    source = out if sign > 0 else row
    for x in range(len(row)):
        a = source[x - bpp] if x >= bpp else 0
        b = prev[x]
        c = prev[x - bpp] if x >= bpp else 0
        predictor = (0, a, b, (a + b) // 2, paeth(a, b, c))[kind]
        out[x] = (row[x] + sign * predictor) & 255
    return bytes(out)


def png_chunk(kind: bytes, data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def png_file(width: int, height: int, color_type: int, rows: list[bytes], extra: bytes) -> bytes:
    """An 8-bit PNG of `rows`, each row under filter y % 5, with the chunks `extra` before its data."""
    bpp = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color_type]
    filtered = bytearray()
    prev = bytes(len(rows[0]))
    for y, row in enumerate(rows):
        filtered.append(y % 5)
        filtered += png_predict(row, prev, bpp, y % 5, -1)
        prev = row
    header = struct.pack(">IIBBBBB", width, height, 8, color_type, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header) + extra
            + png_chunk(b"IDAT", zlib.compress(bytes(filtered), 9)) + png_chunk(b"IEND", b""))


def pdf_image_planes(data: bytes) -> dict[int, tuple[bytes, bytes | None]]:
    """By width: every image of a PDF but soft masks, as its colour bytes and those of its soft
    mask, each inflated (zlib) and its /Predictor 15 rows unfiltered."""
    objects = {}
    at = 0
    while match := re.compile(rb"(\d+) 0 obj\n").search(data, at):
        start = match.end()
        stream = data.find(b"\nstream\n", start)
        end = data.find(b"\nendobj\n", start)
        if stream == -1 or end < stream:
            at = end
            continue
        dictionary = data[start:stream]
        length = int(re.search(rb"/Length (\d+)", dictionary).group(1))
        objects[int(match.group(1))] = (dictionary, data[stream + 8:stream + 8 + length])
        at = stream + 8 + length

    def plane(dictionary: bytes, payload: bytes) -> bytes:
        width = int(re.search(rb"/Width (\d+)", dictionary).group(1))
        height = int(re.search(rb"/Height (\d+)", dictionary).group(1))
        colors = 3 if b"/DeviceRGB" in dictionary else 1
        if b"/FlateDecode" not in dictionary or b"/Predictor 15" not in dictionary:
            raise AssertionError(f"image not a /Predictor 15 Flate stream: {dictionary!r}")
        rows = zlib.decompress(payload)
        row_bytes = width * colors
        if len(rows) != (row_bytes + 1) * height:
            raise AssertionError(f"image rows of the wrong size: {dictionary!r}")
        out = bytearray()
        prev = bytes(row_bytes)
        for y in range(height):
            line = rows[y * (row_bytes + 1):(y + 1) * (row_bytes + 1)]
            prev = png_predict(line[1:], prev, colors, line[0], 1)
            out += prev
        return bytes(out)

    masks = {int(n) for dictionary, _ in objects.values() for n in re.findall(rb"/SMask (\d+) 0 R", dictionary)}
    images = {}
    for number, (dictionary, payload) in objects.items():
        if b"/Subtype /Image" not in dictionary or number in masks:
            continue
        mask = re.search(rb"/SMask (\d+) 0 R", dictionary)
        width = int(re.search(rb"/Width (\d+)", dictionary).group(1))
        images[width] = (plane(dictionary, payload), plane(*objects[int(mask.group(1))]) if mask else None)
    return images


def verify_png_lossless(binary: Path, root: Path) -> None:
    """PNGs with transparency are re-encoded without loss: inflated with Python's zlib and
    unfiltered, a PDF image and its /SMask give back every source pixel's colour and alpha. Every
    kind of PNG with alpha, every row filter in the source, and widths around the steps of the
    RGBA split (16 pixels, then 2); an opaque RGBA image gets no soft mask."""
    rng = random.Random(20261013)
    widths = (1, 2, 3, 15, 16, 17, 18, 33, 47, 130)
    palette = bytes(rng.randrange(256) for _ in range(3 * 40))
    trns = bytes(rng.choice((0, 255, rng.randrange(256))) for _ in range(25))   # fewer entries than the palette
    kinds = {"rgba": 6, "rgba-opaque": 6, "gray-alpha": 4, "palette": 3, "rgb-key": 2, "gray-key": 0}
    for name, color_type in kinds.items():
        folder = root / f"png-{name}"
        folder.mkdir()
        expected = {}
        for width in widths:
            height = 7
            colors, alphas, rows = bytearray(), bytearray(), []
            for y in range(height):
                row = bytearray()
                for x in range(width):
                    value = (x * 7 + y * 13) & 255 if (x + y) % 3 else rng.randrange(256)
                    alpha = 255 if name == "rgba-opaque" else rng.choice((0, 255, rng.randrange(256), (x * 9) & 255))
                    if color_type == 6:
                        pixel = bytes((value, rng.randrange(256), 255 - value))
                        row += pixel + bytes((alpha,))
                    elif color_type == 4:
                        pixel = bytes((value,))
                        row += pixel + bytes((alpha,))
                    elif color_type == 3:
                        index = value % 40
                        row.append(index)
                        pixel = palette[3 * index:3 * index + 3]
                        alpha = trns[index] if index < len(trns) else 255
                    elif color_type == 2:
                        pixel = bytes((10, 20, 30)) if x % 4 == 1 else bytes((value, value ^ 85, 30))
                        row += pixel
                        alpha = 0 if pixel == bytes((10, 20, 30)) else 255
                    else:
                        pixel = bytes((77,)) if x % 4 == 1 else bytes((value if value != 77 else 78,))
                        row += pixel
                        alpha = 0 if pixel == bytes((77,)) else 255
                    colors += pixel
                    alphas.append(alpha)
                rows.append(bytes(row))
            extra = b""
            if color_type == 3:
                extra = png_chunk(b"PLTE", palette) + png_chunk(b"tRNS", trns)
            elif color_type in (0, 2):
                extra = png_chunk(b"tRNS", bytes((0, 10, 0, 20, 0, 30)) if color_type == 2 else bytes((0, 77)))
            (folder / f"w{width}.png").write_bytes(png_file(width, height, color_type, rows, extra))
            expected[width] = (bytes(colors), None if all(a == 255 for a in alphas) else bytes(alphas))
        source = folder / "images.md"
        source.write_text("".join(f"![w{width}](w{width}.png)\n\n" for width in widths), encoding="utf-8")
        pdf = folder / "images.pdf"
        run(binary, "--export", str(source), str(pdf))
        images = pdf_image_planes(require_pdf(pdf))
        for width, (colors, alphas) in expected.items():
            if width not in images:
                raise AssertionError(f"PNG {name} {width} px wide: no image in the PDF")
            if images[width] != (colors, alphas):
                raise AssertionError(f"PNG {name} {width} px wide: pixels changed in the PDF")


def verify_image_cache(binary: Path, root: Path) -> None:
    """A transparent PNG of 256x256 pixels is kept in the user cache directory under its SHA-256:
    a later export reads it without writing it again, a damaged copy is found out and rewritten,
    and --no-image-cache keeps nothing. The PDF is the same every time."""
    cache = root / "user-cache" / ("RayoMD/cache/images" if os.name == "nt" else "rayomd/images")
    folder = root / "image-cache"
    folder.mkdir()
    rows = [bytes(v for x in range(256) for v in ((x * 3 + y) & 255, (x ^ y) & 255, y & 255, (x + y * 7) & 255))
            for y in range(256)]
    png = png_file(256, 256, 6, rows, b"")
    (folder / "picture.png").write_bytes(png)
    source = folder / "picture.md"
    source.write_text("![picture](picture.png)\n", encoding="utf-8")
    entry = cache / (hashlib.sha256(png).hexdigest() + ".rimg")

    def export(name: str, *flags: str) -> bytes:
        run(binary, "--export", str(source), str(folder / name), *flags)
        return require_pdf(folder / name)

    plain = export("uncached.pdf", "--no-image-cache")
    if cache.exists() and any(cache.iterdir()):
        raise AssertionError("--no-image-cache: an image was kept")
    if export("miss.pdf") != plain or [p.name for p in cache.iterdir()] != [entry.name]:
        raise AssertionError(f"image cache: no single entry {entry.name} after the first export")
    kept = entry.read_bytes()
    inode = entry.stat().st_ino
    if export("hit.pdf") != plain or entry.stat().st_ino != inode:
        raise AssertionError("image cache: a kept image was not read, or was written again")
    middle = len(kept) // 2
    for damage in (kept[:middle] + bytes((kept[middle] ^ 1,)) + kept[middle + 1:], kept[:-9]):
        entry.write_bytes(damage)
        inode = entry.stat().st_ino
        if export("damaged.pdf") != plain or entry.read_bytes() != kept or entry.stat().st_ino == inode:
            raise AssertionError("image cache: a damaged entry was used or not written again")


def verify_picture_cache(binary: Path, root: Path) -> None:
    """A diagram's PNG in a DOCX is kept in the user cache directory as a .pic.rimg entry: a later
    export takes it without writing it again, a damaged copy is found out and rewritten, and
    --no-image-cache keeps nothing. The DOCX is the same every time."""
    saved = os.environ["XDG_CACHE_HOME"], os.environ["LOCALAPPDATA"]
    os.environ["XDG_CACHE_HOME"] = os.environ["LOCALAPPDATA"] = str(root / "picture-cache")
    try:
        cache = root / "picture-cache" / ("RayoMD/cache/images" if os.name == "nt" else "rayomd/images")
        folder = root / "picture cache"
        folder.mkdir()
        source = folder / "diagram.md"
        source.write_text("```mermaid\nflowchart LR\n  A[A kept picture] --> B[drawn once] --> C[read since]\n```\n",
                          encoding="utf-8")

        def export(name: str, *flags: str) -> bytes:
            run(binary, "--export", str(source), str(folder / name), *flags)
            return (folder / name).read_bytes()

        plain = export("uncached.docx", "--no-image-cache")
        if cache.exists() and any(cache.iterdir()):
            raise AssertionError("--no-image-cache: a picture was kept")
        kept_entries = list(cache.iterdir()) if export("miss.docx") == plain and cache.exists() else []
        if len(kept_entries) != 1 or not kept_entries[0].name.endswith(".pic.rimg"):
            raise AssertionError(f"picture cache: no single .pic.rimg entry after the first export: {kept_entries}")
        entry = kept_entries[0]
        kept = entry.read_bytes()
        inode = entry.stat().st_ino
        if export("hit.docx") != plain or entry.stat().st_ino != inode:
            raise AssertionError("picture cache: a kept picture was not read, or was written again")
        middle = len(kept) // 2
        for damage in (kept[:middle] + bytes((kept[middle] ^ 1,)) + kept[middle + 1:], kept[:-9]):
            entry.write_bytes(damage)
            inode = entry.stat().st_ino
            if export("damaged.docx") != plain or entry.read_bytes() != kept or entry.stat().st_ino == inode:
                raise AssertionError("picture cache: a damaged entry was used or not written again")
    finally:
        os.environ["XDG_CACHE_HOME"], os.environ["LOCALAPPDATA"] = saved


def verify_serve_json(binary: Path, root: Path) -> None:
    """--serve --json: a greeting, then one answer a request in order, each the --report record with
    the request's id; options per request, Markdown sent inline whose relative image resolves from
    its source_path, and PDFs byte for byte those of --export with the same flags. Malformed JSON, an
    unknown flag, a batch flag, a missing file and an over-long line are each answered with an
    error while the session goes on; quit ends it. The plain --serve keeps its replies. A build
    with RAYOMD_SERVE_JSON=OFF (--doctor: serve_json=disabled) refuses --serve --json."""
    folder = root / "serve json"
    notes = folder / "notes"
    out = folder / "out"
    notes.mkdir(parents=True)
    out.mkdir()
    shutil.copyfile(Path(__file__).resolve().parents[1] / "docs" / "assets" / "branding" / "rayomd.png", notes / "logo.png")
    note = notes / "a.md"
    note.write_text("# Served\n\n![served-logo](logo.png)\n\n[one](https://example.com/one)\n", encoding="utf-8")
    inline = "# Inline\n\nZa\u017c\u00f3\u0142\u0107.\n\n![inline-logo](logo.png)\n"
    (notes / "b.md").write_text(inline, encoding="utf-8", newline="\n")
    letter = ["--page-size=letter", "--page-numbers"]

    plain = subprocess.run(
        [str(binary), "--serve", str(folder / "plain"), "--no-image-cache"],
        input=(str(note) + "\nquit\n").encode("utf-8"),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
        timeout=60,
    )
    reply = plain.stdout.decode("utf-8").splitlines()
    if plain.returncode != 0 or len(reply) != 1 or not reply[0].startswith("OK\t") or not reply[0].endswith("a.pdf"):
        raise AssertionError(f"plain --serve replied {plain.stdout!r}")

    if b"serve_json=disabled" in run(binary, "--doctor").stdout:
        refused = subprocess.run(
            [str(binary), "--serve", "--json"], input=b"", cwd=folder, capture_output=True, check=False, timeout=10
        )
        if refused.returncode != 2 or refused.stdout or (folder / "--json").exists():
            raise AssertionError(f"a build without --serve --json did not refuse it: {refused!r}")
        return

    requests = [
        json.dumps({"id": "a", "input": str(note), "output": str(out / "a.pdf"), "args": letter}),
        json.dumps({"id": 2, "markdown": inline, "source_path": str(notes / "b.md"), "output": str(out / "b")}),
        '{"id":"bad","input":',
        json.dumps({"id": "flag", "input": str(note), "output": str(out / "c.pdf"), "args": ["--no-such-flag"]}),
        json.dumps({"id": "batch", "input": str(note), "output": str(out / "d.pdf"), "args": ["--workers=2"]}),
        json.dumps({"id": "missing", "input": str(folder / "missing.md"), "output": str(out / "m.pdf")}),
        "x" * (32 * 1024 * 1024 + 1),
        "",
        json.dumps({"id": "after", "input": str(note), "output": str(out / "e.pdf")}),
        "quit",
        json.dumps({"id": "unread", "input": str(note), "output": str(out / "unread.pdf")}),
    ]
    proc = subprocess.run(
        [str(binary), "--serve", "--json"],
        input=("\n".join(requests) + "\n").encode("utf-8"),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
        timeout=120,
    )
    if proc.returncode != 0:
        raise AssertionError(f"--serve --json exited {proc.returncode}: {proc.stderr!r}")
    lines = proc.stdout.decode("utf-8").splitlines()
    version = run(binary, "--version").stdout.decode("utf-8").split()[-1]
    if json.loads(lines[0]) != {"rayomd": version, "protocol": 1}:
        raise AssertionError(f"unexpected greeting: {lines[0]!r}")
    answers = [json.loads(line) for line in lines[1:]]
    expected = [("a", 0), (2, 0), ("bad", 2), ("flag", 2), ("batch", 2), ("missing", 3), (None, 2), ("after", 0)]
    if [(answer.get("id"), answer["code"]) for answer in answers] != expected:
        raise AssertionError(f"unexpected answers: {lines[1:]!r}")
    for answer in answers:
        if (answer["status"] == "ok") != (answer["code"] == 0) or (answer["code"] != 0 and not answer.get("error")):
            raise AssertionError(f"inconsistent answer: {answer!r}")
    if "unrecognized export option" not in answers[3]["error"] or "exceeds" not in answers[6]["error"]:
        raise AssertionError(f"unexpected errors: {answers[3]!r} {answers[6]!r}")
    if answers[1]["output"] != str(out / "b.pdf") or answers[0]["pages"] != 1 or answers[0]["bytes"] != (out / "a.pdf").stat().st_size:
        raise AssertionError(f"unexpected records: {answers[0]!r} {answers[1]!r}")
    if (out / "unread.pdf").exists():
        raise AssertionError("a request after quit was exported")
    run(binary, "--export", str(note), str(out / "a-export.pdf"), *letter)
    run(binary, "--export", str(notes / "b.md"), str(out / "b-export.pdf"))
    if (out / "a.pdf").read_bytes() != (out / "a-export.pdf").read_bytes():
        raise AssertionError("a served PDF differs from --export's with the same flags")
    if (out / "b.pdf").read_bytes() != (out / "b-export.pdf").read_bytes():
        raise AssertionError("a PDF of inline Markdown differs from --export's of the same text")
    require_pdf(out / "a.pdf", b"/MediaBox [0 0 612 792]")
    if b"inline-logo" in (out / "b.pdf").read_bytes() or answers[1]["failed_images"] != 0:
        raise AssertionError("the image of inline Markdown did not resolve from its source_path")
    run(binary, "--serve", "--json", "--report=-", stdin="", expect=2)


def built_formats(binary: Path) -> set[str]:
    """The output formats the build has, from --doctor's formats= line."""
    found = re.search(rb"^formats=([a-z,]+)", run(binary, "--doctor").stdout, re.M)
    if not found:
        raise AssertionError("--doctor printed no formats= line")
    return set(found.group(1).decode("ascii").split(","))


def verify_help(binary: Path) -> None:
    """--help and -h print the help on standard output and exit 0. It names every command and
    option the command line takes (each "--name" string literal of main_cli.cpp, but the old
    spelling --unsafe-local-images and --serve's --json, and without PDF output the PDF source
    commands), --serve --json where the build has it, and no line is wider than 79 columns."""
    source = (Path(__file__).resolve().parents[1] / "src" / "cli" / "main_cli.cpp").read_text(encoding="utf-8")
    left_out = {"--json", "--unsafe-local-images"}
    if "pdf" not in built_formats(binary):
        left_out |= {"--inspect-source", "--recover-source"}
    names = sorted({name.rstrip("=") for name in re.findall(r'"(--[a-z0-9-]+=?)"', source)} - left_out)
    serve_json = b"serve_json=disabled" not in run(binary, "--doctor").stdout
    for flag in ("--help", "-h"):
        shown = subprocess.run([str(binary), flag], stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
        if shown.returncode != 0 or shown.stderr or b"Usage:" not in shown.stdout:
            raise AssertionError(f"{flag} did not print the help on standard output")
        text = shown.stdout.decode("ascii")
        missing = [name for name in names if not re.search("^  " + re.escape(name) + r"[ =,<\[]", text, re.M)]
        if missing or ("\n  --serve --json " in text) != serve_json:
            raise AssertionError(f"{flag}: the help lacks {missing or ['--serve --json']} or names what the build lacks")
        wide = [line for line in text.splitlines() if len(line) > 79]
        if wide or "\t" in text:
            raise AssertionError(f"{flag}: the help has a tab or lines wider than 79 columns: {wide}")


def verify_warnings(binary: Path, root: Path) -> None:
    """Warnings on standard error, the PDF written (exit 0): images that could not be shown (with
    the flags that would admit them), standard input that was empty, a RAYOMD_FONT nobody can read
    named in the missing-character warning; a note when --stdin reads a terminal (POSIX, a pty)."""
    folder = root / "warnings"
    (folder / "notes").mkdir(parents=True)
    images = folder / "notes" / "images.md"
    images.write_text("# Images\n\n![gone](gone.png)\n\n![outside](../outside.png)\n", encoding="utf-8")
    shutil.copyfile(Path(__file__).resolve().parents[1] / "docs" / "assets" / "branding" / "rayomd.png", folder / "outside.png")
    shown = subprocess.run([str(binary), "--export", str(images), str(folder / "images.pdf"), "--no-image-cache"],
                           capture_output=True, check=False, timeout=60)
    if (shown.returncode != 0 or b"2 image(s) could not be shown" not in shown.stderr
            or b"--allow-unsafe-local-images" not in shown.stderr):
        raise AssertionError(f"failed images were not warned of: {shown!r}")
    require_pdf(folder / "images.pdf", b"gone")
    admitted = subprocess.run([str(binary), "--export", str(images), str(folder / "admitted.pdf"), "--no-image-cache",
                               "--allow-unsafe-local-images"], capture_output=True, check=False, timeout=60)
    if admitted.returncode != 0 or b"1 image(s) could not be shown" not in admitted.stderr:
        raise AssertionError(f"the warning did not count the images admitted: {admitted!r}")
    empty = subprocess.run([str(binary), "--stdin", str(folder / "empty.pdf")], input=b"", capture_output=True,
                           check=False, timeout=60)
    if empty.returncode != 0 or b"standard input was empty" not in empty.stderr:
        raise AssertionError(f"empty standard input was not warned of: {empty!r}")
    require_pdf(folder / "empty.pdf")
    odd = folder / "odd.md"
    odd.write_text("# Odd\n\n\U0010fffd\n", encoding="utf-8")
    unreadable = str(folder / "no-such-font.ttf")
    font = subprocess.run([str(binary), "--export", str(odd), str(folder / "odd.pdf")], capture_output=True, check=False,
                          timeout=120, env={**os.environ, "RAYOMD_FONT": unreadable})
    if font.returncode != 0 or ("RAYOMD_FONT=" + unreadable + " cannot be read (").encode("utf-8") not in font.stderr:
        raise AssertionError(f"an unreadable RAYOMD_FONT was not named: {font!r}")
    if hasattr(os, "openpty"):
        terminal, side = os.openpty()
        try:
            reading = subprocess.Popen([str(binary), "--stdin", str(folder / "typed.pdf")], stdin=side,
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            os.write(terminal, b"# Typed\n\x04")
            _, note = reading.communicate(timeout=60)
        finally:
            os.close(terminal)
            os.close(side)
        if reading.returncode != 0 or b"from the terminal; Ctrl+D ends it." not in note:
            raise AssertionError(f"--stdin at a terminal gave no note: {reading.returncode} {note!r}")
        require_pdf(folder / "typed.pdf", b"Typed")


def verify_arguments(binary: Path, root: Path) -> None:
    """--help, -h and --version anywhere print and stop; options before the command, `--name VALUE`
    and `--number-headings 2` give the PDF their usual forms give; a mistyped option, command, style
    or margin is answered with the nearest the help names, an option without its value with the
    help's form, an option or a file in the command's place with where it goes; --bench refuses a
    count that is no number."""
    folder = root / "arguments"
    folder.mkdir()
    note = folder / "note.md"
    note.write_text("# Arguments\n\n## Part\n\nText.\n", encoding="utf-8")
    shown = run(binary, "--export", str(note), str(folder / "help.pdf"), "--toc", "--help")
    if b"Usage:" not in shown.stdout or (folder / "help.pdf").exists():
        raise AssertionError("--help after a command did not print the help alone")
    if not run(binary, "--export", str(note), "--version").stdout.startswith(b"rayomd "):
        raise AssertionError("--version after a command did not print the version")
    pairs = [
        (["--export", str(note), "{}", "--page-size=a5", "--toc", "--toc-depth=2", "--number-headings=2", "modern"],
         ["--page-size", "a5", "--toc", "modern", "--export", str(note), "{}", "--toc-depth", "2", "--number-headings", "2"]),
    ]
    for usual, other in pairs:
        first, second = folder / "usual.pdf", folder / "other.pdf"
        run(binary, *[str(first) if arg == "{}" else arg for arg in usual])
        run(binary, *[str(second) if arg == "{}" else arg for arg in other])
        if first.read_bytes() != second.read_bytes():
            raise AssertionError(f"{other} did not give the PDF of {usual}")
    hints = [
        (["--export", str(note), "--page-number"], b"Did you mean --page-numbers?"),
        (["--export", str(note), str(folder / "x.pdf"), "elegent"], b"Did you mean elegant?"),
        (["--exprot", str(note)], b"Did you mean --export?"),
        (["--export", str(note), str(folder / "x.pdf"), "--theme"], b"It takes a value: --theme=FILE."),
        (["--export", str(note), str(folder / "x.pdf"), "-o"], b"The output is the path after the input"),
        (["--toc"], b"It is an option, which follows a command"),
        ([str(note)], b"To export a file: "),
        (["--bench", str(note), str(folder / "bench"), "many"], b"--bench takes 1 to 100000000 iterations"),
    ]
    for args, needle in hints:
        proc = subprocess.run([str(binary), *args], capture_output=True, check=False, timeout=60)
        if proc.returncode != 2 or needle not in proc.stderr or proc.stdout:
            raise AssertionError(f"{args}: expected exit 2 and {needle!r} on standard error, got {proc!r}")
    if (folder / "x.pdf").exists() or (folder / "bench").exists():
        raise AssertionError("a refused command line wrote a file")


def verify_output_paths(binary: Path, root: Path) -> None:
    """Where --export puts the PDF: without an output (nothing, or an option, a style or a margin in
    its place) beside the input with .pdf; in a folder given (by a final separator, or because one
    is there); with - on standard output, byte for byte the file's, never on a terminal; a name
    ending in .PDF is kept. An output that would replace the input is refused. --stdin takes - too
    and refuses an option or a folder in its output's place."""
    folder = root / "output paths"
    pdfs = folder / "pdfs"
    pdfs.mkdir(parents=True)
    note = folder / "note.md"
    note.write_text("# Output\n\nText.\n", encoding="utf-8")
    beside = folder / "note.pdf"
    for extra in (["--toc"], ["modern", "wide"], ["margin=1.5cm"], []):
        beside.unlink(missing_ok=True)
        run(binary, "--export", str(note), *extra)
        require_pdf(beside)
    if sorted(path.name for path in folder.iterdir()) != ["note.md", "note.pdf", "pdfs"]:
        raise AssertionError(f"an option was taken for the output: {sorted(p.name for p in folder.iterdir())}")
    for named in (str(pdfs) + os.sep, str(pdfs)):
        run(binary, "--export", str(note), named)
        require_pdf(pdfs / "note.pdf")
        (pdfs / "note.pdf").unlink()
    run(binary, "--export", str(note), str(folder / "UPPER.PDF"))
    require_pdf(folder / "UPPER.PDF")
    if (folder / "UPPER.PDF.pdf").exists():
        raise AssertionError("an output ending in .PDF got .pdf added")
    piped = subprocess.run([str(binary), "--export", str(note), "-"], capture_output=True, check=False, timeout=60)
    if piped.returncode != 0 or piped.stdout != beside.read_bytes() or piped.stderr:
        raise AssertionError(f"--export to - did not write the PDF's bytes on standard output: {piped.returncode} {piped.stderr!r}")
    stdin_file = folder / "stdin.pdf"
    run(binary, "--stdin", str(stdin_file), stdin=note.read_text(encoding="utf-8"))
    stdin_piped = subprocess.run([str(binary), "--stdin", "-"], input=note.read_bytes(), capture_output=True, check=False,
                                 timeout=60)
    if stdin_piped.returncode != 0 or stdin_piped.stdout != stdin_file.read_bytes():
        raise AssertionError(f"--stdin - did not write the PDF on standard output: {stdin_piped!r}")
    if hasattr(os, "openpty"):
        terminal, side = os.openpty()
        try:
            refused = subprocess.run([str(binary), "--export", str(note), "-"], stdout=side, stderr=subprocess.PIPE,
                                     check=False, timeout=60)
        finally:
            os.close(terminal)
            os.close(side)
        if refused.returncode != 2 or b"not written to a terminal" not in refused.stderr:
            raise AssertionError(f"a PDF was written to a terminal: {refused!r}")
    same = folder / "same.pdf"
    same.write_text("# Markdown named .pdf\n", encoding="utf-8")
    replaced = run(binary, "--export", str(same), expect=2)
    if b"would replace the input" not in replaced.stdout or same.read_text(encoding="utf-8") != "# Markdown named .pdf\n":
        raise AssertionError("an output that is the input was not refused")
    for args in (["--stdin", "--toc"], ["--stdin", str(pdfs) + os.sep]):
        run(binary, *args, stdin="# x\n", expect=2)
    if any(pdfs.iterdir()):
        raise AssertionError("--stdin wrote into a folder named as its output")


def verify_errors(binary: Path, root: Path) -> None:
    """Errors go to standard error and standard output stays empty, on Linux and Windows alike: a
    file that cannot be read or written is named with the reason in parentheses (the system's
    text, or RayoMD's for a folder and a missing output folder), a PDF given as the Markdown is
    refused before it can be overwritten, and an argument error ends with the line pointing to
    --help. --serve keeps its replies on standard output and says on standard error why a document
    failed; it ends with that document's exit code."""
    doc = root / "errors.md"
    doc.write_text("# Errors\n", encoding="utf-8")
    missing = root / "missing.md"
    pdf = root / "errors-input.pdf"
    pdf.write_bytes(b"%PDF-1.7\n% not Markdown\n")
    hint = b" --help' for the commands and options."
    cases = [
        (3, ["--export", str(missing), str(root / "missing.pdf")], b"could not read input Markdown file", False),
        (3, ["--export", str(missing), str(root / "missing.pdf")], b"missing.md (", False),
        (3, ["--export", str(root), str(root / "folder.pdf")], b"(a folder, not a file)", False),
        (3, ["--export", str(pdf), str(root / "from-pdf.pdf")], b"is a PDF, not Markdown", False),
        (12, ["--export", str(doc), str(root / "no such folder" / "out.pdf")], b"(its folder does not exist)", False),
        (3, ["--batch", str(root / "no such folder"), str(root / "batch-out")], b"(does not exist)", False),
        (3, ["--inspect-source", str(root / "missing.pdf")], b"missing.pdf (", False),
        (2, ["--export"], b"--export requires", True),
        (2, ["--stdin-batch"], b"--stdin-batch requires", True),
        (2, ["--serve"], b"--serve requires", True),
        (2, ["--bench", str(doc)], b"--bench requires", True),
        (2, ["--inspect-source"], b"--inspect-source requires", True),
        (2, ["--export", str(doc), str(root / "errors.pdf"), "--toc-depth=9"], b"--toc-depth must be 1 to 6", True),
    ]
    for code, args, needle, hinted in cases:
        proc = subprocess.run([str(binary), *args], stdin=subprocess.DEVNULL, capture_output=True, check=False, timeout=60)
        if proc.returncode != code or proc.stdout or needle not in proc.stderr or (hint in proc.stderr) != hinted:
            raise AssertionError(f"{args}: expected exit {code} and {needle!r} on standard error alone, the --help "
                                 f"line {'' if hinted else 'not '}after it; got {proc!r}")
    if pdf.read_bytes() != b"%PDF-1.7\n% not Markdown\n":
        raise AssertionError("a PDF given as the Markdown was overwritten")
    piped = subprocess.run([str(binary), "--stdin", str(root / "piped.pdf")], input=pdf.read_bytes(), capture_output=True,
                           check=False, timeout=60)
    if piped.returncode != 3 or b"standard input is a PDF" not in piped.stderr or (root / "piped.pdf").exists():
        raise AssertionError(f"a PDF on standard input was not refused: {piped!r}")
    served = subprocess.run(
        [str(binary), "--serve", str(root / "serve errors")],
        input=f"{missing}\n{doc}\n".encode("utf-8"),
        capture_output=True,
        check=False,
        timeout=60,
    )
    replies = served.stdout.decode("utf-8").splitlines()
    if (served.returncode != 3 or len(replies) != 2 or not replies[0].startswith("ERR\t") or not replies[1].startswith("OK\t")
            or served.stderr.count(b"could not read input Markdown file") != 1):
        raise AssertionError(f"--serve did not reply ERR and OK, the error on standard error, and exit 3: {served!r}")


def check_epub(path: Path) -> dict[str, bytes]:
    """An EPUB as readers take it: mimetype first, stored and without an extra field; every XML
    entry well formed; every manifest item there. Its entries by name."""
    data = path.read_bytes()
    with zipfile.ZipFile(path) as archive:
        infos = archive.infolist()
        first = infos[0]
        if (first.filename != "mimetype" or first.compress_type != zipfile.ZIP_STORED or first.extra
                or archive.read("mimetype") != b"application/epub+zip"):
            raise AssertionError(f"{path}: mimetype is not first, stored, without an extra field")
        if data[:4] != b"PK\x03\x04" or data[26:30] != b"\x08\x00\x00\x00" or data[30:38] != b"mimetype":
            raise AssertionError(f"{path}: the first local header is not mimetype's without an extra field")
        entries = {info.filename: archive.read(info.filename) for info in infos}
    for name, content in entries.items():
        if name.endswith((".xhtml", ".opf", ".ncx", ".svg", ".xml")):
            try:
                ElementTree.fromstring(content)
            except ElementTree.ParseError as error:
                raise AssertionError(f"{path}: {name} is not well formed: {error}") from error
    package = ElementTree.fromstring(entries["OEBPS/content.opf"])
    for item in package.iter("{http://www.idpf.org/2007/opf}item"):
        if "OEBPS/" + item.get("href", "") not in entries:
            raise AssertionError(f"{path}: the manifest item {item.get('href')} is missing")
    return entries


def verify_epub(binary: Path, root: Path) -> None:
    """EPUB output: tester.md as an EPUB readers and epubcheck (EPUBCHECK_JAR) accept, the same
    bytes twice; --format and the output's name choose the format, a contradiction is refused;
    batches skip EPUBs that are up to date; --serve --json and --bench take --format=epub."""
    folder = root / "epub"
    folder.mkdir()
    tester = Path(__file__).resolve().parents[1] / "tester.md"
    out = folder / "out.epub"
    run(binary, "--export", str(tester), str(out), "--no-image-cache")
    entries = check_epub(out)
    if "OEBPS/nav.xhtml" not in entries or "OEBPS/c0001.xhtml" not in entries:
        raise AssertionError("the EPUB lacks its navigation or first chapter")
    again = folder / "again.epub"
    run(binary, "--export", str(tester), str(again), "--no-image-cache")
    if again.read_bytes() != out.read_bytes():
        raise AssertionError("two exports of one document gave different EPUBs")
    jar = os.environ.get("EPUBCHECK_JAR")
    if jar:
        checked = subprocess.run(["java", "-jar", jar, str(out)], capture_output=True, check=False, timeout=300)
        if checked.returncode != 0 or b"No errors or warnings detected" not in checked.stdout + checked.stderr:
            raise AssertionError(f"epubcheck refused the EPUB: {checked.stdout!r} {checked.stderr!r}")

    note = folder / "note.md"
    note.write_text("# Note\n\nText $x^2$.\n", encoding="utf-8")
    run(binary, "--export", str(note), "--format=epub")
    check_epub(folder / "note.epub")
    if "pdf" not in built_formats(binary):
        (folder / "note.epub").unlink()
        run(binary, "--export", str(note))
        check_epub(folder / "note.epub")
    refused = run(binary, "--export", str(note), str(folder / "x.pdf"), "--format=epub", expect=2)
    if b"but the output is named .pdf" not in refused.stdout or (folder / "x.pdf").exists():
        raise AssertionError(f"--format=epub with a .pdf output was not refused: {refused.stdout!r}")
    run(binary, "--export", str(note), str(folder / "named"), "--format=epub")
    check_epub(folder / "named.epub")
    run(binary, "--stdin", str(folder / "stdin.epub"), stdin="# In\n\nText.\n")
    check_epub(folder / "stdin.epub")
    piped = subprocess.run([str(binary), "--stdin", "-", "--format=epub"], input=b"# In\n\nText.\n", capture_output=True,
                           check=False, timeout=60)
    (folder / "piped.epub").write_bytes(piped.stdout)
    if piped.returncode != 0 or check_epub(folder / "piped.epub") != check_epub(folder / "stdin.epub"):
        raise AssertionError(f"--stdin - --format=epub did not write the EPUB to standard output: {piped.stderr!r}")
    book = folder / "book.epub"
    run(binary, "--book", str(note), str(tester), str(book), "--no-image-cache")
    chapters = [name for name in check_epub(book) if re.fullmatch(r"OEBPS/c\d{4}\.xhtml", name)]
    if len(chapters) < 2:
        raise AssertionError(f"--book with an .epub output: {chapters}")

    batch_in = folder / "in"
    batch_in.mkdir()
    (batch_in / "a.md").write_text("# A\n", encoding="utf-8")
    (batch_in / "b.markdown").write_text("# B\n", encoding="utf-8")
    batch_out = folder / "out"
    run(binary, "--batch", str(batch_in), str(batch_out), "--format=epub")
    check_epub(batch_out / "a.epub")
    check_epub(batch_out / "b.epub")
    skipped = run(binary, "--batch", str(batch_in), str(batch_out), "--format=epub", "--skip-unchanged", "--report=-")
    records = report_records(skipped.stdout.decode("utf-8"))
    if {record["status"] for record in records.values()} != {"skipped"} or len(records) != 2:
        raise AssertionError(f"up-to-date EPUBs were not skipped: {records}")

    if b"serve_json=enabled" in run(binary, "--doctor").stdout:
        request = json.dumps({"id": "e", "input": str(note), "output": str(folder / "served" / "b"), "args": ["--format=epub"]})
        (folder / "served").mkdir()
        served = run(binary, "--serve", "--json", stdin=request + "\n")
        answer = json.loads(served.stdout.decode("utf-8").splitlines()[1])
        if answer["code"] != 0 or not answer["output"].endswith("b.epub"):
            raise AssertionError(f"--serve --json did not write an EPUB: {answer!r}")
        check_epub(folder / "served" / "b.epub")

    bench = folder / "bench"
    run(binary, "--bench", str(note), str(bench), "3", "--format=epub")
    results = (bench / "bench-results.txt").read_text(encoding="utf-8")
    if "avg_epub_bytes=" not in results or "path=epub" not in results:
        raise AssertionError(f"--bench --format=epub: {results!r}")
    check_epub(bench / "sample.epub")


def check_docx(path: Path) -> dict[str, bytes]:
    """A DOCX as Word takes it: [Content_Types].xml first, every XML part well formed, every part
    of a content type, every internal relationship's target there. Its parts by name."""
    with zipfile.ZipFile(path) as archive:
        infos = archive.infolist()
        if infos[0].filename != "[Content_Types].xml":
            raise AssertionError(f"{path}: [Content_Types].xml is not the first entry")
        entries = {info.filename: archive.read(info.filename) for info in infos}
    for name, content in entries.items():
        if name.endswith((".xml", ".rels")):
            try:
                ElementTree.fromstring(content)
            except ElementTree.ParseError as error:
                raise AssertionError(f"{path}: {name} is not well formed: {error}") from error
    types = ElementTree.fromstring(entries["[Content_Types].xml"])
    namespace = "{http://schemas.openxmlformats.org/package/2006/content-types}"
    overrides = {item.get("PartName") for item in types.iter(namespace + "Override")}
    defaults = {item.get("Extension") for item in types.iter(namespace + "Default")}
    for name in entries:
        if name != "[Content_Types].xml" and "/" + name not in overrides and name.rsplit(".", 1)[-1] not in defaults:
            raise AssertionError(f"{path}: {name} has no content type")
    for name, content in entries.items():
        if not name.endswith(".rels"):
            continue
        folder = name[:name.index("_rels/")]
        for relationship in ElementTree.fromstring(content):
            target = relationship.get("Target", "")
            if relationship.get("TargetMode") == "External":
                continue
            part = target[1:] if target.startswith("/") else posixpath.normpath(folder + target)
            if part not in entries:
                raise AssertionError(f"{path}: {name} names {target}, which the package lacks")
    if "word/document.xml" not in entries:
        raise AssertionError(f"{path}: no word/document.xml")
    return entries


def check_docx_tools(path: Path) -> None:
    """The DOCX through the Open XML SDK's validator (DOCX_VALIDATOR, a command line that takes
    the files: tests/docx_validator) and LibreOffice (SOFFICE, which must make a PDF of it)."""
    validator = os.environ.get("DOCX_VALIDATOR")
    if validator:
        checked = subprocess.run(shlex.split(validator) + [str(path)], capture_output=True, check=False, timeout=600)
        if checked.returncode != 0:
            raise AssertionError(f"the Open XML SDK refused {path}: {checked.stdout!r} {checked.stderr!r}")
    soffice = os.environ.get("SOFFICE")
    if soffice:
        out = path.parent / "soffice"
        out.mkdir(exist_ok=True)
        converted = subprocess.run([soffice, "--headless", "--convert-to", "pdf", "--outdir", str(out), str(path)],
                                   capture_output=True, check=False, timeout=600)
        made = out / (path.stem + ".pdf")
        if converted.returncode != 0 or not made.is_file() or not made.read_bytes().startswith(b"%PDF-"):
            raise AssertionError(f"LibreOffice made no PDF of {path}: {converted.stdout!r} {converted.stderr!r}")


def verify_docx(binary: Path, root: Path) -> None:
    """DOCX output: tester.md as a DOCX the Open XML SDK and LibreOffice take (check_docx_tools),
    the same bytes twice; --format and the output's name choose the format, a contradiction is
    refused; books, standard input and output, a theme, a diagram and an SVG image as an SVG and
    the PNG RayoMD draws of it, batches that skip DOCXs that are up to date; --serve --json and
    --bench take --format=docx."""
    folder = root / "docx"
    folder.mkdir()
    tester = Path(__file__).resolve().parents[1] / "tester.md"
    out = folder / "tester.docx"
    run(binary, "--export", str(tester), str(out), "--no-image-cache")
    entries = check_docx(out)
    if b"<w:tbl>" not in entries["word/document.xml"] or not any(name.startswith("word/media/") for name in entries):
        raise AssertionError("tester.md's DOCX lacks its tables or pictures")
    again = folder / "again.docx"
    run(binary, "--export", str(tester), str(again), "--no-image-cache")
    if again.read_bytes() != out.read_bytes():
        raise AssertionError("two exports of one document gave different DOCXs")
    check_docx_tools(out)

    note = folder / "note.md"
    note.write_text("# Note\n\nText[^1] $x^2$.\n\n[^1]: A note.\n", encoding="utf-8")
    run(binary, "--export", str(note), "--format=docx")
    check_docx(folder / "note.docx")
    if built_formats(binary) == {"docx"}:
        (folder / "note.docx").unlink()
        run(binary, "--export", str(note))
        check_docx(folder / "note.docx")
    for other in ("x.pdf", "x.epub"):
        refused = run(binary, "--export", str(note), str(folder / other), "--format=docx", expect=2)
        if f"but the output is named {other[1:]}".encode() not in refused.stdout or (folder / other).exists():
            raise AssertionError(f"--format=docx with a {other[1:]} output was not refused: {refused.stdout!r}")
    run(binary, "--export", str(note), str(folder / "named"), "--format=docx")
    check_docx(folder / "named.docx")
    run(binary, "--stdin", str(folder / "stdin.docx"), stdin="# In\n\nText.\n")
    check_docx(folder / "stdin.docx")
    piped = subprocess.run([str(binary), "--stdin", "-", "--format=docx"], input=b"# In\n\nText.\n", capture_output=True,
                           check=False, timeout=60)
    (folder / "piped.docx").write_bytes(piped.stdout)
    if piped.returncode != 0 or check_docx(folder / "piped.docx") != check_docx(folder / "stdin.docx"):
        raise AssertionError(f"--stdin - --format=docx did not write the DOCX to standard output: {piped.stderr!r}")
    book = folder / "book.docx"
    run(binary, "--book", str(note), str(tester), str(book), "--no-image-cache", "--toc")
    document = check_docx(book)["word/document.xml"]
    if document.count(b"<w:pageBreakBefore/>") < 2 or b"Table of Contents" not in document:
        raise AssertionError("--book with a .docx output lacks its files' pages or its table of contents")
    check_docx_tools(book)

    # A theme: the logo and title in the header, page numbers in the footer, a cover before the
    # text; its TrueType font, where the system has one, embedded.
    logo = Path(__file__).resolve().parents[1] / "docs" / "assets" / "branding" / "rayomd.png"
    theme_lines = [f"logo = {logo.as_posix()}", "header-left = {logo}", "header-right = {title}",
                   "footer-center = {page} / {pages}", "cover = yes", "heading-color = #0B3D91"]
    fonts = [Path("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"),
             Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts" / "arial.ttf"]
    font = next((path for path in fonts if path.is_file()), None)
    if font is not None:
        theme_lines.append(f"font = {font.as_posix()}")
    theme = folder / "docx.theme"
    theme.write_text("\n".join(theme_lines) + "\n", encoding="utf-8")
    themed = folder / "themed.docx"
    run(binary, "--export", str(tester), str(themed), f"--theme={theme}", "--embed-fonts", "--no-image-cache")
    entries = check_docx(themed)
    if (b"RayoMD Test Report" not in entries.get("word/header1.xml", b"") or
            b"SECTIONPAGES" not in entries.get("word/footer1.xml", b"") or
            entries["word/document.xml"].count(b"<w:sectPr>") != 2 or
            (font is not None and "word/fonts/font1.odttf" not in entries)):
        raise AssertionError("a theme's header, footer, cover or font is missing from the DOCX")
    check_docx_tools(themed)

    # A diagram and an SVG image: each an SVG part with the PNG RayoMD draws of it after it.
    (folder / "chart.svg").write_text(
        '<svg xmlns="http://www.w3.org/2000/svg" width="120" height="60">'
        '<rect width="120" height="60" fill="#36c"/><text x="10" y="40">Chart</text></svg>', encoding="utf-8")
    pictures = folder / "pictures.md"
    pictures.write_text("# Pictures\n\n```mermaid\nflowchart LR\n  A[Start] --> B[End]\n```\n\n![chart](chart.svg)\n",
                        encoding="utf-8")
    drawn = folder / "pictures.docx"
    run(binary, "--export", str(pictures), str(drawn), "--no-image-cache")
    entries = check_docx(drawn)
    media = sorted(name for name in entries if name.startswith("word/media/"))
    if (media != ["word/media/image1.svg", "word/media/image2.png", "word/media/image3.svg", "word/media/image4.png"] or
            entries["word/document.xml"].count(b"<asvg:svgBlip ") != 2 or
            not all(entries[name].startswith(b"\x89PNG\r\n\x1a\n") for name in media if name.endswith(".png"))):
        raise AssertionError(f"a diagram and an SVG image are not an SVG and its PNG each: {media}")
    check_docx_tools(drawn)

    batch_in = folder / "in"
    batch_in.mkdir()
    (batch_in / "a.md").write_text("# A\n", encoding="utf-8")
    (batch_in / "b.markdown").write_text("# B\n", encoding="utf-8")
    batch_out = folder / "out"
    run(binary, "--batch", str(batch_in), str(batch_out), "--format=docx")
    check_docx(batch_out / "a.docx")
    check_docx(batch_out / "b.docx")
    skipped = run(binary, "--batch", str(batch_in), str(batch_out), "--format=docx", "--skip-unchanged", "--report=-")
    records = report_records(skipped.stdout.decode("utf-8"))
    if {record["status"] for record in records.values()} != {"skipped"} or len(records) != 2:
        raise AssertionError(f"up-to-date DOCXs were not skipped: {records}")
    # A DOCX cut short (no ZIP end record) is not up to date.
    (batch_out / "a.docx").write_bytes((batch_out / "a.docx").read_bytes()[:-30])
    rebuilt = run(binary, "--batch", str(batch_in), str(batch_out), "--format=docx", "--skip-unchanged", "--report=-")
    statuses = {name: record["status"] for name, record in report_records(rebuilt.stdout.decode("utf-8")).items()}
    if statuses != {"a.md": "ok", "b.markdown": "skipped"}:
        raise AssertionError(f"a DOCX cut short was taken as up to date: {statuses}")
    check_docx(batch_out / "a.docx")

    if b"serve_json=enabled" in run(binary, "--doctor").stdout:
        request = json.dumps({"id": "d", "input": str(note), "output": str(folder / "served" / "b"), "args": ["--format=docx"]})
        (folder / "served").mkdir()
        served = run(binary, "--serve", "--json", stdin=request + "\n")
        answer = json.loads(served.stdout.decode("utf-8").splitlines()[1])
        if answer["code"] != 0 or not answer["output"].endswith("b.docx"):
            raise AssertionError(f"--serve --json did not write a DOCX: {answer!r}")
        check_docx(folder / "served" / "b.docx")

    bench = folder / "bench"
    run(binary, "--bench", str(note), str(bench), "3", "--format=docx")
    results = (bench / "bench-results.txt").read_text(encoding="utf-8")
    if "avg_docx_bytes=" not in results or "path=docx" not in results:
        raise AssertionError(f"--bench --format=docx: {results!r}")
    check_docx(bench / "sample.docx")


SVG_BASES = [
    '<svg xmlns="http://www.w3.org/2000/svg" width="10" height="10"><rect width="10" height="10" fill="red"/></svg>',
    '<?xml version="1.0" encoding="UTF-8"?>\n<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink"'
    ' viewBox="0 0 20 20"><defs><path id="p" d="M0 0L10 10"/></defs><use xlink:href="#p"/><text>A &amp; B &#233;</text></svg>',
    '<svg xmlns="http://www.w3.org/2000/svg"><g><!-- c --><title>T</title><path d="M1 1C2 2 3 3 4 4Z" style="fill:#00f"/></g>'
    '<![CDATA[ x < y ]]></svg>',
    '<s:svg xmlns:s="http://www.w3.org/2000/svg" xmlns:e="urn:x"><s:g e:k="1" k="2">\u017c\u00f3\u0142w \U0001F600</s:g></s:svg>',
]
SVG_PIECES = ['<', '>', '&', '&amp;', '&nbsp;', '&#0;', '&#xD800;', '"', "'", '=', ':', ' q:a="1"', ' a="1"', ' a="2"',
              '<!-- -- -->', '<?pi x?>', ']]>', '<![CDATA[', '\x01', '\x7f', '\u00a0', '\u017c', '\u02b0', '\u2070', '\ufffe',
              '<g/>', '</g>', ' ', '\n', '\U0001F600', 'xmlns=""', ' xmlns:xml="u"', '<x:y/>', '</svg>',
              # Namespaces: the same one through a reference or a tab, the reserved one, a prefix
              # or local part that is no NCName, a DOCTYPE name of two colons.
              ' xmlns:p="u"', ' xmlns:p="&#117;"', ' xmlns:p="u\tv"', ' p:x="1"', ' xmlns:="u"', ' a:1="x"',
              ' xmlns:1a="u"', ' xmlns:p="http://www.w3.org/XML/1998/namespac&#101;"', '<!DOCTYPE a:b:c>']


def verify_xml_differential(binary: Path, root: Path, count: int = 2000) -> None:
    """SVG images enter an EPUB only when XmlWellFormed takes them: 2,000 mutated SVGs in one
    document, and none of those the EPUB holds may be refused by expat (namespace-aware) or hold
    other bytes than the file."""
    import xml.parsers.expat

    folder = root / "xml-differential"
    folder.mkdir()
    rng = random.Random(20261217)
    samples = []
    for index in range(count):
        text = rng.choice(SVG_BASES)
        for _ in range(rng.randint(1, 3)):
            at = rng.randint(0, len(text))
            if rng.random() < 0.6:
                text = text[:at] + rng.choice(SVG_PIECES) + text[at:]
            else:
                text = text[:at] + text[min(len(text), at + rng.randint(1, 6)):]
        data = text.encode("utf-8", "surrogatepass")
        (folder / f"s{index}.svg").write_bytes(data)
        samples.append(data)
    (folder / "doc.md").write_text("".join(f"![s{index}](s{index}.svg)\n\n" for index in range(count)), encoding="utf-8")
    run(binary, "--export", str(folder / "doc.md"), str(folder / "doc.epub"), "--no-image-cache")
    with zipfile.ZipFile(folder / "doc.epub") as archive:
        chapter = archive.read("OEBPS/c0001.xhtml").decode("utf-8")
        shown = {int(match.group(2)): archive.read("OEBPS/" + match.group(1))
                 for match in re.finditer(r'<img src="(img/i\d+\.svg)" alt="s(\d+)"', chapter)}
    for index, stored in shown.items():
        parser = xml.parsers.expat.ParserCreate(namespace_separator="\x01")
        try:
            parser.Parse(samples[index], True)
        except (xml.parsers.expat.ExpatError, LookupError) as error:
            raise AssertionError(f"an EPUB holds s{index}.svg, which expat refuses ({error}): {samples[index][:200]!r}") from error
        if stored != samples[index]:
            raise AssertionError(f"the EPUB's copy of s{index}.svg differs from the file")
    if len(shown) < count // 20:
        raise AssertionError(f"only {len(shown)} of {count} mutated SVGs were shown: the check refuses too much")


def verify(binary: Path, keep: Path | None) -> None:
    binary = binary.resolve()
    if not binary.is_file():
        raise FileNotFoundError(f"binary does not exist: {binary}")
    root = keep.resolve() if keep else Path(tempfile.mkdtemp(prefix="rayomd-verify-"))
    root.mkdir(parents=True, exist_ok=True)
    # Images are kept in a cache of this run's own: an earlier build's could hide a broken encoder.
    os.environ["XDG_CACHE_HOME"] = str(root / "user-cache")
    os.environ["LOCALAPPDATA"] = str(root / "user-cache")
    try:
        run(binary, "--version")
        run(binary, "--doctor")
        usage = run(binary, expect=2)
        if b"Usage:" not in usage.stdout:
            raise AssertionError("no arguments did not print the usage")
        verify_help(binary)
        formats = built_formats(binary)
        if "epub" in formats:
            verify_epub(binary, root)
            verify_xml_differential(binary, root)
        if "docx" in formats:
            verify_docx(binary, root)
            verify_picture_cache(binary, root)
        for word, name in (("epub", "EPUB"), ("docx", "DOCX")):
            if word in formats:
                continue
            note = root / f"no-{word}.md"
            note.write_text("# Note\n", encoding="utf-8")
            refused = run(binary, "--export", str(note), str(root / f"no-{word}.{word}"), expect=2)
            if f"this build has no {name} output".encode() not in refused.stdout:
                raise AssertionError(f"a build without {name} did not refuse an .{word} output: {refused.stdout!r}")
        if "pdf" not in formats:
            print(f"RayoMD CLI verification passed: {binary}")
            return
        verify_errors(binary, root)
        verify_output_paths(binary, root)
        verify_arguments(binary, root)
        verify_warnings(binary, root)
        unknown = run(binary, "--no-such-mode", expect=2)
        if b"unknown command" not in unknown.stdout or b" --help' " not in unknown.stdout or b"Commands:" in unknown.stdout:
            raise AssertionError("an unknown command was not reported in a line pointing to --help")
        if os.name == "nt":
            # Exercise CommandLineToArgvW behavior outside the common fast path.
            run_raw_windows(binary, "   --doctor")

        ascii_md = root / "ascii.md"
        ascii_md.write_text("# ASCII\n\n[one](https://example.com/one)\n", encoding="utf-8")
        ascii_pdf = root / "ascii.pdf"
        run(binary, "--export", str(ascii_md), str(ascii_pdf), "native", "tech", "margin=54pt")
        require_pdf(ascii_pdf, b"/Subtype /Link", b"https://example.com/one")

        spaced_dir = root / "path with spaces"
        spaced_dir.mkdir()
        spaced_md = spaced_dir / "quoted input.md"
        spaced_pdf = spaced_dir / "quoted output.pdf"
        spaced_md.write_bytes(ascii_md.read_bytes())
        run(binary, "--export", str(spaced_md), str(spaced_pdf), "native", "tech", "margin=54pt")
        require_pdf(spaced_pdf, b"/Subtype /Link", b"https://example.com/one")
        numbered_pdf = root / "numbered.pdf"
        run(binary, "--export", str(ascii_md), str(numbered_pdf), "native", "modern", "normal", "--page-numbers")
        require_pdf(numbered_pdf, b"/Contents [", b"(1) Tj")
        if b"(1 / 1) Tj" in numbered_pdf.read_bytes():
            raise AssertionError("--page-numbers still writes the page count")
        letter_pdf = root / "letter.pdf"
        run(binary, "--export", str(ascii_md), str(letter_pdf), "native", "modern", "normal", "--page-size=letter")
        require_pdf(letter_pdf, b"/MediaBox [0 0 612 792]")
        bad_size_pdf = root / "bad-size.pdf"
        bad_size = run(binary, "--export", str(ascii_md), str(bad_size_pdf), "--page-size=b5", expect=2)
        if b"--page-size must be" not in bad_size.stdout or bad_size_pdf.exists():
            raise AssertionError("an invalid --page-size was not rejected")
        long_pdf = root / "long.pdf"
        run(binary, "--export", str(ascii_md), str(long_pdf), "--page-size=210mmxauto")
        require_pdf(long_pdf, b" 595.28 9900] ")
        bad_long = run(binary, "--export", str(ascii_md), str(bad_size_pdf), "--page-size=a4xauto", expect=2)
        if b"--page-size must be" not in bad_long.stdout or bad_size_pdf.exists():
            raise AssertionError("--page-size=a4xauto was not rejected")
        verify_compression(binary, root)
        verify_png_lossless(binary, root)
        verify_image_cache(binary, root)
        verify_theme(binary, root)
        verify_pdfa(binary, root)
        verify_serve_json(binary, root)
        verify_footnotes(binary, root)
        verify_highlight(binary, root)
        verify_contents(binary, root)
        verify_book(binary, root)
        verify_notes(binary, root)
        verify_svg(binary, root)
        verify_pdfua(binary, root)
        verify_batch(binary, root)
        verify_batch_names(binary, root)

        if os.name == "nt":
            adjacent_quote_pdf = root / "adjacent-quote.pdf"
            adjacent_quote_pdf.unlink(missing_ok=True)
            prefix = subprocess.list2cmdline(
                [str(binary), "--export", str(ascii_md), str(adjacent_quote_pdf)]
            )
            adjacent = run_raw_windows(binary, prefix + ' "nat""ive"', expect=2)
            if b"unrecognized export option" not in adjacent.stdout or adjacent_quote_pdf.exists():
                raise AssertionError("adjacent quotes did not retain CommandLineToArgvW semantics")

        unicode_md = root / "unicode.md"
        reversible_pdf = root / "reversible.pdf"
        run(binary, "--export", str(ascii_md), str(reversible_pdf), "native", "tech", "normal", "--embed-source")
        reversible = require_pdf(
            reversible_pdf, b"/Type /EmbeddedFile", b"/AFRelationship /Source", b"rayomd-source/1"
        )
        if not reversible.startswith(b"%PDF-2.0"):
            raise AssertionError("reversible output did not select PDF 2.0")
        inspected = run(binary, "--inspect-source", str(reversible_pdf))
        if b"status=intact" not in inspected.stdout or b"digest=valid" not in inspected.stdout:
            raise AssertionError("source inspection did not report an intact profile")
        recovered_md = root / "recovered.md"
        run(binary, "--recover-source", str(reversible_pdf), str(recovered_md))
        if recovered_md.read_bytes() != ascii_md.read_bytes():
            raise AssertionError("recovered Markdown is not byte-exact")
        existing = run(binary, "--recover-source", str(reversible_pdf), str(recovered_md), expect=34)
        if b"already exists" not in existing.stdout:
            raise AssertionError("existing recovery destination was not protected")
        not_reversible = run(binary, "--inspect-source", str(ascii_pdf), expect=30)
        if b"not a reversible" not in not_reversible.stdout:
            raise AssertionError("ordinary PDF was not distinguished from a reversible PDF")
        tampered_pdf = root / "tampered.pdf"
        tampered = bytearray(reversible)
        payload = tampered.find(ascii_md.read_bytes())
        if payload < 0:
            raise AssertionError("embedded source payload was not found")
        tampered[payload] ^= 1
        tampered_pdf.write_bytes(tampered)
        run(binary, "--inspect-source", str(tampered_pdf), expect=32)
        failed_recovery = root / "tampered-recovery.md"
        run(binary, "--recover-source", str(tampered_pdf), str(failed_recovery), expect=32)
        if failed_recovery.exists():
            raise AssertionError("failed recovery left a partial output file")

        unsupported_pdf = root / "unsupported-profile.pdf"
        unsupported = reversible.replace(b"rayomd-source/1", b"rayomd-source/2", 1)
        unsupported_pdf.write_bytes(unsupported)
        run(binary, "--inspect-source", str(unsupported_pdf), expect=31)

        unrelated_pdf = root / "unrelated-attachment.pdf"
        unrelated = reversible.replace(b"/Metadata", b"/Metadatu", 1)
        unrelated_pdf.write_bytes(unrelated)
        run(binary, "--inspect-source", str(unrelated_pdf), expect=30)

        unicode_md.write_text("# Unicode\n\nZażółć gęślą jaźń: 日本語.\n", encoding="utf-8")
        unicode_pdf = root / "unicode.pdf"
        run(binary, "--export", str(unicode_md), str(unicode_pdf), "native", "modern", "normal")
        require_pdf(unicode_pdf)

        stdin_pdf = root / "stdin.pdf"
        run(binary, "--stdin", str(stdin_pdf), "native", "modern", "normal", stdin="# Stdin\n\nHello **stdin**.\n")
        require_pdf(stdin_pdf)

        # Native math: formulas are typeset in the embedded math fonts, currency stays literal,
        # and a document without math gains no math fonts.
        math_md = root / "math.md"
        math_md.write_text(
            "# Math $E=mc^2$\n\nInline $\\frac{a}{b}$, literal $5 and $10.\n\n"
            "$$\n\\int_0^1 x\\,dx = \\frac12\n$$\n\n| f |\n|---|\n| $\\alpha$ |\n",
            encoding="utf-8",
            newline="\n",
        )
        math_pdf = root / "math.pdf"
        run(binary, "--export", str(math_md), str(math_pdf), "native", "modern", "normal")
        version = run(binary, "--version").stdout.decode("utf-8").split()[-1].encode("ascii")
        math_data = require_pdf(
            math_pdf,
            b"/Producer (RayoMD Native Standard PDF " + version + b")",
            b"+RayoMDMath-Symbol",
            b"+RayoMDMath-Italic",
            b"/Subtype /Type1C",
            b" /M2 ",
            b"$5 and $10",
        )
        if b"\\frac" in math_data or b"\\int" in math_data or b"\\alpha" in math_data:
            raise AssertionError("TeX source leaked into the page content")
        if b"RayoMDMath" in ascii_pdf.read_bytes() or b"/BaseFont /Times" in ascii_pdf.read_bytes():
            raise AssertionError("math fonts were added to a document without math")

        unicode_math = root / "unicode-math.md"
        unicode_math.write_text("Zażółć $\\text{gęślą} + x^2$\n", encoding="utf-8", newline="\n")
        run(binary, "--export", str(unicode_math), str(root / "unicode-math.pdf"), "native", "modern", "normal")
        require_pdf(root / "unicode-math.pdf", b"/Producer (RayoMD Native Tiny PDF " + version + b")", b"+RayoMDMath-Italic")

        run(binary, "--stdin", str(root / "stdin-math.pdf"), "native", "modern", "normal", stdin="$$\nx^2\n$$\n")
        require_pdf(root / "stdin-math.pdf", b"+RayoMDMath-Italic")

        # Hostile math must terminate with a valid PDF; the timeout is a hang guard, not a benchmark.
        hostile = root / "hostile-math.md"
        hostile.write_text(
            "$$\n" + "{" * 5000 + "\n$$\n\n$$\n" + "\\frac{" * 2000 + "\n$$\n\n" + "$$x\n" * 20000,
            encoding="utf-8",
            newline="\n",
        )
        run(binary, "--export", str(hostile), str(root / "hostile-math.pdf"), timeout=60)
        require_pdf(root / "hostile-math.pdf")

        math_reversible = root / "math-reversible.pdf"
        run(binary, "--export", str(math_md), str(math_reversible), "native", "modern", "normal", "--embed-source")
        run(binary, "--recover-source", str(math_reversible), str(root / "math-recovered.md"))
        if (root / "math-recovered.md").read_bytes() != math_md.read_bytes():
            raise AssertionError("recovered math Markdown is not byte-exact")

        missing = run(binary, "--stdin", expect=2)
        if b"--stdin requires" not in missing.stdout:
            raise AssertionError("missing --stdin argument diagnostic")
        unknown = run(binary, "--export", str(ascii_md), str(root / "bad.pdf"), "--unknown", expect=2)
        if b"unrecognized export option" not in unknown.stdout:
            raise AssertionError("missing unknown-option diagnostic")
        pandoc = run(binary, "--export", str(ascii_md), str(root / "pandoc.pdf"), "pandoc", expect=2)
        if b"pandoc engine was removed" not in pandoc.stdout or (root / "pandoc.pdf").exists():
            raise AssertionError("missing removed-Pandoc diagnostic")
        missing_input = run(binary, "--export", str(root / "missing.md"), str(root / "missing.pdf"), expect=3)
        if b"could not read input Markdown file" not in missing_input.stdout:
            raise AssertionError("missing input-file diagnostic")
        if hasattr(os, "mkfifo"):
            # A FIFO waits for a writer when opened for reading: as the input, RAYOMD_FONT or an
            # image it must fail at once instead (the timeouts are hang guards); the Unicode text
            # then takes a system font.
            fifo_dir = root / "fifo"
            fifo_dir.mkdir()
            os.mkfifo(fifo_dir / "input.md")
            os.mkfifo(fifo_dir / "font.ttf")
            os.mkfifo(fifo_dir / "pipe.png")
            fifo_input = run(binary, "--export", str(fifo_dir / "input.md"), str(fifo_dir / "in.pdf"), expect=3, timeout=20)
            if b"could not read input Markdown file" not in fifo_input.stdout:
                raise AssertionError("a FIFO as input was not refused")
            (fifo_dir / "doc.md").write_text("# Zażółć\n\n![pipe-image](pipe.png)\n", encoding="utf-8")
            proc = subprocess.run(
                [str(binary), "--export", str(fifo_dir / "doc.md"), str(fifo_dir / "doc.pdf"), "--no-image-cache"],
                env={**os.environ, "RAYOMD_FONT": str(fifo_dir / "font.ttf")},
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                check=False,
                timeout=20,
            )
            if proc.returncode != 0:
                raise AssertionError(f"export with a FIFO as RAYOMD_FONT failed: {proc.stdout!r}")
            require_pdf(fifo_dir / "doc.pdf")

        doc = root / "security" / "doc"
        out = root / "security" / "out"
        doc.mkdir(parents=True)
        out.mkdir(parents=True)
        image_source = Path(__file__).resolve().parents[1] / "docs" / "assets" / "branding" / "rayomd.png"
        shutil.copyfile(image_source, doc / "allowed.png")
        shutil.copyfile(image_source, doc.parent / "outside.png")
        (doc / "allowed.md").write_text("![allowed-local](allowed.png)\n", encoding="utf-8")
        run(binary, "--export", str(doc / "allowed.md"), str(out / "allowed.pdf"))
        allowed = require_pdf(out / "allowed.pdf")
        if b"allowed-local" in allowed:
            raise AssertionError("contained local image unexpectedly fell back")
        (doc / "escape.md").write_text("![blocked-local](../outside.png)\n", encoding="utf-8")
        run(binary, "--export", str(doc / "escape.md"), str(out / "escape.pdf"))
        require_pdf(out / "escape.pdf", b"blocked-local")
        (doc / "url.md").write_text("![blocked-url](http://127.0.0.1:9/image.png)\n", encoding="utf-8")
        run(binary, "--export", str(doc / "url.md"), str(out / "url-default.pdf"))
        require_pdf(out / "url-default.pdf", b"blocked-url")
        run(binary, "--export", str(doc / "url.md"), str(out / "url-enabled.pdf"), "--allow-url-images")
        require_pdf(out / "url-enabled.pdf", b"blocked-url")
        print(f"RayoMD CLI verification passed: {binary}")
    finally:
        if keep is None:
            shutil.rmtree(root, ignore_errors=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", required=True, type=Path, help="already-built rayomd executable")
    parser.add_argument("--keep-output", type=Path, help="retain verifier artifacts in this directory")
    args = parser.parse_args()
    try:
        verify(args.binary, args.keep_output)
    except (AssertionError, FileNotFoundError, OSError, zipfile.BadZipFile) as exc:
        print(f"verification failed: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
