# Third-party dependencies (SPEC ST-4). Versions are pinned; system packages are preferred when
# available (FIND_PACKAGE_ARGS), otherwise sources are downloaded.
include(FetchContent)
set(FETCHCONTENT_QUIET ON)

# Conda environments on PATH expose their own headers/libraries (e.g. nlohmann_json, zlib) that
# must not leak into a native desktop build.
option(BACCAN_IGNORE_CONDA "Ignore conda prefixes found on PATH when searching packages" ON)
if(BACCAN_IGNORE_CONDA)
    set(_baccan_path "$ENV{PATH}")
    string(REPLACE ":" ";" _baccan_path "${_baccan_path}")
    foreach(_dir IN LISTS _baccan_path)
        get_filename_component(_prefix "${_dir}" DIRECTORY)
        if(EXISTS "${_prefix}/conda-meta")
            list(APPEND CMAKE_IGNORE_PREFIX_PATH "${_prefix}")
        endif()
    endforeach()
    if(DEFINED ENV{CONDA_PREFIX})
        list(APPEND CMAKE_IGNORE_PREFIX_PATH "$ENV{CONDA_PREFIX}")
    endif()
    list(REMOVE_DUPLICATES CMAKE_IGNORE_PREFIX_PATH)
endif()

# ---- SDL3 ---------------------------------------------------------------------------------
set(SDL_SHARED ON  CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
FetchContent_Declare(SDL3
    URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.2/SDL3-3.4.2.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM
    FIND_PACKAGE_ARGS 3.2 CONFIG)

# ---- nlohmann/json ------------------------------------------------------------------------
FetchContent_Declare(nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM
    FIND_PACKAGE_ARGS 3.11 CONFIG)

# ---- Dear ImGui (docking branch) ----------------------------------------------------------
FetchContent_Declare(imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.92.9b-docking.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)

# ---- CLAP (official C ABI headers, SPEC ST-9) ---------------------------------------------
FetchContent_Declare(clap
    URL https://github.com/free-audio/clap/archive/refs/tags/1.2.2.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM)

# M16: single-header audio decoders (MP3 / FLAC: dr_libs, Ogg Vorbis: stb_vorbis), pinned commits.
FetchContent_Declare(dr_libs
    URL https://github.com/mackron/dr_libs/archive/7f032b984ae5dd3ab8a58721375aca9200f91965.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(stb
    URL https://github.com/nothings/stb/archive/033efa1bcb750136ac98e997d53833b758e0089b.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)

FetchContent_MakeAvailable(SDL3 nlohmann_json imgui clap dr_libs stb)

# Decoder implementations compiled once, without our -Werror (third-party code).
add_library(baccan_audio_decoders STATIC ${CMAKE_CURRENT_LIST_DIR}/audio_decoders_impl.c)
target_include_directories(baccan_audio_decoders SYSTEM PUBLIC ${dr_libs_SOURCE_DIR} ${stb_SOURCE_DIR})
set_target_properties(baccan_audio_decoders PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(baccan_clap_headers INTERFACE)
add_library(baccan::clap_headers ALIAS baccan_clap_headers)
target_include_directories(baccan_clap_headers SYSTEM INTERFACE ${clap_SOURCE_DIR}/include)

find_package(OpenGL REQUIRED)
find_package(ZLIB REQUIRED) # project container (ZIP) deflate / inflate / CRC
find_package(PkgConfig REQUIRED)

# M21: FFmpeg (decode almost any audio file, encode FLAC / Ogg / Opus / MP3 / AAC). On by default;
# -DBACCAN_WITH_FFMPEG=OFF builds with only the built-in WAV / MP3 / FLAC / Ogg decoders.
option(BACCAN_WITH_FFMPEG "Link FFmpeg for wide audio input and extra export formats" ON)
if(BACCAN_WITH_FFMPEG)
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil libswresample)
    # Third-party headers: never subject to our -Werror.
    set_target_properties(PkgConfig::FFMPEG PROPERTIES
        INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${FFMPEG_INCLUDE_DIRS}")
endif()
pkg_check_modules(JACK REQUIRED IMPORTED_TARGET jack)
pkg_check_modules(ALSA REQUIRED IMPORTED_TARGET alsa) # M18 direct ALSA backend

# On Debian/Ubuntu with PipeWire, pipewire-jack installs its drop-in libjack.so.0 under
# /usr/lib/<arch>/pipewire-0.3/jack (or ~/.local/lib/pipewire-jack). Adding it to RPATH lets
# baccan-studio connect directly to PipeWire without requiring the pw-jack wrapper script.
foreach(_pw_jack_dir
        "/usr/lib/${CMAKE_LIBRARY_ARCHITECTURE}/pipewire-0.3/jack"
        "$ENV{HOME}/.local/lib/pipewire-jack")
    if(EXISTS "${_pw_jack_dir}/libjack.so.0")
        list(APPEND CMAKE_BUILD_RPATH "${_pw_jack_dir}")
        list(APPEND CMAKE_INSTALL_RPATH "${_pw_jack_dir}")
    endif()
endforeach()

# ImGui has no CMake build: compile it as a static library. Includes are SYSTEM so that our
# -Werror never applies to third-party headers.
add_library(baccan_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
add_library(baccan::imgui ALIAS baccan_imgui)
target_include_directories(baccan_imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_compile_definitions(baccan_imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_link_libraries(baccan_imgui PUBLIC SDL3::SDL3 OpenGL::GL ${CMAKE_DL_LIBS})

# M13: Vulkan renderer (optional at build time; OpenGL remains the fallback).
find_package(Vulkan QUIET)
if(Vulkan_FOUND)
    target_sources(baccan_imgui PRIVATE ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
    target_link_libraries(baccan_imgui PUBLIC Vulkan::Vulkan)
    set(BACCAN_HAVE_VULKAN ON)
    message(STATUS "Baccan: Vulkan renderer enabled (${Vulkan_VERSION})")
else()
    set(BACCAN_HAVE_VULKAN OFF)
    message(STATUS "Baccan: Vulkan not found - OpenGL renderer only")
endif()
