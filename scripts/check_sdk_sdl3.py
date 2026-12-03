#!/usr/bin/env python3
"""A game built on an SDL3 SDK gets the SDK's SDL3, never an installed one (BUG-0113).

The SDK's config used to ask for SDL3 with PATHS <sdk> NO_DEFAULT_PATH. That
does not stop find_package from trying SDL3_DIR first, so a game whose cache
already named brew's or a distro's SDL3 got that package instead of the one
the engine's libraries were built against.

This installs the SDK from <build dir>, plants a fake "system" SDL3 package
that fails if it is ever read, configures a one-file game against the SDK with
SDL3_DIR pointing at the fake, builds it, and checks its build.ninja names no
SDL3 file from outside the SDK (scripts/check_no_system_sdl.py).

Run: python3 scripts/check_sdk_sdl3.py <cmake> <build dir>
Exit 0 ok, 1 failed, 77 the build is not an SDL3 one.
"""
from __future__ import annotations

import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
MARK = "FAKE_SYSTEM_SDL3_WAS_READ"


def run(cmd: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, capture_output=True, text=True, errors="replace")


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__.strip().splitlines()[-2], file=sys.stderr)
        return 1
    cmake, build = sys.argv[1], Path(sys.argv[2])
    backend = build / "EngineRuntimeBackend.cmake"
    if not backend.is_file() or '"sdl3"' not in backend.read_text():
        print("SKIP not an SDL3 build")
        return 77
    with tempfile.TemporaryDirectory(prefix="sdk_sdl3_", dir=build) as tmp:
        return check(cmake, build, Path(tmp))


def check(cmake: str, build: Path, work: Path) -> int:
    sdk, fake, game = work / "sdk", work / "fake_system_sdl3", work / "game"
    for d in (fake, game):
        d.mkdir(parents=True)

    r = run([cmake, "--install", str(build), "--prefix", str(sdk)])
    if r.returncode != 0:
        print(f"FAIL  cmake --install exited {r.returncode}\n{r.stderr[-2000:]}")
        return 1
    (fake / "SDL3Config.cmake").write_text(f'message(FATAL_ERROR "{MARK}")\n')
    (fake / "SDL3ConfigVersion.cmake").write_text(
        'set(PACKAGE_VERSION "3.4.12")\nset(PACKAGE_VERSION_COMPATIBLE TRUE)\n')
    (game / "CMakeLists.txt").write_text(
        "cmake_minimum_required(VERSION 3.20)\nproject(game CXX)\n"
        "find_package(EngineRuntime REQUIRED)\n"
        "add_executable(game main.cpp)\n"
        "target_link_libraries(game PRIVATE engine::runtime)\n")
    (game / "main.cpp").write_text("int main() { return 0; }\n")

    out = game / "build"
    r = run([cmake, "-S", str(game), "-B", str(out), "-G", "Ninja",
             f"-DCMAKE_PREFIX_PATH={sdk}", f"-DSDL3_DIR={fake}"])
    log = r.stdout + r.stderr
    if MARK in log:
        print("FAIL  the SDK's config read the SDL3 package SDL3_DIR named, not its own")
        return 1
    if r.returncode != 0:
        print(f"FAIL  the game did not configure against the SDK\n{log[-2000:]}")
        return 1
    print("ok    with SDL3_DIR naming another SDL3, the SDK still found its own")
    r = run([cmake, "--build", str(out)])
    if r.returncode != 0:
        print(f"FAIL  the game did not build\n{(r.stdout + r.stderr)[-2000:]}")
        return 1
    print("ok    and the game links")
    r = run([sys.executable, str(HERE / "check_no_system_sdl.py"), str(sdk), str(out)])
    print(r.stdout.rstrip())
    return 0 if r.returncode == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
