# Baccan Tune library: pitch tracking, note segmentation and the pitch-edit model.
# Pure C++20 - no SDL / ImGui / JACK / baccan_core dependency, so it can move to its own repository.
add_library(baccan_tune STATIC
    analysis.cpp
    detection.cpp
    edit.cpp
    fft.cpp
    harmony.cpp
    note_segmenter.cpp
    pitch_tracker.cpp
    render.cpp
)
add_library(baccan::tune ALIAS baccan_tune)
target_include_directories(baccan_tune PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_features(baccan_tune PUBLIC cxx_std_20)
target_link_libraries(baccan_tune PRIVATE baccan::warnings)
