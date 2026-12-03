# ogles2 shader hash tools

`program_hash.c` and `v3ds_hash.c` compute the names ogles2.library gives a
linked program's binary (`<24 hex>.v3dp`) and a shader's record
(`<24 hex>.v3ds`). `../ogles2_shaders.py` builds them with the host compiler
to list, check and collect the precompiled set in `../ogles2-shaders/`, which
the release ships as `shaders/` beside `reVC-ogles2`.

A valid record (`v3ds 1\n`) tells ogles2 that the shader was compiled, so the
library does not start `v3dglslc` for it even when the compiler is installed in
`LIBS:`. The compiled `.v3dp` files alone do not suppress that start; shipping
the records next to them is what the ogles2 Examples do.

After changing any shader text in `vendor/librw/src/ogles2/ogles2shader.cpp`:
run `reVC-ogles2` once on a machine with `LIBS:v3dglslc`, copy the new files
from `OGLES2Cache:`, then `python3 build/amigaos/ogles2_shaders.py collect
<copy>`. CI fails (`ogles2_shaders.py check`) until the set matches.

`blake3.c`/`blake3.h` are the ogles2 repository's compact BLAKE3
implementation (CC0/Apache-2.0), used with `-DBLAKE3_HOST_TEST`.
