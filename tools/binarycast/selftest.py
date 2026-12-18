#!/usr/bin/env python3
"""Self-tests for binaryCast.

The fixtures are synthesized from bytes; clang/NASM are not required.

Run from anywhere::

    python tools/binarycast/selftest.py
"""

from __future__ import annotations

import contextlib
import io
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOL_DIR = Path(__file__).resolve().parent
TOOLS_DIR = TOOL_DIR.parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from binarycast import binarycast, cuex_writer, detect  # noqa: E402
from binarycast.common import MxaReader  # noqa: E402

ELF_HEADER = 64
PHDR_SIZE = 56
SHDR_SIZE = 64


# ---------------------------------------------------------------------------
# ELF fixtures
# ---------------------------------------------------------------------------


def _elf_ident() -> bytes:
    return b"\x7fELF" + bytes([2, 1, 1, 0]) + b"\x00" * 8


def build_elf64_exec(machine: int = 62, wx: bool = False,
                     entry: int = 0x400100) -> bytes:
    """Two PT_LOADs: R+X text and R+W data (or W+X for the rejection test)."""
    body = bytearray(0x2000)
    body[0x100] = 0xC3  # ret
    body[0x1000:0x1008] = b"CuCast\x00\x00"

    shstr = b"\x00.text\x00.data\x00.shstrtab\x00.strtab\x00.symtab\x00"
    strtab = b"\x00_start\x00message\x00"
    text_name = 1
    data_name = 7
    shstr_name = 13
    strtab_name = 23
    symtab_name = 31
    start_name = 1
    message_name = 8

    shoff = 0x2000
    strtab_off = shoff + 6 * SHDR_SIZE
    symtab_off = (strtab_off + len(strtab) + 7) & ~7
    shstr_off = symtab_off + 3 * 24
    symtab = bytearray(3 * 24)
    struct.pack_into("<IBBHQQ", symtab, 24, start_name, 0x12, 0, 1,
                     entry, 1)
    struct.pack_into("<IBBHQQ", symtab, 48, message_name, 0x11, 0, 2,
                     0x401000, 8)
    total = shstr_off + len(shstr)
    if len(body) < total:
        body.extend(b"\x00" * (total - len(body)))

    phdrs = [
        (1, 5, 0, 0x400000, 0x1000, 0x1000),
        (1, 7 if wx else 6, 0x1000, 0x401000, 0x1000, 0x1000),
    ]
    struct.pack_into(
        "<16sHHIQQQIHHHHHH", body, 0,
        _elf_ident(), 2, machine, 1, entry, ELF_HEADER, shoff, 0,
        ELF_HEADER, PHDR_SIZE, len(phdrs), SHDR_SIZE, 6, 3)
    for index, (p_type, p_flags, p_offset, p_vaddr, p_filesz, p_memsz) in \
            enumerate(phdrs):
        struct.pack_into("<IIQQQQQQ", body, ELF_HEADER + index * PHDR_SIZE,
                         p_type, p_flags, p_offset, p_vaddr, 0,
                         p_filesz, p_memsz, 0x1000)

    body[strtab_off:strtab_off + len(strtab)] = strtab
    body[symtab_off:symtab_off + len(symtab)] = symtab
    body[shstr_off:shstr_off + len(shstr)] = shstr

    section_headers = [
        (0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        (text_name, 1, 0x6, entry, 0x100, 1, 0, 0, 16, 0),
        (data_name, 1, 0x3, 0x401000, 0x1000, 8, 0, 0, 8, 0),
        (shstr_name, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0),
        (strtab_name, 3, 0, 0, strtab_off, len(strtab), 0, 0, 1, 0),
        (symtab_name, 2, 0, 0, symtab_off, len(symtab), 4, 1, 8, 24),
    ]
    for index, header in enumerate(section_headers):
        struct.pack_into("<IIQQQQIIQQ", body, shoff + index * SHDR_SIZE,
                         *header)
    return bytes(body)


def build_elf64_rel(symbol_name: str, machine: int = 62) -> bytes:
    """One .text byte and one global function symbol (ELF64 ET_REL)."""
    text_off = ELF_HEADER
    strtab = b"\x00" + symbol_name.encode("utf-8") + b"\x00"
    strtab_off = (text_off + 1 + 7) & ~7
    symtab_off = (strtab_off + len(strtab) + 7) & ~7
    shstr = b"\x00.text\x00.symtab\x00.strtab\x00.shstrtab\x00"
    shstr_off = symtab_off + 2 * 24
    shoff = (shstr_off + len(shstr) + 7) & ~7
    total = shoff + 5 * SHDR_SIZE
    body = bytearray(total)
    body[text_off] = 0xC3
    body[strtab_off:strtab_off + len(strtab)] = strtab
    struct.pack_into("<IBBHQQ", body, symtab_off + 24, 1, 0x12, 0, 1, 0, 1)
    body[shstr_off:shstr_off + len(shstr)] = shstr
    struct.pack_into(
        "<16sHHIQQQIHHHHHH", body, 0,
        _elf_ident(), 1, machine, 1, 0, 0, shoff, 0,
        ELF_HEADER, 0, 0, SHDR_SIZE, 5, 4)
    sections = [
        (0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        (1, 1, 0x6, 0, text_off, 1, 0, 0, 16, 0),
        (7, 2, 0, 0, symtab_off, 48, 3, 1, 8, 24),
        (15, 3, 0, 0, strtab_off, len(strtab), 0, 0, 1, 0),
        (23, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0),
    ]
    for index, header in enumerate(sections):
        struct.pack_into("<IIQQQQIIQQ", body, shoff + index * SHDR_SIZE,
                         *header)
    return bytes(body)


def build_elf64_dyn_relative(entry: int = 0x100) -> bytes:
    """ET_DYN at link base 0 with one R_X86_64_RELATIVE relocation."""
    body = bytearray(0x2000)
    body[entry] = 0xC3
    struct.pack_into("<Q", body, 0x1000, entry)  # initial addend

    shstr = b"\x00.text\x00.data\x00.rela.dyn\x00.shstrtab\x00"
    rela_off = 0x1100
    struct.pack_into("<QQq", body, rela_off, 0x1000, 8, entry)
    shstr_off = 0x1200
    shoff = (shstr_off + len(shstr) + 7) & ~7
    body.extend(b"\x00" * max(0, shoff + 5 * SHDR_SIZE - len(body)))
    body[shstr_off:shstr_off + len(shstr)] = shstr

    struct.pack_into(
        "<16sHHIQQQIHHHHHH", body, 0,
        _elf_ident(), 3, 62, 1, entry, ELF_HEADER, shoff, 0,
        ELF_HEADER, PHDR_SIZE, 2, SHDR_SIZE, 5, 4)
    struct.pack_into("<IIQQQQQQ", body, ELF_HEADER,
                     1, 5, 0, 0, 0, 0x1000, 0x1000, 0x1000)
    struct.pack_into("<IIQQQQQQ", body, ELF_HEADER + PHDR_SIZE,
                     1, 6, 0x1000, 0x1000, 0, 0x1000, 0x1000, 0x1000)
    sections = [
        (0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        (1, 1, 0x6, entry, entry, 1, 0, 0, 16, 0),
        (7, 1, 0x3, 0x1000, 0x1000, 8, 0, 0, 8, 0),
        (13, 4, 0, 0, rela_off, 24, 0, 0, 8, 24),
        (23, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0),
    ]
    for index, header in enumerate(sections):
        struct.pack_into("<IIQQQQIIQQ", body, shoff + index * SHDR_SIZE,
                         *header)
    return bytes(body)


def build_elf64_dyn_unaligned() -> bytes:
    """ET_DYN whose RX segment starts at a non-page-aligned vaddr."""
    body = bytearray(0x218)
    body[0x210] = 0xC3  # entry at vaddr 0x1210
    struct.pack_into(
        "<16sHHIQQQIHHHHHH", body, 0,
        _elf_ident(), 3, 62, 1, 0x1210, ELF_HEADER, 0, 0,
        ELF_HEADER, PHDR_SIZE, 2, 0, 0, 0)
    struct.pack_into("<IIQQQQQQ", body, ELF_HEADER,
                     1, 4, 0, 0, 0, 0x20D, 0x20D, 0x1000)
    struct.pack_into("<IIQQQQQQ", body, ELF_HEADER + PHDR_SIZE,
                     1, 5, 0x210, 0x1210, 0, 8, 8, 0x1000)
    return bytes(body)


def build_elf64_so_with_export() -> bytes:
    """ET_DYN shared object with one exported dynamic function symbol."""
    body = bytearray(0x1400)
    body[0x100] = 0xC3
    shstr = b"\x00.text\x00.dynsym\x00.dynstr\x00.shstrtab\x00"
    dynstr = b"\x00exported_func\x00"
    dynsym_off = 0x1100
    dynstr_off = 0x1140
    shstr_off = 0x1160
    shoff = 0x1200
    body.extend(b"\x00" * max(0, shoff + 5 * SHDR_SIZE - len(body)))
    body[dynsym_off + 24:dynsym_off + 48] = struct.pack(
        "<IBBHQQ", 1, 0x12, 0, 1, 0x100, 1)
    body[dynstr_off:dynstr_off + len(dynstr)] = dynstr
    body[shstr_off:shstr_off + len(shstr)] = shstr

    struct.pack_into(
        "<16sHHIQQQIHHHHHH", body, 0,
        _elf_ident(), 3, 62, 1, 0, ELF_HEADER, shoff, 0,
        ELF_HEADER, PHDR_SIZE, 1, SHDR_SIZE, 5, 4)
    struct.pack_into("<IIQQQQQQ", body, ELF_HEADER,
                     1, 5, 0, 0, 0, 0x1000, 0x1000, 0x1000)
    sections = [
        (0, 0, 0, 0, 0, 0, 0, 0, 0, 0),
        (1, 1, 0x6, 0x100, 0x100, 1, 0, 0, 16, 0),
        (7, 11, 0x2, 0, dynsym_off, 48, 3, 1, 8, 24),
        (15, 3, 0x2, 0, dynstr_off, len(dynstr), 0, 0, 1, 0),
        (23, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0),
    ]
    for index, header in enumerate(sections):
        struct.pack_into("<IIQQQQIIQQ", body, shoff + index * SHDR_SIZE,
                         *header)
    return bytes(body)


def build_poex(member_name: str, member_data: bytes,
               member_kind: int = 1) -> bytes:
    import hashlib

    header = bytearray(128)
    table_offset = 128
    member_offset = 256
    total = member_offset + len(member_data)
    struct.pack_into("<4sHHHHIIQQ92s", header, 0, b"PoEx", 1, 1, 128, 1, 0,
                     0, total, table_offset, b"\x00" * 92)
    record = bytearray(128)
    struct.pack_into("<48sHHIQQQ32s16s", record, 0,
                     member_name.encode("utf-8"), member_kind, 1, 0,
                     member_offset, len(member_data), 0,
                     hashlib.sha256(member_data).digest(), b"\x00" * 16)
    return bytes(header) + bytes(record) + member_data


def _ar_member(name_field: bytes, data: bytes) -> bytes:
    header = (name_field.ljust(16) + b"0".ljust(12) + b"0".ljust(6) +
              b"0".ljust(6) + b"644".ljust(8) +
              str(len(data)).encode("ascii").ljust(10) + b"`\n")
    output = header + data
    if len(data) & 1:
        output += b"\n"
    return output


def build_ar(members: list[tuple[str, bytes]]) -> bytes:
    output = bytearray(b"!<arch>\n")
    for name, data in members:
        encoded = (name + "/").encode("ascii")
        output += _ar_member(encoded, data)
    return bytes(output)


def build_ar_long_name(member_name: str, data: bytes,
                       msvc: bool = False) -> bytes:
    if msvc:
        longnames = member_name.encode("utf-8") + b"\x00"
    else:
        longnames = member_name.encode("utf-8") + b"/\n"
    return (b"!<arch>\n" + _ar_member(b"//", longnames) +
            _ar_member(b"/0", data))


# ---------------------------------------------------------------------------
# PE fixture
# ---------------------------------------------------------------------------


def build_pe64(machine: int = 0x8664, wx: bool = False,
               dll: bool = False, pe32: bool = False,
               exports: bool = False, imports: bool = False,
               tls: bool = False) -> bytes:
    body = bytearray(0x400)
    body[0:2] = b"MZ"
    struct.pack_into("<I", body, 0x3C, 0x80)
    body[0x80:0x84] = b"PE\x00\x00"
    coff = 0x84
    characteristics = 0x0002 | (0x2000 if dll else 0)
    struct.pack_into("<HHIIIHH", body, coff, machine, 1, 0, 0, 0, 0xF0,
                     characteristics)
    optional = coff + 20
    magic = 0x10B if pe32 else 0x20B
    if pe32:
        struct.pack_into("<HBBIIIII", body, optional, magic, 14, 0,
                         0x200, 0x200, 0, 0x1000, 0x1000)
        struct.pack_into("<I", body, optional + 28, 0x400000)
        struct.pack_into("<I", body, optional + 32, 0x1000)
        struct.pack_into("<I", body, optional + 36, 0x200)
        struct.pack_into("<I", body, optional + 56, 0x2000)
        struct.pack_into("<I", body, optional + 60, 0x200)
        struct.pack_into("<H", body, optional + 68, 3)
        struct.pack_into("<I", body, optional + 92, 16)
    else:
        struct.pack_into("<HBBIIIII", body, optional, magic, 14, 0,
                         0x200, 0x200, 0, 0x1000, 0x1000)
        struct.pack_into("<Q", body, optional + 24, 0x140000000)
        struct.pack_into("<I", body, optional + 32, 0x1000)
        struct.pack_into("<I", body, optional + 36, 0x200)
        struct.pack_into("<I", body, optional + 56, 0x2000)
        struct.pack_into("<I", body, optional + 60, 0x200)
        struct.pack_into("<H", body, optional + 68, 3)
        struct.pack_into("<I", body, optional + 108, 16)

    section = optional + 0xF0
    section_flags = 0x60000020  # CODE | EXECUTE | READ
    if wx:
        section_flags |= 0x80000000
    struct.pack_into("<8sIIIIIIHHI", body, section, b".text", 0x100,
                     0x1000, 0x200, 0x200, 0, 0, 0, 0, section_flags)
    body[0x200] = 0xC3  # ret

    if exports and not pe32:
        # Export directory at RVA 0x1010 (file 0x210) exporting "Exported".
        struct.pack_into("<II", body, optional + 112, 0x1010, 0x60)
        struct.pack_into("<IIHHIIIIIII", body, 0x210,
                         0, 0, 0, 0, 0x1040, 1, 1, 1,
                         0x1050, 0x1054, 0x1058)
        body[0x240:0x249] = b"tiny.dll\x00"
        struct.pack_into("<I", body, 0x250, 0x1000)
        struct.pack_into("<I", body, 0x254, 0x1060)
        struct.pack_into("<H", body, 0x258, 0)
        body[0x260:0x269] = b"Exported\x00"
    if imports and not pe32:
        # Import descriptor at RVA 0x1080 (file 0x280) for KERNEL32!ExitProcess.
        struct.pack_into("<II", body, optional + 120, 0x1080, 40)
        struct.pack_into("<IIIII", body, 0x280,
                         0x10B0, 0, 0, 0x10C0, 0x10B0)
        struct.pack_into("<IIIII", body, 0x294, 0, 0, 0, 0, 0)
        struct.pack_into("<QQ", body, 0x2B0, 0x10D0, 0)
        body[0x2C0:0x2CD] = b"KERNEL32.dll\x00"
        struct.pack_into("<H", body, 0x2D0, 0)
        body[0x2D2:0x2DE] = b"ExitProcess\x00"
    if tls and not pe32:
        # Only the data-directory entry is needed: binaryCast rejects the
        # image before it interprets the TLS directory contents.
        struct.pack_into("<II", body, optional + 112 + 9 * 8, 0x1100, 0x28)
    return bytes(body)


# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------


class BinaryCastTests(unittest.TestCase):
    def setUp(self) -> None:
        self._temporary = tempfile.TemporaryDirectory(
            prefix="binarycast-selftest-")
        self.work = Path(self._temporary.name)

    def tearDown(self) -> None:
        self._temporary.cleanup()

    def run_cli(self, arguments: list[str]) -> tuple[int, str, str]:
        stdout = io.StringIO()
        stderr = io.StringIO()
        with contextlib.redirect_stdout(stdout), \
                contextlib.redirect_stderr(stderr):
            result = binarycast.main(arguments)
        return result, stdout.getvalue(), stderr.getvalue()

    # -- ELF ------------------------------------------------------------

    def test_elf_exe_to_cuex_and_verify(self) -> None:
        source = self.work / "hello.elf"
        output = self.work / "hello.cuex"
        source.write_bytes(build_elf64_exec())
        result, _stdout, stderr = self.run_cli(
            [str(source), "-o", str(output), "--verify"])
        self.assertEqual(result, 0, stderr)
        self.assertTrue(output.is_file())

        summary = cuex_writer.verify_file(output)
        self.assertEqual(summary["kind_name"], "cuex")
        self.assertEqual(summary["arch"], 1)
        self.assertEqual(summary["sys"], 1)
        self.assertEqual(summary["segments"], 2)
        self.assertEqual(summary["symbols"], 2)
        self.assertEqual(summary["entry_segment"], 0)
        self.assertEqual(summary["entry_offset"], 0x100)

        with MxaReader(output) as archive:
            magic = archive.read_member("root/magic", verify=False)
            self.assertEqual(magic[:8], b"CUEX\x00\x00\x00\x00")
            self.assertEqual(len(magic), 64)
            self.assertEqual(struct.unpack_from("<H", magic, 44)[0], 1)
            self.assertEqual(struct.unpack_from("<H", magic, 46)[0], 1)
            self.assertEqual(archive.read_member("seg/0", verify=False)[0x100],
                             0xC3)
            manifest = archive.read_member("root/manifest", verify=False)
            values = struct.unpack_from("<IHH" + "I" * 17 + "4xQII",
                                        manifest, 0)
            self.assertEqual(values[0], 0x464D5543)  # 'CUMF'
            self.assertEqual(values[6], 2)           # segment_count
            self.assertEqual(values[8], 2)           # symbol_count

        # Deterministic output.
        second = self.work / "hello2.cuex"
        result, _stdout, stderr = self.run_cli(
            [str(source), "-o", str(second)])
        self.assertEqual(result, 0, stderr)
        self.assertEqual(output.read_bytes(), second.read_bytes())

    def test_elf_wx_rejected(self) -> None:
        source = self.work / "wx.elf"
        source.write_bytes(build_elf64_exec(wx=True))
        result, _stdout, stderr = self.run_cli([str(source)])
        self.assertEqual(result, 1)
        self.assertIn("W+X", stderr)

    def test_elf_unsupported_machine_rejected(self) -> None:
        source = self.work / "i386.elf"
        source.write_bytes(build_elf64_exec(machine=3))
        result, _stdout, stderr = self.run_cli([str(source)])
        self.assertEqual(result, 1)
        self.assertIn("unsupported ELF machine", stderr)

    def test_so_exports_to_cudl(self) -> None:
        source = self.work / "libthing.so"
        output = self.work / "libthing.cudl"
        source.write_bytes(build_elf64_so_with_export())
        result, _stdout, stderr = self.run_cli(
            [str(source), "-o", str(output), "--verify"])
        self.assertEqual(result, 0, stderr)
        summary = cuex_writer.verify_file(output)
        self.assertEqual(summary["kind_name"], "cudl")
        self.assertEqual(summary["arch"], 1)
        self.assertEqual(summary["sys"], 1)
        self.assertEqual(summary["exports"], 1)
        self.assertEqual(summary["symbols"], 1)
        self.assertEqual(summary["entry_segment"], 0xFFFFFFFF)
        with MxaReader(output) as archive:
            magic = archive.read_member("root/magic", verify=False)
            self.assertEqual(magic[:8], b"CUDL\x00\x00\x00\x00")
            export_tab = archive.read_member("export.tab", verify=False)
            self.assertEqual(struct.unpack_from("<I", export_tab, 8)[0], 1)
            strings = archive.read_member("root/strings", verify=False)
            self.assertIn(b"exported_func", strings)
            self.assertIn(b"libthing.so", strings)

    def test_elf_unaligned_segment_is_page_padded(self) -> None:
        source = self.work / "unaligned.elf"
        output = self.work / "unaligned.cuex"
        source.write_bytes(build_elf64_dyn_unaligned())
        result, _stdout, stderr = self.run_cli(
            [str(source), "-o", str(output),
             "--image-base", "0x10000000000", "--verify"])
        self.assertEqual(result, 0, stderr)
        summary = cuex_writer.verify_file(output)
        self.assertEqual(summary["entry"], 0x10000000000 + 0x1210)
        self.assertEqual(summary["entry_segment"], 1)
        self.assertEqual(summary["entry_offset"], 0x210)
        with MxaReader(output) as archive:
            data = archive.read_member("seg/1", verify=False)
            self.assertEqual(len(data), 0x218)
            self.assertEqual(data[:0x210], b"\x00" * 0x210)
            self.assertEqual(data[0x210], 0xC3)

    def test_elf_dyn_relative_rebased(self) -> None:
        source = self.work / "pie.elf"
        output = self.work / "pie.cuex"
        source.write_bytes(build_elf64_dyn_relative())
        result, _stdout, stderr = self.run_cli(
            [str(source), "-o", str(output), "--image-base", "0x800000",
             "--verify"])
        self.assertEqual(result, 0, stderr)
        summary = cuex_writer.verify_file(output)
        self.assertEqual(summary["kind_name"], "cuex")
        self.assertEqual(summary["segments"], 2)
        self.assertEqual(summary["entry"], 0x800100)
        with MxaReader(output) as archive:
            data = archive.read_member("seg/1", verify=False)
            self.assertEqual(struct.unpack_from("<Q", data, 0)[0], 0x800100)

    # -- CuSL -----------------------------------------------------------

    def test_ar_to_cusl(self) -> None:
        source = self.work / "libstuff.a"
        output = self.work / "libstuff.cusl"
        source.write_bytes(build_ar([
            ("a.o", build_elf64_rel("func_a")),
            ("b.o", build_elf64_rel("func_b")),
        ]))
        result, _stdout, stderr = self.run_cli(
            [str(source), "-o", str(output), "--verify"])
        self.assertEqual(result, 0, stderr)

        summary = cuex_writer.verify_file(output)
        self.assertEqual(summary["kind_name"], "cusl")
        self.assertEqual(summary["objects"], 2)
        self.assertEqual(summary["symbols"], 2)
        self.assertEqual(summary["entry_segment"], 0xFFFFFFFF)

        with MxaReader(output) as archive:
            names = {member.path for member in archive.members}
            self.assertIn("object/a.o", names)
            self.assertIn("object/b.o", names)
            self.assertIn("object/object.tab", names)
            self.assertIn("symbol.tab", names)
            magic = archive.read_member("root/magic", verify=False)
            self.assertEqual(magic[:8], b"CUSL\x00\x00\x00\x00")
            object_tab = archive.read_member("object/object.tab", verify=False)
            symbol_tab = archive.read_member("symbol.tab", verify=False)
            self.assertEqual(struct.unpack_from("<I", object_tab, 0)[0],
                             0x424F5543)  # 'CUOB'
            self.assertEqual(struct.unpack_from("<I", object_tab, 8)[0], 2)
            self.assertEqual(struct.unpack_from("<I", symbol_tab, 0)[0],
                             0x59535543)  # 'CUSY'
            self.assertEqual(struct.unpack_from("<I", symbol_tab, 8)[0], 2)
            strings = archive.read_member("root/strings", verify=False)
            self.assertIn(b"func_a", strings)
            self.assertIn(b"func_b", strings)

    def test_ar_gnu_long_name(self) -> None:
        source = self.work / "long.a"
        output = self.work / "long.cusl"
        source.write_bytes(build_ar_long_name(
            "verylongobjectname.o", build_elf64_rel("long_func")))
        result, _stdout, stderr = self.run_cli(
            [str(source), "-o", str(output), "--verify"])
        self.assertEqual(result, 0, stderr)
        with MxaReader(output) as archive:
            names = {member.path for member in archive.members}
            self.assertIn("object/verylongobjectname.o", names)

    def test_ar_msvc_long_name(self) -> None:
        source = self.work / "long.lib"
        output = self.work / "long_msvc.cusl"
        source.write_bytes(build_ar_long_name(
            r"x64\Release\longobject.obj", build_elf64_rel("msvc_func"),
            msvc=True))
        result, _stdout, stderr = self.run_cli(
            [str(source), "-o", str(output), "--verify"])
        self.assertEqual(result, 0, stderr)
        with MxaReader(output) as archive:
            names = {member.path for member in archive.members}
            self.assertIn("object/longobject.obj", names)

    def test_thin_archive_rejected(self) -> None:
        source = self.work / "thin.a"
        source.write_bytes(b"!<thin>\n")
        result, stdout, stderr = self.run_cli([str(source), "--inspect"])
        self.assertEqual(result, 0, stderr)
        self.assertIn("format: ar-thin", stdout)
        self.assertIn("thin archives are not supported", stdout)
        result, _stdout, stderr = self.run_cli([str(source)])
        self.assertEqual(result, 1)
        self.assertIn("thin archives are not supported", stderr)

    # -- PE -------------------------------------------------------------

    def test_pe64_one_section_to_cuex(self) -> None:
        source = self.work / "tiny.exe"
        output = self.work / "tiny.cuex"
        source.write_bytes(build_pe64())
        result, _stdout, stderr = self.run_cli(
            [str(source), "-o", str(output), "--verify"])
        self.assertEqual(result, 0, stderr)

        summary = cuex_writer.verify_file(output)
        self.assertEqual(summary["kind_name"], "cuex")
        self.assertEqual(summary["arch"], 1)
        self.assertEqual(summary["sys"], 3)  # nt
        self.assertEqual(summary["segments"], 1)
        self.assertEqual(summary["entry_segment"], 0)
        self.assertEqual(summary["entry_offset"], 0)
        self.assertEqual(summary["entry"], 0x140001000)

        with MxaReader(output) as archive:
            magic = archive.read_member("root/magic", verify=False)
            self.assertEqual(magic[:8], b"CUEX\x00\x00\x00\x00")
            self.assertEqual(struct.unpack_from("<H", magic, 44)[0], 1)
            self.assertEqual(struct.unpack_from("<H", magic, 46)[0], 3)
            manifest = archive.read_member("root/manifest", verify=False)
            values = struct.unpack_from("<IHH" + "I" * 17 + "4xQII",
                                        manifest, 0)
            self.assertEqual(values[6], 1)
            # The synthetic PE is not a DLL, so it produces a CuEx.
            self.assertEqual(values[12], 0)  # import_count

    def test_pe_wx_rejected(self) -> None:
        source = self.work / "wx.exe"
        source.write_bytes(build_pe64(wx=True))
        result, _stdout, stderr = self.run_cli([str(source)])
        self.assertEqual(result, 1)
        self.assertIn("W+X", stderr)

    def test_pe_unsupported_machine_rejected(self) -> None:
        source = self.work / "i386.exe"
        source.write_bytes(build_pe64(machine=0x14C))
        result, _stdout, stderr = self.run_cli([str(source)])
        self.assertEqual(result, 1)
        self.assertIn("unsupported PE machine", stderr)

    def test_pe32_rejected(self) -> None:
        source = self.work / "old.exe"
        source.write_bytes(build_pe64(pe32=True))
        result, _stdout, stderr = self.run_cli([str(source)])
        self.assertEqual(result, 1)
        self.assertIn("PE32", stderr)

    def test_pe_dll_metadata_to_cudl(self) -> None:
        source = self.work / "tiny.dll"
        output = self.work / "tiny.cudl"
        source.write_bytes(build_pe64(dll=True, exports=True, imports=True))
        result, _stdout, stderr = self.run_cli(
            [str(source), "-o", str(output), "--verify"])
        self.assertEqual(result, 0, stderr)
        summary = cuex_writer.verify_file(output)
        self.assertEqual(summary["kind_name"], "cudl")
        self.assertEqual(summary["arch"], 1)
        self.assertEqual(summary["sys"], 3)
        self.assertEqual(summary["imports"], 1)
        self.assertEqual(summary["exports"], 1)
        self.assertEqual(summary["symbols"], 2)
        self.assertEqual(summary["relocs"], 1)

        with MxaReader(output) as archive:
            names = {member.path for member in archive.members}
            for required in ("import.tab", "export.tab", "symbol.tab",
                             "soname.tab", "depend.tab"):
                self.assertIn(required, names)
            export_tab = archive.read_member("export.tab", verify=False)
            import_tab = archive.read_member("import.tab", verify=False)
            symbol_tab = archive.read_member("symbol.tab", verify=False)
            soname_tab = archive.read_member("soname.tab", verify=False)
            self.assertEqual(struct.unpack_from("<I", export_tab, 8)[0], 1)
            self.assertEqual(struct.unpack_from("<I", import_tab, 8)[0], 1)
            self.assertEqual(struct.unpack_from("<I", symbol_tab, 8)[0], 2)
            strings = archive.read_member("root/strings", verify=False)
            name_offset = struct.unpack_from("<I", soname_tab, 4)[0]
            self.assertEqual(strings[name_offset:name_offset + 8],
                             b"tiny.dll")
            self.assertIn(b"Exported", strings)
            self.assertIn(b"ExitProcess", strings)
            self.assertIn(b"KERNEL32.dll", strings)

            manifest = archive.read_member("root/manifest", verify=False)
            values = struct.unpack_from("<IHH" + "I" * 17 + "4xQII",
                                        manifest, 0)
            self.assertEqual(values[10], 1)  # relocation count
            self.assertEqual(values[16], 1)  # dependency count
            dep_table = values[17]
            dep_name, dep_min, dep_flags, dep_reserved = struct.unpack_from(
                "<IIII", manifest, dep_table)
            self.assertEqual(dep_flags, 2)  # REQUIRED
            self.assertEqual(dep_min, 0)
            self.assertEqual(dep_reserved, 0)
            dep_text = strings[dep_name:strings.index(b"\x00", dep_name)]
            self.assertEqual(dep_text, b"KERNEL32.dll")

            # The IAT relocation references an undefined symbol whose name is
            # the imported function.
            reloc_table = values[11]
            rtype, symbol, segment, reserved, offset, addend = \
                struct.unpack_from("<IIIIQq", manifest, reloc_table)
            self.assertEqual(rtype, 1)       # ABS64
            self.assertEqual(segment, 0)     # .text section
            self.assertEqual(reserved, 0)
            symbol_table = values[9]
            sym_name = struct.unpack_from(
                "<I", manifest, symbol_table + symbol * 32)[0]
            sym_text = strings[sym_name:strings.index(b"\x00", sym_name)]
            self.assertEqual(sym_text, b"ExitProcess")

    def test_pe_tls_rejected(self) -> None:
        source = self.work / "tls.exe"
        source.write_bytes(build_pe64(tls=True))
        result, _stdout, stderr = self.run_cli([str(source)])
        self.assertEqual(result, 1)
        self.assertIn("TLS directory", stderr)

    def test_pe_rebase_without_relocations_rejected(self) -> None:
        source = self.work / "tiny.exe"
        source.write_bytes(build_pe64())
        result, _stdout, stderr = self.run_cli(
            [str(source), "--image-base", "0x150000000"])
        self.assertEqual(result, 1)
        self.assertIn("base-relocation", stderr)

    def test_poex_inspect_verify_and_extract(self) -> None:
        elf_source = self.work / "po.elf"
        cuex = self.work / "po.cuex"
        elf_source.write_bytes(build_elf64_exec())
        self.assertEqual(
            self.run_cli([str(elf_source), "-o", str(cuex)])[0], 0)
        poex = self.work / "app.poex"
        poex.write_bytes(build_poex("image.cuex", cuex.read_bytes()))

        result, stdout, stderr = self.run_cli([str(poex), "--inspect"])
        self.assertEqual(result, 0, stderr)
        self.assertIn("format: poex", stdout)
        self.assertIn("members: 1", stdout)

        result, stdout, stderr = self.run_cli([str(poex), "--verify"])
        self.assertEqual(result, 0, stderr)
        self.assertIn("verify: ok", stdout)

        extracted = self.work / "extracted.cuex"
        result, _stdout, stderr = self.run_cli(
            [str(poex), "-o", str(extracted), "--verify"])
        self.assertEqual(result, 0, stderr)
        self.assertEqual(cuex_writer.verify_file(extracted)["kind_name"],
                         "cuex")

    # -- inspect / rewrap ----------------------------------------------

    def test_inspect_does_not_convert(self) -> None:
        source = self.work / "hello.elf"
        source.write_bytes(build_elf64_exec())
        result, stdout, stderr = self.run_cli([str(source), "--inspect"])
        self.assertEqual(result, 0, stderr)
        self.assertIn("format: elf64", stdout)
        self.assertIn("arch: x86_64 (1)", stdout)
        self.assertIn("segments: 2", stdout)
        self.assertEqual(list(self.work.glob("*.cuex")), [])

    def test_inspect_existing_cuex(self) -> None:
        source = self.work / "hello.elf"
        output = self.work / "hello.cuex"
        source.write_bytes(build_elf64_exec())
        result, _stdout, stderr = self.run_cli(
            [str(source), "-o", str(output)])
        self.assertEqual(result, 0, stderr)
        result, stdout, stderr = self.run_cli(
            [str(output), "--inspect", "--verify"])
        self.assertEqual(result, 0, stderr)
        self.assertIn("kind: cuex", stdout)
        self.assertIn("entry: 0x400100", stdout)
        self.assertIn("binarycast: verify: ok", stdout)

    def test_cuex_rewrap_arch_sys_override(self) -> None:
        source = self.work / "hello.elf"
        first = self.work / "hello.cuex"
        second = self.work / "hello-arm.cuex"
        source.write_bytes(build_elf64_exec())
        self.assertEqual(self.run_cli([str(source), "-o", str(first)])[0], 0)
        result, _stdout, stderr = self.run_cli(
            [str(first), "--kind", "cuex", "-o", str(second),
             "--arch", "aarch64", "--sys", "posix", "--verify"])
        self.assertEqual(result, 0, stderr)
        summary = cuex_writer.verify_file(second)
        self.assertEqual(summary["kind_name"], "cuex")
        self.assertEqual(summary["arch"], 2)
        self.assertEqual(summary["sys"], 2)

    def test_incompatible_rewrap_rejected(self) -> None:
        source = self.work / "hello.elf"
        first = self.work / "hello.cuex"
        source.write_bytes(build_elf64_exec())
        self.assertEqual(self.run_cli([str(source), "-o", str(first)])[0], 0)
        result, _stdout, stderr = self.run_cli(
            [str(first), "--kind", "cusl", "-o", str(self.work / "bad.cusl")])
        self.assertEqual(result, 1)
        self.assertIn("incompatible", stderr)

    def test_python_m_binarycast(self) -> None:
        result = subprocess.run(
            [sys.executable, "-m", "binarycast", "--version"],
            cwd=str(TOOLS_DIR), text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("binaryCast", result.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
