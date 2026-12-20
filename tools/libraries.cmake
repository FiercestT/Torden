include(FetchContent)
set(BUILD_SHARED_LIBS ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
if(APPLE AND CMAKE_CROSSCOMPILING)
    set(CMAKE_SHARED_LIBRARY_RUNTIME_C_FLAG "-Wl,-rpath,")
    # Universal archives contain one symbol index per architecture.
    get_filename_component(llvm "${CMAKE_C_COMPILER}" DIRECTORY)
    set(CMAKE_C_CREATE_STATIC_LIBRARY "\"${llvm}/llvm-libtool-darwin\" -static -o <TARGET> <OBJECTS>")
endif()

# Keep windowing, input, clipboard, software rendering, and the dummy test driver.
foreach(feature AUDIO CAMERA JOYSTICK HAPTIC HIDAPI SENSOR POWER TRAY NOTIFICATION DIALOG
                GPU GPU_OPENXR RENDER_GPU VULKAN RENDER_VULKAN TEST_LIBRARY INSTALL)
    set(SDL_${feature} OFF)
endforeach()
if(NOT APPLE)
    # Cocoa still uses a texture to present the software window surface.
    foreach(feature OPENGL OPENGLES RENDER_D3D RENDER_D3D11 RENDER_D3D12)
        set(SDL_${feature} OFF)
    endforeach()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(CMAKE_SKIP_BUILD_RPATH ON)
    # TODO: Switch to the next stable SDL with Wayland SHM (8167913fff5a),
    # and recheck the framebuffer patch when updating the pin.
    FetchContent_Declare(SDL3
        URL https://github.com/libsdl-org/SDL/archive/de097642587163923b8b1b382543c8550005ff32.tar.gz
        URL_HASH SHA256=92644ca9a1d7ef9a537ee89eac7277f7d055b2700003fb29f295054d32ab1224
        PATCH_COMMAND patch -p1 -i "${CMAKE_CURRENT_LIST_DIR}/wayland.patch")
    find_package(Freetype REQUIRED)
    find_path(HARFBUZZ_INCLUDE_DIR hb.h PATH_SUFFIXES harfbuzz REQUIRED)
    find_library(HARFBUZZ_LIBRARY harfbuzz REQUIRED)
    set(FONT_LIBRARIES Freetype::Freetype "${HARFBUZZ_LIBRARY}")
else()
    FetchContent_Declare(SDL3
        URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz
        URL_HASH SHA256=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427)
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
FetchContent_MakeAvailable(SDL3)
if(APPLE)
    set_target_properties(SDL3-shared freetype harfbuzz PROPERTIES
        BUILD_WITH_INSTALL_NAME_DIR YES INSTALL_NAME_DIR "@rpath" BUILD_WITH_INSTALL_RPATH YES)
endif()
