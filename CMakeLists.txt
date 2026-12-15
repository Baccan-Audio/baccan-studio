cmake_minimum_required(VERSION 3.25)

project(baccan-studio
    VERSION 0.1.0
    DESCRIPTION "Open-source Linux DAW"
    HOMEPAGE_URL "https://github.com/Baccan-Audio/baccan-studio"
    LANGUAGES C CXX)

set(BACCAN_VERSION_SUFFIX "" CACHE STRING "Pre-release suffix appended to the version (empty = final release)")
if(BACCAN_VERSION_SUFFIX)
    set(BACCAN_VERSION_FULL "${PROJECT_VERSION}-${BACCAN_VERSION_SUFFIX}")
else()
    set(BACCAN_VERSION_FULL "${PROJECT_VERSION}")
endif()

# --------------------------------------------------------------------------------------------
# Options
# --------------------------------------------------------------------------------------------
option(BACCAN_WERROR      "Treat warnings as errors on project targets" ON)
option(BACCAN_BUILD_TESTS "Build unit tests"                          ON)
set(BACCAN_SANITIZER "" CACHE STRING "Sanitizers for project targets (e.g. address;undefined or realtime)")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# The same floating-point results on every CPU: no fused multiply-add unless the code asks for one.
# GCC fuses `a * b + c` by default where the CPU has FMA (always on aarch64, never on baseline x86_64),
# which made ARM64 renders differ from x86_64 ones in the last bit (a -1 dB limiter ceiling came out
# one float step higher). Set before any target, so the plugins and dependencies get it too.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-ffp-contract=off)
endif()

include(BaccanWarnings)
include(BaccanDependencies)

# --------------------------------------------------------------------------------------------
# Generated version header
# --------------------------------------------------------------------------------------------
configure_file(src/core/version.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/baccan/version.hpp" @ONLY)
# The sound catalogue (names, categories and presets for SFZ libraries) is built into the application.
set(BACCAN_SOUND_CATALOG_FILE "${CMAKE_CURRENT_SOURCE_DIR}/assets/sound-catalog/catalog.json")
file(READ "${BACCAN_SOUND_CATALOG_FILE}" BACCAN_SOUND_CATALOG)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BACCAN_SOUND_CATALOG_FILE}")
configure_file(src/core/sound_catalog_data.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/sound_catalog_data.hpp" @ONLY)

# --------------------------------------------------------------------------------------------
# baccan_core — platform-independent, no SDL/ImGui
# --------------------------------------------------------------------------------------------
add_library(baccan_core STATIC
    src/core/app_settings.cpp
    src/core/demo_projects.cpp
    src/core/clip_channels.cpp
    src/core/sample_library.cpp
    src/core/sample_processing.cpp
    src/core/paths.cpp
    src/core/video_driver.cpp
    src/core/video_decoder.cpp
    src/core/video_project.cpp
    src/core/lyrics.cpp
    src/core/window_state.cpp
    src/core/layout_store.cpp
    src/core/command_catalog.cpp
    src/core/command_registry.cpp
    src/core/project_model.cpp
    src/core/command_bus.cpp
    src/core/command_bus_edit.cpp
    src/core/command_bus_audio_edit.cpp
    src/core/audio_edit.cpp
    src/core/command_bus_samples.cpp
    src/core/command_bus_sampler.cpp
    src/core/command_bus_player.cpp
    src/core/command_bus_presets.cpp
    src/core/command_bus_editor.cpp
    src/core/sampler_zones.cpp
    src/core/wav_smpl.cpp
    src/core/zone_json.cpp
    src/core/sound_pack.cpp
    src/core/sfz_import.cpp
    src/core/sound_catalog.cpp
    src/core/sound_library.cpp
    src/core/sound_setup.cpp
    src/core/sample_analysis.cpp
    src/core/device_gesture.cpp
    src/core/wav_io.cpp
    src/core/project_io.cpp
    src/core/project_session.cpp
    src/core/project_container.cpp
    src/core/param_text.cpp
    src/core/loudness.cpp
    src/core/tempo_map.cpp
    src/core/harmony_analysis.cpp
    src/core/project_harmony.cpp
    src/core/midi_file.cpp
    src/core/user_presets.cpp
    src/core/zip_archive.cpp
    src/core/job_registry.cpp
    src/core/frame_profiler.cpp
    src/core/background_tasks.cpp
    src/core/asset_cache.cpp
    src/core/audio_codecs.cpp
    src/core/video_encoder.cpp
    src/core/base64.cpp
    src/core/audio_stretch.cpp
    src/core/clip_tempo.cpp
    src/core/command_bus_tempo.cpp
    src/core/pitch_edit.cpp
    src/core/command_bus_tune.cpp
    src/core/sha256.cpp
    src/core/flp_reader.cpp
    src/core/flp_import.cpp
)
target_include_directories(baccan_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/plugins/baccan-synth/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/plugins/baccan-fx/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/plugins/baccan-drums/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(baccan_core PUBLIC nlohmann_json::nlohmann_json
                                  PRIVATE baccan_audio_decoders ZLIB::ZLIB baccan::warnings)
# A program run from this build tree uses the source tree's sound setup files; installed ones use
# <prefix>/share/baccan-studio/baciccia only (never a folder found by walking up from the program).
set_source_files_properties(src/core/sound_setup.cpp PROPERTIES COMPILE_DEFINITIONS
    "BACCAN_SOURCE_DIR=\"${CMAKE_SOURCE_DIR}\";BACCAN_BINARY_DIR=\"${CMAKE_BINARY_DIR}\"")
if(BACCAN_WITH_FFMPEG)
    target_link_libraries(baccan_core PUBLIC PkgConfig::FFMPEG)
    target_compile_definitions(baccan_core PUBLIC BACCAN_HAVE_FFMPEG=1)
    if(SWSCALE_FOUND)
        target_link_libraries(baccan_core PRIVATE PkgConfig::SWSCALE)
        target_compile_definitions(baccan_core PRIVATE BACCAN_HAVE_SWSCALE=1)
    endif()
endif()

# --------------------------------------------------------------------------------------------
# baccan_tune — pitch tracking, note segmentation and the pitch-edit model (Baccan Tune), no UI /
# audio deps
# --------------------------------------------------------------------------------------------
add_subdirectory(src/tune)
target_link_libraries(baccan_core PUBLIC baccan_tune) # the clip model carries tune::PitchEdit

# --------------------------------------------------------------------------------------------
# baccan_audio — real-time DSP engine, graph, built-in devices, CLAP/VST3 host, MCP & Extensions
# (-fno-exceptions -fno-rtti on all RT DSP units, SPEC ST-3)
# --------------------------------------------------------------------------------------------
set(BACCAN_AUDIO_RT_SOURCES
    src/audio/rt_alloc_guard.cpp
    src/audio/rt_thread_pool.cpp
    src/audio/transport.cpp
    src/audio/graveyard.cpp
    src/audio/channel_strip.cpp
    src/audio/audio_graph.cpp
    src/audio/audio_engine.cpp
    src/audio/devices/basic_synth.cpp
    src/audio/devices/builtin_delay.cpp
    src/audio/devices/builtin_reverb.cpp
    src/plugins/plugin_event_loop.cpp
    src/plugins/clap_host.cpp
    src/plugins/sandbox_ipc.cpp
)
add_library(baccan_audio STATIC
    ${BACCAN_AUDIO_RT_SOURCES}
    src/plugins/sandbox_host.cpp
    src/audio/recording_session.cpp
    src/audio/track_render.cpp
    src/audio/visualizer_export.cpp
    src/audio/tune_service.cpp
    src/audio/tune_render.cpp
    src/audio/audio_edit_service.cpp
    src/audio/sampler_service.cpp
    src/audio/player_service.cpp
    src/audio/tempo_stretch.cpp
    src/audio/master_analysis.cpp
    src/audio/port_labels.cpp
    src/audio/automation_recorder.cpp
    src/audio/midi_learn.cpp
    src/audio/device_presets.cpp
    src/audio/device_editing.cpp
    src/audio/alsa_backend.cpp
    src/plugins/vst3_host.cpp
    src/plugins/plugin_scanner.cpp
    src/plugins/wine_plugins.cpp
    src/plugins/instrument_catalog.cpp
    src/ai/mcp_server.cpp
    src/ai/mcp_refusals.cpp
    src/ai/mcp_schema.cpp
    src/ai/mcp_compose.cpp
    src/ai/mcp_listen.cpp
    src/ai/mcp_app.cpp
    src/ai/mcp_layouts.cpp
    src/ai/mcp_help.cpp
    src/ai/mcp_activity.cpp
    src/ai/mcp_drums.cpp
    src/ai/mcp_sampler.cpp
    src/ai/mcp_player.cpp
    src/ai/mcp_presets.cpp
    src/ai/mcp_audio_edit.cpp
    src/ai/mcp_http.cpp
    src/ai/mcp_tune.cpp
    src/ai/tune_harmony.cpp
    src/ai/tune_vocoder.cpp
    src/ai/ai_dsp_worker_pool.cpp
    src/extensions/extension_manager.cpp
)
target_compile_options(baccan_audio PRIVATE -fno-rtti)
set_source_files_properties(${BACCAN_AUDIO_RT_SOURCES} PROPERTIES COMPILE_OPTIONS "-fno-exceptions")
target_link_libraries(baccan_audio
    PUBLIC  baccan_core baccan::clap_headers
    PRIVATE PkgConfig::JACK PkgConfig::ALSA ${CMAKE_DL_LIBS} baccan::warnings)

# --------------------------------------------------------------------------------------------
# baccan_ui — SDL3 + OpenGL + Dear ImGui shell and panels
# --------------------------------------------------------------------------------------------
add_library(baccan_ui STATIC
    src/ui/app_shell.cpp
    src/ui/project_workflow.cpp
    src/ui/window_title.cpp
    src/ui/activity_indicator.cpp
    src/ui/background_work.cpp
    src/ui/theme.cpp
    src/ui/fonts.cpp
    src/ui/kit.cpp
    src/ui/layout_rules.cpp
    src/ui/panels/routing_controls.cpp
    src/ui/panel_host.cpp
    src/ui/command_palette.cpp
    src/ui/instrument_windows.cpp
    src/ui/widgets.cpp
    src/ui/param_widgets.cpp
    src/ui/panels/transport_bar.cpp
    src/ui/panels/timeline_view.cpp
    src/ui/panels/timeline_tempo.cpp
    src/ui/panels/mixer_view.cpp
    src/ui/panels/loudness_panel.cpp
    src/ui/panels/video_view.cpp
    src/ui/panels/lyrics_view.cpp
    src/ui/panels/timeline_lyrics.cpp
    src/ui/video_playback.cpp
    src/ui/panels/device_panel.cpp
    src/ui/panels/drum_pad_view.cpp
    src/ui/panels/piano_roll_view.cpp
    src/ui/panels/piano_roll_playback.cpp
    src/ui/panels/pitch_editor_view.cpp
    src/ui/panels/pitch_editor_harmony.cpp
    src/ui/panels/audio_editor_view.cpp
    src/ui/panels/sampler_view.cpp
    src/ui/panels/sampler_view_sound.cpp
    src/ui/panels/player_view.cpp
    src/ui/panels/plugin_window.cpp
    src/ui/panels/plugin_editors.cpp
    src/ui/panels/editor_frame.cpp
    src/ui/input_picker.cpp
    src/ui/panels/browser_panel.cpp
    src/ui/settings_window.cpp
    src/ui/layouts.cpp
    src/ui/renderer_gl.cpp
)
if(BACCAN_HAVE_VULKAN)
    target_sources(baccan_ui PRIVATE src/ui/renderer_vk.cpp)
else()
    target_sources(baccan_ui PRIVATE src/ui/renderer_vk_stub.cpp)
endif()
target_link_libraries(baccan_ui
    PUBLIC  baccan_core baccan_audio
    PRIVATE baccan::imgui SDL3::SDL3 OpenGL::GL baccan::warnings baccan_ui_fonts)

# Bundled UI fonts (assets/fonts/README.md), compiled into the binary as byte arrays.
set(_baccan_font_sources)
foreach(_entry IN ITEMS "Inter-Regular.ttf=inter_regular" "Inter-SemiBold.ttf=inter_semibold"
                        "lucide-subset.ttf=lucide_icons")
    string(REPLACE "=" ";" _pair "${_entry}")
    list(GET _pair 0 _file)
    list(GET _pair 1 _symbol)
    set(_out "${CMAKE_CURRENT_BINARY_DIR}/embedded/${_symbol}.cpp")
    add_custom_command(OUTPUT "${_out}"
        COMMAND ${CMAKE_COMMAND} -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/${_file}
                -DOUTPUT=${_out} -DSYMBOL=${_symbol} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts/${_file}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_file.cmake"
        COMMENT "Embedding ${_file}" VERBATIM)
    list(APPEND _baccan_font_sources "${_out}")
endforeach()
add_library(baccan_ui_fonts STATIC ${_baccan_font_sources})

# --------------------------------------------------------------------------------------------
# Executables & example extension: baccan-studio, baccan-plugin-worker, hello_baccan_ext.so
# --------------------------------------------------------------------------------------------
add_executable(baccan-studio src/main.cpp)
target_link_libraries(baccan-studio PRIVATE baccan_ui baccan::warnings)

add_executable(baccan-plugin-worker worker/plugin_worker_main.cpp)
target_link_libraries(baccan-plugin-worker PRIVATE baccan_audio baccan::warnings)
target_compile_options(baccan-plugin-worker PRIVATE -fno-rtti) # same ABI as baccan_audio (no typeinfo for its classes)

# Builds and verifies the sound catalogue (tools/sound_catalog.py); not installed.
add_executable(baccan-catalog-check tools/catalog_check/main.cpp)
target_link_libraries(baccan-catalog-check PRIVATE baccan_audio baccan::warnings)
target_compile_options(baccan-catalog-check PRIVATE -fno-rtti)

add_library(hello_baccan_ext MODULE
    extensions/examples/hello_baccan_ext/hello_baccan_ext.cpp)
target_include_directories(hello_baccan_ext PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(hello_baccan_ext PRIVATE baccan::warnings)
set_target_properties(hello_baccan_ext PROPERTIES
    PREFIX ""
    OUTPUT_NAME "hello_baccan_ext"
    SUFFIX ".so"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/extensions")

add_subdirectory(plugins/baccan-synth)
add_subdirectory(plugins/baccan-fx)
if(TARGET baccan::fx_ui)
    target_link_libraries(baccan_ui PRIVATE baccan::fx_ui) # M26: analyzer editors
endif()
add_subdirectory(plugins/baccan-drums)

include(GNUInstallDirs)
if(sdl3_SOURCE_DIR)
    # The fetched SDL3 runtime is installed alongside the application (not necessarily in ld.so's
    # search path). Keep the install usable at any prefix, including a staged AppImage.
    file(RELATIVE_PATH _baccan_lib_from_bin "${CMAKE_INSTALL_FULL_BINDIR}" "${CMAKE_INSTALL_FULL_LIBDIR}")
    set_property(TARGET baccan-studio APPEND PROPERTY INSTALL_RPATH "$ORIGIN/${_baccan_lib_from_bin}")
endif()
install(TARGETS baccan-studio baccan-plugin-worker RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES include/baccan_sdk/baccan_extension_api.h DESTINATION include/baccan_sdk)

# Desktop integration (M20): launcher, icon, MIME type for .baccan, AppStream metadata.
set(BACCAN_APP_ID io.github.Baccan_Audio.BaccanStudio)
install(FILES packaging/${BACCAN_APP_ID}.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES packaging/${BACCAN_APP_ID}.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
install(FILES packaging/${BACCAN_APP_ID}.svg
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES packaging/${BACCAN_APP_ID}.mime.xml
        DESTINATION ${CMAKE_INSTALL_DATADIR}/mime/packages RENAME ${BACCAN_APP_ID}.xml)

# Documentation (Help → User Guide looks in <prefix>/share/doc/baccan-studio) and the demo project.
install(FILES README.md LICENSE CHANGELOG.md
        docs/USER_GUIDE.md docs/COMMANDS.md docs/RECORDING.md docs/PLUGIN_HOSTING.md docs/SETTINGS.md
        docs/FLP_IMPORT.md docs/AI_LAYER.md docs/UI_WINDOWING.md docs/VOICE_AND_EQ.md
        DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(DIRECTORY docs/images DESTINATION ${CMAKE_INSTALL_DOCDIR}) # the user guide's pictures
install(DIRECTORY assets/demo DESTINATION ${CMAKE_INSTALL_DATADIR}/baccan-studio)
# The UI fonts are compiled into the binary; their licences ship with the documentation.
install(FILES assets/fonts/README.md assets/fonts/Inter-LICENSE.txt assets/fonts/Lucide-LICENSE.txt
        DESTINATION ${CMAKE_INSTALL_DOCDIR}/fonts)
install(DIRECTORY assets/instrument-definitions DESTINATION ${CMAKE_INSTALL_DATADIR}/baccan-studio)
# Baciccia libraries are optional; installing Studio does not download samples.
set(BACCAN_SOUND_SETUP_DIR ${CMAKE_INSTALL_DATADIR}/baccan-studio/baciccia)
install(PROGRAMS tools/setup_baciccia.py DESTINATION ${BACCAN_SOUND_SETUP_DIR})
install(FILES assets/sound-catalog/downloads.json DESTINATION ${BACCAN_SOUND_SETUP_DIR})
install(PROGRAMS packaging/yabridge/install_yabridge.sh
        DESTINATION ${CMAKE_INSTALL_DATADIR}/baccan-studio/yabridge)

# --------------------------------------------------------------------------------------------
# Tests
# --------------------------------------------------------------------------------------------
if(BACCAN_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
