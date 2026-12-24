# A/B U-Boot + bootweb shim (P3 v4)

This document describes the `shim_p3_uboot.c` variant: a chain-load shim that
turns slot C into an A/B custom-U-Boot area plus a slot-C bootweb recovery
image, while leaving the stock SPL, stock U-Boot and `BWMETA` untouched.

Status: shim, bootweb layout, and tooling are built; on-device validation is
pending.

## Boot policy

- No key: probe slot C Copy A / Copy B, verify BWUB header + payload CRC, boot
  the highest valid `seq` (Copy A wins ties); if neither is valid, fall back to
  stock slot B stage-2.
- `c`: boot slot C bootweb from `0x7ec0000` (ZSWC v2 → RAM `0x43000000`);
  if bootweb is missing or invalid, fall back to stock slot B.
- `b` (or legacy `s`): force stock slot B stage-2.
- `a`: prefer slot C Copy A (then Copy B, then stock slot B; debug override).
- Reset held: boot slot C bootweb (same as `c`).

Default (no key, reset not held) therefore boots through slot C custom U-Boot,
which is responsible for booting ZWRT or the stock firmware; a broken slot C
falls back to slot B. The shim is read-only at runtime and never writes flash.

## Slot C layout

| Region | Flash offset | Size | Blocks | Notes |
|---|---:|---:|---:|---|
| Copy A | `0x7e00000`–`0x7e5ffff` | 384 KiB | 3 | 2 KiB BWUB header + custom U-Boot payload ≤ `0x5f800` |
| Copy B | `0x7e60000`–`0x7ebffff` | 384 KiB | 3 | same, backup copy |
| Bootweb | `0x7ec0000`–`0x7edffff` | 128 KiB | 1 | ZSWC v2 header `0x800` + payload ≤ `0x1f800` |
| BWMETA | `0x7ee0000`–`0x7efffff` | 128 KiB | 1 | unchanged |
| Stock slot B | `0x7f00000`–`0x7ffffff` | 1 MiB | 8 | stock fallback, read-only |

Bootweb is installed at `0x7ec0000` as the normal `bootweb-v2-slotc.bin`
(ZSWC v2, 2 KiB header + payload), loaded by the shim to `0x43000000`. Bootweb
self-upgrade writes only this 128 KiB block; `slot_c_uboot` (A/B) and `BWMETA`
remain protected in bootweb's region table. Bootweb keeps its stock-U-Boot
kernel-slot switching endpoints (`slot1_commit` / `BWMETA`).

## BWUB header (2 KiB, little endian)

| Offset | Size | Field | Notes |
|---:|---:|---|---|
| `0x00` | 4 | magic | flash bytes `42 57 55 42` (`"BWUB"`, u32 `0x42555742`) |
| `0x04` | 4 | version | `1` |
| `0x08` | 4 | image_len | payload length, `1..0x5f800` |
| `0x0c` | 4 | load_addr | `0x47F00000` |
| `0x10` | 4 | entry_addr | `0x47F00000` |
| `0x14` | 4 | payload_crc | IEEE CRC32(payload) |
| `0x18` | 4 | header_crc | IEEE CRC32 of 2 KiB header with this field zeroed |
| `0x1c` | 4 | seq | higher wins; Copy A wins ties |
| `0x20` | 4 | flags | must be 0 (bit0 trial reserved) |
| `0x24` | 4 | header_len | `0x800` |
| `0x28` | 16 | build_id | ASCII, NUL padded |
| `0x38` | 16 | board_id | `"zx279128s-z500"`, NUL padded |
| `0x48` | 4 | image_type | `0` = raw U-Boot |
| `0x4c` | `0x7b4` | reserved | `0xFF` |

## Build

```sh
TC=/root/zwrt/staging_dir/toolchain-arm_cortex-a9+neon-vfpv3_gcc-14.3.0_musl_eabi/bin

# flash build linked at 0x47F00000 -> shim/build/shim_flash_uboot.bin
sh shim/build_shim.sh uboot

# RAM test build linked at 0x43000000 (-DRAM_TEST) -> shim/build/shim_ramtest_uboot.bin
sh shim/build_shim.sh uboot-ramtest
```

The shim is larger than 4 KiB, so the shim page in mtd1 block 1 is 8 KiB
(`0x20800..0x227ff`). Pack **page and block1 separately** and emit the role
manifest used by the flash guard:

```sh
python3 shim/pack_mtd1_block1.py \
  shim/build/hdr_page.bin \
  shim/build/shim_flash_uboot.bin \
  shim/build/mtd1-block1-uboot-8k.bin \
  --page-size 0x2000 \
  --page-out shim/build/uboot-shim-page-8k.bin \
  --manifest shim/build/shim-artifacts.json
```

Roles are not interchangeable:

- `uboot-shim-page-8k.bin` = pure 8 KiB shim page (8,192 B) → load at
  `0x44000000` and write to `0x20800`.
- `mtd1-block1-uboot-8k.bin` = 2 KiB stock header + 8 KiB shim page
  (10,240 B) → **never** treat this as the 8 KiB page, and never write it to
  `0x20800`.

`pack_mtd1_block1.py` refuses a header passed as shim, bad header magic, and
unknown shim entry words. `tools/shim_guard.py` verifies exact size, SHA256,
CRC32, role and entry instruction; the P3 v4 flash script runs
`preflight_tftp()` before opening the serial port, checks the exact U-Boot
`Bytes transferred` decimal/hex count, and re-checks the TFTP files immediately
before the shim write:

```sh
python3 tools/shim_guard.py verify-manifest shim/build/shim-artifacts.json
python3 tools/shim_guard.py preflight-tftp D:/tftp shim/build/shim-artifacts.json
```

Flash in two stages: erase block 1, write the 8 KiB shim page at `0x20800`,
verify, then write the 2 KiB stock header page at `0x20000`, verify. The
shim page must be written before the header page so an interrupted write
leaves an invalid header (SPL `BTL#` recovery) rather than a valid header
pointing at a corrupt page.

### Strict serial/TFTP flasher

`tools/flash_bootweb_uboot.py` performs the guarded P3 v4 flow. It only writes
the bootweb block at `0x7ec0000` (exactly `0x20000` bytes erased) and `mtd1`
block 1 in the mandatory page-then-header order above. The bootweb image is
pinned by an explicit SHA256, both shim pages are checked against the manifest
before the serial port opens and again before the `mtd1` erase, and U-Boot's
TFTP byte counts, `crc32` outputs and exact `cmp.b` byte counts must all pass:

```sh
# put bootweb-v2-slotc.bin, uboot-shim-page-8k.bin and
# mtd1-stage2-header.bin at the root of the TFTP server, then:
python3 tools/flash_bootweb_uboot.py --check-only \
  --tftp-root /srv/tftp --slotc bootweb-v2-slotc.bin \
  --slotc-sha256 <64-hex-sha256-of-bootweb-slotc.bin> \
  --manifest shim/build/shim-artifacts.json

python3 tools/flash_bootweb_uboot.py \
  --tftp-root /srv/tftp --slotc bootweb-v2-slotc.bin \
  --slotc-sha256 <64-hex-sha256-of-bootweb-slotc.bin> \
  --manifest shim/build/shim-artifacts.json \
  --port /dev/ttyUSB0 --password "$Z500_BOOT_PASSWORD"
```

The flasher rejects a 4 KiB manifest, rejects the `0x2800` combined block 1
file when a pure `0x2000` shim page is required, refuses any custom erase
range, and never writes slot C A/B U-Boot, `BWMETA`, slot B, `mtd1` block 0 or
the U-Boot environment.

## Create A/B copies and bootweb

```sh
python3 tools/bwub.py make u-boot.bin copy-a.bin --seq 1 --build-id uboot-a
python3 tools/bwub.py make u-boot.bin copy-b.bin --seq 2 --build-id uboot-b
python3 tools/bwub.py show copy-a.bin
```

Each U-Boot copy is a 384 KiB (`0x60000`) block-aligned image. Write Copy A to
`0x7e00000` and Copy B to `0x7e60000`. The bootweb image comes from
`bootweb-v2/build/bootweb-v2-slotc.bin` and is written to `0x7ec0000`; erase
exactly one 128 KiB block there (`nand erase 0x7ec0000 0x20000`). Never erase
`0x7e00000..0x7ebffff` when updating bootweb.

## RAM test

1. Put `shim_ramtest_uboot.bin` in the TFTP directory.
2. In stock U-Boot: `tftp 0x43000000 shim_ramtest_uboot.bin` then
   `go 0x43000000`.
3. With no valid BWUB copies, expect fallback to stock slot B, then:
   `trampoline landed at marker: JUMP OK`,
   `dst crc32=... MATCH: copy verified`,
   `RAM TEST DONE (returning to U-Boot)`.

To exercise selection, write test BWUB copies and bootweb to slot C, then
repeat the RAM test with no key, `c`, `b`, `s`, `a`, and reset, covering
valid/invalid/seq combinations. Only after all RAM tests pass should the shim
be written to `mtd1`.