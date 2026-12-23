#!/usr/bin/env python3
"""Pack the mtd1 block1 image: 2 KiB stock stage2 header + 4 KiB shim page.

Usage:
  pack_mtd1_block1.py HDR_PAGE.bin SHIM_FLASH_BIN OUT_BLOCK1.bin

The header page is the original mtd1 0x20000..0x207ff page (magic "128s" at
+0x10), which can be extracted from a pre-install full-flash backup or from
slot B (0x7f00000..0x7f007ff). The shim binary is padded with 0xFF to one
4 KiB page, matching mtd1 0x20800..0x217ff.
"""
import hashlib
import sys


def main(argv):
    if len(argv) != 4:
        raise SystemExit("usage: %s HDR_PAGE.bin SHIM_FLASH_BIN OUT_BLOCK1.bin" % argv[0])
    hdr = open(argv[1], "rb").read()
    shim = open(argv[2], "rb").read()
    if len(hdr) != 0x800:
        raise SystemExit("header page must be exactly 0x800 bytes, got 0x%x" % len(hdr))
    if hdr[0x10:0x14] != b"128s":
        raise SystemExit("header page magic is not 128s at +0x10")
    if not shim or len(shim) > 0x1000:
        raise SystemExit("shim must be 1..4096 bytes, got %d" % len(shim))
    page = shim + b"\xff" * (0x1000 - len(shim))
    out = hdr + page
    open(argv[3], "wb").write(out)
    print("wrote %s: %d bytes (0x%x), sha256=%s" % (
        argv[3], len(out), len(out), hashlib.sha256(out).hexdigest()))


if __name__ == "__main__":
    main(sys.argv)