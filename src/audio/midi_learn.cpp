#include "audio/midi_learn.hpp"

#include <algorithm>
#include <array>
#include <chrono>

namespace baccan::audio {

namespace {

double steady_seconds() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

constexpr double kGestureGapSeconds = 0.35; // a pause this long ends one undo step

} // namespace

MidiLearn::MidiLearn(AudioEngine& engine, core::CommandBus& bus, std::function<double()> clock_seconds)
    : engine_(engine)
    , bus_(bus)
    , clock_(clock_seconds ? std::move(clock_seconds) : std::function<double()>(steady_seconds)) {}

void MidiLearn::start_learning(const Target& target) {
    learning_ = target;
    engine_.set_midi_learning(true);
}

void MidiLearn::cancel_learning() {
    learning_.reset();
    engine_.set_midi_learning(false);
}

const core::MidiMappingModel* MidiLearn::mapping_for(const Target& t) const {
    for (const core::MidiMappingModel& m : bus_.model().midi_mappings) {
        if (m.kind == t.kind && m.track_id == t.track_id && m.slot_index == t.slot_index &&
            (t.kind != core::AutomationTargetKind::DeviceParam || m.param_id == t.param_id)) {
            return &m;
        }
    }
    return nullptr;
}

void MidiLearn::refresh_engine_map() {
    std::array<std::uint32_t, 128> bits{};
    for (const core::MidiMappingModel& m : bus_.model().midi_mappings) {
        bits[m.cc & 0x7FU] |= m.channel < 0 ? (1U << 16U) : (1U << static_cast<unsigned>(m.channel));
    }
    engine_.set_midi_cc_map(bits);
}

void MidiLearn::pump() {
    if (seen_revision_ != bus_.revision()) {
        seen_revision_ = bus_.revision();
        refresh_engine_map();
    }
    AudioEngine::MidiCcEvent ev;
    while (engine_.pop_midi_cc(ev)) {
        handle(ev);
    }
    if (applied_since_break_ && clock_() - last_apply_time_ > kGestureGapSeconds) {
        bus_.break_coalescing(); // the hand paused: the next move is a new undo step
        applied_since_break_ = false;
    }
}

void MidiLearn::inject_cc(std::uint8_t channel, std::uint8_t cc, std::uint8_t value) {
    handle(AudioEngine::MidiCcEvent{static_cast<std::uint8_t>(channel & 0x0FU), static_cast<std::uint8_t>(cc & 0x7FU),
                                    static_cast<std::uint8_t>(value & 0x7FU)});
}

void MidiLearn::handle(const AudioEngine::MidiCcEvent& ev) {
    if (learning_.has_value()) {
        const Target t = *learning_;
        cancel_learning();
        if (bus_.add_midi_mapping(ev.cc, ev.channel, t.kind, t.track_id, t.slot_index, t.param_id) != 0U) {
            refresh_engine_map();
            seen_revision_ = bus_.revision();
        }
        return;
    }
    // copy: applying a value edits the model while we walk it
    const std::vector<core::MidiMappingModel> mappings = bus_.model().midi_mappings;
    for (const core::MidiMappingModel& m : mappings) {
        if (m.cc == ev.cc && (m.channel < 0 || m.channel == ev.channel)) {
            apply(m, ev.value);
        }
    }
}

void MidiLearn::apply(const core::MidiMappingModel& m, std::uint8_t value) {
    const float v = static_cast<float>(value) / 127.0F;
    const core::TrackModel* trk = m.track_id == 0 ? nullptr : bus_.model().find_track(m.track_id);
    if (m.track_id != 0 && trk == nullptr) {
        return;
    }
    switch (m.kind) {
    case core::AutomationTargetKind::StripGain: {
        const float db = core::automation_norm_to_gain_db(v);
        bus_.set_strip_gain_db(m.track_id, db, true);
        engine_.submit_command(EngineCommand::make_strip_gain_db(m.track_id, db));
        break;
    }
    case core::AutomationTargetKind::StripPan: {
        const float pan = core::automation_norm_to_pan(v);
        bus_.set_strip_pan(m.track_id, pan, true);
        engine_.submit_command(EngineCommand::make_strip_pan(m.track_id, pan));
        break;
    }
    case core::AutomationTargetKind::SendGain: {
        if (trk == nullptr || m.slot_index < 0 || static_cast<std::size_t>(m.slot_index) >= trk->sends.size()) {
            return;
        }
        const core::SendModel& s = trk->sends[static_cast<std::size_t>(m.slot_index)];
        const float db = core::automation_norm_to_gain_db(v);
        bus_.configure_send(m.track_id, static_cast<std::size_t>(m.slot_index), s.aux_track_id, db, s.pre_fader,
                            s.enabled, true);
        engine_.submit_command(EngineCommand::make_send_gain_db(m.track_id, static_cast<std::uint8_t>(m.slot_index), db));
        break;
    }
    case core::AutomationTargetKind::DeviceParam:
        bus_.set_device_param(m.track_id, m.slot_index, m.param_id, v, true);
        engine_.submit_command(EngineCommand::make_device_param(m.track_id, static_cast<std::int8_t>(m.slot_index),
                                                                m.param_id, v));
        break;
    }
    last_apply_time_ = clock_();
    applied_since_break_ = true;
}

} // namespace baccan::audio
