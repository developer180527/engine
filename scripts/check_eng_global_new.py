#!/usr/bin/env python3
"""libeng's global operator new and delete are its own (2026-12-02).

A shared library cannot replace operator new for the process: libc++ keeps the
system's. So the engine's routed operators (src/core/global_new.cpp), linked
into libeng, handed libc++ engine-heap memory that libc++ then freed with the
system's free. A Release libeng aborted at engine start inside std::string;
Debug happened not to cross. libeng defines every form itself, on the system
allocator (src/capi/eng_global_new.cpp).

This reads libeng's link map and fails if any form of operator new or delete
came from anywhere but that file, or if global_new.cpp was linked in at all.
It checks the link, not a run, so it fails in every build type, not only in
the one whose inlining happens to cross.

Run: python3 scripts/check_eng_global_new.py <libeng.map>
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

OWN = "eng_global_new.cpp.o"
ENGINE = "global_new.cpp.o"
# The Itanium manglings of the 20 replaceable forms (64-bit size_t): new,
# new[], delete and delete[], with nothrow, alignment and size as the standard
# lists them. Libraries' own tagged placement forms (bx, flecs, Recast) are not
# replaceable and not this check's business. A form's split-off cold part
# (".cold.N") counts as the form.
_NEW = ["m", "mRKSt9nothrow_t", "mSt11align_val_t", "mSt11align_val_tRKSt9nothrow_t"]
_DEL = ["Pv", "PvRKSt9nothrow_t", "Pvm", "PvSt11align_val_t",
        "PvmSt11align_val_t", "PvSt11align_val_tRKSt9nothrow_t"]
REPLACEABLE = {f"__Z{op}{sig}" for op in ("nw", "na") for sig in _NEW} | \
              {f"__Z{op}{sig}" for op in ("dl", "da") for sig in _DEL}


def replaceable(name: str) -> bool:
    return name.split(".cold.")[0] in REPLACEABLE


def main() -> int:
    text = Path(sys.argv[1]).read_text(errors="replace")
    objects: dict[str, str] = {}
    section = None
    defined: dict[str, tuple[int, int, str]] = {}   # name -> (address, size, object)
    for line in text.splitlines():
        if line.startswith("# Object files:"):
            section = "obj"; continue
        if line.startswith("# Sections:"):
            section = None; continue
        if line.startswith("# Symbols:"):
            section = "sym"; continue
        if line.startswith("#") or not line.strip():
            continue
        if section == "obj":
            m = re.match(r"\[\s*(\d+)\]\s+(.*)$", line)
            if m: objects[m.group(1)] = m.group(2)
        elif section == "sym":
            m = re.match(r"(0x[0-9A-Fa-f]+)\s+(0x[0-9A-Fa-f]+)\s+\[\s*(\d+)\]\s+(\S+)$", line)
            if m and replaceable(m.group(4)):
                defined[m.group(4)] = (int(m.group(1), 16), int(m.group(2), 16),
                                       objects.get(m.group(3), "?"))

    bad = 0
    pulled = [o for o in objects.values() if o.endswith("(" + ENGINE + ")") or o.endswith("/" + ENGINE)]
    if pulled:
        print(f"FAIL: the engine's global new is linked into libeng: {pulled}"); bad = 1
    if not defined:
        print("FAIL: no operator new or delete defined in libeng's map; is this a libeng link map?")
        return 1
    # The linker adds two kinds of entry of its own, both fine when they point
    # into libeng's code: a size-0 alias where identical functions were folded
    # (new[] is new), and a function's split-off cold part (name.cold.N).
    own_ranges = [(a, a + max(z, 1)) for a, z, o in defined.values() if o.endswith(OWN)]
    own_names = {n for n, (_, _, o) in defined.items() if o.endswith(OWN)}

    def is_own(name: str, addr: int, obj: str) -> bool:
        if obj.endswith(OWN):
            return True
        if obj != "linker synthesized":
            return False
        if ".cold." in name:
            return name.split(".cold.")[0] in own_names or any(lo <= addr < hi for lo, hi in own_ranges)
        return any(lo <= addr < hi for lo, hi in own_ranges)

    foreign = sorted(f"{n} <- {o}" for n, (a, _, o) in defined.items() if not is_own(n, a, o))
    if foreign:
        print(f"FAIL: {len(foreign)} form(s) of operator new/delete not from {OWN}:")
        for f in foreign: print(f"      {f}")
        bad = 1
    missing = sorted(REPLACEABLE - {n.split(".cold.")[0] for n in defined})
    if missing:
        print(f"FAIL: {len(missing)} replaceable form(s) not defined in libeng: {missing}"); bad = 1
    if not bad:
        print(f"ok    all {len(REPLACEABLE)} replaceable forms of operator new/delete in libeng are its own ({OWN})")
    return bad


if __name__ == "__main__":
    sys.exit(main())
