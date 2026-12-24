#!/usr/bin/env python3
"""Create and inspect BWUB A/B U-Boot copies for ZX279128S (ZTE Z500).

Slot C layout (128 KiB blocks):
  0x7E00000 Copy A (384 KiB = 0x60000)
  0x7E60000 Copy B (384 KiB = 0x60000)
  0x7EC0000 bootweb ZSWC v2 image (128 KiB, not managed by this tool)
  0x7EE0000 BWMETA (unchanged)
  0x7F00000 stock slot B stage-2 (fallback)

BWUB copy = 2 KiB header + payload padded with 0xFF to 384 KiB.
Header fields are little endian:
  0x00 magic        b"BWUB"
  0x04 version      1
  0x08 image_len    payload length, 1..0x5F800
  0x0C load_addr    0x47F00000
  0x10 entry_addr   0x47F00000
  0x14 payload_crc  IEEE CRC32(payload)
  0x18 header_crc   IEEE CRC32(2 KiB header with this field zeroed)
  0x1C seq          upgrade sequence (higher wins; A wins ties)
  0x20 flags        0
  0x24 header_len   0x800
  0x28 build_id[16] ASCII, NUL padded
  0x38 board_id[16] "zx279128s-z500", NUL padded
  0x48 image_type   0 (U-Boot)

Usage:
  bwub.py make PAYLOAD.bin OUT.bin --seq N [--build-id TEXT]
                [--load-addr 0x47F00000] [--entry-addr 0x47F00000]
                [--flags 0] [--slot-size 0x60000]
  bwub.py show IMAGE.bin
"""
import argparse
import hashlib
import struct
import sys
import zlib

HEADER_SIZE = 0x800
DEFAULT_SLOT_SIZE = 0x60000
BOARD_ID = b"zx279128s-z500"
MAGIC = b"BWUB"
FMT = "<4sIIIIIIII I16s16sI"
HDR_CRC_OFF = 0x18
ASSERT_LEN = struct.calcsize(FMT)


def build_header(payload_len, payload_crc, seq, flags, header_len,
                 build_id, board_id, load_addr, entry_addr, image_type):
    if len(build_id) > 16:
        raise ValueError("build_id must be at most 16 bytes")
    build_id = build_id.ljust(16, b"\0")
    board_id = board_id.ljust(16, b"\0")
    hdr = bytearray(b"\xff" * HEADER_SIZE)
    struct.pack_into(FMT, hdr, 0,
                     MAGIC, 1, payload_len, load_addr, entry_addr,
                     payload_crc, 0, seq, flags, header_len,
                     build_id, board_id, image_type)
    crc = zlib.crc32(hdr) & 0xffffffff
    struct.pack_into("<I", hdr, HDR_CRC_OFF, crc)
    return bytes(hdr), crc


def cmd_make(args):
    payload = open(args.payload, "rb").read()
    max_len = args.slot_size - HEADER_SIZE
    if args.slot_size % 0x800 or args.slot_size < HEADER_SIZE:
        raise SystemExit("slot-size must be a 0x800 multiple and >= 0x800")
    if not payload:
        raise SystemExit("empty payload")
    if len(payload) > max_len:
        raise SystemExit("payload %d > max %d (slot-size 0x%x)" % (
            len(payload), max_len, args.slot_size))
    if len(payload) & 3:
        raise SystemExit("payload length must be a multiple of 4, got %d" % len(payload))

    payload_crc = zlib.crc32(payload) & 0xffffffff
    hdr, hdr_crc = build_header(
        len(payload), payload_crc, args.seq, args.flags, HEADER_SIZE,
        args.build_id.encode(), BOARD_ID, args.load_addr, args.entry_addr, 0)
    image = hdr + payload + b"\xff" * (args.slot_size - HEADER_SIZE - len(payload))
    open(args.out, "wb").write(image)
    print("wrote %s: %d bytes (0x%x)" % (args.out, len(image), len(image)))
    print("  seq=%d payload=%d (0x%x) payload_crc=0x%08x header_crc=0x%08x" % (
        args.seq, len(payload), len(payload), payload_crc, hdr_crc))
    print("  sha256=%s" % hashlib.sha256(image).hexdigest())


def parse_image(data):
    if len(data) < HEADER_SIZE or len(data) % 0x800:
        raise SystemExit("image size must be a 0x800 multiple and >= 0x800")
    vals = struct.unpack_from(FMT, data, 0)
    (magic, version, image_len, load_addr, entry_addr, payload_crc,
     header_crc, seq, flags, header_len, build_id, board_id, image_type) = vals
    hdr = bytearray(data[:HEADER_SIZE])
    struct.pack_into("<I", hdr, HDR_CRC_OFF, 0)
    calc_hcrc = zlib.crc32(hdr) & 0xffffffff
    problems = []
    if magic != MAGIC:
        problems.append("magic=%r" % magic)
    if version != 1:
        problems.append("version=%d" % version)
    if header_len != HEADER_SIZE:
        problems.append("header_len=0x%x" % header_len)
    if image_len == 0 or image_len > len(data) - HEADER_SIZE:
        problems.append("image_len=0x%x exceeds slot" % image_len)
    if load_addr != 0x47F00000 or entry_addr != 0x47F00000:
        problems.append("load/entry=0x%x/0x%x" % (load_addr, entry_addr))
    if board_id.rstrip(b"\0") != BOARD_ID:
        problems.append("board_id=%r" % board_id)
    if image_type != 0:
        problems.append("image_type=%d" % image_type)
    if calc_hcrc != header_crc:
        problems.append("header_crc calc=0x%08x want=0x%08x" % (calc_hcrc, header_crc))
    payload = data[HEADER_SIZE:HEADER_SIZE + image_len]
    calc_pcrc = zlib.crc32(payload) & 0xffffffff
    if calc_pcrc != payload_crc:
        problems.append("payload_crc calc=0x%08x want=0x%08x" % (calc_pcrc, payload_crc))
    info = {
        "magic": magic, "version": version, "image_len": image_len,
        "load_addr": load_addr, "entry_addr": entry_addr,
        "payload_crc": payload_crc, "header_crc": header_crc, "seq": seq,
        "flags": flags, "header_len": header_len,
        "build_id": build_id.rstrip(b"\0"), "board_id": board_id.rstrip(b"\0"),
        "image_type": image_type, "problems": problems,
    }
    return info


def cmd_show(args):
    data = open(args.image, "rb").read()
    info = parse_image(data)
    print("image: %s (%d bytes, 0x%x)" % (args.image, len(data), len(data)))
    for k in ("magic", "version", "image_len", "load_addr", "entry_addr",
              "payload_crc", "header_crc", "seq", "flags", "header_len",
              "build_id", "board_id", "image_type"):
        v = info[k]
        if isinstance(v, int):
            print("  %-12s 0x%x" % (k, v))
        else:
            print("  %-12s %r" % (k, v))
    if info["problems"]:
        for p in info["problems"]:
            print("  PROBLEM: %s" % p)
        raise SystemExit(1)
    print("  OK")


def main():
    if ASSERT_LEN != 76:
        raise SystemExit("internal header layout error: %d" % ASSERT_LEN)
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("make")
    m.add_argument("payload")
    m.add_argument("out")
    m.add_argument("--seq", type=lambda s: int(s, 0), required=True)
    m.add_argument("--build-id", default="uboot")
    m.add_argument("--load-addr", type=lambda s: int(s, 0), default=0x47F00000)
    m.add_argument("--entry-addr", type=lambda s: int(s, 0), default=0x47F00000)
    m.add_argument("--flags", type=lambda s: int(s, 0), default=0)
    m.add_argument("--slot-size", type=lambda s: int(s, 0), default=DEFAULT_SLOT_SIZE)
    m.set_defaults(func=cmd_make)
    s = sub.add_parser("show")
    s.add_argument("image")
    s.set_defaults(func=cmd_show)
    args = ap.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()