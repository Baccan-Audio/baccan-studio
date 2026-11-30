// Audio Editor operations: sample accuracy, new files (originals untouched), one undo step each,
// split pieces, stretched and frozen clips, pitch edits and the project round trip.
#include "core/audio_edit.hpp"
#include "core/audio_stretch.hpp"
#include "core/project_io.hpp"
#include "core/project_session.hpp"
#include "core/sample_library.hpp"
#include "core/wav_io.hpp"
#include "tune/edit.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <numbers>
#include <random>
#include <string>
#include <tuple>
#include <vector>

using Catch::Approx;
namespace core = baccan::core;
namespace fs = std::filesystem;
using Op = core::AudioEditOp;

namespace {

constexpr std::uint32_t kRate = 48000;
/// At 120 BPM one beat is 24000 samples.
constexpr double kFramesPerBeat = 24000.0;

/// A stereo signal in which every sample tells where it is: a slow rising saw, different per channel.
float left_at(std::size_t i) {
    return static_cast<float>(i % 997U) / 2000.0F + 0.001F;
}
float right_at(std::size_t i) {
    return -static_cast<float>(i % 691U) / 3000.0F - 0.002F;
}

std::shared_ptr<core::AudioClipBuffer> saw(std::size_t frames) {
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = kRate;
    b->samples_l.resize(frames);
    b->samples_r.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        b->samples_l[i] = left_at(i);
        b->samples_r[i] = right_at(i);
    }
    return b;
}

std::string bytes_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// A project with one audio clip of a file on disk, starting at beat 4.
struct Take {
    fs::path dir;
    fs::path file;
    fs::path edits;
    core::CommandBus bus{core::make_empty_project()};
    std::uint32_t track = 0;
    std::uint32_t clip = 0;
    std::shared_ptr<const core::AudioClipBuffer> original;
    std::string original_bytes;
    std::shared_ptr<const core::AudioClipBuffer> clipboard;
    core::PitchBaker baker;

    explicit Take(const std::string& name, std::shared_ptr<core::AudioClipBuffer> audio = saw(2 * kRate),
                  double rate = 1.0, bool preserve_pitch = true, double offset_s = 0.0, double length_s = 0.0) {
        dir = fs::temp_directory_path() / ("baccan-audio-edit-" + name + "-" + std::to_string(::getpid()));
        fs::remove_all(dir);
        fs::create_directories(dir);
        edits = dir / "edits";
        file = dir / "take.wav";
        REQUIRE(core::write_wav_file(file, audio->samples_l.data(), audio->samples_r.data(), audio->frame_count(),
                                     kRate, core::WavBitDepth::Float32));
        original_bytes = bytes_of(file);
        original = core::load_audio_file(file);
        if (length_s <= 0.0) {
            length_s = static_cast<double>(audio->frame_count()) / kRate / rate - offset_s / rate;
        }
        track = bus.create_track(core::TrackCategory::Audio, "Voice");
        clip = bus.create_audio_clip(track, "take", 4.0, length_s * 2.0, file.string(), original, offset_s * 2.0,
                                     rate, preserve_pitch);
        REQUIRE(clip != 0U);
    }
    Take(const Take&) = delete;
    Take& operator=(const Take&) = delete;
    ~Take() { fs::remove_all(dir); }

    [[nodiscard]] const core::ClipModel& model(std::uint32_t id = 0) const {
        const core::ClipModel* c = bus.model().find_clip(track, id == 0 ? clip : id);
        REQUIRE(c != nullptr);
        return *c;
    }
    [[nodiscard]] std::size_t clips() const { return bus.model().find_track(track)->clips.size(); }
    /// What the clip plays, at the source's sample rate.
    [[nodiscard]] std::shared_ptr<core::AudioClipBuffer> heard(std::uint32_t id = 0) const {
        auto out = core::render_clip_sample(model(id), bus.model().transport);
        REQUIRE(out != nullptr);
        return out;
    }
    [[nodiscard]] std::size_t files() const {
        if (!fs::exists(edits)) {
            return 0;
        }
        return static_cast<std::size_t>(std::distance(fs::directory_iterator(edits), fs::directory_iterator{}));
    }

    core::AudioEditJob job(Op op, core::FrameRange selection, const core::AudioEditParams& params = {},
                           std::uint32_t id = 0) {
        core::AudioEditJob j;
        j.track_id = track;
        j.clip_id = id == 0 ? clip : id;
        j.op = op;
        j.selection = selection;
        j.params = params;
        j.output_dir = edits;
        j.paste = clipboard;
        j.bake = baker;
        return j;
    }
    /// Replaces the clip by one that knows its source's tempo and, normally, follows the project
    /// (D-022). It starts at beat 4; a followed clip counts `offset_beats` in source beats.
    void with_tempo(core::SourceTempo tempo, double offset_beats, double length_beats, bool follow = true,
                    bool preserve_pitch = true) {
        REQUIRE(bus.delete_clip(track, clip));
        clip = bus.create_audio_clip(track, "take", 4.0, length_beats, file.string(), original, offset_beats, 1.0,
                                     preserve_pitch, std::move(tempo), follow);
        REQUIRE(clip != 0U);
    }
    /// The part of its source a clip plays, left channel (for any kind of clip).
    [[nodiscard]] std::vector<float> window(std::uint32_t id = 0) const {
        const core::ClipModel& c = model(id);
        const auto region = core::clip_audio_region(c, bus.model().transport.tempo_map());
        const auto begin = c.audio_buffer->samples_l.begin() + static_cast<long>(region.first);
        return {begin, begin + static_cast<long>(region.length())};
    }
    /// Runs one operation as the service does; returns the refusal or error ("" = applied).
    std::string run(Op op, core::FrameRange selection = {}, const core::AudioEditParams& params = {},
                    std::uint32_t id = 0, std::uint32_t* shown = nullptr, std::string* message = nullptr) {
        core::AudioEditJob j = job(op, selection, params, id);
        if (std::string refused = core::prepare_audio_edit(bus.model(), j); !refused.empty()) {
            return refused;
        }
        if (core::is_audio_geometry_op(op)) {
            const auto result = core::apply_audio_geometry(bus, j);
            if (shown != nullptr) {
                *shown = result.clip_id;
            }
            return result.error;
        }
        const core::AudioEditOutput out = core::render_audio_edit(j);
        if (!out.error.empty()) {
            return out.error;
        }
        std::string error;
        if (!core::commit_audio_edit(bus, j, out, &error)) {
            return error;
        }
        if (out.copied != nullptr) {
            clipboard = out.copied;
        }
        if (message != nullptr) {
            *message = out.message;
        }
        return {};
    }
};

/// The first sample in which `got` differs from `want(i)`, or -1.
template <typename Want>
long long first_difference(const std::vector<float>& got, const Want& want, float margin = 1.0e-5F) {
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (std::fabs(got[i] - want(i)) > margin) {
            return static_cast<long long>(i);
        }
    }
    return -1;
}

std::shared_ptr<core::AudioClipBuffer> sine(double seconds, float amplitude, double hz = 1000.0) {
    auto b = std::make_shared<core::AudioClipBuffer>();
    b->sample_rate = kRate;
    b->samples_l.resize(static_cast<std::size_t>(seconds * kRate));
    for (std::size_t i = 0; i < b->samples_l.size(); ++i) {
        b->samples_l[i] =
            amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / kRate));
    }
    b->samples_r = b->samples_l;
    return b;
}

} // namespace

TEST_CASE("Audio Editor: operation names and the clip region", "[audio-edit]") {
    for (std::size_t i = 0; i < core::kAudioEditOpCount; ++i) {
        const auto op = static_cast<Op>(i);
        CHECK(core::parse_audio_edit_op(core::audio_edit_op_slug(op)) == op);
        CHECK(std::string(core::audio_edit_op_label(op)).size() > 2);
    }
    CHECK_FALSE(core::parse_audio_edit_op("explode").has_value());

    Take t("region", saw(2 * kRate), 1.0, true, 0.25, 1.0);
    const auto tempo = t.bus.model().transport.tempo_map();
    const auto region = core::clip_audio_region(t.model(), tempo);
    CHECK(region.first == 12000);
    CHECK(region.length() == 48000);
    CHECK(core::clip_beat_at_frame(t.model(), tempo, 12000) == Approx(4.0));
    CHECK(core::clip_beat_at_frame(t.model(), tempo, 12000 + 24000) == Approx(5.0));
    // A clip longer than its source stops at the end of the source.
    REQUIRE(t.bus.move_resize_clip(t.track, t.clip, 4.0, 40.0));
    CHECK(core::clip_audio_region(t.model(), tempo).end == 2 * kRate);
}

TEST_CASE("Audio Editor: trim keeps exactly the selection and touches no file", "[audio-edit]") {
    Take t("trim");
    REQUIRE(t.bus.set_clip_audio_params(t.track, t.clip, 0.0F, 0.5, 0.5));
    const auto steps = t.bus.undo_count();
    REQUIRE(t.run(Op::Trim, {10001, 40003}).empty());
    CHECK(t.bus.undo_count() == steps + 1);
    CHECK(t.model().audio_path == t.file.string());
    CHECK(t.files() == 0);
    CHECK(t.model().start_beat == Approx(4.0 + 10001.0 / kFramesPerBeat).epsilon(1e-12));
    CHECK(t.model().length_beats == Approx(30002.0 / kFramesPerBeat).epsilon(1e-12));
    CHECK(t.model().fade_in_beats == 0.0);
    CHECK(t.model().fade_out_beats == 0.0);
    const auto heard = t.heard();
    REQUIRE(heard->frame_count() == 30002);
    CHECK(first_difference(heard->samples_l, [](std::size_t i) { return left_at(10001 + i); }) == -1);
    CHECK(first_difference(heard->samples_r, [](std::size_t i) { return right_at(10001 + i); }) == -1);

    REQUIRE(t.bus.undo());
    CHECK(t.model().length_beats == Approx(4.0));
    CHECK(t.model().fade_in_beats == Approx(0.5));
    REQUIRE(t.bus.redo());
    CHECK(t.heard()->frame_count() == 30002);

    // A narrowed copy is what the trim stores, and the project is not touched by asking for it.
    const auto revision = t.bus.revision();
    const core::ClipModel part = core::clip_narrowed_to(t.model(), t.bus.model().transport, {500, 1500});
    CHECK(t.bus.revision() == revision);
    CHECK(part.clip_id == t.clip);
    CHECK(part.length_beats == Approx(1000.0 / kFramesPerBeat).epsilon(1e-12));
    CHECK(part.start_beat == Approx(t.model().start_beat + 500.0 / kFramesPerBeat).epsilon(1e-12));

    // Trimming to the end of the audio keeps the clip's fade-out.
    REQUIRE(t.bus.set_clip_audio_params(t.track, t.clip, 0.0F, 0.0, 0.25));
    REQUIRE(t.run(Op::Trim, {100, 30002}).empty());
    CHECK(t.model().fade_out_beats == Approx(0.25));
    CHECK(t.heard()->frame_count() == 29902);
}

TEST_CASE("Audio Editor: split and selection to new clip are sample accurate", "[audio-edit]") {
    Take t("split");
    SECTION("split at the cursor") {
        const auto steps = t.bus.undo_count();
        std::uint32_t right = 0;
        REQUIRE(t.run(Op::Split, {12345, 12345}, {}, 0, &right).empty());
        CHECK(t.bus.undo_count() == steps + 1);
        REQUIRE(t.clips() == 2);
        REQUIRE(right != t.clip);
        const auto a = t.heard();
        const auto b = t.heard(right);
        REQUIRE(a->frame_count() == 12345);
        REQUIRE(b->frame_count() == 2 * kRate - 12345);
        CHECK(first_difference(a->samples_l, [](std::size_t i) { return left_at(i); }) == -1);
        CHECK(first_difference(b->samples_l, [](std::size_t i) { return left_at(12345 + i); }) == -1);
        CHECK(t.model(right).start_beat == Approx(t.model().start_beat + t.model().length_beats).epsilon(1e-12));
        CHECK(t.model(right).audio_path == t.model().audio_path);
    }
    SECTION("a cut closer to the edge than the Timeline allows") {
        REQUIRE(t.run(Op::Split, {3, 3}).empty());
        CHECK(t.heard()->frame_count() == 3);
    }
    SECTION("selection to new clip: three pieces, one undo step") {
        const auto steps = t.bus.undo_count();
        std::uint32_t middle = 0;
        REQUIRE(t.run(Op::ToNewClip, {1000, 3001}, {}, 0, &middle).empty());
        CHECK(t.bus.undo_count() == steps + 1);
        CHECK(t.clips() == 3);
        const auto b = t.heard(middle);
        REQUIRE(b->frame_count() == 2001);
        CHECK(first_difference(b->samples_l, [](std::size_t i) { return left_at(1000 + i); }) == -1);
        CHECK(t.heard()->frame_count() == 1000);
        REQUIRE(t.bus.undo());
        CHECK(t.clips() == 1);
    }
    SECTION("a selection at the start needs one cut only") {
        std::uint32_t piece = 0;
        REQUIRE(t.run(Op::ToNewClip, {0, 500}, {}, 0, &piece).empty());
        CHECK(t.clips() == 2);
        CHECK(piece == t.clip);
        CHECK(t.heard()->frame_count() == 500);
    }
    SECTION("refusals change nothing") {
        const auto revision = t.bus.revision();
        CHECK_FALSE(t.run(Op::Split, {0, 0}).empty());
        CHECK_FALSE(t.run(Op::Split, {2 * kRate, 2 * kRate}).empty());
        CHECK_FALSE(t.run(Op::Trim, {}).empty());
        CHECK_FALSE(t.run(Op::Trim, {0, 2 * kRate}).empty());
        CHECK_FALSE(t.run(Op::ToNewClip, {5, 5}).empty());
        CHECK_FALSE(t.run(Op::Delete, {}).empty());
        CHECK_FALSE(t.run(Op::Delete, {0, 10 * kRate}).empty());
        CHECK_FALSE(t.run(Op::Cut, {0, 2 * kRate}).empty());
        CHECK_FALSE(t.run(Op::Paste, {0, 0}).empty()); // empty clipboard
        CHECK_FALSE(t.run(Op::Gain, {}).empty());      // 0 dB
        CHECK_FALSE(t.run(Op::BakePitch, {}).empty());
        CHECK(t.bus.revision() == revision);
        CHECK(t.files() == 0);
    }
}

TEST_CASE("Audio Editor: delete, cut and paste move the audio by exact sample counts", "[audio-edit]") {
    Take t("delete");
    const auto steps = t.bus.undo_count();
    REQUIRE(t.run(Op::Delete, {1000, 3000}).empty());
    CHECK(t.bus.undo_count() == steps + 1);
    CHECK(t.files() == 1);
    CHECK(t.model().audio_path != t.file.string());
    CHECK(bytes_of(t.file) == t.original_bytes); // the original is never rewritten
    CHECK(t.model().start_beat == 4.0);
    CHECK(t.model().length_beats == Approx((2.0 * kRate - 2000.0) / kFramesPerBeat).epsilon(1e-12));
    {
        const auto heard = t.heard();
        REQUIRE(heard->frame_count() == 2 * kRate - 2000);
        CHECK(first_difference(heard->samples_l,
                               [](std::size_t i) { return left_at(i < 1000 ? i : i + 2000); }) == -1);
        CHECK(first_difference(heard->samples_r,
                               [](std::size_t i) { return right_at(i < 1000 ? i : i + 2000); }) == -1);
        // The file on disk is what the clip plays.
        const auto file = core::load_audio_file(t.model().audio_path);
        REQUIRE(file != nullptr);
        CHECK(file->samples_l == t.model().audio_buffer->samples_l);
    }
    REQUIRE(t.bus.undo());
    CHECK(t.model().audio_path == t.file.string());
    CHECK(t.heard()->frame_count() == 2 * kRate);
    REQUIRE(t.bus.redo());

    // Cut 100 samples, paste them somewhere else.
    REQUIRE(t.run(Op::Cut, {100, 200}).empty());
    REQUIRE(t.clipboard != nullptr);
    REQUIRE(t.clipboard->frame_count() == 100);
    CHECK(t.clipboard->samples_l.front() == left_at(100));
    CHECK(t.clipboard->samples_l.back() == left_at(199));
    REQUIRE(t.run(Op::Paste, {500, 500}).empty());
    {
        const auto heard = t.heard();
        REQUIRE(heard->frame_count() == 2 * kRate - 2000);
        CHECK(heard->samples_l[499] == Approx(left_at(599)).margin(1e-5));
        CHECK(heard->samples_l[500] == Approx(left_at(100)).margin(1e-5));
        CHECK(heard->samples_l[599] == Approx(left_at(199)).margin(1e-5));
        CHECK(heard->samples_l[600] == Approx(left_at(600)).margin(1e-5));
    }
    // Paste over a selection replaces it.
    REQUIRE(t.run(Op::Paste, {0, 300}).empty());
    CHECK(t.heard()->frame_count() == 2 * kRate - 2200);
    CHECK(t.heard()->samples_l[0] == Approx(left_at(100)).margin(1e-5));

    // Copy changes nothing.
    const auto revision = t.bus.revision();
    REQUIRE(t.run(Op::Copy, {0, 50}).empty());
    CHECK(t.bus.revision() == revision);
    CHECK(t.clipboard->frame_count() == 50);

    // Another sample rate is converted: 100 samples at 24 kHz are 200 at 48 kHz.
    auto slow = std::make_shared<core::AudioClipBuffer>(core::audio_slice(*saw(100), {0, 100}));
    slow->sample_rate = 24000;
    t.clipboard = slow;
    const std::size_t before = t.heard()->frame_count();
    REQUIRE(t.run(Op::Paste, {10, 10}).empty());
    CHECK(t.heard()->frame_count() == before + 200);
}

TEST_CASE("Audio Editor: sample accuracy holds across tempo changes and ramps", "[audio-edit]") {
    Take t("tempo");
    // 90 BPM before the clip, a ramp to 150 inside it, another jump further on.
    REQUIRE(t.bus.set_tempo_point(2.0, 90.0));
    REQUIRE(t.bus.set_tempo_point(4.5, 100.0, true));
    REQUIRE(t.bus.set_tempo_point(6.0, 150.0));
    REQUIRE(t.bus.set_tempo_point(7.0, 70.0));
    const auto map = t.bus.model().transport.tempo_map();
    const double seconds = 2.0; // the clip plays its whole file, however the beats run
    REQUIRE(t.bus.move_resize_clip(t.track, t.clip, 4.0,
                                   map.beat_at_seconds(map.seconds_at(4.0) + seconds) - 4.0));
    const auto expect = [&](std::uint32_t id, std::size_t frames, auto&& source_of) {
        const auto heard = t.heard(id);
        REQUIRE(heard->frame_count() == frames);
        // Positions go through beats and back: a hundredth of a sample at the saw's slope.
        CHECK(first_difference(heard->samples_l, [&](std::size_t i) {
                  const std::size_t s = source_of(i);
                  return s % 997U < 2U || s % 997U > 994U ? heard->samples_l[i] : left_at(s);
              }) == -1);
    };
    expect(0, 2 * kRate, [](std::size_t i) { return i; });

    std::uint32_t right = 0;
    REQUIRE(t.run(Op::Split, {50011, 50011}, {}, 0, &right).empty());
    expect(t.clip, 50011, [](std::size_t i) { return i; });
    expect(right, 2 * kRate - 50011, [](std::size_t i) { return 50011 + i; });
    REQUIRE(t.bus.undo());

    REQUIRE(t.run(Op::Trim, {20003, 80009}).empty());
    expect(0, 60006, [](std::size_t i) { return 20003 + i; });
    CHECK(t.model().start_beat == Approx(map.beat_at_seconds(map.seconds_at(4.0) + 20003.0 / kRate)).epsilon(1e-12));

    // Delete from the trimmed clip: a new file, still exact.
    REQUIRE(t.run(Op::Delete, {1000, 31000}).empty());
    expect(0, 30006, [](std::size_t i) { return 20003 + (i < 1000 ? i : i + 30000); });
    const auto after = t.bus.model().transport.tempo_map();
    CHECK(after.seconds_at(t.model().start_beat + t.model().length_beats) - after.seconds_at(t.model().start_beat) ==
          Approx(30006.0 / kRate).epsilon(1e-9));
    core::AudioEditParams params;
    params.gain_db = -6.0;
    REQUIRE(t.run(Op::Gain, {0, 100}, params).empty());
    CHECK(t.heard()->samples_l[100] == Approx(left_at(20103)).margin(1e-5));
}

TEST_CASE("Audio Editor: level operations change only the selection", "[audio-edit]") {
    Take t("level");
    const auto untouched = [&](std::size_t a, std::size_t b) {
        const auto heard = t.heard();
        REQUIRE(heard->frame_count() == 2 * kRate);
        for (std::size_t i = 0; i < heard->frame_count(); ++i) {
            if ((i < a || i >= b) && std::fabs(heard->samples_l[i] - left_at(i)) > 1e-5F) {
                return false;
            }
        }
        return true;
    };
    const core::FrameRange sel{4000, 9000};
    const auto steps = t.bus.undo_count();

    SECTION("silence") {
        REQUIRE(t.run(Op::Silence, sel).empty());
        const auto h = t.heard();
        CHECK(h->samples_l[4000] == 0.0F);
        CHECK(h->samples_r[8999] == 0.0F);
        CHECK(untouched(4000, 9000));
        CHECK(t.run(Op::Silence, sel).find("Nothing to change") != std::string::npos);
    }
    SECTION("fades") {
        REQUIRE(t.run(Op::FadeIn, sel).empty());
        auto h = t.heard();
        CHECK(h->samples_l[4000] == 0.0F);
        CHECK(h->samples_l[8999] == Approx(left_at(8999)).margin(1e-5));
        CHECK(h->samples_l[6500] == Approx(left_at(6500) * 2500.0F / 4999.0F).margin(1e-5));
        CHECK(untouched(4000, 9000));
        REQUIRE(t.bus.undo());
        REQUIRE(t.run(Op::FadeOut, sel).empty());
        h = t.heard();
        CHECK(h->samples_l[4000] == Approx(left_at(4000)).margin(1e-5));
        CHECK(h->samples_l[8999] == 0.0F);
        CHECK(untouched(4000, 9000));
    }
    SECTION("reverse") {
        REQUIRE(t.run(Op::Reverse, sel).empty());
        const auto h = t.heard();
        CHECK(h->samples_l[4000] == Approx(left_at(8999)).margin(1e-5));
        CHECK(h->samples_l[8999] == Approx(left_at(4000)).margin(1e-5));
        CHECK(h->samples_r[4001] == Approx(right_at(8998)).margin(1e-5));
        CHECK(untouched(4000, 9000));
    }
    SECTION("gain on the selection, or the whole clip") {
        core::AudioEditParams params;
        params.gain_db = -6.0;
        std::string message;
        REQUIRE(t.run(Op::Gain, sel, params, 0, nullptr, &message).empty());
        const float g = std::pow(10.0F, -6.0F / 20.0F);
        auto h = t.heard();
        CHECK(h->samples_l[4000] == Approx(left_at(4000) * g).margin(1e-5));
        CHECK(h->samples_r[8999] == Approx(right_at(8999) * g).margin(1e-5));
        CHECK(untouched(4000, 9000));
        CHECK(message.find("-6.00 dB") != std::string::npos);
        CHECK(t.bus.undo_count() == steps + 1);
        params.gain_db = 30.0;
        REQUIRE(t.run(Op::Gain, {}, params, 0, nullptr, &message).empty());
        CHECK(message.find("clip") != std::string::npos);
        CHECK(t.heard()->samples_l[20000] == Approx(left_at(20000) * std::pow(10.0F, 1.5F)).margin(1e-3));
        REQUIRE(t.bus.undo());
        h = t.heard();
        CHECK(h->samples_l[20000] == Approx(left_at(20000)).margin(1e-5));
    }
    SECTION("normalize peak") {
        core::AudioEditParams params;
        params.peak_db = -3.0;
        REQUIRE(t.run(Op::NormalizePeak, sel, params).empty());
        const auto h = t.heard();
        const float peak = core::audio_peak(*h, sel);
        CHECK(20.0 * std::log10(peak) == Approx(-3.0).margin(1e-4));
        CHECK(untouched(4000, 9000));
        CHECK(t.run(Op::NormalizePeak, sel, params).find("already") != std::string::npos);
    }
    SECTION("remove DC") {
        REQUIRE(t.run(Op::RemoveDc, sel).empty());
        const auto h = t.heard();
        double mean = 0.0;
        for (std::size_t i = sel.begin; i < sel.end; ++i) {
            mean += h->samples_l[i];
        }
        CHECK(std::fabs(mean / static_cast<double>(sel.length())) < 1e-6);
        CHECK(untouched(4000, 9000));
    }
}

TEST_CASE("Audio Editor: loudness measurement and normalization", "[audio-edit]") {
    // A 1 kHz sine at -20 dBFS on both channels reads -20 LUFS.
    Take t("loudness", sine(3.0, 0.1F));
    const core::AudioStats before = core::measure_audio(*t.original, {0, t.original->frame_count()});
    REQUIRE(before.lufs.has_value());
    CHECK(*before.lufs == Approx(-20.0).margin(0.15));
    CHECK(before.peak_db == Approx(-20.0).margin(0.01));
    CHECK(before.rms_db == Approx(-23.01).margin(0.02));
    CHECK(before.dc_offset < 1e-5);
    CHECK_FALSE(core::measure_audio(*t.original, {0, kRate / 3}).lufs.has_value()); // under 400 ms
    const auto silence = std::make_shared<core::AudioClipBuffer>(core::AudioClipBuffer{
        kRate, std::vector<float>(kRate, 0.0F), std::vector<float>(kRate, 0.0F)});
    CHECK_FALSE(core::measure_audio(*silence, {0, kRate}).lufs.has_value());
    CHECK(core::measure_audio(*silence, {0, kRate}).peak_db <= -140.0);

    core::AudioEditParams params;
    params.lufs = -14.0;
    std::string message;
    REQUIRE(t.run(Op::NormalizeLoudness, {}, params, 0, nullptr, &message).empty());
    auto stats = core::measure_audio(*t.heard(), {0, 3 * kRate});
    REQUIRE(stats.lufs.has_value());
    CHECK(*stats.lufs == Approx(-14.0).margin(0.05));

    // A target the peaks do not allow: stopped at the ceiling, and said so.
    REQUIRE(t.bus.undo());
    params.lufs = -0.5;
    params.ceiling_db = -1.0;
    REQUIRE(t.run(Op::NormalizeLoudness, {}, params, 0, nullptr, &message).empty());
    stats = core::measure_audio(*t.heard(), {0, 3 * kRate});
    CHECK(stats.true_peak_db == Approx(-1.0).margin(0.05));
    CHECK(*stats.lufs < -0.7);
    CHECK(message.find("short of") != std::string::npos);

    // Without a ceiling the target is applied and clipping announced.
    REQUIRE(t.bus.undo());
    params.ceiling_db = std::nullopt;
    params.lufs = -0.0;
    REQUIRE(t.run(Op::NormalizeLoudness, {}, params, 0, nullptr, &message).empty());
    stats = core::measure_audio(*t.heard(), {0, 3 * kRate});
    CHECK(*stats.lufs == Approx(0.0).margin(0.1));
    CHECK(t.run(Op::NormalizeLoudness, {0, 1000}, params).find("400 ms") != std::string::npos);
}

TEST_CASE("Audio Editor: convert to mono writes a one-channel file for this clip only", "[audio-edit]") {
    Take t("mono");
    std::uint32_t right = 0;
    REQUIRE(t.run(Op::Split, {48000, 48000}, {}, 0, &right).empty());
    core::AudioEditParams params;
    params.mono = core::MonoSource::Left;
    REQUIRE(t.run(Op::Mono, {}, params).empty());
    const auto heard = t.heard();
    CHECK(heard->samples_l == heard->samples_r);
    CHECK(heard->samples_l[500] == Approx(left_at(500)).margin(1e-5));
    // 1 s of audio plus 1 s kept after it, one 32-bit channel.
    CHECK(fs::file_size(t.model().audio_path) < 2U * kRate * 4U + 200U);
    CHECK(t.run(Op::Mono, {}, params).find("Already mono") != std::string::npos);
    // The other half still plays the stereo file.
    CHECK(t.model(right).audio_path == t.file.string());
    CHECK(t.model(right).audio_buffer == t.original);
}

TEST_CASE("Audio Editor: editing one split piece leaves its siblings alone", "[audio-edit]") {
    Take t("pieces");
    std::uint32_t right = 0;
    REQUIRE(t.run(Op::Split, {30000, 30000}, {}, 0, &right).empty());
    const core::ClipModel sibling = t.model();
    // Edit the right piece: positions are its own.
    REQUIRE(t.run(Op::Silence, {0, 100}, {}, right).empty());
    CHECK(t.model().audio_path == sibling.audio_path);
    CHECK(t.model().audio_buffer == sibling.audio_buffer);
    CHECK(t.model().source_offset_beats == sibling.source_offset_beats);
    CHECK(t.model(right).audio_path != sibling.audio_path);
    const auto heard = t.heard(right);
    CHECK(heard->samples_l[99] == 0.0F);
    CHECK(heard->samples_l[100] == Approx(left_at(30100)).margin(1e-5));
    CHECK(t.heard()->samples_l[29999] == Approx(left_at(29999)).margin(1e-5));
    // Pieces with different files no longer merge back.
    CHECK(t.bus.merge_clips(t.track, {t.clip, right}) == 0U);
    REQUIRE(t.bus.undo());
    CHECK(t.bus.merge_clips(t.track, {t.clip, right}) != 0U);
}

TEST_CASE("Audio Editor: the new file holds the clip and a few seconds around it", "[audio-edit]") {
    // 30 s of source; the clip plays seconds 10 to 12.
    Take t("window", saw(30 * kRate), 1.0, true, 10.0, 2.0);
    core::AudioEditParams params;
    params.gain_db = -6.0;
    REQUIRE(t.run(Op::Gain, {0, kRate}, params).empty());
    const auto file = core::load_audio_file(t.model().audio_path);
    REQUIRE(file != nullptr);
    CHECK(file->frame_count() == 12 * kRate); // 5 s before, the clip, 5 s after
    CHECK(t.model().source_offset_beats == Approx(10.0)); // 5 s into the new file
    const float g = std::pow(10.0F, -6.0F / 20.0F);
    auto heard = t.heard();
    REQUIRE(heard->frame_count() == 2 * kRate);
    CHECK(heard->samples_l[0] == Approx(left_at(10 * kRate) * g).margin(1e-5));
    CHECK(heard->samples_l[kRate] == Approx(left_at(11 * kRate)).margin(1e-5));
    // The edge can still be dragged out over the original audio.
    REQUIRE(t.bus.trim_clip_start(t.track, t.clip, t.model().start_beat - 2.0));
    heard = t.heard();
    CHECK(heard->samples_l[0] == Approx(left_at(9 * kRate)).margin(1e-5));
}

TEST_CASE("Audio Editor: stretched and varispeed clips are edited at their own speed", "[audio-edit]") {
    SECTION("time-stretched (keeps pitch)") {
        Take t("stretch", saw(4 * kRate), 2.0, true);
        REQUIRE(t.model().audio_buffer->frame_count() == 2 * kRate);
        const auto tempo = t.bus.model().transport.tempo_map();
        CHECK(core::clip_audio_region(t.model(), tempo, 4 * kRate).length() == 4 * kRate);

        // Trim: source samples 48000..96000 are timeline seconds 0.5..1.
        REQUIRE(t.run(Op::Trim, {48000, 96000}).empty());
        CHECK(t.model().start_beat == Approx(5.0));
        CHECK(t.model().length_beats == Approx(1.0));
        CHECK(t.model().source_offset_beats == Approx(2.0));
        REQUIRE(t.bus.undo());

        core::AudioEditParams params;
        params.gain_db = -6.0;
        REQUIRE(t.run(Op::Gain, {}, params).empty());
        const auto file = core::load_audio_file(t.model().audio_path);
        REQUIRE(file != nullptr);
        CHECK(file->frame_count() == 4 * kRate); // the unstretched audio
        CHECK(file->samples_l[777] == Approx(left_at(777) * std::pow(10.0F, -0.3F)).margin(1e-5));
        CHECK(t.model().audio_buffer->frame_count() == 2 * kRate); // stretched again
        CHECK(t.model().playback_rate == 2.0);
        CHECK(t.model().length_beats == Approx(4.0));

        // Deleting one second of source takes half a second off the timeline.
        REQUIRE(t.run(Op::Delete, {0, 48000}).empty());
        CHECK(t.model().length_beats == Approx(3.0));
        CHECK(t.model().audio_buffer->frame_count() == 3 * kRate / 2);
    }
    SECTION("varispeed") {
        Take t("varispeed", saw(4 * kRate), 0.5, false);
        CHECK(t.model().length_beats == Approx(16.0));
        REQUIRE(t.run(Op::Delete, {kRate, 2 * kRate}).empty());
        CHECK(t.model().length_beats == Approx(12.0));
        CHECK(t.model().playback_rate == 0.5);
        const auto heard = t.heard();
        // Every other output sample sits on a source sample.
        CHECK(heard->samples_l[2000] == Approx(left_at(1000)).margin(1e-5));
        CHECK(heard->samples_l[2 * kRate + 2000] == Approx(left_at(2 * kRate + 1000)).margin(1e-5));
    }
}

TEST_CASE("Audio Editor: frozen tracks are read only", "[audio-edit]") {
    Take t("frozen");
    core::ClipModel rendered = t.model();
    REQUIRE(t.bus.freeze_track(t.track, {rendered}));
    const auto revision = t.bus.revision();
    core::AudioEditParams params;
    params.gain_db = 3.0;
    for (const Op op : {Op::Trim, Op::Split, Op::Silence, Op::Gain, Op::Delete, Op::Reverse}) {
        CHECK(t.run(op, {100, 200}, params).find("frozen") != std::string::npos);
    }
    CHECK(t.bus.revision() == revision);
    CHECK(t.files() == 0);
    CHECK(t.run(Op::Copy, {100, 200}).empty()); // listening and copying stay possible
    REQUIRE(t.clipboard != nullptr);
}

TEST_CASE("Audio Editor: pitch edits are kept, refused or printed", "[audio-edit]") {
    Take t("pitch", saw(20 * kRate), 1.0, true, 8.0, 2.0);
    namespace tune = baccan::tune;
    tune::PitchEdit edit;
    edit.source_duration_s = 20.0;
    tune::EditNote note;
    note.id = 1;
    note.source_start_s = note.start_s = 8.5;
    note.source_end_s = note.end_s = 9.0;
    note.detected_midi = 60.0;
    edit.notes = {note};
    edit.next_note_id = 2;
    const auto seed = std::make_shared<const tune::PitchEdit>(edit);
    REQUIRE(t.bus.edit_pitch(t.track, t.clip, seed, "Pitch", [](tune::PitchEdit& e) {
        e.notes[0].offset_cents = 100.0F;
        return true;
    }));
    REQUIRE(t.model().pitch_edit != nullptr);
    REQUIRE_FALSE(t.model().pitch_edit->is_identity());

    for (const Op op : {Op::Cut, Op::Delete, Op::Reverse}) {
        CHECK(t.run(op, {100, 200}).find("pitch edits") != std::string::npos);
    }
    t.clipboard = saw(100);
    CHECK(t.run(Op::Paste, {100, 100}).find("pitch edits") != std::string::npos);

    // A level change keeps the notes, moved with the audio: the new file starts 5 s before the clip.
    core::AudioEditParams params;
    params.gain_db = -3.0;
    const auto job = t.job(Op::Gain, {}, params);
    auto prepared = job;
    REQUIRE(core::prepare_audio_edit(t.bus.model(), prepared).empty());
    const auto out = core::render_audio_edit(prepared);
    REQUIRE(out.error.empty());
    REQUIRE(core::commit_audio_edit(t.bus, prepared, out));
    REQUIRE(t.model().pitch_edit != nullptr);
    REQUIRE(t.model().pitch_edit->notes.size() == 1);
    const tune::EditNote moved = t.model().pitch_edit->notes[0];
    CHECK(moved.source_start_s == Approx(5.5));
    CHECK(moved.start_s == Approx(5.5));
    CHECK(moved.end_s == Approx(6.0));
    CHECK(moved.offset_cents == 100.0F);
    CHECK(t.model().pitch_edit->source_duration_s == Approx(12.0));

    // Trim and split keep them as they are.
    const auto kept = t.model().pitch_edit;
    REQUIRE(t.run(Op::Trim, {0, 40000}).empty());
    CHECK(t.model().pitch_edit == kept);

    // Printing them: the audio becomes what the renderer says, the notes go, in one step.
    t.baker = [](const core::ClipModel&, const std::shared_ptr<const core::AudioClipBuffer>& source,
                 const core::TempoMap&) {
        auto flipped = std::make_shared<core::AudioClipBuffer>(*source);
        for (float& v : flipped->samples_l) {
            v = -v;
        }
        return std::shared_ptr<const core::AudioClipBuffer>(flipped);
    };
    const auto steps = t.bus.undo_count();
    const float before = t.model().audio_buffer->samples_l[5 * kRate + 10];
    REQUIRE(t.run(Op::BakePitch).empty());
    CHECK(t.bus.undo_count() == steps + 1);
    CHECK(t.model().pitch_edit == nullptr);
    CHECK(t.model().audio_buffer->samples_l[5 * kRate + 10] == Approx(-before));
    REQUIRE(t.run(Op::Delete, {100, 200}).empty());
    REQUIRE(t.bus.undo());
    REQUIRE(t.bus.undo());
    CHECK(t.model().pitch_edit == kept);
}

TEST_CASE("Audio Editor: an edit computed for a clip that changed meanwhile is dropped", "[audio-edit]") {
    Take t("stale");
    core::AudioEditJob job = t.job(Op::Reverse, {0, 1000});
    REQUIRE(core::prepare_audio_edit(t.bus.model(), job).empty());
    const auto out = core::render_audio_edit(job);
    REQUIRE(out.error.empty());
    REQUIRE(fs::exists(out.path));
    REQUIRE(t.bus.move_resize_clip(t.track, t.clip, 8.0, 4.0));
    std::string error;
    CHECK_FALSE(core::commit_audio_edit(t.bus, job, out, &error));
    CHECK(error.find("changed") != std::string::npos);
    CHECK_FALSE(fs::exists(out.path));
    CHECK(t.model().audio_path == t.file.string());

    // A change that does not touch the audio (a name, the clip gain) does not stop the edit.
    job = t.job(Op::Reverse, {0, 1000});
    REQUIRE(core::prepare_audio_edit(t.bus.model(), job).empty());
    const auto again = core::render_audio_edit(job);
    REQUIRE(t.bus.rename_clip(t.track, t.clip, "renamed"));
    REQUIRE(t.bus.set_clip_audio_params(t.track, t.clip, -3.0F, 0.0, 0.0));
    CHECK(core::commit_audio_edit(t.bus, job, again));
    CHECK(t.model().name == "renamed");
    CHECK(t.model().gain_db == -3.0F);
}

TEST_CASE("Audio Editor: edits survive saving and reopening the project", "[audio-edit]") {
    Take t("reopen");
    core::AudioEditParams params;
    params.gain_db = -12.0;
    REQUIRE(t.run(Op::Gain, {1000, 2000}, params).empty());
    REQUIRE(t.run(Op::Delete, {0, 500}).empty());
    std::uint32_t right = 0;
    REQUIRE(t.run(Op::Split, {700, 700}, {}, 0, &right).empty());
    const auto left_audio = t.heard()->samples_l;
    const auto right_audio = t.heard(right)->samples_l;

    for (const char* name : {"song.baccan", "song.baccan.json"}) {
        const fs::path project = t.dir / name;
        std::string error;
        REQUIRE(core::save_project_file(t.bus.model(), project, &error));
        if (std::string(name) == "song.baccan") {
            fs::rename(t.edits, t.dir / "moved"); // the container carries the audio itself
        }
        auto loaded = core::load_project_file(project, &error);
        if (std::string(name) == "song.baccan") {
            fs::rename(t.dir / "moved", t.edits);
        }
        REQUIRE(loaded.has_value());
        const core::ClipModel* a = loaded->find_clip(t.track, t.clip);
        const core::ClipModel* b = loaded->find_clip(t.track, right);
        REQUIRE(a != nullptr);
        REQUIRE(b != nullptr);
        const auto ra = core::render_clip_sample(*a, loaded->transport);
        const auto rb = core::render_clip_sample(*b, loaded->transport);
        REQUIRE(ra != nullptr);
        REQUIRE(rb != nullptr);
        CHECK(ra->samples_l == left_audio);
        CHECK(rb->samples_l == right_audio);
    }
    CHECK(bytes_of(t.file) == t.original_bytes);
}

TEST_CASE("Audio Editor: waveform peaks, zero crossings and resampling", "[audio-edit]") {
    auto noise = std::make_shared<core::AudioClipBuffer>();
    noise->sample_rate = kRate;
    std::mt19937 random(7);
    std::uniform_real_distribution<float> value(-1.0F, 1.0F);
    for (std::size_t i = 0; i < 30000; ++i) {
        noise->samples_l.push_back(value(random));
        noise->samples_r.push_back(value(random));
    }
    const core::WaveformPeaks peaks(noise);
    CHECK_FALSE(peaks.dual_mono());
    CHECK(peaks.highest() > 0.9F);
    std::uniform_int_distribution<std::size_t> at(0, noise->frame_count() - 1);
    for (int k = 0; k < 500; ++k) {
        std::size_t a = at(random);
        std::size_t b = at(random);
        if (a > b) {
            std::swap(a, b);
        }
        ++b;
        const auto channel = k % 2;
        const auto& s = channel == 0 ? noise->samples_l : noise->samples_r;
        const auto [lo, hi] = std::minmax_element(s.begin() + static_cast<std::ptrdiff_t>(a),
                                                  s.begin() + static_cast<std::ptrdiff_t>(b));
        const auto got = peaks.range(channel, a, b);
        REQUIRE(got.first == *lo);
        REQUIRE(got.second == *hi);
    }
    CHECK(peaks.range(0, 1000000, 1000001).first == noise->samples_l.back()); // clamped

    const auto wave = sine(0.1, 0.5F, 100.0); // crosses zero every 240 samples
    CHECK(core::nearest_zero_crossing(*wave, 250, 480) == 241);
    CHECK(core::nearest_zero_crossing(*wave, 470, 480) == 481);
    CHECK(core::nearest_zero_crossing(*wave, 120, 20) == 120); // none that close
    CHECK(core::nearest_zero_crossing(*wave, 0, 480) == 0);

    const auto up = core::audio_resample(*sine(0.1, 0.5F, 100.0), 96000);
    CHECK(up.frame_count() == 9600);
    CHECK(up.samples_l[480] == Approx(0.5F * std::sin(2.0 * std::numbers::pi * 100.0 * 480.0 / 96000.0)).margin(1e-3));
}

// ---------------------------------------------------------------------------------------------
// Clips that follow the project tempo (D-022). The project is at 150 BPM, the takes at 120 or
// slower, so beats at the project tempo and beats of the source are never the same thing.
// ---------------------------------------------------------------------------------------------

namespace {

/// A 20 s take. Its source tempo is `tempo`; at 120 BPM one source beat is 24000 samples.
struct Followed : Take {
    Followed(const std::string& name, core::SourceTempo tempo, double offset_beats, double length_beats)
        : Take(name, saw(20 * kRate)) {
        REQUIRE(bus.set_transport_bpm(150.0));
        with_tempo(std::move(tempo), offset_beats, length_beats);
    }
    [[nodiscard]] core::ClipAudioRegion region(std::uint32_t id = 0) const {
        return core::clip_audio_region(model(id), bus.model().transport.tempo_map());
    }
    /// Source seconds the clip's source tempo gives to its beat `offset + beat`.
    [[nodiscard]] double second(double beat, std::uint32_t id = 0) const {
        const core::ClipModel& c = model(id);
        return c.source_tempo.map().seconds_at(c.source_offset_beats + beat);
    }
};

constexpr std::size_t kBeat = 24000; ///< one source beat at 120 BPM

} // namespace

TEST_CASE("Audio Editor: followed clips are trimmed and split in source beats", "[audio-edit][tempo-follow]") {
    // Source beats 16 to 20 of a 120 BPM take: seconds 8 to 10.
    Followed t("follow-cuts", {120.0, {}}, 16.0, 4.0);
    CHECK(t.region().first == 8 * kRate);
    CHECK(t.region().length() == 4 * kBeat);
    CHECK(t.region().rate == Approx(1.25)); // 150 over 120
    const auto tempo = t.bus.model().transport.tempo_map();
    CHECK(core::clip_beat_at_frame(t.model(), tempo, 8 * kRate + kBeat) == Approx(5.0));

    REQUIRE(t.run(Op::Trim, {kBeat, 2 * kBeat}).empty());
    CHECK(t.model().start_beat == Approx(5.0));
    CHECK(t.model().length_beats == Approx(1.0));
    CHECK(t.model().source_offset_beats == Approx(17.0));
    CHECK(t.model().follow_tempo);
    CHECK(t.window() == std::vector<float>(t.original->samples_l.begin() + 17 * kBeat,
                                           t.original->samples_l.begin() + 18 * kBeat));
    REQUIRE(t.bus.undo());
    CHECK(t.model().source_offset_beats == 16.0);

    std::uint32_t right = 0;
    REQUIRE(t.run(Op::Split, {36000, 36000}, {}, 0, &right).empty());
    CHECK(t.model().length_beats == Approx(1.5));
    CHECK(t.model(right).start_beat == Approx(5.5));
    CHECK(t.model(right).source_offset_beats == Approx(17.5));
    CHECK(t.region(right).first == 16 * kBeat + 36000);
    REQUIRE(t.bus.undo());

    std::uint32_t piece = 0;
    REQUIRE(t.run(Op::ToNewClip, {kBeat, 3 * kBeat}, {}, 0, &piece).empty());
    CHECK(t.clips() == 3);
    CHECK(t.model(piece).start_beat == Approx(5.0));
    CHECK(t.model(piece).length_beats == Approx(2.0));
    CHECK(t.model(piece).source_offset_beats == Approx(17.0));
    CHECK(t.region(piece).first == 17 * kBeat);
    CHECK(t.files() == 0);
}

TEST_CASE("Audio Editor: edits of a followed clip keep it on its source beats", "[audio-edit][tempo-follow]") {
    Followed t("follow-edit", {120.0, {}}, 16.0, 4.0);
    const auto at = [](std::size_t frame) { return left_at(8 * kRate + frame); };

    // A level change: the new file starts 5 s before the clip, which is ten source beats.
    core::AudioEditParams params;
    params.gain_db = -6.0;
    REQUIRE(t.run(Op::Gain, {}, params).empty());
    CHECK(t.model().follow_tempo);
    CHECK(t.model().playback_rate == 1.0);
    CHECK(t.model().start_beat == 4.0);
    CHECK(t.model().length_beats == 4.0);
    CHECK(t.model().source_offset_beats == Approx(10.0).epsilon(1e-12));
    CHECK(t.model().source_tempo == core::SourceTempo{120.0, {}});
    CHECK(t.region().first == 5 * kRate);
    const float g = std::pow(10.0F, -6.0F / 20.0F);
    CHECK(first_difference(t.window(), [&](std::size_t i) { return at(i) * g; }) == -1);
    REQUIRE(t.bus.undo());
    CHECK(t.model().source_offset_beats == 16.0);

    // Delete one source beat: the clip is one beat shorter, at any project tempo.
    REQUIRE(t.run(Op::Delete, {kBeat, 2 * kBeat}).empty());
    CHECK(t.model().length_beats == Approx(3.0).epsilon(1e-12));
    CHECK(t.region().length() == 3 * kBeat);
    CHECK(first_difference(t.window(), [&](std::size_t i) { return at(i < kBeat ? i : i + kBeat); }) == -1);

    // Cut the first beat, paste it back at the end of what is left.
    REQUIRE(t.run(Op::Cut, {0, kBeat}).empty());
    CHECK(t.model().length_beats == Approx(2.0).epsilon(1e-12));
    REQUIRE(t.run(Op::Paste, {2 * kBeat, 2 * kBeat}).empty());
    CHECK(t.model().length_beats == Approx(3.0).epsilon(1e-12));
    CHECK(first_difference(t.window(), [&](std::size_t i) {
              return at(i < 2 * kBeat ? i + 2 * kBeat : i - 2 * kBeat);
          }) == -1);
    // Paste over a selection longer than the clipboard.
    REQUIRE(t.run(Op::Paste, {0, 2 * kBeat}).empty());
    CHECK(t.model().length_beats == Approx(2.0).epsilon(1e-12));
    CHECK(first_difference(t.window(), [&](std::size_t i) { return at(i < kBeat ? i : i - kBeat); }) == -1);
    REQUIRE(t.bus.set_transport_bpm(90.0)); // the length is musical: unchanged by the project tempo
    CHECK(t.model().length_beats == Approx(2.0).epsilon(1e-12));
    CHECK(t.region().length() == 2 * kBeat);

    for (int i = 0; i < 5; ++i) {
        REQUIRE(t.bus.undo());
    }
    CHECK(t.model().audio_path == t.file.string());
    CHECK(t.model().source_offset_beats == 16.0);
    CHECK(t.model().length_beats == 4.0);
    CHECK(t.model().source_tempo == core::SourceTempo{120.0, {}});
    CHECK(bytes_of(t.file) == t.original_bytes);
}

TEST_CASE("Audio Editor: the source's tempo changes move with the audio", "[audio-edit][tempo-follow]") {
    // 120 BPM for 12 beats (6 s), then 60 BPM.
    const core::SourceTempo tempo{120.0, {{12.0, 60.0, false}}};

    SECTION("a new file that starts later counts from its own first sample") {
        Followed t("follow-crop", tempo, 16.0, 4.0); // seconds 10 to 14
        CHECK(t.region().first == 10 * kRate);
        core::AudioEditParams params;
        params.gain_db = -6.0;
        REQUIRE(t.run(Op::Gain, {}, params).empty());
        // 5 s were left out in front: ten beats at 120.
        CHECK(t.model().source_offset_beats == Approx(6.0).epsilon(1e-9));
        CHECK(t.model().length_beats == 4.0);
        CHECK(t.second(0.0) == Approx(5.0).margin(1e-6));
        CHECK(t.second(4.0) == Approx(9.0).margin(1e-6));
        CHECK(t.model().source_tempo.bpm == Approx(120.0));
        CHECK(t.second(-4.0) == Approx(1.0).margin(1e-6)); // the step stays at the same sample
        CHECK(t.second(-5.0) == Approx(0.5).margin(1e-6));
        CHECK(t.region().first == 5 * kRate);
        CHECK(t.region().length() == 4 * kRate);
    }
    SECTION("a new file that starts exactly on a tempo change") {
        Followed t("follow-on-change", tempo, 17.0, 2.0); // seconds 11 to 13; the file starts at 6
        core::AudioEditParams params;
        params.gain_db = -6.0;
        REQUIRE(t.run(Op::Gain, {}, params).empty());
        CHECK(t.model().source_tempo.bpm == Approx(60.0));
        CHECK(t.model().source_offset_beats == Approx(5.0).margin(1e-5));
        CHECK(t.second(0.0) == Approx(5.0).margin(1e-5));
        CHECK(t.second(2.0) == Approx(7.0).margin(1e-5));
    }
    SECTION("delete from the first sample of the clip's file") {
        Followed t("follow-from-zero", tempo, 0.0, 14.0); // seconds 0 to 8
        REQUIRE(t.run(Op::Delete, {0, 7 * kRate}).empty()); // past the change at second 6
        CHECK(t.model().source_tempo.bpm == Approx(60.0));
        CHECK(t.model().source_offset_beats == Approx(0.0).margin(1e-6));
        CHECK(t.model().length_beats == Approx(1.0).margin(1e-5));
        CHECK(t.second(1.0) == Approx(1.0).margin(1e-5));
    }
    SECTION("delete across a tempo change") {
        Followed t("follow-splice", tempo, 10.0, 6.0); // seconds 5 to 10
        // Seconds 5.5 to 6.5: one beat at 120 and half a beat at 60.
        REQUIRE(t.run(Op::Delete, {kRate / 2, 3 * kRate / 2}).empty());
        CHECK(t.model().length_beats == Approx(4.5).margin(1e-5));
        CHECK(t.second(0.0) == Approx(5.0).margin(1e-5));
        CHECK(t.second(1.0) == Approx(5.5).margin(1e-5));
        CHECK(t.second(2.0) == Approx(6.5).margin(1e-5)); // what followed is still at 60
        CHECK(t.second(4.5) == Approx(9.0).margin(1e-5));
        CHECK(t.region().length() == 4 * kRate);
    }
    SECTION("pasted audio takes the tempo of the place it goes into") {
        Followed t("follow-paste", tempo, 10.0, 6.0);
        t.clipboard = saw(kRate);
        REQUIRE(t.run(Op::Paste, {kRate / 2, kRate / 2}).empty()); // at second 5.5, 120 BPM
        CHECK(t.model().length_beats == Approx(8.0).margin(1e-5));
        CHECK(t.second(1.0) == Approx(5.5).margin(1e-5));
        CHECK(t.second(3.0) == Approx(6.5).margin(1e-5));  // the pasted second
        CHECK(t.second(4.0) == Approx(7.0).margin(1e-5));  // the old change, one second later
        CHECK(t.second(5.0) == Approx(8.0).margin(1e-5));  // 60 after it
        CHECK(t.second(8.0) == Approx(11.0).margin(1e-5));
        CHECK(t.region().length() == 6 * kRate);
    }
    SECTION("a ramp cut in the middle keeps its shape") {
        // Ramp from 120 at beat 8 down to 60 at beat 16 (seconds 4 to about 9.5).
        const core::SourceTempo ramp{120.0, {{8.0, 120.0, true}, {16.0, 60.0, false}}};
        Followed t("follow-ramp", ramp, 17.0, 3.0);
        const core::TempoMap before = ramp.map();
        const double first = static_cast<double>(t.region().first) / kRate;
        const double cropped = first - core::kAudioEditHandleSeconds;
        REQUIRE(cropped > 4.0);
        REQUIRE(cropped < 9.0);
        core::AudioEditParams params;
        params.gain_db = -6.0;
        REQUIRE(t.run(Op::Gain, {}, params).empty());
        for (const double beat : {-6.0, -4.0, -2.0, 0.0, 1.0, 3.0}) {
            CHECK(t.second(beat) == Approx(before.seconds_at(17.0 + beat) - cropped).margin(5e-5));
        }
        CHECK(t.model().length_beats == 3.0);
    }
    SECTION("delete inside a ramp") {
        const core::SourceTempo ramp{120.0, {{8.0, 120.0, true}, {16.0, 60.0, false}}};
        Followed t("follow-ramp-cut", ramp, 8.0, 10.0);
        const core::TempoMap before = ramp.map();
        const std::size_t from = t.region().first;
        REQUIRE(from == 4 * kRate);
        const std::size_t a = kRate;
        const std::size_t b = 2 * kRate; // seconds 5 to 6 of the take
        REQUIRE(t.run(Op::Delete, {a, b}).empty());
        const double removed = before.beat_at_seconds(6.0) - before.beat_at_seconds(5.0);
        CHECK(t.model().length_beats == Approx(10.0 - removed).margin(1e-4));
        // Before the cut and after it (one second earlier) every beat is where it was.
        CHECK(t.second(1.0) == Approx(before.seconds_at(9.0)).margin(5e-5));
        for (const double beat : {13.0, 15.0, 17.0, 18.0}) {
            CHECK(t.second(beat - removed - 8.0) == Approx(before.seconds_at(beat) - 1.0).margin(5e-4));
        }
    }
    SECTION("a clip that does not follow keeps its source tempo right too") {
        Take t("follow-off", saw(20 * kRate));
        REQUIRE(t.bus.set_transport_bpm(150.0));
        // Not following: the offset is a time in the file in beats at 150 (10 s), the length 4 s.
        t.with_tempo(tempo, 25.0, 10.0, false);
        core::AudioEditParams params;
        params.gain_db = -6.0;
        REQUIRE(t.run(Op::Gain, {}, params).empty());
        CHECK_FALSE(t.model().follow_tempo);
        CHECK(t.model().source_offset_beats == Approx(12.5));
        CHECK(t.model().length_beats == 10.0);
        CHECK(t.model().source_tempo.map().seconds_at(2.0) == Approx(1.0).margin(1e-6));
        CHECK(t.model().source_tempo.map().seconds_at(4.0) == Approx(3.0).margin(1e-6));
    }
}

TEST_CASE("Audio Editor: a followed clip with pitch edits keeps both", "[audio-edit][tempo-follow][tune]") {
    Followed t("follow-pitch", {120.0, {}}, 16.0, 4.0);
    namespace tune = baccan::tune;
    tune::PitchEdit edit;
    edit.source_duration_s = 20.0;
    tune::EditNote note;
    note.id = 1;
    note.source_start_s = note.start_s = 8.5;
    note.source_end_s = note.end_s = 9.0;
    note.detected_midi = 60.0;
    edit.notes = {note};
    edit.next_note_id = 2;
    REQUIRE(t.bus.edit_pitch(t.track, t.clip, std::make_shared<const tune::PitchEdit>(edit), "Pitch",
                             [](tune::PitchEdit& e) {
                                 e.notes[0].offset_cents = 100.0F;
                                 return true;
                             }));
    core::AudioEditParams params;
    params.gain_db = -3.0;
    const auto job = t.job(Op::Gain, {}, params);
    auto prepared = job;
    REQUIRE(core::prepare_audio_edit(t.bus.model(), prepared).empty());
    const auto out = core::render_audio_edit(prepared);
    REQUIRE(out.error.empty());
    REQUIRE(core::commit_audio_edit(t.bus, prepared, out));
    REQUIRE(t.model().pitch_edit != nullptr);
    CHECK(t.model().pitch_edit->notes[0].source_start_s == Approx(5.5)); // 3 s cut off the front
    CHECK(t.model().source_offset_beats == Approx(10.0));
    CHECK(t.model().follow_tempo);
    CHECK(t.run(Op::Reverse, {100, 200}).find("pitch edits") != std::string::npos);
}

TEST_CASE("Audio Editor: a change of tempo settings during an edit drops it", "[audio-edit][tempo-follow]") {
    Take t("follow-changed", saw(20 * kRate));
    REQUIRE(t.bus.set_transport_bpm(150.0));
    t.with_tempo({100.0, {}}, 0.0, 10.0, false);
    core::AudioEditParams params;
    params.gain_db = -3.0;
    auto job = t.job(Op::Gain, {}, params);
    REQUIRE(core::prepare_audio_edit(t.bus.model(), job).empty());
    const auto out = core::render_audio_edit(job);
    REQUIRE(out.error.empty());
    // Only the stated tempo of the source changes: offset, length and audio stay.
    core::ClipTempoChange change;
    change.source_bpm = 90.0;
    REQUIRE(t.bus.set_clips_tempo({{t.track, t.clip}}, change) == 1);
    const auto revision = t.bus.revision();
    std::string error;
    CHECK_FALSE(core::commit_audio_edit(t.bus, job, out, &error));
    CHECK(error.find("changed") != std::string::npos);
    CHECK(t.bus.revision() == revision);
    CHECK(t.model().source_tempo.bpm == 90.0);
    CHECK(t.files() == 0);
}

TEST_CASE("Audio Editor: edits of followed clips survive saving and reopening", "[audio-edit][tempo-follow]") {
    Followed t("follow-reopen", {120.0, {{12.0, 60.0, false}}}, 10.0, 6.0);
    core::AudioEditParams params;
    params.gain_db = -12.0;
    REQUIRE(t.run(Op::Delete, {kRate / 2, 3 * kRate / 2}).empty());
    REQUIRE(t.run(Op::Gain, {1000, 2000}, params).empty());
    std::uint32_t right = 0;
    REQUIRE(t.run(Op::Split, {2 * kRate, 2 * kRate}, {}, 0, &right).empty());
    const core::ClipModel a_before = t.model();
    const core::ClipModel b_before = t.model(right);
    const auto left_audio = t.window();
    const auto right_audio = t.window(right);
    // Seconds 5 to 10 of the take without 5.5 to 6.5, samples 1000 to 2000 turned down.
    auto both = left_audio;
    both.insert(both.end(), right_audio.begin(), right_audio.end());
    REQUIRE(both.size() == 4 * kRate);
    const float g = std::pow(10.0F, -12.0F / 20.0F);
    CHECK(first_difference(both, [g](std::size_t i) {
              const float x = left_at(5 * kRate + (i < kRate / 2 ? i : i + kRate));
              return i >= 1000 && i < 2000 ? x * g : x;
          }) == -1);

    for (const char* name : {"song.baccan", "song.baccan.json"}) {
        const fs::path project = t.dir / name;
        std::string error;
        REQUIRE(core::save_project_file(t.bus.model(), project, &error));
        if (std::string(name) == "song.baccan") {
            fs::rename(t.edits, t.dir / "moved");
        }
        auto loaded = core::load_project_file(project, &error);
        if (std::string(name) == "song.baccan") {
            fs::rename(t.dir / "moved", t.edits);
        }
        REQUIRE(loaded.has_value());
        for (const auto& [id, want, audio] :
             {std::tuple{t.clip, &a_before, &left_audio}, std::tuple{right, &b_before, &right_audio}}) {
            const core::ClipModel* c = loaded->find_clip(t.track, id);
            REQUIRE(c != nullptr);
            CHECK(c->follow_tempo);
            CHECK(c->source_offset_beats == Approx(want->source_offset_beats));
            CHECK(c->length_beats == Approx(want->length_beats));
            CHECK(c->source_tempo == want->source_tempo);
            const auto region = core::clip_audio_region(*c, loaded->transport.tempo_map());
            REQUIRE(region.length() == audio->size());
            const auto begin = c->audio_buffer->samples_l.begin() + static_cast<long>(region.first);
            CHECK(std::vector<float>(begin, begin + static_cast<long>(region.length())) == *audio);
        }
    }
}

TEST_CASE("Audio Editor: a stretched clip is edited from the audio it holds", "[audio-edit][tempo-follow]") {
    Take t("stretch-held", saw(4 * kRate), 2.0, true);
    // Without the audio in memory the file is read; without both there is nothing.
    core::ClipModel bare = t.model();
    bare.unstretched_audio.reset();
    const auto read = core::clip_source_audio(bare);
    REQUIRE(read != nullptr);
    CHECK(read->frame_count() == 4 * kRate);
    bare.audio_path = (t.dir / "gone.wav").string();
    CHECK(core::clip_source_audio(bare) == nullptr);
    fs::remove(t.file); // the file went away after the clip was loaded
    core::AudioEditParams params;
    params.gain_db = -6.0;
    REQUIRE(t.run(Op::Gain, {}, params).empty());
    const auto file = core::load_audio_file(t.model().audio_path);
    REQUIRE(file != nullptr);
    CHECK(file->frame_count() == 4 * kRate);
    CHECK(file->samples_l[777] == Approx(left_at(777) * std::pow(10.0F, -0.3F)).margin(1e-5));
}
