#!/usr/bin/env python3
"""doc_size_limit_test — engine_doctor's size limit counts pages in or out of git.

BUG-0156: the limit looped over `TRACKED_DOCS or ()`, and
TRACKED_DOCS is None outside a git checkout, so an exported tree counted no
pages at all and every page passed however long it was.
"""
import importlib.util
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("engine_doctor", HERE.parent / "scripts" / "engine_doctor.py")
doctor = importlib.util.module_from_spec(spec)
spec.loader.exec_module(doctor)

failures = []


def check(ok, what):
    print(("  ok    " if ok else "  FAIL  ") + what)
    if not ok:
        failures.append(what)


with tempfile.TemporaryDirectory() as td:
    root = Path(td)
    (root / "docs").mkdir()
    (root / "docs" / "long.md").write_text("line\n" * (doctor.PAGE_LIMIT + 5))
    (root / "docs" / "short.md").write_text("line\n")
    (root / "build-x" / "_deps").mkdir(parents=True)
    (root / "build-x" / "_deps" / "huge.md").write_text("line\n" * (doctor.PAGE_LIMIT * 3))
    (root / "src" / "third_party").mkdir(parents=True)
    (root / "src" / "third_party" / "vendored.md").write_text("line\n" * (doctor.PAGE_LIMIT * 3))
    doctor.REPO = root
    doctor.TRACKED_DOCS = None              # not a git checkout
    doctor.submodule_paths = lambda: set()

    pages = doctor.size_checked_docs()
    check(pages == ["docs/long.md", "docs/short.md"],
          f"outside git, the pages counted are the tree's own, not build output or vendored ({pages})")
    found = [x for x in doctor.check_size_and_links() if x.doc == "docs/long.md"]
    check(len(found) == 1 and str(doctor.PAGE_LIMIT) in found[0].msg,
          "and a page over the limit is reported")

    doctor.TRACKED_DOCS = {"docs/short.md"}  # in git: only what git tracks
    check(doctor.size_checked_docs() == ["docs/short.md"], "in git, only tracked pages are counted")

if failures:
    print(f"\n{len(failures)} failure(s)")
    sys.exit(1)
print("doc_size_limit_test: all checks passed")
