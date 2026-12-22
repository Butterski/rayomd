#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Maintained entry point for RayoMD performance workflows."""
from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]


def invoke(script: str, arguments: list[str]) -> int:
    return subprocess.call([sys.executable, str(ROOT / "scripts" / script), *arguments], cwd=ROOT)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    for name, help_text in (
        ("run", "run the standard performance watcher"),
        ("ab", "compare two RayoMD binaries on the warm engine, with an A/A noise control"),
        ("fresh", "compare two RayoMD binaries as fresh processes"),
        ("competitors", "compare supported Markdown-to-PDF tools"),
        ("competitors-epub", "compare supported Markdown-to-EPUB tools"),
        ("competitors-docx", "compare supported Markdown-to-DOCX tools"),
        ("competitors-slides", "compare supported slide deck tools: PDF, PPTX and PNG"),
        ("reversible", "benchmark and validate the reversible PDF profile"),
    ):
        command = sub.add_parser(name, help=help_text)
        command.add_argument("arguments", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    routes = {
        "run": "perf_watch.py",
        "ab": "engine_ab.py",
        "fresh": "fresh_process_ab.py",
        "competitors": "compare_markdown_pdf_tools.py",
        "competitors-epub": "compare_markdown_epub_tools.py",
        "competitors-docx": "compare_markdown_docx_tools.py",
        "competitors-slides": "compare_markdown_slides_tools.py",
        "reversible": "reversible_pdf_benchmark.py",
    }
    forwarded = args.arguments
    if forwarded[:1] == ["--"]:
        forwarded = forwarded[1:]
    return invoke(routes[args.command], forwarded)


if __name__ == "__main__":
    raise SystemExit(main())
