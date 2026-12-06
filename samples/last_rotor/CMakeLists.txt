# The Last Rotor (WO-124): a first-person zombie escape on the public C API
# alone, through <eng/eng.hpp>. Links engine_capi and nothing under src/.
#
# The game is a module (src/module.cpp, WO-126), built two ways from the same
# sources: linked into the program, and as last_rotor_kit, a shared library a
# project names in project.json's "kits" so the editor runs it at Play.
set(LAST_ROTOR_GAME
    src/module.cpp
    src/level.cpp
    src/player.cpp
    src/zombies.cpp)
add_executable(sample_last_rotor src/main.cpp src/ui.cpp ${LAST_ROTOR_GAME})
target_link_libraries(sample_last_rotor PRIVATE engine_capi)

# The kit: only include/eng/ on its path, ENG_CLIENT (every eng* call through
# the table the engine hands it), nothing of the engine's linked, and only
# engModuleEntry exported. No UI: the editor's Play shows the game's view.
add_library(last_rotor_kit MODULE ${LAST_ROTOR_GAME} src/module_entry.cpp)
target_include_directories(last_rotor_kit PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_compile_definitions(last_rotor_kit PRIVATE ENG_CLIENT)
target_compile_features(last_rotor_kit PRIVATE cxx_std_17)
set_target_properties(last_rotor_kit PROPERTIES PREFIX ""
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/kits)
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
