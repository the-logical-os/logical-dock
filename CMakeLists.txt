cmake_minimum_required(VERSION 3.20)
project(logical-dock LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(PkgConfig REQUIRED)
find_package(nlohmann_json REQUIRED)
pkg_check_modules(CAIRO REQUIRED IMPORTED_TARGET cairo)
pkg_check_modules(PANGOCAIRO REQUIRED IMPORTED_TARGET pangocairo)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(WAYLAND_CURSOR REQUIRED IMPORTED_TARGET wayland-cursor)
pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)
pkg_check_modules(RSVG REQUIRED IMPORTED_TARGET librsvg-2.0)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0)

option(LOGICAL_USE_INSTALLED_DEPS "Prefer installed logical-* packages over sibling source trees" OFF)
if(NOT TARGET logical-ui::logical-ui)
    if(NOT LOGICAL_USE_INSTALLED_DEPS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../logical-ui/CMakeLists.txt")
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../logical-ui"
                         "${CMAKE_CURRENT_BINARY_DIR}/_deps/logical-ui"
                         EXCLUDE_FROM_ALL)
    else()
        find_package(logical-ui 1 CONFIG QUIET)
        if(NOT TARGET logical-ui::logical-ui)
            pkg_check_modules(LOGICAL_UI REQUIRED IMPORTED_TARGET logical-ui>=1.0)
            add_library(logical-ui::logical-ui ALIAS PkgConfig::LOGICAL_UI)
        endif()
    endif()
endif()
if(NOT TARGET logical-core::logical-core)
    if(NOT LOGICAL_USE_INSTALLED_DEPS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../logical-core/CMakeLists.txt")
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../logical-core"
                         "${CMAKE_CURRENT_BINARY_DIR}/_deps/logical-core"
                         EXCLUDE_FROM_ALL)
    else()
        find_package(logical-core 1 CONFIG REQUIRED)
    endif()
endif()

set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GEN_DIR}")

add_wayland_protocol(xdg-shell)
add_wayland_protocol(wlr-layer-shell-unstable-v1)
add_wayland_protocol(wlr-foreign-toplevel-management-unstable-v1)
add_wayland_protocol(hyprland-toplevel-export-v1)
add_wayland_protocol(hyprland-focus-grab-v1)
add_wayland_protocol(cursor-shape-v1)
add_wayland_protocol(tablet-unstable-v2)
add_wayland_protocol(xdg-output-unstable-v1)
add_wayland_protocol(viewporter)
add_wayland_protocol(fractional-scale-v1)

add_executable(logical-dock
    ${PROTO_SRCS}
    ${PROTO_HDRS}
    src/main.cpp
    src/core/ConfigManager.cpp
    src/services/DesktopEntries.cpp
    src/services/IconTheme.cpp
    src/services/HyprlandClient.cpp
    src/services/TaskbarApps.cpp
    src/services/ProgressTracker.cpp
    src/ui/CairoHelpers.cpp
    src/ui/DockWindow.cpp
    src/ui/PreviewPopup.cpp
    src/ui/ContextMenu.cpp
    src/ui/FolderPopup.cpp
    src/wayland/WaylandApp.cpp
)

target_include_directories(logical-dock PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
    "${GEN_DIR}"
)

target_compile_definitions(logical-dock PRIVATE
    LOGICAL_DOCK_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    LOGICAL_DOCK_INSTALL_SCRIPTS_DIR="${CMAKE_INSTALL_PREFIX}/share/logical-dock/scripts"
)

target_compile_options(logical-dock PRIVATE
    -Wall -Wextra -Wno-unused-parameter -O2
)

target_link_libraries(logical-dock PRIVATE
    logical-core::logical-core
    logical-ui::logical-ui
    PkgConfig::CAIRO
    PkgConfig::PANGOCAIRO
    PkgConfig::WAYLAND_CLIENT
    PkgConfig::WAYLAND_CURSOR
    PkgConfig::XKBCOMMON
    PkgConfig::RSVG
    PkgConfig::GIO
    pthread
)

install(TARGETS logical-dock RUNTIME DESTINATION bin)
install(PROGRAMS scripts/dock-progress-service.py DESTINATION share/logical-dock/scripts)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/data/logical-settings/50-logical-dock.json" DESTINATION "/etc/logical-settings.d")
