# ogles2 import library source (`libogles2.a`)

The SDK ships a prebuilt `SDK/lib/libogles2.a`. Its extended hunk records are
not readable by the GNU ld 2.35 in `amigadev/m68k-amigaos-gcc:latest`, which
is the toolchain used for both reVC binaries. Rebuilding the same MIT client
sources with that toolchain produces an ordinary archive the old linker can
read, so the build needs only the one image.

- Upstream: `https://github.com/ladislawv/ogles2`
- Commit: `7f3b26d093c434cc663c729348a6899459eb8a96`
- Files: `client/agl.c`, `client/ogles2_open.c`, `client/lvo.s`, and the
  generated `client/agl_gen.c` / `client/procaddr.c` from `gen/gen_ogles2.py`
- Built by `build/amigaos/build-ogles2-import.sh` with the same GCC/libnix as
  the game, against `sdks/ogles2/SDK/include`
- Licence: MIT (see `LICENSE`)

This does not modify ogles2.library or the client behaviour: it is the same
client source the SDK archive was built from. Regenerate the two `gen/client`
files when the SDK/dispatch table changes.
