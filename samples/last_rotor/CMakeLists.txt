# The Last Rotor (WO-124): a first-person zombie escape on the public C API
# alone, through <eng/eng.hpp>. Links engine_capi and nothing under src/.
add_executable(sample_last_rotor
    src/main.cpp
    src/level.cpp
    src/player.cpp
    src/ui.cpp
    src/zombies.cpp)
target_link_libraries(sample_last_rotor PRIVATE engine_capi)
# The title, HUD and menus are libgui's widgets (eng_ui.h), where the engine
# has game UI; without it the game plays with no screens.
if(ENGINE_GAME_UI)
    target_link_libraries(sample_last_rotor PRIVATE engine::libgui)
    target_compile_definitions(sample_last_rotor PRIVATE LAST_ROTOR_UI=1
        LAST_ROTOR_ASSETS="${CMAKE_CURRENT_SOURCE_DIR}/assets")
    # The title's picture is the game's to decode: the engine reads only cooked
    # files. stb_image, header-only, compiled into ui.cpp.
    target_include_directories(sample_last_rotor PRIVATE ${CMAKE_SOURCE_DIR}/third_party/stb)
else()
    target_compile_definitions(sample_last_rotor PRIVATE LAST_ROTOR_UI=0)
endif()
target_compile_features(sample_last_rotor PRIVATE cxx_std_17)
set_target_properties(sample_last_rotor PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# The bot's run, headless on a fixed clock (WO-124 "kept honest"): the engine,
# physics, rays, characters and the game's systems, end to end. Alive with at
# least 2 killed (3 on an M4 Pro), not the exact count: physics need not match
# bit for bit across compilers, and the first kill comes within half a second,
# so 1 would prove little. 600 frames is 10 s of game.
if(BUILD_TESTING)
    add_test(NAME last_rotor_autoplay
             COMMAND sample_last_rotor --headless --autoplay --frames 600 --expect-kills 2
             WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
    set_tests_properties(last_rotor_autoplay PROPERTIES LABELS unit TIMEOUT 120)
endif()
