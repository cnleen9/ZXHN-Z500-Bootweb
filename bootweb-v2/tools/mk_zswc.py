#!/usr/bin/env python3
"""Wrap a raw bootweb payload as a ZSWC v2 slot-C image (2 KiB header + payload)."""
import struct
import sys
import zlib

MAGIC = 0x4357535A
HEADER_LEN = 0x800
MAX_PAYLOAD = 0xDF800
BOARD_ID = b"zx279128s-z500"


def build_header(payload, build_id=b"bootweb-v2-dev", flags=0x1):
    if not payload:
        raise SystemExit("empty payload")
    if len(payload) > MAX_PAYLOAD:
        raise SystemExit("payload %d exceeds 0x%x" % (len(payload), MAX_PAYLOAD))
    hdr = bytearray(HEADER_LEN)
    struct.pack_into("<IIIIII", hdr, 0,
                     MAGIC, 2, len(payload),
                     zlib.crc32(payload) & 0xFFFFFFFF,
                     HEADER_LEN, 0)
    hdr[0x18:0x18 + 16] = build_id[:16].ljust(16, b"\0")
    hdr[0x28:0x28 + 16] = BOARD_ID[:16].ljust(16, b"\0")
    struct.pack_into("<I", hdr, 0x38, flags)
    hdr_crc = zlib.crc32(hdr) & 0xFFFFFFFF
    struct.pack_into("<I", hdr, 0x14, hdr_crc)
    return bytes(hdr)


def main(argv):
    if len(argv) < 3 or len(argv) > 4:
        raise SystemExit("usage: %s <payload.bin> <out-slotc.bin> [build-id]" % argv[0])
    payload = open(argv[1], "rb").read()
    build_id = argv[3].encode() if len(argv) == 4 else b"bootweb-v2-dev"
    header = build_header(payload, build_id)
    out = header + payload
    open(argv[2], "wb").write(out)
    print("slotc image: %s (%d bytes: header %d + payload %d, payload crc 0x%08x)" %
          (argv[2], len(out), HEADER_LEN, len(payload),
           zlib.crc32(payload) & 0xFFFFFFFF))


if __name__ == "__main__":
    main(sys.argv)