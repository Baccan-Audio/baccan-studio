FetchContent_Declare(Catch2
    URL https://github.com/catchorg/Catch2/archive/refs/tags/v3.16.1.tar.gz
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
    core/test_video_driver.cpp
    core/test_project_session.cpp
    core/test_audio_codecs.cpp
    core/test_project_container.cpp
    core/test_clip_editing.cpp
    core/test_user_presets.cpp
    core/test_param_text.cpp
    core/test_loudness.cpp
    core/test_tempo_map.cpp
    core/test_midi_file_m25.cpp
    core/test_controllers_m25.cpp
    core/test_spsc_queue.cpp
    core/test_project_and_commands.cpp
    core/test_flp_import.cpp
    audio/test_transport.cpp
    audio/test_devices.cpp
    audio/test_audio_graph.cpp
    audio/test_audio_engine_rt.cpp
    audio/test_first_playable.cpp
    audio/test_automation_m6.cpp
    audio/test_async_loading.cpp
    audio/test_recording_m17.cpp
    audio/test_midi_controllers_m22.cpp
    audio/test_glide_m23.cpp
    audio/test_groups_m24.cpp
    audio/test_sidechain_m24.cpp
    audio/test_pdc_m24.cpp
    audio/test_render_m24.cpp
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
)
target_compile_definitions(baccan_tests PRIVATE
    BACCAN_TEST_PLUGINS_DIR="${BACCAN_TEST_PLUGINS_OUTPUT_DIR}"
    BACCAN_TEST_WORKER_EXE="$<TARGET_FILE:baccan-plugin-worker>"
    BACCAN_HELLO_EXT_SO="$<TARGET_FILE:hello_baccan_ext>"
    BACCAN_TEST_SIDECHAIN_CLAP="$<TARGET_FILE:baccan_test_sidechain>"
    BACCAN_TEST_SIDECHAIN_DIR="${BACCAN_TEST_SIDECHAIN_DIR}"
    BACCAN_MCP_CLIENT_SCRIPT="${CMAKE_SOURCE_DIR}/tools/test_mcp_client.py"
    BACCAN_TEST_DATA_DIR="${CMAKE_SOURCE_DIR}/tests/data")
target_link_libraries(baccan_tests PRIVATE baccan_core baccan_audio Catch2::Catch2WithMain baccan::warnings)
add_dependencies(baccan_tests
    baccan-plugin-worker
    baccan_test_clap
    baccan_test_vst3
    baccan_test_yabridge
    baccan_test_crash
    baccan_test_sidechain
    hello_baccan_ext)

catch_discover_tests(baccan_tests)
