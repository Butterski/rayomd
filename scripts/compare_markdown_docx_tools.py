#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Fresh-process Markdown-to-DOCX comparison: RayoMD against Pandoc and Calibre's ebook-convert.

Pandoc and Calibre are optional: without them on PATH only RayoMD is measured. Every command starts
in its document's folder, so relative images resolve the same way for each. Each output is checked
to be a DOCX package (a ZIP holding [Content_Types].xml and word/document.xml); the last output of
each tool stays under ROOT/outputs for a validator and a look. --book-folder converts every Markdown
file of a folder as one document (RayoMD --book FOLDER, Pandoc of the files in name order; Calibre
takes one file). --rss-runs adds the peak RSS (GNU time's %M) of each command."""

from __future__ import annotations

import argparse
import json
import os
import platform
import shutil
import zipfile
from datetime import datetime, timezone
from pathlib import Path

from compare_markdown_epub_tools import peak_rss_kib
from compare_markdown_pdf_tools import format_measurement, measure, version, write

TOOL_LABELS = {"rayomd": "RayoMD", "pandoc": "Pandoc", "calibre": "Calibre"}


def valid_docx(path: Path) -> int:
    try:
        with zipfile.ZipFile(path) as archive:
            names = set(archive.namelist())
    except zipfile.BadZipFile as error:
        raise RuntimeError(f"not a ZIP: {path}: {error}") from error
    if "[Content_Types].xml" not in names or "word/document.xml" not in names:
        raise RuntimeError(f"not a DOCX package: {path}")
    return path.stat().st_size


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rayomd", required=True, type=Path)
    parser.add_argument("--document", action="append", type=Path, default=[],
        help="a Markdown file to convert (repeatable)")
    parser.add_argument("--book-folder", type=Path, help="a folder of Markdown files converted as one document")
    parser.add_argument("--pandoc-from", default="markdown+tex_math_single_backslash-raw_tex",
        help="Pandoc's input format")
    parser.add_argument("--root", default=Path("benchmark-output/markdown-docx-tools"), type=Path)
    parser.add_argument("--runs", default=7, type=int)
    parser.add_argument("--timeout", default=120, type=int)
    parser.add_argument("--rss-runs", default=0, type=int, help="peak RSS runs of each command (median); 0 skips it")
    args = parser.parse_args()
    if not args.document and not args.book_folder:
        parser.error("give --document or --book-folder")
    if min(args.runs, args.timeout) < 1:
        parser.error("--runs and --timeout must be at least 1")
    rayomd = str(args.rayomd.resolve())
    outputs = (args.root / "outputs").resolve()
    pandoc = shutil.which("pandoc")
    calibre = shutil.which("ebook-convert")

    # case -> tool -> (command, output); the folder each case's commands start in.
    cases: dict[str, dict[str, tuple[list[str], Path]]] = {}
    folders: dict[str, Path] = {}
    inputs: dict[str, dict[str, object]] = {}
    for document in args.document:
        src = document.resolve()
        out = outputs / src.stem
        tools = {"rayomd": ([rayomd, "--export", str(src), str(out / "rayomd.docx"), "--no-image-cache"],
                            out / "rayomd.docx")}
        if pandoc:
            tools["pandoc"] = ([pandoc, str(src), "-o", str(out / "pandoc.docx"), "-f", args.pandoc_from],
                               out / "pandoc.docx")
        if calibre:
            tools["calibre"] = ([calibre, str(src), str(out / "calibre.docx"), "--formatting-type=markdown"],
                                out / "calibre.docx")
        cases[src.stem] = tools
        folders[src.stem] = src.parent
        inputs[src.stem] = {"path": str(src), "bytes": src.stat().st_size}
    if args.book_folder:
        book = args.book_folder.resolve()
        files = sorted((path for path in book.iterdir() if path.suffix.lower() in (".md", ".markdown")),
                       key=lambda path: path.name.encode("utf-8"))
        name = "book_" + book.name
        out = outputs / name
        tools = {"rayomd": ([rayomd, "--book", str(book), str(out / "rayomd.docx"), "--no-image-cache"],
                            out / "rayomd.docx")}
        if pandoc:
            tools["pandoc"] = ([pandoc, *map(str, files), "-o", str(out / "pandoc.docx"), "-f", args.pandoc_from,
                                "--metadata", "title=book"], out / "pandoc.docx")
        cases[name] = tools
        folders[name] = book
        inputs[name] = {"path": str(book), "files": len(files), "bytes": sum(path.stat().st_size for path in files)}

    results: dict[str, dict[str, object]] = {}
    for case, tools in cases.items():
        results[case] = {}
        for tool, (command, output) in tools.items():
            output.parent.mkdir(parents=True, exist_ok=True)
            print(f"measuring {case}: {tool}", flush=True)
            result = measure(tool, command, output, args.runs, args.timeout, 1, args.timeout, cwd=folders[case],
                             validate=valid_docx)
            if "pdf_bytes_median" in result:
                result["docx_bytes_median"] = result.pop("pdf_bytes_median")
            if result["status"] == "ok" and args.rss_runs:
                result["peak_rss_kib"] = peak_rss_kib(command, folders[case], args.rss_runs)
            results[case][tool] = result

    tool_names = [tool for tool in TOOL_LABELS if any(tool in tools for tools in cases.values())]
    versions = {"rayomd": version([rayomd, "--version"])}
    if pandoc:
        versions["pandoc"] = version([pandoc, "--version"])
    if calibre:
        versions["calibre"] = version([calibre, "--version"])
    record = {
        "created_at": datetime.now(timezone.utc).isoformat(),
        "platform": platform.platform(),
        "processor": platform.processor() or os.environ.get("PROCESSOR_IDENTIFIER", "unknown"),
        "method": "fresh process; one uncounted warm-up; output overwritten each run and checked as a DOCX package",
        "configuration": {"runs": args.runs, "timeout_seconds": args.timeout, "rss_runs": args.rss_runs,
                          "pandoc_from": args.pandoc_from},
        "versions": versions,
        "inputs": inputs,
        "commands": {case: {tool: command for tool, (command, _) in tools.items()} for case, tools in cases.items()},
        "results": results,
    }
    write(args.root / "record.json", json.dumps(record, indent=2, ensure_ascii=False) + "\n")

    def cell(result: dict[str, object] | None) -> str:
        if result is None:
            return "-"
        text = format_measurement(result)
        if result.get("status") == "ok":
            text += f", {int(result['docx_bytes_median']):,} B"
            if result.get("peak_rss_kib"):
                text += f", {int(result['peak_rss_kib']) / 1024:.1f} MiB"
        return text

    lines = ["# Markdown-to-DOCX comparison", "",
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
