from __future__ import annotations

import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2]))

import cuco
from cuco.mxautil import build_mxa


class CudvTests(unittest.TestCase):
    def payloads(self):
        return {"x86_64": b"x86-driver", "aarch64": b"arm-driver"}

    def test_round_trip(self):
        blob = cuco.build_cudv(
            "demo", "Demo driver", self.payloads(),
            driver={"version": "0.2", "kind": "char"},
            resources={"resource/readme.txt": b"hello"})
        parsed = cuco.parse_cudv(blob)
        self.assertEqual(parsed["name"], "demo")
        self.assertEqual(parsed["description"], "Demo driver")
        self.assertEqual(parsed["driver"]["version"], "0.2")
        self.assertEqual(parsed["payloads"], self.payloads())
        self.assertIn("resource/readme.txt", parsed["resources"])

    def test_missing_architecture_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "missing aarch64"):
            cuco.build_cudv("demo", "x", {"x86_64": b"x"})

    def test_empty_payload_rejected(self):
        payloads = self.payloads()
        payloads["aarch64"] = b""
        with self.assertRaisesRegex(cuco.CucoError, "must not be empty"):
            cuco.build_cudv("demo", "x", payloads)

    def test_parse_rejects_missing_driver_tab(self):
        blob = build_mxa({
            "description": b"x",
            "x86_64/demo.drv": b"x86",
            "aarch64/demo.drv": b"arm",
        })
        with self.assertRaisesRegex(cuco.CucoError, "driver.tab"):
            cuco.parse_cudv(blob)


if __name__ == "__main__":
    unittest.main()
