#!/bin/sh
# Host-side unit tests. Optional args: sysupgrade .bin files to validate with
# the real-image parser test.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p build
gcc -DBW_HOST_TEST -O2 -Wall -Wextra -Werror -std=c11 -Iinclude \
    tests/host_tests.c src/crc32.c src/util.c src/zswc.c src/sysupgrade.c src/layout.c src/bw_backup.c \
    -o build/host_tests
if [ "$#" -eq 0 ]; then
    ./build/host_tests
else
    for f in "$@"; do
        ./build/host_tests "$f"
    done
fi