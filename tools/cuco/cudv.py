"""CuDv v1 — driver package (``.cudv``).

A CuDv is an MXA container.  It mirrors CuCm's dual-architecture shape but
carries driver images instead of user commands::

    description             one line, required
    driver.tab              key=value: name, version, kind (optional)
    x86_64/<name>.drv       required, non-empty
    aarch64/<name>.drv      required, non-empty
    resource/<path>         optional
    meta                    optional key=value text

A payload is a CuKM (``CUKM``) or a raw driver image.  The kernel records the
descriptor; activating a driver is a platform milestone.
"""

from __future__ import annotations

import re
from typing import Any

from .errors import CucoError, CucmError
from .mxautil import (
    build_mxa,
    format_key_value_text,
    open_mxa,
    parse_key_value_text,
    validate_text,
)

__all__ = ["ARCHITECTURES", "build_cudv", "parse_cudv"]

ARCHITECTURES = ("x86_64", "aarch64")
_NAME_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*\Z")
_CUKM_MAGIC = b"CUKM\x00\x00\x00\x00"


def _description(value: Any) -> str:
    return validate_text(value, "CuDv description", max_bytes=4096,
                         one_line=True)


def _driver_table(values: dict | str | None) -> str:
    if values is None:
        return "kind=driver\n"
    if isinstance(values, str):
        parsed = parse_key_value_text(values, "CuDv driver.tab")
        return format_key_value_text(parsed, "CuDv driver.tab")
    if isinstance(values, dict):
        return format_key_value_text(values, "CuDv driver.tab")
    raise CucoError(
        f"CuDv driver.tab must be a dict or key=value text, got "
        f"{type(values).__name__}")


def build_cudv(name: str, description: str, payloads: dict[str, bytes],
               driver: dict | str | None = None,
               resources: dict[str, bytes] | None = None,
               meta: dict | None = None) -> bytes:
    if not isinstance(name, str) or not _NAME_RE.fullmatch(name):
        raise CucoError(f"invalid CuDv name {name!r}")
    if not isinstance(payloads, dict):
        raise CucoError("CuDv payloads must be an architecture -> bytes dict")
    missing = [arch for arch in ARCHITECTURES if arch not in payloads]
    if missing:
        raise CucoError("CuDv requires both architectures; missing " +
                        ", ".join(missing))
    members: dict[str, bytes] = {
        "description": _description(description).encode("utf-8"),
        "driver.tab": _driver_table(driver).encode("utf-8"),
    }
    for arch in ARCHITECTURES:
        payload = payloads[arch]
        if not isinstance(payload, (bytes, bytearray, memoryview)):
            raise CucmError(f"CuDv {arch} payload must be bytes")
        payload = bytes(payload)
        if not payload:
            raise CucmError(f"CuDv {arch} payload must not be empty")
        if payload[:8] == _CUKM_MAGIC:
            # A CuKM is already a fixed-layout container; the kernel loader
            # performs the full validation.
            pass
        members[f"{arch}/{name}.drv"] = payload
    for path, blob in (resources or {}).items():
        if not isinstance(path, str) or not path.startswith("resource/"):
            raise CucoError(f"CuDv resource path {path!r} is not safe")
        if ".." in path.split("/") or "\\" in path:
            raise CucoError(f"CuDv resource path {path!r} is not safe")
        if not isinstance(blob, (bytes, bytearray, memoryview)):
            raise CucoError(f"CuDv resource {path!r} must be bytes")
        members[path] = bytes(blob)
    if meta is not None:
        members["meta"] = format_key_value_text(meta, "CuDv meta").encode(
            "utf-8")
    return build_mxa(members)


def parse_cudv(blob_or_path: Any) -> dict:
    try:
        with open_mxa(blob_or_path) as reader:
            reader.verify()
            paths = [member.path for member in reader.members]
            path_set = set(paths)
            for required in ("description", "driver.tab"):
                if required not in path_set:
                    raise CucmError(f"CuDv is missing {required!r}")
            x86 = [p for p in paths if p.startswith("x86_64/") and
                   p.endswith(".drv")]
            arm = [p for p in paths if p.startswith("aarch64/") and
                   p.endswith(".drv")]
            if len(x86) != 1 or len(arm) != 1:
                raise CucmError("CuDv requires exactly one .drv per arch")
            name = x86[0][len("x86_64/"):-len(".drv")]
            if arm[0][len("aarch64/"):-len(".drv")] != name:
                raise CucmError("CuDv payload names disagree")
            description = reader.read_member("description").decode("utf-8")
            driver = parse_key_value_text(
                reader.read_member("driver.tab").decode("utf-8"),
                "CuDv driver.tab")
            payloads = {
                "x86_64": reader.read_member(x86[0]),
                "aarch64": reader.read_member(arm[0]),
            }
            meta_values = None
            if "meta" in path_set:
                meta_values = parse_key_value_text(
                    reader.read_member("meta").decode("utf-8"), "CuDv meta")
            resources = {
                path: reader.read_member(path)
                for path in paths if path.startswith("resource/")
            }
            return {
                "name": name,
                "description": _description(description),
                "driver": driver,
                "payloads": payloads,
                "resources": resources,
                "meta": meta_values,
                "member_names": sorted(paths),
            }
    except (CucoError, CucmError):
        raise
    except Exception as exc:
        raise CucmError(f"invalid CuDv container: {exc}") from exc
