# Fjord is a source-only library. Developers can use a sibling checkout;
# releases use the exact revision checked out by the workflow.
set(FJORD_SOURCE_DIR "" CACHE PATH "Path to a Fjord source checkout")
if(NOT FJORD_SOURCE_DIR)
    if(EXISTS "${PROJECT_SOURCE_DIR}/.fjord/include/fjord.h")
        set(FJORD_SOURCE_DIR "${PROJECT_SOURCE_DIR}/.fjord")
    elseif(EXISTS "${PROJECT_SOURCE_DIR}/../Fjord/include/fjord.h")
        set(FJORD_SOURCE_DIR "${PROJECT_SOURCE_DIR}/../Fjord")
    else()
        file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/fjord.rev" fjord_rev LIMIT_COUNT 1)
        FetchContent_Declare(fjord
            GIT_REPOSITORY https://github.com/FiercestT/Fjord.git
            GIT_TAG "${fjord_rev}")
        FetchContent_MakeAvailable(fjord)
        set(FJORD_SOURCE_DIR "${fjord_SOURCE_DIR}")
    endif()
endif()

set(fj "${FJORD_SOURCE_DIR}/src")
add_library(fjord STATIC "${fj}/fjord.c" "${fj}/frame.c" "${fj}/draw.c" "${fj}/keys.c" "${fj}/system.c")
add_library(Fjord::fjord ALIAS fjord)
target_include_directories(fjord PUBLIC "${FJORD_SOURCE_DIR}/include")
set_target_properties(fjord PROPERTIES C_EXTENSIONS OFF C_VISIBILITY_PRESET hidden)

if(WIN32)
    target_sources(fjord PRIVATE "${fj}/win32.c")
    target_compile_definitions(fjord PRIVATE UNICODE _UNICODE WINVER=0x0A00 _WIN32_WINNT=0x0A00)
    target_compile_options(fjord PRIVATE /W4 /utf-8)
    target_link_libraries(fjord PRIVATE user32 gdi32 imm32)
elseif(APPLE)
    enable_language(OBJC)
    target_sources(fjord PRIVATE "${fj}/cocoa.m")
    target_compile_options(fjord PRIVATE "$<$<COMPILE_LANGUAGE:OBJC>:-fobjc-arc>")
    target_link_libraries(fjord PRIVATE "-framework AppKit" "-framework CoreGraphics" "-framework CoreFoundation")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FjordLinux REQUIRED IMPORTED_TARGET
        xcb xcb-shm xcb-xkb xkbcommon xkbcommon-x11 wayland-client>=1.20 wayland-cursor)
    target_sources(fjord PRIVATE "${fj}/linux.c" "${fj}/x11.c" "${fj}/selection.c"
        "${fj}/wayland.c" "${fj}/wayland_clipboard.c")
    target_compile_definitions(fjord PRIVATE _GNU_SOURCE FJ_HAS_X11 FJ_HAS_WAYLAND)
    target_link_libraries(fjord PRIVATE PkgConfig::FjordLinux Threads::Threads)

    find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
    pkg_check_modules(Protocols REQUIRED wayland-protocols>=1.31)
    pkg_get_variable(protocols wayland-protocols pkgdatadir)
    target_include_directories(fjord PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    set(wayland_notices "")
    foreach(path stable/xdg-shell/xdg-shell stable/viewporter/viewporter
            staging/fractional-scale/fractional-scale-v1
            unstable/xdg-decoration/xdg-decoration-unstable-v1
            unstable/text-input/text-input-unstable-v3)
        get_filename_component(name "${path}" NAME)
        set(base "${CMAKE_CURRENT_BINARY_DIR}/${name}")
        set(xml "${protocols}/${path}.xml")
        add_custom_command(OUTPUT "${base}.h" "${base}.c"
            COMMAND "${WAYLAND_SCANNER}" client-header "${xml}" "${base}.h"
            COMMAND "${WAYLAND_SCANNER}" private-code "${xml}" "${base}.c"
            DEPENDS "${xml}" VERBATIM)
        target_sources(fjord PRIVATE "${base}.c" "${base}.h")
        # Keep the notices from the specific protocol definitions we compile.
        file(READ "${xml}" protocol)
        if(NOT protocol MATCHES "<copyright>([^<]+)</copyright>")
            message(FATAL_ERROR "Missing protocol notice in ${xml}")
        endif()
        string(STRIP "${CMAKE_MATCH_1}" notice)
        string(REPLACE "\n    " "\n" notice "${notice}")
        string(APPEND wayland_notices "${name}\n${notice}\n\n")
    endforeach()
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/Wayland-protocols.txt" CONTENT "${wayland_notices}")
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/Wayland-protocols.txt" DESTINATION licenses)
endif()
