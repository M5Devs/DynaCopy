cmake_minimum_required(VERSION 3.15)
project(DynaCopy VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(DYNACOPY_STATIC_RUNTIME "Link the C/C++ runtime statically for portability" OFF)
option(DYNACOPY_BUILD_TESTS "Build the test suite" ON)
option(DYNACOPY_WERROR "Treat compiler warnings as errors" OFF)

if(DYNACOPY_STATIC_RUNTIME)
    if(MSVC)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    else()
        add_link_options(-static-libstdc++ -static-libgcc)
    endif()
endif()

function(dynacopy_apply_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive-)
        if(DYNACOPY_WERROR)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        if(DYNACOPY_WERROR)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

if(WIN32)
    set(DYNACOPY_PLATFORM_SOURCES src/platform/win32/win32_fs.cpp)
else()
    set(DYNACOPY_PLATFORM_SOURCES src/platform/posix/posix_fs.cpp)
endif()

add_library(dynacopy STATIC
    src/core/buffer_pool.cpp
    src/core/thread_pool.cpp
    src/core/retry.cpp
    src/core/hash.cpp
    src/core/filter.cpp
    src/core/coordinator.cpp
    ${DYNACOPY_PLATFORM_SOURCES}
)
add_library(DynaCopy::dynacopy ALIAS dynacopy)
target_include_directories(dynacopy PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
dynacopy_apply_warnings(dynacopy)

if(NOT WIN32)
    target_compile_definitions(dynacopy PUBLIC _FILE_OFFSET_BITS=64 _LARGEFILE_SOURCE)
endif()

find_package(Threads REQUIRED)
target_link_libraries(dynacopy PUBLIC Threads::Threads)

add_executable(dynacopy_cli src/cli/main.cpp)
set_target_properties(dynacopy_cli PROPERTIES OUTPUT_NAME dynacopy)
target_link_libraries(dynacopy_cli PRIVATE dynacopy)
if(WIN32)
    target_link_libraries(dynacopy_cli PRIVATE shell32)
endif()
dynacopy_apply_warnings(dynacopy_cli)

include(GNUInstallDirs)
install(TARGETS dynacopy dynacopy_cli
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/dynacopy DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(DYNACOPY_BUILD_TESTS)
    enable_testing()
    set(DYNACOPY_TESTS
        test_buffer_pool
        test_thread_pool
        test_pal
        test_retry
        test_fastpath
        test_control
        test_symlinks
        test_integration
        test_hash
        test_filters
        test_modes
    )
    foreach(test_name IN LISTS DYNACOPY_TESTS)
        add_executable(dynacopy_${test_name} tests/${test_name}.cpp)
        target_link_libraries(dynacopy_${test_name} PRIVATE dynacopy)
        target_include_directories(dynacopy_${test_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        dynacopy_apply_warnings(dynacopy_${test_name})
        add_test(NAME ${test_name} COMMAND dynacopy_${test_name})
        set_tests_properties(${test_name} PROPERTIES TIMEOUT 240)
    endforeach()

    add_test(NAME cli_smoke
        COMMAND ${CMAKE_COMMAND}
            -DDYNACOPY=$<TARGET_FILE:dynacopy_cli>
            -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}/cli_smoke
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke.cmake
    )
    set_tests_properties(cli_smoke PROPERTIES TIMEOUT 120)
endif()
