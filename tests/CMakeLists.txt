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

add_executable(baccan_tests
    core/test_app_settings.cpp
    core/test_video_driver.cpp
    core/test_spsc_queue.cpp
    core/test_project_and_commands.cpp
    audio/test_transport.cpp
    audio/test_devices.cpp
    audio/test_audio_graph.cpp
    audio/test_audio_engine_rt.cpp
    audio/test_first_playable.cpp
)
target_link_libraries(baccan_tests PRIVATE baccan_core baccan_audio Catch2::Catch2WithMain baccan::warnings)

catch_discover_tests(baccan_tests)
