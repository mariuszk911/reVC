#!/usr/bin/env python3
"""Precompiled ogles2 shader set for the reVC ogles2 build.

ogles2.library looks for a linked program's binary as
PROGDIR:shaders/<hash>.v3dp (hash = first 24 hex digits of the BLAKE3 hash of
both sources) and, for each shader, a <hash>.v3ds record. Without them it
needs LIBS:v3dglslc; with neither, every link fails and the game draws a white
screen. The release therefore ships build/amigaos/ogles2-shaders/.

This script extracts the GLSL sources from librw's ogles2shader.cpp, computes
the names ogles2 expects, and:

  list                print program name, .v3dp and the two .v3ds names
  check [DIR]         fail if DIR (default ogles2-shaders/) misses any file or
                      holds files not used by the current sources
  collect SRC [DIR]   copy the expected files from SRC (for example a copy of
                      OGLES2Cache:) into DIR, replacing its contents

Any change to a shader's text, a space included, changes its hash: run the
game once on a machine with v3dglslc, then `collect` from OGLES2Cache:.
"""

import ast
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
SHADER_CPP = os.path.join(ROOT, "vendor", "librw", "src", "ogles2", "ogles2shader.cpp")
GEN = os.path.join(HERE, "ogles2-shaders-gen")
DEFAULT_DIR = os.path.join(HERE, "ogles2-shaders")

STAGE_VERTEX = 0
STAGE_FRAGMENT = 4


def parse_sources(path):
    text = open(path, encoding="utf-8").read()
    sources = {}
    for m in re.finditer(r"static const char \*(\w+)\s*=\s*((?:\s*\"(?:[^\"\\]|\\.)*\")+)\s*;", text):
        lits = re.findall(r"\"(?:[^\"\\]|\\.)*\"", m.group(2))
        sources[m.group(1)] = "".join(ast.literal_eval(l) for l in lits)
    progs = []
    for m in re.finditer(r"linkProgram\(\s*(PROG_\w+)\s*,\s*(\w+)\s*,\s*(\w+)\s*,\s*\"(\w+)\"\s*\)", text):
        _, vs, fs, name = m.groups()
        if vs not in sources or fs not in sources:
            sys.exit("ogles2_shaders: %s uses unknown source %s/%s" % (name, vs, fs))
        progs.append((name, sources[vs], sources[fs]))
    if not progs:
        sys.exit("ogles2_shaders: no linkProgram() calls found in " + path)
    return progs


def build_tools(tmp):
    cc = os.environ.get("HOSTCC", "cc")
    tools = {}
    for tool in ("program_hash", "v3ds_hash"):
        exe = os.path.join(tmp, tool)
        subprocess.check_call([cc, "-O2", "-DBLAKE3_HOST_TEST", "-I", GEN, "-o", exe,
                               os.path.join(GEN, tool + ".c"), os.path.join(GEN, "blake3.c")])
        tools[tool] = exe
    return tools


def run(args):
    return subprocess.check_output(args, text=True).strip()


def expected():
    """[(program name, v3dp file, vs v3ds file, fs v3ds file)]"""
    out = []
    with tempfile.TemporaryDirectory() as tmp:
        tools = build_tools(tmp)
        for name, vs, fs in parse_sources(SHADER_CPP):
            vp = os.path.join(tmp, name + ".vert")
            fp = os.path.join(tmp, name + ".frag")
            open(vp, "wb").write(vs.encode())
            open(fp, "wb").write(fs.encode())
            prog = run([tools["program_hash"], vp, fp])[:24]
            vrec = run([tools["v3ds_hash"], str(STAGE_VERTEX), vp])
            frec = run([tools["v3ds_hash"], str(STAGE_FRAGMENT), fp])
            out.append((name, prog + ".v3dp", vrec + ".v3ds", frec + ".v3ds"))
    return out


def wanted_files(exp):
    files = []
    for _, p, v, f in exp:
        for x in (p, v, f):
            if x not in files:
                files.append(x)
    return files


def main(argv):
    cmd = argv[1] if len(argv) > 1 else "list"
    exp = expected()
    if cmd == "list":
        for row in exp:
            print("%-16s %s %s %s" % row)
        return 0
    if cmd == "check":
        d = argv[2] if len(argv) > 2 else DEFAULT_DIR
        want = set(wanted_files(exp))
        have = set(os.listdir(d)) if os.path.isdir(d) else set()
        missing = sorted(want - have)
        extra = sorted(x for x in have - want if x.endswith((".v3dp", ".v3ds")))
        for name, p, v, f in exp:
            for x in (p, v, f):
                if x in missing:
                    print("missing %s (%s)" % (x, name), file=sys.stderr)
        for x in extra:
            print("stale   %s" % x, file=sys.stderr)
        if missing or extra:
            print("ogles2 shaders in %s do not match ogles2shader.cpp; run the game "
                  "with v3dglslc and `%s collect <OGLES2Cache copy>`" % (d, argv[0]),
                  file=sys.stderr)
            return 1
        print("ogles2 shaders OK: %d files for %d programs" % (len(want), len(exp)))
        return 0
    if cmd == "collect":
        if len(argv) < 3:
            sys.exit("usage: %s collect SRC [DIR]" % argv[0])
        src = argv[2]
        d = argv[3] if len(argv) > 3 else DEFAULT_DIR
        files = wanted_files(exp)
        missing = [x for x in files if not os.path.isfile(os.path.join(src, x))]
        if missing:
            sys.exit("not in %s: %s" % (src, " ".join(missing)))
        if os.path.isdir(d):
            for x in os.listdir(d):
                if x.endswith((".v3dp", ".v3ds")):
                    os.remove(os.path.join(d, x))
        os.makedirs(d, exist_ok=True)
        for x in files:
            shutil.copy2(os.path.join(src, x), os.path.join(d, x))
        print("collected %d files into %s" % (len(files), d))
        return 0
    sys.exit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
