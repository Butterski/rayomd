#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Cross-platform black-box CLI verification for an already-built RayoMD binary."""
from __future__ import annotations

import argparse
import base64
import hashlib
from html.parser import HTMLParser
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
from urllib.parse import unquote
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


def verify_without_threads(binary: Path, root: Path) -> None:
    """Where the system starts no thread (RLIMIT_NPROC, which root ignores) an export, a batch and a book do all the
    work on the threads they have, and write what they write otherwise."""
    if sys.platform != "linux":
        return
    import resource
    folder = root / "no threads"
    (folder / "in").mkdir(parents=True)
    source = Path(__file__).resolve().parents[1]
    for name in ("one.md", "two.md", "three.md"):
        (folder / "in" / name).write_text("\n".join(f"## {name} {k}\n\nText *{k * k}* of $x^{{{k}}}$, `code` {k}.\n" for k in range(4000)),
                                          encoding="utf-8")
    exports = [["--export", str(source / "docs" / "slides_marp.md"), "OUT/deck.pptx", "--no-image-cache"],
               ["--export", str(folder / "in" / "one.md"), "OUT/one.docx"],
               ["--batch", str(folder / "in"), "OUT/batch", "--workers=3"],
               ["--book", str(folder / "in"), "OUT/book.pdf"]]
    formats = built_formats(binary)
    exports = [arguments for arguments in exports if not arguments[2].startswith("OUT/") or
               Path(arguments[2]).suffix[1:] in formats | {""}]
    for made, limit in (("free", None), ("bound", lambda: resource.setrlimit(resource.RLIMIT_NPROC, (1, 1)))):
        (folder / made).mkdir()
        for arguments in exports:
            done = subprocess.run([str(binary), *(a.replace("OUT", str(folder / made)) if a.startswith("OUT/") else a for a in arguments)],
                                  capture_output=True, check=False, timeout=120, preexec_fn=limit)
            if done.returncode != 0:
                raise AssertionError(f"{arguments} with threads {made}: {done.returncode} {done.stderr[-300:]!r}")
    for path in (folder / "free").rglob("*"):
        if path.is_file() and path.read_bytes() != (folder / "bound" / path.relative_to(folder / "free")).read_bytes():
            raise AssertionError(f"{path.name} differs where no thread starts")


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


def verify_right_to_left(binary: Path, root: Path) -> None:
    """Persian, Arabic and English in one line (issue 67) in a PDF: pdftotext, which puts letters in the order they are read by
    where they stand, finds the line as it was written; joined letters are the letters, not forms of them."""
    font = Path("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
    if not font.is_file() or shutil.which("pdftotext") is None:
        return
    theme = root / "right.theme"
    theme.write_text(f"font = {font}\n", encoding="utf-8")
    for name, line in (("mixed", "This line mixes English with \u0641\u0627\u0631\u0633\u06cc and \u0627\u0644\u0639\u0631\u0628\u064a\u0629."),
                       ("joined", "\u0633\u0644\u0627\u0645 \u06a9\u0644\u0627\u0633 \u0644\u0627\u0644\u0647")):
        note = root / f"right-{name}.md"
        note.write_text(line + "\n", encoding="utf-8")
        pdf = note.with_suffix(".pdf")
        run(binary, "--export", str(note), str(pdf), f"--theme={theme}")
        shown = subprocess.run(["pdftotext", str(pdf), "-"], capture_output=True, check=True, timeout=60).stdout.decode("utf-8")
        # Without the signs of direction it adds, and blanks, which it may move past a change of direction.
        if re.sub(r"[\s\u200e\u200f\u202a-\u202e\u2066-\u2069]", "", shown) != line.replace(" ", ""):
            raise AssertionError(f"{line!r} reads as {shown!r}")


def verify_emoji(binary: Path, root: Path, formats: set[str]) -> None:
    """--emoji: emoji in colour with the fuzz seeds' fonts (RAYOMD_EMOJI_FONT), one of layers, one of paint graphs, one of
    pictures: a font of their own in a PDF whose text keeps the standard fonts, read by pdftotext in their places, drawn by
    a PNG page as poppler draws them; a book, and the source a PDF carries. Without the option, and with --emoji=text, no such
    font is asked for, and the warning about missing characters names it. With it a system without one gives the same PDF,
    with a warning that says what to install. A build with RAYOMD_EMOJI=OFF (--doctor: emoji=disabled) refuses it."""
    folder = root / "emoji"
    folder.mkdir()
    fonts = sorted((Path(__file__).resolve().parent / "fuzz" / "seeds" / "colorfont").glob("*.font"))
    assert len(fonts) == 3
    line = "Shipped \u2705 by \U0001f469\u200d\U0001f4bb from \U0001f1f5\U0001f1f1 with a \U0001f680 inside."
    note = folder / "note.md"
    note.write_text(f"# Release \u2705\n\n{line}\n\n| [a](https://e.org/a) | \u2705 |\n|---|---|\n| **b** | x |\n\n"
                    "In a formula \\( \U0001f680 \\) it is text.\n\n\\pagebreak\n\nThe end \U0001f680.\n", encoding="utf-8")

    def export(*options: str, source: Path = note, output: Path = folder / "note.pdf", code: int = 0) -> tuple[bytes, bytes]:
        output.unlink(missing_ok=True)
        told = subprocess.run([str(binary), "--export", str(source), str(output), *options], capture_output=True, check=False, timeout=60)
        if told.returncode != code:
            raise AssertionError(f"{options}: exit {told.returncode}, not {code}: {told.stderr!r}")
        return output.read_bytes() if code == 0 else b"", told.stderr

    if b"emoji=disabled" in run(binary, "--doctor").stdout:
        told = {export("--emoji", code=2)[1], export("--emoji=text", code=2)[1], export("--emoji", "color", code=2)[1]}
        if len(told) != 1 or b"built with RAYOMD_EMOJI=OFF" not in told.pop() or b"--emoji" in export()[1] + run(binary, "--help").stdout:
            raise AssertionError("a build without --emoji does not refuse it, or names it")
        return

    saved = os.environ["RAYOMD_EMOJI_FONT"]
    try:
        os.environ["RAYOMD_EMOJI_FONT"] = str(fonts[0])
        plain, told = export()
        if b"/Type3" in plain or export("--emoji=text") != (plain, told) or export("--emoji", "text") != (plain, told):
            raise AssertionError("emoji are not text unless --emoji is given")
        if b"character(s) have no glyph" in told and b"in colour with --emoji." not in told:
            raise AssertionError(f"the warning does not name --emoji: {told!r}")
        export("--emoji=yes", code=2)
        # The option takes no path for its value.
        beside = folder / "beside.md"
        shutil.copyfile(note, beside)
        run(binary, "--emoji", "--export", str(beside))
        run(binary, "--export", str(beside), "--emoji", str(folder / "after.pdf"), expect=2)
        for font in fonts:
            os.environ["RAYOMD_EMOJI_FONT"] = str(font)
            data, told = export("--emoji")
            require_pdf(folder / "note.pdf", b"/Subtype /Type3", b"(https://e.org/a)")
            if shutil.which("pdftotext"):
                shown = subprocess.run(["pdftotext", str(folder / "note.pdf"), "-"], capture_output=True, check=True, timeout=60).stdout.decode("utf-8")
                if line not in shown or "Release \u2705" not in shown or any(ord(c) < 32 and c not in "\n\f" for c in shown):
                    raise AssertionError(f"{font.name}: the page reads {shown!r}")
            if "png" in formats and shutil.which("pdftocairo"):
                pages = folder / font.stem
                pages.mkdir()
                compare_with_poppler(binary, pages, note, "--emoji")
            if export("--emoji=color")[0] != data or export("--emoji", "color")[0] != data or b"with --emoji" in told:
                raise AssertionError("--emoji and --emoji=color differ, or a warning names what was given")
            if font == fonts[0] and folder.joinpath("beside.pdf").read_bytes() != data:
                raise AssertionError("--emoji before --export is another PDF")
        carried, back = folder / "carried.pdf", folder / "back.md"
        run(binary, "--export", str(note), str(carried), "--embed-source", "--emoji")
        run(binary, "--recover-source", str(carried), str(back))
        if back.read_bytes() != note.read_bytes():
            raise AssertionError("a PDF with emoji does not carry its source")
        run(binary, "--book", str(note), str(back), str(folder / "book.pdf"), "--toc", "--emoji")
        require_pdf(folder / "book.pdf", b"/Subtype /Type3")
        # Its emoji have words in the standard fonts: no character is missing, but the font is.
        words = folder / "words.md"
        words.write_text("\u2705 done\n", encoding="utf-8")
        for font, why in ((folder / "none.ttf", b"cannot be read"), (note, b"names no font"), ("", b"fonts-noto-color-emoji")):
            if not font and os.name == "nt":
                continue                                # an empty variable is none there
            os.environ["RAYOMD_EMOJI_FONT"] = str(font)
            if why not in export("--emoji", source=words)[1] or export("--emoji")[0] != plain or export(source=words)[1]:
                raise AssertionError(f"RAYOMD_EMOJI_FONT={font} is not reported once --emoji asks for it")
    finally:
        os.environ["RAYOMD_EMOJI_FONT"] = saved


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
    internal; the output is the last path before the options, whatever the files before it are named;
    a file it lists that is missing, a PDF among its files, and --embed-source, fail."""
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
    (book / "page.html").write_bytes(b"# Page\n")
    run(binary, "--book", str(book / "one.md"), str(book / "page.html"), str(book / "part" / "two b.md"), str(root / "named.pdf"),
        "modern", "--toc")
    if require_pdf(root / "named.pdf", b"(Page) Tj").count(b"/Type /Page ") != 4 or (book / "page.html").read_bytes() != b"# Page\n":
        raise AssertionError("--book took a file named .html among its files for the output")
    if b"is a PDF, not Markdown" not in run(binary, "--book", str(book / "one.md"), str(pdf), str(root / "of-pdf.pdf"), expect=3).stdout:
        raise AssertionError("--book took a PDF for Markdown")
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
    # Formulas are typeset, with their words and their MathML; =1 is the same file.
    source.write_text("# Tagged $x^2$\n\nSee [it](#tagged-x2), $\\frac{a+b}{c}$[^n].\n\n[^n]: Note.\n", encoding="utf-8")
    run(binary, "--export", str(source), str(pdf), "--pdfua")
    data = require_pdf(pdf, b"/Alt (x squared)", b"/Alt (the fraction a plus b, over c, end fraction)", b"/S /Note ", b" /Dest [",
                       b"/Subtype /application#2Fmathml+xml", b"<mfrac>")
    again = root / "tagged-1.pdf"
    run(binary, "--export", str(source), str(again), "--pdfua=1")
    if again.read_bytes() != data:
        raise AssertionError("--pdfua=1 is not --pdfua")
    # --pdfua=2: PDF 2.0, every destination an element's too; with --pdfa PDF/A-4f, or A-4 where no file is attached.
    run(binary, "--export", str(source), str(pdf), "--pdfua=2")
    data = require_pdf(pdf, b"pdfuaid:part=\"2\"", b"wtpdf#accessibility1.0", b"/S /FENote ", b"/SD [", b"/Ref [")
    if not data.startswith(b"%PDF-2.0") or b"/Dest [" in data or b"pdfaid:part" in data:
        raise AssertionError("--pdfua=2: a destination without an element, or a wrong claim")
    run(binary, "--export", str(source), str(pdf), "--pdfua=2", "--pdfa", "--embed-source")
    require_pdf(pdf, b"pdfaid:part=\"4\" pdfaid:rev=\"2020\" pdfaid:conformance=\"F\"")
    recovered = root / "tagged-source.md"
    run(binary, "--recover-source", str(pdf), str(recovered))
    if recovered.read_bytes() != source.read_bytes():
        raise AssertionError("--pdfua=2 --embed-source: another source came back")
    source.write_text("# Tagged\n\nText.\n", encoding="utf-8")
    run(binary, "--export", str(source), str(pdf), "--pdfua=2", "--pdfa")
    if b"pdfaid:conformance" in require_pdf(pdf, b"pdfaid:part=\"4\" pdfaid:rev=\"2020\"/>"):
        raise AssertionError("--pdfua=2 --pdfa: PDF/A-4f without a file")
    refused = root / "refused.pdf"
    if b"unrecognized" not in run(binary, "--export", str(source), str(refused), "--pdfua=3", expect=2).stdout or refused.exists():
        raise AssertionError("--pdfua=3 was not refused")
    check_verapdf(binary, root)


def check_verapdf(binary: Path, root: Path) -> None:
    """tester.md and a book, tagged and archival, through veraPDF (VERAPDF, its command line): each passes the profiles
    of what it claims."""
    validator = os.environ.get("VERAPDF")
    if not validator:
        return
    repository = Path(__file__).resolve().parents[1]
    tester = repository / "tester.md"
    book = root / "verapdf-book"
    book.mkdir()
    (book / "a.md").write_text("# A\n\n## Same\n\n[b](b.md#same) [here](#same) $x$[^1]\n\n[^1]: Note.\n", encoding="utf-8")
    (book / "b.md").write_text("# B\n\n## Same\n\n- [x] [a](a.md) $\\alpha$[^1]\n\n[^1]: Note.\n", encoding="utf-8")
    named = root / "verapdf-named.md"
    named.write_text("# N {#sec:n}\n\n- a\n\n![P](docs/a.png){#fig:p}\n\n: T {#tbl:t}\n\n| a |\n|---|\n| @fig:p |\n\n> - b\n>\n>   : U {#tbl:u}\n>\n"
                     ">   | a |\n>   |---|\n>   | 1 |\n\n```{#lst:l caption=\"L\"}\nx\n```\n\n$$ x $$ {#eq:e}\n\n[@eq:e; @tbl:u; @sec:n]\n", encoding="utf-8")
    (root / "docs").mkdir(exist_ok=True)
    (root / "docs" / "a.png").write_bytes(png_file(2, 2, 2, [bytes(6)] * 2, b""))
    cases = [
        (["--export", str(named)], ["--pdfua"], ["ua1"]),
        (["--export", str(named)], ["--pdfua=2", "--pdfa"], ["ua2", "wt1a", "4f"]),
        (["--export", str(tester)], ["--pdfua"], ["ua1"]),
        (["--export", str(tester)], ["--pdfa", "--pdfua", "--toc"], ["ua1", "3b"]),
        (["--export", str(tester)], ["--pdfua=2", "--toc", "--footnotes=page"], ["ua2", "wt1a", "wt1r"]),
        (["--export", str(tester)], ["--pdfua=2", "--pdfa", "--embed-source", "--compress"], ["ua2", "4f"]),
        (["--book", str(book)], ["--pdfua=2", "--pdfa", "--toc"], ["ua2", "wt1a", "4f"]),
    ]
    for index, (what, options, profiles) in enumerate(cases):
        pdf = root / f"verapdf-{index}.pdf"
        run(binary, *what, str(pdf), *options)
        for profile in profiles:
            checked = subprocess.run(shlex.split(validator) + ["-f", profile, "--format", "text", str(pdf)],
                                     capture_output=True, check=False, timeout=600)
            if not checked.stdout.startswith(b"PASS"):
                raise AssertionError(f"veraPDF {profile} refused {what[1]} with {options}: {checked.stdout!r} {checked.stderr!r}")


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


def jpeg_file(size: int, before_frame: int) -> bytes:
    """A JPEG by its header, 1600 x 1200, of about `size` bytes, `before_frame` of them in segments before the frame
    header that tells the pixels, as a photo's thumbnail and profile are."""
    def segment(marker: int, data: bytes) -> bytes:
        return bytes([0xFF, marker]) + struct.pack(">H", len(data) + 2) + data
    data = b"\xff\xd8" + segment(0xE0, b"JFIF\0\1\1\0\0\1\0\1\0\0")
    while before_frame > 0:
        data += segment(0xE1, bytes(k * 7 % 251 for k in range(min(before_frame, 60000))))
        before_frame -= 60000
    data += segment(0xDB, b"\0" + b"\x10" * 64)
    data += segment(0xC0, struct.pack(">BHHB", 8, 1200, 1600, 3) + b"\1\x22\0\2\x11\0\3\x11\0")
    data += segment(0xC4, b"\0\0\1" + b"\0" * 15) + segment(0xDA, b"\3\1\0\2\0\3\0\0\x3f\0")
    return data + bytes(k * k % 253 for k in range(size - len(data))) + b"\xff\xd9"


def photo_file(values: list[list[int]], width: int, height: int, orientation: int = 1, order: str = ">") -> bytes:
    """A grey JPEG whose 8 x 8 blocks each have one value, `width` x `height` pixels, with an EXIF that says `orientation`
    in either byte order: baseline, with a code of four bits for each size of a DC and one of a bit for the end of a block."""
    def segment(marker: int, data: bytes) -> bytes:
        return bytes([0xFF, marker]) + struct.pack(">H", len(data) + 2) + data
    data = b"\xff\xd8"
    if orientation != 1:
        tiff = (b"II*\0" if order == "<" else b"MM\0*") + struct.pack(order + "IHHHIHHI", 8, 1, 0x112, 3, 1, orientation, 0, 0)
        data += segment(0xE1, b"Exif\0\0" + tiff)
    data += segment(0xDB, b"\0" + b"\x08" * 64) + segment(0xC0, struct.pack(">BHHB", 8, height, width, 1) + b"\1\x11\0")
    data += segment(0xC4, b"\0\0\0\0\x0c" + b"\0" * 12 + bytes(range(12))) + segment(0xC4, b"\x10\1" + b"\0" * 15 + b"\0")
    data += segment(0xDA, b"\1\1\0\0\x3f\0")
    bits = ""
    last = 0
    for value in (value for row in values for value in row):
        difference = value - 128 - last
        last = value - 128
        size = abs(difference).bit_length()
        bits += f"{size:04b}" + (f"{difference if difference > 0 else difference + (1 << size) - 1:0{size}b}" if size else "") + "0"
    bits += "1" * (-len(bits) % 8)
    return data + bytes(int(bits[at:at + 8], 2) for at in range(0, len(bits), 8)).replace(b"\xff", b"\xff\0") + b"\xff\xd9"


def file_of(upright: list[list[int]], orientation: int) -> list[list[int]]:
    """The rows a camera stores for a picture that `orientation` turns into `upright`."""
    rows = upright
    if orientation in (4, 3, 8, 7):
        rows = rows[::-1]
    if orientation in (2, 3, 6, 7):
        rows = [row[::-1] for row in rows]
    return [list(row) for row in zip(*rows)] if orientation >= 5 else rows


def jpeg_facts(data: bytes) -> tuple[int, int, bool]:
    """A JPEG's width and height, and whether it has an EXIF segment."""
    at = 2
    exif = False
    while True:
        marker, length = data[at + 1], struct.unpack_from(">H", data, at + 2)[0]
        exif = exif or data[at + 4:at + 8] == b"Exif"
        if 0xC0 <= marker <= 0xC2:
            height, width = struct.unpack_from(">HH", data, at + 5)
            return width, height, exif
        at += 2 + length


def verify_photos(binary: Path, root: Path, formats: set[str]) -> None:
    """Photos stand upright, whatever their EXIF says: in a PDF by the matrix of a form around the file's own bytes, in a
    PPTX by the frame's rotation, in a DOCX and an ODT as a file that was turned; PNG pages of all eight orientations are
    the page of the upright picture. --image-dpi reduces them to the pixels their places need and moves nothing on
    the page; other values are refused."""
    folder = root / "photos"
    folder.mkdir()
    upright = [[40 + 9 * column + 25 * row + (60 if column == 0 else 0) for column in range(6)] for row in range(4)]
    (folder / "upright.jpg").write_bytes(photo_file(upright, 48, 32))
    (folder / "upright.md").write_text("![A photo](upright.jpg)\n", encoding="utf-8")
    turns = {2: b"-1 0 0 1 1 0", 3: b"-1 0 0 -1 1 1", 4: b"1 0 0 -1 0 1", 5: b"0 -1 -1 0 1 1", 6: b"0 -1 1 0 0 1", 7: b"0 1 1 0 0 0", 8: b"0 1 -1 0 1 0"}
    frames = {2: ' flipH="1"', 3: ' rot="10800000"', 4: ' rot="10800000" flipH="1"', 5: ' rot="16200000" flipH="1"', 6: ' rot="5400000"',
              7: ' rot="5400000" flipH="1"', 8: ' rot="16200000"'}
    for orientation in range(2, 9):
        stored = file_of(upright, orientation)
        sides = (32, 48) if orientation >= 5 else (48, 32)
        photo = photo_file(stored, *sides, orientation, "<" if orientation % 2 else ">")
        (folder / "turned.jpg").write_bytes(photo)
        note = folder / "turned.md"
        note.write_text("![A photo](turned.jpg)\n", encoding="utf-8")
        for word in sorted(formats):
            run(binary, "--export", str(note), str(folder / f"turned.{word}"), "--no-image-cache", *(["--dpi=96"] if word == "png" else []))
        if "pdf" in formats:
            streams = pdf_streams(require_pdf(folder / "turned.pdf"))
            forms = [body for dictionary, body in streams if b"/Subtype /Form" in dictionary]
            if [body for dictionary, body in streams if b"/DCTDecode" in dictionary] != [photo] or len(forms) != 1 or \
                    b"q 36 0 0 24 0 0 cm " + turns[orientation] + b" cm /Im1 Do Q" != forms[0]:
                raise AssertionError(f"orientation {orientation} in a PDF: {forms}")
        for word in formats & {"docx", "odt"}:
            with zipfile.ZipFile(folder / f"turned.{word}") as package:
                names = [name for name in package.namelist() if name.endswith(".jpg")]
                if len(names) != 1 or jpeg_facts(package.read(names[0])) != (48, 32, False):
                    raise AssertionError(f"orientation {orientation} in a {word}: {names}")
        if "pptx" in formats:
            with zipfile.ZipFile(folder / "turned.pptx") as package:
                slide = package.read("ppt/slides/slide1.xml").decode()
                if "<a:xfrm" + frames[orientation] + ">" not in slide or package.read("ppt/media/image1.jpg") != photo:
                    raise AssertionError(f"orientation {orientation} in a PPTX: {re.findall('<a:xfrm[^>]*>', slide)}")
        if "html" in formats and b"/9j/" not in (folder / "turned.html").read_bytes():
            raise AssertionError("a photo in an HTML page")
        if "png" in formats:
            run(binary, "--export", str(folder / "upright.md"), str(folder / "upright.png"), "--no-image-cache", "--dpi=96")
            pages = [read_png(folder / name) for name in ("turned.png", "upright.png")]
            far = [abs(a - b) for one, other in zip(pages[0][4], pages[1][4]) for a, b in zip(one, other)]
            if pages[0][:3] != pages[1][:3] or max(far) > 8:
                raise AssertionError(f"orientation {orientation} on a PNG page: {max(far)} of 255 from the upright picture")

    # An album turned on the helper threads is the one that a single CPU turns.
    if hasattr(os, "sched_setaffinity"):
        album = folder / "album.md"
        for number in range(12):
            width, height = (320 + 8 * number, 240 + 4 * (number % 2))
            values = [[30 + (x * 7 + y * number) % 190 for x in range((width + 7) // 8)] for y in range((height + 7) // 8)]
            (folder / f"p{number}.jpg").write_bytes(photo_file(values, width, height, (6, 8, 3)[number % 3]) + bytes(2000))
        album.write_text("\n\n".join(f"![P](p{number}.jpg)" for number in range(12)) + "\n", encoding="utf-8")
        for word in sorted(formats & {"docx", "odt"}):
            cpu = min(os.sched_getaffinity(0))
            for name, affinity in (("one", {cpu}), ("all", os.sched_getaffinity(0))):
                done = subprocess.run([str(binary), "--export", str(album), str(folder / f"{name}.{word}"), "--no-image-cache"], check=True, timeout=60,
                                      capture_output=True, preexec_fn=lambda cpus=affinity: os.sched_setaffinity(0, cpus))
                if b"Warning" in done.stderr:
                    raise AssertionError(f"an album as {word}: {done.stderr!r}")
            if (folder / f"one.{word}").read_bytes() != (folder / f"all.{word}").read_bytes():
                raise AssertionError(f"photos turned on helper threads make another {word}")

    # No whole blocks along its edges: encoded again, turned.
    (folder / "edges.jpg").write_bytes(photo_file(file_of(upright, 6), 28, 44, 6))
    # 1,600 x 1,200 pixels, shown over the page, 200 pixels and half the text wide; phones append more to a photo.
    large = [[40 + (x * 7 + y * 13) % 170 for x in range(200)] for y in range(150)]
    (folder / "large.jpg").write_bytes(photo_file(large, 1600, 1200) + bytes(200000))
    (folder / "turned.jpg").write_bytes(photo_file(file_of(large, 6), 1200, 1600, 6) + bytes(200000))
    (folder / "upright.png").write_bytes(png_file(1200, 900, 0, [bytes([0]) + bytes(1200)] * 900, b""))
    note = folder / "large.md"
    note.write_text("# Photos\n\n![One](large.jpg)\n\n<img src=\"large.jpg\" width=\"200\">\n\nText.\n\n<img src=\"turned.jpg\" width=\"50%\">\n\n"
                    "![Edges](edges.jpg)\n\n![A PNG](upright.png)\n", encoding="utf-8")
    expected = {(1015, 761, False), (313, 235, False), (508, 381, False)}
    for word in sorted(formats - {"png"}):
        full, small = folder / f"full.{word}", folder / f"small.{word}"
        run(binary, "--export", str(note), str(full), "--no-image-cache", "--page-size=a4")
        run(binary, "--export", str(note), str(small), "--no-image-cache", "--page-size=a4", "--image-dpi")
        if word == "html":
            photos = [base64.b64decode(data) for data in re.findall(r"data:image/jpeg;base64,([^\"]*)", small.read_text(encoding="utf-8"))]
        elif word == "pdf":
            photos = [body for dictionary, body in pdf_streams(small.read_bytes()) if b"/DCTDecode" in dictionary]
        else:
            with zipfile.ZipFile(small) as package:
                photos = [package.read(name) for name in package.namelist() if name.endswith(".jpg")]
        facts = {jpeg_facts(photo) for photo in photos}
        wanted = expected
        if word in ("html", "epub"):   # text to 46 em; half of it
            wanted = {(1150, 863, False), (313, 235, False), (575, 432, False)}
        if word == "pptx":             # on a slide 720 x 540 points: 1,500 pixels are no reason, and a file that is whole serves its other places
            wanted = {(1600, 1200, False), (1000, 750, False)}
        if not wanted <= facts or len(photos) != len(wanted) + 1 or small.stat().st_size >= full.stat().st_size:
            raise AssertionError(f"photos at 150 pixels an inch as {word}: {facts}, {full.stat().st_size} to {small.stat().st_size} bytes")
        if word == "pdf":
            # What the pages paint is the same, but for the numbers of the images.
            pages = [[re.sub(rb"/Im\d+", b"/Im", body) for dictionary, body in pdf_streams(path.read_bytes())
                      if b"/Type" not in dictionary] for path in (full, small)]
            if pages[0] != pages[1] or not pages[0]:
                raise AssertionError("--image-dpi moved something on a page")
    if "pdf" in formats:
        # The photos inside of an SVG are the SVG's: neither turned nor reduced.
        inside = base64.b64encode((folder / "turned.jpg").read_bytes()).decode()
        (folder / "inside.svg").write_text('<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="90" height="120">'
                                           f'<image width="90" height="120" xlink:href="data:image/jpeg;base64,{inside}"/></svg>', encoding="utf-8")
        (folder / "inside.md").write_text("![An SVG](inside.svg)\n", encoding="utf-8")
        for name, options in (("plain", []), ("reduced", ["--image-dpi=96"])):
            run(binary, "--export", str(folder / "inside.md"), str(folder / f"{name}.pdf"), "--no-image-cache", *options)
        data = (folder / "plain.pdf").read_bytes()
        if (folder / "reduced.pdf").read_bytes() != data or (folder / "turned.jpg").read_bytes() not in data or b"0 -1 1 0 0 1 cm" in data:
            raise AssertionError("a photo inside of an SVG was turned or reduced")
    word = sorted(formats)[0]
    for wrong in ("--image-dpi=95", "--image-dpi=601", "--image-dpi=", "--image-dpi=1x"):
        if b"--image-dpi must be 96 to 600, or stand alone for 150" not in run(binary, "--export", str(note), str(folder / f"x.{word}"), wrong, expect=2).stdout:
            raise AssertionError(f"{wrong} was not refused")
    if b"unrecognized export option" not in run(binary, "--export", str(note), str(folder / f"x.{word}"), "--image-dpis", expect=2).stdout:
        raise AssertionError("--image-dpis was not refused")
    if sys.platform == "linux" and word != "png":
        # The image cache: what a process takes from there is what it would make, whichever format made it. One photo is so
        # coarse that at the size it needs it would be a larger file: it stays whole, in every format and every order.
        (folder / "coarse.jpg").write_bytes(photo_file(file_of(large, 6), 1200, 1600, 6))
        coarse = folder / "coarse.md"
        coarse.write_text("![Coarse](coarse.jpg)\n\n![One](large.jpg)\n\n<img src=\"large.jpg\" width=\"200\">\n\n![A PNG](upright.png)\n\n"
                          "<img src=\"upright.png\" width=\"300\">\n", encoding="utf-8")
        words = sorted(formats - {"png"})
        alone = {}
        for name in words:
            for options in ((), ("--image-dpi",)):
                run(binary, "--export", str(coarse), str(folder / f"alone.{name}"), "--no-image-cache", *options)
                alone[name, options] = (folder / f"alone.{name}").read_bytes()
            if len(alone[name, ("--image-dpi",)]) > len(alone[name, ()]) or (name == "pdf" and alone[name, ("--image-dpi",)] == alone[name, ()]):
                raise AssertionError(f"--image-dpi made a larger {name}")
        for order in (words, words[::-1], words):
            environment = {**os.environ, "XDG_CACHE_HOME": str(folder / f"cache-{order[0]}")}
            for name in order:
                for options in (("--image-dpi",), ()):
                    subprocess.run([str(binary), "--export", str(coarse), str(folder / f"kept.{name}"), *options], check=True, capture_output=True,
                                   timeout=60, env=environment)
                    if (folder / f"kept.{name}").read_bytes() != alone[name, options]:
                        raise AssertionError(f"a {name} with {options} is another with the photos that exports before it kept")


def verify_pictures_written(binary: Path, root: Path, formats: set[str]) -> None:
    """Large images are read as the output is written. The file is byte for byte what standard output gets, for which
    they are read first: beside each other, over a longer file, from a batch, through a pipe, and as an output that is
    one of the images. A full disk and an output that may not be written end as with any document."""
    if sys.platform == "linux":
        import resource
    folder = root / "pictures written"
    folder.mkdir()
    for name, size, before in (("small.jpg", 20000, 0), ("one.jpg", 50000, 1000), ("exif.jpg", 200000, 30000),
                               ("profile.jpg", 300000, 90000)):
        (folder / name).write_bytes(jpeg_file(size, before))
    (folder / "cut.jpg").write_bytes(jpeg_file(100000, 70000)[:65000])   # no frame header: its alt text
    note = folder / "note.md"
    note.write_text("# Pictures\n\n" + "\n\n".join(f"Text.\n\n![A picture]({name})" for name in (
        "one.jpg", "small.jpg", "exif.jpg", "./exif.jpg", "cut.jpg", "profile.jpg", "missing.jpg")) + "\n\nEnd.\n", encoding="utf-8")
    for word in sorted(formats - {"png"}):
        piped = subprocess.run([str(binary), "--export", str(note), "-", f"--format={word}"], capture_output=True, check=False, timeout=60)
        if piped.returncode != 0 or len(piped.stdout) < 500000:
            raise AssertionError(f"pictures as {word} on standard output: {piped.returncode} {len(piped.stdout)} {piped.stderr!r}")
        output = folder / f"note.{word}"
        output.write_bytes(b"x" * 2000000)
        run(binary, "--export", str(note), str(output))
        if output.read_bytes() != piped.stdout:
            raise AssertionError(f"pictures read as the {word} is written gave other bytes")
        for options in (["--compress"], ["--pdfa"], ["--embed-source"], ["--toc", "--page-numbers"]) if word == "pdf" else ():
            expected = subprocess.run([str(binary), "--export", str(note), "-", *options], capture_output=True, check=True, timeout=60)
            run(binary, "--export", str(note), str(output), *options)
            if output.read_bytes() != expected.stdout:
                raise AssertionError(f"pictures read as a PDF is written with {options} gave other bytes")
        run(binary, "--export", str(note), str(output))
        batch = folder / "batch"
        batch.mkdir(exist_ok=True)
        for copy in range(6):
            (batch / f"{copy}.md").write_text(note.read_text(encoding="utf-8").replace("](", "](../"), encoding="utf-8")
        run(binary, "--batch", str(batch), str(folder / "made"), f"--format={word}", "--workers=3", "--allow-unsafe-local-images")
        made = {path.read_bytes() for path in (folder / "made").glob(f"*.{word}")}
        if len(made) != 1 or len(next(iter(made))) < 500000:
            raise AssertionError(f"a batch of documents with pictures as {word} made {len(made)} different files")
        if sys.platform != "linux":
            continue
        # A name that is an image's too: the image is what it was when it was read.
        shown = folder / f"itself.{word}"
        shown.write_bytes(jpeg_file(100000, 0))
        own = folder / "own.md"
        own.write_text(f"![Itself](itself.{word})\n", encoding="utf-8")
        expected = subprocess.run([str(binary), "--export", str(own), "-", f"--format={word}"], capture_output=True, check=True, timeout=60)
        run(binary, "--export", str(own), str(shown))
        if shown.read_bytes() != expected.stdout or len(expected.stdout) < 100000:
            raise AssertionError(f"a {word} written over its own picture")
        if word != "pptx":
            stdout = folder / f"stdout.{word}"
            stdout.symlink_to("/proc/self/fd/1")
            expected = subprocess.run([str(binary), "--book", str(note), str(own), str(stdout)], capture_output=True, check=True, timeout=60)
            run(binary, "--book", str(note), str(own), str(folder / f"book.{word}"))
            if (folder / f"book.{word}").read_bytes() != expected.stdout or len(expected.stdout) < 500000:
                raise AssertionError(f"a book with pictures as {word}")
        if word == "html":
            # A site stores the images as they are.
            run(binary, "--book", str(note), str(own), str(folder / "site"), "--format=html")
            images = {path.read_bytes() for path in (folder / "site" / "img").iterdir()}
            if images != {(folder / name).read_bytes() for name in ("small.jpg", "one.jpg", "exif.jpg", "profile.jpg", "cut.jpg")}:
                raise AssertionError("a site's images are not the files the notes show")
        fifo = folder / f"pipe.{word}"
        os.mkfifo(fifo)
        with open(folder / "read", "wb") as copy:
            reader = subprocess.Popen(["cat", str(fifo)], stdout=copy)
        run(binary, "--export", str(note), str(fifo))
        reader.wait(timeout=60)
        if (folder / "read").read_bytes() != piped.stdout:
            raise AssertionError(f"a {word} with pictures through a named pipe")
        full = folder / f"full.{word}"
        full.symlink_to("/dev/full")
        refused = run(binary, "--export", str(note), str(full), expect=12)
        if b"No space left on device" not in refused.stdout:
            raise AssertionError(f"a full disk said {refused.stdout!r}")
        # In the middle of a picture: 100 KB fit. Python ignores SIGXFSZ, and so then does the export.
        refused = subprocess.run([str(binary), "--export", str(note), str(folder / f"cut.{word}")], capture_output=True, check=False,
                                 timeout=60, restore_signals=False,
                                 preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_FSIZE, (100000, 100000)))
        if refused.returncode != 12 or b"File too large" not in refused.stderr:
            raise AssertionError(f"a disk that fills up said {refused.returncode} {refused.stderr!r}")
        with open("/dev/full", "wb") as disk:
            refused = subprocess.run([str(binary), "--export", str(note), "-", f"--format={word}"], stdout=disk, stderr=subprocess.PIPE,
                                     check=False, timeout=60)
        if refused.returncode != 12 or b"No space left on device" not in refused.stderr:
            raise AssertionError(f"a full disk behind standard output: {refused.returncode} {refused.stderr!r}")
        if os.geteuid() != 0:
            before = output.read_bytes()
            output.chmod(0o444)
            refused = run(binary, "--export", str(note), str(output), expect=12)
            if b"Permission denied" not in refused.stdout or output.read_bytes() != before:
                raise AssertionError(f"an output that may not be written said {refused.stdout!r}")


def verify_pdf_pages(binary: Path, root: Path, formats: set[str]) -> None:
    """Pages of a PDF file as images. In a PDF their painting is copied, not their scripts, actions, data in other files or
    ways back into the document; a page that is not there, and with --pdfa one of a file that is no PDF/A, is alt text with
    a warning. In every other format all of them are."""
    folder = root / "pdf-pages"
    folder.mkdir()
    painted = b"BT /A 20 Tf 20 40 Td (painted text) Tj ET"
    objects = [
        b"<</Type/Catalog/Pages 2 0 R/OpenAction 9 0 R/Names<</JavaScript<</Names[(a) 9 0 R]>>>>>>",
        b"<</Type/Pages/Kids[3 0 R 3 0 R 3 0 R]/Count 3>>",
        b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/AA<</O 9 0 R>>/Annots[8 0 R]/Contents 4 0 R/Resources"
        b"<</Font<</A 5 0 R>>/XObject<</X 6 0 R/Y 7 0 R/P 3 0 R>>/ExtGState<</G<</Up 9 0 R>>>>>>>>",
        b"<</Length %d>>\nstream\n%s\nendstream" % (len(painted), painted),
        b"<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>",
        b"<</Type/XObject/Subtype/Form/BBox[0 0 9 9]/AA<</O 9 0 R>>/Resources<</XObject<</X 6 0 R>>>>/Length 5>>\n"
        b"stream\n/X Do\nendstream",
        b"<</Type/XObject/Subtype/Image/Width 1/Height 1/F(//evil/share)/Length 0>>\nstream\n\nendstream",
        b"<</Type/Annot/Subtype/Link/Rect[0 0 9 9]/A<</S/Launch/F(cmd.exe)>>>>",
        b"<</Type/Action/S/JavaScript/JS(app.alert\\(1\\))>>",
    ]
    data = b"%PDF-1.7\n"
    table = b"0000000000 65535 f \n"
    for number, body in enumerate(objects, 1):
        table += b"%010d 00000 n \n" % len(data)
        data += b"%d 0 obj\n%s\nendobj\n" % (number, body)
    data += b"xref\n0 10\n" + table + b"trailer\n<</Size 10/Root 1 0 R>>\nstartxref\n%d\n%%%%EOF\n" % len(data)
    (folder / "annex.pdf").write_bytes(data)
    document = folder / "doc.md"
    document.write_text("# Annexes\n\n![first](annex.pdf)\n\n![third](annex.pdf#page=3)\n\n![both](annex.pdf#pages=2-3)\n\n"
                        "![gone](annex.pdf#page=4)\n", encoding="utf-8")

    def export(output: Path, failed: int, *flags: str) -> None:
        done = subprocess.run([str(binary), "--export", str(document), str(output), *flags], capture_output=True, check=False,
                              timeout=60)
        if done.returncode != 0 or b"%d image(s) could not be shown" % failed not in done.stderr or b"a PDF only" not in done.stderr:
            raise AssertionError(f"pages of a PDF file in {output.name} {flags}: {done!r}")

    for word in sorted(formats - {"pdf"}):
        export(folder / f"out.{word}", 4)
    if "pdf" not in formats:
        return
    export(folder / "out.pdf", 1)
    pdf = (folder / "out.pdf").read_bytes()
    # Three images of the one file: page 1, page 3 (twice, the same image) and page 2.
    if pdf.count(b"(painted text)") != 3 or pdf.count(b"/Subtype /Form") != 4:
        raise AssertionError("the pages of a PDF file were not copied")
    for word in (b"JavaScript", b"app.alert", b"Launch", b"cmd.exe", b"evil", b"/AA"):
        if word in pdf:
            raise AssertionError(f"{word!r} of a copied page reached the output")
    for flag in ("--pdfa", "--pdfua"):
        export(folder / "archive.pdf", 4, flag)
        if b"painted text" in (folder / "archive.pdf").read_bytes():
            raise AssertionError(f"{flag} took a page of a file that is no PDF/A")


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
        (["--export", str(note), "{}", "--pdfua=2", "--image-dpi=220"],
         ["--image-dpi", "220", "--pdfua", "2", "--export", str(note), "{}"]),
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
    if os.name == "posix":
        source = folder / "linked.md"
        source.write_text("# Linked\n", encoding="utf-8")
        for link, make in (("symbolic.pdf", os.symlink), ("hard.pdf", os.link)):
            make(source, folder / link)
            linked = run(binary, "--export", str(source), str(folder / link), expect=2)
            if b"would replace the input" not in linked.stdout or source.read_text(encoding="utf-8") != "# Linked\n":
                raise AssertionError(f"an output that is the input through a {link} was not refused")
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


# Every output format: its --format word and its name in messages.
FORMATS = {"pdf": "PDF", "epub": "EPUB", "docx": "DOCX", "pptx": "PPTX", "odt": "ODT", "html": "HTML", "png": "PNG"}


def verify_format_options(binary: Path, root: Path, formats: set[str]) -> None:
    """A format the build lacks is refused by its extension (.htm is .html), a --format word that is
    none with the list of all; --slides stands for pages only: no book, no format that lays out
    none, no PDF/UA; --dpi is 36 to 600. Each is exit 2 and writes nothing."""
    folder = root / "format options"
    folder.mkdir()
    note = folder / "note.md"
    note.write_text("# Note\n", encoding="utf-8")
    first = next(word for word in FORMATS if word in formats)
    out = str(folder / f"out.{first}")
    cases = [
        (["--export", str(note), str(folder / f"no.{word}")], f"this build has no {name} output")
        for word, name in FORMATS.items() if word not in formats
    ]
    if "html" not in formats:
        cases.append((["--export", str(note), str(folder / "no.HTM")], "this build has no HTML output"))
    cases += [
        (["--export", str(note), "--format=rtf"], "--format must be pdf, epub, docx, pptx, odt, html or png"),
        (["--export", str(note), out, "--dpi=35"], "--dpi must be 36 to 600"),
        (["--export", str(note), out, "--dpi", "601"], "--dpi must be 36 to 600"),
        (["--export", str(note), out, "--dpi=1x"], "--dpi must be 36 to 600"),
        (["--export", str(note), out, "--slides=keynote"], "--slides must be marp or slidev"),
        (["--book", str(note), str(note), out, "--slides"], "--slides takes one file, not a book."),
        (["--export", str(note), out, "--slides", "--follow-links"], "--slides takes one file, not a book."),
        (["--book", str(note), "--format=html"], "--book requires <SUMMARY.md"),
        (["--book", str(note), str(folder / "site")], "--book requires <SUMMARY.md"),
        (["--book", str(note), "", "--format=html"], "--book requires <SUMMARY.md"),
        (["--book", str(note), "-", "--format=html"], "--book requires <SUMMARY.md"),
    ]
    for word in {"epub", "docx", "odt", "html"} & formats:
        cases.append((["--export", str(note), str(folder / f"deck.{word}"), "--slides"], "--slides is for PDF, PPTX and PNG output."))
    if "pdf" in formats:
        cases.append((["--export", str(note), str(folder / "deck.pdf"), "--slides=slidev", "--pdfua"], "--pdfua cannot tag slides."))
    for args, needle in cases:
        refused = run(binary, *args, expect=2)
        if needle.encode() not in refused.stdout:
            raise AssertionError(f"{args}: expected {needle!r}, got {refused.stdout!r}")
    if [path.name for path in folder.iterdir()] != ["note.md"]:
        raise AssertionError(f"a refused export wrote a file: {sorted(path.name for path in folder.iterdir())}")


def verify_slides(binary: Path, root: Path) -> None:
    """A deck as a PDF: `marp: true` is enough, --slides reads Slidev's, --no-slides gives pages, in an
    export, a batch and from standard input."""
    folder = root / "slides"
    folder.mkdir()
    marp = "---\nmarp: true\npaginate: true\n---\n\n# One\n\n---\n\n<!-- _class: invert -->\n\n# Two\n\n<!-- a note -->\n"
    (folder / "marp.md").write_text(marp, encoding="utf-8")
    (folder / "slidev.md").write_text("---\nlayout: center\n---\n\n# One\n\n---\nlayout: two-cols\n---\n\nleft\n\n::right::\n\nright\n\n---\n\nthree\n", encoding="utf-8")
    slide = b"/MediaBox [0 0 960 540]"

    def pages(path: Path) -> tuple[int, int]:
        data = require_pdf(path)
        return data.count(b"/Type /Page /"), data.count(slide)

    def expect(path: Path, count: int, slides: int) -> None:
        if pages(path) != (count, slides):
            raise AssertionError(f"{path}: (pages, slides) {pages(path)}, not {(count, slides)}")

    run(binary, "--export", str(folder / "marp.md"), str(folder / "marp.pdf"))
    expect(folder / "marp.pdf", 2, 2)
    run(binary, "--export", str(folder / "marp.md"), str(folder / "pages.pdf"), "--no-slides")
    expect(folder / "pages.pdf", 1, 0)
    # Pages of a Slidev deck: what makes slides of it is said, for no other document and no choice made.
    hint = b"looks like a Slidev deck; --slides makes slides of it"
    said = run(binary, "--export", str(folder / "slidev.md"), str(folder / "hinted.pdf"))
    if hint not in said.stdout:
        raise AssertionError(f"no hint for a Slidev deck: {said.stdout!r}")
    (folder / "about.md").write_text("# On decks\n\n```md\n---\nlayout: center\n---\n\n::right::\n```\n\n---\n\nlayout: none\n", encoding="utf-8")
    for name, options in (("slidev.md", ["--slides"]), ("slidev.md", ["--no-slides"]), ("about.md", []), ("marp.md", [])):
        said = run(binary, "--export", str(folder / name), str(folder / "quiet.pdf"), *options)
        if hint in said.stdout:
            raise AssertionError(f"a hint for {name} {options}: {said.stdout!r}")
    run(binary, "--export", str(folder / "slidev.md"), str(folder / "slidev.pdf"), "--slides")
    expect(folder / "slidev.pdf", 3, 3)
    run(binary, "--export", str(folder / "slidev.md"), str(folder / "forced.pdf"), "--slides=marp")
    expect(folder / "forced.pdf", 3, 3)
    run(binary, "--stdin", str(folder / "stdin.pdf"), stdin=marp)
    expect(folder / "stdin.pdf", 2, 2)
    run(binary, "--batch", str(folder), str(folder / "batch"))
    expect(folder / "batch" / "marp.pdf", 2, 2)
    expect(folder / "batch" / "slidev.pdf", 1, 0)
    if b"/BaseFont" not in require_pdf(folder / "marp.pdf") or b"a note" in require_pdf(folder / "marp.pdf"):
        raise AssertionError("a presenter's note is shown on a slide")


def verify_crossref(binary: Path, root: Path, formats: set[str]) -> None:
    """Named figures, tables and others numbered and referred to: warnings that name the name, a link to a place
    that is there in each format the build has, a book's links from file to file, slides."""
    folder = root / "crossref"
    (folder / "book" / "more parts").mkdir(parents=True)
    (folder / "a.png").write_bytes(png_file(2, 2, 2, [bytes(6)] * 2, b""))
    first = ("# One {#sec:one}\n\nshow $x$, @eq:e holds, $A$. See [@fig:b; @fig:a], @tbl:t, `@fig:a` and \\@fig:a.\n\n"
             "![The *first*](a.png){.wide #fig:a width=50%}\n\n$$ y $$ {#eq:e}\n\n| a |\n|---|\n| 1 |\n\n: Cells {#tbl:t}\n\n")
    second = "# Two\n\n![Second](a.png){#fig:b}\n\nAs @fig:a and @eq:e.\n"
    (folder / "doc.md").write_text(first + second, encoding="utf-8")
    (folder / "bad.md").write_text(first + second + "\n![Again](a.png){#fig:a}\n\n[@fig:a; @fig:none]\n", encoding="utf-8")
    word = "html" if "html" in formats else sorted(formats)[0]
    said = run(binary, "--export", str(folder / "bad.md"), str(folder / ("bad." + word)), f"--format={word}").stdout
    if b'nothing is named "fig:none"; the references stay' not in said or b'named more than once: "fig:a"; references go' not in said:
        raise AssertionError(f"no warning of an unknown and a repeated name: {said!r}")
    for kind in sorted(formats):
        out = folder / f"doc.{kind}"
        said = run(binary, "--export", str(folder / "doc.md"), str(out), f"--format={kind}", "--no-image-cache").stdout
        if b"named" in said:
            raise AssertionError(f"a warning without a cause: {said!r}")
        if kind == "html":
            page = check_html(out, first + second)
            text = " ".join("".join(page.text).replace("\u00a0", " ").split())
            for shown in ("eq. 1 holds", "See figs. 1, 2, tbl. 1, @fig:a and @fig:a.", "Figure 1: The first", "Table 1: Cells", "Figure 2: Second"):
                if shown not in text:
                    raise AssertionError(f"{shown!r} is not in {text!r}")
            if page.links.count("#fig:a") != 2 or page.links.count("#eq:e") != 2:
                raise AssertionError(f"references without links: {page.links}")
        elif kind == "docx":
            body = check_docx(out)["word/document.xml"].decode("utf-8")
            links, marks = (set(re.findall(pattern, body)) for pattern in (r'w:hyperlink w:anchor="([^"]+)"', r'<w:bookmarkStart [^>]*w:name="([^"]+)"'))
            if len(links) != 4 or not links <= marks:
                raise AssertionError(f"DOCX references to {links}, bookmarks {marks}")
            check_docx_tools(out)
        elif kind == "odt":
            check_odt(out)
        elif kind == "epub":
            check_epub(out)
        elif kind == "pptx":
            check_docx(out, "ppt/presentation.xml")
    # A note put into another: its figure is found in the note's folder and counted, though the other names nothing.
    (folder / "vault" / "sub").mkdir(parents=True)
    (folder / "vault" / "sub" / "pic.png").write_bytes(png_file(2, 2, 2, [bytes(6)] * 2, b""))
    (folder / "vault" / "sub" / "note.md").write_text("![Cap](pic.png){#fig:x}\n", encoding="utf-8")
    (folder / "vault" / "main.md").write_text("See @fig:x.\n\n![[sub/note]]\n", encoding="utf-8")
    for kind in sorted(formats - {"pptx"}):
        out = folder / f"vault.{kind}"
        said = run(binary, "--export", str(folder / "vault" / "main.md"), str(out), f"--format={kind}", "--dialect=obsidian", "--no-image-cache").stdout
        if b"Warning" in said or (kind == "html" and "Figure 1: Cap" not in out.read_text(encoding="utf-8").replace("\u00a0", " ")):
            raise AssertionError(f"the figure of a note in a note, as {kind}: {said!r}")
    if "pptx" in formats:
        (folder / "toc.md").write_text("---\nlayout: cover\n---\n\n# One {#sec:one}\n\n<Toc />\n\n---\n\n# Two\n\n$$\na\n+ b\n$$ {#eq:s}\n\n@eq:s\n", encoding="utf-8")
        run(binary, "--export", str(folder / "toc.md"), str(folder / "toc.pptx"), "--no-image-cache")
        slides = b"".join(body for name, body in check_docx(folder / "toc.pptx", "ppt/presentation.xml").items() if name.startswith("ppt/slides/slide"))
        if b"{#" in slides or "eq.\u00a01".encode() not in slides:
            raise AssertionError("a name stands on a slide, or a formula of several lines has none")
    (folder / "book" / "one.md").write_text(first.replace("a.png", "../a.png"), encoding="utf-8")
    (folder / "book" / "more parts" / "two (2).md").write_text(second.replace("a.png", "../../a.png"), encoding="utf-8")
    files = [str(folder / "book" / "one.md"), str(folder / "book" / "more parts" / "two (2).md")]
    if "pdf" in formats:
        for name in ("doc.md", "deck.md"):
            (folder / "deck.md").write_text("---\nmarp: true\n---\n\n" + first + "---\n\n" + second, encoding="utf-8")
            run(binary, "--export", str(folder / name), str(folder / "links.pdf"))
            if require_pdf(folder / "links.pdf").count(b"/Subtype /Link") != 6:
                raise AssertionError(f"{name} as a PDF has not its six links")
        # A page of a PDF file as a figure.
        (folder / "plot.md").write_text("one\n\n\\pagebreak\n\nsecond page\n", encoding="utf-8")
        run(binary, "--export", str(folder / "plot.md"), str(folder / "plot.pdf"))
        (folder / "page.md").write_text("@fig:p\n\n![Plot](plot.pdf#page=2){#fig:p width=60%}\n", encoding="utf-8")
        said = run(binary, "--export", str(folder / "page.md"), str(folder / "page.pdf")).stdout
        data = require_pdf(folder / "page.pdf", b"/Subtype /Form", b"second page")
        if b"Warning" in said or data.count(b"/Subtype /Link") != 1 or data.find(b"Plot") < 0:
            raise AssertionError(f"a page of a PDF file as a figure: {said!r}")
        # Several pages: in a note put into another, found in its folder; and never apart from the heading before them.
        (folder / "vault" / "sub" / "plot.pdf").write_bytes((folder / "plot.pdf").read_bytes())
        (folder / "vault" / "sub" / "pages.md").write_text("![Pages](plot.pdf#pages=1-2){#fig:p}\n", encoding="utf-8")
        (folder / "vault" / "pages.md").write_text("![[sub/pages]]\n", encoding="utf-8")
        said = run(binary, "--export", str(folder / "vault" / "pages.md"), str(folder / "pages.pdf"), "--dialect=obsidian").stdout
        if b"Warning" in said or require_pdf(folder / "pages.pdf").count(b"/Subtype /Form") != 2:
            raise AssertionError(f"pages of a PDF file in a note in a note: {said!r}")
        for width in ("", "{#fig:p width=30%}"):
            for lines in range(20, 50, 3):
                (folder / "pages.md").write_text("line<br>" * lines + f"\n\n## Annexword\n\n![A](plot.pdf#pages=1-2){width}\n", encoding="utf-8")
                run(binary, "--export", str(folder / "pages.md"), str(folder / "pages.pdf"))
                data = require_pdf(folder / "pages.pdf")
                heading = data.index(b"Annexword")
                if b" Do" not in data[heading:data.index(b"endstream", heading)]:
                    raise AssertionError(f"a heading alone before pages of a PDF file, after {lines} lines")
        run(binary, "--book", *files, str(folder / "book.pdf"))
        if require_pdf(folder / "book.pdf").count(b"/Subtype /Link") != 6:
            raise AssertionError("the book's PDF has not its six links")
    if "html" in formats:
        run(binary, "--book", *files, str(folder / "site"), "--format=html")
        pages = check_site(folder / "site")
        across = [link for name, page in pages.items() if name != "index.html" for link in page.links if re.search(r"\.html#(fig|eq):", link)]
        if len(across) != 3:
            raise AssertionError(f"the site's links from page to page: {across}")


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
    # Text from the right, whose directions a style sheet must not give; a table wider than its page; a picture among text.
    other = folder / "other.md"
    other.write_text("# \u05e9\u05dc\u05d5\u05dd `x`\n\n> \u05e6\u05d9\u05d8\u05d5\u05d8\n\nEnglish `--with=an-option and/a/long/path`\n\n- "
        "![dot](dot.png) \u05d0\n\n```\ncode\n```\n\n" + ("|extraordinary" * 9 + "|\n") + "|---" * 9 + "|\n" + "|\u05d0" * 9 + "|\n", encoding="utf-8")
    shutil.copy(tester.parent / "docs" / "assets" / "branding" / "rayomd.png", folder / "dot.png")
    run(binary, "--export", str(other), str(folder / "other.epub"), "--no-image-cache")
    check_epub(folder / "other.epub")
    jar = os.environ.get("EPUBCHECK_JAR")
    for checked_epub in (out, folder / "other.epub") if jar else ():
        checked = subprocess.run(["java", "-jar", jar, str(checked_epub)], capture_output=True, check=False, timeout=300)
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


def check_docx(path: Path, main: str = "word/document.xml") -> dict[str, bytes]:
    """A DOCX as Word takes it (a PPTX as PowerPoint does, `main` its presentation):
    [Content_Types].xml first, every XML part well formed, every part of a content type, every
    internal relationship's target there. Its parts by name."""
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
    if main not in entries:
        raise AssertionError(f"{path}: no {main}")
    return entries


def check_docx_tools(path: Path) -> bytes:
    """The DOCX or PPTX through the Open XML SDK's validator (DOCX_VALIDATOR, a command line that
    takes the files: tests/docx_validator) and LibreOffice (SOFFICE, which must make a PDF of it:
    that PDF's text, from pdftotext where there is one, else nothing)."""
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
        if shutil.which("pdftotext"):
            return subprocess.run(["pdftotext", str(made), "-"], capture_output=True, check=True, timeout=60).stdout
    return b""


def verify_pptx(binary: Path, root: Path) -> None:
    """PPTX output: both sample decks and tester.md as presentations the Open XML SDK and LibreOffice
    take, a slide a slide with its title; a deck without --slides, the same bytes twice, standard
    input, batches that skip PPTXs that are up to date; --serve --json and --bench take --format=pptx."""
    folder = root / "pptx"
    folder.mkdir()
    source = Path(__file__).resolve().parents[1]
    main = "ppt/presentation.xml"

    def slides(entries: dict[str, bytes]) -> int:
        return sum(1 for name in entries if name.startswith("ppt/slides/slide"))

    for name, options, count, titles in (
            ("docs/slides_marp.md", [], 10, [b"What a slide holds", b"More than fits", b"Thank you"]),
            ("docs/slides_slidev.md", ["--slides"], 16, [b"Introduction", b"Over both columns", b"An embedded page"]),
            ("tester.md", [], None, [])):
        out = folder / (Path(name).stem + ".pptx")
        run(binary, "--export", str(source / name), str(out), "--no-image-cache", *options)
        entries = check_docx(out, main)
        if count is not None and slides(entries) != count:
            raise AssertionError(f"{name}: {slides(entries)} slides, not {count}")
        text = check_docx_tools(out)
        if text and (text.count(b"\f") != slides(entries) or not all(title in text for title in titles)):
            raise AssertionError(f"LibreOffice's PDF of {out} lacks slides or titles: {text[:400]!r}")
    again = folder / "again.pptx"
    run(binary, "--export", str(source / "docs/slides_marp.md"), str(again), "--no-image-cache")
    if again.read_bytes() != (folder / "slides_marp.pptx").read_bytes():
        raise AssertionError("two exports of one deck gave different PPTXs")

    deck = folder / "deck.md"
    deck.write_text("# One\n\n---\n\n## Two\n\n$$x^2$$\n\n<!-- a note -->\n", encoding="utf-8")
    run(binary, "--export", str(deck), "--format=pptx")
    entries = check_docx(folder / "deck.pptx", main)
    if slides(entries) != 2 or b"a note" not in entries["ppt/notesSlides/notesSlide2.xml"]:
        raise AssertionError("a deck without a front matter: its slides or notes")
    run(binary, "--stdin", str(folder / "stdin.pptx"), stdin="# In\n\nText.\n")
    check_docx(folder / "stdin.pptx", main)
    refused = run(binary, "--book", str(deck), str(deck), str(folder / "book.pptx"), expect=2)
    if b"PPTX is written from one file, not a book." not in refused.stdout or (folder / "book.pptx").exists():
        raise AssertionError(f"a book as a PPTX was not refused: {refused.stdout!r}")
    batch = folder / "batch"
    batch.mkdir()
    (batch / "a.md").write_text("# A\n", encoding="utf-8")
    run(binary, "--batch", str(batch), str(folder / "out"), "--format=pptx")
    check_docx(folder / "out" / "a.pptx", main)
    records = report_records(run(binary, "--batch", str(batch), str(folder / "out"), "--format=pptx", "--skip-unchanged", "--report=-").stdout.decode())
    if [record["status"] for record in records.values()] != ["skipped"]:
        raise AssertionError(f"--skip-unchanged built a PPTX that was up to date: {records}")
    run(binary, "--bench", str(deck), str(folder), "3", "--format=pptx")


def read_png(path: Path) -> tuple[int, int, int, dict[bytes, bytes], list[bytes]]:
    """An 8-bit PNG: its width and height, the bytes a pixel takes, its chunks but the data, each checked
    against its CRC, and its rows, those of a palette as the RGB they stand for."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n" or data[-12:] != png_chunk(b"IEND", b""):
        raise AssertionError(f"{path}: not a whole PNG")
    chunks: dict[bytes, bytes] = {}
    packed = b""
    at = 8
    while at < len(data):
        length, kind = struct.unpack_from(">I4s", data, at)
        body = data[at + 8:at + 8 + length]
        if data[at:at + 12 + length] != png_chunk(kind, body):
            raise AssertionError(f"{path}: a damaged {kind!r} chunk")
        if kind == b"IDAT":
            packed += body
        else:
            chunks[kind] = body
        at += 12 + length
    width, height, depth, color, _, _, interlace = struct.unpack(">IIBBBBB", chunks[b"IHDR"])
    if depth != 8 or interlace != 0:
        raise AssertionError(f"{path}: depth {depth}, interlacing {interlace}")
    bpp = {0: 1, 2: 3, 3: 1, 6: 4}[color]
    stride = width * bpp
    raw = zlib.decompress(packed)
    if len(raw) != (stride + 1) * height:
        raise AssertionError(f"{path}: {len(raw)} bytes of rows")
    low = int.from_bytes(b"\x7f" * stride, "little")
    high = low + int.from_bytes(b"\x01" * stride, "little")
    rows = []
    above = bytes(stride)
    for y in range(height):
        kind, line = raw[y * (stride + 1)], raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)]
        if kind == 2:   # bytes added side by side in one number
            a, b = int.from_bytes(line, "little"), int.from_bytes(above, "little")
            above = (((a & low) + (b & low)) ^ ((a ^ b) & high)).to_bytes(stride, "little")
        elif kind == 0:
            above = line
        else:
            row = bytearray(line)
            for x in range(stride):
                left = row[x - bpp] if x >= bpp else 0
                up = above[x]
                if kind == 1:
                    guess = left
                elif kind == 3:
                    guess = left + up >> 1
                else:
                    corner = above[x - bpp] if x >= bpp else 0
                    to_left, to_up = up - corner, left - corner
                    to_corner = to_left + to_up
                    to_left, to_up, to_corner = abs(to_left), abs(to_up), abs(to_corner)
                    guess = left if to_left <= to_up and to_left <= to_corner else up if to_up <= to_corner else corner
                row[x] = row[x] + guess & 255
            above = bytes(row)
        rows.append(above)
    if color == 3:
        palette = [chunks[b"PLTE"][at:at + 3] for at in range(0, len(chunks[b"PLTE"]), 3)]
        if max(max(row) for row in rows) >= len(palette):
            raise AssertionError(f"{path}: a pixel past its palette of {len(palette)}")
        return width, height, 3, chunks, [b"".join(map(palette.__getitem__, row)) for row in rows]
    return width, height, bpp, chunks, rows


def compare_pages(page: Path, reference: Path) -> tuple[float, float]:
    """How two pictures of one page differ in the means of their 4 x 4 pixel squares: on average, of 255, and
    the share of the squares that differ by more than 48, in percent."""
    means = []
    for path in (page, reference):
        width, height, bpp, _, rows = read_png(path)
        scale = 1 / (16 * bpp)
        means.append((width, height, [
            sum(sum(rows[y + k][x:x + 4 * bpp]) for k in range(4)) * scale
            for y in range(0, height // 4 * 4, 4) for x in range(0, width // 4 * 4 * bpp, 4 * bpp)]))
    if means[0][:2] != means[1][:2]:
        raise AssertionError(f"{page}: {means[0][:2]} pixels, {reference}: {means[1][:2]}")
    differences = [abs(a - b) for a, b in zip(means[0][2], means[1][2])]
    return sum(differences) / len(differences), 100 * sum(difference > 48 for difference in differences) / len(differences)


def compare_with_poppler(binary: Path, folder: Path, source: Path, *options: str) -> None:
    """Every page of `source` as a PNG against pdftocairo's picture of the PDF of the same options."""
    name = source.stem
    run(binary, "--export", str(source), str(folder / f"{name}.pdf"), "--no-image-cache", *options)
    run(binary, "--export", str(source), str(folder / f"{name}.png"), "--no-image-cache", "--dpi=72", *options)
    pages = sorted(folder.glob(f"{name}-*.png"))
    if len(pages) < 2:
        raise AssertionError(f"{source}: {len(pages)} pages")
    for number, page in enumerate(pages, 1):
        width, height = struct.unpack_from(">II", page.read_bytes(), 16)
        reference = folder / f"poppler-{page.stem}"
        subprocess.run(["pdftocairo", "-png", "-singlefile", "-f", str(number), "-l", str(number), "-scale-to-x", str(width),
                        "-scale-to-y", str(height), str(folder / f"{name}.pdf"), str(reference)], check=True, capture_output=True, timeout=60)
        average, far = compare_pages(page, reference.with_name(reference.name + ".png"))
        if average > 3.0 or far > 0.5:
            raise AssertionError(f"{page} differs from poppler's page by {average:.2f} of 255 on average, {far:.2f} % of it by more than 48")


def verify_png(binary: Path, root: Path, formats: set[str]) -> None:
    """PNG output: a page a file with their names, sizes and resolution; every page of tester.md and of a deck
    against poppler's of their PDFs, where pdftocairo is installed; the same files on one CPU as on all;
    standard output takes one page; books, batches that skip pages that are up to date; --serve --json and
    --bench take --format=png."""
    folder = root / "png"
    folder.mkdir()
    source = Path(__file__).resolve().parents[1]
    deck = source / "docs" / "slides_marp.md"
    run(binary, "--export", str(deck), str(folder / "deck.png"), "--no-image-cache")
    slides = sorted(folder.glob("deck*.png"))
    if [path.name for path in slides] != [f"deck-{number:03}.png" for number in range(1, 11)]:
        raise AssertionError(f"a deck of ten slides: {[path.name for path in slides]}")
    width, height, _, chunks, _ = read_png(slides[0])
    if (width, height) != (1920, 1080) or chunks[b"pHYs"] != struct.pack(">IIB", 5669, 5669, 1):
        raise AssertionError(f"a slide of {width} x {height} pixels, {chunks}")
    if hasattr(os, "sched_setaffinity"):
        cpu = min(os.sched_getaffinity(0))
        alone = folder / "alone"
        alone.mkdir()
        subprocess.run([str(binary), "--export", str(deck), str(alone / "deck.png"), "--no-image-cache"], check=True, timeout=60,
                       capture_output=True, preexec_fn=lambda: os.sched_setaffinity(0, {cpu}))
        for path in slides:
            if (alone / path.name).read_bytes() != path.read_bytes():
                raise AssertionError(f"{path.name} differs when one CPU draws it")

    note = folder / "note.md"
    note.write_text("# Note\n\nText $x^2$.\n", encoding="utf-8")
    run(binary, "--export", str(note), "--format=png", "--dpi=96", "--page-size=a5")
    if read_png(folder / "note.png")[:2] != (560, 793) or list(folder.glob("note-*")):
        raise AssertionError("a document of one page: its name or size")
    for wrong in ("--dpi=35", "--dpi=601", "--dpi=x", "--dpi="):
        if b"--dpi must be 36 to 600" not in run(binary, "--export", str(note), str(folder / "x.png"), wrong, expect=2).stdout:
            raise AssertionError(f"{wrong} was not refused")
    piped = subprocess.run([str(binary), "--stdin", "-", "--format=png"], input=b"# In\n", capture_output=True, check=False, timeout=60)
    (folder / "piped.png").write_bytes(piped.stdout)
    if piped.returncode != 0 or read_png(folder / "piped.png")[0] != 1190:
        raise AssertionError(f"--stdin - --format=png did not write the page to standard output: {piped.stderr!r}")
    many = subprocess.run([str(binary), "--stdin", "-", "--format=png"], input=b"---\nmarp: true\n---\n# 1\n\n---\n\n# 2\n",
                          capture_output=True, check=False, timeout=60)
    if many.returncode != 2 or many.stdout or b"2 pages do not fit standard output: name an output file." not in many.stderr:
        raise AssertionError(f"two pages to standard output: {many.returncode}, {many.stderr!r}")
    run(binary, "--book", str(note), str(note), str(folder / "book.png"))
    if [path.name for path in sorted(folder.glob("book*.png"))] != ["book-001.png", "book-002.png"]:
        raise AssertionError("a book of two files as PNG pages")

    batch = folder / "batch"
    batch.mkdir()
    shutil.copyfile(note, batch / "a.md")
    (batch / "b.md").write_text("---\nmarp: true\n---\n# 1\n\n---\n\n# 2\n", encoding="utf-8")
    command = ["--batch", str(batch), str(folder / "out"), "--format=png", "--report=-"]
    records = report_records(run(binary, *command).stdout.decode())
    if records["b.md"]["pages"] != 2 or not records["b.md"]["output"].endswith("b-001.png") or not records["a.md"]["output"].endswith("a.png"):
        raise AssertionError(f"a batch's report of PNG pages: {records}")
    if records["b.md"]["bytes"] != sum(path.stat().st_size for path in (folder / "out").glob("b-*.png")):
        raise AssertionError(f"a batch's report counts other bytes than its pages have: {records}")
    records = report_records(run(binary, *command, "--skip-unchanged").stdout.decode())
    if {record["status"] for record in records.values()} != {"skipped"}:
        raise AssertionError(f"--skip-unchanged drew pages that were up to date: {records}")
    if records["b.md"]["bytes"] != sum(path.stat().st_size for path in (folder / "out").glob("b-*.png")):
        raise AssertionError(f"a skipped document's bytes are not those of its pages: {records}")

    # Documents named as pages of another: its one page is no page of theirs, and a batch in which its
    # pages would be their files refuses it. "-1" and "-0002" name no page.
    one = "# One\n"
    two = "---\nmarp: true\n---\n# 1\n\n---\n\n# 2\n"
    named = folder / "named"
    named.mkdir()
    for name, text in {"deck.md": one, "deck-001.md": one + "\nText.\n", "deck-1.md": two, "deck-0002.md": two}.items():
        (named / name).write_text(text, encoding="utf-8")
    command = ["--batch", str(named), str(folder / "pages"), "--format=png", "--report=-", "--skip-unchanged"]
    for workers in ("--workers=1", "--workers=4"):
        records = report_records(run(binary, *command, workers).stdout.decode())
        made = {name: Path(record["output"].replace("\\", "/")).name for name, record in records.items() if record["code"] == 0}
        if made != {"deck.md": "deck.png", "deck-001.md": "deck-001.png", "deck-1.md": "deck-1-001.png", "deck-0002.md": "deck-0002-001.png"}:
            raise AssertionError(f"documents named as pages: {records}")
    if not (folder / "pages" / "deck.png").is_file() or records["deck-001.md"]["status"] != "ok" or records["deck.md"]["status"] != "skipped":
        raise AssertionError(f"--skip-unchanged with documents named as pages: {records}")
    (named / "deck.md").write_text(two, encoding="utf-8")
    shutil.rmtree(folder / "pages")
    alone = folder / "alone.png"
    run(binary, "--export", str(named / "deck-001.md"), str(alone))
    listed = "".join(f"{named / name}\n" for name in ("deck.md", "deck-001.md"))
    for arguments, given in ((command, None), (["--stdin-batch", *command[2:]], listed)):
        refused = run(binary, *arguments, stdin=given, expect=12)
        records = report_records(refused.stdout.decode())
        if (records["deck.md"]["code"] != 12 or records["deck-001.md"]["code"] != 0
                or b"multiple inputs map to the same output PNG: " not in refused.stdout
                or (folder / "pages" / "deck-001.png").read_bytes() != alone.read_bytes()
                or (folder / "pages" / "deck-002.png").exists()):
            raise AssertionError(f"two documents of one page file: {records}")
    run(binary, "--bench", str(note), str(folder), "3", "--format=png")

    if "pdf" not in formats or shutil.which("pdftocairo") is None:
        return
    # A theme's font is embedded in the PDF, so poppler draws the same letters anywhere.
    fonts = Path("/usr/share/fonts/truetype/dejavu")
    if (fonts / "DejaVuSans.ttf").is_file():
        theme = folder / "font.theme"
        theme.write_text(f"font = {fonts / 'DejaVuSans.ttf'}\nfont-bold = {fonts / 'DejaVuSans-Bold.ttf'}\n", encoding="utf-8")
        for document in (source / "tester.md", deck):
            compare_with_poppler(binary, folder, document, f"--theme={theme}", "--page-numbers")
        # Text from the right on slides and on pages.
        text = ("---\n%slang: fa\n---\n\n# \u0627\u0631\u0627\u0626\u0647\u0654 RayoMD\n\n\u0645\u062a\u0646 **\u067e\u0631\u0631\u0646\u06af** `x = 5` "
                "[\u067e\u06cc\u0648\u0646\u062f](https://example.com/) $x^2$ \u05e9\u05dc\u05d5\u05dd \u0628\u0650\u0633\u0652\u0645\u0650\n\n1. \u06cc\u06a9\n2. two\n\n%s\n\n"
                "| \u0646\u0627\u0645 | b |\n|---|--:|\n| \u06a9\u062a\u0627\u0628 | 2 |\n\n> \u0633\u0644\u0627\u0645\n\n"
                "```mermaid\nflowchart LR\n  A[\u0633\u0644\u0627\u0645] --> B[\u062f\u0646\u06cc\u0627 2]\n```\n")
        for name, front, between in (("right-slides", "marp: true\n", "---"), ("right-pages", "", "\\pagebreak")):
            right = folder / f"{name}.md"
            right.write_text(text % (front, between), encoding="utf-8")
            compare_with_poppler(binary, folder, right, f"--theme={theme}")
    # The standard fonts where poppler takes the face for them that RayoMD takes.
    helvetica = subprocess.run(["fc-match", "-f", "%{file}", "Helvetica"], capture_output=True, check=False).stdout if shutil.which("fc-match") else b""
    if helvetica.endswith(b"/LiberationSans-Regular.ttf"):
        (folder / "standard").mkdir()
        compare_with_poppler(binary, folder / "standard", deck)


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


class HtmlPage(HTMLParser):
    """A page as Python's HTML parser reads it: every element closed, the ids, the links and what
    the page takes from elsewhere (images, style sheets, glyphs)."""

    VOID = {"meta", "link", "br", "hr", "img"}

    def __init__(self, name: str, text: str) -> None:
        super().__init__(convert_charrefs=True)
        self.name = name
        self.open: list[str] = []
        self.ids: set[str] = set()
        self.links: list[str] = []
        self.resources: list[str] = []
        self.text: list[str] = []
        self.feed(text)
        self.close()
        if self.open:
            raise AssertionError(f"{name}: <{self.open[-1]}> is not closed")
        for link in self.links + self.resources:
            if link.startswith("#") and link != "#" and unquote(link[1:]) not in self.ids:
                raise AssertionError(f"{name}: nothing has the id {link} names")

    def attributes(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        for key, value in attrs:
            if value is None or key.startswith("on"):
                raise AssertionError(f"{self.name}: <{tag}> has the attribute {key}={value!r}")
            if key == "id":
                if value in self.ids:
                    raise AssertionError(f"{self.name}: the id {value!r} twice")
                self.ids.add(value)
            if key in ("href", "src"):
                (self.links if tag == "a" else self.resources).append(value)

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        self.attributes(tag, attrs)
        if tag not in self.VOID:
            self.open.append(tag)

    def handle_startendtag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        self.attributes(tag, attrs)

    def handle_endtag(self, tag: str) -> None:
        if not self.open or self.open.pop() != tag:
            raise AssertionError(f"{self.name}: </{tag}> closes another element")

    def handle_data(self, data: str) -> None:
        self.text.append(data)


def check_html(path: Path, source: str) -> HtmlPage:
    """A page complete in one file: what it shows is in it, and its links go where `source` says."""
    data = path.read_bytes()
    if not data.startswith(b"<!DOCTYPE html>\n") or not data.endswith(b"</html>\n"):
        raise AssertionError(f"{path}: not a whole HTML page")
    page = HtmlPage(path.name, data.decode("utf-8"))
    for resource in page.resources:
        if not resource.startswith(("data:", "#")):
            raise AssertionError(f"{path}: takes {resource[:80]!r} from outside")
    if re.search(rb"url\((?!\"data:)|@import|<script", data):
        raise AssertionError(f"{path}: a style sheet or script takes something from outside")
    for link in page.links:
        if re.match(r"https?:", link) and link not in source and unquote(link) not in source:
            raise AssertionError(f"{path}: links to {link!r}, which the source does not")
    return page


def check_site(folder: Path) -> dict[str, HtmlPage]:
    """A book's folder of pages: every file a page names is there, and every page in the index."""
    pages = {path.name: HtmlPage(path.name, path.read_text(encoding="utf-8")) for path in folder.glob("*.html")}
    reached = set()
    for name, page in pages.items():
        for resource in page.resources:
            if not resource.startswith("#") and not (folder / unquote(resource)).is_file():
                raise AssertionError(f"{folder}: {name} takes {resource}, which is not there")
        for link in page.links:
            target, _, fragment = link.partition("#")
            if unquote(target) in pages:
                if name == "index.html":
                    reached.add(unquote(target))
                if fragment and unquote(fragment) not in pages[unquote(target)].ids:
                    raise AssertionError(f"{folder}: {name} links to {link}, an id that is not there")
    if "index.html" not in pages or reached != set(pages) - {"index.html"}:
        raise AssertionError(f"{folder}: the index lists {sorted(reached)} of {sorted(pages)}")
    return pages


def verify_html(binary: Path, root: Path) -> None:
    """HTML output: tester.md as one page that takes nothing from outside (check_html), the same
    bytes twice; the format by name (.html, .htm) and by --format; a book as one page and as a folder
    of pages whose links and images are there (check_site); standard input and output, batches that
    skip pages that are up to date; --serve --json and --bench take --format=html."""
    folder = root / "html"
    folder.mkdir()
    repository = Path(__file__).resolve().parents[1]
    tester = repository / "tester.md"
    source = tester.read_text(encoding="utf-8")
    out = folder / "tester.html"
    run(binary, "--export", str(tester), str(out), "--no-image-cache")
    page = check_html(out, source)
    text = " ".join(page.text)
    headings = [line.lstrip("# ") for line in source.splitlines() if re.match(r"#{1,6} [\w .]+$", line)]
    if not headings or any(heading not in text for heading in headings) or b"<table>" not in out.read_bytes():
        raise AssertionError("tester.md's page lacks its headings or tables")
    again = folder / "again.htm"
    run(binary, "--export", str(tester), str(again), "--no-image-cache")
    if again.read_bytes() != out.read_bytes():
        raise AssertionError("two exports of one document gave different pages")

    note = folder / "note.md"
    note_text = "# Note\n\nText[^1] $x^2$ and [the other](sub/other.md#second).\n\n[^1]: A note.\n"
    note.write_text(note_text, encoding="utf-8")
    run(binary, "--export", str(note), "--format=html")
    check_html(folder / "note.html", note_text)
    refused = run(binary, "--export", str(note), str(folder / "x.epub"), "--format=html", expect=2)
    if b"but the output is named .epub" not in refused.stdout or (folder / "x.epub").exists():
        raise AssertionError(f"--format=html with an .epub output was not refused: {refused.stdout!r}")
    run(binary, "--stdin", str(folder / "stdin.html"), stdin="# In\n\nText.\n")
    check_html(folder / "stdin.html", "")
    piped = subprocess.run([str(binary), "--stdin", "-", "--format=html"], input=b"# In\n\nText.\n", capture_output=True,
                           check=False, timeout=60)
    if piped.returncode != 0 or piped.stdout != (folder / "stdin.html").read_bytes():
        raise AssertionError(f"--stdin - --format=html did not write the page to standard output: {piped.stderr!r}")

    # A book: files in two folders, one without a heading, an image, a link between them.
    (folder / "sub").mkdir()
    shutil.copy(repository / "docs" / "assets" / "branding" / "rayomd.png", folder / "sub" / "logo.png")
    (folder / "sub" / "other.md").write_text("# Other\n\n## Second\n\n$\\beta$ [back](../note.md)\n\n![logo](logo.png)\n", encoding="utf-8")
    (folder / "sub" / "plain.md").write_text("Only text, \u017c\u00f3\u0142w.\n\n![logo](logo.png)\n\n[files](config.yaml) [up](../LICENSE)\n",
                                             encoding="utf-8")
    inputs = [str(note), str(folder / "sub" / "other.md"), str(folder / "sub" / "plain.md")]
    run(binary, "--book", *inputs, str(folder / "book.html"), "--no-image-cache")
    book = check_html(folder / "book.html", note_text)
    if (not {"file.1", "note", "file.2", "2.second", "file.3"} <= book.ids or "#2.second" not in book.links
            or not {"sub/config.yaml", "LICENSE"} <= set(book.links)):
        raise AssertionError(f"--book with an .html output: ids {sorted(book.ids)}, links {book.links}")
    run(binary, "--book", *inputs, str(folder / "made" / "site"), "--format=html", "--no-image-cache")
    site = check_site(folder / "made" / "site")
    if (set(site) != {"index.html", "note.html", "sub-other.html", "sub-plain.html"} or "sub-other.html#second" not in site["note.html"].links
            or not {"sub/config.yaml", "LICENSE"} <= set(site["sub-plain.html"].links)):
        raise AssertionError(f"--book with a folder: {sorted(site)}, {site['note.html'].links}")
    images = [path.read_bytes() for path in (folder / "made" / "site" / "img").iterdir()]
    if images != [(folder / "sub" / "logo.png").read_bytes()]:
        raise AssertionError("a site does not hold its image once, as it is")
    run(binary, "--book", str(repository / "docs" / "development"), str(folder / "docs"), "--format=html", "--no-image-cache")
    documents = {path.stem + ".html" for path in (repository / "docs" / "development").glob("*.md")}
    if set(check_site(folder / "docs")) != documents | {"index.html"}:
        raise AssertionError("a site of docs/development lacks a page")

    batch_in = folder / "in"
    batch_in.mkdir()
    (batch_in / "a.md").write_text("# A\n", encoding="utf-8")
    (batch_in / "b.markdown").write_text("# B\n", encoding="utf-8")
    batch_out = folder / "out"
    batch = ["--batch", str(batch_in), str(batch_out), "--format=html"]
    run(binary, *batch)
    check_html(batch_out / "a.html", "")
    skipped = run(binary, *batch, "--skip-unchanged", "--report=-")
    records = report_records(skipped.stdout.decode("utf-8"))
    if {record["status"] for record in records.values()} != {"skipped"} or len(records) != 2:
        raise AssertionError(f"up-to-date pages were not skipped: {records}")
    # A page cut short is not up to date.
    (batch_out / "a.html").write_bytes((batch_out / "a.html").read_bytes()[:-10])
    rebuilt = run(binary, *batch, "--skip-unchanged", "--report=-")
    statuses = {name: record["status"] for name, record in report_records(rebuilt.stdout.decode("utf-8")).items()}
    if statuses != {"a.md": "ok", "b.markdown": "skipped"}:
        raise AssertionError(f"a page cut short was taken as up to date: {statuses}")
    check_html(batch_out / "a.html", "")

    if b"serve_json=enabled" in run(binary, "--doctor").stdout:
        request = json.dumps({"id": "h", "input": str(note), "output": str(folder / "served" / "b"), "args": ["--format=html"]})
        (folder / "served").mkdir()
        served = run(binary, "--serve", "--json", stdin=request + "\n")
        answer = json.loads(served.stdout.decode("utf-8").splitlines()[1])
        if answer["code"] != 0 or not answer["output"].endswith("b.html"):
            raise AssertionError(f"--serve --json did not write a page: {answer!r}")
        check_html(folder / "served" / "b.html", note_text)

    bench = folder / "bench"
    run(binary, "--bench", str(note), str(bench), "3", "--format=html")
    results = (bench / "bench-results.txt").read_text(encoding="utf-8")
    if "avg_html_bytes=" not in results or "path=html" not in results:
        raise AssertionError(f"--bench --format=html: {results!r}")
    check_html(bench / "sample.html", note_text)


def check_odt(path: Path) -> dict[str, bytes]:
    """An ODT as readers take it: mimetype first, stored and without an extra field; every XML file
    well formed; the manifest naming the files of the package. Its files by name."""
    data = path.read_bytes()
    with zipfile.ZipFile(path) as archive:
        infos = archive.infolist()
        first = infos[0]
        if (first.filename != "mimetype" or first.compress_type != zipfile.ZIP_STORED or first.extra
                or data[30:77] != b"mimetypeapplication/vnd.oasis.opendocument.text"):
            raise AssertionError(f"{path}: mimetype is not first, stored, without an extra field")
        entries = {info.filename: archive.read(info.filename) for info in infos}
    for name, content in entries.items():
        if name.endswith(".xml"):
            try:
                ElementTree.fromstring(content)
            except ElementTree.ParseError as error:
                raise AssertionError(f"{path}: {name} is not well formed: {error}") from error
    namespace = "{urn:oasis:names:tc:opendocument:xmlns:manifest:1.0}"
    listed = {item.get(namespace + "full-path") for item in ElementTree.fromstring(entries["META-INF/manifest.xml"])}
    files = {name for name in listed if name and not name.endswith("/")}
    if "/" not in listed or files != set(entries) - {"mimetype", "META-INF/manifest.xml"}:
        raise AssertionError(f"{path}: the manifest and the package differ: {files ^ set(entries)}")
    return entries


def check_odt_tools(path: Path) -> None:
    """The ODT through the ODF Validator (ODF_VALIDATOR, a command line that takes the file), which
    fails itself on a package with a formula, and through LibreOffice (SOFFICE), whose PDF, where
    pdftotext can read it, holds every heading, every word of the notes and no inverted question mark,
    its sign of a formula it cannot read."""
    with zipfile.ZipFile(path) as archive:
        formulas = any(name.startswith("Formula") for name in archive.namelist())
        content = ElementTree.fromstring(archive.read("content.xml"))
    validator = os.environ.get("ODF_VALIDATOR")
    if validator and not formulas:
        checked = subprocess.run(shlex.split(validator) + [str(path)], capture_output=True, check=False, timeout=600)
        if checked.returncode != 0 or checked.stdout.strip() or checked.stderr.strip():
            raise AssertionError(f"the ODF Validator refused {path}: {checked.stdout!r} {checked.stderr!r}")
    soffice = os.environ.get("SOFFICE")
    if not soffice:
        return
    out = path.parent / "soffice"
    out.mkdir(exist_ok=True)
    converted = subprocess.run([soffice, "--headless", "--convert-to", "pdf", "--outdir", str(out), str(path)],
                               capture_output=True, check=False, timeout=600)
    made = out / (path.stem + ".pdf")
    if converted.returncode != 0 or not made.is_file() or not made.read_bytes().startswith(b"%PDF-"):
        raise AssertionError(f"LibreOffice made no PDF of {path}: {converted.stdout!r} {converted.stderr!r}")
    if shutil.which("pdftotext") is None:
        return
    shown = subprocess.run(["pdftotext", str(made), "-"], capture_output=True, check=True, timeout=60).stdout.decode("utf-8")
    if "\u00bf" in shown:
        raise AssertionError(f"LibreOffice cannot read a formula of {path}")
    letters = re.sub(r"\W+", "", shown)
    for note in content.iter("{urn:oasis:names:tc:opendocument:xmlns:text:1.0}note-body"):
        for word in re.findall(r"[^\W\d_]{4,}", " ".join(note.itertext())):
            if word not in letters:
                raise AssertionError(f"LibreOffice's PDF of {path} lacks {word!r}, which a note has")
    for heading in content.iter("{urn:oasis:names:tc:opendocument:xmlns:text:1.0}h"):
        if any(child.tag.endswith(("}frame", "}note")) for child in heading.iter()):
            continue
        text = re.sub(r"\W+", "", "".join(heading.itertext()))
        if text not in letters:
            raise AssertionError(f"LibreOffice's PDF of {path} lacks the heading {text!r}")


def verify_odt(binary: Path, root: Path) -> None:
    """ODT output: tester.md as an ODT the ODF Validator and LibreOffice take (check_odt_tools), the
    same bytes twice; --format and the output's name choose the format, a contradiction is refused;
    books, standard input and output, a theme, a diagram and an SVG image as an SVG and its PNG,
    batches that skip ODTs that are up to date; --serve --json and --bench take --format=odt."""
    folder = root / "odt"
    folder.mkdir()
    tester = Path(__file__).resolve().parents[1] / "tester.md"
    out = folder / "tester.odt"
    run(binary, "--export", str(tester), str(out), "--no-image-cache")
    entries = check_odt(out)
    if (b"<table:table " not in entries["content.xml"] or not any(name.startswith("Pictures/") for name in entries)
            or b"<math " not in entries.get("Formula1/content.xml", b"")):
        raise AssertionError("tester.md's ODT lacks its tables, pictures or formulas")
    again = folder / "again.odt"
    run(binary, "--export", str(tester), str(again), "--no-image-cache")
    if again.read_bytes() != out.read_bytes():
        raise AssertionError("two exports of one document gave different ODTs")
    check_odt_tools(out)

    # What LibreOffice and the validator must take without a formula: lists around tables, notes,
    # quotes, code, a table of contents.
    plain = folder / "plain.md"
    plain.write_text(
        "# Lists\n\n1. one\n2. two\n\n   | a | b |\n   |---|--:|\n   | c | d |\n\n   after[^1]\n3. three\n   - x\n\n     > - boxed\n\n"
        "- [ ] open\n\n## Notes\n\n> [!NOTE]\n> Said[^2].\n\n```diff\n+ in\n- out\n```\n\n---\n\n**b** ~~s~~ <mark>m</mark> `c  d` "
        "[l](#notes)\n\n[^1]: First[^2].\n\n    1. item\n\n    | headcell | b |\n    |---|---|\n    | bodycell | d |\n\n"
        "    > quoted\n    >\n    > - quoteditem\n\n[^2]: Second.\n", encoding="utf-8")
    listed = folder / "plain.odt"
    for flags in ([], ["--toc", "--footnotes=page", "--page-numbers", "--number-headings", "--black-text"]):
        run(binary, "--export", str(plain), str(listed), *flags)
        check_odt(listed)
        check_odt_tools(listed)

    note = folder / "note.md"
    note.write_text("# Note\n\nText[^1] $x^2$.\n\n[^1]: A note.\n", encoding="utf-8")
    run(binary, "--export", str(note), "--format=odt")
    check_odt(folder / "note.odt")
    if built_formats(binary) == {"odt"}:
        (folder / "note.odt").unlink()
        run(binary, "--export", str(note))
        check_odt(folder / "note.odt")
    refused = run(binary, "--export", str(note), str(folder / "x.docx"), "--format=odt", expect=2)
    if b"but the output is named .docx" not in refused.stdout or (folder / "x.docx").exists():
        raise AssertionError(f"--format=odt with a .docx output was not refused: {refused.stdout!r}")
    run(binary, "--stdin", str(folder / "stdin.odt"), stdin="# In\n\nText.\n")
    piped = subprocess.run([str(binary), "--stdin", "-", "--format=odt"], input=b"# In\n\nText.\n", capture_output=True,
                           check=False, timeout=60)
    (folder / "piped.odt").write_bytes(piped.stdout)
    if piped.returncode != 0 or check_odt(folder / "piped.odt") != check_odt(folder / "stdin.odt"):
        raise AssertionError(f"--stdin - --format=odt did not write the ODT to standard output: {piped.stderr!r}")
    book = folder / "book.odt"
    run(binary, "--book", str(note), str(tester), str(book), "--no-image-cache", "--toc")
    if b"<text:table-of-content " not in check_odt(book)["content.xml"]:
        raise AssertionError("--book with an .odt output lacks its table of contents")
    check_odt_tools(book)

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
    theme = folder / "odt.theme"
    theme.write_text("\n".join(theme_lines) + "\n", encoding="utf-8")
    themed = folder / "themed.odt"
    run(binary, "--export", str(plain), str(themed), f"--theme={theme}", "--embed-fonts")
    entries = check_odt(themed)
    if (b"<style:header>" not in entries["styles.xml"] or b"Lists</text:p></style:header>" not in entries["styles.xml"]
            or b'style:master-page-name="Cover"' not in entries["content.xml"]
            or (font is not None and entries.get("Fonts/1.ttf") != font.read_bytes())):
        raise AssertionError("a theme's header, cover or font is missing from the ODT")
    check_odt_tools(themed)

    (folder / "chart.svg").write_text(
        '<svg xmlns="http://www.w3.org/2000/svg" width="120" height="60">'
        '<rect width="120" height="60" fill="#36c"/><text x="10" y="40">Chart</text></svg>', encoding="utf-8")
    pictures = folder / "pictures.md"
    pictures.write_text("# Pictures\n\n```mermaid\nflowchart LR\n  A[Start] --> B[End]\n```\n\n[![chart](chart.svg)](https://example.org)\n",
                        encoding="utf-8")
    drawn = folder / "pictures.odt"
    run(binary, "--export", str(pictures), str(drawn), "--no-image-cache")
    media = sorted(name for name in check_odt(drawn) if name.startswith("Pictures/"))
    if media != ["Pictures/1.svg", "Pictures/2.png", "Pictures/3.svg", "Pictures/4.png"]:
        raise AssertionError(f"a diagram and an SVG image are not an SVG and its PNG each: {media}")
    check_odt_tools(drawn)

    batch_in = folder / "in"
    batch_in.mkdir()
    (batch_in / "a.md").write_text("# A\n", encoding="utf-8")
    (batch_in / "b.markdown").write_text("# B\n", encoding="utf-8")
    batch_out = folder / "out"
    run(binary, "--batch", str(batch_in), str(batch_out), "--format=odt")
    check_odt(batch_out / "a.odt")
    # Up to date but for one cut short (no ZIP end record).
    (batch_out / "b.odt").write_bytes((batch_out / "b.odt").read_bytes()[:-30])
    rebuilt = run(binary, "--batch", str(batch_in), str(batch_out), "--format=odt", "--skip-unchanged", "--report=-")
    statuses = {name: record["status"] for name, record in report_records(rebuilt.stdout.decode("utf-8")).items()}
    if statuses != {"a.md": "skipped", "b.markdown": "ok"}:
        raise AssertionError(f"--skip-unchanged on ODTs: {statuses}")
    check_odt(batch_out / "b.odt")

    if b"serve_json=enabled" in run(binary, "--doctor").stdout:
        (folder / "served").mkdir()
        request = json.dumps({"id": "o", "input": str(note), "output": str(folder / "served" / "b"), "args": ["--format=odt"]})
        answer = json.loads(run(binary, "--serve", "--json", stdin=request + "\n").stdout.decode("utf-8").splitlines()[1])
        if answer["code"] != 0 or not answer["output"].endswith("b.odt"):
            raise AssertionError(f"--serve --json did not write an ODT: {answer!r}")
        check_odt(folder / "served" / "b.odt")

    bench = folder / "bench"
    run(binary, "--bench", str(note), str(bench), "3", "--format=odt")
    results = (bench / "bench-results.txt").read_text(encoding="utf-8")
    if "avg_odt_bytes=" not in results or "path=odt" not in results:
        raise AssertionError(f"--bench --format=odt: {results!r}")
    check_odt(bench / "sample.odt")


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
    # Whatever font for emoji the system has: verify_emoji brings its own. An empty variable is none on Windows.
    os.environ["RAYOMD_EMOJI_FONT"] = str(root / "no-emoji-font") if os.name == "nt" else ""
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
        if "pptx" in formats:
            verify_pptx(binary, root)
        if "html" in formats:
            verify_html(binary, root)
        if "png" in formats:
            verify_png(binary, root, formats)
        if "odt" in formats:
            verify_odt(binary, root)
        verify_format_options(binary, root, formats)
        verify_crossref(binary, root, formats)
        verify_pictures_written(binary, root, formats)
        verify_photos(binary, root, formats)
        verify_pdf_pages(binary, root, formats)
        if "pdf" not in formats:
            print(f"RayoMD CLI verification passed: {binary}")
            return
        verify_slides(binary, root)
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
        verify_right_to_left(binary, root)
        verify_emoji(binary, root, formats)
        verify_highlight(binary, root)
        verify_contents(binary, root)
        verify_book(binary, root)
        verify_notes(binary, root)
        verify_svg(binary, root)
        verify_pdfua(binary, root)
        verify_batch(binary, root)
        verify_without_threads(binary, root)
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
