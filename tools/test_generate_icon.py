"""Pixel and asset regressions for Rethinkify's geometric R monogram."""

import unittest
import xml.etree.ElementTree as ET

from generate_icon import ROOT, SVG_PATH, draw, svg
from iconlib import ICON_SIZES, Canvas, bmp, ico


def _pixel(image: bytes, size: int, vx: float, vy: float) -> tuple[int, int, int, int]:
    x = min(size - 1, max(0, int(vx * size / 100)))
    y = min(size - 1, max(0, int(vy * size / 100)))
    offset = (y * size + x) * 4
    return image[offset], image[offset + 1], image[offset + 2], image[offset + 3]


class IconTests(unittest.TestCase):
    images: dict[int, bytes]

    @classmethod
    def setUpClass(cls) -> None:
        cls.images = {}
        for size in ICON_SIZES:
            canvas = Canvas(size)
            draw(canvas)
            cls.images[size] = canvas.rgba()

    def test_squircle_badge_corners_and_slate_ground(self) -> None:
        for size, image in self.images.items():
            with self.subTest(size=size):
                for cx, cy in ((0, 0), (size - 1, 0), (0, size - 1), (size - 1, size - 1)):
                    self.assertEqual(image[(cy * size + cx) * 4 + 3], 0, (size, cx, cy))
                bg_r, bg_g, bg_b, bg_a = _pixel(image, size, 15, 50)
                self.assertEqual(bg_a, 255)
                self.assertLess(max(bg_r, bg_g, bg_b), 70)
                rim_rows = range(max(0, int(size * 0.04)), min(size, max(2, int(size * 0.11) + 1)))
                rim_pixels = [
                    (image[(y * size + size // 2) * 4 + c] for c in range(4))
                    for y in rim_rows
                ]
                rim_tuples = [tuple(p) for p in rim_pixels]
                brightest_rim = max((p for p in rim_tuples if p[3] >= 200), key=lambda p: p[0] + p[1] + p[2])
                self.assertGreater(brightest_rim[0] + brightest_rim[1] + brightest_rim[2],
                                   bg_r + bg_g + bg_b)

    def test_blue_r_and_orange_accents_are_legible(self) -> None:
        for size, image in self.images.items():
            with self.subTest(size=size):
                for vx, vy in ((28, 25), (28, 50), (28, 74), (67, 38.5)):
                    r, g, b, a = _pixel(image, size, vx, vy)
                    self.assertEqual(a, 255, (size, vx, vy))
                    self.assertGreater(b, r + 40, (size, vx, vy, (r, g, b)))
                    self.assertGreater(b, g + 15, (size, vx, vy, (r, g, b)))

                for vx, vy in ((50.5, 38.5), (67, 70)):
                    r, g, b, a = _pixel(image, size, vx, vy)
                    self.assertEqual(a, 255, (size, vx, vy))
                    self.assertGreater(r, b + 60, (size, vx, vy, (r, g, b)))
                    self.assertGreater(r, g + 20, (size, vx, vy, (r, g, b)))

                # Open gap between vertical stem and lower-left of the orange spark stays dark slate.
                gr, gg, gb, ga = _pixel(image, size, 40, 38.5)
                self.assertEqual(ga, 255)
                self.assertLess(max(gr, gg, gb), 90, (size, (gr, gg, gb)))

    def test_resource_contains_all_generated_sizes(self) -> None:
        self.assertTrue((ROOT / "src" / "res" / "app.ico").read_bytes() == ico(self.images),
                        "Regenerate src/res/app.ico with tools\\generate_icon.py")

    def test_linux_window_icon_is_the_128_pixel_badge(self) -> None:
        self.assertTrue((ROOT / "src" / "res" / "app-icon.bmp").read_bytes() == bmp(128, self.images[128]),
                        "Regenerate src/res/app-icon.bmp with tools\\generate_icon.py")

    def test_svg_matches_generator(self) -> None:
        raw = SVG_PATH.read_bytes()
        self.assertEqual(raw, svg().encode("utf-8"),
                         "Regenerate src/res/logo.svg with tools\\generate_icon.py")
        root = ET.fromstring(raw.decode("utf-8"))
        self.assertEqual(root.attrib.get("viewBox"), "0 0 100 100")

    def test_macos_icns_exists_and_is_valid_header(self) -> None:
        icns_bytes = (ROOT / "src" / "res" / "app-icon.icns").read_bytes()
        self.assertEqual(icns_bytes[:4], b"icns")
        self.assertGreater(len(icns_bytes), 10000)


if __name__ == "__main__":
    unittest.main()
