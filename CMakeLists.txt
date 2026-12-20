cmake_minimum_required(VERSION 3.21...3.24)
if(CMAKE_HOST_APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS version for libghostty-vt")
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "Build for Apple Silicon and Intel")
endif()
project(Torden VERSION 1.0.0 LANGUAGES C)
if(DEFINED ENV{TORDEN_RELEASE_TAG} AND NOT "$ENV{TORDEN_RELEASE_TAG}" STREQUAL "v${PROJECT_VERSION}")
    message(FATAL_ERROR "Expected release tag v${PROJECT_VERSION}")
endif()
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT EXISTS "${DEPS}/include/ghostty/vt.h")
    message(FATAL_ERROR "Use python tools/build.py to prepare the native dependencies")
endif()
if(NOT Python3_EXECUTABLE)
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
endif()
include(tools/libraries.cmake)

file(GLOB FONTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/*.ttf")
set(EMBEDDED "${CMAKE_CURRENT_BINARY_DIR}/embedded.c")
# These compilers support #embed in C17 mode. Keep the portable generator
# for MSVC and older toolchains without running a separate test build.
if(CMAKE_C_COMPILER_ID MATCHES "Clang" AND CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 19)
    set(EMBED_FLAG --embed)
    set_source_files_properties("${EMBEDDED}" PROPERTIES COMPILE_OPTIONS "-Wno-c23-extensions")
elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU" AND CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 15)
    set(EMBED_FLAG --embed)
endif()
add_custom_command(OUTPUT "${EMBEDDED}" BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/icon.png"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/embed.py" "${EMBEDDED}" ${EMBED_FLAG}
    DEPENDS tools/embed.py assets/Torden.png assets/Torden.ico ${FONTS}
    COMMENT "Embedding Torden icon and bundled fonts" VERBATIM)
add_executable(Torden WIN32
    src/main.c src/settings.c src/draw.c src/text.c src/fonts.c src/terminal.c
    src/input.c src/images.c src/png.c src/pty.c src/themes.c src/cells.c "${EMBEDDED}")
target_include_directories(Torden PRIVATE src)
target_include_directories(Torden SYSTEM PRIVATE "${DEPS}/include")
target_compile_definitions(Torden PRIVATE TORDEN_VERSION="${PROJECT_VERSION}")

if(WIN32)
    enable_language(RC)
    target_sources(Torden PRIVATE src/torden.rc src/win32.c)
    target_include_directories(Torden SYSTEM PRIVATE "${DEPS}/win/include")
    target_compile_definitions(Torden PRIVATE _WIN32_WINNT=0x0A00 UNICODE _UNICODE WIN32_LEAN_AND_MEAN
        NOMINMAX _CRT_SECURE_NO_WARNINGS
        TORDEN_VERSION_MAJOR=${PROJECT_VERSION_MAJOR} TORDEN_VERSION_MINOR=${PROJECT_VERSION_MINOR}
        TORDEN_VERSION_PATCH=${PROJECT_VERSION_PATCH})
    target_compile_options(Torden PRIVATE "$<$<COMPILE_LANGUAGE:C>:/utf-8;/W4;/MP>")
    # Resolve dependent DLLs from the application and System32, never the CWD.
    target_link_options(Torden PRIVATE /DEPENDENTLOADFLAG:0xA00)
    # Embedded rows contain binary data and deliberately have no terminator.
    set_source_files_properties("${EMBEDDED}" PROPERTIES COMPILE_OPTIONS "/wd4295")
    set_property(TARGET Torden PROPERTY MSVC_RUNTIME_LIBRARY MultiThreaded)
    set(IMPORT_LIB "${CMAKE_CURRENT_BINARY_DIR}/ghostty-vt.lib")
    set(EXPORTS "${DEPS}/win/ghostty-vt.def")
    if("${EXPORTS}" IS_NEWER_THAN "${IMPORT_LIB}")
        execute_process(COMMAND "${CMAKE_AR}" /nologo /machine:x64 "/def:${EXPORTS}" "/out:${IMPORT_LIB}"
            WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" COMMAND_ERROR_IS_FATAL ANY)
    endif()
    target_link_libraries(Torden PRIVATE "${IMPORT_LIB}" "${DEPS}/win/conpty.lib" gdi32 shell32 comctl32)
    install(FILES "${DEPS}/win/ghostty-vt.dll" "${DEPS}/win/conpty.dll" "${DEPS}/win/OpenConsole.exe" DESTINATION .)
    install(TARGETS SDL3-shared freetype harfbuzz RUNTIME DESTINATION .)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(Torden PRIVATE src/posix.c src/fontconfig.c)
    target_compile_options(Torden PRIVATE -Wall -Wextra)
    find_package(Fontconfig REQUIRED)
    set(GHOSTTY "${DEPS}/linux/libghostty-vt.so")
    target_link_libraries(Torden PRIVATE "${GHOSTTY}" Fontconfig::Fontconfig util m)
    target_include_directories(Torden SYSTEM PRIVATE "${HARFBUZZ_INCLUDE_DIR}")
    set_target_properties(Torden PROPERTIES INSTALL_RPATH "$ORIGIN")
    install(FILES "${GHOSTTY}" DESTINATION . RENAME libghostty-vt.so.1)
    install(FILES "$<TARGET_FILE:SDL3::SDL3-shared>" DESTINATION . RENAME libSDL3.so.0)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(MAC_DEPS "${DEPS}/macos")
    target_sources(Torden PRIVATE src/posix.c src/macos.c)
    target_compile_options(Torden PRIVATE -Wall -Wextra)
    # Cross-host CMake cannot infer ld64's rpath flag from the running OS.
    target_link_options(Torden PRIVATE "LINKER:-rpath,@executable_path/../Frameworks")
    target_link_libraries(Torden PRIVATE "${MAC_DEPS}/libghostty-vt.1.dylib"
        "-framework CoreFoundation" "-framework CoreText")
    set_target_properties(Torden PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/src/torden.plist.in"
        SKIP_BUILD_RPATH TRUE
        XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO)
    install(FILES assets/Torden.icns DESTINATION Torden.app/Contents/Resources)
    set(FRAMEWORKS Torden.app/Contents/Frameworks)
    install(PROGRAMS "${MAC_DEPS}/libghostty-vt.1.dylib" DESTINATION "${FRAMEWORKS}")
    foreach(lib SDL3-shared freetype harfbuzz)
        install(PROGRAMS "$<TARGET_FILE:${lib}>" DESTINATION "${FRAMEWORKS}" RENAME "$<TARGET_SONAME_FILE_NAME:${lib}>")
    endforeach()
else()
    message(FATAL_ERROR "Torden targets Windows, Linux and macOS")
endif()
target_link_libraries(Torden PRIVATE SDL3::SDL3-shared ${FONT_LIBRARIES})
install(TARGETS Torden RUNTIME DESTINATION . BUNDLE DESTINATION .)
set(NOTICES licenses)
if(APPLE)
    set(NOTICES Torden.app/Contents/Resources/licenses)
endif()
install(FILES LICENSE DESTINATION "${NOTICES}" RENAME Torden.txt)
install(DIRECTORY assets/licenses/ DESTINATION "${NOTICES}")
