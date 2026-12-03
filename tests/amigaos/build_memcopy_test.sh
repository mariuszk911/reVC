#!/bin/sh
# Cross-build memcopy_test (CopyMem / CPU cache / file-system consistency probe
# for the gta3.img RAM cache). Output: build/amigaos/memcopy_test
# Uses a native m68k-amigaos-gcc if present, else the Bebbo docker image.
set -e

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${OUT:-$ROOT/build/amigaos}
IMAGE=${IMAGE:-amigadev/m68k-amigaos-gcc:with-make}
FLAGS="-m68040 -mhard-float -mcrt=nix20 -O2 -Wall"

mkdir -p "$OUT"

if command -v m68k-amigaos-gcc >/dev/null 2>&1; then
	m68k-amigaos-gcc $FLAGS "$ROOT/tests/amigaos/memcopy_test.c" -o "$OUT/memcopy_test"
else
	docker run --rm -v "$ROOT":/src -w /src "$IMAGE" \
		m68k-amigaos-gcc $FLAGS tests/amigaos/memcopy_test.c -o build/amigaos/memcopy_test
	chmod a+rwx "$OUT/memcopy_test" 2>/dev/null || true
fi
echo "built $OUT/memcopy_test"
