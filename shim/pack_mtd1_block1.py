#!/usr/bin/env python3
"""Pack the mtd1 block1 image: 2 KiB stock stage2 header + shim page.

Usage:
  pack_mtd1_block1.py HDR_PAGE.bin SHIM_FLASH_BIN OUT_BLOCK1.bin \
      [--page-size 0x2000] [--page-out SHIM_PAGE.bin] [--manifest shim-artifacts.json]

The header page is the original mtd1 0x20000..0x207ff page (magic "128s" at
+0x10), which can be extracted from a pre-install full-flash backup or from
slot B (0x7f00000..0x7f007ff). The shim binary is padded with 0xFF to the
requested shim page size.

IMPORTANT:
  * OUT_BLOCK1.bin is the 0x2800-byte combined image (header + 8 KiB page).
    It must NEVER be used as the 0x2000-byte shim page for 0x20800.
  * --page-out writes the pure padded shim page (0x2000 bytes for P3 v4).
    The flashing script must load this page file at 0x20800.
  * --manifest writes SHA256/CRC32/size metadata consumed by the flashing
    preflight guard (tools/shim_guard.py).

Default page size is 4 KiB (0x1000). The P3 v4 A/B U-Boot shim uses 8 KiB
(0x2000), matching mtd1 0x20800..0x227ff. Two-stage flash order is mandatory:
erase block1, write the shim page at 0x20800, verify, then write the stock
2 KiB header page at 0x20000, verify. Never write the concatenated image in
one operation.
"""
import argparse
import json
import os
import sys
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent.parent / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
import shim_guard as guard  # noqa: E402


def atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    os.replace(tmp, path)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("hdr_page")
    ap.add_argument("shim")
    ap.add_argument("out")
    ap.add_argument("--page-size", type=lambda s: int(s, 0), default=0x1000)
    ap.add_argument("--page-out", help="write pure padded shim page here (safe for 0x20800)")
    ap.add_argument("--manifest", help="write JSON manifest with sizes/SHA256/CRC32")
    args = ap.parse_args()

    page_size = args.page_size
    if page_size % 0x800 or page_size < 0x800 or page_size > 0x1f800:
        raise SystemExit("page-size must be a 0x800 multiple in 0x800..0x1f800, got 0x%x" % page_size)
    if args.manifest and not args.page_out:
        raise SystemExit("--manifest requires --page-out so the page and block1 roles are both recorded")

    out_path = Path(args.out)
    page_path = Path(args.page_out) if args.page_out else None
    if page_path is not None and page_path.resolve() == out_path.resolve():
        raise SystemExit("OUT_BLOCK1 and --page-out must be different files")

    hdr = Path(args.hdr_page).read_bytes()
    shim = Path(args.shim).read_bytes()
    try:
        guard.validate_header_page(hdr, str(args.hdr_page))
        guard.validate_shim_payload(shim, str(args.shim))
        if not shim or len(shim) > page_size:
            raise guard.GuardError(
                "shim must be 1..%d bytes (page-size 0x%x), got %d"
                % (page_size, page_size, len(shim))
            )
        page = shim + b"\xff" * (page_size - len(shim))
        guard.validate_shim_page(page, "shim page", page_size)
        block = hdr + page
        guard.validate_block1(block, "mtd1 block1 image", page_size, header=hdr, page=page)
    except guard.GuardError as exc:
        raise SystemExit("PACK GUARD FAILED: %s" % exc)

    if page_path is not None:
        atomic_write(page_path, page)
        print("wrote %s: %d bytes (0x%x) [PURE shim page], sha256=%s, crc32=0x%08x" % (
            page_path, len(page), len(page), guard.sha256_bytes(page), guard.crc32_u32(page)))

    atomic_write(out_path, block)
    print("wrote %s: %d bytes (0x%x) [combined header+page, NOT a page], sha256=%s, crc32=0x%08x" % (
        out_path, len(block), len(block), guard.sha256_bytes(block), guard.crc32_u32(block)))

    if page_path is None:
        print("NOTE: --page-out not given; only combined block1 was written. "
              "Do not pass OUT_BLOCK1 as the 0x20800 shim page.")

    if args.manifest:
        manifest_path = Path(args.manifest)
        mdir = manifest_path.resolve().parent

        def rel(p: Path) -> str:
            return os.path.relpath(str(p.resolve()), str(mdir))

        suffix = "%dk" % (page_size // 1024)
        artifacts = {
            "header_page": guard.artifact_info(hdr, "header_page", rel(Path(args.hdr_page))),
            "shim_raw": guard.artifact_info(shim, "shim_raw", rel(Path(args.shim))),
            "shim_page_" + suffix: guard.artifact_info(page, "shim_page_" + suffix, rel(page_path)),
            "mtd1_block1_" + suffix: guard.artifact_info(block, "mtd1_block1_" + suffix, rel(out_path)),
        }
        manifest = {
            "schema": guard.MANIFEST_SCHEMA,
            "page_size": page_size,
            "header_size": guard.HEADER_PAGE_SIZE,
            "artifacts": artifacts,
        }
        atomic_write(manifest_path, (json.dumps(manifest, indent=2) + "\n").encode())
        print("wrote %s: roles=%s" % (manifest_path, ", ".join(artifacts)))

    print("flash order: erase block1; write PURE shim page @0x20800 (len 0x%x); "
          "verify; write header page @0x20000 (len 0x800); verify" % page_size)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())