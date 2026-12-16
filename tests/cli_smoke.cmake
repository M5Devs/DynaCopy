# CLI smoke test driven by ctest.
# Usage: cmake -DDYNACOPY=<binary> -DWORKDIR=<scratch> -P cli_smoke.cmake

if(NOT DEFINED DYNACOPY)
    message(FATAL_ERROR "DYNACOPY is not set")
endif()
if(NOT DEFINED WORKDIR)
    message(FATAL_ERROR "WORKDIR is not set")
endif()

file(REMOVE_RECURSE "${WORKDIR}")
file(MAKE_DIRECTORY "${WORKDIR}/src/nested")

file(WRITE "${WORKDIR}/src/hello.txt" "hello dynacopy\n")
file(WRITE "${WORKDIR}/src/nested/data.bin" "0123456789")
file(WRITE "${WORKDIR}/src/nested/empty.dat" "")

execute_process(
    COMMAND "${DYNACOPY}" "${WORKDIR}/src" "${WORKDIR}/dst" --threads 2
    RESULT_VARIABLE copy_rc
    OUTPUT_VARIABLE copy_out
    ERROR_VARIABLE copy_err
)
if(NOT copy_rc EQUAL 0)
    message(FATAL_ERROR "dynacopy failed (${copy_rc})\nstdout: ${copy_out}\nstderr: ${copy_err}")
endif()

file(READ "${WORKDIR}/dst/hello.txt" hello)
if(NOT hello STREQUAL "hello dynacopy\n")
    message(FATAL_ERROR "hello.txt mismatch: '${hello}'")
endif()

file(READ "${WORKDIR}/dst/nested/data.bin" data)
if(NOT data STREQUAL "0123456789")
    message(FATAL_ERROR "data.bin mismatch: '${data}'")
endif()

file(SIZE "${WORKDIR}/dst/nested/empty.dat" empty_size)
if(NOT empty_size EQUAL 0)
    message(FATAL_ERROR "empty.dat should be empty, got ${empty_size} bytes")
endif()

execute_process(COMMAND "${DYNACOPY}" --help RESULT_VARIABLE help_rc OUTPUT_QUIET)
if(NOT help_rc EQUAL 0)
    message(FATAL_ERROR "--help failed (${help_rc})")
endif()

execute_process(COMMAND "${DYNACOPY}" --version RESULT_VARIABLE version_rc OUTPUT_QUIET)
if(NOT version_rc EQUAL 0)
    message(FATAL_ERROR "--version failed (${version_rc})")
endif()

execute_process(
    COMMAND "${DYNACOPY}" --bogus-option
    RESULT_VARIABLE bad_rc
    OUTPUT_QUIET
    ERROR_QUIET
)
if(bad_rc EQUAL 0)
    message(FATAL_ERROR "unknown option should fail")
endif()

file(REMOVE_RECURSE "${WORKDIR}")
message(STATUS "cli smoke test passed")
