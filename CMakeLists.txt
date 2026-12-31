cmake_minimum_required(VERSION 3.20)
project(logical-dock VERSION 3.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)
find_package(PkgConfig REQUIRED)
find_package(nlohmann_json REQUIRED)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)

option(LOGICAL_USE_INSTALLED_DEPS "Prefer installed logical-* packages over sibling source trees" OFF)
if(NOT TARGET logical-toolkit::toolkit)
    if(NOT LOGICAL_USE_INSTALLED_DEPS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../logical-toolkit/CMakeLists.txt")
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../logical-toolkit"
                         "${CMAKE_CURRENT_BINARY_DIR}/_deps/logical-toolkit"
                         EXCLUDE_FROM_ALL)
    else()
        find_package(logical-toolkit 3 CONFIG REQUIRED)
    endif()
endif()

add_library(logical_dock_core STATIC
    src/core/ConfigManager.cpp
    src/services/DesktopEntries.cpp
    src/services/IconTheme.cpp
    src/services/HyprlandClient.cpp
    src/services/TaskbarApps.cpp
    src/services/ProgressTracker.cpp
    src/services/DockDbusService.cpp
    src/ui/ContextMenu.cpp
    src/ui/PreviewPopup.cpp
    src/ui/FolderPopup.cpp
    src/ui/DockWindow.cpp
)

target_include_directories(logical_dock_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(logical_dock_core PUBLIC
    LOGICAL_DOCK_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    LOGICAL_DOCK_INSTALL_SCRIPTS_DIR="${CMAKE_INSTALL_PREFIX}/share/logical-dock/scripts"
)

target_compile_options(logical_dock_core PUBLIC
    -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -O2
)

target_link_libraries(logical_dock_core PUBLIC
    logical-toolkit::toolkit
    nlohmann_json::nlohmann_json
    PkgConfig::GIO
    pthread
)

add_executable(logical-dock
    src/main.cpp
)
target_link_libraries(logical-dock PRIVATE logical_dock_core)

if(BUILD_TESTING)
    add_executable(logical-dock-tests
        tests/test_dock.cpp
    )
    target_compile_definitions(logical-dock-tests PRIVATE
        LDOCK_SNAPSHOT_DIR="${CMAKE_CURRENT_BINARY_DIR}/snapshots"
    )
    target_link_libraries(logical-dock-tests PRIVATE logical_dock_core)
    add_test(NAME logical-dock-tests COMMAND logical-dock-tests)
endif()

install(TARGETS logical-dock RUNTIME DESTINATION bin)
install(PROGRAMS scripts/dock-progress-service.py DESTINATION share/logical-dock/scripts)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/data/logical-settings/50-logical-dock.json" DESTINATION "/etc/logical-settings.d")
