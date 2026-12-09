#include "audio/audio_graph.hpp"

#include "audio/device_presets.hpp"

#include "audio/tune_render.hpp"
#include "core/audio_stretch.hpp"
#include "core/base64.hpp"
#include "core/job_registry.hpp"
#include "plugins/clap_host.hpp"
#include "plugins/plugin_scanner.hpp"
#include "plugins/vst3_host.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace baccan::audio {

namespace {

TrackKind to_audio_kind(core::TrackCategory cat) noexcept {
    switch (cat) {
    case core::TrackCategory::Instrument:
        return TrackKind::Instrument;
    case core::TrackCategory::Audio:
        return TrackKind::Audio;
    case core::TrackCategory::Aux:
        return TrackKind::Aux;
    case core::TrackCategory::Group:
        return TrackKind::Group;
    }
    return TrackKind::Instrument;
}

std::unique_ptr<AudioDevice> create_device_from_model(
    const core::DeviceInstanceModel& model,
    bool                             is_on_aux) {
    if (model.plugin_id.empty()) {
        return nullptr;
    }
    if (auto dev = plugins::PluginScanner::global().create_device(model.plugin_id, is_on_aux)) {
        return dev;
    }
    return create_builtin_device(model.plugin_id, is_on_aux);
}

/// RT (D-022): one frame of a followed clip at source second `source_s`: out of `rendering`, or
/// (null) out of the source itself with its pitch edit. Silence outside the audio.
void read_followed_rt(const ScheduledAudioClip& clip, const StretchedAudio* rendering, double source_s,
                      std::uint32_t offset, std::size_t& warp_hint, std::array<std::size_t, 4>& cursor, float& left,
                      float& right) noexcept {
    left = 0.0F;
    right = 0.0F;
    const core::AudioClipBuffer& audio = rendering != nullptr ? *rendering->buffer : *clip.buffer;
    const double second = rendering != nullptr ? rendering->warp.output_at_source(source_s, warp_hint) : source_s;
    const double pos = second * static_cast<double>(audio.sample_rate);
    const std::size_t total = audio.frame_count();
    if (!(pos > -1e-3) || total == 0) { // (the first frame may land a rounding error before 0)
        return;
    }
    const auto idx0 = static_cast<std::size_t>(std::max(0.0, pos));
    if (idx0 >= total) {
        return;
    }
    const std::size_t idx1 = std::min(idx0 + 1, total - 1);
    const auto frac = static_cast<float>(std::max(0.0, pos) - static_cast<double>(idx0));
    float l1 = 0.0F;
    float r1 = 0.0F;
    if (rendering == nullptr && clip.tune != nullptr) {
        clip.tune->read_rt(idx0, offset, cursor[0], cursor[1], left, right);
        clip.tune->read_rt(idx1, offset, cursor[2], cursor[3], l1, r1);
    } else {
        left = audio.samples_l[idx0];
        right = audio.samples_r[idx0];
        l1 = audio.samples_l[idx1];
        r1 = audio.samples_r[idx1];
    }
    left += frac * (l1 - left);
    right += frac * (r1 - right);
}

/// RT (D-022): mixes the frames of this segment that a clip following the tempo covers.
void mix_followed_clip_rt(const ScheduledAudioClip& clip, ChannelStrip& strip, const core::TempoMap& map, double sec0,
                          double sample_rate, std::uint32_t frame_offset, std::uint32_t frames) noexcept {
    const double clip_end = clip.start_beat + clip.length_beats;
    const double t0 = map.seconds_at(clip.start_beat);
    const double t1 = map.seconds_at(clip_end);
    const bool has_fades = clip.fade_in_beats > 0.0 || clip.fade_out_beats > 0.0;
    std::size_t source_hint = 0;
    std::size_t fade_hint = 0;
    std::array<std::size_t, 2> warp_hint{}; // of the current and the previous rendering
    std::array<std::size_t, 4> cursor{};
    for (std::uint32_t f = 0; f < frames; ++f) {
        const double t = sec0 + static_cast<double>(f) / sample_rate;
        if (t < t0 || t >= t1) {
            continue;
        }
        const double source_s = clip.follow->source_at_timeline(t, source_hint);
        const StretchSlot* const slot = clip.stretch.get();
        float l = 0.0F;
        float r = 0.0F;
        read_followed_rt(clip, slot != nullptr ? slot->current_rt() : nullptr, source_s, frame_offset + f,
                         warp_hint[0], cursor, l, r);
        if (const float w = slot != nullptr ? slot->weight_rt(frame_offset + f) : 1.0F; w < 1.0F) {
            float old_l = 0.0F;
            float old_r = 0.0F;
            read_followed_rt(clip, slot->previous_rt(), source_s, frame_offset + f, warp_hint[1], cursor, old_l,
                             old_r);
            l = old_l + w * (l - old_l);
            r = old_r + w * (r - old_r);
        }
        float env = clip.gain; // clip gain and linear fades, as for every audio clip (M22)
        if (has_fades) {
            const double b = map.beat_at_seconds(t, fade_hint);
            if (clip.fade_in_beats > 0.0 && b < clip.start_beat + clip.fade_in_beats) {
                env *= static_cast<float>((b - clip.start_beat) / clip.fade_in_beats);
            }
            if (clip.fade_out_beats > 0.0 && b > clip_end - clip.fade_out_beats) {
                env *= static_cast<float>((clip_end - b) / clip.fade_out_beats);
            }
        }
        strip.add_input_sample(frame_offset + f, l * env, r * env);
    }
}

void capture_single_device_state(
    const AudioDevice*         dev,
    core::DeviceInstanceModel& model) {
    if (dev == nullptr) {
        return;
    }
    if (dev->has_state_stream()) {
        // Runs on the UI thread when saving, never on the RT thread. A state that cannot be saved
        // leaves the one the project already has.
        if (const auto state = save_device_state(*dev); !state.empty()) {
            model.state_b64 = core::base64_encode(state.data(), state.size());
        }
    }
}

} // namespace

AudioGraph::AudioGraph()
    : master_(std::make_unique<ChannelStrip>(ChannelStrip::kMasterTrackId, TrackKind::Master,
                                             "Master", 0xD49B3DFF)) {
    master_->prepare(sample_rate_, max_frames_);
    active_plan_ = compile_plan();
}

AudioGraph::~AudioGraph() {
    for (std::thread& t : loader_threads_) {
        if (t.joinable()) {
            t.join();
        }
    }
    load_done_.clear(); // devices that finished loading after the graph stopped
    const GraphPlan* pending = pending_plan_.exchange(nullptr, std::memory_order_acq_rel);
    delete pending;
    delete active_plan_;
    delete plan_waiting_for_retirement_;
    active_plan_ = nullptr;
    for (const GarbageItem& item : pending_retire_) {
        if (item.ptr != nullptr && item.destroy != nullptr) {
            item.destroy(item.ptr);
        }
    }
    pending_retire_.clear();
}

void AudioGraph::prepare(double sample_rate, std::uint32_t max_frames) {
    sample_rate_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
    max_frames_ = std::max(max_frames, ChannelStrip::kDefaultMaxFrames);
    master_->prepare(sample_rate_, max_frames_);
    for (auto& strip : strips_) {
        strip->prepare(sample_rate_, max_frames_);
    }
    publish_plan();
}

void AudioGraph::sync_from_project(const core::ProjectModel& project) {
    // 1. Remove strips that are no longer in `project.tracks` (or changed TrackKind).
    for (auto it = strips_.begin(); it != strips_.end();) {
        const std::uint32_t tid = (*it)->track_id();
        const core::TrackModel* tm = project.find_track(tid);
        if (tm == nullptr || to_audio_kind(tm->kind) != (*it)->kind()) {
            retire_strip(std::move(*it));
            it = strips_.erase(it);
        } else {
            ++it;
        }
    }


    // 2. Create or update strips in exact project order.
    std::vector<std::unique_ptr<ChannelStrip>> ordered_strips;
    ordered_strips.reserve(project.tracks.size());
    std::uint32_t max_id = 0;

    for (const core::TrackModel& tm : project.tracks) {
        max_id = std::max(max_id, tm.track_id);
        std::unique_ptr<ChannelStrip> strip_owner;
        for (auto& existing : strips_) {
            if (existing != nullptr && existing->track_id() == tm.track_id) {
                strip_owner = std::move(existing);
                break;
            }
        }
        if (strip_owner == nullptr) {
            strip_owner = std::make_unique<ChannelStrip>(tm.track_id, to_audio_kind(tm.kind),
                                                         tm.name, tm.color_rgba);
            strip_owner->prepare(sample_rate_, max_frames_);
        }

        ChannelStrip& s = *strip_owner;
        s.set_name(tm.name);
        s.set_color_rgba(tm.color_rgba);
        s.set_gain_db(tm.strip.gain_db);
        s.set_pan(tm.strip.pan);
        s.set_mute(tm.strip.mute);
        s.set_solo(tm.strip.solo);
        s.set_frozen(tm.frozen);

        // Sync Instrument slot
        if (s.kind() == TrackKind::Instrument) {
            if (const auto& inst_opt = tm.instrument;
                inst_opt.has_value() && !inst_opt->plugin_id.empty()) {
                sync_slot(s, -1, *inst_opt, false);
            } else {
                clear_slot(s, -1);
            }
        }

        // Sync FX Insert slots
        const bool is_aux = (s.kind() == TrackKind::Aux);
        for (std::size_t idx = 0; idx < ChannelStrip::kMaxInserts; ++idx) {
            const auto& ins_opt = tm.inserts[idx];
            if (ins_opt.has_value() && !ins_opt->plugin_id.empty()) {
                sync_slot(s, static_cast<int>(idx), *ins_opt, is_aux);
            } else {
                clear_slot(s, static_cast<int>(idx));
            }
        }

        // Sync Sends
        for (std::size_t idx = 0; idx < ChannelStrip::kMaxSends; ++idx) {
            SendSlot& slot = s.send(idx);
            if (idx < tm.sends.size() && s.kind() != TrackKind::Aux) {
                const core::SendModel& sm = tm.sends[idx];
                slot.target_aux_id = sm.aux_track_id;
                slot.gain_db.store(
                    std::clamp(sm.gain_db, ChannelStrip::kMinGainDb, ChannelStrip::kMaxGainDb),
                    std::memory_order_release);
                slot.pre_fader.store(sm.pre_fader, std::memory_order_release);
                slot.enabled.store(sm.aux_track_id != 0 && sm.enabled, std::memory_order_release);
            } else {
                slot.target_aux_id = 0;
                slot.enabled.store(false, std::memory_order_release);
            }
        }

        ordered_strips.push_back(std::move(strip_owner));
    }
    strips_ = std::move(ordered_strips);
    next_track_id_ = std::max(next_track_id_, max_id + 1);

    // M24: sidechain keys. `strips_` is complete now, so every key strip can be resolved.
    const auto wire_sidechain = [this](ChannelStrip& strip,
                                       const std::array<std::optional<core::DeviceInstanceModel>,
                                                        core::TrackModel::kMaxInserts>& inserts) {
        for (std::size_t slot = 0; slot < ChannelStrip::kMaxInserts; ++slot) {
            const ChannelStrip* key = nullptr;
            if (inserts[slot].has_value() && inserts[slot]->sidechain_track_id != 0) {
                const ChannelStrip* cand = find_strip(inserts[slot]->sidechain_track_id);
                if (cand != nullptr && cand != &strip &&
                    (cand->kind() == TrackKind::Instrument || cand->kind() == TrackKind::Audio)) {
                    key = cand;
                }
            }
            strip.set_sidechain(slot, key);
            const bool bypassed = inserts[slot].has_value() && inserts[slot]->bypassed;
            strip.set_insert_bypassed(slot, bypassed);
            if (AudioDevice* dev = strip.insert(slot); dev != nullptr) {
                dev->set_bypassed(bypassed);
            }
        }
    };
    for (const core::TrackModel& tm : project.tracks) {
        if (ChannelStrip* s = find_strip(tm.track_id); s != nullptr) {
            wire_sidechain(*s, tm.inserts);
        }
    }
    wire_sidechain(*master_, project.master.inserts);

    // M24: output routing (Source / Group strip -> Group strip, default Master)
    outputs_.clear();
    for (const core::TrackModel& tm : project.tracks) {
        if (tm.output_track_id != 0 && tm.can_route_output()) {
            outputs_[tm.track_id] = tm.output_track_id;
        }
    }

    // 3. Sync Master strip
    master_->set_gain_db(project.master.strip.gain_db);
    master_->set_pan(project.master.strip.pan);
    master_->set_mute(project.master.strip.mute);
    for (std::size_t idx = 0; idx < ChannelStrip::kMaxInserts; ++idx) {
        const auto& ins_opt = project.master.inserts[idx];
        if (ins_opt.has_value() && !ins_opt->plugin_id.empty()) {
            sync_slot(*master_, static_cast<int>(idx), *ins_opt, false);
        } else {
            clear_slot(*master_, static_cast<int>(idx));
        }
    }

    // M25: tempo / signature map for the plan (D-017)
    staged_tempo_ = project.transport.tempo_map();

    // 4. Compile per-track timeline schedules (MIDI note events & RAM audio clips)
    staged_monitors_.clear();
    for (const core::TrackModel& tm : project.tracks) {
        if (tm.kind == core::TrackCategory::Audio && tm.input.monitor && !tm.frozen) {
            if (ChannelStrip* strip = find_strip(tm.track_id); strip != nullptr) {
                staged_monitors_.push_back(
                    {strip, static_cast<std::uint8_t>(std::clamp(tm.input.first_channel, 0, 7)),
                     tm.input.stereo});
            }
        }
    }

    // A clip muted while it plays takes its note-offs with it: release that track's notes.
    std::set<std::pair<std::uint32_t, std::uint32_t>> muted;
    for (const core::TrackModel& tm : project.tracks) {
        for (const core::ClipModel& clip : tm.clips) {
            if (clip.muted) {
                muted.emplace(tm.track_id, clip.clip_id);
                if (!muted_clips_.contains({tm.track_id, clip.clip_id})) {
                    staged_releases_.push_back(
                        {tm.track_id, clip.start_beat, clip.start_beat + clip.length_beats});
                }
            }
        }
    }
    muted_clips_ = std::move(muted);

    staged_schedules_.clear();
    std::vector<TuneRenderService::Key> tuned_clips;
    std::vector<TempoStretchService::Key> stretched_clips;
    for (const core::TrackModel& tm : project.tracks) {
        // M24: a frozen track plays its rendered audio instead of its own clips
        const std::vector<core::ClipModel>& source_clips = tm.frozen ? tm.frozen_clips : tm.clips;
        if (!tm.is_source() || source_clips.empty()) {
            continue;
        }
        ChannelStrip* strip = find_strip(tm.track_id);
        if (strip == nullptr) {
            continue;
        }
        TrackSchedule sched;
        sched.track_id = tm.track_id;
        sched.strip = strip;

        for (const core::ClipModel& clip : source_clips) {
            if (clip.muted || clip.length_beats <= 0.0) {
                continue;
            }
            const double clip_start = std::max(0.0, clip.start_beat);
            const double clip_end = clip_start + clip.length_beats;

            if (clip.kind == core::ClipKind::Midi && tm.kind == core::TrackCategory::Instrument &&
                !tm.frozen) {
                for (const core::MidiNote& n : clip.notes) {
                    if (n.length_beats <= 0.0 || n.start_beat >= clip.length_beats) {
                        continue;
                    }
                    const double on_beat = clip_start + std::max(0.0, n.start_beat);
                    const double off_beat = std::min(clip_end, on_beat + n.length_beats);
                    if (off_beat <= on_beat) {
                        continue;
                    }
                    const float vel =
                        std::clamp(static_cast<float>(n.velocity) / 127.0F, 0.01F, 1.0F);
                    sched.midi_events.push_back(
                        ScheduledMidiEvent{on_beat, NoteEventType::NoteOn, n.pitch, vel});
                    if (n.has_glide()) {
                        // The glide is a staircase of tuning events (at least 1/32 beat apart, and
                        // fine enough to move at most ~0.2 semitone per step, never denser than 1/64
                        // beat); the instrument smooths the steps. The last one lands just before
                        // the NoteOff.
                        const double len = off_beat - on_beat;
                        const double span = std::fabs(static_cast<double>(n.bend_end - n.bend_start));
                        const int wanted = static_cast<int>(std::ceil(std::max(len * 32.0, span / 0.2)));
                        const int steps = std::clamp(wanted, 1, std::max(1, static_cast<int>(len * 64.0)));
                        const auto emit = [&](double beat, double t) {
                            sched.midi_events.push_back(ScheduledMidiEvent{
                                beat, NoteEventType::NoteTuning, n.pitch, n.bend_at(t)});
                        };
                        emit(on_beat, 0.0);
                        for (int i = 1; i < steps; ++i) {
                            const double t = static_cast<double>(i) / steps;
                            emit(on_beat + len * t, t);
                        }
                        emit(off_beat - std::min(1e-4, len * 0.01), 1.0);
                    }
                    sched.midi_events.push_back(
                        ScheduledMidiEvent{off_beat, NoteEventType::NoteOff, n.pitch, 0.0F});
                }
                // M25 controller lanes: events where the curve changes (7-bit CC / 14-bit bend
                // resolution), at most every 1/64 beat; the last value is held.
                for (const core::ControllerLane& lane : clip.controllers) {
                    if (lane.points.empty()) {
                        continue;
                    }
                    const bool bend = lane.kind == core::ControllerKind::PitchBend;
                    const bool pressure = lane.kind == core::ControllerKind::ChannelPressure;
                    const NoteEventType lane_event = bend ? NoteEventType::PitchBend
                                                     : pressure ? NoteEventType::ChannelPressure
                                                                : NoteEventType::ControlChange;
                    const std::uint8_t lane_key = (bend || pressure) ? std::uint8_t{0} : lane.number;
                    const double steps_per_unit = bend ? 16383.0 : 127.0;
                    long last_q = -1;
                    const auto emit = [&](double rel_beat, float value) {
                        if (rel_beat < 0.0 || rel_beat >= clip.length_beats) {
                            return;
                        }
                        const long q = std::lround(static_cast<double>(value) * steps_per_unit);
                        if (q == last_q) {
                            return;
                        }
                        last_q = q;
                        const float v = static_cast<float>(static_cast<double>(q) / steps_per_unit);
                        sched.midi_events.push_back(ScheduledMidiEvent{
                            clip_start + rel_beat, lane_event, lane_key, bend ? v * 2.0F - 1.0F : v});
                    };
                    emit(lane.points.front().beat, lane.points.front().value);
                    for (std::size_t i = 0; i + 1 < lane.points.size(); ++i) {
                        const auto& a = lane.points[i];
                        const auto& b = lane.points[i + 1];
                        const double span = b.beat - a.beat;
                        const double change = std::fabs(static_cast<double>(b.value - a.value)) * steps_per_unit;
                        const int steps = std::clamp(static_cast<int>(std::ceil(std::min(change, span * 64.0))), 1,
                                                     std::max(1, static_cast<int>(span * 64.0)));
                        for (int s = 1; s <= steps; ++s) {
                            const double t = static_cast<double>(s) / steps;
                            emit(a.beat + span * t, a.value + static_cast<float>(t) * (b.value - a.value));
                        }
                    }
                    // what to restore when playback stops or jumps
                    std::optional<float> reset;
                    if (bend || pressure) {
                        reset = 0.0F; // PitchBend value is in [-1, 1]; pressure releases to 0
                    } else if (lane.number == 1 || lane.number == 64 || lane.number == 66 || lane.number == 67 ||
                               lane.number == 65) {
                        reset = 0.0F;
                    } else if (lane.number == 11) {
                        reset = 1.0F;
                    }
                    if (reset.has_value()) {
                        const bool known = std::ranges::any_of(sched.controller_resets, [&](const ScheduledMidiEvent& r) {
                            return r.type == lane_event && r.key == lane_key;
                        });
                        if (!known) {
                            sched.controller_resets.push_back(ScheduledMidiEvent{0.0, lane_event, lane_key, *reset});
                        }
                    }
                }
            } else if (clip.kind == core::ClipKind::Audio &&
                       (tm.kind == core::TrackCategory::Audio || tm.frozen) &&
                       clip.audio_buffer != nullptr) {
                // Baccan Tune: live, the clip plays through a slot the render worker feeds; without
                // a worker (offline renders) the edit is rendered here, before anything plays.
                std::shared_ptr<const core::AudioClipBuffer> buffer = clip.audio_buffer;
                std::shared_ptr<TuneSlot> slot;
                // D-022: a clip that follows the tempo reads its source along the tempo map and, to
                // keep its pitch, plays a stretched rendering of it.
                std::shared_ptr<const core::ClipTimeline> follow;
                std::shared_ptr<StretchSlot> stretch;
                bool stretched_offline = false; // the rendering holds the pitch edit too
                if (core::clip_follows_tempo(clip)) {
                    const core::TempoMap tempo = project.transport.tempo_map();
                    follow = std::make_shared<const core::ClipTimeline>(clip, tempo);
                    if (stretch_ != nullptr) {
                        stretch = stretch_->bind(tm.track_id, clip, tempo, playhead_hint_);
                        if (stretch != nullptr) {
                            stretched_clips.emplace_back(tm.track_id, clip.clip_id);
                        }
                    } else if (clip_needs_stretch(clip, tempo)) {
                        if (auto rendered = render_stretched_audio(clip, tempo)) {
                            stretch = std::make_shared<StretchSlot>(clip.audio_buffer);
                            stretch->preset(std::move(rendered));
                            stretched_offline = true;
                        } else {
                            std::fprintf(stderr, "baccan: could not stretch clip '%s' to the tempo\n",
                                         clip.name.c_str());
                        }
                    }
                }
                if (tune_ != nullptr) {
                    slot = tune_->bind(tm.track_id, clip, project.transport.tempo_map(), playhead_hint_);
                    if (slot != nullptr) {
                        tuned_clips.emplace_back(tm.track_id, clip.clip_id);
                    }
                } else if (!stretched_offline && clip_needs_tune_render(clip)) {
                    if (auto rendered = render_tuned_audio(clip, project.transport.tempo_map())) {
                        buffer = std::move(rendered);
                    } else {
                        std::fprintf(stderr, "baccan: could not render the pitch edit of clip '%s'\n",
                                     clip.name.c_str());
                    }
                }
                sched.audio_clips.push_back(
                    ScheduledAudioClip{clip_start, clip.length_beats, std::move(buffer),
                                       std::max(0.0, core::clip_read_params(clip).offset_beats_in_buffer),
                                       core::clip_read_params(clip).read_rate,
                                       std::pow(10.0F, clip.gain_db / 20.0F), clip.fade_in_beats,
                                       clip.fade_out_beats, std::move(slot), std::move(follow),
                                       std::move(stretch)});
            }
        }

        std::ranges::sort(sched.midi_events,
                          [](const ScheduledMidiEvent& a, const ScheduledMidiEvent& b) {
                              if (std::fabs(a.beat - b.beat) > 1e-7) {
                                  return a.beat < b.beat;
                              }
                              // Same timestamp: NoteOff, then NoteOn (so a retriggered note is not
                              // cut off), then tuning (which belongs to the note just started).
                              const auto rank = [](NoteEventType t) {
                                  switch (t) {
                                  case NoteEventType::NoteOff: return 0;
                                  case NoteEventType::NoteOn: return 1;
                                  case NoteEventType::NoteTuning: return 2;
                                  default: return 3;
                                  }
                              };
                              return rank(a.type) < rank(b.type);
                          });

        if (!sched.midi_events.empty() || !sched.audio_clips.empty()) {
            staged_schedules_.push_back(std::move(sched));
        }
    }

    // 5. Compile per-track automation lanes (Sources and Aux tracks)
    staged_automation_lanes_.clear();
    for (const core::TrackModel& tm : project.tracks) {
        if (tm.automation_lanes.empty()) {
            continue;
        }
        ChannelStrip* strip = find_strip(tm.track_id);
        if (strip == nullptr) {
            continue;
        }
        for (const core::AutomationLane& lane : tm.automation_lanes) {
            if (!lane.enabled || lane.points.empty()) {
                continue;
            }
            ScheduledAutomationLane sl;
            sl.lane_id = lane.lane_id;
            sl.strip = strip;
            sl.target_kind = lane.target_kind;
            sl.slot_index = lane.slot_index;
            sl.param_id = lane.param_id;
            sl.points.reserve(lane.points.size());
            for (const core::AutomationPoint& pt : lane.points) {
                sl.points.push_back(ScheduledAutomationPoint{pt.beat, pt.value});
            }
            std::ranges::sort(sl.points,
                              [](const ScheduledAutomationPoint& a,
                                 const ScheduledAutomationPoint& b) { return a.beat < b.beat; });
            staged_automation_lanes_.push_back(std::move(sl));
        }
    }

    if (tune_ != nullptr) {
        tune_->retain(tuned_clips);
    }
    if (stretch_ != nullptr) {
        stretch_->retain(stretched_clips);
    }
    publish_plan();
}

std::vector<std::pair<int, std::string>> AudioGraph::capture_track_plugin_states(
    std::uint32_t track_id) const {
    std::vector<std::pair<int, std::string>> out;
    const ChannelStrip* s = find_strip(track_id);
    if (s == nullptr) {
        return out;
    }
    const auto grab = [&out](int slot, const AudioDevice* dev) {
        core::DeviceInstanceModel scratch;
        capture_single_device_state(dev, scratch);
        if (!scratch.state_b64.empty()) {
            out.emplace_back(slot, std::move(scratch.state_b64));
        }
    };
    grab(-1, s->instrument());
    for (std::size_t idx = 0; idx < ChannelStrip::kMaxInserts; ++idx) {
        grab(static_cast<int>(idx), s->insert(idx));
    }
    return out;
}

void AudioGraph::capture_plugin_states(core::ProjectModel& project) const {
    for (core::TrackModel& tm : project.tracks) {
        const ChannelStrip* s = find_strip(tm.track_id);
        if (s == nullptr) {
            continue;
        }
        if (auto& inst_opt = tm.instrument; inst_opt.has_value() && s->instrument() != nullptr) {
            capture_single_device_state(s->instrument(), *inst_opt);
        }
        for (std::size_t idx = 0; idx < ChannelStrip::kMaxInserts && idx < tm.inserts.size(); ++idx) {
            if (auto& ins_opt = tm.inserts[idx]; ins_opt.has_value() && s->insert(idx) != nullptr) {
                capture_single_device_state(s->insert(idx), *ins_opt);
            }
        }
    }
    if (master_ != nullptr) {
        for (std::size_t idx = 0;
             idx < ChannelStrip::kMaxInserts && idx < project.master.inserts.size();
             ++idx) {
            if (auto& ins_opt = project.master.inserts[idx];
                ins_opt.has_value() && master_->insert(idx) != nullptr) {
                capture_single_device_state(master_->insert(idx), *ins_opt);
            }
        }
    }
}

std::uint32_t AudioGraph::add_track(TrackKind kind, std::string_view name,
                                    std::uint32_t color_rgba) {
    if (kind == TrackKind::Master) {
        return 0;
    }
    const std::uint32_t id = next_track_id_++;
    auto strip = std::make_unique<ChannelStrip>(id, kind, name, color_rgba);
    strip->prepare(sample_rate_, max_frames_);
    strips_.push_back(std::move(strip));
    publish_plan();
    return id;
}

bool AudioGraph::remove_track(std::uint32_t track_id) {
    if (track_id == ChannelStrip::kMasterTrackId) {
        return false;
    }
    const auto it =
        std::ranges::find_if(strips_, [track_id](const std::unique_ptr<ChannelStrip>& s) {
            return s->track_id() == track_id;
        });
    if (it == strips_.end()) {
        return false;
    }

    for (auto& s : strips_) {
        for (std::size_t i = 0; i < ChannelStrip::kMaxSends; ++i) {
            if (s->send(i).target_aux_id == track_id) {
                s->send(i).target_aux_id = 0;
                s->send(i).enabled.store(false, std::memory_order_release);
            }
        }
    }

    std::erase_if(staged_schedules_,
                  [track_id](const TrackSchedule& sc) { return sc.track_id == track_id; });
    std::erase_if(staged_monitors_, [track_id](const MonitorRoute& m) {
        return m.strip != nullptr && m.strip->track_id() == track_id;
    });

    retire_strip(std::move(*it));
    strips_.erase(it);

    publish_plan();
    return true;
}

ChannelStrip* AudioGraph::find_strip(std::uint32_t track_id) const noexcept {
    if (track_id == ChannelStrip::kMasterTrackId) {
        return master_.get();
    }
    for (const auto& s : strips_) {
        if (s->track_id() == track_id) {
            return s.get();
        }
    }
    return nullptr;
}

bool AudioGraph::configure_send(std::uint32_t source_track_id, std::size_t send_index,
                                std::uint32_t target_aux_id, float gain_db, bool pre_fader,
                                bool enabled) {
    if (send_index >= ChannelStrip::kMaxSends) {
        return false;
    }
    ChannelStrip* src = find_strip(source_track_id);
    if (src == nullptr) {
        return false;
    }
    if (src->kind() != TrackKind::Instrument && src->kind() != TrackKind::Audio &&
        src->kind() != TrackKind::Group) {
        return false;
    }

    if (target_aux_id != 0) {
        if (target_aux_id == source_track_id) {
            return false;
        }
        const ChannelStrip* dst = find_strip(target_aux_id);
        if (dst == nullptr || dst->kind() != TrackKind::Aux) {
            return false;
        }

        std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
        for (const auto& s : strips_) {
            for (std::size_t i = 0; i < ChannelStrip::kMaxSends; ++i) {
                const std::uint32_t tgt = (s->track_id() == source_track_id && i == send_index)
                                              ? target_aux_id
                                              : s->send(i).target_aux_id;
                if (tgt != 0) {
                    edges.emplace_back(s->track_id(), tgt);
                }
            }
        }
        if (has_routing_cycle(edges)) {
            return false;
        }
    }

    SendSlot& slot = src->send(send_index);
    slot.target_aux_id = target_aux_id;
    slot.gain_db.store(std::clamp(gain_db, ChannelStrip::kMinGainDb, ChannelStrip::kMaxGainDb),
                       std::memory_order_release);
    slot.pre_fader.store(pre_fader, std::memory_order_release);
    slot.enabled.store(target_aux_id != 0 && enabled, std::memory_order_release);

    publish_plan();
    return true;
}

bool AudioGraph::set_track_instrument(std::uint32_t track_id, std::unique_ptr<AudioDevice> device) {
    ChannelStrip* strip = find_strip(track_id);
    if (strip == nullptr || strip->kind() != TrackKind::Instrument) {
        return false;
    }
    retire_device(strip->set_instrument(std::move(device)));
    publish_plan();
    return true;
}

bool AudioGraph::set_track_insert(std::uint32_t track_id, std::size_t slot_index,
                                  std::unique_ptr<AudioDevice> device) {
    ChannelStrip* strip = find_strip(track_id);
    if (strip == nullptr || slot_index >= ChannelStrip::kMaxInserts) {
        return false;
    }
    retire_device(strip->set_insert(slot_index, std::move(device)));
    publish_plan();
    return true;
}

bool AudioGraph::has_routing_cycle(
    const std::vector<std::pair<std::uint32_t, std::uint32_t>>& edges) {
    if (edges.empty()) {
        return false;
    }
    std::vector<std::uint32_t> nodes;
    nodes.reserve(edges.size() * 2);
    for (const auto& [u, v] : edges) {
        if (u == v) {
            return true;
        }
        nodes.push_back(u);
        nodes.push_back(v);
    }
    std::ranges::sort(nodes);
    const auto dup = std::ranges::unique(nodes);
    nodes.erase(dup.begin(), dup.end());

    const auto index_of = [&](std::uint32_t id) noexcept -> std::size_t {
        const auto it = std::ranges::lower_bound(nodes, id);
        return static_cast<std::size_t>(it - nodes.begin());
    };

    std::vector<std::size_t> in_degree(nodes.size(), 0);
    for (const auto& [src, dst] : edges) {
        (void)src;
        ++in_degree[index_of(dst)];
    }

    std::vector<std::size_t> queue;
    queue.reserve(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (in_degree[i] == 0) {
            queue.push_back(i);
        }
    }

    std::size_t head = 0;
    while (head < queue.size()) {
        const std::uint32_t u_id = nodes[queue[head++]];
        for (const auto& [src, dst] : edges) {
            if (src == u_id) {
                const std::size_t v_idx = index_of(dst);
                if (--in_degree[v_idx] == 0) {
                    queue.push_back(v_idx);
                }
            }
        }
    }
    return queue.size() != nodes.size();
}

GraphPlan* AudioGraph::compile_plan() {
    auto* plan = new GraphPlan();
    plan->master = master_.get();
    plan->all_strips.push_back(master_.get());

    for (const auto& s : strips_) {
        plan->all_strips.push_back(s.get());
        if (s->kind() == TrackKind::Instrument || s->kind() == TrackKind::Audio) {
            plan->sources.push_back(s.get());
        } else if (s->kind() == TrackKind::Group) {
            plan->groups.push_back(s.get());
        } else if (s->kind() == TrackKind::Aux) {
            plan->auxes.push_back(s.get());
        }
    }

    // ---- M24: sidechain waves ------------------------------------------------------------------
    // level(s) = 0 without a Source key, else 1 + the highest level among its keys. A loop (the
    // model rejects them) ends after |sources| passes and leaves the strips in list order.
    {
        std::map<const ChannelStrip*, std::size_t> level;
        for (const ChannelStrip* s : plan->sources) {
            level[s] = 0;
        }
        for (std::size_t pass = 0; pass < plan->sources.size(); ++pass) {
            bool changed = false;
            for (const ChannelStrip* s : plan->sources) {
                for (std::size_t slot = 0; slot < ChannelStrip::kMaxInserts; ++slot) {
                    const ChannelStrip* key = s->sidechain_source(slot);
                    if (key != nullptr && level.contains(key) && level[s] < level[key] + 1) {
                        level[s] = level[key] + 1;
                        changed = true;
                    }
                }
            }
            if (!changed) {
                break;
            }
        }
        std::ranges::stable_sort(plan->sources, [&](const ChannelStrip* a, const ChannelStrip* b) {
            return level[a] < level[b];
        });
        for (std::size_t i = 0; i < plan->sources.size(); ++i) {
            if (i + 1 == plan->sources.size() || level[plan->sources[i]] != level[plan->sources[i + 1]]) {
                plan->source_wave_ends.push_back(i + 1);
            }
        }
    }

    // ---- M24: output routing -------------------------------------------------------------------
    // Resolve every strip's output; anything that is not an existing Group, or that would close a
    // loop, falls back to the Master (the model is validated, this only guards stale state).
    const auto is_group = [&](std::uint32_t id) {
        return std::ranges::any_of(plan->groups,
                                   [id](const ChannelStrip* g) { return g->track_id() == id; });
    };
    const auto output_of = [&](std::uint32_t id) -> std::uint32_t {
        const auto it = outputs_.find(id);
        return it != outputs_.end() && is_group(it->second) ? it->second : 0U;
    };
    const auto loops = [&](std::uint32_t id) {
        std::uint32_t cur = output_of(id);
        for (std::size_t guard = 0; cur != 0 && guard <= strips_.size(); ++guard) {
            if (cur == id) {
                return true;
            }
            cur = output_of(cur);
        }
        return cur != 0;
    };
    const auto effective_output = [&](std::uint32_t id) -> std::uint32_t {
        return loops(id) ? 0U : output_of(id);
    };
    // Height of a Group = longest chain of Groups feeding it; process low heights first.
    std::map<std::uint32_t, std::size_t> height;
    for (const ChannelStrip* g : plan->groups) {
        height[g->track_id()] = 0;
    }
    for (std::size_t pass = 0; pass < plan->groups.size(); ++pass) {
        for (const ChannelStrip* g : plan->groups) {
            const std::uint32_t out = effective_output(g->track_id());
            if (out != 0) {
                height[out] = std::max(height[out], height[g->track_id()] + 1);
            }
        }
    }
    std::ranges::stable_sort(plan->groups, [&](const ChannelStrip* a, const ChannelStrip* b) {
        return height[a->track_id()] < height[b->track_id()];
    });

    for (ChannelStrip* s : plan->sources) {
        plan->routed.push_back({s, -1});
    }
    for (ChannelStrip* g : plan->groups) {
        plan->routed.push_back({g, -1});
    }
    for (RoutedStrip& r : plan->routed) {
        const std::uint32_t out = effective_output(r.strip->track_id());
        if (out == 0) {
            continue;
        }
        for (std::size_t i = 0; i < plan->routed.size(); ++i) {
            if (plan->routed[i].strip->track_id() == out) {
                r.parent = static_cast<int>(i);
                break;
            }
        }
    }
    plan->audible_scratch.assign(plan->routed.size(), 0U);
    plan->solo_below_scratch.assign(plan->routed.size(), 0U);

    const auto resolve_sends = [&](const std::vector<ChannelStrip*>& senders,
                                   std::vector<ResolvedSend>& out, std::size_t base) {
        std::size_t sender_index = 0;
        for (ChannelStrip* src : senders) {
            const std::size_t routed_index = base + sender_index++;
            for (std::size_t i = 0; i < ChannelStrip::kMaxSends; ++i) {
                const std::uint32_t target_id = src->send(i).target_aux_id;
                if (target_id == 0) {
                    continue;
                }
                for (ChannelStrip* aux : plan->auxes) {
                    if (aux->track_id() == target_id) {
                        out.push_back(ResolvedSend{src, aux, i, routed_index});
                        break;
                    }
                }
            }
        }
    };
    resolve_sends(plan->sources, plan->sends, 0);
    resolve_sends(plan->groups, plan->group_sends, plan->sources.size());

    // ---- M24: plugin delay compensation --------------------------------------------------------
    // out(N) = in(N) + own(N); in(N) = the largest out() among N's inputs (Sources have none).
    // Every shorter input gets a delay of in(N) - out(P) so parallel paths arrive aligned.
    {
        std::map<const ChannelStrip*, std::uint32_t> out_lat;
        std::map<const ChannelStrip*, std::uint32_t> in_lat;
        compiled_latencies_.clear();
        const auto own = [this](const ChannelStrip* s) {
            const std::uint32_t l = s->own_latency_samples();
            compiled_latencies_[s->track_id()] = l;
            return l;
        };
        for (const ChannelStrip* s : plan->sources) {
            in_lat[s] = 0;
            out_lat[s] = own(s);
        }
        const std::size_t n_src = plan->sources.size();
        for (std::size_t g = 0; g < plan->groups.size(); ++g) {
            const ChannelStrip* grp = plan->groups[g];
            std::uint32_t in = 0;
            for (const RoutedStrip& r : plan->routed) {
                if (r.parent == static_cast<int>(n_src + g)) {
                    in = std::max(in, out_lat[r.strip]);
                }
            }
            in_lat[grp] = in;
            out_lat[grp] = in + own(grp);
        }
        for (const ChannelStrip* aux : plan->auxes) {
            std::uint32_t in = 0;
            for (const auto* list : {&plan->sends, &plan->group_sends}) {
                for (const ResolvedSend& snd : *list) {
                    if (snd.target_aux == aux) {
                        in = std::max(in, out_lat[snd.source]);
                    }
                }
            }
            in_lat[aux] = in;
            out_lat[aux] = in + own(aux);
        }
        std::uint32_t master_in = 0;
        for (const RoutedStrip& r : plan->routed) {
            if (r.parent < 0) {
                master_in = std::max(master_in, out_lat[r.strip]);
            }
        }
        for (const ChannelStrip* aux : plan->auxes) {
            master_in = std::max(master_in, out_lat[aux]);
        }
        const std::uint32_t master_total = master_in + own(plan->master);
        plan->total_latency_samples = master_total;
        total_latency_.store(master_total, std::memory_order_release);
        out_latency_by_id_.clear();
        for (const auto& [strip, lat] : out_lat) {
            out_latency_by_id_[strip->track_id()] = lat;
        }
        out_latency_by_id_[0] = master_total;

        std::vector<EdgeKey> used;
        const auto delay_to = [&](const ChannelStrip* src, const ChannelStrip* dest,
                                  std::uint8_t kind, std::uint8_t index) -> DelayLine* {
            const std::uint32_t dest_in = dest == plan->master ? master_in : in_lat[dest];
            const std::uint32_t d = dest_in - out_lat[src];
            return delay_for_edge(EdgeKey{src->track_id(), dest->track_id(), kind, index}, d, used);
        };
        for (RoutedStrip& r : plan->routed) {
            const ChannelStrip* dest =
                r.parent >= 0 ? plan->routed[static_cast<std::size_t>(r.parent)].strip : plan->master;
            r.out_delay = delay_to(r.strip, dest, 0, 0);
        }
        for (auto* list : {&plan->sends, &plan->group_sends}) {
            for (ResolvedSend& snd : *list) {
                snd.delay = delay_to(snd.source, snd.target_aux, 1, static_cast<std::uint8_t>(snd.send_index));
            }
        }
        plan->aux_out_delay.reserve(plan->auxes.size());
        for (const ChannelStrip* aux : plan->auxes) {
            plan->aux_out_delay.push_back(delay_to(aux, plan->master, 2, 0));
        }

        // Edges that no longer exist (or no longer need a delay) are retired.
        for (auto it = delay_lines_.begin(); it != delay_lines_.end();) {
            if (std::ranges::find(used, it->first) == used.end()) {
                GarbageItem item;
                item.ptr = static_cast<void*>(it->second.release());
                item.destroy = [](void* p) noexcept { delete static_cast<DelayLine*>(p); };
                pending_retire_.push_back(item);
                it = delay_lines_.erase(it);
            } else {
                ++it;
            }
        }
    }

    plan->schedules = staged_schedules_;
    for (const TrackSchedule& sched : plan->schedules) {
        for (const ScheduledAudioClip& clip : sched.audio_clips) {
            if (clip.tune != nullptr) {
                plan->tune_slots.push_back(clip.tune.get());
            }
            if (clip.stretch != nullptr) {
                plan->stretch_slots.push_back(clip.stretch.get());
            }
        }
    }
    plan->monitors = staged_monitors_;
    plan->automation_lanes = staged_automation_lanes_;
    plan->releases = std::exchange(staged_releases_, {});
    plan->tempo = staged_tempo_;
    plan->retire_on_activate = std::move(pending_retire_);
    pending_retire_.clear();
    return plan;
}

DelayLine* AudioGraph::delay_for_edge(const EdgeKey& key, std::uint32_t samples,
                                      std::vector<EdgeKey>& used) {
    if (samples == 0U) {
        return nullptr; // an unused entry is retired by the caller
    }
    used.push_back(key);
    auto it = delay_lines_.find(key);
    if (it != delay_lines_.end() && it->second->delay_samples() == samples &&
        it->second->max_frames() == max_frames_) {
        return it->second.get();
    }
    if (it != delay_lines_.end()) {
        GarbageItem item;
        item.ptr = static_cast<void*>(it->second.release());
        item.destroy = [](void* p) noexcept { delete static_cast<DelayLine*>(p); };
        pending_retire_.push_back(item);
        it->second = std::make_unique<DelayLine>(samples, max_frames_);
        return it->second.get();
    }
    return (delay_lines_[key] = std::make_unique<DelayLine>(samples, max_frames_)).get();
}

bool AudioGraph::poll_latency_changes() {
    std::map<std::uint32_t, std::uint32_t> now;
    master_->refresh_device_latencies();
    now[master_->track_id()] = master_->own_latency_samples();
    for (const auto& s : strips_) {
        s->refresh_device_latencies();
        now[s->track_id()] = s->own_latency_samples();
    }
    if (now == compiled_latencies_) {
        return false;
    }
    publish_plan();
    return true;
}

void AudioGraph::publish_plan() {
    // A plan the audio thread has not taken yet is replaced. What it was going to retire may still
    // be in use by the plan that is playing, so it moves to the new plan: nothing is destroyed here.
    std::vector<GraphPlan::MutedSpan> unreleased;
    if (GraphPlan* stale = pending_plan_.exchange(nullptr, std::memory_order_acq_rel); stale != nullptr) {
        unreleased = std::move(stale->releases);
        for (GarbageItem& item : stale->retire_on_activate) {
            if (item.ptr != nullptr) {
                pending_retire_.push_back(item);
                item.ptr = nullptr;
            }
        }
        delete stale;
    }
    GraphPlan* next = compile_plan();
    next->releases.insert(next->releases.end(), unreleased.begin(), unreleased.end());
    pending_plan_.store(next, std::memory_order_release);
}

void AudioGraph::begin_tune_block_rt(std::uint64_t clock, std::uint32_t fade_frames, Graveyard& graveyard) noexcept {
    if (active_plan_ == nullptr) {
        return;
    }
    for (TuneSlot* slot : active_plan_->tune_slots) {
        slot->begin_block_rt(clock, fade_frames, graveyard);
    }
    for (StretchSlot* slot : active_plan_->stretch_slots) {
        slot->begin_block_rt(clock, fade_frames, graveyard);
    }
}

void AudioGraph::swap_pending_plan_rt(Graveyard& graveyard) noexcept {
    const auto queue_retired = [&](GraphPlan* plan) {
        if (plan == nullptr) {
            return true;
        }
        while (plan->retire_cursor < plan->retire_on_activate.size()) {
            GarbageItem& item = plan->retire_on_activate[plan->retire_cursor];
            if (!graveyard.retire_item(item)) {
                return false;
            }
            item.ptr = nullptr;
            ++plan->retire_cursor;
        }
        return true;
    };
    if (plan_waiting_for_retirement_ != nullptr) {
        if (!graveyard.retire(plan_waiting_for_retirement_)) {
            return;
        }
        plan_waiting_for_retirement_ = nullptr;
    }
    // A plan must not go to the maintenance lane with owner-thread objects still attached.
    if (!queue_retired(active_plan_)) {
        return;
    }
    GraphPlan* next = pending_plan_.exchange(nullptr, std::memory_order_acquire);
    if (next == nullptr) {
        return;
    }
    if (!graveyard.retire(active_plan_)) {
        plan_waiting_for_retirement_ = active_plan_;
    }
    active_plan_ = next;
    (void)queue_retired(active_plan_);
}

ChannelStrip* AudioGraph::find_strip_rt(std::uint32_t track_id) const noexcept {
    if (active_plan_ == nullptr) {
        return nullptr;
    }
    if (track_id == ChannelStrip::kMasterTrackId) {
        return active_plan_->master;
    }
    const auto it =
        std::ranges::find_if(active_plan_->all_strips, [track_id](const ChannelStrip* s) {
            return s != nullptr && s->track_id() == track_id;
        });
    return it != active_plan_->all_strips.end() ? *it : nullptr;
}

void AudioGraph::apply_command_rt(const EngineCommand& cmd) noexcept {
    ChannelStrip* strip = find_strip_rt(cmd.track_id);
    if (strip == nullptr) {
        return;
    }
    switch (cmd.type) {
    case EngineCommandType::NoteOn: {
        NoteEvent ev;
        ev.type = NoteEventType::NoteOn;
        ev.key = cmd.u8_a;
        ev.channel = cmd.u8_b;
        ev.velocity = cmd.float_a;
        ev.sample_offset = 0;
        strip->push_block_note(ev);
        break;
    }
    case EngineCommandType::NoteOff: {
        NoteEvent ev;
        ev.type = NoteEventType::NoteOff;
        ev.key = cmd.u8_a;
        ev.channel = cmd.u8_b;
        ev.velocity = 0.0F;
        ev.sample_offset = 0;
        strip->push_block_note(ev);
        break;
    }
    case EngineCommandType::PitchBend: {
        NoteEvent ev;
        ev.type = NoteEventType::PitchBend;
        ev.channel = cmd.u8_b;
        ev.velocity = cmd.float_a;
        ev.sample_offset = 0;
        strip->push_block_note(ev);
        break;
    }
    case EngineCommandType::ChannelPressure: {
        NoteEvent ev;
        ev.type = NoteEventType::ChannelPressure;
        ev.channel = cmd.u8_b;
        ev.velocity = cmd.float_a;
        ev.sample_offset = 0;
        strip->push_block_note(ev);
        break;
    }
    case EngineCommandType::ControlChange: {
        NoteEvent ev;
        ev.type = NoteEventType::ControlChange;
        ev.channel = cmd.u8_b;
        ev.key = cmd.u8_a;
        ev.velocity = cmd.float_a;
        ev.sample_offset = 0;
        strip->push_block_note(ev);
        break;
    }
    case EngineCommandType::AllNotesOff: {
        NoteEvent ev;
        ev.type = NoteEventType::AllNotesOff;
        ev.sample_offset = 0;
        strip->push_block_note(ev);
        break;
    }
    case EngineCommandType::SetStripGainDb:
        strip->set_gain_db(cmd.float_a);
        break;
    case EngineCommandType::SetStripPan:
        strip->set_pan(cmd.float_a);
        break;
    case EngineCommandType::SetStripMute:
        strip->set_mute(cmd.u8_a != 0);
        break;
    case EngineCommandType::SetStripSolo:
        strip->set_solo(cmd.u8_a != 0);
        break;
    case EngineCommandType::SetSendGainDb:
        if (cmd.u8_a < ChannelStrip::kMaxSends) {
            strip->send(cmd.u8_a).gain_db.store(
                std::clamp(cmd.float_a, ChannelStrip::kMinGainDb, ChannelStrip::kMaxGainDb),
                std::memory_order_release);
        }
        break;
    case EngineCommandType::SetSendEnabled:
        if (cmd.u8_a < ChannelStrip::kMaxSends) {
            strip->send(cmd.u8_a).enabled.store(cmd.u8_b != 0, std::memory_order_release);
        }
        break;
    case EngineCommandType::SetSendPreFader:
        if (cmd.u8_a < ChannelStrip::kMaxSends) {
            strip->send(cmd.u8_a).pre_fader.store(cmd.u8_b != 0, std::memory_order_release);
        }
        break;
    case EngineCommandType::SetDeviceParam: {
        AudioDevice* dev = strip->device_at_slot(static_cast<int>(cmd.i8_a));
        if (dev != nullptr) {
            dev->set_param_normalized(cmd.param_id, cmd.float_a);
        }
        break;
    }
    default:
        break;
    }
}

void AudioGraph::emit_all_notes_off_rt(std::uint32_t sample_offset) noexcept {
    if (active_plan_ == nullptr) {
        return;
    }
    NoteEvent ev;
    ev.type = NoteEventType::AllNotesOff;
    ev.sample_offset = sample_offset;
    for (ChannelStrip* src : active_plan_->sources) {
        if (src != nullptr && src->kind() == TrackKind::Instrument) {
            src->push_block_note(ev);
        }
    }
    // M25: controllers driven by lanes go back to rest (pitch bend centre, mod wheel / sustain off)
    for (const TrackSchedule& sched : active_plan_->schedules) {
        if (sched.strip == nullptr) {
            continue;
        }
        for (const ScheduledMidiEvent& r : sched.controller_resets) {
            NoteEvent rv;
            rv.type = r.type;
            rv.key = r.key;
            rv.velocity = r.velocity;
            rv.sample_offset = sample_offset;
            sched.strip->push_block_note(rv);
        }
    }
}

void AudioGraph::set_lane_override_rt(std::uint32_t lane_id, bool suspended) noexcept {
    if (lane_id == 0) {
        return;
    }
    for (auto& slot : lane_overrides_) {
        if (slot.load(std::memory_order_relaxed) == lane_id) {
            if (!suspended) {
                slot.store(0, std::memory_order_relaxed);
            }
            return;
        }
    }
    if (suspended) {
        for (auto& slot : lane_overrides_) {
            if (slot.load(std::memory_order_relaxed) == 0) {
                slot.store(lane_id, std::memory_order_relaxed);
                return;
            }
        }
    }
}

bool AudioGraph::lane_overridden_rt(std::uint32_t lane_id) const noexcept {
    for (const auto& slot : lane_overrides_) {
        if (slot.load(std::memory_order_relaxed) == lane_id) {
            return true;
        }
    }
    return false;
}

void AudioGraph::schedule_segment_rt(const core::TempoMap& map, std::uint64_t start_sample,
                                     double sample_rate, std::uint32_t frame_offset,
                                     std::uint32_t seg_frames) noexcept {
    if (active_plan_ == nullptr || seg_frames == 0 || sample_rate <= 0.0) {
        return;
    }
    // Times are exact seconds on the timeline; beats come from the tempo map (D-017).
    const double sec0 = static_cast<double>(start_sample) / sample_rate;
    const double beat_start = map.beat_at_seconds(sec0);
    const double beat_end = map.beat_at_seconds(sec0 + static_cast<double>(seg_frames) / sample_rate);
    if (beat_end <= beat_start) {
        return;
    }
    const double base_bpm = map.base_bpm();

    for (const TrackSchedule& sched : active_plan_->schedules) {
        // While a clip plays alone, nothing else of the timeline sounds. What is played or monitored
        // live on other tracks still does.
        if (sched.strip == nullptr || (focus_track_rt_ != 0U && sched.track_id != focus_track_rt_)) {
            continue;
        }

        // 1. Schedule MIDI note events falling in [beat_start, beat_end)
        // Both ends of the window sit a hair early: an event on the first sample's beat is not lost
        // to the last bits of the conversion, and consecutive windows still do not overlap.
        constexpr double kBeatHair = 1e-9;
        for (const ScheduledMidiEvent& ev : sched.midi_events) {
            if (ev.beat < beat_start - kBeatHair) {
                continue;
            }
            if (ev.beat >= beat_end - kBeatHair) {
                break;
            }
            const auto rel_frame = static_cast<std::uint32_t>(
                std::clamp((map.seconds_at(ev.beat) - sec0) * sample_rate, 0.0,
                           static_cast<double>(seg_frames - 1)));
            NoteEvent note_ev;
            note_ev.type = ev.type;
            note_ev.channel = 0;
            note_ev.key = ev.key;
            note_ev.sample_offset = frame_offset + rel_frame;
            note_ev.velocity = ev.velocity;
            sched.strip->push_block_note(note_ev);
        }

        // 2. Mix preloaded RAM Audio Clips overlapping [beat_start, beat_end)
        for (const ScheduledAudioClip& ac : sched.audio_clips) {
            if (ac.buffer == nullptr) {
                continue;
            }
            const std::size_t total_frames = ac.buffer->frame_count();
            if (total_frames == 0) {
                continue;
            }
            const double clip_end = ac.start_beat + ac.length_beats;
            if (clip_end <= beat_start || ac.start_beat >= beat_end) {
                continue;
            }

            // Real-time playback (D-017): source seconds = timeline seconds since the clip start,
            // times the read rate, plus the offset (stored in beats at the base tempo).
            const double clip_t0 = map.seconds_at(ac.start_beat);
            const double clip_t1 = map.seconds_at(clip_end);
            const double offset_sec = ac.source_offset_beats * 60.0 / base_bpm;
            const bool has_fades = ac.fade_in_beats > 0.0 || ac.fade_out_beats > 0.0;
            std::size_t hint = 0;
            const auto clip_sr = static_cast<double>(ac.buffer->sample_rate);
            TuneSlot* const tune = ac.tune.get(); // Baccan Tune: the rendered edit over the buffer
            std::array<std::size_t, 4> tune_cursor{};
            if (ac.follow != nullptr) { // D-022: the source position comes from the tempo map
                mix_followed_clip_rt(ac, *sched.strip, map, sec0, sample_rate, frame_offset, seg_frames);
                continue;
            }
            for (std::uint32_t f = 0; f < seg_frames; ++f) {
                const double t = sec0 + static_cast<double>(f) / sample_rate;
                if (t < clip_t0 || t >= clip_t1) {
                    continue;
                }
                const double src_pos = ((t - clip_t0) * ac.read_rate + offset_sec) * clip_sr;
                if (src_pos < 0.0) {
                    continue;
                }
                const auto idx0 = static_cast<std::size_t>(src_pos);
                if (idx0 >= total_frames) {
                    continue;
                }
                const std::size_t idx1 = std::min(idx0 + 1, total_frames - 1);
                const auto frac = static_cast<float>(src_pos - std::floor(src_pos));
                float l0 = 0.0F;
                float r0 = 0.0F;
                float l1 = 0.0F;
                float r1 = 0.0F;
                if (tune != nullptr) {
                    tune->read_rt(idx0, frame_offset + f, tune_cursor[0], tune_cursor[1], l0, r0);
                    tune->read_rt(idx1, frame_offset + f, tune_cursor[2], tune_cursor[3], l1, r1);
                } else {
                    l0 = ac.buffer->samples_l[idx0];
                    r0 = ac.buffer->samples_r[idx0];
                    l1 = ac.buffer->samples_l[idx1];
                    r1 = ac.buffer->samples_r[idx1];
                }
                const float sl = l0 + frac * (l1 - l0);
                const float sr = r0 + frac * (r1 - r0);
                // Clip gain and linear fades (M22): the same code path serves live playback and the
                // offline export, so a bounce matches what is heard.
                float env = ac.gain;
                if (has_fades) {
                    const double b = map.beat_at_seconds(t, hint);
                    if (ac.fade_in_beats > 0.0 && b < ac.start_beat + ac.fade_in_beats) {
                        env *= static_cast<float>((b - ac.start_beat) / ac.fade_in_beats);
                    }
                    if (ac.fade_out_beats > 0.0 && b > clip_end - ac.fade_out_beats) {
                        env *= static_cast<float>((clip_end - b) / ac.fade_out_beats);
                    }
                }
                sched.strip->add_input_sample(frame_offset + f, sl * env, sr * env);
            }
        }
    }

    // 3. Evaluate pre-compiled Automation Lanes at segment midpoint (0 RT allocations)
    const double eval_beat = 0.5 * (beat_start + beat_end);
    for (const ScheduledAutomationLane& lane : active_plan_->automation_lanes) {
        if (lane.strip == nullptr || lane.points.empty()) {
            continue;
        }
        if (lane_overridden_rt(lane.lane_id)) {
            continue; // a recording pass is driving this parameter
        }
        float val = lane.points.back().value;
        if (eval_beat <= lane.points.front().beat) {
            val = lane.points.front().value;
        } else if (eval_beat < lane.points.back().beat) {
            for (std::size_t i = 0; i + 1 < lane.points.size(); ++i) {
                const ScheduledAutomationPoint& p0 = lane.points[i];
                const ScheduledAutomationPoint& p1 = lane.points[i + 1];
                if (eval_beat >= p0.beat && eval_beat <= p1.beat) {
                    const double span = p1.beat - p0.beat;
                    if (span <= 1e-9) {
                        val = p1.value;
                    } else {
                        const auto t = static_cast<float>((eval_beat - p0.beat) / span);
                        val = p0.value + t * (p1.value - p0.value);
                    }
                    break;
                }
            }
        }
        val = std::clamp(val, 0.0F, 1.0F);

        switch (lane.target_kind) {
        case core::AutomationTargetKind::StripGain:
            lane.strip->set_gain_db(core::automation_norm_to_gain_db(val));
            break;
        case core::AutomationTargetKind::StripPan:
            lane.strip->set_pan(core::automation_norm_to_pan(val));
            break;
        case core::AutomationTargetKind::DeviceParam:
            if (AudioDevice* dev = lane.strip->device_at_slot(lane.slot_index); dev != nullptr) {
                dev->set_param_normalized(lane.param_id, val);
            }
            break;
        case core::AutomationTargetKind::SendGain:
            if (lane.slot_index >= 0 && static_cast<std::size_t>(lane.slot_index) < ChannelStrip::kMaxSends) {
                lane.strip->send(static_cast<std::size_t>(lane.slot_index))
                    .gain_db.store(core::automation_norm_to_gain_db(val), std::memory_order_relaxed);
            }
            break;
        }
    }
}

void AudioGraph::mix_monitor_inputs_rt(const float* const* inputs, std::uint32_t num_inputs,
                                       std::uint32_t nframes) noexcept {
    if (active_plan_ == nullptr || inputs == nullptr) {
        return;
    }
    for (const MonitorRoute& m : active_plan_->monitors) {
        if (m.strip == nullptr || m.first_input >= num_inputs || inputs[m.first_input] == nullptr) {
            continue;
        }
        const float* l = inputs[m.first_input];
        const std::uint32_t r_idx = m.stereo ? m.first_input + 1U : m.first_input;
        const float* r = (r_idx < num_inputs && inputs[r_idx] != nullptr) ? inputs[r_idx] : l;
        m.strip->accumulate_input(l, r, nframes, 1.0F);
    }
}

void AudioGraph::schedule_timeline_rt(const Transport& transport, std::uint32_t nframes) noexcept {
    if (active_plan_ == nullptr || nframes == 0) {
        return;
    }
    if (release_pending_rt_) { // the track playing alone changed: nothing is left hanging
        release_pending_rt_ = false;
        emit_all_notes_off_rt(0);
    }
    const bool playing = transport.is_playing();
    if (!playing) {
        if (was_playing_rt_) {
            emit_all_notes_off_rt(0);
            was_playing_rt_ = false;
        }
        return;
    }

    const std::uint64_t s0 = transport.sample_position();
    if (!was_playing_rt_ || s0 != expected_sample_pos_rt_) {
        if (was_playing_rt_) {
            emit_all_notes_off_rt(0);
        }
        was_playing_rt_ = true;
    }
    const double sr = transport.sample_rate();
    const core::TempoMap& map = active_plan_->tempo;
    if (!active_plan_->released) {
        active_plan_->released = true;
        const double now = map.beat_at_seconds(static_cast<double>(s0) / std::max(1.0, sr));
        const double next = map.beat_at_seconds(static_cast<double>(s0 + nframes) / std::max(1.0, sr));
        for (const GraphPlan::MutedSpan& span : active_plan_->releases) {
            if (next < span.start_beat || now > span.end_beat) {
                continue; // nothing of that clip can be sounding
            }
            if (ChannelStrip* strip = find_strip_rt(span.track_id); strip != nullptr) {
                NoteEvent off;
                off.type = NoteEventType::AllNotesOff;
                strip->push_block_note(off);
            }
        }
    }

    if (const Transport::LoopSamples loop = transport.playing_loop_rt(map); loop.enabled) {
        const std::uint64_t loop_start = loop.start;
        const std::uint64_t loop_end = loop.end;
        if (s0 < loop_end && (s0 + nframes) >= loop_end) {
            const auto seg1 = static_cast<std::uint32_t>(loop_end - s0);
            const std::uint32_t seg2 = nframes - seg1;
            if (seg1 > 0) {
                schedule_segment_rt(map, s0, sr, 0, seg1);
            }
            emit_all_notes_off_rt(seg1);
            if (seg2 > 0) {
                schedule_segment_rt(map, loop_start, sr, seg1, seg2);
            }
            expected_sample_pos_rt_ = loop_start + seg2;
            return;
        }
    }

    schedule_segment_rt(map, s0, sr, 0, nframes);
    expected_sample_pos_rt_ = s0 + nframes;
}

void AudioGraph::set_multicore_enabled(bool enabled, std::size_t worker_count) {
    if (enabled) {
        rt_pool_.start(worker_count);
    } else {
        rt_pool_.stop();
    }
}

void AudioGraph::process_rt(float* out_l, float* out_r, std::uint32_t nframes, double sample_rate,
                            double bpm, Graveyard& graveyard) noexcept {
    swap_pending_plan_rt(graveyard);

    if (out_l == nullptr || out_r == nullptr || nframes == 0) {
        return;
    }
    if (active_plan_ == nullptr || active_plan_->master == nullptr) {
        std::fill_n(out_l, nframes, 0.0F);
        std::fill_n(out_r, nframes, 0.0F);
        return;
    }

    GraphPlan& plan = *active_plan_;
    const std::size_t n_src = plan.sources.size();
    const std::size_t n_routed = plan.routed.size();

    // ---- Mute / solo resolution over the routing tree (D-016) ----------------------------------
    // A strip is silent if it or any Group above it is muted. With any solo active only soloed
    // strips, their descendants (below a soloed Group) and the Groups above a soloed strip play.
    bool any_solo = false;
    for (std::size_t i = 0; i < n_routed; ++i) {
        plan.solo_below_scratch[i] = 0U;
    }
    for (std::size_t i = 0; i < n_routed; ++i) {
        if (!plan.routed[i].strip->is_soloed()) {
            continue;
        }
        any_solo = true;
        int up = plan.routed[i].parent;
        for (std::size_t guard = 0; up >= 0 && guard <= n_routed; ++guard) {
            plan.solo_below_scratch[static_cast<std::size_t>(up)] = 1U;
            up = plan.routed[static_cast<std::size_t>(up)].parent;
        }
    }
    for (std::size_t i = 0; i < n_routed; ++i) {
        bool muted = false;
        bool solo_above = false;
        int cur = static_cast<int>(i);
        for (std::size_t guard = 0; cur >= 0 && guard <= n_routed; ++guard) {
            const ChannelStrip* s = plan.routed[static_cast<std::size_t>(cur)].strip;
            muted = muted || s->is_muted();
            solo_above = solo_above || s->is_soloed();
            cur = plan.routed[static_cast<std::size_t>(cur)].parent;
        }
        plan.audible_scratch[i] =
            (!muted && (!any_solo || solo_above || plan.solo_below_scratch[i] != 0U)) ? 1U : 0U;
    }
    // The track of a clip playing alone is heard, with the Groups above it, whatever its mute and
    // solo say (they are left as they are).
    for (std::size_t i = 0; focus_track_rt_ != 0U && i < n_routed; ++i) {
        if (plan.routed[i].strip->track_id() != focus_track_rt_) {
            continue;
        }
        int up = static_cast<int>(i);
        for (std::size_t guard = 0; up >= 0 && guard <= n_routed; ++guard) {
            plan.audible_scratch[static_cast<std::size_t>(up)] = 1U;
            up = plan.routed[static_cast<std::size_t>(up)].parent;
        }
    }

    for (ChannelStrip* grp : plan.groups) {
        grp->clear_buffers(nframes);
    }
    for (ChannelStrip* aux : plan.auxes) {
        aux->clear_buffers(nframes);
    }
    plan.master->clear_buffers(nframes);

    const auto destination = [&plan](std::size_t routed_index) noexcept -> ChannelStrip* {
        const int parent = plan.routed[routed_index].parent;
        return parent >= 0 ? plan.routed[static_cast<std::size_t>(parent)].strip : plan.master;
    };

    // ---- Stage 1: Source Tracks (SPEC GR-1, lock-free multi-core when enabled, M10) -----------
    struct Stage1Context {
        ChannelStrip* const* sources;
        const std::uint8_t* audible;
        std::uint32_t nframes;
        double sample_rate;
        double bpm;
    };

    auto stage1_task = [](std::size_t idx, void* user_data) noexcept {
        const auto* c = static_cast<const Stage1Context*>(user_data);
        ChannelStrip* src = c->sources[idx];
        if (src->kind() == TrackKind::Instrument && src->instrument() == nullptr &&
            !src->is_frozen()) {
            src->clear_buffers(c->nframes);
        }
        src->process_pre_fader(c->nframes, c->sample_rate, c->bpm);
        src->process_post_fader(c->nframes, c->audible[idx] != 0U);
    };

    // Waves: a strip keyed (sidechain) from another Source runs after it; one wave is parallel.
    std::size_t wave_begin = 0;
    for (const std::size_t wave_end : plan.source_wave_ends) {
        const std::size_t count = wave_end - wave_begin;
        Stage1Context s1_ctx{plan.sources.data() + wave_begin,
                             plan.audible_scratch.data() + wave_begin, nframes, sample_rate, bpm};
        if (rt_pool_.is_running() && count >= 2U) {
            rt_pool_.parallel_for_rt(count, stage1_task, &s1_ctx);
        } else {
            for (std::size_t i = 0; i < count; ++i) {
                stage1_task(i, &s1_ctx);
            }
        }
        wave_begin = wave_end;
    }

    // Deterministic sequential accumulation into each source's destination (Group or Master),
    // bit-identical to single-core
    // `deliver` adds `l/r` into `dest`, through the edge's compensation delay when it has one. A
    // gated edge still pushes silence so the delay line never replays stale audio.
    const auto deliver = [nframes](ChannelStrip* dest, DelayLine* delay, const float* l,
                                   const float* r, float gain, bool active) noexcept {
        if (delay == nullptr) {
            if (active) {
                dest->accumulate_input(l, r, nframes, gain);
            }
            return;
        }
        if (active) {
            delay->process(l, r, nframes);
            dest->accumulate_input(delay->out_l(), delay->out_r(), nframes, gain);
        } else {
            delay->process_silence(nframes);
        }
    };

    for (std::size_t i = 0; i < n_src; ++i) {
        const ChannelStrip* src = plan.routed[i].strip;
        deliver(destination(i), plan.routed[i].out_delay, src->post_fader_l(), src->post_fader_r(),
                1.0F, plan.audible_scratch[i] != 0U);
    }

    // ---- Route Pre-Fader & Post-Fader Sends into Aux Tracks (SPEC SN-1..SN-3) -----------------
    const auto route_send = [&](const ResolvedSend& route) noexcept {
        const ChannelStrip* src = route.source;
        ChannelStrip* aux = route.target_aux;
        const SendSlot& slot = src->send(route.send_index);
        const float send_gain =
            ChannelStrip::db_to_linear(slot.gain_db.load(std::memory_order_relaxed));
        const bool active = slot.enabled.load(std::memory_order_relaxed) &&
                            plan.audible_scratch[route.routed_index] != 0U && send_gain > 0.0F;
        if (slot.pre_fader.load(std::memory_order_relaxed)) {
            deliver(aux, route.delay, src->pre_fader_l(), src->pre_fader_r(), send_gain, active);
        } else {
            deliver(aux, route.delay, src->post_fader_l(), src->post_fader_r(), send_gain, active);
        }
    };
    for (const ResolvedSend& route : plan.sends) {
        route_send(route);
    }

    // ---- Stage 1b: Group Tracks in dependency order (D-016) ------------------------------------
    for (std::size_t k = 0; k < plan.groups.size(); ++k) {
        const std::size_t ri = n_src + k;
        ChannelStrip* grp = plan.groups[k];
        grp->process_pre_fader(nframes, sample_rate, bpm);
        const bool audible = plan.audible_scratch[ri] != 0U;
        grp->process_post_fader(nframes, audible);
        deliver(destination(ri), plan.routed[ri].out_delay, grp->post_fader_l(),
                grp->post_fader_r(), 1.0F, audible);
        for (const ResolvedSend& route : plan.group_sends) {
            if (route.source == grp) {
                route_send(route);
            }
        }
    }

    // ---- Stage 2: Aux / Return Tracks (SPEC GR-2) ---------------------------------------------
    for (std::size_t k = 0; k < plan.auxes.size(); ++k) {
        ChannelStrip* aux = plan.auxes[k];
        aux->process_pre_fader(nframes, sample_rate, bpm);
        const bool aux_audible = !aux->is_muted();
        aux->process_post_fader(nframes, aux_audible);
        deliver(plan.master, plan.aux_out_delay[k], aux->post_fader_l(), aux->post_fader_r(),
                1.0F, aux_audible);
    }

    // ---- Stage 3: Master Bus (SPEC GR-3) ------------------------------------------------------
    plan.master->process_pre_fader(nframes, sample_rate, bpm);
    plan.master->process_post_fader(nframes, !plan.master->is_muted());

    // Source buffers stay valid until here: Groups, Aux and Master inserts may be keyed from them.
    for (ChannelStrip* src : plan.sources) {
        src->clear_buffers(nframes);
    }

    const std::uint32_t count = std::min(nframes, ChannelStrip::kDefaultMaxFrames);
    std::copy_n(plan.master->post_fader_l(), count, out_l);
    std::copy_n(plan.master->post_fader_r(), count, out_r);
    if (nframes > count) {
        std::fill_n(out_l + count, nframes - count, 0.0F);
        std::fill_n(out_r + count, nframes - count, 0.0F);
    }
}

// ---- Async plugin loading (M15) ----------------------------------------------------------------

bool AudioGraph::prepare_device_retirement(AudioDevice* dev) {
    if (dev == nullptr) {
        return false;
    }
    const bool external = std::string_view(dev->format_name()) != "builtin";
    if (external) {
        if (before_device_retired_) {
            before_device_retired_(*dev);
        }
        dev->detach_gui();
    }
    listed_params_.erase(dev);
    origin_params_.erase(dev);
    return external;
}

void AudioGraph::retire_device(std::unique_ptr<AudioDevice> dev) {
    if (dev != nullptr) {
        const bool owner = prepare_device_retirement(dev.get());
        pending_retire_.push_back({dev.get(), [](void* p) noexcept { delete static_cast<AudioDevice*>(p); }, owner});
        (void)dev.release();
    }
}

void AudioGraph::retire_strip(std::unique_ptr<ChannelStrip> strip) {
    bool owner = prepare_device_retirement(strip->instrument());
    for (std::size_t i = 0; i < ChannelStrip::kMaxInserts; ++i) {
        owner |= prepare_device_retirement(strip->insert(i));
    }
    pending_retire_.push_back({strip.get(), [](void* p) noexcept { delete static_cast<ChannelStrip*>(p); }, owner});
    (void)strip.release();
}

bool AudioGraph::should_load_async(std::string_view plugin_id) {
    const auto desc = plugins::PluginScanner::global().find_descriptor(plugin_id);
    return desc.has_value() && desc->format == plugins::PluginFormat::Vst3;
}

namespace {

AudioDevice* slot_device(const ChannelStrip& s, int slot) {
    return slot < 0 ? s.instrument() : s.insert(static_cast<std::size_t>(slot));
}

std::unique_ptr<AudioDevice> set_slot_device(ChannelStrip& s, int slot,
                                             std::unique_ptr<AudioDevice> dev) {
    return slot < 0 ? s.set_instrument(std::move(dev))
                    : s.set_insert(static_cast<std::size_t>(slot), std::move(dev));
}

} // namespace

void AudioGraph::apply_model_to_device(AudioDevice* dev, const core::DeviceInstanceModel& model,
                                       bool newly_created) {
    if (dev == nullptr) {
        return;
    }
    if (newly_created && !model.state_b64.empty() && dev->has_state_stream()) {
        const auto decoded = core::base64_decode(model.state_b64);
        if (!decoded.empty()) {
            (void)dev->load_state_from_buffer(decoded.data(), decoded.size());
        }
    }
    std::vector<std::uint32_t>& listed = listed_params_[dev];
    const bool builtin = std::string_view(dev->format_name()) == "builtin";
    // A third-party plugin's parameter that the project starts to set: remember the value the plugin
    // had (its own state decided it), so that undoing that change can put it back (Randomise,
    // a preset, A/B on a CLAP / VST3 plugin).
    std::map<std::uint32_t, float>& origin = origin_params_[dev];
    if (!builtin) {
        for (const auto& [pid, val] : model.params) {
            if (std::ranges::find(listed, pid) == listed.end() && !origin.contains(pid)) {
                origin[pid] = dev->get_param_normalized(pid);
            }
        }
    }
    for (const auto& [pid, val] : model.params) {
        dev->set_param_normalized(pid, val);
    }
    // A parameter the model listed last time and no longer does (undo of its first change, the same
    // plugin loaded again) goes back: a built-in device's to its default (its parameters are its
    // whole state), a plugin's to the value it had before the project set it. Others never listed
    // (e.g. driven by automation only) are left alone.
    if (!newly_created) {
        for (const std::uint32_t id : listed) {
            if (std::ranges::any_of(model.params, [id](const auto& p) { return p.first == id; })) {
                continue;
            }
            if (!builtin) {
                if (const auto it = origin.find(id); it != origin.end()) {
                    dev->set_param_normalized(id, it->second);
                    origin.erase(it);
                }
                continue;
            }
            for (std::uint32_t i = 0; i < dev->param_count(); ++i) {
                if (const ParamInfo info = dev->param_info(i); info.id == id) {
                    dev->set_param_normalized(id, info.default_normalized);
                    break;
                }
            }
        }
    }
    listed.clear();
    for (const auto& [pid, val] : model.params) {
        listed.push_back(pid);
    }
    // Sample zones (the sampler) and sample slots (drum pads): the model holds the whole truth,
    // so slots it does not list are cleared (that is how undo restores a synth voice). A no-op
    // for what did not change.
    if (dev->accepts_sample_zones()) {
        dev->set_sample_zones(model.slots());
    }
    for (std::uint32_t slot = 0; slot < dev->sample_slot_count(); ++slot) {
        const core::SampleSlotModel* sample = model.find_sample(slot);
        dev->set_sample_slot(slot, sample != nullptr ? sample->buffer : nullptr);
    }
}

void AudioGraph::clear_slot(ChannelStrip& s, int slot) {
    loading_.erase({s.track_id(), slot}); // a finished load for it becomes stale
    if (slot_device(s, slot) != nullptr) {
        retire_device(set_slot_device(s, slot, nullptr));
    }
}

void AudioGraph::sync_slot(ChannelStrip& s, int slot, const core::DeviceInstanceModel& model,
                           bool is_aux) {
    const AudioDevice* current = slot_device(s, slot);
    if (current != nullptr && std::string_view(current->id()) == model.plugin_id) {
        apply_model_to_device(slot_device(s, slot), model, false);
        return;
    }
    const std::pair<std::uint32_t, int> key{s.track_id(), slot};
    if (async_loading_ && should_load_async(model.plugin_id)) {
        if (current != nullptr) {
            retire_device(set_slot_device(s, slot, nullptr)); // old plugin stops right away
        }
        if (const auto it = loading_.find(key); it != loading_.end() &&
                                                 it->second.first == model.plugin_id) {
            return; // already loading this plugin
        }
        const std::uint64_t ticket = next_ticket_++;
        loading_[key] = {model.plugin_id, ticket};
        const double sr = sample_rate_;
        const std::uint32_t mf = max_frames_;
        const auto desc = plugins::PluginScanner::global().find_descriptor(model.plugin_id);
        auto activity = std::make_shared<core::JobRegistry::Job>(core::JobRegistry::global().start(
            "plugin_load", "Loading " + (desc.has_value() ? desc->name : model.plugin_id),
            desc.has_value() && desc->is_yabridge ? "Windows plugin (Wine)" : std::string{}));
        loader_threads_.emplace_back([this, ticket, key, model, is_aux, sr, mf, activity]() {
            LoadResult r;
            r.ticket = ticket;
            r.track_id = key.first;
            r.slot = key.second;
            r.model = model;
            r.device = create_device_from_model(model, is_aux);
            if (r.device != nullptr) {
                // Pre-activate here; ChannelStrip::set_*() re-activates with the same
                // settings, which hosts treat as a no-op (no plugin round-trip on the UI thread).
                r.device->activate(sr, mf);
            }
            r.worker = std::this_thread::get_id();
            if (r.device == nullptr) {
                activity->fail("The plugin could not be loaded");
            } else {
                activity->finish();
            }
            const std::scoped_lock lock(load_mutex_);
            load_done_.push_back(std::move(r));
        });
        return;
    }
    loading_.erase(key);
    auto device = create_device_from_model(model, is_aux);
    apply_model_to_device(device.get(), model, true);
    retire_device(set_slot_device(s, slot, std::move(device)));
}

bool AudioGraph::is_slot_loading(std::uint32_t track_id, int slot_index) const {
    return loading_.contains({track_id, slot_index});
}

bool AudioGraph::poll_async_loads() {
    std::deque<LoadResult> done;
    {
        const std::scoped_lock lock(load_mutex_);
        done.swap(load_done_);
    }
    if (done.empty()) {
        return false;
    }
    std::vector<std::thread::id> finished;
    for (LoadResult& r : done) {
        finished.push_back(r.worker);
        const auto it = loading_.find({r.track_id, r.slot});
        ChannelStrip* strip = r.track_id == 0 ? master_.get() : find_strip(r.track_id);
        const bool current = it != loading_.end() && it->second.second == r.ticket &&
                             strip != nullptr && r.device != nullptr;
        if (!current) {
            retire_device(std::move(r.device)); // superseded / slot removed / failed
            if (it != loading_.end() && it->second.second == r.ticket) {
                loading_.erase(it);
            }
            continue;
        }
        loading_.erase(it);
        apply_model_to_device(r.device.get(), r.model, true);
        retire_device(set_slot_device(*strip, r.slot, std::move(r.device)));
    }
    // Join the loader threads whose result was just delivered (their last action was the push).
    std::erase_if(loader_threads_, [&finished](std::thread& t) {
        if (std::ranges::find(finished, t.get_id()) == finished.end()) {
            return false;
        }
        t.join();
        return true;
    });
    publish_plan();
    return true;
}

} // namespace baccan::audio
