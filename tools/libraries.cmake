include(FetchContent)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
if(APPLE AND CMAKE_CROSSCOMPILING)
    set(CMAKE_SHARED_LIBRARY_RUNTIME_C_FLAG "-Wl,-rpath,")
    # Universal archives contain one symbol index per architecture.
    get_filename_component(llvm "${CMAKE_C_COMPILER}" DIRECTORY)
    set(CMAKE_C_CREATE_STATIC_LIBRARY "\"${llvm}/llvm-libtool-darwin\" -static -o <TARGET> <OBJECTS>")
endif()

find_package(Threads REQUIRED)
include("${CMAKE_CURRENT_LIST_DIR}/fjord.cmake")
set(BUILD_SHARED_LIBS ON)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(CMAKE_SKIP_BUILD_RPATH ON)
    find_package(Freetype REQUIRED)
    find_path(HARFBUZZ_INCLUDE_DIR hb.h PATH_SUFFIXES harfbuzz REQUIRED)
    find_library(HARFBUZZ_LIBRARY harfbuzz REQUIRED)
    set(FONT_LIBRARIES Freetype::Freetype "${HARFBUZZ_LIBRARY}")
else()
    # Build the two font libraries together so HarfBuzz uses this FreeType ABI.
    set(SKIP_INSTALL_ALL ON)
    foreach(dep ZLIB BZIP2 PNG HARFBUZZ BROTLI)
        set(FT_DISABLE_${dep} ON)
    endforeach()
    foreach(tool SUBSET RASTER VECTOR GPU)
        set(HB_BUILD_${tool} OFF)
    endforeach()
    set(HB_HAVE_CORETEXT OFF)
    FetchContent_Declare(freetype
        URL https://github.com/freetype/freetype/archive/refs/tags/VER-2-14-3.tar.gz
        URL_HASH SHA256=dc49de6b01a266eef4876a4dd34d9842c475d3e28ff2eff63bd2fb760ab56261)
    FetchContent_Declare(harfbuzz
        URL https://github.com/harfbuzz/harfbuzz/releases/download/15.2.0/harfbuzz-15.2.0.tar.xz
        URL_HASH SHA256=e2ec49090744383cdbe7df808c1cedaafba06a97be8dc4211fe546ba585f12cb)
    FetchContent_MakeAvailable(freetype harfbuzz)
    if(MSVC)
        target_compile_options(harfbuzz PRIVATE /bigobj /MP3)
    endif()
    set(FONT_LIBRARIES freetype harfbuzz)
endif()
if(APPLE)
    set_target_properties(freetype harfbuzz PROPERTIES
        BUILD_WITH_INSTALL_NAME_DIR YES INSTALL_NAME_DIR "@rpath" BUILD_WITH_INSTALL_RPATH YES)
endif()
