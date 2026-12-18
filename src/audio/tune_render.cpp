#include "audio/tune_render.hpp"

#include "audio/tempo_stretch.hpp"
#include "core/job_registry.hpp"
#include "core/pitch_edit.hpp"

#include <algorithm>
#include <cmath>
#include <exception>

namespace baccan::audio {

namespace {

constexpr std::size_t kChunkFrames = 8192;
constexpr std::size_t kRecentRenders = 12; ///< of removed clips, kept for undo / unfreeze
/// ... and no more audio than this between them (about ten minutes at 48 kHz).
constexpr std::size_t kRecentFrames = 48000U * 600U;
constexpr auto kAnalysisPoll = std::chrono::milliseconds(15);

std::shared_ptr<const tune::Recording> make_recording(const std::shared_ptr<const core::AudioClipBuffer>& buffer,
                                                      double scale,
                                                      const std::shared_ptr<const PitchAnalysis>& analysis) {
    tune::RenderAudio audio;
    audio.left = buffer->samples_l.data();
    audio.right = buffer->samples_r.data();
    audio.frames = buffer->frame_count();
    audio.sample_rate = static_cast<double>(buffer->sample_rate);
    audio.buffer_scale = scale;
    return std::make_shared<const tune::Recording>(
        audio, buffer, std::shared_ptr<const tune::PitchContour>(analysis, &analysis->contour));
}

/// Renders frames [offset, offset + count) of segment `index` into a new piece.
std::shared_ptr<TunePiece> make_piece(const tune::RenderPlan& plan, std::size_t index, std::size_t offset,
                                      std::size_t count) {
    const tune::RenderSegment& segment = plan.segments()[index];
    auto piece = std::make_shared<TunePiece>();
    piece->first = segment.first + offset;
    piece->left.resize(count);
    piece->right.resize(count);
    piece->signature = segment.signature;
    plan.render(index, offset, count, piece->left.data(), piece->right.data());
    return piece;
}

std::mutex offline_mutex;
TuneService::Options offline_options;

} // namespace

bool clip_needs_tune_render(const core::ClipModel& clip) noexcept {
    return clip.kind == core::ClipKind::Audio && clip.audio_buffer != nullptr && clip.audio_buffer->frame_count() > 0 &&
           clip.pitch_edit != nullptr && !clip.pitch_edit->is_identity();
}

void set_offline_tune_options(const TuneService::Options& options) {
    const std::scoped_lock lock(offline_mutex);
    offline_options = options;
}

std::shared_ptr<const core::AudioClipBuffer> render_tuned_audio(const core::ClipModel& clip,
                                                                const core::TempoMap& tempo) {
    if (!clip_needs_tune_render(clip)) {
        return nullptr;
    }
    TuneService::Options options;
    {
        const std::scoped_lock lock(offline_mutex);
        options = offline_options;
    }
    const core::ClipTuneMap map = core::clip_tune_map(clip, tempo);
    try {
        const auto analysis = TuneService::analyze_now(*clip.audio_buffer, map.buffer_scale, options, nullptr,
                                                       clip.pitch_edit->detection);
        if (analysis == nullptr) {
            return nullptr;
        }
        const auto plan = tune::RenderPlan::make(make_recording(clip.audio_buffer, map.buffer_scale, analysis),
                                                 *clip.pitch_edit, map.transpose_semitones);
        if (plan == nullptr) {
            return nullptr;
        }
        auto out = std::make_shared<core::AudioClipBuffer>();
        out->sample_rate = clip.audio_buffer->sample_rate;
        plan->render_all(out->samples_l, out->samples_r);
        return out;
    } catch (const std::exception&) { // out of memory
        return nullptr;
    }
}

std::optional<core::ClipModel> tuned_clip(const core::ClipModel& clip, const core::TempoMap& tempo) {
    if (core::clip_follows_tempo(clip)) {
        return followed_clip_as_heard(clip, tempo); // the stretch to the tempo too (D-022)
    }
    core::ClipModel out = clip;
    if (clip_needs_tune_render(clip)) {
        out.audio_buffer = render_tuned_audio(clip, tempo);
        if (out.audio_buffer == nullptr) {
            return std::nullopt;
        }
    }
    out.pitch_edit.reset();
    return out;
}

const char* tune_render_state_name(TuneRenderState state) noexcept {
    switch (state) {
    case TuneRenderState::Analysing: return "analysing";
    case TuneRenderState::Rendering: return "rendering";
    case TuneRenderState::Ready: return "ready";
    case TuneRenderState::Failed: return "failed";
    case TuneRenderState::NotEdited: break;
    }
    return "not_edited";
}

TuneRenderService::TuneRenderService(TuneService& analysis)
    : TuneRenderService(analysis, Options{}) {
}

TuneRenderService::TuneRenderService(TuneService& analysis, const Options& options)
    : analysis_(analysis), options_(options) {
}

TuneRenderService::~TuneRenderService() {
    {
        const std::scoped_lock lock(mutex_);
        stop_ = true;
        for (auto& [key, clip] : clips_) {
            clip->cancel.store(true);
        }
    }
    work_cv_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

std::shared_ptr<TuneSlot> TuneRenderService::bind(std::uint32_t track_id, const core::ClipModel& clip,
                                                  const core::TempoMap& tempo, std::optional<double> playhead_s,
                                                  bool always) {
    if (clip.kind != core::ClipKind::Audio || clip.audio_buffer == nullptr || clip.audio_buffer->frame_count() == 0) {
        return nullptr;
    }
    std::shared_ptr<TuneSlot> slot;
    {
        const std::scoped_lock lock(mutex_);
        const Key key{track_id, clip.clip_id};
        auto it = clips_.find(key);
        if (it != clips_.end() && it->second->slot->source() != clip.audio_buffer) {
            it->second->cancel.store(true);
            clips_.erase(it);
            it = clips_.end();
        }
        const core::ClipTuneMap map = core::clip_tune_map(clip, tempo);
        if (it == clips_.end()) {
            if (!always && !clip_needs_tune_render(clip)) {
                return nullptr;
            }
            auto state = std::make_shared<Clip>();
            state->slot = std::make_shared<TuneSlot>(clip.audio_buffer);
            const Target target{clip.audio_buffer, clip.pitch_edit, map.transpose_semitones, map.buffer_scale, -1.0};
            if (const auto done = find_rendered_locked(target)) { // nothing to render, nothing to hear
                auto version = std::make_unique<TuneVersion>();
                version->pieces = done->pieces;
                state->slot->preset(std::move(version));
                state->target = target;
                state->serial = state->done_serial = 1;
                state->complete = done;
                state->base = done->pieces;
                state->recording = done->recording;
                state->analysis = done->analysis;
                state->previous_edit = done->edit;
                state->status.state = TuneRenderState::Ready;
                state->status.progress = 1.0F;
            }
            it = clips_.emplace(key, std::move(state)).first;
        }
        Clip& c = *it->second;
        slot = c.slot;
        c.target.playhead_frame =
            playhead_s.has_value() ? map.source_at_timeline(*playhead_s) / map.buffer_scale *
                                         static_cast<double>(clip.audio_buffer->sample_rate)
                                   : -1.0;
        const bool same = c.serial != 0 && c.target.edit == clip.pitch_edit &&
                          c.target.transpose == map.transpose_semitones && c.target.scale == map.buffer_scale;
        if (same) {
            return slot;
        }
        c.target.buffer = clip.audio_buffer;
        c.target.edit = clip.pitch_edit;
        c.target.transpose = map.transpose_semitones;
        c.target.scale = map.buffer_scale;
        c.changed = std::chrono::steady_clock::now();
        if (c.serial == c.done_serial) {
            c.busy_since = c.changed;
        }
        ++c.serial;
        c.order = ++order_;
        c.retry_at = c.changed;
        c.status.state = TuneRenderState::Rendering;
        c.status.progress = 0.0F;
        c.status.error.clear();
        c.status.first_ms = 0.0;
        c.status.ready_ms = 0.0;
        // The newest change goes first: a long render of any clip makes way for it.
        for (auto& [other_key, other] : clips_) {
            other->cancel.store(true);
        }
        if (!thread_.joinable()) {
            thread_ = std::thread([this] { worker(); });
        }
    }
    work_cv_.notify_one();
    return slot;
}

std::shared_ptr<const TuneRenderService::Rendered>
TuneRenderService::find_rendered_locked(const Target& target) const {
    const auto matches = [&target](const std::shared_ptr<const Rendered>& r) {
        return r != nullptr && r->buffer == target.buffer && r->edit == target.edit &&
               r->transpose == target.transpose && r->scale == target.scale;
    };
    for (const auto& [key, clip] : clips_) {
        if (matches(clip->complete)) {
            return clip->complete;
        }
    }
    const auto it = std::find_if(recent_.begin(), recent_.end(), matches);
    return it != recent_.end() ? *it : nullptr;
}

void TuneRenderService::retain(const std::vector<Key>& alive) {
    {
        const std::scoped_lock lock(mutex_);
        std::erase_if(clips_, [&](const auto& kv) {
            const bool gone = std::find(alive.begin(), alive.end(), kv.first) == alive.end();
            if (gone) {
                kv.second->cancel.store(true);
                if (kv.second->complete != nullptr) {
                    recent_.push_front(kv.second->complete);
                }
            }
            return gone;
        });
        std::size_t keep = 0;
        std::size_t frames = 0;
        while (keep < std::min(recent_.size(), kRecentRenders)) {
            frames += recent_[keep]->buffer->frame_count();
            if (frames > kRecentFrames) {
                break;
            }
            ++keep;
        }
        recent_.resize(keep);
    }
    idle_cv_.notify_all();
}

std::shared_ptr<TuneSlot> TuneRenderService::slot(std::uint32_t track_id, std::uint32_t clip_id) const {
    const std::scoped_lock lock(mutex_);
    const auto it = clips_.find({track_id, clip_id});
    return it != clips_.end() ? it->second->slot : nullptr;
}

TuneRenderStatus TuneRenderService::status(std::uint32_t track_id, std::uint32_t clip_id) const {
    const std::scoped_lock lock(mutex_);
    const auto it = clips_.find({track_id, clip_id});
    if (it == clips_.end()) {
        return TuneRenderStatus{};
    }
    TuneRenderStatus status = it->second->status;
    if (status.pending()) {
        status.pending_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                                      it->second->busy_since)
                                .count();
    }
    return status;
}

std::size_t TuneRenderService::pending() const {
    const std::scoped_lock lock(mutex_);
    return static_cast<std::size_t>(std::count_if(clips_.begin(), clips_.end(), [](const auto& kv) {
        return kv.second->serial != kv.second->done_serial;
    }));
}

void TuneRenderService::set_wake_callback(std::function<void()> wake) {
    const std::scoped_lock lock(mutex_);
    wake_ = std::move(wake);
}

void TuneRenderService::set_chunk_hook_for_tests(std::function<void()> hook) {
    const std::scoped_lock lock(mutex_);
    chunk_hook_ = std::move(hook);
}

bool TuneRenderService::wait_idle(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return idle_cv_.wait_for(lock, timeout, [this] {
        return std::all_of(clips_.begin(), clips_.end(),
                           [](const auto& kv) { return kv.second->serial == kv.second->done_serial; });
    });
}

void TuneRenderService::wake() {
    std::function<void()> fn;
    {
        const std::scoped_lock lock(mutex_);
        fn = wake_;
    }
    if (fn) {
        fn();
    }
}

void TuneRenderService::worker() {
    for (;;) {
        std::shared_ptr<Clip> clip;
        Target target;
        std::uint64_t serial = 0;
        {
            std::unique_lock lock(mutex_);
            for (;;) {
                if (stop_) {
                    return;
                }
                const auto now = std::chrono::steady_clock::now();
                auto next_try = std::chrono::steady_clock::time_point::max();
                clip.reset();
                for (const auto& [key, c] : clips_) {
                    if (c->serial == c->done_serial) {
                        continue;
                    }
                    if (c->retry_at > now) {
                        next_try = std::min(next_try, c->retry_at);
                    } else if (clip == nullptr || c->order > clip->order) {
                        clip = c;
                    }
                }
                if (clip != nullptr) {
                    break;
                }
                if (next_try == std::chrono::steady_clock::time_point::max()) {
                    work_cv_.wait(lock);
                } else {
                    work_cv_.wait_until(lock, next_try);
                }
            }
            target = clip->target;
            serial = clip->serial;
            clip->cancel.store(false);
        }
        core::JobRegistry::Job activity = core::JobRegistry::global().start("tune_render", "Rendering pitch edits");
        activity.set_quiet(); // shown only when it takes a while (docs/ACTIVITY.md)
        try {
            process(*clip, target, serial);
        } catch (const std::exception& e) { // out of memory on a huge clip
            activity.fail(e.what());
            finish(*clip, serial, TuneRenderState::Failed, e.what());
        }
    }
}

void TuneRenderService::publish(Clip& clip, std::uint64_t serial, std::unique_ptr<TuneVersion> version) {
    clip.slot->publish(std::move(version));
    {
        const std::scoped_lock lock(mutex_);
        ++clip.status.publications;
        if (serial == clip.serial && clip.status.first_ms == 0.0) {
            clip.status.first_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - clip.changed).count();
        }
    }
    wake();
}

void TuneRenderService::finish(Clip& clip, std::uint64_t serial, TuneRenderState state, const std::string& error) {
    {
        const std::scoped_lock lock(mutex_);
        clip.done_serial = serial;
        if (serial == clip.serial) {
            clip.status.state = state;
            clip.status.progress = 1.0F;
            clip.status.error = error;
            clip.status.ready_ms =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - clip.changed).count();
        }
    }
    idle_cv_.notify_all();
    wake();
}

void TuneRenderService::report(Clip& clip, std::uint64_t serial, TuneRenderState state, float progress) {
    bool changed = false;
    {
        const std::scoped_lock lock(mutex_);
        if (serial == clip.serial) {
            // Wake the UI on every visible step, not on every chunk.
            changed = clip.status.state != state || progress - clip.status.progress >= 0.05F;
            if (changed) {
                clip.status.state = state;
                clip.status.progress = progress;
            }
        }
    }
    if (changed) {
        wake();
    }
}

std::shared_ptr<const tune::Recording>
TuneRenderService::recording_for(Clip& clip, const Target& target,
                                 const std::shared_ptr<const PitchAnalysis>& analysis) {
    if (clip.recording != nullptr && clip.analysis == analysis) {
        return clip.recording;
    }
    std::erase_if(recordings_, [](const auto& r) { return r.first.expired() || r.second.expired(); });
    std::shared_ptr<const tune::Recording> recording;
    for (const auto& [a, r] : recordings_) { // clips of the same audio share the pitch marks
        if (a.lock() == analysis) {
            recording = r.lock();
        }
    }
    if (recording == nullptr || recording->audio().left != target.buffer->samples_l.data()) {
        recording = make_recording(target.buffer, target.scale, analysis);
        recordings_.emplace_back(analysis, recording);
    }
    clip.analysis = analysis;
    clip.recording = recording;
    clip.base.clear(); // signatures are only comparable on one recording
    clip.spare.clear();
    return recording;
}

void TuneRenderService::process(Clip& clip, const Target& target, std::uint64_t serial) {
    if (target.edit == nullptr || target.edit->is_identity()) {
        publish(clip, serial, std::make_unique<TuneVersion>()); // back to the clip's own audio
        clip.base.clear();
        clip.spare.clear();
        clip.previous_edit = target.edit;
        finish(clip, serial, TuneRenderState::Ready);
        return;
    }

    // The analysis the clip's notes come from (its detection settings): the same voiced frames.
    const tune::DetectionSettings& detection = target.edit->detection;
    TuneStatus status = analysis_.status(target.buffer, target.scale, detection);
    const bool stale = status.state == TuneState::Cancelled || status.state == TuneState::Failed;
    if (status.state == TuneState::None || (stale && clip.requested_serial != serial)) {
        status = analysis_.request(target.buffer, target.scale, false, detection);
        clip.requested_serial = serial;
    }
    if (status.state == TuneState::Queued || status.state == TuneState::Running) {
        report(clip, serial, TuneRenderState::Analysing, status.progress);
        const std::scoped_lock lock(mutex_);
        if (serial == clip.serial) {
            clip.retry_at = std::chrono::steady_clock::now() + kAnalysisPoll;
        }
        return;
    }
    if (status.state != TuneState::Ready || status.result == nullptr) {
        finish(clip, serial, TuneRenderState::Failed,
               status.state == TuneState::Cancelled ? std::string("The analysis was cancelled.") : status.error);
        return;
    }
    report(clip, serial, TuneRenderState::Rendering, 0.0F);

    const std::shared_ptr<const tune::Recording> recording = recording_for(clip, target, status.result);
    const auto plan = tune::RenderPlan::make(recording, *target.edit, target.transpose);
    if (plan == nullptr) {
        return;
    }
    const auto& segments = plan->segments();
    std::vector<std::shared_ptr<const TunePiece>> pieces(segments.size());
    std::vector<std::shared_ptr<const TunePiece>> kept; // of abandoned renders, still wanted
    std::size_t missing_frames = 0;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const tune::RenderSegment& s = segments[i];
        const auto matches = [&s](const std::shared_ptr<const TunePiece>& p) {
            return p->first == s.first && p->left.size() == s.count && p->signature == s.signature;
        };
        if (const auto it = std::find_if(clip.base.begin(), clip.base.end(), matches); it != clip.base.end()) {
            pieces[i] = *it;
        } else if (const auto old = std::find_if(clip.spare.begin(), clip.spare.end(), matches);
                   old != clip.spare.end()) {
            pieces[i] = *old;
            kept.push_back(*old);
        } else {
            missing_frames += s.count;
        }
    }
    clip.spare = std::move(kept); // never more than the newest edit needs, however long a drag

    const double rate = recording->audio().sample_rate;
    const bool direct = static_cast<double>(missing_frames) <= options_.direct_seconds * rate;
    if (!direct) {
        // A preview first: a short window where it matters most (the playhead when it is in the
        // edited span, else where the change starts).
        double focus = -1.0;
        double changed_to = 0.0;
        if (clip.previous_edit != nullptr) {
            if (const auto dirty = tune::dirty_range(*clip.previous_edit, *target.edit, target.transpose)) {
                focus = recording->frame_of_source(dirty->first);
                changed_to = recording->frame_of_source(dirty->second);
            }
        }
        const double window = options_.preview_seconds * rate;
        if (target.playhead_frame >= 0.0 &&
            (focus < 0.0 || (target.playhead_frame >= focus - window && target.playhead_frame <= changed_to))) {
            focus = target.playhead_frame;
        }
        std::size_t pick = segments.size();
        for (std::size_t i = 0; i < segments.size(); ++i) {
            if (pieces[i] != nullptr) {
                continue;
            }
            pick = i;
            if (static_cast<double>(segments[i].end()) > focus) {
                break;
            }
        }
        const tune::RenderSegment& s = segments[pick];
        const auto length = std::min(s.count, static_cast<std::size_t>(window));
        const double lead = options_.preview_lead_seconds * rate;
        const auto start = static_cast<std::size_t>(
            std::clamp(focus - lead, static_cast<double>(s.first), static_cast<double>(s.end() - length)));
        auto version = std::make_unique<TuneVersion>();
        version->pieces = clip.base;
        version->patch = make_piece(*plan, pick, start - s.first, length);
        version->patch_fade = static_cast<std::size_t>(options_.patch_fade_seconds * rate);
        publish(clip, serial, std::move(version));
    }

    // The whole render. Short ones always finish, so dragging a note keeps updating; a long one
    // gives way to a newer change (what it finished is kept).
    std::size_t done_frames = 0;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (pieces[i] != nullptr) {
            continue;
        }
        const tune::RenderSegment& s = segments[i];
        auto piece = std::make_shared<TunePiece>();
        piece->first = s.first;
        piece->signature = s.signature;
        piece->left.resize(s.count);
        piece->right.resize(s.count);
        for (std::size_t offset = 0; offset < s.count; offset += kChunkFrames) {
            if (!direct) {
                std::function<void()> hook;
                {
                    const std::scoped_lock lock(mutex_);
                    hook = chunk_hook_;
                }
                if (hook) {
                    hook();
                }
                if (clip.cancel.load()) {
                    return; // not done: the worker comes back with the newest target
                }
            }
            const std::size_t n = std::min(kChunkFrames, s.count - offset);
            plan->render(i, offset, n, piece->left.data() + offset, piece->right.data() + offset);
            done_frames += n;
            report(clip, serial, TuneRenderState::Rendering,
                   static_cast<float>(done_frames) / static_cast<float>(std::max<std::size_t>(missing_frames, 1)));
        }
        pieces[i] = piece;
        clip.spare.push_back(std::move(piece));
    }
    auto version = std::make_unique<TuneVersion>();
    version->pieces = pieces;
    publish(clip, serial, std::move(version));
    clip.base = std::move(pieces);
    clip.spare.clear();
    clip.previous_edit = target.edit;
    auto done = std::make_shared<Rendered>(Rendered{target.buffer, target.edit, target.transpose, target.scale,
                                                    clip.base, recording, status.result});
    {
        const std::scoped_lock lock(mutex_);
        clip.complete = std::move(done);
    }
    finish(clip, serial, TuneRenderState::Ready);
}

} // namespace baccan::audio
