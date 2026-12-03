#!/usr/bin/env python3
"""An SDL3 build links no GLFW (BUG-0009's proof, WO-102).

GLFW names everything it defines with a leading `glfw`: its API (glfwInit)
and its internals (_glfw, _glfwPlatformInit, ...); Mach-O adds one more
underscore. So a GLFW symbol is one whose name, after leading underscores,
starts with lowercase `glfw`. That is deliberately not "contains glfw in any
case": the engine's own input::usageFromGlfw and nameFromGlfw translate the
engine's Key values, which use GLFW's numbering, and are in every build.

It reads the whole symbol table, as shipping-runtime's Assimp check does: a
static library's symbols are DEFINED in the binary. How nm is run, and why it
is not piped into `grep -q`: scripts/symbol_absence.py.

Run: python3 scripts/check_no_glfw.py <binary>...
Exit 0 clean, 1 GLFW found or nm failed, 77 when no binary exists.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

from symbol_absence import check

GLFW = re.compile(r"^_*glfw")


def main() -> int:
    bins = [Path(a) for a in sys.argv[1:] if Path(a).is_file()]
    if not bins:
        print("SKIP none of the binaries exists:", " ".join(sys.argv[1:]))
        return 77
    return check("GLFW", GLFW, bins)


if __name__ == "__main__":
    sys.exit(main())
