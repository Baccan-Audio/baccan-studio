#include "core/job_registry.hpp"

#include <algorithm>

namespace baccan::core {

JobRegistry& JobRegistry::global() {
    static JobRegistry registry;
    return registry;
}

const char* job_state_name(JobRegistry::State state) noexcept {
    switch (state) {
    case JobRegistry::State::Running:
        return "running";
    case JobRegistry::State::Done:
        return "done";
    case JobRegistry::State::Failed:
        return "failed";
    case JobRegistry::State::Cancelled:
        return "cancelled";
    }
    return "running";
}

ActivitySummary summarize_activity(const std::vector<JobRegistry::Info>& jobs) {
    ActivitySummary s;
    const JobRegistry::Info* single = nullptr;
    const JobRegistry::Info* latest_ended = nullptr;
    for (const auto& j : jobs) {
        if (j.state == JobRegistry::State::Running) {
            ++s.running;
            single = &j;
            s.window_waits = s.window_waits || j.on_ui_thread;
        } else if (latest_ended == nullptr || j.finished_ago_s < latest_ended->finished_ago_s) {
            latest_ended = &j;
        }
    }
    if (s.running == 1) {
        s.look = ActivitySummary::Look::Running;
        s.text = single->label + (single->detail.empty() ? std::string{} : ": " + single->detail);
        s.progress = single->progress;
    } else if (s.running > 1) {
        s.look = ActivitySummary::Look::Running;
        s.text = std::to_string(s.running) + " background actions";
    } else if (latest_ended != nullptr) {
        const bool failed = latest_ended->state == JobRegistry::State::Failed;
        s.look = failed ? ActivitySummary::Look::Failed : ActivitySummary::Look::Done;
        if (failed) {
            s.text = latest_ended->label + " failed" +
                     (latest_ended->message.empty() ? std::string{} : ": " + latest_ended->message);
        } else if (latest_ended->state == JobRegistry::State::Cancelled) {
            s.text = latest_ended->label + ": cancelled";
        } else {
            s.text = latest_ended->label + ": done";
        }
    }
    return s;
}

JobRegistry::Job JobRegistry::start(std::string kind, std::string label, std::string detail,
                                    std::function<void()> cancel) {
    auto flag = std::make_shared<std::atomic<bool>>(false);
    std::uint64_t id = 0;
    {
        const std::scoped_lock lock(mutex_);
        id = next_id_++;
        Entry e;
        e.kind = std::move(kind);
        e.label = std::move(label);
        e.detail = std::move(detail);
        e.cancel = std::move(cancel);
        e.cancel_flag = flag;
        e.started = Clock::now();
        entries_.emplace(id, std::move(e));
    }
    notify(true);
    return Job(this, id, std::move(flag));
}

void JobRegistry::prune_locked(Clock::time_point now) const {
    std::erase_if(entries_, [now](const auto& item) {
        const Entry& e = item.second;
        if (e.state == State::Running) {
            return false;
        }
        const double linger = e.state == State::Failed ? kFailedLingerS : kDoneLingerS;
        return std::chrono::duration<double>(now - e.ended).count() > linger;
    });
}

namespace {

template <typename Entry, typename TimePoint> bool shown(const Entry& e, TimePoint now, bool everything) {
    if (everything || !e.quiet) {
        return true;
    }
    const auto end = e.state == JobRegistry::State::Running ? now : e.ended;
    const double age = std::chrono::duration<double>(end - e.started).count();
    // Young quiet jobs stay hidden; one that ended quickly is not worth showing (failures are).
    return age >= JobRegistry::kQuietShowAfterS || e.state == JobRegistry::State::Failed;
}

} // namespace

std::vector<JobRegistry::Info> JobRegistry::snapshot(bool everything) const {
    const auto now = Clock::now();
    std::vector<Info> out;
    const std::scoped_lock lock(mutex_);
    prune_locked(now);
    out.reserve(entries_.size());
    for (const auto& [id, e] : entries_) {
        if (!shown(e, now, everything)) {
            continue;
        }
        Info i;
        i.id = id;
        i.kind = e.kind;
        i.label = e.label;
        i.detail = e.detail;
        i.progress = e.progress_source ? e.progress_source() : e.progress;
        i.cancellable = static_cast<bool>(e.cancel) && e.state == State::Running;
        i.cancel_requested = e.cancel_flag != nullptr && e.cancel_flag->load(std::memory_order_acquire);
        i.on_ui_thread = e.on_ui_thread;
        i.state = e.state;
        i.message = e.message;
        const auto end = e.state == State::Running ? now : e.ended;
        i.elapsed_s = std::chrono::duration<double>(end - e.started).count();
        i.finished_ago_s = e.state == State::Running ? 0.0 : std::chrono::duration<double>(now - e.ended).count();
        out.push_back(std::move(i));
    }
    return out;
}

std::size_t JobRegistry::running_count() const {
    const std::scoped_lock lock(mutex_);
    return static_cast<std::size_t>(std::ranges::count_if(
        entries_, [](const auto& item) { return item.second.state == State::Running; }));
}

bool JobRegistry::needs_redraw() const {
    const auto now = Clock::now();
    const std::scoped_lock lock(mutex_);
    prune_locked(now);
    // Quiet running jobs count too: they may become visible any moment.
    return std::ranges::any_of(entries_, [now](const auto& item) {
        return item.second.state == State::Running || shown(item.second, now, false);
    });
}

bool JobRegistry::cancel(std::uint64_t id, std::string* why) {
    std::function<void()> cancel;
    {
        const std::scoped_lock lock(mutex_);
        const auto it = entries_.find(id);
        if (it == entries_.end()) {
            if (why != nullptr) {
                *why = "no job has id " + std::to_string(id) + " (baccan://activity lists them)";
            }
            return false;
        }
        Entry& e = it->second;
        if (e.state != State::Running) {
            if (why != nullptr) {
                *why = "the job has already ended (" + std::string(job_state_name(e.state)) + ")";
            }
            return false;
        }
        if (!e.cancel) {
            if (why != nullptr) {
                *why = "\"" + e.label + "\" cannot be cancelled: it stops on its own";
            }
            return false;
        }
        if (e.cancel_flag->exchange(true, std::memory_order_acq_rel)) {
            return true; // already asked; nothing more to do
        }
        cancel = e.cancel;
    }
    notify(false);
    cancel(); // outside the lock: it may finish the job itself
    return true;
}

void JobRegistry::set_wake_callback(std::function<void()> wake) {
    const std::scoped_lock lock(mutex_);
    wake_ = std::move(wake);
}

void JobRegistry::notify(bool wake) {
    version_.fetch_add(1, std::memory_order_acq_rel);
    if (!wake) {
        return;
    }
    std::function<void()> callback;
    {
        const std::scoped_lock lock(mutex_);
        callback = wake_;
    }
    if (callback) {
        callback();
    }
}

void JobRegistry::record_slow_frame(double total_ms, std::string parts) {
    const std::scoped_lock lock(mutex_);
    slow_.push_back({total_ms, std::move(parts), Clock::now()});
    if (slow_.size() > kMaxSlowFrames) {
        slow_.erase(slow_.begin());
    }
}

std::vector<JobRegistry::SlowFrame> JobRegistry::slow_frames() const {
    const auto now = Clock::now();
    const std::scoped_lock lock(mutex_);
    std::vector<SlowFrame> out;
    out.reserve(slow_.size());
    for (const Slow& s : slow_) {
        out.push_back({s.total_ms, s.parts, std::chrono::duration<double>(now - s.when).count()});
    }
    return out;
}

void JobRegistry::clear() {
    {
        const std::scoped_lock lock(mutex_);
        entries_.clear();
        slow_.clear();
    }
    notify(true);
}

template <typename F> void JobRegistry::update(std::uint64_t id, F&& change, bool wake) {
    {
        const std::scoped_lock lock(mutex_);
        const auto it = entries_.find(id);
        if (it == entries_.end() || it->second.state != State::Running) {
            return;
        }
        change(it->second);
    }
    notify(wake);
}

// ---- Job ----------------------------------------------------------------------------------------

JobRegistry::Job::Job(Job&& other) noexcept
    : registry_(other.registry_), id_(other.id_), cancel_flag_(std::move(other.cancel_flag_)) {
    other.registry_ = nullptr;
    other.id_ = 0;
}

JobRegistry::Job& JobRegistry::Job::operator=(Job&& other) noexcept {
    if (this != &other) {
        if (registry_ != nullptr) {
            end(State::Done, {});
        }
        registry_ = other.registry_;
        id_ = other.id_;
        cancel_flag_ = std::move(other.cancel_flag_);
        other.registry_ = nullptr;
        other.id_ = 0;
    }
    return *this;
}

JobRegistry::Job::~Job() {
    if (registry_ != nullptr) {
        end(cancel_requested() ? State::Cancelled : State::Done, {});
    }
}

void JobRegistry::Job::set_label(std::string label) {
    if (registry_ != nullptr) {
        registry_->update(id_, [&](Entry& e) { e.label = std::move(label); }, false);
    }
}

void JobRegistry::Job::set_detail(std::string detail) {
    if (registry_ != nullptr) {
        registry_->update(id_, [&](Entry& e) { e.detail = std::move(detail); }, false);
    }
}

void JobRegistry::Job::set_progress(float fraction) {
    if (registry_ != nullptr) {
        registry_->update(id_, [&](Entry& e) { e.progress = fraction < 0.0F ? -1.0F : std::min(fraction, 1.0F); },
                          false);
    }
}

void JobRegistry::Job::set_progress_source(std::function<float()> source) {
    if (registry_ != nullptr) {
        registry_->update(id_, [&](Entry& e) { e.progress_source = std::move(source); }, false);
    }
}

void JobRegistry::Job::set_quiet() {
    if (registry_ != nullptr) {
        registry_->update(id_, [](Entry& e) { e.quiet = true; }, false);
    }
}

void JobRegistry::Job::set_on_ui_thread(bool on_ui_thread) {
    if (registry_ != nullptr) {
        registry_->update(id_, [&](Entry& e) { e.on_ui_thread = on_ui_thread; }, true);
    }
}

bool JobRegistry::Job::cancel_requested() const noexcept {
    return cancel_flag_ != nullptr && cancel_flag_->load(std::memory_order_acquire);
}

void JobRegistry::Job::finish(std::string message) {
    end(State::Done, std::move(message));
}

void JobRegistry::Job::fail(std::string message) {
    end(State::Failed, std::move(message));
}

void JobRegistry::Job::cancelled(std::string message) {
    end(State::Cancelled, message.empty() ? std::string("Cancelled") : std::move(message));
}

void JobRegistry::Job::end(State state, std::string message) {
    if (registry_ == nullptr) {
        return;
    }
    JobRegistry* reg = registry_;
    registry_ = nullptr;
    reg->update(id_, [&](Entry& e) {
        e.state = state;
        e.message = std::move(message);
        e.ended = Clock::now();
        e.cancel = nullptr; // may hold references to the work that just ended
        e.progress_source = nullptr;
    }, true);
}

} // namespace baccan::core
