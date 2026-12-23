#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generates src/core/packed_parts.inc: the parts that every EPUB, DOCX, PPTX and ODT of the default options has
alike, deflated with zopfli (pip install zopfli).

    python3 scripts/generate_packed_parts.py --binary build/linux/rayomd

Run it after a change to a part of PARTS, with a binary that has the change: until then the part is deflated
at every export, and core check 151 fails. Then build again. The file depends only on the parts."""

from __future__ import annotations

import argparse
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile
import zlib

# The entries the writers mark as shared (PackageEntry::shared), in a document of the default options, but for those that
# differ with the document (word/settings.xml, below) or the version (docProps/app.xml).
PARTS = {
    "docx": ["word/styles.xml", "_rels/.rels"],
    "odt": ["styles.xml", "settings.xml", "META-INF/manifest.xml"],
    "epub": ["OEBPS/style.css", "META-INF/container.xml"],
    "pptx": ["ppt/slideMasters/slideMaster1.xml", "ppt/slideMasters/_rels/slideMaster1.xml.rels", "ppt/slideLayouts/slideLayout1.xml",
             "ppt/slideLayouts/_rels/slideLayout1.xml.rels", "ppt/slideLayouts/slideLayout2.xml", "ppt/theme/theme1.xml", "ppt/presProps.xml",
             "_rels/.rels", "ppt/notesMasters/notesMaster1.xml", "ppt/notesMasters/_rels/notesMaster1.xml.rels",
             "ppt/theme/theme2.xml"],
}
# A note on a slide brings the notes' master along.
MARKDOWN = "# Title\n\nText with `code`.\n\n---\n\n# Next\n\n<!-- a note -->\n"
# word/settings.xml of documents without and with notes and formulas.
SETTINGS = ["Text.\n", "Text[^1].\n\n[^1]: Note.\n", "$x$ text.\n", "$x$ text[^1].\n\n[^1]: Note.\n"]
# Parts that are alike in every package only to the end of these bytes (PackageEntry::head), in a document with a list.
HEADS = {
    "docx": {"[Content_Types].xml": b"extended-properties+xml\"/>", "word/_rels/document.xml.rels": b"Target=\"settings.xml\"/>",
             "word/numbering.xml": b"</w:num>", "docProps/core.xml": b"XMLSchema-instance\">",
             "docProps/app.xml": b"<Application>RayoMD "},
}


def pack_head(data: bytes) -> bytes:
    """One DEFLATE block that is not the last and, after it, an empty stored one, which ends on a byte."""
    import zopfli.zopfli

    packed = bytearray(zopfli.zlib.compress(data, numiterations=1000, blocksplitting=False)[2:-4])
    packed[0] &= 0xFE
    for end in (b"\x00\x00\xFF\xFF", b"\x00\x00\x00\xFF\xFF"):
        try:
            reader = zlib.decompressobj(-15)
            if reader.decompress(bytes(packed) + end + b"\x03\x00") == data and reader.eof and not reader.unused_data:
                return bytes(packed) + end
        except zlib.error:
            pass
    raise AssertionError("no end on a byte")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--output", type=Path, default=Path(__file__).resolve().parents[1] / "src" / "core" / "packed_parts.inc")
    args = parser.parse_args()
    try:
        import zopfli.zlib
    except ImportError:
        print("generate_packed_parts.py needs zopfli: pip install zopfli", file=sys.stderr)
        return 2
    parts: list[tuple[str, bytes]] = []
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / "a.md"

        def read(markdown: str, kind: str, names) -> list[bytes]:
            source.write_text(markdown, encoding="utf-8")
            output = source.with_suffix("." + kind)
            subprocess.run([str(args.binary.resolve()), "--export", str(source), str(output)], check=True)
            with zipfile.ZipFile(output) as package:
                return [package.read(name) for name in names]

        def add(name: str, data: bytes) -> None:
            if all(data != other for _, other in parts):
                parts.append((name, data))

        for kind, names in PARTS.items():
            for name, data in zip(names, read(MARKDOWN, kind, names)):
                add(f"{kind} {name}", data)
        for markdown in SETTINGS:
            add("docx word/settings.xml", read(markdown, "docx", ["word/settings.xml"])[0])
        for kind, heads in HEADS.items():
            for (name, last), data in zip(heads.items(), read("- item\n", kind, heads)):
                add(f"{kind} head of {name}", data[:data.rindex(last) + len(last)])
    table = []
    stream = b""
    for name, data in parts:
        if " head of " in name:
            packed = pack_head(data)
        else:
            packed = zopfli.zlib.compress(data, numiterations=1000)[2:-4]
            assert zlib.decompress(packed, -15) == data
        table.append(f"    {{ {len(data)}, 0x{zlib.crc32(data):08X}, 0x{zlib.adler32(data):08X}, {len(packed)} }},   // {name}\n")
        stream += packed
    lines = [", ".join(f"{byte}" for byte in stream[at:at + 32]) for at in range(0, len(stream), 32)]
    args.output.write_text(
        "// SPDX-License-Identifier: Apache-2.0\n"
        "// Generated by scripts/generate_packed_parts.py; do not edit.\n\n"
        f"constexpr PackedPart kPackedParts[] = {{\n{''.join(table)}}};\n\n"
        f"constexpr uint8_t kPackedBytes[{len(stream)}] = {{\n    " + ",\n    ".join(lines) + ",\n};\n", encoding="utf-8")
    print(f"{args.output}: {len(parts)} parts, {sum(len(data) for _, data in parts)} bytes in {len(stream)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
