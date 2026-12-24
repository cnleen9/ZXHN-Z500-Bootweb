#!/bin/sh
# Build bootweb v2 for ZX279128S inside WSL / Linux.
# Run from anywhere:
#   sh bootweb-v2/tools/build_wsl.sh
#
# Toolchain path can be overridden by environment variables:
#   TC=/path/to/arm-openwrt-linux/bin sh bootweb-v2/tools/build_wsl.sh
set -eu

export STAGING_DIR=${STAGING_DIR:-/root/zwrt/staging_dir/target-arm_cortex-a9+neon-vfpv3_musl_eabi}

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${OUT:-"$ROOT/build"}
OBJ="$OUT/obj"
rm -rf "$OBJ"
mkdir -p "$OUT" "$OBJ"

TC=${TC:-/root/zwrt/staging_dir/toolchain-arm_cortex-a9+neon-vfpv3_gcc-14.3.0_musl_eabi/bin}
CC=${CC:-"$TC/arm-openwrt-linux-gcc"}
OBJCOPY=${OBJCOPY:-"$TC/arm-openwrt-linux-objcopy"}
OBJDUMP=${OBJDUMP:-"$TC/arm-openwrt-linux-objdump"}
for t in "$CC" "$OBJCOPY" "$OBJDUMP"; do
    [ -x "$t" ] || { echo "missing tool: $t" >&2; exit 1; }
done

CFLAGS="-marm -march=armv7-a -mno-unaligned-access -mtune=cortex-a9 -mfloat-abi=soft \
 -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-common \
 -fno-tree-loop-distribute-patterns -fno-asynchronous-unwind-tables -nostdlib -O2 \
 -Wall -Wextra -Werror -std=c11 \
 -I$ROOT/include -I$ROOT/third_party/lwip/src/include"

SRC="$ROOT/src/start.c $ROOT/src/main.c $ROOT/src/console.c $ROOT/src/util.c \
 $ROOT/src/crc32.c $ROOT/src/spifc_zx.c $ROOT/src/nand_w25n01gv.c \
 $ROOT/src/zswc.c $ROOT/src/sysupgrade.c $ROOT/src/layout.c \
 $ROOT/src/bw_backup.c $ROOT/src/bw_flash.c $ROOT/src/bw_meta.c \
 $ROOT/src/time_zx.c $ROOT/src/mdio_zx.c $ROOT/src/bw_eth.c $ROOT/src/bw_net.c \
 $ROOT/src/bw_led.c"

LWIP="$ROOT/third_party/lwip/src"
LSRC="$LWIP/core/init.c $LWIP/core/def.c $LWIP/core/mem.c $LWIP/core/memp.c \
 $LWIP/core/pbuf.c $LWIP/core/sys.c $LWIP/core/tcp.c $LWIP/core/tcp_in.c \
 $LWIP/core/tcp_out.c $LWIP/core/timeouts.c $LWIP/core/inet_chksum.c \
 $LWIP/core/udp.c $LWIP/core/ip.c $LWIP/core/netif.c $LWIP/core/stats.c \
 $LWIP/core/ipv4/ip4.c $LWIP/core/ipv4/ip4_addr.c $LWIP/core/ipv4/ip4_frag.c \
 $LWIP/core/ipv4/dhcp.c $LWIP/core/ipv4/icmp.c \
 $LWIP/core/ipv4/etharp.c $LWIP/netif/ethernet.c"

echo "== build web ui =="
python3 "$ROOT/tools/build_ui.py"

echo "== compile bootweb =="
for s in $SRC; do
    o="$OBJ/bw_$(basename "$s" .c).o"
    $CC $CFLAGS -c "$s" -o "$o"
done

echo "== compile lwip =="
for s in $LSRC; do
    o="$OBJ/lwip_$(basename "$s" .c).o"
    $CC $CFLAGS -w -c "$s" -o "$o"
done

echo "== link =="
$CC $CFLAGS "$OBJ"/*.o -T "$ROOT/src/zx279128s.ld" -lgcc \
    -Wl,-e,bootweb_standalone -Wl,--build-id=none -Wl,--no-warn-rwx-segments \
    -o "$OUT/bootweb-v2.elf"

echo "== sections =="
$OBJDUMP -h "$OUT/bootweb-v2.elf" | sed -n '1,18p'

echo "== objcopy =="
$OBJCOPY -O binary "$OUT/bootweb-v2.elf" "$OUT/bootweb-v2-dev.bin"
python3 "$ROOT/tools/mk_zswc.py" "$OUT/bootweb-v2-dev.bin" \
    "$OUT/bootweb-v2-slotc.bin" "v2-stage-c"

echo "== size / hash =="
ls -l "$OUT/bootweb-v2-dev.bin" "$OUT/bootweb-v2-slotc.bin"
sha256sum "$OUT/bootweb-v2-dev.bin" "$OUT/bootweb-v2-slotc.bin"
size=$(stat -c %s "$OUT/bootweb-v2-dev.bin")
[ "$size" -le 129024 ] || { echo "payload too large: $size (max 129024)" >&2; exit 1; }
echo "BUILD_OK"