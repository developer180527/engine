#!/usr/bin/env python3
"""Architectural invariants, checked mechanically.

WHY THIS EXISTS
---------------
`engine_doctor.py` checks the DOCUMENT contract — does a doc exist, is it stale,
does its tier have evidence. It deliberately says nothing about the code's
SHAPE. The shape rules live in prose instead, scattered across info.md files:

    src/core/info.md      "Nothing here may include renderer, ECS, or editor
                           headers."
    src/render/world/     "Being GPU-free *and* runtime-free is the whole
                           point."
    extension-model.md    a reordered API group "would keep every size intact
                           and still break every Kit"

Prose rules decay in one specific way: not by being repealed, but by one
`#include` added to fix one compile error, in a file nobody thought of as
belonging to that layer. That is exactly how the GPU seam drifted in four
places before `check_gpu_seam.py` existed, and the same reasoning applies to
every other boundary this engine claims to have.

So: the same treatment, generalised. Each rule below is a claim some document
already makes, turned into something a machine decides.

THE RATCHET, AND WHY THERE IS A BASELINE
----------------------------------------
A new checker that reports 40 pre-existing violations gets ignored, and then it
is worse than nothing — it is a red light everyone has learned to walk past. So
findings that exist TODAY are recorded in `scripts/audit_baseline.json` and the
gate fails only on NEW ones. Existing debt stays visible (it is listed in every
report, and `--list-debt` prints nothing else) but it does not block work.

Signatures deliberately exclude line numbers: moving a violation around a file
must not read as "fixed one, found another".

WHAT THIS TOOL CANNOT DO, STATED SO NOBODY TRUSTS IT TOO FAR
------------------------------------------------------------
It reads text. It does not parse C++, expand macros, or follow `#ifdef`. It
cannot judge whether a boundary SHOULD exist, whether an abstraction earns its
weight, or whether a 900-line file is too big. Those need a human, and the
report says so rather than implying the green light covers them.

Run:
    python3 scripts/engine_audit.py                 # human report
    python3 scripts/engine_audit.py --check         # CI/farm gate (new only)
    python3 scripts/engine_audit.py --json out.json
    python3 scripts/engine_audit.py --sqlite farm.db --run-id 7
    python3 scripts/engine_audit.py --update-baseline
"""
from __future__ import annotations

import argparse
import datetime
import json
import os
import re
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
BASELINE = Path(__file__).resolve().parent / "audit_baseline.json"

# Quoted includes resolve against these, in this order — mirrors the
# target_include_directories in src/CMakeLists.txt. If that list changes, this
# one must too; a wrong resolution shows up as a MISSING edge, which is the
# quiet failure direction, so RULE LAYER-03 double-reports unresolved includes.
INCLUDE_DIRS = ["src", "src/core", "src/components", "src/render", "include", "."]

SRC_EXT = (".h", ".hpp", ".cpp", ".inl", ".c", ".mm")


# ── Findings ─────────────────────────────────────────────────────────────────
@dataclass(frozen=True)
class Finding:
    rule: str          # stable id, e.g. "LAYER-01"
    subject: str       # the path (or symbol) the finding is about
    detail: str        # one line, human-facing
    severity: str = "error"

    @property
    def signature(self) -> str:
        """Stable across line moves and reworded messages."""
        return f"{self.rule}|{self.subject}"


@dataclass
class Rule:
    id: str
    title: str
    source: str        # the document that already states this rule
    why: str           # what breaks when it is violated
    findings: list[Finding] = field(default_factory=list)
    # False for a rule whose findings may never be accepted as debt: the
    # baseline does not record them and the gate fails on every one.
    baselinable: bool = True


# ── Tree access ──────────────────────────────────────────────────────────────
def git(*args: str) -> str:
    return subprocess.run(["git", "-C", str(REPO), *args],
                          capture_output=True, text=True, check=False).stdout


def tracked(*globs: str) -> list[str]:
    """Tracked files only.

    Kits/ and fps_shooter/ are gitignored working trees; auditing them would
    report violations in code this repo does not own and cannot fix.
    """
    out = git("ls-files", *globs).split("\n")
    return [p for p in out if p]


def read(rel: str) -> str:
    try:
        return (REPO / rel).read_text(encoding="utf-8", errors="ignore")
    except OSError:
        return ""


_INC_Q = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.M)
_INC_A = re.compile(r'^\s*#\s*include\s*<([^>]+)>', re.M)
# Comments are prose, and this codebase discusses its own includes constantly
# ("nothing here includes bgfx"). Counting a sentence as an include would make
# the strongest documentation the loudest violation — check_std_includes.py
# learned this the hard way, so the same stripping happens here.
# CMake comments run to the end of the line.
_HASH_COMMENT = re.compile(r'#[^\n]*')
_STRIP = re.compile(r'/\*.*?\*/|//[^\n]*', re.S)


def includes(rel: str) -> tuple[list[str], list[str]]:
    text = _STRIP.sub(lambda m: re.sub(r'[^\n]', ' ', m.group(0)), read(rel))
    return _INC_Q.findall(text), _INC_A.findall(text)


def resolve(inc: str) -> str | None:
    for d in INCLUDE_DIRS:
        p = f"{d}/{inc}" if d != "." else inc
        if (REPO / p).exists():
            return p.replace("\\", "/")
    return None


def module_of(path: str | None) -> str | None:
    """src/runtime/input/x.h -> src/runtime. Sub-areas roll up to the module."""
    if not path or not path.startswith("src/"):
        return None
    parts = path.split("/")
    return f"src/{parts[1]}" if len(parts) > 2 else None


THIRD_PARTY = {
    "bgfx": "bgfx", "bimg": "bgfx",          # bx is MATH, deliberately not here
    "flecs": "flecs",
    "Jolt": "jolt", "lua": "lua", "ozz": "ozz",
    "SDL": "sdl", "assimp": "assimp",
}


def third_party_of(inc: str) -> str | None:
    head = inc.split("/")[0].replace(".h", "").replace(".hpp", "")
    return THIRD_PARTY.get(head)


# ── LAYER rules ──────────────────────────────────────────────────────────────
def rule_core_purity() -> Rule:
    r = Rule("LAYER-01", "src/core stays dependency-light",
             "src/core/info.md — \"Nothing here may include renderer, ECS, or "
             "editor headers.\"",
             "core is included by every other subsystem, so anything core "
             "depends on becomes a dependency of the whole engine — including "
             "of a headless server and of the cook tools.")
    for rel in tracked("src/core/*"):
        if not rel.endswith(SRC_EXT):
            continue
        q, a = includes(rel)
        for inc in a:
            tp = third_party_of(inc)
            # bx/math.h is the MATH library, not the renderer. check_gpu_seam.py
            # makes the same exclusion for the same reason.
            if tp in ("bgfx", "flecs"):
                r.findings.append(Finding(r.id, f"{rel}:<{inc}>",
                                          f"{rel} includes {tp} (<{inc}>)"))
        for inc in q:
            tgt = module_of(resolve(inc))
            if tgt in ("src/render", "src/editor", "src/runtime"):
                r.findings.append(Finding(r.id, f"{rel}:{inc}",
                                          f"{rel} includes {tgt} ({inc})"))
    return r


def rule_editor_isolation() -> Rule:
    r = Rule("LAYER-02", "the editor is a leaf",
             "docs/process/engineering-standards.md §7 — src/editor is "
             "\"deliberately contained (nothing else depends on it)\".",
             "an editor dependency in engine code puts the editor's UI and state "
             "into the runtime, the player and the cook tools.")
    for rel in tracked("src/*"):
        if not rel.endswith(SRC_EXT) or rel.startswith("src/editor/"):
            continue
        q, _ = includes(rel)
        for inc in q:
            if module_of(resolve(inc)) == "src/editor":
                r.findings.append(Finding(r.id, f"{rel}:{inc}",
                                          f"{rel} includes src/editor ({inc})"))
    return r


# What a game links: the engine (src/ but the editor and the tools), its public
# headers, the modules and the samples. libgui itself is one library, docking
# included; what a game's code may CALL of it is the rule.
GAME_ROOTS = ("src/", "include/", "modules/", "samples/")
# Tools, not games: the engine's, and a sample's own (The Last Rotor's town
# export saves its level through the editor's scene code, and ships nowhere).
GAME_EXCLUDED = ("src/editor/", "src/tools/", "samples/last_rotor/tools/")
_LIBGUI_DOCK = re.compile(r'\b(libgui_dock_\w+|LibguiDock\w*)\b')


def rule_game_ui_is_not_the_editors() -> Rule:
    r = Rule("UI-01", "a game's UI reaches no editor code and no editor-only libgui widget",
             "docs/contracts/game-ui.md; docs/work/WO-067.",
             "game UI and the editor share libgui and its renderer. A game that "
             "includes the editor, or docks panels the way the editor does, "
             "ties a shipped game to the editor's layout and its rewrite (WO-105).")
    for rel in tracked(*GAME_ROOTS):
        if not rel.endswith(SRC_EXT) or rel.startswith(GAME_EXCLUDED):
            continue
        q, _ = includes(rel)
        if not rel.startswith("src/"):   # src/ is LAYER-02's
            for inc in q:
                target = resolve(inc) or inc
                if "src/editor/" in target or target.startswith("editor/"):
                    r.findings.append(Finding(r.id, f"{rel}:{inc}",
                                              f"{rel} includes the editor ({inc})"))
        text = _STRIP.sub(lambda m: re.sub(r'[^\n]', ' ', m.group(0)), read(rel))
        for name in sorted(set(_LIBGUI_DOCK.findall(text))):
            r.findings.append(Finding(r.id, f"{rel}:{name}",
                                      f"{rel} uses libgui's docking ({name}), which is the editor's"))
    return r


def rule_render_world_purity() -> Rule:
    r = Rule("LAYER-04", "src/render/world is GPU-free and runtime-free",
             "src/render/world/info.md — \"Being GPU-free *and* runtime-free is "
             "the whole point.\"",
             "this layer decides visibility and batching for a frame; a runtime "
             "or GPU dependency here is what stops a server culling without a "
             "window, and stops the layer being testable without a device.")
    for rel in tracked("src/render/world/*"):
        if not rel.endswith(SRC_EXT):
            continue
        q, a = includes(rel)
        for inc in q:
            if (resolve(inc) or "").startswith("src/runtime/"):
                r.findings.append(Finding(r.id, f"{rel}:{inc}",
                                          f"{rel} includes the runtime ({inc})"))
        for inc in a:
            if third_party_of(inc) == "bgfx":
                r.findings.append(Finding(r.id, f"{rel}:<{inc}>",
                                          f"{rel} includes bgfx (<{inc}>)"))
    return r


IMPORT_DIR = "src/assets/import/"


def rule_import_format_purity() -> Rule:
    r = Rule("LAYER-05", "the ImportedScene format depends on nothing but the standard library",
             "src/assets/import/imported_scene.h; docs/plans/imported-scene.md §2.",
             "the import format has to outlive every parser behind it. The day it "
             "includes Assimp, cgltf, bx or a GPU type, the back end can see that "
             "library again, and one source format's quirks leak into every cook — "
             "the coupling ImportedScene exists to remove.")
    for rel in tracked(IMPORT_DIR + "*"):
        # Front ends (frontend_<library>.*) exist to include their library.
        if not rel.endswith(SRC_EXT) or Path(rel).name.startswith("frontend_"):
            continue
        q, a = includes(rel)
        for inc in q:
            tgt = resolve(inc) or inc
            if not tgt.startswith(IMPORT_DIR):
                r.findings.append(Finding(r.id, f"{rel}:{inc}",
                                          f"{rel} includes {inc}, outside {IMPORT_DIR}"))
        for inc in a:
            # Standard C++ headers are bare names: <vector>, <cstdint>, <optional>.
            if "/" in inc or "." in inc:
                r.findings.append(Finding(r.id, f"{rel}:<{inc}>",
                                          f"{rel} includes <{inc}>, which is not the standard library"))
    return r


def module_edges() -> dict[str, set[str]]:
    edges: dict[str, set[str]] = {}
    for rel in tracked("src/*"):
        if not rel.endswith(SRC_EXT):
            continue
        src = module_of(rel)
        if not src:
            continue
        q, _ = includes(rel)
        for inc in q:
            dst = module_of(resolve(inc))
            if dst and dst != src:
                edges.setdefault(f"{src} -> {dst}", set()).add(rel)
    return edges


def rule_declared_edges() -> Rule:
    r = Rule("LAYER-03", "no new coupling between modules without a decision",
             "docs/plans/subsystem-audit.md §2 — the dependency graph is an "
             "argument about order, so growing it silently invalidates it.",
             "each new module->module edge widens the blast radius of a change "
             "and is usually added to fix one compile error, never revisited.")
    for edge, files in sorted(module_edges().items()):
        r.findings.append(Finding(r.id, edge,
                                  f"{edge} ({len(files)} file(s))", "info"))
    return r


def module_cycles(edges: dict[str, set[str]]) -> list[list[str]]:
    """Strongly connected components of more than one module (Tarjan), each
    as a list of modules, sorted, so the finding's signature is stable."""
    graph: dict[str, set[str]] = {}
    for edge in edges:
        a, b = edge.split(" -> ")
        graph.setdefault(a, set()).add(b)
        graph.setdefault(b, set())
    index: dict[str, int] = {}
    low: dict[str, int] = {}
    stack: list[str] = []
    on: set[str] = set()
    out: list[list[str]] = []

    def visit(v: str) -> None:
        index[v] = low[v] = len(index)
        stack.append(v); on.add(v)
        for w in sorted(graph[v]):
            if w not in index:
                visit(w)
                low[v] = min(low[v], low[w])
            elif w in on:
                low[v] = min(low[v], index[w])
        if low[v] == index[v]:
            comp = []
            while True:
                w = stack.pop(); on.discard(w); comp.append(w)
                if w == v:
                    break
            if len(comp) > 1:
                out.append(sorted(comp))

    for v in sorted(graph):
        if v not in index:
            visit(v)
    return sorted(out)


def rule_acyclic_modules() -> Rule:
    r = Rule("LAYER-06", "the module graph has no cycle",
             "docs/process/architecture-audit.md — the layer order. WO-046 and "
             "WO-047 broke the last cycle; this keeps it broken.",
             "in a cycle there is no layer order: every module in it can be "
             "affected by a change to any other, and none can be built, tested "
             "or replaced alone.",
             baselinable=False)
    edges = module_edges()
    for comp in module_cycles(edges):
        members = set(comp)
        inner = sorted(e for e in edges
                       if e.split(" -> ")[0] in members and e.split(" -> ")[1] in members)
        lines = [f"{e}: {', '.join(sorted(edges[e])[:4])}"
                 + (f" (+{len(edges[e]) - 4} more)" if len(edges[e]) > 4 else "")
                 for e in inner]
        r.findings.append(Finding(r.id, " <-> ".join(comp),
                                  f"cycle {' <-> '.join(comp)}\n            "
                                  + "\n            ".join(lines)))
    return r


# ── ABI rules ────────────────────────────────────────────────────────────────
_TABLE_BLOCK = re.compile(
    r'typedef struct EngineApiTableV1 \{(.*?)\} EngineApiTableV1;', re.S)
_TABLE_FIELD = re.compile(r'^\s*(EngineApi\w+V\d)\s+(\w+)\s*;', re.M)
_FROZEN = re.compile(r'ENGINE_API_FROZEN\(\s*(\w+)\s*,\s*(\d+)\s*\)')
_GROUP_AT = re.compile(r'ENGINE_API_GROUP_AT\(\s*(\w+)\s*,\s*(\d+)\s*\)')
_CLIENT_ROW = re.compile(r'\{\s*(EAPI_\w+)\s*,\s*t->(\w+)\.version\s*,\s*(ENGINE_API_\w+_V)')
_COMPAT_ROW = re.compile(r'\{\s*"(\w+)"\s*,\s*(\d+)\s*,\s*(\d+)\s*\}')


def api_groups() -> tuple[list[tuple[str, str]], dict[str, int], dict[str, int]]:
    hdr = read("include/engine/engine_api_table.h")
    block = _TABLE_BLOCK.search(hdr)
    fields = _TABLE_FIELD.findall(block.group(1)) if block else []
    sizes = {t: int(n) for t, n in _FROZEN.findall(hdr)}
    offs = {f: int(n) for f, n in _GROUP_AT.findall(hdr)}
    return fields, sizes, offs


def rule_abi_group_wiring() -> Rule:
    r = Rule("ABI-01", "every API group is frozen, placed and guarded",
             "docs/architecture/extension-model.md §1.3 + "
             "include/engine/engine_api_table.h's compatibility contract.",
             "a group with no ENGINE_API_GROUP_AT can move when an earlier "
             "group changes size, and every already-built kit then reads the "
             "wrong function pointers. A group with no client guard row is "
             "called without a version check at all.")
    fields, sizes, offs = api_groups()
    client = read("include/engine/engine_api_client.h")
    impl = read("src/runtime/scripting/engine_api_table.cpp")
    rows = {f: (e, m) for e, f, m in _CLIENT_ROW.findall(client)}
    for typ, fld in fields:
        if typ not in sizes:
            r.findings.append(Finding(r.id, f"{fld}:frozen",
                                      f"group '{fld}' ({typ}) has no ENGINE_API_FROZEN size"))
        if fld not in offs:
            r.findings.append(Finding(r.id, f"{fld}:group_at",
                                      f"group '{fld}' has no ENGINE_API_GROUP_AT offset"))
        if fld not in rows:
            r.findings.append(Finding(r.id, f"{fld}:client_row",
                                      f"group '{fld}' has no row in engine_api_client.h's "
                                      f"version table — it is callable with no guard"))
        else:
            macro = rows[fld][1]
            if macro not in impl:
                r.findings.append(Finding(r.id, f"{fld}:impl_row",
                                          f"group '{fld}' guards on {macro}, which the host "
                                          f"table (engine_api_table.cpp) never sets"))
    return r


def rule_abi_offsets_tile() -> Rule:
    r = Rule("ABI-02", "API group offsets tile with no gap and no overlap",
             "include/engine/engine_api_table.h — offsets are frozen "
             "individually; this checks they still describe one packed table.",
             "a gap means a pinned offset disagrees with the real struct "
             "layout, so the asserts pass on this compiler and a kit built "
             "with different padding reads a neighbouring group.")
    fields, sizes, offs = api_groups()
    placed = [(fld, offs[fld], sizes.get(typ, 0))
              for typ, fld in fields if fld in offs]
    order = [f for f, _, _ in placed]
    if order != sorted(order, key=lambda f: offs[f]):
        r.findings.append(Finding(r.id, "field_order",
                                  "struct field order does not match ENGINE_API_GROUP_AT "
                                  "offset order"))
    for (f1, o1, s1), (f2, o2, _) in zip(placed, placed[1:]):
        if o1 + s1 != o2:
            r.findings.append(Finding(
                r.id, f"{f1}->{f2}",
                f"'{f1}' at {o1} + size {s1} = {o1 + s1}, but '{f2}' is pinned at "
                f"{o2} ({'gap' if o2 > o1 + s1 else 'overlap'})"))
    return r


def rule_abi_compat_coverage() -> Rule:
    r = Rule("ABI-03", "the compatibility test covers every API group",
             "tests/api_abi_compat_test.cpp §1 — \"a reordered group would keep "
             "every size intact and still break every kit\".",
             "the test's frozen[] list is a hand-maintained copy of the "
             "header's offsets. A group missing from it is a group whose "
             "placement no runtime test defends.")
    fields, sizes, offs = api_groups()
    test = read("tests/api_abi_compat_test.cpp")
    listed = {n: (int(o), int(s)) for n, o, s in _COMPAT_ROW.findall(test)}
    for typ, fld in fields:
        if fld not in listed:
            r.findings.append(Finding(r.id, fld,
                                      f"group '{fld}' (offset {offs.get(fld, '?')}) is not in "
                                      f"api_abi_compat_test's frozen[] list"))
        else:
            o, s = listed[fld]
            if fld in offs and o != offs[fld]:
                r.findings.append(Finding(r.id, f"{fld}:offset",
                                          f"test says '{fld}' is at {o}, header pins {offs[fld]}"))
            if typ in sizes and s != sizes[typ]:
                r.findings.append(Finding(r.id, f"{fld}:size",
                                          f"test says '{fld}' is {s} bytes, header freezes "
                                          f"{sizes[typ]}"))
    return r


# The hashed set is the ENGINE_ABI_COMPONENTS list (WO-051), one X(T) per type;
# the hash and the revision table both expand it.
_ABI_LIST = re.compile(r'#define ENGINE_ABI_COMPONENTS\(X\)((?:.*\\\n)*.*\n)')
_HASH_TYPE = re.compile(r'X\((\w+)\)')
_STRUCT = re.compile(r'^\s*(?:struct|class)\s+(\w+)\s*(?:final\s*)?\{', re.M)


def rule_component_hash_membership() -> Rule:
    r = Rule("ABI-04", "every kit-visible component is in componentLayoutHash",
             "tests/component_abi_test.cpp — \"A component added to the engine "
             "and NOT added to componentLayoutHash is invisible to the gate: "
             "kits could disagree about it forever.\"",
             "the hash is what makes ModuleLibrary::load refuse a stale kit. A "
             "component outside it can change shape while kits keep reading the "
             "old layout out of live world memory.")
    m = _ABI_LIST.search(read("include/engine/game_module.h"))
    hashed = set(_HASH_TYPE.findall(m.group(1))) if m else set()
    if not hashed:
        r.findings.append(Finding(r.id, "parse",
                                  "could not find the ENGINE_ABI_COMPONENTS list in "
                                  "game_module.h — this rule is not checking anything"))
        return r
    q, _ = includes("include/engine/components.h")
    for inc in q:
        path = resolve(inc)
        if not path:
            continue
        declared = set(_STRUCT.findall(read(path)))
        if declared and not (declared & hashed):
            r.findings.append(Finding(
                r.id, inc,
                f"components.h re-exports {inc} (declares "
                f"{', '.join(sorted(declared)[:3])}) but none of its types are in "
                f"componentLayoutHash()"))
    return r


# ── Test-hygiene rules ───────────────────────────────────────────────────────
_FUZZ_TARGET = re.compile(r'engine_fuzz_target\(\s*([\w]+)\s+([\w]+)')


def rule_fuzz_corpus() -> Rule:
    r = Rule("TEST-01", "every fuzz target has a corpus, and vice versa",
             "docs/plans/automated-testing-soak-fuzz-plan.md §1.4 — the seed "
             "corpus is how a found bug stays found.",
             "a target with no corpus has no regression lane: the bug it found "
             "once is not pinned, and the gating _regress run tests nothing.")
    cmake = read("tests/CMakeLists.txt")
    targets = _FUZZ_TARGET.findall(cmake)
    for tgt, domain in targets:
        d = REPO / "tests" / "fuzz" / "corpus" / domain
        if not d.is_dir():
            r.findings.append(Finding(r.id, domain,
                                      f"fuzz target {tgt} declares domain '{domain}' with no "
                                      f"corpus directory"))
        elif not list(d.glob("*.seeds")):
            r.findings.append(Finding(r.id, f"{domain}:seeds",
                                      f"corpus/{domain} has no .seeds file — the regress lane "
                                      f"replays nothing"))
    known = {d for _, d in targets}
    corpus_root = REPO / "tests" / "fuzz" / "corpus"
    if corpus_root.is_dir():
        for d in sorted(corpus_root.iterdir()):
            if d.is_dir() and d.name not in known:
                r.findings.append(Finding(r.id, f"orphan:{d.name}",
                                          f"corpus/{d.name} has no engine_fuzz_target — dead "
                                          f"seeds nothing replays", "warn"))
    return r


def rule_tests_registered() -> Rule:
    r = Rule("TEST-02", "every test file is registered with ctest",
             "docs/process/engineering-standards.md §4.1 — tests belong to a "
             "lane; an unregistered file is in none.",
             "a test nobody runs is worse than no test: it reads as coverage. "
             "The ctest lane `module_abi_conformance` existed for weeks without "
             "running once for exactly this reason.")
    # Every CMakeLists.txt under tests/, not only the top one: a lane may live
    # in a subdirectory (tests/perf/ does, so MSVC Debug can drop /RTC1 for it).
    cmake = "\n".join(read(p.relative_to(REPO).as_posix())
                      for p in sorted((REPO / "tests").rglob("CMakeLists.txt")))
    for rel in tracked("tests/*.cpp", "tests/*.c"):
        stem = Path(rel).stem
        if not re.search(rf'\b{re.escape(stem)}\b', cmake):
            r.findings.append(Finding(r.id, rel,
                                      f"{rel} is not named in any CMakeLists.txt under tests/"))
    return r


# ── Determinism + header hygiene ─────────────────────────────────────────────
# Simulation code: everything that can run inside the fixed step, and Lua, whose
# clock and addresses were in every script's world until BUG-0305. Wall-clock and
# RNG here decide simulation state, and the determinism gate can only catch that
# when a tier happens to exercise the path, which is how hid::nowNs() survived in
# the tick. A file that reads one for something else is named below with what for.
SIM_CODE = ("src/animation/*", "src/capi/*", "src/components/*", "src/physics/*",
            "src/plugins/*", "src/runtime/*", "src/scene/*", "src/systems/*",
            "third_party/lua/src/*")
SIM_CLOCK_OK = {
    "src/animation/clip_library.h": "logs how long a clip took to load",
    "src/capi/eng_capi.cpp": "the frame's length and an event's time stamp, outside the step",
    "src/components/entity_id_util.h": "ids for EDITING, which must differ between scenes; a "
                                       "simulation's come from StableIdSequence. Also the session's seed",
    "src/physics/jolt_jobs_adapter.h": "how long a start waits for the last session's jobs before giving up",
    "src/runtime/frame_pacer.cpp": "sleeps until the next frame",
    "src/runtime/frame_stats_channel.cpp": "measures frames",
    "src/runtime/input/input_manager.cpp": "stamps the frame's pump, outside the step; a step's window is "
                                           "that stamp and the accumulator (sim_clock.h), and a take holds the intents",
    "src/runtime/input/input_sources.h": "stamps device events as they arrive, outside the step",
    "src/runtime/runtime.h": "the last frame's time, for the next one's length",
    "src/runtime/runtime_frame.cpp": "the frame's length, which the accumulator turns into whole steps",
    "src/runtime/scripting/script_host.h": "how long an answer about a file on disk is kept",
    "src/runtime/scripting/script_watchdog.h": "stops a script that runs too long: that run is not "
                                               "reproducible, and it is said",
    "src/runtime/ui/game_ui.cpp": "presentation: the UI animates with the frame",
    "src/runtime/ui/game_ui.h": "presentation: the UI animates with the frame",
    "third_party/lua/src/loslib.c": "os.*: never opened in a game (openSafeLibs)",
}
NONDETERMINISM = (
    (re.compile(r'\bnowNs\s*\('), "wall-clock (hid::nowNs)"),
    (re.compile(r'\b(?:steady|system|high_resolution)_clock\b'), "wall-clock (std::chrono)"),
    (re.compile(r'\b(?:rand|srand|random|arc4random\w*|drand48)\s*\(|\bmt19937|\brandom_device\b'
                r'|\bstd::(?:ranges::)?shuffle\b|\bstd::\w+_distribution\b'), "RNG"),
    (re.compile(r'(?<![\w.>:])(?:std::|::)?(?:time|clock|gettimeofday|clock_gettime)\s*\(\s*(?:\)|NULL|nullptr|0|&|CLOCK)'),
     "wall-clock (C time)"),
    (re.compile(r'\bSDL_(?:GetTicks|GetPerformanceCounter|rand)\w*\s*\('), "SDL's clock or RNG"),
)


def rule_sim_determinism() -> Rule:
    r = Rule("DET-01", "simulation code reads no clock and no RNG",
             "src/runtime/docs/info.md — the gate's own limits table lists "
             "\"hid::nowNs() inside the fixed step\" as an open hazard.",
             "anything the tick reads that is not in the recorded input makes "
             "a replay, a rollback and a lockstep peer disagree — and the "
             "determinism gate only sees it if a tier happens to drive it.")
    sources = [f for f in tracked(*SIM_CODE) if f.endswith((".h", ".cpp", ".hpp", ".c"))]
    for rel in SIM_CLOCK_OK:          # an entry outliving its reason would let the next one in
        if rel not in sources or not any(rx.search(_STRIP.sub("", read(rel))) for rx, _ in NONDETERMINISM):
            r.findings.append(Finding(r.id, f"{rel}:unused",
                                      f"{rel} reads no clock or RNG: take it out of SIM_CLOCK_OK"))
    for rel in sources:
        if rel in SIM_CLOCK_OK:
            continue
        text = _STRIP.sub("", read(rel))
        for rx, what in NONDETERMINISM:
            if rx.search(text):
                r.findings.append(Finding(r.id, f"{rel}:{what}",
                                          f"{rel} reads {what} inside the simulation path"))
    return r


# What a library leaves open, and fills differently on a Mac and on Linux: which
# of two equal elements an unstable sort or a heap puts first, and the order an
# unordered container (or one ordered by a pointer) is walked in.
UNSTABLE = re.compile(r'\bstd::(?:ranges::)?(sort|partial_sort|nth_element|make_heap|push_heap|pop_heap|sort_heap|'
                      r'priority_queue)\b')
UNORDERED_DECL = re.compile(r'\bstd::(?:unordered_(?:multi)?(?:map|set)\s*<|(?:multi)?(?:map|set)\s*<\s*(?:const\s+)?'
                            r'[\w:]+\s*\*)')


# The reasons for code whose file another order holds (WO-124): move each into
# its file as a comment once that is done. (file, how the line starts) -> why.
SIM_ORDER_OK = {
    ("src/physics/jolt_provider.cpp", "std::sort(m_sensorNow.begin()"): "total: plain keys",
    ("src/physics/jolt_provider.cpp", "std::sort(local.begin()"): "total: two it leaves equal are the same bytes",
    ("src/runtime/input/input_manager.cpp", "for (auto it = m_elected.begin()"):
        "order-free: each is kept or dropped on its own",
}


def declared_after(text: str, at: int) -> str | None:
    """The name a declaration whose template list opens before `at` gives, or None."""
    depth, i = 1, at
    while i < len(text) and depth:
        depth += {"<": 1, ">": -1}.get(text[i], 0)
        i += 1
    m = re.match(r'\s*[&*]?\s*(\w+)\s*(?:[;={(,)]|$)', text[i:i + 120])
    return m.group(1) if m else None


def said(lines: list[str], at: int, word: str) -> bool:
    """`word` with a reason in the comment on line `at`, or in the comment block above it."""
    rx = re.compile(rf'//.*\b{word}: \S')
    if rx.search(lines[at]):
        return True
    while at > 0 and lines[at - 1].lstrip().startswith("//"):
        at -= 1
        if rx.search(lines[at]):
            return True
    return False


def rule_sim_order() -> Rule:
    r = Rule("DET-02", "simulation code leaves no order to the standard library",
             "docs/work/WO-143-determinism-guarantee.md — the Mac's and Linux's libraries order equal "
             "elements differently, as Jolt found with push_heap, and walk a hash map differently.",
             "the same game, the same input, another world on another OS. Sort with std::stable_sort, or "
             "say what makes the order total ('// total: ...'); walk a container with an order, or say why "
             "this walk's does not matter ('// order-free: ...').")
    sources = [f for f in tracked(*SIM_CODE) if f.endswith((".h", ".cpp", ".hpp")) and f.startswith("src/")]
    def unordered(text: str) -> dict[int, str]:
        """Where each unordered container is declared, and its name."""
        hits = ((m.start(), text.index("<", m.start()) + 1) for m in UNORDERED_DECL.finditer(text))
        return {start: name for start, at in hits if (name := declared_after(text, at))}

    texts = {rel: "\n".join(line.split("//", 1)[0] for line in read(rel).split("\n")) for rel in sources}
    declared = {rel: unordered(text) for rel, text in texts.items()}
    shared = {name for rel, d in declared.items() if rel.endswith((".h", ".hpp")) for name in d.values()}

    def is_unordered(rel: str, at: int, name: str, member: bool) -> bool:
        # The nearest declaration above decides (a local vector may have a map's
        # name), then any in the file (a class's members stand at its end), then
        # the file's own header, then any header's, for what is reached through
        # an object or named as a member.
        any_decl = re.compile(rf'[\w>&*]\s+[&*]?{name}\s*(?:[;={{\[]|$)', re.M)
        above = [m for m in any_decl.finditer(texts[rel], 0, at) if not texts[rel][:m.start() + 1].endswith("return")]
        if above:
            return any(n == name and above[-1].start() >= start
                       and ";" not in texts[rel][start:above[-1].start()] for start, n in declared[rel].items())
        if name in declared[rel].values():
            return True
        if any_decl.search(texts[rel]):
            return False
        head = Path(rel).with_suffix(".h").as_posix()
        if head != rel and head in texts and any_decl.search(texts[head]):
            return name in declared[head].values()
        return (member or name.startswith("m_")) and name in shared

    used = set()

    def excused(rel: str, line: str) -> bool:
        hit = {k for k in SIM_ORDER_OK if k[0] == rel and line.strip().startswith(k[1])}
        used.update(hit)
        return bool(hit)

    walks = re.compile(r'\bfor\s*\([^;{}]*?[^:]:(?!:)\s*([\w.\->()*]*?)(\w+)(?:\(\))?\s*\)'
                       r'|\bfor\s*\(\s*auto\s+\w+\s*=\s*([\w.\->]*?)(\w+)\.begin\(\)')
    for rel in sources:
        raw, text = read(rel).split("\n"), texts[rel]
        for m in UNSTABLE.finditer(text):
            n = text.count("\n", 0, m.start())
            if not said(raw, n, "total") and not excused(rel, raw[n]):
                r.findings.append(Finding(r.id, f"{rel}:{m.group(1)}:{raw[n].strip()[:60]}",
                                          f"{rel}:{n + 1} std::{m.group(1)} with no '// total:' reason"))
        for m in walks.finditer(text):
            n, name = text.count("\n", 0, m.start()), m.group(2) or m.group(4)
            if (is_unordered(rel, m.start(), name, bool(m.group(1) or m.group(3)))
                    and not said(raw, n, "order-free") and not excused(rel, raw[n])):
                r.findings.append(Finding(r.id, f"{rel}:walk:{raw[n].strip()[:60]}",
                                          f"{rel}:{n + 1} walks '{name}', which has no order of its own"))
    for rel, start in sorted(set(SIM_ORDER_OK) - used):
        r.findings.append(Finding(r.id, f"{rel}:unused:{start}", f"{rel} has no line '{start}': drop it from SIM_ORDER_OK"))
    return r


# C-callable headers. A kit compiles these with a C compiler, or with a
# different C++ standard library, so anything they pull in is part of the ABI.
C_ABI_HEADERS = ("include/engine/engine_api.h",
                 "include/engine/engine_api_table.h",
                 "include/engine/engine_api_client.h",
                 "include/engine/addon_protocol.h",
                 "include/engine/contract.h")


def rule_c_abi_header_purity() -> Rule:
    r = Rule("HDR-01", "the C ABI headers pull in nothing of ours",
             "docs/architecture/extension-model.md — the C ABI exists so a kit "
             "needs no engine headers and no matching toolchain.",
             "a third-party or internal include in these headers drags the "
             "engine's build configuration into every kit, which is the "
             "coupling the flat C surface was built to remove.")
    for rel in C_ABI_HEADERS:
        if not (REPO / rel).exists():
            continue
        q, a = includes(rel)
        for inc in a:
            tp = third_party_of(inc)
            if tp:
                r.findings.append(Finding(r.id, f"{rel}:<{inc}>",
                                          f"{Path(rel).name} includes {tp} (<{inc}>)"))
        for inc in q:
            tgt = resolve(inc)
            if tgt and tgt.startswith("src/"):
                r.findings.append(Finding(r.id, f"{rel}:{inc}",
                                          f"{Path(rel).name} includes engine-internal {inc}"))
    return r


def rule_bx_creep() -> Rule:
    r = Rule("RHI-01", "bgfx's math library does not spread further",
             "docs/rhi/evidence-coupling.md — \"the bx problem is a different "
             "project\"; WO-090 replaces bgfx, not bx.",
             "check_gpu_seam.py deliberately ignores bx, because bx is MATH and "
             "not graphics. That is right, and it leaves the second bgfx-family "
             "dependency ungated — while bx::Vec3 and bx::Quaternion are already "
             "inside Transform, PrevTransform and RigidBody, which are hashed "
             "into engine_abi::componentLayoutHash. So bx is not merely a "
             "library choice any more: it is part of the frozen kit ABI, and "
             "every new use outside the renderer widens what a future swap has "
             "to break. New uses should be a decision, not a default.")
    for rel in tracked("src/*", "include/*"):
        if not rel.endswith(SRC_EXT) or rel.startswith("src/render/"):
            continue
        _, angled = includes(rel)
        for inc in angled:
            if inc.startswith("bx/"):
                r.findings.append(Finding(r.id, rel,
                                          f"{rel} includes <{inc}> (bgfx's math library)",
                                          "info"))
                break
    return r


# ── OS-01: an unknown OS is a compile error, not silently POSIX ──────────────
# An `#else` after an OS check decides what EVERY OTHER OS gets. In core code it
# used to be POSIX (mmap, pthread, dlopen), so a new port compiled and then did
# the wrong thing. The rule: such an `#else` is either `#error "port: …"` — one
# line of the port's to-do list — or says `// any OS: <why>` on the same line,
# because it really is a fallback that suits any OS. See src/core/os_family.h.
OS_MACRO = re.compile(r"\b(_WIN32|_WIN64|__APPLE__|__MACH__|__linux__|__unix__|__ANDROID__|"
                      r"__FreeBSD__|__EMSCRIPTEN__|ENGINE_OS_\w+|SDL_PLATFORM_\w+|TARGET_OS_\w+)\b")
OS_RULE_ROOTS = ("src/core/", "src/runtime/")
PORTING_DOC = "docs/process/porting.md"
_PP = re.compile(r"^\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)$")
_PORT_ERR = re.compile(r'^\s*#\s*error\s+"port:\s*([^"]+)"')


def os_chains(text: str):
    """(else_line_no, if_condition, else_ok) for each `#else` of an OS chain."""
    lines = text.splitlines()
    stack, out = [], []
    for i, line in enumerate(lines):
        m = _PP.match(line)
        if not m:
            continue
        kind, rest = m.group(1), m.group(2)
        if kind in ("if", "ifdef", "ifndef"):
            stack.append({"os": bool(OS_MACRO.search(rest)), "cond": rest.strip(), "else": None})
        elif kind == "elif" and stack:
            stack[-1]["os"] |= bool(OS_MACRO.search(rest))
        elif kind == "else" and stack:
            nxt = next((l for l in lines[i + 1:] if l.strip()), "")
            ok = "any OS:" in rest or bool(re.match(r"\s*#\s*error\b", nxt))
            stack[-1]["else"] = (i + 1, ok)
        elif kind == "endif" and stack:
            c = stack.pop()
            if c["os"] and c["else"]:
                out.append((c["else"][0], c["cond"], c["else"][1]))
    return out


def porting_items() -> list[tuple[str, str]]:
    """Every `#error "port: …"` in the tree: (file, what the port must provide)."""
    items = []
    for rel in tracked("src/*", "include/*"):
        if not rel.endswith(SRC_EXT):
            continue
        for line in read(rel).splitlines():
            m = _PORT_ERR.match(line)
            if m:
                items.append((rel, m.group(1).strip()))
    return sorted(set(items))


def render_porting() -> str:
    items = porting_items()
    out = ["---", "status: reference", "---",
           "# Porting checklist",
           "",
           "<!-- GENERATED by scripts/engine_audit.py --write-porting — do not edit.",
           "     Rule OS-01 fails when this file is out of date. -->",
           "",
           "What a new OS must implement before the engine builds on it. Every line is",
           "an `#error \"port: …\"` in the source, so an unlisted OS fails to compile",
           "with this list instead of compiling and misbehaving. Windows, macOS and",
           "Linux implement all of it. An OS that really is POSIX-family is one line in",
           "`src/core/os_family.h`.",
           "",
           f"**{len(items)} item(s)**",
           "",
           "| file | the port must provide |",
           "|---|---|"]
    out += [f"| `{f}` | {what} |" for f, what in items]
    return "\n".join(out) + "\n"


THREAD_START = re.compile(r"std::(?:thread|jthread)\s*[({]|std::async\s*\(")


def rule_threads_start_in_one_place() -> Rule:
    r = Rule("THREAD-01", "the engine starts threads in one place",
             "src/core/thread_start.h; src/core/os (os::startThread).",
             "a thread started anywhere else gets the OS's default stack (512 KB "
             "on a macOS secondary thread, 8 MB on Linux) and no scheduling class; "
             "a std::thread's bookkeeping is also freed by the system's C++ "
             "library, which a shared-library build aborts on (eng_shared_test).")
    for rel in tracked("src/*"):
        if not rel.endswith(SRC_EXT) or rel == "src/core/thread_start.h":
            continue
        for n, line in enumerate(read(rel).splitlines(), 1):
            code = line.split("//", 1)[0]
            if THREAD_START.search(code):
                r.findings.append(Finding(r.id, f"{rel}:{code.strip()[:60]}",
                    f"{rel}:{n} starts a thread directly — use engine::threads::start"))
    return r


def rule_unknown_os_is_an_error() -> Rule:
    r = Rule("OS-01", "an unknown OS is a compile error, not silently POSIX",
             "src/core/os_family.h; docs/work/WO-006.",
             "a bare `#else` after an OS check hands every unlisted OS that "
             "branch. When the branch is mmap/pthread/dlopen, a port compiles "
             "and then does the wrong thing, with no list of what to write.")
    for rel in tracked("src/*"):
        if not rel.endswith(SRC_EXT) or not rel.startswith(OS_RULE_ROOTS):
            continue
        seen: dict[str, int] = {}
        for line_no, cond, ok in os_chains(read(rel)):
            if ok:
                continue
            # Stable across line moves: file + condition (+ ordinal if repeated).
            seen[cond] = seen.get(cond, 0) + 1
            key = f"{rel}:#if {cond}" + (f" #{seen[cond]}" if seen[cond] > 1 else "")
            r.findings.append(Finding(r.id, key,
                f"{rel}:{line_no} bare #else after `#if {cond}` — make it "
                f"`#error \"port: …\"` or mark it `// any OS: <why>`"))
    if read(PORTING_DOC) != render_porting():
        r.findings.append(Finding(r.id, PORTING_DOC,
            f"{PORTING_DOC} is out of date — run: python3 scripts/engine_audit.py --write-porting"))
    return r


# ── OS-02: only src/core/os talks to the operating system ───────────────────
# The engine asks the OS through src/core/os (memory, the allocator's lock,
# thread classes and stacks, shared libraries, the executable, child processes,
# sleep), implemented once per family. Windows and input are the platform
# backends' (src/runtime/platform, over SDL3). Anywhere else an OS
# header is a direct OS call: the job system, the allocator or a tool that one
# port has and the next does not (WO-021).
OS_HEADER = re.compile(
    r"^\s*#\s*(?:include|import)\s*<("
    r"windows\.h|windowsx\.h|winsock2?\.h|ws2tcpip\.h|process\.h|io\.h|direct\.h|"
    r"shlobj\.h|shellapi\.h|dwmapi\.h|avrt\.h|timeapi\.h|mmsystem\.h|"
    r"unistd\.h|pthread\.h|pthread/[^>]+|sys/[^>]+|dlfcn\.h|fcntl\.h|spawn\.h|"
    r"dirent\.h|termios\.h|poll\.h|netdb\.h|netinet/[^>]+|arpa/[^>]+|"
    r"mach/[^>]+|mach-o/[^>]+|libproc\.h|os/[^>]+|dispatch/[^>]+|crt_externs\.h|"
    r"CoreFoundation/[^>]+|Foundation/[^>]+|AppKit/[^>]+|Cocoa/[^>]+|IOKit/[^>]+|"
    r"Carbon/[^>]+|QuartzCore/[^>]+|Metal/[^>]+|objc/[^>]+|"
    r"X11/[^>]+|xcb/[^>]+|wayland-[^>]+|android/[^>]+|emscripten[^>]*"
    r")>")
# Where an OS header belongs, each with why. A path ending in "/" is a directory.
OS_ALLOWED = {
    "src/core/os/": "the OS layer itself",
    "src/runtime/platform/": "the window and input backends (SDL3, native "
                             "title bar and HDR surface): the windowing layer itself",
    "src/render/metal_layer_macos.mm": "a CAMetalLayer on the engine's window for the wgpu and "
                                       "librhi renderers: each presents into a layer it is given, "
                                       "where bgfx makes its own (WO-146, WO-090)",
    "src/render/renderer/d3d12_messages.cpp": "D3D12's debug-layer callback (ENGINE_GPU_DEBUG): a "
                                              "graphics API's COM interface, which <d3d12.h> needs "
                                              "<windows.h> for; no OS call (WO-157)",
    "include/engine/addon_protocol.h": "compiled into addon processes, not the engine: "
                                       "binary stdio on Windows (_setmode)",
}


def os_header_allowed(rel: str) -> bool:
    return any(rel.startswith(p) if p.endswith("/") else rel == p for p in OS_ALLOWED)


def rule_only_core_os_talks_to_the_os() -> Rule:
    r = Rule("OS-02", "only src/core/os talks to the operating system",
             "src/core/os/os_system.h, os_memory.h; docs/work/WO-021.",
             "an OS header outside the OS layer is a direct OS call: code that "
             "builds on the OSes it was written on and is a rewrite on the next. "
             "modules/ are providers beside the engine, outside this rule.")
    for rel in tracked("src/*", "include/*"):
        if not rel.endswith(SRC_EXT) or os_header_allowed(rel):
            continue
        for n, line in enumerate(read(rel).splitlines(), 1):
            m = OS_HEADER.match(line)
            if m:
                r.findings.append(Finding(r.id, f"{rel}:<{m.group(1)}>",
                    f"{rel}:{n} includes <{m.group(1)}> — call src/core/os instead"))
    return r


# ── CAM-01: every view and projection is built in ONE place ─────────────────
# WO-033: four cameras each called bx::mtxLookAt / mtxProj / mtxOrtho with bx's
# default LEFT handedness over a right-handed world, and the image was mirrored.
# render/view_math.h is now the only caller, so they cannot disagree again.
_BX_CAMERA = re.compile(r"\bbx::mtx(LookAt|Proj|ProjInf|Ortho)\s*\(")
VIEW_MATH = "src/render/view_math.h"


def rule_one_camera_convention() -> Rule:
    r = Rule("CAM-01", "every view and projection goes through render/view_math.h",
             "src/render/view_math.h; docs/work/WO-033.",
             "a camera that builds its own matrix picks its own handedness. Two "
             "choices is a mirror: the engine rendered every scene flipped "
             "left-to-right, and grew sign compensations in the editor camera "
             "and the cull state instead of noticing.")
    for rel in tracked("src/*", "include/*"):
        if not rel.endswith(SRC_EXT) or rel == VIEW_MATH:
            continue
        if _BX_CAMERA.search(_STRIP.sub("", read(rel))):
            r.findings.append(Finding(r.id, rel,
                f"{rel} builds a view/projection with bx directly — use viewmath:: ({VIEW_MATH})"))
    return r


# ── IMP-01: Assimp's types live only in the Assimp front end ────────────────
# WO-013: every mesh format now cooks through ImportedScene, and the cook stack
# past src/assets/import/frontend_assimp.* never sees an aiScene. What remains
# is baselined debt with a known end: the runtime importers and the async
# loader's source parse (WO-018), clip_library's cook-on-bind (WO-016), and
# animation's Assimp-typed helpers (WO-015). New Assimp includes anywhere else
# fail the gate.
def rule_assimp_only_in_front_end() -> Rule:
    r = Rule("IMP-01", "Assimp is included only by the Assimp import front end",
             "docs/plans/imported-scene.md §2; src/assets/import/frontend_assimp.h.",
             "one parser's types past its front end means that format's quirks "
             "reach code every format shares, and a new format is a copy of the "
             "old path again: the problem ImportedScene exists to end.")
    for rel in tracked("src/*", "include/*"):
        if not rel.endswith(SRC_EXT) or Path(rel).name.startswith("frontend_assimp"):
            continue
        _, angled = includes(rel)
        if any(inc.startswith("assimp/") for inc in angled):
            r.findings.append(Finding(r.id, rel, f"{rel} includes Assimp outside the Assimp front end"))
    return r


def rule_doc_coverage() -> Rule:
    r = Rule("DOC-01", "every directory of code is covered by some document",
             "docs/process/engineering-standards.md §1 — staleness is checked "
             "against `covers:`, so uncovered code is code the contract cannot "
             "see.",
             "a subsystem no doc claims has no tier, no staleness check and no "
             "test evidence requirement — it is invisible to the whole "
             "maturity ladder rather than rated low by it.")
    covers: list[str] = []
    for rel in tracked("*.md"):
        text = read(rel)
        if not text.startswith("---"):
            continue
        fm = text.split("---", 2)[1] if text.count("---") >= 2 else ""
        if "covers:" not in fm:
            continue
        for line in fm.split("covers:", 1)[1].splitlines()[1:]:
            m = re.match(r'\s+-\s+(\S+)', line)
            if not m:
                break
            covers.append(m.group(1).rstrip("/"))
    # as_posix: `covers:` entries use "/", and str(Path) is "\\" on Windows, where
    # every directory read as uncovered (48 findings, Windows CI, WO-038).
    dirs = {Path(p).parent.as_posix() for p in tracked("src/*") if p.endswith(SRC_EXT)}
    for d in sorted(dirs):
        if not any(d == c or d.startswith(c + "/") for c in covers):
            r.findings.append(Finding(r.id, d, f"{d} is covered by no document"))
    return r


# ── PROV-01 / PROV-02: providers are kept apart (WO-087, DR-0037) ───────────
# Each provider's manifest (<kind>-<name>.provider.json) lists its own files
# ("files": paths or directories, relative to the manifest) and the headers it
# shares as its kind's contract ("shares"). The build's provider list
# (src/plugins/stock_providers.cpp) is not a provider: it names them all.
PROVIDER_LIST_FILES = ("src/plugins/stock_providers.cpp", "src/plugins/stock_plugins.h")


def provider_files() -> tuple[dict[str, str], set[str]]:
    """{file: provider id} for every provider's own files, and the shared set.
    The most specific claim wins: a file a manifest lists by name belongs to it
    even when another lists its directory (renderer-none's renderer_null.h
    inside forward-bgfx's src/render/)."""
    owner: dict[str, tuple[int, str]] = {}
    shared: set[str] = set()
    src = tracked("src/*")
    for m in tracked("src/*.provider.json"):
        try:
            j = json.loads(read(m))
        except ValueError:
            continue
        pid = f"{j.get('kind', '?')} '{j.get('name', '?')}'"
        base = os.path.dirname(m)
        for f in j.get("files", []):
            path = os.path.normpath(os.path.join(base, f))
            if f.endswith("/"):
                for rel in src:
                    if rel.startswith(path + "/") and rel.endswith(SRC_EXT):
                        if owner.get(rel, (-1, ""))[0] < len(path):
                            owner[rel] = (len(path), pid)
            else:
                owner[path] = (10_000, pid)
        for f in j.get("shares", []):
            shared.add(os.path.normpath(os.path.join(base, f)))
    return {k: v[1] for k, v in owner.items()}, shared


def rule_providers_apart() -> Rule:
    r = Rule("PROV-01", "a provider never includes another provider's files",
             "docs/plans/provider-selection.md §6; provider-abi.md rule 9; DR-0037.",
             "swapping one provider must never drag another with it. Anything "
             "that crosses providers goes through a service the engine owns "
             "(core/debug_draw.h for debug shapes), never another provider's header.")
    owner, shared = provider_files()
    for rel, pid in sorted(owner.items()):
        q, _ = includes(rel)
        for inc in q:
            tgt = resolve(inc)
            if not tgt or tgt in shared or tgt in PROVIDER_LIST_FILES:
                continue
            other = owner.get(tgt)
            if other and other != pid:
                r.findings.append(Finding(r.id, f"{rel}:{inc}",
                    f"{rel} (the {pid} provider) includes {inc}, the {other} provider's"))
    return r


# The runtime's internals and the tools: a provider is given what it needs
# (providers::ProviderContext) and reaches the engine's core services, never these.
PROVIDER_FORBIDDEN = ("src/runtime/runtime.h", "src/editor/", "src/tools/")


def rule_providers_reach_no_internals() -> Rule:
    r = Rule("PROV-02", "a provider reaches no runtime internals",
             "src/runtime/provider_registry.h (ProviderContext); WO-087.",
             "a provider that includes the runtime can reach every subsystem in "
             "it, which is CryEngine's gEnv by another name: every module "
             "coupled to every other through one object.")
    owner, _ = provider_files()
    for rel, pid in sorted(owner.items()):
        q, _ = includes(rel)
        for inc in q:
            tgt = resolve(inc) or ""
            if any(tgt == f or (f.endswith("/") and tgt.startswith(f)) for f in PROVIDER_FORBIDDEN):
                r.findings.append(Finding(r.id, f"{rel}:{inc}",
                    f"{rel} (the {pid} provider) includes {inc}: take it through the ProviderContext"))
    return r


# ── KIT-01: what kits and providers include reaches no flecs (WO-073) ──────
# The ECS is core and stays flecs inside (DR-0029); what kits, providers and
# games see is the engine's own world, eng_world.h (DR-0028). Followed through
# our own headers, because the coupling is the same whether a file names
# <flecs.h> or reaches it through runtime/plugin.h. Today's are the baseline,
# and it only shrinks: a provider or kit header moved onto the C API leaves it.
KIT_FACING = ("include/engine/", "include/eng/", "src/plugins/", "samples/combat_c/")


def flecs_chain(rel: str, memo: dict[str, list[str] | None], stack: set[str]) -> list[str] | None:
    """The include chain from rel to flecs, through files in this repo; None if none."""
    if rel in memo:
        return memo[rel]
    if rel in stack:          # a cycle is LAYER-03's business; here it reaches nothing new
        return None
    stack.add(rel)
    q, a = includes(rel)
    found: list[str] | None = None
    for inc in a:
        if third_party_of(inc) == "flecs":
            found = [f"<{inc}>"]
            break
    if found is None:
        here = Path(rel).parent.as_posix()
        for inc in q + a:
            # A quoted include is looked for beside the file first, as the
            # compiler does; resolve() alone misses "audio_plugin.h" from
            # src/plugins/audio_impl.cpp.
            local = os.path.normpath(f"{here}/{inc}").replace("\\", "/")
            tgt = local if inc in q and (REPO / local).is_file() else resolve(inc)
            if not tgt or tgt == rel:
                continue
            sub = flecs_chain(tgt, memo, stack)
            if sub is not None:
                found = [tgt] + sub
                break
    stack.discard(rel)
    memo[rel] = found
    return found


def rule_kits_see_no_flecs() -> Rule:
    r = Rule("KIT-01", "kit-facing code reaches no flecs",
             "docs/plans/engine-api.md §9 step 3; DR-0028, DR-0029; WO-073.",
             "a kit or provider that sees flecs is built against the engine's "
             "insides: it breaks when the ECS's version or layout moves, and it "
             "cannot be written in C, loaded from another language, or kept when "
             "the world behind eng_world.h changes.")
    memo: dict[str, list[str] | None] = {}
    for rel in tracked(*KIT_FACING):
        if not rel.endswith(SRC_EXT):
            continue
        chain = flecs_chain(rel, memo, set())
        if chain is not None:
            r.findings.append(Finding(r.id, rel, f"{rel} reaches flecs: " + " -> ".join(chain)))
    return r


# ── HDR-02: the engine's API headers include only each other and the standard
# library (WO-095). include/eng/ is what a C module, a C++ kit through eng.hpp
# and every language binding compile against with nothing else on the path;
# one include beyond it (an engine header, flecs, a third party) is a build
# failure for them, or worse, a quiet second definition. Not baselinable.
STD_HEADERS = frozenset("""
    stddef.h stdint.h stdbool.h string.h stdlib.h limits.h float.h
    cstddef cstdint cstdio cstring cstdlib climits cfloat exception
    memory new string type_traits utility vector array initializer_list
""".split())


def rule_api_headers_self_contained() -> Rule:
    r = Rule("HDR-02", "include/eng/ includes only include/eng/ and the standard library",
             "docs/plans/engine-api.md §8; DR-0028; WO-095.",
             "a module or kit is built with only include/ on its path: an include "
             "outside include/eng/ breaks its build, or pulls the engine's "
             "insides into a kit that must not see them.",
             baselinable=False)
    for rel in tracked("include/eng/"):
        if not rel.endswith(SRC_EXT):
            continue
        q, a = includes(rel)
        for inc in q:
            # Normalised, so "../../src/x.h" (a real file) is not inside.
            tgt = os.path.normpath(f"include/eng/{inc}").replace("\\", "/")
            if not (tgt.startswith("include/eng/") and (REPO / tgt).is_file()):
                r.findings.append(Finding(r.id, f"{rel}:{inc}",
                                          f"{rel} includes \"{inc}\", which is not in include/eng/"))
        for inc in a:
            tgt = os.path.normpath(f"include/{inc}").replace("\\", "/")
            if tgt.startswith("include/eng/") and (REPO / tgt).is_file():
                continue
            if inc not in STD_HEADERS:
                r.findings.append(Finding(r.id, f"{rel}:<{inc}>",
                                          f"{rel} includes <{inc}>: neither include/eng/ nor the standard "
                                          "library headers this rule allows"))
    return r


# ── RHI-02: the RHI stands alone (WO-057, DR-0012) ───────────────────────────
# modules/rhi/ is a library for more than this engine, and independence that is
# only intended decays: one engine include added to fix one compile error and it
# is engine code again. So, from both sides, and not baselinable:
#   inside   no include reaches outside modules/rhi/ (an engine header, bgfx,
#            bx, bimg, anything of the repository's), and its CMake names no
#            engine target and no path outside itself;
#   outside  engine code includes the RHI as <rhi/...> (its public headers),
#            never its src/, and no CMake file reaches into modules/rhi/src or
#            modules/rhi/include: the engine consumes the installed package.
RHI_DIR = "modules/rhi/"
RHI_FOREIGN = ("bgfx/", "bx/", "bimg/", "eng/", "engine/")
_RHI_CMAKE_BANNED = (
    (re.compile(r"\$\{CMAKE_SOURCE_DIR\}|\$\{CMAKE_BINARY_DIR\}"),
     "CMAKE_SOURCE_DIR/CMAKE_BINARY_DIR (the engine's root when configured inside it)"),
    (re.compile(r"(^|[\s\"/])\.\./"), "a path that climbs out of modules/rhi/"),
    (re.compile(r"\b(bgfx|bx|bimg|flecs\w*|assetlib|engine_\w+|engine::\w+|Jolt)\b"), "an engine target"),
)


def rule_rhi_stands_alone() -> Rule:
    r = Rule("RHI-02", "the RHI library includes nothing of the engine's, and the engine only its public headers",
             "DR-0012; WO-057; WO-090 (librhi).",
             "the RHI is meant for other projects and developers; an engine, "
             "bgfx or bx include makes it engine code that cannot be built, "
             "tested or shipped without the engine, and an engine file reaching "
             "into its src/ makes its internals an API nobody declared.",
             baselinable=False)
    for rel in tracked(RHI_DIR):
        name = Path(rel).name
        if name == "CMakeLists.txt" or rel.endswith((".cmake", ".cmake.in")):
            text = _HASH_COMMENT.sub("", read(rel))
            for pat, what in _RHI_CMAKE_BANNED:
                m = pat.search(text)
                if m:
                    r.findings.append(Finding(r.id, f"{rel}:{m.group(0).strip()}",
                                              f"{rel} uses {what}: \"{m.group(0).strip()}\""))
            continue
        if not rel.endswith(SRC_EXT):
            continue
        q, a = includes(rel)
        here = Path(rel).parent.as_posix()
        for inc in q + a:
            if inc.startswith(RHI_FOREIGN):
                r.findings.append(Finding(r.id, f"{rel}:{inc}", f"{rel} includes {inc}, which is not the RHI's"))
                continue
            # A quoted include is found beside the file or on the RHI's own
            # paths; anything that lands outside modules/rhi/ is foreign.
            cands = [f"{here}/{inc}", f"{RHI_DIR}include/{inc}", f"{RHI_DIR}src/{inc}"] if inc in q else \
                    [f"{RHI_DIR}include/{inc}"]
            if any(os.path.normpath(c).replace("\\", "/").startswith(RHI_DIR) and (REPO / c).is_file()
                   for c in cands):
                continue
            outside = os.path.normpath(f"{here}/{inc}").replace("\\", "/")
            if inc in q and not outside.startswith(RHI_DIR) and (REPO / outside).is_file():
                r.findings.append(Finding(r.id, f"{rel}:{inc}", f"{rel} includes {inc}, outside modules/rhi/"))
            elif resolve(inc):
                r.findings.append(Finding(r.id, f"{rel}:{inc}",
                                          f"{rel} includes {inc}, which resolves to the engine's {resolve(inc)}"))
    # Only files that name the RHI's paths can break the outside half: one
    # git grep finds them, instead of reading every tracked file (2.7 s).
    named = [p for p in git("grep", "-l", "-E", r"modules/rhi|rhi/(src|include)/", "--", ".").split("\n") if p]
    for rel in named:
        if rel.startswith(RHI_DIR):
            continue
        if Path(rel).name == "CMakeLists.txt" or rel.endswith(".cmake"):
            m = re.search(r"modules/rhi/(src|include)\b", _HASH_COMMENT.sub("", read(rel)))
            if m:
                r.findings.append(Finding(r.id, f"{rel}:{m.group(0)}",
                                          f"{rel} reaches into {m.group(0)}: consume the installed rhi package"))
        elif rel.endswith(SRC_EXT):
            q, a = includes(rel)
            for inc in q + a:
                landed = os.path.normpath(f"{Path(rel).parent.as_posix()}/{inc}").replace("\\", "/")
                if "modules/rhi/" in inc or inc.startswith("rhi/src/") or \
                        (inc in q and landed.startswith(RHI_DIR)):
                    r.findings.append(Finding(r.id, f"{rel}:{inc}",
                                              f"{rel} includes {inc}: the RHI is included as <rhi/...>"))
    return r


# The editor's files: its own and every src/editor file they include.
_GPU_NAMES = re.compile(r'\b(bgfx|gpu)::')
_GPU_HEADERS = ("render/gpu", "gpu.h", "gpu_backend.h", "gpu_bgfx.h")


def libgui_editor_files() -> list[str]:
    todo = [p for p in tracked("src/editor/libgui/*") if p.endswith(SRC_EXT)]
    seen: set[str] = set()
    while todo:
        rel = todo.pop()
        if rel in seen:
            continue
        seen.add(rel)
        q, _ = includes(rel)
        here = str(Path(rel).parent)
        for inc in q:
            tgt = resolve(inc)
            if not tgt and (REPO / here / inc).exists():
                tgt = f"{here}/{inc}"
            if tgt and tgt.startswith("src/editor/") and tgt not in seen:
                todo.append(tgt)
    return sorted(seen)


_IMGUI = re.compile(r'#\s*include\s*[<"](imgui|ImGuizmo)|\bImGui(zmo)?::|\bIMGUI_')


def rule_one_editor_ui() -> Rule:
    r = Rule("UI-03", "one editor UI: no ImGui anywhere",
             "docs/work/WO-106; DR-0045 (the editor UI is libgui only).",
             "a second UI library is a second copy of every panel, and the copy "
             "that is not the default is the one that drifts. ImGui was removed "
             "with its submodule; a file that brings it back fails here before "
             "it fails to build.")
    for rel in tracked("src/*", "include/*", "modules/*", "samples/*", "tests/*"):
        if not rel.endswith(SRC_EXT):
            continue
        if _IMGUI.search(_STRIP.sub("", read(rel))):
            r.findings.append(Finding(r.id, rel, f"{rel} uses ImGui"))
    return r


_GLFW = re.compile(r"glfw", re.I)


def rule_one_window_backend() -> Rule:
    r = Rule("PLAT-01", "one window backend: nothing names GLFW",
             "docs/work/WO-103 (GLFW removed; SDL3 is the only window backend).",
             "a second window backend is every platform change written twice "
             "and built twice, and the copy that is not the default is the one "
             "that drifts. GLFW was removed with its submodule; a file that "
             "names it again, in code or in a comment that still describes it, "
             "fails here.",
             baselinable=False)
    for rel in tracked("src/*", "include/*", "modules/*", "samples/*", "cmake/*"):
        if _GLFW.search(read(rel)):
            r.findings.append(Finding(r.id, rel, f"{rel} names GLFW"))
    return r


_OLD_SDK = re.compile(r'^\s*#\s*include\s*[<"]engine/engine\.h[>"]', re.M)


def rule_old_sdk_header() -> Rule:
    r = Rule("API-01", "nothing new includes the deprecated <engine/engine.h>",
             "DR-0046 (one boundary); docs/work/WO-156 (the header retired).",
             "the header includes the engine's private headers, so whatever "
             "includes it reaches the engine's insides, flecs included: a third "
             "boundary beside the C API and the kit ABI, and not a real one. "
             "Today's users are accepted debt until WO-156 moves them to "
             "<eng/engine.h>; a new one fails here.")
    for rel in tracked("src/*", "modules/*", "samples/*", "tests/*", "sdk_sample_game(cpp)/*"):
        if rel.endswith(SRC_EXT) and _OLD_SDK.search(_STRIP.sub("", read(rel))):
            r.findings.append(Finding(r.id, rel, f"{rel} includes <engine/engine.h>"))
    return r


def rule_editor_holds_no_gpu_handle() -> Rule:
    r = Rule("UI-02", "the libgui editor names no bgfx and no gpu:: handle",
             "docs/contracts/renderer-provider.md (The editor, contract 7); "
             "docs/work/WO-099 slice 4 (WO-100 folded in).",
             "the editor draws through the renderer behind the contract: its "
             "views are editor-viewport surfaces and its UI is UI lists. A bgfx "
             "or gpu:: name in it ties the editor to one renderer again, and it "
             "breaks on any other.",
             baselinable=False)
    for rel in libgui_editor_files():
        q, a = includes(rel)
        for inc in a + q:
            if third_party_of(inc) == "bgfx" or inc.startswith(_GPU_HEADERS) or \
                    Path(inc).name in _GPU_HEADERS[1:]:
                r.findings.append(Finding(r.id, f"{rel}:{inc}", f"{rel} includes {inc}"))
        text = _STRIP.sub(lambda m: re.sub(r'[^\n]', ' ', m.group(0)), read(rel))
        for name in sorted(set(m.group(0) for m in _GPU_NAMES.finditer(text))):
            r.findings.append(Finding(r.id, f"{rel}:{name}", f"{rel} names {name}"))
    return r


RULES = (rule_core_purity, rule_editor_isolation, rule_game_ui_is_not_the_editors, rule_one_editor_ui, rule_one_window_backend, rule_old_sdk_header, rule_editor_holds_no_gpu_handle, rule_declared_edges,
         rule_acyclic_modules, rule_render_world_purity, rule_import_format_purity, rule_abi_group_wiring, rule_abi_offsets_tile,
         rule_abi_compat_coverage, rule_component_hash_membership,
         rule_fuzz_corpus, rule_tests_registered, rule_sim_determinism, rule_sim_order,
         rule_c_abi_header_purity, rule_bx_creep, rule_unknown_os_is_an_error,
         rule_only_core_os_talks_to_the_os,
         rule_threads_start_in_one_place,
         rule_one_camera_convention, rule_assimp_only_in_front_end,
         rule_doc_coverage, rule_providers_apart, rule_providers_reach_no_internals,
         rule_kits_see_no_flecs, rule_api_headers_self_contained,
         rule_rhi_stands_alone)

# The checks that already exist as their own scripts. The farm wants ONE entry
# point, and duplicating these here would mean two definitions of the same rule
# drifting apart — so they are invoked, not reimplemented.
EXTERNAL = (("EXT-GPU", "scripts/check_gpu_seam.py",
             "nothing outside the renderer names a graphics API"),
            ("EXT-STD", "scripts/check_std_includes.py",
             "no std:: use without the header that provides it"),
            ("EXT-DOC", "scripts/engine_doctor.py",
             "the document contract (tiers, staleness, bug ledger)"))


def run_external() -> list[tuple[str, str, int, str]]:
    out = []
    for rid, script, title in EXTERNAL:
        if not (REPO / script).exists():
            continue
        args = [sys.executable, str(REPO / script)]
        if script.endswith("engine_doctor.py"):
            args.append("check")
        p = subprocess.run(args, capture_output=True, text=True, check=False)
        out.append((rid, title, p.returncode, (p.stdout + p.stderr).strip()))
    return out


# ── Baseline ─────────────────────────────────────────────────────────────────
def load_baseline() -> dict:
    if not BASELINE.exists():
        return {"findings": {}}
    try:
        return json.loads(BASELINE.read_text())
    except (OSError, json.JSONDecodeError):
        return {"findings": {}}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true",
                    help="exit non-zero on findings not in the baseline")
    ap.add_argument("--json", metavar="PATH", help="write the full report as JSON")
    ap.add_argument("--sqlite", metavar="DB",
                    help="append the report to a farm results database")
    ap.add_argument("--run-id", type=int, default=None,
                    help="run(id) to attach SQLite rows to (farm schema §5.2)")
    ap.add_argument("--update-baseline", action="store_true",
                    help="accept every current finding as existing debt")
    ap.add_argument("--list-debt", action="store_true",
                    help="print only the accepted (baseline) findings")
    ap.add_argument("--with-external", action="store_true",
                    help="also run the doctor, gpu-seam and std-include checks")
    ap.add_argument("--write-porting", action="store_true",
                    help=f"regenerate {PORTING_DOC} from the #error \"port: …\" lines")
    args = ap.parse_args()

    if args.write_porting:
        (REPO / PORTING_DOC).write_text(render_porting())
        print(f"engine_audit: wrote {PORTING_DOC} ({len(porting_items())} item(s))")
        return 0

    rules = [fn() for fn in RULES]
    baseline = load_baseline()
    # A rule that cannot be baselined ignores the file even if someone edits
    # its findings in by hand.
    hard = {r.id for r in rules if not r.baselinable}
    accepted = {r: set(s) for r, s in baseline.get("findings", {}).items() if r not in hard}

    if args.update_baseline:
        payload = {
            "generated": datetime.datetime.now(datetime.timezone.utc)
                                 .isoformat(timespec="seconds"),
            "commit": git("rev-parse", "HEAD").strip(),
            "note": "Accepted architectural debt. The gate fails on findings "
                    "NOT listed here; shrinking this file is the cleanup, and "
                    "nothing may be added to it without a reason in the commit.",
            "findings": {r.id: sorted(f.signature for f in r.findings)
                         for r in rules if r.findings and r.baselinable},
        }
        BASELINE.write_text(json.dumps(payload, indent=2) + "\n")
        n = sum(len(v) for v in payload["findings"].values())
        print(f"engine_audit: baseline updated — {n} finding(s) accepted as debt")
        return 0

    new: list[Finding] = []
    old: list[Finding] = []
    for r in rules:
        for f in r.findings:
            (old if f.signature in accepted.get(r.id, ()) else new).append(f)

    if args.list_debt:
        for f in old:
            print(f"  {f.rule}  {f.detail}")
        print(f"\n{len(old)} accepted finding(s)")
        return 0

    # ── Report ──────────────────────────────────────────────────────────────
    print("engine_audit — architectural invariants\n")
    for r in rules:
        # No severity filter: an informational finding that is NOT baselined is
        # still something that appeared since the baseline, which is the whole
        # question this tool answers. Filtering them here (an earlier version
        # did) made every rule print `ok` while the summary counted 56 — a
        # report that disagrees with its own total teaches you to trust neither.
        fresh = [f for f in r.findings if f.signature not in accepted.get(r.id, ())]
        held = [f for f in r.findings if f.signature in accepted.get(r.id, ())]
        if r.id == "LAYER-03":
            mark = "ok   " if not fresh else "NEW  "
            print(f"  {mark} {r.id}  {r.title} "
                  f"({len(r.findings)} edges, {len(held)} baselined"
                  + (f", {len(fresh)} NEW" if fresh else "") + ")")
        else:
            mark = "NEW  " if fresh else ("debt " if held else "ok   ")
            print(f"  {mark} {r.id}  {r.title}"
                  + (f" — {len(fresh)} new" if fresh else "")
                  + (f", {len(held)} accepted" if held else ""))
        for f in fresh:
            print(f"          {f.detail}")

    if args.with_external:
        print()
        for rid, title, code, output in run_external():
            print(f"  {'ok   ' if code == 0 else 'FAIL '} {rid}  {title}")
            if code != 0:
                for line in output.splitlines()[:12]:
                    print(f"          {line}")

    print(f"\n{len(new)} new finding(s), {len(old)} accepted as existing debt.")
    print("This tool reads text: it cannot judge whether a boundary should "
          "exist,\nwhether an abstraction earns its weight, or whether a file "
          "is too big.")

    if args.json or args.sqlite:
        report = {
            "generated": datetime.datetime.now(datetime.timezone.utc)
                                 .isoformat(timespec="seconds"),
            "commit": git("rev-parse", "HEAD").strip(),
            "rules": [{"id": r.id, "title": r.title, "source": r.source,
                       "why": r.why,
                       "findings": [{"subject": f.subject, "detail": f.detail,
                                     "severity": f.severity,
                                     "new": f.signature not in accepted.get(r.id, ())}
                                    for f in r.findings]}
                      for r in rules],
            "new_count": len(new), "accepted_count": len(old),
        }
        if args.json:
            Path(args.json).write_text(json.dumps(report, indent=2) + "\n")
        if args.sqlite:
            write_sqlite(args.sqlite, report, args.run_id)

    if args.check and new:
        print(f"\nFAIL: {len(new)} finding(s) not in {BASELINE.name}. Fix them, "
              f"or record the decision\nwith --update-baseline and say why in "
              f"the commit message.")
        return 1
    return 0


def write_sqlite(db_path: str, report: dict, run_id: int | None) -> None:
    """Append to the farm database (docs/plans/automated-testing-soak-fuzz-plan.md §5).

    Two tables, mirroring §5.3's dedup-at-the-source shape: a finding is
    identified by its signature and carries first/last seen, so the farm can
    answer "is this new?" without diffing reports.
    """
    import sqlite3
    con = sqlite3.connect(db_path)
    con.executescript("""
        CREATE TABLE IF NOT EXISTS audit_run (
            id         INTEGER PRIMARY KEY,
            run_id     INTEGER,            -- farm run(id), when invoked by soakd
            commit_sha TEXT NOT NULL,
            at_utc     TEXT NOT NULL,
            new_count  INTEGER NOT NULL,
            debt_count INTEGER NOT NULL
        );
        CREATE TABLE IF NOT EXISTS audit_finding (
            signature   TEXT PRIMARY KEY,  -- rule|subject, stable across line moves
            rule        TEXT NOT NULL,
            subject     TEXT NOT NULL,
            detail      TEXT NOT NULL,
            severity    TEXT NOT NULL,
            first_seen  TEXT NOT NULL,
            last_seen   TEXT NOT NULL,
            first_commit TEXT NOT NULL,
            last_commit  TEXT NOT NULL,
            hit_count   INTEGER NOT NULL DEFAULT 1,
            baselined   INTEGER NOT NULL
        );
    """)
    con.execute("INSERT INTO audit_run (run_id, commit_sha, at_utc, new_count, "
                "debt_count) VALUES (?,?,?,?,?)",
                (run_id, report["commit"], report["generated"],
                 report["new_count"], report["accepted_count"]))
    for rule in report["rules"]:
        for f in rule["findings"]:
            sig = f"{rule['id']}|{f['subject']}"
            con.execute("""
                INSERT INTO audit_finding (signature, rule, subject, detail,
                    severity, first_seen, last_seen, first_commit, last_commit,
                    baselined)
                VALUES (?,?,?,?,?,?,?,?,?,?)
                ON CONFLICT(signature) DO UPDATE SET
                    last_seen=excluded.last_seen,
                    last_commit=excluded.last_commit,
                    detail=excluded.detail,
                    baselined=excluded.baselined,
                    hit_count=audit_finding.hit_count+1
            """, (sig, rule["id"], f["subject"], f["detail"], f["severity"],
                  report["generated"], report["generated"], report["commit"],
                  report["commit"], 0 if f["new"] else 1))
    con.commit()
    con.close()


if __name__ == "__main__":
    sys.exit(main())
