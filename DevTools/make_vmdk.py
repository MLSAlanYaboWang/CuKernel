#!/usr/bin/env python3
"""Wrap a raw CuKernel data image in a VMware monolithicFlat VMDK.

VMware does not accept a bare raw ``.img`` as a virtual disk.  This tool writes
a small VMDK descriptor (``data.vmdk``) and a raw flat extent
(``data-flat.vmdk``) that VMware Workstation/Player/Fusion can attach.

Examples:

    python DevTools/make_vmdk.py build/data.img
    python DevTools/make_vmdk.py build/data.img --adapter ide
    python DevTools/make_vmdk.py build/data.img --output build/cukernel-data.vmdk
    python DevTools/make_vmdk.py build/data.img --link   # hardlink, no copy

The flat extent is a byte-for-byte copy of the raw FAT32 image (or a hardlink
with ``--link``).  Changes made by VMware to the VMDK are changes to the FAT32
filesystem, so ``fat32_put.py`` can still be used on the raw image while the VM
is powered off.
"""

from __future__ import annotations

import argparse
import os
import shutil
import sys
import tempfile
from pathlib import Path

SECTOR = 512
HEADS = 16
SECTORS_PER_TRACK = 63


class VmdkError(Exception):
    pass


def _atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(
        prefix=".vmdk-", suffix=".tmp", dir=str(path.parent)
    )
    temp_path = Path(temporary)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temp_path, path)
    except BaseException:
        try:
            temp_path.unlink()
        except OSError:
            pass
        raise


def _copy_flat(image: Path, flat: Path, link: bool) -> int:
    size = image.stat().st_size
    if size == 0:
        raise VmdkError(f"image is empty: {image}")
    sectors = (size + SECTOR - 1) // SECTOR
    padded = sectors * SECTOR

    flat.parent.mkdir(parents=True, exist_ok=True)
    if flat.exists():
        flat.unlink()

    if link:
        try:
            os.link(image, flat)
        except OSError:
            link = False
    if not link:
        descriptor, temporary = tempfile.mkstemp(
            prefix=".flat-", suffix=".tmp", dir=str(flat.parent)
        )
        temp_path = Path(temporary)
        try:
            with open(image, "rb") as source, os.fdopen(descriptor, "wb") as target:
                shutil.copyfileobj(source, target, 1024 * 1024)
                if padded != size:
                    target.write(b"\x00" * (padded - size))
                target.flush()
                os.fsync(target.fileno())
            os.replace(temp_path, flat)
        except BaseException:
            try:
                temp_path.unlink()
            except OSError:
                pass
            raise
    return sectors


def _descriptor(flat_name: str, sectors: int, adapter: str,
                virtual_hw_version: int) -> bytes:
    cylinders = max(1, sectors // (HEADS * SECTORS_PER_TRACK))
    lines = [
        "# Disk DescriptorFile",
        "version=1",
        'encoding="UTF-8"',
        "CID=fffffffe",
        "parentCID=ffffffff",
        'createType="monolithicFlat"',
        "",
        "# Extent description",
        f'RW {sectors} FLAT "{flat_name}" 0',
        "",
        "# The Disk Data Base",
        "#DDB",
        "",
        f'ddb.virtualHWVersion = "{virtual_hw_version}"',
        f'ddb.adapterType = "{adapter}"',
        f'ddb.geometry.cylinders = "{cylinders}"',
        f'ddb.geometry.heads = "{HEADS}"',
        f'ddb.geometry.sectors = "{SECTORS_PER_TRACK}"',
        f'ddb.geometry.biosCylinders = "{cylinders}"',
        f'ddb.geometry.biosHeads = "{HEADS}"',
        f'ddb.geometry.biosSectors = "{SECTORS_PER_TRACK}"',
        "",
    ]
    return "\n".join(lines).encode("utf-8")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Wrap a raw CuKernel data image in a VMware VMDK."
    )
    parser.add_argument("image", type=Path, help="raw FAT32 data image")
    parser.add_argument(
        "-o", "--output", type=Path,
        help="descriptor path (default: IMAGE with .vmdk suffix)",
    )
    parser.add_argument(
        "--flat", type=Path,
        help="flat extent path (default: OUTPUT stem + -flat.vmdk)",
    )
    parser.add_argument(
        "--adapter", choices=("lsilogic", "ide"), default="lsilogic",
        help="ddb.adapterType (default: lsilogic, suitable for SATA; use ide for IDE)",
    )
    parser.add_argument(
        "--hw-version", type=int, default=4,
        help="ddb.virtualHWVersion (default: 4)",
    )
    parser.add_argument(
        "--link", action="store_true",
        help="hardlink the raw image as the flat extent instead of copying it",
    )
    args = parser.parse_args(argv)

    try:
        image = args.image
        if not image.is_file():
            raise VmdkError(f"image does not exist: {image}")
        output = args.output or image.with_suffix(".vmdk")
        flat = args.flat or output.with_name(output.stem + "-flat.vmdk")
        if output.resolve() == flat.resolve():
            raise VmdkError("descriptor and flat extent must be different files")
        if output.resolve() == image.resolve():
            raise VmdkError("descriptor would overwrite the raw image")
        if flat.resolve() == image.resolve() and not args.link:
            raise VmdkError("flat extent would overwrite the raw image")

        sectors = _copy_flat(image, flat, args.link)
        descriptor = _descriptor(flat.name, sectors, args.adapter,
                                 args.hw_version)
        _atomic_write(output, descriptor)

        print(f"wrote {output} (VMDK descriptor, {args.adapter})")
        print(f"wrote {flat} ({sectors * SECTOR} bytes, {sectors} sectors)")
        print("attach the .vmdk as the data disk, not the .img")
        return 0
    except VmdkError as exc:
        print(f"make_vmdk: error: {exc}", file=sys.stderr)
        return 2
    except OSError as exc:
        print(f"make_vmdk: error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
