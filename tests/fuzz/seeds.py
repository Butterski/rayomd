#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Seed inputs of the fuzz targets (tests/fuzz/fuzz_targets.h).

  seeds.py generate [--rayomd BUILD/rayomd] [--cjpeg cjpeg]
      Writes the synthetic seeds committed under tests/fuzz/seeds/: PNGs of every colour type the
      engine reads, JPEGs (baseline, 4:2:0, progressive, restarts) and photos (turned by their EXIF, in
      three scans) when cjpeg is given, a TrueType
      and an OpenType/CFF font drawn here (no third-party font data), the CFF table alone, SVGs,
      theme files, Markdown and Mermaid diagrams, words in fonts of a few shaping lookups each, fonts of emoji, and, with --rayomd, PDFs of the reversible
      profile.
  seeds.py collect OUT
      Makes OUT/<target>/ corpora for libFuzzer: the committed seeds (buildpdf's for the other targets
      that take a document as well, the JPEGs among the images for jpeg and photo) plus the repository's Markdown
      (tester.md, docs/**/*.md) and the string literals of the core tests, each Markdown file under a few
      option prefixes of those targets, and the Markdown files up to eight at a time as books within
      -max_len (buildbook).

Only the standard library."""

import argparse
import base64
import hashlib
import json
import pathlib
import re
import shutil
import random
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = pathlib.Path(__file__).resolve().parents[2]
SEEDS = ROOT / "tests" / "fuzz" / "seeds"


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data if isinstance(data, bytes) else data.encode("utf-8"))


# PNG ---------------------------------------------------------------------------------------------

def png_chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)


def png(width, height, color_type, depth, rows, palette=None, trns=None, interlace=0, split_idat=False):
    raw = b"".join(bytes([index % 5]) + row for index, row in enumerate(rows))
    # Filters 0-4 as written; the samples are small, so a wrong unfilter shows in the pixels.
    data = zlib.compress(raw, 9)
    out = b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, depth, color_type, 0, 0, interlace))
    if palette:
        out += png_chunk(b"PLTE", palette)
    if trns is not None:
        out += png_chunk(b"tRNS", trns)
    if split_idat:
        half = len(data) // 2
        out += png_chunk(b"IDAT", data[:half]) + png_chunk(b"IDAT", data[half:])
    else:
        out += png_chunk(b"IDAT", data)
    return out + png_chunk(b"IEND", b"")


def make_pngs():
    w, h = 12, 8
    images = {
        "gray.png": png(w, h, 0, 8, [bytes((x * 20 + y * 7) & 255 for x in range(w)) for y in range(h)]),
        "gray1.png": png(16, 4, 0, 1, [bytes([0b10110011, 0b01011100]) for _ in range(4)]),
        "rgb.png": png(w, h, 2, 8, [bytes(v for x in range(w) for v in (x * 20, y * 30, 128)) for y in range(h)], split_idat=True),
        "rgb16.png": png(4, 3, 2, 16, [bytes(v for x in range(4) for v in (x, 0, y, 0, 9, 9)) for y in range(3)]),
        "rgba.png": png(w, h, 6, 8, [bytes(v for x in range(w) for v in (x * 20, y * 30, 200, (x * y * 9) & 255)) for y in range(h)]),
        "graya.png": png(w, h, 4, 8, [bytes(v for x in range(w) for v in (x * 20, 255 - x * 20)) for y in range(h)]),
        "palette.png": png(8, 4, 3, 8, [bytes(range(y, y + 8)) for y in range(4)], palette=bytes(range(36))),
        "palette4trns.png": png(8, 4, 3, 4, [bytes([0x01, 0x23, 0x45, 0x67]) for _ in range(4)],
                                palette=bytes(range(24)), trns=bytes([0, 128, 255])),
        "rgbtrns.png": png(4, 4, 2, 8, [bytes(v for x in range(4) for v in (x, x, x)) for _ in range(4)], trns=b"\x00\x01\x00\x01\x00\x01"),
        "interlaced.png": png(4, 4, 6, 8, [bytes(16) for _ in range(4)], interlace=1),
    }
    for name, data in images.items():
        write(SEEDS / "image" / name, data)
    return images


# JPEG --------------------------------------------------------------------------------------------

def make_jpegs(cjpeg):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        w, h = 24, 16
        gray = b"P5 %d %d 255\n" % (w, h) + bytes((x * 10 + y * 5) & 255 for y in range(h) for x in range(w))
        color = b"P6 %d %d 255\n" % (w, h) + bytes(v for y in range(h) for x in range(w) for v in (x * 10, y * 15, 90))
        (tmp / "gray.pgm").write_bytes(gray)
        (tmp / "color.ppm").write_bytes(color)
        # Noise at the best quality: blocks full to the last coefficient, long codes, and scans that refine them.
        noise = random.Random(5)
        (tmp / "dense.ppm").write_bytes(b"P6 88 56 255\n" + bytes(min(255, max(0, int(110 + 40 * (x // 9 % 2) + noise.gauss(0, 30 if x > 44 else 3))))
                                                                 for y in range(56) for x in range(88) for _ in range(3)))
        jobs = {
            "gray.jpg": ["-quality", "50", "gray.pgm"],
            "color.jpg": ["-quality", "60", "color.ppm"],
            "color444.jpg": ["-sample", "1x1", "-optimize", "color.ppm"],
            "color411.jpg": ["-sample", "4x1", "-optimize", "color.ppm"],
            "color410.jpg": ["-sample", "4x2", "-optimize", "color.ppm"],
            "progressive.jpg": ["-progressive", "color.ppm"],
            "restart.jpg": ["-restart", "1B", "color.ppm"],
            "dense.jpg": ["-quality", "100", "-sample", "2x2", "dense.ppm"],
            "dense_restart.jpg": ["-quality", "100", "-sample", "2x2", "-restart", "1", "dense.ppm"],
            "dense_progressive.jpg": ["-quality", "100", "-sample", "2x2", "-progressive", "dense.ppm"],
        }
        for name, args in jobs.items():
            data = subprocess.run([cjpeg] + args, cwd=tmp, check=True, capture_output=True).stdout
            write(SEEDS / "image" / name, data)


def make_photos(cjpeg):
    """The colour picture as phones write it: turned by its EXIF, in both byte orders; in three scans; with a profile. The last
    two bytes are the photo target's options."""
    def exif(orientation, order):
        tiff = b"II*\0" + struct.pack("<IHHHIHH", 8, 1, 0x112, 3, 1, orientation, 0) if order == "<" else \
            b"MM\0*" + struct.pack(">IHHHIHH", 8, 1, 0x112, 3, 1, orientation, 0)
        body = b"Exif\0\0" + tiff + bytes(4)
        return b"\xff\xe1" + struct.pack(">H", len(body) + 2) + body
    color = (SEEDS / "image" / "color.jpg").read_bytes()
    whole = (SEEDS / "image" / "color444.jpg").read_bytes()
    profile = b"ICC_PROFILE\0\1\1" + bytes(16)
    profile = b"\xff\xe2" + struct.pack(">H", len(profile) + 2) + profile
    write(SEEDS / "photo" / "turned6.jpg", color[:2] + exif(6, ">") + color[2:] + b"\x85\x69")
    write(SEEDS / "photo" / "turned3.jpg", whole[:2] + exif(3, "<") + profile + whole[2:] + b"\x42\x50")
    write(SEEDS / "photo" / "turned7.jpg", whole[:2] + exif(7, ">") + whole[2:] + b"\xfe\x7f")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        (tmp / "color.ppm").write_bytes(b"P6 24 16 255\n" + bytes(v for y in range(16) for x in range(24) for v in (x * 10, y * 15, 90)))
        (tmp / "scans").write_text("0;\n1;\n2;\n")
        data = subprocess.run([cjpeg, "-scans", "scans", "-optimize", "color.ppm"], cwd=tmp, check=True, capture_output=True).stdout
        (tmp / "wide.ppm").write_bytes(b"P6 32 16 255\n" + bytes(v for y in range(16) for x in range(32) for v in (x * 7, y * 15, 90)))
        twelve = subprocess.run([cjpeg, "-sample", "2x2,2x2,2x2", "-scans", "scans", "-optimize", "wide.ppm"], cwd=tmp, check=True,
                                capture_output=True).stdout
    write(SEEDS / "photo" / "scans.jpg", data + b"\x45\x6a")
    restart = (SEEDS / "image" / "dense_restart.jpg").read_bytes()
    write(SEEDS / "photo" / "rows.jpg", restart + b"\x5d\x12")
    # Twelve blocks an MCU, which a file of three scans may have and its turned one of a single scan not.
    write(ROOT / "tests" / "fuzz" / "regressions" / "photo" / "twelve_blocks.jpg", twelve[:2] + exif(3, ">") + twelve[2:] + b"\x42\x40")
    # RGB samples, says a marker behind a picture whose chroma has half the size.
    adobe = b"\xff\xee\0\x0eAdobe\0\x64\0\0\0\0\0"
    write(ROOT / "tests" / "fuzz" / "regressions" / "photo" / "adobe_after_scan.jpg", color[:2] + exif(6, "<") + color[2:-2] + adobe + b"\xff\xd9\x85\x6a")
    write(SEEDS / "photo" / "adobe.jpg", color[:-2] + b"\xff\xd9\x45\xea")
    # Its last scan once more: the rows of the component are written already.
    last = data.rindex(b"\xff\xda")
    write(ROOT / "tests" / "fuzz" / "regressions" / "photo" / "component_twice.jpg", data[:-2] + data[last:] + b"\x45\x6a")


# Fonts -------------------------------------------------------------------------------------------

def checksum(data):
    data += b"\0" * (-len(data) % 4)
    return sum(struct.unpack(">%dI" % (len(data) // 4), data)) & 0xFFFFFFFF


def sfnt(version, tables):
    tags = sorted(tables)
    count = len(tags)
    power = 1 << (count.bit_length() - 1)
    header = struct.pack(">IHHHH", version, count, power * 16, power.bit_length() - 1, count * 16 - power * 16)
    offset = 12 + 16 * count
    directory = b""
    body = b""
    for tag in tags:
        data = tables[tag]
        directory += struct.pack(">4sIII", tag.encode("latin-1"), checksum(data), offset + len(body), len(data))
        body += data + b"\0" * (-len(data) % 4)
    return header + directory + body


def name_table(family):
    records = [(1, family), (2, "Regular"), (4, family + " Regular"), (6, family.replace(" ", "") + "-Regular")]
    strings = b""
    entries = b""
    for name_id, text in records:
        encoded = text.encode("utf-16-be")
        entries += struct.pack(">HHHHHH", 3, 1, 0x409, name_id, len(encoded), len(strings))
        strings += encoded
    return struct.pack(">HHH", 0, len(records), 6 + 12 * len(records)) + entries + strings


def cmap_table(mapping):
    """Format 4 (3,1) and format 12 (3,10) of {code point: glyph}."""
    bmp = sorted(cp for cp in mapping if cp <= 0xFFFF)
    segments = []
    for cp in bmp:
        if segments and segments[-1][1] == cp - 1 and mapping[cp] - cp == segments[-1][2]:
            segments[-1][1] = cp
        else:
            segments.append([cp, cp, mapping[cp] - cp])
    segments.append([0xFFFF, 0xFFFF, 1])
    n = len(segments)
    power = 1 << (n.bit_length() - 1)
    f4 = b"".join(struct.pack(">H", s[1]) for s in segments) + b"\0\0"
    f4 += b"".join(struct.pack(">H", s[0]) for s in segments)
    f4 += b"".join(struct.pack(">h", ((s[2] + 0x8000) & 0xFFFF) - 0x8000) for s in segments)
    f4 += b"\0\0" * n
    f4 = struct.pack(">HHHHHHH", 4, 14 + len(f4), 0, 2 * n, 2 * power, power.bit_length() - 1, 2 * n - 2 * power) + f4
    groups = [(cp, cp, g) for cp, g in sorted(mapping.items())]
    f12 = struct.pack(">HHIII", 12, 0, 16 + 12 * len(groups), 0, len(groups))
    f12 += b"".join(struct.pack(">III", *group) for group in groups)
    header = struct.pack(">HH", 0, 2) + struct.pack(">HHI", 3, 1, 4 + 16) + struct.pack(">HHI", 3, 10, 4 + 16 + len(f4))
    return header + f4 + f12


def head_table(loca_format, bbox):
    return struct.pack(">IIIIHHqqhhhhHHhhh", 0x00010000, 0x00010000, 0, 0x5F0F3CF5, 3, 1000, 0, 0,
                       *bbox, 0, 8, 2, loca_format, 0)


def hhea_table(metrics):
    return struct.pack(">IhhhHhhhhhhhhhhhH", 0x00010000, 800, -200, 0, max(a for a, _ in metrics), 0, 0, 900,
                       1, 0, 0, 0, 0, 0, 0, 0, len(metrics))


def os2_table():
    data = struct.pack(">HhHHH", 4, 500, 400, 5, 0) + b"\0" * 48
    data += b"FUZZ" + struct.pack(">HHH", 0x40, 0x20, 0xFFFF)
    data += struct.pack(">hhhHH", 800, -200, 90, 1000, 250) + b"\0" * 8 + struct.pack(">hhHHH", 500, 700, 0, 32, 0)
    return data


def post_table():
    return struct.pack(">IIhhIIIII", 0x00030000, 0, -100, 50, 0, 0, 0, 0, 0)


def glyph_simple(contours):
    """A glyph of on-curve and off-curve points: [[(x, y, on), ...], ...]."""
    points = [p for contour in contours for p in contour]
    xs = [p[0] for p in points]
    ys = [p[1] for p in points]
    out = struct.pack(">hhhhh", len(contours), min(xs), min(ys), max(xs), max(ys))
    end = -1
    for contour in contours:
        end += len(contour)
        out += struct.pack(">H", end)
    out += struct.pack(">H", 0)
    out += bytes(1 if p[2] else 0 for p in points)
    x = y = 0
    dx = b""
    dy = b""
    for px, py, _ in points:
        dx += struct.pack(">h", px - x)
        dy += struct.pack(">h", py - y)
        x, y = px, py
    return out + dx + dy


def glyph_composite(components):
    """[(glyph, dx, dy, scale or None)]."""
    out = struct.pack(">hhhhh", -1, 0, -200, 700, 900)
    for index, (glyph, dx, dy, scale) in enumerate(components):
        flags = 0x0001 | 0x0002 | (0x0020 if index + 1 < len(components) else 0) | (0x0008 if scale else 0)
        if index == 0:
            flags |= 0x0200
        out += struct.pack(">HHhh", flags, glyph, dx, dy)
        if scale:
            out += struct.pack(">h", int(scale * 16384))
    return out


def make_truetype():
    box = glyph_simple([[(50, 0, 1), (550, 0, 1), (550, 700, 1), (50, 700, 1)], [(150, 100, 1), (150, 600, 1), (450, 600, 1), (450, 100, 1)]])
    square = glyph_simple([[(60, 0, 1), (500, 0, 1), (500, 650, 1), (60, 650, 1)]])
    curvy = glyph_simple([[(50, 0, 1), (300, 0, 0), (550, 0, 1), (550, 300, 0), (300, 500, 1), (50, 300, 0)]])
    dot = glyph_simple([[(0, 750, 1), (120, 750, 1), (120, 870, 1), (0, 870, 1)]])
    glyphs = [box, square, curvy, b"", dot,
              glyph_composite([(1, 0, 0, None), (4, 100, 0, None), (4, 300, 0, None)]),   # Ä
              glyph_composite([(2, 0, 0, 0.5), (5, 0, 0, None)])]                           # nested composite
    mapping = {0x20: 3, 0xC4: 5, 0xD6: 6, 0x2D9: 4, 0x1F600: 2}
    for cp in range(0x21, 0x7F):
        mapping[cp] = 1 if cp < 0x60 else 2
    for cp in (0x3B1, 0x3B2, 0x41F, 0x4E2D, 0x2705):
        mapping[cp] = 2
    glyf = b""
    loca = []
    for glyph in glyphs:
        loca.append(len(glyf))
        glyf += glyph + b"\0" * (-len(glyph) % 4)
    loca.append(len(glyf))
    metrics = [(600, 50), (560, 60), (600, 50), (300, 0), (150, 0), (600, 50), (600, 50)]
    tables = {
        "head": head_table(1, (0, -200, 700, 900)),
        "hhea": hhea_table(metrics),
        "maxp": struct.pack(">IHHHHHHHHHHHHHH", 0x00010000, len(glyphs), 64, 4, 64, 4, 2, 0, 0, 0, 0, 0, 0, 3, 2),
        "OS/2": os2_table(),
        "hmtx": b"".join(struct.pack(">Hh", a, l) for a, l in metrics),
        "cmap": cmap_table(mapping),
        "loca": b"".join(struct.pack(">I", o) for o in loca),
        "glyf": glyf,
        "name": name_table("RayoMD Fuzz Sans"),
        "post": post_table(),
    }
    return sfnt(0x00010000, tables)


def cff_int(value):
    if -107 <= value <= 107:
        return bytes([value + 139])
    if 108 <= value <= 1131:
        value -= 108
        return bytes([(value >> 8) + 247, value & 255])
    if -1131 <= value <= -108:
        value = -value - 108
        return bytes([(value >> 8) + 251, value & 255])
    return b"\x1c" + struct.pack(">h", value)


def dict_int(value):
    return b"\x1d" + struct.pack(">i", value)   # 5 bytes, so offsets do not change the size


def cff_index(items):
    if not items:
        return b"\0\0"
    offsets = [1]
    for item in items:
        offsets.append(offsets[-1] + len(item))
    size = 1 if offsets[-1] < 256 else 2 if offsets[-1] < 65536 else 4
    out = struct.pack(">HB", len(items), size)
    for offset in offsets:
        out += offset.to_bytes(size, "big")
    return out + b"".join(items)


def charstring(*ops):
    out = b""
    for op in ops:
        if isinstance(op, int):
            out += cff_int(op)
        else:
            out += op
    return out


def make_cff():
    RMOVETO, RLINETO, HLINETO, VLINETO, RRCURVETO, CALLSUBR, RETURN, ENDCHAR, CALLGSUBR, HSTEM, HINTMASK = (
        b"\x15", b"\x05", b"\x06", b"\x07", b"\x08", b"\x0a", b"\x0b", b"\x0e", b"\x1d", b"\x01", b"\x13")
    local_subrs = [charstring(0, 650, RLINETO, RETURN)]
    global_subrs = [charstring(440, HLINETO, RETURN)]
    glyphs = [
        charstring(600, 50, 0, RMOVETO, 500, HLINETO, 700, VLINETO, -500, HLINETO, ENDCHAR),        # .notdef, with width
        charstring(60, 0, RMOVETO, -107, CALLGSUBR, -107, CALLSUBR, -440, HLINETO, ENDCHAR),        # subroutines
        charstring(0, 100, HSTEM, 50, 0, RMOVETO, HINTMASK, b"\x80", 200, 0, 250, 300, 0, 200, RRCURVETO,
                   -250, 0, -250, 0, 0, -200, RRCURVETO, ENDCHAR),                                   # hints, curves
        charstring(ENDCHAR),                                                                        # space
        charstring(0, 750, RMOVETO, 120, HLINETO, 120, VLINETO, -120, HLINETO, ENDCHAR),
    ]
    names = [b"RayoMDFuzzCFF"]
    strings = []

    def build(private_offset, charstrings_offset, private_size):
        top = (dict_int(0) + dict_int(-200) + dict_int(700) + dict_int(900) + b"\x05"
               + dict_int(charstrings_offset) + b"\x11" + dict_int(private_size) + dict_int(private_offset) + b"\x12")
        return top

    private = cff_int(0) + b"\x14" + cff_int(0) + b"\x15" + dict_int(len(cff_int(0) + b"\x14" + cff_int(0) + b"\x15") + 6) + b"\x13"
    header = b"\x01\x00\x04\x04"
    top_size = len(cff_index([build(0, 0, 0)]))
    prefix = header + cff_index(names)
    after_top = len(prefix) + top_size
    strings_index = cff_index(strings)
    global_index = cff_index(global_subrs)
    charstrings_offset = after_top + len(strings_index) + len(global_index)
    charstrings_index = cff_index(glyphs)
    private_offset = charstrings_offset + len(charstrings_index)
    top = cff_index([build(private_offset, charstrings_offset, len(private))])
    assert len(top) == top_size
    return prefix + top + strings_index + global_index + charstrings_index + private + cff_index(local_subrs), len(glyphs)


def make_opentype(cff, glyph_count):
    metrics = [(600, 50), (560, 60), (600, 50), (300, 0), (150, 0)]
    mapping = {0x20: 3, 0x2D9: 4, 0x4E2D: 2}
    for cp in range(0x21, 0x7F):
        mapping[cp] = 1 if cp < 0x60 else 2
    tables = {
        "CFF ": cff,
        "head": head_table(0, (0, -200, 700, 900)),
        "hhea": hhea_table(metrics),
        "maxp": struct.pack(">IH", 0x00005000, glyph_count),
        "OS/2": os2_table(),
        "hmtx": b"".join(struct.pack(">Hh", a, l) for a, l in metrics),
        "cmap": cmap_table(mapping),
        "name": name_table("RayoMD Fuzz CFF"),
        "post": post_table(),
    }
    return sfnt(0x4F54544F, tables)


# Text seeds --------------------------------------------------------------------------------------

SVG_BASIC = """<?xml version="1.0" encoding="UTF-8"?>
<!-- Every feature RayoMD's converter draws, once. -->
<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="200" height="120" viewBox="0 0 200 120">
  <style>.accent { fill: #0b3d91; stroke-width: 2 } #t { font-weight: bold } rect.box { opacity: 0.8 }</style>
  <defs>
    <linearGradient id="g" x1="0" y1="0" x2="1" y2="0" gradientTransform="rotate(10)">
      <stop offset="0" stop-color="red"/><stop offset="0.5" stop-color="#0f0" stop-opacity="0.5"/><stop offset="1" stop-color="rgb(0,0,255)"/>
    </linearGradient>
    <clipPath id="c"><circle cx="50" cy="50" r="40"/></clipPath>
    <g id="mark"><path d="M0 0 L10 0 L5 8 Z"/></g>
  </defs>
  <rect class="box" x="5" y="5" width="90" height="50" rx="6" fill="url(#g)" stroke="black" stroke-dasharray="4 2"/>
  <g transform="translate(100 10) scale(0.8) skewX(10)" clip-path="url(#c)">
    <circle cx="40" cy="40" r="30" class="accent" fill-opacity="0.5"/>
    <ellipse cx="60" cy="30" rx="20" ry="10" fill="none" stroke="#333" stroke-linejoin="round" stroke-linecap="square"/>
  </g>
  <path d="M10 80 h20 v10 H10 z m40 0 c10 -10 20 10 30 0 s10 10 20 0 q5 -10 10 0 t10 0 a10 5 30 1 0 15 5 l5 5" fill="none" stroke="purple" fill-rule="evenodd"/>
  <polyline points="120,80 130,90 140,80 150,90" fill="none" stroke="orange" stroke-width="3" stroke-miterlimit="2"/>
  <polygon points="160,80 180,80 170,100"/>
  <line x1="0" y1="118" x2="200" y2="118" stroke="gray"/>
  <use xlink:href="#mark" x="180" y="10"/>
  <text id="t" x="10" y="70" font-size="12" font-family="sans-serif" text-anchor="start">SVG text <tspan dy="2" fill="red">span</tspan> é中</text>
  <text x="190" y="110" text-anchor="end" transform="rotate(-5 190 110)">end</text>
</svg>
"""

THEMES = {
    "full.theme": """# Every key ParseTheme knows.
font = tiny.ttf
font-bold = tiny.otf
font-italic = tiny.ttf
font-bold-italic = tiny.otf
logo = rgba.png
heading-color = #0B3D91
link-color = #c00
accent-color = "#123456"
header-left = {title}
header-center = "{logo}"
header-right = {author} · {date}
footer-left = {subject}
footer-center = {page} / {pages}
footer-right = Confidential — ünïcödé 中文
cover = yes
--rayo-fg = #101010
--rayo-muted = #777
--rayo-line = #202020
--rayo-surface = #EEF3FB
--rayo-surface-alt = "#F2F2F2"
--rayo-border = #0B3D91
--rayo-note = #FFF5AD
--rayo-accent = #F2A900
--rayo-critical = #C00
--rayo-series-1 = #0B3D91
--rayo-series-8 = #F2A900
""",
    "minimal.theme": "; a comment\nheading-color = #000000\ncover = no\n",
    "logo.theme": "logo = basic.svg\nheader-center = {logo}\nfooter-center = Page {page} of {pages}\ncover = true\n",
}

MARKDOWN = {
    "images.md": """# Images

![rgba](rgba.png) ![rgb](rgb.png) ![gray](gray.png)

![palette](palette4trns.png "a title")

![jpeg](color.jpg)

![svg](basic.svg) ![svg with an image](image.svg)

![sub](sub/graya.png) ![outside](../outside.png) ![absolute](/etc/passwd) ![missing](missing.png)

![url](https://example.com/x.png) ![data](data:image/png;base64,AAAA)

<p align="center"><img src="rgb.png" width="40"> <img src="gray.jpg" height="20" alt="g"></p>

[![linked](rgba.png)](https://example.com)

[logo]: rgba.png
![ref][logo]
""",
    "features.md": """---
title: Fuzz features
author: RayoMD
lang: de
---

[TOC]

# Heading *one*

## Heading `two` {#custom}

Paragraph with **bold**, *italic*, ~~strike~~, `code`, <u>under</u>, <mark>mark</mark>, H<sub>2</sub>O, x<sup>2</sup>,
a [link](https://example.com "t"), <https://auto.example>, www.example.com, mail@example.com, &copy; &rarr; &#x1F600;.
A footnote[^1] and a [reference][ref] and [shortcut].

[^1]: The note, with **bold**.
[ref]: https://example.com/ref
[shortcut]: #heading-one

> [!NOTE]
> An alert with a list:
> - a
>   - b

1. one
2. two
   - [ ] task
   - [x] done

| Left | Center | Right |
|:-----|:------:|------:|
| a | `b` | $x^2$ |
| ✅ done | ❌ no | ⚠️ |

```python
def f(x):  # comment
    return "s" + str(x)
```

```js
const a = `t${1}`; // c
```

```
plain
```

Inline math $\\frac{a}{b} + \\sqrt{x}$ and display:

$$
\\sum_{i=1}^{n} i = \\frac{n(n+1)}{2} \\quad \\begin{pmatrix} a & b \\\\ c & d \\end{pmatrix}
$$

<details><summary>Sum</summary>

Hidden *text*.

</details>

<div align="right">Right aligned</div>

<!-- comment -->

---

Line<br>break and a hard  
break.

<table><tr><th>H</th></tr><tr><td>cell</td></tr></table>

<a id="anchor"></a>
[to anchor](#anchor)
""",
    "diagrams.md": """# Diagrams

```mermaid
flowchart LR
    A[Start] -->|yes| B{Choice}
    B --> C((End))
    subgraph S [Group]
        D --> E
    end
    C -.-> D
```

> ```mermaid
> sequenceDiagram
>     Alice->>+Bob: Hi
>     Bob-->>-Alice: Hello
> ```

- ```mermaid
  pie title Share
      "A" : 2
      "B" : 3
  ```

```mermaid
xychart-beta
    bar [1, 2]
```

```mermaid
graph TD
    a --
```
""",
    # Ends in "Z": Obsidian's dialect. Its embeds name the notes of NOTES, which the harness copies
    # into the scratch folder that holds the document (fuzz_env.cpp).
    "embeds.md": """# Embeds

![[note-a]]

Text before
![[note-b#Part two]]
![[note-b#^blk]]

- item
  ![[note-a]]

![[note-cycle]]

![[missing]] and [linked](note-a.md) and [[note-b]].
Z""",
    # Ends in "Z" (0x5A): Obsidian's dialect, heading numbers 3 deep, a page before each h2 (fuzz_public.cpp).
    "obsidian.md": """---
title: Vault
---

# Note

## Part ==one==

> [!tip]- A *custom* title
> Text with [[Other#Part|alias]], [[#Part one]], [[#^block]] and ==mark %%hidden%%==.
> > [!bug]
> > Nested.

> [!quote] Title only

%%
A comment over lines with [[links]]
%%

![[rgba.png|40]]

Inline ![[gray.jpg|20x10]] and ![[Other]] and `[[code]]` and $a==b$.

| A | B |
|---|---|
| [[x\\|y]] | ==z== |

```
[[fenced]] ==text==
```

[[_TOC_]]

%%unclosed
Z""",
    # Text from the right in and around text from the left, images among text, tables wider than a page, long paths.
    "ways.md": """# \u05e9\u05dc\u05d5\u05dd `x` $a$

\u05e4\u05e1\u05e7\u05d4 ![rgba](rgba.png "t") and `--an-option a/long/path/to/a-file.txt`[^1].

> English ![gone](missing.png)
>
> - \u0639\u0646\u0635\u0631 ![svg](basic.svg)
>   1000. one
>   1001. \u0627\u062b\u0646\u0627\u0646 [go ![rgb](rgb.png) on](https://e.org/a/b/c/d/e/f/g/h)
> - *item*

> [!TIP]
> \u05e2\u05e6\u05d4 <img src="gray.jpg" width="20" height="10" alt="&lt;g"> <a href="https://e.org"><img src=rgb.png></a>

| \u05e2\u05de\u05d5\u05d3\u05d4 | extraordinarily | <b>internationalization</b> | [`a`](x) | 5 | 6 | ![rgba](rgba.png) |
|---|--:|:-:|---|--:|---|---|
| a | 1 480 KB | 0123456789abcdef0123456789abcdef0123 | https://example.com/a/long/path/index.html | 12 ms | \u6f22\u5b57 | ![w](color.jpg) c |
| more than sixty bytes of words, which makes this a cell of sentences | | $x$ | \u05d0 | 1 | <br> | |

[^1]: \u05d4\u05e2\u05e8\u05d4 ![gray](gray.png)

![](rgba.png) \u2705 ![[rgb.png]] z""",
    # What orders and joins the letters: numbers, brackets, marks, signs of direction, links, code and notes among them; words longer
    # than a line and than what is shaped at once; tables, quotes and contents from the right (native_rtl.md).
    "right.md": """---
lang: fa
dir: rtl
---
[TOC]

# \u0633\u0644\u0627\u0645 (PDF 1.7) $x$[^1]

\u0645\u06cc\u200c\u0634\u0648\u062f \u0645\u06cc&zwnj;\u0631\u0648\u062f C++&lrm; +98 21 \u06f1\u06f2\u066b\u06f5 [a (\u0628) c](https://e.org/a) **\u0628\u0650\u0633\u0652**\u0645\u0650 `x = "\u0644\u0627"` <u>\u062c</u>H<sub>\u06f2</sub>
\u2066a \u05d0\u2069 \u202e\u0627bc\u202c \u2067\u2067\u2067 \u061c1-2 \u0622\u0627\u0653 \u0644\u0651\u064e\u0627\u064b \ufefb \ufb2a \u05e9\u05c1\u05b8 \U0001F600 \ufffd

"""
    + "\u0633\u0644\u0627" * 90 + " " + "\u0628\u064e\u0651" * 400 + " (" + "\u05d0" * 40 + "\u064b" * 40 + """

1. \u0628
2. b
   - \u0628 \u06f1

     > \u0628[^2] c
- [x] \u0628

| \u0628 | b | <p dir="ltr">\u0628</p> |
|---|:-:|---|
| \u0628 `b` | \u06f1 | $y$ |
| \u0644\u0651\u064e """ + "\u064a\u064d\u0644\u0651\u064e " * 30 + """| b | |

```py
# \u0628 b
x = "\u0628" + 1
```

<div dir="ltr">

\u0628 b

</div>

![\u0628 1](gone.png)

[^1]: \u0628 b.
[^2]: b \u0628[^1].
""",
    # Starts with "#" (0x23: black text and hidden tags) and ends in "Z" (Obsidian's dialect).
    "tags.md": """#start tags #a/b-c_d #1984 #y1984 a#b http://x/#frag
# Heading #h

- [ ] task #todo and `#code` and $#math$ and [[note|alias #in]] %% #hidden %%
    #indented after text

    #indented code

```
#fenced
```

$$
#display
$$

#\u017Cółw #a #b
%% #open
#inside
%% #after ==mark== [[link]] <span style="color:#c39">c</span>
Z""",
}

# Notes that embeds.md embeds (note embeds, embeds.h), copied into the buildpdf target's scratch
# folder beside its document.
NOTES = {
    "note-a.md": "---\ntags: a\n---\n# Note A\n\nText[^1] with ![rgba](rgba.png).\n\n[^1]: A's note.\n",
    "note-b.md": "# B\n\n## Part one\n\nOne.\n\n## Part two\n\nTwo ==marked==.\n\nBlock text ^blk\n\n# After\n",
    "note-cycle.md": "Cycle\n\n![[note-cycle-2]]\n",
    "note-cycle-2.md": "Back\n\n![[note-cycle]]\n\n![[doc]]\n",
}

# The targets that take BuildPdf's input: two option bytes and a document.
DOCUMENT_TARGETS = ["buildpdf", "buildepub", "builddocx", "buildodt", "buildhtml", "buildpng"]
OPTION_PREFIXES = [b"\x01\x00", b"\x00\x01", b"\x87\x10", b"\x25\x22", b"\x40\x04", b"\x13\x08", b"\xf2\x51", b"\x00\xc3"]


# The buildhtml target's own seed: HTML ids that meet the page's (a glyph's, a note's, a file's, "id."),
# with quotes and bytes a parser would change, headings of one anchor and of none, and links to all.
HTML_ANCHORS = (
    b"# fn 1\n\n## Same\n\n## Same\n\n## !!!\n\n<a id=\"g.1-120\"></a>\n\n$x$ [a](#g.1-120)[^n] [b](#fn-1) [c](#same-1)\n\n"
    b"<a id='x\" y&lt;'></a>\n\n[d](#x%22%20y%3C) [e](#section) [f](#top) [g](other.md#x) [h](index.html#y)\n\n"
    b"<a id=\"id.0\"></a>\n\n<h2 id=\"file.2\">Two</h2>\n\n<a id=\"t&#9;s\"></a>\n\n[i](#t%09s) [j](#id.0) [k](#file.2)\n\n"
    b"[^n]: Note $\\frac{1}{2}$[^m].\n[^m]: More.\n")


def make_text_seeds(images):
    write(SEEDS / "svg" / "basic.svg", SVG_BASIC)
    image_svg = ('<svg xmlns="http://www.w3.org/2000/svg" width="40" height="20">'
                 '<image href="data:image/png;base64,%s" width="20" height="20"/>'
                 '<image x="20" href="data:image/png;base64,%s" width="20" height="20" preserveAspectRatio="none"/></svg>\n'
                 % (base64.b64encode(images["rgba.png"]).decode(), base64.b64encode(images["palette.png"]).decode()))
    write(SEEDS / "svg" / "image.svg", image_svg)
    for name, text in THEMES.items():
        write(SEEDS / "theme" / name, text)
    for name, text in NOTES.items():
        write(SEEDS / "notes" / name, text)
    for name, text in MARKDOWN.items():
        for index, prefix in enumerate(OPTION_PREFIXES[:4]):
            # The other DOCUMENT_TARGETS replay these too (replay_main.cpp, collect).
            write(SEEDS / "buildpdf" / ("%s.%d" % (name, index)), prefix + text.encode("utf-8"))
    for name, text in TAGGED_MARKDOWN.items():
        for index, prefix in enumerate(TAGGED_PREFIXES):
            write(SEEDS / "buildpdf" / ("%s.%d" % (name, index)), prefix + text.encode("utf-8"))
    for name, text in FORMULAS.items():
        write(SEEDS / "math" / name, text)
    for name, text in DECKS.items():
        for index, prefix in enumerate(DECK_PREFIXES):
            write(SEEDS / "builddeck" / ("%s.%d" % (name, index)), prefix + text.encode("utf-8"))
    for index, prefix in enumerate(OPTION_PREFIXES[:2]):
        write(SEEDS / "buildhtml" / ("anchors.md.%d" % index), prefix + HTML_ANCHORS)
    for name, text in ODT_MARKDOWN.items():
        for index, prefix in enumerate(OPTION_PREFIXES[:2]):
            write(SEEDS / "buildodt" / ("%s.%d" % (name, index)), prefix + text.encode("utf-8"))


# Tagged PDFs of the buildpdf target: every kind of link into the document, notes with headings and formulas, formulas in
# each kind of block, a header row that is repeated; the second's first byte sets its notes at the foot of the pages.
# The options: PDF/UA-1 with a table of contents, PDF/UA-2 with one, PDF/UA-2 and PDF/A-4, the same with the source.
TAGGED_MARKDOWN = {
    "tagged.md": "# T $x^2$\n\n[TOC]\n\n## Same\n\n## Same\n\n[a](#same-1) [b $y$](#same) [c](#spot) [d](#top) [e](#nope) [f](https://a.b/)\n\n"
        "One[^n], two[^n].[^m]\n\n<a id=\"spot\"></a>\n\n> $$\\frac{a}{b}$$\n>\n> - $x^2$\n\n- [x] $\\ce{H2O}$\n\n[^n]: # In a note $z$\n\n    [g](#same)\n[^m]: $x^2$\n",
    "tagged-foot.md": "h[^n]\n\n<a id=\"at end\"></a>\n\n| $a$ | b[^n] |\n|---|---|\n" + "| [x](#h) | $\\sqrt{b}$ |\n" * 70
        + "\n[^n]: $a$ and\n\n    - [y](#at%20end)\n\n<a id=\"last\"></a>\n",
}
TAGGED_PREFIXES = [b"\x80\x08", b"\x80\x88", b"\x25\x8c", b"\x00\xbc"]


# TeX of the math target: what the words and the MathML of a formula have a form for.
FORMULAS = {
    "scripts.tex": "\\hat{x}_i^{2'} \\overline{AB}^{n+1} {}^{14}C f'' x^* 90^\\circ {ab}_{c_d} \\widehat{xy} \\underbrace{a+b}_{c} \\overbrace{z}",
    "operators.tex": "\\sum_{i=1}^{n} i^2 + \\int\\limits_a b \\lim_{x\\to 0^+} \\sin^2 x - \\log_2 8 \\max_{x \\in A} f \\prod^k \\not= \\not\\sim",
    "fractions.tex": "\\frac{1}{k^2} \\binom{n+1}{k} {n \\atop k} \\sqrt[n]{\\frac12} \\sqrt[3]{x} \\left[ \\frac{a}{b} \\middle| c \\right) \\cfrac{1}{2}",
    "arrays.tex": "\\begin{pmatrix} a, b & \\\\ 1 & 2 \\end{pmatrix}^T \\begin{cases} 1 & x>0 \\\\ 0 \\end{cases} \\begin{aligned} a &= b \\tag{1} \\\\ c \\end{aligned} \\tag{2}",
    "letters.tex": "\\mathbf{12x} \\mathbb{R} \\mathcal{L} \\Omega \\text{if $q$ \u017c < \" &} 1.5 \\boxed{x} \\cancel{y} \\xrightarrow[a]{b} \\overset{!}{=} \\phantom{z}",
    "unknown.tex": "\\ce{H2O} \\begin{foo} a \\end{foo} \\right \\limits \\over { \\frac",
}


# Decks for the builddeck target, each in the three syntaxes its first byte chooses; `src` slides are read
# from the scratch folder, which has NOTES.
DECKS = {
    "marp.md": "---\nmarp: true\ntheme: gaia\nclass: [lead, invert]\npaginate: true\nheader: '**H**'\nsize: 4:3\n---\n<!-- _paginate: skip -->\n"
        "# <!-- fit --> Title\n\n![bg left:40%](rgba.png) ![bg contain](basic.svg)\n\n---\n<!--\nbackgroundColor: '#123'\n_color: white\n-->\n\n"
        "one\ntwo[^1]\n\n![w:200 h:3em a](color.jpg)\ncaption\n\n- a\n  - b `c`\n- [x] d\n\n---\n\n$$\\frac{a}{b}$$\n\n| a | b |\n|---|---|\n| $x$ | 2 |\n\n"
        "```cpp\nint x; // y\n```\n\n<!-- a note -->\n\n[^1]: Note[^2].\n[^2]: Other.\n\n***\n<!-- headingDivider: 2 -->\n## A\n## B\n\n[1](#1) [A](#a)\n",
    "slidev.md": "---\ntheme: seriph\naspectRatio: 4/3\ncanvasWidth: 800\ncolorSchema: dark\nbackground: rgba.png\ndefaults:\n  layout: center\n---\n# T\n\n"
        "<Toc maxDepth=\"2\"/>\n\n---\nlayout: two-cols-header\nzoom: 0.6\n---\nover\n::left::\n\n<v-click @x=\"1\">\n\n- l\n\n</v-click>\n\n::right::\n\n"
        "```mermaid {scale: 0.8}\ngraph TD; A-->B\n```\n\n::bottom::\nb\n\n---\nsrc: note-a.md#1-\n---\n\n---\nsrc: note-cycle.md\n---\n\n---\n\n"
        "```yaml\nlayout: image-right\nimage: basic.svg\nbackgroundSize: 50% auto\n```\n\n[2](/2) <Link to=\"3\" title=\"t\"/>\n\n````md magic-move\n```js\na\n```\n```js\nb\n```\n````\n\n"
        "<!-- note -->\n\n---\nlayout: iframe-left\nurl: https://a.b\nhide: false\n---\n\n---\nlayout: end\n---\n",
    "plain.md": "# One\n\ntext\n\n## Two\n\n" + "- item\n" * 40 + "\n<!-- open\n\n```\n---\n",
    "right.md": "---\nlang: ar\nheader: '\u0628 1'\nfooter: b\npaginate: true\n---\n# \u0633\u0644\u0627\u0645 (b)[^1]\n\n\u0628 `b \u0628` **\u0644\u0627** $x$\n\n---\n\n"
        + "- \u0628\n  - b \u0628\n1. \u06f1\n" * 12 + "\n---\n\n> \u0628\n\n| \u0628 | b |\n|---|--:|\n| \u0644\u0651\u064e\u064a\u064d | " + "\u0628" * 200
        + " |\n\n```\n# \u0628 b\n```\n\n![bg left](rgba.png)\n\n[^1]: \u0628 b\n",
}

DECK_PREFIXES = [b"\x00\x00", b"\x10\x11", b"\x20\x24"]


# For the buildodt target alone: what ODF's lists may not hold inside of them, in notes and in
# quotes; formulas of every construct, whose StarMath and MathML nest alike.
ODT_MARKDOWN = {
    "lists.md": "3. three\n4. four\n\n   | a | b |\n   |---|---|\n   | c[^n] | d |\n\n   after\n   - x\n\n     > - boxed\n     >\n     >   "
                "| e | f |\n     >   |---|---|\n     >   | g | h |\n\n     $$y^2$$\n   - z\n5. five\n\n- [x] done\n\n  ```diff\n  + a\n  ```\n\n"
                "<ol start=\"-2\"><li>minus</li></ol>\n\n[^n]: Note[^m].\n\n    1. in a note\n\n       > # quoted\n\n[^m]: Other.\n",
    "math.md": "# $\\hat{a}^{12^2}$[^n]\n\n$\\left. \\frac{\\binom{n}{k}}{\\sqrt[3]{x}} \\middle| \\begin{cases} a & b \\\\ c \\end{cases} \\right\\}$ "
               "$\\underbrace{\\overbrace{x}^y}_z \\cancel{\\boxed{\\text{if $q$ \" #}}} \\vphantom{x} f''_i$ "
               "$$\\begin{aligned} a &= \\sum\\limits_i^n i \\tag{1} \\\\ &\\not= \\mathbb{R} \\mathcal{L} \\xrightarrow[a]{b} "
               "\\overset{!}{=} \\end{aligned}$$ text\n\n[^n]: $|x|$\n",
}

# Books for the buildbook target: files separated by NUL bytes, named f0.md to f7.md (every third
# in sub/), a file beginning with \x01 a part titled by the rest. The scratch folder holds the
# image seeds, not sub/: links.book's rgba.png shows in f1.md and fails in sub/f2.md. The input's
# last byte chooses options (DocumentOptions): toc.book's "Z" turns on Obsidian's dialect.
BOOKS = {
    "links.book": [
        "# One\n\nSee [two](f1.md#second), [three](sub/f2.md), [a missing one](f9.md) and [here](#one).[^a]\n\n"
        "[^a]: A note with [a link](f1.md).\n",
        "# Two\n\n## Second\n\nBack to [one](f0.md#one), [top](f0.md) and $x^2 + \\frac{a}{b}$.\n\n![dot](rgba.png)\n",
        "# Three\n\n```mermaid\ngraph TD; A-->B\n```\n\n- [ ] task\n- [x] done \u2705\n\n![dot](rgba.png)\n",
    ],
    "parts.book": [
        "\x01Part one",
        "# In the part\n\nText.\n\n\\pagebreak\n\nMore.\n",
        "\x01Part two",
        "## Deep\n\n| a | b |\n|---|---|\n| 1 | <sup>2</sup> |\n\n> [!WARNING]\n> careful\n",
        "\x01Only a part",
    ],
    "toc.book": [
        "[TOC]\n\n# A\n\n## B\n\n### C\n",
        "---\ntitle: Front\nauthor: Ann\n---\n# D\n\n<a id=\"x\"></a>\n\n[to x](#x) [to f0](f0.md#b)\n",
        "# E\n\n[[f0#A]] ==mark== #tag %%comment%%\n\n> [!tip] Title\n> body\nZ",
    ],
}


# Texts for the crossref target, behind the file of names it adds; NUL bytes between a book's files.
CROSSREFS = {
    "references": "@fig:a, [@fig:b; @fig:a; @tbl:t], [-@eq:e] and [see @lst:l, p. 3]: @Sec:s. @fig:no [@fig:a; @fig:no]\n",
    "beside": "show $x$, @eq:e holds, $A$. `@fig:a` @fig:b `c` $5 @tbl:t $6 $$ @fig:a $$ \\( @fig:a \\) \\@fig:a\n\n"
              "[to @fig:a](http://e.org) <a href=\"@fig:a\">@fig:b</a> *@fig:a* **[@fig:b]** \u201c@fig:a\u201d me@fig:a [[@fig:a]\n",
    "names": "- item\n\n  ![In *a* [list](u)](rgb.png){#fig:c .x}\n\n> ![Quote](rgb.png){#fig:c}\n\n| a |\n|---|\n| $x$ @fig:c |\n\n"
             "Table: Late {#tbl:u}\n\ntext $$ y $$ {#eq:f} more\n\n## Sub {#sec:u .unnumbered}\n\n@tbl:u [^n]\n\n[^n]: @eq:f\n",
    "book": "# Two {#sec:t}\n\n@fig:a @fig:z\n\0![Z](rgba.png){#fig:z}\n\n@sec:t [@fig:a; @fig:z; @fig:b]\n\0## Last\n\n@fig:z\n",
}


def make_crossref_seeds():
    for name, text in CROSSREFS.items():
        for first in (0, 1, 58, 127):
            write(SEEDS / "crossref" / ("%s.%d" % (name, first)), bytes([first]) + text.encode("utf-8"))


def make_book_seeds():
    for name, files in BOOKS.items():
        text = "\0".join(files).encode("utf-8")
        for index, prefix in enumerate(OPTION_PREFIXES[:3]):
            write(SEEDS / "buildbook" / ("%s.%d" % (name, index)), prefix + text)


# Mermaid -----------------------------------------------------------------------------------------
# Written here for the mermaid target, one per form RayoMD draws (docs/development/native_mermaid.md),
# and a few it refuses; none copied from Mermaid's documentation.

MERMAID = {
    "flow-shapes.mmd": """flowchart TD
    intake[Intake form] --> triage(Triage)
    triage --> queue([Queue]) --> worker[[Worker pool]]
    worker --> store[(Results)] --> hub((Hub))
    hub --> gate{Approved?}
    gate -->|yes| pack{{Package}}
    gate -->|no| redo[/Redo step/]
    redo --> back[\\Send back\\]
    pack --> ship[/Ship\\] --> done[\\Done/]
""",
    "flow-links.mmd": """graph LR
    a --- b
    a -.-> c
    a -.- d
    a ==> e
    a === f
    a --x g
    a --o h
    a <--> i
    j x--x k
    l o--o m
    n ~~~ o
    p ----> q
    r -..-> s
    t -- words --> u
    v == heavy ==> w
    x -. light .-> y
    y -->|"a | bar"| z
    z --> z
""",
    "flow-chains.mmd": """flowchart BT
    %% chains and groups
    s1 & s2 & s3 --> mid --> e1 & e2
    mid --> mid2["quoted [with] (brackets)"] --> end1["one<br>two<br/>three"]
    end1 -->|back| s1;
""",
    "flow-subgraphs.mmd": """flowchart RL
    outside --> inner1
    subgraph box1 [First box]
        direction TB
        inner1 --> inner2
        subgraph nest [Nested]
            deep1 --> deep2
        end
    end
    subgraph box2
        direction LR
        p1 --> p2
    end
    box1 --> box2
    deep2 --> p1
    p2 --> outside
""",
    "flow-styles.mmd": """flowchart TD
    a:::warm --> b --> c
    classDef warm fill:#fc9,stroke:#963,stroke-width:3px
    classDef cool,calm fill:rgb(200, 220, 255),color:#123
    classDef default stroke-dasharray: 4 2
    class b cool
    style c fill:#efe,stroke:#393,stroke-width:2px,color:#030
    linkStyle 0 stroke:#f00
    click a callback
    accTitle: Styles
    accDescr { two
    lines }
""",
    "flow-front-matter.mmd": """---
title: Ignored title
---
%%{init: {"theme": "forest"}}%%
flowchart LR
    left --> right
""",
    "seq-basic.mmd": """sequenceDiagram
    title Checkout
    autonumber
    participant B as Browser
    actor U as Shopper
    participant API
    U->>B: Click buy
    B->>+API: POST /orders
    API-->>-B: 201 Created
    B-)U: Thank you
    B->API: plain
    B-->API: dotted
    B-xAPI: cross
    B--xAPI: dotted cross
    API--)B: async
    API->>API: self check
    activate API
    deactivate API
""",
    "seq-frames.mmd": """sequenceDiagram
    loop Each retry
        A->>B: try
        alt Accepted
            B-->>A: ok
        else Rejected
            B-->>A: no
        end
    end
    opt Cache
        A->>C: store
    end
    par First
        A->>B: one
    and Second
        A->>C: two
    end
    critical Lock
        B->>C: hold
    option Timeout
        B-xC: drop
    end
    break Shutdown
        C->>A: bye
    end
    rect rgba(255, 200, 0, 0.2)
        Note over A,C: Shared note
    end
    Note left of A: left
    Note right of C: right<br>side
    Note over B: over
    autonumber 10 5
    A->>B: numbered
    autonumber off
""",
    "pie-basic.mmd": """pie showData title Weekly hours
    "Meetings" : 12.5
    "Coding" : 22
    "Review" : 6
    "Idle" : 0
""",
    "pie-statements.mmd": """pie
    title Single source
    "Everything" : 1
""",
    "mindmap-shapes.mmd": """%% every shape and the lines read past
mindmap
    hub((Weekend trip))
        Packing
            [Tent and stove]
            (Maps)
            ::icon(fa fa-map)
        Route
            {{Ridge path}}
            )Lake loop(
            ))Storm warning((
            :::alert
        Food
            id1["Soup (hot) [two pots]"]
            Bread<br>and cheese
    \tBudget
    \t\tFuel
""",
    "mindmap-refused.mmd": """mindmap
    first root
        child
    second root
        r["`bold`"]
""",
    "git-all.mmd": """%%{init: {"gitGraph": {"mainBranchName": "trunk"}}}%%
gitGraph LR:
    accTitle: Release flow
    commit id: "start" tag: "v0.1"
    commit type: HIGHLIGHT
    branch "topic/parser" order: 2
    commit id: "p1"
    commit type: REVERSE tag: 'undo' tag: "again"
    checkout main
    branch docs
    switch docs
    commit id: "d1"
    checkout main
    merge docs id: "join-docs" type: NORMAL
    checkout topic/parser
    merge main tag: "synced"
    checkout main
    cherry-pick id: "p1"
    checkout docs
    commit
    cherry-pick id: "join-docs" parent: "d1" tag: "picked" %% a trailing comment
    checkout main
    merge topic/parser
""",
    "git-down.mmd": """gitGraph BT:
    commit
    branch side
    commit id: "s"
    checkout main
    commit
    merge side tag: "up"
""",
    "git-refused.mmd": """gitGraph
    commit id: "a"
    commit id: "a"
    merge main
    cherry-pick id: "missing"
""",
    "state-all.mmd": """stateDiagram-v2
    direction TB
    %% every form the reader takes
    accTitle: Order states
    accDescr { what an
    order goes through }
    [*] --> Placed
    Placed --> Paid : card ok
    state "Waiting for stock" as Waiting
    Paid --> Waiting
    Waiting : checked hourly
    Waiting : by the warehouse
    state Shipping {
        direction LR
        [*] --> Packed
        Packed --> Sent : courier
        state Tracking {
            [*] --> Moving
            Moving --> Moving : ping
            Moving --> [*]
        }
        Sent --> Tracking
        Tracking --> [*]
    }
    Waiting --> Shipping
    state check <<choice>>
    Shipping --> check
    check --> Done : delivered
    check --> split : lost
    state split <<fork>>
    state merge <<join>>
    split --> Refund
    split --> Report
    Refund --> merge
    Report --> merge
    merge --> [*]
    Done --> [*]
    note left of Paid : paid in full
    note right of Shipping
        two lines
        of note
    end note
    classDef late fill:#fdd,stroke:#a33,stroke-width:2px,color:#511
    class Waiting, Report late
    Done:::late
""",
    "refused-state.mmd": """stateDiagram
    state Region {
        a --> b
        --
        c --> d
    }
""",
    "class-all.mmd": """classDiagram
    direction TB
    %% every form the reader takes
    accTitle: Shop model
    accDescr: Orders, lines and parts
    class Order~T~ {
        <<entity>>
        +String id
        -List~Line~ lines
        +total() Money
        +open()$ Order
        #check()*
    }
    class Money["Money amount"]
    <<value>> Money
    class Part <<service>>
    Order : +int count$
    Order "1" *-- "1..*" Line : holds
    Line "*" --> "1" Part
    Part <|-- Bolt
    Part <|.. Nut
    Bolt ..> Money : priced in
    Nut o-- Washer
    Washer -- Bolt
    Washer .. Nut
    Line <--> Line : next
    Order <|--|> Money
    namespace Hardware {
        class Bolt
        class Washer {
            +double size
        }
    }
    note "Prices exclude tax"
    note for Order "One per customer\\nper day"
    style Money fill:#efe,stroke:#393
    classDef heavy stroke-width:3px
    cssClass "Bolt,Nut" heavy
    class Washer:::heavy
    Line:::heavy
    click Order call show()
    link Part "https://example.com/part"
    callback Nut "showNut"
""",
    "xy-bars.mmd": """%%{init: {"theme": "base"}}%%
xychart-beta
    title "Daily visitors by site"
    %% two bar series, a line and a range
    accTitle: Visitors
    x-axis "Site" [north, "South park", east, "far west"]
    y-axis "Visitors" -50 --> 1200
    bar "Week one" [310, 845.5, -20, 1105]
    bar [+290, .5, 410, 1260]
    line "Average" [300, 423, 195, 1182.75]
""",
    "xy-sideways.mmd": """xychart horizontal
    title Scores
    x-axis Round 1 --> 9
    y-axis Points
    line [3, 1, 4, 1, 5, 9, 2, 6, 5]
    bar spread [-.25, 0, 1.75, 2, 2.5, 0.125, 3, 3, 3]
""",
    "gantt-plan.mmd": """gantt
    title Office move
    dateFormat YYYY-MM-DD
    axisFormat %d %b
    excludes weekends, 2025-04-18
    weekend saturday
    inclusiveEndDates
    todayMarker off
    %% the plan
    accTitle: Move
    section Prepare
    Find a place        :done, find, 2025-04-01, 1.5w
    Sign the lease      :active, crit, sign, after find, 2d
    section Move
    Pack                :pack, after sign, 36h
    Carry boxes         :crit, after pack sign, 2025-04-25
    Keys handed over    :milestone, keys, 2025-04-28, 0d
    Unpack              :3d
    click keys href "https://example.com"
""",
    "gantt-times.mmd": """gantt
    dateFormat D.M.YY HH:mm:ss
    axisFormat %e %b %H:%M:%S
    tickInterval 30minute
    weekday monday
    section Night shift
    Warm up     :w, 2.1.25 22:00:00, 45m
    Run         :r, after w, 90m
    Cool down   :after r, 1500s
    section Later
    Report      :2.1.25 23:30:00, 1h
    Review      :500ms
""",
    "timeline-river.mmd": """timeline LR
    title Along the river
    %% places and what happened there
    # also a comment
    accTitle: River
    section Upstream<br>hills
        Spring : Snow melts : Water rises at 06:00 sharp
               : Fish return
        Mill
    section Valley
        Ford : Cattle cross : Carts wait<br>for the low water
        Bridge : Built in stone, three arches wide, older than the town around it
""",
    "timeline-plain.mmd": """timeline
    2001 : One
    2002 : Two : Three
         : Four
    2003
""",
    "refused-class.mmd": """classDiagram
    class Widget
    Widget ()-- Socket
""",
    "er-all.mmd": """erDiagram
    direction TB
    %% every form the reader takes
    accTitle: Library
    accDescr: Members borrow copies
    MEMBER ||--o{ LOAN : takes
    COPY |o--o{ LOAN : "lent in"
    BOOK ||--|{ COPY : has
    AUTHOR }|..|{ BOOK : writes
    BOOK o|--|| SHELF : "stands on"
    MEMBER }o--o| MEMBER : refers
    b[Branch] |{..}| SHELF : holds
    s["Staff member"]:::busy ||--o{ LOAN : approves
    MEMBER {
        int id PK
        string name "Full name"
        string? phone UK
    }
    LOAN {
        int memberId PK, FK
        int copyId PK,FK "the copy lent"
        date due
        string[] notes
    }
    BOOK {
        varchar(13) isbn PK
        string *title
    }
    SHELF {}
    classDef busy fill:#fee,stroke:#a44
    classDef quiet color:#555
    class AUTHOR,SHELF quiet
    COPY:::busy,quiet
    style BOOK stroke-width:2px
""",
    "refused-er.mmd": """erDiagram
    CAR 1 to zero or more DRIVER : allows
""",
    "refused-open.mmd": """flowchart TD
    subgraph never closed
    a --> b
""",
    "refused-xy.mmd": """xychart-beta
    x-axis [one, two, three]
    bar [1, 2]
    line [4, "x", 6
""",
    "refused-gantt.mmd": """gantt
    dateFormat YYYY-MM-DD
    First  :a, after b, 2d
    Second :b, after a, 1d
""",
    "refused-timeline.mmd": """timeline
    : orphan event
    2020 : x
""",
    "quadrant-all.mmd": """quadrantChart
    title Tools in the workshop
    %% every form the reader takes
    accTitle: Workshop
    accDescr: How often each tool is used and what it cost
    x-axis Cheap --> "Dear, imported"
    y-axis Rarely used --> Daily
    quadrant-1 Keep close
    quadrant-2 Buy another
    quadrant-3 Store away
    quadrant-4 Sell
    Hammer: [0.2, 0.9]
    Lathe:::big: [0.85, 0.7] radius: 14
    "Spirit level": [0.4, 0.35] color: #3080c0, stroke-color: #102040, stroke-width: 2px
    Saw:::big: [0.55, 0.55]
    Clamp: [0, 0]
    Plane: [1, 1] radius: 3
    classDef big color: #c08030, radius : 9, stroke-color: #604010, stroke-width: 1.5px
""",
    "quadrant-plain.mmd": """quadrantChart
    x-axis Soon -->
    y-axis Small
    quadrant-2 Start here
    quadrant-4 Later, maybe never
""",
    "journey-all.mmd": """journey
    title Moving house
    # Mermaid's comment
    section Before
      Pack the books: 2: Ana, Ben
      Book the van: 4: Ana
    section The day
      Carry the sofa down three floors without a lift: 1: Ben, Cleo, Ana
      Lunch on the boxes: 5: Cleo
    section After
      Unpack: 3
""",
    "journey-plain.mmd": """journey
    Wake up: 3
    Run: 5: Me
""",
    "refused-quadrant.mmd": """quadrantChart
    quadrant-1 Grow
    Outlier: [1.2, 0.5]
""",
    "refused-journey.mmd": """journey
    section Week
      Monday: 6: Me
""",
    "kanban-all.mmd": """kanban
    %% every form the reader takes
    accTitle: Chores
    accDescr: What is left to do in the garden
    todo[To do]
      [Rake the leaves]
      fence[Paint the fence]@{ assigned: 'Ola', priority: 'Very High' }
      shed[Fix the shed door]@{ ticket: G-7, assigned: "Piotr, Ola", priority: High }
    Doing
      seeds[Sow the seeds]@{ ticket: G-9, priority: 'Low', label: "Sow carrots and beans" }
    [Done]
      grass@{ priority: Very Low, assigned: O'Neill, }
""",
    "kanban-plain.mmd": """kanban
  Empty column
  Another[With one card]
    card
""",
    "refused-kanban.mmd": """kanban
  todo[To do]
    weeds[Weed the beds]@{ priority: 'Urgent' }
""",
    "packet-all.mmd": """packet-beta
    title A sensor frame
    %% every form the reader takes
    accTitle: Frame
    accDescr: The bits of one reading
    0-7: "Sync"
    8 - 11: 'Type'
    12: "A"
    13: "B"
    +2: "Spare" %% two bits
    16-47: "Reading, across a row's end"
    + 16: "Checksum"
    64-64: ""
""",
    "packet-plain.mmd": """packet
+8: "Only field"
""",
    "refused-packet.mmd": """packet
0-7: "Head"
9-15: "After a gap"
""",
}


def make_mermaid_seeds():
    for name, text in MERMAID.items():
        write(SEEDS / "mermaid" / name, text)


# Serve requests ----------------------------------------------------------------------------------
# Request lines of `rayomd --serve --json`: the first byte is the size of the reads (+1), the rest
# standard input. Valid requests of each form, then what the reader must refuse.

SERVE = {
    "valid.jsonl": (b"\x00", "\n".join([
        '{"id":"7","input":"notes/a.md","output":"out/a.pdf","args":["--toc","--page-size=a5"]}',
        '{"id":8,"markdown":"# Title\\n\\n\\u00e9t\\u00e9 \\ud83d\\ude00 \\"q\\" \\\\ \\/","source_path":"notes/b.md","output":"out/b"}',
        '  { "output" : "x.pdf" , "input" : "x.md" , "args" : [ ] }  ',
        '{"id":-0,"input":"a.md","output":"a.pdf","args":["modern","wide","--no-highlight"]}\r',
        "quit",
    ]) + "\n"),
    "refused.jsonl": (b"\x06", "\n".join([
        '{"id":"1","input":"a.md"',
        '{"id":1.5,"input":"a.md","output":"a.pdf"}',
        '{"id":"2","input":"a.md","markdown":"x","output":"a.pdf"}',
        '{"id":"3","input":"a.md","output":"a.pdf","extra":true}',
        '{"id":"4","input":"a.md","output":"a.pdf","args":[1]}',
        '{"id":"5","input":"a.md","output":"a.pdf","input":"b.md"}',
        '{"id":"6","markdown":"\\ud800","output":"a.pdf"}',
        '{"id":"7","input":"a\\u0000.md","output":"a.pdf"}',
        '{"id":"8","input":"a.md","output":null}',
        '{"id":"9","source_path":"a.md","input":"a.md","output":"a.pdf"}',
        '{"id":01,"input":"a.md","output":"a.pdf"}',
        '{"id":"10","input":"a.md","output":"a.pdf"} trailing',
        '[]',
        '',
    ]) + "\n"),
    "long-line.jsonl": (b"\xff", '{"id":"1","markdown":"' + "x" * 5000 + '","output":"a.pdf"}\n'
                        '{"id":"2","input":"a.md","output":"a.pdf"}\n'),
    # Strings longer than the reader's 16-byte steps, with each kind of byte that ends a step at
    # every offset of one: escapes, raw UTF-8, \u escapes in a row, a surrogate pair.
    "long-strings.jsonl": (b"\x0f", "\n".join(
        json.dumps({"id": str(shift), "markdown": "a" * shift + "# T\u00eftle \u4e2d\u6587 \U0001f600\n\n" + "x" * 40 +
                    "\"q\" \\ \t/" + "\u00e9" * 20, "output": "o.pdf"}, ensure_ascii=escaped)
        for shift in range(17) for escaped in (False, True)) + "\n"),
}


def make_serve_seeds():
    for name, (prefix, text) in SERVE.items():
        write(SEEDS / "serve_request" / name, prefix + text.encode("utf-8"))


def make_pdfs(rayomd):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        source = "# Reversible\n\nA source with *emphasis*, ünïcödé and a table:\n\n| a | b |\n|---|---|\n| 1 | 2 |\n"
        (tmp / "doc.md").write_text(source, encoding="utf-8")
        # Named without ".pdf": the repository tracks no PDF files (hygiene.yml).
        variants = {
            "embedded": ["--embed-source"],
            "embedded-compressed": ["--embed-source", "--compress"],
            "embedded-pdfa": ["--embed-source", "--pdfa"],
            "plain": [],
        }
        for name, flags in variants.items():
            output = tmp / (name + ".pdf")
            subprocess.run([rayomd, "--export", str(tmp / "doc.md"), str(output), "--no-image-cache"] + flags, check=True)
            write(SEEDS / "pdfsource" / name, output.read_bytes())


# Pages of PDF files --------------------------------------------------------------------------------

def pdf_file(objects, trailer=b"", packed=False):
    """A PDF of `objects`, the first of which is the catalog: with a cross-reference table, or, `packed`, with one stream of
    the objects that are no streams and a cross-reference stream."""
    out = b"%PDF-1.7\n"
    if not packed:
        offsets = []
        for number, body in enumerate(objects, 1):
            offsets.append(len(out))
            out += b"%d 0 obj\n%s\nendobj\n" % (number, body)
        table = b"".join(b"%010d 00000 n \n" % offset for offset in offsets)
        return out + b"xref\n0 %d\n0000000000 65535 f \n%strailer\n<</Size %d/Root 1 0 R%s>>\nstartxref\n%d\n%%%%EOF\n" % (
            len(objects) + 1, table, len(objects) + 1, trailer, len(out))
    index, data, entries, container, count = b"", b"", struct.pack(">BHB", 0, 0, 0), len(objects) + 1, 0
    for number, body in enumerate(objects, 1):
        if b"stream\n" in body:
            entries += struct.pack(">BHB", 1, len(out), 0)
            out += b"%d 0 obj\n%s\nendobj\n" % (number, body)
            continue
        entries += struct.pack(">BHB", 2, container, count)
        index += b"%d %d " % (number, len(data))
        data += body + b" "
        count += 1
    entries += struct.pack(">BHB", 1, len(out), 0)
    out += b"%d 0 obj\n%s\nendobj\n" % (container, pdf_stream(b"/Type/ObjStm/N %d/First %d" % (count, len(index)), index + data, True))
    entries += struct.pack(">BHB", 1, len(out), 0)
    # Rows with PNG's Up predictor, as most writers have them.
    rows = [entries[at:at + 4] for at in range(0, len(entries), 4)]
    coded = b"".join(b"\x02" + bytes((a - b) & 255 for a, b in zip(row, above)) for row, above in zip(rows, [bytes(4)] + rows))
    body = pdf_stream(b"/Type/XRef/W[1 2 1]/Root 1 0 R/Size %d%s/DecodeParms<</Predictor 12/Columns 4>>" % (container + 2, trailer), coded, True)
    return out + b"%d 0 obj\n%s\nendobj\nstartxref\n%d\n%%%%EOF\n" % (container + 1, body, len(out))


def pdf_stream(entries, data, deflated=False):
    if deflated:
        data, entries = zlib.compress(data, 9), entries + b"/Filter/FlateDecode"
    return b"<<%s/Length %d>>\nstream\n%s\nendstream" % (entries, len(data), data)


def make_pdf_page_seeds():
    """Small files with what pdf_page.cpp reads, copies and refuses; the first byte is the target's rule."""
    archive = b'<x pdfaid:part="2" pdfaid:conformance="U"/>'
    objects = [
        b"<</Type/Catalog/Pages 2 0 R/Metadata 13 0 R/OCProperties<</OCGs[14 0 R 15 0 R]/D<</OFF[15 0 R]>>>>/OpenAction 12 0 R>>",
        b"<</Type/Pages/Count 2/Kids[3 0 R 4 0 R]/MediaBox[0 0 200 100]/Resources 5 0 R>>",
        b"<</Type/Page/Parent 2 0 R/Contents[6 0 R 7 0 R]/Rotate 90/Annots[10 0 R]/Group<</S/Transparency/CS/DeviceRGB>>>>",
        b"<</Type/Page/Parent 2 0 R/Contents 6 0 R/CropBox[10 10 90 90]/UserUnit 2/AA<</O 12 0 R>>>>",
        b"<</Font<</F1 8 0 R>>/XObject<</X 9 0 R>>/Properties<</L 14 0 R>>/ExtGState<</G<</CA .5>>>>/Up 3 0 R>>",
        pdf_stream(b"", b"/OC /L BDC BT /F1 12 Tf (a\\)b) Tj ET EMC /X Do", True),
        pdf_stream(b"", b"BI /W 1 /H 1 /BPC 8 /CS /G ID x EI 1 0 0 rg % k\n0 0 9 9 re f"),
        b"<</Type/Font/Subtype/Type3/FontBBox[0 0 9 9]/FontMatrix[.1 0 0 .1 0 0]/Encoding<</Differences[97/A/B]>>/FirstChar 97/LastChar 98"
        b"/Widths[9 9]/CharProcs<</A 11 0 R/B 11 0 R>>/Resources<<>>>>",
        pdf_stream(b"/Type/XObject/Subtype/Form/BBox[0 0 9 9]/Resources<</XObject<</X 9 0 R>>>>", b"/X Do"),
        b"<</Type/Annot/Subtype/Widget/Rect[5 5 50 20]/AS/On/AP<</N<</On 9 0 R/Off 11 0 R>>>>/A 12 0 R>>",
        pdf_stream(b"", b"9 0 d0 0 0 5 5 re f"),
        b"<</S/JavaScript/JS(app.alert\\(1\\))>>",
        pdf_stream(b"/Type/Metadata/Subtype/XML", archive),
        b"<</Type/OCG/Name(on)>>",
        b"<</Type/OCG/Name(off)>>",
    ]
    hidden = list(objects)
    hidden[4] = hidden[4].replace(b"/L 14 0 R", b"/L 15 0 R")
    coded = list(objects)
    coded[5] = b"<</Filter[/A85/Fl]/Length %d>>\nstream\n%s\nendstream" % ((lambda data: (len(data), data))(
        base64.a85encode(zlib.compress(b"0 0 9 9 re f")) + b"~>"))
    # Actions, files and the document itself where resources are expected.
    script, attachment = b"<</Type/Action/S/JavaScript/JS(app.alert\\(1\\))>>", pdf_stream(b"/Type/EmbeddedFile", b"attached")
    leaks = [
        b"<</Type/Catalog/Pages 2 0 R/OpenAction 5 0 R>>", b"<</Type/Pages/Count 1/Kids[3 0 R]/MediaBox[0 0 9 9]>>",
        b"<</Type/Page/Parent 2 0 R/Contents 4 0 R/Resources<</Font 5 0 R/XObject<</E 6 0 R/P 7 0 R>>/ExtGState<</G<</S/Launch/F(a)/URI(b)>>/C 1 0 R>>"
        b"/Properties<</F<</Type/Filespec/EF<</F 6 0 R>>>>>>/ColorSpace<</S/JavaScript/D[/DeviceRGB]>>/Shading 3 0 R/Pattern 8 0 R>>>>",
        pdf_stream(b"", b"q Q"), script, attachment, pdf_stream(b"/Subtype/PS", b"showpage"), b"<</AA 5 0 R/P<</PatternType 2/Shading 5 0 R>>>>",
    ]
    # Work and memory: objects open to the end of the file, streams decoded again and again, bytes that are values.
    zeros = zlib.compress(bytes(8 << 20), 9)
    again = list(leaks[:4])
    again[2] = b"<</Type/Page/Parent 2 0 R/Contents[" + b"5 0 R " * 2000 + b"]>>"
    policy = list(objects)
    policy[4] = policy[4].replace(b"/L 14 0 R", b"/L<</Type/OCMD/OCGs[14 0 R]/P/AllOff>>")
    # A form its own layer hides, and an appearance that is not called a form.
    left_out = objects + [pdf_stream(b"/BBox[0 0 9 9]", b"0 0 9 9 re f")]
    left_out[8] = left_out[8].replace(b"/Subtype/Form", b"/Subtype/Form/OC<</Type/OCMD/OCGs[14 0 R]/P/AllOff>>")
    left_out[9] = left_out[9].replace(b"/On 9 0 R", b"/On 16 0 R")
    write(SEEDS / "pdfpage" / "left-out", b"\x00" + pdf_file(left_out))
    write(SEEDS / "pdfpage" / "text-before", b"\x00<br />\n<b>Warning</b>: no such file\n" + pdf_file(objects))
    write(SEEDS / "pdfpage" / "leaks", b"\x00" + pdf_file(leaks))
    write(SEEDS / "pdfpage" / "open-strings", b"\x00%PDF-1.7\n" + b"".join(b"%d 0 obj(\n" % i for i in range(1, 400)))
    write(SEEDS / "pdfpage" / "open-hexadecimal", b"\x00%PDF-1.7\n" + b"".join(b"%d 0 obj<a\n" % i for i in range(1, 400)))
    write(SEEDS / "pdfpage" / "streams-without-end", b"\x00%PDF-1.7\n" + b"stream\n" * 500)
    write(SEEDS / "pdfpage" / "long-rows", b"\x00" + pdf_file(again + [
        pdf_stream(b"/DecodeParms<</Predictor 12/Columns 268435455/Colors 8/BitsPerComponent 1>>", b"\x00q Q", True)]))
    write(SEEDS / "pdfpage" / "failing-filter", b"\x00" + pdf_file(again + [b"<</Filter[/Fl/Fl]/Length %d>>\nstream\n%s\nendstream" % (len(zeros), zeros)]))
    write(SEEDS / "pdfpage" / "empty-names", b"\x00" + pdf_file(leaks[:2] + [
        b"<</Type/Page/Contents 4 0 R/Resources<</ExtGState<</G<</D[" + b"/" * 20000 + b"]>>>>>>>>"] + leaks[3:4], packed=True))
    write(SEEDS / "pdfpage" / "parameters-without-filter", b"\x80" + pdf_file(leaks[:2] + [
        b"<</Type/Page/Contents 4 0 R>>", pdf_stream(b"/DecodeParms<</Predictor 12/Columns 4>>", b"0 0 9 9 re f " * 40)]))
    write(SEEDS / "pdfpage" / "policy", b"\x00" + pdf_file(policy))
    whole = pdf_file(objects)
    write(SEEDS / "pdfpage" / "table", b"\x00" + whole)
    write(SEEDS / "pdfpage" / "archive", b"\x01" + whole)
    write(SEEDS / "pdfpage" / "tagged", b"\x02" + pdf_file(objects, packed=True))
    write(SEEDS / "pdfpage" / "packed", b"\x00" + pdf_file(objects, packed=True))
    write(SEEDS / "pdfpage" / "hidden", b"\x00" + pdf_file(hidden))
    write(SEEDS / "pdfpage" / "coded", b"\x00" + pdf_file(coded))
    write(SEEDS / "pdfpage" / "encrypted", b"\x00" + pdf_file(objects, b"/Encrypt<</Filter/Standard/V 1/R 2/O()/U()/P -4>>"))
    write(SEEDS / "pdfpage" / "without-a-table", b"\x00" + whole[:whole.rindex(b"xref\n0")])
    changed = b"3 0 obj\n<</Type/Page/Parent 2 0 R/Contents 7 0 R>>\nendobj\n"
    write(SEEDS / "pdfpage" / "updated", b"\x00" + whole + changed + b"xref\n3 1\n%010d 00000 n \ntrailer\n<</Size 16/Root 1 0 R/Prev %d>>\n"
          b"startxref\n%d\n%%%%EOF\n" % (len(whole), whole.rindex(b"xref\n0"), len(whole) + len(changed)))


# Shaping -----------------------------------------------------------------------------------------

# Glyphs of the shaping target's font: places in kShapedCharacters (fuzz_public.cpp), from 1 on.
BEH, LAM, MEEM, HEH, ALEF, REH, FATHA, KASRA, SHADDA, ZWNJ, ZWJ, ONE, TWO, ALEPH, BET, SHEVA = 1, 2, 3, 4, 5, 6, 14, 15, 16, 24, 25, 29, 30, 37, 38, 41


def pack(*items):
    """Numbers of 16 bits and tags, then the tables among them, each where its offset stood."""
    out, children = b"", []
    for item in items:
        if isinstance(item, bytes):
            children.append((len(out), item))
            item = 0
        out += item.encode() if isinstance(item, str) else struct.pack(">H", item & 0xFFFF)
    for place, child in children:
        out = out[:place] + struct.pack(">H", len(out)) + out[place + 2:] + child
    return out


def counted(items):
    return [len(items), *items]


def coverage(*glyphs):
    return pack(1, *counted(sorted(glyphs)))


def ranges(*entries):
    return pack(2, len(entries), *(value for entry in entries for value in entry))


def lookup(kind, flag, *subtables, mark_set=()):
    return pack(kind, flag, *counted(subtables), *mark_set)


def layout(script, features, lookups):
    system = pack(0, 0xFFFF, *counted(list(range(len(features)))))
    listed = [item for tag, used in features for item in (tag, pack(0, *counted(used)))]
    return pack(1, 0, pack(1, script, pack(system, 0)), pack(len(features), *listed), pack(*counted(lookups)))


def anchor(x, y):
    return pack(1, x, y)


def marks_on(kind, flag, marks, bases, rows):
    """Marks of one class at (100, 500), and a row of anchors for each base (kind 4, 6) or ligature (5)."""
    marked = pack(len(marks), *(item for _ in marks for item in (0, anchor(100, 500))))
    rows = [pack(*counted(row)) for row in rows] if kind == 5 else [item for row in rows for item in row]
    return lookup(kind, flag, pack(1, coverage(*marks), coverage(*bases), 1, marked, pack(len(bases), *rows)))


def make_shaping_seeds():
    ligature = lambda parts, glyph: pack(1, coverage(parts[0]), 1, pack(1, pack(glyph, len(parts), *parts[1:])))
    classes = ranges((BEH, REH, 1), (13, 23, 3), (200, 220, 1), (300, 309, 2), (310, 319, 3))
    gdef = pack(1, 2, classes, 0, 0, ranges((FATHA, FATHA, 1), (KASRA, KASRA, 2)), pack(1, 1, 0, 8) + coverage(FATHA))
    shift = lambda by: lookup(1, 0, pack(1, ranges((BEH, 12, 0)), by))
    forms = [("isol", [0]), ("fina", [1]), ("medi", [2]), ("init", [3])]
    formed = [shift(200), shift(220), shift(240), shift(260)]
    letters = [BEH, FATHA, LAM, SHADDA, KASRA, MEEM, ZWJ, HEH, ALEF]
    empty = b""
    seeds = {
        "forms": (0, letters, layout("arab", forms, formed), empty, gdef),
        "forms-from-the-left": (1, letters, layout("arab", forms, formed), empty, gdef),
        "presentation": (2, [LAM, ALEF, BEH, SHADDA, KASRA, ZWNJ, LAM, FATHA, ALEF], empty, empty, empty),
        "boxes": (6, letters, layout("arab", [("rlig", [0])], [lookup(4, 8, ligature([LAM, MEEM, HEH], 300))]), empty, gdef),
        "single-multiple": (0, letters, layout("arab", [("ccmp", [0, 1, 2]), ("liga", [3])], [
            lookup(1, 0, pack(2, coverage(BEH, MEEM), 2, 201, 202)), lookup(2, 0, pack(1, coverage(LAM), 1, pack(3, 203, 310, 204))),
            lookup(2, 0, pack(1, coverage(ALEF), 1, pack(0))), lookup(7, 0, pack(1, 1, 0, 8) + pack(1, coverage(201), 5))]), empty, gdef),
        "flags": (0, letters, layout("arab", [("ccmp", [0, 1, 2])], [lookup(4, 8, ligature([BEH, LAM], 300)),
            lookup(4, 0x10, ligature([300, MEEM], 301), mark_set=(0,)), lookup(4, 0x100, ligature([301, HEH], 302))]), empty, gdef),
        "contexts": (0, letters, layout("arab", [("calt", [0, 1, 2, 3, 4, 5])], [
            lookup(5, 8, pack(1, coverage(BEH), 1, pack(1, pack(2, 1, LAM, 0, 6)))),
            lookup(5, 8, pack(2, coverage(LAM), classes, 2, 0, pack(1, pack(2, 2, 1, 0, 6, 1, 7)))),
            lookup(5, 8, pack(3, 2, 1, coverage(MEEM), coverage(HEH), 1, 7)),
            lookup(6, 8, pack(1, coverage(HEH), 1, pack(1, pack(1, MEEM, 1, 1, ALEF, 1, 0, 6)))),
            lookup(6, 8, pack(2, coverage(MEEM), classes, classes, classes, 2, 0, pack(1, pack(1, 1, 1, 1, 1, 1, 0, 7)))),
            lookup(6, 8, pack(3, 1, coverage(BEH, 201), 1, coverage(LAM, 202), 1, coverage(MEEM), 2, 0, 0, 0, 7)),
            shift(200), lookup(2, 0, pack(1, coverage(LAM, MEEM), 2, pack(2, LAM, 310), pack(2, BEH, BEH)))]), empty, gdef),
        "single-pair": (0, letters, empty, layout("arab", [("kern", [0, 1, 2, 3])], [
            lookup(1, 0, pack(1, coverage(BEH), 7, 10, 20, 30)), lookup(1, 0, pack(2, coverage(BEH, HEH), 0x11, 2, 1, 0, 2, 0)),
            lookup(2, 8, pack(1, coverage(BEH, LAM), 4, 1, 2, pack(1, LAM, -50, 5), pack(1, MEEM, -60, 6))),
            lookup(2, 8, pack(2, coverage(MEEM, HEH), 4, 0, classes, classes, 2, 2, 0, 1, 2, 3))]), gdef),
        "cursive": (0, letters, empty, layout("arab", [("curs", [0, 1])], [lookup(3, flag, pack(1, coverage(BEH, LAM, MEEM), 3,
            0, anchor(10, 50), anchor(300, 20), anchor(20, 70), anchor(310, 0), 0)) for flag in (9, 8)]), gdef),
        "marks": (0, letters, layout("arab", [("rlig", [0])], [lookup(4, 8, ligature([MEEM, HEH], 300))]),
            layout("arab", [("mark", [0, 1]), ("mkmk", [2])], [marks_on(4, 0, [FATHA, KASRA, SHADDA], [BEH, LAM], [[anchor(250, 700)], [anchor(1, 2)]]),
            marks_on(5, 0, [FATHA, KASRA], [300], [[anchor(600, 700), 0]]), marks_on(6, 0, [FATHA, KASRA], [SHADDA], [[anchor(120, 700)]])]), gdef),
        "contexts-of-positions": (0, letters, empty, layout("arab", [("kern", [0, 1])], [lookup(7, 8, pack(3, 2, 1, coverage(BEH), coverage(LAM), 1, 2)),
            lookup(9, 8, pack(1, 8, 0, 8) + pack(3, 1, coverage(LAM), 1, coverage(MEEM), 1, coverage(HEH), 1, 0, 2)),
            lookup(1, 0, pack(1, ranges((BEH, REH, 0)), 5, 7, -9))]), gdef),
        "circle": (0, [BEH] * 9, layout("arab", [("ccmp", [0])], [lookup(5, 0, pack(3, 1, 4, coverage(BEH), 0, 0, 0, 0, 0, 1, 0, 0)),
            lookup(2, 0, pack(1, coverage(BEH), 1, pack(2, BEH, BEH)))]), empty, empty),
        "hebrew": (0, [39, 45, 47, SHEVA, 40, 42, ALEPH, 43, 44, 46], empty, layout("hebr", [("mark", [0])],
            [marks_on(4, 0, [SHEVA], [ALEPH, BET], [[anchor(300, 400)], [anchor(310, 410)]])]), ranges((37, 40, 1), (41, 48, 3))),
        "hebrew-composed": (4, [39, 45, 47, SHEVA, 40, 42, ALEPH, 43, 44, 46], empty, empty, empty),
        "syriac-nko": (0, [52, 51, 28, 53, 51, 28, 55, 57, 56], layout("syrc", [("fina", [0]), ("fin2", [1]), ("fin3", [2]), ("med2", [3])],
            [lookup(1, 0, pack(1, ranges((51, 56, 0)), by)) for by in (100, 110, 120, 130)]), empty, empty),
        "digits": (1, [ONE, TWO, ONE], layout("latn", [("ltra", [0])], [lookup(1, 0, pack(1, coverage(ONE), 200))]),
            layout("DFLT", [("kern", [0])], [lookup(2, 0, pack(1, coverage(TWO), 4, 0, 1, pack(1, ONE, -80)))]), empty),
    }
    for name in ("contexts", "marks"):      # in tables that change while they are read
        seeds[name + "-changing"] = (seeds[name][0] | 0x20, *seeds[name][1:])
    for name, (flags, text, gsub, gpos, classes) in seeds.items():
        write(SEEDS / "shaping" / name, bytes([flags, len(text) - 1, *(glyph - 1 for glyph in text)]) +
              struct.pack(">HH", len(gsub), len(gpos)) + gsub + gpos + classes)


# Fonts of emoji ----------------------------------------------------------------------------------

EMOJI = [0x200D, 0x2705, 0x1F1F1, 0x1F1F5, 0x1F469, 0x1F4BB, 0x1F680]     # glyphs 1 to 7, then two ligatures and two shapes
JOINER, CHECK, FLAG_L, FLAG_P, WOMAN, LAPTOP, ROCKET, CODER, FLAG, SQUARE, TRIANGLE, EMOJI_GLYPHS = range(1, 13)


def emoji_font(tables, outlines):
    """A font with those characters, their ligatures and, with `outlines`, the shapes that layers and paints are of."""
    head = bytearray(54)
    head[18:20] = struct.pack(">H", 1000)
    head[51] = 1
    groups = b"".join(struct.pack(">III", c, c, index + 1) for index, c in enumerate(EMOJI))
    ligatures = layout("DFLT", [("ccmp", [0])], [lookup(4, 0, pack(1, coverage(FLAG_P, WOMAN), 2, pack(1, pack(FLAG, 2, FLAG_L)),
        pack(1, pack(CODER, 3, JOINER, LAPTOP))))])
    tables = dict(tables, head=bytes(head), maxp=pack(1, 0, EMOJI_GLYPHS) + bytes(26), hhea=bytes(34) + pack(1),
        hmtx=pack(1200, 0) + bytes(2 * (EMOJI_GLYPHS - 1)), cmap=pack(0, 1, 3, 10, 0, 12, 12, 0) + struct.pack(">III", 16 + len(groups), 0, len(EMOJI)) + groups,
        GSUB=ligatures)
    if outlines:
        glyf, loca = b"", []
        for glyph in range(EMOJI_GLYPHS + 1):
            loca.append(len(glyf))
            points = {SQUARE: [(100, 0), (100, 800), (900, 800), (900, 0)], TRIANGLE: [(100, 0), (500, 800), (900, 0)]}.get(glyph)
            if points:
                steps = [[b[axis] - a[axis] for a, b in zip([(0, 0)] + points, points)] for axis in (0, 1)]
                data = pack(1, 0, 0, 1000, 1000, len(points) - 1, 0) + b"\x01" * len(points) + pack(*steps[0], *steps[1])
                glyf += data + bytes(-len(data) % 4)
        tables.update(glyf=glyf, loca=struct.pack(">%dI" % len(loca), *loca))
    out, body = pack(1, 0, len(tables), 0, 0, 0), b""
    for tag, data in sorted(tables.items()):
        out += tag.encode() + struct.pack(">III", 0, 12 + len(tables) * 16 + len(body), len(data))
        body += data + bytes(-len(data) % 4)
    return out + body


def paint(form, first, tail=b"", second=b""):
    """A table of COLR's paint graph: its format, the offset of a part, what follows, perhaps the offset of another."""
    size = 4 + len(tail) + (3 if second else 0)
    return (bytes([form]) + struct.pack(">I", size)[1:] + tail + (struct.pack(">I", size + len(first))[1:] if second else b"") + first + second)


def make_color_font_seeds():
    palette = pack(0, 4, 1, 4, 0, 14, 0) + bytes.fromhex("0000ffff 00ff00ff ff0000ff 00000080")
    emoji = [CHECK, WOMAN, LAPTOP, ROCKET, CODER, FLAG]
    records = b"".join(pack(glyph, 2 * index, 2) for index, glyph in enumerate(emoji))
    layers = pack(0, len(emoji), 0, 14, 0, 14 + len(records), 2 * len(emoji)) + records + pack(SQUARE, 0, TRIANGLE, 1) * len(emoji)

    solid = lambda color, alpha=1.0: b"\x02" + pack(color, int(alpha * 16384))
    shape = lambda glyph, inner: paint(10, inner, pack(glyph))
    stops = lambda *of: b"\0" + pack(len(of)) + b"".join(pack(int(offset * 16384)) + color[1:] for offset, color in of)
    transform = struct.pack(">6i", 32768, 6554, -6554, 32768, 100 << 16, 0)
    turned = lambda inner: b"\x0c" + struct.pack(">I", 7)[1:] + struct.pack(">I", 7 + len(inner))[1:] + inner + transform
    paints = {
        CHECK: shape(SQUARE, paint(4, stops((0, solid(0)), (1, solid(2))), pack(100, 0, 900, 0, 100, 800))),
        WOMAN: shape(SQUARE, paint(6, stops((0, solid(1)), (0.5, solid(0, 0.5)), (1, solid(0, 0))), pack(500, 400, 0, 500, 400, 400))),
        LAPTOP: paint(32, shape(SQUARE, solid(2)), b"\x05", shape(TRIANGLE, solid(0))),
        ROCKET: paint(32, solid(3), b"\x14", paint(18, shape(SQUARE, solid(1)), pack(8192, 16384, 500, 0))),
        CODER: turned(paint(14, shape(TRIANGLE, solid(0)), pack(50, 0))),
        FLAG: b"\x0b" + pack(CODER),
    }
    listed, bodies = struct.pack(">I", len(paints)), b""
    for glyph, table in paints.items():
        listed += pack(glyph) + struct.pack(">I", 4 + 6 * len(paints) + len(bodies))
        bodies += table
    graphs = pack(1, *[0] * 7, 34, *[0] * 8) + listed + bodies

    # The rows' filters add up to any index, so the palette has all of them.
    rows = [bytes((x * y) & 7 for x in range(16)) for y in range(16)]
    picture = png(16, 16, 3, 8, rows, palette=bytes(range(256)) * 3, trns=bytes(255 - index for index in range(256)))
    data, offsets = b"", []
    for _ in range(CHECK, FLAG + 1):
        offsets.append(len(data))
        data += bytes([16, 16, 1, 13, 17]) + struct.pack(">I", len(picture)) + picture
    offsets.append(len(data))
    size = pack(0, 56, 0, 0, 0, 1, 0, 0) + bytes(24) + pack(CHECK, FLAG) + bytes([14, 14, 32, 1])
    strikes = pack(3, 0, 0, 1) + size + pack(CHECK, FLAG, 0, 8, 1, 17, 0, 4) + struct.pack(">%dI" % len(offsets), *offsets)

    write(SEEDS / "colorfont" / "layers.font", emoji_font({"COLR": layers, "CPAL": palette}, True))
    write(SEEDS / "colorfont" / "graphs.font", emoji_font({"COLR": graphs, "CPAL": palette}, True))
    write(SEEDS / "colorfont" / "pictures.font", emoji_font({"CBLC": strikes, "CBDT": pack(3, 0) + data}, False))


def generate(args):
    images = make_pngs()
    if args.cjpeg:
        make_jpegs(args.cjpeg)
        make_photos(args.cjpeg)
    write(SEEDS / "font" / "tiny.ttf", make_truetype())
    cff, count = make_cff()
    write(SEEDS / "font" / "tiny.otf", make_opentype(cff, count))
    write(SEEDS / "cff" / "tiny.cff", struct.pack(">H", count) + cff)
    make_text_seeds(images)
    make_book_seeds()
    make_crossref_seeds()
    make_mermaid_seeds()
    make_shaping_seeds()
    make_pdf_page_seeds()
    make_color_font_seeds()
    make_serve_seeds()
    if args.rayomd:
        make_pdfs(args.rayomd)


# Collect -----------------------------------------------------------------------------------------

LITERAL = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
ESCAPE = re.compile(r"\\(x[0-9A-Fa-f]{1,2}|u[0-9A-Fa-f]{4}|U[0-9A-Fa-f]{8}|[0-7]{1,3}|.)", re.S)
SIMPLE_ESCAPES = {"n": b"\n", "t": b"\t", "r": b"\r", "a": b"\a", "b": b"\b", "f": b"\f", "v": b"\v"}


def unescape(literal):
    """The bytes of a C++ string literal's text: UTF-8 text, \\x bytes, \\u code points."""
    out = b""
    at = 0
    for match in ESCAPE.finditer(literal):
        out += literal[at:match.start()].encode("utf-8")
        at = match.end()
        escape = match.group(1)
        if escape[0] == "x":
            out += bytes([int(escape[1:], 16)])
        elif escape[0] in "uU" and len(escape) > 1:
            out += chr(int(escape[1:], 16)).encode("utf-8", "surrogatepass")
        elif escape[0] in "01234567":
            out += bytes([int(escape, 8) & 255])
        else:
            out += SIMPLE_ESCAPES.get(escape, escape.encode("utf-8"))
    return out + literal[at:].encode("utf-8")


def literals(path):
    """The longer C++ string literals of a test file, adjacent ones joined, escapes decoded."""
    out = []
    text = path.read_text(encoding="utf-8", errors="replace")
    for statement in re.split(r";|\n\s*\n", text):
        found = LITERAL.findall(statement)
        if not found:
            continue
        value = b"".join(unescape(literal) for literal in found)
        if len(value) >= 12:
            out.append(value)
    return out


# What run.sh gives the build targets' -max_len: libFuzzer cuts a longer input, whose last byte
# (DocumentOptions) is then some byte of a document.
MAX_BUILD_INPUT = 131072


def collect(args):
    out = pathlib.Path(args.out)
    for folder in SEEDS.iterdir():
        if folder.is_dir():
            for target in DOCUMENT_TARGETS if folder.name == "buildpdf" else [folder.name]:
                (out / target).mkdir(parents=True, exist_ok=True)
                for item in folder.iterdir():
                    shutil.copy(item, out / target / item.name)
    for target in ("jpeg", "photo"):
        (out / target).mkdir(parents=True, exist_ok=True)
        for item in (SEEDS / "image").glob("*.jpg"):
            shutil.copy(item, out / target / item.name)
    # The image and SVG seeds are fonts' and SVG's too: svg gets the SVGs, font the fonts.
    markdown = [ROOT / "tester.md"] + sorted((ROOT / "docs").rglob("*.md"))
    documents = [path.read_bytes() for path in markdown]
    for test in sorted((ROOT / "tests").glob("*.inc")) + [ROOT / "tests" / "core_tests.cpp"]:
        documents += literals(test)
    seen = set()
    for index, document in enumerate(documents):
        digest = hashlib.sha1(document).hexdigest()
        if digest in seen:
            continue
        seen.add(digest)
        prefix = OPTION_PREFIXES[index % len(OPTION_PREFIXES)]
        for target in DOCUMENT_TARGETS:
            write(out / target / ("doc-%s" % digest[:16]), prefix + document)
        if b"<svg" in document:
            write(out / "svg" / ("doc-%s" % digest[:16]), document[document.find(b"<svg"):])
    for document in markdown:
        for prefix in OPTION_PREFIXES:
            write(out / "buildpdf" / ("%s-%s" % (document.stem, prefix.hex())), prefix + document.read_bytes())
        for prefix in DECK_PREFIXES:
            write(out / "builddeck" / ("%s-%s" % (document.stem, prefix.hex())), prefix + document.read_bytes())
    # The repository's documents as books of up to eight files, each within MAX_BUILD_INPUT with
    # its two option bytes and separators; a document longer than that alone is left out.
    books, files, size = [], [], 2
    for path in markdown:
        data = path.read_bytes()
        if len(data) + 2 > MAX_BUILD_INPUT:
            continue
        if files and (len(files) == 8 or size + 1 + len(data) > MAX_BUILD_INPUT):
            books.append(files)
            files, size = [], 2
        size += len(data) + (1 if files else 0)
        files.append(data)
    if files:
        books.append(files)
    for index, files in enumerate(books):
        write(out / "buildbook" / ("docs-%d" % index), OPTION_PREFIXES[index % len(OPTION_PREFIXES)] + b"\0".join(files))
    count = sum(1 for _ in out.rglob("*") if _.is_file())
    print("collected %d seeds into %s" % (count, out))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    gen = sub.add_parser("generate")
    gen.add_argument("--rayomd")
    gen.add_argument("--cjpeg")
    col = sub.add_parser("collect")
    col.add_argument("out")
    args = parser.parse_args()
    return generate(args) if args.command == "generate" else collect(args)


if __name__ == "__main__":
    sys.exit(main())
