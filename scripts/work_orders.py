#!/usr/bin/env python3
"""work_orders — the engine's work queue, one file per order, checked.

    python3 scripts/work_orders.py brief          back after a break? start here
    python3 scripts/work_orders.py next           what to do now
    python3 scripts/work_orders.py check          validate every order; exit 1 on error
    python3 scripts/work_orders.py board          regenerate docs/work/BOARD.md
    python3 scripts/work_orders.py board --check  fail if BOARD.md is out of date (CI)
    python3 scripts/work_orders.py archive        move finished orders to DONE.md
    python3 scripts/work_orders.py claim WO-NNN [--as NAME]   start it: active, owned by you
    python3 scripts/work_orders.py release WO-NNN [--park UNTIL]   stop holding it
    python3 scripts/work_orders.py who            who holds what (here and origin/main), stale claims
    python3 scripts/work_orders.py systems [NAME] open orders by the system they change
    python3 scripts/work_orders.py conflicts WO-NNN   open orders sharing its files or systems
    python3 scripts/work_orders.py decisions      regenerate docs/process/decisions/README.md
    python3 scripts/work_orders.py decisions --check   ... fail if it is out of date (CI)

Decision records (WO-022) live in docs/process/decisions/DR-NNNN-slug.md: what
was decided, what was rejected, why, and what would reverse it. `check` also
validates them, and the links between them and the documents they came from.

Orders live in docs/work/WO-NNN-slug.md. The format and the rules are in
docs/work/README.md. Everything on the board is DERIVED from the order files —
"ready" vs "blocked" is computed from dependencies, progress from the
`## Done when` checkboxes — so the board cannot drift from the orders, and an
order cannot claim a state its own file contradicts.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
import time
from datetime import datetime
from dataclasses import dataclass, field
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
WORK_DIR = "docs/work"
CONTRACT_DIR = "docs/contracts"
BOARD = "BOARD.md"
DONE = "DONE.md"     # finished orders, one line each; git keeps their files
DECISIONS_DIR = "docs/process/decisions"
DECISIONS_INDEX = "README.md"

PRIORITIES = {
    "P0": "broken now — wrong output or lost data. Nothing else starts first.",
    "P1": "cheap, and makes everything after it cheaper (process, gates, small fixes).",
    "P2": "the planned programmes, in dependency order.",
    "P3": "later. Real, but nothing is waiting on it.",
}
SIZES = {"S": "one session", "M": "2-4 sessions", "L": "a staged week or more",
         "XL": "too big to start — split it (allowed only while parked)"}
STATES = ("todo", "active", "done", "parked")
PROGRAMS = {
    "process":     "Process & context",
    "assets":      "Asset import & cooking",
    "portability": "Portability",
    "renderer":    "Renderer & RHI",
    "providers":   "Providers & modules",
}
WIP_LIMIT = 2   # active orders per owner. Half-finished work is what costs context.
CLAIM_STALE_DAYS = 14   # `who` and `brief` flag a claim older than this with no commit on its files

REQUIRED = ("status", "id", "title", "program", "priority", "size", "state")
ID_RE = re.compile(r"^WO-\d{3}$")
BOX_RE = re.compile(r"^\s*- \[( |x|X)\] ")


@dataclass
class Order:
    path: Path
    meta: dict
    body: str
    sections: dict = field(default_factory=dict)

    @property
    def id(self) -> str: return str(self.meta.get("id", ""))
    @property
    def state(self) -> str: return str(self.meta.get("state", ""))
    @property
    def priority(self) -> str: return str(self.meta.get("priority", ""))
    def lst(self, key) -> list: 
        v = self.meta.get(key, [])
        return v if isinstance(v, list) else ([v] if v else [])

    def boxes(self) -> tuple[int, int]:
        done = total = 0
        for line in self.sections.get("Done when", "").splitlines():
            m = BOX_RE.match(line)
            if m:
                total += 1
                done += m.group(1) in "xX"
        return done, total

    def open_items(self) -> list[str]:
        return [BOX_RE.sub("", l).strip()
                for l in self.sections.get("Done when", "").splitlines()
                if BOX_RE.match(l) and "[ ]" in l]


# ── Parsing ──────────────────────────────────────────────────────────────────
# A deliberately small YAML subset — `key: value`, `key: [a, b]`, and `- item`
# lists — so this has no dependency and no surprises.
def parse(path: Path) -> Order | str:
    return parse_text(path, path.read_text(encoding="utf-8"))


def parse_text(path: Path, text: str) -> Order | str:
    if not text.startswith("---\n"):
        return "no front-matter"
    end = text.find("\n---\n", 4)
    if end < 0:
        return "front-matter never closes"
    meta: dict = {}
    key = None
    for raw in text[4:end].splitlines():
        line = raw.split(" #", 1)[0].rstrip()
        if not line.strip():
            continue
        m = re.match(r"^\s+- (.*)$", line)
        if m and key:
            meta.setdefault(key, [])
            if not isinstance(meta[key], list):
                return f"`{key}:` mixes a value and a list"
            meta[key].append(m.group(1).strip())
            continue
        m = re.match(r"^([a-z][a-z0-9-]*):\s*(.*)$", line)
        if not m:
            return f"cannot parse front-matter line: {raw!r}"
        key, val = m.group(1), m.group(2).strip()
        if val.startswith("[") and val.endswith("]"):
            meta[key] = [v.strip() for v in val[1:-1].split(",") if v.strip()]
        elif len(val) >= 2 and val[0] == val[-1] == '"':
            meta[key] = val[1:-1]        # quoted: unwrap once, keep inner quotes
        elif val:
            meta[key] = val
        else:
            meta[key] = []
    body = text[end + 5:]
    sections, name, buf = {}, None, []
    for line in body.splitlines():
        m = re.match(r"^## (.+?)\s*$", line)
        if m:
            if name: sections[name] = "\n".join(buf).strip()
            name, buf = m.group(1), []
        elif name:
            buf.append(line)
    if name: sections[name] = "\n".join(buf).strip()
    return Order(path, meta, body, sections)


def load(root: Path) -> tuple[list[Order], list[str]]:
    orders, errs = [], []
    for p in sorted((root / WORK_DIR).glob("WO-*.md")):
        o = parse(p)
        if isinstance(o, str):
            errs.append(f"{p.name}: {o}")
        else:
            orders.append(o)
    live = {o.id for o in orders}
    archived, bad_rows = archived_orders(root)
    errs += [f"{DONE}: {r!r} is not `| WO-NNN | title | YYYY-MM-DD |`, so the order is not on the ledger"
             for r in bad_rows]
    for o in archived:
        if o.id in live:
            errs.append(f"{DONE}: {o.id} is listed as finished, but its order file still exists")
        else:
            orders.append(o)
    return orders, errs


DONE_ROW_RE = re.compile(r"^\| (WO-\d{3}) \| (.+) \| (\d{4}-\d{2}-\d{2}) \|$")
DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")


def archived_orders(root: Path) -> tuple[list[Order], list[str]]:
    """The orders DONE.md lists, and the `| WO-` lines it could not read. A line
    that does not match was dropped without a word, and its order left the
    ledger (`done: 2026-12-4` was archived and then gone)."""
    p = root / WORK_DIR / DONE
    if not p.exists():
        return [], []
    orders, bad = [], []
    for line in p.read_text(encoding="utf-8").splitlines():
        m = DONE_ROW_RE.match(line)
        if m:
            orders.append(Order(p, {"id": m[1], "title": m[2], "done": m[3], "state": "done",
                                    "archived": True}, ""))
        elif line.startswith("| WO-"):
            bad.append(line)
    return orders, bad


def archive(root: Path, orders: list[Order]) -> list[str]:
    """Add each finished order to DONE.md and delete its file. Refuses a file git
    has not committed as it stands, because git is where the old page is kept."""
    moved = []
    p = root / WORK_DIR / DONE
    for o in orders:
        if o.state != "done" or o.meta.get("archived"):
            continue
        if not DATE_RE.match(str(o.meta.get("done", ""))):
            print(f"{o.id}: `done:` is not YYYY-MM-DD; not archived")
            continue
        rel = f"{WORK_DIR}/{o.path.name}"
        if not git(root, "ls-files", rel) or git(root, "status", "--porcelain", "--", rel):
            print(f"{o.id}: commit it first, so git keeps the page")
            continue
        p.write_text(p.read_text(encoding="utf-8").rstrip("\n")
                     + f"\n| {o.id} | {o.meta['title']} | {o.meta['done']} |\n", encoding="utf-8")
        o.path.unlink()
        moved.append(o.id)
    return moved


def known_contracts(root: Path) -> set[str]:
    names = set()
    for p in (root / CONTRACT_DIR).glob("*.md"):
        m = re.search(r"^contract:\s*(\S+)", p.read_text(encoding="utf-8"), re.M)
        if m: names.add(m.group(1))
    return names


# ── Rules ────────────────────────────────────────────────────────────────────
def git_ignored(root: Path, paths: list[str]) -> set[str]:
    """The paths git ignores (.gitignore or .git/info/exclude), asked in ONE
    git call. Empty outside a git repository, where there is no CI checkout to
    differ from.

    One call, not one per path: asked per path, `check` spawned a git process
    for every `touches:` entry of every open order (187 of them), and `brief`,
    which runs `check`, went from 0.1 s to 1.7 s; its 2 s budget then failed
    whenever the machine was busy, as under a parallel ctest run."""
    if not paths:
        return set()
    try:
        r = subprocess.run(["git", "-C", str(root), "check-ignore", "-z", "--stdin"],
                           input="\0".join(paths).encode() + b"\0", capture_output=True, timeout=10)
    except (OSError, subprocess.SubprocessError):
        return set()
    if r.returncode not in (0, 1):   # 1: none ignored; anything else: not a repository, or an error
        return set()
    return {p for p in r.stdout.decode(errors="replace").split("\0") if p}


def check(root: Path, orders: list[Order]) -> list[str]:
    errs: list[str] = []
    by_id: dict[str, Order] = {}
    contracts = known_contracts(root)
    ignored = git_ignored(root, sorted({t for o in orders if o.state != "done"
                                        for t in o.lst("touches") if (root / t).exists()}))

    for o in orders:
        n = o.path.name
        if o.meta.get("archived"):
            if o.id in by_id:
                errs.append(f"{DONE}: {o.id} is listed twice")
            by_id[o.id] = o
            continue
        def e(msg): errs.append(f"{n}: {msg}")
        for k in REQUIRED:
            if not o.meta.get(k):
                e(f"missing `{k}:`")
        if o.meta.get("status") and o.meta["status"] != "plan":
            e("`status:` must be `plan` (the doc contract's kind for backlog)")
        if not ID_RE.match(o.id):
            e(f"id `{o.id}` is not WO-NNN"); continue
        if not n.startswith(o.id + "-"):
            e(f"filename must start with its id `{o.id}-`")
        if o.id in by_id:
            e(f"duplicate id {o.id} (also {by_id[o.id].path.name})")
        by_id[o.id] = o
        if o.priority and o.priority not in PRIORITIES:
            e(f"priority `{o.priority}` (want {'/'.join(PRIORITIES)})")
        if o.meta.get("program") and o.meta["program"] not in PROGRAMS:
            e(f"program `{o.meta['program']}` (want {'/'.join(PROGRAMS)})")
        size = o.meta.get("size", "")
        if size and size not in SIZES:
            e(f"size `{size}` (want {'/'.join(SIZES)})")
        if o.state and o.state not in STATES:
            e(f"state `{o.state}` (want {'/'.join(STATES)})")
        if "rank" in o.meta and rank_of(o) is None:
            e(f"rank `{o.meta['rank']}` is not a whole number")

        # Too big to start is too big to hold in your head.
        if size == "XL" and o.state != "parked":
            e("size XL may only be parked — split it into orders of L or smaller")
        if o.state == "parked" and not o.meta.get("parked-until"):
            e("parked with no `parked-until:` — say what would unpark it")
        if o.priority == "P0" and o.state == "parked":
            e("a P0 cannot be parked — it is broken now")

        for sec in ("Why", "Done when"):
            if not o.sections.get(sec):
                e(f"missing `## {sec}`")
        done, total = o.boxes()
        if o.sections.get("Done when") and total == 0:
            e("`## Done when` has no `- [ ]` items — done must be checkable")
        if o.state == "done":
            if done != total:
                e(f"state done but {total - done} `Done when` item(s) unticked")
            if not DATE_RE.match(str(o.meta.get("done", ""))):
                e("state done needs `done: YYYY-MM-DD`")
            if not o.meta.get("evidence"):
                e("state done needs `evidence:` (commit, test, or measurement)")

        # The contract rule: say what callers get before the real thing exists.
        named = o.lst("contracts") + o.lst("new-contracts")
        for c in o.lst("contracts"):
            if contracts and c not in contracts:
                e(f"contract `{c}` is not in {CONTRACT_DIR}/ "
                  "(list it under `new-contracts:` if this order creates it)")
        for c in o.lst("new-contracts"):
            if c in contracts and o.state != "done":
                e(f"`{c}` is already registered — move it to `contracts:`")
        if named:
            sec = o.sections.get("Contract", "")
            if not sec:
                e("names a contract but has no `## Contract` section")
            elif not re.search(r"^\s*(- )?\**Nothing\**:", sec, re.M):
                e("`## Contract` needs a `Nothing:` line — what a caller gets "
                  "before/without the real implementation (null, stub, fake, "
                  "or a pending job)")

        # Paths an unfinished order points at must still exist: the cheapest
        # drift signal there is (the same rule as `covers:` in the doc contract).
        if o.state != "done":
            for t in o.lst("touches"):
                if not (root / t).exists():
                    e(f"`touches:` path does not exist: {t}")
                elif t in ignored:
                    # On disk here, never in the repository: CI's checkout does
                    # not have it, so this order passes locally and fails there
                    # (WO-067 named experiments/, excluded by .git/info/exclude).
                    e(f"`touches:` path is ignored by git, so it exists only on this machine: {t}")

    # Graph rules.
    for o in orders:
        for d in o.lst("depends"):
            if d not in by_id:
                errs.append(f"{o.path.name}: depends on unknown {d}")
            elif o.state in ("active", "done") and by_id[d].state != "done":
                errs.append(f"{o.path.name}: {o.state} but its dependency "
                            f"{d} is {by_id[d].state}")
    seen, stack = set(), set()
    def visit(i):
        if i in stack: return i
        if i in seen or i not in by_id: return None
        stack.add(i)
        for d in by_id[i].lst("depends"):
            c = visit(d)
            if c: return c
        stack.discard(i); seen.add(i)
        return None
    for i in by_id:
        c = visit(i)
        if c:
            errs.append(f"dependency cycle through {c}"); break

    errs += check_owners(orders)
    return errs


# ── Owners and systems ───────────────────────────────────────────────────────
# Several people or agents work from one board. An active order names its
# `owner:` and the day it was `claimed:`; `claim` and `release` write both, so
# nobody edits them by hand. Two owners may not hold active orders whose
# `touches:` overlap (the same path, or one inside the other): that is the
# collision this exists to stop, and it is refused before work starts rather
# than found in a merge. The systems an order targets are DERIVED from its
# `touches:` and the subsystems' info.md files, never typed, so they cannot
# drift from the paths.

def overlaps(a: str, b: str) -> bool:
    a, b = a.rstrip("/"), b.rstrip("/")
    return a == b or a.startswith(b + "/") or b.startswith(a + "/")


def system_roots(root: Path) -> list[str]:
    """Every directory with an info.md: the subsystems, deepest first."""
    dirs = []
    for base in ("src", "modules"):
        for p in (root / base).rglob("info.md") if (root / base).exists() else []:
            rel = p.parent.relative_to(root).as_posix()
            if "third_party" not in rel:
                dirs.append(rel)
    return sorted(dirs, key=lambda d: -d.count("/"))


def system_of(path: str, roots: list[str]) -> str:
    for d in roots:
        if overlaps(path, d) and not d.startswith(path.rstrip("/") + "/"):
            return d[4:] if d.startswith("src/") else d
    parts = path.split("/")
    if parts[0] == "include":
        return "public API" + (f" ({parts[1]})" if len(parts) > 1 else "")
    if parts[:2] == ["docs", "contracts"] and len(parts) > 2:
        return "contract " + Path(parts[2]).stem
    if parts[0] == "src" and len(parts) > 2:
        return parts[1]
    if parts[0] in ("samples", "third_party") and len(parts) > 1:
        return f"{parts[0]}/{Path(parts[1]).stem}"
    return {"docs": "docs", "tests": "tests", "scripts": "tooling"}.get(parts[0], parts[0])


def systems(o: Order, roots: list[str]) -> list[str]:
    return sorted({system_of(t, roots) for t in o.lst("touches")})


def check_owners(orders: list[Order]) -> list[str]:
    errs = []
    live = [o for o in orders if not o.meta.get("archived")]
    for o in live:
        owner = str(o.meta.get("owner", "") or "")
        if o.state == "active":
            if not owner:
                errs.append(f"{o.path.name}: active with no `owner:` — start work with "
                            "`work_orders.py claim WO-NNN --as NAME`")
            if not DATE_RE.match(str(o.meta.get("claimed", ""))):
                errs.append(f"{o.path.name}: active needs `claimed: YYYY-MM-DD` (claim writes it)")
        elif owner and o.state in ("todo", "parked"):
            errs.append(f"{o.path.name}: {o.state} but owned by {owner} — "
                        "`release` it, or `claim` makes it active")
    by_owner: dict[str, list[str]] = {}
    for o in live:
        if o.state == "active" and o.meta.get("owner"):
            by_owner.setdefault(str(o.meta["owner"]), []).append(o.id)
    for who, ids in sorted(by_owner.items()):
        if len(ids) > WIP_LIMIT:
            errs.append(f"{who} has {len(ids)} orders active ({', '.join(ids)}); the limit is "
                        f"{WIP_LIMIT} per owner — finish or release one before claiming another")
    # One transition at a time (DR-0046): an order replacing one way of doing
    # something with another is `transition: true`, and only one is active,
    # whoever holds it. The next starts once the last has deleted its old path.
    moving = sorted(o.id for o in live if o.state == "active" and str(o.meta.get("transition", "")).lower() == "true")
    if len(moving) > 1:
        errs.append(f"{len(moving)} transitions active ({', '.join(moving)}); one at a time (DR-0046) — "
                    "finish one, its old path deleted, or release the others")
    act = [o for o in live if o.state == "active"]
    for i, a in enumerate(act):
        for b in act[i + 1:]:
            if a.meta.get("owner") == b.meta.get("owner"):
                continue
            hit = next(((x, y) for x in a.lst("touches") for y in b.lst("touches") if overlaps(x, y)), None)
            if hit:
                errs.append(f"{a.id} ({a.meta.get('owner')}) and {b.id} ({b.meta.get('owner')}) are both "
                            f"active and both touch {hit[0] if len(hit[0]) >= len(hit[1]) else hit[1]} — "
                            "one of them waits, or they agree on a split and say so in `touches:`")
    return errs


def remote_orders(root: Path, ref: str = "origin/main") -> list[Order]:
    """The orders as `ref` has them (last fetched; nothing touches the network),
    so a claim pushed from another checkout is seen before a second one is made."""
    if git(root, "rev-parse", "--verify", "-q", ref) is None:
        return []
    names = git(root, "ls-tree", "--name-only", f"{ref}:{WORK_DIR}") or ""
    names = [n for n in names.split() if n.startswith("WO-") and n.endswith(".md")]
    if not names:
        return []
    req = "".join(f"{ref}:{WORK_DIR}/{n}\n" for n in names)
    r = subprocess.run(["git", "-C", str(root), "cat-file", "--batch"], input=req.encode(),
                       capture_output=True)
    if r.returncode:
        return []
    out, data, pos = [], r.stdout, 0
    for n in names:
        nl = data.index(b"\n", pos)
        head = data[pos:nl].split()
        if len(head) < 3 or head[1] != b"blob":
            pos = nl + 1
            continue
        size = int(head[2])
        o = parse_text(Path(n), data[nl + 1:nl + 1 + size].decode("utf-8", "replace"))
        pos = nl + 1 + size + 1
        if not isinstance(o, str):
            out.append(o)
    return out


def set_meta(path: Path, set_: dict, drop: tuple = ()) -> None:
    """Rewrite single-line front-matter keys in place; new keys go after `state:`."""
    text = path.read_text(encoding="utf-8")
    end = text.find("\n---\n", 4)
    lines = text[4:end].split("\n")
    lines = [l for l in lines if not any(l.startswith(k + ":") for k in drop)]
    for k, v in set_.items():
        i = next((n for n, l in enumerate(lines) if l.startswith(k + ":")), None)
        if i is not None:
            lines[i] = f"{k}: {v}"
        else:
            at = next(n for n, l in enumerate(lines) if l.startswith("state:"))
            lines.insert(at + 1, f"{k}: {v}")
    path.write_text("---\n" + "\n".join(lines) + text[end:], encoding="utf-8")


def default_owner(root: Path) -> str:
    import os
    return os.environ.get("WO_OWNER") or (git(root, "config", "user.name") or "").strip()


def claim(root: Path, orders: list[Order], oid: str, owner: str) -> int:
    by_id = {o.id: o for o in orders}
    o = by_id.get(oid)
    if not o or o.meta.get("archived"):
        print(f"{oid}: no such open order"); return 1
    if not owner:
        print("who is claiming? pass --as NAME, or set WO_OWNER"); return 1
    if o.state != "todo":
        held = f" by {o.meta.get('owner')}" if o.meta.get("owner") else ""
        print(f"{oid} is {o.state}{held}; only a todo order can be claimed"); return 1
    open_deps = [d for d in o.lst("depends") if d in by_id and by_id[d].state != "done"]
    if open_deps:
        print(f"{oid} is blocked by {', '.join(open_deps)}"); return 1
    mine = [x.id for x in orders if x.state == "active" and x.meta.get("owner") == owner]
    if len(mine) >= WIP_LIMIT:
        print(f"{owner} already holds {', '.join(mine)} (limit {WIP_LIMIT}); finish or release one"); return 1
    # Theirs, here and as last fetched: a claim pushed elsewhere counts.
    theirs = {x.id: x for x in remote_orders(root)
              if x.state == "active" and x.meta.get("owner") not in (None, owner)}
    theirs.update({x.id: x for x in orders if x.state == "active" and x.meta.get("owner") not in (None, owner)})
    if oid in theirs:
        print(f"{oid} is already claimed by {theirs[oid].meta.get('owner')} on the remote"); return 1
    for x in theirs.values():
        hit = [t for t in o.lst("touches") for u in x.lst("touches") if overlaps(t, u)]
        if hit:
            print(f"{oid} touches {hit[0]}, which {x.id} ({x.meta.get('owner')}) is working on; "
                  "wait, or agree a split and narrow `touches:`"); return 1
    set_meta(o.path, {"state": "active", "owner": owner,
                      "claimed": datetime.now().strftime("%Y-%m-%d")})
    print(f"{oid} claimed by {owner}. Others see it once it is committed and pushed:\n"
          f"  git add -- {WORK_DIR}/{o.path.name} {WORK_DIR}/{BOARD} && "
          f"git commit -m \"{oid}: claimed by {owner}\" && git push")
    return 0


def release(root: Path, orders: list[Order], oid: str, park: str | None) -> int:
    o = next((x for x in orders if x.id == oid and not x.meta.get("archived")), None)
    if not o or o.state != "active":
        print(f"{oid} is not active"); return 1
    if park:
        set_meta(o.path, {"state": "parked", "parked-until": park}, drop=("owner", "claimed"))
    else:
        set_meta(o.path, {"state": "todo"}, drop=("owner", "claimed"))
    print(f"{oid} released ({'parked' if park else 'todo'})")
    return 0


def last_touch(root: Path, o: Order) -> str:
    return (git(root, "log", "-1", "--format=%as", "--", *o.lst("touches")) or "").strip() \
        if o.lst("touches") else ""


def print_who(root: Path, orders: list[Order]) -> None:
    roots = system_roots(root)
    act = [o for o in orders if o.state == "active"]
    local = {o.id for o in act}
    remote = [o for o in remote_orders(root) if o.state == "active" and o.id not in local]
    if not act and not remote:
        print("Nobody holds an order. `next` lists what is ready."); return
    today = datetime.now().date()
    for o in sorted(act, key=lambda x: (str(x.meta.get("owner")), x.id)):
        d, t = o.boxes()
        claimed = str(o.meta.get("claimed", ""))
        last = last_touch(root, o)
        stale = ""
        if DATE_RE.match(claimed):
            ref = max(claimed, last) if last else claimed
            days = (today - datetime.strptime(ref, "%Y-%m-%d").date()).days
            if days > CLAIM_STALE_DAYS:
                stale = f"  STALE: nothing on its files for {days} days"
        print(f"{o.meta.get('owner', '?'):<18} {o.id}  {d}/{t}  since {claimed or '?'}{stale}")
        print(f"{'':<18} {o.meta['title']}")
        print(f"{'':<18} systems: {', '.join(systems(o, roots)) or '-'}")
    for o in remote:
        print(f"{o.meta.get('owner', '?'):<18} {o.id}  (on origin/main, not here yet: pull)")


def print_systems(root: Path, orders: list[Order], name: str | None) -> None:
    roots = system_roots(root)
    idx: dict[str, list[Order]] = {}
    for o in orders:
        if o.state in ("done",) or o.meta.get("archived"):
            continue
        for s_ in systems(o, roots):
            idx.setdefault(s_, []).append(o)
    by_id = {o.id: o for o in orders}
    for s_ in sorted(idx):
        if name and name.lower() not in s_.lower():
            continue
        print(s_)
        for o in sorted(idx[s_], key=sort_key):
            st = status_of(o, by_id).replace("**", "")
            who = f" [{o.meta['owner']}]" if o.meta.get("owner") else ""
            print(f"  {o.id} {o.priority} {st:<22}{who} {o.meta['title'][:70]}")


def print_conflicts(root: Path, orders: list[Order], oid: str) -> int:
    o = next((x for x in orders if x.id == oid), None)
    if not o:
        print(f"{oid}: no such order"); return 1
    roots = system_roots(root)
    mine = set(systems(o, roots))
    found = False
    for x in orders:
        if x.id == oid or x.state in ("done",) or x.meta.get("archived"):
            continue
        paths = sorted({t for t in o.lst("touches") for u in x.lst("touches") if overlaps(t, u)})
        shared = mine & set(systems(x, roots))
        if paths or shared:
            found = True
            who = f" [{x.meta['owner']}]" if x.meta.get("owner") else ""
            print(f"{x.id} {x.state}{who}: " + ("same files " + ", ".join(paths) if paths
                                               else "same systems " + ", ".join(sorted(shared))))
    if not found:
        print(f"{oid} shares no file and no system with any open order")
    return 0


# ── Board ────────────────────────────────────────────────────────────────────
def status_of(o: Order, by_id: dict) -> str:
    if o.state == "done": return "done"
    if o.state == "parked": return "parked"
    blockers = [d for d in o.lst("depends") if d in by_id and by_id[d].state != "done"]
    done, total = o.boxes()
    if o.state == "active": return f"**active** {done}/{total}"
    if blockers: return "blocked by " + ", ".join(blockers)
    return "**ready**"


def rank_of(o: Order):
    """`rank:` places an order on the roadmap's sequence within its priority.
    Ranked orders come first, lowest rank first; unranked ones follow by id.
    docs/process/roadmap.md says why the ranked orders are in that order."""
    r = str(o.meta.get("rank", "")).strip()
    return int(r) if r.isdigit() else None


def sort_key(o: Order):
    r = rank_of(o)
    return (o.priority, 0 if r is not None else 1, r if r is not None else 0, o.id)


def ready(orders, by_id):
    return sorted([o for o in orders if o.state == "todo"
                   and status_of(o, by_id) == "**ready**"], key=sort_key)


def first_line(o: Order, sec="Why") -> str:
    for line in o.sections.get(sec, "").splitlines():
        if line.strip():
            return line.strip()
    return ""


def render(orders: list[Order], root: Path = REPO) -> str:
    by_id = {o.id: o for o in orders}
    roots = system_roots(root)
    link = lambda o: f"[{o.id}]({o.path.name})"
    out = ["---", "status: plan", "---",
           "# Work board", "",
           "<!-- GENERATED by scripts/work_orders.py — do not edit by hand.",
           "     Edit the WO-*.md files, then: python3 scripts/work_orders.py board -->",
           "",
           "What to work on, in order. Every line is derived from the order files in",
           "this directory; how they work is in [README.md](README.md). In a terminal,",
           "`python3 scripts/work_orders.py next` prints the same thing, shorter.", ""]

    act = sorted([o for o in orders if o.state == "active"], key=sort_key)
    out += ["## In progress", ""]
    if not act:
        out += ["Nothing. Start the first order under **Next up**.", ""]
    for o in act:
        d, t = o.boxes()
        out.append(f"- {link(o)} **{o.meta['title']}** — {o.meta.get('owner', '?')}, since "
                   f"{o.meta.get('claimed', '?')}; {d}/{t} done; systems: {', '.join(systems(o, roots)) or '—'}. Still open:")
        out += [f"  - {i}" for i in o.open_items()] or ["  - (all ticked: close it)"]
    out.append("")

    out += ["## Next up", ""]
    nxt = ready(orders, by_id)[:3]
    if not nxt:
        out += ["Nothing is ready: everything open is blocked or parked.", ""]
    for n, o in enumerate(nxt, 1):
        out.append(f"{n}. {link(o)} **{o.meta['title']}** · {o.priority} · "
                   f"size {o.meta['size']} — {first_line(o)}")
    out.append("")

    for p, meaning in PRIORITIES.items():
        rows = sorted([o for o in orders if o.priority == p and o.state not in ("done", "parked")],
                      key=sort_key)
        if not rows: continue
        out += [f"## {p} — {meaning}", "",
                "| order | title | area | systems | size | status | owner |",
                "|---|---|---|---|---|---|---|"]
        for o in rows:
            out.append(f"| {link(o)} | {o.meta['title']} | {PROGRAMS.get(o.meta['program'], '?')} "
                       f"| {', '.join(systems(o, roots)) or '—'} | {o.meta['size']} "
                       f"| {status_of(o, by_id)} | {o.meta.get('owner') or '—'} |")
        out.append("")

    parked = sorted([o for o in orders if o.state == "parked"], key=sort_key)
    if parked:
        out += ["## Parked — on purpose, with what would unpark it", "",
                "| order | title | size | until |", "|---|---|---|---|"]
        for o in parked:
            out.append(f"| {link(o)} | {o.meta['title']} | {o.meta['size']} | {o.meta['parked-until']} |")
        out.append("")

    old = sum(1 for o in orders if o.meta.get("archived"))
    if old:
        out += [f"{old} older finished orders are listed in [{DONE}]({DONE}).", ""]
    done = sorted([o for o in orders if o.state == "done" and not o.meta.get("archived")],
                  key=lambda o: (str(o.meta.get("done", "")), o.id), reverse=True)
    if done:
        out += ["## Done", "", "| order | title | done | evidence |", "|---|---|---|---|"]
        for o in done:
            out.append(f"| {link(o)} | {o.meta['title']} | {o.meta['done']} | {o.meta['evidence']} |")
        out.append("")
    return "\n".join(out)


# ── brief ─────────────────────────────────────────────────────────────────────
# Everything here is READ from git and the tree. It never builds, never runs a
# test and never touches the network, so it is safe to run first, every time.

def age(seconds: float) -> str:
    s = max(0, int(seconds))
    for unit, n in (("day", 86400), ("hour", 3600), ("minute", 60)):
        if s >= n:
            v = s // n
            return f"{v} {unit}{'' if v == 1 else 's'} ago"
    return "just now"


def area_of(path: str) -> str:
    """Top-level area of a repo path: two levels under src/ and docs/, one elsewhere."""
    parts = path.strip().strip('"').split("/")
    if len(parts) > 2 and parts[0] in ("src", "docs", "modules"):
        return "/".join(parts[:2])
    return parts[0] if len(parts) > 1 else "(repo root)"


def group_status(porcelain: str) -> dict:
    """`git status --porcelain` -> {area: file count}."""
    out: dict = {}
    for line in porcelain.splitlines():
        if len(line) < 4: continue
        path = line[3:].split(" -> ")[-1]
        out[area_of(path)] = out.get(area_of(path), 0) + 1
    return dict(sorted(out.items(), key=lambda kv: (-kv[1], kv[0])))


def stale_docs(status_md: str) -> tuple[list[str], str]:
    """The stale list from ENGINE_STATUS.md, and the commit it was generated from."""
    m = re.search(r"from commit `([0-9a-f]+)`", status_md)
    items, inside = [], False
    for line in status_md.splitlines():
        if line.startswith("## "):
            inside = "Stale" in line
            continue
        if inside and line.startswith("- "):
            items.append(line[2:].strip())
    return items, (m.group(1) if m else "")


def open_questions(md: str) -> list[dict]:
    """Top-level bullets of open-questions.md: {title, text, where}."""
    items, cur = [], None
    for line in md.splitlines():
        if line.startswith("- **"):
            if cur: items.append(cur)
            m = re.match(r"- \*\*(.+?)\*\*", line)
            cur = {"title": (m.group(1) if m else line[2:]).rstrip("."), "text": line, "where": []}
        elif cur is not None:
            if line.startswith("## ") or line.strip() == "---":
                items.append(cur); cur = None; continue
            cur["text"] += "\n" + line
            w = re.match(r"\s*- \*\*where\*\*\s+(\S+)", line)
            if w: cur["where"].append(w.group(1))
    if cur: items.append(cur)
    # A bold title may wrap onto the next line; take it from the whole bullet.
    for q in items:
        m = re.match(r"- \*\*(.+?)\*\*", q["text"], re.S)
        if m: q["title"] = re.sub(r"\s+", " ", m.group(1)).rstrip(".")
    return items


def overlapping(questions: list[dict], touches: list[str]) -> list[str]:
    """Open questions that concern a path the order touches: by their `where`
    trailer, or by naming the path (or a file under it) in their text. Most
    questions carry no `where`, so the text match is what makes this useful."""
    def related(a: str, b: str) -> bool:
        a, b = a.rstrip("/"), b.rstrip("/")
        return a == b or a.startswith(b + "/") or b.startswith(a + "/")
    hits = []
    for q in questions:
        named = q["where"] + re.findall(r"`([A-Za-z0-9_./-]+/[A-Za-z0-9_./-]+)`", q["text"])
        if any(related(n, t) for n in named for t in touches):
            hits.append(q["title"])
    return hits


def git(root: Path, *args: str) -> str | None:
    try:
        r = subprocess.run(["git", "-C", str(root), *args], capture_output=True,
                           text=True, timeout=10)
        return r.stdout if r.returncode == 0 else None
    except (OSError, subprocess.TimeoutExpired):
        return None


def last_test_run(root: Path) -> str:
    """The last LOCAL ctest run, from ctest's own result files — never a run."""
    tmp = root / "build" / "Testing" / "Temporary"
    log = tmp / "LastTest.log"
    if not log.exists():
        return "no local ctest run found (build/Testing/Temporary/LastTest.log)"
    when = age(time.time() - log.stat().st_mtime)
    failed = tmp / "LastTestsFailed.log"
    names = []
    if failed.exists() and failed.stat().st_mtime >= log.stat().st_mtime - 5:
        names = [l.split(":", 1)[-1].strip() for l in failed.read_text().splitlines() if l.strip()]
    return f"last local ctest run {when}: " + describe_run(log.read_text(errors="replace"), names)


def describe_run(log_text: str, failed: list[str]) -> str:
    """How much of the suite a ctest run covered, and its verdict. A run of five
    docs tests must not read like a green suite: 'all passed' alone hid three
    failures from the previous full run the first time this printed."""
    ran = re.findall(r"^(\d+)/(\d+) Testing: ", log_text, re.M)
    total = int(ran[0][1]) if ran else 0
    labels = re.findall(r"^(\w[\w-]*)\s+=\s+[\d.]+ sec\*proc", log_text, re.M)
    scope = f"{len(ran)} of {total} tests" if total else "unknown scope"
    if labels:
        scope += f" (labels: {', '.join(labels)})"
    if total and len(ran) < total:
        scope += " — a PARTIAL run"
    if not failed:
        return f"{scope}, all passed"
    return f"{scope}, {len(failed)} failed — {', '.join(failed)}"


def print_next(orders: list[Order]) -> None:
    by_id = {o.id: o for o in orders}
    act = sorted([o for o in orders if o.state == "active"], key=sort_key)
    if act:
        print("IN PROGRESS")
        for o in act:
            d, t = o.boxes()
            print(f"  {o.id}  {o.meta['title']}  ({d}/{t})   {WORK_DIR}/{o.path.name}")
            for i in o.open_items(): print(f"      [ ] {i}")
        print()
    print("NEXT UP")
    for o in ready(orders, by_id)[:3]:
        print(f"  {o.id}  {o.priority}  {o.meta['size']}  {o.meta['title']}")
        print(f"        {first_line(o)}")
    n_block = sum(1 for o in orders if o.state == "todo" and o not in ready(orders, by_id))
    n_park = sum(1 for o in orders if o.state == "parked")
    print(f"\n{len(orders)} orders · {n_block} blocked · {n_park} parked · board: {WORK_DIR}/{BOARD}")


def brief(root: Path, orders: list[Order], errs: list[str], since: str | None) -> int:
    t0 = time.monotonic()
    print("WHERE YOU ARE")
    head = git(root, "log", "-1", "--format=%h%x09%ct%x09%s")
    if head is None:
        print("  not a git repository — git facts skipped")
    else:
        h, ct, subj = (head.strip().split("\t", 2) + ["", "", ""])[:3]
        print(f"  last commit {h}  {age(time.time() - int(ct or 0))}  {subj}")

        # "Since you last worked": the last commit by YOU before today, unless given.
        anchor, label = since, since
        if not anchor:
            me = (git(root, "config", "user.email") or "").strip() or \
                 (git(root, "config", "user.name") or "").strip()
            today = datetime.now().strftime("%Y-%m-%d 00:00")
            if me:
                anchor = (git(root, "log", "-1", f"--author={me}", f"--before={today}",
                              "--format=%h") or "").strip() or None
                label = f"{anchor} (your last commit before today)" if anchor else None
        if anchor:
            log = git(root, "log", "--format=%h  %s", f"{anchor}..HEAD")
            if log is None:
                print(f"  since {label}: unknown ref")
            else:
                lines = log.strip().splitlines()
                print(f"  since {label}: {len(lines)} commit(s)")
                for l in lines[:12]: print(f"    {l}")
                if len(lines) > 12: print(f"    … {len(lines) - 12} more (git log {anchor}..HEAD)")

        # --ignore-submodules=dirty: a submodule's own build output is not
        # "your uncommitted work", and scanning 14 submodules is what made a
        # cold CI runner take 3 s here. A submodule at a new commit still shows.
        groups = group_status(git(root, "status", "--porcelain", "--ignore-submodules=dirty") or "")
        if groups:
            n = sum(groups.values())
            print(f"  uncommitted: {n} file(s) — " +
                  ", ".join(f"{a} {c}" for a, c in groups.items()))
        else:
            print("  uncommitted: nothing — the tree is clean")
    print(f"  {last_test_run(root)}")
    print()

    status = root / "ENGINE_STATUS.md"
    if status.exists():
        items, commit = stale_docs(status.read_text(encoding="utf-8"))
        if items:
            print(f"STALE DOCS  (ENGINE_STATUS.md{', generated at ' + commit if commit else ''})")
            for i in items: print(f"  {i}")
            print()

    if errs:
        print(f"WORK ORDERS HAVE {len(errs)} ERROR(S) — fix these first:")
        for x in errs: print("  " + x)
        print()
    else:
        print_next(orders)
        by_id = {o.id: o for o in orders}
        focus = (sorted([o for o in orders if o.state == "active"], key=sort_key)
                 or ready(orders, by_id))
        oq = root / "docs" / "process" / "open-questions.md"
        if focus and oq.exists():
            hits = overlapping(open_questions(oq.read_text(encoding="utf-8")), focus[0].lst("touches"))
            if hits:
                print(f"\nOPEN QUESTIONS TOUCHING {focus[0].id}  (docs/process/open-questions.md)")
                for t in hits: print(f"  {t}")
    print(f"\n(brief: {time.monotonic() - t0:.2f}s, read-only)")
    return 1 if errs else 0


# ── Decision records (WO-022) ────────────────────────────────────────────────
# One file per decision, four sections. They exist because the decisions most
# likely to be undone by accident are the ones buried mid-paragraph in a plan:
# the code looks wrong, the reason is three documents away, someone "fixes" it,
# and the bug it avoided comes back.
DR_ID_RE = re.compile(r"^DR-\d{4}$")
DR_REF_RE = re.compile(r"\bDR-\d{4}\b")
DR_SECTIONS = ("Decided", "Rejected", "Why", "What would reverse it")
DR_STATUSES = ("decided", "superseded")
# Where "we decided" must cite a record: design writing, not the work queue
# (an order may quote the phrase) and not the records themselves.
DR_PROSE_ROOTS = ("docs/plans", "docs/rhi", "docs/architecture", "docs/process", "src")
DR_PROSE_SKIP = (DECISIONS_DIR, "docs/process/bugs")
WE_DECIDED_RE = re.compile(r"\bwe decided\b", re.I)


def load_decisions(root: Path) -> tuple[list[Order], list[str]]:
    out, errs = [], []
    d = root / DECISIONS_DIR
    if not d.is_dir():
        return out, errs
    for path in sorted(d.glob("DR-*.md")):
        r = parse(path)
        if isinstance(r, str):
            errs.append(f"{path.name}: {r}")
        else:
            out.append(r)
    return out, errs


def _paragraphs(text: str) -> list[str]:
    return [p for p in re.split(r"\n\s*\n", text) if p.strip()]


def check_decisions(root: Path, recs: list[Order]) -> list[str]:
    errs: list[str] = []
    ids: dict[str, Order] = {}
    for r in recs:
        n = r.path.name
        def e(msg): errs.append(f"{n}: {msg}")
        rid = r.id
        if not DR_ID_RE.match(rid):
            e(f"id `{rid}` is not DR-NNNN"); continue
        if not n.startswith(rid + "-"):
            e(f"filename must start with its id `{rid}-`")
        if rid in ids:
            e(f"duplicate id {rid} (also {ids[rid].path.name})")
        ids[rid] = r
        st = r.meta.get("status", "")
        if st not in DR_STATUSES:
            e(f"`status:` must be one of {'/'.join(DR_STATUSES)}")
        for k in ("title", "date"):
            if not r.meta.get(k):
                e(f"missing `{k}:`")
        if r.meta.get("date") and not re.match(r"^\d{4}-\d{2}-\d{2}$", str(r.meta["date"])):
            e("`date:` is not YYYY-MM-DD")
        names = list(r.sections)
        if names != list(DR_SECTIONS):
            e("sections must be exactly, in order: " + " / ".join(f"## {x}" for x in DR_SECTIONS)
              + f" (found: {', '.join(names) or 'none'})")
        for sec in DR_SECTIONS:
            if sec in r.sections and not r.sections[sec].strip():
                e(f"`## {sec}` is empty")
        if st == "superseded":
            by = r.meta.get("superseded-by", "")
            if not by:
                e("`superseded` needs `superseded-by: DR-NNNN`")
        # THE BACK-LINK. A record names where the decision was made, and that
        # document must cite the record: otherwise the next reader of the
        # source finds the decision without its reasons, which is the failure
        # this whole directory exists to prevent.
        srcs = r.lst("source")
        if not srcs:
            e("missing `source:` (where the decision was made)")
        for src in srcs:
            if src.startswith("archive:"):      # the page was removed; git keeps it
                continue
            sp = root / src
            if not sp.exists():
                e(f"`source:` {src} does not exist")
            elif rid not in sp.read_text(encoding="utf-8", errors="replace"):
                e(f"`source:` {src} does not cite {rid}: add the id where the decision is described")
    for r in recs:
        by = r.meta.get("superseded-by", "")
        if by and by not in ids:
            errs.append(f"{r.path.name}: `superseded-by: {by}` is not a decision record")

    # Every DR-NNNN cited anywhere must exist, and "we decided" in design
    # writing must cite one in the same paragraph.
    for base in DR_PROSE_ROOTS:
        bp = root / base
        if not bp.exists():
            continue
        for path in sorted(bp.rglob("*")):
            if path.suffix not in (".md", ".h", ".hpp", ".cpp", ".py") or not path.is_file():
                continue
            rel = path.relative_to(root).as_posix()
            if rel.startswith(DECISIONS_DIR):
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            for ref in sorted(set(DR_REF_RE.findall(text))):
                if ref not in ids:
                    errs.append(f"{rel}: cites {ref}, which is not a decision record")
            if path.suffix != ".md" or any(rel.startswith(s) for s in DR_PROSE_SKIP):
                continue
            for para in _paragraphs(text):
                if WE_DECIDED_RE.search(para) and not DR_REF_RE.search(para):
                    line = text[:text.find(para)].count("\n") + 1
                    errs.append(f"{rel}:{line}: says \"we decided\" without citing a decision "
                                f"record (DR-NNNN); write one in {DECISIONS_DIR}/")
    return errs


def render_decisions(recs: list[Order]) -> str:
    out = ["---", "status: reference", "---",
           "# Decision records", "",
           "<!-- GENERATED by scripts/work_orders.py — do not edit by hand.",
           "     Edit the DR-*.md files, then: python3 scripts/work_orders.py decisions -->",
           "",
           "Decisions that would look wrong to someone who did not make them, each in",
           "four parts: what we decided, what we rejected, why, and what would reverse",
           "it. The reasons are the point: without them, the code that carries a",
           "decision reads as a mistake, gets \"fixed\", and the bug it avoided returns.",
           "",
           "**Adding one.** Copy any record, take the next number, keep the four",
           "headings, and cite its id where the decision is described (`source:`): the",
           "check fails until the source cites it. Writing \"we decided\" in a plan or",
           "an info.md requires a DR id in the same paragraph. Old decisions are",
           "backfilled only when someone trips on them (WO-022).",
           "",
           "| id | decision | date | status |", "|---|---|---|---|"]
    for r in sorted(recs, key=lambda r: r.id):
        st = r.meta.get("status", "")
        if st == "superseded":
            st = f"superseded by {r.meta.get('superseded-by', '?')}"
        out.append(f"| [{r.id}]({r.path.name}) | {r.meta.get('title', '')} | "
                   f"{r.meta.get('date', '')} | {st} |")
    return "\n".join(out) + "\n"


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--root", type=Path, default=REPO, help=argparse.SUPPRESS)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("check")
    b = sub.add_parser("board"); b.add_argument("--check", action="store_true")
    dr = sub.add_parser("decisions"); dr.add_argument("--check", action="store_true")
    sub.add_parser("next")
    sub.add_parser("archive", help="move finished orders to DONE.md")
    br = sub.add_parser("brief", help="regain context: git, lanes, stale docs, the queue")
    c = sub.add_parser("claim", help="start an order: active, with you as its owner")
    c.add_argument("id"); c.add_argument("--as", dest="owner", help="default: $WO_OWNER, else git user.name")
    r = sub.add_parser("release", help="stop holding an order: back to todo, or --park")
    r.add_argument("id"); r.add_argument("--park", metavar="UNTIL", help="park it, saying what unparks it")
    sub.add_parser("who", help="who holds what, here and on origin/main, and stale claims")
    sy = sub.add_parser("systems", help="open orders grouped by the system they change")
    sy.add_argument("name", nargs="?", help="only systems whose name contains this")
    cf = sub.add_parser("conflicts", help="open orders sharing files or systems with one order")
    cf.add_argument("id")
    br.add_argument("--since", help="a git ref to list commits from (default: your "
                                    "last commit before today)")
    a = ap.parse_args(argv)

    orders, errs = load(a.root)
    errs += check(a.root, orders)
    recs, derrs = load_decisions(a.root)
    errs += derrs + check_decisions(a.root, recs)
    if a.cmd == "archive" and not errs:
        moved = archive(a.root, orders)
        print(f"archived: {', '.join(moved) or 'nothing'}")
        return 0
    if a.cmd == "brief":                 # runs even with errors: that is when you need it
        return brief(a.root, orders, errs, a.since)
    if a.cmd == "who":                   # read-only views run even with errors
        print_who(a.root, orders); return 0
    if a.cmd == "systems":
        print_systems(a.root, orders, a.name); return 0
    if a.cmd == "conflicts":
        return print_conflicts(a.root, orders, a.id)
    if a.cmd in ("claim", "release"):
        # Judged on the tree without this change; refused if the tree is already wrong
        # in a way the claim would not fix.
        rc = (claim(a.root, orders, a.id, a.owner or default_owner(a.root)) if a.cmd == "claim"
              else release(a.root, orders, a.id, a.park))
        if rc:
            return rc
        orders, errs = load(a.root)
        errs += check(a.root, orders)
        if errs:
            print(f"{len(errs)} work-order error(s) after {a.cmd}:")
            for x in errs: print("  " + x)
            return 1
        (a.root / WORK_DIR / BOARD).write_text(render(orders, a.root), encoding="utf-8")
        return 0
    if errs:
        print(f"{len(errs)} work-order error(s):")
        for x in errs: print("  " + x)
        return 1

    if a.cmd == "check":
        print(f"{len(orders)} work orders, {len(recs)} decision records, 0 errors")
        return 0

    if a.cmd == "decisions":
        text = render_decisions(recs)
        path = a.root / DECISIONS_DIR / DECISIONS_INDEX
        if a.check:
            cur = path.read_text(encoding="utf-8") if path.exists() else ""
            if cur != text:
                print(f"{DECISIONS_DIR}/{DECISIONS_INDEX} is out of date — run: "
                      "python3 scripts/work_orders.py decisions")
                return 1
            print(f"{DECISIONS_DIR}/{DECISIONS_INDEX} is up to date")
            return 0
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        print(f"wrote {DECISIONS_DIR}/{DECISIONS_INDEX} ({len(recs)} records)")
        return 0

    if a.cmd == "board":
        text = render(orders, a.root)
        path = a.root / WORK_DIR / BOARD
        if a.check:
            cur = path.read_text(encoding="utf-8") if path.exists() else ""
            if cur != text:
                print(f"{WORK_DIR}/{BOARD} is out of date — run: python3 scripts/work_orders.py board")
                return 1
            print(f"{WORK_DIR}/{BOARD} is up to date")
            return 0
        path.write_text(text, encoding="utf-8")
        print(f"wrote {WORK_DIR}/{BOARD} ({len(orders)} orders)")
        return 0

    print_next(orders)
    return 0


if __name__ == "__main__":
    sys.exit(main())
