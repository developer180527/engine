# ── cli_bad_input_test — CLI tools given bad input say so and exit (BUG-0118) ──
#
# An adversarial pass over the tools (2026-12-03) found these, each fixed:
#   - a 100,000-character path aborted seven tools (an uncaught
#     std::filesystem_error: "File name too long"), exit 134 and no message
#   - --addon-result=<an empty directory> DELETED that directory
#     (engine_module_probe, engine_build), even when the run then failed
#   - engine_player --frames took "1e3" as 1, "abc" as 0 (and then said
#     "--headless needs --frames N"), and a 20-digit number as LONG_MAX
#   - the fuzzers ran a 1000-iteration explore for --help or --bogus,
#     "--iterations -1" was 2^64 iterations, and "--corpus" with no directory
#     ran explore and printed ALL PASS
#   - sim_profile ran the whole profile for --help, and a scale of 1000000 was
#     a signed overflow (UBSan)
#   - engine_project create dir/ said "project name is empty"
#
# Each tool runs in an empty directory, with HOME there too, so nothing
# outside WORK is touched (engine_project records projects under HOME).
#
#   cmake -DTOOLS="path|path|..." -DWORK=<scratch dir> -P cli_bad_input_test.cmake
if(NOT TOOLS OR NOT WORK)
    message(FATAL_ERROR "cli_bad_input_test: pass -DTOOLS and -DWORK")
endif()
string(REPLACE "|" ";" TOOLS "${TOOLS}")
foreach(tool IN LISTS TOOLS)
    get_filename_component(name "${tool}" NAME_WE)
    set(T_${name} "${tool}")
endforeach()

set(failures 0)
set(case 0)
# run(<label> <args...>): sets rc, out, err, dir (the case's own directory).
macro(run label)
    math(EXPR case "${case} + 1")
    set(dir "${WORK}/c${case}")
    file(REMOVE_RECURSE "${dir}")
    file(MAKE_DIRECTORY "${dir}/home")
    # HOME set here, not with `cmake -E env`: that runs the tool as its child
    # and reports a child killed by a signal as exit 1, which hid the aborts.
    set(ENV{HOME} "${dir}/home")
    execute_process(COMMAND ${ARGN}
                    WORKING_DIRECTORY "${dir}"
                    INPUT_FILE /dev/null
                    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err
                    TIMEOUT 60)
    set(_label "${label}")
endmacro()
macro(expect cond why)
    if(${cond})
        message(STATUS "  ok    ${_label}")
    else()
        string(SUBSTRING "${err}" 0 300 _e)
        message(STATUS "  FAIL  ${_label}: ${why} (exit '${rc}'; stderr: ${_e})")
        math(EXPR failures "${failures} + 1")
    endif()
endmacro()

# 1. A path too long for the OS: an exit code and a message, not an abort.
# Windows refuses to start a process whose command line passes 32767 characters,
# so there the tool never ran; 20000 is still far past any path it allows.
set(longLen 100000)
if(CMAKE_HOST_WIN32)
    set(longLen 20000)
endif()
string(REPEAT "a" ${longLen} L)
foreach(spec "engine_cook" "engine_build" "engine_project;create" "engine_module_probe"
             "scene_resave" "profiler_frames")
    list(POP_FRONT spec name)
    set(pre ${spec})
    if(NOT T_${name})
        continue()
    endif()
    run("${name} ${pre} <${longLen} chars>" "${T_${name}}" ${pre} "${L}")
    set(ok FALSE)
    if(rc MATCHES "^[1-5]$" AND NOT err STREQUAL "")
        set(ok TRUE)
    endif()
    expect(ok "want exit 1-5 with a message")
endforeach()

# 2. --addon-result naming a directory never deletes it.
foreach(name engine_module_probe engine_build)
    if(NOT T_${name})
        continue()
    endif()
    set(_keep "${WORK}/keep_${name}")
    file(REMOVE_RECURSE "${_keep}")
    file(MAKE_DIRECTORY "${_keep}")
    run("${name} --addon-result=<an empty directory>" "${T_${name}}"
        "--addon-result=${_keep}" "${WORK}/no-such-input")
    set(ok FALSE)
    if(IS_DIRECTORY "${_keep}" AND rc MATCHES "^[1-9]$")
        set(ok TRUE)
    endif()
    expect(ok "the directory must survive and the run fail")
endforeach()

# 3. engine_player --frames: a whole number from 1, or exit 2 at once.
if(T_engine_player)
    foreach(v abc 1e3 99999999999999999999 -5 0 "")
        run("engine_player --headless --frames '${v}'" "${T_engine_player}" --headless --frames "${v}")
        set(ok FALSE)
        if(rc STREQUAL "2" AND err MATCHES "--frames")
            set(ok TRUE)
        endif()
        expect(ok "want exit 2 naming --frames")
    endforeach()
endif()

# 4. The fuzzers and sim_profile keep the CLI contract, and refuse bad numbers.
foreach(name fuzz_take_decode fuzz_cube_lut sim_profile)
    if(NOT T_${name})
        continue()
    endif()
    run("${name} --help" "${T_${name}}" --help)
    set(ok FALSE)
    if(rc STREQUAL "0" AND out MATCHES "[Uu]sage")
        set(ok TRUE)
    endif()
    expect(ok "want exit 0 with usage on stdout")
    run("${name} --bogus" "${T_${name}}" --bogus)
    set(ok FALSE)
    if(rc STREQUAL "2" AND err MATCHES "unknown option")
        set(ok TRUE)
    endif()
    expect(ok "want exit 2 and 'unknown option'")
endforeach()
foreach(name fuzz_take_decode fuzz_cube_lut)
    if(NOT T_${name})
        continue()
    endif()
    foreach(args "--iterations;-1" "--iterations;abc" "--iterations" "--corpus" "--seed;1x")
        string(REPLACE ";" " " shown "${args}")
        run("${name} ${shown}" "${T_${name}}" ${args})
        set(ok FALSE)
        if(rc STREQUAL "2")
            set(ok TRUE)
        endif()
        expect(ok "want exit 2")
    endforeach()
endforeach()
if(T_sim_profile)
    run("sim_profile 1000000" "${T_sim_profile}" 1000000)
    set(ok FALSE)
    if(rc STREQUAL "2")
        set(ok TRUE)
    endif()
    expect(ok "want exit 2: 5000 * scale must fit an int")
endif()

# 5. engine_project create with a trailing slash names the directory.
if(T_engine_project)
    set(_made "${WORK}/slash_project")
    file(REMOVE_RECURSE "${_made}")
    run("engine_project create <dir>/" "${T_engine_project}" create "${_made}/")
    set(ok FALSE)
    if(rc STREQUAL "0" AND EXISTS "${_made}/project.json")
        file(READ "${_made}/project.json" pj)
        if(pj MATCHES "\"slash_project\"")
            set(ok TRUE)
        endif()
    endif()
    expect(ok "want the project made and named after the directory")
endif()

# 6. Bad input refused by name, not tolerated in silence (WO-107).
if(T_engine_module_probe)
    run("engine_module_probe --addon-manifest --bogus" "${T_engine_module_probe}" --addon-manifest --bogus)
    set(ok FALSE)
    if(rc STREQUAL "2" AND err MATCHES "--addon-manifest")
        set(ok TRUE)
    endif()
    expect(ok "want exit 2 naming --addon-manifest")
endif()
if(T_engine_cook_worker)
    foreach(v abc 12x -1)
        run("engine_cook_worker <memCapMB> '${v}'" "${T_engine_cook_worker}" a.png out res "${v}")
        set(ok FALSE)
        if(rc STREQUAL "2" AND err MATCHES "memCapMB")
            set(ok TRUE)
        endif()
        expect(ok "want exit 2 naming <memCapMB>")
    endforeach()
    # A result file that cannot be written is said, naming it.
    file(WRITE "${WORK}/worker_src.png" "not a png")
    run("engine_cook_worker, an unwritable result file" "${T_engine_cook_worker}"
        "${WORK}/worker_src.png" "${WORK}/worker_out" "${WORK}/no-such-dir/result" 0)
    set(ok FALSE)
    if(NOT rc STREQUAL "0" AND err MATCHES "no-such-dir/result")
        set(ok TRUE)
    endif()
    expect(ok "want non-zero naming the result file")
endif()
if(T_import_digest)
    run("import_digest gltf x" "${T_import_digest}" gltf x.gltf)
    set(ok FALSE)
    if(rc STREQUAL "2" AND err MATCHES "'gltf'")
        set(ok TRUE)
    endif()
    expect(ok "want exit 2 naming the unknown front end")
    run("import_digest cgltf <missing file>" "${T_import_digest}" cgltf "${WORK}/no-such.gltf")
    set(ok FALSE)
    if(rc STREQUAL "1" AND err MATCHES "no-such.gltf")
        set(ok TRUE)
    endif()
    expect(ok "want exit 1 naming the file")
endif()
if(T_engine_cook)
    # From a directory outside any project: WORK is in the build tree, under
    # the checkout, where a project.json may be found by the search up.
    # (An empty argument cannot be passed from here; CMake drops it.)
    set(_tmp "$ENV{TMPDIR}")
    if(NOT _tmp)
        set(_tmp "$ENV{TEMP}")
    endif()
    if(NOT _tmp)
        set(_tmp "/tmp")
    endif()
    set(_lone "${_tmp}/engine_cli_bad_input_lone")
    file(REMOVE_RECURSE "${_lone}")
    file(MAKE_DIRECTORY "${_lone}")
    execute_process(COMMAND "${T_engine_cook}" WORKING_DIRECTORY "${_lone}" INPUT_FILE /dev/null
                    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
    set(_label "engine_cook, no project here or above")
    file(GLOB _made_here RELATIVE "${_lone}" "${_lone}/*")
    set(ok FALSE)
    if(rc STREQUAL "2" AND NOT _made_here AND err MATCHES "no project")
        set(ok TRUE)
    endif()
    expect(ok "want exit 2 and nothing made (made: ${_made_here})")
    file(REMOVE_RECURSE "${_lone}")
endif()
if(T_engine_cook)
    # Templates (WO-110): a .prefab cooks to .cache/prefabs/<name>.cooked, the
    # name a game spawns it by. Two with one name: the cook fails, naming both.
    set(_pf "${WORK}/prefab_project")
    file(REMOVE_RECURSE "${_pf}")
    file(WRITE "${_pf}/project.json" "{\"name\":\"pf\"}")
    set(_crate "{\"prefab\":1,\"entities\":[{\"id\":6840221573412365841,\"name\":\"Crate\"}]}")
    file(WRITE "${_pf}/assets/prefabs/Crate.prefab" "${_crate}")
    execute_process(COMMAND "${T_engine_cook}" WORKING_DIRECTORY "${_pf}" INPUT_FILE /dev/null
                    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 120)
    set(_label "engine_cook, a template")
    set(ok FALSE)
    if(rc STREQUAL "0" AND EXISTS "${_pf}/.cache/prefabs/Crate.cooked")
        set(ok TRUE)
    endif()
    expect(ok "want exit 0 and .cache/prefabs/Crate.cooked")
    file(WRITE "${_pf}/assets/more/Crate.prefab" "${_crate}")
    execute_process(COMMAND "${T_engine_cook}" WORKING_DIRECTORY "${_pf}" INPUT_FILE /dev/null
                    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 120)
    set(_label "engine_cook, two templates with one name")
    set(ok FALSE)
    if(rc STREQUAL "1" AND "${out}${err}" MATCHES "assets/prefabs/Crate.prefab is not cooked: assets/more/Crate.prefab")
        set(ok TRUE)
    endif()
    expect(ok "want exit 1 naming both")
    file(REMOVE_RECURSE "${_pf}")
endif()
foreach(name scene_resave profiler_frames)
    if(NOT T_${name})
        continue()
    endif()
    run("${name} <a directory that does not exist>" "${T_${name}}" "${WORK}/nowhere_${name}/deep")
    set(ok FALSE)
    if(NOT rc STREQUAL "0" AND NOT EXISTS "${WORK}/nowhere_${name}")
        set(ok TRUE)
    endif()
    expect(ok "want a refusal, and no directory made")
endforeach()

# A refused module's temporary copy is deleted (WO-107). The probe loads as a
# reloading host does, through a copy in the temp directory, pointed here at
# an empty one. POSIX: there TMPDIR is the temp directory.
if(T_engine_module_probe AND NOT CMAKE_HOST_WIN32)
    file(GLOB _refused "${ABI_GATE_DIR}/*abi_gate_api_version.*")
    file(WRITE "${WORK}/not_a_library.dylib" "not a library")
    list(APPEND _refused "${WORK}/not_a_library.dylib")
    foreach(_m IN LISTS _refused)
        get_filename_component(_mn "${_m}" NAME)
        set(_tmpd "${WORK}/probe_tmp")
        file(REMOVE_RECURSE "${_tmpd}")
        file(MAKE_DIRECTORY "${_tmpd}")
        set(ENV{TMPDIR} "${_tmpd}/")
        run("engine_module_probe, refused ${_mn}: its copy" "${T_engine_module_probe}" "${_m}")
        unset(ENV{TMPDIR})
        file(GLOB _left "${_tmpd}/*")
        set(ok FALSE)
        if(out MATCHES "module 0 refused" AND NOT _left)   # a refusal is the probe's answer: exit 0
            set(ok TRUE)
        endif()
        expect(ok "want a refusal, and no copy left (left: ${_left})")
    endforeach()
endif()

# scene_resave says what it drops (WO-107).
if(T_scene_resave)
    set(_rp "${WORK}/resave_project")
    file(REMOVE_RECURSE "${_rp}")
    file(MAKE_DIRECTORY "${_rp}/assets" "${_rp}/scenes")
    file(WRITE "${_rp}/project.json" "{}")
    file(WRITE "${_rp}/scenes/main.scene" [=[{"version": 1, "entities": [
 {"id": 1, "name": "kept", "transform": {"position": [1, 2, 3]}},
 {"id": 2, "name": "bare"},
 {"id": 3, "name": "orphan", "parentId": 99, "transform": {}},
 {"id": 4, "name": "stringy", "transform": {"position": ["a", 0, 0]}}]}]=])
    run("scene_resave, a scene it cannot keep whole" "${T_scene_resave}" "${_rp}"
        "${_rp}/scenes/main.scene" "${_rp}/out.scene")
    set(ok FALSE)
    if(rc STREQUAL "0" AND err MATCHES "'bare' is not in the saved scene" AND err MATCHES "parentId. 99"
       AND err MATCHES "transform.position")
        set(ok TRUE)
    endif()
    expect(ok "want each drop named on stderr")
    file(WRITE "${_rp}/scenes/x.scene" [=[{"version": 1, "entities": "x"}]=])
    run("scene_resave, entities not a list" "${T_scene_resave}" "${_rp}" "${_rp}/scenes/x.scene" "${_rp}/out2.scene")
    set(ok FALSE)
    if(err MATCHES "\"entities\" is not a list")
        set(ok TRUE)
    endif()
    expect(ok "want the key named")
endif()

if(failures GREATER 0)
    message(FATAL_ERROR "cli_bad_input_test: ${failures} failure(s)")
endif()
message(STATUS "cli_bad_input_test: all passed")
