# reVC — AmigaOS 68k fork

This is a fork of [reVC](https://github.com/mrxenginner/reVC), the
reverse-engineered Grand Theft Auto: Vice City source, with a port to classic
AmigaOS on 68k.

The port targets 68040/68060 systems with an FPU, using PiStorm/Emu68, an RTG
display, and either **MiniGL** (`minigl.library`) or **OpenGL ES 2** (`ogles2.library`).
It adds an AmigaOS platform layer, AHI audio with optional `mpega.library` streamed
music, asynchronous asset loading, CPU vertex lighting and MatFX vehicle
reflections (plus GPU skinning/MatFX on `ogles2`), windowed desktop mode,
boot/loading splash screens, profiling and streaming diagnostics, and a
host/target test harness.

The port is still in progress. The upstream reVC README remains in
[`README.upstream.md`](README.upstream.md); fork-specific runtime and build options are in
[`FUN_WITH_FLAGS.md`](FUN_WITH_FLAGS.md).

## Requirements

### To run

- A complete **GTA Vice City PC v1.0** installation. Game assets are not
  included; you must own the game.
- A classic AmigaOS 68k system or emulator with a 68040/68060 CPU and FPU,
  PiStorm/Emu68, and an RTG display.
- `minigl.library` 29.x in `LIBS:` (for `reVC-minigl`) or `ogles2.library` 1.3+
  in `LIBS:` (for `reVC-ogles2`).
- An AHI device for audio. `mpega.library` is optional and enables streamed
  audio such as radio, ambience and cutscene music.
- Optional: `mpegv.library` 2+ plays the intro movies (`movies/Logo.mpg`,
  `movies/GTAtitles.mpg`); their sound also needs `mpega.library`. Neither
  library is shipped with the game.
  Without them the movies are simply skipped; the rest of the game is unaffected.
- The game must be started from its own directory.

### To build

- A Linux or other POSIX build host with Python 3.
- Either the Bebbo `m68k-amigaos-gcc` toolchain in `PATH`, or Docker.
- For `minigl`: the PiStorm3D MiniGL SDK, containing:
  - `lib/libminigl.a`
  - `minigl-shared-library/include/`
  - a sibling `bin/minigl.library`
- For `ogles2`: the `ogles2.library` SDK headers under `sdks/ogles2/SDK/include/`
  and the generated `libogles2.a` import library (`build/amigaos/build-ogles2-import.sh`).
- The `vendor/librw` submodule. A source snapshot should already include it;
  in a Git checkout run `git submodule update --init --recursive`.

## Building

If you are building from a Git checkout, initialize the submodules from the
repository root:

```sh
git submodule update --init --recursive
```

### 1. Point the build at the PiStorm3D SDK

```sh
export PISTORM3D="$PWD/sdks/PiStorm3D/SDK"   # adjust to your SDK location
```

The build scripts also auto-detect `PiStorm3D/SDK` and `sdks/PiStorm3D/SDK`.
For a Docker build, keep the SDK inside this repository so it can be mounted
into the container.

### 2. Build with Docker or natively

Using `build/amigaos/build.sh` (auto-detects native `m68k-amigaos-gcc` or Docker):

```sh
./build/amigaos/build.sh                    # builds minigl (default)
./build/amigaos/build.sh --render ogles2    # builds ogles2 (GLES2)
./build/amigaos/build.sh --render all       # builds both minigl and ogles2
```

Or invoke the make-less Python driver directly inside the toolchain container:

```sh
docker run --rm -v "$PWD":/src -w /src amigadev/m68k-amigaos-gcc:latest \
  python3 build/amigaos/build.py --render all -j8
```

Useful build commands:

```sh
./build/amigaos/build.sh --info             # show the resolved configuration
./build/amigaos/build.sh --clean            # rebuild from scratch
./build/amigaos/build.sh --full-profiler    # include detailed per-span profiler
./build/amigaos/build.sh --help             # all options
```

Lean profiler mode (`REVC_FP_LEAN`) is enabled by default (`--full-profiler` or
`FP_LEAN=0` opts out). The default CPU/FPU target is `68040`/`68881` with
hard-float. Other common knobs include `CPU`, `FPU`, `OPT`, `STACK`, `GAMEFILES`,
`OUTDIR` and `IMAGE`.

### Build outputs

- `build/amigaos/reVC-minigl` / `build/amigaos/reVC-ogles2` — stripped executables
- `build/amigaos/reVC-minigl.db` / `build/amigaos/reVC-ogles2.db` — executables with symbols for debugging
- `build/amigaos/reVC-minigl.map` / `build/amigaos/reVC-ogles2.map` — linker maps
- `build/amigaos/reVc_minigl/` / `build/amigaos/reVc_ogles2/` — install overlays (each includes the executable, `.db`, shared `reVC.info` icon as `reVC-<render>.info`, and `gamefiles/`)

## Running

1. Copy the contents of `build/amigaos/reVc_minigl/` and/or `build/amigaos/reVc_ogles2/`
   over your GTA Vice City PC v1.0 installation. Both executables share the same
   Workbench icon (`reVC-minigl.info` / `reVC-ogles2.info`).
2. Copy `minigl.library` (for `reVC-minigl`) and/or `ogles2.library` (for
   `reVC-ogles2`) to `LIBS:`. If you want streamed audio, also copy
   `mpega.library` to `LIBS:`; for the intro movies, `mpegv.library` too.
3. From a Shell (or via the Workbench icon), `CD` to the game directory and run:

```amigados
reVC-minigl
; or:
reVC-ogles2
```

`reVC-<render>.db` is the same executable with symbols, useful for crash reports
and debugging. The game writes `reVC.log` and creates its settings/saves in the
game directory.

Windowed mode is configured in `reVC.ini`:

```ini
[VideoMode]
Windowed=1
Width=640
Height=480
```

## Notes

- `REVC_AHI` is enabled by default. Set `REVC_AHI=0` for silent mode.
- `REVC_DIRECT` is experimental and requires `minigl.library` 30.x with the
  VideoCore.card 2.0 backend. Leave it off with 29.x libraries.
- This port is draw-heavy: reducing draw distance and car/pedestrian density
  usually gains more frame rate than lowering the resolution.
- Leave profiling, streaming and serial diagnostics off for normal play.

See [`FUN_WITH_FLAGS.md`](FUN_WITH_FLAGS.md) for all runtime and build options.

## Tests

The host-side test suite runs without an emulator:

```sh
tests/amigaos/run_tests.sh host
```

Target tests require an AmigaOS environment with the test drawer mounted.

## License and credits

This fork keeps the upstream reVC licence: MIT with a Proof-of-Usage condition.
See [`LICENSE.md`](LICENSE.md) and [`PROOF_OF_USAGE.md`](PROOF_OF_USAGE.md).

Grand Theft Auto: Vice City and its assets are the property of their respective
owners. No game assets are included in this repository.
