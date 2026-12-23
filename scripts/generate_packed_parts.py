#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generates src/core/packed_parts.inc: the pieces that packages (EPUB, DOCX, PPTX, ODT) have alike, deflated with
zopfli (pip install zopfli).

    python3 scripts/generate_packed_parts.py --tests build/linux/rayomd-core-tests

or, where the tests and zopfli are on two machines,

    build/linux/rayomd-core-tests --packed-parts texts && python3 scripts/generate_packed_parts.py --texts texts

Run it after a change to a piece or to the list of them (KnownPart, src/core/packed_parts.h), with core tests that have the
change: they give the pieces' texts (tests/packed_parts_tests.inc). Core check 151 fails until then. Then build again. The
file depends only on the pieces."""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
ANY = 255
STORED = b"\x00\x00\xFF\xFF"   # an empty stored block's length


def crc_shift(size: int) -> int:
    """x^(8 * size) modulo the CRC-32's polynomial; the coefficient of x^0 is the top bit."""
    def times(a: int, b: int) -> int:
        product = 0
        for bit in range(31, -1, -1):
            if a >> bit & 1:
                product ^= b
            b = b >> 1 ^ (0xEDB88320 if b & 1 else 0)
        return product

    shift, power = 1 << 31, 1 << 23
    while size:
        if size & 1:
            shift = times(shift, power)
        power = times(power, power)
        size >>= 1
    return shift


def inflate(data: bytes, before: bytes) -> bytes | None:
    reader = zlib.decompressobj(-15, zdict=before) if before else zlib.decompressobj(-15)
    try:
        text = reader.decompress(data)
    except zlib.error:
        return None
    return text if reader.eof and not reader.unused_data else None


def pack(text: bytes, last: bool, before: bytes) -> bytes:
    """The smallest DEFLATE data of `text` after the text `before`; not the last: open, up to a stored block's length."""
    import zopfli.zopfli

    best = None
    streams = []
    for strategy in (zlib.Z_DEFAULT_STRATEGY, zlib.Z_FIXED):
        for memory in range(1, 10):
            packer = zlib.compressobj(9, zlib.DEFLATED, -15, memory, strategy, zdict=before)
            data = packer.compress(text)
            streams.append(data + packer.flush() if last else (data + packer.flush(zlib.Z_SYNC_FLUSH))[:-4])
    whole = zopfli.zlib.compress(text, numiterations=1000)[2:-4]
    if last:
        streams.append(whole)
    else:   # one block, not the last, and a stored one's start in its last byte or in one more
        data = bytearray(zopfli.zlib.compress(text, numiterations=1000, blocksplitting=False)[2:-4])
        data[0] &= 0xFE
        streams += [bytes(data), bytes(data) + b"\0"]
    for data in streams:
        if inflate(data if last else data + STORED + b"\x03\x00", before) == text and (best is None or len(data) < len(best)):
            best = data
    assert best is not None
    return best


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--tests", type=Path)
    source.add_argument("--texts", type=Path)
    parser.add_argument("--output", type=Path, default=ROOT / "src" / "core" / "packed_parts.inc")
    args = parser.parse_args()
    try:
        import zopfli.zlib  # noqa: F401
    except ImportError:
        print("generate_packed_parts.py needs zopfli: pip install zopfli", file=sys.stderr)
        return 2
    header = (ROOT / "src" / "core" / "packed_parts.h").read_text(encoding="utf-8")
    enum = re.search(r"enum class KnownPart : uint8_t \{(.*?)\};", header, re.S).group(1)
    names = re.findall(r"^\s*(\w+),", enum, re.M)[:-1]
    if args.texts:
        data = args.texts.read_bytes()
    else:
        with tempfile.TemporaryDirectory() as folder:
            file = Path(folder) / "texts"
            subprocess.run([str(args.tests.resolve()), "--packed-parts", str(file)], check=True)
            data = file.read_bytes()
    parts: list[tuple[bool, int, bytes]] = []
    while data:
        line, data = data.split(b"\n", 1)
        last, after, size = (int(word) for word in line.split())
        parts.append((last == 1, after, data[:size]))
        data = data[size:]
    assert len(parts) == len(names)
    missing = [name for name, part in zip(names, parts) if not part[2]]
    if missing:
        print("no document of tests/packed_parts_tests.inc has " + ", ".join(missing), file=sys.stderr)
        return 1

    table = []
    stream = b""
    before: list[bytes] = []   # with each piece's text that of the pieces it is bound to, which stand before it wherever its data do
    for name, (last, after, text) in zip(names, parts):
        packed = pack(text, last, b"")
        if after != ANY:   # an earlier one: bound to it where that saves enough
            copying = pack(text, last, before[after])
            if len(copying) < len(packed) - 8:
                packed = copying
            else:
                after = ANY
        before.append((b"" if after == ANY else before[after]) + text)
        table.append(f"    {{ {len(text)}, 0x{zlib.crc32(text):08X}, 0x{crc_shift(len(text)):08X}, {len(stream)}, {len(packed)}, "
                     f"{int(last)}, {after} }},   // {name}\n")
        stream += packed
    assert len(stream) < 0x10000
    lines = [", ".join(f"{byte}" for byte in stream[at:at + 32]) for at in range(0, len(stream), 32)]
    args.output.write_text(
        "// SPDX-License-Identifier: Apache-2.0\n"
        "// Generated by scripts/generate_packed_parts.py; do not edit.\n\n"
        f"constexpr PackedPart kPackedParts[] = {{\n{''.join(table)}}};\n\n"
        f"constexpr uint8_t kPackedBytes[{len(stream)}] = {{\n    " + ",\n    ".join(lines) + ",\n};\n", encoding="utf-8")
    print(f"{args.output}: {len(parts)} pieces, {sum(len(part[2]) for part in parts)} bytes in {len(stream)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
