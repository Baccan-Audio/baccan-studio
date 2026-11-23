#include "audio/automation_recorder.hpp"

#include <algorithm>
#include <cmath>

namespace baccan::audio {

namespace {

constexpr double kMinPointSpacing = 1.0 / 32.0; // beats
constexpr float kMinValueStep = 0.002F;

double steady_seconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

AutomationRecorder::AutomationRecorder(AudioEngine& engine, core::CommandBus& bus,
                                       std::function<double()> clock_seconds)
    : engine_(engine)
    , bus_(bus)
    , clock_(clock_seconds ? std::move(clock_seconds) : std::function<double()>(steady_seconds)) {}

void AutomationRecorder::set_mode(AutomationRecordMode mode) {
    mode_ = mode;
    if (mode_ == AutomationRecordMode::Off) {
        pump(); // ends every open pass
    }
}

std::uint32_t AutomationRecorder::find_lane(const Pass& p) const {
    const core::TrackModel* trk = bus_.model().find_track(p.track_id);
    if (trk == nullptr) {
        return 0;
    }
    for (const core::AutomationLane& lane : trk->automation_lanes) {
        if (lane.target_kind == p.kind && lane.slot_index == p.slot_index && lane.param_id == p.param_id) {
            return lane.lane_id;
        }
    }
    return 0;
}

void AutomationRecorder::on_edit(const core::CommandBus::ParamEdit& e) {
    if (mode_ == AutomationRecordMode::Off || !engine_.transport().is_playing()) {
        return;
    }
    const double beat = engine_.transport().beat_position();
    const Key key{static_cast<int>(e.kind), e.track_id, e.slot_index, e.param_id};
    auto it = passes_.find(key);
    if (it != passes_.end() && beat < it->second.end_beat - 0.5) {
        // the playhead jumped back (loop wrap or seek): close that pass and start a new one
        finish(it->second);
        passes_.erase(it);
        it = passes_.end();
    }
    if (it == passes_.end()) {
        Pass p;
        p.kind = e.kind;
        p.track_id = e.track_id;
        p.slot_index = e.slot_index;
        p.param_id = e.param_id;
        p.first_beat = beat;
        p.lane_id = find_lane(p);
        if (p.lane_id != 0) {
            engine_.submit_command(EngineCommand::make_automation_override(p.lane_id, true));
        }
        it = passes_.emplace(key, std::move(p)).first;
    }
    Pass& p = it->second;
    p.last_edit_time = clock_();
    p.end_beat = std::max(p.end_beat, beat);
    p.last_value = e.normalized;
    if (!p.points.empty() && beat - p.points.back().first < kMinPointSpacing &&
        std::fabs(e.normalized - p.points.back().second) < kMinValueStep * 8.0F) {
        p.points.back().second = e.normalized; // same spot: keep the newest value
        return;
    }
    p.points.emplace_back(beat, e.normalized);
}

void AutomationRecorder::pump() {
    const double now = clock_();
    const bool playing = engine_.transport().is_playing();
    const double beat = engine_.transport().beat_position();
    for (auto it = passes_.begin(); it != passes_.end();) {
        Pass& p = it->second;
        if (playing && mode_ == AutomationRecordMode::Write) {
            p.end_beat = std::max(p.end_beat, beat); // keep holding the last value
        }
        const bool over = mode_ == AutomationRecordMode::Off || !playing ||
                          (mode_ == AutomationRecordMode::Touch && now - p.last_edit_time > kTouchReleaseSeconds);
        if (over) {
            finish(p);
            it = passes_.erase(it);
        } else {
            ++it;
        }
    }
}

void AutomationRecorder::finish(const Pass& pass) {
    if (pass.points.empty()) {
        if (pass.lane_id != 0) {
            engine_.submit_command(EngineCommand::make_automation_override(pass.lane_id, false));
        }
        return;
    }
    // thin the recorded curve, always keeping the first and the last point
    std::vector<std::pair<double, float>> rec;
    for (std::size_t i = 0; i < pass.points.size(); ++i) {
        const auto& pt = pass.points[i];
        const bool last = i + 1 == pass.points.size();
        if (rec.empty() || last ||
            (pt.first - rec.back().first >= kMinPointSpacing && std::fabs(pt.second - rec.back().second) >= kMinValueStep)) {
            rec.push_back(pt);
        }
    }
    if (mode_ == AutomationRecordMode::Write || pass.end_beat > rec.back().first + 1e-6) {
        // hold the last value until the pass ended (Write: until stop)
        if (pass.end_beat > rec.back().first + 1e-6) {
            rec.emplace_back(pass.end_beat, rec.back().second);
        }
    }
    const double lo = rec.front().first;
    const double hi = rec.back().first;

    std::vector<std::pair<double, float>> merged;
    if (const core::TrackModel* trk = bus_.model().find_track(pass.track_id)) {
        for (const core::AutomationLane& lane : trk->automation_lanes) {
            if (lane.target_kind == pass.kind && lane.slot_index == pass.slot_index &&
                lane.param_id == pass.param_id) {
                for (const core::AutomationPoint& ap : lane.points) {
                    if (ap.beat < lo - 1e-9 || ap.beat > hi + 1e-9) {
                        merged.emplace_back(ap.beat, ap.value); // outside the written span: kept
                    }
                }
            }
        }
    }
    merged.insert(merged.end(), rec.begin(), rec.end());
    std::ranges::stable_sort(merged, {}, &std::pair<double, float>::first);
    (void)bus_.set_automation_lane_points(pass.track_id, pass.kind, pass.slot_index, pass.param_id,
                                          merged, true);
    bus_.break_coalescing();
    // resume the lane (it may have been created just now: look it up again)
    const std::uint32_t lane = find_lane(pass);
    for (const std::uint32_t id : {pass.lane_id, lane}) {
        if (id != 0) {
            engine_.submit_command(EngineCommand::make_automation_override(id, false));
        }
    }
}

} // namespace baccan::audio
