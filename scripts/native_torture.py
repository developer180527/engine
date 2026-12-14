#!/usr/bin/env python3
"""Hostile C and C++ against the C API: what does the engine DO?

Each case of native_torture_host runs in its own process. The report says what
happened to the engine, and to a well-behaved system (the witness) beside it.
The wild_ cases break the process directly; nothing can stop native code there.

--check fails on a fair case that crashes, freezes, has a data race, or stops
the witness (except ENDS_WITNESS). The wild_ cases are not run.

Run: python3 scripts/native_torture.py <native_torture_host> [-k TEXT] [-o report.md] [--check] [--sanitized]
"""
from __future__ import annotations

import argparse
import concurrent.futures
import os
import pathlib
import re
import subprocess
import tempfile

from torture_proc import child_env, crash_name

TIMEOUT = 60.0   # seconds
# These end the program's world or its run themselves, so the witness stops.
ENDS_WITNESS = ("callback_quit_and_run", "after_world_destroyed")


def run(host: str, case: str) -> dict:
    with tempfile.TemporaryDirectory(prefix="torture_", ignore_cleanup_errors=True) as tmp:
        log = pathlib.Path(tmp, "log.txt")
        rc = None
        with open(log, "wb") as out:
            try:
                rc = subprocess.run([host, case], stdout=out, stderr=subprocess.STDOUT, cwd=tmp,
                                    env=child_env(tmp), timeout=TIMEOUT).returncode
            except subprocess.TimeoutExpired:
                pass
        data = log.read_text(errors="replace")
    races = len(re.findall(r"WARNING: ThreadSanitizer", data))
    m = re.search(r"HOST clean exit (\d+) (\d+)", data)
    w = re.search(r"HOST witness after (\d+)", data)
    if rc is None: what = "FROZE"
    elif "AddressSanitizer" in data or "runtime error:" in data:
        e = re.search(r"AddressSanitizer:? (\S+)|runtime error: (.{0,60})", data)
        what = f"MEMORY ERROR ({(e.group(1) or e.group(2)) if e else '?'})"
    elif crash_name(rc): what = f"CRASHED ({crash_name(rc)})"
    elif not m: what = f"EXITED ({rc})"
    else: what = "survived"
    if races: what += f", {races} DATA RACES"
    notes = []
    if m: notes.append(f"{m.group(1)} accepted, {m.group(2)} refused")
    if "-> -99" in data: notes.append("LOST DATA")
    if what != "survived":
        hint = [l for l in data.splitlines() if re.search(r"fatal|assert|abort|ERROR:|SUMMARY|runtime error|terminat", l, re.I)]
        tail = [l for l in data.splitlines() if l.startswith(("CALL", "HOST"))]
        if tail: notes.append("after: " + tail[-1][:60])
        if hint: notes.append(re.sub(r"\x1b\[[0-9;]*m", "", hint[0])[:160])
    return dict(name=case, what=what, witness=int(w.group(1)) if w else -1, notes=notes, log=data)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("host"); ap.add_argument("-k", default=""); ap.add_argument("-o"); ap.add_argument("--logs")
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--check", action="store_true"); ap.add_argument("--sanitized", action="store_true")
    a = ap.parse_args()
    global TIMEOUT
    if a.check: TIMEOUT = 300.0 if a.sanitized else 120.0   # a busy CI machine is only slow
    host = str(pathlib.Path(a.host).resolve())
    cases = [c for c in subprocess.run([host, "--list"], capture_output=True, text=True, check=True).stdout.split()
             if a.k in c and not (a.check and c.startswith("wild_"))]
    with concurrent.futures.ThreadPoolExecutor(a.j) as ex:
        res = list(ex.map(lambda c: run(host, c), cases))
    rows, counts = [], {}
    for r in res:
        w = "kept working" if r["witness"] >= 55 else f"STOPPED ({r['witness']} of 60)"
        rows.append(f"| {r['name']} | {r['what']} | {w} | {'; '.join(r['notes']).replace('|', '/')} |")
        group = "wild" if r["name"].startswith("wild_") else "fair"
        k = group + ": " + re.sub(r" \(.*?\)|\d+ ", "", r["what"]) + (", witness stopped" if r["what"] == "survived" and r["witness"] < 55 else "")
        counts[k] = counts.get(k, 0) + 1
        if a.logs:
            os.makedirs(a.logs, exist_ok=True)
            pathlib.Path(a.logs, r["name"] + ".log").write_text(r["log"][-400000:])
    body = "| case | engine | witness | notes |\n|---|---|---|---|\n" + "\n".join(rows) + "\n"
    if not a.check: print(body)
    if a.o: pathlib.Path(a.o).write_text(body)
    print(counts)
    if a.check:
        bad = [r for r in res if r["what"] != "survived" or "LOST DATA" in r["notes"]
               or (r["witness"] < 55 and r["name"] not in ENDS_WITNESS)]
        for r in bad:
            print("FAIL", r["name"], r["what"], "witness", r["witness"], r["notes"])
            print(r["log"][-4000:])
        print("FAILED" if bad else "PASSED", f"({len(res)} cases)")
        return 1 if bad or not res else 0
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
