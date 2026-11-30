#include "core/sample_library.hpp"
#include "tune/edit.hpp"

#include "core/audio_stretch.hpp"
#include "core/clip_tempo.hpp"
#include "core/tempo_map.hpp"
#include "core/wav_io.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>

namespace baccan::core {
namespace {

std::filesystem::path home_dir() {
    const char* home = std::getenv("HOME");
    return home != nullptr && *home != '\0' ? std::filesystem::path(home) : std::filesystem::path(".");
}

/// `XDG_MUSIC_DIR="$HOME/Musica"` from `user-dirs.dirs`, or `<home>/Music`.
std::filesystem::path music_dir() {
    const std::filesystem::path home = home_dir();
    const char* config = std::getenv("XDG_CONFIG_HOME");
    const std::filesystem::path file =
        (config != nullptr && *config != '\0' ? std::filesystem::path(config) : home / ".config") /
        "user-dirs.dirs";
    std::ifstream in(file);
    std::string line;
    while (std::getline(in, line)) {
        constexpr std::string_view kKey = "XDG_MUSIC_DIR=\"";
        if (!line.starts_with(kKey) || line.size() <= kKey.size() || line.back() != '"') {
            continue;
        }
        std::string value = line.substr(kKey.size(), line.size() - kKey.size() - 1);
        if (value.starts_with("$HOME/")) {
            return home / value.substr(6);
        }
        if (value.starts_with("/")) {
            return value;
        }
    }
    return home / "Music";
}

std::string safe_stem(const std::string& name) {
    std::string out;
    for (const char c : name) {
        const auto u = static_cast<unsigned char>(c);
        // Keep UTF-8 bytes; replace separators, control characters and characters FAT/NTFS reject.
        const bool bad = u < 32 || u == 127 || std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos;
        out.push_back(bad ? '_' : c);
    }
    while (!out.empty() && (out.front() == '.' || out.front() == ' ')) {
        out.erase(out.begin());
    }
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) {
        out.pop_back();
    }
    if (out.size() > 120) {
        std::size_t cut = 120;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0U) == 0x80U) {
            --cut; // do not split a UTF-8 sequence
        }
        out.resize(cut);
    }
    return out.empty() ? std::string("sample") : out;
}

} // namespace

std::filesystem::path default_sample_dir() { return music_dir() / "Baccan Studio" / "Samples"; }

std::filesystem::path effective_sample_dir(const std::string& configured) {
    return configured.empty() ? default_sample_dir() : std::filesystem::path(configured);
}

std::shared_ptr<AudioClipBuffer> render_clip_sample(const ClipModel& clip, const TransportModel& transport) {
    if (clip.kind != ClipKind::Audio || clip.audio_buffer == nullptr ||
        clip.audio_buffer->frame_count() == 0 || clip.length_beats <= 0.0) {
        return nullptr;
    }
    if (clip.pitch_edit != nullptr && !clip.pitch_edit->is_identity()) {
        return nullptr; // render the pitch edit first (audio::tuned_clip): never save the old audio
    }
    if (clip_follows_tempo(clip)) {
        return nullptr; // likewise the stretch to the project tempo (D-022)
    }
    const AudioClipBuffer& src = *clip.audio_buffer;
    const TempoMap map = transport.tempo_map();
    const ClipReadParams read = clip_read_params(clip);
    // Same mapping as the engine (D-017): source seconds = timeline seconds since the clip start
    // times the read rate, plus the offset stored in beats at the base tempo.
    const double offset_sec = std::max(0.0, read.offset_beats_in_buffer) * 60.0 / map.base_bpm();
    const double t0 = map.seconds_at(clip.start_beat);
    const double length_sec = map.seconds_at(clip.start_beat + clip.length_beats) - t0;
    const double rate = static_cast<double>(src.sample_rate);
    const double source_left = static_cast<double>(src.frame_count()) / rate - offset_sec;
    const double read_rate = read.read_rate > 0.0 ? read.read_rate : 1.0;
    // Stop where the source ends: no trailing silence in the saved sample.
    const double seconds = std::min(length_sec, source_left / read_rate);
    if (!(seconds > 0.0)) {
        return nullptr;
    }
    const auto frames = static_cast<std::size_t>(std::llround(seconds * rate));
    if (frames == 0) {
        return nullptr;
    }
    auto out = std::make_shared<AudioClipBuffer>();
    out->sample_rate = src.sample_rate;
    out->samples_l.assign(frames, 0.0F);
    out->samples_r.assign(frames, 0.0F);
    const float gain = std::pow(10.0F, clip.gain_db / 20.0F);
    const bool has_fades = clip.fade_in_beats > 0.0 || clip.fade_out_beats > 0.0;
    const double clip_end = clip.start_beat + clip.length_beats;
    const std::size_t total = src.frame_count();
    for (std::size_t f = 0; f < frames; ++f) {
        const double t = static_cast<double>(f) / rate;
        const double pos = (t * read_rate + offset_sec) * rate;
        const auto i0 = static_cast<std::size_t>(pos);
        if (i0 >= total) {
            break;
        }
        const std::size_t i1 = std::min(i0 + 1, total - 1);
        const auto frac = static_cast<float>(pos - std::floor(pos));
        float g = gain;
        if (has_fades) { // linear fades in timeline beats, as the engine applies them
            const double beat = map.beat_at_seconds(t0 + t);
            if (clip.fade_in_beats > 0.0 && beat < clip.start_beat + clip.fade_in_beats) {
                g *= static_cast<float>(std::clamp((beat - clip.start_beat) / clip.fade_in_beats, 0.0, 1.0));
            }
            if (clip.fade_out_beats > 0.0 && beat > clip_end - clip.fade_out_beats) {
                g *= static_cast<float>(std::clamp((clip_end - beat) / clip.fade_out_beats, 0.0, 1.0));
            }
        }
        out->samples_l[f] = g * (src.samples_l[i0] + frac * (src.samples_l[i1] - src.samples_l[i0]));
        out->samples_r[f] = g * (src.samples_r[i0] + frac * (src.samples_r[i1] - src.samples_r[i0]));
    }
    return out;
}

std::filesystem::path save_sample(const AudioClipBuffer& buffer, const std::filesystem::path& dir,
                                  const std::string& name, std::string* error_out) {
    const auto fail = [error_out](std::string why) {
        if (error_out != nullptr) {
            *error_out = std::move(why);
        }
        return std::filesystem::path{};
    };
    if (buffer.frame_count() == 0) {
        return fail("The sample is empty");
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec || !std::filesystem::is_directory(dir, ec)) {
        return fail("Cannot create the sample folder " + dir.string());
    }
    const std::string stem = safe_stem(name);
    std::filesystem::path file = dir / (stem + ".wav");
    for (int n = 2; std::filesystem::exists(file, ec); ++n) {
        file = dir / (stem + " " + std::to_string(n) + ".wav");
    }
    if (!write_wav_file(file, buffer.samples_l.data(), buffer.samples_r.data(), buffer.frame_count(),
                        buffer.sample_rate, WavBitDepth::Float32)) {
        return fail("Cannot write " + file.string());
    }
    return file;
}

} // namespace baccan::core
