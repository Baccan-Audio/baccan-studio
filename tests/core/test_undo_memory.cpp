// The undo history keeps the audio only it holds under a budget (AUDIT_2 M2): the oldest steps go,
// never the newest one, and what stays undoes exactly.

#include "core/command_bus.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <vector>

using namespace baccan;

namespace {

/// 4 MB of stereo audio (500000 frames).
std::shared_ptr<const core::AudioClipBuffer> four_mb(float level) {
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = 48000;
    b->samples_l.assign(500000, level);
    b->samples_r.assign(500000, level);
    return b;
}

constexpr std::uint64_t kMb = 1000000;

} // namespace

TEST_CASE("Undo history: audio only the history holds stays under the budget", "[core][undo]") {
    core::CommandBus bus;
    bus.set_undo_audio_budget(10 * kMb);
    const std::uint32_t track = bus.create_track(core::TrackCategory::Audio, "Takes");
    std::vector<const core::AudioClipBuffer*> deleted;
    for (int take = 0; take < 6; ++take) { // each take recorded, then thrown away: 4 MB for the history
        const auto audio = four_mb(0.1F * static_cast<float>(take + 1));
        deleted.push_back(audio.get());
        const std::uint32_t clip = bus.create_audio_clip(track, "take", 0.0, 4.0, "", audio);
        REQUIRE(clip != 0U);
        REQUIRE(bus.delete_clip(track, clip));
    }
    CHECK(bus.undo_audio_bytes() <= 10 * kMb);
    CHECK(bus.undo_audio_bytes() >= 8 * kMb); // the two newest takes are still there
    CHECK(bus.undo_steps_dropped_for_memory() > 0U);

    // What stays undoes exactly: the last deletion brings back that very audio.
    REQUIRE(bus.undo());
    const core::TrackModel* t = bus.model().find_track(track);
    REQUIRE(t != nullptr);
    REQUIRE(t->clips.size() == 1U);
    CHECK(t->clips.front().audio_buffer.get() == deleted.back());
    while (bus.can_undo()) {
        REQUIRE(bus.undo());
    }
    CHECK(bus.model().find_track(track) != nullptr); // the track was made before the oldest kept step
    while (bus.can_redo()) {
        REQUIRE(bus.redo());
    }
    CHECK(bus.model().find_track(track)->clips.empty());
}

TEST_CASE("Undo history: the newest step stays however much audio it holds", "[core][undo]") {
    core::CommandBus bus;
    bus.set_undo_audio_budget(1 * kMb);
    const std::uint32_t track = bus.create_track(core::TrackCategory::Audio, "Take");
    const auto audio = four_mb(0.5F);
    const std::uint32_t clip = bus.create_audio_clip(track, "take", 0.0, 4.0, "", audio);
    REQUIRE(bus.delete_clip(track, clip));
    CHECK(bus.undo_count() == 1U); // only the deletion: the older steps went
    CHECK(bus.undo_audio_bytes() == 4 * kMb);
    REQUIRE(bus.undo());
    CHECK(bus.model().find_track(track)->clips.front().audio_buffer == audio);
}
