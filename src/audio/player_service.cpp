#include "audio/player_service.hpp"

#include "core/audio_codecs.hpp"
#include "core/job_registry.hpp"
#include "core/param_text.hpp"
#include "core/sample_processing.hpp"
#include "core/sampler_zones.hpp"
#include "core/sfz_import.hpp"
#include "core/sound_pack.hpp"
#include "core/wav_smpl.hpp"

#if __has_include("baccan_sampler/player_parameters.hpp")
#include "baccan_sampler/player_parameters.hpp"
#define BACCAN_HAS_PLAYER_PARAMS 1
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <system_error>
#include <thread>

namespace baccan::audio::player {
namespace {

namespace fs = std::filesystem;
constexpr unsigned kDecodeThreads = 4;
/// More decoded audio than this is refused rather than filling the memory.
constexpr std::size_t kMaxMemoryBytes = core::kMaxInstrumentAudioBytes;
/// What `core::sanitize_sound` keeps.
constexpr std::size_t kMaxPresets = 64;

bool is_sfz(const fs::path& path) {
    std::string ext = path.extension().string();
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".sfz";
}

struct File {
    core::SampleSlotModel slot; ///< path and decoded audio
    std::optional<core::WavSamplerInfo> info;
};

/// Every parameter at its default.
std::vector<std::pair<std::uint32_t, float>> default_params() {
    std::vector<std::pair<std::uint32_t, float>> out;
#ifdef BACCAN_HAS_PLAYER_PARAMS
    for (const auto& d : baccan::sampler::player::kParams) {
        out.emplace_back(d.id, d.default_norm);
    }
#endif
    return out;
}

/// `values` applied to `params` (from `default_params`). Each unknown name is noted once, however
/// often it comes (AUDIT_2 M4: defaults were noted again for every preset, names compared by slug
/// against every parameter each time).
void apply_values(std::vector<std::pair<std::uint32_t, float>>& params, const core::NamedValues& values,
                  std::set<std::string>& notes) {
#ifdef BACCAN_HAS_PLAYER_PARAMS
    namespace player = baccan::sampler::player;
    static const std::map<std::string, std::size_t> by_slug = [] {
        std::map<std::string, std::size_t> m;
        for (std::size_t i = 0; i < player::kParams.size(); ++i) {
            m.emplace(core::param_slug(player::kParams[i].name), i);
        }
        return m;
    }();
    for (const auto& [name, value] : values) {
        if (const auto it = by_slug.find(core::param_slug(name)); it != by_slug.end()) {
            params[it->second].second = value;
        } else {
            notes.insert("Not reproduced: unknown parameter \"" + name + "\" in the instrument's settings");
            if (notes.size() > core::kSoundMaxNotes) { // only the first ones in order are kept
                notes.erase(std::prev(notes.end()));
            }
        }
    }
#else
    (void)params;
    (void)values;
    (void)notes;
#endif
}

/// What the file says, for the fields the instrument left to it.
void follow_file(core::SampleSlotModel& slot, const core::InstrumentZone& zone, const File& file, bool sfz) {
    const std::uint64_t frames = file.slot.buffer->frame_count();
    if (zone.loop_from_file && file.info.has_value()) {
        for (const core::WavLoop& loop : file.info->loops) {
            if (loop.type == 0 && loop.start < frames && loop.end > loop.start + 1) {
                slot.zone.loop = core::ZoneLoop::Forward;
                if (slot.zone.loop_start == 0 && slot.zone.loop_end == 0) {
                    slot.zone.loop_start = loop.start;
                    slot.zone.loop_end = loop.end >= frames ? 0 : loop.end;
                }
                break;
            }
        }
    }
    if (zone.root_from_file) {
        if (sfz) { // pitch_keycenter=sample: the note in the file, whatever it is
            if (file.info.has_value() && file.info->unity_note <= 127) {
                slot.zone.root_key = static_cast<std::uint8_t>(file.info->unity_note);
                slot.zone.tune_cents -= std::round(file.info->unity_cents);
            }
        } else {
            core::SampleSlotModel probe = file.slot;
            if (core::apply_root_from_file(probe)) {
                slot.zone.root_key = probe.zone.root_key;
                slot.zone.tune_cents += probe.zone.tune_cents;
            }
        }
    }
}

} // namespace

bool prepare(const Source& source, Prepared& out, std::string& error, Progress* progress,
             const core::SoundCatalog& catalog) {
    const auto started = std::chrono::steady_clock::now();
    const bool sfz = is_sfz(source.path);
    std::optional<core::InstrumentData> data =
        sfz ? core::import_sfz(source.path, nullptr, &error)
            : core::read_pack_instrument(source.path, source.instrument_id, &error);
    if (!data.has_value()) {
        return false;
    }
    if (sfz) {
        core::apply_catalog(catalog, source.path, *data);
    }

    // Every file once, a few at a time.
    std::map<fs::path, std::size_t> index;
    std::vector<File> files;
    for (const core::InstrumentZone& zone : data->zones) {
        if (index.try_emplace(zone.file, files.size()).second) {
            File file;
            file.slot.audio_path = zone.file.string();
            file.slot.name = zone.file.filename().string();
            files.push_back(std::move(file));
        }
    }
    if (progress != nullptr) {
        progress->total.store(files.size());
    }
    std::atomic<std::size_t> next{0};
    std::atomic<std::size_t> memory{0};
    const auto decode = [&] {
        for (std::size_t i = next++; i < files.size(); i = next++) {
            if ((progress != nullptr && progress->cancel.load()) || memory.load() > kMaxMemoryBytes) {
                return;
            }
            try {
                if (core::load_sample_slot_audio(files[i].slot)) {
                    memory += files[i].slot.buffer->frame_count() * 2U * sizeof(float);
                    files[i].info = core::read_wav_sampler_info(files[i].slot.audio_path);
                }
            } catch (const std::exception&) { // out of memory on one file: that file stays unread
                files[i].slot.source.reset();
                files[i].slot.buffer.reset();
            }
            if (progress != nullptr) {
                ++progress->done;
            }
        }
    };
    {
        const unsigned threads = std::clamp(std::thread::hardware_concurrency(), 1U, kDecodeThreads);
        std::vector<std::jthread> pool;
        for (unsigned t = 1; t < threads; ++t) {
            pool.emplace_back(decode);
        }
        decode();
    }
    if (progress != nullptr && progress->cancel.load()) {
        error = "Cancelled";
        return false;
    }
    if (memory.load() > kMaxMemoryBytes) {
        error = "The instrument needs more than 4 GiB of memory";
        return false;
    }

    out = {};
    out.files = files.size();
    out.memory_bytes = memory.load();
    for (const core::InstrumentZone& zone : data->zones) {
        const File& file = files[index.at(zone.file)];
        if (file.slot.buffer == nullptr || file.slot.buffer->frame_count() == 0) {
            ++out.zones_without_audio;
            continue;
        }
        core::SampleSlotModel slot = file.slot;
        slot.slot = static_cast<std::uint32_t>(out.zones.size());
        slot.zone = zone.zone;
        slot.credit = zone.credit;
        follow_file(slot, zone, file, sfz);
        core::sanitize_zone(slot.zone, slot.buffer->frame_count());
        out.zones.push_back(std::move(slot));
    }
    if (out.zones.empty()) {
        error = "None of the instrument's audio files can be read";
        return false;
    }
    out.sound = std::move(data->reference);
    if (out.zones_without_audio > 0) {
        out.sound.notes.push_back("Left out: " + std::to_string(out.zones_without_audio) +
                                  " zones whose audio cannot be read");
    }
    std::set<std::string> notes(out.sound.notes.begin(), out.sound.notes.end());
    out.params = default_params();
    apply_values(out.params, data->defaults, notes);
    out.sound.presets.push_back({"Instrument default", out.params});
    std::size_t presets = 0;
    for (const auto& [name, values] : data->presets) {
        if (++presets >= kMaxPresets) { // the instrument's default is one of them
            notes.insert("Left out: " + std::to_string(data->presets.size() - presets + 1) + " presets beyond " +
                         std::to_string(kMaxPresets - 1));
            break;
        }
        core::InstrumentPreset preset;
        preset.name = name;
        preset.params = out.params; // a preset starts from the instrument's own settings
        apply_values(preset.params, values, notes);
        out.sound.presets.push_back(std::move(preset));
    }
    out.sound.notes.assign(notes.begin(), notes.end());
    std::ranges::sort(out.sound.notes);
    const auto repeated = std::ranges::unique(out.sound.notes);
    out.sound.notes.erase(repeated.begin(), repeated.end());
    core::sanitize_sound(out.sound);
    out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return true;
}

std::string refusal(const core::ProjectModel& project, std::uint32_t track_id) {
    if (track_id == 0) {
        return {};
    }
    const core::TrackModel* track = project.find_track(track_id);
    if (track == nullptr) {
        return "No such track";
    }
    if (!track->instrument.has_value() || !core::is_player(*track->instrument)) {
        return std::string("The track's instrument is not ") + core::kPlayerName + " (load " +
               std::string(core::kPlayerId) + " on it first)";
    }
    if (track->frozen) {
        return "The track is frozen: unfreeze it first";
    }
    return {};
}

Status apply(core::CommandBus& bus, std::uint32_t track_id, Prepared prepared) {
    Status s;
    s.track_id = track_id;
    s.name = prepared.sound.instrument_name;
    s.zones = prepared.zones.size();
    s.memory_bytes = prepared.memory_bytes;
    s.seconds = prepared.seconds;
    s.state = State::Failed;
    s.message = refusal(bus.model(), track_id);
    if (!s.message.empty()) {
        return s;
    }
    if (track_id == 0) {
        s.track_id = bus.create_player_track(s.name, std::move(prepared.zones), std::move(prepared.sound),
                                             prepared.params);
        if (s.track_id == 0) {
            s.message = "A player track could not be created";
            return s;
        }
    } else if (!bus.set_player_instrument(track_id, std::move(prepared.zones), std::move(prepared.sound),
                                          prepared.params)) {
        s.message = "The instrument could not be loaded";
        return s;
    }
    s.state = State::Done;
    s.message = "Loaded " + s.name + " (" + std::to_string(s.zones) + " zones)";
    return s;
}

struct PlayerService::Job {
    Progress progress;
    std::mutex mutex;
    std::condition_variable finished;
    bool done = false;
    bool ok = false;
    std::string error;
    Prepared prepared;
    std::thread thread;

    ~Job() {
        progress.cancel.store(true);
        if (thread.joinable()) {
            thread.join();
        }
    }
};

PlayerService::PlayerService(core::CommandBus& bus) : bus_(bus) {}

PlayerService::~PlayerService() {
    cancel();
    abandoned_.clear(); // joins
}

void PlayerService::set_wake_callback(std::function<void()> wake) { wake_ = std::move(wake); }

Status PlayerService::start(std::uint32_t track_id, Source source) {
    cancel();
    if (status_.job != 0) {
        past_.push_back(std::move(status_));
        while (past_.size() > 64) {
            past_.pop_front();
        }
    }
    status_ = {};
    status_.job = next_job_++;
    status_.track_id = track_id;
    status_.source = source;
    status_.message = refusal(bus_.model(), track_id);
    if (!status_.message.empty()) {
        status_.state = State::Failed;
        return status_;
    }
    status_.state = State::Loading;
    status_.message = "Loading...";
    generation_ = bus_.project_generation();
    prune_abandoned();
    if (!abandoned_.empty()) {
        // A load that was given up is still reading (it stops at its next file): this one waits for
        // it, so that quick picks never read many instruments at once (AUDIT_2 M3). A later pick
        // replaces it.
        waiting_ = true;
        return status_;
    }
    launch();
    return status_;
}

void PlayerService::prune_abandoned() {
    std::erase_if(abandoned_, [](const std::shared_ptr<Job>& job) {
        const std::scoped_lock lock(job->mutex);
        return job->done;
    });
}

void PlayerService::launch() {
    waiting_ = false;
    job_ = std::make_shared<Job>();
    Job* job = job_.get(); // the thread is joined before the job goes away
    const std::weak_ptr<Job> weak = job_;
    auto activity = std::make_shared<core::JobRegistry::Job>(core::JobRegistry::global().start(
        "player_load", "Loading instrument",
        status_.source.instrument_id.empty() ? status_.source.path.filename().string() : status_.source.instrument_id,
        [weak] {
            if (const auto j = weak.lock()) {
                j->progress.cancel.store(true);
            }
        }));
    activity->set_progress_source([weak] {
        const auto j = weak.lock();
        const std::size_t total = j != nullptr ? j->progress.total.load() : 0U;
        return total == 0 ? -1.0F : static_cast<float>(j->progress.done.load()) / static_cast<float>(total);
    });
    job->thread = std::thread([job, source = status_.source, wake = wake_, catalog = catalog_, activity] {
        Prepared prepared;
        std::string error;
        bool ok = false;
        try {
            ok = prepare(source, prepared, error, &job->progress, *catalog);
        } catch (const std::exception& e) {
            error = std::string("The instrument cannot be loaded: ") + e.what();
        }
        if (ok) {
            activity->finish();
        } else if (job->progress.cancel.load()) {
            activity->cancelled();
        } else {
            activity->fail(error);
        }
        {
            const std::scoped_lock lock(job->mutex);
            job->ok = ok;
            job->error = std::move(error);
            job->prepared = std::move(prepared);
            job->done = true;
        }
        job->finished.notify_all();
        if (wake) {
            wake();
        }
    });
}

void PlayerService::poll() {
    prune_abandoned();
    if (waiting_ && abandoned_.empty()) {
        if (generation_ != bus_.project_generation()) {
            waiting_ = false;
            status_.state = State::Failed;
            status_.message = "The project changed while the instrument was waiting to load";
            return;
        }
        launch();
    }
    if (job_ == nullptr) {
        return;
    }
    {
        const std::scoped_lock lock(job_->mutex);
        if (!job_->done) {
            return;
        }
    }
    const std::shared_ptr<Job> job = std::move(job_);
    job_.reset();
    Status result = status_;
    if (generation_ != bus_.project_generation()) {
        result.state = State::Failed;
        result.message = "The project changed while the instrument was loading";
    } else if (!job->ok) {
        result.state = State::Failed;
        result.message = job->error;
    } else {
        result = apply(bus_, status_.track_id, std::move(job->prepared));
        result.job = status_.job;
        result.source = status_.source;
    }
    status_ = std::move(result);
}

float PlayerService::progress() const noexcept {
    if (job_ == nullptr) {
        return status_.state == State::Done ? 1.0F : 0.0F;
    }
    const std::size_t total = job_->progress.total.load();
    return total == 0 ? 0.0F : static_cast<float>(job_->progress.done.load()) / static_cast<float>(total);
}

bool PlayerService::wait(std::chrono::milliseconds timeout) {
    const auto give_up = std::chrono::steady_clock::now() + timeout;
    while (waiting_) { // the given-up load first
        for (const std::shared_ptr<Job>& old : abandoned_) {
            std::unique_lock lock(old->mutex);
            if (!old->finished.wait_until(lock, give_up, [&old] { return old->done; })) {
                return false;
            }
        }
        poll();
        timeout = std::chrono::duration_cast<std::chrono::milliseconds>(give_up - std::chrono::steady_clock::now());
    }
    if (job_ != nullptr) {
        std::unique_lock lock(job_->mutex);
        if (!job_->finished.wait_for(lock, timeout, [this] { return job_->done; })) {
            return false;
        }
    }
    poll();
    return true;
}

void PlayerService::cancel() {
    if (waiting_) {
        waiting_ = false;
        status_.state = State::Failed;
        status_.message = "Cancelled";
    }
    if (job_ != nullptr) {
        job_->progress.cancel.store(true);
        abandoned_.push_back(std::move(job_));
        job_.reset();
        status_.state = State::Failed;
        status_.message = "Cancelled";
    }
}

} // namespace baccan::audio::player
