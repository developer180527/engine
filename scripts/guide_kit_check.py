#!/usr/bin/env python3
"""Follows docs/START.md's kit steps as written, and checks the kit loads.

The guide's C is compiled by the build (guide_kit), but the steps around it
were not: the page named the kit without its extension and in a layout
engine_build cannot rebuild, and a reader who followed it got "module not
found" (BUG-0169, BUG-0170). So this takes the page's own blocks tagged `kit`:

  ```c kit       the kit            -> <project>/kits/mygame/mygame.c
  ```cmake kit   its CMake file     -> <project>/kits/mygame/CMakeLists.txt
  ```bash kit    the build commands, run from the engine checkout as the page
                 says, with ~/MyGame standing for the scratch project; on
                 Windows in PowerShell, as the page tells a Windows reader
  ```json kit    the project.json line, merged into the project (its .so a
                 .dll on Windows, as the page says)

and then:
  1. the module project.json names exists, relative to the project;
  2. the folder two above it holds the CMakeLists.txt, which is where
     engine_build rebuilds a kit from (src/tools/engine_build.cpp, the compile stage);
  3. engine_player plays it headless (cooked by engine_cook) with no kit error,
     and refuses, by name and with exit 3, when the kit's file is not there.

Run: python3 scripts/guide_kit_check.py --build <dev build dir> --work <dir>
"""
from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WINDOWS = sys.platform == "win32"


def blocks(md: str, tag: str) -> list[tuple[str, str]]:
    """(language, body) of every fenced block whose info string ends in `tag`."""
    return re.findall(rf"^```(\w+) {tag}\n(.*?)^```$", md, re.M | re.S)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", required=True, type=Path)
    ap.add_argument("--work", required=True, type=Path)
    ap.add_argument("--guide", type=Path, default=ROOT / "docs" / "START.md")
    a = ap.parse_args()

    found = blocks(a.guide.read_text(encoding="utf-8"), "kit")
    by = {}
    for lang, body in found:
        by.setdefault(lang, []).append(body)
    if sorted(by) != ["bash", "c", "cmake", "json"] or len(by["c"]) != 1 or len(by["cmake"]) != 1 \
            or len(by["json"]) != 1:
        print(f"FAIL  {a.guide}: expected one c, cmake and json block and some bash blocks tagged "
              f"`kit`, found {[lang for lang, _ in found]}")
        return 1

    if a.work.exists():
        shutil.rmtree(a.work)
    a.work.mkdir(parents=True)
    project = a.work / "MyGame"
    tool = lambda n: str(a.build / n)
    r = subprocess.run([tool("engine_project"), "create", str(project), "--name", "MyGame"],
                       capture_output=True, text=True)
    if r.returncode != 0:
        print(f"FAIL  engine_project create: {r.stdout}{r.stderr}")
        return 1

    kit = project / "kits" / "mygame"
    kit.mkdir(parents=True)
    (kit / "mygame.c").write_text(by["c"][0], encoding="utf-8")
    (kit / "CMakeLists.txt").write_text(by["cmake"][0], encoding="utf-8")

    for body in by["bash"]:
        for line in body.splitlines():
            if not line.strip():
                continue
            cmd = line.replace("~/MyGame", str(project))
            # Windows: PowerShell, where the page's $PWD means what it says.
            argv = ["powershell", "-NoProfile", "-NonInteractive", "-Command", cmd] if WINDOWS else cmd
            r = subprocess.run(argv, shell=not WINDOWS, cwd=ROOT, capture_output=True, text=True)
            if r.returncode != 0:
                print(f"FAIL  the guide's command failed: {line}\n{r.stdout}{r.stderr}")
                return 1
            print(f"ok    ran: {line}")

    pj = project / "project.json"
    proj = json.loads(pj.read_text(encoding="utf-8"))
    line = by["json"][0]
    if WINDOWS:
        line = line.replace(".so\"", ".dll\"")
    proj.update(json.loads("{" + line + "}"))
    pj.write_text(json.dumps(proj, indent=2), encoding="utf-8")

    bad = 0
    for k in proj["kits"]:
        module = project / k["module"]
        if module.is_file():
            print(f"ok    the module project.json names is there: {k['module']}")
        else:
            print(f"FAIL  project.json names {k['module']}, and the build made "
                  f"{sorted(p.name for p in (kit / 'build').glob('mygame*'))}")
            bad += 1
        src = module.parent.parent
        if (src / "CMakeLists.txt").is_file():
            print(f"ok    engine_build finds its source two folders up: {src.relative_to(project)}")
        else:
            print(f"FAIL  engine_build looks for the kit's CMakeLists.txt in {src}; it is not there")
            bad += 1

    # The editor cooks a project when it opens it; without one, engine_cook.
    r = subprocess.run([tool("engine_cook"), str(project)], capture_output=True, text=True)
    if r.returncode != 0:
        print(f"FAIL  engine_cook: {r.stdout[-2000:]}{r.stderr[-2000:]}")
        return 1
    r = subprocess.run([tool("engine_player"), str(project), "--headless", "--frames", "3",
                        "--fixed-step"], capture_output=True, text=True, timeout=120)
    out = r.stdout + r.stderr
    kit_errors = [l for l in out.splitlines() if "module not found" in l or "failed to load" in l]
    if r.returncode != 0 or kit_errors:
        print(f"FAIL  the player, exit {r.returncode}: {kit_errors or out[-2000:]}")
        bad += 1
    else:
        print("ok    the player plays the project with the kit, no kit error")

    # And without it: the player refuses, by name, exit 3 (BUG-0177: it played
    # on, printed "no errors" and exited 0).
    missing = json.loads(pj.read_text(encoding="utf-8"))
    missing["kits"][0]["module"] = "kits/mygame/build/nothere.so"
    pj.write_text(json.dumps(missing, indent=2), encoding="utf-8")
    r = subprocess.run([tool("engine_player"), str(project), "--headless", "--frames", "3",
                        "--fixed-step"], capture_output=True, text=True, timeout=120)
    if r.returncode == 3 and "kit 'mygame' did not load" in r.stderr:
        print("ok    a kit that is not there: the player refuses by name, exit 3")
    else:
        print(f"FAIL  a kit that is not there: exit {r.returncode}, {(r.stdout + r.stderr)[-600:]}")
        bad += 1

    print("PASSED" if not bad else f"FAILED ({bad})")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
