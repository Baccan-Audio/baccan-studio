#include "ai/mcp_listen.hpp"

#include "ai/mcp_refusals.hpp"
#include "audio/track_render.hpp"
#include "audio/visualizer_export.hpp"
#include "core/audio_codecs.hpp"
#include "core/audio_edit.hpp"
#include "core/clip_channels.hpp"
#include "core/job_registry.hpp"
#include "core/loudness.hpp"
#include "core/sampler_zones.hpp"
#include "core/video_encoder.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <complex>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <numbers>
#include <optional>
#include <vector>

namespace baccan::ai {
namespace {

using nlohmann::json;

constexpr double kMaxBeat = 1e7;
constexpr double kMaxRenderSeconds = 1800.0;
constexpr std::uint32_t kAnalysisRate = 48000;
constexpr std::size_t kMaxBins = 4096;

ListenReply fail(std::string why) {
    return {json{{"ok", false}, {"error", std::move(why)}}, true};
}

/// A number of `args`, absent or within limits; false (with `why`) when it is neither.
bool number(const json& args, const char* key, double low, double high, std::optional<double>& out,
            std::string& why) {
    const auto it = args.find(key);
    if (it == args.end()) {
        return true;
    }
    if (!it->is_number() || !std::isfinite(it->get<double>()) || it->get<double>() < low || it->get<double>() > high) {
        why = std::string(key) + " must be a number from " + json(low).dump() + " to " + json(high).dump();
        return false;
    }
    out = it->get<double>();
    return true;
}

json db(double value) {
    return value <= -143.0 ? json(nullptr) : json(std::round(value * 100.0) / 100.0);
}

/// In place radix-2 FFT; the size is a power of two.
void fft(std::vector<std::complex<double>>& x) {
    const std::size_t n = x.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1U;
        for (; (j & bit) != 0U; bit >>= 1U) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(x[i], x[j]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1U) {
        const std::complex<double> step =
            std::polar(1.0, -2.0 * std::numbers::pi / static_cast<double>(len));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<double> w{1.0, 0.0};
            for (std::size_t k = 0; k < len / 2; ++k) {
                const std::complex<double> a = x[i + k];
                const std::complex<double> b = x[i + k + len / 2] * w;
                x[i + k] = a + b;
                x[i + k + len / 2] = a - b;
                w *= step;
            }
        }
    }
}

/// Third-octave levels (dB, a full-scale sine reads about -3) averaged over the whole signal.
json spectrum(const core::AudioClipBuffer& audio) {
    constexpr std::size_t kSize = 8192;
    std::vector<double> power(kSize / 2, 0.0);
    std::vector<std::complex<double>> block(kSize);
    std::size_t blocks = 0;
    double window_power = 0.0;
    for (std::size_t i = 0; i < kSize; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / kSize);
        window_power += w * w;
    }
    const std::size_t frames = audio.frame_count();
    for (std::size_t from = 0; from < frames; from += kSize / 2) {
        for (std::size_t i = 0; i < kSize; ++i) {
            const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / kSize);
            const std::size_t at = from + i;
            const double mono = at < frames ? 0.5 * (audio.samples_l[at] + audio.samples_r[at]) : 0.0;
            block[i] = {mono * w, 0.0};
        }
        fft(block);
        for (std::size_t k = 1; k < kSize / 2; ++k) {
            power[k] += std::norm(block[k]);
        }
        ++blocks;
    }
    json bands = json::array();
    const double rate = std::max<std::uint32_t>(1U, audio.sample_rate);
    for (int step = -16; step <= 13; ++step) { // 25 Hz to 20 kHz
        const double centre = 1000.0 * std::pow(2.0, step / 3.0);
        const double low = centre * std::pow(2.0, -1.0 / 6.0);
        const double high = centre * std::pow(2.0, 1.0 / 6.0);
        double sum = 0.0;
        for (std::size_t k = 1; k < kSize / 2; ++k) {
            const double hz = static_cast<double>(k) * rate / kSize;
            if (hz >= low && hz < high) {
                sum += power[k];
            }
        }
        const double mean = blocks > 0 ? 2.0 * sum / (static_cast<double>(blocks) * window_power * kSize) : 0.0;
        bands.push_back({{"hz", std::round(centre)}, {"db", db(mean > 1e-15 ? 10.0 * std::log10(mean) : -144.0)}});
    }
    return bands;
}

/// The beats an analysis or a mixdown covers.
struct Range {
    double start = 0.0;
    double end = 0.0;
};

std::optional<Range> render_range(const json& args, const core::ProjectModel& project, double tail,
                                  std::string& why) {
    std::optional<double> start;
    std::optional<double> end;
    if (!number(args, "start_beat", 0.0, kMaxBeat, start, why) || !number(args, "end_beat", 0.0, kMaxBeat, end, why)) {
        return std::nullopt;
    }
    const auto named = args.find("range");
    const std::string range = named != args.end() && named->is_string() ? named->get<std::string>() : "project";
    if (range != "project" && range != "loop") {
        why = "range must be project or loop";
        return std::nullopt;
    }
    Range out;
    if (range == "loop") {
        if (!project.transport.loop_enabled) {
            why = "there is no loop region: set it with transport_set_loop";
            return std::nullopt;
        }
        out = {project.transport.loop_start_beats, project.transport.loop_end_beats};
    } else {
        double last = 0.0;
        for (const core::TrackModel& t : project.tracks) {
            for (const core::ClipModel& c : t.clips) {
                last = std::max(last, c.start_beat + c.length_beats);
            }
        }
        out = {0.0, last + tail};
    }
    out.start = start.value_or(out.start);
    out.end = end.value_or(out.end);
    const core::TempoMap tempo = project.transport.tempo_map();
    if (!(out.end > out.start) || (out.end <= tail && !end.has_value() && range == "project")) {
        why = "there is nothing to render: add clips, or give start_beat and end_beat";
        return std::nullopt;
    }
    if (tempo.seconds_at(out.end) - tempo.seconds_at(out.start) > kMaxRenderSeconds) {
        why = "the range is longer than 30 minutes";
        return std::nullopt;
    }
    return out;
}

/// The project as it sounds now: the model with the live state of its plugins (UI thread).
core::ProjectModel snapshot_of(ListenContext& ctx) {
    core::ProjectModel snapshot = ctx.bus.model();
    ctx.engine.graph().capture_plugin_states(snapshot);
    return snapshot;
}

/// The signal of a track (0: the Master) over a range, rendered offline.
std::shared_ptr<core::AudioClipBuffer> render(const core::ProjectModel& snapshot, std::uint32_t track_id, Range range,
                                              std::uint32_t rate) {
    auto captured = audio::capture_tracks(snapshot, {track_id}, audio::TapPoint::PostFader, range.start, range.end, rate);
    return captured.size() == 1 ? captured.front().buffer : nullptr;
}

/// Runs a render where it does not hold the UI thread when it can (docs/ACTIVITY.md): on a worker
/// when the project has only Baccan's own devices, else on the UI thread once the window shows the
/// job. The reply then comes later. Without runners (stdio, tests) it runs at once.
ListenReply run_render(ListenContext& ctx, const char* kind, std::string label, std::string detail,
                       std::function<ListenReply(const core::ProjectModel&)> work) {
    const bool off_ui = audio::renders_off_main_thread(ctx.bus.model());
    const BackgroundRunner& runner = off_ui ? ctx.background : ctx.after_frame;
    if (runner && ctx.defer) {
        if (ToolFinisher finish = ctx.defer()) {
            auto job = std::make_shared<core::JobRegistry::Job>(
                core::JobRegistry::global().start(kind, std::move(label), std::move(detail)));
            job->set_on_ui_thread(!off_ui);
            // Baccan's own devices: the project is taken now and rendered on a worker. Third-party
            // plugins: their state is read and the render runs on the UI thread, after the window
            // has shown the job.
            std::shared_ptr<const core::ProjectModel> now;
            if (off_ui) {
                now = std::make_shared<const core::ProjectModel>(snapshot_of(ctx));
            }
            runner([finish, job, now, work = std::move(work), &bus = ctx.bus, &engine = ctx.engine]() {
                core::ProjectModel later;
                if (now == nullptr) {
                    later = bus.model();
                    engine.graph().capture_plugin_states(later);
                }
                const ListenReply reply = work(now != nullptr ? *now : later);
                if (reply.is_error) {
                    job->fail(reply.content.value("error", std::string("failed")));
                } else {
                    job->finish();
                }
                finish(reply.content, reply.is_error);
            });
            return {json::object(), false, true};
        }
    }
    return work(snapshot_of(ctx));
}

ListenReply measure(const core::ProjectModel& project, std::uint32_t id, Range range);
ListenReply write_mix(const core::ProjectModel& project, const std::filesystem::path& file,
                      core::AudioExportFormat format, Range range, std::uint32_t sample_rate, int lossy_kbps);

ListenReply analyze(const json& args, ListenContext& ctx) {
    const auto track = args.find("track_id");
    std::uint32_t id = 0;
    if (track != args.end()) {
        if (!track->is_number_unsigned()) {
            return fail("track_id must be a track id, or 0 for the Master");
        }
        id = track->get<std::uint32_t>();
    }
    if (id != 0 && ctx.bus.model().find_track(id) == nullptr) {
        return fail(explain_refusal("audio_analyze", args, ctx.bus));
    }
    std::string why;
    const auto range = render_range(args, ctx.bus.model(), 2.0, why);
    if (!range) {
        return fail(why);
    }
    const core::TrackModel* named = ctx.bus.model().find_track(id);
    return run_render(ctx, "audio_analyze", "Measuring the audio",
                      named != nullptr ? named->name : std::string("Master"),
                      [id, range = *range](const core::ProjectModel& project) { return measure(project, id, range); });
}

/// audio_analyze, once its arguments are checked: renders and measures (any thread).
ListenReply measure(const core::ProjectModel& project, std::uint32_t id, Range range_value) {
    const Range* range = &range_value;
    const auto audio = render(project, id, *range, kAnalysisRate);
    if (audio == nullptr || audio->frame_count() == 0) {
        return fail("the range could not be rendered");
    }
    const core::AudioStats stats = core::measure_audio(*audio, {0, audio->frame_count()});
    double ll = 0.0;
    double rr = 0.0;
    double lr = 0.0;
    std::size_t overs = 0;
    for (std::size_t i = 0; i < audio->frame_count(); ++i) {
        const double l = audio->samples_l[i];
        const double r = audio->samples_r[i];
        ll += l * l;
        rr += r * r;
        lr += l * r;
        overs += (std::fabs(l) >= 1.0 ? 1U : 0U) + (std::fabs(r) >= 1.0 ? 1U : 0U);
    }
    json out{{"ok", true},
             {"track_id", id},
             {"start_beat", range->start},
             {"end_beat", range->end},
             {"seconds", static_cast<double>(audio->frame_count()) / audio->sample_rate},
             {"silent", stats.peak_db <= -90.0},
             {"peak_dbfs", db(stats.peak_db)},
             {"true_peak_dbtp", db(stats.true_peak_db)},
             {"rms_db", db(stats.rms_db)},
             {"loudness_lufs", stats.lufs.has_value() ? json(std::round(*stats.lufs * 100.0) / 100.0) : json(nullptr)},
             {"dc_offset", stats.dc_offset},
             {"overs", overs},
             {"stereo_correlation", ll > 0.0 && rr > 0.0 ? json(lr / std::sqrt(ll * rr)) : json(nullptr)},
             {"spectrum", spectrum(*audio)}};
    return {std::move(out), false};
}

ListenReply export_mix(const json& args, ListenContext& ctx) {
    const auto path = args.find("path");
    if (path == args.end() || !path->is_string() || path->get<std::string>().empty()) {
        return fail("path is required: the file to write (.wav .flac .ogg .opus .mp3 .m4a)");
    }
    std::error_code ec;
    const std::filesystem::path file{path->get<std::string>()};
    if (!file.is_absolute()) {
        return fail("path must be absolute: " + file.string() + " would be read from the application's own folder");
    }
    auto format = core::audio_export_format_for_path(file);
    if (const auto named = args.find("format"); named != args.end()) {
        const std::string name = named->is_string() ? named->get<std::string>() : std::string{};
        if (name == "wav16") {
            format = core::AudioExportFormat::Wav16;
        } else if (name == "wav24") {
            format = core::AudioExportFormat::Wav24;
        } else if (name == "float32") {
            format = core::AudioExportFormat::WavFloat32;
        } else {
            return fail("format (for .wav files) is wav16, wav24 or float32; other formats follow the extension");
        }
    }
    if (!format.has_value() || !core::audio_export_available(*format)) {
        return fail("the file must end in .wav .flac .ogg .opus .mp3 or .m4a, in a format this build can write");
    }
    std::optional<double> rate;
    std::optional<double> tail;
    std::optional<double> kbps;
    std::string why;
    if (!number(args, "sample_rate", 8000.0, 192000.0, rate, why) ||
        !number(args, "tail_beats", 0.0, 256.0, tail, why) || !number(args, "kbps", 32.0, 512.0, kbps, why)) {
        return fail(why);
    }
    const auto range = render_range(args, ctx.bus.model(), tail.value_or(2.0), why);
    if (!range) {
        return fail(why);
    }
    if (!std::filesystem::is_directory(file.parent_path(), ec)) {
        return fail("the folder " + file.parent_path().string() + " does not exist");
    }
    constexpr std::array<std::uint32_t, 8> kRates{22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000};
    const auto sample_rate = static_cast<std::uint32_t>(rate.value_or(48000.0));
    if (std::ranges::find(kRates, sample_rate) == kRates.end()) {
        return fail("sample_rate is 22050, 32000, 44100, 48000, 88200, 96000, 176400 or 192000 Hz");
    }
    const int lossy_kbps = static_cast<int>(kbps.value_or(0.0));
    return run_render(ctx, "export_mix", "Exporting the mix", file.filename().string(),
                      [file, format = *format, range = *range, sample_rate, lossy_kbps](const core::ProjectModel& project) {
                          return write_mix(project, file, format, range, sample_rate, lossy_kbps);
                      });
}

/// export_mix, once its arguments are checked: renders and writes the file (any thread).
ListenReply write_mix(const core::ProjectModel& project, const std::filesystem::path& file,
                      core::AudioExportFormat format, Range range, std::uint32_t sample_rate, int lossy_kbps) {
    const auto audio = render(project, 0, range, sample_rate);
    if (audio == nullptr || audio->frame_count() == 0) {
        return fail("the mix could not be rendered");
    }
    if (!core::write_audio_file(file, audio->samples_l.data(), audio->samples_r.data(), audio->frame_count(),
                                audio->sample_rate, format, lossy_kbps)) {
        return fail("the file could not be written: " + file.string());
    }
    const core::AudioStats stats = core::measure_audio(*audio, {0, audio->frame_count()});
    return {json{{"ok", true},
                 {"path", file.string()},
                 {"seconds", static_cast<double>(audio->frame_count()) / audio->sample_rate},
                 {"sample_rate", audio->sample_rate},
                 {"peak_dbfs", db(stats.peak_db)},
                 {"loudness_lufs", stats.lufs.has_value() ? json(*stats.lufs) : json(nullptr)},
                 {"silent", stats.peak_db <= -90.0}},
            false};
}

/// export_video: the song with the Baccan Visualizer's picture, as an MP4 (File > Export Video).
ListenReply export_video(const json& args, ListenContext& ctx) {
    const auto path = args.find("path");
    if (path == args.end() || !path->is_string() || path->get<std::string>().empty()) {
        return fail("path is required: the .mp4 file to write");
    }
    const std::filesystem::path file{path->get<std::string>()};
    if (!file.is_absolute()) {
        return fail("path must be absolute: " + file.string() + " would be read from the application's own folder");
    }
    std::string ext = file.extension().string();
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext != ".mp4") {
        return fail("the file must end in .mp4");
    }
    if (!core::video_export_available()) {
        return fail("this build cannot write videos: it needs FFmpeg with an H.264 or MPEG-4 encoder and AAC");
    }
    std::optional<double> width;
    std::optional<double> height;
    std::optional<double> fps;
    std::optional<double> tail;
    std::optional<double> kbps;
    std::optional<double> instance;
    std::string why;
    if (!number(args, "width", 160.0, 3840.0, width, why) || !number(args, "height", 90.0, 2160.0, height, why) ||
        !number(args, "fps", 10.0, 60.0, fps, why) || !number(args, "tail_beats", 0.0, 256.0, tail, why) ||
        !number(args, "audio_kbps", 64.0, 512.0, kbps, why) || !number(args, "instance_id", 1.0, 4294967295.0, instance, why)) {
        return fail(why);
    }
    audio::VideoExportOptions options;
    options.width = static_cast<int>(width.value_or(1920.0));
    options.height = static_cast<int>(height.value_or(1080.0));
    options.fps = static_cast<int>(fps.value_or(30.0));
    options.audio_kbps = static_cast<int>(kbps.value_or(192.0));
    if (options.width % 2 != 0 || options.height % 2 != 0) {
        return fail("width and height must be even numbers (H.264 needs them)");
    }
    if (instance.has_value()) {
        options.instance_id = static_cast<std::uint32_t>(*instance);
        bool is_visualizer = false;
        const auto check = [&](const std::optional<core::DeviceInstanceModel>& slot) {
            is_visualizer = is_visualizer || (slot.has_value() && slot->instance_id == options.instance_id &&
                                              slot->plugin_id == "baccan.visualizer");
        };
        std::ranges::for_each(ctx.bus.model().master.inserts, check);
        for (const core::TrackModel& t : ctx.bus.model().tracks) {
            std::ranges::for_each(t.inserts, check);
        }
        if (!is_visualizer) {
            return fail("instance_id " + std::to_string(options.instance_id) +
                        " is not a Baccan Visualizer (plugin_load plugin_id baccan.visualizer adds one)");
        }
    }
    const auto range = render_range(args, ctx.bus.model(), tail.value_or(2.0), why);
    if (!range) {
        return fail(why);
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(file.parent_path(), ec)) {
        return fail("the folder " + file.parent_path().string() + " does not exist");
    }
    options.start_beat = range->start;
    options.end_beat = range->end;
    return run_render(ctx, "export_video", "Exporting video", file.filename().string(),
                      [file, options](const core::ProjectModel& project) -> ListenReply {
                          const audio::VideoExportResult r = audio::export_visualizer_video(project, file, options);
                          if (!r.ok) {
                              return fail("the video could not be written: " + r.error);
                          }
                          return {json{{"ok", true},
                                       {"path", file.string()},
                                       {"seconds", r.seconds},
                                       {"frames", r.frames},
                                       {"width", options.width},
                                       {"height", options.height},
                                       {"fps", options.fps},
                                       {"encoder", r.encoder},
                                       {"look", r.used_visualizer ? "the project's Baccan Visualizer"
                                                                  : "the default look (no Baccan Visualizer in the project)"},
                                       {"picture_follows_track_id", r.track_id}},
                                  false};
                      });
}

/// The audio of a clip or a sampler zone.
ListenReply waveform(const json& args, ListenContext& ctx) {
    const auto track = args.find("track_id");
    const bool has_clip = args.contains("clip_id");
    const bool has_zone = args.contains("zone_id");
    if (track == args.end() || !track->is_number_unsigned() || has_clip == has_zone ||
        !args.at(has_clip ? "clip_id" : "zone_id").is_number_unsigned()) {
        return fail("give track_id and either clip_id (an audio clip) or zone_id (a sampler or player zone)");
    }
    const auto track_id = track->get<std::uint32_t>();
    std::shared_ptr<const core::AudioClipBuffer> audio;
    // The frames of `audio` that positions 0.. count: a clip's positions are those of audio_clip_info and
    // audio_clip_edit (0 is the first sample it plays), a zone's are those of its file.
    std::size_t first = 0;
    std::optional<std::size_t> played;
    if (has_clip) {
        const core::ClipModel* clip = ctx.bus.model().find_clip(track_id, args["clip_id"].get<std::uint32_t>());
        if (clip == nullptr) {
            return fail(explain_refusal("audio_waveform", args, ctx.bus));
        }
        if (clip->kind == core::ClipKind::Audio && clip->audio_buffer != nullptr) {
            audio = core::clip_source_audio(*clip, ctx.bus.model().source_dir);
        }
        if (audio != nullptr) {
            const core::ClipAudioRegion region = core::clip_audio_region(
                *clip, ctx.bus.model().transport.tempo_map(), audio->frame_count());
            first = region.first;
            played = region.length();
        }
    } else {
        const core::TrackModel* owner = ctx.bus.model().find_track(track_id);
        const core::SampleSlotModel* zone =
            owner != nullptr && owner->instrument.has_value()
                ? owner->instrument->find_sample(args["zone_id"].get<std::uint32_t>())
                : nullptr;
        if (zone == nullptr) {
            return fail("that track's instrument has no zone with that id (baccan://sampler/zones lists them)");
        }
        audio = zone->buffer;
    }
    if (audio == nullptr || audio->frame_count() == 0) {
        return fail("it has no audio (a missing file, or not an audio clip)");
    }
    const std::size_t length = played.value_or(audio->frame_count());
    if (length == 0) {
        return fail("the clip plays none of its audio");
    }
    std::optional<double> start;
    std::optional<double> end;
    std::optional<double> bins;
    std::optional<double> near;
    std::string why;
    const auto top = static_cast<double>(length);
    if (!number(args, "start", 0.0, top, start, why) || !number(args, "end", 0.0, top, end, why) ||
        !number(args, "bins", 1.0, static_cast<double>(kMaxBins), bins, why) ||
        !number(args, "zero_crossing_near", 0.0, top, near, why)) {
        return fail(why);
    }
    const auto from = static_cast<std::size_t>(start.value_or(0.0));
    const auto to = static_cast<std::size_t>(end.value_or(top));
    if (to <= from) {
        return fail("end must be after start");
    }
    const std::size_t count = std::min(static_cast<std::size_t>(bins.value_or(200.0)), to - from);
    const auto mono = [&audio, first](std::size_t i) {
        return 0.5F * (audio->samples_l[first + i] + audio->samples_r[first + i]);
    };
    json peaks = json::array();
    for (std::size_t b = 0; b < count; ++b) {
        const std::size_t a = from + (to - from) * b / count;
        const std::size_t z = std::max(a + 1, from + (to - from) * (b + 1) / count);
        float low = mono(a);
        float high = low;
        for (std::size_t i = a + 1; i < z; ++i) {
            low = std::min(low, mono(i));
            high = std::max(high, mono(i));
        }
        peaks.push_back(json::array({std::round(low * 1e4F) / 1e4F, std::round(high * 1e4F) / 1e4F}));
    }
    json out{{"ok", true},
             {"sample_rate", audio->sample_rate},
             {"length_frames", length},
             {"start", from},
             {"end", to},
             {"peaks", std::move(peaks)},
             {"peaks_are", "[lowest, highest] sample of the mono mix in each of the equal parts"},
             {"positions", has_clip ? "samples of the clip's audio at its own speed; 0 is the first one the clip plays"
                                    : "samples of the zone's file; 0 is the first sample of the file"}};
    if (near.has_value()) {
        // The closest frame whose sign differs from the one before it: a click-free cut or loop point.
        const auto wanted = static_cast<std::size_t>(*near);
        const auto crosses = [&](std::size_t i) {
            return i > 0 && i < length && (mono(i - 1) < 0.0F) != (mono(i) < 0.0F);
        };
        json found = nullptr;
        for (std::size_t d = 0; d < length; ++d) {
            if (wanted >= d && crosses(wanted - d)) {
                found = wanted - d;
                break;
            }
            if (crosses(wanted + d)) {
                found = wanted + d;
                break;
            }
        }
        out["zero_crossing"] = std::move(found);
    }
    return {std::move(out), false};
}

} // namespace

void append_listen_tools(json& tools) {
    const json integer{{"type", "integer"}};
    const json number_type{{"type", "number"}};
    const json text{{"type", "string"}};
    const json range{{"type", "string"}, {"enum", json::array({"project", "loop"})}};
    const auto tool = [&](const char* name, const char* description, json properties, json required) {
        tools.push_back(json{
            {"name", name},
            {"description", description},
            {"inputSchema",
             {{"type", "object"}, {"required", std::move(required)}, {"properties", std::move(properties)}}},
        });
    };
    tool("audio_analyze",
         "Renders a track (omitted or 0: the Master mix) offline and measures it: peak and true peak, RMS, integrated "
         "loudness, overs, DC offset, stereo correlation and a third-octave spectrum; what Baccan Meter, Spectrum and "
         "Vectorscope show. Mute and solo apply to the Master. range project (default, with a 2 beat tail) or loop; "
         "start_beat / end_beat narrow it. Changes nothing and plays no sound.",
         {{"track_id", integer}, {"range", range}, {"start_beat", number_type}, {"end_beat", number_type}},
         json::array());
    tool("export_mix",
         "Writes the Master mix to an audio file (File > Export Audio): an absolute path with extension .wav .flac "
         ".ogg .opus .mp3 .m4a; format wav16 | wav24 | float32 for WAV; range project (default) or loop, or "
         "start_beat / end_beat; tail_beats after the last clip (default 2); sample_rate 22050 to 192000, one of the "
         "standard ones (default 48000); kbps for lossy formats. Mute and solo apply. The reply comes when the file "
         "is written. export_stems writes one file per track instead.",
         {{"path", text}, {"format", text}, {"range", range}, {"start_beat", number_type}, {"end_beat", number_type},
          {"tail_beats", number_type}, {"sample_rate", integer}, {"kbps", integer}},
         json::array({"path"}));
    tool("export_video",
         "Writes the song as an MP4 video (File > Export Video): H.264 picture of the Baccan Visualizer (its style, "
         "palette and settings; the first one on the Master, else on a track, or instance_id) following the signal "
         "where it is inserted, with the Master mix as AAC sound. Without a Baccan Visualizer in the project the "
         "default look follows the Master. path: absolute, ending in .mp4; width / height even (default 1920 x "
         "1080); fps 10 to 60 (default 30); range project (default) or loop, or start_beat / end_beat; tail_beats "
         "(default 2); audio_kbps (default 192). The reply comes when the file is written.",
         {{"path", text}, {"width", integer}, {"height", integer}, {"fps", integer}, {"range", range},
          {"start_beat", number_type}, {"end_beat", number_type}, {"tail_beats", number_type},
          {"audio_kbps", integer}, {"instance_id", integer}},
         json::array({"path"}));
    tool("audio_waveform",
         "The waveform of an audio clip (clip_id) or a sampler / player zone (zone_id): bins (default 200) pairs of "
         "lowest and highest sample between start and end (omitted: all of it). Positions are the ones the other "
         "tools use: for a clip, samples at its own speed counted from the first one it plays (as audio_clip_info "
         "and audio_clip_edit); for a zone, samples of its file (as sampler_set_zone). zero_crossing_near returns "
         "the closest zero crossing to that position, to set loop points and cuts without clicks.",
         {{"track_id", integer}, {"clip_id", integer}, {"zone_id", integer}, {"start", integer}, {"end", integer},
          {"bins", integer}, {"zero_crossing_near", integer}},
         json::array({"track_id"}));
}

bool is_listen_tool(std::string_view name) noexcept {
    return name == "audio_analyze" || name == "export_mix" || name == "export_video" || name == "audio_waveform";
}

ListenReply call_listen_tool(const std::string& name, const json& arguments, ListenContext& ctx) {
    const json args = arguments.is_object() ? arguments : json::object();
    if (name == "audio_analyze") {
        return analyze(args, ctx);
    }
    if (name == "export_mix") {
        return export_mix(args, ctx);
    }
    if (name == "export_video") {
        return export_video(args, ctx);
    }
    return waveform(args, ctx);
}

} // namespace baccan::ai
