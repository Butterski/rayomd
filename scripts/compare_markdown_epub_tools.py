#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Fresh-process Markdown-to-EPUB comparison: RayoMD against Pandoc, Calibre's ebook-convert and,
for a book, mdBook with mdbook-epub.

Each tool other than RayoMD is optional: one that is not installed is skipped. Every command starts
in its document's folder, so relative images resolve the same way for all. Each output is checked
to be an EPUB container (a ZIP whose first entry is a stored `mimetype` of application/epub+zip);
the last output of each tool stays under ROOT/outputs for EPUBCheck and a look. --rss-runs adds the
peak RSS (GNU time's %M: the largest process of the tree) of each command."""

from __future__ import annotations

import argparse
import json
import os
import platform
import re
import shutil
import statistics
import subprocess
import zipfile
from datetime import datetime, timezone
from pathlib import Path

from compare_markdown_pdf_tools import format_measurement, measure, version, write

TOOL_LABELS = {
    "rayomd": "RayoMD",
    "pandoc": "Pandoc",
    "calibre": "Calibre",
    "mdbook": "mdBook + mdbook-epub",
}
MIMETYPE = b"application/epub+zip"


def valid_epub(path: Path) -> int:
    try:
        with zipfile.ZipFile(path) as archive:
            entries = archive.infolist()
            if (not entries or entries[0].filename != "mimetype" or entries[0].compress_type != zipfile.ZIP_STORED
                    or archive.read(entries[0]) != MIMETYPE):
                raise RuntimeError(f"not an EPUB container: {path}")
    except zipfile.BadZipFile as error:
        raise RuntimeError(f"not a ZIP: {path}: {error}") from error
    return path.stat().st_size


def summary_chapters(summary: Path) -> list[Path]:
    """The Markdown files a SUMMARY.md links, in its order, each once."""
    chapters: list[Path] = []
    for target in re.findall(r"\]\(([^)#\s]+\.md)\)", summary.read_text(encoding="utf-8")):
        path = (summary.parent / target).resolve()
        if path not in chapters and path.is_file():
            chapters.append(path)
    return chapters


def peak_rss_kib(command: list[str], cwd: Path, runs: int) -> int | None:
    """The median over `runs` of GNU time's %M, or None without /usr/bin/time or on a failure."""
    if not os.path.exists("/usr/bin/time"):
        return None
    values: list[int] = []
    for _ in range(runs):
        proc = subprocess.run(["/usr/bin/time", "-f", "RSSKB=%M", *command], cwd=cwd, capture_output=True, text=True)
        found = re.search(r"RSSKB=(\d+)", proc.stderr)
        if proc.returncode or not found:
            return None
        values.append(int(found.group(1)))
    return int(statistics.median(values))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rayomd", required=True, type=Path)
    parser.add_argument("--document", action="append", type=Path, default=[],
        help="a Markdown file to convert (repeatable)")
    parser.add_argument("--book", type=Path,
        help="an mdBook folder (book.toml titled \"book\" with [output.epub], src/SUMMARY.md): RayoMD --book "
             "of its SUMMARY.md, Pandoc of its chapters in order, mdBook with mdbook-epub")
    parser.add_argument("--pandoc-from", default="markdown+tex_math_single_backslash-raw_tex",
        help="Pandoc's input format")
    parser.add_argument("--root", default=Path("benchmark-output/markdown-epub-tools"), type=Path)
    parser.add_argument("--runs", default=7, type=int)
    parser.add_argument("--timeout", default=120, type=int)
    parser.add_argument("--rss-runs", default=0, type=int, help="peak RSS runs of each command (median); 0 skips it")
    args = parser.parse_args()
    if not args.document and not args.book:
        parser.error("give --document or --book")
    if min(args.runs, args.timeout) < 1:
        parser.error("--runs and --timeout must be at least 1")
    rayomd = str(args.rayomd.resolve())
    outputs = (args.root / "outputs").resolve()

    # case -> tool -> (command, output); the source each case's commands start beside.
    cases: dict[str, dict[str, tuple[list[str], Path]]] = {}
    sources: dict[str, Path] = {}
    for document in args.document:
        src = document.resolve()
        out = outputs / src.stem
        tools = {"rayomd": ([rayomd, "--export", str(src), str(out / "rayomd.epub"), "--no-image-cache"],
                            out / "rayomd.epub")}
        if shutil.which("pandoc"):
            tools["pandoc"] = (["pandoc", str(src), "-o", str(out / "pandoc.epub"), "-f", args.pandoc_from],
                               out / "pandoc.epub")
        if shutil.which("ebook-convert"):
            tools["calibre"] = (["ebook-convert", str(src), str(out / "calibre.epub"), "--formatting-type=markdown",
                                 "--epub-version=3"], out / "calibre.epub")
        cases[src.stem] = tools
        sources[src.stem] = src
    if args.book:
        book = args.book.resolve()
        summary = book / "src" / "SUMMARY.md"
        name = "book_" + book.name
        out = outputs / name
        tools = {"rayomd": ([rayomd, "--book", str(summary), str(out / "rayomd.epub"), "--no-image-cache"],
                            out / "rayomd.epub")}
        if shutil.which("pandoc"):
            tools["pandoc"] = (["pandoc", *map(str, summary_chapters(summary)), "-o", str(out / "pandoc.epub"),
                                "-f", args.pandoc_from, "--metadata", "title=book"], out / "pandoc.epub")
        if shutil.which("mdbook") and shutil.which("mdbook-epub"):
            # The only backend writes into the -d folder itself, named after book.toml's title.
            tools["mdbook"] = (["mdbook", "build", str(book), "-d", str(out / "mdbook")], out / "mdbook" / "book.epub")
        cases[name] = tools
        sources[name] = summary

    results: dict[str, dict[str, object]] = {}
    for case, tools in cases.items():
        results[case] = {}
        cwd = sources[case].parent
        for tool, (command, output) in tools.items():
            output.parent.mkdir(parents=True, exist_ok=True)
            print(f"measuring {case}: {tool}", flush=True)
            result = measure(tool, command, output, args.runs, args.timeout, 1, args.timeout, cwd=cwd,
                             validate=valid_epub)
            if "pdf_bytes_median" in result:
                result["epub_bytes_median"] = result.pop("pdf_bytes_median")
            if result["status"] == "ok" and args.rss_runs:
                result["peak_rss_kib"] = peak_rss_kib(command, cwd, args.rss_runs)
            results[case][tool] = result

    tool_names = [tool for tool in TOOL_LABELS if any(tool in tools for tools in cases.values())]
    versions = {"rayomd": version([rayomd, "--version"])}
    if "pandoc" in tool_names:
        versions["pandoc"] = version(["pandoc", "--version"])
    if "calibre" in tool_names:
        versions["calibre"] = version(["ebook-convert", "--version"])
    if "mdbook" in tool_names:
        versions["mdbook"] = version(["mdbook", "--version"])
        versions["mdbook-epub"] = version(["mdbook-epub", "--version"])
    record = {
        "created_at": datetime.now(timezone.utc).isoformat(),
        "platform": platform.platform(),
        "processor": platform.processor() or os.environ.get("PROCESSOR_IDENTIFIER", "unknown"),
        "method": "fresh process; one uncounted warm-up; output overwritten each run and checked as an EPUB container",
        "configuration": {"runs": args.runs, "timeout_seconds": args.timeout, "rss_runs": args.rss_runs,
                          "pandoc_from": args.pandoc_from},
        "versions": versions,
        "inputs": {name: {"path": str(path), "bytes": path.stat().st_size} for name, path in sources.items()},
        "commands": {case: {tool: command for tool, (command, _) in tools.items()} for case, tools in cases.items()},
        "results": results,
    }
    write(args.root / "record.json", json.dumps(record, indent=2, ensure_ascii=False) + "\n")

    def cell(result: dict[str, object] | None) -> str:
        if result is None:
            return "-"
        text = format_measurement(result)
        if result.get("status") == "ok" and result.get("peak_rss_kib"):
            text += f", {int(result['peak_rss_kib']) / 1024:.1f} MiB"
        return text

    lines = ["# Markdown-to-EPUB comparison", "",
             "- Each tool renders its own subset of Markdown; timings do not imply rendering equivalence.", "",
             "| Case | " + " | ".join(TOOL_LABELS[tool] for tool in tool_names) + " |",
             "|---|" + "---:|" * len(tool_names)]
    for case in cases:
        lines.append(f"| `{case}` | " + " | ".join(cell(results[case].get(tool)) for tool in tool_names) + " |")
    write(args.root / "summary.md", "\n".join(lines) + "\n")
    print("\n" + "\n".join(lines))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
