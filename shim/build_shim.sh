#!/bin/sh
# Build the P3 bootweb chain-load shim for ZX279128S (ZTE Z500).
# It is linked at 0x47F00000, where SPL copies the mtd1 stage2 payload.
#
# Toolchain path can be overridden:
#   TC=/path/to/arm-openwrt-linux/bin sh shim/build_shim.sh
set -eu

ROOT=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-"$ROOT/build"}
mkdir -p "$OUT"

export STAGING_DIR=${STAGING_DIR:-/root/zwrt/staging_dir/target-arm_cortex-a9+neon-vfpv3_musl_eabi}

TC=${TC:-/root/zwrt/staging_dir/toolchain-arm_cortex-a9+neon-vfpv3_gcc-14.3.0_musl_eabi/bin}
CC=${CC:-"$TC/arm-openwrt-linux-gcc"}
OBJCOPY=${OBJCOPY:-"$TC/arm-openwrt-linux-objcopy"}
OBJDUMP=${OBJDUMP:-"$TC/arm-openwrt-linux-objdump"}
for t in "$CC" "$OBJCOPY" "$OBJDUMP"; do
    [ -x "$t" ] || { echo "missing tool: $t" >&2; exit 1; }
done

sed 's/@BASE@/0x47F00000/' "$ROOT/shim.ld.in" > "$OUT/shim_flash_bootweb.ld"

$CC -marm -march=armv7-a -mno-unaligned-access -mtune=cortex-a9 -mfloat-abi=soft \
    -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -nostdlib -Os \
    -Wall -Wextra \
    -T "$OUT/shim_flash_bootweb.ld" "$ROOT/shim_p3_bootweb.c" -lgcc \
    -o "$OUT/shim_flash_bootweb.elf"
$OBJCOPY -O binary "$OUT/shim_flash_bootweb.elf" "$OUT/shim_flash_bootweb.bin"

ls -l "$OUT/shim_flash_bootweb.bin"
sha256sum "$OUT/shim_flash_bootweb.bin"
$OBJDUMP -h "$OUT/shim_flash_bootweb.elf" | sed -n '1,16p'