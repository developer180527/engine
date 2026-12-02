# ── cli_contract_test — every engine CLI tool keeps the same argument contract ──
#
#   <tool> --help    exit 0, usage on stdout, and nothing else done
#   <tool> --bogus   exit 2, "unknown option" on stderr, and nothing done
#
# WO-063 found the opposite in most of them: engine_cook --help cooked whatever
# project it found from the cwd, engine_player --help ran the game,
# engine_host --help opened a window and scaffolded a project called "--help",
# and scene_resave / profiler_frames took --bogus as a project directory.
#
# "Nothing done" is checked as nothing WRITTEN: each tool runs in an empty
# directory that must still be empty afterwards. A tool that ignores the flag
# and runs gets caught by the exit code, the missing text, the timeout, or the
# files it leaves behind.
#
#   cmake -DTOOLS="path|path|..." -DWORK=<scratch dir> -P cli_contract_test.cmake
if(NOT TOOLS OR NOT WORK)
    message(FATAL_ERROR "cli_contract_test: pass -DTOOLS and -DWORK")
endif()
string(REPLACE "|" ";" TOOLS "${TOOLS}")

set(failures 0)
foreach(tool IN LISTS TOOLS)
    get_filename_component(name "${tool}" NAME_WE)
    foreach(arg --help --bogus)
        set(dir "${WORK}/${name}${arg}")
        file(REMOVE_RECURSE "${dir}")
        file(MAKE_DIRECTORY "${dir}")
        execute_process(COMMAND "${tool}" ${arg}
                        WORKING_DIRECTORY "${dir}"
                        INPUT_FILE /dev/null
                        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err
                        TIMEOUT 20)
        set(why "")
        if(arg STREQUAL "--help")
            if(NOT rc STREQUAL "0")
                string(APPEND why " exit ${rc}, want 0;")
            endif()
            if(NOT out MATCHES "[Uu]sage")
                string(APPEND why " no usage on stdout;")
            endif()
        else()
            if(NOT rc STREQUAL "2")
                string(APPEND why " exit ${rc}, want 2;")
            endif()
            if(NOT err MATCHES "unknown option '--bogus'")
                string(APPEND why " stderr does not name the unknown option;")
            endif()
        endif()
        file(GLOB_RECURSE left LIST_DIRECTORIES true RELATIVE "${dir}" "${dir}/*")
        if(left)
            string(APPEND why " wrote ${left};")
        endif()
        if(why)
            math(EXPR failures "${failures} + 1")
            message("  FAIL  ${name} ${arg}:${why}")
        else()
            message("  ok    ${name} ${arg}")
        endif()
        file(REMOVE_RECURSE "${dir}")
    endforeach()
endforeach()

if(failures GREATER 0)
    message(FATAL_ERROR "cli_contract_test: ${failures} failure(s)")
endif()
message("cli_contract_test: all tools keep the contract")
