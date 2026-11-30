# The combat kit as a project builds it (WO-096): a shared library for
# project.json's "kits", against the engine's C API alone.
#
#   cmake -S samples/combat_c -B samples/combat_c/build && cmake --build samples/combat_c/build
#
# The engine's own build makes the same module for its tests
# (tests/CMakeLists.txt, combat_c_module); this file is not part of that build.
cmake_minimum_required(VERSION 3.20)
project(combat_c C)

set(ENGINE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH "Engine repo root")

add_library(combat_c_module MODULE combat.c combat_module.c)
target_include_directories(combat_c_module PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${ENGINE_ROOT}/include)
target_compile_definitions(combat_c_module PRIVATE ENG_CLIENT)   # eng* through the loaded table
set_target_properties(combat_c_module PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    PREFIX ""
    C_VISIBILITY_PRESET hidden
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)
