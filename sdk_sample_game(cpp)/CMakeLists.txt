# ── sdk_sample_game ──────────────────────────────────────────────────────────
# Standalone exercise of the C API from C++: window, input actions,
# primitives, lights, a fly camera. Links the C API only, as a game would.
add_executable(sdk_sample_game main.cpp)
target_link_libraries(sdk_sample_game PRIVATE engine_capi)
# Binary lands at build/sdk_sample (build/sdk_sample_game is this target's
# object directory — same name would collide).
set_target_properties(sdk_sample_game PROPERTIES
    OUTPUT_NAME sdk_sample
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)
