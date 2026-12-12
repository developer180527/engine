#!/usr/bin/env python3
"""Two machines cook the same bytes (WO-118).

A shared cook cache (the DDC) hands one machine's cook to another, so it is
safe only if every machine cooks the same source into the same bytes. This
cooks one fixed corpus with the real engine_cook and writes a digest of every
cooked file; `compare` reads the digests of several machines and fails on any
difference, naming the file and the machines.

    python3 scripts/cook_digest.py cook --build build --label macos-arm64 --out digest.json
    python3 scripts/cook_digest.py compare digests/*.json

The corpus is files every checkout has (the repo and its submodules): meshes
through cgltf and assimp, a skinned mesh with a clip, embedded and external
textures, a normal map, a JPEG, a mesh big enough to be decimated into LODs,
and a scene. Cooked files are named by asset uuid, which every machine picks
for itself, so each is reported by the source it came from.

Shaders are left out, on purpose: the shader cooker emits the profiles the
host can compile (Metal only on a Mac, DXIL only on Windows), and its key
names them, so a cooked shader is never shared across platforms. See
docs/architecture/asset-cook-architecture.md, section 9.
"""
import argparse
import hashlib
import json
import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# (source in the checkout, name in the corpus project's assets/)
CORPUS = [
    ("tests/fixtures/gltf/CesiumMan.glb", "CesiumMan.glb"),
    ("assets/Duck.gltf", "Duck.gltf"),
    ("assets/Duck0.bin", "Duck0.bin"),
    ("assets/DuckCM.png", "DuckCM.png"),
    ("assets/DuckCM.png", "duck_normal.png"),   # the name makes it a normal map (BC5)
    ("third_party/assimp/test/models/MS3D/jeep1.jpg", "jeep1.jpg"),
    ("third_party/bgfx/examples/assets/meshes/bunny.obj", "bunny.obj"),
    ("third_party/ozz-animation/media/fbx/pab/walk.fbx", "walk.fbx"),
    ("third_party/assimp/test/models/FBX/embedded_ascii/box_embedded_texture_fragmented.fbx",
     "box_embedded.fbx"),
    ("third_party/assimp/test/models/glTF2/2CylinderEngine-glTF-Binary/2CylinderEngine.glb",
     "2CylinderEngine.glb"),
    ("tests/fixtures/scenes/every_component.disk.json", "scenes/main.scene"),
    # The mesh that scene names. A scene naming a missing mesh is a failed
    # cook since WO-107, and every leg's digest step failed on it.
    ("third_party/assimp/test/models/glTF2/BoxTextured-glTF-Binary/BoxTextured.glb", "models/crate.glb"),
]

# Not compared, and why (see the module docstring).
PER_PLATFORM = {"shaders": "a cooked shader holds the profiles this host can compile, and its key names them"}


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def cook(args):
    exe = Path(args.build) / ("engine_cook.exe" if os.name == "nt" else "engine_cook")
    if not exe.exists():
        sys.exit(f"cook_digest: no engine_cook at {exe}")
    work = Path(tempfile.mkdtemp(prefix="cook_digest_"))
    try:
        proj = work / "corpus"
        (proj / "assets" / "scenes").mkdir(parents=True)
        (proj / "assets" / "models").mkdir(parents=True)
        (proj / "project.json").write_text(json.dumps({
            "version": 2, "name": "cook_digest", "engine": "0.1.0",
            "assetRoot": "assets", "lastScene": "assets/scenes/main.scene"}) + "\n")
        sources = {}
        for src, name in CORPUS:
            s = ROOT / src
            if not s.is_file():
                sys.exit(f"cook_digest: the corpus file {src} is missing (submodules not checked out?)")
            shutil.copyfile(s, proj / "assets" / name)
            sources["assets/" + name] = sha256(s)

        env = dict(os.environ)
        env["ENGINE_DDC"] = str(work / "ddc")    # a fresh cache: every file is cooked here
        env["ENGINE_DDC_SHARED"] = ""
        for knob in ("COOK_TEX_HQ", "COOK_TEX_TARGET", "COOK_SHADER_PROFILES", "COOK_INPROC"):
            env.pop(knob, None)
        r = subprocess.run([str(exe), str(proj), "--all"], env=env,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                           encoding="utf-8", errors="replace")
        if r.returncode != 0:
            print(r.stdout)
            sys.exit(f"cook_digest: engine_cook exited {r.returncode}")

        cache = proj / ".cache"
        db = sqlite3.connect(str(cache / "registry.db"))
        by_cooked = {}
        failed = []
        FAILED = 6                                # assetlib::AssetState::Failed
        for src, cooked, state in db.execute("SELECT source_path, cooked_path, state FROM assets"):
            if not src.startswith("assets/"):
                continue                          # the engine's own shaders
            if cooked:
                by_cooked[cooked.replace("\\", "/")] = src
            if state == FAILED:
                failed.append(src)
        db.close()

        cooked, skipped = {}, {}
        for p in sorted(cache.rglob("*")):
            if not p.is_file() or p.name.startswith("registry.db"):
                continue
            rel = p.relative_to(cache).as_posix()
            top = rel.split("/", 1)[0]
            if top in PER_PLATFORM:
                skipped[rel] = PER_PLATFORM[top]
                continue
            # A primary is named by its asset's uuid: report it by its source.
            # Everything else (a mesh's sibling textures, a cooked scene) has a
            # name every machine gives it.
            name = by_cooked.get(rel, rel)
            cooked[name] = sha256(p)
            if args.keep:                         # the bytes, to diff a difference
                Path(args.keep).mkdir(parents=True, exist_ok=True)
                shutil.copyfile(p, Path(args.keep) / name.replace("/", "__"))
        out = {"label": args.label, "sources": sources, "cooked": cooked,
               "failed": sorted(failed), "per_platform": sorted(skipped)}
        Path(args.out).write_text(json.dumps(out, indent=1, sort_keys=True) + "\n")
        print(f"cook_digest: {args.label}: {len(cooked)} cooked file(s), "
              f"{len(skipped)} per-platform left out, {len(failed)} that did not cook")
        for f in failed:
            print(f"  did not cook: {f}")
        return 1 if failed else 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


def compare(args):
    runs = []
    for p in args.digests:
        if not Path(p).is_file():
            print(f"cook_digest: no digest at {p} (did every leg fail before cooking?)")
            continue
        runs.append(json.loads(Path(p).read_text()))
    if len(runs) < 2:
        print(f"cook_digest: {len(runs)} digest(s); two are needed to compare")
        return 1
    bad = 0
    ref = runs[0]
    for d in runs[1:]:
        if d["sources"] != ref["sources"]:
            print(f"DIFFERENT SOURCES: {ref['label']} and {d['label']} did not cook the same corpus")
            bad += 1
    names = sorted(set().union(*(d["cooked"] for d in runs)))
    for n in names:
        got = {}
        for d in runs:
            got.setdefault(d["cooked"].get(n, "(missing)"), []).append(d["label"])
        if len(got) > 1:
            bad += 1
            print(f"DIFFERENT: {n}")
            for digest, labels in sorted(got.items(), key=lambda kv: -len(kv[1])):
                print(f"  {digest[:16]}  {', '.join(labels)}")
    labels = ", ".join(d["label"] for d in runs)
    if bad:
        print(f"cook_digest: {bad} difference(s) across {len(runs)} machines ({labels})")
        return 1
    print(f"cook_digest: {len(names)} cooked file(s), byte for byte the same on {len(runs)} machines ({labels})")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("cook", help="cook the corpus and write a digest")
    c.add_argument("--build", required=True, help="the build directory holding engine_cook")
    c.add_argument("--label", required=True, help="this machine's name in the comparison")
    c.add_argument("--out", required=True, help="where to write the digest (JSON)")
    c.add_argument("--keep", help="also copy every cooked file here, named by its source")
    m = sub.add_parser("compare", help="compare digests from several machines")
    m.add_argument("digests", nargs="+")
    args = ap.parse_args()
    return cook(args) if args.cmd == "cook" else compare(args)


if __name__ == "__main__":
    sys.exit(main())
