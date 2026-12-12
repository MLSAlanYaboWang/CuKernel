from __future__ import annotations

import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2]))

import cuco
from cuco.mxautil import build_mxa
from support import (
    make_cucm,
    make_cuex,
    make_poex,
    make_wrapped_cuex,
)


class CucmTests(unittest.TestCase):
    def test_round_trip_raw_cuex(self):
        payloads = {"x86_64": make_cuex(), "aarch64": make_cuex(0x2000)}
        blob = cuco.build_cucm("Hello", "say hello", payloads, {"author": "cuco"})
        parsed = cuco.parse_cucm(blob)
        self.assertEqual(parsed["name"], "Hello")
        self.assertEqual(parsed["description"], "say hello")
        self.assertEqual(parsed["meta"], {"author": "cuco"})
        self.assertEqual(parsed["members"], payloads)
        self.assertEqual(parsed["select"]("x86_64"), payloads["x86_64"])
        self.assertEqual(parsed.select("aarch64"), payloads["aarch64"])
        self.assertEqual(
            parsed["member_names"],
            ["aarch64/Hello.bin", "description", "meta", "x86_64/Hello.bin"],
        )

    def test_round_trip_mxa_wrapped_payload(self):
        payloads = {
            "x86_64": make_wrapped_cuex(1),
            "aarch64": make_wrapped_cuex(2),
        }
        blob = cuco.build_cucm("wrapped", "wrapped payload", payloads)
        parsed = cuco.parse_cucm(blob)
        self.assertEqual(parsed["members"], payloads)

    def test_round_trip_poex_payload(self):
        payload = make_poex()
        blob = cuco.build_cucm(
            "poex", "poex payload", {"x86_64": payload, "aarch64": payload}
        )
        self.assertEqual(cuco.parse_cucm(blob)["members"]["x86_64"], payload)

    def test_select_rejects_unknown_arch(self):
        parsed = cuco.parse_cucm(make_cucm())
        with self.assertRaisesRegex(cuco.CucoError, "no 'mips'"):
            parsed["select"]("mips")

    def test_missing_architecture_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "missing aarch64"):
            cuco.build_cucm("Bad", "x", {"x86_64": make_cuex()})
        with self.assertRaisesRegex(cuco.CucoError, "missing x86_64"):
            cuco.build_cucm("Bad", "x", {"aarch64": make_cuex()})

    def test_extra_architecture_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "unsupported CuCm architecture"):
            cuco.build_cucm(
                "Bad",
                "x",
                {"x86_64": make_cuex(), "aarch64": make_cuex(), "riscv": b"x"},
            )

    def test_invalid_name_rejected(self):
        for name in ("", "../evil", "a/b", "a\\b", "-leading"):
            with self.subTest(name=name):
                with self.assertRaises(cuco.CucoError):
                    cuco.build_cucm(name, "x", {"x86_64": make_cuex(), "aarch64": make_cuex()})

    def test_invalid_description_rejected(self):
        payloads = {"x86_64": make_cuex(), "aarch64": make_cuex()}
        for description in ("", "two\nlines", "nul\x00byte"):
            with self.subTest(description=description):
                with self.assertRaises(cuco.CucoError):
                    cuco.build_cucm("cmd", description, payloads)
        with self.assertRaisesRegex(cuco.CucoError, "limit is 4096"):
            cuco.build_cucm("cmd", "x" * 4097, payloads)

    def test_payload_without_entry_point_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "no entry point"):
            cuco.build_cucm(
                "cmd", "x", {"x86_64": make_cuex(0), "aarch64": make_cuex()}
            )

    def test_payload_not_executable_rejected(self):
        with self.assertRaisesRegex(cuco.CucoError, "neither an MXA-wrapped CuEx"):
            cuco.build_cucm(
                "cmd", "x", {"x86_64": b"not an image", "aarch64": make_cuex()}
            )

    def test_wrapped_arch_mismatch_rejected(self):
        wrong = make_wrapped_cuex(2)  # aarch64 magic in the x86_64 slot
        with self.assertRaisesRegex(cuco.CucoError, "does not match member arch"):
            cuco.build_cucm(
                "cmd", "x", {"x86_64": wrong, "aarch64": make_wrapped_cuex(2)}
            )

    def test_parse_rejects_missing_arch_member(self):
        blob = build_mxa(
            {
                "description": b"one arch only",
                "x86_64/Only.bin": make_cuex(),
            }
        )
        with self.assertRaisesRegex(cuco.CucoError, "missing the required aarch64"):
            cuco.parse_cucm(blob)

    def test_parse_rejects_unexpected_member(self):
        blob = build_mxa(
            {
                "description": b"extra",
                "x86_64/Extra.bin": make_cuex(),
                "aarch64/Extra.bin": make_cuex(),
                "notes.txt": b"nope",
            }
        )
        with self.assertRaisesRegex(cuco.CucoError, "unexpected CuCm member"):
            cuco.parse_cucm(blob)

    def test_parse_rejects_mismatched_payload_names(self):
        blob = build_mxa(
            {
                "description": b"mismatch",
                "x86_64/One.bin": make_cuex(),
                "aarch64/Two.bin": make_cuex(),
            }
        )
        with self.assertRaisesRegex(cuco.CucoError, "payload names disagree"):
            cuco.parse_cucm(blob)


if __name__ == "__main__":
    unittest.main()
