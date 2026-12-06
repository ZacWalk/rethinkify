"""Vector source for Rethinkify's blue, gray and orange geometric R monogram."""

from __future__ import annotations

import math
import sys
from pathlib import Path

sys.dont_write_bytecode = True
from iconlib import Canvas, Colour, Paint, generate

ROOT = Path(__file__).resolve().parents[1]
SVG_PATH = ROOT / "src/res/logo.svg"

RIM: tuple[Colour, Colour] = ((112, 124, 142), (56, 64, 78))
BG: tuple[Colour, Colour] = ((34, 39, 48), (21, 24, 31))
CUT: Colour = (27, 31, 39)
BLUE: tuple[Colour, Colour] = ((98, 184, 255), (42, 122, 232))
ORANGE_LEG: tuple[Colour, Colour] = ((255, 168, 72), (235, 102, 36))
ORANGE_DOT: tuple[Colour, Colour] = ((255, 198, 104), (242, 114, 42))


def _lut(start: Colour, end: Colour, steps: int = 512) -> tuple[Colour, ...]:
    return tuple(
        (
            int(round(start[0] + (end[0] - start[0]) * i / steps)),
            int(round(start[1] + (end[1] - start[1]) * i / steps)),
            int(round(start[2] + (end[2] - start[2]) * i / steps)),
        )
        for i in range(steps + 1)
    )


def _linear(x1: float, y1: float, x2: float, y2: float, start: Colour, end: Colour) -> Paint:
    steps = 512
    lut = _lut(start, end, steps)
    dx, dy = x2 - x1, y2 - y1
    denom = dx * dx + dy * dy or 1.0
    sx, sy = dx * steps / denom, dy * steps / denom
    base = -(x1 * sx + y1 * sy) + 0.5

    def paint(px: float, py: float) -> Colour:
        idx = int(px * sx + py * sy + base)
        if idx <= 0:
            return lut[0]
        if idx >= steps:
            return lut[steps]
        return lut[idx]

    return paint


def _radial(cx: float, cy: float, radius: float, start: Colour, end: Colour) -> Paint:
    steps = 512
    lut = _lut(start, end, steps)
    inv = steps / (radius or 1.0)
    hypot = math.hypot

    def paint(px: float, py: float) -> Colour:
        idx = int(hypot(px - cx, py - cy) * inv + 0.5)
        return lut[steps] if idx >= steps else lut[idx]

    return paint


def _rounded_rect(canvas: Canvas, x: float, y: float, w: float, h: float, r: float, paint: Paint) -> None:
    r = min(r, w / 2, h / 2)
    pts: list[tuple[float, float]] = []
    corners = (
        (x + w - r, y + r, -math.pi / 2, 0.0),
        (x + w - r, y + h - r, 0.0, math.pi / 2),
        (x + r, y + h - r, math.pi / 2, math.pi),
        (x + r, y + r, math.pi, 3 * math.pi / 2),
    )
    for cx, cy, a0, a1 in corners:
        for i in range(9):
            a = a0 + (a1 - a0) * (i / 8)
            pts.append((cx + r * math.cos(a), cy + r * math.sin(a)))
    canvas.polygon(pts, paint)


def _arc(cx: float, cy: float, radius: float, start_deg: float, end_deg: float, steps: int = 32) -> list[tuple[float, float]]:
    return [
        (cx + radius * math.cos(math.radians(start_deg + (end_deg - start_deg) * i / steps)),
         cy + radius * math.sin(math.radians(start_deg + (end_deg - start_deg) * i / steps)))
        for i in range(steps + 1)
    ]


def _hex(colour: Colour) -> str:
    return f"#{colour[0]:02x}{colour[1]:02x}{colour[2]:02x}"


def draw(canvas: Canvas) -> None:
    """Blue geometric R loop with an orange insight spark and separated kick leg on charcoal gray."""
    _rounded_rect(canvas, 4, 4, 92, 92, 22, _linear(4, 4, 96, 96, *RIM))
    _rounded_rect(canvas, 7.5, 7.5, 85, 85, 19, _linear(10, 8, 90, 92, *BG))

    blue = _linear(24, 18, 72, 78, *BLUE)
    orange_leg = _linear(48, 56, 75, 79, *ORANGE_LEG)
    orange_dot = _radial(49, 36.5, 9, *ORANGE_DOT)

    canvas.line(((53, 55), (73, 77)), 12.0, orange_leg)
    # Dark separation cut keeps the open blue rethink loop distinct from the orange leg at 16 px.
    canvas.line(((42, 54), (56, 54)), 17.5, CUT)
    canvas.line(((28, 77), (28, 23), (52, 23)), 12.0, blue)
    canvas.line(_arc(52, 38.5, 15.5, -90, 90), 12.0, blue)
    canvas.line(((52, 54), (44, 54)), 12.0, blue)
    canvas.circle(50.5, 38.5, 5.5, orange_dot)


def svg() -> str:
    """Return the standalone SVG matching draw(canvas) in the same 0..100 coordinate space."""
    return (
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">\n'
        '  <title>Rethinkify</title>\n'
        '  <defs>\n'
        '    <linearGradient id="rim" x1="4" y1="4" x2="96" y2="96" gradientUnits="userSpaceOnUse">\n'
        f'      <stop offset="0" stop-color="{_hex(RIM[0])}"/>\n'
        f'      <stop offset="1" stop-color="{_hex(RIM[1])}"/>\n'
        '    </linearGradient>\n'
        '    <linearGradient id="bg" x1="10" y1="8" x2="90" y2="92" gradientUnits="userSpaceOnUse">\n'
        f'      <stop offset="0" stop-color="{_hex(BG[0])}"/>\n'
        f'      <stop offset="1" stop-color="{_hex(BG[1])}"/>\n'
        '    </linearGradient>\n'
        '    <linearGradient id="blue" x1="24" y1="18" x2="72" y2="78" gradientUnits="userSpaceOnUse">\n'
        f'      <stop offset="0" stop-color="{_hex(BLUE[0])}"/>\n'
        f'      <stop offset="1" stop-color="{_hex(BLUE[1])}"/>\n'
        '    </linearGradient>\n'
        '    <linearGradient id="orange-leg" x1="48" y1="56" x2="75" y2="79" gradientUnits="userSpaceOnUse">\n'
        f'      <stop offset="0" stop-color="{_hex(ORANGE_LEG[0])}"/>\n'
        f'      <stop offset="1" stop-color="{_hex(ORANGE_LEG[1])}"/>\n'
        '    </linearGradient>\n'
        '    <radialGradient id="orange-dot" cx="49" cy="36.5" r="9" gradientUnits="userSpaceOnUse">\n'
        f'      <stop offset="0" stop-color="{_hex(ORANGE_DOT[0])}"/>\n'
        f'      <stop offset="1" stop-color="{_hex(ORANGE_DOT[1])}"/>\n'
        '    </radialGradient>\n'
        '  </defs>\n'
        '  <rect x="4" y="4" width="92" height="92" rx="22" fill="url(#rim)"/>\n'
        '  <rect x="7.5" y="7.5" width="85" height="85" rx="19" fill="url(#bg)"/>\n'
        '  <line x1="53" y1="55" x2="73" y2="77" stroke="url(#orange-leg)" stroke-width="12" stroke-linecap="round"/>\n'
        f'  <line x1="42" y1="54" x2="56" y2="54" stroke="{_hex(CUT)}" stroke-width="17.5" stroke-linecap="round"/>\n'
        '  <path d="M28 77 V23 H52 A15.5 15.5 0 0 1 52 54 H44" fill="none" stroke="url(#blue)"'
        ' stroke-width="12" stroke-linecap="round" stroke-linejoin="round"/>\n'
        '  <circle cx="50.5" cy="38.5" r="5.5" fill="url(#orange-dot)"/>\n'
        '</svg>\n'
    )


def _sync_svg(path: Path, check: bool) -> int:
    expected = svg().encode("utf-8")
    current = path.read_bytes() if path.exists() else None
    if check:
        if current != expected:
            print(f"STALE: {path}")
            return 1
        return 0
    if current != expected:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(expected)
    return 0


def main() -> int:
    argv = sys.argv[1:]
    check = "--check" in argv
    has_output = any(arg == "--output" or arg.startswith("--output=") for arg in argv)
    if has_output:
        for i, arg in enumerate(argv):
            out = arg.split("=", 1)[1] if arg.startswith("--output=") else (argv[i + 1] if arg == "--output" and i + 1 < len(argv) else None)
            if out and Path(out).suffix.lower() == ".svg":
                return _sync_svg(Path(out), check)

    status = generate(draw, ROOT / "src/res/app.ico", {
        ROOT / "src/res/app-icon.bmp": 128,
        ROOT / "src/res/app-icon.icns": 512,
    })
    if not has_output and "--help" not in argv and "-h" not in argv:
        status |= _sync_svg(SVG_PATH, check)
    return status


if __name__ == "__main__":
    raise SystemExit(main())
