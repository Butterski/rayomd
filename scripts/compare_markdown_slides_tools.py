#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Fresh-process comparison of slide decks: RayoMD against Marp CLI, Slidev and Pandoc.

Each deck goes to PDF, to PPTX and to PNG images with RayoMD and with the tool whose Markdown it is written
in: Marp CLI for --marp (docs/slides_marp.md), Slidev for --slidev (docs/slides_slidev.md, which RayoMD
takes with --slides); Pandoc makes a PPTX of Marp's deck. The other tools are optional: `marp`, `slidev` and
`pandoc` on PATH are measured, missing ones skipped. Marp CLI and Slidev start a browser for every export (`slidev
export` needs playwright-chromium). Every command starts in its deck's folder; each output is checked to be a
PDF, a PPTX package or a PNG, and the last of each tool stays under ROOT/outputs for a look. --rss-runs adds
the peak RSS (GNU time's %M) of each command, without that of the browser it starts."""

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
from compare_markdown_pdf_tools import format_measurement, measure, valid_pdf, version, write

ROOT = Path(__file__).resolve().parents[1]
TOOL_LABELS = {"rayomd": "RayoMD", "marp": "Marp CLI", "slidev": "Slidev", "pandoc": "Pandoc"}


def valid_pptx(path: Path) -> int:
    try:
        with zipfile.ZipFile(path) as archive:
            names = set(archive.namelist())
    except zipfile.BadZipFile as error:
        raise RuntimeError(f"not a ZIP: {path}: {error}") from error
    if "[Content_Types].xml" not in names or "ppt/presentation.xml" not in names:
        raise RuntimeError(f"not a PPTX package: {path}")
    return path.stat().st_size


def valid_png(first: Path) -> int:
    """The first slide's image; the size of all beside it."""
    if first.read_bytes()[:8] != b"\x89PNG\r\n\x1a\n":
        raise RuntimeError(f"not a PNG: {first}")
    return sum(path.stat().st_size for path in first.parent.glob("*.png"))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rayomd", required=True, type=Path)
    parser.add_argument("--marp", type=Path, default=ROOT / "docs" / "slides_marp.md", help="a deck in Marp's Markdown")
    parser.add_argument("--slidev", type=Path, default=ROOT / "docs" / "slides_slidev.md", help="a deck in Slidev's Markdown")
    parser.add_argument("--root", default=Path("benchmark-output/markdown-slides-tools"), type=Path)
    parser.add_argument("--runs", default=7, type=int)
    parser.add_argument("--timeout", default=300, type=int)
    parser.add_argument("--rss-runs", default=0, type=int, help="peak RSS runs of each command (median); 0 skips it")
    args = parser.parse_args()
    if min(args.runs, args.timeout) < 1:
        parser.error("--runs and --timeout must be at least 1")
    rayomd = str(args.rayomd.resolve())
    outputs = (args.root / "outputs").resolve()
    found = {tool: shutil.which(tool) for tool in ("marp", "slidev", "pandoc")}
    checks = {"pdf": valid_pdf, "pptx": valid_pptx, "png": valid_png}

    # case -> tool -> (command, output); the folder each case's commands start in.
    cases: dict[str, dict[str, tuple[list[str], Path]]] = {}
    folders: dict[str, Path] = {}
    formats: dict[str, str] = {}
    for syntax, deck, options in (("marp", args.marp.resolve(), []), ("slidev", args.slidev.resolve(), ["--slides=slidev"])):
        for kind in ("pdf", "pptx", "png"):
            out = outputs / f"{syntax}-{kind}"
            made = {tool: out / tool / f"deck.{kind}" for tool in TOOL_LABELS}   # a folder a tool, for its images
            tools = {"rayomd": ([rayomd, "--export", str(deck), str(made["rayomd"]), "--no-image-cache", *options],
                                made["rayomd"].with_name("deck-001.png") if kind == "png" else made["rayomd"])}
            if syntax == "marp" and found["marp"]:
                images = ["--images", "png"] if kind == "png" else []
                tools["marp"] = ([found["marp"], "--no-stdin", "--allow-local-files", *images, str(deck), "-o", str(made["marp"])],
                                 made["marp"].with_name("deck.001.png") if kind == "png" else made["marp"])
            if syntax == "slidev" and found["slidev"]:
                output = made["slidev"].parent if kind == "png" else made["slidev"]
                tools["slidev"] = ([found["slidev"], "export", str(deck), "--format", kind, "--output", str(output)],
                                   output / "1.png" if kind == "png" else output)
            if syntax == "marp" and kind == "pptx" and found["pandoc"]:
                tools["pandoc"] = ([found["pandoc"], str(deck), "-o", str(made["pandoc"])], made["pandoc"])
            name = f"{deck.stem} to {kind.upper()}"
            cases[name], folders[name], formats[name] = tools, deck.parent, kind

    results: dict[str, dict[str, object]] = {}
    for case, tools in cases.items():
        results[case] = {}
        for tool, (command, output) in tools.items():
            output.parent.mkdir(parents=True, exist_ok=True)
            print(f"measuring {case}: {tool}", flush=True)
            result = measure(tool, command, output, args.runs, args.timeout, 1, args.timeout, cwd=folders[case],
                             validate=checks[formats[case]])
            if "pdf_bytes_median" in result:
                result["bytes_median"] = result.pop("pdf_bytes_median")
            if result["status"] == "ok" and args.rss_runs:
                result["peak_rss_kib"] = peak_rss_kib(command, folders[case], args.rss_runs)
            results[case][tool] = result

    tool_names = [tool for tool in TOOL_LABELS if any(tool in tools for tools in cases.values())]
    record = {
        "created_at": datetime.now(timezone.utc).isoformat(),
        "platform": platform.platform(),
        "processor": platform.processor() or os.environ.get("PROCESSOR_IDENTIFIER", "unknown"),
        "method": "fresh process; one uncounted warm-up; output overwritten each run and checked by its format",
        "configuration": {"runs": args.runs, "timeout_seconds": args.timeout, "rss_runs": args.rss_runs},
        "versions": {tool: version([rayomd if tool == "rayomd" else str(found[tool]), "--version"]) for tool in tool_names},
        "inputs": {syntax: {"path": str(deck), "bytes": deck.stat().st_size} for syntax, deck in (("marp", args.marp), ("slidev", args.slidev))},
        "commands": {case: {tool: command for tool, (command, _) in tools.items()} for case, tools in cases.items()},
        "results": results,
    }
    write(args.root / "record.json", json.dumps(record, indent=2, ensure_ascii=False) + "\n")

    def cell(result: dict[str, object] | None) -> str:
        if result is None:
            return "-"
        text = format_measurement(result)
        if result.get("status") == "ok":
            text += f", {int(result['bytes_median']):,} B"
            if result.get("peak_rss_kib"):
                text += f", {int(result['peak_rss_kib']) / 1024:.1f} MiB"
        return text

    lines = ["# Slide decks: a comparison", "",
             "- Each tool draws its own themes and its own subset of a deck; timings do not imply equal slides.", "",
             "| Case | " + " | ".join(TOOL_LABELS[tool] for tool in tool_names) + " |",
             "|---|" + "---:|" * len(tool_names)]
    for case in cases:
        lines.append(f"| `{case}` | " + " | ".join(cell(results[case].get(tool)) for tool in tool_names) + " |")
    write(args.root / "summary.md", "\n".join(lines) + "\n")
    print("\n" + "\n".join(lines))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
