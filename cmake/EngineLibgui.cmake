# libgui — the UI library of the editor (WO-104) and of games (WO-067), built
# by cargo through CMake.
#
# libgui is Rust with a C ABI (crates/libgui_c). It is pinned as the submodule
# third_party/libgui; the commit is the submodule's, nothing else names one.
# This file builds libgui_c with the repository's Cargo.lock (--locked) into the
# build directory, never into the submodule, and gives the C side one target:
#
#     target_link_libraries(x PRIVATE engine::libgui)
#
# It does not use libgui_c's own CMakeLists: that one writes into the
# submodule's target/ directory, and two build directories (build, build-asan)
# would race on it.
#
# Co-developing libgui: point ENGINE_LIBGUI_DIR at a working checkout,
#     cmake -B build -DENGINE_LIBGUI_DIR=$HOME/Developer/libgui
# Opt-in, per build directory; the submodule pin is unchanged and CI never
# sets it. Configure prints which checkout it builds.
#
# A build with the editor or game UI and no cargo stops at configure, by name.
# A build with ENGINE_BUILD_EDITOR=OFF and ENGINE_WITH_GAME_UI=OFF never reads
# this file and needs no cargo.

if(NOT ENGINE_WITH_RUST)
    message(FATAL_ERROR "libgui: ENGINE_WITH_RUST is OFF, but the editor's UI library is Rust. "
        "Configure with -DENGINE_BUILD_EDITOR=OFF as well, or turn ENGINE_WITH_RUST back on.")
endif()

set(ENGINE_LIBGUI_DIR "${CMAKE_SOURCE_DIR}/third_party/libgui" CACHE PATH
    "libgui workspace to build (default: the pinned submodule)")
if(NOT EXISTS "${ENGINE_LIBGUI_DIR}/crates/libgui_c/Cargo.toml")
    message(FATAL_ERROR "libgui: no libgui at ${ENGINE_LIBGUI_DIR}. The editor and game UI need it:\n"
        "  git submodule update --init third_party/libgui\n"
        "or configure with -DENGINE_BUILD_EDITOR=OFF -DENGINE_WITH_GAME_UI=OFF.")
endif()

find_program(ENGINE_CARGO cargo
    HINTS "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin")
if(NOT ENGINE_CARGO)
    message(FATAL_ERROR "libgui: cargo not found. The editor's and games' UI library is Rust; "
        "install the toolchain from https://rustup.rs, or configure with "
        "-DENGINE_BUILD_EDITOR=OFF -DENGINE_WITH_GAME_UI=OFF.")
endif()

if(ENGINE_LIBGUI_DIR STREQUAL "${CMAKE_SOURCE_DIR}/third_party/libgui")
    message(STATUS "libgui: pinned submodule, cargo ${ENGINE_CARGO}")
else()
    message(STATUS "libgui: LOCAL OVERRIDE ${ENGINE_LIBGUI_DIR} (not the pinned commit)")
endif()

set(_lg_target_dir "${CMAKE_BINARY_DIR}/libgui-cargo")
if(MSVC)
    set(_lg_lib_name "libgui_c.lib")
    # synchronization: Rust's std locks use WaitOnAddress from 1.91, which
    # libgui_c's own list predates (modules/net hit it on 2026-11-13).
    set(_lg_sys_libs ws2_32 userenv advapi32 ntdll bcrypt synchronization)
    # cargo links libgui's build scripts with `link.exe` from PATH, and Git for
    # Windows puts its own link.exe (coreutils' hardlink tool) ahead of MSVC's:
    # CI's first libgui run failed there on both Windows legs ("extra
    # operand"). Hand it the linker CMake found, by full path, for both hosts.
    set(_lg_env "")
    if(IS_ABSOLUTE "${CMAKE_LINKER}")
        set(_lg_env "CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_LINKER=${CMAKE_LINKER}"
                    "CARGO_TARGET_AARCH64_PC_WINDOWS_MSVC_LINKER=${CMAKE_LINKER}")
    endif()
elseif(APPLE)
    set(_lg_lib_name "liblibgui_c.a")
    set(_lg_sys_libs m)
    # The tree's min OS reaches Rust too (build-pipeline.md §3): rustc's
    # objects otherwise target its own default macOS.
    if(CMAKE_OSX_DEPLOYMENT_TARGET)
        set(_lg_env "MACOSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif()
else()
    set(_lg_lib_name "liblibgui_c.a")
    set(_lg_sys_libs m pthread dl)
endif()

file(GLOB_RECURSE _lg_sources CONFIGURE_DEPENDS
    "${ENGINE_LIBGUI_DIR}/crates/*/src/*.rs"
    "${ENGINE_LIBGUI_DIR}/crates/*/Cargo.toml"
    "${ENGINE_LIBGUI_DIR}/Cargo.toml"
    "${ENGINE_LIBGUI_DIR}/Cargo.lock")

# One cargo profile per CMake configuration: Debug is cargo's dev profile,
# everything else release. Multi-config generators (Visual Studio, Ninja
# Multi-Config) get one command per profile and IMPORTED_LOCATION_<CONFIG>,
# since a $<CONFIG> in an imported path is not expanded.
if(CMAKE_CONFIGURATION_TYPES)
    set(_lg_configs ${CMAKE_CONFIGURATION_TYPES})
elseif(CMAKE_BUILD_TYPE)
    set(_lg_configs ${CMAKE_BUILD_TYPE})
else()
    set(_lg_configs Release)   # no build type: the engine is built unoptimised, libgui is not
endif()

add_library(engine_libgui_static STATIC IMPORTED GLOBAL)
add_custom_target(engine_libgui_cargo)
set(_lg_profiles "")
foreach(cfg IN LISTS _lg_configs)
    string(TOUPPER "${cfg}" CFG)
    if(cfg STREQUAL "Debug")
        set(_prof debug)
        set(_flags "")
    else()
        set(_prof release)
        set(_flags --release)
    endif()
    set(_lib "${_lg_target_dir}/${_prof}/${_lg_lib_name}")
    if(NOT _prof IN_LIST _lg_profiles)
        list(APPEND _lg_profiles ${_prof})
        add_custom_command(
            OUTPUT "${_lib}"
            COMMAND ${CMAKE_COMMAND} -E env "CARGO_TARGET_DIR=${_lg_target_dir}" ${_lg_env}
                    "${ENGINE_CARGO}" build --package libgui_c --locked ${_flags}
                    --manifest-path "${ENGINE_LIBGUI_DIR}/Cargo.toml"
            DEPENDS ${_lg_sources}
            COMMENT "Building libgui_c (Rust, ${_prof})"
            VERBATIM USES_TERMINAL)
        add_custom_target(engine_libgui_cargo_${_prof} DEPENDS "${_lib}")
        add_dependencies(engine_libgui_cargo engine_libgui_cargo_${_prof})
    endif()
    set_property(TARGET engine_libgui_static PROPERTY IMPORTED_LOCATION_${CFG} "${_lib}")
    if(NOT DEFINED _lg_fallback)
        set(_lg_fallback "${_lib}")
    endif()
endforeach()
set_property(TARGET engine_libgui_static PROPERTY IMPORTED_LOCATION "${_lg_fallback}")
add_dependencies(engine_libgui_static engine_libgui_cargo)

add_library(engine_libgui INTERFACE)
add_dependencies(engine_libgui engine_libgui_cargo)
target_link_libraries(engine_libgui INTERFACE engine_libgui_static ${_lg_sys_libs})
target_include_directories(engine_libgui INTERFACE "${ENGINE_LIBGUI_DIR}/crates/libgui_c/include")
add_library(engine::libgui ALIAS engine_libgui)

# The bundled font, for the editor and the tests; libgui reads no files itself.
set(ENGINE_LIBGUI_FONT "${ENGINE_LIBGUI_DIR}/assets/Inter.ttf" CACHE INTERNAL "libgui's bundled font")
