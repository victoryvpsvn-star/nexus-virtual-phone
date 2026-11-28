cmake_minimum_required(VERSION 3.16)
project(NexusAndroid VERSION 3.3.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(WIN32)
    set(NEXUS_PLATFORM "Windows")
    add_compile_definitions(_WIN32_WINNT=0x0601)
elseif(UNIX AND NOT APPLE)
    set(NEXUS_PLATFORM "Linux")
else()
    set(NEXUS_PLATFORM "Other")
endif()

message(STATUS "Building ${PROJECT_NAME} v${PROJECT_VERSION} for ${NEXUS_PLATFORM}")

# ------------------------------------------------------------------ #
# Sources
# ------------------------------------------------------------------ #

set(CORE_SOURCES
    source/core/util.c
    source/core/process_manager.c
    source/core/qmp_client.c
    source/core/instance_store.c
    source/core/qemu_launcher.c
    source/core/hyperv_backend.c
    source/core/watchdog.c
    source/core/adb_integration.c
    source/core/input_turbo.c
    source/core/game_boost.c
    source/core/emulation_engine.c
)

set(CLI_SOURCES
    source/native/cli.c
)

set(GUI_SOURCES
    source/native/main.c
    source/native/gui_win.c
)

# ------------------------------------------------------------------ #
# Core static library
# ------------------------------------------------------------------ #

add_library(nexus_core STATIC ${CORE_SOURCES})
target_include_directories(nexus_core PUBLIC source/core)
target_compile_definitions(nexus_core PRIVATE NEXUS_BUILDING_CORE)

if(WIN32)
    target_link_libraries(nexus_core ws2_32 user32 advapi32 psapi gdi32 iphlpapi)
    if(MINGW)
        target_link_options(nexus_core PRIVATE -static-libgcc)
        target_compile_options(nexus_core PRIVATE -Wall -Wextra)
    endif()
else()
    target_link_libraries(nexus_core pthread m)
    target_compile_options(nexus_core PRIVATE -Wall -Wextra)
endif()

# ------------------------------------------------------------------ #
# CLI executable (console subsystem on all platforms)
# ------------------------------------------------------------------ #

add_executable(nexus ${CLI_SOURCES})
target_link_libraries(nexus nexus_core)
if(WIN32)
    if(MINGW)
        target_link_options(nexus PRIVATE -mconsole)
    endif()
    target_link_libraries(nexus nexus_core)
else()
    target_compile_options(nexus PRIVATE -Wall -Wextra)
endif()

# ------------------------------------------------------------------ #
# GUI executable (Windows only; on Linux GUI target is skipped and a
# nexus-gui symlink-like console build is produced instead)
# ------------------------------------------------------------------ #

if(WIN32)
    add_executable(nexus_gui ${GUI_SOURCES} ${CLI_SOURCES})
    target_link_libraries(nexus_gui nexus_core comctl32 shell32 gdi32 user32)
    if(MINGW)
        target_link_options(nexus_gui PRIVATE -mwindows -static-libgcc)
    endif()
    # v3.3: cli.c's own main() must be compiled out of the combined
    # GUI binary (v3.2 shipped main() AND WinMain() in one image - a
    # latent entry-point ambiguity). The GUI WinMain is the entry.
    target_compile_definitions(nexus_gui PRIVATE NEXUS_CONSOLE_GUI)
    set_target_properties(nexus_gui PROPERTIES OUTPUT_NAME "NexusAndroid")
else()
    add_executable(nexus_gui ${GUI_SOURCES} ${CLI_SOURCES})
    target_link_libraries(nexus_gui nexus_core)
    target_compile_definitions(nexus_gui PRIVATE NEXUS_CONSOLE_GUI)
    set_target_properties(nexus_gui PROPERTIES OUTPUT_NAME "nexus-gui")
    target_compile_options(nexus_gui PRIVATE -Wall -Wextra)
endif()

# ------------------------------------------------------------------ #
# Tests (self-test binary, no framework)
# ------------------------------------------------------------------ #

add_executable(nexus_tests tests/test_engine.c)
target_link_libraries(nexus_tests nexus_core)
target_compile_options(nexus_tests PRIVATE -Wall -Wextra)

# ------------------------------------------------------------------ #
# Install
# ------------------------------------------------------------------ #

install(TARGETS nexus nexus_core
    RUNTIME DESTINATION bin
    LIBRARY DESTINATION lib
    ARCHIVE DESTINATION lib
)
