FetchContent_Declare(Catch2
    URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.16.1.tar.gz
    URL_HASH SHA256=d16bd1b8b2364918bd472cb216394acb93bde6784890df0d91bccfb3f28d777d
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM
    FIND_PACKAGE_ARGS 3 CONFIG)
FetchContent_MakeAvailable(Catch2)

if(DEFINED catch2_SOURCE_DIR)
    list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
endif()
include(Catch)

set(BACCAN_TEST_PLUGINS_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/test_plugins")

add_library(baccan_test_clap MODULE plugins/dummy_clap_plugin.cpp)
target_link_libraries(baccan_test_clap PRIVATE baccan::clap_headers baccan::warnings)
set_target_properties(baccan_test_clap PROPERTIES
    PREFIX ""
    OUTPUT_NAME "test_synth"
    SUFFIX ".clap"
    LIBRARY_OUTPUT_DIRECTORY "${BACCAN_TEST_PLUGINS_OUTPUT_DIR}")

# Sidechain test effect lives in its own folder so the plugin-scan tests do not see it.
set(BACCAN_TEST_SIDECHAIN_DIR "${CMAKE_CURRENT_BINARY_DIR}/test_plugins_sidechain")
add_library(baccan_test_sidechain MODULE plugins/dummy_clap_sidechain.cpp)
target_link_libraries(baccan_test_sidechain PRIVATE baccan::clap_headers baccan::warnings)
set_target_properties(baccan_test_sidechain PROPERTIES
    PREFIX ""
    OUTPUT_NAME "test_sidechain"
    SUFFIX ".clap"
    LIBRARY_OUTPUT_DIRECTORY "${BACCAN_TEST_SIDECHAIN_DIR}")

add_library(baccan_test_vst3_sidechain MODULE plugins/dummy_vst3_plugin.cpp)
target_include_directories(baccan_test_vst3_sidechain PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_compile_definitions(baccan_test_vst3_sidechain PRIVATE BACCAN_TEST_VST3_SIDECHAIN_FX=1)
target_link_libraries(baccan_test_vst3_sidechain PRIVATE baccan::warnings)
set_target_properties(baccan_test_vst3_sidechain PROPERTIES
    PREFIX ""
    OUTPUT_NAME "test_vst3_sidechain"
    SUFFIX ".vst3"
    LIBRARY_OUTPUT_DIRECTORY "${BACCAN_TEST_SIDECHAIN_DIR}")

add_library(baccan_test_vst3 MODULE plugins/dummy_vst3_plugin.cpp)
target_include_directories(baccan_test_vst3 PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(baccan_test_vst3 PRIVATE baccan::warnings)
set_target_properties(baccan_test_vst3 PROPERTIES
    PREFIX ""
    OUTPUT_NAME "test_vst3"
    SUFFIX ".vst3"
    LIBRARY_OUTPUT_DIRECTORY "${BACCAN_TEST_PLUGINS_OUTPUT_DIR}")

add_library(baccan_test_yabridge MODULE plugins/dummy_vst3_plugin.cpp)
target_include_directories(baccan_test_yabridge PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_compile_definitions(baccan_test_yabridge PRIVATE BACCAN_TEST_YABRIDGE_MARKER=1)
target_link_libraries(baccan_test_yabridge PRIVATE baccan::warnings)
set_target_properties(baccan_test_yabridge PROPERTIES
    PREFIX ""
    OUTPUT_NAME "test_yabridge"
    SUFFIX ".vst3"
    LIBRARY_OUTPUT_DIRECTORY "${BACCAN_TEST_PLUGINS_OUTPUT_DIR}")

add_library(baccan_test_crash MODULE plugins/dummy_crash_plugin.cpp)
target_link_libraries(baccan_test_crash PRIVATE baccan::clap_headers baccan::warnings)
set_target_properties(baccan_test_crash PROPERTIES
    PREFIX ""
    OUTPUT_NAME "crash_on_scan"
    SUFFIX ".clap"
    LIBRARY_OUTPUT_DIRECTORY "${BACCAN_TEST_PLUGINS_OUTPUT_DIR}")

add_executable(baccan_tests
    core/test_app_settings.cpp
    core/test_window_state.cpp
    core/test_layout_store.cpp
    core/test_command_catalog.cpp
    core/test_demo_projects.cpp
    core/test_sample_library.cpp
    core/test_pad_samples.cpp
    audio/test_pad_samples.cpp
    audio/test_sampler_engine.cpp
    audio/test_player.cpp
    audio/test_sampler_audio_edit.cpp
    core/test_sampler_zones.cpp
    core/test_sound_pack.cpp
    core/test_sound_catalog.cpp
    core/test_sfz_import.cpp
    core/test_sfz_limits.cpp
    core/test_undo_memory.cpp
    core/test_project_limits.cpp
    ai/test_mcp_sampler.cpp
    ai/test_mcp_player.cpp
    ai/test_mcp_drums.cpp
    core/test_video_driver.cpp
    core/test_video.cpp
    core/test_lyrics.cpp
    core/test_project_session.cpp
    core/test_audio_codecs.cpp
    core/test_project_container.cpp
    core/test_clip_editing.cpp
    core/test_clip_channels.cpp
    core/test_audio_edit.cpp
    core/test_pitch_edit.cpp
    core/test_user_presets.cpp
    core/test_job_registry.cpp
    core/test_param_text.cpp
    core/test_loudness.cpp
    core/test_tempo_map.cpp
    core/test_harmony_analysis.cpp
    core/test_project_harmony.cpp
    core/test_midi_file_m25.cpp
    core/test_controllers_m25.cpp
    core/test_spsc_queue.cpp
    core/test_clip_tempo.cpp
    core/test_project_and_commands.cpp
    core/test_flp_import.cpp
    audio/test_transport.cpp
    audio/test_audio_edit_service.cpp
    audio/test_tune_service.cpp
    audio/test_tune_render.cpp
    audio/test_tune_harmony.cpp
    audio/test_tempo_stretch.cpp
    audio/test_devices.cpp
    audio/test_equalizer.cpp
    audio/test_voice_dsp.cpp
    audio/test_vocoder_dsp.cpp
    audio/test_livetune_dsp.cpp
    audio/test_audio_graph.cpp
    audio/test_audio_engine_rt.cpp
    audio/test_first_playable.cpp
    audio/test_automation_m6.cpp
    audio/test_async_loading.cpp
    audio/test_recording_m17.cpp
    audio/test_midi_controllers_m22.cpp
    audio/test_aftertouch_m26.cpp
    audio/test_analyzers_m26.cpp
    audio/test_visualizer.cpp
    audio/test_analyzer_meters_m26.cpp
    ai/test_mcp_analyzers.cpp
    ai/test_mcp_voice_eq.cpp
    audio/test_port_labels_m26.cpp
    audio/test_glide_m23.cpp
    audio/test_groups_m24.cpp
    audio/test_sidechain_m24.cpp
    audio/test_compressor_telemetry.cpp
    audio/test_limiter.cpp
    audio/test_pdc_m24.cpp
    audio/test_render_m24.cpp
    audio/test_render_in_place.cpp
    audio/test_loop_wrap_notes.cpp
    audio/test_master_analysis_m24.cpp
    audio/test_tempo_engine_m25.cpp
    audio/test_automation_record_m25.cpp
    audio/test_midi_learn_m25.cpp
    core/test_groups_m24.cpp
    plugins/test_plugins_m4.cpp
    plugins/test_wine_plugins.cpp
    ai/test_mcp_and_extensions_m5.cpp
    ai/test_ai_layer2_m11.cpp
    ai/test_mcp_import_tools.cpp
    ai/test_mcp_edit_m22.cpp
    ai/test_mcp_strict.cpp
    ai/test_mcp_audit.cpp
    ai/test_mcp_presets.cpp
    ai/test_mcp_tempo.cpp
    ai/test_mcp_tune.cpp
    ai/test_mcp_audio_edit.cpp
    ai/test_hostile_input.cpp
    isolated_user_dirs.cpp
    audio/test_clip_playback.cpp
)
target_compile_definitions(baccan_tests PRIVATE
    BACCAN_TEST_PLUGINS_DIR="${BACCAN_TEST_PLUGINS_OUTPUT_DIR}"
    BACCAN_TEST_WORKER_EXE="$<TARGET_FILE:baccan-plugin-worker>"
    BACCAN_HELLO_EXT_SO="$<TARGET_FILE:hello_baccan_ext>"
    BACCAN_TEST_SIDECHAIN_CLAP="$<TARGET_FILE:baccan_test_sidechain>"
    BACCAN_TEST_SIDECHAIN_DIR="${BACCAN_TEST_SIDECHAIN_DIR}"
    BACCAN_MCP_CLIENT_SCRIPT="${CMAKE_SOURCE_DIR}/tools/test_mcp_client.py"
    BACCAN_TEST_DATA_DIR="${CMAKE_SOURCE_DIR}/tests/data"
    BACCAN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(baccan_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(baccan_tests PRIVATE baccan_core baccan_audio Catch2::Catch2WithMain baccan::warnings)
if(TARGET baccan_fx_clap) # the first-party effects as a CLAP plugin
    target_compile_definitions(baccan_tests PRIVATE BACCAN_TEST_FX_CLAP="$<TARGET_FILE:baccan_fx_clap>")
    add_dependencies(baccan_tests baccan_fx_clap)
endif()
add_dependencies(baccan_tests
    baccan-plugin-worker
    baccan_test_clap
    baccan_test_vst3
    baccan_test_yabridge
    baccan_test_crash
    baccan_test_sidechain
    baccan_test_vst3_sidechain
    hello_baccan_ext)

catch_discover_tests(baccan_tests)

# A song from nothing through MCP and the command line alone, with every first-party plugin.
find_program(BACCAN_PYTHON python3)
if(BACCAN_PYTHON)
    add_test(NAME baciccia_sound_setup COMMAND "${BACCAN_PYTHON}"
             "${CMAKE_SOURCE_DIR}/tools/test_setup_baciccia.py")
    set_tests_properties(baciccia_sound_setup PROPERTIES TIMEOUT 30 LABELS "player")
endif()
if(BACCAN_PYTHON AND TARGET baccan-studio)
    add_test(NAME mcp_song COMMAND "${BACCAN_PYTHON}" "${CMAKE_SOURCE_DIR}/tools/test_mcp_song.py"
                                   --binary "$<TARGET_FILE:baccan-studio>")
    set_tests_properties(mcp_song PROPERTIES TIMEOUT 600 LABELS "mcp")
    # The headless workflow of docs/HEADLESS.md: a song made, saved and rendered with no window or sound card.
    add_test(NAME headless_song COMMAND "${BACCAN_PYTHON}" "${CMAKE_SOURCE_DIR}/tools/headless_song.py"
                                        --binary "$<TARGET_FILE:baccan-studio>")
    set_tests_properties(headless_song PROPERTIES TIMEOUT 300 LABELS "mcp;headless")
endif()

# ---- Baccan Tune (pitch analysis library): own small test binary, no engine / UI dependency ----
add_executable(baccan_tune_tests
    tune/test_pitch_tracker.cpp
    tune/test_note_segmenter.cpp
    tune/test_analysis_api.cpp
    tune/test_edit.cpp
    tune/test_render.cpp
    tune/test_harmony.cpp
    tune/test_detection.cpp
    isolated_user_dirs.cpp
)
target_include_directories(baccan_tune_tests PRIVATE tune)
target_link_libraries(baccan_tune_tests PRIVATE baccan_tune Catch2::Catch2WithMain baccan::warnings)
catch_discover_tests(baccan_tune_tests PROPERTIES LABELS "tune")

# Developer tool: prints the cents-error table (not installed).
add_executable(baccan_tune_render_report EXCLUDE_FROM_ALL ../tools/tune_render_report.cpp)
target_include_directories(baccan_tune_render_report PRIVATE tune)
target_link_libraries(baccan_tune_render_report PRIVATE baccan_tune baccan::warnings)

add_executable(baccan_tune_detection_report EXCLUDE_FROM_ALL ../tools/tune_detection_report.cpp)
target_include_directories(baccan_tune_detection_report PRIVATE tune)
target_link_libraries(baccan_tune_detection_report PRIVATE baccan_tune baccan::warnings)

add_executable(baccan_tune_report EXCLUDE_FROM_ALL ../tools/tune_report.cpp)
target_include_directories(baccan_tune_report PRIVATE tune)
target_link_libraries(baccan_tune_report PRIVATE baccan_tune baccan::warnings)

# ---- UI panels: Dear ImGui driven headless (no window, no renderer), synthetic input -----------------
add_executable(baccan_ui_tests ui/test_pitch_editor_ui.cpp ui/test_timeline_menus_ui.cpp ui/test_mixer_ui.cpp
                               ui/test_audio_editor_ui.cpp isolated_user_dirs.cpp)
target_link_libraries(baccan_ui_tests PRIVATE baccan_ui baccan::imgui Catch2::Catch2WithMain baccan::warnings)
if(TARGET baccan::fx_ui) # M26: the analyzer editors, in the same binary
    target_sources(baccan_ui_tests PRIVATE ui/test_analyzer_editors_ui.cpp ui/test_effect_editors_ui.cpp)
    target_link_libraries(baccan_ui_tests PRIVATE baccan::fx_ui)
endif()
target_sources(baccan_ui_tests PRIVATE ui/test_timeline_tempo_ui.cpp) # D-022
target_sources(baccan_ui_tests PRIVATE ui/test_sampler_ui.cpp) # M30
target_sources(baccan_ui_tests PRIVATE ui/test_player_ui.cpp) # M31
target_compile_definitions(baccan_ui_tests PRIVATE BACCAN_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_sources(baccan_ui_tests PRIVATE ui/test_piano_roll_playback_ui.cpp)
target_sources(baccan_ui_tests PRIVATE ui/test_activity_indicator_ui.cpp ui/test_project_workflow_async.cpp) # docs/ACTIVITY.md
target_sources(baccan_ui_tests PRIVATE ui/test_kit_ui.cpp) # docs/UI_DESIGN.md
target_sources(baccan_ui_tests PRIVATE ui/test_readouts_ui.cpp)
target_sources(baccan_ui_tests PRIVATE ui/test_main_window_ui.cpp) # stage 2: layout classes, panel chrome
target_sources(baccan_ui_tests PRIVATE ui/test_layouts_ui.cpp) # named layouts (docs/UI_WINDOWING.md)
target_sources(baccan_ui_tests PRIVATE ui/test_command_palette_ui.cpp) # Help → Search commands
catch_discover_tests(baccan_ui_tests PROPERTIES LABELS "ui")
