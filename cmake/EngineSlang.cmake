# Slang — the shader language (DR-0013), compiled by slangc at one pinned version.
#
# slangc is a prebuilt tool, not built here: the release for this host from
# github.com/shader-slang/slang, tag v${ENGINE_SLANG_VERSION}. Configure fetches
# it once into a per-user cache (ENGINE_TOOLS_CACHE; $ENGINE_TOOLS_CACHE in the
# environment sets its default) and checks its SHA-256
# against the pin below; -DENGINE_SLANGC=<path> names one instead. Both
# renderers' built-in shaders are Slang (WO-147), so every build needs it:
# configure stops, by name, when there is none at the pinned version.
#
# The version is checked, not assumed: two slangc versions can emit different
# code from the same source, which is why it is pinned (DR-0013) and why the
# cooker keys its cache on it.
#
#   engine_slang_wgsl_header(<source.slang> <out.h> <symbol> [DEPENDS <imports>...])
#       compiles every entry point of <source.slang> to one WGSL module at build
#       time and writes it into <out.h> as `constexpr const char* <symbol>`.
#       Modules are imported from shaders/; name the ones it imports.
#   engine_slang_metallib_header(<source.slang> <out.h> <symbol> [DEPENDS <imports>...]
#                                [DEFINES <NAME>...])
#       compiles every entry point of <source.slang> to one metallib at build
#       time (slangc runs Apple's Metal compiler, `xcrun metal`) and writes it
#       into <out.h> as `const unsigned char <symbol>[]` and `<symbol>_size`
#       (cmake/EmbedFile.cmake): the librhi renderer's built-in shaders (WO-090).
#       librhi's shader modules (rhi.*) are on the path, and its heaps' 39029
#       warning is off, as the shader cooker's librhi profile has them.
set(ENGINE_SLANG_VERSION 2026.19)

# The release archive for each host the engine builds on, and its SHA-256 as
# GitHub publishes it. Linux takes the glibc-2.28 build, which runs on older
# distributions (the farm's Debian) as well as CI's.
set(_sl_assets
    "Darwin-arm64|macos-aarch64|fa46822c92d81404a7951de3746093985c1e6f520f4b533e2aa3bea576f0f2f0"
    "Darwin-x86_64|macos-x86_64|490b6447e3ea6c8fa9dfc45b1dc227db7cf80a60981c4390ed0fdc8ddbedee11"
    "Linux-x86_64|linux-x86_64-glibc-2.28|bd7afcb0956dee9304f44ed115e9aaa7140704271b5c3294bcb237e3ae67adc7"
    "Linux-aarch64|linux-aarch64-glibc-2.28|f49229eb9606b47b122e1d8789be46a7bcd6bb2ffa94b06fae6d544a4e6df637"
    "Windows-AMD64|windows-x86_64|fa7629c9ce59c87c821614ae4b52e52f785d4c659a5a06a89fa9ec86d615eeee"
    "Windows-ARM64|windows-aarch64|e47c327262a56e99a9ae07c31c3bab5ea5a531ffd3b75b5d5746b24b63a6e751")

option(ENGINE_SLANG_FETCH "Fetch the pinned slangc release when none is named" ON)
if(DEFINED ENV{ENGINE_TOOLS_CACHE})
    file(TO_CMAKE_PATH "$ENV{ENGINE_TOOLS_CACHE}" _sl_cache_default)   # CI's cached directory
elseif(APPLE)
    set(_sl_cache_default "$ENV{HOME}/Library/Caches/engine-tools")
elseif(WIN32)
    file(TO_CMAKE_PATH "$ENV{LOCALAPPDATA}/engine-tools" _sl_cache_default)
elseif(DEFINED ENV{XDG_CACHE_HOME})
    set(_sl_cache_default "$ENV{XDG_CACHE_HOME}/engine-tools")
else()
    set(_sl_cache_default "$ENV{HOME}/.cache/engine-tools")
endif()
set(ENGINE_TOOLS_CACHE "${_sl_cache_default}" CACHE PATH "Where fetched build tools (slangc) are kept")
set(_sl_home "${ENGINE_TOOLS_CACHE}/slang-${ENGINE_SLANG_VERSION}")
set(_sl_exe "${_sl_home}/pkg/bin/slangc${CMAKE_HOST_EXECUTABLE_SUFFIX}")

# The host's archive: by the host, not the target (slangc runs at build time).
set(_sl_host "${CMAKE_HOST_SYSTEM_NAME}-${CMAKE_HOST_SYSTEM_PROCESSOR}")
string(REPLACE "-aarch64" "-arm64" _sl_host_mac "${_sl_host}")
string(REPLACE "-arm64" "-aarch64" _sl_host_lin "${_sl_host}")
set(_sl_asset "")
foreach(_e ${_sl_assets})
    string(REPLACE "|" ";" _e "${_e}")
    list(GET _e 0 _k)
    if(_k STREQUAL _sl_host OR _k STREQUAL _sl_host_mac OR _k STREQUAL _sl_host_lin)
        list(GET _e 1 _sl_asset)
        list(GET _e 2 _sl_sha)
    endif()
endforeach()

if(NOT ENGINE_SLANGC AND ENGINE_SLANG_FETCH AND NOT EXISTS "${_sl_exe}")
    if(NOT _sl_asset)
        message(WARNING "slang: no pinned slangc ${ENGINE_SLANG_VERSION} for host ${_sl_host}; "
            "name one with -DENGINE_SLANGC=<path>")
    else()
        set(_sl_name "slang-${ENGINE_SLANG_VERSION}-${_sl_asset}.tar.gz")
        set(_sl_url "https://github.com/shader-slang/slang/releases/download/v${ENGINE_SLANG_VERSION}/${_sl_name}")
        set(_sl_tgz "${_sl_home}/dl/${_sl_name}")
        message(STATUS "slang: fetching ${_sl_url}")
        file(DOWNLOAD "${_sl_url}" "${_sl_tgz}" EXPECTED_HASH SHA256=${_sl_sha}
             TLS_VERIFY ON STATUS _sl_status)
        list(GET _sl_status 0 _sl_code)
        if(NOT _sl_code EQUAL 0)
            file(REMOVE "${_sl_tgz}")
            message(WARNING "slang: fetching ${_sl_name} failed: ${_sl_status}")   # then not found, below
        else()
            # Unpacked beside, then moved into place: an interrupted unpack
            # never leaves a pkg/ that looks whole.
            file(REMOVE_RECURSE "${_sl_home}/pkg.part")
            file(ARCHIVE_EXTRACT INPUT "${_sl_tgz}" DESTINATION "${_sl_home}/pkg.part")
            file(REMOVE_RECURSE "${_sl_home}/pkg")
            file(RENAME "${_sl_home}/pkg.part" "${_sl_home}/pkg")
        endif()
    endif()
endif()

find_program(ENGINE_SLANGC slangc
    HINTS "${_sl_home}/pkg/bin"
    NO_DEFAULT_PATH
    DOC "slangc ${ENGINE_SLANG_VERSION} (DR-0013)")
if(ENGINE_SLANGC)
    execute_process(COMMAND "${ENGINE_SLANGC}" -v
                    OUTPUT_VARIABLE _sl_out ERROR_VARIABLE _sl_err
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_STRIP_TRAILING_WHITESPACE)
    # slangc prints its version on stderr.
    string(STRIP "${_sl_out}${_sl_err}" _sl_v)
    if(NOT _sl_v STREQUAL ENGINE_SLANG_VERSION)
        set(_sl_named "${ENGINE_SLANGC}")
        set(ENGINE_SLANGC "ENGINE_SLANGC-NOTFOUND" CACHE FILEPATH "" FORCE)
        message(FATAL_ERROR "slang: ${_sl_named} is version '${_sl_v}', but the engine "
            "pins ${ENGINE_SLANG_VERSION} (DR-0013): name that one with -DENGINE_SLANGC=<path>, "
            "or leave it unset and configure fetches it")
    else()
        message(STATUS "slang: slangc ${_sl_v} at ${ENGINE_SLANGC}")
    endif()
else()
    message(FATAL_ERROR "slang: slangc ${ENGINE_SLANG_VERSION} was not found, and every shader "
        "the engine builds is Slang (WO-147). Name it with -DENGINE_SLANGC=<path>, or configure "
        "with ENGINE_SLANG_FETCH on (the default) and network access once; the fetch is cached "
        "in ENGINE_TOOLS_CACHE (${ENGINE_TOOLS_CACHE}).")
endif()

function(engine_slang_wgsl_header source out symbol)
    cmake_parse_arguments(ARG "" "" "DEPENDS" ${ARGN})
    get_filename_component(_name ${source} NAME_WE)
    set(_wgsl "${CMAKE_CURRENT_BINARY_DIR}/slang/${_name}.wgsl")
    add_custom_command(
        OUTPUT "${out}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/slang"
        COMMAND "${ENGINE_SLANGC}" "${source}" -target wgsl -warnings-as-errors all
                -I "${CMAKE_SOURCE_DIR}/shaders" -o "${_wgsl}"
        COMMAND ${CMAKE_COMMAND} -DIN=${_wgsl} -DOUT=${out} -DSYMBOL=${symbol} -DSOURCE=${source}
                -P "${CMAKE_SOURCE_DIR}/cmake/slang_embed.cmake"
        DEPENDS "${source}" ${ARG_DEPENDS} "${ENGINE_SLANGC}" "${CMAKE_SOURCE_DIR}/cmake/slang_embed.cmake"
        COMMENT "slangc: ${_name}.slang -> WGSL"
        VERBATIM)
endfunction()

function(engine_slang_metallib_header source out symbol)
    cmake_parse_arguments(ARG "" "" "DEPENDS;DEFINES" ${ARGN})
    get_filename_component(_name ${source} NAME_WE)
    set(_lib "${CMAKE_CURRENT_BINARY_DIR}/slang/${_name}.metallib")
    set(_defs "")
    foreach(_d ${ARG_DEFINES})
        list(APPEND _defs "-D${_d}")
    endforeach()
    add_custom_command(
        OUTPUT "${out}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/slang"
        COMMAND "${ENGINE_SLANGC}" "${source}" -target metallib -warnings-as-errors all
                -warnings-disable 39029 ${_defs}
                -I "${CMAKE_SOURCE_DIR}/shaders" -I "${CMAKE_SOURCE_DIR}/third_party/librhi/shaders"
                -o "${_lib}"
        COMMAND ${CMAKE_COMMAND} -DIN=${_lib} -DOUT=${out} -DSYMBOL=${symbol}
                -P "${CMAKE_SOURCE_DIR}/cmake/EmbedFile.cmake"
        DEPENDS "${source}" ${ARG_DEPENDS} "${ENGINE_SLANGC}" "${CMAKE_SOURCE_DIR}/cmake/EmbedFile.cmake"
        COMMENT "slangc: ${_name}.slang -> metallib"
        VERBATIM)
endfunction()

# ── bgfx's shaders from Slang (WO-147) ───────────────────────────────────────
#   engine_slang_bgfx_shader(<source.slang> <entry> <v|f> <name> <out_dir> <out_var>
#                            [DEPENDS <files the source imports>...])
#       compiles one entry point for this platform's bgfx backend and writes
#       <out_dir>/<profile>/<name>.bin.h holding `<name>_<suffix>`, bgfx's
#       container (slang_bgfx, assets/cookers/shader/bgfx_container.h):
#         Apple    metal  _mtl   SPIR-V -> SPIRV-Cross MSL
#         Windows  dxbc   _dxbc  slangc's DXBC (fxc, a Windows library)
#         else     spirv  _spv   SPIR-V 1.3 (Vulkan 1.1, bgfx's floor)
#       The SPIR-V is always made: it is what the container's table is read
#       from. It goes through Slang's GLSL route, which keeps an indexed
#       uniform array a plain float4[N] (the direct route wraps it in a
#       struct, and bgfx's Metal reflection takes only the array); its names
#       gain Slang's `_<n>` suffix, which slang_bgfx takes off.
#       -fvk-use-dx-layout gives D3D's cbuffer offsets, the same as std140 for
#       float4 and float4x4. Matrices are column-major, slangc's default pinned
#       explicitly: the memory's c-th float4 is column c, as bx writes them.
#       The shader cooker runs the same flags (slangc_invoke.cpp), and
#       slang_shader_cook_test holds its output to these bytes.
#       The header's path is appended to <out_var>.
if(APPLE)
    set(ENGINE_BGFX_SHADER_PROFILE metal)
    set(ENGINE_BGFX_SHADER_SUFFIX mtl)
elseif(WIN32)
    set(ENGINE_BGFX_SHADER_PROFILE dxbc)
    set(ENGINE_BGFX_SHADER_SUFFIX dxbc)
else()
    set(ENGINE_BGFX_SHADER_PROFILE spirv)
    set(ENGINE_BGFX_SHADER_SUFFIX spv)
endif()

function(engine_slang_bgfx_shader source entry stage name out_dir out_var)
    cmake_parse_arguments(ARG "" "" "DEPENDS" ${ARGN})
    if(stage STREQUAL "v")
        set(_stage vertex)
    else()
        set(_stage fragment)
    endif()
    get_filename_component(_inc "${source}" DIRECTORY)
    set(_work "${CMAKE_CURRENT_BINARY_DIR}/slang_bgfx_work")
    set(_spv "${_work}/${name}.spv")
    set(_out "${out_dir}/${ENGINE_BGFX_SHADER_PROFILE}/${name}.bin.h")
    set(_common "${source}" -entry ${entry} -stage ${_stage} -I "${_inc}" -I "${CMAKE_SOURCE_DIR}/shaders"
                -warnings-as-errors all)
    set(_commands
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_work}" "${out_dir}/${ENGINE_BGFX_SHADER_PROFILE}"
        COMMAND "${ENGINE_SLANGC}" ${_common} -target spirv -profile glsl_450 -capability spirv_1_3 -emit-spirv-via-glsl
                -fvk-use-dx-layout -matrix-layout-column-major -o "${_spv}")
    if(ENGINE_BGFX_SHADER_PROFILE STREQUAL "dxbc")
        set(_dxbc "${_work}/${name}.dxbc")
        list(APPEND _commands
            COMMAND "${ENGINE_SLANGC}" ${_common} -target dxbc -profile sm_5_0 -matrix-layout-column-major -o "${_dxbc}"
            COMMAND $<TARGET_FILE:slang_bgfx> ${stage} dxbc "${_spv}" "${_dxbc}"
                    ${name}_${ENGINE_BGFX_SHADER_SUFFIX} "${_out}")
    else()
        list(APPEND _commands
            COMMAND $<TARGET_FILE:slang_bgfx> ${stage} ${ENGINE_BGFX_SHADER_PROFILE} "${_spv}"
                    ${name}_${ENGINE_BGFX_SHADER_SUFFIX} "${_out}")
    endif()
    add_custom_command(OUTPUT "${_out}" ${_commands}
        DEPENDS "${source}" ${ARG_DEPENDS} "${ENGINE_SLANGC}" slang_bgfx
        COMMENT "slangc: ${entry} in ${source} -> bgfx ${ENGINE_BGFX_SHADER_PROFILE} (${name})"
        VERBATIM)
    set(${out_var} ${${out_var}} "${_out}" PARENT_SCOPE)
endfunction()
