#include "audio/tune_service.hpp"

#include "core/asset_cache.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <optional>
#include <system_error>

#include <sys/resource.h>

namespace baccan::audio {

namespace fs = std::filesystem;

namespace {

/// Bump when the analysis library changes its results, so stale disk entries are ignored.
constexpr std::uint32_t kCacheVersion = 2; // 2: every setting in the key
constexpr std::array<char, 8> kMagic{'B', 'A', 'C', 'T', 'U', 'N', 'E', '1'};

/// Two independent 64-bit mixes over the audio (a cache key, not a security hash).
struct ContentHash {
    std::uint64_t a = 1469598103934665603ULL;
    std::uint64_t b = 0x9E3779B97F4A7C15ULL;

    void add(std::uint64_t w) noexcept {
        a = (a ^ w) * 1099511628211ULL;
        b = std::rotl(b ^ w, 29) * 0xBF58476D1CE4E5B9ULL + 0x94D049BB133111EBULL;
    }
    void add(const void* data, std::size_t bytes) noexcept {
        const auto* p = static_cast<const unsigned char*>(data);
        while (bytes >= 8) {
            std::uint64_t w = 0;
            std::memcpy(&w, p, 8);
            add(w);
            p += 8;
            bytes -= 8;
        }
        if (bytes > 0) {
            std::uint64_t w = 0;
            std::memcpy(&w, p, bytes);
            add(w);
        }
    }
    [[nodiscard]] std::string hex() const {
        char buf[40];
        std::snprintf(buf, sizeof buf, "%016llx%016llx", static_cast<unsigned long long>(a),
                      static_cast<unsigned long long>(b));
        return buf;
    }
};

std::string content_key(const core::AudioClipBuffer& buf, const tune::AnalysisSettings& s) {
    ContentHash h;
    h.add(kCacheVersion);
    h.add(buf.sample_rate);
    h.add(buf.frame_count());
    // Every setting that shapes the result (tracker and segmenter alike).
    const tune::PitchTrackerSettings& p = s.pitch;
    const tune::NoteSegmenterSettings& n = s.notes;
    for (const float v : {p.min_hz, p.max_hz, p.hop_seconds, p.bin_cents, p.reference_hz, p.min_level_db,
                          p.max_glide_cents_per_second, p.switch_probability, p.unvoiced_bias, p.threshold_prior_a,
                          p.threshold_prior_b, p.max_analysis_rate_hz, n.min_note_seconds, n.max_gap_seconds,
                          n.split_cents, n.merge_cents, n.smooth_seconds, n.glide_cents_per_second,
                          n.min_glide_seconds, n.energy_split_db, n.edge_extend_seconds, n.edge_level_db}) {
        h.add(std::bit_cast<std::uint32_t>(v));
    }
    h.add(buf.samples_l.data(), buf.frame_count() * sizeof(float));
    h.add(buf.samples_r.data(), buf.frame_count() * sizeof(float));
    return h.hex();
}

template <typename T>
void put(std::ostream& out, const T& v) {
    out.write(reinterpret_cast<const char*>(&v), sizeof v);
}
template <typename T>
bool get(std::istream& in, T& v) {
    in.read(reinterpret_cast<char*>(&v), sizeof v);
    return in.good();
}

void save_cache(const fs::path& file, const tune::AnalysisResult& r) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    static std::atomic<unsigned> counter{0};
    fs::path tmp = file;
    tmp += ".tmp" + std::to_string(counter.fetch_add(1));
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return;
        }
        out.write(kMagic.data(), kMagic.size());
        put(out, kCacheVersion);
        put(out, r.sample_rate);
        put(out, r.hop_seconds);
        put(out, r.duration_s);
        put(out, static_cast<std::uint64_t>(r.frames.size()));
        put(out, static_cast<std::uint64_t>(r.notes.size()));
        for (const tune::PitchFrame& f : r.frames) {
            put(out, f.midi);
            put(out, f.hz);
            put(out, f.voiced_prob);
            put(out, f.rms_db);
            put(out, static_cast<std::uint8_t>(f.voiced ? 1 : 0));
        }
        for (const tune::Note& n : r.notes) {
            put(out, n.start_s);
            put(out, n.end_s);
            put(out, n.pitch_midi);
            put(out, n.deviation_cents);
            put(out, n.drift_cents);
            put(out, n.vibrato_rate_hz);
            put(out, n.vibrato_depth_cents);
            put(out, static_cast<std::uint8_t>((n.has_vibrato ? 1 : 0) | (n.is_glide ? 2 : 0)));
            put(out, n.level_db);
            put(out, n.confidence);
            put(out, n.first_frame);
            put(out, n.last_frame);
        }
        if (!out) {
            out.close();
            fs::remove(tmp, ec);
            return;
        }
    }
    fs::rename(tmp, file, ec);
    if (ec) {
        fs::remove(tmp, ec);
    }
}

std::optional<tune::AnalysisResult> load_cache(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    std::array<char, 8> magic{};
    std::uint32_t version = 0;
    tune::AnalysisResult r;
    std::uint64_t frames = 0;
    std::uint64_t notes = 0;
    in.read(magic.data(), magic.size());
    if (!in || magic != kMagic || !get(in, version) || version != kCacheVersion || !get(in, r.sample_rate) ||
        !get(in, r.hop_seconds) || !get(in, r.duration_s) || !get(in, frames) || !get(in, notes)) {
        return std::nullopt;
    }
    // Bounds against the file size, so a damaged header cannot ask for huge allocations.
    constexpr std::uint64_t kFrameBytes = 4 * sizeof(float) + 1;
    constexpr std::uint64_t kNoteBytes = 3 * sizeof(double) + 6 * sizeof(float) + 1 + 2 * sizeof(std::uint32_t);
    std::error_code ec;
    const std::uint64_t size = fs::file_size(file, ec);
    if (ec || frames > size / kFrameBytes || notes > size / kNoteBytes || !(r.hop_seconds > 0.0)) {
        return std::nullopt;
    }
    r.frames.resize(frames);
    for (std::size_t i = 0; i < r.frames.size(); ++i) {
        tune::PitchFrame& f = r.frames[i];
        std::uint8_t voiced = 0;
        if (!get(in, f.midi) || !get(in, f.hz) || !get(in, f.voiced_prob) || !get(in, f.rms_db) || !get(in, voiced)) {
            return std::nullopt;
        }
        f.voiced = voiced != 0;
        f.time_s = static_cast<double>(i) * r.hop_seconds;
    }
    r.notes.resize(notes);
    for (tune::Note& n : r.notes) {
        std::uint8_t flags = 0;
        if (!get(in, n.start_s) || !get(in, n.end_s) || !get(in, n.pitch_midi) || !get(in, n.deviation_cents) ||
            !get(in, n.drift_cents) || !get(in, n.vibrato_rate_hz) || !get(in, n.vibrato_depth_cents) ||
            !get(in, flags) || !get(in, n.level_db) || !get(in, n.confidence) || !get(in, n.first_frame) ||
            !get(in, n.last_frame)) {
            return std::nullopt;
        }
        n.has_vibrato = (flags & 1) != 0;
        n.is_glide = (flags & 2) != 0;
    }
    return r;
}

/// The analysis in source time.
std::shared_ptr<const PitchAnalysis> to_source_time(tune::AnalysisResult&& r, double scale,
                                                    const tune::DetectionSettings& detection) {
    auto out = std::make_shared<PitchAnalysis>();
    out->contour.hop_s = r.hop_seconds * scale;
    out->contour.frames = std::move(r.frames);
    for (tune::PitchFrame& f : out->contour.frames) {
        f.time_s *= scale;
    }
    tune::PitchEdit seed = tune::make_pitch_edit(r.notes, r.duration_s * scale, scale);
    seed.detection = detection;
    out->seed = std::make_shared<const tune::PitchEdit>(std::move(seed));
    return out;
}

} // namespace

const char* tune_state_name(TuneState state) noexcept {
    switch (state) {
    case TuneState::Queued: return "queued";
    case TuneState::Running: return "running";
    case TuneState::Ready: return "ready";
    case TuneState::Cancelled: return "cancelled";
    case TuneState::Failed: return "failed";
    case TuneState::None: break;
    }
    return "none";
}

TuneService::TuneService()
    : TuneService(Options{}) {
}

TuneService::TuneService(Options options)
    : options_(std::move(options)) {
    if (options_.cache_dir.empty()) {
        options_.cache_dir = core::cache_root() / "tune";
    }
}

TuneService::~TuneService() {
    {
        const std::scoped_lock lock(mutex_);
        stop_ = true;
        for (const auto& job : queue_) {
            job->cancel.store(true);
        }
        queue_.clear();
        if (running_ != nullptr) {
            running_->cancel.store(true);
        }
    }
    work_cv_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

TuneService::Key TuneService::key_of(const core::AudioClipBuffer* buffer, double scale,
                                     const tune::DetectionSettings& d) noexcept {
    ContentHash h;
    for (const float v : {d.min_note_seconds, d.unvoiced_bias, d.min_level_db, d.split_cents, d.merge_cents,
                          d.edge_extend_seconds, d.edge_level_db}) {
        h.add(std::bit_cast<std::uint32_t>(v));
    }
    return {buffer, std::llround(scale * 1e6), h.a};
}

tune::AnalysisSettings TuneService::effective_settings(const tune::AnalysisSettings& base,
                                                       const tune::DetectionSettings& detection) {
    if (detection.is_default()) {
        return base;
    }
    tune::AnalysisSettings s = base;
    const tune::AnalysisSettings d = tune::to_analysis_settings(detection);
    s.pitch.unvoiced_bias = d.pitch.unvoiced_bias;
    s.pitch.min_level_db = d.pitch.min_level_db;
    s.notes.min_note_seconds = d.notes.min_note_seconds;
    s.notes.split_cents = d.notes.split_cents;
    s.notes.merge_cents = d.notes.merge_cents;
    s.notes.edge_extend_seconds = d.notes.edge_extend_seconds;
    s.notes.edge_level_db = d.notes.edge_level_db;
    return s;
}

TuneStatus TuneService::status_of(const Job& job) {
    TuneStatus s;
    s.state = job.state;
    s.progress = job.state == TuneState::Ready ? 1.0F : job.progress.load();
    s.result = job.result;
    s.error = job.error;
    s.from_disk_cache = job.from_disk;
    return s;
}

const TuneService::Entry* TuneService::find_locked(const std::shared_ptr<const core::AudioClipBuffer>& buffer,
                                                   double scale, const tune::DetectionSettings& detection) const {
    const auto it = entries_.find(key_of(buffer.get(), scale, detection));
    if (it == entries_.end() || it->second.buffer.lock() != buffer) {
        return nullptr;
    }
    return &it->second;
}

TuneStatus TuneService::status(const std::shared_ptr<const core::AudioClipBuffer>& buffer,
                               double buffer_scale, const tune::DetectionSettings& detection) const {
    const std::scoped_lock lock(mutex_);
    const Entry* e = buffer != nullptr ? find_locked(buffer, buffer_scale, detection) : nullptr;
    return e != nullptr ? status_of(*e->job) : TuneStatus{};
}

TuneStatus TuneService::request(const std::shared_ptr<const core::AudioClipBuffer>& buffer,
                                double buffer_scale, bool force, const tune::DetectionSettings& detection) {
    if (buffer == nullptr || buffer->frame_count() == 0 || !(buffer_scale > 0.0) || buffer->sample_rate < 1000) {
        TuneStatus s;
        s.state = TuneState::Failed;
        s.error = "The clip has no audio to analyse.";
        return s;
    }
    std::unique_lock lock(mutex_);
    std::erase_if(entries_, [](const auto& kv) { return kv.second.buffer.expired(); });
    if (const Entry* e = find_locked(buffer, buffer_scale, detection); e != nullptr) {
        const TuneState st = e->job->state;
        const bool busy = st == TuneState::Queued || st == TuneState::Running;
        if (busy || (st == TuneState::Ready && !force)) {
            return status_of(*e->job);
        }
    }
    auto job = std::make_shared<Job>();
    job->buffer = buffer;
    job->scale = buffer_scale;
    job->detection = detection;
    job->force = force;
    entries_[key_of(buffer.get(), buffer_scale, detection)] = Entry{buffer, job};
    queue_.push_back(job);
    const TuneStatus s = status_of(*job);
    if (!thread_.joinable()) {
        thread_ = std::thread([this] { worker(); });
    }
    lock.unlock();
    work_cv_.notify_one();
    return s;
}

bool TuneService::cancel(const std::shared_ptr<const core::AudioClipBuffer>& buffer, double buffer_scale,
                         const tune::DetectionSettings& detection) {
    std::unique_lock lock(mutex_);
    const Entry* e = buffer != nullptr ? find_locked(buffer, buffer_scale, detection) : nullptr;
    if (e == nullptr || (e->job->state != TuneState::Queued && e->job->state != TuneState::Running)) {
        return false;
    }
    const std::shared_ptr<Job> job = e->job;
    job->cancel.store(true);
    job->state = TuneState::Cancelled;
    if (std::erase(queue_, job) > 0) {
        job->buffer.reset();
    }
    lock.unlock();
    idle_cv_.notify_all();
    return true;
}

void TuneService::cancel_all() {
    {
        const std::scoped_lock lock(mutex_);
        for (const auto& job : queue_) {
            job->cancel.store(true);
            job->state = TuneState::Cancelled;
            job->buffer.reset();
        }
        queue_.clear();
        if (running_ != nullptr) {
            running_->cancel.store(true);
            running_->state = TuneState::Cancelled;
        }
    }
    idle_cv_.notify_all();
}

void TuneService::set_wake_callback(std::function<void()> wake) {
    const std::scoped_lock lock(mutex_);
    wake_ = std::move(wake);
}

bool TuneService::wait_idle(std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return idle_cv_.wait_for(lock, timeout, [this] { return queue_.empty() && running_ == nullptr; });
}

void TuneService::worker() {
    // Analysis is background work: keep it out of the way of the UI and the audio threads.
    (void)setpriority(PRIO_PROCESS, 0, 10);
    for (;;) {
        std::shared_ptr<Job> job;
        {
            std::unique_lock lock(mutex_);
            work_cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
            if (stop_) {
                return;
            }
            job = queue_.front();
            queue_.pop_front();
            job->state = TuneState::Running;
            running_ = job;
        }
        {
            // The activity indicator (docs/ACTIVITY.md): shown when it takes a while.
            core::JobRegistry::Job activity = core::JobRegistry::global().start(
                "tune_analysis", "Analysing pitch", {}, [job] { job->cancel.store(true); });
            activity.set_quiet();
            run(*job, activity);
            if (job->state == TuneState::Failed) {
                activity.fail(job->error.empty() ? std::string("The analysis failed") : job->error);
            } else if (job->state == TuneState::Cancelled) {
                activity.cancelled();
            }
        }
        std::function<void()> wake;
        {
            const std::scoped_lock lock(mutex_);
            job->buffer.reset();
            running_.reset();
            wake = wake_;
        }
        idle_cv_.notify_all();
        if (wake) {
            wake();
        }
    }
}

TuneService::Outcome TuneService::compute(const core::AudioClipBuffer& buf, double scale, const Options& options,
                                          const tune::DetectionSettings& detection, bool force,
                                          const tune::AnalysisHooks& hooks) {
    const tune::AnalysisSettings settings = effective_settings(options.settings, detection);
    Outcome out;
    const auto cancelled = [&hooks] { return hooks.cancelled(); };
    try {
        fs::path file;
        if (options.disk_cache) {
            const fs::path dir = options.cache_dir.empty() ? core::cache_root() / "tune" : options.cache_dir;
            file = dir / (content_key(buf, settings) + ".btune");
            if (!force) {
                if (auto cached = load_cache(file)) {
                    std::error_code ec;
                    fs::last_write_time(file, fs::file_time_type::clock::now(), ec); // keep it from the GC
                    out.result = to_source_time(std::move(*cached), scale, detection);
                    out.from_disk = true;
                    return out;
                }
            }
        }
        tune::AnalysisResult r = tune::analyze_stereo(buf.samples_l.data(), buf.samples_r.data(), buf.frame_count(),
                                                      static_cast<double>(buf.sample_rate), settings, hooks);
        if (r.cancelled || cancelled()) {
            return out;
        }
        if (r.frames.empty()) {
            out.error = "The audio could not be analysed.";
            return out;
        }
        if (!file.empty()) {
            save_cache(file, r);
        }
        out.result = to_source_time(std::move(r), scale, detection);
    } catch (const std::exception& e) { // e.g. out of memory on a huge file
        out.error = e.what();
    }
    return out;
}

std::shared_ptr<const PitchAnalysis> TuneService::analyze_now(const core::AudioClipBuffer& buffer,
                                                              double buffer_scale, const Options& options,
                                                              const std::atomic<bool>* cancel,
                                                              const tune::DetectionSettings& detection) {
    if (buffer.frame_count() == 0 || !(buffer_scale > 0.0) || buffer.sample_rate < 1000) {
        return nullptr;
    }
    tune::AnalysisHooks hooks;
    hooks.cancel = cancel;
    return compute(buffer, buffer_scale, options, detection, false, hooks).result;
}

void TuneService::run(Job& job, core::JobRegistry::Job& activity) {
    tune::AnalysisHooks hooks;
    hooks.cancel = &job.cancel;
    activity.set_progress_source([&job] { return job.progress.load(); });
    hooks.on_progress = [&job](float p) { job.progress.store(p); };
    Outcome outcome = compute(*job.buffer, job.scale, options_, job.detection, job.force, hooks);
    const std::scoped_lock lock(mutex_);
    if (job.cancel.load()) {
        job.state = TuneState::Cancelled;
        return;
    }
    job.state = outcome.result != nullptr ? TuneState::Ready : TuneState::Failed;
    job.result = std::move(outcome.result);
    job.from_disk = outcome.from_disk;
    job.error = std::move(outcome.error);
}

} // namespace baccan::audio
