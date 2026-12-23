# Writes OUT (a header naming the commit and time of this build). Run on every
# build by the naab_build_info target, not at configure time: the commit CMake
# saw when it last configured is not the commit being compiled (observed: a
# binary built from 447b4676 would have said 0eab73c5).
#
#   cmake -DSRC=<repo root> -DOUT=<header> -P build_info.cmake
#
# The header is rewritten, with a new time, only when the source it describes
# changed, so an unchanged tree relinks nothing. "-dirty" means the compiled
# sources differ from the commit. Outside a git checkout of this repository
# (a release tarball, or one unpacked inside another repository) the commit is
# "unknown": a wrong answer would be worse than none.
set(hash "unknown")
set(state "none")
find_program(GIT_BIN git)
if(GIT_BIN)
    execute_process(COMMAND "${GIT_BIN}" rev-parse --show-toplevel
        WORKING_DIRECTORY "${SRC}" OUTPUT_VARIABLE top RESULT_VARIABLE rc
        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(rc EQUAL 0)
        get_filename_component(top "${top}" REALPATH)
        get_filename_component(src_real "${SRC}" REALPATH)
        if(top STREQUAL src_real)
            execute_process(COMMAND "${GIT_BIN}" rev-parse --short=12 HEAD
                WORKING_DIRECTORY "${SRC}" OUTPUT_VARIABLE hash RESULT_VARIABLE rc
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            if(NOT rc EQUAL 0)
                set(hash "unknown")
            endif()
            execute_process(COMMAND "${GIT_BIN}" diff HEAD -- src include cmake CMakeLists.txt external
                WORKING_DIRECTORY "${SRC}" OUTPUT_VARIABLE changes ERROR_QUIET)
            if(NOT changes STREQUAL "")
                string(SHA256 state "${changes}")
                set(hash "${hash}-dirty")
            endif()
        endif()
    endif()
endif()

set(key "// source: ${hash} ${state}")
if(EXISTS "${OUT}")
    file(STRINGS "${OUT}" old LIMIT_COUNT 1)
    if(old STREQUAL key)
        return()
    endif()
endif()
string(TIMESTAMP now "%Y-%m-%d %H:%M:%S UTC" UTC)
file(WRITE "${OUT}" "${key}\n#define NAAB_BUILD_COMMIT \"${hash}\"\n#define NAAB_BUILD_TIME \"${now}\"\n")
