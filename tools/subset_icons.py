#!/usr/bin/env python3
# subset_icons.py - Makes src/res/icons.ttf: the glyphs of Fluent UI System Icons that src/rt_icons.h names.
#
# Rethinkify draws its bars' and address box's icons from the font Diffractor, ImageWalker and Potato embed whole,
# FluentSystemIcons-Resizable.ttf (Microsoft's, MIT licensed), but keeps only the code points it uses, so the
# executable grows by kilobytes rather than a megabyte and a half and draws the same glyphs as its siblings on every
# system. The standard library is sufficient: the font is TrueType outlines, and keeping some of its glyphs is a
# matter of copying them and writing the tables that index them again.
#
#   python tools/subset_icons.py                       # from a sibling checkout's copy of the font
#   python tools/subset_icons.py --font <path.ttf>     # from another copy
#   python tools/subset_icons.py --check               # icons.ttf maps every code point rt_icons.h names

from __future__ import annotations

import argparse
import re
import struct
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
ICONS_HEADER = REPO_ROOT / "src" / "rt_icons.h"
OUTPUT = REPO_ROOT / "src" / "res" / "icons.ttf"
SIBLING_FONTS = [
    REPO_ROOT.parent / "imagewalker" / "src30" / "Res" / "FluentSystemIcons-Resizable.ttf",
    REPO_ROOT.parent / "diffractor" / "src" / "Res" / "FluentSystemIcons-Resizable.ttf",
    REPO_ROOT.parent / "potato" / "src" / "potato" / "res" / "FluentSystemIcons-Resizable.ttf",
]

# Kept as they are; GSUB, the icon names as ligatures, is left behind with the glyphs it names.
COPIED_TABLES = ("OS/2", "name")


def code_points(header: Path) -> list[int]:
    found = {int(m.group(1), 16) for m in re.finditer(r"=\s*0x([0-9A-Fa-f]{4,5})\s*,", header.read_text("utf-8"))}
    return sorted(found)


def read_tables(data: bytes) -> dict[str, bytes]:
    count = struct.unpack(">H", data[4:6])[0]
    tables = {}
    for i in range(count):
        tag, _, offset, length = struct.unpack(">4sIII", data[12 + 16 * i : 28 + 16 * i])
        tables[tag.decode("latin-1")] = data[offset : offset + length]
    return tables


def read_cmap(cmap: bytes) -> dict[int, int]:
    count = struct.unpack(">H", cmap[2:4])[0]
    for i in range(count):
        platform, encoding, offset = struct.unpack(">HHI", cmap[4 + 8 * i : 12 + 8 * i])
        if (platform, encoding) not in ((3, 1), (0, 3)) or struct.unpack(">H", cmap[offset : offset + 2])[0] != 4:
            continue
        b = offset
        segments = struct.unpack(">H", cmap[b + 6 : b + 8])[0] // 2
        ends = struct.unpack(f">{segments}H", cmap[b + 14 : b + 14 + 2 * segments])
        starts = struct.unpack(f">{segments}H", cmap[b + 16 + 2 * segments : b + 16 + 4 * segments])
        deltas = struct.unpack(f">{segments}h", cmap[b + 16 + 4 * segments : b + 16 + 6 * segments])
        ranges_at = b + 16 + 6 * segments
        ranges = struct.unpack(f">{segments}H", cmap[ranges_at : ranges_at + 2 * segments])
        result = {}
        for k in range(segments):
            for c in range(starts[k], ends[k] + 1):
                if c == 0xFFFF:
                    continue
                if ranges[k] == 0:
                    glyph = (c + deltas[k]) & 0xFFFF
                else:
                    at = ranges_at + 2 * k + ranges[k] + 2 * (c - starts[k])
                    glyph = struct.unpack(">H", cmap[at : at + 2])[0]
                    if glyph:
                        glyph = (glyph + deltas[k]) & 0xFFFF
                if glyph:
                    result[c] = glyph
        return result
    raise SystemExit("the font has no Unicode BMP character map (format 4)")


def read_glyphs(tables: dict[str, bytes]) -> list[bytes]:
    count = struct.unpack(">H", tables["maxp"][4:6])[0]
    long_offsets = struct.unpack(">h", tables["head"][50:52])[0] == 1
    loca = tables["loca"]
    if long_offsets:
        offsets = struct.unpack(f">{count + 1}I", loca[: 4 * (count + 1)])
    else:
        offsets = [2 * o for o in struct.unpack(f">{count + 1}H", loca[: 2 * (count + 1)])]
    glyf = tables["glyf"]
    return [glyf[offsets[g] : offsets[g + 1]] for g in range(count)]


def read_metrics(tables: dict[str, bytes], count: int) -> list[tuple[int, int]]:
    long_count = struct.unpack(">H", tables["hhea"][34:36])[0]
    hmtx = tables["hmtx"]
    result = [struct.unpack(">Hh", hmtx[4 * i : 4 * i + 4]) for i in range(long_count)]
    advance = result[-1][0]
    for i in range(count - long_count):
        at = 4 * long_count + 2 * i
        result.append((advance, struct.unpack(">h", hmtx[at : at + 2])[0]))
    return result


# Each component of a composite glyph: where its glyph index is, and that index
def components(glyph: bytes):
    if len(glyph) < 10 or struct.unpack(">h", glyph[:2])[0] >= 0:
        return
    at = 10
    while True:
        flags, index = struct.unpack(">HH", glyph[at : at + 4])
        yield at + 2, index
        at += 4 + (4 if flags & 0x0001 else 2)
        if flags & 0x0008:
            at += 2
        elif flags & 0x0040:
            at += 4
        elif flags & 0x0080:
            at += 8
        if not flags & 0x0020:
            return


def checksum(data: bytes) -> int:
    padded = data + b"\0" * (-len(data) % 4)
    return sum(struct.unpack(f">{len(padded) // 4}I", padded)) & 0xFFFFFFFF


def build_cmap(mapping: dict[int, int]) -> bytes:
    segments = [(c, c, (g - c) & 0xFFFF) for c, g in sorted(mapping.items())] + [(0xFFFF, 0xFFFF, 1)]
    count = len(segments)
    power = 1 << (count.bit_length() - 1)
    subtable = struct.pack(">HHHHHHH", 4, 16 + 8 * count, 0, 2 * count, 2 * power, power.bit_length() - 1,
                           2 * count - 2 * power)
    subtable += struct.pack(f">{count}H", *(s[1] for s in segments)) + b"\0\0"
    subtable += struct.pack(f">{count}H", *(s[0] for s in segments))
    subtable += struct.pack(f">{count}H", *(s[2] for s in segments))
    subtable += struct.pack(f">{count}H", *([0] * count))
    return struct.pack(">HHHHIHHI", 0, 2, 0, 3, 20, 3, 1, 20) + subtable


def subset(font: bytes, wanted: list[int]) -> bytes:
    tables = read_tables(font)
    cmap = read_cmap(tables["cmap"])
    missing = [f"{c:04X}" for c in wanted if c not in cmap]
    if missing:
        raise SystemExit(f"the font has no glyph for {', '.join(missing)}")

    glyphs = read_glyphs(tables)
    metrics = read_metrics(tables, len(glyphs))

    # .notdef, the glyphs the code points name, and the glyphs those are composed of
    keep = {0}
    pending = [cmap[c] for c in wanted]
    while pending:
        g = pending.pop()
        if g in keep:
            continue
        keep.add(g)
        pending.extend(index for _, index in components(glyphs[g]))
    order = sorted(keep)
    renumbered = {old: new for new, old in enumerate(order)}

    glyf = b""
    loca = []
    for old in order:
        glyph = bytearray(glyphs[old])
        for at, index in list(components(bytes(glyph))):
            glyph[at : at + 2] = struct.pack(">H", renumbered[index])
        loca.append(len(glyf))
        glyf += bytes(glyph) + b"\0" * (-len(glyph) % 4)
    loca.append(len(glyf))

    head = bytearray(tables["head"])
    head[8:12] = b"\0\0\0\0"
    head[50:52] = struct.pack(">h", 1)
    hhea = bytearray(tables["hhea"])
    hhea[34:36] = struct.pack(">H", len(order))
    maxp = bytearray(tables["maxp"])
    maxp[4:6] = struct.pack(">H", len(order))
    post = struct.pack(">I", 0x00030000) + tables["post"][4:32]

    out = {
        "cmap": build_cmap({c: renumbered[cmap[c]] for c in wanted}),
        "glyf": glyf,
        "head": bytes(head),
        "hhea": bytes(hhea),
        "hmtx": b"".join(struct.pack(">Hh", *metrics[old]) for old in order),
        "loca": struct.pack(f">{len(loca)}I", *loca),
        "maxp": bytes(maxp),
        "post": post,
    }
    for tag in COPIED_TABLES:
        out[tag] = tables[tag]

    tags = sorted(out)
    count = len(tags)
    power = 1 << (count.bit_length() - 1)
    directory = struct.pack(">IHHHH", 0x00010000, count, 16 * power, power.bit_length() - 1, 16 * (count - power))
    body = b""
    offset = 12 + 16 * count
    for tag in tags:
        data = out[tag]
        directory += struct.pack(">4sIII", tag.encode("latin-1"), checksum(data), offset + len(body), len(data))
        body += data + b"\0" * (-len(data) % 4)

    result = bytearray(directory + body)
    head_at = struct.unpack(">I", directory[12 + 16 * tags.index("head") + 8 : 12 + 16 * tags.index("head") + 12])[0]
    result[head_at + 8 : head_at + 12] = struct.pack(">I", (0xB1B0AFBA - checksum(bytes(result))) & 0xFFFFFFFF)
    return bytes(result)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--font", type=Path, help="FluentSystemIcons-Resizable.ttf to take the glyphs from")
    parser.add_argument("--check", action="store_true", help="verify icons.ttf maps every code point icons.h names")
    args = parser.parse_args()

    wanted = code_points(ICONS_HEADER)

    if args.check:
        mapped = read_cmap(read_tables(OUTPUT.read_bytes())["cmap"])
        missing = [f"{c:04X}" for c in wanted if c not in mapped]
        if missing:
            print(f"{OUTPUT.name} has no glyph for {', '.join(missing)}: run tools/subset_icons.py", file=sys.stderr)
            return 1
        print(f"{OUTPUT.name} maps all {len(wanted)} code points")
        return 0

    source = args.font or next((p for p in SIBLING_FONTS if p.exists()), None)
    if source is None:
        print("No FluentSystemIcons-Resizable.ttf beside this checkout: give one with --font", file=sys.stderr)
        return 1

    result = subset(source.read_bytes(), wanted)
    OUTPUT.write_bytes(result)
    print(f"{OUTPUT.relative_to(REPO_ROOT)}: {len(wanted)} code points, {len(result)} bytes, from {source}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
