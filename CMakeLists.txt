cmake_minimum_required(VERSION 3.15)
project(DynaCopy VERSION 0.7.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(DYNACOPY_STATIC_RUNTIME "Link the C/C++ runtime statically for portability" OFF)
option(DYNACOPY_BUILD_TESTS "Build the test suite" ON)
option(DYNACOPY_BUILD_GUI "Build the optional SDL2/Dear ImGui GUI" ON)
option(DYNACOPY_GUI_FETCH_DEPS "Fetch SDL2/ImGui when system packages are unavailable" ON)
option(DYNACOPY_BUILD_INTEGRATION "Build shell integration tools and Windows COM DLL" ON)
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
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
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
    src/core/collision.cpp
    src/core/config.cpp
    src/core/throttle.cpp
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

# GUI state/controller library: no SDL2, ImGui, or display dependency.
add_library(dynacopy_gui_model STATIC
    src/gui/gui_model.cpp
)
target_link_libraries(dynacopy_gui_model PUBLIC dynacopy)
target_include_directories(dynacopy_gui_model PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
dynacopy_apply_warnings(dynacopy_gui_model)

if(DYNACOPY_BUILD_INTEGRATION)
    set(DYNACOPY_INTEGRATION_PLATFORM_SOURCES
        src/integration/clipboard_parse.cpp
        src/integration/launcher.cpp
    )
    if(WIN32)
        list(APPEND DYNACOPY_INTEGRATION_PLATFORM_SOURCES
            src/integration/win32/integration_win32.cpp
            src/integration/win32/clipboard_win32.cpp
        )
    else()
        list(APPEND DYNACOPY_INTEGRATION_PLATFORM_SOURCES
            src/integration/posix/integration_posix.cpp
            src/integration/posix/clipboard_posix.cpp
        )
    endif()

    add_library(dynacopy_integration STATIC ${DYNACOPY_INTEGRATION_PLATFORM_SOURCES})
    target_link_libraries(dynacopy_integration PUBLIC dynacopy)
    target_include_directories(dynacopy_integration PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
        ${CMAKE_CURRENT_SOURCE_DIR}/src/integration
    )
    dynacopy_apply_warnings(dynacopy_integration)

    if(WIN32)
        target_link_libraries(dynacopy_integration PUBLIC
            advapi32 shell32 shlwapi ole32 oleaut32 user32 uuid)
    endif()

    add_executable(dynacopy_integrate src/integration/main.cpp)
    set_target_properties(dynacopy_integrate PROPERTIES OUTPUT_NAME dynacopy-integrate)
    target_link_libraries(dynacopy_integrate PRIVATE dynacopy_integration)
    dynacopy_apply_warnings(dynacopy_integrate)

    add_executable(dynacopy_paste src/integration/paste_main.cpp)
    set_target_properties(dynacopy_paste PROPERTIES OUTPUT_NAME dynacopy-paste)
    target_link_libraries(dynacopy_paste PRIVATE dynacopy_integration)
    dynacopy_apply_warnings(dynacopy_paste)

    add_executable(dynacopy_paste_active src/integration/paste_main.cpp)
    set_target_properties(dynacopy_paste_active PROPERTIES
        OUTPUT_NAME dynacopy-paste-active)
    target_link_libraries(dynacopy_paste_active PRIVATE dynacopy_integration)
    dynacopy_apply_warnings(dynacopy_paste_active)

    if(WIN32)
        add_executable(dynacopy_agent src/integration/win32/agent_win32.cpp)
        target_link_libraries(dynacopy_agent PRIVATE dynacopy_integration
            shell32 shlwapi ole32 oleaut32 user32 advapi32 uuid)
    else()
        add_executable(dynacopy_agent src/integration/posix/agent_posix.cpp)
        target_link_libraries(dynacopy_agent PRIVATE dynacopy_integration)
    endif()
    set_target_properties(dynacopy_agent PROPERTIES OUTPUT_NAME dynacopy-agent)
    dynacopy_apply_warnings(dynacopy_agent)

    if(WIN32)
        add_library(dynacopy_shell SHARED
            src/integration/win32/shell_extension.cpp
            src/integration/win32/clipboard_win32.cpp
            src/integration/clipboard_parse.cpp
            src/integration/win32/dynacopy_shell.def
        )
        target_include_directories(dynacopy_shell PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/include
        )
        target_compile_definitions(dynacopy_shell PRIVATE
            _WIN32_WINNT=0x0601 WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(dynacopy_shell PRIVATE
            advapi32 ole32 oleaut32 shell32 shlwapi user32 uuid)
        set_target_properties(dynacopy_shell PROPERTIES PREFIX "")
        dynacopy_apply_warnings(dynacopy_shell)
    endif()
endif()

add_executable(dynacopy_cli src/cli/main.cpp)
set_target_properties(dynacopy_cli PROPERTIES OUTPUT_NAME dynacopy)
target_link_libraries(dynacopy_cli PRIVATE dynacopy)
if(WIN32)
    target_link_libraries(dynacopy_cli PRIVATE shell32)
endif()
dynacopy_apply_warnings(dynacopy_cli)

if(DYNACOPY_BUILD_GUI)
    find_package(SDL2 CONFIG QUIET)
    set(DYNACOPY_SDL2_TARGET "")
    if(TARGET SDL2::SDL2)
        set(DYNACOPY_SDL2_TARGET SDL2::SDL2)
    elseif(NOT CMAKE_CROSSCOMPILING AND SDL2_FOUND AND SDL2_LIBRARIES)
        add_library(dynacopy_sdl2 INTERFACE)
        if(SDL2_INCLUDE_DIRS)
            target_include_directories(dynacopy_sdl2 INTERFACE ${SDL2_INCLUDE_DIRS})
        endif()
        target_link_libraries(dynacopy_sdl2 INTERFACE ${SDL2_LIBRARIES})
        set(DYNACOPY_SDL2_TARGET dynacopy_sdl2)
    else()
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(SDL2 QUIET IMPORTED_TARGET sdl2)
            if(SDL2_FOUND)
                set(DYNACOPY_SDL2_TARGET PkgConfig::SDL2)
            endif()
        endif()
    endif()

    if(NOT DYNACOPY_SDL2_TARGET AND DYNACOPY_GUI_FETCH_DEPS)
        include(FetchContent)
        FetchContent_Declare(SDL2
            GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
            GIT_TAG release-2.30.9
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(SDL2)
        if(TARGET SDL2::SDL2)
            set(DYNACOPY_SDL2_TARGET SDL2::SDL2)
        elseif(TARGET SDL2)
            set(DYNACOPY_SDL2_TARGET SDL2)
        endif()
    endif()

    if(NOT DYNACOPY_SDL2_TARGET)
        message(WARNING
            "DYNACOPY_BUILD_GUI=ON but SDL2 was not found; building the CLI only. "
            "Use -DDYNACOPY_BUILD_GUI=OFF for an explicit headless build.")
        set(DYNACOPY_BUILD_GUI OFF)
    endif()
endif()

if(DYNACOPY_BUILD_GUI)
    find_package(OpenGL QUIET)
    if(NOT TARGET OpenGL::GL)
        message(WARNING
            "DYNACOPY_BUILD_GUI=ON but OpenGL was not found; building the CLI only.")
        set(DYNACOPY_BUILD_GUI OFF)
    endif()
endif()

if(DYNACOPY_BUILD_GUI)
    include(FetchContent)
    FetchContent_Declare(imgui
        GIT_REPOSITORY https://github.com/ocornut/imgui.git
        GIT_TAG v1.90.9
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(imgui)

    add_library(dynacopy_imgui STATIC
        ${imgui_SOURCE_DIR}/imgui.cpp
        ${imgui_SOURCE_DIR}/imgui_draw.cpp
        ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl2.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl2.cpp
    )
    target_include_directories(dynacopy_imgui SYSTEM PUBLIC
        ${imgui_SOURCE_DIR}
        ${imgui_SOURCE_DIR}/backends
    )
    target_link_libraries(dynacopy_imgui PUBLIC
        ${DYNACOPY_SDL2_TARGET}
        OpenGL::GL
    )
    # Third-party code only: never add this suppression to DynaCopy targets.
    if(MSVC)
        target_compile_options(dynacopy_imgui PRIVATE /w)
    else()
        target_compile_options(dynacopy_imgui PRIVATE -w)
    endif()

    add_executable(dynacopy_gui
        src/gui/main.cpp
        src/gui/folder_picker.cpp
        src/gui/integration_agent.cpp
    )
    set_target_properties(dynacopy_gui PROPERTIES OUTPUT_NAME dynacopy-gui)
    target_link_libraries(dynacopy_gui PRIVATE
        dynacopy_gui_model
        dynacopy_imgui
        ${DYNACOPY_SDL2_TARGET}
        OpenGL::GL
    )
    target_compile_definitions(dynacopy_gui PRIVATE SDL_MAIN_HANDLED)
    if(DYNACOPY_BUILD_INTEGRATION)
        target_link_libraries(dynacopy_gui PRIVATE dynacopy_integration)
        target_compile_definitions(dynacopy_gui PRIVATE
            DYNACOPY_GUI_HAS_INTEGRATION=1)
    endif()
    if(WIN32)
        target_link_libraries(dynacopy_gui PRIVATE shell32 ole32)
    endif()
    if(APPLE)
        # Apple marks the compatibility OpenGL framework deprecated; the
        # OpenGL2 backend is intentionally kept for broad GPU compatibility.
        target_compile_options(dynacopy_gui PRIVATE -Wno-deprecated-declarations)
    endif()
    dynacopy_apply_warnings(dynacopy_gui)
endif()

include(GNUInstallDirs)
install(TARGETS dynacopy dynacopy_gui_model dynacopy_cli
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
if(DYNACOPY_BUILD_GUI)
    install(TARGETS dynacopy_gui
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
endif()
if(DYNACOPY_BUILD_INTEGRATION)
    install(TARGETS dynacopy_integration dynacopy_integrate dynacopy_paste
        dynacopy_paste_active dynacopy_agent
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    )
    if(WIN32)
        install(TARGETS dynacopy_shell
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
            LIBRARY DESTINATION ${CMAKE_INSTALL_BINDIR}
        )
    endif()
endif()
install(DIRECTORY include/dynacopy DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES LICENSE README.md
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/doc/${PROJECT_NAME})
install(FILES benchmarks/run_benchmarks.py
    DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/doc/${PROJECT_NAME}/benchmarks)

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
        test_view_model
        test_batch
        test_config
        test_diskspace
        test_collision
        test_throttle
        test_queue
    )
    foreach(test_name IN LISTS DYNACOPY_TESTS)
        add_executable(dynacopy_${test_name} tests/${test_name}.cpp)
        target_link_libraries(dynacopy_${test_name} PRIVATE dynacopy)
        target_include_directories(dynacopy_${test_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        dynacopy_apply_warnings(dynacopy_${test_name})
        add_test(NAME ${test_name} COMMAND dynacopy_${test_name})
        set_tests_properties(${test_name} PROPERTIES TIMEOUT 240)
    endforeach()
    target_link_libraries(dynacopy_test_view_model PRIVATE dynacopy_gui_model)
    target_link_libraries(dynacopy_test_batch PRIVATE dynacopy_gui_model)
    target_link_libraries(dynacopy_test_queue PRIVATE dynacopy_gui_model)
    if(DYNACOPY_BUILD_INTEGRATION)
        add_executable(dynacopy_test_clipboard tests/test_clipboard.cpp)
        target_link_libraries(dynacopy_test_clipboard PRIVATE dynacopy_integration)
        target_include_directories(dynacopy_test_clipboard
            PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        dynacopy_apply_warnings(dynacopy_test_clipboard)
        add_test(NAME test_clipboard COMMAND dynacopy_test_clipboard)
        set_tests_properties(test_clipboard PROPERTIES TIMEOUT 120)
        add_executable(dynacopy_test_integration_manager
            tests/test_integration_manager.cpp)
        target_link_libraries(dynacopy_test_integration_manager
            PRIVATE dynacopy_integration)
        target_include_directories(dynacopy_test_integration_manager
            PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
        dynacopy_apply_warnings(dynacopy_test_integration_manager)
        add_test(NAME test_integration_manager
            COMMAND dynacopy_test_integration_manager)
        set_tests_properties(test_integration_manager PROPERTIES TIMEOUT 120)
    endif()

    add_test(NAME cli_smoke
        COMMAND ${CMAKE_COMMAND}
            -DDYNACOPY=$<TARGET_FILE:dynacopy_cli>
            -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}/cli_smoke
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke.cmake
    )
    set_tests_properties(cli_smoke PROPERTIES TIMEOUT 120)
endif()

# ---------------------------------------------------------------------------
# Release packaging
# ---------------------------------------------------------------------------
set(CPACK_PACKAGE_NAME "DynaCopy")
set(CPACK_PACKAGE_VENDOR "DynaCopy contributors")
set(CPACK_PACKAGE_CONTACT "DynaCopy contributors <dynacopy@users.noreply.github.com>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "Native C++17 cross-platform file copier and Robocopy alternative")
set(CPACK_PACKAGE_DESCRIPTION_FILE "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_RESOURCE_FILE_README "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "DynaCopy")
set(CPACK_PROJECT_CONFIG_FILE
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CPackProjectConfig.cmake")
set(CPACK_PACKAGE_FILE_NAME
    "dynacopy-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_PACKAGE_EXECUTABLES "dynacopy" "DynaCopy CLI")
if(DYNACOPY_BUILD_GUI)
    list(APPEND CPACK_PACKAGE_EXECUTABLES "dynacopy-gui" "DynaCopy")
    set(CPACK_CREATE_DESKTOP_LINKS "dynacopy-gui")
endif()
if(DYNACOPY_BUILD_INTEGRATION)
    list(APPEND CPACK_PACKAGE_EXECUTABLES
        "dynacopy-integrate" "DynaCopy Integration")
endif()
set(CPACK_STRIP_FILES TRUE)

if(WIN32)
    set(CPACK_GENERATOR "ZIP;NSIS")
    set(CPACK_PACKAGING_INSTALL_PREFIX "")
    set(CPACK_NSIS_DISPLAY_NAME "DynaCopy")
    set(CPACK_NSIS_PACKAGE_NAME "DynaCopy")
    set(CPACK_NSIS_MODIFY_PATH ON)
    set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
    set(CPACK_NSIS_MENU_LINKS
        "bin/dynacopy.exe" "DynaCopy CLI"
        "share/doc/DynaCopy/README.md" "README"
    )
    if(DYNACOPY_BUILD_GUI)
        list(APPEND CPACK_NSIS_MENU_LINKS
            "bin/dynacopy-gui.exe" "DynaCopy")
        set(CPACK_NSIS_MUI_FINISHPAGE_RUN "bin/dynacopy-gui.exe")
    endif()
    if(DYNACOPY_BUILD_INTEGRATION)
        list(APPEND CPACK_NSIS_MENU_LINKS
            "bin/dynacopy-integrate.exe" "DynaCopy Integration")
    endif()
elseif(APPLE)
    set(CPACK_GENERATOR "TGZ")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr/local")
else()
    set(CPACK_GENERATOR "TGZ;DEB")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER
        "DynaCopy contributors <dynacopy@users.noreply.github.com>")
    set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
    set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
    set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/M5Devs/DynaCopy")
    find_program(DYNACOPY_FILE_TOOL file)
    find_program(DYNACOPY_DPKG_SHLIBDEPS dpkg-shlibdeps)
    if(DYNACOPY_FILE_TOOL AND DYNACOPY_DPKG_SHLIBDEPS)
        set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    else()
        set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS OFF)
        set(CPACK_DEBIAN_PACKAGE_DEPENDS "libc6, libstdc++6")
        if(DYNACOPY_BUILD_GUI)
            set(CPACK_DEBIAN_PACKAGE_DEPENDS
                "${CPACK_DEBIAN_PACKAGE_DEPENDS}, libsdl2-2.0-0, libopengl0")
        endif()
    endif()
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    set(CPACK_DEBIAN_PACKAGE_DESCRIPTION
        "DynaCopy is a native C++17 cross-platform file copier with a parallel engine, xxHash64 verification, GUI, and file-manager integration.")
endif()

include(CPack)
