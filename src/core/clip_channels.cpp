// Mono / stereo handling of audio clips.

#include "core/clip_channels.hpp"

#include "core/audio_stretch.hpp"
#include "core/wav_io.hpp"

#include <cmath>
#include <map>
#include <memory>
#include <system_error>

namespace baccan::core {
namespace {

const char* suffix(MonoSource source) noexcept {
    switch (source) {
    case MonoSource::Left:
        return " (mono L)";
    case MonoSource::Right:
        return " (mono R)";
    case MonoSource::Mix:
        break;
    }
    return " (mono mix)";
}

/// "<stem><suffix>.wav" in `directory`, numbered when that file exists already.
std::filesystem::path free_name(const std::filesystem::path& directory, const std::string& stem) {
    std::filesystem::path file = directory / (stem + ".wav");
    std::error_code ec;
    for (int n = 2; std::filesystem::exists(file, ec); ++n) {
        file = directory / (stem + " " + std::to_string(n) + ".wav");
    }
    return file;
}

} // namespace

std::shared_ptr<const AudioClipBuffer> clip_source_audio(const ClipModel& clip,
                                                         const std::filesystem::path& base_dir) {
    const bool stretched = clip.preserve_pitch && std::fabs(clip.playback_rate - 1.0) > 1e-4;
    if (!stretched) {
        return clip.audio_buffer;
    }
    if (clip.unstretched_audio != nullptr) {
        return clip.unstretched_audio;
    }
    if (clip.audio_path.empty()) {
        return nullptr;
    }
    std::filesystem::path file(clip.audio_path);
    if (file.is_relative() && !base_dir.empty()) {
        file = base_dir / file;
    }
    return load_audio_file(file);
}

bool is_dual_mono(const AudioClipBuffer& buffer) noexcept {
    return buffer.samples_l == buffer.samples_r;
}

AudioClipBuffer to_mono(const AudioClipBuffer& in, MonoSource source) {
    AudioClipBuffer out;
    out.sample_rate = in.sample_rate;
    const std::size_t frames = in.frame_count();
    out.samples_l.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        const float l = in.samples_l[i];
        const float r = in.samples_r[i];
        out.samples_l[i] = source == MonoSource::Left ? l : source == MonoSource::Right ? r : 0.5F * (l + r);
    }
    out.samples_r = out.samples_l;
    return out;
}

MonoConversionResult convert_clips_to_mono(CommandBus& bus, const std::vector<CommandBus::ClipRef>& clips,
                                           MonoSource source, const std::filesystem::path& directory) {
    struct Converted {
        std::string path;
        std::shared_ptr<const AudioClipBuffer> audio; ///< null: the source is mono already
    };
    std::map<std::string, Converted> done; // by source: pieces of one take share the new file
    std::vector<CommandBus::ClipAudioReplacement> replacements;
    std::vector<std::filesystem::path> written;
    const auto fail = [&written](std::string why) {
        std::error_code ec;
        for (const std::filesystem::path& file : written) {
            std::filesystem::remove(file, ec);
        }
        return MonoConversionResult{0, std::move(why)};
    };

    for (const CommandBus::ClipRef& ref : clips) {
        const TrackModel* track = bus.model().find_track(ref.track_id);
        const ClipModel* clip = bus.model().find_clip(ref.track_id, ref.clip_id);
        if (track == nullptr || track->frozen || clip == nullptr || clip->kind != ClipKind::Audio ||
            clip->audio_buffer == nullptr) {
            continue;
        }
        const std::string key = !clip->audio_path.empty()
                                    ? clip->audio_path
                                    : std::to_string(reinterpret_cast<std::uintptr_t>(clip->audio_buffer.get()));
        auto found = done.find(key);
        if (found == done.end()) {
            const std::shared_ptr<const AudioClipBuffer> audio = clip_source_audio(*clip, bus.model().source_dir);
            if (audio == nullptr || audio->frame_count() == 0U) {
                return fail("Cannot read the audio of \"" + clip->name + "\"");
            }
            Converted entry;
            if (!is_dual_mono(*audio)) {
                const std::string stem = clip->audio_path.empty()
                                             ? std::string("clip")
                                             : std::filesystem::path(clip->audio_path).stem().string();
                const std::filesystem::path file = free_name(directory, stem + suffix(source));
                auto mono = std::make_shared<AudioClipBuffer>(to_mono(*audio, source));
                written.push_back(file);
                // 32-bit float: the conversion loses nothing, whatever the source's bit depth.
                if (!write_mono_wav_file(file, mono->samples_l.data(), mono->frame_count(), mono->sample_rate,
                                         WavBitDepth::Float32)) {
                    return fail("Cannot write " + file.string());
                }
                entry = {file.string(), std::move(mono)};
            }
            found = done.emplace(key, std::move(entry)).first;
        }
        if (found->second.audio != nullptr) {
            replacements.push_back({ref.track_id, ref.clip_id, found->second.path, found->second.audio});
        }
    }
    if (replacements.empty()) {
        return fail(done.empty() ? "No audio clip to convert" : "Already mono: nothing to convert");
    }
    if (!bus.replace_clip_audio("Convert to Mono", replacements)) {
        return fail("The clips could not be changed");
    }
    return MonoConversionResult{static_cast<int>(replacements.size()), {}};
}

} // namespace baccan::core
