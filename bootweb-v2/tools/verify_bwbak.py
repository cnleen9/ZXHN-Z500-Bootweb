#!/usr/bin/env python3
"""Validate and extract partitions from a bootweb .bwbak full-flash backup.

Usage:
  verify_bwbak.py FILE.bwbak [--list]
  verify_bwbak.py FILE.bwbak --extract NAME OUT.bin
  verify_bwbak.py FILE.bwbak --extract-all OUT_DIR
"""
import argparse
import os
import struct
import sys
import zlib

FOOTER_SIZE = 0x2000
MAGIC = b"BWBAK1\x00\x00"
PART_TBL_OFF = 0x40
PART_ENTRY_SIZE = 32
MAX_PARTS = 30
BLOCK_CRC_OFF = 0x400
FOOTER_CRC_OFF = 0x1400
FLASH_SIZE = 0x08000000
BLOCK_SIZE = 0x00020000
BLOCK_COUNT = FLASH_SIZE // BLOCK_SIZE


def parse_footer(footer: bytes):
    if len(footer) != FOOTER_SIZE:
        raise ValueError("footer size mismatch")
    if footer[:8] != MAGIC:
        raise ValueError("bad footer magic")
    version, flash_size, block_size, block_count, created_at, region_count, \
        part_off, crc_off, footer_size = struct.unpack_from("<9I", footer, 8)
    if version != 1:
        raise ValueError(f"unsupported version {version}")
    if flash_size != FLASH_SIZE or block_size != BLOCK_SIZE or block_count != BLOCK_COUNT:
        raise ValueError("flash geometry mismatch")
    if part_off != PART_TBL_OFF or crc_off != BLOCK_CRC_OFF or footer_size != FOOTER_SIZE:
        raise ValueError("layout offsets mismatch")
    if region_count > MAX_PARTS:
        raise ValueError("too many regions")
    stored = struct.unpack_from("<I", footer, FOOTER_CRC_OFF)[0]
    tmp = bytearray(footer)
    tmp[FOOTER_CRC_OFF:FOOTER_CRC_OFF + 4] = b"\x00\x00\x00\x00"
    calc = zlib.crc32(tmp) & 0xFFFFFFFF
    if stored != calc:
        raise ValueError(f"footer CRC mismatch: stored 0x{stored:08x} calc 0x{calc:08x}")
    regions = []
    for i in range(region_count):
        off = PART_TBL_OFF + i * PART_ENTRY_SIZE
        name_raw, offset, size, flags, wclass = struct.unpack_from("<16s4I", footer, off)
        name = name_raw.split(b"\x00", 1)[0].decode("ascii", "replace")
        if offset + size > FLASH_SIZE:
            raise ValueError(f"region {name} out of range")
        regions.append({
            "name": name, "offset": offset, "size": size,
            "flags": flags, "write_class": wclass,
        })
    block_crcs = list(struct.unpack_from(f"<{BLOCK_COUNT}I", footer, BLOCK_CRC_OFF))
    return {
        "created_at": created_at,
        "regions": regions,
        "block_crcs": block_crcs,
    }


def verify_file(path: str):
    file_size = os.path.getsize(path)
    expected = FLASH_SIZE + FOOTER_SIZE
    if file_size != expected:
        raise ValueError(f"file size {file_size} != expected {expected}")
    with open(path, "rb") as f:
        f.seek(FLASH_SIZE)
        footer = f.read(FOOTER_SIZE)
        meta = parse_footer(footer)
        f.seek(0)
        bad = []
        for idx in range(BLOCK_COUNT):
            data = f.read(BLOCK_SIZE)
            if len(data) != BLOCK_SIZE:
                raise ValueError(f"short block {idx}")
            crc = zlib.crc32(data) & 0xFFFFFFFF
            if crc != meta["block_crcs"][idx]:
                bad.append((idx, meta["block_crcs"][idx], crc))
        if bad:
            first = bad[:8]
            detail = ", ".join(f"block {i} @0x{i * BLOCK_SIZE:08x} exp 0x{e:08x} got 0x{g:08x}"
                               for i, e, g in first)
            raise ValueError(f"{len(bad)} block CRC mismatch(es): {detail}")
    return meta


def extract_part(path: str, meta: dict, name: str, out_path: str):
    clean = name[:-4] if name.endswith(".bin") else name
    if clean in ("slot1-vhdr", "slot1_vhdr"):
        offset, size = 0x01ae0000, 0x200
    elif clean in ("slot2-vhdr", "slot2_vhdr"):
        offset, size = 0x033e0000, 0x200
    else:
        match = next((r for r in meta["regions"] if r["name"] == clean), None)
        if not match:
            raise ValueError(f"unknown partition: {name}")
        offset, size = match["offset"], match["size"]
    with open(path, "rb") as src, open(out_path, "wb") as dst:
        src.seek(offset)
        left = size
        while left:
            chunk = src.read(min(0x10000, left))
            if not chunk:
                raise ValueError("unexpected EOF")
            dst.write(chunk)
            left -= len(chunk)
    print(f"extracted {clean}: offset=0x{offset:x} size=0x{size:x} -> {out_path}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--list", action="store_true", help="list regions")
    ap.add_argument("--extract", nargs=2, metavar=("NAME", "OUT"))
    ap.add_argument("--extract-all", metavar="DIR")
    args = ap.parse_args()
    try:
        meta = verify_file(args.file)
    except Exception as e:
        print(f"FAIL: {e}", file=sys.stderr)
        return 1
    print(f"OK: footer CRC + {BLOCK_COUNT} block CRCs valid; "
          f"created_at={meta['created_at']} regions={len(meta['regions'])}")
    if args.list:
        print(f"{'NAME':20s} {'OFFSET':>10s} {'SIZE':>10s} {'FLAGS':>6s} {'CLASS':>5s}")
        for r in meta["regions"]:
            print(f"{r['name']:20s} 0x{r['offset']:08x} 0x{r['size']:08x} "
                  f"0x{r['flags']:04x} {r['write_class']}")
    if args.extract:
        try:
            extract_part(args.file, meta, args.extract[0], args.extract[1])
        except Exception as e:
            print(f"FAIL: {e}", file=sys.stderr)
            return 1
    if args.extract_all:
        os.makedirs(args.extract_all, exist_ok=True)
        try:
            for r in meta["regions"]:
                extract_part(args.file, meta, r["name"],
                             os.path.join(args.extract_all, r["name"] + ".bin"))
        except Exception as e:
            print(f"FAIL: {e}", file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())