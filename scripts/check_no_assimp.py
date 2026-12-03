#!/usr/bin/env python3
"""The shipping runtime links no Assimp (CI job shipping-runtime, BUG-0110).

An Assimp symbol is one that names the C++ namespace `Assimp` (Itanium mangling
writes it `6Assimp`: a length, then the name), or one of the C API's functions,
such as aiImportFile. Not "contains assimp in any case": the engine's own
imp::AssimpFrontend (`14AssimpFrontend`) and imp::assimp (`6assimp`) are ours.

Assimp links statically, so its symbols are DEFINED in the binary. The whole
table is read, not just `nm -u`.

scripts/check_no_cook_stack.py is a different, broader check: it looks for the
whole cook stack, the engine's own cookers included.

Run: python3 scripts/check_no_assimp.py [--expect-present] <binary>...
--expect-present inverts it: proof, on a tool that links Assimp, that the check
can see it. Exit 0 as expected; 1 not, or a binary is missing or unreadable.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

from symbol_absence import check

ASSIMP = re.compile(
    r"(?<!\d)6Assimp"
    r"|^_*ai(?:Import|Release|Get|Set|Apply|Attach|Detach|Enable|Create|Is|Copy"
    r"|Export|Free|Multiply|Transpose|Transform|Decompose|Identity|Matrix|Quaternion"
    r"|Vector|TextureTypeToString)")


def main() -> int:
    args = sys.argv[1:]
    present = "--expect-present" in args
    bins = [Path(a) for a in args if a != "--expect-present"]
    if not bins:
        print(__doc__)
        return 1
    missing = [b for b in bins if not b.is_file()]
    for b in missing:
        print(f"FAIL  {b} does not exist")
    rc = check("Assimp", ASSIMP, [b for b in bins if b not in missing], present)
    return 1 if missing else rc


if __name__ == "__main__":
    sys.exit(main())
