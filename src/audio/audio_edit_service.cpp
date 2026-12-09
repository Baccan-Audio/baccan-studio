// The Audio Editor's background work.

#include "audio/audio_edit_service.hpp"

#include "audio/tune_render.hpp"
#include "core/job_registry.hpp"
#include "core/sample_library.hpp"

#include <algorithm>
#include <cmath>
#include <exception>
#include <system_error>
#include <utility>

namespace baccan::audio {
namespace {

constexpr std::size_t kViewsKept = 3;
constexpr std::size_t kStatsKept = 12;
/// Measurements computed or waiting at once (the editor and a remote caller); older ones are dropped.
constexpr std::size_t kStatsPending = 2;

bool is_stretched(const core::ClipModel& clip) noexcept {
    return clip.preserve_pitch && std::fabs(clip.playback_rate - 1.0) > 1e-4;
}

} // namespace

std::shared_ptr<const core::AudioClipBuffer>
bake_pitch_edit(const core::ClipModel& clip, const std::shared_ptr<const core::AudioClipBuffer>& source,
                const core::TempoMap& tempo) {
    core::ClipModel at_own_speed = clip;
    at_own_speed.audio_buffer = source;
    if (at_own_speed.preserve_pitch) {
        at_own_speed.playback_rate = 1.0; // the notes are in source time: render before any stretch
    }
    return render_tuned_audio(at_own_speed, tempo);
}

const char* audio_edit_state_name(AudioEditState state) noexcept {
    switch (state) {
    case AudioEditState::Running: return "running";
    case AudioEditState::Done: return "done";
    case AudioEditState::Failed: return "failed";
    case AudioEditState::Idle: break;
    }
    return "idle";
}

// ---------------------------------------------------------------------------------------------
// TaskThread
// ---------------------------------------------------------------------------------------------

TaskThread::~TaskThread() {
    stop();
}

void TaskThread::post(std::function<void()> task) {
    {
        const std::scoped_lock lock(mutex_);
        if (stop_) {
            return;
        }
        tasks_.push_back(std::move(task));
        if (!thread_.joinable()) {
            thread_ = std::thread([this] { run(); });
        }
    }
    ready_.notify_one();
}

void TaskThread::stop() {
    {
        const std::scoped_lock lock(mutex_);
        stop_ = true;
        tasks_.clear();
    }
    ready_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void TaskThread::run() {
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock lock(mutex_);
            ready_.wait(lock, [this] { return stop_ || !tasks_.empty(); });
            if (stop_) {
                return;
            }
            task = std::move(tasks_.front());
            tasks_.pop_front();
        }
        task();
    }
}

// ---------------------------------------------------------------------------------------------
// AudioEditService
// ---------------------------------------------------------------------------------------------

AudioEditService::AudioEditService(core::CommandBus& bus)
    : bus_(bus)
    , generation_(bus.project_generation()) {}

AudioEditService::~AudioEditService() {
    {
        const std::scoped_lock lock(mutex_);
        for (const auto& entry : stats_) {
            entry->cancel.store(true);
        }
        wake_ = nullptr;
    }
    analyser_.stop();
    editor_.stop();
    // An edit that was computed but never applied leaves no file behind.
    if (done_.has_value() && !done_->sample && !done_->output.path.empty()) {
        std::error_code ec;
        std::filesystem::remove(done_->output.path, ec);
    }
}

void AudioEditService::set_wake_callback(std::function<void()> wake) {
    const std::scoped_lock lock(mutex_);
    wake_ = std::move(wake);
}

void AudioEditService::wake() {
    std::function<void()> callback;
    {
        const std::scoped_lock lock(mutex_);
        callback = wake_;
    }
    finished_.notify_all();
    if (callback) {
        callback();
    }
}

std::filesystem::path AudioEditService::output_directory() const {
    return output_directory_ ? output_directory_() : std::filesystem::temp_directory_path() / "baccan-edits";
}

AudioEditStatus AudioEditService::start(std::uint32_t track_id, std::uint32_t clip_id, core::AudioEditOp op,
                                        core::FrameRange selection, const core::AudioEditParams& params,
                                        std::optional<std::uint32_t> zone_id) {
    if (zone_id.has_value()) {
        clip_id = 0;
    }
    AudioEditStatus status;
    status.operation = core::audio_edit_op_slug(op);
    status.track_id = track_id;
    status.clip_id = clip_id;
    status.zone_id = zone_id;
    status.selection = selection;
    status.state = AudioEditState::Failed;
    if (busy()) {
        status.error = "Still working on the previous edit";
        return status; // the running edit keeps its status
    }
    core::AudioEditJob job;
    job.track_id = track_id;
    job.clip_id = clip_id;
    job.zone_id = zone_id;
    job.op = op;
    job.selection = selection;
    job.params = params;
    job.output_dir = output_directory();
    job.paste = clipboard_;
    job.bake = &bake_pitch_edit;
    status.error = core::prepare_audio_edit(bus_.model(), job);
    if (!status.error.empty()) {
        return status;
    }
    status.job = next_job_++;
    if (core::is_audio_geometry_op(op)) {
        const core::AudioGeometryResult result = core::apply_audio_geometry(bus_, job);
        status.error = result.error;
        if (result.error.empty()) {
            status.state = AudioEditState::Done;
            status.clip_id = result.clip_id;
            status.selection = result.selection;
            status.changed = true;
            status.message = core::audio_edit_op_label(op);
        }
        replace_status(status);
        return status;
    }
    status.state = AudioEditState::Running;
    replace_status(status);
    const std::uint64_t generation = bus_.project_generation();
    auto activity = std::make_shared<core::JobRegistry::Job>(
        core::JobRegistry::global().start("audio_edit", "Editing audio", core::audio_edit_op_label(op)));
    editor_.post([this, job = std::move(job), generation, activity] {
        core::AudioEditOutput output;
        try {
            output = core::render_audio_edit(job);
        } catch (const std::exception& e) { // out of memory on a huge file
            output.error = std::string("The edit failed: ") + e.what();
        }
        if (output.error.empty()) {
            activity->finish();
        } else {
            activity->fail(output.error);
        }
        {
            const std::scoped_lock lock(mutex_);
            done_ = Finished{job, std::move(output), generation, false};
        }
        wake();
    });
    return status_;
}

AudioEditStatus AudioEditService::save_selection(std::uint32_t track_id, std::uint32_t clip_id,
                                                 core::FrameRange selection,
                                                 std::optional<std::uint32_t> zone_id) {
    if (zone_id.has_value()) {
        clip_id = 0;
    }
    AudioEditStatus status;
    status.zone_id = zone_id;
    status.operation = "save_sample";
    status.track_id = track_id;
    status.clip_id = clip_id;
    status.selection = selection;
    status.state = AudioEditState::Failed;
    if (busy()) {
        status.error = "Still working on the previous edit";
        return status;
    }
    std::optional<core::ClipModel> clip;
    if (zone_id.has_value()) {
        clip = core::zone_edit_clip(bus_.model(), track_id, *zone_id);
    } else if (const core::ClipModel* found = bus_.model().find_clip(track_id, clip_id)) {
        clip = *found;
    }
    if (!clip.has_value() || clip->kind != core::ClipKind::Audio || clip->audio_buffer == nullptr) {
        status.error = zone_id.has_value() ? "No such sampler zone, or its audio is missing" : "No such audio clip";
        return status;
    }
    if (!sample_directory_) {
        status.error = "No sample folder is set";
        return status;
    }
    status.job = next_job_++;
    status.state = AudioEditState::Running;
    replace_status(status);
    core::AudioEditJob job;
    job.track_id = track_id;
    job.clip_id = clip_id;
    job.selection = selection;
    job.zone_id = zone_id;
    job.clip = *clip;
    job.transport = zone_id.has_value() ? core::zone_edit_transport() : bus_.model().transport;
    job.output_dir = sample_directory_();
    const std::uint64_t generation = bus_.project_generation();
    auto activity = std::make_shared<core::JobRegistry::Job>(
        core::JobRegistry::global().start("audio_save_sample", "Saving the selection as a sample", job.clip.name));
    editor_.post([this, job = std::move(job), generation, activity] {
        core::AudioEditOutput output;
        try {
            const core::TempoMap tempo = job.transport.tempo_map();
            const core::ClipModel part = job.selection.empty()
                                             ? job.clip
                                             : core::clip_narrowed_to(job.clip, job.transport, job.selection);
            const auto tuned = tuned_clip(part, tempo);
            const auto sample = tuned.has_value() ? core::render_clip_sample(*tuned, job.transport) : nullptr;
            if (sample == nullptr) {
                output.error = "There is no audio to save there";
            } else {
                std::string error;
                const auto file = core::save_sample(*sample, job.output_dir, job.clip.name, &error);
                output.path = file.string();
                output.error = file.empty() ? error : std::string{};
                output.message = "Saved " + file.filename().string() + " to " + job.output_dir.string();
            }
        } catch (const std::exception& e) {
            output.error = std::string("Saving failed: ") + e.what();
        }
        if (output.error.empty()) {
            activity->finish(output.message);
        } else {
            activity->fail(output.error);
        }
        {
            const std::scoped_lock lock(mutex_);
            done_ = Finished{job, std::move(output), generation, true};
        }
        wake();
    });
    return status_;
}

void AudioEditService::poll() {
    std::optional<Finished> done;
    {
        const std::scoped_lock lock(mutex_);
        done.swap(done_);
        if (generation_ != bus_.project_generation()) { // another project: let its audio go
            generation_ = bus_.project_generation();
            for (const auto& entry : stats_) {
                entry->cancel.store(true);
            }
            stats_.clear();
            views_.clear();
        }
    }
    if (!done.has_value()) {
        return;
    }
    if (done->generation != bus_.project_generation()) {
        if (!done->sample && !done->output.path.empty()) {
            std::error_code ec;
            std::filesystem::remove(done->output.path, ec);
        }
        status_.state = AudioEditState::Failed;
        status_.error = "Project changed before the edit finished";
        return;
    }
    const core::AudioEditOutput& output = done->output;
    std::string error = output.error;
    bool ok = error.empty();
    if (ok && !done->sample) {
        ok = core::commit_audio_edit(bus_, done->job, output, &error);
    }
    status_.state = ok ? AudioEditState::Done : AudioEditState::Failed;
    status_.error = ok ? std::string{} : error;
    if (!ok) {
        return;
    }
    status_.message = output.message;
    status_.file = output.path;
    if (done->sample) {
        if (sample_saved_) {
            sample_saved_();
        }
        return;
    }
    status_.changed = output.changes_clip;
    status_.selection = output.selection;
    if (output.copied != nullptr) {
        clipboard_ = output.copied;
    }
}

bool AudioEditService::wait(std::chrono::milliseconds timeout) {
    if (busy()) {
        std::unique_lock lock(mutex_);
        if (!finished_.wait_for(lock, timeout, [this] { return done_.has_value(); })) {
            return false;
        }
    }
    poll();
    return true;
}

AudioEditView AudioEditService::view(const core::ClipModel& clip) {
    if (clip.kind != core::ClipKind::Audio || clip.audio_buffer == nullptr) {
        return {nullptr, "The clip's audio is missing"};
    }
    const bool stretched = is_stretched(clip);
    const std::string path = stretched ? clip.audio_path : std::string{};
    std::shared_ptr<ViewEntry> entry;
    {
        const std::scoped_lock lock(mutex_);
        const auto found = std::ranges::find_if(views_, [&](const std::shared_ptr<ViewEntry>& e) {
            return e->key == clip.audio_buffer && e->path == path;
        });
        if (found != views_.end()) {
            std::rotate(views_.begin(), found, found + 1);
            return views_.front()->done ? views_.front()->view : AudioEditView{};
        }
        entry = std::make_shared<ViewEntry>();
        entry->key = clip.audio_buffer;
        entry->path = path;
        views_.insert(views_.begin(), entry);
        if (views_.size() > kViewsKept) {
            views_.pop_back();
        }
        ++analysing_;
    }
    analyser_.post([this, entry, copy = clip, base = bus_.model().source_dir] {
        AudioEditView view;
        try {
            const auto source = core::clip_source_audio(copy, base);
            if (source == nullptr || source->frame_count() == 0) {
                view.error = "Cannot read the source file of this stretched clip";
            } else {
                view.peaks = std::make_shared<const core::WaveformPeaks>(source);
            }
        } catch (const std::exception& e) {
            view.error = std::string("Cannot load the audio: ") + e.what();
        }
        {
            const std::scoped_lock lock(mutex_);
            entry->view = std::move(view);
            entry->done = true;
            --analysing_;
        }
        wake();
    });
    return {};
}

std::optional<core::AudioStats>
AudioEditService::stats(const std::shared_ptr<const core::AudioClipBuffer>& source, core::FrameRange range) {
    if (source == nullptr) {
        return std::nullopt;
    }
    std::shared_ptr<StatsEntry> entry;
    {
        const std::scoped_lock lock(mutex_);
        const auto found = std::ranges::find_if(stats_, [&](const std::shared_ptr<StatsEntry>& e) {
            return e->source == source && e->range == range;
        });
        if (found != stats_.end()) {
            std::rotate(stats_.begin(), found, found + 1);
            return stats_.front()->done ? std::optional(stats_.front()->stats) : std::nullopt;
        }
        entry = std::make_shared<StatsEntry>();
        entry->source = source;
        entry->range = range;
        stats_.insert(stats_.begin(), entry);
        std::size_t pending = 0;
        std::erase_if(stats_, [&pending](const std::shared_ptr<StatsEntry>& e) {
            if (!e->done && ++pending > kStatsPending) {
                e->cancel.store(true);
                return true;
            }
            return false;
        });
        if (stats_.size() > kStatsKept) {
            stats_.back()->cancel.store(true);
            stats_.pop_back();
        }
        ++analysing_;
    }
    analyser_.post([this, entry] {
        core::AudioStats stats;
        if (!entry->cancel.load()) {
            try {
                stats = core::measure_audio(*entry->source, entry->range, &entry->cancel);
            } catch (const std::exception&) { // out of memory: report an empty measurement
                stats = {};
            }
        }
        {
            const std::scoped_lock lock(mutex_);
            entry->stats = stats;
            entry->done = !entry->cancel.load();
            --analysing_;
        }
        wake();
    });
    return std::nullopt;
}

bool AudioEditService::wait_analysis(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return finished_.wait_for(lock, timeout, [this] { return analysing_ == 0; });
}

} // namespace baccan::audio
