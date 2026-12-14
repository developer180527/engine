#!/usr/bin/env python3
"""The build uses no installed SDL3, only third_party/SDL (BUG-0113).

The engine builds SDL3 from its submodule. Before BUG-0113 a checkout without
that submodule, or a build of the time without SDL as its window, configured cleanly
against whatever SDL3 the machine had (brew's, here) and linked it, with no
warning. This reads the generated build.ninja, which names every library each
target links and every CMake file the configure read, and fails on any SDL3
file outside the source tree and the build tree.

Run: python3 scripts/check_no_system_sdl.py <source dir> <build dir>
Exit 0 clean, 1 an installed SDL3 is used, 77 not a Ninja build.
"""
from __future__ import annotations

import os
import re
import sys
from pathlib import Path

# A path to one of SDL3's own files: its libraries (libSDL3.0.dylib,
# libSDL3.a, SDL3.lib, SDL3-static.lib), its CMake package, its headers.
SDL_FILE = re.compile(r"(?:^|[/\\])(?:lib)?SDL3(?:[-.\w]*)(?:\.(?:dylib|so|a|lib|dll|cmake)[.\d]*)$"
                      r"|[/\\]cmake[/\\]SDL3[/\\]|[/\\]include[/\\]SDL3(?:[/\\]|$)")


def norm(p: str) -> str:
    return os.path.normcase(os.path.realpath(p))


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__.strip().splitlines()[-2], file=sys.stderr)
        return 1
    src, build = norm(sys.argv[1]), norm(sys.argv[2])
    ninja = Path(sys.argv[2]) / "build.ninja"
    if not ninja.is_file():
        print(f"SKIP {ninja} does not exist (not a Ninja build)")
        return 77
    # build.ninja escapes a colon as "$:" (C$:/... on Windows) and a space as
    # "$ ". Spaces stay split: no SDL3 path the engine meets has one.
    text = ninja.read_text(errors="replace").replace("$:", ":")
    outside: set[str] = set()
    for tok in re.split(r"[\s;\"']+", text):
        tok = tok.removeprefix("-I").rstrip(":|")
        if not os.path.isabs(tok) or not SDL_FILE.search(tok):
            continue
        p = norm(tok)
        if p.startswith(src + os.sep) or p.startswith(build + os.sep):
            continue
        outside.add(tok)
    if outside:
        print(f"FAIL  {len(outside)} SDL3 file(s) from outside the source and build trees:")
        for t in sorted(outside)[:10]:
            print(f"        {t}")
        print("      the engine builds only third_party/SDL (BUG-0113)")
        return 1
    print(f"ok    no installed SDL3 in {ninja}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
