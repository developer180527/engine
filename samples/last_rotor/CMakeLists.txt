# The Last Rotor (WO-124): a first-person zombie escape on the public C API
# alone, through <eng/eng.hpp>. Links engine_capi and nothing under src/.
add_executable(sample_last_rotor
    src/main.cpp
    src/level.cpp
    src/player.cpp
    src/zombies.cpp)
target_link_libraries(sample_last_rotor PRIVATE engine_capi)
target_compile_features(sample_last_rotor PRIVATE cxx_std_17)
set_target_properties(sample_last_rotor PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
