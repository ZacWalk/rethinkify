"""Vector source for Rethinkify's robot: a friendly reviewer with the light bulb of an idea over its head.

The robot is drawn once, in its own coordinates - its head centred on x = 150 - and placed three ways: the app icon,
square, its head and bulb filling it; the whole robot, for the installer's welcome page and the web; and the
installer's header, the icon on white. A small icon leaves out what would blur and keeps its lines a pixel wide.
"""

from __future__ import annotations

import math
import struct
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Union

sys.dont_write_bytecode = True
from iconlib import Canvas, Colour, Paint, generate

ROOT = Path(__file__).resolve().parents[1]
SVG_PATH = ROOT / "src/res/logo.svg"
ROBOT_SVG_PATH = ROOT / "src/res/robot.svg"
HEADER_PATH = ROOT / "packaging/installer-header.bmp"
WELCOME_PATH = ROOT / "packaging/installer-welcome.bmp"

NAVY: Colour = (32, 52, 114)
WHITE: Colour = (255, 255, 255)
SHADE: Colour = (209, 223, 237)
BLUE: Colour = (47, 120, 212)
SHINE: Colour = (99, 207, 242)
SMILE: Colour = (111, 213, 242)
GOLD: Colour = (247, 188, 50)
FILAMENT: Colour = (255, 243, 198)

OUTLINE = 6.5
BULB = (150.0, 86.0)
GLASS = 30.0
RAY_ANGLES = (-94.0, -63.0, -32.0, 0.0, 32.0, 63.0, 94.0)
RAY_FROM, RAY_TO, RAY_WIDTH = 45.0, 62.0, 7.5
# Where the whole robot is cut, as the reference artwork cuts it: across its chest, below the check
CHEST_CUT = 382.0


@dataclass(frozen=True)
class Gradient:
    """Linear from (x1, y1) to (x2, y2), or radial about (x1, y1) out to r when r is given, in robot coordinates."""

    name: str
    start: Colour
    end: Colour
    x1: float
    y1: float
    x2: float = 0.0
    y2: float = 0.0
    r: float = 0.0

    def svg(self) -> str:
        stops = (f'<stop offset="0" stop-color="{_hex(self.start)}"/>'
                 f'<stop offset="1" stop-color="{_hex(self.end)}"/>')
        if self.r:
            return (f'<radialGradient id="{self.name}" cx="{_n(self.x1)}" cy="{_n(self.y1)}" r="{_n(self.r)}" '
                    f'gradientUnits="userSpaceOnUse">{stops}</radialGradient>')
        return (f'<linearGradient id="{self.name}" x1="{_n(self.x1)}" y1="{_n(self.y1)}" x2="{_n(self.x2)}" '
                f'y2="{_n(self.y2)}" gradientUnits="userSpaceOnUse">{stops}</linearGradient>')


Ink = Union[Colour, Gradient]

FACE = Gradient("face", (42, 74, 159), (27, 49, 114), 0, 168, 0, 250)
EYE = Gradient("eye", (176, 238, 252), (79, 194, 234), 0, 191, 0, 212)
GLASS_LIGHT = Gradient("glass", (255, 246, 191), (245, 180, 37), 154, 90, r=38)
METAL = Gradient("metal", (244, 247, 251), (179, 198, 220), 0, 122, 0, 152)
BODY = Gradient("body", WHITE, SHADE, 0, 290, 0, 380)
ARM = Gradient("arm", WHITE, SHADE, 0, 300, 0, 380)


@dataclass(frozen=True)
class Place:
    """Robot coordinates to a canvas's view: scaled, then moved."""

    scale: float
    dx: float
    dy: float

    def point(self, x: float, y: float) -> tuple[float, float]:
        return x * self.scale + self.dx, y * self.scale + self.dy


def _n(value: float, places: int = 2) -> str:
    text = f"{value:.{places}f}".rstrip("0").rstrip(".")
    return "0" if text in ("-0", "") else text


def _hex(colour: Colour) -> str:
    return f"#{colour[0]:02x}{colour[1]:02x}{colour[2]:02x}"


def _ref(ink: Ink) -> str:
    return f"url(#{ink.name})" if isinstance(ink, Gradient) else _hex(ink)


def _paint(ink: Ink, place: Place) -> Paint:
    """The ink as the canvas asks for it: in the canvas's view, read back into robot coordinates."""
    if not isinstance(ink, Gradient):
        return ink
    steps = 512
    lut = tuple(tuple(int(round(a + (b - a) * i / steps)) for a, b in zip(ink.start, ink.end))
                for i in range(steps + 1))
    s = place.scale
    if ink.r:
        cx, cy, inv = ink.x1 * s + place.dx, ink.y1 * s + place.dy, steps / (ink.r * s)
        hypot = math.hypot

        def radial(px: float, py: float) -> Colour:
            idx = int(hypot(px - cx, py - cy) * inv + 0.5)
            return lut[steps] if idx >= steps else lut[idx]

        return radial
    dx, dy = ink.x2 - ink.x1, ink.y2 - ink.y1
    denom = (dx * dx + dy * dy or 1.0) * s
    ax, ay = dx * steps / denom, dy * steps / denom
    base = -(place.dx * ax + place.dy * ay) - (ink.x1 * dx + ink.y1 * dy) * steps / (denom / s) + 0.5

    def linear(px: float, py: float) -> Colour:
        idx = int(px * ax + py * ay + base)
        return lut[0] if idx <= 0 else lut[steps] if idx >= steps else lut[idx]

    return linear


def _segments(radius_px: float, degrees: float) -> int:
    """Enough straight pieces that a curve this size strays from itself by under a tenth of a sample."""
    if radius_px <= 0:
        return 1
    step = 2 * math.degrees(math.acos(max(-1.0, 1 - 0.1 / radius_px)))
    return max(2, min(256, math.ceil(abs(degrees) / max(step, 0.5))))


def _on_circle(cx: float, cy: float, r: float, degrees: float) -> tuple[float, float]:
    a = math.radians(degrees)
    return cx + r * math.cos(a), cy + r * math.sin(a)


# A path is a tuple of commands in robot coordinates: ("M", x, y), ("L", x, y), ("Q", cx, cy, x, y), an arc about a
# centre from one angle to another - ("A", cx, cy, r, from, to), degrees clockwise from +x - and ("Z",) to close it.
Path = tuple


def _flatten(path: Path, samples_per_unit: float) -> tuple[list[tuple[float, float]], bool]:
    points: list[tuple[float, float]] = []
    closed = False
    for command in path:
        op = command[0]
        if op in ("M", "L"):
            points.append((command[1], command[2]))
        elif op == "Q":
            (x0, y0), (cx, cy, x1, y1) = points[-1], command[1:]
            n = _segments(math.hypot(x1 - x0, y1 - y0) * samples_per_unit, 90)
            for i in range(1, n + 1):
                t = i / n
                u = 1 - t
                points.append((u * u * x0 + 2 * u * t * cx + t * t * x1, u * u * y0 + 2 * u * t * cy + t * t * y1))
        elif op == "A":
            cx, cy, r, a0, a1 = command[1:]
            n = _segments(r * samples_per_unit, a1 - a0)
            points.extend(_on_circle(cx, cy, r, a0 + (a1 - a0) * i / n) for i in range(1 if points else 0, n + 1))
        elif op == "Z":
            closed = True
    return points, closed


def _d(path: Path) -> str:
    out = []
    for command in path:
        op = command[0]
        if op in ("M", "L"):
            out.append(f"{op}{_n(command[1])} {_n(command[2])}")
        elif op == "Q":
            out.append("Q" + " ".join(_n(v) for v in command[1:]))
        elif op == "A":
            cx, cy, r, a0, a1 = command[1:]
            x, y = _on_circle(cx, cy, r, a1)
            out.append(f"A{_n(r)} {_n(r)} 0 {int(abs(a1 - a0) > 180)} {int(a1 > a0)} {_n(x)} {_n(y)}")
        else:
            out.append("Z")
    return " ".join(out)


def arc(cx: float, cy: float, r: float, a0: float, a1: float) -> Path:
    return (("M", *_on_circle(cx, cy, r, a0)), ("A", cx, cy, r, a0, a1))


@dataclass(frozen=True)
class Box:
    """A rounded rectangle."""

    x: float
    y: float
    w: float
    h: float
    r: float
    ink: Ink

    def draw(self, canvas: Canvas, place: Place) -> None:
        r = min(self.r, self.w / 2, self.h / 2)
        n = _segments(r * place.scale * canvas.scale, 90)
        points = []
        for cx, cy, a in ((self.x + self.w - r, self.y + r, -90), (self.x + self.w - r, self.y + self.h - r, 0),
                          (self.x + r, self.y + self.h - r, 90), (self.x + r, self.y + r, 180)):
            points.extend(place.point(*_on_circle(cx, cy, r, a + 90 * i / n)) for i in range(n + 1))
        canvas.polygon(points, _paint(self.ink, place))

    def svg(self) -> str:
        return (f'<rect x="{_n(self.x)}" y="{_n(self.y)}" width="{_n(self.w)}" height="{_n(self.h)}" '
                f'rx="{_n(self.r)}" fill="{_ref(self.ink)}"/>')


@dataclass(frozen=True)
class Disc:
    cx: float
    cy: float
    r: float
    ink: Ink

    def draw(self, canvas: Canvas, place: Place) -> None:
        canvas.circle(*place.point(self.cx, self.cy), self.r * place.scale, _paint(self.ink, place))

    def svg(self) -> str:
        return f'<circle cx="{_n(self.cx)}" cy="{_n(self.cy)}" r="{_n(self.r)}" fill="{_ref(self.ink)}"/>'


@dataclass(frozen=True)
class Fill:
    path: Path
    ink: Ink

    def draw(self, canvas: Canvas, place: Place) -> None:
        points, _ = _flatten(self.path, place.scale * canvas.scale)
        canvas.polygon([place.point(x, y) for x, y in points], _paint(self.ink, place))

    def svg(self) -> str:
        return f'<path d="{_d(self.path)}" fill="{_ref(self.ink)}"/>'


@dataclass(frozen=True)
class Stroke:
    """A line along a path, its ends and corners round."""

    path: Path
    width: float
    ink: Ink

    def draw(self, canvas: Canvas, place: Place) -> None:
        points, closed = _flatten(self.path, place.scale * canvas.scale)
        if closed:
            points.append(points[0])
        canvas.line([place.point(x, y) for x, y in points], self.width * place.scale, _paint(self.ink, place))

    def svg(self) -> str:
        return (f'<path d="{_d(self.path)}" fill="none" stroke="{_ref(self.ink)}" stroke-width="{_n(self.width)}" '
                'stroke-linecap="round" stroke-linejoin="round"/>')


Shape = Union[Box, Disc, Fill, Stroke]


def outlined(shape: Shape, outline: float) -> list[Shape]:
    """A part with the navy line round it that every part of the robot has, drawn beneath it."""
    if isinstance(shape, Box):
        edge: Shape = Box(shape.x - outline, shape.y - outline, shape.w + 2 * outline, shape.h + 2 * outline,
                          shape.r + outline, NAVY)
    elif isinstance(shape, Disc):
        edge = Disc(shape.cx, shape.cy, shape.r + outline, NAVY)
    elif isinstance(shape, Fill):
        edge = Stroke(shape.path, 2 * outline, NAVY)
    else:
        edge = Stroke(shape.path, shape.width + 2 * outline, NAVY)
    return [edge, shape]


def _glass() -> Path:
    """The bulb's glass: a circle that narrows to its neck, the curves meeting the circle along it."""
    cx, cy = BULB
    left, right = _on_circle(cx, cy, GLASS, 150), _on_circle(cx, cy, GLASS, 30)
    reach = 20.0
    return (("M", 137.0, 124.0),
            ("Q", left[0] + reach * 0.5, left[1] + reach * math.sqrt(0.75), *left),
            ("A", cx, cy, GLASS, 150.0, 390.0),
            ("Q", right[0] - reach * 0.5, right[1] + reach * math.sqrt(0.75), 163.0, 124.0),
            ("Z",))


def _torso(outline: float) -> list[Shape]:
    parts: list[Shape] = []
    for top, bottom in ((66.0, 46.0), (234.0, 254.0)):
        parts += outlined(Stroke((("M", top, 312.0), ("L", bottom, 430.0)), 36.0, ARM), outline)
    body: Path = (("M", 84.0, 430.0), ("L", 92.0, 304.0), ("Q", 94.0, 282.0, 116.0, 282.0), ("L", 184.0, 282.0),
                  ("Q", 206.0, 282.0, 208.0, 304.0), ("L", 216.0, 430.0), ("Z",))
    parts += outlined(Fill(body, BODY), outline)
    parts.append(Box(128.0, 258.0, 44.0, 30.0, 6.0, NAVY))
    for cx in (66.0, 234.0):
        parts += outlined(Disc(cx, 300.0, 21.0, BLUE), outline)
        parts.append(Disc(cx - 6.0, 294.0, 7.5, SHINE))
    parts.append(Box(111.0, 304.0, 78.0, 70.0, 14.0, FACE))
    parts.append(Stroke((("M", 128.0, 340.0), ("L", 143.0, 355.0), ("L", 172.0, 319.0)), 11.0, GOLD))
    return parts


def robot(size: int | None = None, whole: bool = False, pixel: float = 0.0) -> list[Shape]:
    """The robot's parts, back to front, as many as an icon `size` pixels across shows - for a vector, all of them.
    From 64 pixels the bulb's filament and the ears' shine; from 48 the seven rays, the bulb's highlight and the band
    round its base; from 32 five rays and the smile; below that its outline, face and eyes. `pixel`, in the robot's
    units, is as thin as a line may be drawn."""
    cx, cy = BULB
    outline = max(OUTLINE, pixel)
    shows = lambda least: size is None or size >= least  # noqa: E731
    parts: list[Shape] = []
    if shows(32):
        for degrees in RAY_ANGLES if shows(48) else RAY_ANGLES[1:-1]:
            a = math.radians(degrees)
            ray: Path = (("M", cx + RAY_FROM * math.sin(a), cy - RAY_FROM * math.cos(a)),
                         ("L", cx + RAY_TO * math.sin(a), cy - RAY_TO * math.cos(a)))
            parts.append(Stroke(ray, max(RAY_WIDTH, pixel), GOLD))
    if whole:
        parts += _torso(outline)
    for x, shine in ((42.0, 48.0), (228.0, 241.0)):
        parts += outlined(Box(x, 178.0, 30.0, 64.0, 13.0, BLUE), outline)
        if shows(64):
            parts.append(Box(shine, 186.0, 11.0, 48.0, 5.5, SHINE))
    # The head, lit from above right: shaded along its left and below
    parts += outlined(Box(65.0, 152.0, 170.0, 116.0, 46.0, SHADE), outline)
    parts.append(Box(72.0, 154.0, 161.0, 105.0, 41.0, WHITE))
    parts.append(Box(87.0, 168.0, 126.0, 82.0, 27.0, FACE))
    for x in (111.0, 167.0):
        parts.append(Box(x, 191.0, 22.0, 21.0, 10.5, EYE))
    if shows(32):
        parts.append(Stroke(arc(cx, 212.0, 17.0, 35.0, 145.0), max(6.5, pixel), SMILE))
    parts += outlined(Box(135.0, 122.0, 30.0, 24.0, 7.0, METAL), outline)
    if shows(48):
        parts.append(Stroke((("M", 135.0, 139.0), ("L", 165.0, 139.0)), 3.5, NAVY))
    parts += outlined(Fill(_glass(), GLASS_LIGHT), outline)
    if shows(48):
        parts.append(Stroke(arc(cx, cy, 21.0, 198.0, 246.0), 6.0, WHITE))
    if shows(64):
        for side in (-1, 1):
            wire: Path = (("M", cx + side * 10.0, 94.0), ("L", cx + side * 4.5, 106.0), ("L", cx + side * 4.5, 124.0))
            parts.append(Stroke(wire, 4.5, FILAMENT))
    return parts


def icon_place(rays: bool, outline: float = OUTLINE, margin: float = 2.0) -> Place:
    """The head and bulb - and the rays where they are drawn - centred in the icon's 0..100 square."""
    left, right = 42.0 - outline, 258.0 + outline
    top = BULB[1] - RAY_TO - RAY_WIDTH / 2 if rays else BULB[1] - GLASS - outline
    bottom = 268.0 + outline
    scale = (100.0 - 2 * margin) / max(right - left, bottom - top)
    return Place(scale, 50.0 - (left + right) / 2 * scale, 50.0 - (top + bottom) / 2 * scale)


def _icon_parts(size: int) -> tuple[list[Shape], Place]:
    rays = size >= 32
    place = icon_place(rays)
    # A line under a pixel wide fades out, so a small icon draws its lines a pixel wide, and fits them in
    pixel = 100.0 / size / place.scale
    if pixel > OUTLINE:
        place = icon_place(rays, pixel)
        pixel = 100.0 / size / place.scale
    return robot(size, pixel=pixel), place


def draw(canvas: Canvas) -> None:
    """The robot's head under its light bulb, the icon's details as many as its size shows."""
    parts, place = _icon_parts(canvas.size)
    for part in parts:
        part.draw(canvas, place)


def draw_whole(canvas: Canvas) -> None:
    """The whole robot, centred in a square."""
    left, right, top = 26.0, 274.0, 16.0
    scale = canvas.view / (CHEST_CUT - top)
    place = Place(scale, canvas.view / 2 - (left + right) / 2 * scale, -top * scale)
    for part in robot(whole=True):
        part.draw(canvas, place)


def _svg(parts: list[Shape], view_box: str, transform: str = "") -> str:
    gradients: dict[str, Gradient] = {}
    for part in parts:
        if isinstance(part.ink, Gradient):
            gradients.setdefault(part.ink.name, part.ink)
    lines = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="{view_box}">', "  <title>Rethinkify</title>"]
    if gradients:
        lines += ["  <defs>", *(f"    {g.svg()}" for g in gradients.values()), "  </defs>"]
    indent = "  "
    if transform:
        lines.append(f'  <g transform="{transform}">')
        indent = "    "
    lines += [indent + part.svg() for part in parts]
    if transform:
        lines.append("  </g>")
    lines.append("</svg>")
    return "\n".join(lines) + "\n"


def svg() -> str:
    """The icon as SVG, in the same 0..100 square draw(canvas) fills at its largest."""
    place = icon_place(rays=True)
    return _svg(robot(), "0 0 100 100",
                f"translate({_n(place.dx, 4)} {_n(place.dy, 4)}) scale({_n(place.scale, 6)})")


def robot_svg() -> str:
    """The whole robot as SVG, cut across its chest as the reference artwork is."""
    return _svg(robot(whole=True), f"26 16 248 {_n(CHEST_CUT - 16)}")


def _rgba(size: int, view: float, place: Place, parts: list[Shape]) -> bytes:
    canvas = Canvas(size, view)
    for part in parts:
        part.draw(canvas, place)
    return canvas.rgba()


def _bmp24(width: int, height: int, rgb: bytes) -> bytes:
    """An uncompressed 24-bit bitmap, as NSIS's pages show one."""
    stride = (width * 3 + 3) & ~3
    pixels = bytearray()
    for y in reversed(range(height)):
        row = rgb[y * width * 3:(y + 1) * width * 3]
        bgr = bytearray(row)
        bgr[0::3], bgr[2::3] = row[2::3], row[0::3]
        pixels += bgr + bytes(stride - width * 3)
    header = struct.pack("<IiiHHIIiiII", 40, width, height, 1, 24, 0, len(pixels), 2835, 2835, 0, 0)
    return struct.pack("<2sIHHI", b"BM", 54 + len(pixels), 0, 0, 54) + header + bytes(pixels)


def _over(ground: list[float], rgba: bytes, offset: int) -> None:
    alpha = rgba[offset + 3] / 255.0
    for c in range(3):
        ground[c] = rgba[offset + c] * alpha + ground[c] * (1 - alpha)


def installer_header() -> bytes:
    """The header of the installer's inner pages: the icon at its right, on the pages' white."""
    width, height, side = 150, 57, 49
    parts, place = _icon_parts(side)
    icon = _rgba(side, 100.0, place, parts)
    left, top = width - side - 6, (height - side) // 2
    rgb = bytearray()
    for y in range(height):
        for x in range(width):
            pixel = [255.0, 255.0, 255.0]
            if left <= x < left + side and top <= y < top + side:
                _over(pixel, icon, ((y - top) * side + x - left) * 4)
            rgb += bytes(int(round(c)) for c in pixel)
    return _bmp24(width, height, bytes(rgb))


def installer_welcome() -> bytes:
    """The welcome and finish pages' panel: the whole robot on the app's dark ground, its bulb lighting the code
    above it."""
    width, height = 164, 314
    scale = 0.62
    place = Place(scale, width / 2 - 150.0 * scale, height - CHEST_CUT * scale)
    figure = _rgba(height, float(height), place, robot(whole=True))
    glow_x, glow_y = place.point(*BULB)
    top_colour, bottom_colour, glow_colour = (46, 51, 61), (19, 22, 28), (255, 196, 70)
    # Code over the robot, as a minimap draws it: indented lines, one added and one taken away
    code = ((0, 34, 0), (1, 52, 0), (1, 30, 1), (2, 44, 0), (1, 58, -1), (0, 26, 0), (1, 40, 0))
    rgb = bytearray()
    for y in range(height):
        t = y / (height - 1)
        ground = [a + (b - a) * t for a, b in zip(top_colour, bottom_colour)]
        row = 14 + 9 * len(code)
        line = (y - 14) // 9 if 14 <= y < row else -1
        for x in range(width):
            pixel = list(ground)
            if line >= 0 and 4 <= (y - 14) % 9 < 8:
                indent, length, change = code[line]
                start = 20 + indent * 12
                if start <= x < start + length * 2:
                    tint = (64, 160, 104) if change > 0 else (196, 82, 80) if change < 0 else (78, 86, 100)
                    pixel = [g + (c - g) * 0.55 for g, c in zip(pixel, tint)]
            glow = max(0.0, 1.0 - math.hypot(x - glow_x, y - glow_y) / 78.0)
            pixel = [p + (g - p) * 0.38 * glow * glow for p, g in zip(pixel, glow_colour)]
            _over(pixel, figure, (y * height + x) * 4)
            rgb += bytes(int(round(c)) for c in pixel)
    return _bmp24(width, height, bytes(rgb))


def _sync(path: Path, expected: bytes, check: bool) -> int:
    current = path.read_bytes() if path.exists() else None
    if current == expected:
        return 0
    if check:
        print(f"STALE: {path}")
        return 1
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
                return _sync(Path(out), svg().encode("utf-8"), check)

    status = generate(draw, ROOT / "src/res/app.ico", {
        ROOT / "src/res/app-icon.bmp": 128,
        ROOT / "src/res/app-icon.icns": 512,
    }, {"whole": draw_whole})
    if not has_output and "--help" not in argv and "-h" not in argv:
        status |= _sync(SVG_PATH, svg().encode("utf-8"), check)
        status |= _sync(ROBOT_SVG_PATH, robot_svg().encode("utf-8"), check)
        status |= _sync(HEADER_PATH, installer_header(), check)
        status |= _sync(WELCOME_PATH, installer_welcome(), check)
    return status


if __name__ == "__main__":
    raise SystemExit(main())
