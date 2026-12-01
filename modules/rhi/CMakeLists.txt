# ── rhi — the engine's graphics substrate, as a library of its own (DR-0012) ──
#
# Configures alone:   cmake -S modules/rhi -B build-rhi && cmake --build build-rhi
#                     ctest --test-dir build-rhi
#
# Independence is a build fact here, not an intention (WO-057):
#   * this project needs nothing outside this directory: no engine source, no
#     third_party/, no submodule. CI's rhi-standalone job builds it from a
#     checkout WITHOUT submodules to prove it;
#   * engine_audit RHI-02 fails on any include of engine, bgfx or bx headers in
#     here, and on engine code reaching past include/rhi/;
#   * the engine consumes it as an INSTALLED package (find_package(rhi)), the
#     way any other project would; see tests/install_consumer.cmake.
#
# Paths below use CMAKE_CURRENT_SOURCE_DIR / PROJECT_* only. CMAKE_SOURCE_DIR
# is the engine's root when this is configured inside a larger tree, and RHI-02
# refuses it in this directory for that reason.
cmake_minimum_required(VERSION 3.20)
project(rhi VERSION 0.1.0 LANGUAGES C CXX)

if(PROJECT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(RHI_IS_TOP_LEVEL ON)
else()
    set(RHI_IS_TOP_LEVEL OFF)
endif()

option(RHI_SHARED      "Build rhi as a shared library (the C ABI exported)" OFF)
option(RHI_BUILD_TESTS "Build rhi's tests"   ${RHI_IS_TOP_LEVEL})
option(RHI_BUILD_SAMPLES "Build rhi's sample" ${RHI_IS_TOP_LEVEL})

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(RHI_SHARED)
    add_library(rhi SHARED src/rhi.cpp)
    target_compile_definitions(rhi PUBLIC RHI_SHARED PRIVATE RHI_BUILDING)
    set_target_properties(rhi PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden
                                         VISIBILITY_INLINES_HIDDEN ON)
else()
    add_library(rhi STATIC src/rhi.cpp)
endif()
add_library(rhi::rhi ALIAS rhi)
set_target_properties(rhi PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR})

# The public headers are include/ and nothing else: src/ is never on a
# consumer's path, in the build tree or installed.
target_include_directories(rhi
    PUBLIC  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>
    PRIVATE ${PROJECT_SOURCE_DIR}/src)

target_compile_options(rhi PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-Wall -Wextra -Wpedantic -Werror>
    $<$<CXX_COMPILER_ID:MSVC>:/W4 /WX>)

# ── Install: what a consumer gets, and all it gets ──────────────────────────
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS rhi EXPORT rhiTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/rhi DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT rhiTargets NAMESPACE rhi:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/rhi)
configure_package_config_file(cmake/rhiConfig.cmake.in ${PROJECT_BINARY_DIR}/rhiConfig.cmake
                              INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/rhi)
write_basic_package_version_file(${PROJECT_BINARY_DIR}/rhiConfigVersion.cmake
                                 COMPATIBILITY SameMinorVersion)
install(FILES ${PROJECT_BINARY_DIR}/rhiConfig.cmake ${PROJECT_BINARY_DIR}/rhiConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/rhi)

if(RHI_BUILD_SAMPLES)
    add_executable(rhi_info samples/rhi_info.c)
    target_link_libraries(rhi_info PRIVATE rhi::rhi)
endif()

if(RHI_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
