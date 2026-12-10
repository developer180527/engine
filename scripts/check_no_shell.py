#!/usr/bin/env python3
"""No engine code builds a shell command line (the review of 1d8e52f).

A path pasted into `std::system` or `popen` is a command: double quotes stop
neither $(...) nor backticks on POSIX, and cmd.exe has rules of its own. Child
processes go through engine::os::spawnProcess / runProcess, which pass each
argument as it is. The few places a shell is the point are named below.

Run: python3 scripts/check_no_shell.py [root]
Exit 0 clean, 1 a shell call outside the allowed files.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

CALL = re.compile(r"(\bstd::system\s*\(|(?<![\w:])system\s*\(|\b_?popen\s*\()")
ALLOWED = {
    # The editor's terminal: the user's own typed command, run by their shell.
    "src/editor/panels/terminal/model.h",
    # Reveal in Finder/Explorer: the path single-quoted with ' escaped
    # (revealCommand, tested by asset_browser_model_test).
    "src/editor/panels/asset_browser/actions.h",
}


def main() -> int:
    root = Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent)
    bad = []
    for path in sorted((root / "src").rglob("*")):
        if path.suffix not in {".c", ".cc", ".cpp", ".h", ".hpp", ".mm", ".m"}:
            continue
        rel = path.relative_to(root).as_posix()
        if rel in ALLOWED:
            continue
        for n, line in enumerate(path.read_text(errors="replace").splitlines(), 1):
            code = line.split("//", 1)[0]
            if CALL.search(code):
                bad.append(f"{rel}:{n}: {line.strip()}")
    for b in bad:
        print("FAIL", b)
    if bad:
        print("check_no_shell: run children with engine::os::spawnProcess, one argument each")
        return 1
    print("check_no_shell: no shell command lines outside", len(ALLOWED), "allowed files")
    return 0


if __name__ == "__main__":
    sys.exit(main())
