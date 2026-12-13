"""Pixel and asset regressions for Rethinkify's robot icon and its installer art."""

import struct
import unittest
import xml.etree.ElementTree as ET

from generate_icon import (BULB, HEADER_PATH, ROBOT_SVG_PATH, ROOT, SVG_PATH, WELCOME_PATH, _icon_parts, draw,
                           installer_header, installer_welcome, robot_svg, svg)
from iconlib import ICON_SIZES, Canvas, bmp, ico


def _pixel(image: bytes, size: int, x: float, y: float) -> tuple[int, int, int, int]:
    """The icon's pixel at a point in the robot's own coordinates."""
    _, place = _icon_parts(size)
    vx, vy = place.point(x, y)
    px = min(size - 1, max(0, int(vx * size / 100)))
    py = min(size - 1, max(0, int(vy * size / 100)))
    offset = (py * size + px) * 4
    return image[offset], image[offset + 1], image[offset + 2], image[offset + 3]


def _bitmap(data: bytes) -> tuple[int, int, int]:
    """A BMP's width, height and bits per pixel."""
    width, height, _, bits = struct.unpack_from("<iiHH", data, 18)
    return width, height, bits


class IconTests(unittest.TestCase):
    images: dict[int, bytes]

    @classmethod
    def setUpClass(cls) -> None:
        cls.images = {}
        for size in ICON_SIZES:
            canvas = Canvas(size)
            draw(canvas)
            cls.images[size] = canvas.rgba()

    def test_the_robot_stands_on_nothing(self) -> None:
        for size, image in self.images.items():
            with self.subTest(size=size):
                for cx, cy in ((0, 0), (size - 1, 0), (0, size - 1), (size - 1, size - 1)):
                    self.assertEqual(image[(cy * size + cx) * 4 + 3], 0, (size, cx, cy))

    def test_face_eyes_and_bulb_read_at_every_size(self) -> None:
        for size, image in self.images.items():
            with self.subTest(size=size):
                r, g, b, a = _pixel(image, size, 150, 180)
                self.assertEqual(a, 255)
                self.assertTrue(max(r, g) < 100 < 130 < b, ("navy face", size, (r, g, b)))
                r, g, b, a = _pixel(image, size, 122, 201.5)
                self.assertEqual(a, 255)
                self.assertTrue(g > 160 and b > 200 and b > r + 80, ("cyan eye", size, (r, g, b)))
                r, g, b, a = _pixel(image, size, *BULB)
                self.assertEqual(a, 255)
                self.assertTrue(r > 240 and g > 200 and r > b + 60, ("glowing bulb", size, (r, g, b)))

    def test_head_and_rays_from_32_pixels(self) -> None:
        for size, image in self.images.items():
            if size < 32:
                continue
            with self.subTest(size=size):
                self.assertTrue(min(_pixel(image, size, 150, 161)[:3]) > 240, ("white head", size))
                r, g, b, a = _pixel(image, size, 150, 32.5)
                self.assertGreater(a, 100, ("ray", size))
                self.assertTrue(r > 240 and r > b + 150, ("gold ray", size, (r, g, b)))

    def test_resource_contains_all_generated_sizes(self) -> None:
        self.assertTrue((ROOT / "src" / "res" / "app.ico").read_bytes() == ico(self.images),
                        "Regenerate src/res/app.ico with tools\\generate_icon.py")

    def test_linux_window_icon_is_the_128_pixel_robot(self) -> None:
        self.assertTrue((ROOT / "src" / "res" / "app-icon.bmp").read_bytes() == bmp(128, self.images[128]),
                        "Regenerate src/res/app-icon.bmp with tools\\generate_icon.py")

    def test_svgs_match_generator(self) -> None:
        for path, expected, view_box in ((SVG_PATH, svg(), "0 0 100 100"), (ROBOT_SVG_PATH, robot_svg(), None)):
            with self.subTest(path=path.name):
                raw = path.read_bytes()
                self.assertEqual(raw, expected.encode("utf-8"), f"Regenerate {path.name} with tools\\generate_icon.py")
                root = ET.fromstring(raw.decode("utf-8"))
                if view_box:
                    self.assertEqual(root.attrib.get("viewBox"), view_box)

    def test_macos_icns_exists_and_is_valid_header(self) -> None:
        icns_bytes = (ROOT / "src" / "res" / "app-icon.icns").read_bytes()
        self.assertEqual(icns_bytes[:4], b"icns")
        self.assertGreater(len(icns_bytes), 10000)

    def test_installer_art_is_the_size_nsis_shows(self) -> None:
        for path, expected, size in ((HEADER_PATH, installer_header(), (150, 57)),
                                     (WELCOME_PATH, installer_welcome(), (164, 314))):
            with self.subTest(path=path.name):
                raw = path.read_bytes()
                self.assertEqual(raw[:2], b"BM")
                self.assertEqual(_bitmap(raw), (*size, 24))
                self.assertTrue(raw == expected, f"Regenerate {path.name} with tools\\generate_icon.py")


if __name__ == "__main__":
    unittest.main()
