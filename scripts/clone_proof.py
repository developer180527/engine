#!/usr/bin/env python3
"""clone_proof — a project cloned anywhere, with no cache, is the same project (WO-144).

The Last Rotor's committed files (git ls-files) are copied into two fresh
folders at different depths, with no .cache, as two clones on two machines
would be, and each is cooked (engine_cook, the scene closure). Then:
  - every asset in each registry has its committed sidecar's uuid: the
    project's own and the engine's (reached through a different ../ path
    from each clone), so nothing was named from where the clone sits;
  - the two cooked scenes are the same bytes;
  - the cook wrote no file outside .cache (no sidecar was missing), and
    said nothing of a copied, moved, orphaned or malformed sidecar.

    python3 scripts/clone_proof.py <engine_cook>
"""
from __future__ import annotations
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
PROJECT = "samples/last_rotor/project"
UUID_RE = re.compile(r'^\s*uuid\s*=\s*"([0-9a-f-]{36})"', re.M)
failures = 0


def check(ok: bool, what: str) -> None:
    global failures
    print(f"  {'ok  ' if ok else 'FAIL'}  {what}")
    failures += 0 if ok else 1


def sidecar(p: Path) -> str | None:
    s = Path(str(p) + ".asset")
    if not s.exists():
        return None
    m = UUID_RE.search(s.read_text(encoding="utf-8"))
    return m.group(1) if m else None


def files_outside_cache(root: Path) -> set[str]:
    return {str(p.relative_to(root)) for p in root.rglob("*") if p.is_file() and ".cache" not in p.relative_to(root).parts}


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    cook = sys.argv[1]
    tracked = subprocess.run(["git", "-C", str(REPO), "ls-files", "--", PROJECT], capture_output=True, text=True,
                             check=True).stdout.splitlines()
    with tempfile.TemporaryDirectory(prefix="clone_proof_") as tmp:
        clones = [Path(tmp) / "a" / "LastRotor", Path(tmp) / "b" / "deeper" / "still" / "LastRotor"]
        logs, cooked = [], []
        for c in clones:
            for rel in tracked:
                dst = c / Path(rel).relative_to(PROJECT)
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(REPO / rel, dst)
            before = files_outside_cache(c)
            env = dict(os.environ, HOME=str(Path(tmp) / "home"), USERPROFILE=str(Path(tmp) / "home"))
            run = subprocess.run([cook, str(c)], capture_output=True, text=True, env=env, timeout=600)
            logs.append(run.stdout + run.stderr)
            check(run.returncode == 0, f"{c.relative_to(tmp)}: cooks (exit {run.returncode})")
            if run.returncode != 0:
                print(logs[-1][-4000:])
            check(files_outside_cache(c) == before,
                  f"{c.relative_to(tmp)}: the cook wrote nothing outside .cache: every sidecar was committed")
            db = sqlite3.connect(c / ".cache" / "registry.db")
            rows = db.execute("SELECT uuid, source_path FROM assets WHERE state != 5").fetchall()
            db.close()
            wrong = []
            for uuid, src in rows:
                want = sidecar((c / src).resolve())
                if want != uuid:
                    wrong.append(f"{src} is {uuid}, its sidecar says {want}")
            # On Windows a clone may be on another drive: the full path then.
            engine = [r for r in rows if r[1].startswith("../") or Path(r[1]).is_absolute()]
            check(not wrong and len(rows) > 0 and len(engine) > 0,
                  f"{c.relative_to(tmp)}: all {len(rows)} assets ({len(engine)} of the engine's) have their sidecar's uuid"
                  + ("" if not wrong else ": " + "; ".join(wrong[:4])))
            scene = c / ".cache" / "scenes" / "town_square.cooked"
            cooked.append(scene.read_bytes() if scene.exists() else b"")
        check(bool(cooked[0]) and cooked[0] == cooked[1],
              f"the two clones' cooked town_square is the same bytes ({len(cooked[0])} and {len(cooked[1])})")
        said = re.compile(r"Copied:|has no asset beside it|is not an asset sidecar|Moved: |Identity: ")
        noise = [l for log in logs for l in log.splitlines() if said.search(l)]
        check(not noise, "no copied, moved, orphaned, malformed or overruled sidecar was reported"
              + ("" if not noise else ": " + noise[0]))
    print("clone_proof: " + ("all passed" if not failures else f"FAILED: {failures}"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
