#!/usr/bin/env python3
"""Audit libogles2.a for a clib2 / soft-float dependency.

The SDK examples build with `-mcrt=clib2 -lm881`, while reVC uses
`-mcrt=nix20 -mhard-float -lm`. Linking against the wrong C runtime or the
soft-float math library is silent: it produces garbage floats or a link that
happens to resolve, not a diagnostic.

This is a cheap static check on the AmigaOS hunk archive (GNU nm cannot read
it). The client import library is expected to depend only on exec.library and
a handful of libc string routines:

    _SysBase  _strcmp  _OGLES2Base  _OGLES2Dispatch  _OGLES2CurrentContext

Any clib2 or libm/soft-float symbol is a Phase 0 stop: fix the link before
touching librw.
"""

import re
import sys

CLIB2_MARKERS = (
    b"__clib2",
    b"_clib2",
    b"CLIB2",
    b"clib2.library",
)

# Soft-float / clib2 math entry points. The import library is a client of
# ogles2.library and must not call any of these itself.
MATH_SYMBOLS = (
    "_sin", "_cos", "_tan", "_asin", "_acos", "_atan", "_atan2",
    "_sinh", "_cosh", "_tanh", "_exp", "_log", "_log10", "_pow",
    "_sqrt", "_floor", "_ceil", "_fmod", "_round", "_rint",
)

EXPECTED = {
    "_SysBase", "_strcmp", "_OGLES2Base", "_OGLES2Dispatch",
    "_OGLES2CurrentContext",
}


def printable_runs(data):
    run = bytearray()
    for byte in data:
        if 32 <= byte < 127:
            run.append(byte)
        else:
            if run:
                yield run.decode("ascii", "ignore")
                run.clear()
    if run:
        yield run.decode("ascii", "ignore")


def main(path):
    try:
        with open(path, "rb") as fh:
            data = fh.read()
    except OSError as exc:
        print("check_ogles2_import: ERROR: cannot read %s (%s)" % (path, exc))
        return 2

    runs = list(printable_runs(data))
    joined = "\n".join(runs)

    problems = []
    for marker in CLIB2_MARKERS:
        if marker in data:
            problems.append("clib2 marker %r present" % marker.decode("ascii"))
    for symbol in MATH_SYMBOLS:
        if re.search(r"(?<![A-Za-z0-9_])%s(?![A-Za-z0-9_])" % re.escape(symbol),
                     joined):
            problems.append("math symbol %s referenced" % symbol)

    externals = sorted({r for r in runs if re.fullmatch(r"_[A-Za-z][A-Za-z0-9_]*", r)})
    unexpected = [s for s in externals if s not in EXPECTED]

    print("check_ogles2_import: %s" % path)
    print("  underscore symbols: %d" % len(externals))
    if unexpected:
        print("  (other underscore symbols are local definitions/thunks)")

    if problems:
        print("check_ogles2_import: FAILED")
        for p in problems:
            print("  " + p)
        print("  The import library must link with -mcrt=nix20 -mhard-float -lm.")
        return 1

    print("check_ogles2_import: OK: no clib2 or soft-float math dependency")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print("usage: check_ogles2_import.py <libogles2.a>", file=sys.stderr)
        sys.exit(2)
    sys.exit(main(sys.argv[1]))
