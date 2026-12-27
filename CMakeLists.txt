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

find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

set(PROTO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/protocols")
set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GEN_DIR}")

function(add_wayland_protocol XML_NAME)
    set(XML_PATH "${PROTO_DIR}/${XML_NAME}.xml")
    if(NOT EXISTS "${XML_PATH}")
        if(NOT WAYLAND_PROTOCOLS_DIR)
            find_package(PkgConfig REQUIRED)
            pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
        endif()
        file(GLOB _SYS_XML "${WAYLAND_PROTOCOLS_DIR}/*/*/${XML_NAME}.xml")
        if(NOT _SYS_XML)
            message(FATAL_ERROR "Wayland protocol ${XML_NAME}.xml not found in ${PROTO_DIR} or ${WAYLAND_PROTOCOLS_DIR}")
        endif()
        list(GET _SYS_XML 0 XML_PATH)
    endif()
    set(HEADER_OUT "${GEN_DIR}/${XML_NAME}-client-protocol.h")
    set(CODE_OUT "${GEN_DIR}/${XML_NAME}-protocol.c")
    add_custom_command(
        OUTPUT "${HEADER_OUT}" "${CODE_OUT}"
        COMMAND "${WAYLAND_SCANNER}" client-header "${XML_PATH}" "${HEADER_OUT}"
        COMMAND "${WAYLAND_SCANNER}" private-code "${XML_PATH}" "${CODE_OUT}"
        DEPENDS "${XML_PATH}"
        COMMENT "Generating Wayland protocol ${XML_NAME}"
    )
    list(APPEND PROTO_SRCS "${CODE_OUT}")
    list(APPEND PROTO_HDRS "${HEADER_OUT}")
    set(PROTO_SRCS "${PROTO_SRCS}" PARENT_SCOPE)
    set(PROTO_HDRS "${PROTO_HDRS}" PARENT_SCOPE)
endfunction()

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
