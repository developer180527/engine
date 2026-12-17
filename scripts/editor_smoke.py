#!/usr/bin/env python3
"""The editor, end to end, on whichever window backend it was built with.

Runs `editor --smoke` (EditorApp::runSmoke): open a project, Play, Stop, tear
the Scene View off into its own OS window, quit. Each step is checked by the
editor itself; this script gives it somewhere harmless to do that:
- a fresh project from `engine_project create` in a temporary directory,
  because the editor saves the scene on quit;
- a temporary HOME, because the editor records the last-opened project and the
  hub's recent list under ~/.engine.

It needs a display and a GPU, which CI runners do not reliably have, so ctest
labels it `gui`, not `unit`: run it locally with `ctest -L gui`. Exit 77
(skip) where there is plainly no display.

With a kit's editor part (eng_editor.h, WO-137) and a C module to stand as
its kit, the project names them, and the editor checks the part's window and
Tools item as well.
Run: python3 scripts/editor_smoke.py <editor> <engine_project> [<editor part> <kit module>]
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile


def main() -> int:
    if len(sys.argv) not in (3, 5):
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    editor, engine_project = sys.argv[1], sys.argv[2]
    part = sys.argv[3:5]
    if sys.platform.startswith("linux") and not (
            os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")):
        print("SKIP no display")
        return 77
    with tempfile.TemporaryDirectory(prefix="editor_smoke_") as tmp:
        project = os.path.join(tmp, "Smoke")
        home = os.path.join(tmp, "home")
        os.makedirs(home)
        made = subprocess.run([engine_project, "create", project,
                               "--name", "Smoke", "--template", "basic3d"])
        if made.returncode != 0:
            print("FAIL engine_project could not create the project")
            return 1
        if part:
            path = os.path.join(project, "project.json")
            with open(path, encoding="utf-8") as f:
                proj = json.load(f)
            proj.setdefault("kits", []).append({"name": "smoke_part", "module": part[1], "editor": part[0]})
            with open(path, "w", encoding="utf-8") as f:
                json.dump(proj, f, indent=2)
        env = dict(os.environ, HOME=home, USERPROFILE=home)
        run = subprocess.run([editor, project, "--smoke"], env=env,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, timeout=240)
        # The editor's log is long; its own check lines are what matter, and
        # on a crash the tail is.
        lines = run.stdout.splitlines()
        mine = [l for l in lines if l.startswith(("  ok", "  FAIL", "  skip", "        ", "===", "PASSED", "FAILED"))]
        print("\n".join(mine))
        if run.returncode != 0:
            print("--- last 40 lines of the editor's output ---")
            print("\n".join(lines[-40:]))
            print(f"editor exited {run.returncode}")
            return 1

        # On a renderer that cannot draw the editor's UI the editor refuses
        # by name and exits 1; it used to call bgfx with no device and crash
        # (exit 139). Where forward-wgpu is not built, the runtime refuses it
        # by name instead: exit 1 as well.
        path = os.path.join(project, "project.json")
        with open(path) as f:
            cfg = json.load(f)
        cfg.setdefault("providers", {})["renderer"] = {"default": "forward-wgpu"}
        with open(path, "w") as f:
            json.dump(cfg, f, indent=2)
        run = subprocess.run([editor, project, "--frames", "5"], env=env,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, timeout=120)
        if run.returncode != 1 or "forward-wgpu" not in run.stdout:
            print("\n".join(run.stdout.splitlines()[-20:]))
            print(f"  FAIL  a forward-wgpu project: editor exited {run.returncode}, "
                  "not 1 with the renderer named")
            return 1
        print("  ok    a forward-wgpu project is refused by name, exit 1")
        return 0


if __name__ == "__main__":
    sys.exit(main())
