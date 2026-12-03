#!/usr/bin/env python3
"""An SDL3 build links no GLFW (BUG-0009's proof, WO-102).

GLFW names everything it defines with a leading `glfw`: its API (glfwInit)
and its internals (_glfw, _glfwPlatformInit, ...); Mach-O adds one more
underscore. So a GLFW symbol is one whose name, after leading underscores,
starts with lowercase `glfw`. That is deliberately not "contains glfw in any
case": the engine's own input::usageFromGlfw and nameFromGlfw translate the
engine's Key values, which use GLFW's numbering, and are in every build.

It reads the whole symbol table, as shipping-runtime's Assimp check does: a
static library's symbols are DEFINED in the binary. nm runs to completion
before anything is matched. A CI step that piped nm into `grep -q` under
pipefail passed on macOS exactly when it should have failed (2026-12-02).

Run: python3 scripts/check_no_glfw.py <binary>...
Exit 0 clean, 1 GLFW found or nm failed, 77 when no binary exists.
"""
from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

GLFW = re.compile(r"^_*glfw")


def main() -> int:
    bins = [Path(a) for a in sys.argv[1:] if Path(a).is_file()]
    if not bins:
        print("SKIP none of the binaries exists:", " ".join(sys.argv[1:]))
        return 77
    bad = 0
    for b in bins:
        r = subprocess.run(["nm", str(b)], capture_output=True, text=True)
        if r.returncode != 0:
            print(f"FAIL  nm {b} exited {r.returncode}: {r.stderr.strip()[:300]}")
            bad = 1
            continue
        names = [ln.split()[-1] for ln in r.stdout.splitlines() if ln.split()]
        found = sorted({n for n in names if GLFW.match(n)})
        if found:
            print(f"FAIL  {b}: {len(found)} GLFW symbol(s), e.g. {', '.join(found[:5])}")
            bad = 1
        else:
            print(f"ok    {b}: no GLFW symbol in {len(names)}")
    return bad


if __name__ == "__main__":
    sys.exit(main())
