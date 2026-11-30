#include "core/sampler_zones.hpp"

#include "core/sample_processing.hpp"
#include "core/sfz_import.hpp"
#include "core/wav_smpl.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <set>
#include <system_error>

namespace baccan::core {
namespace {

float finite_in(float value, float low, float high, float fallback) noexcept {
    return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
}

std::string resolved_key(const std::string& path, const std::filesystem::path& base_dir) {
    std::filesystem::path file(path);
    if (file.is_relative() && !base_dir.empty()) {
        file = base_dir / file;
    }
    return file.lexically_normal().string();
}

} // namespace

void sanitize_zone(SampleZone& zone, std::uint64_t frames) noexcept {
    zone.key_low = std::min<std::uint8_t>(zone.key_low, 127);
    zone.key_high = std::min<std::uint8_t>(zone.key_high, 127);
    if (zone.key_low > zone.key_high) {
        std::swap(zone.key_low, zone.key_high);
    }
    zone.root_key = std::min<std::uint8_t>(zone.root_key, 127);
    zone.velocity_low = std::clamp<std::uint8_t>(zone.velocity_low, 1, 127);
    zone.velocity_high = std::clamp<std::uint8_t>(zone.velocity_high, 1, 127);
    if (zone.velocity_low > zone.velocity_high) {
        std::swap(zone.velocity_low, zone.velocity_high);
    }
    zone.tune_cents = finite_in(zone.tune_cents, -kZoneMaxTuneCents, kZoneMaxTuneCents, 0.0F);
    zone.gain_db = finite_in(zone.gain_db, kZoneGainFloorDb, kZoneGainCeilingDb, 0.0F);
    zone.pan = finite_in(zone.pan, -1.0F, 1.0F, 0.0F);
    zone.crossfade_ms = finite_in(zone.crossfade_ms, 0.0F, kZoneMaxCrossfadeMs, 0.0F);
    if (static_cast<std::uint8_t>(zone.loop) > static_cast<std::uint8_t>(ZoneLoop::UntilRelease)) {
        zone.loop = ZoneLoop::Off;
    }
    if (zone.envelope.has_value()) {
        ZoneEnvelope& e = *zone.envelope;
        e.attack_s = finite_in(e.attack_s, 0.0F, kZoneMaxStageSeconds, 0.0F);
        e.hold_s = finite_in(e.hold_s, 0.0F, kZoneMaxStageSeconds, 0.0F);
        e.decay_s = finite_in(e.decay_s, 0.0F, kZoneMaxStageSeconds, 0.0F);
        e.sustain = finite_in(e.sustain, 0.0F, 1.0F, 1.0F);
        e.release_s = finite_in(e.release_s, 0.0F, kZoneMaxStageSeconds, 0.03F);
    }
    zone.sequence_length = std::clamp<std::uint16_t>(zone.sequence_length, 1, 128);
    zone.sequence_position = std::clamp<std::uint16_t>(zone.sequence_position, 1, zone.sequence_length);
    zone.random_low = finite_in(zone.random_low, 0.0F, 1.0F, 0.0F);
    zone.random_high = finite_in(zone.random_high, 0.0F, 1.0F, 1.0F);
    zone.velocity_track = finite_in(zone.velocity_track, -1.0F, 1.0F, -1.0F);
    if (frames == 0) {
        return; // a missing sample: keep the points for when it comes back
    }
    const bool end_is_end = zone.end == 0 || zone.end >= frames;
    const bool loop_end_is_end = zone.loop_end == 0;
    const ZonePoints p = resolve_zone_points(zone, frames);
    zone.start = p.start;
    zone.end = end_is_end ? 0 : p.end;
    zone.loop_start = p.loop_start;
    zone.loop_end = loop_end_is_end || p.loop_end == p.end ? 0 : p.loop_end;
}

namespace {
std::atomic<std::size_t> audio_budget{kMaxInstrumentAudioBytes};
} // namespace

std::size_t instrument_audio_budget() noexcept { return audio_budget.load(std::memory_order_relaxed); }
void set_instrument_audio_budget_for_tests(std::size_t bytes) noexcept { audio_budget.store(bytes); }

void sanitize_sound(SoundReference& sound) {
    const auto text = [](std::string& s, std::size_t most) {
        std::erase_if(s, [](unsigned char c) { return c < 0x20 && c != '\n' && c != '\t'; });
        if (s.size() > most) {
            std::size_t cut = most;
            while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0U) == 0x80U) {
                --cut; // not inside a UTF-8 character
            }
            s.resize(cut);
        }
    };
    const auto list = [&text](std::vector<std::string>& v, std::size_t entries, std::size_t most) {
        if (v.size() > entries) {
            v.resize(entries);
        }
        for (std::string& s : v) {
            text(s, most);
        }
        std::erase_if(v, [](const std::string& s) { return s.empty(); });
    };
    for (std::string* s : {&sound.origin, &sound.pack_id, &sound.pack_name, &sound.pack_version, &sound.instrument_id,
                           &sound.instrument_name, &sound.category, &sound.source_version, &sound.licence}) {
        text(*s, kSoundTextLength);
    }
    text(sound.source, kSoundLongTextLength);
    text(sound.path, 4096);
    list(sound.authors, 32, kSoundTextLength);
    list(sound.requests, 32, kSoundLongTextLength);
    list(sound.notes, kSoundMaxNotes, kSoundLongTextLength);
    if (sound.presets.size() > 64) {
        sound.presets.resize(64);
    }
    for (InstrumentPreset& p : sound.presets) {
        text(p.name, kSoundTextLength);
        if (p.params.size() > 128) {
            p.params.resize(128);
        }
    }
}

std::optional<std::uint32_t> free_zone_id(const DeviceInstanceModel& device) noexcept {
    std::uint32_t id = 0;
    for (const SampleSlotModel& s : device.samples) { // sorted by slot
        if (s.slot != id) {
            break;
        }
        ++id;
    }
    return id < kSamplerMaxZones ? std::optional<std::uint32_t>(id) : std::nullopt;
}

bool SampleCache::load(SampleSlotModel& slot, const std::filesystem::path& base_dir) {
    const std::string key = resolved_key(slot.audio_path, base_dir);
    if (const auto it = buffers_.find(key); it != buffers_.end()) {
        slot.source = it->second;
        slot.buffer = it->second;
        return it->second != nullptr;
    }
    const bool ok = load_sample_slot_audio(slot, base_dir);
    buffers_.emplace(key, slot.source);
    return ok;
}

void SampleCache::adopt(const DeviceInstanceModel& device) {
    for (const SampleSlotModel& s : device.samples) {
        if (s.source != nullptr && !s.processing.any()) {
            buffers_.emplace(resolved_key(s.audio_path, {}), s.source);
        }
    }
}

SampleSlotModel make_sampler_zone(const std::filesystem::path& file, SampleCache* cache) {
    std::error_code ec;
    std::filesystem::path full = std::filesystem::weakly_canonical(file, ec);
    if (ec || full.empty()) {
        full = file;
    }
    SampleSlotModel out;
    out.slot = kNewZone;
    out.name = file.filename().string();
    out.audio_path = full.string();
    out.credit = library_credit(full);
    if (cache != nullptr) {
        (void)cache->load(out);
    } else {
        (void)load_sample_slot_audio(out);
    }
    if (out.buffer != nullptr) {
        // The first forward loop the file declares (alternating and backward loops are not played).
        if (const auto info = read_wav_sampler_info(full)) {
            const std::uint64_t frames = out.buffer->frame_count();
            for (const WavLoop& loop : info->loops) {
                if (loop.type == 0 && loop.start < frames && loop.end > loop.start + 1) {
                    out.zone.loop = ZoneLoop::Forward;
                    out.zone.loop_start = loop.start;
                    out.zone.loop_end = loop.end >= frames ? 0 : loop.end;
                    break;
                }
            }
        }
    }
    return out;
}

bool apply_root_from_file(SampleSlotModel& zone) {
    if (zone.buffer == nullptr) {
        return false;
    }
    const auto info = read_wav_sampler_info(zone.audio_path);
    if (!info.has_value()) {
        return false;
    }
    const std::uint64_t frames = zone.buffer->frame_count();
    for (const WavLoop& loop : info->loops) {
        if (loop.type == 0 && loop.start == 0 && loop.end >= frames && frames >= 2 && frames <= kSingleCycleFrames) {
            // One cycle: it sounds at the sample rate divided by its length.
            const double hz = static_cast<double>(zone.buffer->sample_rate) / static_cast<double>(frames);
            const double midi = 69.0 + 12.0 * std::log2(hz / 440.0);
            const long key = std::lround(midi);
            if (key < 0 || key > 127) {
                return false;
            }
            zone.zone.root_key = static_cast<std::uint8_t>(key);
            zone.zone.tune_cents = static_cast<float>(std::round((static_cast<double>(key) - midi) * 100.0)) + 0.0F;
            return true;
        }
    }
    // 0, 60 and 69 (A4) are what editors write when nobody set a note: analysis decides then.
    if (info->unity_note == 0 || info->unity_note == 60 || info->unity_note == 69 || info->unity_note > 127) {
        return false;
    }
    zone.zone.root_key = static_cast<std::uint8_t>(info->unity_note);
    zone.zone.tune_cents = 0.0F - std::round(info->unity_cents);
    return true;
}

std::optional<FrameSpan> signal_bounds(const AudioClipBuffer& buffer, std::uint64_t from, std::uint64_t to,
                                       float threshold_db) {
    to = std::min<std::uint64_t>(to, buffer.frame_count());
    const float threshold = std::pow(10.0F, threshold_db / 20.0F);
    const auto loud = [&](std::uint64_t i) {
        return std::fabs(buffer.samples_l[i]) > threshold || std::fabs(buffer.samples_r[i]) > threshold;
    };
    std::uint64_t first = from;
    while (first < to && !loud(first)) {
        ++first;
    }
    if (first >= to) {
        return std::nullopt;
    }
    std::uint64_t last = to;
    while (last > first + 1 && !loud(last - 1)) {
        --last;
    }
    return FrameSpan{first, last};
}

bool auto_trim_zone(SampleSlotModel& slot, float threshold_db) {
    if (slot.buffer == nullptr) {
        return false;
    }
    const std::uint64_t frames = slot.buffer->frame_count();
    const auto span = signal_bounds(*slot.buffer, 0, frames, threshold_db);
    if (!span.has_value()) {
        return false;
    }
    // Keep 1 ms before the first loud sample (the soft start of an attack) and 10 ms of tail.
    const double rate = slot.buffer->sample_rate;
    const auto lead = static_cast<std::uint64_t>(rate * 0.001);
    const auto tail = static_cast<std::uint64_t>(rate * 0.010);
    std::uint64_t start = span->begin > lead ? span->begin - lead : 0;
    std::uint64_t end = std::min(frames, span->end + tail);
    if (slot.zone.loop != ZoneLoop::Off) { // loop points stay, and the region keeps them
        const ZonePoints p = resolve_zone_points(slot.zone, frames);
        start = std::min(start, p.loop_start);
        end = std::max(end, p.loop_end);
    } else {
        slot.zone.loop_start = 0;
        slot.zone.loop_end = 0;
    }
    slot.zone.start = start;
    slot.zone.end = end >= frames ? 0 : end;
    sanitize_zone(slot.zone, frames);
    return true;
}

std::string note_name(int midi_note) {
    static constexpr const char* kNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const int note = std::clamp(midi_note, 0, 127);
    return std::string(kNames[note % 12]) + std::to_string(note / 12 - 1);
}

std::optional<int> parse_note(std::string_view text) noexcept {
    if (text.empty()) {
        return std::nullopt;
    }
    int number = 0;
    const char* end = text.data() + text.size();
    if (const auto [ptr, ec] = std::from_chars(text.data(), end, number); ec == std::errc{} && ptr == end) {
        return number >= 0 && number <= 127 ? std::optional<int>(number) : std::nullopt;
    }
    static constexpr int kOffsets[] = {9, 11, 0, 2, 4, 5, 7}; // A B C D E F G
    const int letter = std::toupper(static_cast<unsigned char>(text[0]));
    if (letter < 'A' || letter > 'G') {
        return std::nullopt;
    }
    int semitone = kOffsets[letter - 'A'];
    std::size_t i = 1;
    if (i < text.size() && (text[i] == '#' || text[i] == 'b')) {
        semitone += text[i] == '#' ? 1 : -1;
        ++i;
    }
    int octave = 0;
    const auto [ptr, ec] = std::from_chars(text.data() + i, end, octave);
    if (ec != std::errc{} || ptr != end || octave < -2 || octave > 10) {
        return std::nullopt;
    }
    const int note = (octave + 1) * 12 + semitone;
    return note >= 0 && note <= 127 ? std::optional<int>(note) : std::nullopt;
}

SamplerLayout sampler_layout(const DeviceInstanceModel& device) noexcept {
    if (device.samples.size() <= 1) {
        return SamplerLayout::Classic;
    }
    for (const SampleSlotModel& s : device.samples) {
        if (s.audio_path != device.samples.front().audio_path || s.zone.key_low != s.zone.key_high ||
            s.zone.key_low != s.zone.root_key) {
            return SamplerLayout::Zones;
        }
    }
    return SamplerLayout::Slices;
}

void spread_key_ranges(std::vector<SampleSlotModel>& zones) {
    std::set<int> roots;
    for (const SampleSlotModel& s : zones) {
        roots.insert(s.zone.root_key);
    }
    for (SampleSlotModel& s : zones) {
        const int root = s.zone.root_key;
        const auto here = roots.find(root);
        const int low = here == roots.begin() ? 0 : (*std::prev(here) + root) / 2 + 1;
        const auto next = std::next(here);
        const int high = next == roots.end() ? 127 : (root + *next) / 2;
        s.zone.key_low = static_cast<std::uint8_t>(low);
        s.zone.key_high = static_cast<std::uint8_t>(high);
    }
}

std::vector<SampleCredit> instrument_credits(const DeviceInstanceModel& device) {
    std::vector<SampleCredit> credits;
    for (const SampleSlotModel& s : device.samples) {
        if (!s.credit.empty() && std::ranges::find(credits, s.credit) == credits.end()) {
            credits.push_back(s.credit);
        }
    }
    return credits;
}

void overlay_credit(SampleCredit& credit, const SampleCredit& given) {
    for (const auto field : {&SampleCredit::author, &SampleCredit::source, &SampleCredit::licence}) {
        if (!(given.*field).empty()) {
            credit.*field = given.*field;
        }
    }
}

std::optional<std::uint64_t> move_slice_start(std::vector<SampleSlotModel>& zones, std::uint32_t zone_id,
                                              std::uint64_t frame) {
    SampleSlotModel* moved = nullptr;
    for (SampleSlotModel& z : zones) {
        if (z.slot == zone_id) {
            moved = &z;
        }
    }
    if (moved == nullptr || moved->buffer == nullptr) {
        return std::nullopt;
    }
    const std::uint64_t frames = moved->buffer->frame_count();
    const ZonePoints own = resolve_zone_points(moved->zone, frames);
    SampleSlotModel* previous = nullptr;
    std::uint64_t previous_start = 0;
    for (SampleSlotModel& z : zones) {
        if (&z == moved || z.audio_path != moved->audio_path) {
            continue;
        }
        const ZonePoints p = resolve_zone_points(z.zone, frames);
        if (p.start < own.start && (previous == nullptr || p.start > previous_start)) {
            previous = &z;
            previous_start = p.start;
        }
    }
    const std::uint64_t low = previous != nullptr ? previous_start + 1 : 0;
    const std::uint64_t at = std::clamp<std::uint64_t>(frame, low, own.end - 1);
    if (previous != nullptr && resolve_zone_points(previous->zone, frames).end == own.start) {
        previous->zone.end = at;
    }
    moved->zone.start = at;
    return at;
}

SampleCredit credit_of_file(const ProjectModel& project, const std::string& audio_path) {
    for (const TrackModel& t : project.tracks) {
        if (t.instrument.has_value()) {
            for (const SampleSlotModel& s : t.instrument->slots()) {
                if (s.audio_path == audio_path && !s.credit.empty()) {
                    return s.credit;
                }
            }
        }
    }
    return {};
}

SampleCredit combined_credit(const ProjectModel& project, const std::vector<std::uint32_t>& track_ids,
                             const std::string& made) {
    std::vector<std::string> authors;
    std::vector<std::string> sources{made};
    std::vector<std::string> licences;
    const auto add = [](std::vector<std::string>& list, const std::string& value) {
        if (!value.empty() && std::ranges::find(list, value) == list.end()) {
            list.push_back(value);
        }
    };
    const auto take = [&](const SampleCredit& credit) {
        add(authors, credit.author);
        add(sources, credit.source);
        add(licences, credit.licence);
    };
    for (const TrackModel& t : project.tracks) {
        if (!track_ids.empty() && std::ranges::find(track_ids, t.track_id) == track_ids.end()) {
            continue;
        }
        if (t.instrument.has_value()) {
            for (const SampleSlotModel& s : t.instrument->slots()) {
                take(s.credit);
            }
        }
    }
    const auto join = [](const std::vector<std::string>& list, const char* separator) {
        std::string out;
        for (const std::string& item : list) {
            out += (out.empty() ? "" : separator) + item;
        }
        return out;
    };
    SampleCredit credit{join(authors, ", "), join(sources, "; "), join(licences, ", ")};
    sanitize_credit(credit);
    return credit;
}

} // namespace baccan::core
