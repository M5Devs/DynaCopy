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
    COMMAND "${DYNACOPY}" "${WORKDIR}/src" "${WORKDIR}/dst"
            --threads 2 --retries 2 --wait 0 --symlinks skip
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

# Re-running with --no-overwrite must skip the existing files and succeed.
execute_process(
    COMMAND "${DYNACOPY}" "${WORKDIR}/src" "${WORKDIR}/dst" --no-overwrite
    RESULT_VARIABLE skip_rc
    OUTPUT_VARIABLE skip_out
    ERROR_VARIABLE skip_err
)
if(NOT skip_rc EQUAL 0)
    message(FATAL_ERROR "dynacopy --no-overwrite failed (${skip_rc})\nstdout: ${skip_out}\nstderr: ${skip_err}")
endif()
if(NOT skip_out MATCHES "Skipped: 3")
    message(FATAL_ERROR "expected 3 skipped files, got:\n${skip_out}")
endif()

# M3: verification, dry-run, filters, sync and mirror through the CLI.
execute_process(
    COMMAND "${DYNACOPY}" "${WORKDIR}/src" "${WORKDIR}/dst_verify"
            --threads 2 --verify
    RESULT_VARIABLE verify_rc
    OUTPUT_VARIABLE verify_out
    ERROR_VARIABLE verify_err
)
if(NOT verify_rc EQUAL 0)
    message(FATAL_ERROR "dynacopy --verify failed (${verify_rc})\nstdout: ${verify_out}\nstderr: ${verify_err}")
endif()
if(NOT verify_out MATCHES "Verified: 3")
    message(FATAL_ERROR "expected 3 verified files, got:\n${verify_out}")
endif()

execute_process(
    COMMAND "${DYNACOPY}" "${WORKDIR}/src" "${WORKDIR}/dst_dry"
            --dry-run --mirror --move --exclude "*.tmp"
    RESULT_VARIABLE dry_rc
    OUTPUT_VARIABLE dry_out
    ERROR_VARIABLE dry_err
)
if(NOT dry_rc EQUAL 0)
    message(FATAL_ERROR "dynacopy --dry-run failed (${dry_rc})\nstdout: ${dry_out}\nstderr: ${dry_err}")
endif()
if(NOT dry_out MATCHES "Dry run")
    message(FATAL_ERROR "expected dry-run summary, got:\n${dry_out}")
endif()
if(EXISTS "${WORKDIR}/dst_dry")
    message(FATAL_ERROR "--dry-run must not create the destination")
endif()

file(WRITE "${WORKDIR}/src/skip.tmp" "excluded")
execute_process(
    COMMAND "${DYNACOPY}" "${WORKDIR}/src" "${WORKDIR}/dst_filter"
            --threads 2 --exclude "*.tmp"
    RESULT_VARIABLE filter_rc
    OUTPUT_VARIABLE filter_out
    ERROR_VARIABLE filter_err
)
if(NOT filter_rc EQUAL 0)
    message(FATAL_ERROR "dynacopy --exclude failed (${filter_rc})\nstdout: ${filter_out}\nstderr: ${filter_err}")
endif()
if(EXISTS "${WORKDIR}/dst_filter/skip.tmp")
    message(FATAL_ERROR "--exclude did not filter skip.tmp")
endif()

file(WRITE "${WORKDIR}/dst_filter/extra.txt" "extra")
execute_process(
    COMMAND "${DYNACOPY}" "${WORKDIR}/src" "${WORKDIR}/dst_filter"
            --threads 2 --mirror --exclude "*.tmp"
    RESULT_VARIABLE mirror_rc
    OUTPUT_VARIABLE mirror_out
    ERROR_VARIABLE mirror_err
)
if(NOT mirror_rc EQUAL 0)
    message(FATAL_ERROR "dynacopy --mirror failed (${mirror_rc})\nstdout: ${mirror_out}\nstderr: ${mirror_err}")
endif()
if(EXISTS "${WORKDIR}/dst_filter/extra.txt")
    message(FATAL_ERROR "--mirror did not delete extra.txt")
endif()
if(NOT EXISTS "${WORKDIR}/src/skip.tmp")
    message(FATAL_ERROR "--mirror or --exclude deleted an excluded source file")
endif()

execute_process(
    COMMAND "${DYNACOPY}" "${WORKDIR}/src" "${WORKDIR}/dst_include"
            --threads 2 --include "*.txt"
    RESULT_VARIABLE include_rc
    OUTPUT_VARIABLE include_out
    ERROR_VARIABLE include_err
)
if(NOT include_rc EQUAL 0)
    message(FATAL_ERROR "dynacopy --include failed (${include_rc})\nstdout: ${include_out}\nstderr: ${include_err}")
endif()
if(NOT EXISTS "${WORKDIR}/dst_include/hello.txt")
    message(FATAL_ERROR "--include did not copy hello.txt")
endif()
if(EXISTS "${WORKDIR}/dst_include/nested/data.bin")
    message(FATAL_ERROR "--include copied a non-matching file")
endif()

file(REMOVE "${WORKDIR}/src/skip.tmp")
execute_process(
    COMMAND "${DYNACOPY}" "${WORKDIR}/src" "${WORKDIR}/dst_verify"
            --threads 2 --sync
    RESULT_VARIABLE sync_rc
    OUTPUT_VARIABLE sync_out
    ERROR_VARIABLE sync_err
)
if(NOT sync_rc EQUAL 0)
    message(FATAL_ERROR "dynacopy --sync failed (${sync_rc})\nstdout: ${sync_out}\nstderr: ${sync_err}")
endif()
if(NOT sync_out MATCHES "Skipped: 3")
    message(FATAL_ERROR "expected 3 sync-skipped files, got:\n${sync_out}")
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

execute_process(
    COMMAND "${DYNACOPY}" "${WORKDIR}/src" "${WORKDIR}/dst_bad"
            --symlinks nonsense
    RESULT_VARIABLE bad_mode_rc
    OUTPUT_QUIET
    ERROR_QUIET
)
if(bad_mode_rc EQUAL 0)
    message(FATAL_ERROR "invalid --symlinks value should fail")
endif()

file(REMOVE_RECURSE "${WORKDIR}")
message(STATUS "cli smoke test passed")
