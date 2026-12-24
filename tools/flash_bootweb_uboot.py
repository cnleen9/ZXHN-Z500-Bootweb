#!/usr/bin/env python3
"""Strictly flash ZXHN Z500 P3 v4 bootweb + mtd1 block1 shim via stock U-Boot.

This script ONLY writes these two areas:

  * slot C bootweb image at 0x7ec0000..0x7edffff (exactly one 128 KiB block)
  * mtd1 block1 at 0x20000..0x3ffff, in mandatory two-stage order:
      1. erase block1
      2. write the pure 8 KiB shim page at 0x20800, read back + cmp.b
      3. write the stock 2 KiB "128s" header page at 0x20000, read back + cmp.b

It never writes slot C A/B U-Boot (0x7e00000..0x7ebffff), BWMETA
(0x7ee0000..0x7efffff), stock slot B (0x7f00000..0x7ffffff), mtd1 block0
(0x00000..0x1ffff), or the U-Boot environment area.

Every input is validated before the serial port is opened:
  * bootweb image: exact SHA256 supplied on the command line, ZSWC v2 header,
    board id, header CRC32, payload CRC32, exact payload length
  * shim artifacts: pack_mtd1_block1.py manifest with role, size, SHA256, CRC32
    and entry-instruction checks (P3 v4 8 KiB page only; a 0x2800 combined
    block1 file is rejected because it is not the 0x2000 shim page)
  * TFTP root files must match the manifest and the validated bootweb image
  * the TFTP files are re-checked immediately before the destructive mtd1 write
  * U-Boot TFTP byte counts and CRC32 values must match exactly, and cmp.b must
    report the exact number of compared bytes as identical

Use --check-only to run the complete local preflight without opening a serial
port or writing flash.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import re
import struct
import sys
import time
import zlib
from pathlib import Path

import shim_guard as guard

# Fixed flash/RAM addresses. There are deliberately no command-line overrides.
SLOT_C_BOOTWEB_OFFSET = 0x7EC0000
SLOT_C_BOOTWEB_SIZE = 0x20000
SLOT_C_MAX_IMAGE_SIZE = 0x20000

BLOCK1_OFFSET = 0x20000
BLOCK1_ERASE_SIZE = 0x20000
SHIM_PAGE_OFFSET = 0x20800
SHIM_PAGE_SIZE = 0x2000
HEADER_PAGE_OFFSET = 0x20000
HEADER_PAGE_SIZE = 0x800

RAM_LOAD_SLOTC = 0x44000000
RAM_LOAD_SHIM = 0x44000000
RAM_LOAD_HEADER = 0x44010000
RAM_READBACK = 0x44100000

ZSWC_MAGIC = 0x4357535A  # "ZSWC" little-endian on flash
ZSWC_VERSION = 2
ZSWC_HEADER_SIZE = 0x800
ZSWC_MAX_PAYLOAD = 0x1F800
ZSWC_BOARD_ID = b"zx279128s-z500"

SHIM_PAGE_ROLE = "shim_page_8k"
HEADER_PAGE_ROLE = "header_page"

CRC32_LINE_RE = re.compile(r"==>\s*(?:0x)?([0-9a-fA-F]{1,8})\b")
CRC32_ALT_RE = re.compile(r"\bCRC32\s*(?:=|:)\s*(?:0x)?([0-9a-fA-F]{1,8})\b", re.IGNORECASE)
CMP_TOTAL_RE = re.compile(
    r"Total\s+of\s+(\d+)\s+byte(?:\(s\)|s)?\s+were\s+the\s+same", re.IGNORECASE
)
CMP_DIFF_ZERO_RE = re.compile(r"\b0\s+byte(?:\(s\)|s)?\s+difference\b", re.IGNORECASE)


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def crc32_u32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def validate_zswc_slotc(path: Path, expected_sha256: str) -> dict:
    """Validate a P3 v4 bootweb slot C image before it can be flashed."""
    if not path.is_file():
        raise guard.GuardError("slot C bootweb image not found: %s" % path)
    data = path.read_bytes()
    size = len(data)
    if size <= ZSWC_HEADER_SIZE or size > SLOT_C_MAX_IMAGE_SIZE:
        raise guard.GuardError(
            "slot C bootweb image size %d (0x%x) is outside allowed range "
            "%d < size <= %d (0x%x); P3 v4 bootweb must fit one 128 KiB block"
            % (size, size, ZSWC_HEADER_SIZE, SLOT_C_MAX_IMAGE_SIZE, SLOT_C_MAX_IMAGE_SIZE)
        )

    magic, version, payload_len, payload_crc, header_len, header_crc = struct.unpack_from(
        "<6I", data, 0
    )
    if magic != ZSWC_MAGIC:
        raise guard.GuardError(
            "slot C image magic 0x%08x != ZSWC (0x%08x)" % (magic, ZSWC_MAGIC)
        )
    if version != ZSWC_VERSION:
        raise guard.GuardError(
            "slot C image version %d != ZSWC v%d" % (version, ZSWC_VERSION)
        )
    if header_len != ZSWC_HEADER_SIZE:
        raise guard.GuardError(
            "slot C header_len 0x%x != 0x%x" % (header_len, ZSWC_HEADER_SIZE)
        )
    if payload_len == 0 or payload_len > ZSWC_MAX_PAYLOAD:
        raise guard.GuardError(
            "slot C payload_len 0x%x outside 1..0x%x" % (payload_len, ZSWC_MAX_PAYLOAD)
        )
    if size != ZSWC_HEADER_SIZE + payload_len:
        raise guard.GuardError(
            "slot C file length %d (0x%x) != header 0x%x + payload_len 0x%x"
            % (size, size, ZSWC_HEADER_SIZE, payload_len)
        )

    board_raw = data[0x28:0x38]
    expected_board = ZSWC_BOARD_ID.ljust(16, b"\0")
    if board_raw != expected_board:
        raise guard.GuardError(
            "slot C board_id %r != expected %r" % (board_raw.rstrip(b"\0"), ZSWC_BOARD_ID)
        )
    # Match the firmware's ZSWC v2 reserved-byte check (zswc.c).
    if data[0x3C:0x4C] != b"\0" * 16:
        raise guard.GuardError("slot C header reserved bytes 0x3c..0x4b are not zero")

    hdr = bytearray(data[:ZSWC_HEADER_SIZE])
    hdr[0x14:0x18] = b"\0\0\0\0"
    calc_header_crc = crc32_u32(bytes(hdr))
    if calc_header_crc != header_crc:
        raise guard.GuardError(
            "slot C header CRC32 mismatch: calc=0x%08x stored=0x%08x"
            % (calc_header_crc, header_crc)
        )
    payload = data[ZSWC_HEADER_SIZE:]
    calc_payload_crc = crc32_u32(payload)
    if calc_payload_crc != payload_crc:
        raise guard.GuardError(
            "slot C payload CRC32 mismatch: calc=0x%08x stored=0x%08x"
            % (calc_payload_crc, payload_crc)
        )

    expected = expected_sha256.strip().lower()
    if not re.fullmatch(r"[0-9a-f]{64}", expected):
        raise guard.GuardError(
            "--slotc-sha256 must be exactly 64 hex characters (got %r)" % expected_sha256
        )
    actual_sha = sha256_hex(data)
    if actual_sha != expected:
        raise guard.GuardError(
            "slot C SHA256 mismatch: %s != expected %s" % (actual_sha, expected)
        )

    return {
        "path": path,
        "name": path.name,
        "size": size,
        "sha256": actual_sha,
        "crc32": crc32_u32(data),
        "payload_len": payload_len,
        "payload_crc32": payload_crc,
        "header_crc32": header_crc,
        "build_id": data[0x18:0x28].rstrip(b"\0").decode("ascii", "replace"),
    }


def preflight_slotc(tftp_root: Path, slotc_arg: str, expected_sha256: str) -> dict:
    root = tftp_root.resolve()
    if not root.is_dir():
        raise guard.GuardError("TFTP root not found: %s" % root)
    candidate = Path(slotc_arg)
    if not candidate.is_absolute():
        candidate = root / candidate
    candidate = candidate.resolve()
    if candidate.parent != root:
        raise guard.GuardError(
            "slot C image %s must be directly inside TFTP root %s "
            "so the validated file is exactly what TFTP serves" % (candidate, root)
        )
    info = validate_zswc_slotc(candidate, expected_sha256)
    info["tftp_root"] = root
    print(
        "[guard] slot C OK: %s %d bytes (0x%x) sha256=%s crc32=0x%08x "
        "payload=0x%x build=%s"
        % (
            info["name"],
            info["size"],
            info["size"],
            info["sha256"][:16] + "...",
            info["crc32"],
            info["payload_len"],
            info["build_id"],
        ),
        flush=True,
    )
    return info


def preflight_shim(tftp_root: Path, manifest_path: str) -> tuple[dict, Path, Path, int, int]:
    manifest, mdir = guard.load_manifest(manifest_path)
    if manifest.get("page_size") != SHIM_PAGE_SIZE:
        raise guard.GuardError(
            "manifest %s page_size %r != 0x%x; this script only supports the "
            "P3 v4 8 KiB shim page layout"
            % (manifest_path, manifest.get("page_size"), SHIM_PAGE_SIZE)
        )
    if manifest.get("header_size") not in (None, HEADER_PAGE_SIZE):
        raise guard.GuardError(
            "manifest %s header_size %r != 0x%x"
            % (manifest_path, manifest.get("header_size"), HEADER_PAGE_SIZE)
        )
    for role in (SHIM_PAGE_ROLE, HEADER_PAGE_ROLE):
        ent = manifest.get("artifacts", {}).get(role)
        if not ent:
            raise guard.GuardError("manifest %s has no %r artifact" % (manifest_path, role))
        if ent.get("role") != role:
            raise guard.GuardError(
                "manifest artifact %r has mismatched role field %r" % (role, ent.get("role"))
            )
        if int(ent.get("size", -1)) != (SHIM_PAGE_SIZE if role == SHIM_PAGE_ROLE else HEADER_PAGE_SIZE):
            raise guard.GuardError(
                "manifest artifact %r size %r is wrong for its role" % (role, ent.get("size"))
            )
    shim_name = Path(manifest["artifacts"][SHIM_PAGE_ROLE]["path"]).name
    hdr_name = Path(manifest["artifacts"][HEADER_PAGE_ROLE]["path"]).name
    if shim_name == hdr_name:
        raise guard.GuardError(
            "manifest maps shim page and header page to the same TFTP filename %r" % shim_name
        )

    checked = guard.preflight_tftp(
        tftp_root, manifest_path, roles=(SHIM_PAGE_ROLE, HEADER_PAGE_ROLE)
    )
    shim_path = checked[SHIM_PAGE_ROLE]
    hdr_path = checked[HEADER_PAGE_ROLE]
    if shim_path.stat().st_size != SHIM_PAGE_SIZE:
        raise guard.GuardError(
            "shim page %s is %d bytes, expected %d; refusing combined block1 image"
            % (shim_path, shim_path.stat().st_size, SHIM_PAGE_SIZE)
        )
    if hdr_path.stat().st_size != HEADER_PAGE_SIZE:
        raise guard.GuardError(
            "header page %s is %d bytes, expected %d"
            % (hdr_path, hdr_path.stat().st_size, HEADER_PAGE_SIZE)
        )
    shim_crc = int(manifest["artifacts"][SHIM_PAGE_ROLE]["crc32"], 16)
    hdr_crc = int(manifest["artifacts"][HEADER_PAGE_ROLE]["crc32"], 16)
    return manifest, shim_path, hdr_path, shim_crc, hdr_crc


def run_local_preflight(args) -> tuple[dict, dict, Path, Path, int, int]:
    tftp_root = Path(args.tftp_root)
    slotc = preflight_slotc(tftp_root, args.slotc, args.slotc_sha256)
    manifest, shim_path, hdr_path, shim_crc, hdr_crc = preflight_shim(
        tftp_root, args.manifest
    )
    print(
        "[guard] shim artifacts OK: page=%s (%d B @0x%x crc32=0x%08x), "
        "header=%s (%d B @0x%x crc32=0x%08x)"
        % (
            shim_path.name,
            SHIM_PAGE_SIZE,
            SHIM_PAGE_OFFSET,
            shim_crc,
            hdr_path.name,
            HEADER_PAGE_SIZE,
            HEADER_PAGE_OFFSET,
            hdr_crc,
        ),
        flush=True,
    )
    print(
        "[guard] write plan: bootweb @0x%x len=0x%x erase=0x%x; "
        "mtd1 block1 erase @0x%x len=0x%x -> shim page @0x%x len=0x%x -> "
        "header page @0x%x len=0x%x"
        % (
            SLOT_C_BOOTWEB_OFFSET,
            slotc["size"],
            SLOT_C_BOOTWEB_SIZE,
            BLOCK1_OFFSET,
            BLOCK1_ERASE_SIZE,
            SHIM_PAGE_OFFSET,
            SHIM_PAGE_SIZE,
            HEADER_PAGE_OFFSET,
            HEADER_PAGE_SIZE,
        ),
        flush=True,
    )
    return slotc, manifest, shim_path, hdr_path, shim_crc, hdr_crc


def parse_crc32_output(output: str, label: str) -> int:
    for regex in (CRC32_LINE_RE, CRC32_ALT_RE):
        matches = regex.findall(output)
        if matches:
            return int(matches[-1], 16)
    raise guard.GuardError("missing CRC32 result for %s in U-Boot output: %r" % (label, output[-800:]))


def validate_cmp_output(output: str, expected_len: int, label: str) -> None:
    if re.search(r"compare\s+error|not\s+the\s+same|mismatch", output, re.IGNORECASE):
        raise guard.GuardError(
            "%s cmp.b reported a mismatch: %r" % (label, output[-800:])
        )
    m = CMP_TOTAL_RE.search(output)
    if m:
        got = int(m.group(1))
        if got != expected_len:
            raise guard.GuardError(
                "%s cmp.b compared %d bytes, expected %d: %r"
                % (label, got, expected_len, output[-800:])
            )
        return
    if CMP_DIFF_ZERO_RE.search(output):
        return
    raise guard.GuardError(
        "%s cmp.b did not report exact byte comparison success: %r"
        % (label, output[-800:])
    )


def open_serial(port: str, baud: int):
    try:
        import serial
    except ImportError:
        raise SystemExit("pyserial is required: pip install pyserial")
    return serial.Serial(port, baud, timeout=0.05)


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Strict P3 v4 ZXHN Z500 bootweb + mtd1 shim flasher"
    )
    ap.add_argument("--port", default=os.environ.get("Z500_PORT", "COM7"))
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--password", default=os.environ.get("Z500_BOOT_PASSWORD", ""))
    ap.add_argument("--ipaddr", default="192.168.10.244")
    ap.add_argument("--serverip", default="192.168.10.128")
    ap.add_argument("--netmask", default="255.255.255.0")
    ap.add_argument("--tftp-root", required=True,
                    help="TFTP server root directory containing the validated files")
    ap.add_argument("--slotc", default="bootweb-v2-slotc.bin",
                    help="bootweb slot C image directly inside --tftp-root")
    ap.add_argument("--slotc-sha256", required=True,
                    help="exact SHA256 of the bootweb slot C image to allow flashing")
    ap.add_argument("--manifest", required=True,
                    help="shim-artifacts.json generated by pack_mtd1_block1.py")
    ap.add_argument("--check-only", action="store_true",
                    help="run local artifact/TFTP preflight and exit without serial/flash")
    ap.add_argument("--no-reboot", action="store_true",
                    help="leave U-Boot at prompt after both cmp.b checks pass")
    ap.add_argument("--no-send-c", action="store_true",
                    help="reset normally (slot C U-Boot/slot B) instead of sending 'c'")
    args = ap.parse_args()

    try:
        slotc, manifest, shim_path, hdr_path, shim_crc, hdr_crc = run_local_preflight(args)
    except guard.GuardError as exc:
        print("FLASH GUARD FAILED: %s" % exc, file=sys.stderr, flush=True)
        return 2
    if args.check_only:
        print("PREFLIGHT OK (check-only; serial port not opened, flash untouched)", flush=True)
        return 0
    if not args.password:
        print(
            "boot-mode password missing: pass --password or set Z500_BOOT_PASSWORD",
            file=sys.stderr,
            flush=True,
        )
        return 2

    tftp_root = Path(args.tftp_root)
    ser = open_serial(args.port, args.baud)
    time.sleep(0.1)
    ser.reset_input_buffer()

    def wait_prompt(cmd, timeout=30):
        print("U-Boot CMD> " + cmd, flush=True)
        if cmd:
            ser.write((cmd + "\r").encode())
        buf = ""
        end = time.time() + timeout
        while time.time() < end:
            n = ser.in_waiting
            if n:
                buf += ser.read(n).decode("utf-8", "replace")
            else:
                time.sleep(0.03)
            lines = [x.strip() for x in buf.splitlines() if x.strip()]
            if lines and lines[-1] == "=>":
                time.sleep(0.1)
                return True, buf
        return False, buf

    def bail(msg):
        print("BAIL: " + msg, flush=True)
        try:
            ser.close()
        except Exception:
            pass
        raise SystemExit(2)

    def uboot_cmd(cmd, timeout, required=(), reject_errors=True):
        ok, out = wait_prompt(cmd, timeout)
        if not ok:
            bail("U-Boot prompt did not return after %ds: %s\n%s" % (timeout, cmd, out[-1500:]))
        low = out.lower()
        if reject_errors and any(word in low for word in ("## error", "unknown command", "write error", "erase error", "read error")):
            bail("U-Boot error while running %s:\n%s" % (cmd, out[-1500:]))
        for word in required:
            if word.lower() not in low:
                bail("command check failed (%s): %s\n%s" % (word, cmd, out[-1500:]))
        return out

    def tftp_load(name, expected_size, expected_crc, ram_addr, label):
        out = ""
        for attempt in range(4):
            ok, out = wait_prompt("tftp 0x%x %s" % (ram_addr, name), 45)
            if not ok:
                bail("TFTP prompt timeout for %s:\n%s" % (name, out[-1500:]))
            if "bytes transferred" in out.lower():
                break
            if attempt < 3:
                time.sleep(1)
        else:
            bail("tftp failed: %s\n%s" % (name, out[-1500:]))
        try:
            guard.require_tftp_size(out, expected_size, "TFTP " + name)
        except guard.GuardError as exc:
            bail(str(exc))
        crc_out = uboot_cmd("crc32 0x%x 0x%x" % (ram_addr, expected_size), 30)
        try:
            got_crc = parse_crc32_output(crc_out, label)
        except guard.GuardError as exc:
            bail(str(exc))
        if got_crc != expected_crc:
            bail(
                "%s RAM CRC32 mismatch after TFTP: got 0x%08x expected 0x%08x"
                % (label, got_crc, expected_crc)
            )
        print("[guard] %s RAM CRC32 OK: 0x%08x" % (label, got_crc), flush=True)

    def nand_read_cmp(ram_src, flash_off, length, label):
        uboot_cmd("nand read 0x%x 0x%x 0x%x" % (RAM_READBACK, flash_off, length), 60)
        out = uboot_cmd(
            "cmp.b 0x%x 0x%x 0x%x" % (ram_src, RAM_READBACK, length), 90
        )
        try:
            validate_cmp_output(out, length, label)
        except guard.GuardError as exc:
            bail(str(exc))
        print("[guard] %s cmp.b OK: %d bytes (0x%x)" % (label, length, length), flush=True)

    print("Waiting for stock U-Boot 'Press 1' prompt (power on now)...", flush=True)
    boot = ""
    sent_one = False
    pw_sent = False
    entered = False
    end = time.time() + 900
    while time.time() < end:
        n = ser.in_waiting
        if n:
            chunk = ser.read(n).decode("utf-8", "replace")
            boot += chunk
            if len(boot) > 20000:
                boot = boot[-10000:]
            low = boot.lower()
            if not sent_one and "press 1" in low:
                ser.write(b"1")
                sent_one = True
                print("[SENT boot-mode 1]", flush=True)
            if sent_one and ("password" in low or "passwd" in low) and not pw_sent:
                ser.write((args.password + "\r").encode())
                pw_sent = True
                print("[SENT U-Boot password]", flush=True)
            lines = [x.strip() for x in boot.splitlines() if x.strip()]
            if sent_one and pw_sent and lines and lines[-1] == "=>":
                entered = True
                break
        else:
            time.sleep(0.02)
    if not entered:
        bail("no U-Boot prompt\n" + boot[-2000:])
    print("[IN U-Boot shell]", flush=True)

    for cmd in (
        "setenv ipaddr " + args.ipaddr,
        "setenv serverip " + args.serverip,
        "setenv netmask " + args.netmask,
    ):
        uboot_cmd(cmd, 8)

    alive = False
    for _ in range(8):
        out = uboot_cmd("ping " + args.serverip, 8)
        if "is alive" in out.lower():
            alive = True
            break
        time.sleep(1)
    if not alive:
        bail("ping TFTP host failed")

    # ------------------------------------------------------------------
    # 1) Slot C bootweb block FIRST (0x7ec0000, exactly one 128 KiB block)
    # ------------------------------------------------------------------
    try:
        slotc = preflight_slotc(tftp_root, args.slotc, args.slotc_sha256)
    except guard.GuardError as exc:
        bail("slot C preflight failed before write: %s" % exc)
    tftp_load(slotc["name"], slotc["size"], slotc["crc32"], RAM_LOAD_SLOTC, "slot C bootweb")
    uboot_cmd(
        "nand erase 0x%x 0x%x" % (SLOT_C_BOOTWEB_OFFSET, SLOT_C_BOOTWEB_SIZE),
        60,
        required=("complete",),
    )
    uboot_cmd(
        "nand write 0x%x 0x%x 0x%x"
        % (RAM_LOAD_SLOTC, SLOT_C_BOOTWEB_OFFSET, slotc["size"]),
        90,
        required=("written: ok",),
    )
    nand_read_cmp(RAM_LOAD_SLOTC, SLOT_C_BOOTWEB_OFFSET, slotc["size"], "slot C bootweb")

    # ------------------------------------------------------------------
    # 2) mtd1 block1 shim LAST, mandatory two-stage order
    # ------------------------------------------------------------------
    # Preflight both files again immediately before loading them; load both
    # into non-overlapping RAM addresses so all TFTP/CRC checks pass before
    # the destructive block1 erase starts.
    try:
        manifest, shim_path, hdr_path, shim_crc, hdr_crc = preflight_shim(
            tftp_root, args.manifest
        )
    except guard.GuardError as exc:
        bail("shim/TFTP preflight failed before mtd1 erase: %s" % exc)
    shim_name = shim_path.name
    hdr_name = hdr_path.name
    tftp_load(shim_name, SHIM_PAGE_SIZE, shim_crc, RAM_LOAD_SHIM, "P3 v4 shim page")
    tftp_load(hdr_name, HEADER_PAGE_SIZE, hdr_crc, RAM_LOAD_HEADER, "stock 128s header page")

    # Re-check manifest/TFTP files one final time before any mtd1 erase.
    try:
        guard.preflight_tftp(
            tftp_root, args.manifest, roles=(SHIM_PAGE_ROLE, HEADER_PAGE_ROLE)
        )
    except guard.GuardError as exc:
        bail("final shim/TFTP preflight failed before mtd1 erase: %s" % exc)

    uboot_cmd(
        "nand erase 0x%x 0x%x" % (BLOCK1_OFFSET, BLOCK1_ERASE_SIZE),
        60,
        required=("complete",),
    )
    # Stage 1: pure 8 KiB shim page at 0x20800 (never 0x20000, never combined 0x2800)
    uboot_cmd(
        "nand write 0x%x 0x%x 0x%x" % (RAM_LOAD_SHIM, SHIM_PAGE_OFFSET, SHIM_PAGE_SIZE),
        90,
        required=("written: ok",),
    )
    nand_read_cmp(RAM_LOAD_SHIM, SHIM_PAGE_OFFSET, SHIM_PAGE_SIZE, "mtd1 shim page @0x20800")

    # Stage 2: stock 2 KiB header page at 0x20000, only after shim cmp.b passed
    uboot_cmd(
        "nand write 0x%x 0x%x 0x%x" % (RAM_LOAD_HEADER, HEADER_PAGE_OFFSET, HEADER_PAGE_SIZE),
        90,
        required=("written: ok",),
    )
    nand_read_cmp(
        RAM_LOAD_HEADER, HEADER_PAGE_OFFSET, HEADER_PAGE_SIZE, "mtd1 header page @0x20000"
    )

    print("BOTH_FLASHED_OK", flush=True)
    if args.no_reboot:
        ser.close()
        return 0

    ser.write(b"reset\r")
    buf = ""
    sent_c = False
    end = time.time() + 60
    while time.time() < end:
        n = ser.in_waiting
        if n:
            chunk = ser.read(n).decode("utf-8", "replace")
            buf += chunk
            if len(buf) > 30000:
                buf = buf[-15000:]
            if not args.no_send_c and not sent_c and "press 'c'" in buf:
                ser.write(b"c")
                sent_c = True
                print("[SENT serial key c]", flush=True)
            if "[eth] WAN link up" in buf and "bootweb>" in buf:
                break
        else:
            time.sleep(0.03)
    print(buf[-2500:], flush=True)
    ser.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())