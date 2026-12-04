#!/usr/bin/env python3
"""Writes the named C examples of a guide to files: ```c <name> becomes
<out>/guide_<name>.c, so the build compiles what the page shows.

    extract_guide_code.py <guide.md> <out-dir> <name>..."""
import re
import sys
from pathlib import Path

guide, out, names = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3:]
blocks = dict(re.findall(r"^```c (\w+)\n(.*?)^```$", guide.read_text(encoding="utf-8"), re.M | re.S))
if sorted(blocks) != sorted(names):
    sys.exit(f"{guide}: has examples {sorted(blocks)}, the build expects {sorted(names)}")
out.mkdir(parents=True, exist_ok=True)
for n in names:
    (out / f"guide_{n}.c").write_text(blocks[n], encoding="utf-8")
