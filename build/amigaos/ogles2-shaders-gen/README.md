# ogles2 shader-record generator (`.v3ds`)

`gen_ogles2_shader_records.py` builds `v3ds_hash` and writes one
`<24 hex>.v3ds` record for every unique shader source in
`build/amigaos/ogles2-shaders-src/`.

A valid record (`v3ds 1\n`) tells ogles2 that the shader was compiled, so the
library does not start `v3dglslc` for it even when the compiler is installed in
`LIBS:`. The compiled `.v3dp`/`.v3dw` files alone do not suppress that start;
shipping the records next to them is what the ogles2 Examples now do.

`blake3.c`/`blake3.h` are the ogles2 repository's compact BLAKE3
implementation (CC0/Apache-2.0), used with `-DBLAKE3_HOST_TEST`.
