"""Shared by the checks that a binary does NOT link some library.

nm runs to completion, then its output is matched here. Piping nm into
`grep -q` under pipefail is wrong: grep exits at the first match, nm dies of
SIGPIPE, the pipeline fails, and the check passes exactly when it should fail
(BUG-0009, BUG-0110).

A table with none of the engine's own symbols is a failure too. A stripped
binary lists almost nothing, so finding nothing in it proves nothing.
"""
from __future__ import annotations

import re
import subprocess
from pathlib import Path

# The engine's own C++ namespace. Every binary checked here links it.
WITNESS = re.compile(r"(?<!\d)6engine")


def symbol_names(binary: Path) -> tuple[list[str], str]:
    """(names, error): every symbol nm lists, or why they can't be trusted."""
    try:
        r = subprocess.run(["nm", str(binary)], capture_output=True, text=True,
                           errors="replace", check=False)
    except OSError as e:
        return [], f"could not run nm: {e}"
    if r.returncode != 0:
        return [], f"nm {binary} exited {r.returncode}: {r.stderr.strip()[:300]}"
    names = [ln.split()[-1] for ln in r.stdout.splitlines() if ln.split()]
    if not any(WITNESS.search(n) for n in names):
        return [], f"{binary}: none of the engine's own symbols in {len(names)} (stripped?)"
    return names, ""


def check(label: str, pattern: re.Pattern[str], bins: list[Path],
          expect_present: bool = False) -> int:
    """0 when every binary is as expected, else 1. Prints a line for each."""
    bad = 0
    for b in bins:
        names, err = symbol_names(b)
        if err:
            print(f"FAIL  {err}")
            bad = 1
            continue
        found = sorted({n for n in names if pattern.search(n)})
        ok = bool(found) == expect_present
        bad |= not ok
        eg = f", e.g. {', '.join(found[:5])}" if found else ""
        print(f"{'ok  ' if ok else 'FAIL'}  {b}: {len(found)} {label} symbol(s) in {len(names)}{eg}")
    return int(bad)
