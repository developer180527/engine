# ── engine_runtime — the engine SDK as a static library ─────────────────────
# Everything a game needs WITHOUT the editor: ECS world + content registries,
# renderer (bgfx), animation, async asset loading, importers, cook pipeline,
# audio/physics/scripting plugin backends. No ImGui, no editor code.

# bgfx's shader tools (bgfx_compile_shaders) are only for the owner's sandbox
# now (ENGINE_EXPERIMENT_LIBGUI); the engine's shaders are Slang (WO-147).
if(BGFX_BUILD_TOOLS)
    include(${CMAKE_SOURCE_DIR}/third_party/bgfx.cmake/cmake/bgfxToolUtils.cmake)
endif()
include(${CMAKE_SOURCE_DIR}/cmake/EngineSlang.cmake)   # slangc, pinned (DR-0013)

# bgfx's shader container written from Slang's SPIR-V (WO-147): the library is
# the cooker's too; slang_bgfx is the build's step (engine_slang_bgfx_shader).
# SPIRV-Cross is bgfx's vendored copy (reflection, and Metal's MSL), only the
# parts used, built as bgfx.cmake builds it: exceptions as assertions.
set(_spvc ${CMAKE_SOURCE_DIR}/third_party/bgfx/3rdparty/spirv-cross)
add_library(engine_spirv_cross STATIC
    ${_spvc}/spirv_cfg.cpp ${_spvc}/spirv_cross.cpp ${_spvc}/spirv_cross_parsed_ir.cpp
    ${_spvc}/spirv_parser.cpp ${_spvc}/spirv_glsl.cpp ${_spvc}/spirv_msl.cpp)
target_include_directories(engine_spirv_cross SYSTEM PUBLIC ${_spvc})
target_compile_definitions(engine_spirv_cross PUBLIC SPIRV_CROSS_EXCEPTIONS_TO_ASSERTIONS)
add_library(engine_bgfx_container STATIC assets/cookers/shader/bgfx_container.cpp)
target_include_directories(engine_bgfx_container PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(engine_bgfx_container PRIVATE engine_spirv_cross)
add_executable(slang_bgfx tools/slang_bgfx.cpp)
target_link_libraries(slang_bgfx PRIVATE engine_bgfx_container)

# The Windows generation a shipped game is built for: engine_build passes it
# from the windows profile's min OS (WO-127, build-pipeline.md §3). Empty in a
# development build, which takes the SDK's default.
set(ENGINE_WIN32_WINNT "" CACHE STRING "_WIN32_WINNT for the engine's own code (engine_build sets it)")
if(WIN32 AND ENGINE_WIN32_WINNT)
    add_compile_definitions(_WIN32_WINNT=${ENGINE_WIN32_WINNT} WINVER=${ENGINE_WIN32_WINNT})
endif()

# ── Shaders — compiled to embeddable headers, consumed by the renderer ──────
set(SHADER_OUTPUT_DIR "${CMAKE_BINARY_DIR}/shaders")

# bgfx's programs from Slang (WO-147): one entry point each, for this
# platform's backend (cmake/EngineSlang.cmake), from shaders/bgfx/ and the
# modules it imports, which wgpu's shaders import too.
set(ENGINE_BGFX_SLANG_MODULES
    ${CMAKE_SOURCE_DIR}/shaders/colour.slang
    ${CMAKE_SOURCE_DIR}/shaders/output_pass.slang
    ${CMAKE_SOURCE_DIR}/shaders/surface.slang
    ${CMAKE_SOURCE_DIR}/shaders/bgfx/varyings.slang
    ${CMAKE_SOURCE_DIR}/shaders/bgfx/skin.slang)
set(ENGINE_BGFX_SHADER_HEADERS "")
foreach(_p vs_triangle vs_instanced vs_skinned vs_shadow vs_shadow_instanced vs_shadow_skinned
           vs_line vs_output fs_triangle fs_shadow fs_line fs_output)
    string(SUBSTRING ${_p} 0 1 _stage)
    engine_slang_bgfx_shader(${CMAKE_SOURCE_DIR}/shaders/bgfx/${_p}.slang main ${_stage} ${_p}
        ${SHADER_OUTPUT_DIR} ENGINE_BGFX_SHADER_HEADERS DEPENDS ${ENGINE_BGFX_SLANG_MODULES})
endforeach()

# A target for what depends on the built-in programs without linking the
# runtime (slang_shader_cook_test compares a cook with them).
add_custom_target(engine_bgfx_shaders DEPENDS ${ENGINE_BGFX_SHADER_HEADERS})
set(ENGINE_SHADER_SOURCES ${ENGINE_BGFX_SHADER_HEADERS})

# ── engine_core — GPU-free layer ─────────────────────────────────────────────
# Pure-CPU code: memory, the tick command record, project scaffolding,
# single-header decoders. No bgfx, no GLFW, no window, and (WO-017) no cook
# stack: that is engine_cooking, below.
# The cook stack's sources (Assimp cookers/importers) — compiled only in
# dev trees. ENGINE_WITH_SOURCE_IMPORTERS=OFF is the shipping posture: a
# fully-cooked runtime that never parses FBX and never links Assimp.
if(ENGINE_WITH_SOURCE_IMPORTERS)
    set(ENGINE_COOKER_SOURCES
        assets/cookers/mesh/mesh_cooker.cpp
        assets/cookers/mesh/decimate.cpp
        assets/cookers/mesh/cook_common.cpp
        assets/cookers/mesh/mesh_backend.cpp
        assets/cookers/mesh/bone_maps.cpp
        assets/cookers/clip/clip_cook.cpp   # animation-only sources cook to a clip (WO-016)
        assets/import/frontend_cgltf.cpp
        assets/import/frontend_assimp.cpp
        assets/anim_from_scene.cpp     # ImportedScene skeletons/clips -> anim (WO-015)
        assets/clip_source.cpp         # ClipLibrary's source reader (WO-015)
        # The single-header decoders. Only the cook stack parses glTF or
        # decodes a source image since WO-018: the runtime reads cooked bytes.
        assets/importers/stb_impl.cpp
        assets/importers/cgltf_impl.cpp
        assets/cookers/scene/scene_cooker.cpp
        assets/cookers/texture/texture_cooker.cpp
        assets/cookers/texture/texture_encode.cpp
        assets/cookers/cook_service.cpp
        # Shader cooking — one concern per TU (src/assets/cookers/shader/info.md).
        # No bgfx: slangc runs as a child process, and bgfx's container is
        # engine_bgfx_container (bgfx's headers and SPIRV-Cross, no device).
        assets/cookers/shader/shader_manifest.cpp
        assets/cookers/shader/shader_reflect.cpp
        assets/cookers/shader/shader_verify.cpp
        assets/cookers/shader/slangc_invoke.cpp
        assets/cookers/shader/slang_reflect.cpp
        assets/cookers/shader/shader_cooker.cpp
        # Material cooking — resolves authored values against a shader's
        # declared interface (src/assets/cookers/material/info.md).
        assets/cookers/material/material_manifest.cpp
        assets/cookers/material/material_resolve.cpp
        assets/cookers/material/material_cooker.cpp
        # Packaging closure — what a dist must contain. In engine_cooking (not the
        # engine_build TU) so it can be tested; see its header for the
        # shipped-untextured bug that motivated extracting it. NOT named
        # "build/": .gitignore's unanchored `build/` matches at any depth and
        # silently excluded the whole directory from the repo.
        tools/packaging/package_closure.cpp
        # The build pipeline's policy and checks (WO-127): profiles, a
        # project's build settings, what a finished binary needs, and packs.
        tools/packaging/platform_profile.cpp
        tools/packaging/binary_inspect.cpp
        tools/packaging/pack_writer.cpp
        tools/packaging/build_layout.cpp
        # Texture targets: which block family this cook is for, and the EAC
        # encoder bimg does not have (ETC2 alpha + RG11 normals).
        assets/cookers/texture/texture_target.cpp
        assets/cookers/texture/texture_eac.cpp
        # Fast CPU block compression (rgbcx BC1/3/5 + bc7enc BC7) — offline only
        ${CMAKE_SOURCE_DIR}/third_party/bc7enc/rgbcx.cpp
        ${CMAKE_SOURCE_DIR}/third_party/bc7enc/bc7enc.cpp)
else()
    set(ENGINE_COOKER_SOURCES "")
    message(STATUS "engine: SHIPPING posture — Assimp/cookers compiled out; "
                   "dev-only targets skipped")
endif()

# The job system (src/core/jobs/jobs.h) has one backend, the engine's own
# work-stealing scheduler (jobs_native.cpp). enkiTS, the one before it, was
# removed on 2026-11-14 (WO-079); a stale ENGINE_JOBS_BACKEND=enkits cache entry
# is refused rather than silently ignored.
if(DEFINED ENGINE_JOBS_BACKEND AND NOT ENGINE_JOBS_BACKEND STREQUAL "native")
    message(FATAL_ERROR "ENGINE_JOBS_BACKEND=${ENGINE_JOBS_BACKEND}: enkiTS was removed (WO-079); "
                        "delete the cache entry (cmake -U ENGINE_JOBS_BACKEND)")
endif()

# ── engine_crmath — one answer for sin, pow and the rest, on every machine ───
# CORE-MATH (third_party/core-math) is correctly rounded, so every platform
# gets the same bits; cr_libm.c puts the C library's names on it, and the
# library is linked WHOLE into everything that links engine_core, so those
# names win over the system's in every call, vendored code's included
# (WO-118, DR-0044). It needs GCC or Clang: unsigned __int128 and GCC builtins.
file(GLOB _crmath_src CONFIGURE_DEPENDS
     ${CMAKE_SOURCE_DIR}/third_party/core-math/src/binary32/*/*.c
     ${CMAKE_SOURCE_DIR}/third_party/core-math/src/binary64/*/*.c)
if(MSVC)
    # MSVC cannot compile it, so clang-cl (Visual Studio's "C++ Clang tools"
    # component) builds it into plain objects that MSVC's linker takes.
    # Required: without it a Windows cook gets the UCRT's answers and differs
    # from every other machine sharing the cache.
    get_filename_component(_vctools "${CMAKE_CXX_COMPILER}/../../../../../.." ABSOLUTE)  # VC/Tools
    if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM64")
        set(_crm_target aarch64-pc-windows-msvc)
        set(_crm_llvm "${_vctools}/Llvm/ARM64/bin")
    else()
        set(_crm_target x86_64-pc-windows-msvc)
        set(_crm_llvm "${_vctools}/Llvm/x64/bin")
    endif()
    find_program(ENGINE_CLANG_CL clang-cl HINTS "${_crm_llvm}" "${_vctools}/Llvm/bin"
                 "$ENV{ProgramFiles}/LLVM/bin" REQUIRED)
    set(_crm_objs)
    foreach(_s IN LISTS _crmath_src ITEMS ${CMAKE_CURRENT_SOURCE_DIR}/core/math/cr_libm.c)
        get_filename_component(_n "${_s}" NAME_WE)
        set(_o "${CMAKE_CURRENT_BINARY_DIR}/crmath/${_n}.obj")
        # /Zl: no default-library directive, so the CRT is whatever the
        # engine's targets pick (/MD or /MDd).
        add_custom_command(OUTPUT "${_o}"
            COMMAND "${ENGINE_CLANG_CL}" --target=${_crm_target} /nologo /c /O2 /Zl /w
                    /clang:-ffp-contract=off /clang:-std=gnu11 "/Fo${_o}" "${_s}"
            DEPENDS "${_s}" VERBATIM)
        list(APPEND _crm_objs "${_o}")
    endforeach()
    add_library(engine_crmath STATIC ${_crm_objs})
    set_target_properties(engine_crmath PROPERTIES LINKER_LANGUAGE C)
    set(_crmath_whole "LINKER:/WHOLEARCHIVE:$<TARGET_FILE:engine_crmath>")
else()
    add_library(engine_crmath STATIC ${_crmath_src} core/math/cr_libm.c)
    set_target_properties(engine_crmath PROPERTIES
        C_STANDARD 11 C_EXTENSIONS ON POSITION_INDEPENDENT_CODE ON)
    # Optimized in every configuration (a correctly rounded answer does not
    # depend on it); vendored, so its warnings are not ours.
    target_compile_options(engine_crmath PRIVATE -O2 -w)
    if(APPLE)
        set(_crmath_whole "LINKER:-force_load,$<TARGET_FILE:engine_crmath>")
    else()
        set(_crmath_whole "LINKER:--whole-archive,$<TARGET_FILE:engine_crmath>,--no-whole-archive")
    endif()
endif()

# zstd (third_party/zstd, a submodule): packs compress each entry with it
# (WO-128). Compiled into the targets that use it, as tlsf is, so the SDK
# bundles no new archive: the decompressor into engine_core (every player), the
# compressor into engine_cooking (tools only, never shipped). No assembly: the
# x86-64 Huffman kernel is a .S, and the C path is what every platform builds.
set(_zstd ${CMAKE_SOURCE_DIR}/third_party/zstd/lib)
set(ENGINE_ZSTD_DECOMPRESS_SOURCES
    ${_zstd}/common/debug.c ${_zstd}/common/entropy_common.c ${_zstd}/common/error_private.c
    ${_zstd}/common/fse_decompress.c ${_zstd}/common/xxhash.c ${_zstd}/common/zstd_common.c
    ${_zstd}/decompress/huf_decompress.c ${_zstd}/decompress/zstd_ddict.c
    ${_zstd}/decompress/zstd_decompress.c ${_zstd}/decompress/zstd_decompress_block.c)
set(ENGINE_ZSTD_COMPRESS_SOURCES
    ${_zstd}/compress/fse_compress.c ${_zstd}/compress/hist.c ${_zstd}/compress/huf_compress.c
    ${_zstd}/compress/zstd_compress.c ${_zstd}/compress/zstd_compress_literals.c
    ${_zstd}/compress/zstd_compress_sequences.c ${_zstd}/compress/zstd_compress_superblock.c
    ${_zstd}/compress/zstd_double_fast.c ${_zstd}/compress/zstd_fast.c ${_zstd}/compress/zstd_lazy.c
    ${_zstd}/compress/zstd_ldm.c ${_zstd}/compress/zstd_opt.c ${_zstd}/compress/zstd_preSplit.c)
# Vendored, and decompression is on the load path: optimised in every build.
set_source_files_properties(${ENGINE_ZSTD_DECOMPRESS_SOURCES} ${ENGINE_ZSTD_COMPRESS_SOURCES} PROPERTIES
    COMPILE_DEFINITIONS "ZSTD_DISABLE_ASM=1;XXH_NAMESPACE=ZSTD_"
    COMPILE_OPTIONS "$<$<C_COMPILER_ID:Clang,AppleClang,GNU>:-O2>")

add_library(engine_core STATIC
    # NO cook stack here (WO-017): the cookers, import front ends and encoders
    # are the engine_cooking library below, and engine_core links none of them.

    # Project management — scaffolding new projects (canonical v2 layout)
    project/project_scaffold.cpp
    # Which provider fills each kind for a target (WO-086). Here, not in the
    # runtime, because engine_build runs it too; a shipped player never calls it.
    project/provider_resolve.cpp

    # The tick command record: what the simulation was TOLD to do, separate
    # from the state it produced. In engine_core, not engine_runtime, because
    # it has no runtime dependency and a server, a replay tool or a netcode
    # client needs it without the frame loop (runtime/sim_command.h).
    runtime/sim_command.cpp
    runtime/move_compose.cpp
    runtime/sim_intent.cpp
    runtime/take.cpp

    # Memory manager (2MB blocks + TLSF tagged heaps) and the counting/routing
    # global new/delete that feeds it
    core/memory/mem.cpp
    core/mem_counters.cpp
    core/global_new.cpp    # the global operator new/delete; libeng defines its own
    # The job system. In engine_core, with memory: both are what every other
    # part stands on, and a tool that links only engine_core (the cooker) gets
    # the same pool as the runtime. It was compiled into engine_runtime while
    # living in src/core.
    core/jobs/jobs_shared.cpp
    core/jobs/jobs_native.cpp
    # The engine's only door to the OS (WO-021, audit rule OS-02): each family
    # file compiles to nothing off its own OS; port.cpp fails an OS with none.
    core/os/posix.cpp
    core/os/apple.cpp
    core/os/linux.cpp
    core/os/win32.cpp
    core/os/port.cpp
    core/thread_stack.cpp    # runWithStack, over os::startThread
    core/assetlib_log.cpp  # assetlib's log hook, into elog (WO-117)
    # Content: packs and the mount every runtime read goes through (WO-128).
    core/content/pack_reader.cpp
    core/content/content_mount.cpp
    core/content/user_folder.cpp
    ${CMAKE_SOURCE_DIR}/third_party/tlsf/tlsf.c
    ${ENGINE_ZSTD_DECOMPRESS_SOURCES}
)

target_include_directories(engine_core PRIVATE ${CMAKE_SOURCE_DIR}/third_party/zstd/lib)
target_include_directories(engine_core PUBLIC
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/core
    ${CMAKE_CURRENT_SOURCE_DIR}/components
    ${CMAKE_CURRENT_SOURCE_DIR}/render
    ${CMAKE_SOURCE_DIR}/third_party/nlohmann
    ${CMAKE_SOURCE_DIR}/third_party/cgltf
    ${CMAKE_SOURCE_DIR}/third_party/stb
    ${CMAKE_SOURCE_DIR}/third_party/tlsf
    ${CMAKE_SOURCE_DIR}/third_party/bx/include   # bx math (skeleton types in the cooker)
)

target_link_libraries(engine_core PUBLIC
    assetlib
    Threads::Threads                      # the job system's workers
    ozz_animation ozz_animation_offline   # skinned-mesh cooker (skeleton/clip archives)
)
if(TARGET engine_crmath)
    target_link_libraries(engine_core PUBLIC engine_crmath)
    target_link_options(engine_core INTERFACE "${_crmath_whole}")
endif()
# The main thread's stack is the executable's, set when it is linked: 8 MB on
# Linux and macOS, 1 MB on Windows unless asked. Every thread the engine starts
# gets 8 MB (core/thread_start.h, kStackBytes), so every program on the engine
# asks for 8 MB on Windows too. Lua's deep C recursion and a job chain waiting
# 2000 deep overflowed a Windows main thread and nothing else (WO-157).
if(WIN32)
    set(_main_stack "$<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:")
    if(MSVC)
        target_link_options(engine_core INTERFACE "${_main_stack}/STACK:8388608>")
    else()
        target_link_options(engine_core INTERFACE "${_main_stack}LINKER:--stack,8388608>")
    endif()
endif()
# Same policy for the single-header decode/parse TUs: stb decodes 4K PNGs,
# cgltf parses GLB buffers — both byte-at-a-time loops that crawl at -O0,
# both vendored code with no engine symbols to debug.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang|GNU")
    set_source_files_properties(
        assets/importers/stb_impl.cpp
        assets/importers/cgltf_impl.cpp
        PROPERTIES COMPILE_OPTIONS "-O2")
elseif(MSVC)
    # See the note above: /O2 conflicts with Debug's /RTC1 (D8016), so this is
    # non-Debug only.
    set_source_files_properties(
        assets/importers/stb_impl.cpp
        assets/importers/cgltf_impl.cpp
        PROPERTIES COMPILE_OPTIONS "$<$<NOT:$<CONFIG:Debug>>:/O2>")
endif()
target_compile_definitions(engine_core PUBLIC
    BX_CONFIG_DEBUG=$<IF:$<CONFIG:Debug>,1,0>   # bx headers (cooker skeleton types)
    # Whether this tree builds the cook stack at all (engine_cooking).
    # engine_build reads it; the runtime does not.
    ENGINE_WITH_SOURCE_IMPORTERS=$<BOOL:${ENGINE_WITH_SOURCE_IMPORTERS}>
)

add_library(engine::core ALIAS engine_core)

# ── engine_cooking — the cook stack, as a library boundary (WO-017) ──────────
# The cookers, the import front ends (Assimp, cgltf -> ImportedScene), the
# texture encoders and the packaging closure. GPU-free, so the cook CLI and the
# out-of-process worker link it without a renderer. Only dev trees build it.
#
# It used to be part of engine_core, which linked Assimp and the encoders
# PUBLIC, so every runtime carried the whole cook stack, engine_player
# included: the split was a build setting (ENGINE_WITH_SOURCE_IMPORTERS), not
# a boundary. Now engine_core and engine_runtime link none of it, and the
# player cannot reach it by construction. `player_has_no_cook_stack` checks
# the binary.
#
# Named engine_cooking because `engine_cook` is already the CLI executable.
if(ENGINE_WITH_SOURCE_IMPORTERS)
    add_library(engine_cooking STATIC ${ENGINE_COOKER_SOURCES} ${ENGINE_ZSTD_COMPRESS_SOURCES})
    target_include_directories(engine_cooking PRIVATE ${CMAKE_SOURCE_DIR}/third_party/zstd/lib)
    target_link_libraries(engine_cooking PUBLIC engine_core assimp)
    # BC1/3/5/7 texture encoding (texture_encode.cpp) via vendored
    # rgbcx/bc7enc. Offline-only: shipped runtimes read blocks, never encode.
    # (Replaced bimg_encode: squish cluster-fit was ~6.5s per 4K BC1 and
    # nvtt AVPCL BC7 was exhaustive-minutes; rgbcx does the same 4K in ~100s
    # of ms at equal-or-better quality.)
    target_include_directories(engine_cooking PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/bc7enc)
    # ASTC + ETC2 come from bimg, which already vendors ARM's astc-encoder and
    # an ETC2 encoder for bgfx — so the mobile texture targets needed no new
    # dependency, only this target. BC stays on rgbcx/bc7enc: bimg's BC path is
    # squish cluster-fit, which is the ~6.5s-per-4K encoder this engine replaced.
    # Offline only, and inside the ENGINE_WITH_SOURCE_IMPORTERS branch, so a
    # shipped player links no encoder of any kind.
    # bimg (not just bimg_encode): image_encode.cpp calls back into bimg's core
    # for getBlockInfo/imageConvert/imageAlloc. engine_runtime already linked bimg
    # so the editor was fine, and engine_cook_worker — the out-of-process cook
    # path, which links the cook stack WITHOUT the runtime — was the target
    # that failed. Worth remembering that the worker is the build that catches
    # engine_cooking's real dependency surface.
    target_link_libraries(engine_cooking PRIVATE bimg_encode bimg)
    target_include_directories(engine_cooking PRIVATE
        ${CMAKE_SOURCE_DIR}/third_party/bimg/include)
    target_link_libraries(engine_cooking PRIVATE engine_bgfx_container)
    # Shaders (DR-0013) cook through slangc, fetched and version-checked by
    # cmake/EngineSlang.cmake; ENGINE_SLANGC in the environment overrides.
    target_compile_definitions(engine_cooking PRIVATE ENGINE_SLANGC_PATH="${ENGINE_SLANGC}")
    # librhi's shaders/, the include path a librhi shader's imports resolve on
    # (rhi.bindless, rhi.indirect; WO-090), where the submodule is checked out.
    if(EXISTS ${CMAKE_SOURCE_DIR}/third_party/librhi/shaders/rhi/bindless.slang)
        target_compile_definitions(engine_cooking PRIVATE
            ENGINE_LIBRHI_SHADER_DIR="${CMAKE_SOURCE_DIR}/third_party/librhi/shaders")
    endif()
    # The engine's own default assets (shaders today, default materials later).
    # CookService scans this as a SECOND asset root so engine defaults cook into
    # each project's .cache — no new packaging concept, and the DDC dedups the
    # work across projects since the sources are byte-identical. $ENGINE_ASSETS
    # overrides; absent is normal in a shipped dist, where the cooked output
    # already travelled inside .cache.
    target_compile_definitions(engine_cooking PRIVATE
        ENGINE_DEFAULT_ASSETS_DIR="${CMAKE_SOURCE_DIR}/shaders")
    # Block encoders + mip filter are hot inner loops over gigapixels; at
    # Debug -O0 they dominate cook time 5-10x. They're deterministic vendored
    # codecs nobody steps through with the engine — always optimize them.
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang|GNU")
        set_source_files_properties(
            ${CMAKE_SOURCE_DIR}/third_party/bc7enc/rgbcx.cpp
            ${CMAKE_SOURCE_DIR}/third_party/bc7enc/bc7enc.cpp
            assets/cookers/texture/texture_encode.cpp
            assets/cookers/texture/texture_eac.cpp
            PROPERTIES COMPILE_OPTIONS "-O2")
    elseif(MSVC)
        # NOT applied in Debug: MSVC's Debug config carries /RTC1, and
        # `/RTC1 /O2` is a hard command-line error (D8016). These are per-SOURCE
        # pins inside engine_cooking, so /RTC1 cannot be stripped for them alone
        # without disarming Debug checks for the entire library — and silently
        # weakening checks across the engine is a worse trade than a slower
        # Windows Debug cook.
        # Consequence: a Debug cook on Windows is ~8x slower than on
        # Clang/GNU. The fix, when that bites, is to move these TUs into their
        # own static library and strip /RTC1 in that scope — exactly what
        # modules/assetlib/third_party/sqlite3/CMakeLists.txt does.
        set_source_files_properties(
            ${CMAKE_SOURCE_DIR}/third_party/bc7enc/rgbcx.cpp
            ${CMAKE_SOURCE_DIR}/third_party/bc7enc/bc7enc.cpp
            assets/cookers/texture/texture_encode.cpp
            assets/cookers/texture/texture_eac.cpp
            PROPERTIES COMPILE_OPTIONS "$<$<NOT:$<CONFIG:Debug>>:/O2>")
    endif()
    add_library(engine::cooking ALIAS engine_cooking)
endif()

# ── engine_runtime — the full game SDK ───────────────────────────────────────
# Public API surface: include/engine/*.h umbrella headers. Everything under
# src/ is implementation detail unless re-exported there.
# ── Window backend selection (ENGINE_WINDOW_BACKEND, root CMakeLists) ────────
# Only the chosen backend's TU is compiled: the other one's library isn't
# necessarily even available. platform_factory.cpp resolves the choice.
#
# window_ops_*.cpp rides along with its matching IPlatform: they are the same
# choice made twice — one models the single window a game has, the other the
# many windows a TOOL has. Keeping them in one branch is what stops a build
# pairing a GLFW platform with an SDL window seam.
#
# These moved here from src/editor/. Multi-window support had been an
# ImGui-editor privilege, so any other host — Qt, a Rust tool, a custom
# launcher — had to reinvent it against GLFW or SDL directly, which is exactly
# the coupling the SDK exists to prevent.
if(ENGINE_WINDOW_BACKEND STREQUAL "sdl3")
    set(ENGINE_PLATFORM_SOURCES
        runtime/platform/sdl3_platform.cpp
        runtime/platform/window_ops_sdl3.cpp)
else()
    set(ENGINE_PLATFORM_SOURCES
        runtime/platform/glfw_platform.cpp
        runtime/platform/window_ops_glfw.cpp)
endif()

# Title-bar suppression is a WINDOW-SYSTEM concern, not a windowing-LIBRARY
# one: it reaches past GLFW/SDL to the native window, so it is selected by OS
# rather than by backend. Unimplemented platforms link the stub and keep a
# normal title bar (title_bar.h explains why that beats a borderless window).
if(APPLE)
    list(APPEND ENGINE_PLATFORM_SOURCES runtime/platform/title_bar_macos.mm)
    # The editor's menus in the Mac's menu bar (native_menu.h). ARC: it holds
    # Cocoa objects in C++ state.
    list(APPEND ENGINE_PLATFORM_SOURCES runtime/platform/native_menu_macos.mm)
    set_source_files_properties(runtime/platform/native_menu_macos.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    # Colour stage C: EDR needs Cocoa + QuartzCore, so it is ObjC++ too.
    list(APPEND ENGINE_PLATFORM_SOURCES runtime/platform/hdr_surface_macos.mm)
elseif(WIN32)
    # UNVERIFIED — written without a Windows toolchain to compile it against.
    # See the header of that file and docs/process/roadmap.md.
    list(APPEND ENGINE_PLATFORM_SOURCES runtime/platform/title_bar_windows.cpp)
    list(APPEND ENGINE_PLATFORM_SOURCES runtime/platform/native_menu_stub.cpp)   # menus in the window
    list(APPEND ENGINE_PLATFORM_SOURCES runtime/platform/hdr_surface_stub.cpp)
else()
    # Linux/BSD: there is no portable "hide the title bar but keep the window"
    # call (decorations are the compositor's). With SDL3 the window draws its
    # own, as Chrome does, and SDL's hit test hands moves and resizes back to
    # the WM (title_bar_linux_sdl3.cpp). GLFW has no hit test: a normal bar.
    if(ENGINE_WINDOW_BACKEND STREQUAL "sdl3")
        list(APPEND ENGINE_PLATFORM_SOURCES runtime/platform/title_bar_linux_sdl3.cpp)
    else()
        list(APPEND ENGINE_PLATFORM_SOURCES runtime/platform/title_bar_stub.cpp)
    endif()
    list(APPEND ENGINE_PLATFORM_SOURCES runtime/platform/native_menu_stub.cpp)   # menus in the window
    # SDR only (see the stub's header). Colour stage C added this to the Apple
    # and Windows branches and not this one, so every Linux link failed on the
    # three platwin:: HDR symbols from 2026-09-17 until WO-038.
    list(APPEND ENGINE_PLATFORM_SOURCES runtime/platform/hdr_surface_stub.cpp)
endif()

include(${CMAKE_SOURCE_DIR}/cmake/EngineProviders.cmake)

add_library(engine_runtime STATIC
    # Runtime core — platform, frame loop, renderer, services
    runtime/runtime.cpp
    runtime/runtime_boot.cpp
    runtime/provider_registry.cpp
    runtime/runtime_frame.cpp
    runtime/frame_pacer.cpp
    runtime/runtime_sim.cpp
    # The determinism gate's mechanism: a canonical digest of ECS-observable
    # simulation state, plus the classification registry that decides what
    # counts. GPU-free by construction — see tests/sim_purity_check.cpp.
    runtime/sim_hash.cpp
    runtime/sim_classification.cpp
    runtime/frame_stats_channel.cpp
    ${ENGINE_PLATFORM_SOURCES}
    runtime/platform/platform_factory.cpp
    # The asset path's upload seam (G1): gpu.cpp dispatches to the running
    # renderer's backend (render/gpu_backend.h) and names no graphics API;
    # gpu_bgfx.cpp is bgfx's backend. wgpu's is in its provider (WO-146).
    render/gpu.cpp
    render/gpu_bgfx.cpp
    render/renderer.cpp               # pipeline ownership + RenderContext
    # Renderer, one concern per TU (see src/render/info.md).
    render/renderer/device.cpp        # bgfx init/shutdown + Rendering-heap allocator
    render/renderer/d3d12_messages.cpp # ENGINE_GPU_DEBUG: D3D12 errors as they happen
    render/renderer/targets.cpp       # framebuffers + the render* entry points
    render/scene_extractor.cpp        # ECS world -> RenderView (the hot path, every renderer)
    render/renderer/output.cpp        # linear HDR scene -> sRGB display (colour stage A)
    render/renderer/ui.cpp            # a libgui Ui over the backbuffer (WO-067)
    # ForwardPipeline, one concern per TU — it was 812 lines in a header.
    render/pipeline/programs.cpp      # programs, uniforms, shadow RT (onAttach)
    render/pipeline/opaque_pass.cpp   # render(): visible set -> submits
    render/pipeline/shadow_pass.cpp   # renderShadow(): light-space pass
    # Render diagnostics — one concern per TU (see src/render/diag/info.md).
    render/diag/frame_gpu_stats.cpp
    render/diag/gpu_budget.cpp
    # Render machinery — GPU-free, one concern per TU (src/render/world/info.md).
    render/world/frustum.cpp
    render/world/draw_sort.cpp
    render/world/visibility.cpp
    render/world/light_packing.cpp
    render/world/render_scene.cpp     # the retained scene's table + lifetime (P3a)
    # Cooked-shader loading. shader_select is GPU-free (and tested); only
    # shader_library touches bgfx.
    render/shader/shader_select.cpp
    render/shader/shader_library.cpp
    runtime/services/asset_service.cpp
    render/cooked_upload.cpp          # a parsed cooked mesh or texture into the registries (AssetService, forward-bgfx)
    runtime/renderer_host.cpp         # the engine's side of the renderer contract: cooked bytes (WO-099)
    runtime/renderer_driver.cpp       # a frame through an EngRendererProvider: views, extract, present (WO-099)
    runtime/services/scene_service.cpp
    runtime/services/lut_library.cpp   # grading LUTs by path (colour stage B3)
    runtime/services/nav_service.cpp
    # Load by SOURCE path from the COOKED version; an uncooked asset is a cook
    # request (assets/cook_requests.h). No source parsing (WO-018), so it
    # lives in the runtime, not in a dev-only library.
    runtime/services/async_loader/loader.cpp
    runtime/services/async_loader/parse.cpp
    runtime/services/async_loader/upload.cpp
    runtime/scripting/engine_api.cpp
    runtime/scripting/engine_api_table.cpp
    runtime/input/input_manager.cpp

    # Cooked-binary loaders
    assets/loaders/mesh_loader.cpp

    # The build's one list of providers (WO-076). The providers' own sources
    # are added by engine_providers_apply below, only where they are built.
    plugins/stock_providers.cpp

    # Shaders (HEADER_FILE_ONLY — listed to trigger compilation)
    ${ENGINE_SHADER_SOURCES}
)


set_source_files_properties(
    ${ENGINE_SHADER_SOURCES}
    PROPERTIES HEADER_FILE_ONLY TRUE
)

# ── engine_runtime_server — the same engine with no graphics dependency ──────
# G1c step B (docs/contracts/gpu-seam.md). The exit criterion for G1c is "engine_runtime
# links without bgfx for a server target", and this is that target.
#
# A SEPARATE TARGET, NOT AN OPTION, and that is the load-bearing choice. An
# option would mean one build dir produces either the normal engine or the
# server one, so CI proves whichever it happened to configure — and this repo's
# own rule is that a branch nothing builds is a branch that is already broken.
# Both targets build in every configure, so the server build cannot rot silently.
# Unreal makes the same call: TargetType.Server is a target, not a flag.
#
# WHAT IT DROPS, and each one is a TU that names bgfx:
#   render/gpu_bgfx.cpp         bgfx's backend for the seam; gpu.cpp stays and,
#                               with no backend installed, answers headless
#   render/renderer*.cpp        the device, targets, extraction
#   render/pipeline/*.cpp       the forward pipeline's passes
#   render/shader/shader_library.cpp   cooked shader -> GPU program
#   render/diag/frame_gpu_stats.cpp    samples bgfx::getStats
#   async_loader/upload.cpp     the main-thread handle-creation half
#
# WHAT IT KEEPS, because none of it has ever needed a GPU: the whole simulation,
# assets, animation, physics, scripting, jobs, nav, audio — plus render/world/
# (cull, sort, LOD, light packing are pure functions over PODs) and
# render/shader/shader_select.cpp.
#
# WHAT IT STILL LINKS: bx, which is bgfx's MATH library and a separate question
# on its own schedule (docs/rhi/evidence-coupling.md §2.1). Sweeping it into G1
# would have made this four times larger for no headless benefit.
set(ENGINE_SERVER_EXCLUDED
    # The window backend. A server has no windowing library at ALL — on Linux
    # that is the difference between starting on a headless box and failing to
    # load libX11. platform_factory.cpp stays and returns a HeadlessPlatform;
    # window_ops_null.cpp below supplies the per-window seam.
    ${ENGINE_PLATFORM_SOURCES}
    render/gpu_bgfx.cpp
    render/renderer.cpp
    render/renderer/device.cpp
    render/renderer/d3d12_messages.cpp
    render/renderer/targets.cpp
    render/scene_extractor.cpp
    render/renderer/output.cpp
    render/renderer/ui.cpp
    render/pipeline/programs.cpp
    render/pipeline/opaque_pass.cpp
    render/pipeline/shadow_pass.cpp
    render/shader/shader_library.cpp
    render/diag/frame_gpu_stats.cpp
    # The editor's load-by-source-path loader. It reads cooked files and would
    # link here (gpu.cpp answers upload headless), but its job is asking a
    # cooker for what is missing, and a server has no cooker: it loads cooked
    # scenes through SceneService.
    runtime/services/async_loader/loader.cpp
    runtime/services/async_loader/parse.cpp
    runtime/services/async_loader/upload.cpp
)

# Derived from engine_runtime's OWN source list rather than copied. A new TU
# added above is automatically in the server build too, and if it happens to
# name bgfx the server link fails and names it — which is the failure we want,
# rather than two lists drifting apart in silence.
get_target_property(ENGINE_RUNTIME_SOURCES engine_runtime SOURCES)
set(ENGINE_SERVER_SOURCES ${ENGINE_RUNTIME_SOURCES})
foreach(_excluded ${ENGINE_SERVER_EXCLUDED})
    list(REMOVE_ITEM ENGINE_SERVER_SOURCES ${_excluded})
endforeach()
# Shaders are HEADER_FILE_ONLY listings; a server compiles none of them.
foreach(_shader ${ENGINE_SHADER_SOURCES})
    list(REMOVE_ITEM ENGINE_SERVER_SOURCES ${_shader})
endforeach()

add_library(engine_runtime_server STATIC
    ${ENGINE_SERVER_SOURCES}
    # The null halves. Each is the same header with no backend behind it, which
    # is what keeps every caller above identical across the two builds. (The
    # upload seam needs none: gpu.cpp with no backend installed is headless.)
    runtime/platform/window_ops_null.cpp
)

# ── librhi — the second renderer's GPU API, built from source (WO-090) ──────
# Pinned as the submodule third_party/librhi at one commit, moved on purpose
# (its ABI is unfrozen; building it here means header and library cannot
# disagree). Its own tests are off. EXCLUDE_FROM_ALL: nothing is compiled
# until a target links rhi::rhi, so a tree that does not use it pays nothing.
# macOS first, where it is tested; elsewhere it is asked for by hand.
# $ENV{ENGINE_WITH_LIBRHI} sets the default where a job cannot fetch the
# private submodule (CI: .github/actions/submodules writes it).
# Off by default: one renderer until a game needs another (DR-0046); on by
# hand (-DENGINE_WITH_LIBRHI=ON) to work on it.
if(DEFINED ENV{ENGINE_WITH_LIBRHI})
    set(_engine_librhi_default $ENV{ENGINE_WITH_LIBRHI})
else()
    set(_engine_librhi_default OFF)
endif()
option(ENGINE_WITH_LIBRHI "Build librhi (third_party/librhi) for the librhi renderer (WO-090)"
       ${_engine_librhi_default})
if(ENGINE_WITH_LIBRHI)
    if(NOT EXISTS ${CMAKE_SOURCE_DIR}/third_party/librhi/CMakeLists.txt)
        message(FATAL_ERROR "ENGINE_WITH_LIBRHI: third_party/librhi is empty — "
                            "git submodule update --init third_party/librhi, or -DENGINE_WITH_LIBRHI=OFF")
    endif()
    # Plain variables, not cache entries: librhi's option() honours them
    # (CMP0077), and no build tree's cache is rewritten.
    set(RHI_BUILD_TESTS OFF)
    set(RHI_SHARED OFF)
    # librhi checks the SDK for Metal 4, not that the Metal compiler runs; since
    # Xcode 26 that compiler is a separate download, gone after an Xcode update
    # until fetched again, and the build then fails compiling librhi's own
    # kernels. Asked here, so such a Mac builds librhi with the Null backend
    # and says why, instead of failing the engine's build.
    if(APPLE AND NOT (DEFINED RHI_BACKEND_METAL AND NOT RHI_BACKEND_METAL))
        execute_process(COMMAND xcrun -sdk macosx metal --version
                        RESULT_VARIABLE _engine_metal_rc OUTPUT_QUIET ERROR_QUIET)
        if(NOT _engine_metal_rc EQUAL 0)
            set(RHI_BACKEND_METAL OFF)
            message(WARNING "librhi: the Metal compiler does not run (xcrun metal), so librhi is built "
                            "with its Null backend only. Fetch it with: "
                            "xcodebuild -downloadComponent MetalToolchain")
        endif()
    endif()
    add_subdirectory(${CMAKE_SOURCE_DIR}/third_party/librhi
                     ${CMAKE_BINARY_DIR}/third_party/librhi EXCLUDE_FROM_ALL)
    # The librhi renderer's SDK (WO-090): librhi with a GPU backend. A build
    # with the Null backend alone lists forward-librhi as not built.
    if(NOT (DEFINED RHI_BACKEND_METAL AND NOT RHI_BACKEND_METAL))
        set(ENGINE_LIBRHI_GPU_DIR ${CMAKE_SOURCE_DIR}/third_party/librhi)
    endif()
endif()

# ── wgpu — the second renderer's GPU API, built by cargo (WO-146) ──────────
# Off by default: one renderer, forward-bgfx, until a game needs another
# (DR-0046); on by hand (-DENGINE_WITH_WGPU=ON, needs ENGINE_WITH_RUST) to work on it.
option(ENGINE_WITH_WGPU "Build wgpu-native (third_party/wgpu-native) for the wgpu renderer (WO-146)" OFF)
if(ENGINE_WITH_WGPU)
    include(${CMAKE_SOURCE_DIR}/cmake/EngineWgpu.cmake)
endif()

# ── Providers: declared once, built where they can run (WO-085) ──────────────
# Each provider's manifest sits beside its source; engine_provider() reads it
# and engine_providers_apply() decides, per target, whether it is built here.
# See cmake/EngineProviders.cmake. Applied after the server target copies the
# runtime's sources, so each target gets the providers once.
# Physics behind EnginePhysicsProviderV1 (DR-0038, WO-074): each provider's
# table is compiled where the provider is built.
engine_provider(MANIFEST plugins/physics-jolt.provider.json
    SOURCES physics/jolt_provider.cpp
    LINKS Jolt INCLUDES ${CMAKE_SOURCE_DIR}/third_party/JoltPhysics)
engine_provider(MANIFEST plugins/physics-none.provider.json
    SOURCES physics/null_physics_provider.cpp)
engine_provider(MANIFEST plugins/scripting-lua.provider.json)
engine_provider(MANIFEST plugins/scripting-none.provider.json)
# miniaudio behind EngineAudioProviderV1. Compiled INTO the engine (no dlopen in
# a shipping game), while the identical source also builds as a standalone
# module for the conformance suite (engine_audio_miniaudio_module, below).
engine_provider(MANIFEST plugins/audio-miniaudio.provider.json
    SOURCES plugins/audio_impl.cpp audio/miniaudio_provider.cpp
    INCLUDES ${CMAKE_SOURCE_DIR}/third_party/miniaudio ${CMAKE_SOURCE_DIR}/third_party/stb)   # stb_vorbis
engine_provider(MANIFEST plugins/audio-none.provider.json)
engine_provider(MANIFEST runtime/renderer-forward-bgfx.provider.json   # beside the factory, runtime_boot.cpp
    SOURCES render/bgfx_renderer_provider.cpp)   # behind the contract (WO-099)
# The wgpu renderer (WO-146): built where wgpu is (ENGINE_WITH_WGPU sets its SDK).
# Its shaders are Slang, compiled to WGSL as it builds (cmake/EngineSlang.cmake,
# which every configure requires since WO-147).
if(ENGINE_SLANGC)
    engine_slang_wgsl_header(${CMAKE_SOURCE_DIR}/shaders/triangle.slang
        ${CMAKE_CURRENT_BINARY_DIR}/generated/wgpu/triangle_wgsl.h kTriangleWgsl)
    engine_slang_wgsl_header(${CMAKE_SOURCE_DIR}/shaders/standard.slang
        ${CMAKE_CURRENT_BINARY_DIR}/generated/wgpu/standard_wgsl.h kStandardWgsl
        DEPENDS ${ENGINE_BGFX_SLANG_MODULES})
    engine_slang_wgsl_header(${CMAKE_SOURCE_DIR}/shaders/output.slang
        ${CMAKE_CURRENT_BINARY_DIR}/generated/wgpu/output_wgsl.h kOutputWgsl
        DEPENDS ${ENGINE_BGFX_SLANG_MODULES})
    engine_slang_wgsl_header(${CMAKE_SOURCE_DIR}/shaders/lines.slang
        ${CMAKE_CURRENT_BINARY_DIR}/generated/wgpu/lines_wgsl.h kLinesWgsl
        DEPENDS ${ENGINE_BGFX_SLANG_MODULES})
    # libgui's shader for a game's UI (WO-148): the code bgfx draws it with too.
    engine_slang_wgsl_header(${CMAKE_CURRENT_SOURCE_DIR}/render/ui/shaders/libgui.slang
        ${CMAKE_CURRENT_BINARY_DIR}/generated/wgpu/libgui_wgsl.h kLibguiWgsl
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/render/ui/shaders/libgui_ui.slang
                ${CMAKE_SOURCE_DIR}/shaders/colour.slang)
endif()
engine_provider(MANIFEST runtime/renderer-forward-wgpu.provider.json
    SOURCES render/wgpu/wgpu_renderer.cpp render/wgpu/wgpu_gpu.cpp render/wgpu/wgpu_forward.cpp
            render/wgpu/wgpu_ui.cpp render/metal_layer_macos.mm
            ${CMAKE_CURRENT_BINARY_DIR}/generated/wgpu/triangle_wgsl.h
            ${CMAKE_CURRENT_BINARY_DIR}/generated/wgpu/standard_wgsl.h
            ${CMAKE_CURRENT_BINARY_DIR}/generated/wgpu/output_wgsl.h
            ${CMAKE_CURRENT_BINARY_DIR}/generated/wgpu/lines_wgsl.h
            ${CMAKE_CURRENT_BINARY_DIR}/generated/wgpu/libgui_wgsl.h
    LINKS engine::wgpu assetlib "-framework QuartzCore" "-framework AppKit"
    INCLUDES ${CMAKE_CURRENT_BINARY_DIR}/generated)
# The librhi renderer (WO-090): built where librhi has a GPU backend
# (ENGINE_LIBRHI_GPU_DIR, above). Its shaders are Slang compiled to a metallib
# as it builds; on Windows and Linux (DXIL, SPIR-V) with their ports.
if(ENGINE_SLANGC AND ENGINE_LIBRHI_GPU_DIR)
    engine_slang_metallib_header(${CMAKE_SOURCE_DIR}/shaders/triangle.slang
        ${CMAKE_CURRENT_BINARY_DIR}/generated/librhi/triangle_metallib.h kTriangleMetallib)
    set(_rhi_sh ${CMAKE_SOURCE_DIR}/third_party/librhi/shaders/rhi)
    engine_slang_metallib_header(${CMAKE_SOURCE_DIR}/shaders/librhi/standard.slang
        ${CMAKE_CURRENT_BINARY_DIR}/generated/librhi/standard_metallib.h kStandardMetallib
        DEPENDS ${CMAKE_SOURCE_DIR}/shaders/surface.slang ${CMAKE_SOURCE_DIR}/shaders/librhi/mesh.slang
                ${_rhi_sh}/indirect.slang ${_rhi_sh}/bindless.slang
        DEFINES MESH_POSITION MESH_NORMAL MESH_TANGENT MESH_TEXCOORD0 MESH_BLENDINDICES MESH_BLENDWEIGHT)
    engine_slang_metallib_header(${CMAKE_SOURCE_DIR}/shaders/librhi/lines.slang
        ${CMAKE_CURRENT_BINARY_DIR}/generated/librhi/lines_metallib.h kLinesMetallib
        DEPENDS ${CMAKE_SOURCE_DIR}/shaders/colour.slang ${CMAKE_SOURCE_DIR}/shaders/surface.slang
                ${_rhi_sh}/indirect.slang ${_rhi_sh}/bindless.slang)
    engine_slang_metallib_header(${CMAKE_CURRENT_SOURCE_DIR}/render/ui/shaders/libgui_librhi.slang
        ${CMAKE_CURRENT_BINARY_DIR}/generated/librhi/libgui_metallib.h kLibguiMetallib
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/render/ui/shaders/libgui_ui.slang ${CMAKE_SOURCE_DIR}/shaders/colour.slang
                ${_rhi_sh}/indirect.slang ${_rhi_sh}/bindless.slang)
    engine_slang_metallib_header(${CMAKE_SOURCE_DIR}/shaders/librhi/output.slang
        ${CMAKE_CURRENT_BINARY_DIR}/generated/librhi/output_metallib.h kOutputMetallib
        DEPENDS ${CMAKE_SOURCE_DIR}/shaders/output_pass.slang ${CMAKE_SOURCE_DIR}/shaders/colour.slang
                ${_rhi_sh}/indirect.slang ${_rhi_sh}/bindless.slang)
endif()
engine_provider(MANIFEST runtime/renderer-forward-librhi.provider.json
    SOURCES render/librhi/librhi_renderer.cpp render/librhi/librhi_gpu.cpp render/librhi/librhi_forward.cpp
            render/librhi/librhi_ui.cpp render/metal_layer_macos.mm
            ${CMAKE_CURRENT_BINARY_DIR}/generated/librhi/triangle_metallib.h
            ${CMAKE_CURRENT_BINARY_DIR}/generated/librhi/standard_metallib.h
            ${CMAKE_CURRENT_BINARY_DIR}/generated/librhi/output_metallib.h
            ${CMAKE_CURRENT_BINARY_DIR}/generated/librhi/lines_metallib.h
            ${CMAKE_CURRENT_BINARY_DIR}/generated/librhi/libgui_metallib.h
    LINKS rhi::rhi rhi::present assetlib "-framework QuartzCore" "-framework AppKit"
    INCLUDES ${CMAKE_CURRENT_BINARY_DIR}/generated)
engine_provider(MANIFEST runtime/renderer-none.provider.json
    SOURCES render/null_renderer_provider.cpp)   # the contract's null renderer (DR-0039)
engine_providers_apply(engine_runtime FLAVOUR client
    WRITE_LIST ${CMAKE_BINARY_DIR}/providers.json)
engine_providers_apply(engine_runtime_server FLAVOUR server)

# The one place the runtime names a concrete Renderer is initRenderer()'s
# factory. This definition removes that branch — a factory is where a build-time
# choice belongs, and it is the only #if this target needs.
target_compile_definitions(engine_runtime_server PUBLIC ENGINE_SERVER_BUILD=1)


# bgfx, bimg and the platform's window frameworks are ABSENT by construction.
# bx stays: it is the maths library (see above).
target_link_libraries(engine_runtime_server PUBLIC
    engine_core
    bx
    flecs_static
    lua
    ozz_animation ozz_animation_offline
    hid
    Recast Detour
)


target_include_directories(engine_runtime PUBLIC
    "${SHADER_OUTPUT_DIR}"
)

# Disable WGSL embedded-shader branch since we don't generate WGSL bytecode
# (would require BGFX_CONFIG_RENDERER_WEBGPU and a Dawn/WebGPU build).
target_compile_definitions(engine_runtime PUBLIC
    BGFX_PLATFORM_SUPPORTS_WGSL=0
)

target_link_libraries(engine_runtime PUBLIC
    engine_core
    bgfx bx bimg
    flecs_static
    lua
    ozz_animation ozz_animation_offline   # skeletal animation backbone (+ import-time builders)
    hid                                   # raw-input module (modules/hid submodule)
    Recast Detour                         # navmesh build + runtime path query (NavService)
)

if(APPLE)
    target_link_libraries(engine_runtime PUBLIC
        "-framework Cocoa"
        "-framework QuartzCore"
        "-framework Metal"
        "-framework IOKit"
        "-framework CoreAudio"
        "-framework AudioToolbox"
        "-framework AudioUnit"
        "-framework CoreFoundation"
    )
elseif(WIN32)
    target_link_libraries(engine_runtime PUBLIC
        gdi32
        shell32
        user32
        winmm          # timeGetTime — used by GLFW + miniaudio
        dwmapi         # DwmExtendFrameIntoClientArea — custom title bar
    )
elseif(UNIX)
    # X11 + Wayland display servers; PulseAudio or ALSA for miniaudio.
    # pkg-config resolves the right paths per distro.
    find_package(PkgConfig REQUIRED)
    find_package(Threads REQUIRED)

    # X11 — still needed even on Wayland-primary distros (XWayland fallback)
    find_package(X11 REQUIRED)
    target_link_libraries(engine_runtime PUBLIC ${X11_LIBRARIES})
    target_include_directories(engine_runtime PUBLIC ${X11_INCLUDE_DIR})

    target_link_libraries(engine_runtime PUBLIC
        Threads::Threads
        dl              # dlopen — used by Vulkan loader + bgfx
        ${CMAKE_DL_LIBS}
    )
endif()

# Namespaced alias — what consumers link:
#   target_link_libraries(my_game PRIVATE engine::runtime)
# ── The window library, and ONLY the one selected ───────────────────────────
# GLFW used to be linked in BOTH backends, because input_system.h was
# GLFW-callback based and every TU that touched input pulled <GLFW/glfw3.h>
# through it. An SDL3 build therefore still linked GLFW, and — worse for the
# SDK's actual promise — so did a host that supplies its own window: a Qt or
# Rust editor dragged in a windowing library it had no use for.
#
# input_system.h now goes through wsi:: (runtime/platform/window_ops.h) and
# names no backend at all, so each library is reachable from exactly two TUs —
# its IPlatform and its window_ops — and both are already excluded by the
# branch above. Which makes this the whole fix: one library, chosen once.
if(ENGINE_WINDOW_BACKEND STREQUAL "sdl3")
    target_link_libraries(engine_runtime PUBLIC SDL3::SDL3)
    target_compile_definitions(engine_runtime PUBLIC ENGINE_WINDOW_BACKEND_SDL3=1)
else()
    target_link_libraries(engine_runtime PUBLIC glfw)
endif()

add_library(engine::runtime ALIAS engine_runtime)

# ── libgui, and the renderer's part that draws it ────────────────────────────
# libgui (WO-104) is the editor's UI library and a game's (WO-067). The
# renderer draws its frames with engine_libgui_bgfx (src/render/ui), a library
# of its own so the tests link it without a runtime. The shaders are a port of
# libgui's ui.wgsl at one contract version (libgui_bgfx.h).
if(ENGINE_BUILD_EDITOR OR ENGINE_GAME_UI)
    include(${CMAKE_SOURCE_DIR}/cmake/EngineLibgui.cmake)   # engine::libgui
    set(ENGINE_LIBGUI_SHADER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/render/ui/shaders)
    set(_libgui_bgfx_headers "")
    foreach(_p vs_libgui fs_libgui)
        string(SUBSTRING ${_p} 0 1 _stage)
        engine_slang_bgfx_shader(${ENGINE_LIBGUI_SHADER_DIR}/${_p}.slang main ${_stage} ${_p}
            ${SHADER_OUTPUT_DIR} _libgui_bgfx_headers
            DEPENDS ${ENGINE_LIBGUI_SHADER_DIR}/libgui_ui.slang ${CMAKE_SOURCE_DIR}/shaders/colour.slang)
    endforeach()
    add_custom_target(engine_libgui_shaders DEPENDS ${_libgui_bgfx_headers})
    add_library(engine_libgui_bgfx STATIC render/ui/libgui_bgfx.cpp)
    add_dependencies(engine_libgui_bgfx engine_libgui_shaders)
    target_include_directories(engine_libgui_bgfx PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                                              PRIVATE ${SHADER_OUTPUT_DIR})
    target_link_libraries(engine_libgui_bgfx PUBLIC bgfx bx engine::libgui)
endif()

# ── Game UI in the runtime (WO-067, docs/contracts/game-ui.md) ───────────────
# Added after engine_runtime_server copied the runtime's sources: a server has
# no UI to draw, and its runtime.cpp answers "none" (EngineRuntime::gameUi).
# ENGINE_WITH_GAME_UI is private to engine_runtime and changes no layout: the
# headers hold the UI behind a pointer in every build.
if(ENGINE_GAME_UI)
    target_sources(engine_runtime PRIVATE runtime/ui/game_ui.cpp)
    target_link_libraries(engine_runtime PUBLIC engine_libgui_bgfx)
    target_compile_definitions(engine_runtime PRIVATE ENGINE_WITH_GAME_UI=1)
    # The default font, libgui's bundled Inter (OFL), inside the binary: a
    # shipped game has no source tree to read it from.
    set(_ui_font_c ${CMAKE_CURRENT_BINARY_DIR}/game_ui_font.c)
    add_custom_command(OUTPUT ${_ui_font_c}
        COMMAND ${CMAKE_COMMAND} -DIN=${ENGINE_LIBGUI_FONT} -DOUT=${_ui_font_c}
                -DSYMBOL=engine_game_ui_font -P ${CMAKE_SOURCE_DIR}/cmake/EmbedFile.cmake
        DEPENDS ${ENGINE_LIBGUI_FONT} ${CMAKE_SOURCE_DIR}/cmake/EmbedFile.cmake
        COMMENT "Embedding the game UI's default font"
        VERBATIM)
    target_sources(engine_runtime PRIVATE ${_ui_font_c})
endif()


# ── engine::headers — include dirs + defines, ZERO libraries ─────────────────
# For hot-reloadable game modules (shared libs loaded by engine_host): they
# compile against engine headers but resolve every symbol from the host
# process at load time. Linking engine_runtime statically into a module would
# duplicate engine state — never do it.
add_library(engine_headers INTERFACE)
target_include_directories(engine_headers INTERFACE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/core
    ${CMAKE_CURRENT_SOURCE_DIR}/components
    ${CMAKE_CURRENT_SOURCE_DIR}/render
    ${CMAKE_SOURCE_DIR}/third_party/nlohmann
    ${CMAKE_SOURCE_DIR}/third_party/flecs/include
    ${CMAKE_SOURCE_DIR}/third_party/bx/include
    ${CMAKE_SOURCE_DIR}/third_party/bgfx/include
    ${CMAKE_SOURCE_DIR}/modules/assetlib/include
)
target_compile_definitions(engine_headers INTERFACE
    # The engine links flecs STATICALLY (flecs_static, whose distr/flecs.h
    # starts with this define). These headers are flecs/include, which does not,
    # so on Windows every module compiled against them declared flecs's data as
    # __declspec(dllimport): __imp_EcsWorld and ~100 more, against a DLL that
    # does not exist (LNK2019, both Windows legs, WO-038).
    flecs_STATIC
    BGFX_PLATFORM_SUPPORTS_WGSL=0
    BX_CONFIG_DEBUG=$<IF:$<CONFIG:Debug>,1,0>
)
# bx's own public compile options, without linking bx. Its math header pulls in
# its SIMD layer, which on x86 needs SSE4.1 intrinsics, and bx publishes
# -msse4.2 (and MSVC's /Zc conformance flags) to whatever links it. A module
# compiled without them failed on Linux x86 Clang: "'__builtin_ia32_roundpd'
# needs target feature sse4.1" (WO-101 stage 5). The installed SDK replays the
# same options (EngineRuntimeDefinitions.cmake).
target_compile_options(engine_headers INTERFACE
    $<TARGET_PROPERTY:bx,INTERFACE_COMPILE_OPTIONS>)
target_compile_features(engine_headers INTERFACE cxx_std_20)
add_library(engine::headers ALIAS engine_headers)

# ── engine_capi — the engine's C API (DR-0028), its first part (WO-070) ─────
# include/eng/: create, step, run, the main window, and the world (WO-073),
# over EngineRuntime.
# UNSTABLE (0.x). A static library for programs that link the engine; on
# macOS also a shared one, `eng`, whose ONLY exports are eng* (tests:
# eng_exports). Not yet on Linux: a shared library needs position-independent
# code, and the engine's static libraries (and the third-party ones under
# them) are not built that way; turning that on for the whole build is a
# decision of its own (WO-070's log). Not on Windows: there a DLL exports only
# what is marked dllexport, so the property holds by construction.
add_library(engine_capi STATIC capi/eng_capi.cpp capi/eng_world.cpp capi/eng_kits.cpp capi/eng_play.cpp
    capi/eng_ui.cpp     # a game's UI on libgui (WO-067)
    capi/eng_lua.cpp)   # the C API in game scripts, as `eng` (gen: scripts/gen_lua_eng.py)
target_link_libraries(engine_capi PUBLIC engine_runtime)
if(ENGINE_GAME_UI)   # eng_ui.cpp reaches GameUi only where the runtime has one
    target_compile_definitions(engine_capi PRIVATE ENGINE_WITH_GAME_UI=1)
endif()
target_include_directories(engine_capi PUBLIC ${CMAKE_SOURCE_DIR}/include)
# The runtime's built-providers header (WO-085): the C API names forward-bgfx's
# contract table where engine_runtime builds it (WO-099).
target_include_directories(engine_capi PRIVATE ${CMAKE_BINARY_DIR}/generated/providers/engine_runtime)
target_compile_definitions(engine_capi PUBLIC ENG_STATIC)
add_library(engine::capi ALIAS engine_capi)

if(APPLE)
    # capi/eng_global_new.cpp: libeng's own global new and delete, on the
    # system allocator. A shared library cannot replace them for the process,
    # so the engine's (core/global_new.cpp) handed libc++ memory that libc++
    # then freed with the system's free. Defining every form here keeps the
    # linker from pulling the engine's out of engine_core.
    add_library(eng SHARED capi/eng_capi.cpp capi/eng_world.cpp capi/eng_kits.cpp capi/eng_play.cpp
                capi/eng_ui.cpp capi/eng_lua.cpp capi/eng_global_new.cpp)
    target_link_libraries(eng PRIVATE engine_runtime)
    if(ENGINE_GAME_UI)
        target_compile_definitions(eng PRIVATE ENGINE_WITH_GAME_UI=1)
    endif()
    target_include_directories(eng PUBLIC ${CMAKE_SOURCE_DIR}/include)
    target_include_directories(eng PRIVATE ${CMAKE_BINARY_DIR}/generated/providers/engine_runtime)
    set_target_properties(eng PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
    target_link_options(eng PRIVATE "LINKER:-exported_symbol,_eng[A-Z]*")
    # The link map says which object each symbol came from: eng_global_new_owner
    # (tests/) reads it to prove operator new is libeng's own, not the engine's.
    target_link_options(eng PRIVATE "LINKER:-map,${CMAKE_BINARY_DIR}/libeng.map")
endif()

# ── engine_player — the shipped-game runtime ─────────────────────────────────
# What a game actually ships: cooked content only, no dev machinery. Built in
# BOTH postures; under ENGINE_WITH_SOURCE_IMPORTERS=OFF it links zero Assimp.
# ENABLE_EXPORTS: project kits resolve engine symbols from this executable.
add_executable(engine_player tools/engine_player.cpp)
target_link_libraries(engine_player PRIVATE engine_capi)   # WO-070: runs on the C API
# MSVC keeps symbols in the PDB, not the .exe, so the symbol checks
# (player_has_no_cook_stack, shipped_player_check.py) read the link map. Asked for
# here, not only in tests/, so a shipping tree's player has one too (WO-088).
if(MSVC)
    target_link_options(engine_player PRIVATE /MAP)
endif()
set_target_properties(engine_player PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    ENABLE_EXPORTS ON
)

# The conformance suites inside the player (WO-093). OFF for every game:
# engine_build turns it on only for --conformance, which CI's packages use
# (scripts/shipped_player_check.py). It links the audio suite, a Rust static
# library (tests/audio_conformance/ffi), so it needs cargo.
option(ENGINE_PLAYER_CONFORMANCE "Build engine_player with --conformance (CI's test packages only)" OFF)
if(ENGINE_PLAYER_CONFORMANCE)
    find_program(CARGO_EXECUTABLE cargo)
    if(NOT CARGO_EXECUTABLE)
        message(FATAL_ERROR "ENGINE_PLAYER_CONFORMANCE needs cargo: the audio suite is Rust "
                            "(tests/audio_conformance). Install rustup, or package without --conformance.")
    endif()
    set(_conf_dir ${CMAKE_SOURCE_DIR}/tests/audio_conformance)
    set(_conf_target_dir ${CMAKE_BINARY_DIR}/rust-conformance)
    if(MSVC)
        set(_conf_lib ${_conf_target_dir}/release/engine_audio_conformance_ffi.lib)
    else()
        set(_conf_lib ${_conf_target_dir}/release/libengine_audio_conformance_ffi.a)
    endif()
    # The tree's min OS reaches Rust too (build-pipeline.md §3).
    set(_conf_env "")
    if(APPLE AND CMAKE_OSX_DEPLOYMENT_TARGET)
        set(_conf_env "MACOSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif()
    add_custom_command(
        OUTPUT  ${_conf_lib}
        COMMAND ${CMAKE_COMMAND} -E env "CARGO_TARGET_DIR=${_conf_target_dir}" ${_conf_env}
                ${CARGO_EXECUTABLE} build --release --manifest-path ${_conf_dir}/ffi/Cargo.toml
        DEPENDS ${_conf_dir}/src/lib.rs ${_conf_dir}/src/reference.rs ${_conf_dir}/Cargo.toml
                ${_conf_dir}/ffi/src/lib.rs ${_conf_dir}/ffi/Cargo.toml
        COMMENT "Building the audio conformance suite (Rust) for engine_player"
        VERBATIM)
    add_custom_target(engine_audio_conformance_cargo DEPENDS ${_conf_lib})
    add_dependencies(engine_player engine_audio_conformance_cargo)
    target_sources(engine_player PRIVATE tools/player_conformance.cpp)
    target_compile_definitions(engine_player PRIVATE ENGINE_PLAYER_CONFORMANCE=1)
    # What this player linked: ENGINE_PROVIDER_AUDIO_MINIAUDIO and the rest.
    target_include_directories(engine_player PRIVATE ${CMAKE_BINARY_DIR}/generated/providers/engine_runtime)
    target_link_libraries(engine_player PRIVATE ${_conf_lib})
    # A Rust static library carries no std dependencies (see modules/net).
    if(APPLE)
        target_link_libraries(engine_player PRIVATE "-framework CoreFoundation" "-framework Security")
    elseif(UNIX)
        target_link_libraries(engine_player PRIVATE pthread dl m)
    elseif(WIN32)
        target_link_libraries(engine_player PRIVATE ws2_32 userenv ntdll bcrypt advapi32 synchronization)
    endif()
    message(STATUS "engine_player: --conformance built in (ENGINE_PLAYER_CONFORMANCE, a test package)")
endif()

# ── engine_module_probe — "why won't my kit load?" ──────────────────────────
# Runs ModuleLibrary's compatibility gauntlet against a shared library and
# reports accept/refuse, without a window, a GPU or a project. Also the process
# boundary the module-ABI conformance suite drives (tests/module_abi).
#
# Outside the dev-only block on purpose. The gauntlet is what a SHIPPED player
# runs when it loads dist/kits/, so the posture that ships is the posture where
# being able to ask "was this refused, and why" matters most — and it is the
# posture ENGINE_WITH_SOURCE_IMPORTERS=OFF builds. Costs one small executable.
#
# ENABLE_EXPORTS, like every other host: a module resolves engine and flecs
# symbols from the executable that loads it. macOS exposes an executable's
# symbols by default and Linux does not, so without this every module (the
# ABI-gate fixtures, and any user's kit) failed to load on Linux with
# "undefined symbol: EcsOnLoad", and the probe reported a correct kit as
# refused (module_abi_conformance, Linux legs, WO-038).
add_executable(engine_module_probe tools/engine_module_probe.cpp)
target_link_libraries(engine_module_probe PRIVATE engine_runtime)
set_target_properties(engine_module_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    ENABLE_EXPORTS ON
)

# ── Dev-only targets: skipped in the shipping posture ────────────────────────
if(ENGINE_WITH_SOURCE_IMPORTERS)

# ── engine_cook_worker — isolated per-asset cook child ──────────────────────
# NOT a "tool": it is the cook pipeline's out-of-process half, spawned at
# runtime by the editor and by engine_cook alike. So it is built whenever
# cooking is compiled in, independent of ENGINE_BUILD_TOOLS — otherwise
# -DENGINE_BUILD_TOOLS=OFF would silently downgrade the editor to in-process
# cooking (no crash isolation). Links the cook stack only, same as engine_cook.
add_executable(engine_cook_worker tools/engine_cook_worker.cpp)
target_link_libraries(engine_cook_worker PRIVATE engine_cooking)
set_target_properties(engine_cook_worker PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)

add_subdirectory(editor/core)   # GUI-free; also used by tests and the libgui experiment
if(ENGINE_BUILD_EDITOR)
    add_subdirectory(editor)
    # Spawners locate the worker next to their own binary at runtime — make
    # sure it exists whenever they build.
    if(TARGET editor)
        add_dependencies(editor engine_cook_worker)
    endif()
endif()

if(ENGINE_BUILD_TOOLS)

# ── engine_cook — CLI asset cooker ───────────────────────────────────────────
# Cooks a project's assets without the editor: engine_cook [project-dir].
# Game build scripts call this as a pre-build step. Links the cook stack only —
# no bgfx, no GLFW, no Jolt/Lua in the binary.
add_executable(engine_cook tools/engine_cook.cpp)
# flecs for the scene layer's schemas, which pack scenes (WO-092): header-only
# code over flecs and the core, so still no bgfx, GLFW, Jolt or Lua.
target_link_libraries(engine_cook PRIVATE engine_cooking flecs_static)
set_target_properties(engine_cook PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)
add_dependencies(engine_cook engine_cook_worker)

# ── input_ab — SDL3 vs native-hid input measurement ─────────────────────────
# Settles whether SDL3 can be the raw-input provider for mouse/keyboard or only
# for gamepads (backlog Phase F #26). Needs SDL3 for one side and a real native
# hid backend for the other, so it only builds when both are present:
#   cmake -B build-ab -DENGINE_WINDOW_BACKEND=sdl3 -DHID_BACKEND=iohid
if(ENGINE_WINDOW_BACKEND STREQUAL "sdl3" AND NOT HID_BACKEND_RESOLVED STREQUAL "sdl3")
    add_executable(input_ab tools/input_ab.cpp)
    target_link_libraries(input_ab PRIVATE hid SDL3::SDL3)
    set_target_properties(input_ab PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
endif()

# ── engine_build — package a project into a shippable dist/ ─────────────────
# Cook -> shipping player (Assimp-free) -> kits rebuilt Release -> assemble.
add_executable(engine_build tools/engine_build.cpp)
target_link_libraries(engine_build PRIVATE engine_cooking)   # the packaging closure
target_compile_definitions(engine_build PRIVATE
    ENGINE_CMAKE_GENERATOR="${CMAKE_GENERATOR}"
    ENGINE_SOURCE_ROOT="${CMAKE_SOURCE_DIR}")
set_target_properties(engine_build PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)

# ── engine_project — CLI project manager ────────────────────────────────────
# Create/list projects without the editor: engine_project create <dir>.
# The editor's project hub calls the same engine_core scaffolding code.
add_executable(engine_project tools/engine_project.cpp)
target_link_libraries(engine_project PRIVATE engine_core)
set_target_properties(engine_project PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)

# ── engine_host — hot-reload dev runner ──────────────────────────────────────
# Runs a project like a game but loads its logic from a shared library and
# reloads it live on change: engine_host <project-dir> <module.so>.
# ENABLE_EXPORTS: the module resolves engine symbols from this executable.
add_executable(engine_host tools/engine_host.cpp)
target_link_libraries(engine_host PRIVATE engine_capi)   # cooked only; no cooker (WO-018); `eng` in scripts
set_target_properties(engine_host PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    ENABLE_EXPORTS ON
)

# ── Tests moved to tests/ (registered with CTest — see tests/CMakeLists.txt).
# Run: ctest -L unit (fast lane) / ctest -L stress (torture lane) / ctest (all)

# ── profiler_frames — headless proof of the frame profiler path ──────────────
# ENABLE_EXPORTS: with a project argument it starts simulation, which loads
# the project's kits (they resolve engine symbols from this executable).
add_executable(profiler_frames tools/profiler_frames.cpp)
target_link_libraries(profiler_frames PRIVATE engine_runtime)
set_target_properties(profiler_frames PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    ENABLE_EXPORTS ON
)

# ── scene_resave — scene migration + serializer round-trip harness ──────────
# Loads a project's scene (waiting for async imports), saves it back in the
# current format. Upgrades legacy scenes to AssetRef references.
add_executable(scene_resave tools/scene_resave.cpp)
target_link_libraries(scene_resave PRIVATE engine_runtime)
set_target_properties(scene_resave PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)

endif() # ENGINE_BUILD_TOOLS

endif() # ENGINE_WITH_SOURCE_IMPORTERS (dev-only targets)

# ── engine_audio_miniaudio_module — the provider as a standalone .so ─────────
# The SAME source the engine links, built as a loadable module with its own copy
# of miniaudio and NO link to engine_runtime. Two things fall out of that:
#
#   1. It is what tests/audio_conformance dlopens. The Rust suite therefore
#      holds the code the game actually runs to the contract, rather than a
#      demo written beside it.
#   2. It MECHANICALLY PROVES the provider is engine-independent. If anyone adds
#      an engine header or an engine symbol to miniaudio_provider.cpp, this
#      target fails to link — which is the whole claim the audio ABI makes, made
#      unbreakable instead of merely documented.
#
# Deliberately not installed and not linked by anything: its job is to be built.
add_library(engine_audio_miniaudio_module MODULE
    audio/miniaudio_provider.cpp
    plugins/audio_impl.cpp          # this module's own MA_IMPLEMENTATION
)
target_include_directories(engine_audio_miniaudio_module PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/third_party/miniaudio
    ${CMAKE_SOURCE_DIR}/third_party/stb          # stb_vorbis, compiled into audio_impl.cpp
)
set_target_properties(engine_audio_miniaudio_module PROPERTIES
    CXX_VISIBILITY_PRESET hidden      # only engineAudioProviderV1 escapes
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    PREFIX "lib" OUTPUT_NAME "engine_audio_miniaudio" SUFFIX ".so"
)
if(APPLE)
    target_link_libraries(engine_audio_miniaudio_module PRIVATE
        "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
elseif(UNIX)
    target_link_libraries(engine_audio_miniaudio_module PRIVATE dl m pthread)
endif()
