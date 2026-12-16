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
# engModuleEntry exported. With game UI it shows the HUD at the editor's Play,
# its libgui calls forwarded to the engine's (eng_libgui_client.h).
add_library(last_rotor_kit MODULE ${LAST_ROTOR_GAME} src/module_entry.cpp)
target_include_directories(last_rotor_kit PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_compile_definitions(last_rotor_kit PRIVATE ENG_CLIENT)
target_compile_features(last_rotor_kit PRIVATE cxx_std_17)
set_target_properties(last_rotor_kit PROPERTIES PREFIX ""
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/kits)
# The same sin and atan2 as the engine's on every machine (DR-0044): alone, a
# macOS kit calls Apple's, and a take of the game parts from Linux (BUG-0310).
# Hidden, so engModuleEntry is still all the kit exports.
add_dependencies(last_rotor_kit engine_crmath)
if(APPLE)
    target_link_options(last_rotor_kit PRIVATE "LINKER:-load_hidden,$<TARGET_FILE:engine_crmath>")
else()
    target_link_libraries(last_rotor_kit PRIVATE engine_crmath)
    if(NOT MSVC)
        target_link_options(last_rotor_kit PRIVATE "LINKER:--exclude-libs,ALL")
    endif()
endif()
set_property(TARGET last_rotor_kit APPEND PROPERTY LINK_DEPENDS $<TARGET_FILE:engine_crmath>)
# The title, HUD and menus are libgui's widgets (eng_ui.h), where the engine
# has game UI; without it the game plays with no screens.
if(ENGINE_GAME_UI)
    target_link_libraries(sample_last_rotor PRIVATE engine::libgui)
    target_compile_definitions(sample_last_rotor PRIVATE LAST_ROTOR_UI=1
        LAST_ROTOR_ASSETS="${CMAKE_CURRENT_SOURCE_DIR}/assets")
    # The title's picture is the game's to decode: the engine reads only cooked
    # files. stb_image, header-only, compiled into ui.cpp.
    target_include_directories(sample_last_rotor PRIVATE ${CMAKE_SOURCE_DIR}/third_party/stb)
    # The kit: the same screens (no title), libgui's header only, nothing
    # linked: every libgui_* call is a stub filled from the engine.
    target_sources(last_rotor_kit PRIVATE src/ui.cpp)
    target_compile_definitions(last_rotor_kit PRIVATE LAST_ROTOR_UI=1 LAST_ROTOR_KIT_UI=1
        LAST_ROTOR_ASSETS="${CMAKE_CURRENT_SOURCE_DIR}/assets")
    target_include_directories(last_rotor_kit PRIVATE
        $<TARGET_PROPERTY:engine::libgui,INTERFACE_INCLUDE_DIRECTORIES>
        ${CMAKE_SOURCE_DIR}/third_party/stb)
else()
    target_compile_definitions(sample_last_rotor PRIVATE LAST_ROTOR_UI=0)
endif()
target_compile_features(sample_last_rotor PRIVATE cxx_std_17)
set_target_properties(sample_last_rotor PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# The bot's run, headless on a fixed clock (WO-124 "kept honest"): the engine,
# physics, rays, characters and the game's systems, end to end. Alive with at
# least 2 killed: the first kill comes within half a second, so 1 would prove
# little. 600 frames is 10 s of game. That every step gives the same world on
# every machine is last_rotor_take_test's to say.
if(BUILD_TESTING)
    add_test(NAME last_rotor_autoplay
             COMMAND sample_last_rotor --headless --autoplay --frames 600 --expect-kills 2
             WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
    set_tests_properties(last_rotor_autoplay PROPERTIES LABELS unit TIMEOUT 120)
endif()

# The town square as an editor project (tools/export_town.cpp): the level the
# game builds in code, saved as a scene with its looks as materials. A tool,
# not the game: it links the engine and the editor's session for the scene
# saver. samples/last_rotor/project is its output; last_rotor_town_export
# writes it afresh and fails if the committed copy differs (level.cpp changed:
# run the tool on samples/last_rotor/project and commit what it wrote).
if(TARGET editor_core AND TARGET engine_cooking)
    add_executable(last_rotor_export_town tools/export_town.cpp)
    target_link_libraries(last_rotor_export_town PRIVATE engine_capi engine_cooking editor_core)
    target_include_directories(last_rotor_export_town PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(last_rotor_export_town PRIVATE
        LAST_ROTOR_KIT="$<TARGET_FILE:last_rotor_kit>")
    target_compile_features(last_rotor_export_town PRIVATE cxx_std_17)
    set_target_properties(last_rotor_export_town PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
    add_dependencies(last_rotor_export_town last_rotor_kit)
endif()
if(TARGET last_rotor_export_town AND BUILD_TESTING)
    add_test(NAME last_rotor_town_export
             COMMAND last_rotor_export_town --check ${CMAKE_CURRENT_SOURCE_DIR}/project
             WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
    set_tests_properties(last_rotor_town_export PROPERTIES LABELS unit TIMEOUT 120)
endif()
