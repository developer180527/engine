#!/usr/bin/env python3
"""Hostile Lua scripts against the engine: what does it DO? (behaviour, not speed)

Each script in tests/torture/scripts runs in its own process, beside a
well-behaved one (the witness), through two Play sessions. The report says what
happened to the engine and to the witness. A script starting with `--@body` is
attached to a falling box, so it gets collisions; the others are autorun.

--check fails on a crash, a number that is not finite left behind, or a witness
that stopped, except for PENDING (known, not fixed yet) and NO_LIMIT (by decision).

Run: python3 scripts/script_torture.py <script_torture_host> [-k TEXT] [-o report.md] [--check]
"""
from __future__ import annotations

import argparse
import concurrent.futures
import os
import pathlib
import re
import subprocess
import tempfile
import time

from torture_proc import child_env, crash_name, rss_mb

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPTS = ROOT / "tests" / "torture" / "scripts"
TICKS = 120
TIMEOUT = 30.0            # seconds with nothing logged: frozen. A busy CI machine is only slow.
LONGEST = 240.0           # seconds, whatever it logs
# Under a sanitizer, runaway_async_loads alone takes ~170 s on an M-series Mac
# and passed 240 s on a 4-core CI runner beside three others (e210f76): slow,
# not stuck, and reported as frozen. A script that stops logging is still
# caught by TIMEOUT.
LONGEST_SANITIZED = 480.0
# Windows: every path a script names costs a file-system check, many times a
# Mac's. runaway_async_loads names 4000 new ones a frame (so no per-frame
# answer helps) and passed 240 s alone, then stopped at tick 30 of its second
# session beside the other shards (CI runs 49436350005, 49449081891): slow, not
# stuck. Frozen is still TIMEOUT.
LONGEST_WINDOWS = 480.0
MAX_RSS_MB = 1500         # killed above this: the script runs the machine out of memory
# Known, agreed, and not fixed yet. Take a line out with its fix. Empty since
# WO-108's shared tables became read-only.
PENDING: tuple[str, ...] = ()
# Memory and entities have no limit: how much a game uses is the developer's choice (the owner, 2026-12-03).
NO_LIMIT = ("runaway_memory_", "runaway_coroutines", "runaway_entities")
# Deliberate: they destroy the witness itself.
KILLS_WITNESS = ("dead_destroy_everything",)
# Deep C recursion needs more stack in an ASan build than the main thread has.
# The last one is only slow: a million entities made and destroyed, over 90 s in TSan.
NOT_UNDER_ASAN = ("runaway_recursion_", "runaway_coroutine_nesting", "runaway_create_destroy")
# ThreadSanitizer's own runtime faulted (BUS inside TraceSwitchPartImpl and
# ThreadContext::OnFinished) at a random tick in 8 of 10 heavy runs on macOS,
# with no race reported first and no path that brings it on (half the list
# faulted where the whole list passed); the same script is clean under
# ASan+UBSan (4 of 4) and in a plain build, its memory flat (2026-12-05).
NOT_UNDER_TSAN = ("async_absurd_paths",)
MAX_LOG = 400 * 1024 * 1024

PRELUDE = """local _pcall, _tostring, _log, _lvl, _n = pcall, tostring, eng.log, eng.LOG_INFO, 0; local function _info(m) _log(_lvl, "Script", m) end
function try(label, f, ...)
  local ok, r, why = _pcall(f, ...)
  if ok and r == nil and why ~= nil then ok, r = false, why end   -- an eng call that failed: nil, why, code
  _n = _n + 1
  if _n <= 400 then _info("BAD " .. label .. " -> " .. (ok and "ok " or "error ") .. _tostring(r)) end
end
"""
WITNESS = """local M = {}
function M:onStart() self.n = 0 end
function M:onUpdate(dt)
  self.n = self.n + 1
  local b = eng.findEntity("Body")
  if b ~= 0 then eng.getComponent(b, "core.Transform") end
  if self.n % 10 == 0 then eng.log(eng.LOG_INFO, "Script", "WITNESS " .. self.n) end
end
return M
"""


def run(host: str, script: pathlib.Path) -> dict:
    with tempfile.TemporaryDirectory(prefix="torture_", ignore_cleanup_errors=True) as tmp:
        root = pathlib.Path(tmp)
        auto = root / "assets" / "scripts" / "autorun"
        auto.mkdir(parents=True)
        (root / "project.json").write_text('{"name":"torture","version":2}')
        text = script.read_text()
        (auto / "witness.lua").write_text(WITNESS)
        where = root / "assets/scripts/body.lua" if text.startswith("--@body") else auto / "bad.lua"
        # One line, so a script's own line numbers move by a fixed amount.
        where.write_text(PRELUDE + text if text.strip() else text)
        log = root / "log.txt"
        env = child_env(tmp)
        why, peak, t0 = "", 0.0, time.time()
        size, moved = 0, t0
        with open(log, "wb") as out:
            p = subprocess.Popen([host, str(root), str(TICKS)], stdout=out, stderr=subprocess.STDOUT, env=env)
            while p.poll() is None:
                time.sleep(0.05)
                peak = max(peak, rss_mb(p.pid))
                now = time.time()
                if (grown := log.stat().st_size) != size: size, moved = grown, now
                if now - moved > TIMEOUT: why = "froze"
                elif now - t0 > LONGEST: why = "slow"
                elif peak > MAX_RSS_MB: why = "memory"
                elif log.stat().st_size > MAX_LOG: why = "log flood"
                if why:
                    p.kill()
                    p.wait()
        data = log.read_text(errors="replace")
    lines = data.splitlines()
    seen = [0, 0]
    session = 0
    for l in lines:
        m = re.match(r"HOST play (\d)", l)
        if m: session = int(m.group(1))
        m = re.search(r"WITNESS (\d+)", l)
        if m and session: seen[session - 1] = max(seen[session - 1], int(m.group(1)))
    clean = "HOST clean exit" in data
    if why == "froze": what = "FROZE"
    elif why == "slow": what = "TOOK TOO LONG"
    elif why == "memory": what = "RAN OUT OF MEMORY"
    elif why: what = "FILLED THE DISK"
    elif p.returncode != 0 or not clean:
        rc = p.returncode
        name = crash_name(rc) or f"exit {rc}"
        what = f"CRASHED ({name})"
    else: what = "survived"
    notes = []
    logged = [l for l in lines if "[Script]" in l and "BAD" not in l and "WITNESS" not in l
              and re.search(r"error|attempt|onStart:|onUpdate:|onDestroy:|onCollision\w+:|load |run |must", l)]
    if logged: notes.append("logged: " + re.sub(r"\x1b\[[0-9;]*m", "", logged[0])[:150])
    bad = [l for l in lines if "BAD " in l]
    oks = sum("-> ok" in l for l in bad)
    errs = sum("-> error" in l for l in bad)
    if oks or errs: notes.append(f"calls: {oks} accepted, {errs} refused")
    nf = [int(x) for x in re.findall(r"not-finite (\d+)", data)]
    if any(nf): notes.append(f"NOT-A-NUMBER left in {max(nf)} transform(s)")
    ent = [int(x) for x in re.findall(r"HOST entities (\d+)", data)]
    if ent and max(ent) > 50: notes.append(f"{max(ent)} entities")
    if "CRASHED" in what:
        tail = [l for l in lines if l.strip()][-40:]
        hint = [l for l in tail if re.search(r"fatal|assert|abort|ERROR:|SUMMARY|runtime error|panic", l, re.I)] or tail[-1:]
        notes.append("last: " + re.sub(r"\x1b\[[0-9;]*m", "", hint[0])[:200])
    return dict(name=script.stem, what=what, witness=seen, notes=notes, log=data, secs=time.time() - t0, peak=peak)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("host"); ap.add_argument("-k", default=""); ap.add_argument("-o"); ap.add_argument("--logs")
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--check", action="store_true"); ap.add_argument("--asan", action="store_true")
    ap.add_argument("--tsan", action="store_true")
    # i/n: every n-th script from the i-th (1-based), so ctest can run the
    # list as n tests side by side with the rest of the suite; one test of
    # 165 scripts held a CI leg's queue for 190 s, 420 s under TSan.
    ap.add_argument("--shard", default="1/1")
    a = ap.parse_args()
    shard, shards = (int(x) for x in a.shard.split("/"))
    if not 1 <= shard <= shards: ap.error("--shard is i/n with 1 <= i <= n")
    global TIMEOUT, LONGEST
    if a.asan: TIMEOUT, LONGEST = 90.0, LONGEST_SANITIZED
    elif os.name == "nt": LONGEST = LONGEST_WINDOWS
    scripts = sorted(s for s in SCRIPTS.glob("*.lua") if a.k in s.stem)
    if a.check: scripts = [s for s in scripts if not s.stem.startswith(PENDING + NO_LIMIT)]
    if a.asan: scripts = [s for s in scripts if not s.stem.startswith(NOT_UNDER_ASAN)]
    if a.tsan: scripts = [s for s in scripts if not s.stem.startswith(NOT_UNDER_TSAN)]
    scripts = scripts[shard - 1::shards]
    with concurrent.futures.ThreadPoolExecutor(a.j) as ex:
        res = list(ex.map(lambda s: run(a.host, s), scripts))
    rows = []
    for r in res:
        full = TICKS
        w = "kept working" if min(r["witness"]) >= full - 10 else f"STOPPED at {r['witness'][0]}/{r['witness'][1]} of {full}"
        r["w"] = w
        rows.append(f"| {r['name']} | {r['what']} | {w} | {'; '.join(r['notes']).replace('|', '/')} |")
        if a.logs:
            os.makedirs(a.logs, exist_ok=True)
            pathlib.Path(a.logs, r["name"] + ".log").write_text(r["log"][-200000:])
    body = "| script | engine | witness | notes |\n|---|---|---|---|\n" + "\n".join(rows) + "\n"
    if not a.check: print(body)
    if a.o: pathlib.Path(a.o).write_text(body)
    counts: dict[str, int] = {}
    for r in res:
        k = r["what"] + (", witness stopped" if r["what"] == "survived" and "STOPPED" in r["w"] else "")
        counts[k] = counts.get(k, 0) + 1
    print(counts)
    if a.check:
        bad = [r for r in res if r["what"] != "survived" or any("NOT-A-NUMBER" in n for n in r["notes"])
               or ("STOPPED" in r["w"] and r["name"] not in KILLS_WITNESS)]
        for r in bad: print("FAIL", r["name"], r["what"], r["w"], r["notes"])
        print("FAILED" if bad else "PASSED", f"({len(res)} scripts)")
        return 1 if bad or not res else 0
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
