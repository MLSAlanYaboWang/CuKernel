from __future__ import annotations

import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2]))

import cuco
from cuco.mxautil import build_mxa
from support import make_icons, make_png


class CuicTests(unittest.TestCase):
    def test_round_trip(self):
        icons = make_icons()
        blob = cuco.build_cuic(icons)
        parsed = cuco.parse_cuic(blob)
        self.assertEqual(sorted(parsed), [32, 64, 128])
        for size in (32, 64, 128):
            self.assertEqual(parsed[size], icons[size])

    def test_missing_size_rejected(self):
        icons = make_icons()
        del icons[64]
        with self.assertRaisesRegex(cuco.CucoError, "requires all three icons"):
            cuco.build_cuic(icons)

    def test_unsupported_size_rejected(self):
        icons = make_icons()
        icons[256] = make_png(32)
        with self.assertRaisesRegex(cuco.CucoError, "size 256 is not supported"):
            cuco.build_cuic(icons)

    def test_bad_dimensions_rejected(self):
        icons = make_icons()
        icons[64] = make_png(32)
        with self.assertRaisesRegex(cuco.CucoError, "exactly 64x64 is required"):
            cuco.build_cuic(icons)

    def test_bad_png_signature_rejected(self):
        icons = make_icons()
        icons[32] = b"not a png at all" + icons[32][16:]
        with self.assertRaisesRegex(cuco.CucoError, "PNG signature"):
            cuco.build_cuic(icons)

    def test_bad_crc_rejected(self):
        icons = make_icons()
        corrupted = bytearray(icons[32])
        corrupted[45] ^= 0xFF  # inside IDAT payload, not its chunk type
        icons[32] = bytes(corrupted)
        with self.assertRaisesRegex(cuco.CucoError, "bad CRC"):
            cuco.build_cuic(icons)

    def test_non_rgb_png_rejected(self):
        icons = make_icons()
        icons[32] = make_png(32, color_type=0)
        with self.assertRaisesRegex(cuco.CucoError, "RGB"):
            cuco.build_cuic(icons)

    def test_parse_rejects_missing_member(self):
        blob = build_mxa(
            {
                "32x32.png": make_png(32),
                "64x64.png": make_png(64),
            }
        )
        with self.assertRaisesRegex(cuco.CucoError, "missing required member '128x128.png'"):
            cuco.parse_cuic(blob)

    def test_parse_rejects_unexpected_member(self):
        icons = make_icons()
        members = {f"{size}x{size}.png": icons[size] for size in (32, 64, 128)}
        members["256x256.png"] = make_png(32)
        with self.assertRaisesRegex(cuco.CucoError, "unexpected CuIc member"):
            cuco.parse_cuic(build_mxa(members))

    def test_raw_rgba_round_trip(self):
        icons = make_icons()
        raw = {}
        for size in (32, 64, 128):
            pixels = bytes((index * 7 + size) & 0xFF
                           for index in range(size * size * 4))
            raw[size] = cuco.pack_rgba(size, pixels)
        blob = cuco.build_cuic(icons, raw)
        parsed = cuco.parse_cuic(blob)
        self.assertEqual(parsed[32], icons[32])
        extracted = cuco.parse_cuic_rgba(blob)
        self.assertEqual(sorted(extracted), [32, 64, 128])
        self.assertEqual(extracted[32], raw[32])

    def test_raw_rgba_wrong_length_rejected(self):
        icons = make_icons()
        with self.assertRaisesRegex(cuco.CucoError, "expected 32x32"):
            cuco.build_cuic(icons, {32: cuco.pack_rgba(64, b"\x00" * (64 * 64 * 4))})

    def test_parse_rejects_wrong_embedded_dimensions(self):
        members = {
            "32x32.png": make_png(32),
            "64x64.png": make_png(32),
            "128x128.png": make_png(128),
        }
        with self.assertRaisesRegex(cuco.CucoError, "exactly 64x64 is required"):
            cuco.parse_cuic(build_mxa(members))


if __name__ == "__main__":
    unittest.main()
