#include "audio/tempo_stretch.hpp"

#include "audio/tune_render.hpp"
#include "core/audio_stretch.hpp"
#include "core/job_registry.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <exception>
#include <limits>

namespace baccan::audio {

namespace {

/// Renderings no clip plays any more are kept (undo, a tempo put back) up to this much audio.
constexpr std::size_t kRecentFrames = 48000U * 600U; // about ten minutes at 48 kHz

/// What one rendering is made from.
struct Recipe {
    const core::ClipModel& clip;
    const core::TempoMap& tempo;
    const core::ClipWarp& warp;
    std::shared_ptr<const tune::PitchEdit> edit;
};

/// Every rendering still in use (and some recent ones), shared by the live service and the offline
/// renders, so an export plays the very samples that were heard.
class RenderCache {
public:
    std::shared_ptr<const StretchedAudio> find(const Recipe& recipe) {
        const std::scoped_lock lock(mutex_);
        for (const Entry& e : entries_) {
            if (e.edit == recipe.edit && e.source.lock() == recipe.clip.audio_buffer) {
                if (auto audio = e.audio.lock(); audio != nullptr && audio->warp.same_as(recipe.warp)) {
                    keep_locked(audio);
                    return audio;
                }
            }
        }
        return nullptr;
    }

    void add(const Recipe& recipe, const std::shared_ptr<const StretchedAudio>& audio) {
        const std::scoped_lock lock(mutex_);
        std::erase_if(entries_, [](const Entry& e) { return e.audio.expired() || e.source.expired(); });
        entries_.push_back({recipe.clip.audio_buffer, recipe.edit, audio});
        keep_locked(audio);
    }

private:
    struct Entry {
        std::weak_ptr<const core::AudioClipBuffer> source;
        std::shared_ptr<const tune::PitchEdit> edit;
        std::weak_ptr<const StretchedAudio> audio;
    };

    void keep_locked(const std::shared_ptr<const StretchedAudio>& audio) {
        std::erase(recent_, audio);
        recent_.push_front(audio);
        std::size_t frames = 0;
        std::size_t kept = 0;
        for (; kept < recent_.size(); ++kept) {
            frames += recent_[kept]->buffer->frame_count();
            if (frames > kRecentFrames && kept > 0) {
                break;
            }
        }
        recent_.resize(kept);
    }

    std::mutex mutex_;
    std::vector<Entry> entries_;
    std::deque<std::shared_ptr<const StretchedAudio>> recent_;
};

RenderCache& render_cache() {
    static RenderCache cache;
    return cache;
}

double source_seconds(const core::ClipModel& clip) noexcept {
    const core::AudioClipBuffer* b = clip.audio_buffer.get();
    return b != nullptr && b->sample_rate > 0
               ? static_cast<double>(b->frame_count()) / static_cast<double>(b->sample_rate)
               : 0.0;
}

bool may_stretch(const core::ClipModel& clip) noexcept {
    return core::clip_follows_tempo(clip) && clip.preserve_pitch && clip.audio_buffer != nullptr &&
           clip.audio_buffer->frame_count() > 0;
}

std::shared_ptr<const tune::PitchEdit> edit_to_apply(const core::ClipModel& clip) noexcept {
    return clip_needs_tune_render(clip) ? clip.pitch_edit : nullptr;
}

/// The one function every rendering is made by. Null when it failed or was abandoned.
std::shared_ptr<const StretchedAudio> render(const Recipe& recipe, const std::function<bool(float)>& keep_going) {
    if (auto hit = render_cache().find(recipe)) {
        return hit;
    }
    std::shared_ptr<const core::AudioClipBuffer> input = recipe.clip.audio_buffer;
    if (recipe.edit != nullptr) { // pitch edits act on the source, the stretch comes after
        input = render_tuned_audio(recipe.clip, recipe.tempo);
        if (input == nullptr) {
            return nullptr;
        }
    }
    const core::ClipWarp& warp = recipe.warp;
    auto buffer = core::time_warp(
        *input, warp.output_seconds(), [&warp](double u) { return warp.source_at_output(u); }, keep_going);
    if (buffer == nullptr) {
        return nullptr;
    }
    auto audio = std::make_shared<const StretchedAudio>(StretchedAudio{std::move(buffer), warp});
    render_cache().add(recipe, audio);
    return audio;
}

} // namespace

bool clip_needs_stretch(const core::ClipModel& clip, const core::TempoMap& tempo) {
    return may_stretch(clip) && !core::ClipWarp(clip, tempo, source_seconds(clip)).identity();
}

std::shared_ptr<const StretchedAudio> render_stretched_audio(const core::ClipModel& clip,
                                                             const core::TempoMap& tempo) {
    if (!may_stretch(clip)) {
        return nullptr;
    }
    const core::ClipWarp warp(clip, tempo, source_seconds(clip));
    if (warp.identity()) {
        return nullptr;
    }
    try {
        return render({clip, tempo, warp, edit_to_apply(clip)}, {});
    } catch (const std::exception&) { // out of memory
        return nullptr;
    }
}

std::optional<core::ClipModel> followed_clip_as_heard(const core::ClipModel& clip, const core::TempoMap& tempo) {
    core::ClipModel out = clip;
    out.follow_tempo = false;
    out.playback_rate = 1.0;
    out.preserve_pitch = true;
    out.pitch_edit.reset();
    if (clip.audio_buffer == nullptr || clip.audio_buffer->sample_rate == 0) {
        out.source_offset_beats = 0.0;
        return out;
    }
    const core::ClipTimeline timeline(clip, tempo);
    double offset_s = timeline.source_at_beat(clip.start_beat); // in the buffer `out` will read
    std::shared_ptr<const core::AudioClipBuffer> audio = clip.audio_buffer;
    if (clip_needs_stretch(clip, tempo)) {
        const auto stretched = render_stretched_audio(clip, tempo);
        if (stretched == nullptr) {
            return std::nullopt;
        }
        audio = stretched->buffer;
        offset_s = stretched->warp.output_at_source(offset_s);
    } else if (clip_needs_tune_render(clip)) {
        audio = render_tuned_audio(clip, tempo);
        if (audio == nullptr) {
            return std::nullopt;
        }
    }
    if (!clip.preserve_pitch) { // varispeed: read the source at the changing speed into a new buffer
        const auto rate = static_cast<double>(audio->sample_rate);
        const double start_s = timeline.start_seconds();
        const double seconds = tempo.seconds_at(clip.start_beat + clip.length_beats) - start_s;
        auto warped = std::make_shared<core::AudioClipBuffer>();
        warped->sample_rate = audio->sample_rate;
        if (!(seconds <= core::kMaxStretchedSeconds)) { // AUDIT_2 M6: a length from a received project
            return std::nullopt;
        }
        const auto frames = static_cast<std::size_t>(std::llround(std::max(0.0, seconds) * rate));
        warped->samples_l.reserve(frames);
        warped->samples_r.reserve(frames);
        std::size_t hint = 0;
        const std::size_t total = audio->frame_count();
        for (std::size_t f = 0; f < frames; ++f) {
            const double pos = timeline.source_at_timeline(start_s + static_cast<double>(f) / rate, hint) * rate;
            const auto i0 = static_cast<std::size_t>(std::max(0.0, pos));
            if (i0 >= total) {
                break; // the source has ended
            }
            const std::size_t i1 = std::min(i0 + 1, total - 1);
            const auto frac = static_cast<float>(pos - std::floor(pos));
            warped->samples_l.push_back(audio->samples_l[i0] +
                                        frac * (audio->samples_l[i1] - audio->samples_l[i0]));
            warped->samples_r.push_back(audio->samples_r[i0] +
                                        frac * (audio->samples_r[i1] - audio->samples_r[i0]));
        }
        audio = std::move(warped);
        offset_s = 0.0;
    }
    out.audio_buffer = audio;
    out.unstretched_audio = std::move(audio);
    out.source_offset_beats = std::max(0.0, offset_s) * tempo.base_bpm() / 60.0;
    return out;
}

const char* stretch_state_name(StretchState state) noexcept {
    switch (state) {
    case StretchState::Rendering: return "rendering";
    case StretchState::Ready: return "ready";
    case StretchState::Failed: return "failed";
    case StretchState::NotStretched: break;
    }
    return "not_stretched";
}

TempoStretchService::~TempoStretchService() {
    {
        const std::scoped_lock lock(mutex_);
        stop_ = true;
    }
    work_cv_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

bool TempoStretchService::same_target(const Target& a, const Target& b) noexcept {
    return a.clip.audio_buffer == b.clip.audio_buffer && a.edit == b.edit && a.warp.same_as(b.warp);
}

std::shared_ptr<StretchSlot> TempoStretchService::bind(std::uint32_t track_id, const core::ClipModel& clip,
                                                       const core::TempoMap& tempo,
                                                       std::optional<double> playhead_s) {
    if (!may_stretch(clip)) {
        return nullptr;
    }
    Target target{clip,
                  tempo,
                  core::ClipWarp(clip, tempo, source_seconds(clip)),
                  edit_to_apply(clip),
                  tempo.seconds_at(clip.start_beat),
                  tempo.seconds_at(clip.start_beat + clip.length_beats)};
    std::shared_ptr<StretchSlot> slot;
    {
        const std::scoped_lock lock(mutex_);
        const Key key{track_id, clip.clip_id};
        auto it = clips_.find(key);
        if (it != clips_.end() && it->second->slot->source() != clip.audio_buffer) {
            clips_.erase(it);
            it = clips_.end();
        }
        const bool fresh = it == clips_.end();
        if (fresh) {
            auto state = std::make_shared<Clip>();
            state->slot = std::make_shared<StretchSlot>(clip.audio_buffer);
            it = clips_.emplace(key, std::move(state)).first;
        }
        Clip& c = *it->second;
        slot = c.slot;
        // 0 for a clip under the playhead, else how far its start is.
        c.distance_s = !playhead_s.has_value() || (*playhead_s >= target.start_s && *playhead_s < target.end_s)
                           ? 0.0
                           : std::fabs(target.start_s - *playhead_s);
        if (!fresh && same_target(c.target, target)) {
            c.target = std::move(target);
            return slot;
        }
        const bool was_idle = c.serial == c.done_serial;
        c.target = std::move(target);
        c.changed = std::chrono::steady_clock::now();
        if (was_idle) {
            c.busy_since = c.changed;
        }
        ++c.serial;
        c.order = ++order_;
        c.status = StretchStatus{};
        const bool own_speed = c.target.warp.identity();
        std::shared_ptr<const StretchedAudio> done;
        if (!own_speed) {
            done = render_cache().find({c.target.clip, c.target.tempo, c.target.warp, c.target.edit});
        }
        if (own_speed || done != nullptr) {
            if (fresh) { // nothing was playing: start with it, no crossfade
                c.slot->preset(done);
            } else {
                c.slot->publish(done);
            }
            c.rendering = done;
            c.done_serial = c.serial;
            c.status.state = own_speed ? StretchState::NotStretched : StretchState::Ready;
            c.status.progress = 1.0F;
        } else {
            c.status.state = StretchState::Rendering;
            if (!thread_.joinable()) {
                thread_ = std::thread([this] { worker(); });
            }
        }
    }
    work_cv_.notify_all();
    idle_cv_.notify_all();
    return slot;
}

void TempoStretchService::retain(const std::vector<Key>& alive) {
    {
        const std::scoped_lock lock(mutex_);
        std::erase_if(clips_, [&alive](const auto& item) { return std::ranges::find(alive, item.first) == alive.end(); });
    }
    idle_cv_.notify_all();
}

StretchStatus TempoStretchService::status(std::uint32_t track_id, std::uint32_t clip_id) const {
    const std::scoped_lock lock(mutex_);
    const auto it = clips_.find({track_id, clip_id});
    if (it == clips_.end()) {
        return {};
    }
    StretchStatus out = it->second->status;
    if (out.state == StretchState::Rendering) {
        out.pending_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                                   it->second->busy_since)
                             .count();
    }
    return out;
}

std::size_t TempoStretchService::pending() const {
    const std::scoped_lock lock(mutex_);
    return static_cast<std::size_t>(std::ranges::count_if(
        clips_, [](const auto& item) { return item.second->serial != item.second->done_serial; }));
}

std::shared_ptr<const StretchedAudio> TempoStretchService::current_rendering(
    const core::AudioClipBuffer* source) const {
    const std::scoped_lock lock(mutex_);
    for (const auto& [key, clip] : clips_) {
        if (clip->serial == clip->done_serial && clip->rendering != nullptr &&
            clip->target.clip.audio_buffer.get() == source) {
            return clip->rendering;
        }
    }
    return nullptr;
}

bool TempoStretchService::keeps_pitch_of(const core::AudioClipBuffer* source) const {
    const std::scoped_lock lock(mutex_);
    return std::ranges::any_of(
        clips_, [source](const auto& item) { return item.second->target.clip.audio_buffer.get() == source; });
}

bool TempoStretchService::wait_idle(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return idle_cv_.wait_for(lock, timeout, [this] {
        return std::ranges::all_of(clips_,
                                   [](const auto& item) { return item.second->serial == item.second->done_serial; });
    });
}

void TempoStretchService::set_wake_callback(std::function<void()> wake) {
    const std::scoped_lock lock(mutex_);
    wake_ = std::move(wake);
}

void TempoStretchService::set_progress_hook_for_tests(std::function<void()> hook) {
    const std::scoped_lock lock(mutex_);
    hook_ = std::move(hook);
}

void TempoStretchService::wake() {
    std::function<void()> callback;
    {
        const std::scoped_lock lock(mutex_);
        callback = wake_;
    }
    if (callback) {
        callback();
    }
}

void TempoStretchService::finish_locked(Clip& clip, std::shared_ptr<const StretchedAudio> audio) {
    clip.done_serial = clip.serial;
    if (audio == nullptr) {
        clip.status.state = StretchState::Failed;
        clip.status.error = "Could not stretch the audio (longer than two hours once stretched, out of memory, or "
                            "its pitch edit did not render)";
        return;
    }
    clip.slot->publish(audio);
    clip.rendering = std::move(audio);
    clip.status.state = StretchState::Ready;
    clip.status.progress = 1.0F;
    clip.status.ready_ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - clip.changed).count();
}

void TempoStretchService::worker() {
    std::unique_lock lock(mutex_);
    while (!stop_) {
        // The settled change closest to the playhead, newest first.
        const auto now = std::chrono::steady_clock::now();
        auto earliest = std::chrono::steady_clock::time_point::max();
        std::shared_ptr<Clip> next;
        for (const auto& [key, clip] : clips_) {
            if (clip->serial == clip->done_serial) {
                continue;
            }
            const auto due = clip->changed + options_.settle;
            if (due > now) {
                earliest = std::min(earliest, due);
            } else if (next == nullptr || clip->distance_s < next->distance_s ||
                       (clip->distance_s == next->distance_s && clip->order > next->order)) {
                next = clip;
            }
        }
        if (next == nullptr) {
            if (earliest == std::chrono::steady_clock::time_point::max()) {
                work_cv_.wait(lock);
            } else {
                work_cv_.wait_until(lock, earliest);
            }
            continue;
        }
        const Target target = next->target;
        bool abandoned = false;
        auto activity = std::make_shared<core::JobRegistry::Job>(
            core::JobRegistry::global().start("tempo_stretch", "Stretching audio to the tempo"));
        activity->set_quiet(); // shown only when it takes a while (docs/ACTIVITY.md)
        const auto keep_going = [this, &target, &abandoned, activity](float progress) {
            activity->set_progress(progress);
            std::function<void()> hook;
            {
                const std::scoped_lock inner(mutex_);
                hook = hook_;
            }
            if (hook) {
                hook();
            }
            const std::scoped_lock inner(mutex_);
            bool wanted = false;
            for (const auto& [key, clip] : clips_) {
                if (clip->serial != clip->done_serial && same_target(clip->target, target)) {
                    clip->status.progress = progress;
                    wanted = true;
                }
            }
            abandoned = !wanted || stop_;
            return !abandoned;
        };
        lock.unlock();
        std::shared_ptr<const StretchedAudio> audio;
        try {
            audio = render({target.clip, target.tempo, target.warp, target.edit}, keep_going);
        } catch (const std::exception&) { // out of memory
            audio = nullptr;
        }
        if (abandoned) {
            activity->cancelled("Superseded");
        } else if (audio == nullptr) {
            activity->fail("The audio could not be stretched");
        }
        activity.reset();
        lock.lock();
        if (audio != nullptr || !abandoned) {
            // Every clip that waits for this rendering (the pieces of a split share one).
            for (const auto& [key, clip] : clips_) {
                if (clip->serial != clip->done_serial && same_target(clip->target, target)) {
                    finish_locked(*clip, audio);
                }
            }
        }
        lock.unlock();
        idle_cv_.notify_all();
        wake();
        lock.lock();
    }
}

} // namespace baccan::audio
