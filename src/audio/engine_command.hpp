#pragma once

#include <cstdint>
#include <type_traits>

namespace baccan::audio {

/// Command opcodes sent from UI / MCP to the RT audio thread over an SpscQueue (SPEC RT-5).
enum class EngineCommandType : std::uint8_t {
    Play,
    Stop,
    SetRecording,
    SetBpm,
    SeekSamples,
    SetLoop,
    SetMetronome,
    NoteOn,
    NoteOff,
    AllNotesOff,
    PitchBend,      ///< M22: float_a = bend in [-1, 1]
    ControlChange,  ///< M22: u8_a = controller number, float_a = value in [0, 1]
    ChannelPressure, ///< M26: float_a = channel pressure (aftertouch) in [0, 1]
    SetStripGainDb,
    SetStripPan,
    SetStripMute,
    SetStripSolo,
    SetSendGainDb,
    SetSendEnabled,
    SetSendPreFader,
    SetDeviceParam,
    AutomationOverride, ///< M25: u32 = lane id (param_id), u8_a = 1 suspends that lane's playback (recording)
    StartCountIn, ///< M17: metronome-only bar(s) before the transport starts (float_a = beats)
};

/// Fixed-size, trivially-copyable command packet for the UI → Audio SPSC queue (SPEC RT-5).
struct EngineCommand {
    EngineCommandType type = EngineCommandType::Stop;
    std::uint8_t u8_a = 0;      ///< e.g. MIDI key, send index, or boolean flag
    std::int8_t i8_a = 0;       ///< e.g. slot index (-1 = instrument, 0..N-1 = insert)
    std::uint8_t u8_b = 0;      ///< e.g. MIDI channel or secondary flag
    std::uint32_t track_id = 0; ///< Target track ID (0 = Master or global)
    std::uint32_t param_id = 0; ///< Parameter ID for SetDeviceParam
    float float_a = 0.0F;       ///< Gain dB, Pan, BPM, velocity, normalized param, loop start
    float float_b = 0.0F;       ///< Secondary float (e.g. loop end beats)
    std::uint64_t u64_a = 0;    ///< Sample position for SeekSamples

    static constexpr EngineCommand make_play(bool playing) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::Play;
        cmd.u8_a = playing ? 1U : 0U;
        return cmd;
    }

    static constexpr EngineCommand make_automation_override(std::uint32_t lane_id, bool suspended) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::AutomationOverride;
        cmd.param_id = lane_id;
        cmd.u8_a = suspended ? 1U : 0U;
        return cmd;
    }

    static constexpr EngineCommand make_stop() noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::Stop;
        return cmd;
    }

    static constexpr EngineCommand make_recording(bool rec) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SetRecording;
        cmd.u8_a = rec ? 1U : 0U;
        return cmd;
    }

    static constexpr EngineCommand make_bpm(float bpm) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SetBpm;
        cmd.float_a = bpm;
        return cmd;
    }

    static constexpr EngineCommand make_seek_samples(std::uint64_t samples) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SeekSamples;
        cmd.u64_a = samples;
        return cmd;
    }

    static constexpr EngineCommand make_loop(bool enabled, float start_beats,
                                             float end_beats) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SetLoop;
        cmd.u8_a = enabled ? 1U : 0U;
        cmd.float_a = start_beats;
        cmd.float_b = end_beats;
        return cmd;
    }

    static constexpr EngineCommand make_count_in(float beats, bool record) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::StartCountIn;
        cmd.float_a = beats;
        cmd.u8_a = record ? 1U : 0U;
        return cmd;
    }

    static constexpr EngineCommand make_metronome(bool enabled) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SetMetronome;
        cmd.u8_a = enabled ? 1U : 0U;
        return cmd;
    }

    static constexpr EngineCommand make_note_on(std::uint32_t track_id, std::uint8_t key,
                                                float velocity, std::uint8_t channel = 0) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::NoteOn;
        cmd.track_id = track_id;
        cmd.u8_a = key;
        cmd.u8_b = channel;
        cmd.float_a = velocity;
        return cmd;
    }

    static constexpr EngineCommand make_note_off(std::uint32_t track_id, std::uint8_t key,
                                                 std::uint8_t channel = 0) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::NoteOff;
        cmd.track_id = track_id;
        cmd.u8_a = key;
        cmd.u8_b = channel;
        return cmd;
    }

    static constexpr EngineCommand make_pitch_bend(std::uint32_t track_id, float bend,
                                                   std::uint8_t channel = 0) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::PitchBend;
        cmd.track_id = track_id;
        cmd.u8_b = channel;
        cmd.float_a = bend;
        return cmd;
    }

    static constexpr EngineCommand make_channel_pressure(std::uint32_t track_id, float pressure,
                                                         std::uint8_t channel = 0) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::ChannelPressure;
        cmd.track_id = track_id;
        cmd.u8_b = channel;
        cmd.float_a = pressure;
        return cmd;
    }

    static constexpr EngineCommand make_control_change(std::uint32_t track_id, std::uint8_t cc,
                                                       float value, std::uint8_t channel = 0) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::ControlChange;
        cmd.track_id = track_id;
        cmd.u8_a = cc;
        cmd.u8_b = channel;
        cmd.float_a = value;
        return cmd;
    }

    static constexpr EngineCommand make_all_notes_off(std::uint32_t track_id) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::AllNotesOff;
        cmd.track_id = track_id;
        return cmd;
    }

    static constexpr EngineCommand make_strip_gain_db(std::uint32_t track_id,
                                                      float gain_db) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SetStripGainDb;
        cmd.track_id = track_id;
        cmd.float_a = gain_db;
        return cmd;
    }

    static constexpr EngineCommand make_strip_pan(std::uint32_t track_id, float pan) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SetStripPan;
        cmd.track_id = track_id;
        cmd.float_a = pan;
        return cmd;
    }

    static constexpr EngineCommand make_strip_mute(std::uint32_t track_id, bool mute) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SetStripMute;
        cmd.track_id = track_id;
        cmd.u8_a = mute ? 1U : 0U;
        return cmd;
    }

    static constexpr EngineCommand make_strip_solo(std::uint32_t track_id, bool solo) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SetStripSolo;
        cmd.track_id = track_id;
        cmd.u8_a = solo ? 1U : 0U;
        return cmd;
    }

    static constexpr EngineCommand
    make_send_gain_db(std::uint32_t track_id, std::uint8_t send_index, float gain_db) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SetSendGainDb;
        cmd.track_id = track_id;
        cmd.u8_a = send_index;
        cmd.float_a = gain_db;
        return cmd;
    }

    static constexpr EngineCommand
    make_send_enabled(std::uint32_t track_id, std::uint8_t send_index, bool enabled) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SetSendEnabled;
        cmd.track_id = track_id;
        cmd.u8_a = send_index;
        cmd.u8_b = enabled ? 1U : 0U;
        return cmd;
    }

    static constexpr EngineCommand
    make_send_pre_fader(std::uint32_t track_id, std::uint8_t send_index, bool pre_fader) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SetSendPreFader;
        cmd.track_id = track_id;
        cmd.u8_a = send_index;
        cmd.u8_b = pre_fader ? 1U : 0U;
        return cmd;
    }

    static constexpr EngineCommand make_device_param(std::uint32_t track_id, std::int8_t slot_index,
                                                     std::uint32_t param_id,
                                                     float normalized_value) noexcept {
        EngineCommand cmd;
        cmd.type = EngineCommandType::SetDeviceParam;
        cmd.track_id = track_id;
        cmd.i8_a = slot_index;
        cmd.param_id = param_id;
        cmd.float_a = normalized_value;
        return cmd;
    }
};

static_assert(std::is_trivially_copyable_v<EngineCommand>);
static_assert(sizeof(EngineCommand) <= 32, "EngineCommand must stay compact and cache-friendly");

} // namespace baccan::audio
