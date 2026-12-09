# Slang — the shader language (DR-0013), compiled by slangc at one pinned version.
#
# slangc is a prebuilt tool, not built here: the release for this host from
# github.com/shader-slang/slang, tag v${ENGINE_SLANG_VERSION}, unpacked anywhere
# and named by -DENGINE_SLANGC=<path to slangc>. Without it the Slang paths
# (the shader cooker's WGSL profile, and the wgpu renderer, whose built-in
# shaders are Slang) say they are missing; nothing else changes.
#
# The version is checked, not assumed: two slangc versions can emit different
# code from the same source, which is why it is pinned (DR-0013) and why the
# cooker keys its cache on it.
#
#   engine_slang_wgsl_header(<source.slang> <out.h> <symbol>)
#       compiles every entry point of <source.slang> to one WGSL module at build
#       time and writes it into <out.h> as `constexpr const char* <symbol>`.
set(ENGINE_SLANG_VERSION 2026.19)

find_program(ENGINE_SLANGC slangc
    HINTS "$ENV{HOME}/Library/Caches/engine-tools/slang-${ENGINE_SLANG_VERSION}/pkg/bin"
    DOC "slangc ${ENGINE_SLANG_VERSION} (DR-0013)")
if(ENGINE_SLANGC)
    execute_process(COMMAND "${ENGINE_SLANGC}" -v
                    OUTPUT_VARIABLE _sl_out ERROR_VARIABLE _sl_err
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_STRIP_TRAILING_WHITESPACE)
    # slangc prints its version on stderr.
    string(STRIP "${_sl_out}${_sl_err}" _sl_v)
    if(NOT _sl_v STREQUAL ENGINE_SLANG_VERSION)
        message(WARNING "slang: ${ENGINE_SLANGC} is version '${_sl_v}', but the engine "
            "pins ${ENGINE_SLANG_VERSION} (DR-0013); Slang is treated as absent")
        set(ENGINE_SLANGC "ENGINE_SLANGC-NOTFOUND" CACHE FILEPATH "" FORCE)
    else()
        message(STATUS "slang: slangc ${_sl_v} at ${ENGINE_SLANGC}")
    endif()
else()
    message(STATUS "slang: slangc ${ENGINE_SLANG_VERSION} not found (-DENGINE_SLANGC=<path>); "
        "the wgpu renderer and the shader cooker's WGSL profile are not built")
endif()

function(engine_slang_wgsl_header source out symbol)
    get_filename_component(_name ${source} NAME_WE)
    set(_wgsl "${CMAKE_CURRENT_BINARY_DIR}/slang/${_name}.wgsl")
    add_custom_command(
        OUTPUT "${out}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/slang"
        COMMAND "${ENGINE_SLANGC}" "${source}" -target wgsl -warnings-as-errors all -o "${_wgsl}"
        COMMAND ${CMAKE_COMMAND} -DIN=${_wgsl} -DOUT=${out} -DSYMBOL=${symbol} -DSOURCE=${source}
                -P "${CMAKE_SOURCE_DIR}/cmake/slang_embed.cmake"
        DEPENDS "${source}" "${ENGINE_SLANGC}" "${CMAKE_SOURCE_DIR}/cmake/slang_embed.cmake"
        COMMENT "slangc: ${_name}.slang -> WGSL"
        VERBATIM)
endfunction()
