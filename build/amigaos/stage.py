#!/usr/bin/env python3
"""Assemble the AmigaOS test overlay for a render platform.

The output directory (`reVc_minigl` or `reVc_ogles2`) is an overlay for a GTA
Vice City (PC, v1.0) installation: the `reVC-<render>` binary, its `.db` symbol
sidecar, its `.info` Workbench icon (copied from `build/amigaos/reVC.info`), and
the `gamefiles/` data overrides reVC ships. The graphics library (`minigl.library`
or `ogles2.library`) is required at runtime in `LIBS:` and is not staged. See
FILES.txt and INSTALL.txt in the output directory.

Used by build.py (default) and by `make stage` in build/amigaos/Makefile.
"""

import argparse
import os
import shutil

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))

# Files a full GTA Vice City PC installation must provide. Not shipped here.
# Derived from the actual loads: models/GTA3.IMG + anim/PED.IFP (CdStream/
# LoadAnimFile) and data/gta_vc.dat + data/default.dat (CFileLoader::LoadLevel).
REQUIRED_GAME_FILES = [
    "models/GTA3.IMG         (all models/textures)",
    "models/                 (any other loose .txd/.dff/.img)",
    "data/                   (gta_vc.dat, default.dat + referenced .ide/.ipl/.zon/.cfg/.col)",
    "anim/                   (IFP animations, e.g. PED.IFP)",
    "TEXT/<language>.gxt     (american.gxt and the other languages are provided by this overlay)",
    "txd/                    (LOADSC*.TXD + SPLASH*.TXD for the loading screens)",
    "audio/                  (sfx.RAW + sfx.SDT for AHI sound effects)",
]
REQUIRED_GAME_NOTE = (
    "A complete GTA Vice City (PC, v1.0) installation is required. The game "
    "refuses to start unless data/gta_vc.dat and models/gta3.img exist. "
    "movies/ is optional (intro movies need mpegv.library, see step 2c). audio/ (sfx.RAW + sfx.SDT) is used by "
    "the AHI SFX backend, which is on by default (opt out with REVC_AHI=0); "
    "without it the game runs with silent sound effects. models/TXD.IMG is not "
    "used on AmigaOS (USE_TXD_CDIMAGE is disabled); model textures are streamed "
    "from models/gta3.img. The loose txd/ directory is still required for the "
    "loading-screen textures (LOADSC*.TXD + SPLASH*.TXD).")


def _copy(outdir, src, rel, staged):
    if not os.path.isfile(src):
        return False
    dst = os.path.join(outdir, rel)
    dstdir = os.path.dirname(dst)
    if dstdir:
        os.makedirs(dstdir, exist_ok=True)
    shutil.copy2(src, dst)
    staged.append(rel)
    return True


def stage(render, outdir, binpath, bin_db, gamefiles,
          pistorm3d=None, quiet=False):
    """Stage the overlay. `outdir` is NOT wiped (a tester may keep game data).

    `pistorm3d` is accepted for build-driver compatibility; the MiniGL runtime
    library is required at runtime but is not staged (the user installs it).
    """
    os.makedirs(outdir, exist_ok=True)
    staged = []

    exe_name = "reVC-%s" % render
    exe_db = exe_name + ".db"
    exe_info = exe_name + ".info"

    # 1) game binary (stripped), symbol copy, and shared Workbench icon
    _copy(outdir, binpath, exe_name, staged)
    _copy(outdir, bin_db, exe_db, staged)
    _copy(outdir, os.path.join(HERE, "reVC.info"), exe_info, staged)

    # The MiniGL runtime is a system requirement in LIBS:, not part of this
    # overlay. Remove a stale copy left by older stage runs.
    stale_lib = os.path.join(outdir, "minigl.library")
    if os.path.isfile(stale_lib):
        os.remove(stale_lib)

    # 2) the gamefiles/ overlay reVC ships (updated TXDs, GXT, neo tables, ...)
    if os.path.isdir(gamefiles):
        for root, _dirs, files in os.walk(gamefiles):
            for name in sorted(files):
                src = os.path.join(root, name)
                _copy(outdir, src, os.path.relpath(src, gamefiles), staged)
    elif not quiet:
        print("WARNING: gamefiles directory not found: %s" % gamefiles)

    # 2b) precompiled ogles2 shaders (if any)
    if render == "ogles2":
        shaders_dir = os.path.join(HERE, "ogles2-shaders")
        if os.path.isdir(shaders_dir):
            for name in sorted(os.listdir(shaders_dir)):
                if name.endswith((".v3dp", ".v3dw", ".v3da", ".v3ds")):
                    _copy(outdir, os.path.join(shaders_dir, name),
                          os.path.join("shaders", name), staged)

    # 3) FILES.txt - machine-readable file list + required originals
    lines = ["reVC AmigaOS 68k test overlay",
             "render platform : %s" % render,
             "staged files    : %d" % len(staged),
             "",
             "STAGED FILES (copy these over your GTA VC directory):"]
    for rel in staged:
        size = os.path.getsize(os.path.join(outdir, rel))
        lines.append("  %-42s %9d bytes" % (rel, size))
    lines += ["",
              "RUNTIME REQUIREMENTS:"]
    req_lib = ("ogles2.library 1.3+ in LIBS: (required, not included)"
               if render == "ogles2" else
               "minigl.library 29.x in LIBS: (required, not included)")
    for r in [
        req_lib,
        "a PiStorm/Emu68 RTG graphics setup",
    ]:
        lines.append("  " + r)
    lines += ["",
              "REQUIRED FROM THE ORIGINAL GAME (not shipped):"]
    for req in REQUIRED_GAME_FILES:
        lines.append("  " + req)
    lines += ["", REQUIRED_GAME_NOTE, ""]
    with open(os.path.join(outdir, "FILES.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")

    # 4) INSTALL.txt - human instructions
    if render == "ogles2":
        lib_note = ("This is the ogles2 (GLES2) build. ogles2.library 1.3+ is "
                    "required but NOT included; install it in LIBS:.")
    else:
        lib_note = ("This is the MiniGL build. minigl.library 29.x is required "
                    "but NOT included; install it in LIBS: (or a directory "
                    "already on the LIBS: search path).")
    install = "\n".join([
        "reVC - GTA Vice City for AmigaOS 68k (%s)" % render,
        "=" * 60,
        "",
        "This directory is an OVERLAY for a GTA Vice City (PC, v1.0) install.",
        "It is not a standalone game.",
        "",
        "1. Copy the original GTA Vice City PC files into this directory (or copy",
        "   this directory over your GTA VC installation):",
        "     models/   data/   TEXT/   anim/   txd/   audio/   (the whole game)",
        "   The game must find data/gta_vc.dat and models/gta3.img.",
        "   txd/ is required for the loading screens (txd/LOADSC*.TXD and",
        "   txd/SPLASH*.TXD); without it the splash lookup falls back to the",
        "   game root and fails.",
        "   audio/ (sfx.RAW + sfx.SDT) is needed for sound effects; without it",
        "   the game runs with silent SFX.",
        "",
        "2. " + lib_note,
        "   LIBS: can be a real drawer or an assign; WinUAE/Amiberry: use the",
        "   emulated Libs: path.",
        "",
        "2b. OPTIONAL streamed audio (in-car radio, ambience, cutscene music,",
        "    police/mission speech): install mpega.library as LIBS:mpega.library",
        "    (Aminet util/libs/mpega_library.lha, use the 040 or 040FPU build).",
        "    Without it the streams stay silent; SFX are unaffected.",
        "    Set REVC_AHI_MUSIC=0 to disable streams explicitly.",
        "",
        "2c. OPTIONAL intro movies: install mpegv.library 2+ as",
        "    LIBS:mpegv.library and keep the game's movies/ directory",
        "    (Logo.mpg, GTAtitles.mpg). Sound also needs mpega.library.",
        "    Enter, Space, Esc, left mouse or pad Start/A skips a movie.",
        "",
        "3. From the game directory on the Amiga, run:",
        "     %s" % exe_name,
        "   (Run from Shell so early startup errors are visible, or launch",
        "    via its Workbench icon %s.)" % exe_info,
        "",
        "4. Output: reVC.log (next to the game); savegames/settings in the",
        "   userfiles/ directory created next to the game.",
        "",
        "Contents of this overlay:",
        "  %-14s - the game executable (stripped)" % exe_name,
        "  %-14s - same executable with symbols (crash/remote debugging)" % exe_db,
        "  %-14s - Workbench icon" % exe_info,
        "  models/ neo/ TEXT/ data/ - updated/extra game data (TXDs, GXT, tables)",
        "  gamecontrollerdb.txt     - controller mappings (glfw builds)",
        "  FILES.txt      - file list + required originals",
        "",
        "See FILES.txt for the complete list and the required original files.",
        "",
    ])
    with open(os.path.join(outdir, "INSTALL.txt"), "w") as f:
        f.write(install)

    return staged


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--render", choices=("minigl", "ogles2"), default="minigl")
    ap.add_argument("--outdir", required=True)
    ap.add_argument("--bin", required=True, dest="binpath")
    ap.add_argument("--bin-db", default="")
    ap.add_argument("--gamefiles", default=os.path.join(ROOT, "gamefiles"))
    ap.add_argument("--pistorm3d", default=os.path.join(
        ROOT, "PiStorm3D", "SDK"))
    args = ap.parse_args()

    staged = stage(args.render, args.outdir, args.binpath,
                   args.bin_db or (args.binpath + ".db"), args.gamefiles,
                   pistorm3d=args.pistorm3d)
    print("staged %d file(s) into %s" % (len(staged), args.outdir))


if __name__ == "__main__":
    main()
