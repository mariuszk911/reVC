#!/bin/sh
# Rebuild SDK/lib/libogles2.a with the same toolchain as the game.
#
# Why: the SDK archive uses extended hunk records that the GNU ld 2.35 in
# amigadev/m68k-amigaos-gcc:latest cannot read ("unexpected type 33 in
# hunk_ext1"). The client source is MIT and lives in build/amigaos/ogles2-client;
# compiling it with the old image's GCC/libnix produces a plain archive, so
# both reVC binaries build with only that image.
#
# Usage: build-ogles2-import.sh [output-dir]
# Env: OGLES2_SDK, OGLES2_CLIENT_SRC, IMAGE, DOCKER
set -e

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SDK=${OGLES2_SDK:-$ROOT/sdks/ogles2/SDK}
SRC=${OGLES2_CLIENT_SRC:-$ROOT/build/amigaos/ogles2-client}
OUT=${1:-$ROOT/build/amigaos/ogles2-client-build}
IMAGE=${IMAGE:-amigadev/m68k-amigaos-gcc:latest}

if [ ! -f "$SDK/include/proto/ogles2.h" ]; then
	echo "error: ogles2 SDK headers not found at $SDK/include" >&2
	exit 1
fi
for f in agl.c ogles2_open.c agl_gen.c procaddr.c lvo.s; do
	if [ ! -f "$SRC/$f" ]; then
		echo "error: missing client source $SRC/$f" >&2
		exit 1
	fi
done

DOCKER=${DOCKER:-}
if [ -z "$DOCKER" ]; then
	if command -v docker >/dev/null 2>&1; then
		DOCKER=docker
	elif command -v flatpak-spawn >/dev/null 2>&1 && \
	     flatpak-spawn --host docker --version >/dev/null 2>&1; then
		DOCKER="flatpak-spawn --host docker"
	fi
fi

CFLAGS="-O2 -m68040 -mhard-float -mcrt=nix20 -fno-builtin -I$SDK/include"

if command -v m68k-amigaos-gcc >/dev/null 2>&1; then
	mkdir -p "$OUT"
	rm -f "$OUT"/*.o "$OUT/libogles2.a"
	for f in agl ogles2_open agl_gen procaddr; do
		m68k-amigaos-gcc $CFLAGS -c "$SRC/$f.c" -o "$OUT/$f.o"
	done
	m68k-amigaos-gcc -m68040 -mhard-float -c "$SRC/lvo.s" -o "$OUT/lvo.o"
	m68k-amigaos-ar rcs "$OUT/libogles2.a" "$OUT"/*.o
else
	if [ -z "$DOCKER" ]; then
		echo "error: m68k-amigaos-gcc not in PATH and docker is unavailable" >&2
		exit 1
	fi
	mkdir -p "$OUT"
	case "$SDK" in "$ROOT"/*) SDK_REL=${SDK#"$ROOT"/} ;; *)
		echo "error: OGLES2_SDK must be under $ROOT for the docker build" >&2
		exit 1 ;; esac
	case "$SRC" in "$ROOT"/*) SRC_REL=${SRC#"$ROOT"/} ;; *)
		echo "error: OGLES2_CLIENT_SRC must be under $ROOT" >&2
		exit 1 ;; esac
	case "$OUT" in "$ROOT"/*) OUT_REL=${OUT#"$ROOT"/} ;; *)
		echo "error: output must be under $ROOT for the docker build" >&2
		exit 1 ;; esac
	# shellcheck disable=SC2086
	$DOCKER run --rm -v "$ROOT:/src" -w /src "$IMAGE" sh -c "
		set -e
		mkdir -p '$OUT_REL'
		rm -f '$OUT_REL'/*.o '$OUT_REL/libogles2.a'
		for f in agl ogles2_open agl_gen procaddr; do
			m68k-amigaos-gcc -O2 -m68040 -mhard-float -mcrt=nix20 -fno-builtin \
				-I$SDK_REL/include -c $SRC_REL/\$f.c -o '$OUT_REL'/\$f.o
		done
		m68k-amigaos-gcc -m68040 -mhard-float -c $SRC_REL/lvo.s -o '$OUT_REL'/lvo.o
		m68k-amigaos-ar rcs '$OUT_REL'/libogles2.a '$OUT_REL'/*.o
	"
fi

ls -l "$OUT/libogles2.a"
