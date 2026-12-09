cmake_minimum_required(VERSION 3.20)
project(engine C CXX)   # C: tlsf (memory manager backend)
# Objective-C++ on Apple: librhi's Metal backend (WO-090, src/CMakeLists.txt).
# A language must be enabled here, at the top: enabled only in librhi's own
# directory, CMake cannot write its rules ("CMAKE_OBJCXX_COMPILE_OBJECT").
if(APPLE)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ── MSVC conformance + encoding ─────────────────────────────────────────────
# /utf-8 is not optional here: this tree's comments are full of box-drawing and
# arrow characters (── → ⊕). Without it MSVC reads source as the local ANSI
# codepage, which at best floods C4819 and at worst mis-tokenises a comment when
# a multi-byte sequence ends in a byte that looks like a backslash.
# /permissive- + /Zc:* get MSVC to the standard semantics the code was written
# against (two-phase lookup, conforming preprocessor, correct __cplusplus).
# /bigobj: the heavier TUs (Assimp, Jolt, the cookers) exceed the default
# section limit in Debug.
if(MSVC)
    # /utf-8 goes into CMAKE_<LANG>_FLAGS, NOT add_compile_options, on purpose:
    # assimp guards its own charset flag with
    #     if(NOT CMAKE_CXX_FLAGS MATCHES "/utf-8") add_compile_options(/source-charset:utf-8)
    # so a flag added any other way is invisible to that check and assimp then
    # emits a flag MSVC rejects as incompatible with ours
    # ("D8016: '/utf-8' and '/source-charset:utf-8' ... incompatible"), which
    # killed the build inside assimp's vendored zlib. Setting it here is what
    # assimp is looking for. Both languages: the zlib TUs that failed are C.
    string(APPEND CMAKE_C_FLAGS   " /utf-8")
    string(APPEND CMAKE_CXX_FLAGS " /utf-8")

    # Language-agnostic.
    add_compile_options(/bigobj /Zc:preprocessor)
    # C++ only — MSVC rejects or ignores these on C TUs, and the tree has
    # several (tlsf, blake3, sqlite, zlib).
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/permissive->
                        $<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>)

    # Embed debug info in each .obj (/Z7) instead of a per-target .PDB (/Zi).
    # Two independent reasons, both load-bearing here:
    #  1. Parallel cl.exe processes writing one shared .PDB is a HARD ERROR
    #     ("C1041: cannot open program database ... please use /FS"), which is
    #     what stopped the Windows build at target 6 of 1638, inside a vendored
    #     library that overrides CMake's flags.
    #  2. sccache cannot cache /Zi compilations at all, so the Windows CI cache
    #     would never hit and every run would rebuild all 1638 targets.
    # cmake_minimum_required is 3.20, so CMP0141 is OLD and the debug-info flag
    # lives in CMAKE_<LANG>_FLAGS_<CONFIG> — rewrite it there rather than using
    # CMAKE_MSVC_DEBUG_INFORMATION_FORMAT, which needs 3.25.
    foreach(_cfg DEBUG RELWITHDEBINFO)
        foreach(_lang C CXX)
            string(REPLACE "/Zi" "/Z7"
                   CMAKE_${_lang}_FLAGS_${_cfg} "${CMAKE_${_lang}_FLAGS_${_cfg}}")
        endforeach()
    endforeach()
    # Safety net: a vendored target that re-adds /Zi itself still serializes its
    # PDB writes instead of failing the build.
    add_compile_options(/FS)
    # The engine's own code is warning-clean elsewhere; keep MSVC's noisiest
    # non-actionable warnings from burying real ones on the first port pass.
    add_compile_options(/wd4244 /wd4267 /wd4305)   # narrowing conversions
    # NOMINMAX globally: <windows.h> otherwise defines min/max MACROS that break
    # std::min/std::max everywhere they are used. Suppressing a macro is safe to
    # impose on anyone.
    #
    # WIN32_LEAN_AND_MEAN IS NOT HERE, and that is the fix rather than an
    # oversight. It changes WHAT GETS INCLUDED, and add_compile_definitions
    # applies to every subdirectory added afterwards — so we were imposing a
    # reduced <windows.h> on all of bgfx. bgfx's vendored
    # directx-headers/pix3_win.h calls ::SHGetKnownFolderPath and uses
    # KF_FLAG_DEFAULT without including <shlobj.h>, because it expects the full
    # header; with our lean define it became "error C2039: 'SHGetKnownFolderPath'
    # is not a member of '`global namespace''" in renderer_d3d12.cpp.
    #
    # Third-party code gets to decide its own include surface. Ours defines
    # WIN32_LEAN_AND_MEAN per translation unit, where the file that includes
    # <windows.h> can see the decision — which is where it belonged all along,
    # and which those fifteen now-guarded #defines were already doing.
    add_compile_definitions(NOMINMAX _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
    # Pin the CRT for every target. CMP0091 is NEW at our cmake_minimum_required,
    # so this property is authoritative — and stating it here means a vendored
    # library that flips the default (Jolt did) is a link error at configure
    # time's mercy rather than a mystery at link time.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"
        CACHE STRING "" FORCE)
endif()

# ── One floating-point answer on every machine (WO-118, DR-0043) ────────────
# A shared cook cache hands one machine's cook to another, so the same source
# must cook to the same bytes everywhere. Clang (on by default) and GCC (fast by
# default) fuse `a*b + c` into one FMA instruction, which rounds once instead of
# twice. Where the target has FMA (every arm64) the cook got one answer, where
# it has none (baseline x86-64) another, and -O0 and -O2 fused different
# expressions. Every cooked mesh and texture differed between a Debug and a
# Release build with it off and on. Off everywhere, before any subdirectory, so
# the vendored importers and encoders get it too. MSVC does not contract under
# its default /fp:precise (Visual Studio 2022 on). Jolt and Recast set their own
# in their own directories; neither reaches the cook.
if(NOT MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX,OBJC,OBJCXX>:-ffp-contract=off>)
endif()

# ── Shipping posture: source importers in or out ────────────────────────────
# ON  (default): dev tree — editor, cookers, Assimp/FBX import, all tools.
# OFF (shipping): a fully-cooked runtime. Assimp is not compiled OR linked
#   anywhere; dev-only targets (editor, engine_cook, engine_host, import
#   tools/tests) are skipped. engine_player is the intended consumer:
#     cmake -B build-ship -DENGINE_WITH_SOURCE_IMPORTERS=OFF
#     cmake --build build-ship --target engine_player
#   This is the "runtime never parses FBX" rule (cookers/problems.md) made
#   into a build fact instead of a convention.
option(ENGINE_WITH_SOURCE_IMPORTERS
    "Compile source-format import (Assimp) into the engine" ON)

# ── Optional target groups ───────────────────────────────────────────────────
# The core SDK must be buildable WITHOUT the editor, the CLI tools, or the
# samples. This exists for porting: on a platform where (say) a sample's
# linker flags or a tool's POSIX call is broken, an unconditional build stops
# at the first such failure and hides every real engine error behind it.
# Turning a group off converts "the build is broken" into a specific,
# incrementally fixable list — which is the entire point of the CI matrix.
#
#   cmake -B build-core -DENGINE_BUILD_EDITOR=OFF \
#                       -DENGINE_BUILD_TOOLS=OFF  \
#                       -DENGINE_BUILD_SAMPLES=OFF -DBUILD_TESTING=OFF
#
# All default ON: a normal dev build is unchanged. Tests use CTest's own
# standard BUILD_TESTING rather than inventing a parallel switch.
option(ENGINE_BUILD_EDITOR  "Build the editor application"          ON)
# Which UI the editor binary (build/editor) has (WO-105, DR-0045). The other
# front end is built too, as editor_imgui or editor_libgui, so neither rots
# while both exist. Empty, the default: libgui wherever this build can link it
# (game UI on), else ImGui. WO-106 removes ImGui.
set(ENGINE_EDITOR_UI "" CACHE STRING "The editor's UI: libgui or imgui; empty: libgui where it builds")
set_property(CACHE ENGINE_EDITOR_UI PROPERTY STRINGS "" libgui imgui)
option(ENGINE_BUILD_TOOLS   "Build the CLI tools (cook/build/host/…)" ON)
option(ENGINE_BUILD_SAMPLES "Build the sample games and kits"      ON)

# ── Window / raw-input backend ───────────────────────────────────────────────
# SDL3 is the window and raw-input PROVIDER behind the engine's own input
# abstraction (WO-102). The draw is its controller support (mapping database,
# hotplug, rumble, gyro), which is the one part of raw input not worth writing
# three times. It is vendored at third_party/SDL; nothing needs installing.
#
# GLFW stays selectable, and its CI lane stays green, until WO-103 removes it:
#
#   cmake -B build-glfw -DENGINE_WINDOW_BACKEND=glfw
#
# An existing build directory keeps the backend it was configured with (it is
# a cache variable); a new one gets SDL3.
set(ENGINE_WINDOW_BACKEND "sdl3" CACHE STRING
    "Window/input backend: sdl3 (default) or glfw (until WO-103)")
set_property(CACHE ENGINE_WINDOW_BACKEND PROPERTY STRINGS glfw sdl3)
if(NOT ENGINE_WINDOW_BACKEND MATCHES "^(glfw|sdl3)$")
    message(FATAL_ERROR
        "ENGINE_WINDOW_BACKEND must be 'glfw' or 'sdl3', got "
        "'${ENGINE_WINDOW_BACKEND}'")
endif()
# The engine never uses an installed SDL3 (brew, a distro, vcpkg), only the
# vendored one: a system copy is another version, built another way, and it
# was taken silently whenever the submodule was missing or hid asked for SDL3
# in a GLFW build (BUG-0113). This turns every find_package(SDL3) in the build,
# hid's included, into "not found".
set(CMAKE_DISABLE_FIND_PACKAGE_SDL3 TRUE)
if(HID_BACKEND STREQUAL "sdl3" AND NOT ENGINE_WINDOW_BACKEND STREQUAL "sdl3")
    message(FATAL_ERROR
        "HID_BACKEND=sdl3 needs ENGINE_WINDOW_BACKEND=sdl3: the engine builds "
        "SDL3 only from third_party/SDL, for the SDL3 window backend.")
endif()
if(ENGINE_WINDOW_BACKEND STREQUAL "sdl3")
    # SDL3 is vendored at third_party/SDL, pinned to a release tag, like every
    # other dependency (WO-102, owner's choice 2026-12-02): a fresh clone
    # builds with nothing installed. Static, no SDL tests or examples. SDL
    # installs itself into the SDK (its own CMake package carries the system
    # libraries and frameworks a static SDL needs), which
    # cmake/EngineRuntimeConfig.cmake finds there.
    if(NOT EXISTS ${CMAKE_SOURCE_DIR}/third_party/SDL/CMakeLists.txt)
        message(FATAL_ERROR
            "ENGINE_WINDOW_BACKEND=sdl3 but third_party/SDL is not checked out.\n"
            "  git submodule update --init third_party/SDL\n"
            "An installed SDL3 is never used (BUG-0113).")
    endif()
    set(SDL_SHARED        OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC        ON  CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY  OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS         OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES      OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL       ON  CACHE BOOL "" FORCE)
    set(SDL_INSTALL_CPACK OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL_DOCS  OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/SDL)
    # SDL 3.4 carries its own stb_image for SDL_LoadPNG and camera MJPG
    # decoding. The engine uses neither, and a shipped player must carry
    # no source-image decoder (player_has_no_cook_stack failed on it: 261
    # stb symbols from SDL_stb.c). SDL_DISABLE_STB is SDL's own switch.
    target_compile_definitions(SDL3-static PRIVATE SDL_DISABLE_STB)
endif()
message(STATUS "engine: window backend = ${ENGINE_WINDOW_BACKEND}")

# ── Sanitizer lanes (tests/docs/engine-compiler-test-sheet.md §3) ───────────
# Whole-program instrumentation: applied before every subdirectory so vendored
# libraries are covered too (mixing instrumented/uninstrumented code hides
# bugs at the boundary). Use a SEPARATE build dir per lane:
#   cmake -B build-asan -DENGINE_SANITIZE=address,undefined
#   cmake -B build-tsan -DENGINE_SANITIZE=thread     (can't combine with ASan)
set(ENGINE_SANITIZE "" CACHE STRING
    "Sanitizers to instrument with (address,undefined | thread | leak)")
if(ENGINE_SANITIZE)
    add_compile_options(-fsanitize=${ENGINE_SANITIZE} -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=${ENGINE_SANITIZE})
    message(STATUS "engine: sanitizer lane active: ${ENGINE_SANITIZE}")
    # UBSan's vptr check needs RTTI for every polymorphic base, and Recast is
    # built -fno-rtti (third_party/recastnavigation/CMakeLists.txt), so a
    # Linux GCC ASan+UBSan build failed to link nav_service.cpp ("undefined
    # reference to typeinfo for rcContext"; the home server, 2026-11-15).
    # Only that one check goes; the rest of UBSan stays.
    if(ENGINE_SANITIZE MATCHES "undefined")
        add_compile_options(-fno-sanitize=vptr)
        add_link_options(-fno-sanitize=vptr)
    endif()
    # Heap sanitizers need allocations to keep SYSTEM provenance — the tagged
    # TLSF pools would hide use-after-free/overflow inside recycled pool
    # memory. core/global_new.cpp documents this switch; flip it automatically.
    if(ENGINE_SANITIZE MATCHES "address|leak|memory")
        add_compile_definitions(ENGINE_MEM_ROUTE=0)
        message(STATUS "engine: ENGINE_MEM_ROUTE=0 (heap sanitizer owns allocations)")
    endif()
endif()

# ── Third-party dependencies (vendored) ─────────────────────────────────────

set(BGFX_BUILD_EXAMPLES OFF CACHE BOOL "")
# bgfx's tools (shaderc, bin2c and shaderc's compiler stack): the engine's
# shaders are Slang, built by slangc (WO-147, cmake/EngineSlang.cmake), so
# only the owner's sandbox, whose shaders are still .sc, builds them.
if(ENGINE_EXPERIMENT_LIBGUI)
    set(_engine_bgfx_tools ON)
else()
    set(_engine_bgfx_tools OFF)
endif()
set(BGFX_BUILD_TOOLS ${_engine_bgfx_tools} CACHE BOOL "")
set(BGFX_BUILD_TOOLS_BIN2C ON CACHE BOOL "")
set(BGFX_BUILD_TOOLS_SHADER ON CACHE BOOL "")
set(BGFX_BUILD_TOOLS_GEOMETRY OFF CACHE BOOL "")
set(BGFX_BUILD_TOOLS_TEXTURE OFF CACHE BOOL "")
set(BGFX_INSTALL OFF CACHE BOOL "")
# bgfx v1.172 added a hardware video decoder, on by default, which links
# VideoToolbox, CoreMedia and CoreVideo (Media Foundation on Windows) into every
# binary that links bgfx. Nothing here plays video through bgfx, and an empty
# game should not load frameworks it never calls (WO-050).
set(BGFX_CONFIG_VIDEO OFF CACHE BOOL "" FORCE)
add_subdirectory(modules/assetlib)
# macOS mouse input is hid_iohid on either window backend (WO-102). hid's own
# "auto" picks its sdl3 backend whenever SDL3 is present; that one serves only
# gamepads, so HidSource's mouse-only init was refused and gameplay fell back to
# the window's accelerated mouse (BUG-0111). Set in the cache because hid's own
# set(CACHE) would drop a normal variable. An explicit backend is respected.
if(APPLE AND (NOT DEFINED HID_BACKEND OR HID_BACKEND STREQUAL "auto"))
    set(HID_BACKEND "iohid" CACHE STRING "hid backend: auto|iohid|sdl3|null" FORCE)
endif()
add_subdirectory(modules/hid)       # raw-input module (devices + timestamped events)

# Rust modules. OFF unless explicitly enabled OR cargo happens to be present —
# Rust is a genuine new dependency for contributors and CI, so the tree must
# still configure without it. modules/net skips itself when cargo is missing,
# so this is safe to leave ON.
option(ENGINE_WITH_RUST "Build the Rust modules (engine_net; libgui for the editor and game UI) — needs cargo" ON)
if(ENGINE_WITH_RUST)
    add_subdirectory(modules/net)   # networking core behind a C ABI
endif()

# Game UI (WO-067): a game's HUD and menus on libgui, drawn by the renderer.
# libgui is Rust, so this needs cargo even with the editor OFF. Without Rust
# it is off, and engUiBeginFrame answers ENG_ERROR_UNSUPPORTED
# (docs/contracts/game-ui.md).
option(ENGINE_WITH_GAME_UI "Game UI (HUD, menus) on libgui in the runtime — Rust, needs cargo" ON)
if(ENGINE_WITH_GAME_UI AND NOT ENGINE_WITH_RUST)
    message(STATUS "engine: game UI OFF — ENGINE_WITH_RUST is OFF, and libgui is Rust")
    set(ENGINE_GAME_UI OFF)
elseif(ENGINE_WITH_GAME_UI AND APPLE AND ENGINE_SANITIZE MATCHES "thread")
    # Apple's linker encodes at most three personality routines in compact
    # unwind: libeng with game UI has C++'s, Rust's (libgui) and Objective-C's,
    # and TSan adds C's to every C++ function, so it cannot link (BUG-0243).
    # -no_compact_unwind links but breaks every throw: clang on Apple leaves out
    # the DWARF unwind of functions compact unwind can describe. Game UI is
    # main-thread only and libgui is never touched off it, so TSan loses little.
    message(STATUS "engine: game UI OFF — a TSan build on Apple cannot link libgui into libeng")
    set(ENGINE_GAME_UI OFF)
else()
    set(ENGINE_GAME_UI ${ENGINE_WITH_GAME_UI})
endif()

# bx, bimg and bgfx are this repository's own submodules (third_party/bx, bimg,
# bgfx), not bgfx.cmake's. Since v1.172 bgfx.cmake has no submodules: it pins
# the three by commit and, unless told where they are, downloads them with
# FetchContent at configure time. That would make every configure need the
# network, and would put the sources somewhere apply_third_party_patches.sh
# never patches. So they are submodules here, checked out at the commits
# bgfx.cmake pins, and bgfx.cmake is pointed at them. The check below stops a
# configure where the two disagree, which is what a bump of bgfx.cmake without
# its three dependencies (or the reverse) would otherwise build silently.
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/third_party/bgfx.cmake/CMakeLists.txt _bgfx_cmake_lists)
foreach(_dep bx bimg bgfx)
    string(TOUPPER ${_dep} _DEP)
    set(_dir ${CMAKE_CURRENT_SOURCE_DIR}/third_party/${_dep})
    if(NOT EXISTS ${_dir}/include/${_dep}/${_dep}.h)
        message(FATAL_ERROR "third_party/${_dep} is missing: run `git submodule update --init --recursive`")
    endif()
    string(REGEX MATCH "FetchContent_Declare\\([ \t\r\n]*${_dep}[ \t\r\n]+[^)]*GIT_TAG[ \t\r\n]+([0-9a-fA-F]+)"
           _m "${_bgfx_cmake_lists}")
    set(_pin "${CMAKE_MATCH_1}")
    if(_pin STREQUAL "")
        message(FATAL_ERROR "bgfx.cmake no longer pins ${_dep} by FetchContent_Declare: re-check this block")
    endif()
    if(EXISTS ${_dir}/.git)
        execute_process(COMMAND git -C ${_dir} rev-parse HEAD
                        OUTPUT_VARIABLE _head OUTPUT_STRIP_TRAILING_WHITESPACE
                        RESULT_VARIABLE _rc ERROR_QUIET)
        if(_rc EQUAL 0 AND NOT _head STREQUAL _pin)
            message(FATAL_ERROR
                "third_party/${_dep} is at ${_head}, but bgfx.cmake pins ${_pin}. "
                "Check out the pinned commit in the submodule, or run `git submodule update`.")
        endif()
    endif()
    set(${_DEP}_DIR ${_dir} CACHE PATH "" FORCE)
endforeach()
add_subdirectory(third_party/bgfx.cmake)
# UBSan's alignment check cannot pass metal-cpp: it wraps every Objective-C
# object as a C++ pointer, and the Objective-C runtime packs small strings into
# TAGGED pointers that are not aligned objects at all, so every member call on
# one is reported as misaligned (eng_window_test under UBSan, WO-070). Only
# bgfx's Metal renderer uses metal-cpp, so only that file loses the one check.
if(APPLE AND ENGINE_SANITIZE MATCHES "undefined")
    set_source_files_properties(
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/bgfx/src/renderer_mtl.cpp
        TARGET_DIRECTORY bgfx PROPERTIES COMPILE_OPTIONS "-fno-sanitize=alignment")
endif()

# BGFX_CONFIG_MAX_DRAW_CALLS: how far bgfx's per-frame draw tables may GROW,
# 65 535 by default. WO-050 set 16 383 when bgfx allocated these tables at init
# whatever was drawn. Since the bgfx update (WO-101) frame storage is dynamic:
# bgfx reserves Init::Limits::numDrawCalls (1 024) and grows on demand, so this
# value costs no memory until a frame needs it (WO-062, measured: an empty
# game's whole bgfx heap is 4.4 MB). It stays at 16 383 rather than the
# pipeline's 4 096 cap (kMaxDrawsPerFrame): bgfx counts draws per FRAME across
# every view, and the editor's frame holds the scene view's, the shadow pass's,
# the game view's and ImGui's. Lowering it saves nothing and could drop draws.
target_compile_definitions(bgfx PRIVATE BGFX_CONFIG_MAX_DRAW_CALLS=16383)

# Sanitizer lanes instrument the whole tree — but bgfx's HOST BUILD TOOLS
# (shaderc + its compiler stack) run at build time and abort under ASan on a
# vendored stack overflow inside glslang, killing the build before any engine
# code runs. We're testing the engine, not bgfx's offline shader compiler:
# strip instrumentation from tool-only targets (the engine links bgfx/bx/bimg,
# never these).
if(ENGINE_SANITIZE)
    foreach(t bin2c glslang shaderc spirv-cross spirv-opt tint)
        if(TARGET ${t})
            # Compile-time strip only: the tools still link instrumented bx,
            # so the sanitizer runtime must stay in their link line.
            target_compile_options(${t} PRIVATE -fno-sanitize=all)
        endif()
    endforeach()
endif()

# flecs - ECS framework
set(FLECS_STATIC ON CACHE BOOL "")
set(FLECS_SHARED OFF CACHE BOOL "")
set(FLECS_TESTS OFF CACHE BOOL "")
add_subdirectory(third_party/flecs)
# flecs defaults to hidden visibility, which keeps its symbols out of the
# engine_host export table — hot-reloaded game modules resolve flecs from
# the host at load time (-undefined dynamic_lookup), so they must be visible.
set_target_properties(flecs_static PROPERTIES
    C_VISIBILITY_PRESET   default
    CXX_VISIBILITY_PRESET default)
# Same reason, second mechanism: flecs marks hot API functions
# FLECS_ALWAYS_INLINE with bodies in flecs.c — at -O2 Clang emits no
# out-of-line copy, so a RELEASE host lacks symbols a dlopen'd kit calls
# (verified: _ecs_children_w_rel absent from the Release player; kit load
# failed). Kits resolve flecs from the host, so every API function must be
# a real exported symbol. Cost: an inline hint on a few calls — irrelevant
# next to a working module ABI.
target_compile_definitions(flecs_static PUBLIC FLECS_NO_ALWAYS_INLINE)

set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "")
set(GLFW_BUILD_TESTS OFF CACHE BOOL "")
set(GLFW_BUILD_DOCS OFF CACHE BOOL "")
# GLFW installs itself by default; an SDL3 SDK must not ship it (WO-102). The
# GLFW SDK installs its archive explicitly (see Install below).
if(NOT ENGINE_WINDOW_BACKEND STREQUAL "glfw")
    set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
endif()
add_subdirectory(third_party/glfw)

# ---- Assimp (multi-format mesh importer) ----
# Disable ALL importers/exporters by default, then opt-in only what we need.
# This keeps build time reasonable (7 formats vs 60+).
set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ALL_EXPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
set(ASSIMP_NO_EXPORT          ON  CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_TESTS        OFF CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
set(ASSIMP_INSTALL            OFF CACHE BOOL "" FORCE)
# Always Assimp's own minizip. Otherwise it asks pkg-config for a system one, and
# a Homebrew `minizip` 1.4 (headers under include/minizip/, not include/) broke
# every local macOS build on that machine with "'unzip.h' file not found"
# (2026-11-26). The build must not change with what else is installed.
set(ASSIMP_BUILD_MINIZIP      ON  CACHE BOOL "" FORCE)
if(WIN32)
    set(ASSIMP_BUILD_ZLIB ON  CACHE BOOL "" FORCE)  # no system zlib on Windows
else()
    set(ASSIMP_BUILD_ZLIB OFF CACHE BOOL "" FORCE)  # macOS + Linux ship zlib
endif()
# Formats cgltf doesn't cover:
set(ASSIMP_BUILD_FBX_IMPORTER     ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_OBJ_IMPORTER     ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_COLLADA_IMPORTER ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_3DS_IMPORTER     ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_PLY_IMPORTER     ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_STL_IMPORTER     ON CACHE BOOL "" FORCE)
set(ASSIMP_BUILD_BLEND_IMPORTER   ON CACHE BOOL "" FORCE)
# Assimp compiles ITSELF with /W4 /WX (its own ASSIMP_WARNINGS_AS_ERRORS, default
# ON, which prints "Treating all warnings as errors (for assimp library only)").
# A vendored parser's warnings are not our contract, and a NEW compiler is all it
# takes for a clean library to stop building — which is exactly what a five-
# platform matrix keeps discovering. Ours stay errors; theirs do not.
set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
if(ENGINE_WITH_SOURCE_IMPORTERS)
    add_subdirectory(third_party/assimp)
    if(MSVC)
        # ── Winning the /Zi argument ─────────────────────────────────────────
        # The top-level rewrite above turns /Zi into /Z7 in
        # CMAKE_CXX_FLAGS_<CONFIG>, and then assimp's own CMakeLists.txt:357
        # APPENDS /Zi right back inside its directory scope. MSVC takes the LAST
        # debug-info flag, so /Zi won and the separate-PDB writes came back:
        # "C1041: cannot open program database ... please use /FS", four TUs at
        # once, on the x64 leg — even though /FS was on the command line, which
        # is the part that makes this worth writing down rather than just fixing.
        #
        # target_compile_options lands AFTER the directory flags, so /Z7 is last
        # and wins. Per-target rather than a patch to assimp: the flag order is
        # the whole mechanism, and expressing it here keeps it visible next to
        # the rewrite it is defending.
        foreach(_t assimp zlibstatic)
            if(TARGET ${_t})
                target_compile_options(${_t} PRIVATE /Z7)
            endif()
        endforeach()
    endif()
    # Assimp chews through multi-hundred-MB FBX/DAE during cooks; at Debug
    # -O0 the parse dominates cook time several-fold. It's a vendored parser
    # nobody steps through with the engine debugger — keep it optimized even
    # in Debug builds (same policy as the BC encoders in src/CMakeLists.txt).
    #
    # And in a build with no build type, for a second reason (WO-118, DR-0043):
    # optimized, Clang and GCC merge sin(x) and cos(x) into one sincos call,
    # and Apple's __sincosf_stret differs from sinf/cosf in the last bit. Every
    # FBX rotation goes through that pair, so an assimp left at -O0 cooked a
    # different clip from every other build on the same machine. Every
    # configuration now compiles assimp optimized.
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang|GNU")
        target_compile_options(assimp PRIVATE
            $<$<NOT:$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>>:-O2>)
    endif()
    # And one meaning for `sqrt(x)` on a float (WO-118). Assimp calls the maths
    # functions unqualified with <cmath> included. libc++ and Microsoft's
    # library declare the float overloads in the global namespace; libstdc++'s
    # <cmath> does not, so on Linux `sqrt(float)` was C's double sqrt and the
    # expression around it ran in double: an FBX Phong material's roughness
    # cooked one ulp from macOS. libstdc++'s <math.h> adds the overloads, so
    # assimp's C++ gets it first: then every library resolves the same call.
    # Harmless where the overloads are already there. Assimp only: the engine's
    # own code says std::, and in C++20 <math.h> also puts names like lerp in
    # the global namespace.
    if(NOT MSVC)
        target_compile_options(assimp PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include math.h>")
    endif()
    # Assimp 6.0.6 turns Clang's -Wunsafe-buffer-usage on for its own sources:
    # about 4 200 warnings a build, every one inside assimp, which would bury
    # any warning of the engine's in the log. Its own diagnostics are upstream's
    # to act on; ours stay -Werror. (WO-101 stage 2)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        target_compile_options(assimp PRIVATE -Wno-unsafe-buffer-usage)
    endif()
endif()

# ── JoltPhysics ──────────────────────────────────────────────────────────
set(JOLT_BUILD_SHARED_LIBS   OFF CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS      OFF CACHE BOOL "" FORCE)
set(OVERRIDE_CXX_FLAGS       OFF CACHE BOOL "" FORCE)
set(ENABLE_OBJECT_STREAM     OFF CACHE BOOL "" FORCE)
# RTTI on: the engine derives from Jolt polymorphic classes with out-of-line
# key functions (JobSystemWithBarrier -> JoltJobsAdapter); with Jolt's default
# -fno-rtti the base typeinfo is never emitted and the link fails.
set(CPP_RTTI_ENABLED         ON  CACHE BOOL "" FORCE)
# Jolt defaults USE_STATIC_MSVC_RUNTIME_LIBRARY to ON on MSVC and then sets
# CMAKE_MSVC_RUNTIME_LIBRARY to "MultiThreaded$<$<CONFIG:Debug>:Debug>" — /MTd.
# Everything else in this build uses the default /MDd, so the link died with
# "LNK2038: mismatch detected for 'RuntimeLibrary': value 'MTd_StaticDebug'
# doesn't match value 'MDd_DynamicDebug'" and LNK1169 on engine_cook_worker.exe.
# One runtime for the whole program is not negotiable — objects built against
# different CRTs cannot share allocations, iostreams or a heap.
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
# Jolt's own LTO off (BUG-0085). Jolt turns it on for Release by default, so
# with Clang libJolt.a holds LLVM bitcode, which Ubuntu's default linker
# (ld.bfd, no LLVMgold plugin) cannot read: the shipping player failed with
# "libJolt.a: error adding symbols: file format not recognized". Nothing else
# in the engine is LTO'd; whole-program LTO is one decision for all of it.
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
# Jolt 5.6 added GPU compute backends, all ON by default; on macOS they need
# dxc and spirv-cross (the Vulkan SDK) just to build. The engine simulates on
# the CPU through EnginePhysicsProviderV1 and runs none of them (WO-101 stage 4).
set(JPH_USE_DX12         OFF CACHE BOOL "" FORCE)
set(JPH_USE_VK           OFF CACHE BOOL "" FORCE)
set(JPH_USE_MTL          OFF CACHE BOOL "" FORCE)
set(JPH_USE_CPU_COMPUTE  OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/JoltPhysics/Build)

# ── recastnavigation — navmesh (Recast build + Detour runtime query) ──────
# Engine-owned navigation infrastructure (like Jolt for physics): the NavService
# bakes a navmesh from static collision geometry and answers path queries; kits
# consume it only through the nav C-API group. Demo/tests/examples off.
set(RECASTNAVIGATION_DEMO     OFF CACHE BOOL "" FORCE)
set(RECASTNAVIGATION_TESTS    OFF CACHE BOOL "" FORCE)
set(RECASTNAVIGATION_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/recastnavigation)

add_subdirectory(third_party/lua)

# ── ozz-animation — skeletal animation backbone ──────────────────────────
# Runtime (sampling/blending/local-to-model, SoA SIMD, allocation-free) +
# offline builders (RawSkeleton/RawAnimation -> optimized runtime structures,
# used by the Assimp import bridge and later the animation cooker). Tools,
# samples and importers are disabled — Assimp remains our only file importer.
set(ozz_build_tools    OFF CACHE BOOL "" FORCE)
set(ozz_build_fbx      OFF CACHE BOOL "" FORCE)
set(ozz_build_gltf     OFF CACHE BOOL "" FORCE)
set(ozz_build_samples  OFF CACHE BOOL "" FORCE)
set(ozz_build_howtos   OFF CACHE BOOL "" FORCE)
set(ozz_build_tests    OFF CACHE BOOL "" FORCE)
set(ozz_build_postfix  OFF CACHE BOOL "" FORCE)
# ozz_build_msvc_rt_dll defaults OFF, and compiler_settings.cmake then does an
# UNGUARDED `set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")`
# — /MTd — in its own directory scope, which shadows the cache value pinned at the
# top of this file. ozz_based/ozz_animationd/ozz_animation_offlined are all in
# engine_cook_worker's link line, which is where "LNK2038: 'MTd_StaticDebug'
# doesn't match 'MDd_DynamicDebug'" came from. Nothing in the build compiles with
# an explicit /MTd flag — the log has zero — because with CMP0091 NEW the runtime
# comes from a PROPERTY, so grepping command lines for /MTd finds nothing and the
# only visible trace is assimp's `-mtd` library NAME, which is merely its naming
# convention and a red herring.
set(ozz_build_msvc_rt_dll ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/ozz-animation)
# ozz builds its own targets with warnings as errors, and gives no option to
# turn that off. Up to 0.16 it was an add_compile_options(/WX) on MSVC, which a
# target-level /WX- overrode (last flag wins). From 0.17 it is
# set(CMAKE_COMPILE_WARNING_AS_ERROR ON) in its directory scope, for every
# compiler, and /WX- no longer won: on both Windows legs C4324 ("structure was
# padded due to alignment specifier", blending_job.cc) stopped the build. The
# property that variable initialises is turned off on each target instead.
# A vendored animation runtime's warnings on a compiler or architecture its own
# CI does not cover are not a signal we can act on.
foreach(_t ozz_base ozz_animation ozz_animation_offline ozz_geometry)
    if(TARGET ${_t})
        set_target_properties(${_t} PROPERTIES COMPILE_WARNING_AS_ERROR OFF)
    endif()
endforeach()

# The job system is the engine's own (src/core/jobs/, DR-0036); it needs only
# the platform's threads. enkiTS was removed on 2026-11-14 (WO-079).
find_package(Threads REQUIRED)

# ImGui — editor-only UI library. The runtime never links this.
add_library(imgui STATIC
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/imgui_demo.cpp
    third_party/ImGuizmo/src/ImGuizmo.cpp
)
# ABSOLUTE, and it has to be: a relative path in an INTERFACE include
# directory is resolved against the CONSUMING target's source dir, not this
# one. That worked by luck for `editor` and broke the moment anything outside
# src/editor linked imgui (tests/editor_prefs_test.cpp: "imgui.h not found").
target_include_directories(
    imgui PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/ImGuizmo/src
)
# No obsolete ImGui API, in the editor or in ImGuizmo. ImGui 1.92.8 swapped the
# last two arguments of AddRect/AddPolyline/PathStroke and kept the old order
# behind inline redirects; with this define the old signatures are deleted, so
# every call in the old order fails to compile instead of binding a float as
# flags (WO-101 stage 6).
target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)

# ── Engine targets ──────────────────────────────────────────────────────────
#   engine_runtime  — static library: ECS, content, render, animation, audio,
#                     physics plugins, asset pipeline. The SDK a game links
#                     (alias: engine::runtime). API: include/engine/*.h
#   editor          — executable: ImGui editor application on top of the SDK.
#   engine_cook     — CLI asset cooker.
add_subdirectory(src)

# ── Experiment: libgui front end (off by default) ────────────────────────────
# The owner's sandbox (experiments/libgui_sandbox, untracked) drawing editor
# panels with libgui. It builds libgui through libgui's own CMake package from
# LIBGUI_DIR, which here is the pinned copy the editor uses (WO-104), so there
# is one libgui source in the build.
option(ENGINE_EXPERIMENT_LIBGUI "Build experiments/libgui_sandbox (needs cargo)" OFF)
if(ENGINE_EXPERIMENT_LIBGUI)
    if(NOT ENGINE_LIBGUI_DIR)
        set(ENGINE_LIBGUI_DIR "${CMAKE_SOURCE_DIR}/third_party/libgui")
    endif()
    set(LIBGUI_DIR "${ENGINE_LIBGUI_DIR}" CACHE PATH "libgui checkout (the pinned one)")
    add_subdirectory(experiments/libgui_sandbox)
endif()

# ── Tests — CTest-registered gauntlets + stress suite (tests/CMakeLists.txt) ─
# Lanes: ctest -L unit (fast) / -L stress (torture) / -L asset (needs content).
include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

# ── Samples — prove the SDK builds games without the editor ─────────────────
# sample_minimal builds on every dev build deliberately: ~30 lines against the
# public API only, so it fails the moment the SDK surface stops being honest.
if(ENGINE_BUILD_SAMPLES)
    add_executable(sample_minimal samples/minimal_game/main.cpp)
    target_link_libraries(sample_minimal PRIVATE engine::runtime)
    set_target_properties(sample_minimal PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    )
    add_subdirectory("sdk_sample_game(cpp)")

    # A game's HUD on libgui through the C API (WO-067): health, crosshair and
    # a pause menu over a scene. Only where the runtime has game UI.
    if(ENGINE_GAME_UI)
        add_executable(sample_hud samples/hud_game/main.c samples/hud_game/hud.c)
        target_link_libraries(sample_hud PRIVATE engine_capi engine::libgui)
        set_target_properties(sample_hud PROPERTIES LINKER_LANGUAGE CXX
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} C_STANDARD 99 C_STANDARD_REQUIRED ON)
    endif()

    # The Last Rotor (WO-124): the game that holds the C API to its word.
    add_subdirectory(samples/last_rotor)

    # ── hot_reload_game needs a linkage model Windows does not have ───────────
    # It is a MODULE library that deliberately links NOTHING and resolves every
    # engine symbol from the engine_host executable at load time. That is a Unix
    # idiom: macOS permits it with -undefined dynamic_lookup, ELF shared objects
    # allow undefined symbols and the loader binds them from the executable. A
    # Windows DLL must resolve every symbol AT LINK TIME, so the same source
    # fails with LNK2019 on flecs' globals — and the __imp_ prefix on them is a
    # second, separate problem: flecs.h declares dllimport unless flecs_STATIC is
    # defined, which the sample does not get because it links no flecs target.
    #
    # Making it build on Windows is real work, not a flag: engine_host would have
    # to EXPORT the symbols a module may use (Windows exports nothing from an EXE
    # by default, and WINDOWS_EXPORT_ALL_SYMBOLS covers DLLs only), and the module
    # would link the generated import library. That is the same gap Windows KITS
    # will hit, so it deserves designing once rather than patching here.
    #
    # Off by default on MSVC until then. This is the option the first Windows port
    # attempt asked for — "make samples optional so unrelated failures do not
    # block the engine build" — and nothing in the engine or the test suite
    # depends on this target. With -k 0 proving it is the ONLY remaining failure
    # on both Windows legs, skipping it is the difference between a green matrix
    # and a red one that says nothing new.
    if(MSVC)
        set(_samples_default OFF)
    else()
        set(_samples_default ON)
    endif()
    option(ENGINE_BUILD_HOT_RELOAD_SAMPLE
           "Build the hot-reloadable game module sample (needs load-time symbol \
resolution against the host executable — Unix only for now)"
           ${_samples_default})
    if(ENGINE_BUILD_HOT_RELOAD_SAMPLE)
        add_subdirectory(samples/hot_reload_game)
    else()
        message(STATUS "engine: hot_reload_game sample SKIPPED — its module "
                       "resolves host symbols at load time, which needs "
                       "import-library work on Windows (see the comment in "
                       "CMakeLists.txt). Nothing else depends on it.")
    endif()
endif()

# ── Install — `cmake --install build --prefix <sdk-dir>` ────────────────────
# Produces a relocatable SDK: lib/ (engine + bundled third-party archives),
# include/ (public umbrellas + engine headers + third-party headers), and a
# hand-written package config so consumers just find_package(EngineRuntime).
install(TARGETS engine_runtime engine_core assetlib bgfx bimg bx
                flecs_static Jolt lua
        ARCHIVE DESTINATION lib)
# The window backend's library. GLFW's archive is installed here; SDL3, when
# vendored, installs itself (SDL_INSTALL above) with its own CMake package.
# EngineRuntimeBackend.cmake tells the SDK's config which one this SDK has.
if(ENGINE_WINDOW_BACKEND STREQUAL "glfw")
    install(TARGETS glfw ARCHIVE DESTINATION lib)
endif()
file(WRITE ${CMAKE_BINARY_DIR}/EngineRuntimeBackend.cmake
     "set(ENGINE_WINDOW_BACKEND \"${ENGINE_WINDOW_BACKEND}\")\n")
install(FILES ${CMAKE_BINARY_DIR}/EngineRuntimeBackend.cmake
        DESTINATION lib/cmake/EngineRuntime)
if(ENGINE_WITH_SOURCE_IMPORTERS)
    # Dev SDK only — shipping posture has no cooker CLI. No assimp archive:
    # the SDK's libraries do not link it (WO-017); the cook binaries below
    # carry it statically.
    # The worker is part of the cook capability, not the tool group, so it
    # installs whenever cooking is compiled in (see src/CMakeLists.txt).
    install(TARGETS engine_cook_worker RUNTIME DESTINATION bin)
    if(ENGINE_BUILD_TOOLS)
        install(TARGETS engine_cook RUNTIME DESTINATION bin)
    endif()
endif()

# Engine headers: public umbrellas + the src tree they re-export.
install(DIRECTORY include/ DESTINATION include)
install(DIRECTORY src/ DESTINATION include
        FILES_MATCHING PATTERN "*.h"
        PATTERN "editor" EXCLUDE)

# Third-party headers reachable from public engine headers.
install(DIRECTORY third_party/flecs/include/ DESTINATION include)
install(DIRECTORY third_party/bx/include/ DESTINATION include)
install(DIRECTORY third_party/bgfx/include/ DESTINATION include)
if(ENGINE_WINDOW_BACKEND STREQUAL "glfw")
    install(DIRECTORY third_party/glfw/include/ DESTINATION include)
endif()
install(DIRECTORY third_party/JoltPhysics/Jolt DESTINATION include
        FILES_MATCHING PATTERN "*.h" PATTERN "*.inl")
install(DIRECTORY third_party/nlohmann/ DESTINATION include
        FILES_MATCHING PATTERN "*.hpp")
install(DIRECTORY modules/assetlib/include/ DESTINATION include)
install(FILES third_party/miniaudio/miniaudio.h DESTINATION include)
# Lua headers go at the include root: lua.hpp quote-includes "lua.h", so
# they must live in the same directory (mirrors lua/src being on the path).
install(DIRECTORY third_party/lua/src/ DESTINATION include
        FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")
# libgui's headers, with game UI: a kit builds its UI against them and calls
# the engine's libgui through eng_libgui/eng_libgui_client.h.
if(ENGINE_GAME_UI)
    install(FILES third_party/libgui/crates/libgui_c/include/libgui.h
                  third_party/libgui/crates/libgui_c/include/libgui.hpp
            DESTINATION include)
endif()

# Capture the bundled libraries' INTERFACE_COMPILE_DEFINITIONS at generate
# time. ABI-sensitive deps (Jolt especially) require consumers to compile
# with exactly the definitions the libraries were built with — the installed
# config replays them. Generator expressions resolve for this build's config,
# which matches the single set of archives we install.
set(_sdk_def_targets Jolt bx bgfx bimg flecs_static lua assetlib)
if(ENGINE_WINDOW_BACKEND STREQUAL "glfw")
    list(APPEND _sdk_def_targets glfw)
endif()
set(_sdk_defs_genex "")
foreach(_t ${_sdk_def_targets})
    string(APPEND _sdk_defs_genex "$<TARGET_PROPERTY:${_t},INTERFACE_COMPILE_DEFINITIONS>;")
endforeach()
# And bx's public compile options: its SIMD headers need bx's x86 minspec
# (-msse4.2) in every consumer, as engine::headers gives in-tree modules.
# TARGET bx gives the options' $<CXX_COMPILER_ID> a target to resolve against.
file(GENERATE
    OUTPUT ${CMAKE_BINARY_DIR}/EngineRuntimeDefinitions.cmake
    CONTENT "set(ENGINE_BUNDLED_DEFINITIONS \"${_sdk_defs_genex}\")\nset(ENGINE_BUNDLED_OPTIONS \"$<TARGET_PROPERTY:bx,INTERFACE_COMPILE_OPTIONS>\")\n"
    TARGET bx)
install(FILES ${CMAKE_BINARY_DIR}/EngineRuntimeDefinitions.cmake
        DESTINATION lib/cmake/EngineRuntime)

install(FILES cmake/EngineRuntimeConfig.cmake
        DESTINATION lib/cmake/EngineRuntime)
