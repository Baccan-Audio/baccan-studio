#include "core/flp_import.hpp"

#include "core/wav_io.hpp"

#include <baccan_synth/multi_synth_dsp.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>

namespace baccan::core {

namespace {

namespace fs = std::filesystem;

std::string to_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool has_any(std::string_view text, std::initializer_list<std::string_view> words) {
    return std::ranges::any_of(words, [text](std::string_view w) {
        return text.find(w) != std::string_view::npos;
    });
}

std::string file_name_of(std::string_view raw_path) {
    const std::size_t slash = raw_path.find_last_of("\\/");
    return std::string(slash == std::string_view::npos ? raw_path : raw_path.substr(slash + 1));
}

std::uint32_t bgr_to_rgba(std::uint32_t bgr) noexcept {
    const std::uint32_t r = bgr & 0xFFU;
    const std::uint32_t g = (bgr >> 8U) & 0xFFU;
    const std::uint32_t b = (bgr >> 16U) & 0xFFU;
    return (r << 24U) | (g << 16U) | (b << 8U) | 0xFFU;
}

/// FL volume curves are not linear; 40·log10 (squared amplitude) is a close approximation:
/// channel 10000 (78 %) → 0 dB, 12800 → +4.3 dB; insert fader 12800 → 0 dB.
float fl_volume_to_db(double value, double unity) noexcept {
    if (value <= 0.0) {
        return -60.0F;
    }
    return static_cast<float>(std::clamp(40.0 * std::log10(value / unity), -60.0, 6.0));
}

// ---- Instrument mapping ---------------------------------------------------------------------

struct InstrumentChoice {
    std::string plugin_id;   ///< "baccan.synth" or "baccan.drums"
    std::string preset;      ///< Synth preset name (empty = defaults)
    bool chiptune = false;   ///< Square-wave 8-bit patch
    int drum_key = -1;       ///< Sampler one-shot: remap every note to this GM key
};

int gm_drum_key(std::string_view t) {
    if (has_any(t, {"open hat", "openhat", "open hh", "ohh", "hat open", "oh "})) {
        return 46;
    }
    if (has_any(t, {"hat", "hh", "hihat"})) {
        return 42;
    }
    if (has_any(t, {"kick", "bd ", "bassdrum", "bass drum"})) {
        return 36;
    }
    if (has_any(t, {"snare", "sd "})) {
        return 38;
    }
    if (has_any(t, {"clap", "snap"})) {
        return 39;
    }
    if (has_any(t, {"rim", "stick"})) {
        return 37;
    }
    if (has_any(t, {"crash", "cymbal", "splash", "china"})) {
        return 49;
    }
    if (has_any(t, {"ride"})) {
        return 51;
    }
    if (has_any(t, {"tom"})) {
        return 45;
    }
    if (has_any(t, {"perc", "shaker", "tamb", "cowbell", "conga", "bongo", "block"})) {
        return 39;
    }
    return -1;
}

InstrumentChoice choose_instrument(const flp::Channel& ch, std::string_view insert_name) {
    const std::string t = to_lower(ch.name + " " + ch.plugin_internal + " " +
                                   file_name_of(ch.sample_path) + " " + std::string(insert_name));
    InstrumentChoice c;
    c.plugin_id = "baccan.synth";

    if (ch.type == flp::ChannelType::Sampler) {
        if (const int key = gm_drum_key(t); key >= 0) {
            c.plugin_id = "baccan.drums";
            c.drum_key = key;
            return c;
        }
    }
    if (has_any(t, {"fpc", "drum", " kit", "drumaxx", "battery", "addictive", "superior",
                    "ezdrummer", "slicex", "slicer", "beat"})) {
        c.plugin_id = "baccan.drums";
        return c;
    }
    if (has_any(t, {"bass", "808", "sub "})) {
        c.preset = "Reese Sub Bass";
    } else if (has_any(t, {"8bit", "8-bit", "8 bit", "chip", "nes", "gameboy", "magical",
                           "square", "retro", "pulse"})) {
        c.preset = "Init Classic Saw";
        c.chiptune = true;
    } else if (has_any(t, {"spiccato", "pizz", "pluck", "harp", "guitar", "arp", "staccato",
                           "koto", "sitar", "mandolin"})) {
        c.preset = "Pluck Arp";
    } else if (has_any(t, {"brass", "horn", "trumpet", "trombone", "tuba", "sax"})) {
        c.preset = "80s Synth Brass";
    } else if (has_any(t, {"piano", "keys", "rhodes", "organ", "bell", "celest", "glock",
                           "marimba", "vibra", "music box", "xylo", "ep "})) {
        c.preset = "Crystal Bell Keys";
    } else if (has_any(t, {"string", "violin", "viola", "cello", "orch", "ensemble"})) {
        c.preset = "PWM Hollow Strings";
    } else if (has_any(t, {"pad", "choir", "atmos", "ambient", "drone", "texture", "vox",
                           "voice"})) {
        c.preset = "Warm Analog Pad";
    } else if (has_any(t, {"lead", "saw", "synth", "flex", "sytrus", "harmor", "serum",
                           "vital", "massive"})) {
        c.preset = "Wide SuperSaw Lead";
    } else {
        c.preset = "Init Classic Saw";
    }
    return c;
}

std::vector<std::pair<std::uint32_t, float>> synth_params_for(const InstrumentChoice& c) {
    std::vector<std::pair<std::uint32_t, float>> params;
    for (const auto& preset : synth::kSynthFactoryPresets) {
        if (c.preset == preset.name) {
            for (std::uint32_t i = 0; i < preset.values.size(); ++i) {
                params.emplace_back(i, preset.values[i]);
            }
            break;
        }
    }
    if (c.chiptune && !params.empty()) {
        const auto set = [&params](std::uint32_t id, float v) {
            for (auto& [pid, val] : params) {
                if (pid == id) {
                    val = v;
                }
            }
        };
        set(synth::kOsc1Waveform, 2.0F / 3.0F); // Square
        set(synth::kOsc2Waveform, 2.0F / 3.0F);
        set(3, 1.0F);   // cutoff fully open
        set(4, 0.0F);   // resonance
        set(6, 0.0F);   // attack
        set(8, 0.85F);  // sustain
        set(9, 0.08F);  // release
        set(16, 0.0F);  // osc2 mix
        set(17, 0.0F);  // unison voices
    }
    return params;
}

/// Maps an FL mixer effect to a Baccan first-party effect id (empty = unsupported).
std::string map_effect(const flp::InsertSlot& slot) {
    const std::string t = to_lower(slot.plugin_internal + " " + slot.name);
    if (has_any(t, {"reverb", "reeverb", "verb", "valhalla", "room", "hall", "plate"})) {
        return "baccan.reverb";
    }
    if (has_any(t, {"delay", "echo"})) {
        return "baccan.delay";
    }
    if (has_any(t, {"chorus", "flanger", "phaser", "ensemble", "vibrato"})) {
        return "baccan.chorus";
    }
    if (has_any(t, {"eq", "equo", "equaliz", "filter"})) {
        return "baccan.eq3";
    }
    if (has_any(t, {"comp", "limiter", "maximus", "emphasizer", "clipper", "glue",
                    "multiband", "transient", "ott"})) {
        return "baccan.compressor";
    }
    return {};
}

// ---- Sample resolution -----------------------------------------------------------------------

class SampleResolver {
public:
    SampleResolver(const fs::path& flp_path, const FlpImportOptions& opts)
        : max_files_(opts.max_indexed_files) {
        roots_.push_back(flp_path.parent_path());
        for (const fs::path& p : opts.sample_search_dirs) {
            roots_.push_back(p);
        }
    }

    /// Returns the resolved path (empty if not found).
    fs::path resolve(const std::string& raw) {
        if (raw.empty()) {
            return {};
        }
        std::string unix_path = raw;
        std::ranges::replace(unix_path, '\\', '/');
        std::error_code ec;
        if (unix_path.front() == '/' && fs::exists(unix_path, ec)) {
            return unix_path;
        }
        build_index();
        const std::string key = to_lower(file_name_of(raw));
        if (const auto it = index_.find(key); it != index_.end()) {
            return it->second;
        }
        // Same name with a .wav extension (e.g. sample exported/converted to WAV).
        const std::string stem = fs::path(key).stem().string();
        if (const auto it = index_.find(stem + ".wav"); it != index_.end()) {
            return it->second;
        }
        return {};
    }

private:
    void build_index() {
        if (indexed_) {
            return;
        }
        indexed_ = true;
        std::size_t visited = 0;
        for (const fs::path& root : roots_) {
            std::error_code ec;
            if (root.empty() || !fs::is_directory(root, ec)) {
                continue;
            }
            fs::recursive_directory_iterator it(
                root, fs::directory_options::skip_permission_denied, ec);
            for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (++visited > max_files_) {
                    return;
                }
                if (!it->is_regular_file(ec)) {
                    continue;
                }
                const std::string name = to_lower(it->path().filename().string());
                index_.try_emplace(name, it->path());
            }
        }
    }

    std::vector<fs::path> roots_;
    std::size_t max_files_;
    bool indexed_ = false;
    std::unordered_map<std::string, fs::path> index_;
};

// ---- Conversion ------------------------------------------------------------------------------

class Converter {
public:
    Converter(const flp::Project& flp, const fs::path& flp_path, const FlpImportOptions& opts,
              FlpImportReport& rep)
        : flp_(flp), flp_path_(flp_path), samples_(flp_path, opts), rep_(rep) {}

    ProjectModel run() {
        ProjectModel proj;
        proj.title = flp_.title.empty() ? flp_path_.stem().string() : flp_.title;
        proj.transport.bpm = std::clamp(flp_.tempo, 20.0, 999.0);
        proj.transport.time_sig_num = static_cast<std::uint8_t>(flp_.time_sig_num);
        proj.transport.time_sig_den = static_cast<std::uint8_t>(flp_.time_sig_den);
        ppq_ = static_cast<double>(flp_.ppq);
        proj_ = &proj;

        rep_.fl_version = flp_.fl_version;
        rep_.bpm = proj.transport.bpm;
        rep_.channels_total = flp_.channels.size();

        std::vector<flp::PlaylistItem> items = flp_.playlist;
        if (items.empty()) {
            items = sequence_patterns();
        }
        std::ranges::stable_sort(items, {}, &flp::PlaylistItem::position);

        std::size_t muted = 0;
        for (const flp::PlaylistItem& item : items) {
            if (item.muted) {
                ++muted;
                continue;
            }
            if (item.is_pattern) {
                add_pattern_item(item);
            } else {
                add_audio_item(item);
            }
        }
        if (muted > 0U) {
            warn(std::to_string(muted) +
                                    " muted playlist item(s) were not imported");
        }

        double song_end = 4.0;
        for (const TrackModel& t : proj.tracks) {
            for (const ClipModel& c : t.clips) {
                song_end = std::max(song_end, c.start_beat + c.length_beats);
            }
        }
        proj.transport.loop_start_beats = 0.0;
        proj.transport.loop_end_beats = song_end;

        apply_master(proj);
        report_unused_channels();

        // Playlist time markers (kind 0) → Timeline markers (M14)
        std::size_t skipped_markers = 0;
        for (const flp::TimeMarker& tm : flp_.markers) {
            if (tm.kind != 0U) {
                ++skipped_markers; // time-signature / action markers
                continue;
            }
            MarkerModel m;
            m.marker_id = proj.next_marker_id++;
            m.beat = static_cast<double>(tm.position) / ppq_;
            m.name = tm.name.empty() ? "Marker " + std::to_string(m.marker_id) : tm.name;
            proj.markers.push_back(std::move(m));
        }
        std::ranges::stable_sort(proj.markers, {}, &MarkerModel::beat);
        if (!proj.markers.empty()) {
            rep_.mappings.push_back(std::to_string(proj.markers.size()) + " playlist marker(s) imported");
        }
        if (skipped_markers > 0U) {
            warn(std::to_string(skipped_markers) +
                 " time-signature / action marker(s) were not imported");
        }

        // Present tracks in FL channel-rack order (instrument before audio for a channel).
        std::ranges::stable_sort(order_, {}, &std::pair<int, std::uint32_t>::first);
        std::vector<TrackModel> sorted;
        sorted.reserve(proj.tracks.size());
        for (const auto& [iid, tid] : order_) {
            if (TrackModel* t = proj.find_track(tid); t != nullptr) {
                sorted.push_back(std::move(*t));
            }
        }
        proj.tracks = std::move(sorted);
        return proj;
    }

private:
    struct TrackRef {
        std::size_t instrument = npos;
        std::size_t audio = npos;
        int drum_key = -1;
        int sampler_audio = -1; ///< -1 unknown, 0 instrument, 1 audio clips
    };
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    std::vector<flp::PlaylistItem> sequence_patterns() {
        std::vector<flp::PlaylistItem> items;
        std::uint32_t pos = 0;
        const auto bar = static_cast<std::uint32_t>(ppq_ * 4.0);
        for (const flp::Pattern& pat : flp_.patterns) {
            if (pat.notes.empty()) {
                continue;
            }
            std::uint32_t end = 0;
            for (const flp::Note& n : pat.notes) {
                end = std::max(end, n.position + std::max<std::uint32_t>(n.length, 1));
            }
            flp::PlaylistItem it;
            it.position = pos;
            it.length = std::max(bar, (end + bar - 1U) / bar * bar);
            it.ref = pat.id;
            items.push_back(it);
            pos += it.length;
        }
        if (!items.empty()) {
            warn("The playlist is empty: patterns were placed one after "
                                    "another");
        }
        return items;
    }

    const flp::Insert* insert_for(const flp::Channel& ch) const {
        return ch.mixer_insert > 0 ? flp_.find_insert(ch.mixer_insert) : nullptr;
    }

    void apply_strip(TrackModel& trk, const flp::Channel& ch) const {
        float db = fl_volume_to_db(ch.volume, 10000.0);
        float pan = static_cast<float>(ch.pan - 6400) / 6400.0F;
        if (const flp::Insert* ins = insert_for(ch); ins != nullptr) {
            db += fl_volume_to_db(ins->volume, 12800.0);
            pan += static_cast<float>(ins->pan) / 6400.0F;
            add_effects(trk.inserts, *ins, trk.name);
        }
        trk.strip.gain_db = std::clamp(db, -60.0F, 6.0F);
        trk.strip.pan = std::clamp(pan, -1.0F, 1.0F);
        trk.strip.mute = !ch.enabled;
    }

    void add_effects(std::array<std::optional<DeviceInstanceModel>, 4>& slots,
                     const flp::Insert& ins, const std::string& owner) const {
        std::size_t next = 0;
        for (const flp::InsertSlot& slot : ins.slots) {
            const std::string fx = map_effect(slot);
            const std::string label =
                slot.name.empty() ? slot.plugin_internal : slot.name;
            if (fx.empty()) {
                warn("Effect '" + label + "' on " + owner +
                                        " has no Baccan equivalent (skipped)");
                continue;
            }
            const bool dup = std::ranges::any_of(slots, [&fx](const auto& s) {
                return s.has_value() && s->plugin_id == fx;
            });
            if (dup) {
                continue;
            }
            if (next >= slots.size()) {
                warn("Effect '" + label + "' on " + owner +
                                        " skipped: only 4 insert slots");
                continue;
            }
            slots[next++] = DeviceInstanceModel{proj_->next_instance_id++, fx, {}, ""};
            rep_.mappings.push_back("FX " + label + " (" + owner + ") → " + fx);
        }
    }

    void apply_master(ProjectModel& proj) const {
        if (const flp::Insert* master = flp_.find_insert(0); master != nullptr) {
            proj.master.strip.gain_db = fl_volume_to_db(master->volume, 12800.0);
            proj.master.strip.pan = std::clamp(static_cast<float>(master->pan) / 6400.0F, -1.0F,
                                               1.0F);
            add_effects(proj.master.inserts, *master, "Master");
        }
    }

    std::string insert_name(const flp::Channel& ch) const {
        const flp::Insert* ins = insert_for(ch);
        return ins != nullptr ? ins->name : std::string{};
    }

    std::string display_name(const flp::Channel& ch) const {
        if (!ch.name.empty()) {
            return ch.name;
        }
        if (!ch.sample_path.empty()) {
            return fs::path(file_name_of(ch.sample_path)).stem().string();
        }
        return ch.plugin_internal.empty() ? "Channel " + std::to_string(ch.iid + 1)
                                          : ch.plugin_internal;
    }

    TrackModel* instrument_track(const flp::Channel& ch, int* drum_key) {
        TrackRef& ref = refs_[ch.iid];
        if (ref.instrument == npos) {
            const InstrumentChoice choice = choose_instrument(ch, insert_name(ch));
            TrackModel trk;
            trk.track_id = proj_->next_track_id++;
            trk.kind = TrackCategory::Instrument;
            trk.name = display_name(ch);
            trk.color_rgba = ch.has_color ? bgr_to_rgba(ch.color_bgr) : 0xD49B3DFFU;
            std::vector<std::pair<std::uint32_t, float>> params;
            if (choice.plugin_id == "baccan.synth") {
                params = synth_params_for(choice);
            }
            trk.instrument =
                DeviceInstanceModel{proj_->next_instance_id++, choice.plugin_id, params, ""};
            apply_strip(trk, ch);
            std::string src = ch.plugin_internal.empty()
                                  ? (ch.type == flp::ChannelType::Sampler ? "Sampler" : "?")
                                  : ch.plugin_internal;
            std::string line = trk.name + " (" + src + ") → " + choice.plugin_id;
            if (!choice.preset.empty()) {
                line += " / " + choice.preset + (choice.chiptune ? " (square)" : "");
            }
            if (choice.drum_key >= 0) {
                line += " / GM note " + std::to_string(choice.drum_key);
            }
            rep_.mappings.push_back(line);
            ref.drum_key = choice.drum_key;
            ref.instrument = proj_->tracks.size();
            order_.push_back({ch.iid, trk.track_id});
            proj_->tracks.push_back(std::move(trk));
            ++rep_.instrument_tracks;
        }
        *drum_key = ref.drum_key;
        return &proj_->tracks[ref.instrument];
    }

    using SampleEntry = std::pair<std::string, std::shared_ptr<const AudioClipBuffer>>;

    /// Loads (once) the WAV referenced by a channel. Missing / unsupported files yield a null
    /// buffer and are reported.
    const SampleEntry& sample_for(const flp::Channel& ch) {
        auto [it, inserted] = buffers_.try_emplace(ch.iid);
        if (!inserted || ch.sample_path.empty()) {
            return it->second;
        }
        const fs::path resolved = samples_.resolve(ch.sample_path);
        if (resolved.empty()) {
            if (std::ranges::find(rep_.missing_samples, ch.sample_path) ==
                rep_.missing_samples.end()) {
                rep_.missing_samples.push_back(ch.sample_path);
            }
        } else if (to_lower(resolved.extension().string()) != ".wav") {
            warn("Sample '" + resolved.filename().string() +
                 "' is not a WAV file (only WAV is supported)");
        } else if (auto buf = load_wav_file(resolved); buf != nullptr && buf->frame_count() > 0) {
            it->second = {resolved.string(), std::move(buf)};
        } else {
            warn("Cannot decode sample '" + resolved.string() + "'");
        }
        return it->second;
    }

    /// Skips channels that cannot produce sound in Baccan. Returns true if `ch` is importable.
    bool importable(const flp::Channel& ch) {
        if (ch.type == flp::ChannelType::Automation) {
            warn_once(ch, "automation clips are not imported yet");
            return false;
        }
        if (ch.type == flp::ChannelType::Layer) {
            warn_once(ch, "layer channels are not supported");
            return false;
        }
        const std::string internal = to_lower(ch.plugin_internal);
        if (internal == "midi out" || internal == "fruity dance") {
            warn_once(ch, "'" + ch.plugin_internal + "' does not produce audio (skipped)");
            return false;
        }
        return true;
    }

    /// Sampler channels whose WAV is available and that play (almost) a single key are
    /// imported as audio clips at the note positions: the real sound instead of a synth.
    bool sampler_as_audio(const flp::Channel& ch) {
        TrackRef& ref = refs_[ch.iid];
        if (ref.sampler_audio >= 0) {
            return ref.sampler_audio == 1;
        }
        ref.sampler_audio = 0;
        if (ch.type == flp::ChannelType::Sampler && !ch.sample_path.empty()) {
            std::set<int> keys;
            for (const flp::Pattern& pat : flp_.patterns) {
                for (const flp::Note& n : pat.notes) {
                    if (n.channel == ch.iid) {
                        keys.insert(n.key);
                    }
                }
            }
            if (keys.size() <= 3U && sample_for(ch).second != nullptr) {
                ref.sampler_audio = 1;
                if (keys.size() > 1U || (!keys.empty() && *keys.begin() != 60)) {
                    warn_once(ch, "sampler notes imported as audio clips without pitch shifting");
                }
                rep_.mappings.push_back(display_name(ch) + " (Sampler) → audio clips from " +
                                        fs::path(sample_for(ch).first).filename().string());
            }
        }
        return ref.sampler_audio == 1;
    }

    TrackModel& audio_track(const flp::Channel& ch) {
        TrackRef& ref = refs_[ch.iid];
        if (ref.audio == npos) {
            TrackModel trk;
            trk.track_id = proj_->next_track_id++;
            trk.kind = TrackCategory::Audio;
            trk.name = display_name(ch);
            trk.color_rgba = ch.has_color ? bgr_to_rgba(ch.color_bgr) : 0x7F8C9AFFU;
            apply_strip(trk, ch);
            ref.audio = proj_->tracks.size();
            order_.push_back({ch.iid, trk.track_id});
            proj_->tracks.push_back(std::move(trk));
            ++rep_.audio_tracks;
        }
        return proj_->tracks[ref.audio];
    }

    void push_audio_clip(const flp::Channel& ch, double start_beat, double length_beats,
                         double offset_beats) {
        const SampleEntry& sample = sample_for(ch);
        TrackModel& trk = audio_track(ch);
        if (sample.second == nullptr) {
            return;
        }
        ClipModel clip;
        clip.clip_id = proj_->next_clip_id++;
        clip.kind = ClipKind::Audio;
        clip.name = trk.name;
        clip.start_beat = start_beat;
        clip.length_beats = std::max(0.25, length_beats);
        clip.audio_path = sample.first;
        clip.audio_buffer = sample.second;
        clip.source_offset_beats = std::max(0.0, offset_beats);
        trk.clips.push_back(std::move(clip));
        ++rep_.audio_clips;
    }

    void add_pattern_item(const flp::PlaylistItem& item) {
        const flp::Pattern* pat = flp_.find_pattern(item.ref);
        if (pat == nullptr || item.length == 0U) {
            return;
        }
        const double off = item.start_offset > 0.0 ? item.start_offset : 0.0;
        const double end = off + static_cast<double>(item.length);

        std::map<int, std::vector<const flp::Note*>> by_channel;
        for (const flp::Note& n : pat->notes) {
            const auto pos = static_cast<double>(n.position);
            if (pos >= off && pos < end) {
                by_channel[n.channel].push_back(&n);
            }
        }
        for (const auto& [chan_iid, notes] : by_channel) {
            const flp::Channel* ch = flp_.find_channel(chan_iid);
            if (ch == nullptr || !importable(*ch)) {
                continue;
            }
            used_.insert(chan_iid);
            const double item_start = static_cast<double>(item.position) / ppq_;

            if (sampler_as_audio(*ch)) {
                const AudioClipBuffer& buf = *sample_for(*ch).second;
                const double sample_beats = static_cast<double>(buf.frame_count()) /
                                            static_cast<double>(buf.sample_rate) *
                                            (proj_->transport.bpm / 60.0);
                for (const flp::Note* n : notes) {
                    push_audio_clip(*ch,
                                    item_start + (static_cast<double>(n->position) - off) / ppq_,
                                    sample_beats, 0.0);
                }
                continue;
            }

            int drum_key = -1;
            TrackModel* trk = instrument_track(*ch, &drum_key);
            ClipModel clip;
            clip.clip_id = proj_->next_clip_id++;
            clip.kind = ClipKind::Midi;
            clip.name = pat->name.empty() ? "Pattern " + std::to_string(pat->id) : pat->name;
            clip.start_beat = item_start;
            clip.length_beats = static_cast<double>(item.length) / ppq_;
            for (const flp::Note* n : notes) {
                MidiNote mn;
                mn.note_id = proj_->next_note_id++;
                mn.pitch = static_cast<std::uint8_t>(drum_key >= 0 ? drum_key : n->key);
                mn.velocity = static_cast<std::uint8_t>(std::clamp<int>(n->velocity, 1, 127));
                mn.start_beat = (static_cast<double>(n->position) - off) / ppq_;
                const double len_ticks = std::min<double>(
                    n->length == 0U ? ppq_ / 4.0 : static_cast<double>(n->length),
                    end - static_cast<double>(n->position));
                mn.length_beats = std::max(1.0 / 64.0, len_ticks / ppq_);
                clip.notes.push_back(mn);
            }
            rep_.notes += clip.notes.size();
            trk->clips.push_back(std::move(clip));
            ++rep_.midi_clips;
        }
    }

    void add_audio_item(const flp::PlaylistItem& item) {
        const flp::Channel* ch = flp_.find_channel(item.ref);
        if (ch == nullptr || item.length == 0U || !importable(*ch)) {
            return;
        }
        used_.insert(ch->iid);
        if (ch->sample_path.empty()) {
            warn_once(*ch, "audio clip without a sample path");
            return;
        }
        // Audio item offsets are stored in milliseconds of the source sample.
        const double offset_beats =
            item.start_offset > 0.0 ? item.start_offset / 1000.0 * (proj_->transport.bpm / 60.0)
                                    : 0.0;
        push_audio_clip(*ch, static_cast<double>(item.position) / ppq_,
                        static_cast<double>(item.length) / ppq_, offset_beats);
    }

    void warn_once(const flp::Channel& ch, const std::string& why) {
        if (warned_.insert(ch.iid).second) {
            warn("Channel '" + display_name(ch) + "': " + why);
        }
    }

    void warn(std::string msg) const {
        if (std::ranges::find(rep_.warnings, msg) == rep_.warnings.end()) {
            rep_.warnings.push_back(std::move(msg));
        }
    }

    void report_unused_channels() {
        for (const flp::Channel& ch : flp_.channels) {
            if (!used_.contains(ch.iid) && !warned_.contains(ch.iid)) {
                warn("Channel '" + display_name(ch) +
                                        "' is not used in the playlist (skipped)");
            }
        }
    }

    const flp::Project& flp_;
    fs::path flp_path_;
    SampleResolver samples_;
    FlpImportReport& rep_;
    ProjectModel* proj_ = nullptr;
    double ppq_ = 96.0;
    std::map<int, TrackRef> refs_;
    std::map<int, std::pair<std::string, std::shared_ptr<const AudioClipBuffer>>> buffers_;
    std::set<int> used_;
    std::set<int> warned_;
    std::vector<std::pair<int, std::uint32_t>> order_; ///< (channel iid, track id)
};

} // namespace

ProjectModel convert_flp_project(const flp::Project& flp, const std::filesystem::path& flp_path,
                                 const FlpImportOptions& options, FlpImportReport* report) {
    FlpImportReport local;
    Converter conv(flp, flp_path, options, report != nullptr ? *report : local);
    return conv.run();
}

std::optional<ProjectModel> import_flp_file(const std::filesystem::path& flp_path,
                                            const FlpImportOptions& options,
                                            FlpImportReport* report, std::string* error_out) {
    auto parsed = flp::read_flp_file(flp_path, error_out);
    if (!parsed.has_value()) {
        return std::nullopt;
    }
    return convert_flp_project(*parsed, flp_path, options, report);
}

std::string format_flp_import_report(const FlpImportReport& r) {
    std::string out;
    char buf[256];
    std::snprintf(buf, sizeof(buf),
                  "FL Studio %s · %.2f BPM · %zu channels\n"
                  "Created %zu instrument + %zu audio tracks · %zu MIDI clips (%zu notes) · "
                  "%zu audio clips\n",
                  r.fl_version.c_str(), r.bpm, r.channels_total, r.instrument_tracks,
                  r.audio_tracks, r.midi_clips, r.notes, r.audio_clips);
    out += buf;
    if (!r.mappings.empty()) {
        out += "\nMapping:\n";
        for (const std::string& m : r.mappings) {
            out += "  " + m + "\n";
        }
    }
    if (!r.missing_samples.empty()) {
        out += "\nMissing samples (add their folder and re-import):\n";
        for (const std::string& s : r.missing_samples) {
            out += "  " + s + "\n";
        }
    }
    if (!r.warnings.empty()) {
        out += "\nNotes:\n";
        for (const std::string& w : r.warnings) {
            out += "  " + w + "\n";
        }
    }
    return out;
}

} // namespace baccan::core
