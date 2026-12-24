#!/usr/bin/env python3
"""Guards for ZX279128S / Z500 mtd1 stage-2 shim artifacts.

The mtd1 block1 flash image is NOT a shim page:
  header_page : 0x800 bytes, stock stage-2 header ("128s" at +0x10)
  shim_page   : 0x2000 bytes, shim binary padded with 0xFF
  block1      : 0x2800 bytes, header_page + shim_page

Flashing scripts must validate role, exact size, SHA256, CRC32 and the shim
entry instruction before writing flash, and must check the exact TFTP
transferred byte count instead of trusting a filename.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import struct
import sys
import zlib
from pathlib import Path

HEADER_PAGE_SIZE = 0x800
SHIM_PAGE_SIZE_8K = 0x2000
BLOCK1_SIZE_8K = HEADER_PAGE_SIZE + SHIM_PAGE_SIZE_8K
HEADER_MAGIC = b"128s"
HEADER_MAGIC_OFFSET = 0x10

# Raw shim binaries start with one of these ARM instructions:
#   0xE59FD004 = ldr sp, [pc, #4]  (flash / bootweb shim)
#   0xE1A0400D = mov r4, sp ...    (RAM test variants)
SHIM_ENTRY_WORDS = {0xE59FD004, 0xE1A0400D}

MANIFEST_SCHEMA = 1
TFTP_SIZE_RE = re.compile(
    r"Bytes\s+transferred\s*=\s*(\d+)\s*\(\s*(?:0x)?([0-9a-fA-F]+)\s*(?:hex)?\s*\)",
    re.IGNORECASE,
)


class GuardError(RuntimeError):
    """Artifact or TFTP transfer failed a safety guard."""


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def crc32_u32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def artifact_info(data: bytes, role: str, path: str) -> dict:
    return {
        "role": role,
        "path": path,
        "size": len(data),
        "sha256": sha256_bytes(data),
        "crc32": "0x%08x" % crc32_u32(data),
    }


def validate_header_page(data: bytes, label: str = "header page") -> None:
    if len(data) != HEADER_PAGE_SIZE:
        raise GuardError(
            "%s: expected %d bytes (0x%x), got %d (0x%x)"
            % (label, HEADER_PAGE_SIZE, HEADER_PAGE_SIZE, len(data), len(data))
        )
    if data[HEADER_MAGIC_OFFSET:HEADER_MAGIC_OFFSET + 4] != HEADER_MAGIC:
        raise GuardError(
            "%s: missing stock header magic '128s' at +0x%x (got %r)"
            % (label, HEADER_MAGIC_OFFSET,
               data[HEADER_MAGIC_OFFSET:HEADER_MAGIC_OFFSET + 4])
        )


def validate_shim_payload(data: bytes, label: str = "shim payload") -> None:
    if len(data) < 4:
        raise GuardError("%s: too small (%d bytes)" % (label, len(data)))
    if data[HEADER_MAGIC_OFFSET:HEADER_MAGIC_OFFSET + 4] == HEADER_MAGIC:
        raise GuardError(
            "%s: starts with a stock stage-2 header ('128s' at +0x10); "
            "this is a combined block1 image, not a shim page" % label
        )
    word = struct.unpack_from("<I", data, 0)[0]
    if word not in SHIM_ENTRY_WORDS:
        raise GuardError(
            "%s: first word 0x%08x is not a known shim entry instruction %s; "
            "first 16 bytes: %s"
            % (label, word, sorted("0x%08x" % w for w in SHIM_ENTRY_WORDS),
               data[:16].hex())
        )


def validate_shim_page(
    data: bytes, label: str = "shim page", page_size: int = SHIM_PAGE_SIZE_8K
) -> None:
    if len(data) != page_size:
        raise GuardError(
            "%s: expected exactly %d bytes (0x%x), got %d (0x%x); "
            "refusing a block1/combined image or truncated page"
            % (label, page_size, page_size, len(data), len(data))
        )
    validate_shim_payload(data, label)
    if data.count(0xFF) == len(data):
        raise GuardError("%s: page is all 0xFF" % label)


def validate_block1(
    data: bytes,
    label: str = "mtd1 block1 image",
    page_size: int = SHIM_PAGE_SIZE_8K,
    header: bytes | None = None,
    page: bytes | None = None,
) -> None:
    expected = HEADER_PAGE_SIZE + page_size
    if len(data) != expected:
        raise GuardError(
            "%s: expected %d bytes (0x%x), got %d (0x%x)"
            % (label, expected, expected, len(data), len(data))
        )
    hdr = data[:HEADER_PAGE_SIZE]
    pg = data[HEADER_PAGE_SIZE:]
    validate_header_page(hdr, label + " header")
    validate_shim_page(pg, label + " shim page", page_size)
    if header is not None and hdr != header:
        raise GuardError("%s: header page differs from header input" % label)
    if page is not None and pg != page:
        raise GuardError("%s: shim page differs from page input" % label)


def _read(path: os.PathLike | str) -> bytes:
    p = Path(path)
    if not p.is_file():
        raise GuardError("file not found: %s" % p)
    return p.read_bytes()


def validate_manifest_artifact(
    manifest: dict,
    role: str,
    file_path: os.PathLike | str | None = None,
    manifest_dir: Path | None = None,
) -> Path:
    artifacts = manifest.get("artifacts", {})
    if role not in artifacts:
        raise GuardError("manifest has no artifact role %r" % role)
    ent = artifacts[role]
    if ent.get("role") != role:
        raise GuardError(
            "manifest artifact %r has mismatched role field %r" % (role, ent.get("role"))
        )
    if file_path is None:
        if manifest_dir is None:
            raise GuardError("manifest_dir required when file_path is omitted")
        p = manifest_dir / ent["path"]
    else:
        p = Path(file_path)
    data = _read(p)
    if len(data) != ent.get("size"):
        raise GuardError(
            "%s: size %d (0x%x) != manifest %r (0x%x) "
            "[wrong file role? page != block1]"
            % (p, len(data), len(data), ent.get("size"), ent.get("size", 0))
        )
    sha = sha256_bytes(data)
    if sha != ent.get("sha256"):
        raise GuardError("%s: sha256 %s != manifest %s" % (p, sha, ent.get("sha256")))
    crc = "0x%08x" % crc32_u32(data)
    if crc != ent.get("crc32"):
        raise GuardError("%s: crc32 %s != manifest %s" % (p, crc, ent.get("crc32")))

    if role == "header_page":
        validate_header_page(data, str(p))
    elif role.startswith("shim_page_"):
        page_size = int(manifest.get("page_size", SHIM_PAGE_SIZE_8K))
        validate_shim_page(data, str(p), page_size)
    elif role.startswith("mtd1_block1_"):
        page_size = int(manifest.get("page_size", SHIM_PAGE_SIZE_8K))
        validate_block1(data, str(p), page_size)
    elif role == "shim_raw":
        validate_shim_payload(data, str(p))
    return p


def load_manifest(path: os.PathLike | str) -> tuple[dict, Path]:
    p = Path(path)
    if not p.is_file():
        raise GuardError("manifest not found: %s (run pack_mtd1_block1.py --manifest ...)" % p)
    try:
        manifest = json.loads(p.read_text(encoding="utf-8"))
    except Exception as exc:
        raise GuardError("invalid manifest %s: %s" % (p, exc))
    if manifest.get("schema") != MANIFEST_SCHEMA:
        raise GuardError("manifest %s: unsupported schema %r" % (p, manifest.get("schema")))
    if not isinstance(manifest.get("artifacts"), dict):
        raise GuardError("manifest %s: missing artifacts dict" % p)
    return manifest, p.resolve().parent


def verify_manifest(
    manifest_path: os.PathLike | str,
    roles: tuple[str, ...] | None = None,
) -> dict:
    manifest, mdir = load_manifest(manifest_path)
    roles = roles or tuple(manifest["artifacts"].keys())
    info = {}
    for role in roles:
        p = validate_manifest_artifact(manifest, role, None, mdir)
        print("[guard] manifest OK: %-16s %-32s %d bytes sha256=%s"
              % (role, p.name, p.stat().st_size,
                 manifest["artifacts"][role]["sha256"][:16] + "..."))
        info[role] = p
    return info


def preflight_tftp(
    tftp_root: os.PathLike | str,
    manifest_path: os.PathLike | str,
    roles: tuple[str, ...] = ("shim_page_8k", "header_page"),
) -> dict[str, Path]:
    """Verify the exact files the TFTP server will serve against the manifest."""
    tftp_root = Path(tftp_root)
    if not tftp_root.is_dir():
        raise GuardError("TFTP root not found: %s" % tftp_root)
    manifest, mdir = load_manifest(manifest_path)
    checked: dict[str, Path] = {}
    for role in roles:
        if role not in manifest["artifacts"]:
            raise GuardError("manifest %s has no %r entry" % (manifest_path, role))
        filename = Path(manifest["artifacts"][role]["path"]).name
        p = tftp_root / filename
        if not p.is_file():
            raise GuardError("TFTP root %s is missing %s" % (tftp_root, filename))
        validate_manifest_artifact(manifest, role, p, mdir)
        print("[guard] TFTP OK: %-16s %-32s %d bytes sha256=%s"
              % (role, p.name, p.stat().st_size,
                 manifest["artifacts"][role]["sha256"][:16] + "..."))
        checked[role] = p
    return checked


def parse_tftp_transferred(output: str) -> tuple[int, int]:
    """Parse U-Boot's 'Bytes transferred = N (hex hex)' line strictly."""
    m = TFTP_SIZE_RE.search(output)
    if not m:
        raise GuardError("missing 'Bytes transferred = N (hex hex)' in U-Boot output: %r"
                         % output[-800:])
    dec = int(m.group(1))
    hx = int(m.group(2), 16)
    if dec != hx:
        raise GuardError("TFTP size dec/hex mismatch: %d vs 0x%x" % (dec, hx))
    return dec, hx


def require_tftp_size(output: str, expected: int, label: str = "TFTP") -> None:
    dec, hx = parse_tftp_transferred(output)
    if dec != expected or hx != expected:
        raise GuardError(
            "%s size mismatch: U-Boot transferred %d (0x%x), expected %d (0x%x); "
            "refusing to flash"
            % (label, dec, hx, expected, expected)
        )
    print("[guard] %s size OK: %d (0x%x)" % (label, dec, hx), flush=True)


def _atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)


def main() -> int:
    ap = argparse.ArgumentParser(description="Validate ZX279128S Z500 shim artifacts")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("header")
    p.add_argument("path")
    p = sub.add_parser("shim-page")
    p.add_argument("path")
    p.add_argument("--page-size", type=lambda s: int(s, 0), default=SHIM_PAGE_SIZE_8K)
    p = sub.add_parser("block1")
    p.add_argument("path")
    p.add_argument("--page-size", type=lambda s: int(s, 0), default=SHIM_PAGE_SIZE_8K)
    p = sub.add_parser("verify-manifest")
    p.add_argument("manifest")
    p = sub.add_parser("preflight-tftp")
    p.add_argument("tftp_root")
    p.add_argument("manifest")

    args = ap.parse_args()
    try:
        if args.cmd == "header":
            validate_header_page(_read(args.path), args.path)
        elif args.cmd == "shim-page":
            validate_shim_page(_read(args.path), args.path, args.page_size)
        elif args.cmd == "block1":
            validate_block1(_read(args.path), args.path, args.page_size)
        elif args.cmd == "verify-manifest":
            verify_manifest(args.manifest)
        elif args.cmd == "preflight-tftp":
            preflight_tftp(args.tftp_root, args.manifest)
    except GuardError as exc:
        print("GUARD FAILED: %s" % exc, file=sys.stderr)
        return 2
    print("GUARD OK: %s" % args.cmd)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())