# ── Engine test suite ────────────────────────────────────────────────────────
# Every test is a standalone headless executable (bgfx Noop where GPU types
# are needed) registered with CTest. Lanes:
#
#   ctest -L unit     fast correctness gauntlets — run on every change
#   ctest -L stress   adversarial load/torture   — nightly or before a commit
#                     that touches memory/ECS/physics/assets
#   ctest -L asset    tests needing real game assets (skipped if absent)
#   ctest             everything
#
# Sanitizer lanes: configure a separate build dir with
#   cmake -B build-asan -DENGINE_SANITIZE=address,undefined && ctest
#   cmake -B build-tsan -DENGINE_SANITIZE=thread            && ctest
# (option lives in the root CMakeLists; it instruments engine + third_party.)

# Thread-sanitizer builds: every test executable defined below links the
# suppressions TSan reads at start (tsan_suppressions.cpp). Only proven false
# positives belong there.
if(ENGINE_SANITIZE MATCHES "thread")
    add_library(engine_tsan_suppressions OBJECT tsan_suppressions.cpp)
    link_libraries(engine_tsan_suppressions)
endif()

# engine_test(<name> [LIB <lib>...] [EXPORTS]
#   LIB: engine_core, engine_runtime and/or engine_cooking (the cook stack).
#   engine_cooking exists only in dev trees (WO-017); a test naming it is
#   skipped when it is absent, since what it tests is not built.
#             [LABEL unit|stress|asset] [TIMEOUT sec] [ARGS ...])
#   EXPORTS: test loads real kit .so modules that resolve engine symbols
#   from the executable (ENABLE_EXPORTS).
function(engine_test name)
    cmake_parse_arguments(ET "EXPORTS" "LABEL;TIMEOUT" "LIB;ARGS" ${ARGN})
    if(NOT ET_LIB)
        set(ET_LIB engine_runtime)
    endif()
    foreach(_devlib engine_cooking)
        if(_devlib IN_LIST ET_LIB AND NOT TARGET ${_devlib})
            return()
        endif()
    endforeach()
    if(NOT ET_LABEL)
        set(ET_LABEL unit)
    endif()
    if(NOT ET_TIMEOUT)
        set(ET_TIMEOUT 120)
    endif()

    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE ${ET_LIB})
    set_target_properties(${name} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
    if(ET_EXPORTS)
        set_target_properties(${name} PROPERTIES ENABLE_EXPORTS ON)
    endif()

    add_test(NAME ${name} COMMAND ${name} ${ET_ARGS})
    set_tests_properties(${name} PROPERTIES
        LABELS ${ET_LABEL}
        TIMEOUT ${ET_TIMEOUT})
endfunction()

# ── The audio provider's allocator, under the sanitizer ──────────────────────
# `maRealloc` read past the end of every block it grew, on every sound decode,
# for the provider's whole existence — and ASan, which runs on every push, never
# saw it. Two reasons, both removed here:
#
#   * audio_abi_conformance is the only test that drives createSound, and it is
#     EXCLUDED from sanitizer builds (the Rust harness aborts under a dlopen'd
#     instrumented library, see the guard further down). The one test that
#     exercised the code was the one test the sanitizer could not see.
#   * The engine's host allocator is TLSF over large mappings, so a 64 KB
#     over-read lands inside a 2 MB block and disturbs nothing. It took a Linux
#     container with a different heap layout to turn it into a SIGSEGV.
#
# So: C++ (no Rust harness, therefore no exclusion) with a malloc-backed host
# allocator, which gives ASan redzones to guard. It dlopens the SAME module the
# conformance suite does, so it holds the shipping code rather than a copy.
if(TARGET engine_audio_miniaudio_module)
    add_executable(audio_provider_asan_test audio_provider_asan_test.cpp)
    target_include_directories(audio_provider_asan_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include)
    target_compile_definitions(audio_provider_asan_test PRIVATE
        ENGINE_AUDIO_MODULE_PATH="$<TARGET_FILE:engine_audio_miniaudio_module>"
        ENGINE_FUZZ_AUDIO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fuzz/audio")
    add_dependencies(audio_provider_asan_test engine_audio_miniaudio_module)
    set_target_properties(audio_provider_asan_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
    if(UNIX)
        target_link_libraries(audio_provider_asan_test PRIVATE ${CMAKE_DL_LIBS})
    endif()
    add_test(NAME audio_provider_asan COMMAND audio_provider_asan_test)
    # `unit`, so it runs on EVERY leg and in BOTH sanitizer lanes. Deliberately
    # not gated on ENGINE_SANITIZE: it is a useful allocator-invariant test
    # without a sanitizer, and the whole point is that it is present when one is.
    set_tests_properties(audio_provider_asan PROPERTIES LABELS unit TIMEOUT 120)
endif()

# ── unit lane — fast, hermetic, no external assets ───────────────────────────
# Null hid backend link gauntlet (target lives in modules/hid) — running it
# proves the fallback backend still resolves the whole Context contract.
add_test(NAME hid_null_link_check COMMAND hid_null_link_check)
set_tests_properties(hid_null_link_check PROPERTIES LABELS unit TIMEOUT 30)

# The hid SPSC ring: push order, drop-newest overflow, monotonic clock, and the
# 24-byte wire POD. It had an add_executable in modules/hid/CMakeLists.txt and
# NO add_test anywhere, so it was compiled by every build and run by nothing —
# the same shape as BUG-0010 (kit_lifecycle_test built but never registered, so
# CI had never executed it once). It passes, and has presumably passed the whole
# time; a test nobody runs is a test nobody can trust.
add_test(NAME hid_ring_test COMMAND hid_ring_test)
set_tests_properties(hid_ring_test PROPERTIES LABELS unit TIMEOUT 60)

# The RHI, as the separate project it is (WO-057, DR-0012). The engine does not
# add_subdirectory it: it is configured on its own from modules/rhi, built,
# tested, installed into a scratch prefix and consumed by a C project through
# find_package(rhi), all inside its own build tree. A dependency on anything
# outside modules/rhi fails here at configure, and engine_audit RHI-02 fails the
# include that would have needed it.
add_test(NAME rhi_standalone
         COMMAND ${CMAKE_CTEST_COMMAND}
                 --build-and-test ${PROJECT_SOURCE_DIR}/modules/rhi ${CMAKE_BINARY_DIR}/rhi-standalone
                 --build-generator ${CMAKE_GENERATOR}
                 --build-options -DCMAKE_BUILD_TYPE=$<CONFIG>
                                 -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
                                 -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
                 --test-command ${CMAKE_CTEST_COMMAND} -C $<CONFIG> --output-on-failure)
set_tests_properties(rhi_standalone PROPERTIES LABELS unit TIMEOUT 300)

# SDL3 gamepad backend gauntlet — exists only when that backend is compiled.
# Uses SDL's VIRTUAL joystick, so it needs no controller and runs in CI.
# macOS compiles hid_iohid (BUG-0111), so hid does not make this target there;
# build it here from the same sources to keep the coverage.
if(APPLE AND NOT TARGET hid_sdl3_gamepad_test)
    add_executable(hid_sdl3_gamepad_test
        ${CMAKE_SOURCE_DIR}/modules/hid/tests/sdl3_gamepad_test.cpp
        ${CMAKE_SOURCE_DIR}/modules/hid/src/hid_sdl3.cpp)
    target_include_directories(hid_sdl3_gamepad_test PRIVATE ${CMAKE_SOURCE_DIR}/modules/hid/include)
    target_link_libraries(hid_sdl3_gamepad_test PRIVATE SDL3::SDL3)
endif()
if(TARGET hid_sdl3_gamepad_test)
    add_test(NAME hid_sdl3_gamepad_test COMMAND hid_sdl3_gamepad_test)
    set_tests_properties(hid_sdl3_gamepad_test PROPERTIES LABELS unit TIMEOUT 60)
endif()

# macOS raw mouse comes from hid_iohid (BUG-0111).
if(APPLE)
    add_executable(raw_mouse_backend_test raw_mouse_backend_test.cpp)
    target_link_libraries(raw_mouse_backend_test PRIVATE hid)
    add_test(NAME raw_mouse_backend_test COMMAND raw_mouse_backend_test)
    set_tests_properties(raw_mouse_backend_test PROPERTIES LABELS unit TIMEOUT 30)
endif()

# input_ab accel's verdict (WO-102): pure arithmetic, no mouse needed.
add_executable(mouse_accel_test mouse_accel_test.cpp)
target_include_directories(mouse_accel_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME mouse_accel_test COMMAND mouse_accel_test)
set_tests_properties(mouse_accel_test PROPERTIES LABELS unit TIMEOUT 30)

# SDL3 event plumbing.
# Catches "renders fine, receives no input": nothing crashes or logs when the
# native-event hook wiring breaks, so it needs an explicit test.
engine_test(sdl3_input_test TIMEOUT 60)
target_link_libraries(sdl3_input_test PRIVATE SDL3::SDL3)
# BUG-0260: a program's SDL3 window got no input through the C API.
engine_test(eng_sdl3_window_input_test LIB engine_capi LABEL gui TIMEOUT 60)
target_link_libraries(eng_sdl3_window_input_test PRIVATE SDL3::SDL3)
set_tests_properties(eng_sdl3_window_input_test PROPERTIES SKIP_RETURN_CODE 77)
target_include_directories(eng_sdl3_window_input_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# SDL's own allocations are counted in mem::Tag::Platform (WO-102).
engine_test(sdl3_platform_memory_test TIMEOUT 60)
target_link_libraries(sdl3_platform_memory_test PRIVATE SDL3::SDL3)
find_package(Python3 COMPONENTS Interpreter QUIET)

# BUG-0110: CI's "Assimp is not linked in" check could not fail. This runs the
# same script on a tool that does link Assimp, and it must find it there.
if(ENGINE_WITH_SOURCE_IMPORTERS AND TARGET engine_cook_worker
   AND Python3_EXECUTABLE AND NOT MSVC)
    add_test(NAME assimp_check_sees_assimp
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check_no_assimp.py
                     --expect-present $<TARGET_FILE:engine_cook_worker>)
    set_tests_properties(assimp_check_sees_assimp PROPERTIES LABELS unit TIMEOUT 120)
endif()

# BUG-0113: the engine never uses an installed SDL3. The build names no SDL3
# file from outside the source and build trees, and a game built on an SDL3 SDK
# gets the SDK's SDL3 even when its own SDL3_DIR names another. The SDK check
# links a game against the installed libraries, which a sanitizer build's are
# not fit for without the sanitizer's flags.
if(Python3_EXECUTABLE)
    add_test(NAME no_system_sdl3
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check_no_system_sdl.py
                     ${CMAKE_SOURCE_DIR} ${CMAKE_BINARY_DIR})
    set_tests_properties(no_system_sdl3 PROPERTIES LABELS unit TIMEOUT 60 SKIP_RETURN_CODE 77)
    if(NOT MSVC AND NOT ENGINE_SANITIZE)
        add_test(NAME sdk_uses_its_own_sdl3
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check_sdk_sdl3.py
                         ${CMAKE_COMMAND} ${CMAKE_BINARY_DIR})
        set_tests_properties(sdk_uses_its_own_sdl3 PROPERTIES
                             LABELS unit TIMEOUT 300 SKIP_RETURN_CODE 77)
    endif()
endif()

# ── sim-purity gauntlet — compiling IS the test (audit A.1–A.4) ───────────────
# Poisoned bgfx/assimp headers sit FIRST on the include path: a sim-facing
# header that transitively includes either fails the build with a message
# naming the violation. See tests/sim_purity_check.cpp for the header list.
engine_test(sim_purity_check TIMEOUT 30)
target_include_directories(sim_purity_check BEFORE PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/poison)
engine_test(mem_test       LIB engine_core)
engine_test(arena_test     LIB engine_core)
engine_test(profiler_test  LIB engine_core)
# The sRGB transfer function and its GPU twin (colour pipeline stage A). Reads
# shaders/colour.slang and output_pass.slang from the source tree to check the
# shader's constants and steps against core/, so it needs to know where the tree is.
engine_test(colour_test    LIB engine_core)
target_compile_definitions(colour_test PRIVATE
    ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
# Stage B's path from a camera entity to the output pass: serde, reflection
# offsets, classification, the camera finder and LutLibrary.
engine_test(colour_grading_test)
# The log ring. Speed is a benchmark's job; this pins the three properties the
# speed rests on, each of which fails silently: a filtered line must do NO work
# (asserted through the sequence counter and through argument side effects, not
# through the output), concurrent writers must lose no reservations, and the
# ring's loss must be countable exactly.
engine_test(logger_test    LIB engine_core)
# WO-118: the build does not fuse a*b + c (cooked bytes match across machines).
engine_test(fp_contract_test LIB engine_core)
# sin, pow and the rest answer as CORE-MATH (WO-118, DR-0044). -O2 so the
# compiler merges sin and cos and turns pow(10, x) into exp10, as shipped code does.
if(TARGET engine_crmath)
    engine_test(cr_libm_test LIB engine_core)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang|GNU")
        set_source_files_properties(cr_libm_test.cpp PROPERTIES COMPILE_OPTIONS "-O2")
    endif()
endif()
# WO-104: libgui's C ABI from C, linked as the editor links it (engine_core's
# CORE-MATH included). Only where the editor builds: elsewhere there is no cargo.
if(TARGET engine::libgui)
    add_executable(libgui_abi_test libgui_abi_test.c)
    target_link_libraries(libgui_abi_test PRIVATE engine::libgui engine_core)
    target_compile_definitions(libgui_abi_test PRIVATE LIBGUI_FONT_PATH="${ENGINE_LIBGUI_FONT}")
    set_target_properties(libgui_abi_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
        C_STANDARD 99 C_STANDARD_REQUIRED ON LINKER_LANGUAGE CXX)
    add_test(NAME libgui_abi_test COMMAND libgui_abi_test)
    set_tests_properties(libgui_abi_test PROPERTIES LABELS unit TIMEOUT 60)
endif()
# WO-117: assetlib's messages reach the engine's log and its level filter.
engine_test(assetlib_log_test LIB engine_core)
# A scene must outlive the kit that authored it. reflected_serde stashes unknown
# component blobs in ReflectedPending and re-emits them on save — and the SAVE was
# never tested, which is the only step that can destroy anything: a load that
# stashes and a save that omits look identical from inside the session doing the
# damage. Hermetic — "the type is not registered" is the whole condition, so this
# needs no kit and no dlopen.
engine_test(reflected_pending_test)
# The scene format byte for byte (WO-071): fixtures written by the hand-written
# serializer before the schema registry replaced it, loaded and saved back.
engine_test(scene_schema_test)
target_compile_definitions(scene_schema_test PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
# A project's required extensions refuse Play by name, its used ones warn (WO-071,
# DR-0035): a headless engine booted on throwaway projects.
engine_test(scene_extensions_test)
# A cooked scene is the same file on every platform: cooked here it is the
# committed golden bytes, and the golden files load here through every reader.
# ci.yml runs every leg when a change touches the scene format.
engine_test(scene_portability_test)
target_compile_definitions(scene_portability_test PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
# The shipped player gets every component (WO-091): the real cooker, SceneService
# on the Noop backend, and the world saved back compared with the source.
if(TARGET engine_cooking)
    engine_test(cooked_scene_test LIB engine_runtime engine_cooking)
    target_compile_definitions(cooked_scene_test PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    # Prefabs (WO-126): the format's round trips, save and load, and the cook
    # (the game loads instances expanded, with no prefab file).
    engine_test(prefab_test LIB engine_runtime engine_cooking)
endif()
# WO-029: loading never deletes an authored mesh. A reference the loader cannot
# resolve (missing file, failed or unfinished import, no importer in this build)
# is kept in UnresolvedMesh and written back unchanged by the next save — disk
# and memory snapshot alike. Every case saves from a session that could not load.
engine_test(scene_mesh_reference_test)
# BUG-0072: a material override survives save and load, through the real
# SceneSerializer with a fake SceneAssets (WO-047). save() never installed the
# name lookup, and a streamed mesh dropped its override at load.
engine_test(scene_material_roundtrip_test)
# WO-018: the runtime loads cooked content only, and a missing cook is a JOB.
# Null provider -> Failed "not cooked"; a cooker -> Pending, cook requested,
# Ready when it lands (or Failed with the cook's reason); a cooked mesh waits
# for its uncooked texture; a scene entity shows the placeholder, saves its
# authored reference, and swaps in. Links engine_runtime ONLY: there is no
# parser in the process, and player_has_no_cook_stack reads this binary too.
engine_test(asset_cook_request_test)
# WO-019 (P3a): the retained scene's table. A stale id is detected, never
# aliased; a retired slot waits for its frame fence; wholesale apply creates,
# updates, retires and re-homes rows; and the rebuild-and-diff check names the
# entity and column when the table drifts. GPU-free: frames are counters.
engine_test(render_scene_test)
# WO-050: the physics world grows with content. An empty simulation allocates
# nothing; a body arriving mid-play creates the world; outgrowing it rebuilds
# it, and bodies resting through the rebuild see no spurious collision event.
engine_test(physics_capacity_test)
# PhysicsPlugin follows the world from its change streams: spawns, despawns,
# refusals retried, kinematic targets (The Last Rotor profiling, 2026-12-07).
engine_test(physics_runtime_sync_test)
# EnginePhysicsProviderV1 as an executable specification, run on every
# provider built in: Jolt and the null provider (WO-074, DR-0038).
engine_test(physics_conformance_test)
# WO-072: the change stream. Subscribe, read, unsubscribe per component; free
# with no subscriber; merged per read; ids not reused under a reader; declared
# writes (a whole column, or marked rows). Then the production writers in a
# real runtime with Jolt (sleeping bodies not reported), and the retained
# render scene written incrementally from the streams, with the rebuild-and-
# diff check catching a write that did not mark.
engine_test(change_stream_test)
# Change streams against a provider's copy: random writes of every kind,
# subscribers joining and leaving, partial reads with writes between them.
# Quick in the unit lane; 200 seeds x 20 000 and generation retirement in stress.
engine_test(change_stream_torture_test TIMEOUT 300 ARGS quick)
add_test(NAME change_stream_torture_full COMMAND change_stream_torture_test 200 20000)
set_tests_properties(change_stream_torture_full PROPERTIES LABELS stress TIMEOUT 1800)
engine_test(render_list_test)
# The retained render list against a fresh extraction, frame after frame:
# random writes of every kind, two worlds, two cameras. Quick in the unit lane.
engine_test(render_list_torture_test TIMEOUT 300 ARGS quick)
add_test(NAME render_list_torture_full COMMAND render_list_torture_test 40 2000)
set_tests_properties(render_list_torture_full PROPERTIES LABELS stress TIMEOUT 3600)
# The still-frame check: a program's frame is drawn only for a reason (idle
# screens cost nothing); each reason, and what is not one.
engine_test(still_frame_test)
# WO-050: the budget that turns red when something is sized for a big game up
# front again. Stock plugins, empty simulation: every tagged heap together and
# the median tick, against fixed limits.
engine_test(empty_game_budget_test)
# WO-061: the frame limiter's arithmetic, and one real sleep.
engine_test(frame_pacer_test)
# WO-061's gate: an empty game in a real window must not spin. Opens a window
# for a few seconds and reads the clock, so `gui`, not `unit`.
engine_test(frame_pacing_window_test LABEL gui TIMEOUT 60 LIB engine_capi engine_runtime)
set_tests_properties(frame_pacing_window_test PROPERTIES SKIP_RETURN_CODE 77 RUN_SERIAL ON)
target_link_libraries(frame_pacing_window_test PRIVATE SDL3::SDL3)
# WO-010: the import-frontend contract. The ImportedScene invariants, each shown
# failing on a scene broken its way; and the contract suite every front end must
# pass (tests/import_contract.h), shown passing the fake AND failing front ends
# broken the ways real parsers break (winding, units, axes, node transforms,
# weights, unreported losses). Header-only and GPU-free.
engine_test(import_frontend_contract_test)
# WO-032/033: every pass state carries at most one cull bit, and the back-face
# bit is DERIVED from the real camera path (PrimaryCameraFinder). Pins that the
# view is not mirrored, that frustum planes from the right-handed matrices hold,
# and that the editor camera moves the way it looks. One-place camera maths is
# audit rule CAM-01.
engine_test(cull_mode_test)
# The shared components' LAYOUT, frozen. componentLayoutHash() — the gate that
# decides whether a kit may touch live ECS memory — hashes sizeof and alignof
# only, so reordering two same-sized fields leaves it byte-identical and the gate
# accepts a kit that then misreads world data. Same defect class the API table
# fixed with api_abi_compat_test; nothing had done it for components, and
# `offsetof` appeared in exactly one file in the tree.
engine_test(component_abi_test)
# The C API's first part (WO-070, DR-0028): engStep against EngineRuntime's own
# loop on one physics scene (same ticks, same world hash), and every refusal by
# name. eng_window_test drives a real (hidden) window and skips without a
# display; eng_header_check compiles the headers as strict C99 with no implicit
# padding; eng_exports checks the shared library exports eng* and nothing else.
engine_test(eng_step_test LIB engine_capi)
# engGetUserDataDir in development and shipped (a pack): WO-128. Needs the pack writer.
if(TARGET engine_cooking)
    engine_test(eng_user_data_dir_test LIB engine_capi engine_cooking)
    target_include_directories(eng_user_data_dir_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
endif()
# The C API's job calls, with no pool and with the engine's (WO-079).
engine_test(eng_jobs_test LIB engine_capi)
# The C API in game scripts, as `eng`: entities, components as tables, queries,
# the sandbox; a refused path leaks nothing (DR-0028, BUG-0232).
engine_test(eng_lua_test LIB engine_capi)
target_include_directories(eng_lua_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_include_directories(eng_step_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# WO-063: opening a project does its boot work once (input.json was loaded by
# InputManager::init AND by openProject). Counted from the log line the owner saw.
engine_test(boot_once_test)
target_include_directories(boot_once_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# WO-063: every CLI tool answers --help (exit 0, usage on stdout) and refuses an
# unknown option (exit 2), and neither runs the tool. See the script's header.
set(_cli_tools)
foreach(_t engine_cook engine_cook_worker engine_project engine_build engine_host
           engine_player engine_module_probe profiler_frames scene_resave input_ab)
    if(TARGET ${_t})
        list(APPEND _cli_tools $<TARGET_FILE:${_t}>)
    endif()
endforeach()
# import_digest is made further down (with the source importers): named by
# the condition that makes it, since it is no TARGET yet here (WO-107).
if(ENGINE_WITH_SOURCE_IMPORTERS)
    list(APPEND _cli_tools $<TARGET_FILE:import_digest>)
endif()
string(JOIN "|" _cli_tools ${_cli_tools})
add_test(NAME cli_contract_test
         COMMAND ${CMAKE_COMMAND} "-DTOOLS=${_cli_tools}"
                 -DWORK=${CMAKE_BINARY_DIR}/cli_contract_work
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_contract_test.cmake)
set_tests_properties(cli_contract_test PROPERTIES LABELS unit TIMEOUT 300)
# WO-096 part 2: what a kit calls beyond the world (input, rays, characters,
# debug draw, the log), from a C system, on a program engine.
engine_test(eng_play_test LIB engine_capi)
# Timers (WO-110): counted in simulation time, asked not called back.
engine_test(eng_timer_test LIB engine_capi)
# Random numbers from the session's seed, by stream (WO-143).
engine_test(eng_random_test LIB engine_capi)
# Many entities read in one call (WO-099): what a renderer's copy reads a frame.
engine_test(eng_batch_read_test LIB engine_capi)
target_include_directories(eng_play_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# The owner's FPS game played headless through its real kits (WO-096). The
# project and its kits are local (gitignored), so it exists only where they do;
# label "local" keeps it out of every CI lane, which select by label.
if(EXISTS ${CMAKE_SOURCE_DIR}/fps_shooter/project.json)
    engine_test(fps_shoot_probe LIB engine_capi LABEL local ARGS ${CMAKE_SOURCE_DIR}/fps_shooter)
    target_include_directories(fps_shoot_probe PRIVATE ${CMAKE_SOURCE_DIR}/src)
endif()
# engWaitEvents' timeouts and engStep's wait while unseen, in a real window
# (review of WO-061). gui: needs a display, so not CI.
engine_test(eng_wait_events_window_test LIB engine_capi LABEL gui TIMEOUT 60)
target_include_directories(eng_wait_events_window_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
set_tests_properties(eng_wait_events_window_test PROPERTIES SKIP_RETURN_CODE 77)
# A game's frame through the renderer contract, with a window (WO-099).
if(ENGINE_GAME_UI)
    engine_test(eng_renderer_contract_window_test LIB engine_capi LABEL gui TIMEOUT 60)
    target_include_directories(eng_renderer_contract_window_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(eng_renderer_contract_window_test PRIVATE ENGINE_WITH_GAME_UI=1)
    set_tests_properties(eng_renderer_contract_window_test PROPERTIES SKIP_RETURN_CODE 77)
    engine_test(eng_renderer_contract_hdr_window_test LIB engine_capi LABEL gui TIMEOUT 60)
    target_include_directories(eng_renderer_contract_hdr_window_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    set_tests_properties(eng_renderer_contract_hdr_window_test PROPERTIES SKIP_RETURN_CODE 77)
    # The same window abused for thousands of steps: world, UI, images and
    # panels to their limits, the window resized; the renderer's copy of the
    # world checked against it. Quick under gui; the full run is gui and stress.
    engine_test(eng_renderer_contract_window_torture_test LIB engine_capi LABEL gui TIMEOUT 600 ARGS quick)
    target_include_directories(eng_renderer_contract_window_torture_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(eng_renderer_contract_window_torture_test PRIVATE ENGINE_WITH_GAME_UI=1)
    set_tests_properties(eng_renderer_contract_window_torture_test PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME eng_renderer_contract_window_torture_full COMMAND eng_renderer_contract_window_torture_test 100000)
    set_tests_properties(eng_renderer_contract_window_torture_full PROPERTIES LABELS "gui;stress" TIMEOUT 3600 SKIP_RETURN_CODE 77)
endif()
# A headless engine's frame through `none` behind the contract (WO-099 slice 11).
engine_test(eng_renderer_none_test LIB engine_capi LABEL unit TIMEOUT 60)
# A headless C API engine abused: assets good and bad (one rewritten while it
# loads), timers, UTF-8 names, a Transform stream, garbage arguments, lives
# ended with work in flight. Quick in the unit lane.
engine_test(capi_headless_torture_test LIB engine_capi engine_runtime TIMEOUT 300 ARGS quick)
target_include_directories(capi_headless_torture_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME capi_headless_torture_full COMMAND capi_headless_torture_test 30 20000)
set_tests_properties(capi_headless_torture_full PROPERTIES LABELS stress TIMEOUT 3600)
target_include_directories(eng_renderer_none_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_executable(eng_window_test eng_window_test.c)
target_link_libraries(eng_window_test PRIVATE engine_capi)
set_target_properties(eng_window_test PROPERTIES LINKER_LANGUAGE CXX
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} C_STANDARD 99 C_STANDARD_REQUIRED ON)
add_test(NAME eng_window_test COMMAND eng_window_test)
set_tests_properties(eng_window_test PROPERTIES LABELS unit TIMEOUT 120 SKIP_RETURN_CODE 77)
# WO-062: bgfx's heap for an empty game, in a real hidden window, against the
# measured figure plus a margin. Skips (77) without a display, like the above.
# WO-102: one set of window-system checks (sizes and scale, clipboard, cursor
# modes, tool windows, positions), held on every OS.
engine_test(platform_parity_test TIMEOUT 60)
set_tests_properties(platform_parity_test PROPERTIES SKIP_RETURN_CODE 77)
engine_test(device_heap_budget_test LIB engine_capi engine_runtime)
set_tests_properties(device_heap_budget_test PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
# BUG-0116: C API calls that crashed are refused (headless).
engine_test(eng_api_misuse_test LIB engine_capi TIMEOUT 120)
# BUG-0117: exit() with the engine alive exits with the code asked for.
add_executable(eng_exit_without_destroy_test eng_exit_without_destroy_test.c)
target_link_libraries(eng_exit_without_destroy_test PRIVATE engine_capi)
set_target_properties(eng_exit_without_destroy_test PROPERTIES LINKER_LANGUAGE CXX
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} C_STANDARD 11 C_STANDARD_REQUIRED ON)
add_test(NAME eng_exit_without_destroy_test COMMAND eng_exit_without_destroy_test)
set_tests_properties(eng_exit_without_destroy_test PROPERTIES LABELS unit TIMEOUT 120)
# WO-073: the world through the C API, from plain C11 with only <eng/engine.h>:
# a kit's component by schema, entities, query columns read and written in
# place, the change stream under WRITE and WRITE_MARKED, stale handles.
add_executable(eng_world_test eng_world_test.c)
target_link_libraries(eng_world_test PRIVATE engine_capi)
set_target_properties(eng_world_test PROPERTIES LINKER_LANGUAGE CXX
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} C_STANDARD 11 C_STANDARD_REQUIRED ON)
add_test(NAME eng_world_test COMMAND eng_world_test)
set_tests_properties(eng_world_test PROPERTIES LABELS unit TIMEOUT 120)
# WO-096 part 1: the engine's own components and entity names, from plain C.
add_executable(eng_components_test eng_components_test.c)
target_link_libraries(eng_components_test PRIVATE engine_capi)
set_target_properties(eng_components_test PROPERTIES LINKER_LANGUAGE CXX
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} C_STANDARD 11 C_STANDARD_REQUIRED ON)
add_test(NAME eng_components_test COMMAND eng_components_test)
set_tests_properties(eng_components_test PROPERTIES LABELS unit TIMEOUT 120)
# Systems and blobs, from plain C as well (WO-073 part 2).
add_executable(eng_systems_test eng_systems_test.c)
target_link_libraries(eng_systems_test PRIVATE engine_capi)
set_target_properties(eng_systems_test PROPERTIES LINKER_LANGUAGE CXX
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} C_STANDARD 11 C_STANDARD_REQUIRED ON)
add_test(NAME eng_systems_test COMMAND eng_systems_test)
set_tests_properties(eng_systems_test PROPERTIES LABELS unit TIMEOUT 120)
# Modules linked into a program, and the combat kit ported to C on them (WO-073
# part 3). The kit is its own library with only include/ on its path, and it
# links nothing: a flecs or engine C++ include in it fails to compile here.
add_library(combat_c STATIC ${CMAKE_SOURCE_DIR}/samples/combat_c/combat.c)
target_include_directories(combat_c PUBLIC ${CMAKE_SOURCE_DIR}/samples/combat_c PRIVATE ${CMAKE_SOURCE_DIR}/include)
set_target_properties(combat_c PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
add_executable(eng_module_test eng_module_test.c)
target_link_libraries(eng_module_test PRIVATE combat_c engine_capi)
set_target_properties(eng_module_test PROPERTIES LINKER_LANGUAGE CXX
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} C_STANDARD 11 C_STANDARD_REQUIRED ON)
add_test(NAME eng_module_test COMMAND eng_module_test)
set_tests_properties(eng_module_test PROPERTIES LABELS unit TIMEOUT 120)
# C modules as shared libraries, loaded from a project's manifest (WO-094).
# Each is built with only include/eng/ (and its own sources) on its path,
# links nothing of the engine's, and exports only engModuleEntry: its eng*
# calls are eng_client.h's stubs, filled from the engine's get_proc.
function(eng_c_module name)
    add_library(${name} MODULE ${ARGN})
    target_include_directories(${name} PRIVATE ${CMAKE_SOURCE_DIR}/include ${CMAKE_SOURCE_DIR}/samples/combat_c)
    target_compile_definitions(${name} PRIVATE ENG_CLIENT)
    set_target_properties(${name} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON PREFIX ""
                          C_VISIBILITY_PRESET hidden LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/c_modules)
endfunction()
eng_c_module(combat_c_module ${CMAKE_SOURCE_DIR}/samples/combat_c/combat.c ${CMAKE_SOURCE_DIR}/samples/combat_c/combat_module.c)
eng_c_module(c_module_counter fixtures/c_module_counter.c)
eng_c_module(c_module_declares fixtures/c_module_declares.c)
engine_test(c_kit_host_test LIB engine_capi)
target_include_directories(c_kit_host_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/samples/combat_c)
target_compile_definitions(c_kit_host_test PRIVATE
    C_KIT_COMBAT="$<TARGET_FILE:combat_c_module>" C_KIT_COUNTER="$<TARGET_FILE:c_module_counter>"
    C_KIT_DECLARES="$<TARGET_FILE:c_module_declares>")
add_dependencies(c_kit_host_test combat_c_module c_module_counter c_module_declares)
# The C++ wrapper over the C world (WO-095): eng.hpp, header-only. Its test and
# its kit are built with no exceptions and no RTTI, as a game may be. The kit
# is a shared library like the C ones, with only include/ on its path: a flecs
# or engine C++ include in eng.hpp fails to compile here.
add_executable(eng_cpp_test eng_cpp_test.cpp)
target_link_libraries(eng_cpp_test PRIVATE engine_capi)
target_compile_options(eng_cpp_test PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-fno-exceptions -fno-rtti -Wall -Wextra>)
set_target_properties(eng_cpp_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME eng_cpp_test COMMAND eng_cpp_test)
set_tests_properties(eng_cpp_test PROPERTIES LABELS unit TIMEOUT 120)
# And in a kit that keeps exceptions (MSVC's default): one thrown by the kit's
# own code inside Query::each must still end the C iteration.
add_executable(eng_cpp_exceptions_test eng_cpp_exceptions_test.cpp)
target_link_libraries(eng_cpp_exceptions_test PRIVATE engine_capi)
target_compile_options(eng_cpp_exceptions_test PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-fexceptions -Wall -Wextra>)
set_target_properties(eng_cpp_exceptions_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME eng_cpp_exceptions_test COMMAND eng_cpp_exceptions_test)
set_tests_properties(eng_cpp_exceptions_test PROPERTIES LABELS unit TIMEOUT 120)
# WO-112: an absent function from two threads, logged once and race-free.
# pthreads, or Win32 threads on Windows (WO-157).
add_executable(eng_client_absent_race_test eng_client_absent_race_test.c)
target_include_directories(eng_client_absent_race_test PRIVATE ${CMAKE_SOURCE_DIR}/include)
find_package(Threads REQUIRED)
target_link_libraries(eng_client_absent_race_test PRIVATE Threads::Threads)
set_target_properties(eng_client_absent_race_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
                      C_STANDARD 99 C_STANDARD_REQUIRED ON)
add_test(NAME eng_client_absent_race_test COMMAND eng_client_absent_race_test)
set_tests_properties(eng_client_absent_race_test PROPERTIES LABELS unit TIMEOUT 60)
add_executable(eng_cpp_lifetime_test eng_cpp_lifetime_test.cpp)
target_link_libraries(eng_cpp_lifetime_test PRIVATE engine_capi)
target_compile_options(eng_cpp_lifetime_test PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-fno-exceptions -fno-rtti -Wall -Wextra>)
set_target_properties(eng_cpp_lifetime_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
add_test(NAME eng_cpp_lifetime_test COMMAND eng_cpp_lifetime_test)
set_tests_properties(eng_cpp_lifetime_test PROPERTIES LABELS unit TIMEOUT 120)
add_executable(eng_client_test eng_client_test.c)
target_include_directories(eng_client_test PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_compile_definitions(eng_client_test PRIVATE ENG_CLIENT)
target_compile_options(eng_client_test PRIVATE $<$<NOT:$<C_COMPILER_ID:MSVC>>:-Wall -Wextra -pedantic>)
set_target_properties(eng_client_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
add_test(NAME eng_client_test COMMAND eng_client_test)
set_tests_properties(eng_client_test PROPERTIES LABELS unit TIMEOUT 60)
add_library(cpp_module_regen MODULE fixtures/cpp_module_regen.cpp)
target_include_directories(cpp_module_regen PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_compile_definitions(cpp_module_regen PRIVATE ENG_CLIENT)
target_compile_options(cpp_module_regen PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-fno-exceptions -fno-rtti -Wall -Wextra>)
set_target_properties(cpp_module_regen PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON PREFIX ""
                      CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/c_modules)
# A C++ kit whose start fails after making a query: its handles must end on a
# world that is gone without touching it (cpp_kit_host_test, under ASan in CI).
add_library(cpp_module_fails MODULE fixtures/cpp_module_fails.cpp)
target_include_directories(cpp_module_fails PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_compile_definitions(cpp_module_fails PRIVATE ENG_CLIENT)
target_compile_options(cpp_module_fails PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-fno-exceptions -fno-rtti -Wall -Wextra>)
set_target_properties(cpp_module_fails PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON PREFIX ""
                      CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/c_modules)
engine_test(cpp_kit_host_test LIB engine_capi)
target_include_directories(cpp_kit_host_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/samples/combat_c)
target_compile_definitions(cpp_kit_host_test PRIVATE
    C_KIT_COMBAT="$<TARGET_FILE:combat_c_module>" CPP_KIT_REGEN="$<TARGET_FILE:cpp_module_regen>"
    CPP_KIT_FAILS="$<TARGET_FILE:cpp_module_fails>")
add_dependencies(cpp_kit_host_test combat_c_module cpp_module_regen cpp_module_fails)
# A kit uses the engine, and keeps data for one world (WO-111 step 6).
add_library(cpp_module_engine MODULE fixtures/cpp_module_engine.cpp)
target_include_directories(cpp_module_engine PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_compile_definitions(cpp_module_engine PRIVATE ENG_CLIENT)
target_compile_options(cpp_module_engine PRIVATE $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-fno-exceptions -fno-rtti -Wall -Wextra>)
set_target_properties(cpp_module_engine PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON PREFIX ""
                      CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/c_modules)
# A program's module stops completely in a world the project's kits still
# hold: its systems go with on_world_stop (review of WO-111).
engine_test(eng_module_shared_world_test LIB engine_capi)
target_include_directories(eng_module_shared_world_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(eng_module_shared_world_test PRIVATE C_KIT_COUNTER="$<TARGET_FILE:c_module_counter>")
add_dependencies(eng_module_shared_world_test c_module_counter)
engine_test(eng_kit_engine_test LIB engine_capi)
target_include_directories(eng_kit_engine_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(eng_kit_engine_test PRIVATE CPP_KIT_ENGINE="$<TARGET_FILE:cpp_module_engine>")
add_dependencies(eng_kit_engine_test cpp_module_engine)
# And what C cannot see: a C API component saved and loaded with scenes (an
# entity field linked again), and classified and hashed by the sim hash.
engine_test(eng_world_scene_test LIB engine_capi)
target_include_directories(eng_world_scene_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# One entity per stable id, and ids a simulation mints the same on a replay (WO-097).
engine_test(stable_id_test LIB engine_capi)
target_include_directories(stable_id_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# The renderer contract's conformance suite (DR-0039, WO-075): a library on the
# C API alone, so a renderer in its own repository runs the same checks; the
# null renderer passes it here.
add_library(renderer_conformance STATIC renderer_conformance/renderer_conformance.cpp)
target_link_libraries(renderer_conformance PUBLIC engine_capi)
target_include_directories(renderer_conformance PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
engine_test(renderer_conformance_test LIB renderer_conformance)
target_include_directories(renderer_conformance_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(renderer_conformance_test PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
# The kit every renderer is built on keeps the contract's promises: no
# exception out of a call, present's retry rule, resize kept on refusal,
# DEVICE_LOST latched (the review of 1d8e52f). No device, no engine.
engine_test(renderer_kit_test)
target_include_directories(renderer_kit_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/include)
# forward-bgfx behind the contract (WO-099): the suite, then what it draws.
# No bgfx device: exit 77, reported as skipped.
engine_test(renderer_conformance_bgfx_test LIB renderer_conformance engine_runtime)
target_include_directories(renderer_conformance_bgfx_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(renderer_conformance_bgfx_test PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
                           ENGINE_WITH_GAME_UI=$<BOOL:${ENGINE_GAME_UI}>)
set_tests_properties(renderer_conformance_bgfx_test PROPERTIES SKIP_RETURN_CODE 77)
# The engine's side of the contract end to end: RendererHost's cooked bytes,
# RendererDriver's frame from the primary camera, forward-bgfx drawing (WO-099).
engine_test(renderer_driver_test LIB engine_capi engine_runtime)
target_include_directories(renderer_driver_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
set_tests_properties(renderer_driver_test PROPERTIES SKIP_RETURN_CODE 77)
if(ENGINE_GAME_UI)
    target_compile_definitions(renderer_driver_test PRIVATE ENGINE_WITH_GAME_UI=1
                               LIBGUI_FONT_PATH="${ENGINE_LIBGUI_FONT}")
endif()
# librhi at its pin, built from source with the engine; its Null backend for
# headless tests (WO-090). Absent when ENGINE_WITH_LIBRHI is off.
if(TARGET rhi::rhi)
    engine_test(librhi_pin_test LIB rhi::rhi)
endif()
# The librhi renderer draws (forward-librhi, WO-090): offscreen, read back,
# and compared with wgpu's triangle where wgpu is built. No GPU device: exit
# 77, reported as skipped.
if(TARGET engine_provider_renderer_forward_librhi)
    engine_test(librhi_renderer_test TIMEOUT 60)
    if(TARGET engine_provider_renderer_forward_wgpu)
        target_link_libraries(librhi_renderer_test PRIVATE engine::wgpu)
        target_compile_definitions(librhi_renderer_test PRIVATE LIBRHI_TEST_WITH_WGPU=1)
    endif()
    # Where the cook stack is built, shaders cooked for librhi by the shader
    # cooker draw in place of the built-in triangle.
    if(TARGET engine_cooking)
        target_link_libraries(librhi_renderer_test PRIVATE engine_cooking)
        target_compile_definitions(librhi_renderer_test PRIVATE LIBRHI_TEST_COOKS=1
            ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    endif()
    if(ENGINE_GAME_UI)   # a game's UI on librhi (WO-153)
        target_compile_definitions(librhi_renderer_test PRIVATE ENGINE_WITH_GAME_UI=1
                                   LIBGUI_FONT_PATH="${ENGINE_LIBGUI_FONT}")
    endif()
    set_tests_properties(librhi_renderer_test PROPERTIES SKIP_RETURN_CODE 77)
    # A game's UI on librhi (WO-153): ui_conformance_scenes.h's cases through
    # the librhi renderer's UI pass, against libgui's CPU reference.
    if(ENGINE_GAME_UI)
        engine_test(librhi_ui_conformance_test TIMEOUT 180)
        target_compile_definitions(librhi_ui_conformance_test PRIVATE LIBGUI_FONT_PATH="${ENGINE_LIBGUI_FONT}")
        set_tests_properties(librhi_ui_conformance_test PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()
# 20 000 unbatched draws on wgpu (WO-146) and librhi (WO-090),
# render_submit_bench's method: numbers when run alone (--renderer), and under
# ctest the check that every one is drawn.
if(TARGET engine_provider_renderer_forward_wgpu OR TARGET engine_provider_renderer_forward_librhi)
    add_executable(forward_submit_bench forward_submit_bench.cpp)
    target_link_libraries(forward_submit_bench PRIVATE engine_runtime)
    set_target_properties(forward_submit_bench PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
    foreach(_r wgpu librhi)
        if(TARGET engine_provider_renderer_forward_${_r})
            string(TOUPPER ${_r} _R)
            target_compile_definitions(forward_submit_bench PRIVATE FORWARD_BENCH_${_R}=1)
            add_test(NAME ${_r}_20k_draws COMMAND forward_submit_bench --renderer ${_r} --check)
            set_tests_properties(${_r}_20k_draws PROPERTIES LABELS unit TIMEOUT 180 SKIP_RETURN_CODE 77)
        endif()
    endforeach()
    if(TARGET engine_provider_renderer_forward_wgpu)
        target_link_libraries(forward_submit_bench PRIVATE engine::wgpu)
    endif()
endif()
# The wgpu renderer draws (forward-wgpu, WO-146): offscreen, read back. No
# GPU adapter: exit 77, reported as skipped.
if(TARGET engine_provider_renderer_forward_wgpu)
    engine_test(wgpu_renderer_test TIMEOUT 60)
    target_link_libraries(wgpu_renderer_test PRIVATE engine::wgpu)
    if(ENGINE_GAME_UI)   # a game's UI on wgpu (WO-148)
        target_compile_definitions(wgpu_renderer_test PRIVATE ENGINE_WITH_GAME_UI=1
                                   LIBGUI_FONT_PATH="${ENGINE_LIBGUI_FONT}")
    endif()
    # Where the cook stack is built, it also draws with shaders/triangle.slang
    # cooked by the shader cooker, and is refused a bgfx one.
    if(TARGET engine_cooking)
        target_link_libraries(wgpu_renderer_test PRIVATE engine_cooking)
        target_compile_definitions(wgpu_renderer_test PRIVATE WGPU_TEST_COOKS=1
            ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    endif()   # wgpuGetVersion
    set_tests_properties(wgpu_renderer_test PROPERTIES SKIP_RETURN_CODE 77)
    # bgfx and wgpu draw the same scenes; the images match within a stated
    # tolerance, counters and GPU time printed side by side (WO-146).
    engine_test(renderer_compare_test TIMEOUT 180)
    target_link_libraries(renderer_compare_test PRIVATE engine::wgpu)
    set_tests_properties(renderer_compare_test PROPERTIES SKIP_RETURN_CODE 77)
    if(TARGET engine_provider_renderer_forward_librhi)   # and librhi's (WO-090)
        target_compile_definitions(renderer_compare_test PRIVATE ENGINE_COMPARE_LIBRHI=1)
    endif()
    if(TARGET engine_cooking)   # a mesh cooked once, loaded from its file by all three (WO-090)
        target_link_libraries(renderer_compare_test PRIVATE engine_cooking)
        target_compile_definitions(renderer_compare_test PRIVATE ENGINE_COMPARE_COOKS=1)
    endif()
    if(ENGINE_GAME_UI)
        target_compile_definitions(renderer_compare_test PRIVATE ENGINE_WITH_GAME_UI=1
                                   LIBGUI_FONT_PATH="${ENGINE_LIBGUI_FONT}")
    endif()
    # A game's UI on wgpu (WO-148): libgui's conformance scenes through the
    # wgpu renderer's UI pass, against libgui's CPU reference.
    if(ENGINE_GAME_UI)
        engine_test(wgpu_ui_conformance_test TIMEOUT 180)
        target_link_libraries(wgpu_ui_conformance_test PRIVATE engine::wgpu)
        target_compile_definitions(wgpu_ui_conformance_test PRIVATE LIBGUI_FONT_PATH="${ENGINE_LIBGUI_FONT}")
        set_tests_properties(wgpu_ui_conformance_test PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()
# Not a test: what a query batch through the C API costs against the same
# query straight on flecs, at 50 000 entities (WO-073's measurement).
# A 50 000-object frame behind the renderer contract (WO-099): numbers, and
# WO-099's budget, the frame IRenderer drew in 4.6 ms (perf lane: run on
# purpose, in build-inst; any build not optimised skips it, 77).
add_executable(eng_renderer_contract_bench eng_renderer_contract_bench.cpp)
target_link_libraries(eng_renderer_contract_bench PRIVATE engine_capi)
target_include_directories(eng_renderer_contract_bench PRIVATE ${CMAKE_SOURCE_DIR}/src)
set_target_properties(eng_renderer_contract_bench PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_test(NAME eng_renderer_contract_budget COMMAND eng_renderer_contract_bench --budget 4.6)
set_tests_properties(eng_renderer_contract_budget PROPERTIES LABELS perf TIMEOUT 300 SKIP_RETURN_CODE 77)
add_executable(eng_query_bench eng_query_bench.cpp)
target_link_libraries(eng_query_bench PRIVATE engine_capi)
target_include_directories(eng_query_bench PRIVATE ${CMAKE_SOURCE_DIR}/src)
set_target_properties(eng_query_bench PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
# Built, never run by ctest: needs a person (fullscreen switches, a declined
# close). `build/eng_window_manual`; WO-070's last box.
add_executable(eng_window_manual eng_window_manual.c)
target_link_libraries(eng_window_manual PRIVATE engine_capi)
set_target_properties(eng_window_manual PROPERTIES LINKER_LANGUAGE CXX
                      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} C_STANDARD 99 C_STANDARD_REQUIRED ON)
# The SHARED library, loaded by a plain C program: a headless engine stepped
# and destroyed. Nothing else loads libeng, and it aborted at the first thread
# exit while every static-linked test passed (memory crossing allocators).
if(TARGET eng)
    add_executable(eng_shared_test eng_shared_test.c)
    target_link_libraries(eng_shared_test PRIVATE eng)
    set_target_properties(eng_shared_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
                          C_STANDARD 99 C_STANDARD_REQUIRED ON)
    add_test(NAME eng_shared_test COMMAND eng_shared_test)
    set_tests_properties(eng_shared_test PROPERTIES LABELS unit TIMEOUT 120)
endif()
# The C examples in docs/START.md: what the page shows is what is built, and the
# program is run.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    set(_guide ${CMAKE_SOURCE_DIR}/docs/START.md)
    set(_guide_out ${CMAKE_CURRENT_BINARY_DIR}/guide)
    add_custom_command(OUTPUT ${_guide_out}/guide_program.c ${_guide_out}/guide_kit.c
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/extract_guide_code.py
                ${_guide} ${_guide_out} program kit
        DEPENDS ${_guide} ${CMAKE_SOURCE_DIR}/scripts/extract_guide_code.py)
    eng_c_module(guide_kit ${_guide_out}/guide_kit.c)
    add_executable(guide_program ${_guide_out}/guide_program.c)
    target_link_libraries(guide_program PRIVATE engine_capi)
    set_target_properties(guide_program PROPERTIES LINKER_LANGUAGE CXX C_STANDARD 99
                          C_STANDARD_REQUIRED ON RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
    add_test(NAME guide_program COMMAND guide_program)
    set_tests_properties(guide_program PROPERTIES LABELS unit TIMEOUT 120)
    # The guide's kit steps, followed as written: its CMake file and commands,
    # its project.json line, the layout engine_build rebuilds from, and a play
    # with no kit error (BUG-0169, BUG-0170). On Windows a .dll, its commands
    # in PowerShell, as the guide says (WO-157).
    if(TARGET engine_project AND TARGET engine_cook AND TARGET engine_player)
        add_test(NAME guide_kit_steps
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/guide_kit_check.py
                         --build $<TARGET_FILE_DIR:engine_player> --work ${CMAKE_CURRENT_BINARY_DIR}/guide_kit_work)
        set_tests_properties(guide_kit_steps PROPERTIES LABELS unit TIMEOUT 300)
    endif()
endif()
add_library(eng_header_check OBJECT eng_header_check.c)
target_include_directories(eng_header_check PRIVATE ${CMAKE_SOURCE_DIR}/include)
set_target_properties(eng_header_check PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
    target_compile_options(eng_header_check PRIVATE /W4 /WX)
else()
    target_compile_options(eng_header_check PRIVATE -Wall -Wextra -Wpedantic -Werror -Wpadded)
endif()
# eng_exports is registered below, after Python is found.
engine_test(event_test)
engine_test(input_test)
engine_test(script_host_test)
engine_test(jobs_test LIB engine_core)
# BUG-0119: exit() with the pool up, one process per way of calling it.
engine_test(jobs_exit_test LIB engine_core ARGS main TIMEOUT 60)
foreach(_mode thread worker io_thread io_job io_main main_in_for main_in_job)
    add_test(NAME jobs_exit_${_mode} COMMAND jobs_exit_test ${_mode})
    set_tests_properties(jobs_exit_${_mode} PROPERTIES LABELS unit TIMEOUT 60)
endforeach()
# Starting, stopping, and the main-thread channel around them, one process per
# case: the failures are crashes, hangs and std::terminate (BUG-0204..0215).
# engine_runtime for engineJobsOnMain, the C API's way onto the main thread.
engine_test(jobs_lifecycle_test ARGS submit_vs_shutdown TIMEOUT 120)
set_tests_properties(jobs_lifecycle_test PROPERTIES TIMEOUT 120)
foreach(_mode shutdown_in_job shutdown_in_io shutdown_off_main onmain_foreign_stopped
              pump_foreign_stopped onmain_after_shutdown clear_deadlock scratch_inline
              arena_warn_race pump_reentrant pump_throw init_fail stats_reset
              foreign_steal_shutdown foreign_pfor_shutdown foreign_inline_shutdown io_race_shutdown reposter_rounds
              alloc_fail pfor_chunk_overflow foreign_chain_shutdown io_chain_shutdown pump_inside_job
              foreign_small_pfor_shutdown foreign_full_pfor_shutdown foreign_oom_run_shutdown
              io_inline_shutdown)
    add_test(NAME jobs_lifecycle_${_mode} COMMAND jobs_lifecycle_test ${_mode})
    set_tests_properties(jobs_lifecycle_${_mode} PROPERTIES LABELS unit TIMEOUT 120)
endforeach()
# A run() that throws ends the process with or without a pool: the pass
# condition is the engine's message followed by the test's terminate handler.
add_test(NAME jobs_lifecycle_io_throw_inline COMMAND jobs_lifecycle_test io_throw_inline)
set_tests_properties(jobs_lifecycle_io_throw_inline PROPERTIES LABELS unit TIMEOUT 60
    PASS_REGULAR_EXPRESSION "a runIo\\(\\) job threw: io boom[^\n]*\n(.*\n)?std::terminate reached")
add_test(NAME jobs_lifecycle_throw_inline COMMAND jobs_lifecycle_test throw_inline)
set_tests_properties(jobs_lifecycle_throw_inline PROPERTIES LABELS unit TIMEOUT 60
    PASS_REGULAR_EXPRESSION "a run\\(\\) job threw: boom[^\n]*\n(.*\n)?std::terminate reached")
# The bgfx renderer's pixels against committed images, read back through the
# contract's capture shape (WO-098). No GPU: exit 77, reported as skipped. The
# two breaks must FAIL the comparison and leave the got/diff images behind.
engine_test(render_golden_test LIB engine_capi engine_runtime TIMEOUT 120)
target_compile_definitions(render_golden_test PRIVATE GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden/render")
set_tests_properties(render_golden_test PROPERTIES SKIP_RETURN_CODE 77)
# The same goldens, drawn by forward-bgfx behind the contract (WO-099).
add_test(NAME render_golden_contract COMMAND render_golden_test --contract)
set_tests_properties(render_golden_contract PROPERTIES LABELS unit TIMEOUT 120 SKIP_RETURN_CODE 77)
foreach(_break tonemap light)
    add_test(NAME render_golden_break_${_break} COMMAND render_golden_test --break ${_break})
    set_tests_properties(render_golden_break_${_break} PROPERTIES LABELS unit TIMEOUT 120 SKIP_RETURN_CODE 77)
endforeach()
# Random use of every jobs:: entry point from engine and foreign threads, checked
# exactly (every body once, waits honest, scratch intact). 60 seeds in the unit
# lane; the stress lane runs 1500. Written against jobs.h only, so it gates
# either backend.
engine_test(jobs_fuzz_test LIB engine_core TIMEOUT 300)
add_test(NAME jobs_fuzz_long COMMAND jobs_fuzz_test 1500 1000)
set_tests_properties(jobs_fuzz_long PROPERTIES LABELS stress TIMEOUT 1800)
# The job system's edges, one case each (huge ranges, a queue flood, a deep job
# tree, nesting, oversubscription, foreign-thread churn, init/shutdown churn,
# wake latency, memory over 10M jobs, priority under contention, exceptions).
# Quick in the unit lane; full in the stress lane.
engine_test(jobs_torture_test LIB engine_core TIMEOUT 300 ARGS quick)
add_test(NAME jobs_torture_full COMMAND jobs_torture_test)
set_tests_properties(jobs_torture_full PROPERTIES LABELS stress TIMEOUT 1800)
# Measurements, not a test: built everywhere so it cannot rot, run by hand from an
# optimised tree (the file says how). Not registered with ctest.
add_executable(jobs_bench jobs_bench.cpp)
target_link_libraries(jobs_bench PRIVATE engine_core)
set_target_properties(jobs_bench PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
# Thread scheduling classes. Every engine::qos call site is fire-and-forget, so
# a deleted or never-fired hook produces a build that is merely slower on a
# machine we do not own — the profile of a call site that quietly stops running.
# Asserts the pool's workers land on Initiated, that the calling thread is NOT
# demoted with them, and that an external (kit/provider) thread keeps the class
# its owner chose. Strong readback exists only on Apple; the test gates on
# engine::qos::classIsObservable() rather than a platform macro, so a platform
# that later gains a real getter strengthens it without an edit.
engine_test(thread_qos_test)
# Every engine::os function on the OS that runs it (WO-021, audit rule OS-02).
add_library(os_library_fixture MODULE fixtures/os_library_fixture.cpp)
set_target_properties(os_library_fixture PROPERTIES PREFIX ""
                      LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/c_modules)
engine_test(os_contract_test LIB engine_core)
target_compile_definitions(os_contract_test PRIVATE
    OS_LIBRARY_FIXTURE="$<TARGET_FILE:os_library_fixture>")
add_dependencies(os_contract_test os_library_fixture)
# The upload seam's BEHAVIOUR, which neither the grep nor the include probe can
# see. Two contracts: headless produces no handles and never crashes, and the
# texture format is checked BEFORE staging — because createTexture2D's refusal
# strands the payload for the life of the process (bgfx frees a Memory only when
# a command consumes it), and a mis-targeted build takes that path for every
# texture in the scene. The contract sentence in gpu.h claimed the opposite
# until review caught it.
engine_test(gpu_seam_test)
# libgui's bgfx renderer (src/render/ui) agrees with the linked libgui: ABI,
# render contract, vertex layout; its shader blobs load (WO-104).
if(TARGET engine_libgui_bgfx)
    engine_test(libgui_bgfx_render_test)
    target_link_libraries(libgui_bgfx_render_test PRIVATE engine_libgui_bgfx)
    target_include_directories(libgui_bgfx_render_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(libgui_bgfx_render_test PRIVATE LIBGUI_FONT_PATH="${ENGINE_LIBGUI_FONT}")
    # The same renderer on this machine's GPU against libgui's CPU reference,
    # scene by scene. `local`: CI runners have no GPU.
    engine_test(libgui_bgfx_conformance_test LABEL local TIMEOUT 120)
    target_link_libraries(libgui_bgfx_conformance_test PRIVATE engine_libgui_bgfx)
    target_include_directories(libgui_bgfx_conformance_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(libgui_bgfx_conformance_test PRIVATE LIBGUI_FONT_PATH="${ENGINE_LIBGUI_FONT}")
endif()
# A game's UI (WO-067, docs/contracts/game-ui.md): the sample HUD on the
# runtime's GameUi by keyboard, mouse and gamepad navigation, with no window;
# then through the C API, headless (no UI, by name) and in a hidden window
# with the real renderer drawing it (skips without a display).
if(ENGINE_GAME_UI)
    # A panel on a surface in the scene, in pixels (offscreen; skips with no GPU).
    engine_test(ui_panel_render_test TIMEOUT 120)
    target_include_directories(ui_panel_render_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(ui_panel_render_test PRIVATE engine::libgui)
    target_compile_definitions(ui_panel_render_test PRIVATE LIBGUI_FONT_PATH="${ENGINE_LIBGUI_FONT}")
    set_tests_properties(ui_panel_render_test PROPERTIES SKIP_RETURN_CODE 77)
    # The game's screen UI on the editor's Game View, read back (no GPU: 77).
    engine_test(game_view_ui_test TIMEOUT 120)
    target_include_directories(game_view_ui_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(game_view_ui_test PRIVATE engine::libgui)
    target_compile_definitions(game_view_ui_test PRIVATE LIBGUI_FONT_PATH="${ENGINE_LIBGUI_FONT}")
    set_tests_properties(game_view_ui_test PROPERTIES SKIP_RETURN_CODE 77)
    engine_test(game_ui_test)
    target_sources(game_ui_test PRIVATE ${CMAKE_SOURCE_DIR}/samples/hud_game/hud.c)
    target_include_directories(game_ui_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(game_ui_test PRIVATE LIBGUI_FONT_PATH="${ENGINE_LIBGUI_FONT}")
    add_executable(eng_ui_test eng_ui_test.c ${CMAKE_SOURCE_DIR}/samples/hud_game/hud.c)
    target_link_libraries(eng_ui_test PRIVATE engine_capi engine::libgui)
    set_target_properties(eng_ui_test PROPERTIES LINKER_LANGUAGE CXX
                          RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} C_STANDARD 99 C_STANDARD_REQUIRED ON)
    add_test(NAME eng_ui_test COMMAND eng_ui_test)
    set_tests_properties(eng_ui_test PROPERTIES LABELS unit TIMEOUT 120 SKIP_RETURN_CODE 77)
endif()
# The editor end to end — open, Play, Stop, a detached Scene View, quit
# (WO-102; scripts/editor_smoke.py). Needs a display and
# a GPU, so it is `gui`, not `unit`: CI runners do not reliably have either.
# Run it locally with `ctest -L gui`.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(TARGET editor AND TARGET engine_project AND Python3_EXECUTABLE)
    set(_smoke_part "")
    if(ENGINE_GAME_UI)   # a kit's editor part too (WO-137): editor_part_fixture, defined below
        set(_smoke_part $<TARGET_FILE:editor_part_fixture> $<TARGET_FILE:c_module_declares>)
    endif()
    add_test(NAME editor_smoke
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/editor_smoke.py
                     $<TARGET_FILE:editor> $<TARGET_FILE:engine_project> ${_smoke_part})
    set_tests_properties(editor_smoke PROPERTIES LABELS gui TIMEOUT 300 SKIP_RETURN_CODE 77)
endif()
# The null renderer's BEHAVIOUR. Its completeness is already the compiler's job —
# IRenderer is pure virtual, so a new method is a build failure until
# NullRenderer implements it. What a compiler cannot see is the three queries
# whose null answer must still be MEANINGFUL, and the regression this whole
# change exists for: a kit submitting draws on a server must be accepted and
# discarded, never accumulated (the ~480 KB/s leak, issues.md 2026-08-10).
engine_test(null_renderer_test)
# Texture ownership. AssetService::unloadTexture was `return
# m_textures.removeTexture(h);` — a direct registry removal for a resource that
# m_texCache refcounts and dedups by path, so the FIRST unload destroyed a
# texture other materials were still drawing, and TextureRegistry recycles slots
# with no generation counter. Authors a real .ctex and drives the real load path.
engine_test(texture_ownership_test)
# BUG-0052, the same defect one resource type over and found by asking whether
# it was. `unloadMesh` ended in an unconditional `m_meshes.removeMesh(h)` for a
# resource m_loadedMeshes dedups by path, so the first unload destroyed a mesh
# other callers held — and AssetRegistry recycles slots with no generation
# counter either. Also pins that the LAST unload gives the material's texture
# references back, which is what lets the texture budget reclaim anything on the
# normal path.
engine_test(mesh_ownership_test)

# ── The determinism gate — NON-GATING BY DESIGN ─────────────────────────────
# Label `determinism`, deliberately NOT `unit`: this test is an instrument and
# it is EXPECTED to report divergences on day one. A gate that fails cannot
# gate, and a red gating test is how a suite stops being trusted.
#
# Its output distinguishes EXPECTED divergence (a cause this tree already knows
# about, named in the test's kKnown table) from UNEXPECTED — only the latter
# exits non-zero. A known divergence that STOPS firing is also reported, so a
# fix is noticed rather than quietly turning the entry into a lie.
#
# PROMOTION: as each tier's causes are closed, remove its kKnown entry and move
# it into the gating `unit` lane. Same discipline as ci.yml's experimental
# matrix — "flip it the moment it first goes green, so it can't regress".
#
# It links engine_runtime and boots a REAL headless EngineRuntime per run,
# adding plugins one tier at a time (Jolt, Lua) so a divergence is attributed to
# a subsystem instead of reported as "the world differs".
# Stage 1 of the command architecture: the record of what the simulation was
# TOLD to do each tick, separate from the state it produced. The property it
# exists for is that EXECUTION ORDER IS A FUNCTION OF THE COMMANDS, not of
# submission order — which is what last-writer-wins lacked.
engine_test(sim_command_test LIB engine_core)
engine_test(move_composition_test LIB engine_core)

engine_test(determinism_gate_test LIB engine_capi engine_runtime LABEL determinism TIMEOUT 900)

# ── ...and the half of it that already holds, GATING ────────────────────────
# Same binary, --gating: it runs only the (tier, comparison) pairs with no known
# divergence and fails on any divergence in them. As of 2026-09-08 that is the
# static, spinner and scripting tiers on both comparisons — the render-rate
# coupling the gate found in Spinner and the animator is fixed, so those tiers
# must not regress.
#
# Promotion is automatic: delete a kKnown entry in the test because you fixed
# its cause, and that pair joins this lane on the next build. No second list.
add_test(NAME determinism_gate_gating COMMAND determinism_gate_test --gating)
# ── PROMOTED to the gating `unit` lane, 2026-09-08 ──────────────────────────
# All ten tier/comparison pairs pass and a mutation of any of the three fixes
# the gate found — Spinner and the animator at frame rate (BUG-0053), collision
# events in thread-race order (BUG-0054) — turns it red.
#
# It was held in `determinism` for a while, and not for a determinism reason:
# the process aborted under `ctest -j4` about one run in four, then one in ten,
# then one in fourteen, as BUG-0055 (Jolt jobs re-entering on a stealing pool)
# and BUG-0056 (a job control block registered while it still read as complete)
# were found underneath it and closed. A test that aborts under load cannot gate
# anything. Thirty consecutive runs at the load that reproduced those, and six
# consecutive full suites, are what earned the promotion.
#
# The FULL run stays in the non-gating `determinism` lane above: it reports
# every tier including any future kKnown divergence, while this one fails on any
# divergence in a pair that is supposed to hold.
set_tests_properties(determinism_gate_gating PROPERTIES LABELS unit TIMEOUT 900)   # TSan on CI: 220 s before the job-worker pairs (WO-143)
# Hermetic: builds skeletons/clips through ozz's offline builders, so it needs
# no Assimp and no asset files (unlike anim_pose_test/clip_binding_test).
engine_test(animator_system_test)
# Pins the ozz no-asserts patch (BUG-0045): every truncation of a skeleton and a
# clip archive, re-signed so the v6 digest matches, is refused, never aborted on.
# Needs a build with asserts (no NDEBUG) to mean anything; the default build is.
engine_test(cooked_skin_truncation_test)
# GpuResourceCache is payload-agnostic, so its dedup/refcount/LRU/budget logic
# tests with a fake handle and no GPU — src/render has no render harness yet.
engine_test(gpu_cache_test)
# Render diagnostics: churn/budget/census logic is deliberately GPU-free so the
# least-verified subsystem finally has a test that can fail.
engine_test(render_diag_test)
# Render machinery: culling, sort keys, visibility and light packing are pure
# functions over PODs by design, so the two things that fail SILENTLY in a
# renderer — geometry popping at the frustum edge, batching quietly collapsing
# — finally have assertions. Links without bgfx or Mesh.
engine_test(render_world_test)
# The three registries every drawn thing lives in. Their handles are bare slot
# indices over a free list with no generation counter, which has already produced
# one real bug (the material name cache in fd08408) — so the aliasing contract is
# asserted rather than assumed. bgfx Noop: Texture/Mesh own real bgfx handles.
engine_test(render_registry_test)
# Built as a release is (NDEBUG): the sort key's id limits must be refused by
# the registries, not by an assert a release build compiles out (WO-115).
if(TARGET render_registry_test)
    target_compile_definitions(render_registry_test PRIVATE NDEBUG)
endif()
# Bone palettes moved out of the SkinnedMesh component into a slot pool, which
# turns a component field into an ALLOCATION — so the two ways an allocator fails
# are asserted: a slot never returned (8 KB a time, invisible for a thousand
# spawns) and a slot returned twice (two skeletons writing one palette, which
# presents as an animation bug somewhere else entirely). It also pins the flecs
# behaviour the whole fix depends on — that on_remove fires during WORLD TEARDOWN
# — including the negative case, a hookless world that leaks every slot.
engine_test(skin_palette_test)
# WO-053: a skinned range's bones, gathered from the palette through its bone
# map (render/pipeline/skin_gather.h). Pure: map order, the no-map pass-through,
# and never a read outside the palette or the draw's 128.
engine_test(skin_gather_test)
# SUBMISSION — the last uncovered part of src/render, and the part that changes
# every week. Possible only because SubmitStats counts on our side of the API:
# bgfx's Noop backend never sets numDraw, so draw counts cannot be read back from
# bgfx headlessly. Builds a RenderView by hand (no ECS, no Renderer, no window)
# and asserts the submission DECISIONS — cull wiring, batch runs, instanced runs,
# the uniform-buffer draw ceiling, the one-palette-per-skinned-item invariant,
# and the shadow pass's separate light-space cull. It cannot check pixels.
engine_test(render_pipeline_test)
# Reads shaders/bgfx/skin.slang and the skinned programs: their bone palette's
# size is a literal, and must equal core/bone_limit.h's kMaxDrawBones (WO-040,
# WO-053). Embeds the built-in standard program, so it needs those built.
target_compile_definitions(render_pipeline_test PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(render_pipeline_test PRIVATE ${CMAKE_BINARY_DIR}/shaders)
add_dependencies(render_pipeline_test engine_bgfx_shaders)
# The two-query extraction partition (parentless / parented). Its only failure mode
# is silent — an entity in neither half vanishes from the frame, one in both is
# drawn twice — so the partition is asserted rather than trusted to flecs' with/
# without semantics. Also the only coverage of the SNAPSHOT extraction path, since
# HeadlessPlatform skips bgfx and the editor's Play mode has no other test.
engine_test(extract_partition_test)
# What a rotation means (BUG-0255): a right-handed Hamilton quaternion, the
# one Jolt and glTF use, and the matrix the renderer draws with turns a vector
# the same way. The renderer drew every rotation mirrored from physics.
engine_test(rotation_convention_test)
# The PrevTransform interpolation snapshot's contract. Rebuilt for speed (12.7 ms
# -> 0.6 ms per step at 50 k objects, issues.md H.0) into an in-place overwrite pass
# plus a structural-add pass, and its failure modes are all invisible to timing and
# to the submit counters: a newcomer that never gets one stutters forever, a
# post-step value makes the lerp interpolate from the wrong end, and a camera that
# acquires one makes look direction lag.
engine_test(prev_snapshot_test)
# The runtime's own paths abused: staging on a counting device (random loads,
# drains, unloads, services dropped in flight) and PrevTransform under random
# writes across in-place and snapshot Plays. Quick in the unit lane.
engine_test(runtime_headless_torture_test TIMEOUT 300 ARGS quick)
add_test(NAME runtime_headless_torture_full COMMAND runtime_headless_torture_test 120 20 600)
set_tests_properties(runtime_headless_torture_full PROPERTIES LABELS stress TIMEOUT 3600)
# Shader cooking: manifest validation, bgfx uniform-table reflection, interface
# verification and the .cshader container — all pure functions over bytes, so
# none of it needs shaderc or a GPU. The subprocess path is covered by actually
# cooking shaders/standard.shader, not here.
engine_test(shader_cooker_test LIB engine_cooking)
# Materials as data: every parameter name checked against the shader's declared
# interface, and uniform blocks proven COMPLETE (an unset parameter must read
# its default, not the previous draw's register).
engine_test(material_cooker_test LIB engine_cooking)
# The half of LOD that was missing: R20 measured selection at zero benefit
# because nothing could produce a cheaper mesh. This asserts levels ARE cheaper.
engine_test(decimate_test LIB engine_cooking)
# Which cooked shader variant this machine wants. Guards two silent failures: a
# package cooked for the wrong backend (no program -> nothing renders) and a
# feature mask with no cooked variant (the nearest variant is confidently wrong).
engine_test(shader_select_test)
# The packaging path. It once shipped a game with every mesh present and every
# surface untextured, from an ordinary clean-rebuild-against-a-warm-DDC, and
# nothing caught it because the logic lived inline in engine_build's main flow.
engine_test(package_closure_test LIB engine_cooking)
# The build pipeline (WO-127..129): each platform's rules in data, refused by
# name; the min OS read back from what was built; packs and the mount every
# runtime read goes through; where a package's parts go.
set(_platforms ${CMAKE_SOURCE_DIR}/src/tools/packaging/platforms)
engine_test(platform_profile_test LIB engine_cooking ARGS ${_platforms})
engine_test(build_layout_test LIB engine_cooking ARGS ${_platforms})
engine_test(binary_inspect_test LIB engine_cooking)
engine_test(pack_test LIB engine_cooking)
engine_test(content_mount_test LIB engine_cooking)
# The editor's Build window runs engine_build as a child (WO-131): its model,
# through a stub tool (the test itself).
engine_test(editor_build_window_test LIB engine_core)
target_include_directories(editor_build_window_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/include)

# ── Rust FFI seam ────────────────────────────────────────────────────────────
# Only when the Rust module is actually built. Links engine_net directly rather
# than through engine_runtime: this test is about the BOUNDARY, so it should
# fail if the staticlib is broken, not be masked by whatever else pulls it in.
if(TARGET engine_net)
    add_executable(rust_ffi_test rust_ffi_test.cpp)
    target_link_libraries(rust_ffi_test PRIVATE engine_net)
    set_target_properties(rust_ffi_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
    add_test(NAME rust_ffi_test COMMAND rust_ffi_test)
    set_tests_properties(rust_ffi_test PROPERTIES LABELS unit TIMEOUT 60)
endif()
engine_test(input_config_test)
engine_test(asset_ready_test)
engine_test(material_name_test)   # by-name addressing + the slot-reuse alias
# Phase 5 step 4: Material has ONE representation. Pins the synthesized standard
# form against shaders/standard.shader's declared interface, and that the typed
# accessors are a window onto the blocks rather than a second copy — which is the
# property that stops an inspector slider editing something the renderer ignores.
engine_test(material_form_test LIB engine_core)
engine_test(sim_world_test)
# Stage 3a: the three defects a Transform-permission model could not reach —
# a kinematic body that could not be moved, a character whose collision shape
# never rotated, and the gameplay pose write that is silently discarded.
engine_test(physics_authority_test)
# Stage 3b: the authority backstop. BOTH halves — a staged violation is
# reported with its field and phase, and correct code is silent.
engine_test(transform_authority_test)
set_tests_properties(transform_authority_test PROPERTIES SKIP_RETURN_CODE 77)   # compiled out of release
# Stage 4: the presentation split. A camera's aim is latched at render rate and
# must NOT reach the world hash — BUG-0053's class, one component over.
engine_test(camera_look_test)
# Stage 5: the intent layer. Its headline property needs a real engine driven
# at two frame cadences, so this is not a pure-unit test.
engine_test(sim_intent_test LIB engine_capi)
target_include_directories(sim_intent_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# WO-043: a fixed step's input window comes from the frame's pump time, not a
# clock read inside the step; a catch-up frame shares its input across steps.
engine_test(sim_clock_test)
# WO-048: contacts reach scripts (onCollisionEnter/Exit), and publishing them
# makes no archetype change per tick.
engine_test(collision_events_test LIB engine_capi)
target_include_directories(collision_events_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
engine_test(script_time_limit_test LIB engine_capi)
target_include_directories(script_time_limit_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# What scripts share is read-only, and they open files inside the project only,
# never a device or a pipe (WO-108).
engine_test(script_sandbox_test LIB engine_capi)
target_include_directories(script_sandbox_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# Scripts against physics and the hierarchy: a raycast's length is finite, and
# a script's cycle check sees a parent set outside the scripts between two of
# their scopes in one tick (BUG-0167, BUG-0168).
engine_test(script_physics_scope_test LIB engine_capi)
target_include_directories(script_physics_scope_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# The physics verbs executed from the command record, in a fixed phase order,
# and the script surface submitting them rather than calling the backend.
engine_test(sim_command_exec_test)
# Snapshot Play with a skinned entity: the animator's release hook must be on
# the play world BEFORE the snapshot loads into it, or flecs aborts.
engine_test(snapshot_skinned_test)
# Replay R1: record a take, replay it with no device, identical per-tick
# command digests and world hashes — the test the command architecture has
# named since its first stage.
engine_test(sim_replay_test LIB engine_capi engine_runtime)
# The same take on every platform (WO-143 L3): tests/fixtures/platform.take.
engine_test(platform_take_test LIB engine_capi engine_runtime)
target_compile_definitions(platform_take_test PRIVATE
    PLATFORM_TAKE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/platform.take")
engine_test(keymap_test)
engine_test(nav_test)
# The PRIMITIVE tier of the engine API table (jobs / memory / drawSubmit) — the
# layer that lets a developer build their own system instead of adopting ours.
# The compatibility promise itself: a kit built for v1 must bind on a v5 host.
# Guards the frozen group OFFSETS (sizes are static_asserted in the header) and
# the ">=" gating that replaced the "==" which rejected every older module.
engine_test(api_abi_compat_test)
engine_test(api_primitives_test)

# ── The editor UI seam, crossed by something that is not ImGui ──────────────
# EngineApiUiV1 is frozen and had exactly ONE backend (imgui_bgfx.cpp:264),
# which is how IRenderPipeline decayed into decoration. A planned Rust/egui
# editor depends on the frozen group NOT being ImGui-shaped; this proves it by
# registering a second backend rather than by reading the header.
engine_test(ui_backend_test)
engine_test(providers_test)
engine_test(provider_resolve_test LIB engine_core)
# The graphics backend order and the device check, with a fake device (WO-089).
engine_test(device_select_test LIB engine_core)
target_compile_definitions(device_select_test PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
# Physics draws debug shapes through the engine's collector, whichever renderer
# runs (WO-087).
engine_test(provider_debug_draw_test)
# The asset loads' own thread stops before the content mount is let go; a stop
# never misses its wake-up (TSan found the first, 2026-12-22).
engine_test(asset_worker_shutdown_test LIB engine_runtime)
# Importer-dependent tests — dev posture only (the shipping build compiles
# the source-import stack out; these have nothing to exercise there).
if(ENGINE_WITH_SOURCE_IMPORTERS)
    engine_test(async_loader_test LIB engine_runtime engine_cooking)
    engine_test(cooker_test LIB engine_runtime engine_cooking)
    # WO-011: the ONE cook back end, ImportedScene -> cooked mesh, through
    # ImportedScene values only (no file parsed). Reads the cooked bytes back:
    # layout, baking (incl. mirrored instances), tangents, materials, sibling
    # textures, skeleton, clips (sampled), rigid meshes, refusals, determinism.
    engine_test(mesh_backend_test LIB engine_runtime engine_cooking)
    # WO-012: the cgltf front end against the import-frontend contract suite,
    # each case WRITTEN as a real .gltf from its expected scene; plus its dropped
    # list and the old cook path's silent losses it fixes.
    engine_test(frontend_cgltf_test LIB engine_runtime engine_cooking)
    # WO-013: does a cooked mesh find its EXTERNAL texture? Real MeshCooker, real
    # AssetService, bgfx Noop. Written first: it was red on the old Assimp static
    # path (a bare basename the runtime cannot resolve) and is the proof the
    # import pipeline fixes it.
    engine_test(cooked_texture_resolution_test LIB engine_runtime engine_cooking)
    # WO-013: the Assimp front end against the import-frontend contract suite,
    # every case (skinned and centimetre/Z-up included) WRITTEN as a real COLLADA
    # file from its expected scene.
    engine_test(frontend_assimp_test LIB engine_runtime engine_cooking)
    # Its per-vertex weights, with Assimp's own structs: NaN and infinity dropped.
    engine_test(assimp_weights_test LIB engine_runtime engine_cooking)
    # What each front end makes of a file, as hashes (WO-101): run before and
    # after a third-party update and diff. Not a test: a tool.
    add_executable(import_digest import_digest.cpp)
    target_link_libraries(import_digest PRIVATE engine_runtime engine_cooking)
    set_target_properties(import_digest PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
    # WO-036: a skinned, animated glTF from a REAL exporter (Khronos CesiumMan),
    # the one glTF the tests did not write. Read, checked against the spec's own
    # skinning and posing computed with cgltf's helpers, and cooked.
    engine_test(real_gltf_test LIB engine_runtime engine_cooking)
    # WO-016: an animation-only source cooks to a skeleton-independent clip in
    # the normal pipeline; the editor binds it through the registry, and a
    # shipped build (no registry, no source reader) through its packaged name.
    engine_test(clip_cook_test LIB engine_runtime engine_cooking)
    target_compile_definitions(real_gltf_test PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    # WO-053: a generated 300-bone rig from a .gltf file through the cgltf front
    # end, the contract suite's comparison, the real cooker (split into draws of
    # 128) and the renderer's gather, checked against the glTF spec's skinning.
    engine_test(skinned_rig_test LIB engine_runtime engine_cooking)
    # Cook infrastructure (scheduler / DDC / manifest / scanner) — needs only
    # the GPU-free core, no game assets.
    engine_test(cook_infra_test LIB engine_core)
    engine_test(asset_identity_test LIB engine_core)   # WO-144: identity in committed sidecars
    # The engine's own assets each carry a committed sidecar: no scan writes
    # theirs (they sit outside every project), so a new one without is caught.
    add_test(NAME engine_asset_sidecars COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/asset_sidecars.py --check)
    set_tests_properties(engine_asset_sidecars PROPERTIES LABELS unit TIMEOUT 60)
    # WO-144's proof: the Last Rotor cloned into two folders with no cache
    # cooks to the same uuids (its sidecars') and the same scene bytes.
    if(TARGET engine_cook)
        add_test(NAME asset_clone_proof
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/clone_proof.py $<TARGET_FILE:engine_cook>)
        set_tests_properties(asset_clone_proof PROPERTIES LABELS unit TIMEOUT 600)
    endif()
    # ENGINE_COOK_DETERMINISM_CHECK: cook twice, compare, fail on a difference.
    # A non-deterministic cooker makes the content-addressed cache serve bytes
    # recooking would not reproduce — and it travels to everyone pulling from the
    # shared DDC. We shipped one (the decimator's (int32_t)floor(NaN), INT_MIN on
    # x86-64 and 0 on arm64) and found it by reading. This proves the check CATCHES
    # each way a cooker can drift, because one that only ever passes is
    # indistinguishable from one that does nothing. Needs the internal dispatch
    # header — the choke point both pipelines share.
    engine_test(cook_determinism_test LIB engine_core)
    target_include_directories(cook_determinism_test PRIVATE
        ${CMAKE_SOURCE_DIR}/modules/assetlib/src)
    # The same binary with the flag OFF: a check that fires when disabled would
    # double every cook, and the flag would be turned off and stay off.
    add_test(NAME cook_determinism_test_off
             COMMAND cook_determinism_test --off)
    set_tests_properties(cook_determinism_test_off
                         PROPERTIES LABELS unit TIMEOUT 120)
    # Block geometry for non-4x4 (ASTC) formats, the cook TARGET in the DDC key,
    # and the EAC encoder bimg does not provide. Links bimg for its ETC2A
    # DECODER: the alpha encoder is validated against an implementation nobody
    # here wrote, which is the only reason to believe the bit layout.
    engine_test(texture_format_test LIB engine_cooking)
    target_link_libraries(texture_format_test PRIVATE bimg)
    target_include_directories(texture_format_test PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/bimg/include)

    # Result-file framing, DDC budget/LRU eviction, registry schema versioning
    engine_test(cook_hardening_test LIB engine_core)
    # BUG-0118: project.json, .scene and assets/ made hostile.
    engine_test(data_bad_input_test LIB engine_runtime)

    # ── The no-editor path ──────────────────────────────────────────────────
    # Every tool is a CLI and every source format is text, so a complete game can
    # be built with the SDK and a text editor. Nothing verified that, and this
    # repo has shipped "a feature nothing exercises is a comment" twice already
    # (ENGINE_AUDIO_FROZEN's never-compiled asserts; kit_lifecycle_test never
    # once run in CI).
    #
    # Scaffolds a project with engine_project, replaces its scene with one
    # written BY HAND, cooks it with engine_cook, and requires the hand-written
    # values to survive into the binary the runtime loads. The drift it catches
    # is specific: the editor WRITES .scene files and the cooker READS them, and
    # every .scene in this tree came out of the editor — so a cooker that starts
    # depending on an editor-only field breaks hand authoring and nothing notices.
    #
    # The other half — that all of this still works with no editor binary in the
    # tree at all — is the `sdk-only-game` CI job, which configures
    # ENGINE_BUILD_EDITOR=OFF and asserts the editor is absent.
    engine_test(sdk_only_game_test TIMEOUT 300)
    if(TARGET engine_project AND TARGET engine_cook)
        set_tests_properties(sdk_only_game_test PROPERTIES ENVIRONMENT
            "ENGINE_PROJECT_TOOL=$<TARGET_FILE:engine_project>;ENGINE_COOK_TOOL=$<TARGET_FILE:engine_cook>;ENGINE_REQUIRE_SDK_ONLY_TEST=1")
        add_dependencies(sdk_only_game_test engine_project engine_cook)
        # The cook spawns engine_cook_worker per asset, so the worker must exist
        # before the test runs or every cook falls back and the lane proves less
        # than it claims.
        if(TARGET engine_cook_worker)
            add_dependencies(sdk_only_game_test engine_cook_worker)
        endif()
    endif()

    # ── The Add-on protocol's own rules ─────────────────────────────────────
    # The writer's structural guarantees (verdict ordering, sanitising, the
    # record/recordExact split) plus engine_build's exit-code and manifest
    # contract. NOT engine_build's packaging — package_closure_test covers that,
    # and a real package configures and builds the whole engine tree.
    engine_test(addon_protocol_test LIB engine_core)
    if(TARGET engine_build)
        # ENGINE_REQUIRE_ADDON_TOOL_TESTS makes a missing binary a FAILURE rather
        # than a skip: under ctest the tool is known to exist, so "it wasn't
        # there" is a finding. Without it a lane that had quietly stopped
        # exercising the tool would print `ok` exactly like one that ran.
        set_tests_properties(addon_protocol_test PROPERTIES
            ENVIRONMENT "ENGINE_BUILD_TOOL=$<TARGET_FILE:engine_build>;ENGINE_REQUIRE_ADDON_TOOL_TESTS=1")
        add_dependencies(addon_protocol_test engine_build)
    endif()
    # Enforces that every cooker's DECLARED inputs move its cook key
    engine_test(cook_deps_test LIB engine_cooking)
    # Shaders cooked through slangc (WO-146, WO-147), which every configure
    # requires (cmake/EngineSlang.cmake), so it never skips. It compares a
    # cook of shaders/standard.shader with the built-in program's bytes, so it
    # needs them built.
    engine_test(slang_shader_cook_test LIB engine_cooking)
    target_compile_definitions(slang_shader_cook_test PRIVATE
        ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}" ENGINE_BUILD_SHADER_DIR="${CMAKE_BINARY_DIR}/shaders")
    add_dependencies(slang_shader_cook_test engine_bgfx_shaders)
    # Its cases through librhi's own shader modules, where the submodule is
    # checked out (a CI job without the private repository has none).
    if(EXISTS ${CMAKE_SOURCE_DIR}/third_party/librhi/shaders/rhi/bindless.slang)
        target_compile_definitions(slang_shader_cook_test PRIVATE ENGINE_TEST_LIBRHI_MODULES=1)
    endif()

    # ── Fuzz targets — two ctest lanes from one binary ───────────────────────
    # engine_fuzz_target(<name>) registers:
    #   <name>_regress  replays tests/fuzz/corpus/<domain>/ — fast, DETERMINISTIC,
    #                   gating, label `fuzz-regress`, runs in CI on every change.
    #                   This is what makes past bugs unable to return.
    #   <name>_explore  fresh seeds, label `fuzz-explore`, NOT part of the unit
    #                   lane — long-running, for nightly/self-hosted campaigns.
    #                   Its only job is to feed the corpus.
    # LIB defaults to engine_core — the deserializers under test are pure byte
    # parsers and must stay linkable without the renderer. A target that reaches
    # into ECS components (the JSON entity path) passes LIB engine_runtime.
    function(engine_fuzz_target name domain)
        cmake_parse_arguments(EFT "" "" "LIB" ${ARGN})
        if(NOT EFT_LIB)
            set(EFT_LIB engine_core)
        endif()
        add_executable(${name} ${name}.cpp)
        target_link_libraries(${name} PRIVATE ${EFT_LIB})
        target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        set_target_properties(${name} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

        add_test(NAME ${name}_regress COMMAND ${name}
                 --corpus ${CMAKE_CURRENT_SOURCE_DIR}/fuzz/corpus/${domain})
        set_tests_properties(${name}_regress PROPERTIES
            LABELS "fuzz-regress" TIMEOUT 120)

        # Deliberately modest by default so a developer can run the explore
        # lane locally without it becoming a coffee break; campaigns override
        # with --iterations directly.
        add_test(NAME ${name}_explore COMMAND ${name} --iterations 2000)
        set_tests_properties(${name}_explore PROPERTIES
            LABELS "fuzz-explore" TIMEOUT 600)
    endfunction()

    engine_fuzz_target(fuzz_ddc_manifest_test ddc_manifest)
    # WO-117: the cook worker's result file, mutated and reframed. Anything the
    # parent accepts must be exactly what the worker writes.
    engine_fuzz_target(fuzz_cook_result_test cook_result)
    engine_fuzz_target(fuzz_take_decode       take_decode)
    engine_fuzz_target(fuzz_cube_lut          cube_lut)
    # A shipped game's every read comes out of a pack (WO-128).
    if(TARGET engine_cooking)
        engine_fuzz_target(fuzz_pack_test     pack LIB engine_cooking)
    endif()
    engine_fuzz_target(fuzz_mesh_loader_test  mesh_loader)
    engine_fuzz_target(fuzz_scene_loader_test scene_loader)
    # The JSON and CBOR scene readers agree (WO-092): one random entity, both readers.
    engine_fuzz_target(fuzz_scene_reader_parity_test scene_reader_parity LIB engine_runtime)
    engine_fuzz_target(fuzz_entity_serde_test entity_serde LIB engine_runtime)
    # The two OPAQUE ozz archives inside a cooked mesh. fuzz_mesh_loader_test
    # fuzzes the container — header, counts, strides — and stops at the blob,
    # which is opaque to it and never decoded. So the container was fuzzed and
    # the two third-party deserializers reading out of it were not.
    # engine_runtime: cooked_skin.h pulls in ozz + the animation headers.
    engine_fuzz_target(fuzz_cooked_skin_test cooked_skin LIB engine_runtime)
    # WO-016's cooked standalone clip: the engine's header and name table, then
    # an ozz RawAnimation archive.
    engine_fuzz_target(fuzz_cooked_clip_test cooked_clip LIB engine_runtime)
    engine_fuzz_target(fuzz_scene_service_test scene_service LIB engine_runtime)
    # The import front ends (cgltf, Assimp) read model files from outside the
    # engine, and the one back end cooks what they return. Mutated glTF and OBJ
    # built from the contract suite's reference scenes: no crash, no escaping
    # exception, nothing invalid cooks, and every cook loads back.
    engine_fuzz_target(fuzz_import_frontend_test import_frontend LIB engine_runtime engine_cooking)
    # The audio decoders (dr_wav, dr_mp3, dr_flac inside miniaudio) behind the
    # shipping provider module, fed mutated WAV, MP3 and FLAC (WO-116).
    if(TARGET engine_audio_miniaudio_module)
        engine_fuzz_target(fuzz_audio_decode audio_decode)
        target_compile_definitions(fuzz_audio_decode PRIVATE
            ENGINE_AUDIO_MODULE_PATH="$<TARGET_FILE:engine_audio_miniaudio_module>"
            ENGINE_FUZZ_AUDIO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fuzz/audio")
        add_dependencies(fuzz_audio_decode engine_audio_miniaudio_module)
        if(UNIX)
            target_link_libraries(fuzz_audio_decode PRIVATE ${CMAKE_DL_LIBS})
        endif()
    endif()
    engine_test(residency_test LIB engine_runtime engine_cooking)
    # Background loads stage nothing a create does not take (WO-099 slice 12).
    engine_test(upload_staging_test LIB engine_runtime engine_cooking)
# ── The editor's first automated coverage ────────────────────────────────────
# UndoStack is header-only with no ImGui in its include graph, and it is the
# editor's most consequential logic: a wrong undo destroys authored work and
# the only symptom is a scene that is subtly wrong later. src/editor/info.md's
# argument for staying untested covers the mouse-driven PANELS, not this.
# The hierarchy post-pass. createEntity is fuzzed, but parent links are
# restored AFTERWARDS from the same untrusted JSON, and in loadAsync that pass
# sits outside the try/catch that only covers json::parse.
engine_test(scene_parents_test)
engine_test(editor_undo_test)
# Laying out a level (WO-126): picking, resting on a surface, grid snap and
# Duplicate, as editor/core/layout.h gives them to both front ends.
engine_test(editor_layout_test)
# The asset browser's behaviour, with no GUI: AssetBrowserModel is what the
# ImGui panel draws and what the libgui experiment will draw, so both front
# ends share one definition of what a click does. Fails to BUILD if model.h
# includes ImGui — which is also why it links no imgui.
engine_test(asset_browser_model_test LIB engine_runtime engine_cooking)
# Editor commands resolve per keyboard convention: Primary is Cmd on Apple and
# Ctrl elsewhere. The shortcuts used to be "LeftSuper + key", i.e. dead off
# macOS. GUI-free, so it links editor_core only.
engine_test(editor_shortcuts_test LIB editor_core)
# The editor's menus as data: each platform's layout, WIP items, key equivalents.
engine_test(editor_menus_test LIB editor_core)
# The same menus in the Mac's menu bar, read back from NSApp.mainMenu (an
# Objective-C++ test, so not engine_test's .cpp).
if(APPLE AND NOT ENGINE_SERVER_BUILD)
    add_executable(native_menu_test native_menu_test.mm)
    set_source_files_properties(native_menu_test.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(native_menu_test PRIVATE engine_runtime editor_core "-framework Cocoa")
    target_include_directories(native_menu_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    set_target_properties(native_menu_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
    add_test(NAME native_menu_test COMMAND native_menu_test)
    set_tests_properties(native_menu_test PROPERTIES LABELS unit TIMEOUT 60)
endif()
# WO-061: when the editor draws. No GUI, no clock.
engine_test(editor_redraw_test)
# The Hierarchy and Inspector models: what add / delete / reparent / edit do,
# shared by every editor front end. Fails to build if the models include ImGui.
engine_test(editor_panel_models_test)
# The tool panels' models (Console, Terminal, Script Viewer, Profiler, Plug-in
# Manager, Input Bindings, Project Settings), shared by every editor front end.
engine_test(editor_tool_panels_test)
# editor.json comes back FROM DISK, which makes EditorPrefs::load untrusted
# input on the project-open path — a crash there means the project cannot be
# opened at all. GUI-free: EditorCamera is fly_camera.h's.
engine_test(editor_prefs_test)
# WO-105: the editor without its UI (EditorSession), shared by the ImGui and
# libgui front ends: project, scene, Play, Pause, Stop, Save, the commands and
# the reasons to draw, headless. Links no GUI toolkit.
engine_test(editor_session_test LIB engine_capi engine_cooking editor_core)
# WO-142: every committed sample scene, opened as the editor opens it and
# saved with no edit, is the same bytes.
engine_test(scene_resave_test LIB engine_capi engine_cooking editor_core)
target_compile_definitions(scene_resave_test PRIVATE ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
# WO-105: the transform gizmo without a UI (editor/core/transform_gizmo.h):
# picking and dragging each handle from a camera, local and world space,
# snapping, a parented entity, undo, and nothing while playing.
engine_test(editor_gizmo_test LIB engine_capi engine_cooking editor_core)
# The editor's prefab commands (WO-126): create, place, apply, revert, a
# duplicated instance, save and open, through EditorSession headless.
engine_test(editor_prefab_test LIB engine_capi engine_cooking editor_core)
# A field naming another entity, through undo, duplicate, prefabs, save and load (WO-126).
engine_test(editor_link_test LIB engine_capi engine_cooking editor_core)
engine_test(editor_nav_test LIB engine_capi engine_cooking editor_core)
engine_test(scene_change_test LIB engine_capi engine_cooking)
# Made by code, never saved; authored, saved (WO-142): the C API's mark, saves, Play.
engine_test(scene_made_test LIB engine_capi engine_cooking)
# The libgui editor's panels, driven headless with a real libgui Ui (WO-105):
# where libgui links (game UI: Rust, and not Apple TSan).
# A kit's editor part (eng_editor.h, WO-137): loaded, its window drawn on a
# real libgui Ui through the kit's own libgui stubs, its Tools item run.
if(ENGINE_GAME_UI)
    eng_c_module(editor_part_fixture fixtures/editor_part_fixture.c)
    target_include_directories(editor_part_fixture PRIVATE $<TARGET_PROPERTY:engine::libgui,INTERFACE_INCLUDE_DIRECTORIES>)
    engine_test(editor_modules_test LIB engine_capi editor_core engine::libgui)
    target_compile_definitions(editor_modules_test PRIVATE
        EDITOR_PART_FIXTURE="$<TARGET_FILE:editor_part_fixture>" NOT_AN_EDITOR_PART="$<TARGET_FILE:c_module_counter>")
    add_dependencies(editor_modules_test editor_part_fixture c_module_counter)
endif()
if(ENGINE_GAME_UI)
    engine_test(editor_libgui_panels_test LIB engine_capi engine_cooking editor_core)
    if(TARGET engine_build)   # Build Game lists the targets of the engine_build beside it
        add_dependencies(editor_libgui_panels_test engine_build)
    endif()
endif()
# One cooked mesh must cost ONE pair of GPU buffers. Pins the fix for a bug that
# rendered 8% of a 50 000-entity scene: loadMesh created buffers per CALL, and bgfx's
# pool is 4096, so the rest failed with "bgfx buffer creation failed" and nothing
# crashed. Loads 5 000 times on purpose — past the pool — so the test reproduces the
# original failure rather than just checking a handle is reused.
engine_test(mesh_dedup_test LIB engine_runtime engine_cooking)   # cooks its own fixture via MeshCooker
endif()

# ── kit lifecycle — loads the project's real combat kit mid-play ─────────────
# The kit MODULES are the fixture, and they are built from separate, gitignored
# repos under Kits/ — so project.json existing was never the right condition.
# It is committed, which meant the test registered everywhere (CI included) and
# then failed on a fixture that could not possibly be there. Nobody noticed
# because CI ran only the docs lane; the moment any lane gates on `-L unit`, a
# permanently-red test makes the gate worthless.
#
# Same rule the asset lane already uses: registered only when present.
#
# Its own project, written here, naming only that module: the test is about a
# C++ kit's hooks outliving its unload, not about any game. It used to borrow
# fps_shooter's project, and failed the day that game moved to C kits
# (WO-096 part 3), which the test cannot run in a host without the C API.
# An engine destroyed without shutdown() exits cleanly (RAII): it used to
# end in std::terminate with its worker threads still running.
engine_test(runtime_raii_exit_test)
set(KIT_TEST_MODULE
    ${CMAKE_SOURCE_DIR}/Kits/CombatKit/build/libcombat_kit_module.so)
set(KIT_TEST_PROJECT ${CMAKE_BINARY_DIR}/kit_lifecycle_project)
if(EXISTS ${KIT_TEST_MODULE})
    file(MAKE_DIRECTORY ${KIT_TEST_PROJECT}/assets)
    file(WRITE ${KIT_TEST_PROJECT}/project.json
         "{\"name\":\"kit_lifecycle\",\"assetRoot\":\"assets\",\"kits\":[{\"name\":\"combat\",\"module\":\"${KIT_TEST_MODULE}\"}]}\n")
    engine_test(kit_lifecycle_test EXPORTS ARGS ${KIT_TEST_PROJECT})
else()
    if(EXISTS ${CMAKE_SOURCE_DIR}/Kits/CombatKit)
        message(STATUS "kit_lifecycle_test: built but NOT registered — no kit module at "
                       "${KIT_TEST_MODULE} (build the Kits repos to enable it)")
    endif()
    # Still build it (catches API drift) even when the module is absent.
    add_executable(kit_lifecycle_test kit_lifecycle_test.cpp)
    target_link_libraries(kit_lifecycle_test PRIVATE engine_runtime)
    set_target_properties(kit_lifecycle_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} ENABLE_EXPORTS ON)
endif()

# ── asset lane — needs real FBX content; registered only when present ────────
set(ZOMBIE_DIR "${CMAKE_SOURCE_DIR}/fps_shooter/assets/Animations/Zombie Anim Pack")
if(NOT ENGINE_WITH_SOURCE_IMPORTERS)
    # FBX-parsing tests can't run in the shipping posture.
elseif(EXISTS "${ZOMBIE_DIR}/Warzombie F Pedroso.fbx")
    engine_test(clip_binding_test LIB engine_runtime engine_cooking LABEL asset
        ARGS "${ZOMBIE_DIR}/Warzombie F Pedroso.fbx" "${ZOMBIE_DIR}/zombie walk.fbx")
    engine_test(anim_pose_test LIB engine_runtime engine_cooking LABEL asset
        ARGS "${ZOMBIE_DIR}/Warzombie F Pedroso.fbx" "${ZOMBIE_DIR}/zombie walk.fbx")
else()
    add_executable(clip_binding_test clip_binding_test.cpp)
    target_link_libraries(clip_binding_test PRIVATE engine_runtime engine_cooking)
    add_executable(anim_pose_test anim_pose_test.cpp)
    target_link_libraries(anim_pose_test PRIVATE engine_runtime engine_cooking)
    set_target_properties(clip_binding_test anim_pose_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endif()

# ── soak lane — continuous-run endurance (trends, not just crashes) ──────────
# CI smoke: 1 minute. The real thing: SOAK_MINUTES=2880 ./build/soak_engine
# (2 days), ideally one lane on Release for trends + one on the TSan build
# for the millions-of-operations sync bugs.
engine_test(soak_engine LABEL soak TIMEOUT 300 ARGS 1)

# ── stress lane — adversarial load/torture (find vulnerabilities) ────────────
engine_test(stress_deep_tree LABEL stress TIMEOUT 600)
engine_test(stress_swarm     LABEL stress TIMEOUT 600)
engine_test(stress_churn     LABEL stress TIMEOUT 600)
# The job facade under contention: sustained churn, EXTERNAL threads (BUG-0003's
# livelock shape), nested waits, work distribution, exact parallelFor coverage on
# a saturated pool, and the main-thread channel. Written against jobs.h and never
# against enkiTS, so it doubles as the acceptance gate for the FiberTaskingLib
# swap the facade was shaped for.
engine_test(stress_jobs      LABEL stress TIMEOUT 600)
# The skinned path had no load coverage at all: every other stress test uses
# static meshes, so the one component measured in KILOBYTES per entity was
# never exercised at scale. Measures what extraction pays to WALK it.
engine_test(stress_skinned   LABEL stress TIMEOUT 600)
engine_test(stress_physics   LABEL stress TIMEOUT 600)

# ── docs lane — the documentation/maturity contract ──────────────────────────
# engine_doctor validates every doc's front-matter against the TREE: covers/
# tests paths exist, tier claims have mechanical evidence, and `as-built` docs
# whose code changed after their `verified:` date are flagged stale. Docs drift
# silently otherwise — this makes drift a test failure instead of a discovery
# months later. See docs/process/engineering-standards.md.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(TARGET eng AND Python3_EXECUTABLE)
    # WO-070: the shared C API library exports the header's eng* functions and
    # nothing else, and every function the headers declare is exported.
    add_test(NAME eng_exports
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check_eng_exports.py
                     $<TARGET_FILE:eng> ${CMAKE_SOURCE_DIR}/include/eng
                     ${CMAKE_CURRENT_SOURCE_DIR}/eng_header_check.c)
    set_tests_properties(eng_exports PROPERTIES LABELS unit TIMEOUT 60)
    # libeng's operator new and delete are its own, on the system allocator,
    # not the engine's routed ones (src/capi/eng_global_new.cpp says why). Read
    # from the link map, so it fails in every build type, not only in the one
    # whose inlining happens to hand libc++ an engine pointer.
    add_test(NAME eng_global_new_owner
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check_eng_global_new.py
                     ${CMAKE_BINARY_DIR}/libeng.map)
    set_tests_properties(eng_global_new_owner PROPERTIES LABELS unit TIMEOUT 60)
endif()
# The C API's functions by name are generated from its headers: the client
# stub kits build against and the engine's get_proc table (WO-094).
if(Python3_Interpreter_FOUND)
    add_test(NAME eng_client_current
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/gen_eng_client.py --check)
    set_tests_properties(eng_client_current PROPERTIES LABELS unit TIMEOUT 60)
    # eng_libgui_client.h and the engine's libgui_* table follow libgui.h: a
    # function libgui gained or changed and not regenerated fails here.
    add_test(NAME libgui_client_current
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/gen_libgui_client.py --check)
    set_tests_properties(libgui_client_current PROPERTIES LABELS unit TIMEOUT 60)
endif()
# And `eng`, the C API in scripts: every eng* function is bound (generated or
# ENG_LUA_MANUAL in src/capi/eng_lua.cpp) or excluded by name with the reason.
if(Python3_Interpreter_FOUND)
    add_test(NAME lua_eng_current
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/gen_lua_eng.py --check)
    set_tests_properties(lua_eng_current PROPERTIES LABELS unit TIMEOUT 60)
endif()
if(Python3_Interpreter_FOUND)
    add_test(NAME docs_contract
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/scripts/engine_doctor.py check)
    set_tests_properties(docs_contract PROPERTIES LABELS docs TIMEOUT 120)
    # The size limit counts the tree's pages outside a git checkout too.
    add_test(NAME doc_size_limit_test
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/doc_size_limit_test.py)
    set_tests_properties(doc_size_limit_test PROPERTIES LABELS docs TIMEOUT 60)
    # BUG-0174: `engine_doctor bugs` lists the fixed bugs too (FIXED.md), not
    # only the open records. BUG-0001 is fixed, so it is listed only if they are.
    add_test(NAME docs_bugs_lists_fixed
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/engine_doctor.py bugs)
    set_tests_properties(docs_bugs_lists_fixed PROPERTIES LABELS docs TIMEOUT 60
                         PASS_REGULAR_EXPRESSION "BUG-0001  memory")
    # BUG-0172: a push that changes only docs/START.md runs CI's build.
    add_test(NAME ci_paths_test COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/ci_paths_test.py)
    set_tests_properties(ci_paths_test PROPERTIES LABELS docs TIMEOUT 60)

    # ENGINE_STATUS.md is generated; treat it like a formatter's output so it
    # can never silently disagree with the tree.
    add_test(NAME docs_status_current
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/scripts/engine_doctor.py status --check)
    set_tests_properties(docs_status_current PROPERTIES LABELS docs TIMEOUT 120)

    # The contract registry's own checks (docs/contracts/, the Contracts chart
    # in ENGINE_STATUS.md), run against a scratch tree: that a frozen contract
    # needs its evidence, that a test only counts when ctest runs it, and that
    # an implementation only counts as exercised when a test includes or names
    # it — not when a comment mentions it.
    add_test(NAME contract_registry_test
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/contract_registry_test.py)
    set_tests_properties(contract_registry_test PROPERTIES LABELS docs TIMEOUT 60)

    # The work-order board (docs/work/): the checker's rules on a scratch tree,
    # and that BOARD.md is what the orders generate — edit an order without
    # regenerating and this fails, as docs_status_current does for the status.
    add_test(NAME work_orders_test
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/work_orders_test.py)
    set_tests_properties(work_orders_test PROPERTIES LABELS docs TIMEOUT 60)
    add_test(NAME work_board_current
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/work_orders.py board --check)
    set_tests_properties(work_board_current PROPERTIES LABELS docs TIMEOUT 60)
    # WO-022: the decision-record index is generated like the board, and goes
    # stale the same way. (`check`, which work_orders_test runs, validates the
    # records themselves and their links to the documents they came from.)
    add_test(NAME decisions_index_current
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/work_orders.py decisions --check)
    set_tests_properties(decisions_index_current PROPERTIES LABELS docs TIMEOUT 60)

    # ── Missing standard headers, caught here instead of on a Linux runner ────
    # libc++ (macOS) pulls much of the standard library in transitively;
    # libstdc++ (Linux) does not. So `std::memcpy` with no <cstring>, or
    # `std::string` with no <string>, builds fine on the development machine and
    # fails on every Linux leg. Three separate CI round-trips went to exactly
    # that, ONE ERROR AT A TIME, because a build stops at the first failure:
    # four files missing <cstring>, then <string> in gpu_budget.cpp, and no
    # reason to think that was the last. The next 25 were found by this script in
    # one pass.
    #
    # `unit`, not `docs`: it guards whether the tree COMPILES, and it runs on
    # every leg because that is nearly free and the gating leg is the one that
    # cannot see the problem it protects against.
    add_test(NAME std_includes
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/scripts/check_std_includes.py)
    set_tests_properties(std_includes PROPERTIES LABELS unit TIMEOUT 120)
    # No shell command lines: a path is one argument, never a command (the
    # review of 1d8e52f found engine_build's; scripts/check_no_shell.py).
    add_test(NAME no_shell_commands
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check_no_shell.py ${CMAKE_SOURCE_DIR})
    set_tests_properties(no_shell_commands PROPERTIES LABELS unit TIMEOUT 60)
    # The bgfx shader container we write keeps bgfx's numbers (its version,
    # attribute ids, uniform bits): a bgfx update that moves one fails here.
    add_test(NAME bgfx_container_matches_bgfx
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check_bgfx_container.py ${CMAKE_SOURCE_DIR})
    set_tests_properties(bgfx_container_matches_bgfx PROPERTIES LABELS unit TIMEOUT 60)

    # ── G1's guard ──────────────────────────────────────────────────────────
    # Nothing outside src/render/ may include a graphics API. The five files
    # that used to parse assets and upload them in the same function are the
    # reason a headless server, a second backend and an embedding host were all
    # blocked at once (docs/rhi/evidence-coupling.md 2.1).
    #
    # Removing that was the easy half. This is the half that keeps it removed,
    # because the coupling does not return as a decision — it returns as one
    # #include added to fix one compile error, in a file nobody thinks of as
    # graphics code. A grep is the only thing that can see that, and a grep
    # nobody runs is a comment.
    add_test(NAME gpu_seam
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/scripts/check_gpu_seam.py)
    set_tests_properties(gpu_seam PROPERTIES LABELS unit TIMEOUT 120)

    # ── The architectural invariants, as a ratchet ───────────────────────────
    # gpu_seam above checks ONE boundary. engine_audit generalises it to the
    # rest of the shape rules this engine states in prose — core's dependency
    # ceiling, the editor being a leaf, API-group placement, component-hash
    # membership, fuzz corpora, clock/RNG in the fixed step. Same reasoning as
    # gpu_seam: these rules are violated by one #include added to fix one
    # compile error, and only a grep can see that.
    #
    # `--check` fails on findings NOT in scripts/audit_baseline.json, so the
    # existing debt (recorded there, with its reasons) stays visible without
    # blocking. A checker that reports 40 old problems on day one is a red
    # light everyone learns to walk past.
    #
    # Two labels: `unit` so it gates CI like the other seam checks, `audit` so
    # the home-server farm can run this lane alone — it needs no build, so it
    # is the one lane that is cheap enough to run on every commit.
    # ── The cook stack stays out of the runtime (WO-017) ─────────────────────
    # engine_player and the module probe are what a game ships, and
    # server_link_probe is the dedicated server. They link a runtime only, and engine_cooking (Assimp, the cookers, the
    # encoders) must not reach them in ANY build — this one included, which is
    # the point: CI's shipping job proves the build setting, this proves the
    # library boundary in the default build too.
    # MSVC keeps symbols in the PDB, so on Windows the check reads the linker's
    # map instead (/MAP writes <binary>.map beside the binary). server_link_probe
    # is defined further down, so its /MAP is set there.
    if(MSVC)
        foreach(_t engine_player engine_module_probe asset_cook_request_test)
            target_link_options(${_t} PRIVATE /MAP)
        endforeach()
    endif()
    add_test(NAME player_has_no_cook_stack
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/scripts/check_no_cook_stack.py
                     $<TARGET_FILE:engine_player> $<TARGET_FILE:engine_module_probe>
                     $<TARGET_FILE:server_link_probe>
                     $<TARGET_FILE:asset_cook_request_test>)
    set_tests_properties(player_has_no_cook_stack PROPERTIES LABELS unit TIMEOUT 120)

    # What a provider manifest may not say, and the reason given (WO-085):
    # each case configures tests/provider_manifests and matches the message.
    foreach(_case
            "ok|provider physics a: built into target_under_test"
            "unknown_platform|unknown platform 'playstation'"
            "no_platforms|'platforms' is required"
            "unknown_fact|needs 'quantum', which is not a platform fact"
            "unknown_kind|unknown kind 'teleport'"
            "wrong_file_name|the file must be named physics-a.provider.json"
            "unknown_contract|contract 'nope' has no docs/contracts/nope.md"
            "declared_twice|physics provider 'a' is declared twice"
            "provider_links_provider|links engine_provider_physics_a, another[^a-z]+provider"
            "other_platform|provider physics a: not built for target_under_test: it supports"
            "missing_sdk|the SDK FAKE_PHYSICS_SDK was not found"
            "server_flavour|not built for target_under_test: it is not built for server builds")
        string(REPLACE "|" ";" _pair "${_case}")
        list(GET _pair 0 _name)
        list(GET _pair 1 _expect)
        add_test(NAME provider_manifest_${_name}
                 COMMAND ${CMAKE_COMMAND} -S ${CMAKE_SOURCE_DIR}/tests/provider_manifests
                         -B ${CMAKE_BINARY_DIR}/provider_manifests/${_name}
                         -G ${CMAKE_GENERATOR} -DCASE=${_name} -DENGINE_ROOT=${CMAKE_SOURCE_DIR})
        set_tests_properties(provider_manifest_${_name} PROPERTIES LABELS unit TIMEOUT 120
            PASS_REGULAR_EXPRESSION "${_expect}")
    endforeach()

    # engine_build resolves the provider choice for the target before anything
    # is cooked or compiled, and refuses an impossible one by name (WO-086).
    if(TARGET engine_build)
        set(_pj ${CMAKE_BINARY_DIR}/provider_projects)
        file(MAKE_DIRECTORY ${_pj}/plain/assets ${_pj}/web/assets)
        file(WRITE ${_pj}/plain/project.json "{\"name\":\"plain\",\"assetRoot\":\"assets\"}")
        file(WRITE ${_pj}/web/project.json "{\"name\":\"web\",\"assetRoot\":\"assets\",\"providers\":{
            \"renderer\": {\"default\": \"forward-bgfx\", \"web\": \"none\", \"server\": \"none\"},
            \"physics\": {\"default\": \"jolt\", \"web\": \"none\"},
            \"scripting\": {\"default\": \"lua\", \"web\": \"none\"},
            \"audio\": {\"default\": \"miniaudio\", \"web\": \"none\"}}}")
        add_test(NAME engine_build_explains_providers
                 COMMAND engine_build ${_pj}/plain --explain-providers)
        set_tests_properties(engine_build_explains_providers PROPERTIES LABELS unit TIMEOUT 60
            PASS_REGULAR_EXPRESSION "renderer +forward-bgfx +\\(engine default\\)")
        add_test(NAME engine_build_refuses_web_by_name
                 COMMAND engine_build ${_pj}/plain --platform web)
        set_tests_properties(engine_build_refuses_web_by_name PROPERTIES LABELS unit TIMEOUT 60
            PASS_REGULAR_EXPRESSION "refused for web client: the physics provider 'jolt'[^\n]*not web")
        add_test(NAME engine_build_explains_a_web_project
                 COMMAND engine_build ${_pj}/web --explain-providers --platform web --json)
        set_tests_properties(engine_build_explains_a_web_project PROPERTIES LABELS unit TIMEOUT 60
            PASS_REGULAR_EXPRESSION "\"ok\": true" FAIL_REGULAR_EXPRESSION "REFUSED")
        add_test(NAME engine_build_refuses_a_bad_target_key
                 COMMAND engine_build ${_pj}/plain --platform playstation)
        set_tests_properties(engine_build_refuses_a_bad_target_key PROPERTIES LABELS unit TIMEOUT 60
            PASS_REGULAR_EXPRESSION "unknown platform 'playstation'")
    endif()

    # The shipped-player symbol check fails on a player carrying providers its
    # game did not choose (WO-088): run on this build's player, which has every
    # provider, against a lock that chose fewer. The passing run is CI's
    # "Shipped player" step, which packages real games.
    add_test(NAME shipped_player_check_refuses_extra_providers
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/shipped_player_check.py
                     --mutation $<TARGET_FILE:engine_player>)
    set_tests_properties(shipped_player_check_refuses_extra_providers PROPERTIES LABELS unit TIMEOUT 120)

    # The nightly alarm's decision table (WO-038): a red nightly opens one
    # issue, comments while red, closes when green. The rest is the `gh` calls,
    # which only the nightly itself can exercise.
    add_test(NAME ci_nightly_alarm_decides
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/ci_nightly_alarm.py --self-test)
    set_tests_properties(ci_nightly_alarm_decides PROPERTIES LABELS unit TIMEOUT 30)
    # Which compiler caches CI deletes: only the older copies of a leg's (WO-038).
    add_test(NAME ci_cache_prune_keeps_newest
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/ci_cache_prune.py --self-test)
    set_tests_properties(ci_cache_prune_keeps_newest PROPERTIES LABELS unit TIMEOUT 30)

    # The shipped player lists the providers this build has, by kind (WO-076).
    add_test(NAME player_lists_providers
             COMMAND engine_player --list-providers --json)
    set_tests_properties(player_lists_providers PROPERTIES LABELS unit TIMEOUT 30
        PASS_REGULAR_EXPRESSION "\"renderer\"[^]]*\"forward-bgfx\"")

    # A kit-ABI component header cannot change without being recorded as
    # comment-only or with its kAbiRevision raised, so a change of MEANING
    # cannot pass as an ordinary edit (WO-051).
    add_test(NAME kit_abi_headers
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/scripts/kit_abi_headers.py --check)
    set_tests_properties(kit_abi_headers PROPERTIES LABELS unit TIMEOUT 60)

    add_test(NAME architecture_audit
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_SOURCE_DIR}/scripts/engine_audit.py --check)
    set_tests_properties(architecture_audit PROPERTIES
                         LABELS "unit;audit" TIMEOUT 120)
endif()

# ── The seam-cost benchmark (perf lane, never a gate) ───────────────────────
# The targets live in perf/CMakeLists.txt: forcing optimisation needs the
# Debug flags changed, which CMake 3.20 can only do per DIRECTORY (see there).
add_subdirectory(perf)

# ── G1c step B: engine_runtime_server LINKS without a graphics API ──────────
# The exit criterion for G1c, in the only form worth anything: a binary. The
# include probe below proves the HEADERS are clean; this proves the LINK is,
# which is the half that was still open after step A — the runtime called
# Renderer methods whose definitions lived in bgfx TUs, so every binary carried
# the whole renderer.
#
# It links engine_runtime_server (bgfx and bimg absent from its link libraries,
# and therefore from its include path) and BOOTS the engine, because a static
# library only pulls the objects an executable references. A probe that merely
# linked would prove nothing about the TUs it never touched.
add_executable(server_link_probe server_link_probe.cpp)
target_link_libraries(server_link_probe PRIVATE engine_runtime_server)
set_target_properties(server_link_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
if(MSVC)
    # The link map player_has_no_cook_stack reads (see there).
    target_link_options(server_link_probe PRIVATE /MAP)
endif()
add_test(NAME server_link COMMAND server_link_probe)
set_tests_properties(server_link PROPERTIES LABELS unit TIMEOUT 120)

# ── G1c: runtime.h must not REACH a graphics API ────────────────────────────
# The grep above catches a direct #include. It cannot catch the coupling that
# actually mattered, which was transitive: runtime.h -> render/renderer.h ->
# bgfx handle members, and before that mesh.h, and before that vertex.h through
# Vertex::layout(). Each was found by walking `-H` output by hand.
#
# So this target is compiled with every engine include directory EXCEPT bgfx's.
# If anything reachable from runtime.h or the pipeline seam includes
# <bgfx/bgfx.h>, it fails with "file not found" — the compiler finds all of them
# at once, and keeps finding them.
#
# It deliberately does NOT link engine_runtime: that would inherit bgfx through
# the PUBLIC include directories, which is the very thing being tested. The
# include list is therefore spelled out, and a new engine-wide include dir may
# need adding here — a build failure that says "file not found" for an ENGINE
# header means this list, not a real coupling.
#
# bx is on the list on purpose: it is bgfx's MATH library and is explicitly out
# of G1's scope (docs/rhi/evidence-coupling.md 2.1).
#
# An OBJECT library, not an executable: the property is "compiles", and nothing
# here is ever run. As an executable it had to LINK, and it links nothing, so
# on GCC the dynamic initialisers flecs.h's C++ API emits (flecs::U8 and ~100
# more) were undefined references. Red on Linux GCC from 2026-09-07 (WO-038).
add_library(headless_include_probe OBJECT headless_include_probe.cpp)
# bx's per-compiler shims (malloc.h, alloca.h, ...), as bx's own CMake picks
# them. This used to name compat/osx on every platform, so MSVC failed on
# <malloc/malloc.h>, a macOS header.
if(MSVC)
    set(_bx_compat msvc)
elseif(MINGW)
    set(_bx_compat mingw)
elseif(APPLE)
    set(_bx_compat osx)
elseif(CMAKE_SYSTEM_NAME MATCHES "BSD")
    set(_bx_compat freebsd)
else()
    set(_bx_compat linux)
endif()
target_compile_definitions(headless_include_probe PRIVATE BX_CONFIG_DEBUG=1)
target_include_directories(headless_include_probe PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/core
    ${CMAKE_SOURCE_DIR}/src/components
    ${CMAKE_SOURCE_DIR}/src/render
    ${CMAKE_SOURCE_DIR}/modules/assetlib/include
    ${CMAKE_SOURCE_DIR}/modules/hid/include
    ${CMAKE_SOURCE_DIR}/third_party/nlohmann
    ${CMAKE_SOURCE_DIR}/third_party/cgltf
    ${CMAKE_SOURCE_DIR}/third_party/stb
    ${CMAKE_SOURCE_DIR}/third_party/tlsf
    ${CMAKE_SOURCE_DIR}/third_party/flecs/distr
    ${CMAKE_SOURCE_DIR}/third_party/ozz-animation/include
    ${CMAKE_SOURCE_DIR}/third_party/bx/include
    ${CMAKE_SOURCE_DIR}/third_party/bx/include/compat/${_bx_compat}
)
add_test(NAME headless_includes
         COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR}
                 --target headless_include_probe)
set_tests_properties(headless_includes PROPERTIES LABELS unit TIMEOUT 300)

# ── Cooked-format conformance (Rust) ────────────────────────────────────────
# A .cooked file is what a SHIPPED GAME reads, which makes its byte layout an ABI
# — and it had only ever been checked by the C++ that writes it. A
# saveMesh/loadMesh round-trip proves the two agree with each other; both could
# move together and nothing would notice.
#
# This crate parses the layout from outside, with no engine code, and drives the
# real cooker through engine_cook_worker's PROCESS CLI. Both are genuine
# boundaries, so no C shim exists purely to be tested — which is the condition
# that makes a Rust test the right choice here rather than a preference.
if(ENGINE_WITH_RUST AND NOT ENGINE_SANITIZE AND TARGET engine_cook_worker)
    find_program(CARGO_EXECUTABLE cargo)
    if(CARGO_EXECUTABLE)
        # ENGINE_REQUIRE_COOK_TESTS turns a SKIP into a FAILURE. The tests that
        # cook a real asset and read the bytes back are the only ones that can
        # catch the writer drifting — every other test in the crate builds
        # structs by hand — and each of them used to print a reason and return.
        # `cargo test --quiet` captures stdout, so a lane that had silently
        # stopped exercising anything reported `ok` exactly like one that
        # passed. Here the build directory, the worker and the shaders are all
        # known to exist, so a skip is a finding rather than a shrug.
        add_test(NAME cooked_format_conformance
                 COMMAND ${CMAKE_COMMAND} -E env
                         ENGINE_BUILD_DIR=$<TARGET_FILE_DIR:engine_cook_worker>
                         ENGINE_REQUIRE_COOK_TESTS=1
                         ${CARGO_EXECUTABLE} test --quiet
                 WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/tests/cooked_format)
        set_tests_properties(cooked_format_conformance PROPERTIES
                             LABELS unit TIMEOUT 300)
    endif()
endif()

# ── The C half of the audio ABI freeze ───────────────────────────────────────
# The header's ENGINE_AUDIO_FROZEN static asserts fire only in a TU that
# INCLUDES it, and until this target existed no TU in the tree did — so they had
# never been compiled once. The Rust suite pins its own transcription and is
# blind to the C side moving underneath it; this is the other half. Plain C11 on
# purpose: it also proves the header is consumable without a C++ compiler, which
# is the claim we make to anyone writing a provider.
add_executable(audio_abi_check audio_abi_check.c)
set_target_properties(audio_abi_check PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
target_include_directories(audio_abi_check PRIVATE ${CMAKE_SOURCE_DIR}/include)
add_test(NAME audio_abi_check COMMAND audio_abi_check)
set_tests_properties(audio_abi_check PROPERTIES LABELS unit TIMEOUT 30)

# ── The audio-provider ABI's executable specification (Rust) ─────────────────
# tests/audio_conformance is an "executable specification": it hand-transcribes
# engine_audio_provider.h as Rust #[repr(C)] and holds a provider to the
# contract. It proves the ABI is implementable from the C declarations alone —
# which is the actual claim being made when we tell a third party they can write
# a provider in any language.
#
# WIRED IN BECAUSE IT WAS NOT. The crate existed and ran nowhere: not in ctest,
# not in CI, so nothing would have noticed it breaking. An unrun specification is
# a document.
#
# Optional in the same way as modules/net — Rust is a real dependency for every
# contributor, so a tree without cargo must still configure and test. The
# difference from a skipped test is visible: cmake says so at configure time.
# Excluded from the sanitizer lanes, deliberately. The suite is a CARGO-built
# binary, so it never gets CMake's -fsanitize flags — and it dlopens a provider
# module that DOES have them. ASan then reports "Interceptors are not working…
# loaded too late (e.g. via dlopen)" and aborts, which is a fact about the
# harness rather than about the engine. Instrumenting the Rust side needs
# nightly's -Zsanitizer; the C provider is covered by the C++ lanes instead.
if(ENGINE_WITH_RUST AND NOT ENGINE_SANITIZE)
    find_program(CARGO_EXECUTABLE cargo)
    if(CARGO_EXECUTABLE)
        add_test(NAME audio_abi_conformance
                 COMMAND ${CMAKE_COMMAND} -E env
                         ENGINE_AUDIO_PROVIDER=$<TARGET_FILE:engine_audio_miniaudio_module>
                         # No CI runner has dependable audio hardware. On Linux
                         # ALSA finds no card and hands back a working 48 kHz
                         # dummy device anyway, whose callback cadence is whatever
                         # the scheduler felt like — so the provider must not
                         # assert hardware TIMING there, and must be allowed to
                         # fall back to miniaudio's null backend where there is
                         # no device at all. See maCreate. A shipped game never
                         # sets this: a real device failure must stay visible.
                         ENGINE_AUDIO_NO_HARDWARE=1
                         ${CARGO_EXECUTABLE} test --quiet
                 WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/tests/audio_conformance)
        # Pointed at the REAL provider, not just the Rust reference. Without
        # this the lane proved only that the suite could pass something written
        # to pass it; with it, the shipping miniaudio backend is the thing under
        # test. It is also what caught the first version of that backend letting
        # ma_engine own the device, which left samplesPlayed frozen at 0.
        set_property(TEST audio_abi_conformance APPEND PROPERTY
                     DEPENDS audio_abi_check)
        # `unit`, not a lane of its own: it is a fast, hermetic, no-GPU check of a
        # header, which is exactly what the unit lane is.
        set_tests_properties(audio_abi_conformance PROPERTIES LABELS unit TIMEOUT 300)
    else()
        message(STATUS "audio_abi_conformance: cargo not found — audio ABI "
                       "conformance DISABLED (install rustup to run it)")
    endif()
endif()

# ── Module-ABI gate conformance (Rust + fixture modules) ────────────────────
# `ModuleLibrary::load` refuses a module for five reasons — struct size, API
# version, ABI fingerprint, component layout hash, kit-to-kit contract — and
# until now not one of them had ever executed under test.
#
# That gap is not the same shape as an untested function. api_abi_compat_test
# pins the function-table LAYOUTS thoroughly, and a layout regression is loud:
# an offset assert fires at compile time. A GATE regression is silent. Reorder
# the checks, invert a comparison, replace a `return refuse()` with a bare
# `return false` that skips destroy(t), and nothing fails and nothing prints —
# the engine simply starts accepting a module it was built to reject, and the
# symptom arrives later as corrupted ECS memory after a hot-reload.
#
# kit_lifecycle_test cannot cover it. It needs .so files from the gitignored
# Kits repos, so on a clean checkout it is built but NOT registered (see above)
# and CI has never run it. These fixtures depend on nothing outside the tree.
#
# One source, one module per defect, selected by -DABI_GATE_DEFECT. Six separate
# fixtures would drift: the good one gets updated when the table grows and the
# five bad ones go stale, still failing, still green, now for the wrong reason.
set(ABI_GATE_FIXTURES
    good          0
    struct_size   1
    api_version   2
    fingerprint   3
    layout_hash   4
    no_exports    5
    null_table    6
    contract_v1   7
    contract_v2   8
    # The one fixture whose defect is not in its ABI table. Its table is
    # correct and it MUST load; what it attacks is the channel the verdicts
    # used to travel on, by printing lines indistinguishable from the probe's
    # own. That is what moved the probe's machine output off stdout and into a
    # framed Add-on result file.
    noisy_stdout  9
    # A kit built against an older MEANING of a component, same layout (WO-051).
    old_revision 10
)
set(_abi_gate_targets "")
list(LENGTH ABI_GATE_FIXTURES _abi_gate_len)
math(EXPR _abi_gate_last "${_abi_gate_len} - 1")
foreach(_i RANGE 0 ${_abi_gate_last} 2)
    list(GET ABI_GATE_FIXTURES ${_i} _name)
    math(EXPR _j "${_i} + 1")
    list(GET ABI_GATE_FIXTURES ${_j} _defect)
    set(_t abi_gate_${_name})
    add_library(${_t} MODULE fixtures/abi_gate_module.cpp)
    # engine::headers, never engine_runtime: linking the runtime into a module
    # duplicates engine state, and the SDK header says so. The fixtures call no
    # flecs function, but the headers they include still reference flecs DATA
    # (see the WIN32 branch below), so they are not free of host symbols.
    target_link_libraries(${_t} PRIVATE engine::headers)
    # Windows only: a DLL must resolve every symbol at link time, and
    # <engine/game_module.h> includes flecs.h, whose C++ API has namespace-scope
    # constants (flecs::U8, flecs::World, ...) initialised from flecs's data. The
    # fixtures never touch a world, so a private copy of flecs is inert here.
    # A real module on Windows needs the HOST to export flecs instead (WO-025);
    # on Linux and macOS these resolve against the host at load time.
    if(WIN32)
        target_link_libraries(${_t} PRIVATE flecs_static)
    endif()
    target_compile_definitions(${_t} PRIVATE ABI_GATE_DEFECT=${_defect})
    set_target_properties(${_t} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/abi_gate
        DEBUG_POSTFIX ""        # the Rust side builds paths by name
    )
    list(APPEND _abi_gate_targets ${_t})
endforeach()

if(ENGINE_WITH_RUST AND NOT ENGINE_SANITIZE AND TARGET engine_module_probe)
    find_program(CARGO_EXECUTABLE cargo)
    if(CARGO_EXECUTABLE)
        add_test(NAME module_abi_conformance
                 COMMAND ${CMAKE_COMMAND} -E env
                         ENGINE_MODULE_PROBE=$<TARGET_FILE:engine_module_probe>
                         ENGINE_ABI_GATE_DIR=${CMAKE_BINARY_DIR}/abi_gate
                         # Same contract as the cooked-format lane: here the
                         # probe and every fixture are known to exist, so a skip
                         # is a finding rather than a shrug.
                         ENGINE_REQUIRE_MODULE_ABI_TESTS=1
                         ${CARGO_EXECUTABLE} test --quiet
                 WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/tests/module_abi)
        # The fixtures are ordinary ALL targets, so a plain `cmake --build`
        # produces them and ctest finds them already there. ENGINE_REQUIRE_
        # MODULE_ABI_TESTS above is what stops a missing one from passing
        # quietly: ctest does not chase target dependencies, so "the fixture was
        # never built" has to be a failure rather than a skip.
        set_tests_properties(module_abi_conformance PROPERTIES
                             LABELS unit TIMEOUT 300)
    else()
        message(STATUS "module_abi_conformance: cargo not found — module ABI "
                       "gate conformance DISABLED (install rustup to run it)")
    endif()
endif()


# What recording the colour pass costs on the CPU, headless (Noop backend). Not a
# test: numbers to compare one change to the renderer's submission against the last.
# WO-144: a scan's cost, cold and warm, with sidecars (asset_scan_bench.cpp).
add_executable(asset_scan_bench asset_scan_bench.cpp)
target_link_libraries(asset_scan_bench PRIVATE engine_core)
set_target_properties(asset_scan_bench PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_executable(render_submit_bench render_submit_bench.cpp)
target_link_libraries(render_submit_bench PRIVATE engine_runtime)
set_target_properties(render_submit_bench PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
# 100 animated characters, colour + shadow (WO-053): frame time and bone bytes
# uploaded, before and after bone maps. Not a test: numbers.
add_executable(skinned_bench skinned_bench.cpp)
target_link_libraries(skinned_bench PRIVATE engine_runtime)
set_target_properties(skinned_bench PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
# What loading a cooked scene costs (WO-091): 50 000 entities through the real
# cooker and SceneService, Noop backend. Not a test: before/after numbers.
if(TARGET engine_cooking)
add_executable(scene_load_bench scene_load_bench.cpp)
target_link_libraries(scene_load_bench PRIVATE engine_runtime engine_cooking)
set_target_properties(scene_load_bench PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endif()

# BUG-0118: CLI tools given bad input refuse it with a message and an exit
# code: no abort, no hang, nothing of the caller's deleted. Here, at the end,
# so every tool target exists by now (the fuzzers are defined late).
set(_bad_input_tools)
foreach(_t engine_cook engine_build engine_project engine_module_probe scene_resave profiler_frames
           engine_player fuzz_take_decode fuzz_cube_lut sim_profile engine_cook_worker import_digest)
    if(TARGET ${_t})
        list(APPEND _bad_input_tools $<TARGET_FILE:${_t}>)
    endif()
endforeach()
string(JOIN "|" _bad_input_tools ${_bad_input_tools})
add_test(NAME cli_bad_input_test
         COMMAND ${CMAKE_COMMAND} "-DTOOLS=${_bad_input_tools}"
                 -DWORK=${CMAKE_BINARY_DIR}/cli_bad_input_work
                 -DABI_GATE_DIR=${CMAKE_BINARY_DIR}/abi_gate
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_bad_input_test.cmake)
set_tests_properties(cli_bad_input_test PROPERTIES LABELS unit TIMEOUT 600)

# Hostile Lua scripts, one process each (scripts/script_torture.py). On every OS:
# what the runner asks of one is in scripts/torture_proc.py (WO-157).
add_executable(script_torture_host torture/script_torture_host.cpp)
target_link_libraries(script_torture_host PRIVATE engine_capi)
target_include_directories(script_torture_host PRIVATE ${CMAKE_SOURCE_DIR}/src)
set_target_properties(script_torture_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
if(Python3_EXECUTABLE)
    set(_torture_args --check)
    if(ENGINE_SANITIZE)
        list(APPEND _torture_args --asan)
    endif()
    if(ENGINE_SANITIZE MATCHES "thread")
        list(APPEND _torture_args --tsan)
    endif()
    # Four tests of every fourth script, two at a time each, so ctest runs
    # them beside the rest of the suite instead of one 190 s test (420 s under
    # TSan) holding the queue.
    foreach(_shard 1 2 3 4)
        add_test(NAME script_torture_${_shard}of4
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/script_torture.py
                         $<TARGET_FILE:script_torture_host> ${_torture_args} -j 2 --shard ${_shard}/4)
        set_tests_properties(script_torture_${_shard}of4 PROPERTIES LABELS unit TIMEOUT 600 PROCESSORS 2)
        if(ENGINE_SANITIZE OR WIN32)   # one script may take LONGEST_SANITIZED or LONGEST_WINDOWS (480 s) by itself
            set_tests_properties(script_torture_${_shard}of4 PROPERTIES TIMEOUT 1200)
        endif()
    endforeach()
endif()

# Hostile C and C++ against the C API, one process each (scripts/native_torture.py).
add_executable(native_torture_host torture/native_torture_host.cpp)
target_link_libraries(native_torture_host PRIVATE engine_capi)
set_target_properties(native_torture_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
if(Python3_EXECUTABLE)
    set(_native_args --check)
    if(ENGINE_SANITIZE)
        list(APPEND _native_args --sanitized)
    endif()
    add_test(NAME native_torture
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/native_torture.py
                     $<TARGET_FILE:native_torture_host> ${_native_args})
    set_tests_properties(native_torture PROPERTIES LABELS unit TIMEOUT 1200 PROCESSORS 4)
endif()

# Absurd and exotic use of the job system and the kit API over it, one process
# per case, through the same runner (tests/torture/jobs_torture_host.cpp).
add_executable(jobs_torture_host torture/jobs_torture_host.cpp)
target_link_libraries(jobs_torture_host PRIVATE engine_runtime)
set_target_properties(jobs_torture_host PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
if(Python3_EXECUTABLE)
    add_test(NAME jobs_native_torture
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/native_torture.py
                     $<TARGET_FILE:jobs_torture_host> ${_native_args})
    set_tests_properties(jobs_native_torture PROPERTIES LABELS unit TIMEOUT 1200 PROCESSORS 4)
    # Again on a pool of 2 workers and the caller, a CI runner's size: the
    # chunks parallelFor makes depend on the pool, and a case only ever run on
    # a big one hid a bug in itself until CI (BUG-0244).
    add_test(NAME jobs_native_torture_small_pool
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/native_torture.py
                     $<TARGET_FILE:jobs_torture_host> ${_native_args})
    set_tests_properties(jobs_native_torture_small_pool PROPERTIES LABELS unit TIMEOUT 1200 PROCESSORS 4
                         ENVIRONMENT "JOBS_TORTURE_WORKERS=2")
endif()

# Lua and the components a kit registered through the C API (WO-110).
add_executable(lua_components_test lua_components_test.cpp)
target_link_libraries(lua_components_test PRIVATE engine_capi)
set_target_properties(lua_components_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_test(NAME lua_components_test COMMAND lua_components_test)
set_tests_properties(lua_components_test PROPERTIES LABELS unit TIMEOUT 120)

# What a kit reads of the player's input, and when (WO-111 step 3).
add_executable(eng_input_test eng_input_test.cpp)
target_link_libraries(eng_input_test PRIVATE engine_capi)
set_target_properties(eng_input_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_test(NAME eng_input_test COMMAND eng_input_test)
set_tests_properties(eng_input_test PROPERTIES LABELS unit TIMEOUT 120)

# An engine component grows and an older kit keeps working (WO-111 step 4).
add_executable(eng_growth_test eng_growth_test.cpp)
target_link_libraries(eng_growth_test PRIVATE engine_capi)
set_target_properties(eng_growth_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_test(NAME eng_growth_test COMMAND eng_growth_test)
set_tests_properties(eng_growth_test PROPERTIES LABELS unit TIMEOUT 120)

# BUG-0151, 0152
add_executable(eng_two_worlds_test eng_two_worlds_test.cpp)
target_link_libraries(eng_two_worlds_test PRIVATE engine_capi)
set_target_properties(eng_two_worlds_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_test(NAME eng_two_worlds_test COMMAND eng_two_worlds_test)
set_tests_properties(eng_two_worlds_test PROPERTIES LABELS unit TIMEOUT 120)
# The Last Rotor as a project's kit, played as the editor plays it (WO-126
# step 1): the game's module built as a shared library from the sample's own
# sources (samples/last_rotor, configured after this file: the generator
# expression and the dependency resolve once both exist).
# The game's window as project data, and the Game View's fit (game_screen.h).
engine_test(game_screen_test LIB engine_capi)
target_include_directories(game_screen_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
# engine_test skips a test whose dev library is absent (no engine_cooking under
# ENGINE_WITH_SOURCE_IMPORTERS=OFF), so the lines after it need the target.
if(ENGINE_BUILD_SAMPLES AND TARGET engine_cooking)
    engine_test(last_rotor_kit_test LIB engine_capi engine_cooking)
    target_include_directories(last_rotor_kit_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/samples/last_rotor/src)
    target_compile_definitions(last_rotor_kit_test PRIVATE LAST_ROTOR_KIT="$<TARGET_FILE:last_rotor_kit>")
    add_dependencies(last_rotor_kit_test last_rotor_kit)
    # Recorded sessions of the game, replayed: a bug report's take becomes a
    # test by being put in that folder (WO-143).
    engine_test(last_rotor_take_test LIB engine_capi)
    target_include_directories(last_rotor_take_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/samples/last_rotor/src)
    target_compile_definitions(last_rotor_take_test PRIVATE LAST_ROTOR_KIT="$<TARGET_FILE:last_rotor_kit>"
        LAST_ROTOR_TAKES="${CMAKE_SOURCE_DIR}/samples/last_rotor/takes")
    add_dependencies(last_rotor_take_test last_rotor_kit)
    # Play from Here and from Selection, through the editor's session (WO-126).
    engine_test(editor_play_from_test LIB engine_capi engine_cooking editor_core)
    target_include_directories(editor_play_from_test PRIVATE ${CMAKE_SOURCE_DIR}/src ${CMAKE_SOURCE_DIR}/samples/last_rotor/src)
    target_compile_definitions(editor_play_from_test PRIVATE LAST_ROTOR_KIT="$<TARGET_FILE:last_rotor_kit>"
        LAST_ROTOR_PROJECT="${CMAKE_SOURCE_DIR}/samples/last_rotor/project")
    add_dependencies(editor_play_from_test last_rotor_kit)
endif()

# ── Windows: every test says what it did, and never waits for a click ────────
# Each executable made here gets support/win_test_init.cpp: stdout unbuffered
# and the CRT's assert/abort reports on stderr, not in a modal dialog. Without
# it a crash on the Windows legs was a silent 120 s timeout (WO-157).
if(WIN32)
    get_property(_test_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_t IN LISTS _test_targets)
        get_target_property(_type ${_t} TYPE)
        if(_type STREQUAL "EXECUTABLE")
            target_sources(${_t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/support/win_test_init.cpp)
        endif()
    endforeach()
endif()

# ── The long tests first ──────────────────────────────────────────────────────
# A CI machine starts with no Testing/Temporary/CTestCostData.txt, so ctest
# ran tests in the order they are registered, and the longest are registered
# last: the torture shards started at test 280 of 283 and ran on alone. TSan's
# unit lane took 28 min for 45 min of tests on 3 slots (CI run 49449081891).
# COST (seconds, as measured under TSan there) orders them first; ctest uses it
# only where it has no measured time of its own, as on CI.
foreach(_costly IN ITEMS
        "script_torture_1of4:300" "script_torture_2of4:300" "script_torture_3of4:300"
        "script_torture_4of4:300" "render_list_torture_test:230" "determinism_gate_gating:275"
        "native_torture:100" "player_has_no_cook_stack:70" "cli_bad_input_test:50"
        "eng_api_misuse_test:45" "jobs_native_torture:45" "jobs_native_torture_small_pool:45"
        "guide_kit_steps:40" "eng_renderer_contract_window_torture_test:30" "jobs_lifecycle_test:25")
    string(REPLACE ":" ";" _pair "${_costly}")
    list(GET _pair 0 _name)
    list(GET _pair 1 _cost)
    if(TEST ${_name})
        set_tests_properties(${_name} PROPERTIES COST ${_cost})
    endif()
endforeach()
