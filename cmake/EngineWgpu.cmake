# wgpu — the second renderer's GPU API (WO-146), built by cargo through CMake.
#
# wgpu is Rust; wgpu-native gives it a C API (ffi/webgpu-headers/webgpu.h and
# ffi/wgpu.h). It is pinned as the submodule third_party/wgpu-native at one
# tag, moved on purpose. This file builds its static library with the
# submodule's Cargo.lock (--locked) into the build directory, never into the
# submodule (two build directories would race on its target/), and gives the
# C side one target:
#
#     target_link_libraries(x PRIVATE engine::wgpu)
#
# Always cargo's release profile, whatever the engine's build type: wgpu's own
# validation is on in both, and a debug wgpu is slow to run and to build.
#
# Nothing here runs unless ENGINE_WITH_WGPU is on; cargo builds only when a
# target links engine::wgpu.
set(ENGINE_WGPU_NATIVE_DIR "${CMAKE_SOURCE_DIR}/third_party/wgpu-native")
if(NOT EXISTS "${ENGINE_WGPU_NATIVE_DIR}/Cargo.toml"
   OR NOT EXISTS "${ENGINE_WGPU_NATIVE_DIR}/ffi/webgpu-headers/webgpu.h")
    message(FATAL_ERROR "wgpu: third_party/wgpu-native is empty or missing its headers —\n"
        "  git submodule update --init --recursive third_party/wgpu-native\n"
        "or configure with -DENGINE_WITH_WGPU=OFF.")
endif()
if(NOT ENGINE_WITH_RUST)
    message(FATAL_ERROR "wgpu: ENGINE_WITH_RUST is OFF, but wgpu is Rust. "
        "Configure with -DENGINE_WITH_WGPU=OFF as well, or turn ENGINE_WITH_RUST back on.")
endif()
find_program(ENGINE_CARGO cargo
    HINTS "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin")
if(NOT ENGINE_CARGO)
    message(FATAL_ERROR "wgpu: cargo not found (https://rustup.rs), or configure with -DENGINE_WITH_WGPU=OFF.")
endif()

set(_wg_target_dir "${CMAKE_BINARY_DIR}/wgpu-cargo")
set(_wg_env "")
# wgpuGetVersion() reports WGPU_NATIVE_VERSION as cargo saw it, which
# wgpu-native's release builds set and a source build does not: the pinned
# tag, read here, so the library says which wgpu it is (wgpu_renderer_test
# checks it against the pin). A submodule moved off a tag reports 0.
execute_process(COMMAND git -C "${ENGINE_WGPU_NATIVE_DIR}" describe --tags --exact-match
                OUTPUT_VARIABLE _wg_tag OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(_wg_tag)
    list(APPEND _wg_env "WGPU_NATIVE_VERSION=${_wg_tag}")
else()
    message(WARNING "wgpu: third_party/wgpu-native is not at a tag; wgpuGetVersion() will report 0")
endif()
if(MSVC)
    set(_wg_lib "${_wg_target_dir}/release/wgpu_native.lib")
    set(_wg_sys_libs d3dcompiler ws2_32 userenv bcrypt ntdll opengl32 propsys runtimeobject synchronization)
elseif(APPLE)
    set(_wg_lib "${_wg_target_dir}/release/libwgpu_native.a")
    set(_wg_sys_libs "-framework Metal" "-framework QuartzCore" "-framework Foundation"
                     "-framework CoreGraphics" objc)
    if(CMAKE_OSX_DEPLOYMENT_TARGET)   # the tree's min OS reaches Rust too, as libgui's does
        list(APPEND _wg_env "MACOSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif()
else()
    set(_wg_lib "${_wg_target_dir}/release/libwgpu_native.a")
    set(_wg_sys_libs m pthread dl)
endif()

file(GLOB_RECURSE _wg_sources CONFIGURE_DEPENDS
    "${ENGINE_WGPU_NATIVE_DIR}/src/*.rs"
    "${ENGINE_WGPU_NATIVE_DIR}/Cargo.toml"
    "${ENGINE_WGPU_NATIVE_DIR}/Cargo.lock")
add_custom_command(
    OUTPUT "${_wg_lib}"
    COMMAND ${CMAKE_COMMAND} -E env "CARGO_TARGET_DIR=${_wg_target_dir}" ${_wg_env}
            "${ENGINE_CARGO}" build --locked --release
            --manifest-path "${ENGINE_WGPU_NATIVE_DIR}/Cargo.toml"
    DEPENDS ${_wg_sources}
    COMMENT "Building wgpu-native (Rust, release)"
    VERBATIM USES_TERMINAL)
add_custom_target(engine_wgpu_cargo DEPENDS "${_wg_lib}")

add_library(engine_wgpu_static STATIC IMPORTED GLOBAL)
set_property(TARGET engine_wgpu_static PROPERTY IMPORTED_LOCATION "${_wg_lib}")
add_library(engine_wgpu INTERFACE)
add_dependencies(engine_wgpu engine_wgpu_cargo)
target_link_libraries(engine_wgpu INTERFACE engine_wgpu_static ${_wg_sys_libs})
# webgpu.h and wgpu.h: `#include <webgpu.h>`, `#include <wgpu.h>`.
target_include_directories(engine_wgpu SYSTEM INTERFACE
    "${ENGINE_WGPU_NATIVE_DIR}/ffi/webgpu-headers" "${ENGINE_WGPU_NATIVE_DIR}/ffi")
add_library(engine::wgpu ALIAS engine_wgpu)

# The renderer's manifest names this as its SDK: set, it can be built.
set(ENGINE_WGPU_DIR "${ENGINE_WGPU_NATIVE_DIR}")
message(STATUS "wgpu: wgpu-native ${_wg_tag} (the pinned submodule), cargo ${ENGINE_CARGO}")
