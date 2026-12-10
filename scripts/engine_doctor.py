#!/usr/bin/env python3
"""engine_doctor — the engine's documentation and maturity contract.

Two modes, one parser:

    engine_doctor.py check    validate every doc's front-matter against the
                              tree: paths exist, tests exist, tier claims have
                              mechanical evidence, and as-built docs are not
                              stale (their code changed after `verified:`).

    engine_doctor.py status   regenerate ENGINE_STATUS.md — the single
                              generated answer to "what is actually true right
                              now". `status --check` fails if it is out of
                              date, the way a formatter does.

WHY THIS EXISTS. Documentation that is merely *written* drifts silently: a doc
claimed a 107 ms cache restore that was true only on the day it was measured,
and nothing noticed for a week. The fix is not more discipline, it is making
staleness mechanical — a doc that describes code touched after it was last
verified is a build finding, not a matter of anyone's memory.

Deliberately dependency-free (stdlib only): a checker nobody can run because
of a missing package is a checker that stops being run.
"""

from __future__ import annotations

import argparse
import fnmatch
import re
import subprocess
import sys
from dataclasses import dataclass, field
from datetime import date, datetime, timedelta, timezone
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
STATUS_FILE = REPO / "ENGINE_STATUS.md"

# ── The contract ─────────────────────────────────────────────────────────────
# status: what KIND of claim the document makes. This drives whether staleness
# even applies — a `target` doc describes something that does not exist yet, so
# "the code changed" is not a defect in it.
STATUSES = {
    "as-built":   "describes code that exists; MUST match the tree",
    "target":     "describes intended design; not yet built",
    "decided":    "records a decision + rationale; frozen unless revisited",
    "reference":  "external/API reference material",
    "plan":       "roadmap / backlog; expected to churn",
    "unreviewed": "bootstrapped, nobody has classified it yet",
}

# tier: maturity of a SUBSYSTEM (info.md only). Each tier's evidence is
# mechanically checkable — that is the entire point. You cannot claim a tier
# you have not earned, so "stable" stops being a matter of opinion.
TIERS = ["prototype", "working", "hardened", "production"]
TIER_RULES = {
    "prototype":  "compiles and runs; no test obligation",
    "working":    "≥1 test listed in `tests:` and those tests exist",
    # "Survives hostile input and time" is measured by the endurance lanes, not
    # by unit tests — so hardened demands evidence from at least one of them,
    # whatever the subsystem's input source. A subsystem that additionally eats
    # untrusted BYTES must specifically be fuzzed.
    "hardened":   "working + ≥1 fuzz/soak/stress test (and specifically a fuzz"
                  " test when parses-external-input) + doc not stale",
    "production": "hardened + exercised on every CI platform + a perf claim"
                  " backed by a test",
}

# Endurance lanes, recognised by test filename (mirrors tests/CMakeLists labels).
ENDURANCE = ("fuzz", "soak", "stress")

REQUIRED = ["status"]                     # every doc
REQUIRED_INFO = ["status", "tier"]        # info.md additionally declares tier

# Docs that are exempt: generated files and third-party trees.
# Build outputs, matched at the REPO ROOT only. Matching them as any path
# component swallowed src/tools/build/info.md — a doc silently invisible to the
# checker, which is the exact failure this tool exists to prevent. Nested
# directories legitimately carry these names (src/tools/build is source).
EXCLUDE_ROOTS = {"build", "build-asan", "build-ship", "dist"}
# These nest by nature: a project's .cache, a kit's build dir, submodule .git
# dirs. Matched at any depth.
# vendored code nests too — modules/assetlib/third_party/ is not ours.
EXCLUDE_DIRS  = {".git", "node_modules", ".cache", ".kitbuild", "third_party"}


def _tracked_docs() -> set[str] | None:
    """Repo-relative *.md paths that git actually TRACKS (None if not a repo).

    The doctor must see the same tree a fresh clone does, or its output is not
    reproducible — and `status --check` compares generated output. Two ways
    that broke:

      * `Kits/` and `fps_shooter/` are gitignored on purpose (they are separate
        repos). Their READMEs exist on a developer machine and nowhere else, so
        a locally generated ENGINE_STATUS.md listed docs CI could not see.
      * A submodule's docs are present or absent depending on whether the
        checkout used `submodules: recursive`. CI's doc lane deliberately does
        not.

    Either way `status --check` failed on every commit no matter what was
    written, which makes the gate noise rather than signal. Tracked-only makes
    the answer identical everywhere by construction.
    """
    try:
        out = subprocess.run(["git", "-C", str(REPO), "ls-files", "*.md"],
                             capture_output=True, text=True, check=False)
    except OSError:
        return None
    if out.returncode != 0:
        return None                      # not a git checkout — count everything
    return {line for line in out.stdout.splitlines() if line}


TRACKED_DOCS = _tracked_docs()


# ── Front-matter parsing ─────────────────────────────────────────────────────
@dataclass
class Doc:
    path: Path
    meta: dict = field(default_factory=dict)
    has_fm: bool = False
    body_start: int = 0

    @property
    def rel(self) -> str:
        return self.path.relative_to(REPO).as_posix()

    @property
    def is_info(self) -> bool:
        return self.path.name == "info.md"

    def get_list(self, key: str) -> list[str]:
        v = self.meta.get(key, [])
        return v if isinstance(v, list) else [v]


def parse_front_matter(path: Path) -> Doc:
    """Minimal YAML subset: `key: value` and `- item` lists between --- fences.

    Intentionally not PyYAML — the schema is six keys deep and a hand parser
    keeps the tool dependency-free (see module docstring).
    """
    doc = Doc(path=path)
    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return doc
    if not lines or lines[0].strip() != "---":
        return doc

    end = next((i for i in range(1, len(lines)) if lines[i].strip() == "---"), None)
    if end is None:
        return doc

    doc.has_fm = True
    doc.body_start = end + 1

    # ` # ...` is a trailing comment (YAML rules: whitespace before the hash).
    # Values are paths, which may legitimately contain '#', so only a hash
    # preceded by whitespace ends the value.
    def strip_comment(s: str) -> str:
        return re.sub(r"\s+#.*$", "", s).strip()

    key = None
    for raw in lines[1:end]:
        line = raw.rstrip()
        if not line.strip() or line.lstrip().startswith("#"):
            continue                       # whole-line comment
        if line.lstrip().startswith("- ") and key:
            doc.meta.setdefault(key, [])
            if not isinstance(doc.meta[key], list):
                doc.meta[key] = [doc.meta[key]]
            doc.meta[key].append(strip_comment(line.lstrip()[2:]))
            continue
        m = re.match(r"^([A-Za-z][\w-]*)\s*:\s*(.*)$", line)
        if m:
            key, val = m.group(1), strip_comment(m.group(2))
            doc.meta[key] = val if val else []
    return doc


def submodule_paths() -> set[str]:
    """Repo-relative paths of git submodules.

    Their docs belong to THEIR repo and are governed by its contract — this
    tool must not edit or gate files another project owns (modules/hid is a
    real engine subsystem but a separate deliverable).
    """
    out = set()
    gm = REPO / ".gitmodules"
    if not gm.exists():
        return out
    for line in gm.read_text(encoding="utf-8", errors="replace").splitlines():
        m = re.match(r"\s*path\s*=\s*(.+)$", line)
        if m:
            out.add(m.group(1).strip())
    return out


def find_docs() -> list[Doc]:
    subs = submodule_paths()
    out = []
    for p in sorted(REPO.rglob("*.md")):
        rel = p.relative_to(REPO).as_posix()
        parts = p.relative_to(REPO).parts
        if parts and parts[0] in EXCLUDE_ROOTS:
            continue
        rel_str = str(p.relative_to(REPO))
        # Untracked/ignored (Kits/, fps_shooter/) and submodule-owned docs are
        # invisible to a fresh clone — see _tracked_docs().
        if TRACKED_DOCS is not None and rel_str not in TRACKED_DOCS:
            continue
        if any(part in EXCLUDE_DIRS for part in parts):
            continue
        if any(rel == s or rel.startswith(s + "/") for s in subs):
            continue                      # another repo's contract
        if p == STATUS_FILE:
            continue                      # generated; not itself a contract
        # ── Bug RECORDS are not documents ───────────────────────────────────
        # docs/process/bugs/BUG-*.md have their own schema (found/status/class/
        # pinned-by) and their own validator, `check_bugs()`, which checks all of
        # it including that every pinned-by test exists. They have no
        # front-matter and are not supposed to: `status:`/`covers:`/`verified:`
        # describe a document that makes claims about code, and a bug record
        # makes a claim about one past defect.
        #
        # Without this they were scanned as documents, and the split into one
        # file per bug turned that into 38 "no front-matter" warnings in a list
        # that had 8 real ones — burying exactly the staleness signal the gate
        # exists to raise. It also pushed ENGINE_STATUS.md's doc count 72 -> 112
        # and its "Unreviewed docs" 33 -> 71, so the headline number stopped
        # meaning "docs nobody has classified" and started meaning "mostly bug
        # records".
        #
        # This is the same family as BUG-0037 one commit earlier: the rule was
        # right and what it measured was not. There the gate counted documents as
        # code; here it counted records as documents.
        if p.parent == BUG_DIR:
            continue
        out.append(parse_front_matter(p))
    return out


# ── Git helpers ──────────────────────────────────────────────────────────────
def git(*args: str) -> str:
    try:
        return subprocess.run(["git", "-C", str(REPO), *args],
                              capture_output=True, text=True,
                              check=False).stdout.strip()
    except OSError:
        return ""


def is_shallow() -> bool:
    """A shallow clone cannot answer 'when did this last change?'.

    Every file's last commit collapses to the tip, so EVERY doc reads as
    changed today and the whole tree looks stale. CI hit exactly this: a
    `fetch-depth: 1` checkout turned the staleness check into a machine that
    fails the gating leg for reasons that do not exist. Detecting it and
    refusing to make the claim beats emitting confident nonsense.
    """
    return git("rev-parse", "--is-shallow-repository") == "true"


def last_change(paths: list[str]) -> str:
    """ISO date of the most recent change to any of `paths` ('' if none).

    Counts UNCOMMITTED work, and that is the point. Staleness was computed from
    `git log` alone, so a change sitting in the working tree was invisible: you
    edit src/core, run `check`, it passes because the edit is not in history yet,
    you commit — and now it is — and CI fails on a doc that was already stale
    when you looked. Guaranteed round-trip for every commit touching a
    `hardened` subsystem without a doc bump, and it cost one (BUG-0030).

    A dirty covered path is therefore treated as changed TODAY: the same answer
    CI will give a minute later, delivered while it is still cheap. CI itself is
    unaffected — it checks out a clean tree, so nothing is ever dirty there.

    Bumping `verified:` in the same edit makes code and doc dates equal, and the
    rule is `code > verified`, so the intended workflow passes.
    """
    existing = [p for p in paths if (REPO / p.rstrip("/*")).exists()
                or any(REPO.glob(p))]
    if not existing:
        return ""
    # DOCUMENTATION IS NOT CODE, and counting it as code punishes the one
    # behaviour this whole script exists to encourage (BUG-0037).
    #
    # `covers:` names directories, and directories contain their own docs —
    # src/runtime/ holds src/runtime/docs/, src/render/ holds issues.md. Without
    # this exclusion, editing ANY markdown under a covered path marks that
    # subsystem's info.md stale, and at `tier: hardened` that is a commit-blocking
    # ERROR. So correcting a stale document made an unrelated document stale, and
    # the only way to a clean gate was to re-verify a subsystem nothing had
    # touched. Improving docs cost more than neglecting them.
    #
    # Same family as BUG-0027 (a generated file gated on content the commit
    # itself changes) and BUG-0030 (a gate you could not see until after the
    # commit): the rule was right and what it measured was not.
    #
    # `:(exclude)` is a git pathspec, so both the log and the status query answer
    # the same question — a divergence here would put the committed and dirty
    # halves on different definitions of "changed".
    NOT_CODE = [":(exclude)*.md"]
    committed = git("log", "-1", "--format=%cs", "--", *existing, *NOT_CODE)
    committed = committed.splitlines()[0] if committed else ""
    # --porcelain lists modified, staged and untracked entries alike; any output
    # means this doc's covered code differs from HEAD right now.
    if git("status", "--porcelain", "--", *existing, *NOT_CODE).strip():
        today = date.today().isoformat()
        return max(committed, today) if committed else today
    return committed


# Evaluated once: every doc asks the same question, and `git rev-parse` per doc
# would be 60+ subprocesses for one constant.
SHALLOW = is_shallow()


def expand(pattern: str) -> list[Path]:
    """A covers/tests entry -> real paths. Accepts dirs, files and globs."""
    p = REPO / pattern
    if p.exists():
        return [p]
    return [q for q in REPO.glob(pattern) if q.exists()]


# ── Checks ───────────────────────────────────────────────────────────────────
@dataclass
class Finding:
    level: str          # "error" | "warn" | "info"
    doc: str
    msg: str


# ── The bug ledger ───────────────────────────────────────────────────────────
# Every bug that has ever been found, and the test that stops it coming back.
#
# The practice already existed in prose: engineering-standards.md §4.2 says "a
# regression proof for bug fixes — reintroduce the bug, watch the test fail,
# restore." What it lacked was ENFORCEMENT. Fixed bugs were recorded as ✅ marks
# scattered across twelve issues.md files, naming their tests in sentences, so
# deleting a test silently orphaned the proof and nothing anywhere could answer
# "which bugs have no regression test?".
#
# This is the CAD-kernel discipline applied to the whole engine rather than only
# to the parsers: tests/fuzz/corpus/*/regressions.seeds already pins every bug
# the fuzzers found, forever, and it works. The difference is that a seed only
# exists for bugs reachable by feeding bytes to a parser — which is a minority.
# ABI breaks, races, lifetime errors and build-graph mistakes need the same
# permanence and had nowhere to live.
#
# The load-bearing field is `pinned-by`. A ledger entry naming a test that does
# not exist is an ERROR, which is what turns "we should write a test" into a
# gate.
# ── One file per bug, not one file of bugs ──────────────────────────────────
# The ledger was a single markdown file. It went from 245 lines to 1051 in five
# days — ~28 lines an entry, and entries grow after they are written, so the
# count rose even on days that added none. Extrapolated that is ~5 000 lines by
# October, and the failure it produces is not "the file is big": it is that
# `grep` stops answering the question. A match in a 5 000-line file needs
# `-B5 -A8` to see its entry and can still straddle two of them.
#
# `docs/process/bugs/BUG-NNNN-short-title.md` fixes that by making the FILENAME
# the answer:
#
#     grep -rl "operator new" docs/process/bugs/
#     -> docs/process/bugs/BUG-0028-operator-new-under-promised-alignment.md
#
# Three things fall out for free: every `grep -r` match line carries the id and
# the title with no flags, `git log` over one file is that bug's history alone,
# and two branches adding entries stop colliding on one append region.
#
# NO GENERATED INDEX, deliberately. The directory listing is the index. A
# checked-in index file would have to be regenerated by the same commit that
# adds an entry, which is precisely the shape of BUG-0027.
BUG_DIR = REPO / "docs" / "process" / "bugs"
# The handbook — the rule, the schema, the classes. No entries live here any
# more, so nothing parses it; it is named only so the self-pin check below can
# refuse it, and so this constant does not have to be reinvented by the next
# thing that needs the path.
BUG_LEDGER = REPO / "docs" / "process" / "bug-ledger.md"

# The class decides the SHAPE of the pinning test, which is the practical value
# of recording it: it answers "what kind of test do I write?" mechanically
# instead of leaving it to judgement each time.
BUG_CLASSES = {
    "memory":    "out-of-bounds, use-after-free, leak     -> ASan/UBSan lane + a targeted test",
    "threading": "race, deadlock, livelock                -> TSan lane + stress",
    "abi":       "layout, versioning, symbol contract     -> static asserts + an OFFSET test",
    "parse":     "malformed or hostile input              -> a corpus seed",
    "numeric":   "determinism, precision, overflow        -> golden-value test",
    "perf":      "a regression in time or memory          -> perf test with a threshold",
    "build":     "link graph, target wiring, packaging    -> assert on the built artifact",
    "logic":     "plain wrong behaviour                   -> ordinary unit test",
    "coverage":  "a check that silently never ran         -> make it run, then assert it",
}

BUG_REQUIRED = ("found", "class", "where", "symptom", "cause", "status")

# ── `status`, and why it had to become a field ──────────────────────────────
# `pinned-by` was required unconditionally, so an entry recording a bug that was
# found but NOT fixed had nowhere to put that. Two entries solved it by writing
# `pinned-by: docs/process/bug-ledger.md` — pointing at the ledger itself. The
# gate only checks the path exists, and that path is the file doing the
# checking, so those entries could never fail it.
#
# The cost was not hypothetical. BUG-0023 sat marked "NOT FIXED" for two days
# after its fix shipped (tests/audio_provider_asan_test.cpp), and nothing could
# notice, because to the gate a self-referential pin looks exactly like a real
# proof. A ledger that reports a gap which has been closed is worse than one
# missing the entry: someone re-does the work.
#
# So the state is explicit. `open` needs no proof and MUST NOT claim one;
# `fixed` requires a real one. Self-referential pins are rejected outright.
BUG_STATES = ("open", "fixed")

_BUG_SELF_PIN = ("docs/process/bug-ledger.md", "docs/process/bugs")

_BUG_HEAD = re.compile(r"^##\s+(BUG-\d{4})\b\s*(?:—|-)?\s*(.*)$")
_BUG_FIELD = re.compile(r"^-\s+([a-z-]+):\s*(.*)$")


def parse_bug_ledger() -> list[dict]:
    """Entries as dicts, one per file in BUG_DIR.

    Format is deliberately stdlib-parseable — this script has no third-party
    dependencies and adding one for a bug list would be a poor trade.

    Sorted by filename, which sorts by id, because BUG-NNNN is zero-padded. That
    is worth one sentence: it means `bugs` output and error ordering stay stable
    as files are added, without the script knowing anything about ordering.
    """
    if not BUG_DIR.is_dir():
        return []
    entries: list[dict] = []
    for path in sorted(BUG_DIR.glob("BUG-*.md")):
        cur: dict | None = None
        for lineno, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            head = _BUG_HEAD.match(raw)
            if head:
                # A second heading in one file would silently hide an entry from
                # every check below, so it is refused rather than merged.
                if cur is not None:
                    cur.setdefault("_extra_heads", []).append(lineno)
                    continue
                cur = {"id": head.group(1), "title": head.group(2).strip(),
                       "line": lineno, "file": path}
                entries.append(cur)
                continue
            if cur is None:
                continue
            fld = _BUG_FIELD.match(raw)
            if fld:
                cur[fld.group(1)] = fld.group(2).strip()
        if cur is None:
            entries.append({"id": path.stem.split("-")[0] + "-" + path.stem.split("-")[1],
                            "title": "", "line": 1, "file": path, "_no_head": True})
    return entries


# Fixed bugs, one line each. Their records are in git (docs/README.md, Old
# pages); the line keeps the id taken and its test required.
FIXED_BUGS = BUG_DIR / "FIXED.md"
_FIXED_ROW = re.compile(r"^\| (BUG-\d{4}) \| ([a-z]+) \| (.+) \| (.+) \|$")


def parse_fixed_bugs() -> list[dict]:
    if not FIXED_BUGS.exists():
        return []
    out = []
    for n, line in enumerate(FIXED_BUGS.read_text(encoding="utf-8").splitlines(), 1):
        if not line.startswith("| BUG-"):
            continue
        m = _FIXED_ROW.match(line)
        out.append({"line": n, "file": FIXED_BUGS, "text": line,
                    **(dict(zip(("id", "class", "title", "pinned-by"), m.groups())) if m else {})})
    return out


def check_bug_records_are_not_docs(docs: list[Doc]) -> list[Finding]:
    """Bug records must never appear in the DOCUMENT scan (BUG-0039).

    `find_docs()` skips `BUG_DIR`, so this looks circular and is not: it globs
    BUG_DIR directly and asks whether any of those paths came back in the
    document list. Delete the exclusion and this fires, which is the point —
    without it the fix was pinned by nothing.

    An ERROR rather than a warning, deliberately, because the failure it guards
    is *warning noise*: 38 records scanned as documents produced 38
    "no front-matter" warnings alongside 8 real staleness ones, and pushed
    ENGINE_STATUS.md's "Unreviewed docs" from 33 to 71. A regression that
    degrades the warning channel cannot be reported through the warning channel.
    """
    if not BUG_DIR.is_dir():
        return []
    scanned = {d.rel for d in docs}
    offenders = [str(p.relative_to(REPO)) for p in sorted(BUG_DIR.glob("BUG-*.md"))
                 if str(p.relative_to(REPO)) in scanned]
    if not offenders:
        return []
    return [Finding("error", offenders[0],
                    f"bug records are being scanned as documents "
                    f"({len(offenders)} of them). They have their own schema and "
                    f"their own validator (check_bugs); scanning them as "
                    f"documents buries the real staleness warnings and inflates "
                    f"ENGINE_STATUS.md's doc counts. See find_docs()'s BUG_DIR "
                    f"exclusion.")]


def check_bugs() -> list[Finding]:
    f: list[Finding] = []
    entries = parse_bug_ledger()
    fixed = parse_fixed_bugs()
    if not entries and not fixed:
        return [Finding("warn", str(BUG_DIR.relative_to(REPO)),
                        "no ledger entries found")]

    seen: dict[str, str] = {}
    frel = str(FIXED_BUGS.relative_to(REPO))
    for e in fixed:
        if "id" not in e:
            f.append(Finding("error", frel, f"line {e['line']} is not `| id | class | what | pinned by |`"))
            continue
        if e["id"] in seen:
            f.append(Finding("error", frel, f"{e['id']} is listed twice"))
        seen[e["id"]] = frel
        if e["class"] not in BUG_CLASSES:
            f.append(Finding("error", frel, f"{e['id']}: unknown class `{e['class']}`"))
        for item in (x.strip() for x in e["pinned-by"].split(",")):
            if not (REPO / item.split("::", 1)[0].strip()).exists():
                f.append(Finding("error", frel, f"{e['id']}: `{item}` does not exist "
                                 "— the regression proof is orphaned"))
    for e in entries:
        bid = e["id"]
        # Findings name the ENTRY'S OWN FILE, not a line number in a shared one.
        # That is most of the point of the split: the report is now a path you
        # can open, and it stays correct when entries above it change size.
        rel = str(e["file"].relative_to(REPO))

        if e.get("_no_head"):
            f.append(Finding("error", rel,
                             "no `## BUG-NNNN — title` heading; the file is not an entry"))
            continue
        for extra in e.get("_extra_heads", []):
            f.append(Finding("error", rel,
                             f"a second `## BUG-` heading at line {extra} — one bug per "
                             f"file, or everything after the first is invisible to this gate"))

        # The filename carries the id, so the two can disagree — which is what a
        # copy-pasted entry looks like, and it would put a real bug under
        # another bug's name in every grep result.
        if not e["file"].name.startswith(bid + "-"):
            f.append(Finding("error", rel,
                             f"filename does not start with `{bid}-` — the id in the "
                             f"heading and the id in the name must match"))

        if bid in seen:
            f.append(Finding("error", rel,
                             f"{bid} also declared in {seen[bid]} "
                             f"— ids are permanent, never reused"))
        seen[bid] = rel

        for key in BUG_REQUIRED:
            if not e.get(key):
                f.append(Finding("error", rel, f"{bid}: missing `{key}:`"))

        # ── status, and what each state may claim ───────────────────────────
        st = e.get("status", "")
        pin = e.get("pinned-by", "")
        if st and st not in BUG_STATES:
            f.append(Finding("error", rel,
                             f"{bid}: unknown status `{st}` (want: {'/'.join(BUG_STATES)})"))
        elif st == "fixed" and not pin:
            f.append(Finding("error", rel,
                             f"{bid}: `status: fixed` requires `pinned-by:` — a fix "
                             f"without a failing test is not fixed, it is edited"))
        elif st == "open" and pin and pin.lower() not in ("none", "n/a"):
            f.append(Finding("error", rel,
                             f"{bid}: `status: open` must not claim `pinned-by: {pin}` "
                             f"— use `none`, or mark it fixed"))
        # Pointing at the ledger itself passes an existence check and proves
        # nothing. BUG-0023 hid a shipped fix behind exactly this for two days.
        if any(pin.startswith(s) for s in _BUG_SELF_PIN):
            f.append(Finding("error", rel,
                             f"{bid}: `pinned-by: {pin}` points at the ledger itself, "
                             f"which always exists — name a test, or `status: open`"))

        cls = e.get("class", "")
        if cls and cls not in BUG_CLASSES:
            f.append(Finding("error", rel,
                             f"{bid}: unknown class `{cls}` "
                             f"(want: {'/'.join(sorted(BUG_CLASSES))})"))

        # THE GATE. A regression proof that does not exist is not a proof, and a
        # ledger of unenforced good intentions is worse than no ledger — it
        # reads as coverage that is not there.
        for field in ("pinned-by", "where"):
            spec = e.get(field, "")
            if not spec or spec.lower() in ("none", "n/a"):
                continue
            for item in (p.strip() for p in spec.split(",")):
                path = item.split("::", 1)[0].strip()   # allow file::case
                if not path:
                    continue
                # `where: path (removed 2026-11-14; WO-079)`: the code the bug
                # lived in has since been deleted, and the entry says so. Only
                # for `where` — a removed regression proof is still orphaned.
                if field == "where" and "(removed" in path:
                    continue
                if not (REPO / path).exists():
                    lvl = "error" if field == "pinned-by" else "warn"
                    f.append(Finding(lvl, rel,
                                     f"{bid}: `{field}: {path}` does not exist"
                                     + (" — the regression proof is orphaned"
                                        if field == "pinned-by" else "")))
    return f


# ── Size and links ───────────────────────────────────────────────────────────
# The docs reached 39,000 lines (2026-12): nobody could read them, so nobody
# could tell which were true. Over the limit, remove something finished
# (docs/README.md, Keeping it small) instead of raising it.
DOC_LIMIT = 12420   # raised by the owner: 11500 -> 12000 on 2026-12-06 (WO-126), -> 12300 on 2026-12-07 (build pipeline, WO-127..130), -> 12320 on 2026-12-10 (WO-155, BUG-0286..0291), -> 12420 on 2026-12-10 (frame-graph.md)
PAGE_LIMIT = 520
GENERATED_PAGES = ("docs/work/BOARD.md", "docs/process/decisions/README.md", "ENGINE_STATUS.md")
_LINK = re.compile(r"(?<!!)\[[^\]\n]*\]\(([^)\s]+)\)")


def size_checked_docs() -> list[str]:
    """The pages the size limit counts: what git tracks or, outside a checkout
    (an exported tree), every *.md that is not build output or vendored. It was
    `TRACKED_DOCS or ()`, so outside git it counted nothing and passed."""
    if TRACKED_DOCS is not None:
        return sorted(TRACKED_DOCS)
    out = []
    for p in REPO.rglob("*.md"):
        parts = p.relative_to(REPO).parts
        if parts[0] in EXCLUDE_ROOTS or parts[0].startswith("build") or any(x in EXCLUDE_DIRS for x in parts):
            continue
        out.append(p.relative_to(REPO).as_posix())
    return sorted(out)


def check_size_and_links() -> list[Finding]:
    f: list[Finding] = []
    total = 0
    subs = submodule_paths()
    for rel in size_checked_docs():
        p = REPO / rel
        if not p.exists() or "third_party" in Path(rel).parts or any(rel.startswith(s + "/") for s in subs):
            continue
        lines = p.read_text(encoding="utf-8", errors="replace").splitlines()
        total += len(lines)
        if len(lines) > PAGE_LIMIT and rel not in GENERATED_PAGES:
            f.append(Finding("error", rel, f"{len(lines)} lines; a page may have {PAGE_LIMIT}"))
        code = False
        for n, line in enumerate(lines, 1):
            if line.lstrip().startswith("```"):
                code = not code
            if code:
                continue
            for target in _LINK.findall(re.sub(r"`[^`]*`", "", line)):
                path = target.split("#", 1)[0]
                if not path or "://" in path or path.startswith("mailto:"):
                    continue
                if not (p.parent / path).exists():
                    f.append(Finding("error", rel, f"line {n}: link to {path}, which does not exist"))
    if total > DOC_LIMIT:
        f.append(Finding("error", "docs/README.md",
                         f"the docs are {total} lines; the limit is {DOC_LIMIT}. Remove finished "
                         "work (Keeping it small), do not raise the limit"))
    return f


def check_docs(docs: list[Doc], strict_missing: bool) -> list[Finding]:
    f: list[Finding] = []
    # ── "Today" is a timezone question, and it broke the gating leg ──────────
    # `verified:` is a DATE with no timezone. A contributor at UTC+5:30 writing
    # today's local date produces a stamp that a UTC runner, for five and a half
    # hours out of every day, reads as the FUTURE — which this treats as a hard
    # error. That is exactly what happened: three docs stamped 2026-08-25 from a
    # machine where it was, failing on a runner where it was still the 24th.
    #
    # So: compare against UTC, and allow one day of slack. The check exists to
    # catch a TYPO — a doc stamped 2027, or a year transposed — not to police
    # which side of midnight UTC someone lives on. A day of tolerance costs the
    # check nothing it was ever able to detect.
    today = (datetime.now(timezone.utc).date() + timedelta(days=1)).isoformat()

    for d in docs:
        if not d.has_fm:
            # Missing front-matter is a WARNING by default so the contract can
            # be adopted incrementally instead of blocking on a 29-file rewrite.
            f.append(Finding("error" if strict_missing else "warn", d.rel,
                             "no front-matter (run: engine_doctor.py bootstrap)"))
            continue

        for key in (REQUIRED_INFO if d.is_info else REQUIRED):
            if key not in d.meta or d.meta[key] == []:
                f.append(Finding("error", d.rel, f"missing required key `{key}:`"))

        status = d.meta.get("status", "")
        if status and status not in STATUSES:
            f.append(Finding("error", d.rel,
                             f"unknown status `{status}` (want: {'/'.join(STATUSES)})"))

        tier = d.meta.get("tier", "")
        if tier and tier not in TIERS:
            f.append(Finding("error", d.rel,
                             f"unknown tier `{tier}` (want: {'/'.join(TIERS)})"))

        # Referenced paths must exist. A doc pointing at a file that was moved
        # or deleted is the cheapest possible drift signal, so it is an error.
        for key in ("covers", "tests"):
            for entry in d.get_list(key):
                if not expand(entry):
                    f.append(Finding("error", d.rel,
                                     f"`{key}:` path does not exist: {entry}"))

        verified = str(d.meta.get("verified", "") or "")
        if verified and not re.match(r"^\d{4}-\d{2}-\d{2}$", verified):
            f.append(Finding("error", d.rel,
                             f"`verified:` must be YYYY-MM-DD, got `{verified}`"))
        elif verified > today:
            f.append(Finding("error", d.rel,
                             f"`verified:` is in the future ({verified}; "
                             f"UTC today is "
                             f"{datetime.now(timezone.utc).date().isoformat()})"))

        # ── Staleness: the whole reason this tool exists ──────────────────
        # Only as-built docs make claims about current code, so only they can
        # go stale. Compare the doc's verified date against the last commit
        # touching the code it covers.
        if status == "as-built":
            covers = d.get_list("covers")
            if not covers:
                f.append(Finding("error", d.rel,
                                 "status `as-built` requires `covers:` "
                                 "(otherwise staleness cannot be checked)"))
            elif not verified:
                f.append(Finding("error", d.rel,
                                 "status `as-built` requires `verified:`"))
            else:
                # Shallow clones cannot answer this — see is_shallow().
                changed = "" if SHALLOW else last_change(covers)
                if changed and changed > verified:
                    f.append(Finding("warn", d.rel,
                                     f"STALE: covered code changed {changed}, "
                                     f"doc verified {verified} — re-verify and "
                                     f"bump `verified:`"))

        # ── Tier evidence ────────────────────────────────────────────────
        if d.is_info and tier:
            tests = d.get_list("tests")
            if tier in ("working", "hardened", "production") and not tests:
                f.append(Finding("error", d.rel,
                                 f"tier `{tier}` requires ≥1 entry in `tests:` "
                                 f"— {TIER_RULES[tier]}"))
            if tier in ("hardened", "production"):
                endurance = [t for t in tests
                             if any(k in Path(t).name.lower() for k in ENDURANCE)]
                if not endurance:
                    f.append(Finding("error", d.rel,
                                     f"tier `{tier}` requires ≥1 fuzz/soak/stress "
                                     "test in `tests:` — unit tests alone do not "
                                     "show it survives hostile input or time"))
                if d.meta.get("parses-external-input", "").lower() in ("1", "true", "yes"):
                    fuzzy = [t for t in tests if "fuzz" in Path(t).name.lower()]
                    if not fuzzy:
                        f.append(Finding("error", d.rel,
                                         f"tier `{tier}` + parses-external-input "
                                         "requires a FUZZ test in `tests:` (untrusted "
                                         "bytes need a fuzzer, not just stress)"))
                if status == "as-built" and verified and not SHALLOW:
                    changed = last_change(d.get_list("covers"))
                    if changed and changed > verified:
                        f.append(Finding("error", d.rel,
                                         f"tier `{tier}` requires a fresh doc, "
                                         f"but it is stale (code {changed} > "
                                         f"verified {verified})"))
            if tier == "production" and not d.meta.get("perf-test"):
                f.append(Finding("warn", d.rel,
                                 "tier `production` wants `perf-test:` naming the "
                                 "test that holds its performance claim"))
    return f


# ── Contracts ────────────────────────────────────────────────────────────────
# A CONTRACT is a subsystem boundary other code is written against: an
# interface, a C ABI, a set of free functions, or a data layout. Each one is a
# document in docs/contracts/ whose front-matter names the pieces and whose body
# states the MEANING — the half of a contract a header cannot carry. See
# docs/contracts/README.md for the format and docs/plans/subsystem-contracts.md
# for why.
#
# Everything the chart shows is DERIVED from the tree, like the tier table:
# whether the header and each implementation exist, how many files outside the
# owner use the header, which implementations a test actually exercises, and
# whether that test is registered with ctest. Only `state` is declared, and it
# is checked against evidence the same way a tier is.
CONTRACT_DIR = "docs/contracts/"
CONTRACT_KINDS = {
    "interface": "abstract C++ class(es) implemented elsewhere",
    "c-abi":     "C structs + function tables, stable across builds/languages",
    "functions": "free functions over opaque handles, one implementation linked",
    "data":      "a data layout and who may write/read it (ECS components)",
}
CONTRACT_STATES = ["planned", "provisional", "frozen"]
CONTRACT_RULES = {
    "planned":     "declared intent; the header may not exist yet",
    "provisional": "header exists + ≥1 implementation exists; may still change",
    "frozen":      "provisional + a null (or `null: none` explained under "
                   "Nothing) + ≥1 registered test + all five meaning sections "
                   "written; changes only by adding or by versioning",
}
IMPL_KINDS = ("real", "null", "fake", "stub")
# The meaning half: one `## <name>` section each in the contract's body.
SEMANTICS = ("Nothing", "Ownership", "Threading", "Timing", "Errors")
_UNWRITTEN = re.compile(r"^\s*(not yet written|todo|tbd)\b", re.I)


@dataclass
class Impl:
    kind: str
    path: str            # "" when the entry is `none`
    symbol: str = ""     # optional: "path#Symbol" names a class inside the file


@dataclass
class Contract:
    doc: Doc
    name: str
    kind: str
    state: str
    owner: str
    header: str
    impls: list
    tests: list
    semantics: dict      # section -> written?


def _parse_impl(entry: str) -> Impl | None:
    m = re.match(r"^(\w+)\s*:\s*(.+)$", entry.strip())
    if not m:
        return None
    kind, rest = m.group(1), m.group(2).strip()
    if rest.lower().startswith("none"):
        return Impl(kind, "")
    path, _, sym = rest.partition("#")
    return Impl(kind, path.strip(), sym.strip())


def _semantic_sections(path: Path, body_start: int) -> dict:
    """Which of SEMANTICS have a `## Name` section with real content."""
    try:
        lines = path.read_text(encoding="utf-8", errors="replace").splitlines()[body_start:]
    except OSError:
        return {k: False for k in SEMANTICS}
    found: dict = {}
    current = None
    for line in lines:
        m = re.match(r"^##\s+(\w+)", line)
        if m:
            current = m.group(1) if m.group(1) in SEMANTICS else None
            if current:
                found.setdefault(current, [])
            continue
        if current and line.strip():
            found[current].append(line)
    return {k: bool(found.get(k)) and not _UNWRITTEN.match(found[k][0]) for k in SEMANTICS}


def find_contracts(docs: list) -> list:
    out = []
    for d in docs:
        if not d.rel.startswith(CONTRACT_DIR) or "contract" not in d.meta:
            continue
        impls = [i for i in (_parse_impl(e) for e in d.get_list("implementations")) if i]
        out.append(Contract(
            doc=d, name=str(d.meta.get("contract", "")), kind=str(d.meta.get("kind", "")),
            state=str(d.meta.get("state", "")), owner=str(d.meta.get("owner", "")),
            header=str(d.meta.get("header", "") or ""), impls=impls,
            tests=d.get_list("tests"),
            semantics=_semantic_sections(d.path, d.body_start)))
    return sorted(out, key=lambda c: c.name)


_CTEST_TEXT: str | None = None


def test_registered(test_path: str) -> bool:
    """Is this test built AND run? A test file with an executable and no
    add_test ran nowhere for weeks once (hid_ring_test), so 'exists' is not
    evidence. Registration is: its stem appears as an engine_test/add_test
    name in tests/CMakeLists.txt (a directory counts by its own name)."""
    global _CTEST_TEXT
    if _CTEST_TEXT is None:
        try:
            _CTEST_TEXT = (REPO / "tests" / "CMakeLists.txt").read_text(encoding="utf-8")
        except OSError:
            _CTEST_TEXT = ""
    stem = Path(test_path).stem
    word = rf"\b{re.escape(stem)}\b"
    # engine_test(stem ...) / engine_fuzz_target(stem ...), or any add_test(...)
    # whose NAME or COMMAND is the executable (add_test(NAME x COMMAND stem)).
    if re.search(rf"(engine_test|engine_fuzz_target)\s*\(\s*{re.escape(stem)}\b", _CTEST_TEXT):
        return True
    if any(re.search(word, m) for m in re.findall(r"add_test\s*\(([^)]*)\)", _CTEST_TEXT)):
        return True
    # A test that is a DIRECTORY (a Cargo suite) is run by a custom command
    # naming that directory.
    return (REPO / test_path).is_dir() and re.search(word, _CTEST_TEXT) is not None


def _read_tree_text(rel: str) -> str:
    p = REPO / rel
    if p.is_dir():
        chunks = []
        for q in sorted(p.rglob("*")):
            if q.is_file() and q.suffix in (".c", ".cc", ".cpp", ".h", ".hpp", ".rs", ".py", ".lua"):
                try:
                    chunks.append(q.read_text(encoding="utf-8", errors="ignore"))
                except OSError:
                    pass
        return "\n".join(chunks)
    try:
        return p.read_text(encoding="utf-8", errors="ignore")
    except OSError:
        return ""


def impl_exercised(impl: Impl, tests: list) -> bool:
    """Does any listed test NAME this implementation — its symbol, or its
    file's stem (an #include, a link target, a class)? Weaker than coverage,
    stronger than trust: a test that never mentions the null renderer cannot
    be testing it."""
    if not impl.path:
        return False
    if impl.symbol:
        # A class inside a file: the test must name the class.
        pats = [re.compile(rf"(?<![A-Za-z0-9_]){re.escape(impl.symbol)}(?![A-Za-z0-9_])")]
    elif impl.path.endswith((".h", ".hpp")):
        # A header implementation: the test must INCLUDE it. A word in a
        # comment ("the renderer that does nothing") is not evidence.
        inc = re.sub(r"^(src|include)/", "", impl.path)
        inc = re.sub(r"^modules/[^/]+/include/", "", inc)
        pats = [re.compile(rf'#\s*include\s*[<"][^>"]*{re.escape(inc)}[>"]')]
    else:
        # A source file is linked, not included; its stem as a whole word is
        # the best static evidence available (weaker, and said so here).
        pats = [re.compile(rf"(?<![A-Za-z0-9_]){re.escape(Path(impl.path).stem)}(?![A-Za-z0-9_])")]
    return any(p.search(_read_tree_text(t)) for p in pats for t in tests)


def header_users(header: str, owner: str) -> int:
    """Files outside the owner that #include the header: its fan-in."""
    if not header:
        return 0
    h = header
    for prefix in ("src/", "include/"):
        if h.startswith(prefix):
            h = h[len(prefix):]
    h = re.sub(r"^modules/[^/]+/include/", "", h)
    pat = re.compile(rf'#\s*include\s*[<"][^>"]*{re.escape(h)}[>"]')
    owner = owner.rstrip("/") + "/" if owner else "\0"
    n = 0
    for rel in git("ls-files", "src", "modules", "include", "tests", "experiments").split("\n"):
        if not rel or rel.startswith(owner) or rel == header:
            continue
        if not rel.endswith((".h", ".hpp", ".cpp", ".cc", ".c", ".mm")):
            continue
        try:
            if pat.search((REPO / rel).read_text(encoding="utf-8", errors="ignore")):
                n += 1
        except OSError:
            pass
    return n


# ── Platform rules ───────────────────────────────────────────────────────────
# A store or OS rule in a platform profile names its source and the day someone
# last read that source. Stores change their rules; a rule nobody has re-read
# in half a year is a guess, so the doctor says so.

PLATFORM_DIR = REPO / "src" / "tools" / "packaging" / "platforms"
RULE_MAX_AGE = timedelta(days=180)
AGED_KINDS = ("mandated", "recommended")


def check_platform_rules(today: date | None = None) -> list[Finding]:
    import json
    today = today or date.today()
    f: list[Finding] = []
    for path in sorted(PLATFORM_DIR.glob("*.platform.json")):
        rel = str(path.relative_to(REPO))
        try:
            # The profiles carry `//` line comments, as the C++ loader allows.
            text = "\n".join("" if l.lstrip().startswith("//") else l
                             for l in path.read_text(encoding="utf-8").splitlines())
            rules = json.loads(text).get("rules", [])
        except (OSError, ValueError) as e:
            f.append(Finding("error", rel, f"does not parse: {e}"))
            continue
        for rule in rules:
            if rule.get("kind") not in AGED_KINDS:
                continue
            rid = rule.get("id", "?")
            try:
                checked = date.fromisoformat(rule.get("checked", ""))
            except ValueError:
                f.append(Finding("error", rel, f"{rid}: `checked` is not a YYYY-MM-DD date"))
                continue
            age = today - checked
            if age > RULE_MAX_AGE:
                f.append(Finding("warn", rel,
                                 f"{rid} was last checked {age.days} days ago "
                                 f"— re-read {rule.get('source', 'its source')} "
                                 f"and update `checked`"))
    return f


def check_contracts(contracts: list) -> list:
    f = []
    seen = {}
    for c in contracts:
        rel = c.doc.rel
        if not c.name:
            f.append(Finding("error", rel, "contract has an empty `contract:` name"))
        elif c.name in seen:
            f.append(Finding("error", rel, f"contract `{c.name}` also declared in {seen[c.name]}"))
        seen.setdefault(c.name, rel)
        if c.kind not in CONTRACT_KINDS:
            f.append(Finding("error", rel, f"unknown contract kind `{c.kind}` "
                                           f"(want: {'/'.join(CONTRACT_KINDS)})"))
        if c.state not in CONTRACT_STATES:
            f.append(Finding("error", rel, f"unknown contract state `{c.state}` "
                                           f"(want: {'/'.join(CONTRACT_STATES)})"))
            continue
        if c.owner and not (REPO / c.owner).exists():
            f.append(Finding("error", rel, f"`owner:` does not exist: {c.owner}"))
        for i in c.impls:
            if i.kind not in IMPL_KINDS:
                f.append(Finding("error", rel, f"unknown implementation kind `{i.kind}` "
                                               f"(want: {'/'.join(IMPL_KINDS)})"))
            if i.path and not (REPO / i.path).exists():
                f.append(Finding("error", rel, f"implementation does not exist: {i.path}"))
            elif i.path and i.symbol and i.symbol not in _read_tree_text(i.path):
                f.append(Finding("error", rel, f"`{i.symbol}` not found in {i.path}"))
        for t in c.tests:
            if (REPO / t).exists() and not test_registered(t):
                f.append(Finding("error", rel, f"test is not registered with ctest: {t} "
                                               "(it builds, and nothing runs it)"))

        # ── State evidence, the same way a tier is earned ─────────────────
        if c.state == "planned":
            continue
        if not c.header or not (REPO / c.header).exists():
            f.append(Finding("error", rel, f"state `{c.state}` requires the header to "
                                           f"exist: {c.header or '(none given)'}"))
        if not any(i.path for i in c.impls):
            f.append(Finding("error", rel, f"state `{c.state}` requires ≥1 implementation "
                                           f"— {CONTRACT_RULES[c.state]}"))
        if c.state == "frozen":
            if not any(i.kind == "null" for i in c.impls):
                f.append(Finding("error", rel, "state `frozen` requires a `null:` entry "
                                               "(a path, or `none` explained under ## Nothing)"))
            if not [t for t in c.tests if (REPO / t).exists() and test_registered(t)]:
                f.append(Finding("error", rel, "state `frozen` requires ≥1 registered test"))
            missing = [k for k, ok in c.semantics.items() if not ok]
            if missing:
                f.append(Finding("error", rel, "state `frozen` requires every meaning section "
                                               f"written; missing: {', '.join(missing)}"))
    return f


def contract_rows(contracts: list) -> list:
    rows = []
    for c in contracts:
        impls = []
        for i in c.impls:
            if not i.path:
                impls.append(f"{i.kind}: none")
                continue
            name = i.symbol or Path(i.path).stem
            mark = "✓" if impl_exercised(i, c.tests) else "·"
            impls.append(f"{i.kind} `{name}` {mark}")
        registered = [t for t in c.tests if (REPO / t).exists() and test_registered(t)]
        rows.append({
            "name": c.name, "doc": c.doc.rel, "kind": c.kind, "state": c.state,
            "owner": c.owner, "users": header_users(c.header, c.owner) if c.state != "planned" or c.header else 0,
            "impls": impls, "tests": f"{len(registered)}/{len(c.tests)}",
            "meaning": f"{sum(c.semantics.values())}/{len(SEMANTICS)}",
        })
    order = {s: i for i, s in enumerate(reversed(CONTRACT_STATES))}
    rows.sort(key=lambda r: (order.get(r["state"], 9), -r["users"], r["name"]))
    return rows


# ── Status generation ────────────────────────────────────────────────────────
def subsystem_rows(docs: list[Doc]) -> list[dict]:
    rows = []
    for d in docs:
        if not d.is_info:
            continue
        covers = d.get_list("covers") or [str(d.path.parent.relative_to(REPO))]
        tests = d.get_list("tests")
        # SHALLOW-AWARE, like check_docs is. It was not, and that was a real
        # inconsistency rather than a cosmetic one: `git log` in a depth-1
        # checkout can only see the tip, so every subsystem's "code last changed"
        # came back as TODAY and the table sprouted a staleness warning on twenty
        # rows that were not stale. The checker refused to make that claim; the
        # renderer made it confidently. Refusing to answer beats emitting
        # confident nonsense — which is what is_shallow()'s own docstring says.
        changed = "" if SHALLOW else last_change(covers)
        verified = str(d.meta.get("verified", "") or "")
        stale = bool(changed and verified and changed > verified)
        rows.append({
            # An info.md does not always sit at the root of what it describes
            # (src/runtime's lives in src/runtime/docs/), so the first `covers:`
            # entry names the subsystem when present.
            "name": (covers[0].rstrip("/*") if d.meta.get("covers")
                     else d.path.parent.relative_to(REPO).as_posix()),
            "tier": d.meta.get("tier", "—"),
            "status": d.meta.get("status", "—"),
            "verified": verified or "never",
            "stale": stale,
            "tests": tests,
            "changed": changed or "—",
        })
    rows.sort(key=lambda r: (TIERS.index(r["tier"]) if r["tier"] in TIERS else -1,
                             r["name"]), reverse=True)
    return rows


def render_status(docs: list[Doc]) -> str:
    rows = subsystem_rows(docs)
    findings = check_docs(docs, strict_missing=False)
    errs = [x for x in findings if x.level == "error"]
    stale = [r for r in rows if r["stale"]]
    unreviewed = [d for d in docs if not d.has_fm
                  or d.meta.get("status") == "unreviewed"]

    out = []
    out.append("# Engine Status")
    out.append("")
    out.append("<!-- GENERATED by scripts/engine_doctor.py — do not edit by hand.")
    out.append("     Regenerate: python3 scripts/engine_doctor.py status -->")
    out.append("")
    out.append(f"Generated {datetime.now(timezone.utc).date().isoformat()} from "
               f"commit `{git('rev-parse', '--short', 'HEAD') or '?'}`.")
    out.append("")
    out.append("The one place that answers *what is actually true right now*. "
               "Every column is derived from the tree — tiers come from each "
               "subsystem's `info.md`, freshness from git. Nothing here is "
               "hand-maintained, so nothing here can quietly go out of date.")
    out.append("")

    # Headline counts
    by_tier = {t: sum(1 for r in rows if r["tier"] == t) for t in TIERS}
    out.append("## Summary")
    out.append("")
    out.append(f"- **Subsystems tracked:** {len(rows)}")
    for t in reversed(TIERS):
        out.append(f"- **{t}:** {by_tier[t]}")
    out.append(f"- **Stale docs:** {len(stale)}")
    out.append(f"- **Contract errors:** {len(errs)}")
    out.append(f"- **Unreviewed docs:** {len(unreviewed)}")
    out.append("")

    out.append("## Subsystems")
    out.append("")
    out.append("| subsystem | tier | doc | verified | code last changed | tests |")
    out.append("|---|---|---|---|---|---|")
    for r in rows:
        flag = " ⚠️" if r["stale"] else ""
        tests = ", ".join(f"`{Path(t).name}`" for t in r["tests"]) or "—"
        out.append(f"| `{r['name']}` | {r['tier']} | {r['status']}{flag} | "
                   f"{r['verified']} | {r['changed']} | {tests} |")
    out.append("")

    if stale:
        out.append("## ⚠️ Stale — code moved after the doc was last verified")
        out.append("")
        for r in stale:
            out.append(f"- `{r['name']}` — code {r['changed']}, "
                       f"verified {r['verified']}")
        out.append("")

    if errs:
        out.append("## Contract errors")
        out.append("")
        for e in errs:
            out.append(f"- `{e.doc}` — {e.msg}")
        out.append("")

    if unreviewed:
        out.append("## Unreviewed docs")
        out.append("")
        out.append("Bootstrapped or unclassified — they make no checkable claim yet.")
        out.append("")
        for d in unreviewed:
            out.append(f"- `{d.rel}`")
        out.append("")

    contracts = find_contracts(docs)
    if contracts:
        crows = contract_rows(contracts)
        by_state = {st: sum(1 for r in crows if r["state"] == st) for st in CONTRACT_STATES}
        out.append("## Contracts")
        out.append("")
        out.append("Subsystem boundaries other code is written against "
                   "(`docs/contracts/`). *users*: files outside the owner that "
                   "include the header. Implementations: ✓ = a listed test names "
                   "it, · = none does. *tests*: registered with ctest / listed. "
                   "*meaning*: sections of the contract's semantics written "
                   f"({', '.join(SEMANTICS)}).")
        out.append("")
        out.append("- " + " · ".join(f"**{st}:** {by_state[st]}" for st in reversed(CONTRACT_STATES)))
        out.append("")
        out.append("| contract | kind | state | owner | users | implementations | tests | meaning |")
        out.append("|---|---|---|---|---:|---|---|---|")
        for r in crows:
            out.append(f"| [{r['name']}]({r['doc']}) | {r['kind']} | {r['state']} | "
                       f"`{r['owner']}` | {r['users']} | {'<br>'.join(r['impls']) or '—'} | "
                       f"{r['tests']} | {r['meaning']} |")
        out.append("")
        out.append("Contract states: " + "; ".join(f"**{s}** — {CONTRACT_RULES[s]}"
                                                    for s in CONTRACT_STATES) + ".")
        out.append("")

    out.append("## Tier ladder")
    out.append("")
    out.append("See `docs/process/engineering-standards.md`. Each tier's evidence is "
               "checked mechanically by `engine_doctor.py check`:")
    out.append("")
    for t in TIERS:
        out.append(f"- **{t}** — {TIER_RULES[t]}")
    out.append("")
    return "\n".join(out) + "\n"


# ── Bootstrap ────────────────────────────────────────────────────────────────
def bootstrap(docs: list[Doc]) -> int:
    """Insert honest placeholder front-matter into docs that have none.

    Deliberately writes `status: unreviewed` / no `verified:` rather than
    guessing: fabricated metadata is worse than none, because it *looks*
    checked. These show up in ENGINE_STATUS.md as unreviewed until a human
    classifies them.
    """
    n = 0
    for d in docs:
        if d.has_fm:
            continue
        fm = ["---", "status: unreviewed"]
        if d.is_info:
            fm.append("tier: prototype")
            fm.append(f"covers:\n  - {d.path.parent.relative_to(REPO).as_posix()}/")
        fm += ["---", ""]
        text = d.path.read_text(encoding="utf-8", errors="replace")
        d.path.write_text("\n".join(fm) + text, encoding="utf-8")
        print(f"  bootstrapped {d.rel}")
        n += 1
    print(f"bootstrap: {n} file(s) updated")
    return 0


# ── Entry ────────────────────────────────────────────────────────────────────
def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    c = sub.add_parser("check", help="validate the doc contract")
    c.add_parser = None  # noqa
    c.add_argument("--strict-missing", action="store_true",
                   help="treat missing front-matter as an error (post-adoption)")
    c.add_argument("--warnings-as-errors", action="store_true")

    s = sub.add_parser("status", help="regenerate ENGINE_STATUS.md")
    s.add_argument("--check", action="store_true",
                   help="fail if ENGINE_STATUS.md is out of date (CI mode)")

    sub.add_parser("bootstrap", help="add placeholder front-matter where missing")

    b = sub.add_parser("bugs", help="summarise the bug ledger")
    b.add_argument("--class", dest="klass", help="filter by class")
    b.add_argument("--open", dest="open_only", action="store_true",
                   help="only entries still unfixed (`status: open`)")

    args = ap.parse_args()
    docs = find_docs()

    if args.cmd == "bootstrap":
        return bootstrap(docs)

    if args.cmd == "bugs":
        # Open records, then the fixed ones from FIXED.md (BUG-0174: this used
        # to read the records alone, and called a ledger of 168 bugs "1 bug").
        entries = parse_bug_ledger() + [{**r, "status": "fixed"} for r in parse_fixed_bugs()
                                        if "id" in r]
        entries.sort(key=lambda e: e["id"])
        if args.klass:
            entries = [e for e in entries if e.get("class") == args.klass]
        if getattr(args, "open_only", False):
            entries = [e for e in entries if e.get("status") == "open"]
        by_class: dict[str, int] = {}
        n_open = 0
        for e in entries:
            by_class[e.get("class", "?")] = by_class.get(e.get("class", "?"), 0) + 1
            # OPEN is called out in the listing rather than left to be inferred
            # from `pinned-by: none`. An unfixed bug that reads like a fixed one
            # is how BUG-0023 stayed wrong for two days.
            open_ = e.get("status") == "open"
            n_open += open_
            mark = "OPEN " if open_ else ""
            print(f"{e['id']}  {mark}{e.get('class','?'):<10} {e.get('title','')}")
            print(f"          pinned-by: {e.get('pinned-by','(none)')}")
        print(f"\n{len(entries)} bug(s)" + (f", {n_open} OPEN" if n_open else ""))
        for k in sorted(by_class):
            print(f"  {k:<10} {by_class[k]}")
        problems = check_bugs()
        for f in problems:
            print(f"{f.level.upper():<5}  {f.msg}")
        return 1 if any(f.level == "error" for f in problems) else 0

    if args.cmd == "status":
        text = render_status(docs)
        if args.check:
            current = STATUS_FILE.read_text(encoding="utf-8") if STATUS_FILE.exists() else ""

            # ── Why this comparison ignores every date ───────────────────────
            # A GENERATED FILE CANNOT BE GATED ON CONTENT THAT CHANGES BECAUSE OF
            # THE COMMIT THAT CONTAINS IT. Parts of this document are derived
            # from git history — the per-subsystem "code last changed" column and
            # the stale-doc count — so regenerating BEFORE a commit and
            # regenerating AFTER it give different answers by construction: the
            # working-tree edits are not in git history yet, and the moment they
            # are, every doc covering them moves. Committing the file therefore
            # invalidates it, and `--check` failed on the gating leg for three
            # runs in a row while the file was, in every sense anyone cared
            # about, up to date. (Stale docs read 7 before the commit and 14
            # after — same tree, same script.)
            #
            # Two clauses above this function already record the same lesson
            # from two other causes: a gate that cannot be satisfied is noise,
            # not signal, and people learn to ignore the whole lane.
            #
            # So the gate keeps what it can actually enforce — the STRUCTURE: the
            # set of subsystems, their tiers, their docs, their test counts. Add
            # a subsystem, change a tier, or delete an info.md without
            # regenerating and this still fails. Dates are normalised away, and
            # freshness stays the job of `engine_doctor check`, which computes it
            # live and reports it as warnings rather than freezing it into a file.
            DATE_RE = re.compile(r"\d{4}-\d{2}-\d{2}")

            def stable(t: str) -> str:
                keep = []
                in_stale_section = False
                for l in t.splitlines():
                    # The per-subsystem stale LIST is freshness too; it appears
                    # and disappears with history depth and with the commit
                    # boundary, so it cannot be part of an equality gate.
                    if l.startswith("## "):
                        in_stale_section = l.startswith("## \u26a0\ufe0f Stale")
                    if in_stale_section:
                        continue
                    # Table rows: blank the two FRESHNESS columns and the
                    # staleness marker. Everything structural — subsystem, tier,
                    # doc status, the test list — still has to match exactly.
                    # Without this the gate was still shallow-sensitive: a
                    # depth-1 CI checkout flips the marker on nearly every row,
                    # which is not a date and so survived date normalisation.
                    if l.startswith("| `"):
                        cells = l.split("|")
                        if len(cells) >= 7:
                            cells[3] = cells[3].replace(" \u26a0\ufe0f", "")
                            cells[4] = " <freshness> "
                            cells[5] = " <freshness> "
                            l = "|".join(cells)
                    if l.startswith("Generated "):
                        continue          # changes daily, and names the commit
                    if l.startswith(("- **Stale docs:**",
                                     "- **Contract errors:**",
                                     "- **Unreviewed docs:**")):
                        # All three are live-check results: functions of git
                        # history and of TODAY'S DATE, not of the tree. Contract
                        # errors read 0 locally and 3 on the runner purely
                        # because a date-only `verified:` stamp landed on the
                        # other side of midnight UTC — so the file went "out of
                        # date" without a byte of the tree changing.
                        continue
                    keep.append(DATE_RE.sub("<date>", l))
                return "\n".join(keep)

            if stable(current) != stable(text):
                print("ENGINE_STATUS.md is out of date — run: "
                      "python3 scripts/engine_doctor.py status", file=sys.stderr)
                return 1
            print("ENGINE_STATUS.md is up to date")
            return 0
        STATUS_FILE.write_text(text, encoding="utf-8")
        print(f"wrote {STATUS_FILE.relative_to(REPO)}")
        return 0

    findings = check_docs(docs, strict_missing=args.strict_missing)
    findings += check_contracts(find_contracts(docs))
    findings += check_bugs()
    findings += check_size_and_links()
    findings += check_bug_records_are_not_docs(docs)
    findings += check_platform_rules()
    errs =[f for f in findings if f.level == "error"]
    warns = [f for f in findings if f.level == "warn"]

    for f in sorted(findings, key=lambda x: (x.level != "error", x.doc)):
        print(f"{'ERROR' if f.level == 'error' else 'warn ':<5}  {f.doc}: {f.msg}")

    print(f"\nengine_doctor: {len(docs)} doc(s), "
          f"{len(errs)} error(s), {len(warns)} warning(s)")
    if errs or (args.warnings_as_errors and warns):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
