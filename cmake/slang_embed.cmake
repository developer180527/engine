# Wraps slangc's WGSL output in a header (engine_slang_wgsl_header, EngineSlang.cmake).
#   cmake -DIN=<x.wgsl> -DOUT=<x.h> -DSYMBOL=<name> -DSOURCE=<x.slang> -P slang_embed.cmake
file(READ "${IN}" _wgsl)
if(_wgsl MATCHES "\\)wgsl\"")
    message(FATAL_ERROR "slang_embed: ${IN} contains the raw-string delimiter )wgsl\"")
endif()
file(WRITE "${OUT}.tmp"
"// Generated from ${SOURCE} by slangc (cmake/EngineSlang.cmake). Do not edit.
#pragma once
constexpr const char* ${SYMBOL} = R\"wgsl(${_wgsl})wgsl\";
")
file(COPY_FILE "${OUT}.tmp" "${OUT}" ONLY_IF_DIFFERENT)
file(REMOVE "${OUT}.tmp")
