#!/bin/sh
# Build the P3 chain-load shim for ZX279128S (ZTE Z500).
#
# Variants:
#   flash          bootweb shim, linked 0x47F00000   -> shim_flash_bootweb.bin
#   ramtest        bootweb shim RAM test, 0x43000000 -> shim_ramtest.bin
#   uboot          A/B U-Boot selector shim, 0x47F00000 -> shim_flash_uboot.bin
#   uboot-ramtest  A/B U-Boot shim RAM test, 0x43000000 -> shim_ramtest_uboot.bin
#
# Shortcuts:
#   RAM_TEST=1 sh shim/build_shim.sh     # same as "ramtest"
#   SHIM_VARIANT=uboot sh shim/build_shim.sh
# Toolchain path can be overridden with TC=/path/to/bin.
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

VARIANT=${1:-${SHIM_VARIANT:-flash}}
if [ "${RAM_TEST:-0}" = "1" ] && [ "$VARIANT" = "flash" ]; then
    VARIANT=ramtest
fi

build_one() {
    NAME=$1
    SRC=$2
    BASE=$3
    EXTRA=$4

    sed "s/@BASE@/$BASE/" "$ROOT/shim.ld.in" > "$OUT/$NAME.ld"

    $CC -marm -march=armv7-a -mno-unaligned-access -mtune=cortex-a9 -mfloat-abi=soft \
        -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -nostdlib -Os \
        -Wall -Wextra $EXTRA \
        -T "$OUT/$NAME.ld" "$ROOT/$SRC" -lgcc \
        -o "$OUT/$NAME.elf"
    $OBJCOPY -O binary "$OUT/$NAME.elf" "$OUT/$NAME.bin"

    ls -l "$OUT/$NAME.bin"
    sha256sum "$OUT/$NAME.bin"
    $OBJDUMP -h "$OUT/$NAME.elf" | sed -n '1,16p'
}

case "$VARIANT" in
    flash)
        build_one shim_flash_bootweb shim_p3_bootweb.c 0x47F00000 ""
        ;;
    ram|ramtest)
        build_one shim_ramtest shim_p3_bootweb.c 0x43000000 "-DRAM_TEST"
        ;;
    uboot)
        build_one shim_flash_uboot shim_p3_uboot.c 0x47F00000 ""
        ;;
    uboot-ram|uboot-ramtest)
        build_one shim_ramtest_uboot shim_p3_uboot.c 0x43000000 "-DRAM_TEST"
        ;;
    *)
        echo "usage: $0 [flash|ramtest|uboot|uboot-ramtest] (or RAM_TEST=1 / SHIM_VARIANT=...)" >&2
        exit 2
        ;;
esac