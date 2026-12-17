#!/usr/bin/env python3
"""What the tests run, measured (WO-159).

    python3 scripts/coverage.py <build dir> [--label unit] [-j N] [--no-run]

<build dir> is configured with -DENGINE_COVERAGE=ON (Clang). The script runs
the label's tests with each process writing its own profile, merges them, and
writes, under <build dir>/coverage/:

    summary.md   lines and functions per folder (src/<a>/<b>, include/eng)
    html/        llvm-cov's report, file by file, line by line

Only src/ and include/eng are reported: not third_party/, the tests or the
samples. --no-run reports the profiles a previous run left.

Tools: $LLVM_PROFDATA / $LLVM_COV, else xcrun's (macOS), else llvm-profdata
and llvm-cov on PATH, with or without a -<version> suffix.
"""
import argparse
import glob
import json
import os
import shutil
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
REPORTED = ["src", "include/eng"]


def tool(name: str) -> str:
    env = os.environ.get(name.upper().replace("-", "_"))
    if env:
        return env
    if sys.platform == "darwin":
        r = subprocess.run(["xcrun", "-f", name], capture_output=True, text=True)
        if r.returncode == 0:
            return r.stdout.strip()
    found = shutil.which(name)
    if found:
        return found
    for v in range(30, 13, -1):
        found = shutil.which(f"{name}-{v}")
        if found:
            return found
    sys.exit(f"coverage: {name} not found (set ${name.upper().replace('-', '_')})")


def test_binaries(build: Path, label: str) -> list[str]:
    """The executables the label's tests run, once each, that exist."""
    out = subprocess.run(["ctest", "--test-dir", str(build), "-L", label, "--show-only=json-v1"],
                         capture_output=True, text=True, check=True).stdout
    seen, bins = set(), []
    for t in json.loads(out).get("tests", []):
        cmd = t.get("command") or []
        if not cmd:
            continue
        exe = Path(cmd[0])
        if exe.suffix in (".py", ".sh", ".cmake") or "python" in exe.name or exe.name in ("cmake", "ctest", "sh", "bash"):
            continue
        if exe.is_file() and str(exe) not in seen and str(exe).startswith(str(build)):
            seen.add(str(exe))
            bins.append(str(exe))
    # Executables the tests start as subprocesses (engine_cook, engine_build,
    # the player...): their profiles are written like any other, and dropped
    # unless their binary is named here.
    magic = (b"\x7fELF", b"\xcf\xfa\xed\xfe", b"MZ")
    for exe in sorted(build.iterdir()):
        if exe.is_file() and os.access(exe, os.X_OK) and str(exe) not in seen:
            with open(exe, "rb") as fh:
                head = fh.read(4)
            if any(head.startswith(m) for m in magic):
                seen.add(str(exe))
                bins.append(str(exe))
    # The engine as a shared library, when built so (libeng): its code runs in
    # the C API tests' processes, not their executables.
    for lib in glob.glob(str(build / "**" / "libeng.*"), recursive=True):
        if lib.endswith((".so", ".dylib", ".dll")) and lib not in seen:
            bins.append(lib)
    return bins


def folder_of(path: str) -> str | None:
    rel = os.path.relpath(path, ROOT)
    if rel.startswith("include/eng/") or rel == "include/eng":
        return "include/eng"
    parts = rel.split(os.sep)
    if parts[0] != "src":
        return None
    # src/<a>/<b> when <b> is a folder, else src/<a>
    return "/".join(parts[:3]) if len(parts) > 3 else "/".join(parts[:2])


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("build", type=Path)
    ap.add_argument("--label", default="unit")
    ap.add_argument("-j", type=int, default=os.cpu_count() or 4)
    ap.add_argument("--no-run", action="store_true")
    ap.add_argument("--no-html", action="store_true", help="the table only")
    a = ap.parse_args()
    build = a.build.resolve()
    out = build / "coverage"
    prof = out / "profiles"

    if not a.no_run:
        shutil.rmtree(prof, ignore_errors=True)
        prof.mkdir(parents=True)
        # %4m: four files per binary, which its processes merge into as they
        # end. One per process (%p) filled a 13 GB disk: the unit lane starts
        # thousands of processes (WO-159).
        env = dict(os.environ, LLVM_PROFILE_FILE=str(prof / "%4m.profraw"))
        r = subprocess.run(["ctest", "--test-dir", str(build), "-L", a.label, "-j", str(a.j),
                            "--output-on-failure", "--timeout", "1200"], env=env)
        if r.returncode:
            print("coverage: some tests failed; the report covers what ran", file=sys.stderr)

    raws = sorted(glob.glob(str(prof / "*.profraw")))
    if not raws:
        sys.exit(f"coverage: no profiles in {prof} (is {build} built with -DENGINE_COVERAGE=ON?)")
    merged = out / "merged.profdata"
    lst = out / "profiles.txt"
    lst.write_text("\n".join(raws) + "\n")
    subprocess.run([tool("llvm-profdata"), "merge", "-sparse", "-f", str(lst), "-o", str(merged)], check=True)

    bins = test_binaries(build, a.label)
    if not bins:
        sys.exit("coverage: no test executables found")
    cov = tool("llvm-cov")
    objs = [bins[0]] + [x for b in bins[1:] for x in ("-object", b)]
    sources = [str(ROOT / s) for s in REPORTED]

    exp = subprocess.run([cov, "export", "-summary-only", "-instr-profile", str(merged), *objs, *sources],
                         capture_output=True, text=True)
    if exp.returncode:
        sys.exit(f"coverage: llvm-cov export failed:\n{exp.stderr[-2000:]}")
    files = json.loads(exp.stdout)["data"][0]["files"]

    per = defaultdict(lambda: [0, 0, 0, 0, 0])   # lines hit, lines, fns hit, fns, files
    for f in files:
        folder = folder_of(f["filename"])
        if not folder:
            continue
        s = f["summary"]
        p = per[folder]
        p[0] += s["lines"]["covered"]; p[1] += s["lines"]["count"]
        p[2] += s["functions"]["covered"]; p[3] += s["functions"]["count"]
        p[4] += 1

    def pct(h, n):
        return 100.0 * h / n if n else 0.0

    tot = [sum(p[i] for p in per.values()) for i in range(5)]
    rows = sorted(per.items(), key=lambda kv: pct(kv[1][0], kv[1][1]))
    md = [f"## Coverage: `-L {a.label}`, {len(raws)} profiles, {len(bins)} binaries",
          "",
          f"**All of src/ and include/eng: lines {pct(tot[0], tot[1]):.1f} % ({tot[0]}/{tot[1]}), "
          f"functions {pct(tot[2], tot[3]):.1f} % ({tot[2]}/{tot[3]}), {tot[4]} files.**",
          "",
          "Least covered first.",
          "",
          "| folder | lines | | functions | | files |",
          "|---|---:|---:|---:|---:|---:|"]
    for folder, p in rows:
        md.append(f"| `{folder}` | {pct(p[0], p[1]):.1f} % | {p[0]}/{p[1]} | {pct(p[2], p[3]):.1f} % | {p[2]}/{p[3]} | {p[4]} |")

    # The table knows only files some test binary was compiled from. A source
    # file in none (another OS's, a renderer this build leaves out, a tool no
    # test links) is not 0 % there, it is absent: listed here, or the numbers
    # above read better than they are.
    seen = {os.path.relpath(f["filename"], ROOT) for f in files}
    tracked = subprocess.run(["git", "-C", str(ROOT), "ls-files", "src/*.cpp", "src/*.c", "src/*.mm"],
                             capture_output=True, text=True).stdout.split()
    absent = sorted(t for t in tracked if t not in seen)
    absent_lines = sum(sum(1 for _ in open(ROOT / t, errors="replace")) for t in absent)
    md += ["", f"### In no test binary: {len(absent)} of {len(tracked)} source files, {absent_lines} lines",
           "", "Not in the numbers above. Another OS's code, a renderer this build leaves out, or code no "
           "unit test links.", ""]
    md += [f"- `{t}`" for t in absent]
    (out / "summary.md").write_text("\n".join(md) + "\n")
    print("\n".join(md))

    html = out / "html"
    shutil.rmtree(html, ignore_errors=True)
    if not a.no_html:
        subprocess.run([cov, "show", "-format=html", "-output-dir", str(html), "-show-line-counts-or-regions",
                        "-instr-profile", str(merged), *objs, *sources], check=True, stdout=subprocess.DEVNULL)
    size = sum(Path(r).stat().st_size for r in raws) >> 20
    print(f"\ncoverage: {len(raws)} profiles, {size} MB; {out / 'summary.md'}\ncoverage: {html / 'index.html'}")
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as fh:
            fh.write("\n".join(md) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
