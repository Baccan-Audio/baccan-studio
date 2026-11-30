// The Audio Editor's operations on audio clips.

#include "core/audio_edit.hpp"

#include "core/sampler_zones.hpp"

#include "core/audio_stretch.hpp"
#include "core/loudness.hpp"
#include "core/pitch_edit.hpp"
#include "core/sample_processing.hpp"
#include "core/utf8.hpp"
#include "core/wav_io.hpp"
#include "tune/edit.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <system_error>

namespace baccan::core {
namespace {

constexpr double kSilenceDb = -144.0;
constexpr float kSilentPeak = 1.0e-6F;
constexpr double kMinLoudnessSeconds = 0.4;

struct OpName {
    AudioEditOp op;
    const char* slug;
    const char* label;
};
constexpr std::array<OpName, kAudioEditOpCount> kOps{{
    {AudioEditOp::Trim, "trim", "Trim to Selection"},
    {AudioEditOp::Split, "split", "Split at Cursor"},
    {AudioEditOp::ToNewClip, "to_new_clip", "Selection to New Clip"},
    {AudioEditOp::Copy, "copy", "Copy"},
    {AudioEditOp::Cut, "cut", "Cut"},
    {AudioEditOp::Delete, "delete", "Delete"},
    {AudioEditOp::Paste, "paste", "Paste"},
    {AudioEditOp::Silence, "silence", "Silence"},
    {AudioEditOp::FadeIn, "fade_in", "Fade In"},
    {AudioEditOp::FadeOut, "fade_out", "Fade Out"},
    {AudioEditOp::Gain, "gain", "Gain"},
    {AudioEditOp::NormalizePeak, "normalize_peak", "Normalize Peak"},
    {AudioEditOp::NormalizeLoudness, "normalize_loudness", "Normalize Loudness"},
    {AudioEditOp::RemoveDc, "remove_dc", "Remove DC Offset"},
    {AudioEditOp::Reverse, "reverse", "Reverse"},
    {AudioEditOp::Mono, "mono", "Convert to Mono"},
    {AudioEditOp::BakePitch, "bake_pitch", "Print Pitch Edits"},
}};

double to_db(double linear) noexcept {
    return linear > 0.0 ? std::max(kSilenceDb, 20.0 * std::log10(linear)) : kSilenceDb;
}

FrameRange clamped(FrameRange range, std::size_t frames) noexcept {
    range.begin = std::min(range.begin, frames);
    range.end = std::clamp(range.end, range.begin, frames);
    return range;
}

std::string format(const char* pattern, double a, double b = 0.0) {
    std::array<char, 160> text{};
    std::snprintf(text.data(), text.size(), pattern, a, b);
    return text.data();
}

/// A name for the new file: the old one without the editor's own suffix.
std::string edit_stem(const ClipModel& clip) {
    std::string stem = clip.audio_path.empty() ? clip.name : std::filesystem::path(clip.audio_path).stem().string();
    if (const std::size_t at = stem.rfind(" (edit)"); at != std::string::npos) {
        stem.resize(at);
    }
    // The prefix of a file extracted from a .baccan project ("003-take").
    while (stem.size() > 4 && std::isdigit(static_cast<unsigned char>(stem[0])) != 0 &&
           std::isdigit(static_cast<unsigned char>(stem[1])) != 0 &&
           std::isdigit(static_cast<unsigned char>(stem[2])) != 0 && stem[3] == '-') {
        stem.erase(0, 4);
    }
    for (char& c : stem) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 32 || u == 127 || std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos) {
            c = '_';
        }
    }
    truncate_utf8(stem, 80);
    while (!stem.empty() && stem.front() == '.') {
        stem.erase(stem.begin());
    }
    return stem.empty() ? std::string("clip") : stem;
}

/// Writes `audio` as 32-bit float (one channel when both are the same) under a name not in use.
std::filesystem::path write_edit_file(const AudioClipBuffer& audio, const std::filesystem::path& directory,
                                      const std::string& stem) {
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    std::filesystem::path file = directory / (stem + " (edit).wav");
    for (int n = 2; std::filesystem::exists(file, ec); ++n) {
        file = directory / (stem + " (edit) " + std::to_string(n) + ".wav");
    }
    const bool written =
        is_dual_mono(audio)
            ? write_mono_wav_file(file, audio.samples_l.data(), audio.frame_count(), audio.sample_rate,
                                  WavBitDepth::Float32)
            : write_wav_file(file, audio.samples_l.data(), audio.samples_r.data(), audio.frame_count(),
                             audio.sample_rate, WavBitDepth::Float32);
    if (!written) {
        std::filesystem::remove(file, ec);
        return {};
    }
    return file;
}

/// The pitch edit of audio from which `offset_s` seconds were cut off the front and which now lasts
/// `duration_s`: notes are anchored to the audio, so they move with it.
std::shared_ptr<const tune::PitchEdit> cropped_pitch_edit(const tune::PitchEdit& edit, double offset_s,
                                                          double duration_s) {
    tune::PitchEdit out = edit;
    out.source_duration_s = duration_s;
    std::erase_if(out.notes, [&](const tune::EditNote& n) {
        return n.source_end_s - offset_s <= 0.0 || n.source_start_s - offset_s >= duration_s;
    });
    const auto move = [&](double& t) { t = std::clamp(t - offset_s, 0.0, duration_s); };
    for (tune::EditNote& n : out.notes) {
        move(n.source_start_s);
        move(n.source_end_s);
        move(n.start_s);
        move(n.end_s);
    }
    tune::sanitize(out);
    return std::make_shared<const tune::PitchEdit>(std::move(out));
}

bool has_audible_pitch_edit(const ClipModel& clip) noexcept {
    return clip.pitch_edit != nullptr && !clip.pitch_edit->is_identity();
}

} // namespace

const char* audio_edit_op_slug(AudioEditOp op) noexcept {
    return kOps[static_cast<std::size_t>(op)].slug;
}

const char* audio_edit_op_label(AudioEditOp op) noexcept {
    return kOps[static_cast<std::size_t>(op)].label;
}

std::optional<AudioEditOp> parse_audio_edit_op(std::string_view slug) noexcept {
    for (const OpName& name : kOps) {
        if (slug == name.slug) {
            return name.op;
        }
    }
    return std::nullopt;
}

bool is_audio_geometry_op(AudioEditOp op) noexcept {
    return op == AudioEditOp::Trim || op == AudioEditOp::Split || op == AudioEditOp::ToNewClip;
}

bool audio_edit_moves_audio(AudioEditOp op) noexcept {
    return op == AudioEditOp::Cut || op == AudioEditOp::Delete || op == AudioEditOp::Paste ||
           op == AudioEditOp::Reverse;
}

bool audio_edit_needs_selection(AudioEditOp op) noexcept {
    return op == AudioEditOp::Trim || op == AudioEditOp::ToNewClip || op == AudioEditOp::Cut ||
           op == AudioEditOp::Delete;
}

ClipAudioRegion clip_audio_region(const ClipModel& clip, const TempoMap& tempo, std::size_t source_frames) {
    const ClipTuneMap map = clip_tune_map(clip, tempo);
    ClipAudioRegion region;
    region.rate = map.rate;
    if (clip.audio_buffer != nullptr && clip.audio_buffer->sample_rate > 0) {
        region.sample_rate = clip.audio_buffer->sample_rate;
    }
    const double sr = region.sample_rate;
    if (source_frames == 0) {
        source_frames = static_cast<std::size_t>(std::llround(std::max(0.0, map.source_duration_s) * sr));
    }
    const auto frame_at = [&](double seconds) {
        return static_cast<std::size_t>(
            std::clamp(std::llround(seconds * sr), 0LL, static_cast<long long>(source_frames)));
    };
    region.first = frame_at(map.offset_s);
    // A clip that follows the tempo (D-022) may change speed inside: ask for its end exactly.
    const double end_s = map.follow != nullptr ? map.follow->source_at_beat(clip.start_beat + clip.length_beats)
                                               : map.offset_s + map.clip_length_s * map.rate;
    region.end = std::max(region.first, frame_at(end_s));
    return region;
}

double clip_beat_at_frame(const ClipModel& clip, const TempoMap& tempo, std::size_t frame) {
    const ClipTuneMap map = clip_tune_map(clip, tempo);
    const double sr = clip.audio_buffer != nullptr && clip.audio_buffer->sample_rate > 0
                          ? clip.audio_buffer->sample_rate
                          : 48000.0;
    return map.beat_at_source(tempo, static_cast<double>(frame) / sr);
}

ClipModel clip_narrowed_to(const ClipModel& clip, const TransportModel& transport, FrameRange selection) {
    const TempoMap tempo = transport.tempo_map();
    const ClipAudioRegion region = clip_audio_region(clip, tempo);
    const std::size_t length = region.length();
    selection = clamped(selection, length);
    // The clip alone in a scratch project.
    ProjectModel alone;
    alone.transport = transport;
    TrackModel track;
    track.track_id = 1;
    track.kind = TrackCategory::Audio;
    track.clips = {clip};
    alone.tracks = {track};
    alone.next_clip_id = clip.clip_id + 1;
    CommandBus scratch(std::move(alone));
    const auto cut = [&](std::uint32_t id, std::size_t frame) {
        return scratch.split_clip(1, id, clip_beat_at_frame(clip, tempo, region.first + frame), 1e-9);
    };
    std::uint32_t wanted = clip.clip_id;
    if (selection.end < length && selection.end > selection.begin) {
        (void)cut(wanted, selection.end);
    }
    if (selection.begin > 0 && selection.begin < length) {
        if (const std::uint32_t right = cut(wanted, selection.begin); right != 0U) {
            wanted = right;
        }
    }
    const ClipModel* piece = scratch.model().find_clip(1, wanted);
    ClipModel out = piece != nullptr ? *piece : clip;
    out.clip_id = clip.clip_id;
    return out;
}

// ---------------------------------------------------------------------------------------------
// Signal operations
// ---------------------------------------------------------------------------------------------

void audio_gain(AudioClipBuffer& buffer, FrameRange range, double gain_db) noexcept {
    range = clamped(range, buffer.frame_count());
    const auto gain = static_cast<float>(std::pow(10.0, gain_db / 20.0));
    for (std::size_t i = range.begin; i < range.end; ++i) {
        buffer.samples_l[i] *= gain;
        buffer.samples_r[i] *= gain;
    }
}

void audio_silence(AudioClipBuffer& buffer, FrameRange range) noexcept {
    range = clamped(range, buffer.frame_count());
    for (std::size_t i = range.begin; i < range.end; ++i) {
        buffer.samples_l[i] = 0.0F;
        buffer.samples_r[i] = 0.0F;
    }
}

void audio_fade(AudioClipBuffer& buffer, FrameRange range, bool fade_in) noexcept {
    range = clamped(range, buffer.frame_count());
    const std::size_t n = range.length();
    for (std::size_t k = 0; k < n; ++k) {
        const double t = n > 1 ? static_cast<double>(k) / static_cast<double>(n - 1) : 0.0;
        const auto gain = static_cast<float>(fade_in ? t : 1.0 - t);
        buffer.samples_l[range.begin + k] *= gain;
        buffer.samples_r[range.begin + k] *= gain;
    }
}

void audio_reverse(AudioClipBuffer& buffer, FrameRange range) noexcept {
    range = clamped(range, buffer.frame_count());
    const auto a = static_cast<std::ptrdiff_t>(range.begin);
    const auto b = static_cast<std::ptrdiff_t>(range.end);
    std::reverse(buffer.samples_l.begin() + a, buffer.samples_l.begin() + b);
    std::reverse(buffer.samples_r.begin() + a, buffer.samples_r.begin() + b);
}

void audio_remove_dc(AudioClipBuffer& buffer, FrameRange range) {
    range = clamped(range, buffer.frame_count());
    if (range.empty()) {
        return;
    }
    const AudioClipBuffer cleaned = remove_dc_offset(audio_slice(buffer, range));
    const auto a = static_cast<std::ptrdiff_t>(range.begin);
    std::copy(cleaned.samples_l.begin(), cleaned.samples_l.end(), buffer.samples_l.begin() + a);
    std::copy(cleaned.samples_r.begin(), cleaned.samples_r.end(), buffer.samples_r.begin() + a);
}

float audio_peak(const AudioClipBuffer& buffer, FrameRange range) noexcept {
    range = clamped(range, buffer.frame_count());
    float peak = 0.0F;
    for (std::size_t i = range.begin; i < range.end; ++i) {
        peak = std::max({peak, std::fabs(buffer.samples_l[i]), std::fabs(buffer.samples_r[i])});
    }
    return peak;
}

AudioClipBuffer audio_slice(const AudioClipBuffer& in, FrameRange range) {
    range = clamped(range, in.frame_count());
    const auto a = static_cast<std::ptrdiff_t>(range.begin);
    const auto b = static_cast<std::ptrdiff_t>(range.end);
    AudioClipBuffer out;
    out.sample_rate = in.sample_rate;
    out.samples_l.assign(in.samples_l.begin() + a, in.samples_l.begin() + b);
    out.samples_r.assign(in.samples_r.begin() + a, in.samples_r.begin() + b);
    return out;
}

AudioClipBuffer audio_splice(const AudioClipBuffer& in, FrameRange range, const AudioClipBuffer* insert) {
    range = clamped(range, in.frame_count());
    const std::size_t added = insert != nullptr ? insert->frame_count() : 0;
    AudioClipBuffer out;
    out.sample_rate = in.sample_rate;
    const auto join = [&](const std::vector<float>& source, const std::vector<float>* middle,
                          std::vector<float>& target) {
        const auto a = static_cast<std::ptrdiff_t>(range.begin);
        const auto b = static_cast<std::ptrdiff_t>(range.end);
        const auto end = static_cast<std::ptrdiff_t>(in.frame_count());
        target.reserve(in.frame_count() - range.length() + added);
        target.insert(target.end(), source.begin(), source.begin() + a);
        if (middle != nullptr) {
            target.insert(target.end(), middle->begin(), middle->begin() + static_cast<std::ptrdiff_t>(added));
        }
        target.insert(target.end(), source.begin() + b, source.begin() + end);
    };
    join(in.samples_l, insert != nullptr ? &insert->samples_l : nullptr, out.samples_l);
    join(in.samples_r, insert != nullptr ? &insert->samples_r : nullptr, out.samples_r);
    return out;
}

AudioClipBuffer audio_resample(const AudioClipBuffer& in, std::uint32_t sample_rate) {
    if (sample_rate == in.sample_rate || sample_rate == 0 || in.sample_rate == 0 || in.frame_count() == 0) {
        AudioClipBuffer same = audio_slice(in, {0, in.frame_count()});
        same.sample_rate = sample_rate != 0 ? sample_rate : in.sample_rate;
        return same;
    }
    const double step = static_cast<double>(in.sample_rate) / sample_rate;
    const std::size_t n = in.frame_count();
    const auto frames = static_cast<std::size_t>(std::llround(static_cast<double>(n) / step));
    AudioClipBuffer out;
    out.sample_rate = sample_rate;
    const auto convert = [&](const std::vector<float>& source, std::vector<float>& target) {
        target.resize(frames);
        for (std::size_t i = 0; i < frames; ++i) {
            const double position = static_cast<double>(i) * step;
            const auto i1 = static_cast<std::size_t>(position);
            const auto t = static_cast<float>(position - static_cast<double>(i1));
            const auto at = [&](std::size_t k) { return source[std::min(k, n - 1)]; };
            const float y0 = at(i1 > 0 ? i1 - 1 : 0);
            const float y1 = at(i1);
            const float y2 = at(i1 + 1);
            const float y3 = at(i1 + 2);
            target[i] = y1 + 0.5F * t *
                                 (y2 - y0 + t * (2.0F * y0 - 5.0F * y1 + 4.0F * y2 - y3 +
                                                 t * (3.0F * (y1 - y2) + y3 - y0)));
        }
    };
    convert(in.samples_l, out.samples_l);
    convert(in.samples_r, out.samples_r);
    return out;
}

std::size_t nearest_zero_crossing(const AudioClipBuffer& buffer, std::size_t frame,
                                  std::size_t max_distance) noexcept {
    const std::size_t n = buffer.frame_count();
    if (frame == 0 || frame >= n) {
        return frame;
    }
    const auto sum = [&](std::size_t i) { return buffer.samples_l[i] + buffer.samples_r[i]; };
    const auto crosses = [&](std::size_t i) { // between the samples i-1 and i
        const float a = sum(i - 1);
        const float b = sum(i);
        return b == 0.0F || (a < 0.0F && b > 0.0F) || (a > 0.0F && b < 0.0F);
    };
    for (std::size_t d = 0; d <= max_distance; ++d) {
        if (frame > d && crosses(frame - d)) {
            return frame - d;
        }
        if (frame + d < n && crosses(frame + d)) {
            return frame + d;
        }
    }
    return frame;
}

AudioStats measure_audio(const AudioClipBuffer& buffer, FrameRange range, const std::atomic<bool>* cancel) {
    range = clamped(range, buffer.frame_count());
    AudioStats stats;
    stats.frames = range.length();
    if (range.empty()) {
        return stats;
    }
    LoudnessMeter meter(static_cast<double>(std::max<std::uint32_t>(buffer.sample_rate, 8000)));
    double squares = 0.0;
    double sum_l = 0.0;
    double sum_r = 0.0;
    constexpr std::size_t kBlock = 8192;
    for (std::size_t from = range.begin; from < range.end; from += kBlock) {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
            return stats;
        }
        const std::size_t count = std::min(kBlock, range.end - from);
        for (std::size_t i = from; i < from + count; ++i) {
            const double l = buffer.samples_l[i];
            const double r = buffer.samples_r[i];
            squares += l * l + r * r;
            sum_l += l;
            sum_r += r;
        }
        meter.process(buffer.samples_l.data() + from, buffer.samples_r.data() + from, count);
    }
    const auto n = static_cast<double>(range.length());
    stats.peak_db = to_db(audio_peak(buffer, range));
    stats.true_peak_db = std::max(stats.peak_db, std::max(kSilenceDb, meter.true_peak_db()));
    stats.rms_db = to_db(std::sqrt(squares / (2.0 * n)));
    stats.dc_offset = std::max(std::fabs(sum_l / n), std::fabs(sum_r / n));
    if (n >= kMinLoudnessSeconds * buffer.sample_rate) {
        if (const double lufs = meter.integrated(); std::isfinite(lufs)) {
            stats.lufs = lufs;
        }
    }
    return stats;
}

// ---------------------------------------------------------------------------------------------
// Waveform overview
// ---------------------------------------------------------------------------------------------

WaveformPeaks::WaveformPeaks(std::shared_ptr<const AudioClipBuffer> buffer) : buffer_(std::move(buffer)) {
    if (buffer_ == nullptr) {
        return;
    }
    const std::size_t n = buffer_->frame_count();
    dual_mono_ = buffer_->samples_l == buffer_->samples_r;
    for (int channel = 0; channel < 2; ++channel) {
        const std::vector<float>& samples = channel == 0 ? buffer_->samples_l : buffer_->samples_r;
        auto& fine = fine_[static_cast<std::size_t>(channel)];
        auto& coarse = coarse_[static_cast<std::size_t>(channel)];
        fine.assign(n / kFine, {});
        for (std::size_t b = 0; b < fine.size(); ++b) {
            const auto [lo, hi] = std::minmax_element(samples.begin() + static_cast<std::ptrdiff_t>(b * kFine),
                                                      samples.begin() + static_cast<std::ptrdiff_t>((b + 1) * kFine));
            fine[b] = {*lo, *hi};
        }
        constexpr std::size_t kPerCoarse = kCoarse / kFine;
        coarse.assign(n / kCoarse, {});
        for (std::size_t b = 0; b < coarse.size(); ++b) {
            MinMax m = fine[b * kPerCoarse];
            for (std::size_t k = 1; k < kPerCoarse; ++k) {
                m.lo = std::min(m.lo, fine[b * kPerCoarse + k].lo);
                m.hi = std::max(m.hi, fine[b * kPerCoarse + k].hi);
            }
            coarse[b] = m;
        }
        for (std::size_t i = 0; i < n; ++i) {
            highest_ = std::max(highest_, std::fabs(samples[i]));
        }
    }
}

std::pair<float, float> WaveformPeaks::range(int channel, std::size_t from, std::size_t to) const noexcept {
    if (buffer_ == nullptr || buffer_->frame_count() == 0) {
        return {0.0F, 0.0F};
    }
    const auto c = static_cast<std::size_t>(channel != 0 ? 1 : 0);
    const std::vector<float>& samples = c == 0 ? buffer_->samples_l : buffer_->samples_r;
    const std::size_t n = buffer_->frame_count();
    from = std::min(from, n - 1);
    to = std::clamp(to, from + 1, n);
    float lo = samples[from];
    float hi = lo;
    const auto take = [&](const MinMax& m) {
        lo = std::min(lo, m.lo);
        hi = std::max(hi, m.hi);
    };
    std::size_t i = from;
    while (i < to) {
        if (i % kCoarse == 0 && i + kCoarse <= to) {
            take(coarse_[c][i / kCoarse]);
            i += kCoarse;
        } else if (i % kFine == 0 && i + kFine <= to) {
            take(fine_[c][i / kFine]);
            i += kFine;
        } else {
            lo = std::min(lo, samples[i]);
            hi = std::max(hi, samples[i]);
            ++i;
        }
    }
    return {lo, hi};
}

// ---------------------------------------------------------------------------------------------
// Editing a clip
// ---------------------------------------------------------------------------------------------

TransportModel zone_edit_transport() {
    return {}; // 120 BPM, no tempo changes: beats are only a way to say "all of the file"
}

std::optional<ClipModel> zone_edit_clip(const ProjectModel& project, std::uint32_t track_id,
                                        std::uint32_t zone_id) {
    const TrackModel* track = project.find_track(track_id);
    if (track == nullptr || !track->instrument.has_value() || !is_sampler(*track->instrument)) {
        return std::nullopt;
    }
    const SampleSlotModel* zone = track->instrument->find_sample(zone_id);
    if (zone == nullptr || zone->source == nullptr || zone->source->frame_count() == 0) {
        return std::nullopt;
    }
    ClipModel clip;
    clip.clip_id = 0;
    clip.kind = ClipKind::Audio;
    clip.name = std::filesystem::path(zone->name).stem().string();
    clip.audio_path = zone->audio_path;
    clip.audio_buffer = zone->source;
    const double seconds = static_cast<double>(zone->source->frame_count()) /
                           std::max(1.0, static_cast<double>(zone->source->sample_rate));
    clip.length_beats = std::ceil(seconds * zone_edit_transport().bpm / 60.0) + 1.0;
    clip.gain_db = zone->zone.gain_db;
    return clip;
}

namespace {

/// Writes a computed sample edit back to the zone, and to every zone of the sampler that plays the
/// same file (the slices of a break, velocity layers): their points move with the audio.
bool commit_zone_edit(CommandBus& bus, const AudioEditJob& job, const AudioEditOutput& output,
                      std::string* why) {
    const TrackModel* track = bus.model().find_track(job.track_id);
    const SampleSlotModel* zone = track != nullptr && track->instrument.has_value()
                                      ? track->instrument->find_sample(*job.zone_id)
                                      : nullptr;
    if (zone == nullptr || track->frozen || zone->source != job.clip.audio_buffer ||
        zone->audio_path != job.clip.audio_path || output.source == nullptr) {
        *why = "The zone changed while the edit was being computed: nothing was applied";
        return false;
    }
    const std::uint64_t old_frames = job.clip.audio_buffer->frame_count();
    const std::uint64_t new_frames = output.source->frame_count();
    const std::uint64_t cut_begin = std::min<std::uint64_t>(job.selection.begin, old_frames);
    const std::uint64_t cut_end = std::clamp<std::uint64_t>(job.selection.end, cut_begin, old_frames);
    const long long delta = output.delta_frames;
    const auto replaced = static_cast<std::uint64_t>(
        std::max(0LL, static_cast<long long>(cut_end - cut_begin) + delta));
    const auto moved = [&](std::uint64_t p) {
        long long q = static_cast<long long>(p);
        if (delta != 0 && p > cut_begin) {
            q = p >= cut_end ? q + delta : static_cast<long long>(std::min(p, cut_begin + replaced));
        }
        q += static_cast<long long>(output.first) - static_cast<long long>(output.old_first);
        return static_cast<std::uint64_t>(std::clamp(q, 0LL, static_cast<long long>(new_frames)));
    };
    std::vector<SampleSlotModel> zones = track->instrument->samples;
    const std::string old_path = job.clip.audio_path;
    for (SampleSlotModel& s : zones) {
        if (s.audio_path != old_path) {
            continue;
        }
        const ZonePoints p = resolve_zone_points(s.zone, old_frames);
        s.zone.start = moved(p.start);
        const std::uint64_t end = moved(p.end);
        s.zone.end = s.zone.end == 0 || end >= new_frames ? 0 : end;
        s.zone.loop_start = moved(p.loop_start);
        const std::uint64_t loop_end = moved(p.loop_end);
        s.zone.loop_end = s.zone.loop_end == 0 ? 0 : loop_end;
        s.audio_path = output.path;
        s.source = output.source;
        s.buffer = output.source;
    }
    if (!bus.set_sampler_zones(job.track_id, std::move(zones),
                               std::string("Audio Editor: ") + audio_edit_op_label(job.op))) {
        *why = "The zone could not be changed";
        return false;
    }
    return true;
}

} // namespace

std::string prepare_audio_edit(const ProjectModel& project, AudioEditJob& job) {
    const TrackModel* track = project.find_track(job.track_id);
    std::optional<ClipModel> zone_clip;
    const ClipModel* clip = nullptr;
    if (job.zone_id.has_value()) {
        zone_clip = zone_edit_clip(project, job.track_id, *job.zone_id);
        if (!zone_clip.has_value()) {
            return "No such sampler zone, or its audio is missing";
        }
        if (job.op == AudioEditOp::Split || job.op == AudioEditOp::ToNewClip) {
            return "A sampler zone cannot be split: slice it in the sampler";
        }
        if (job.op == AudioEditOp::BakePitch) {
            return "A sampler zone has no pitch edits";
        }
        clip = &*zone_clip;
    } else {
        clip = project.find_clip(job.track_id, job.clip_id);
    }
    if (track == nullptr || clip == nullptr || clip->kind != ClipKind::Audio) {
        return "No such audio clip";
    }
    if (clip->audio_buffer == nullptr || clip->audio_buffer->frame_count() == 0) {
        return "The clip's audio is missing";
    }
    if (track->frozen && job.op != AudioEditOp::Copy) {
        return "The track is frozen: unfreeze it to edit the clip";
    }
    job.clip = *clip;
    job.transport = job.zone_id.has_value() ? zone_edit_transport() : project.transport;
    job.source_dir = project.source_dir;

    const ClipAudioRegion region = clip_audio_region(job.clip, job.transport.tempo_map());
    const std::size_t length = region.length();
    if (length == 0) {
        return "The clip plays no audio";
    }
    const FrameRange selection = clamped(job.selection, length);
    const bool whole = selection.begin == 0 && selection.end >= length;
    if (audio_edit_needs_selection(job.op) && selection.empty()) {
        return "Select some audio first";
    }
    if ((job.op == AudioEditOp::Cut || job.op == AudioEditOp::Delete) && whole) {
        return "That would remove all the audio: delete the clip on the Timeline instead";
    }
    if ((job.op == AudioEditOp::Trim || job.op == AudioEditOp::ToNewClip) && whole) {
        return "The selection is already the whole clip";
    }
    if (job.op == AudioEditOp::Split && (selection.begin == 0 || selection.begin >= length)) {
        return "Put the cursor inside the clip, not on its edge";
    }
    if (audio_edit_moves_audio(job.op) && has_audible_pitch_edit(job.clip)) {
        return "This clip has pitch edits: print them into the audio first (Print pitch edits)";
    }
    if (job.op == AudioEditOp::BakePitch) {
        if (!has_audible_pitch_edit(job.clip)) {
            return "The clip has no pitch edits to print";
        }
        if (!job.bake) {
            return "Pitch edits cannot be rendered here";
        }
    }
    if (job.op == AudioEditOp::Paste && (job.paste == nullptr || job.paste->frame_count() == 0)) {
        return "Nothing to paste: copy or cut some audio first";
    }
    if (job.op == AudioEditOp::Gain) {
        if (!std::isfinite(job.params.gain_db) || std::fabs(job.params.gain_db) < 1e-4) {
            return "The gain is 0 dB: nothing to change";
        }
        if (std::fabs(job.params.gain_db) > 96.0) {
            return "The gain must be between -96 and +96 dB";
        }
    }
    if (job.op == AudioEditOp::NormalizePeak &&
        (!std::isfinite(job.params.peak_db) || job.params.peak_db < -96.0 || job.params.peak_db > 24.0)) {
        return "The peak target must be between -96 and +24 dBFS";
    }
    if (job.op == AudioEditOp::NormalizeLoudness) {
        if (!std::isfinite(job.params.lufs) || job.params.lufs < -69.0 || job.params.lufs > 0.0 ||
            (job.params.ceiling_db.has_value() && !std::isfinite(*job.params.ceiling_db))) {
            return "The loudness target must be between -69 and 0 LUFS";
        }
        const std::size_t measured = selection.empty() ? length : selection.length();
        if (static_cast<double>(measured) < kMinLoudnessSeconds * region.sample_rate) {
            return "Loudness needs at least 400 ms of audio";
        }
    }
    return {};
}

AudioEditOutput render_audio_edit(const AudioEditJob& job) {
    AudioEditOutput out;
    const auto fail = [&out](std::string why) {
        out = {};
        out.error = std::move(why);
        return out;
    };
    if (is_audio_geometry_op(job.op)) {
        return fail("This operation does not compute audio");
    }
    std::shared_ptr<const AudioClipBuffer> source = clip_source_audio(job.clip, job.source_dir);
    if (source == nullptr || source->frame_count() == 0) {
        return fail("Cannot read the source audio of \"" + job.clip.name + "\"");
    }
    const TempoMap tempo = job.transport.tempo_map();
    const ClipAudioRegion region = clip_audio_region(job.clip, tempo, source->frame_count());
    const std::size_t length = region.length();
    if (length == 0) {
        return fail("The clip plays no audio");
    }
    const double sr = source->sample_rate;
    const FrameRange selection = clamped(job.selection, length);
    // Level operations apply to the whole clip when nothing is selected.
    const FrameRange effective = selection.empty() ? FrameRange{0, length} : selection;
    if (audio_edit_needs_selection(job.op) && selection.empty()) {
        return fail("Select some audio first");
    }
    out.selection = selection;
    out.old_first = region.first;

    if (job.op == AudioEditOp::Copy) {
        out.copied = std::make_shared<const AudioClipBuffer>(
            audio_slice(*source, {region.first + effective.begin, region.first + effective.end}));
        out.message = format("Copied %.3f s", static_cast<double>(effective.length()) / sr);
        return out;
    }
    if (job.op == AudioEditOp::BakePitch) {
        source = job.bake ? job.bake(job.clip, source, tempo) : nullptr;
        if (source == nullptr || source->frame_count() < region.end) {
            return fail("The pitch edits could not be rendered");
        }
    }

    // The new file holds what the clip plays plus a little on each side, not the whole recording:
    // every edit makes a new file, and the undo history keeps the audio in memory.
    const auto handle = static_cast<std::size_t>(std::llround(kAudioEditHandleSeconds * sr));
    const std::size_t crop_begin = region.first > handle ? region.first - handle : 0;
    const std::size_t crop_end = std::min(source->frame_count(), region.end + handle);
    AudioClipBuffer audio = audio_slice(*source, {crop_begin, crop_end});
    const std::size_t base = region.first - crop_begin;
    const FrameRange target{base + effective.begin, base + effective.end};
    const FrameRange chosen{base + selection.begin, base + selection.end};
    bool compare = true; // refuse an edit that changes no sample

    switch (job.op) {
    case AudioEditOp::Cut:
        out.copied = std::make_shared<const AudioClipBuffer>(audio_slice(audio, chosen));
        [[fallthrough]];
    case AudioEditOp::Delete:
        if (selection.length() >= length) {
            return fail("That would remove all the audio: delete the clip on the Timeline instead");
        }
        audio = audio_splice(audio, chosen, nullptr);
        out.delta_frames = -static_cast<long long>(selection.length());
        out.selection = {selection.begin, selection.begin};
        out.message = format("Removed %.3f s", static_cast<double>(selection.length()) / sr);
        compare = false;
        break;
    case AudioEditOp::Paste: {
        if (job.paste == nullptr) {
            return fail("Nothing to paste");
        }
        const AudioClipBuffer piece = audio_resample(*job.paste, source->sample_rate);
        if (piece.frame_count() == 0) {
            return fail("Nothing to paste");
        }
        audio = audio_splice(audio, chosen, &piece);
        out.delta_frames = static_cast<long long>(piece.frame_count()) - static_cast<long long>(selection.length());
        out.selection = {selection.begin, selection.begin + piece.frame_count()};
        out.message = format("Pasted %.3f s", static_cast<double>(piece.frame_count()) / sr);
        if (job.paste->sample_rate != source->sample_rate) {
            out.message += format(" (resampled from %.0f Hz)", job.paste->sample_rate);
        }
        compare = false;
        break;
    }
    case AudioEditOp::Silence:
        audio_silence(audio, target);
        break;
    case AudioEditOp::FadeIn:
        audio_fade(audio, target, true);
        break;
    case AudioEditOp::FadeOut:
        audio_fade(audio, target, false);
        break;
    case AudioEditOp::Reverse:
        audio_reverse(audio, target);
        break;
    case AudioEditOp::RemoveDc:
        audio_remove_dc(audio, target);
        break;
    case AudioEditOp::Gain: {
        audio_gain(audio, target, job.params.gain_db);
        out.message = format("Gain %+.2f dB", job.params.gain_db);
        if (const double peak = to_db(audio_peak(audio, target)); peak > 0.0) {
            out.message += format(": peaks reach %+.1f dBFS and will clip at the output", peak);
        }
        break;
    }
    case AudioEditOp::NormalizePeak: {
        const float peak = audio_peak(audio, target);
        if (!(peak > kSilentPeak)) {
            return fail("The selection is silent: nothing to normalize");
        }
        const double gain = job.params.peak_db - to_db(peak);
        if (std::fabs(gain) < 1e-4) {
            return fail("The peak is already at that level");
        }
        audio_gain(audio, target, gain);
        out.message = format("Gain %+.2f dB: peak at %.2f dBFS", gain, job.params.peak_db);
        break;
    }
    case AudioEditOp::NormalizeLoudness: {
        const AudioStats stats = measure_audio(audio, target);
        if (!stats.lufs.has_value()) {
            return fail("Loudness needs at least 400 ms of audio that is not silent");
        }
        double gain = job.params.lufs - *stats.lufs;
        bool limited = false;
        if (job.params.ceiling_db.has_value() && stats.true_peak_db + gain > *job.params.ceiling_db) {
            gain = *job.params.ceiling_db - stats.true_peak_db;
            limited = true;
        }
        if (std::fabs(gain) < 1e-4) {
            return fail(limited ? "The peaks are already at the ceiling: no louder without clipping"
                                : "The loudness is already at that level");
        }
        audio_gain(audio, target, gain);
        out.message = format("Gain %+.2f dB: %.1f LUFS", gain, *stats.lufs + gain);
        if (limited) {
            out.message += format(", short of %.1f LUFS because the true peak stops at %.1f dBTP", job.params.lufs,
                                  *job.params.ceiling_db);
        } else if (stats.true_peak_db + gain > 0.0) {
            out.message += format(": peaks reach %+.1f dBTP and will clip at the output",
                                  stats.true_peak_db + gain);
        }
        break;
    }
    case AudioEditOp::Mono:
        if (is_dual_mono(audio)) {
            return fail("Already mono: nothing to convert");
        }
        audio = to_mono(audio, job.params.mono);
        out.selection = selection;
        compare = false;
        break;
    case AudioEditOp::BakePitch:
        out.message = "Pitch edits printed into the audio";
        compare = false;
        break;
    case AudioEditOp::Trim:
    case AudioEditOp::Split:
    case AudioEditOp::ToNewClip:
    case AudioEditOp::Copy:
        return fail("This operation does not compute audio");
    }

    if (compare) {
        bool changed = false;
        for (std::size_t i = target.begin; i < target.end && !changed; ++i) {
            changed = audio.samples_l[i] != source->samples_l[crop_begin + i] ||
                      audio.samples_r[i] != source->samples_r[crop_begin + i];
        }
        if (!changed) {
            return fail("Nothing to change: the audio is already like that");
        }
    }
    if (out.message.empty()) {
        out.message = audio_edit_op_label(job.op);
    }

    out.changes_clip = true;
    out.first = base;
    const bool splices = job.op == AudioEditOp::Cut || job.op == AudioEditOp::Delete || job.op == AudioEditOp::Paste;
    const auto removed = static_cast<long long>(splices ? selection.length() : 0U);
    out.source_tempo = edited_source_tempo(
        job.clip.source_tempo, static_cast<double>(crop_begin) / sr, static_cast<double>(chosen.begin) / sr,
        static_cast<double>(removed) / sr, static_cast<double>(splices ? removed + out.delta_frames : 0) / sr);
    if (job.clip.pitch_edit != nullptr && job.op != AudioEditOp::BakePitch && !audio_edit_moves_audio(job.op)) {
        out.pitch_edit =
            crop_begin == 0 && crop_end == source->frame_count()
                ? job.clip.pitch_edit
                : cropped_pitch_edit(*job.clip.pitch_edit, static_cast<double>(crop_begin) / sr,
                                     static_cast<double>(audio.frame_count()) / sr);
    }

    const std::filesystem::path file = write_edit_file(audio, job.output_dir, edit_stem(job.clip));
    if (file.empty()) {
        return fail("Cannot write the new audio file into " + job.output_dir.string());
    }
    out.path = file.string();
    out.source = std::make_shared<const AudioClipBuffer>(std::move(audio));
    // Stretched clips: render the stretch here, so that applying the edit does not stall the UI
    // (`prepare_clip_audio` finds this rendering again).
    out.playable = playable_audio_buffer(out.source, out.path, job.clip.playback_rate, job.clip.preserve_pitch);
    return out;
}

bool commit_audio_edit(CommandBus& bus, const AudioEditJob& job, const AudioEditOutput& output,
                       std::string* error_out) {
    const auto fail = [&](std::string why) {
        if (!output.path.empty()) {
            std::error_code ec;
            std::filesystem::remove(output.path, ec);
        }
        if (error_out != nullptr) {
            *error_out = std::move(why);
        }
        return false;
    };
    if (!output.error.empty()) {
        return fail(output.error);
    }
    if (!output.changes_clip) {
        return true;
    }
    if (job.zone_id.has_value()) {
        std::string why;
        return commit_zone_edit(bus, job, output, &why) || fail(std::move(why));
    }
    const ProjectModel& project = bus.model();
    const TrackModel* track = project.find_track(job.track_id);
    const ClipModel* clip = project.find_clip(job.track_id, job.clip_id);
    const bool unchanged =
        track != nullptr && !track->frozen && clip != nullptr && clip->audio_buffer == job.clip.audio_buffer &&
        clip->audio_path == job.clip.audio_path && clip->start_beat == job.clip.start_beat &&
        clip->length_beats == job.clip.length_beats &&
        clip->source_offset_beats == job.clip.source_offset_beats &&
        clip->playback_rate == job.clip.playback_rate && clip->preserve_pitch == job.clip.preserve_pitch &&
        clip->follow_tempo == job.clip.follow_tempo && clip->source_tempo == job.clip.source_tempo &&
        clip->pitch_edit == job.clip.pitch_edit && project.transport.bpm == job.transport.bpm &&
        project.transport.tempo_points == job.transport.tempo_points;
    if (!unchanged || output.source == nullptr) {
        return fail("The clip changed while the edit was being computed: nothing was applied");
    }
    const TempoMap tempo = project.transport.tempo_map();
    const ClipTuneMap map = clip_tune_map(*clip, tempo);
    const double sr = output.source->sample_rate;

    CommandBus::ClipAudioEdit edit;
    edit.track_id = job.track_id;
    edit.clip_id = job.clip_id;
    edit.audio_path = output.path;
    edit.source = output.source;
    edit.pitch_edit = output.pitch_edit;
    edit.source_tempo = output.source_tempo;
    edit.length_beats = clip->length_beats;
    // How far the audio moved in its file: back by what was left out in front.
    const double shift_s = (static_cast<double>(output.first) - static_cast<double>(output.old_first)) / sr;
    const double added_s = static_cast<double>(output.delta_frames) / sr;
    if (map.follow != nullptr) {
        // A clip that follows the tempo (D-022) counts offset and length in beats of its source, from
        // the first sample of the file.
        const TempoMap source = output.source_tempo.map();
        edit.source_offset_beats = source.beat_at_seconds(std::max(0.0, map.offset_s + shift_s));
        if (output.delta_frames != 0) {
            const double end_s = map.follow->source_at_beat(clip->start_beat + clip->length_beats);
            edit.length_beats = source.beat_at_seconds(std::max(0.0, end_s + shift_s + added_s)) -
                                edit.source_offset_beats;
        }
    } else {
        if (output.delta_frames != 0) {
            const double seconds = map.clip_length_s + added_s / map.rate;
            edit.length_beats = tempo.beat_at_seconds(map.clip_start_s + std::max(0.0, seconds)) - clip->start_beat;
        }
        // The offset is a time in the file, written in beats at the base tempo (D-017). It moves with
        // the audio; a fraction of a sample it may carry is kept.
        edit.source_offset_beats =
            std::max(0.0, clip->source_offset_beats + shift_s * tempo.base_bpm() / 60.0);
    }
    if (!bus.edit_clip_audio(std::string("Audio Editor: ") + audio_edit_op_label(job.op), edit)) {
        return fail("The clip could not be changed");
    }
    return true;
}

AudioGeometryResult apply_audio_geometry(CommandBus& bus, const AudioEditJob& job) {
    AudioGeometryResult result;
    const auto fail = [&result](std::string why) {
        result = {};
        result.error = std::move(why);
        return result;
    };
    if (job.zone_id.has_value()) { // Trim: the zone plays the selection; the file is not touched
        const TrackModel* track = bus.model().find_track(job.track_id);
        const SampleSlotModel* zone = track != nullptr && track->instrument.has_value()
                                          ? track->instrument->find_sample(*job.zone_id)
                                          : nullptr;
        if (zone == nullptr || zone->source == nullptr || job.op != AudioEditOp::Trim) {
            return fail("Only Trim moves the points of a sampler zone");
        }
        const std::uint64_t frames = zone->source->frame_count();
        const FrameRange selection = clamped(job.selection, static_cast<std::size_t>(frames));
        if (selection.empty()) {
            return fail("Select some audio first");
        }
        SampleSlotModel trimmed = *zone;
        trimmed.zone.start = selection.begin;
        trimmed.zone.end = selection.end >= frames ? 0 : selection.end;
        if (!bus.set_sampler_zone(job.track_id, std::move(trimmed))) {
            return fail("The zone already plays exactly that (or the track is frozen)");
        }
        result.selection = selection;
        return result;
    }
    const ClipModel* found = bus.model().find_clip(job.track_id, job.clip_id);
    if (found == nullptr || !is_audio_geometry_op(job.op)) {
        return fail("No such audio clip");
    }
    const ClipModel clip = *found; // the commands replace the model
    const TempoMap tempo = bus.model().transport.tempo_map();
    const ClipAudioRegion region = clip_audio_region(clip, tempo);
    const std::size_t length = region.length();
    const FrameRange selection = clamped(job.selection, length);
    const std::string description = std::string("Audio Editor: ") + audio_edit_op_label(job.op);
    const auto beat_of = [&](std::size_t frame) { return clip_beat_at_frame(clip, tempo, region.first + frame); };

    if (job.op == AudioEditOp::Split) {
        if (selection.begin == 0 || selection.begin >= length) {
            return fail("Put the cursor inside the clip, not on its edge");
        }
        const auto pieces =
            bus.split_clip_at(description, job.track_id, job.clip_id, {beat_of(selection.begin)});
        if (pieces.empty()) {
            return fail("The clip could not be split there");
        }
        result.clip_id = pieces.front();
        return result;
    }
    if (selection.empty() || (selection.begin == 0 && selection.end >= length)) {
        return fail(selection.empty() ? "Select some audio first" : "The selection is already the whole clip");
    }
    result.selection = {0, selection.length()};
    if (job.op == AudioEditOp::ToNewClip) {
        std::vector<double> cuts;
        if (selection.begin > 0) {
            cuts.push_back(beat_of(selection.begin));
        }
        if (selection.end < length) {
            cuts.push_back(beat_of(selection.end));
        }
        const auto pieces = bus.split_clip_at(description, job.track_id, job.clip_id, cuts);
        if (pieces.empty()) {
            return fail("The clip could not be split there");
        }
        result.clip_id = selection.begin > 0 ? pieces.front() : job.clip_id;
        return result;
    }
    // Trim: the audio stays where it is on the timeline.
    const ClipModel trimmed = clip_narrowed_to(clip, bus.model().transport, selection);
    if (!bus.set_clip_window(description, job.track_id, job.clip_id, trimmed.start_beat, trimmed.length_beats,
                             trimmed.source_offset_beats, trimmed.fade_in_beats, trimmed.fade_out_beats)) {
        return fail("The clip could not be trimmed");
    }
    result.clip_id = job.clip_id;
    return result;
}

} // namespace baccan::core
