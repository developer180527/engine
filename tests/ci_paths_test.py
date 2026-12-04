#!/usr/bin/env python3
"""Which pushes run CI's build (ci.yml `on: push: paths`), evaluated as GitHub
does: each pattern in turn, the last that matches decides, `!` excludes.

A push that changes only docs/START.md must build: the build compiles the
guide's C and the tests follow its kit steps. It used to be skipped with the
rest of docs/ until the nightly run (BUG-0172). Other docs still skip."""
import re
import sys
from pathlib import Path

CI = Path(__file__).resolve().parent.parent / ".github" / "workflows" / "ci.yml"


def patterns(text: str, event: str) -> list[str]:
    """The `paths:` list under `on: <event>:`; no YAML library is needed for it."""
    m = re.search(rf"^  {event}:\n((?:    .*\n)+)", text, re.M)
    if not m:
        sys.exit(f"ci.yml: no `on: {event}:` block")
    p = re.search(r"^    paths:\n((?:      - .*\n)+)", m.group(1), re.M)
    if not p:
        sys.exit(f"ci.yml: `on: {event}:` has no `paths:` list")
    return [l.split("- ", 1)[1].strip().strip("'\"") for l in p.group(1).splitlines()]


def glob(p: str) -> re.Pattern:
    out, i = "", 0
    while i < len(p):
        if p.startswith("**", i):
            out += ".*"; i += 2
        elif p[i] == "*":
            out += "[^/]*"; i += 1
        else:
            out += re.escape(p[i]); i += 1
    return re.compile(out + r"\Z")


def runs(pats: list[str], changed: list[str]) -> bool:
    def one(path: str) -> bool:
        hit = False
        for pat in pats:
            neg = pat.startswith("!")
            if glob(pat[1:] if neg else pat).match(path):
                hit = not neg
        return hit
    return any(one(f) for f in changed)


text = CI.read_text(encoding="utf-8")
bad = 0
for event in ("push", "pull_request"):
    pats = patterns(text, event)
    for changed, want in ((["docs/START.md"], True), (["src/capi/eng_world.cpp"], True),
                          (["docs/guides/scripting.md"], False), (["README.md"], False),
                          (["docs/guides/scripting.md", "tests/CMakeLists.txt"], True)):
        got = runs(pats, changed)
        ok = got == want
        bad += not ok
        print(f"{'ok  ' if ok else 'FAIL'}  {event}: {changed} {'builds' if got else 'is skipped'}")
print("PASSED" if not bad else f"FAILED ({bad})")
sys.exit(1 if bad else 0)
