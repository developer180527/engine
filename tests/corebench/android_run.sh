#!/bin/sh
# corebench on an Android device or emulator (perf.yml's Android leg, WO-080):
# the fuzz, torture and memory tests, then three benchmark runs pulled back.
#
#   sh tests/corebench/android_run.sh <build dir> <output dir>
#
# Every program's exit code fails this script. It has to be checked here: the
# emulator action runs each line of its `script:` as `sh -c`, without
# pipefail, so the old `adb shell jobs_fuzz_test | tail -n 3` passed whatever
# the test did -- a crash after "PASS" (mem_test on Linux arm64, 2026-11-14)
# included. The exit code is printed on the device and read back, so this does
# not depend on adb passing it through.
set -eu

build=${1:?build directory, e.g. build-android-x86_64}
out=${2:?output directory for the benchmark JSON}
dev=${COREBENCH_DEVICE_DIR:-/data/local/tmp}
ADB=${ADB:-adb}
log=$(mktemp)
trap 'rm -f "$log"' EXIT

for t in jobs_bench jobs_fuzz_test jobs_torture_test mem_test; do
    "$ADB" push "$build/$t" "$dev/" >/dev/null
    "$ADB" shell chmod 755 "$dev/$t"
done

# run <lines to show> <command...>: the last lines of its output, then fail
# unless the device reports exit code 0.
run() {
    keep=$1
    shift
    "$ADB" shell "$*; echo __exit=\$?" 2>&1 | tr -d '\r' >"$log" || true
    rc=$(sed -n 's/^__exit=\([0-9][0-9]*\)$/\1/p' "$log" | tail -n 1)
    if [ "$keep" -gt 0 ]; then grep -v '^__exit=' "$log" | tail -n "$keep"; fi
    if [ -z "$rc" ]; then
        grep -v '^__exit=' "$log" | tail -n 20
        echo "FAIL: '$*' reported no exit code (the device went away?)"
        exit 1
    fi
    if [ "$rc" -ne 0 ]; then
        [ "$keep" -gt 0 ] || grep -v '^__exit=' "$log" | tail -n 20
        echo "FAIL: '$*' exited $rc"
        exit 1
    fi
}

run 3  "$dev/jobs_fuzz_test" 60 1
run 14 "$dev/jobs_torture_test" quick
run 2  "$dev/mem_test"

mkdir -p "$out"
for i in 1 2 3; do
    run 0 "$dev/jobs_bench" --quick --json "$dev/android-x64-$i.json"
    "$ADB" pull "$dev/android-x64-$i.json" "$out/" >/dev/null
done
echo "android_run: fuzz, torture and mem_test passed; 3 benchmark runs in $out"
