#!/usr/bin/env python3
"""asset_sidecars — the engine's own assets carry committed sidecars (WO-144).

A project's assets get their sidecar (`<file>.asset`, DR-0049) from the
first scan. The engine's own (shaders/) are scanned from outside every
project (`../../shaders/...`), so no scan writes theirs: they are committed
here instead, each a fixed uuid, the same for every project wherever it sits.

    python3 scripts/asset_sidecars.py --check   # exit 1, naming each, if one is missing
    python3 scripts/asset_sidecars.py --write   # write the missing ones (new uuids); commit them

The asset extensions are assetlib's (assetTypeFromExtension,
modules/assetlib/src/registry/asset_names.cpp); a file of another kind is
not an asset and has none.
"""
from __future__ import annotations
import argparse
import re
import subprocess
import sys
import uuid
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
ROOTS = ["shaders"]   # the engine's asset roots (ENGINE_DEFAULT_ASSETS_DIR)
EXTS = {".fbx", ".obj", ".glb", ".gltf", ".dae", ".ply", ".stl", ".png", ".jpg", ".jpeg", ".tga", ".bmp",
        ".hdr", ".exr", ".material", ".mat", ".scene", ".prefab", ".shader", ".slang", ".wav", ".ogg", ".mp3"}
HEADER = "# The asset's identity (engine, WO-144): commit it with the asset and move them together.\n"
UUID_RE = re.compile(r'^\s*uuid\s*=\s*"([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})"', re.M)


def assets() -> list[Path]:
    out = subprocess.run(["git", "-C", str(REPO), "ls-files", "--", *ROOTS], capture_output=True, text=True, check=True)
    return [REPO / p for p in out.stdout.splitlines() if Path(p).suffix.lower() in EXTS]


def main() -> int:
    ap = argparse.ArgumentParser()
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true")
    mode.add_argument("--write", action="store_true")
    args = ap.parse_args()
    missing, bad, seen = [], [], {}
    for a in assets():
        side = Path(str(a) + ".asset")
        if not side.exists():
            missing.append(a)
            continue
        m = UUID_RE.search(side.read_text(encoding="utf-8"))
        if not m:
            bad.append(side)
        elif m.group(1) in seen:
            bad.append(side)
            print(f"{side.relative_to(REPO)}: the same uuid as {seen[m.group(1)].relative_to(REPO)}", file=sys.stderr)
        else:
            seen[m.group(1)] = side
    if args.write:
        for a in missing:
            Path(str(a) + ".asset").write_text(HEADER + f'uuid = "{uuid.uuid4()}"\n', encoding="utf-8")
            print(f"wrote {a.relative_to(REPO)}.asset")
        missing = []
    for a in missing:
        print(f"{a.relative_to(REPO)}: no sidecar; run scripts/asset_sidecars.py --write and commit it", file=sys.stderr)
    for s in bad:
        print(f"{s.relative_to(REPO)}: not a sidecar (no uuid = \"...\") or a duplicate", file=sys.stderr)
    if missing or bad:
        return 1
    print(f"asset_sidecars: {len(seen) if not args.write else len(assets())} engine asset(s), each with its sidecar")
    return 0


if __name__ == "__main__":
    sys.exit(main())
