#include "ui/panels/sampler_view.hpp"

#include "audio/devices/device.hpp"
#include "core/sample_analysis.hpp"
#include "ui/theme.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>

namespace baccan::ui {
namespace {

ImU32 kCanvas() { return tokens().canvas; }
ImU32 kLane() { return tokens().frame; }
ImU32 kWave() { return with_alpha(tokens().accent, 235.0F / 255.0F); }
ImU32 kOutside() { return with_alpha(tokens().canvas, 150.0F / 255.0F); }
ImU32 kStart() { return tokens().success; }
ImU32 kEnd() { return tokens().danger; }
ImU32 kLoop() { return tokens().info; }
ImU32 kLoopFill() { return with_alpha(tokens().info, 40.0F / 255.0F); }
ImU32 kPlayhead() { return with_alpha(tokens().playhead, 220.0F / 255.0F); }
ImU32 kText() { return tokens().text; }
ImU32 kDimText() { return tokens().text_dim; }
ImVec4 kError() { return ImGui::ColorConvertU32ToFloat4(tokens().danger); }
ImVec4 kGood() { return ImGui::ColorConvertU32ToFloat4(tokens().success); }
const char* const kDropPayload = "BACCAN_WAV_PATH"; // the Browser's
constexpr double kZeroSearchSeconds = 0.005;
constexpr std::uint64_t kGestureTag = 0x5350000000000000ULL; // "SP": sampler drags and sliders

float ui_scale() {
    return ImGui::GetStyle().FontScaleDpi;
}

ImVec4 item_rect() {
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    return {a.x, a.y, b.x, b.y};
}

bool black_key(int note) {
    const int n = note % 12;
    return n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
}

/// Puts the next widget on the current line when `width` still fits there.
void flow(float width) {
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) {
        ImGui::SameLine();
    }
}

/// A labelled field that wraps: the caption, then the widget of `width`.
void field(const char* label, float width) {
    const float needed = ImGui::CalcTextSize(label).x + width + 3.0F * ImGui::GetStyle().ItemSpacing.x;
    flow(needed);
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", label);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(width);
}

bool mode_button(const char* label, bool active) {
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, tokens().accent_lo);
    }
    const bool pressed = ImGui::Button(label);
    if (active) {
        ImGui::PopStyleColor();
    }
    return pressed;
}

std::string seconds_text(std::uint64_t frames, std::uint32_t rate) {
    char text[32];
    std::snprintf(text, sizeof text, "%.3f s", static_cast<double>(frames) / std::max(1U, rate));
    return text;
}

} // namespace

SamplerView::SamplerView(audio::AudioEngine& engine, core::CommandBus& command_bus,
                         audio::sampler::Recorder& recorder)
    : engine_(engine)
    , bus_(command_bus)
    , recorder_(recorder) {
    slice_.write_midi = true;
    generation_ = bus_.project_generation();
}

void SamplerView::watch_instrument() {
    if (showing_ == 0 || showing_ != track_id_ || generation_ != bus_.project_generation()) {
        return;
    }
    const core::TrackModel* t = bus_.model().find_track(showing_);
    if (t != nullptr && t->instrument.has_value() && core::is_player(*t->instrument)) {
        switched_ = showing_;
        showing_ = 0;
        track_id_ = 0;
    }
}

const core::TrackModel* SamplerView::track() const {
    const core::TrackModel* t = bus_.model().find_track(track_id_);
    return t != nullptr && t->instrument.has_value() && core::is_sampler(*t->instrument) ? t : nullptr;
}

audio::AudioDevice* SamplerView::device() const {
    audio::ChannelStrip* strip = engine_.graph().find_strip(track_id_);
    audio::AudioDevice* dev = strip != nullptr ? strip->instrument() : nullptr;
    return dev != nullptr && dev->accepts_sample_zones() ? dev : nullptr;
}

std::filesystem::path SamplerView::directory() const {
    return directory_ ? directory_() : std::filesystem::temp_directory_path() / "baccan-sampler";
}

void SamplerView::say(std::string message, bool error) {
    message_ = std::move(message);
    message_is_error_ = error;
}

void SamplerView::say(const audio::sampler::Result& result) {
    say(result.ok ? result.message : result.error, !result.ok);
}

void SamplerView::open_track(std::uint32_t track_id) {
    if (track_id != track_id_) {
        track_id_ = track_id;
        zone_id_ = 0;
        mode_chosen_ = false;
        view_spp_ = 0.0;
        drag_.reset();
        drag_slice_.reset();
        map_drag_ = MapDrag::None;
        say({}, false);
    }
}

void SamplerView::show(std::string_view view) noexcept {
    constexpr std::array<std::pair<std::string_view, Mode>, 3> kModes{
        {{"classic", Mode::Classic}, {"slice", Mode::Slice}, {"zones", Mode::Zones}}};
    constexpr std::array<std::pair<std::string_view, Tab>, 6> kTabs{{{"sample", Tab::Zone},
                                                                    {"envelopes", Tab::Envelopes},
                                                                    {"filter", Tab::Filter},
                                                                    {"modulation", Tab::Modulation},
                                                                    {"effects", Tab::Effects},
                                                                    {"about", Tab::About}}};
    for (const auto& [name, mode] : kModes) {
        if (view == name) {
            set_mode(mode);
        }
    }
    for (const auto& [name, tab] : kTabs) {
        if (view == name) {
            show_tab(tab);
        }
    }
}

void SamplerView::new_sampler_track() {
    const std::uint32_t id = bus_.create_track(core::TrackCategory::Instrument, "Sampler", 0x4FB3A6FF,
                                               core::kSamplerId);
    if (id != 0) {
        open_track(id);
        mode_ = Mode::Classic;
    }
}

void SamplerView::open_file_dialog() {
    struct Request {
        std::shared_ptr<DialogMailbox> mailbox;
        std::uint32_t track_id;
    };
    // SDL calls the callback exactly once (also on cancel), possibly on another thread; the mailbox
    // is shared, so a late answer is harmless even if this view is gone.
    auto* request = new Request{mailbox_, track() != nullptr ? track_id_ : 0U};
    static const SDL_DialogFileFilter kFilters[] = {
        {"Audio files", "wav;flac;mp3;ogg;oga;aif;aiff;m4a;opus"},
        {"All files", "*"},
    };
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* files, int) {
            const std::unique_ptr<Request> owned(static_cast<Request*>(userdata));
            if (files == nullptr || files[0] == nullptr) {
                return;
            }
            const std::scoped_lock lock(owned->mailbox->mutex);
            owned->mailbox->files.clear();
            for (const char* const* f = files; *f != nullptr; ++f) {
                owned->mailbox->files.emplace_back(*f);
            }
            owned->mailbox->track_id = owned->track_id;
            owned->mailbox->ready = true;
        },
        request, SDL_GetKeyboardFocus(), kFilters, 2, nullptr, mode_ == Mode::Zones);
}

void SamplerView::load_files(const std::vector<std::filesystem::path>& files) {
    if (files.empty()) {
        return;
    }
    const std::uint32_t target = track() != nullptr ? track_id_ : 0U;
    audio::sampler::Result result;
    if (files.size() > 1 || (mode_ == Mode::Zones && target != 0)) {
        result = audio::sampler::add_samples(bus_, target, files);
        if (result.ok) {
            mode_ = Mode::Zones;
            mode_chosen_ = true;
        }
    } else {
        result = audio::sampler::load_sample(bus_, target, files.front());
    }
    say(result);
    if (result.ok) {
        track_id_ = result.track_id;
        zone_id_ = result.zone_ids.empty() ? 0U : result.zone_ids.front();
        view_spp_ = 0.0;
    }
}

void SamplerView::update() {
    if (generation_ != bus_.project_generation()) { // another project: ids mean nothing there
        generation_ = bus_.project_generation();
        recorder_.cancel();
        track_id_ = 0;
        showing_ = 0;
        switched_ = 0;
        zone_id_ = 0;
        mode_chosen_ = false;
        view_spp_ = 0.0;
        peaks_.reset();
        drag_.reset();
        drag_slice_.reset();
        map_drag_ = MapDrag::None;
        release_audition();
        {
            const std::scoped_lock lock(mailbox_->mutex);
            mailbox_->files.clear();
            mailbox_->track_id = 0;
            mailbox_->ready = false;
        }
        say({}, false);
    }
    watch_instrument();
    std::vector<std::filesystem::path> files;
    std::uint32_t asked_for = 0;
    {
        const std::scoped_lock lock(mailbox_->mutex);
        if (mailbox_->ready) {
            files.swap(mailbox_->files);
            asked_for = mailbox_->track_id;
            mailbox_->ready = false;
        }
    }
    if (!files.empty() && (asked_for == 0 || bus_.model().find_track(asked_for) != nullptr)) {
        if (asked_for != 0) {
            open_track(asked_for);
        }
        load_files(files);
    }
    if (recorder_.recording() && recorder_.seconds() >= audio::sampler::kMaxRecordSeconds) {
        stop_recording();
    }
}

void SamplerView::edit_zone(const core::SampleSlotModel& zone, std::uint64_t gesture) {
    (void)bus_.set_sampler_zone(track_id_, zone, gesture);
}

void SamplerView::start_recording() {
    record_target_ = track() != nullptr ? track_id_ : 0U;
    if (record_source_ >= 10) { // resample the loop region
        const core::TransportModel& transport = bus_.model().transport;
        std::uint32_t source = 0;
        if (record_source_ > 10) {
            int index = 11;
            for (const core::TrackModel& t : bus_.model().tracks) {
                if (t.is_source() && t.track_id != record_target_ && index++ == record_source_) {
                    source = t.track_id;
                    break;
                }
            }
            if (source == 0) {
                say("The track to resample is gone", true);
                return;
            }
        }
        const audio::sampler::Result result = audio::sampler::resample(
            bus_, source, transport.loop_start_beats, transport.loop_end_beats, record_target_, directory(),
            static_cast<std::uint32_t>(std::max(8000.0, engine_.transport().sample_rate())),
            {.auto_trim = trim_take_, .detect_root = root_take_, .trim_db = audio::sampler::kRecordTrimDb});
        say(result);
        if (result.ok) {
            track_id_ = result.track_id;
            zone_id_ = 0;
            view_spp_ = 0.0;
        }
        return;
    }
    using audio::sampler::RecordSource;
    std::string error;
    const bool master = record_source_ == 9;
    const bool stereo = record_source_ == 8;
    if (!recorder_.start(master ? RecordSource::Master : RecordSource::Input,
                         record_source_ < 8 ? record_source_ : 0, stereo, &error)) {
        say(error, true);
        return;
    }
    say("Recording...", false);
}

void SamplerView::stop_recording() {
    const core::TrackModel* target = bus_.model().find_track(record_target_);
    if (target == nullptr) {
        record_target_ = track() != nullptr ? track_id_ : 0U;
    }
    const audio::sampler::Result result =
        recorder_.stop(bus_, record_target_, directory(), trim_take_, root_take_);
    say(result);
    if (result.ok) {
        track_id_ = result.track_id;
        zone_id_ = 0;
        view_spp_ = 0.0;
    }
}

void SamplerView::slice_now() {
    const core::TrackModel* t = track();
    if (t == nullptr) {
        say("Load a sample first", true);
        return;
    }
    audio::sampler::SliceRequest request = slice_;
    request.zone_id = zone_id_;
    const core::TransportModel& transport = bus_.model().transport;
    request.at_beat = transport.loop_enabled ? transport.loop_start_beats
                                             : std::floor(std::max(0.0, engine_.transport().beat_position()));
    const audio::sampler::Result result = audio::sampler::slice(bus_, track_id_, request);
    say(result);
    if (result.ok) {
        zone_id_ = 0;
        mode_ = Mode::Slice;
        mode_chosen_ = true;
    }
}

void SamplerView::audition(std::uint32_t track_id, int note, float velocity) {
    if (auditioning_ == note && auditioning_track_ == track_id) {
        return;
    }
    release_audition();
    auditioning_ = note;
    auditioning_track_ = track_id;
    engine_.submit_command(
        audio::EngineCommand::make_note_on(track_id, static_cast<std::uint8_t>(note), velocity));
}

void SamplerView::release_audition() {
    if (auditioning_ >= 0) {
        engine_.submit_command(audio::EngineCommand::make_note_off(auditioning_track_,
                                                                   static_cast<std::uint8_t>(auditioning_)));
        auditioning_ = -1;
    }
}

void SamplerView::accept_drop() {
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kDropPayload)) {
            const auto* path = static_cast<const char*>(payload->Data);
            if (path != nullptr && payload->DataSize > 1) {
                load_files({std::filesystem::path(path)});
            }
        }
        ImGui::EndDragDropTarget();
    }
}

// ---------------------------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------------------------

void SamplerView::draw_toolbar() {
    const core::TrackModel* current = track();
    ImGui::SetNextItemWidth(220.0F * ui_scale());
    if (ImGui::BeginCombo("##sampler_track", current != nullptr ? current->name.c_str() : "No sampler")) {
        for (const core::TrackModel& t : bus_.model().tracks) {
            if (t.instrument.has_value() && core::is_sampler(*t.instrument)) {
                ImGui::PushID(static_cast<int>(t.track_id));
                if (ImGui::Selectable(t.name.c_str(), t.track_id == track_id_)) {
                    open_track(t.track_id);
                }
                ImGui::PopID();
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("New sampler")) {
        new_sampler_track();
    }
    ImGui::SetItemTooltip("A new track with Baccan Sampler");
}

void SamplerView::draw_header(const core::TrackModel& t) {
    if (mode_button("Classic", mode_ == Mode::Classic)) {
        mode_ = Mode::Classic;
        mode_chosen_ = true;
    }
    ImGui::SetItemTooltip("One sample across the keyboard: start, end, loop");
    ImGui::SameLine(0.0F, 2.0F);
    if (mode_button("Slice", mode_ == Mode::Slice)) {
        mode_ = Mode::Slice;
        mode_chosen_ = true;
    }
    ImGui::SetItemTooltip("Chop a sample onto the keys");
    ImGui::SameLine(0.0F, 2.0F);
    if (mode_button("Zones", mode_ == Mode::Zones)) {
        mode_ = Mode::Zones;
        mode_chosen_ = true;
    }
    ImGui::SetItemTooltip("Many samples over keys and velocities");
    ImGui::SameLine(0.0F, 14.0F * ui_scale());
    ImGui::BeginDisabled(t.frozen);
    if (ImGui::Button(mode_ == Mode::Zones ? "Add samples..." : "Load sample...")) {
        open_file_dialog();
    }
    ImGui::EndDisabled();
    accept_drop();
    flow(150.0F * ui_scale());
    draw_preset_combo(t);
    if (t.frozen) {
        ImGui::SameLine();
        ImGui::TextDisabled("(track frozen: read only)");
    }
}

void SamplerView::draw_record_controls(const core::TrackModel& t) {
    const float scale = ui_scale();
    std::vector<std::string> sources;
    for (int i = 1; i <= static_cast<int>(audio::AudioEngine::kMaxInputs); ++i) {
        sources.push_back("Input " + std::to_string(i));
    }
    sources.emplace_back("Inputs 1+2");
    sources.emplace_back("Master (live)");
    sources.emplace_back("Resample loop: Master");
    for (const core::TrackModel& other : bus_.model().tracks) {
        if (other.is_source() && other.track_id != t.track_id) {
            sources.push_back("Resample loop: " + other.name);
        }
    }
    record_source_ = std::clamp(record_source_, 0, static_cast<int>(sources.size()) - 1);
    const bool recording = recorder_.recording();

    flow(470.0F * scale); // beside the mode buttons when the window is wide enough
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Record");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200.0F * scale);
    ImGui::BeginDisabled(recording);
    if (ImGui::BeginCombo("##record_source", sources[static_cast<std::size_t>(record_source_)].c_str())) {
        for (int i = 0; i < static_cast<int>(sources.size()); ++i) {
            if (ImGui::Selectable(sources[static_cast<std::size_t>(i)].c_str(), i == record_source_)) {
                record_source_ = i;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    const bool resampling = record_source_ >= 10;
    if (recording) {
        ImGui::PushStyleColor(ImGuiCol_Button, tokens().record);
        if (ImGui::Button("Stop##record")) {
            stop_recording();
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("Cancel##record")) {
            recorder_.cancel();
            say("Recording thrown away", false);
        }
        ImGui::SameLine();
        ImGui::Text("%.1f s", recorder_.seconds());
        ImGui::SameLine();
        const float peak = std::clamp(recorder_.live_peak(), 0.0F, 1.0F);
        const float db = peak > 0.001F ? 20.0F * std::log10(peak) : -60.0F;
        ImGui::ProgressBar((db + 60.0F) / 60.0F, ImVec2(110.0F * scale, 0.0F), "");
    } else {
        ImGui::BeginDisabled(t.frozen || engine_.is_capturing_audio());
        if (ImGui::Button(resampling ? "Resample" : "Record##start")) {
            start_recording();
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip(resampling ? "Renders the loop region into this sampler"
                                         : "Records, then loads the take into this sampler");
        flow(120.0F * scale);
        ImGui::Checkbox("Trim", &trim_take_);
        ImGui::SetItemTooltip("Start and end the zone at the sound");
        flow(120.0F * scale);
        ImGui::Checkbox("Find root", &root_take_);
        ImGui::SetItemTooltip("Set the root key from the pitch of the take");
    }
}

float SamplerView::x_of_frame(double frame) const noexcept {
    return view_spp_ > 0.0 ? wave_rect_.x + static_cast<float>((frame - view_first_) / view_spp_) : wave_rect_.x;
}

std::optional<ImVec4> SamplerView::key_rect(int note) const noexcept {
    if (note < 0 || note > 127 || keys_[static_cast<std::size_t>(note)].z <= keys_[static_cast<std::size_t>(note)].x) {
        return std::nullopt;
    }
    return keys_[static_cast<std::size_t>(note)];
}

void SamplerView::draw_empty(const core::TrackModel& t, ImVec2 size) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    wave_rect_ = {at.x, at.y, at.x + size.x, at.y + size.y};
    if (ImGui::InvisibleButton("##empty_wave", size) && !t.frozen) {
        open_file_dialog();
    }
    accept_drop();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), kLane(), 4.0F);
    const char* lines[] = {"Drop an audio file here, or click to load one.",
                           "Record from an input or the mix, or send an audio clip from the Timeline",
                           "(right-click the clip, Send to Sampler)."};
    const float line = ImGui::GetTextLineHeightWithSpacing();
    float y = at.y + 0.5F * size.y - 1.5F * line;
    dl->PushClipRect(at, ImVec2(at.x + size.x, at.y + size.y), true);
    for (const char* text : lines) {
        const float w = ImGui::CalcTextSize(text).x;
        dl->AddText(ImVec2(at.x + std::max(6.0F, 0.5F * (size.x - w)), y), kDimText(), text);
        y += line;
    }
    dl->PopClipRect();
}

void SamplerView::move_slice_boundary(const core::TrackModel& t, std::uint32_t zone_id, std::uint64_t frame) {
    // The boundary is the start of one slice and the end of the one before it in the file.
    std::vector<core::SampleSlotModel> zones = drag_zones_;
    if (core::move_slice_start(zones, zone_id, frame)) {
        (void)bus_.set_sampler_zones(t.track_id, std::move(zones), "Move Slice", std::nullopt, gesture_);
    }
}

void SamplerView::drag_marker(const core::TrackModel& t, const core::SampleSlotModel& zone) {
    const std::uint64_t frames = zone.buffer->frame_count();
    const float mouse = ImGui::GetIO().MousePos.x;
    auto frame = static_cast<std::uint64_t>(
        std::clamp(view_first_ + static_cast<double>(mouse - wave_rect_.x) * view_spp_, 0.0,
                   static_cast<double>(frames)));
    if (snap_zero_ && !ImGui::GetIO().KeyAlt) {
        const auto reach = static_cast<std::size_t>(kZeroSearchSeconds * zone.buffer->sample_rate);
        const auto near = static_cast<std::size_t>(std::max(1.0, 6.0 * view_spp_));
        frame = core::nearest_zero_crossing(*zone.buffer, static_cast<std::size_t>(frame), std::min(reach, near));
    }
    if (drag_slice_.has_value()) {
        move_slice_boundary(t, *drag_slice_, frame);
        return;
    }
    core::SampleSlotModel next = drag_origin_; // from the start of the drag, so dragging back restores
    const core::ZonePoints p = core::resolve_zone_points(next.zone, frames);
    core::SampleZone& z = next.zone;
    switch (*drag_) {
    case Marker::Start:
        z.start = std::min(frame, p.end - 1);
        break;
    case Marker::End: {
        const std::uint64_t end = std::max(frame, p.start + 1);
        z.end = end >= frames ? 0 : end;
        break;
    }
    case Marker::LoopStart:
        z.loop_start = std::clamp<std::uint64_t>(frame, p.start, p.loop_end - 1);
        break;
    case Marker::LoopEnd: {
        const std::uint64_t end = std::clamp<std::uint64_t>(frame, p.loop_start + 1, p.end);
        z.loop_end = end >= p.end ? 0 : end;
        break;
    }
    }
    edit_zone(next, gesture_);
}

void SamplerView::draw_waveform(const core::TrackModel& t, const core::SampleSlotModel& zone, ImVec2 size) {
    const float scale = ui_scale();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const ImVec2 end_corner(at.x + size.x, at.y + size.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (zone.buffer == nullptr) {
        wave_rect_ = {at.x, at.y, end_corner.x, end_corner.y};
        ImGui::InvisibleButton("##missing_wave", size);
        accept_drop();
        dl->AddRectFilled(at, end_corner, kLane(), 4.0F);
        const std::string text = "Missing audio: " + zone.audio_path;
        dl->AddText(ImVec2(at.x + 8.0F * scale, at.y + 8.0F * scale), tokens().danger, text.c_str());
        return;
    }
    const std::uint64_t frames = zone.buffer->frame_count();
    if (peaks_ == nullptr || peaks_->buffer() != zone.buffer) {
        peaks_ = std::make_unique<core::WaveformPeaks>(zone.buffer);
        view_spp_ = 0.0;
        drag_.reset();
        drag_slice_.reset();
    }
    wave_rect_ = {at.x, at.y, end_corner.x, end_corner.y};
    const double fit = static_cast<double>(frames) / std::max(1.0F, size.x);
    if (view_spp_ <= 0.0 || view_spp_ > fit) {
        view_spp_ = fit;
        view_first_ = 0.0;
    }

    ImGui::InvisibleButton("##sampler_wave", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const ImGuiIO& io = ImGui::GetIO();
    if (hovered) {
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        if (io.MouseWheel != 0.0F) {
            if (io.KeyShift) {
                view_first_ -= io.MouseWheel * 0.1 * size.x * view_spp_;
            } else {
                const double under = view_first_ + static_cast<double>(io.MousePos.x - at.x) * view_spp_;
                view_spp_ = std::clamp(view_spp_ * std::pow(0.8, static_cast<double>(io.MouseWheel)),
                                       std::min(fit, 1.0 / 16.0), fit);
                view_first_ = under - static_cast<double>(io.MousePos.x - at.x) * view_spp_;
            }
        }
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0F)) {
        view_first_ -= static_cast<double>(io.MouseDelta.x) * view_spp_;
    }
    view_first_ = std::clamp(view_first_, 0.0,
                             std::max(0.0, static_cast<double>(frames) - static_cast<double>(size.x) * view_spp_));

    // What can be grabbed: in the Slice view the slice boundaries, else the zone's own points.
    std::vector<std::pair<std::uint64_t, std::uint32_t>> slices; // start frame, zone
    if (mode_ == Mode::Slice) {
        for (const core::SampleSlotModel& s : t.instrument->samples) {
            if (s.audio_path == zone.audio_path && s.zone.key_low == s.zone.key_high) {
                slices.emplace_back(core::resolve_zone_points(s.zone, frames).start, s.slot);
            }
        }
    }
    const core::ZonePoints points = core::resolve_zone_points(zone.zone, frames);
    const bool looped = zone.zone.loop != core::ZoneLoop::Off && !zone.zone.one_shot;
    const float grab = 6.0F * scale;

    if (ImGui::IsItemActivated() && io.MouseDown[ImGuiMouseButton_Left]) {
        drag_.reset();
        drag_slice_.reset();
        const float x = io.MousePos.x;
        const bool upper = io.MousePos.y < at.y + 0.5F * size.y;
        float best = grab;
        if (mode_ == Mode::Slice) {
            for (const auto& [start, slot] : slices) {
                if (const float d = std::fabs(x_of_frame(static_cast<double>(start)) - x); d <= best) {
                    best = d;
                    drag_slice_ = slot;
                    drag_ = Marker::Start;
                }
            }
        } else {
            // The nearest point wins. Loop points are preferred in the upper half, start and end in
            // the lower, so that markers that coincide stay separable.
            float closest = grab * 2.0F;
            const auto consider = [&](Marker marker, std::uint64_t frame, bool preferred) {
                const float d = std::fabs(x_of_frame(static_cast<double>(frame)) - x);
                const float weighted = preferred ? d : d + 2.0F;
                if (d <= grab && weighted < closest) {
                    closest = weighted;
                    drag_ = marker;
                }
            };
            consider(Marker::Start, points.start, !upper);
            consider(Marker::End, points.end, !upper);
            if (looped) {
                consider(Marker::LoopStart, points.loop_start, upper);
                consider(Marker::LoopEnd, points.loop_end, upper);
            }
        }
        if (t.frozen) {
            drag_.reset();
            drag_slice_.reset();
        }
        if (drag_) {
            drag_origin_ = zone;
            drag_zones_ = t.instrument->samples;
            drag_seen_ = t.instrument->samples;
            gesture_ = kGestureTag | ++next_gesture_;
        } else { // not on a marker: play what is under the mouse
            const auto frame = static_cast<std::uint64_t>(
                std::max(0.0, view_first_ + static_cast<double>(x - at.x) * view_spp_));
            const core::SampleSlotModel* hit = &zone;
            if (mode_ == Mode::Slice) {
                for (const core::SampleSlotModel& s : t.instrument->samples) {
                    const core::ZonePoints p = core::resolve_zone_points(s.zone, frames);
                    if (s.audio_path == zone.audio_path && frame >= p.start && frame < p.end) {
                        hit = &s;
                        zone_id_ = s.slot;
                    }
                }
            }
            const int key = std::clamp<int>(hit->zone.root_key, hit->zone.key_low, hit->zone.key_high);
            audition(t.track_id, key, 0.9F);
        }
    }
    if (ImGui::IsItemActive() && drag_ && t.instrument->samples != drag_seen_) {
        // The zones changed under the drag (an MCP call, an Audio Editor edit): going on from the
        // drag's own copy would undo that change, so the drag stops here (AUDIT_2 M5).
        bus_.break_coalescing();
        drag_.reset();
        drag_slice_.reset();
        say("The zones changed during the drag: the drag stopped there", true);
    }
    if (ImGui::IsItemActive() && drag_ && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0F)) {
        drag_marker(t, zone);
        if (const core::TrackModel* now = bus_.model().find_track(t.track_id);
            now != nullptr && now->instrument.has_value()) {
            drag_seen_ = now->instrument->samples;
        }
    }
    if (ImGui::IsItemDeactivated()) {
        if (drag_) {
            bus_.break_coalescing();
        }
        drag_.reset();
        drag_slice_.reset();
        release_audition();
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        context_frame_ = view_first_ + static_cast<double>(io.MousePos.x - at.x) * view_spp_;
        ImGui::OpenPopup("##wave_menu");
    }
    accept_drop();

    // ---- Picture -------------------------------------------------------------------------------
    dl->AddRectFilled(at, end_corner, kCanvas());
    dl->PushClipRect(at, end_corner, true);
    dl->AddRectFilled(at, end_corner, kLane());
    const float middle = at.y + 0.5F * size.y;
    const float half = 0.47F * size.y;
    for (float px = 0.0F; px < size.x; px += 1.0F) {
        const double from = view_first_ + static_cast<double>(px) * view_spp_;
        if (from >= static_cast<double>(frames) || from < 0.0) {
            continue;
        }
        const auto a = static_cast<std::size_t>(from);
        const auto b = std::min<std::size_t>(frames, std::max(a + 1, static_cast<std::size_t>(from + view_spp_)));
        const auto [llo, lhi] = peaks_->range(0, a, b);
        const auto [rlo, rhi] = peaks_->range(1, a, b);
        const float lo = std::clamp(std::min(llo, rlo), -1.0F, 1.0F);
        const float hi = std::clamp(std::max(lhi, rhi), -1.0F, 1.0F);
        const float y0 = middle - hi * half;
        dl->AddRectFilled(ImVec2(at.x + px, y0), ImVec2(at.x + px + 1.0F, std::max(middle - lo * half, y0 + 1.0F)),
                          kWave());
    }
    dl->AddLine(ImVec2(at.x, middle), ImVec2(end_corner.x, middle), ink(26));

    const auto upright = [&](std::uint64_t frame, ImU32 colour, const char* label, bool top) {
        const float x = x_of_frame(static_cast<double>(frame));
        if (x < at.x - 2.0F || x > end_corner.x + 2.0F) {
            return;
        }
        const float inner = std::clamp(x, at.x + 1.0F, end_corner.x - 1.0F);
        dl->AddLine(ImVec2(inner, at.y), ImVec2(inner, end_corner.y), colour, 1.5F * scale);
        const float w = ImGui::CalcTextSize(label).x + 6.0F * scale;
        const float h = ImGui::GetTextLineHeight();
        const bool left = inner + w > end_corner.x;
        const float y = top ? at.y + 1.0F : end_corner.y - h - 1.0F;
        const float x0 = left ? inner - w : inner;
        dl->AddRectFilled(ImVec2(x0, y), ImVec2(x0 + w, y + h), colour, 2.0F);
        dl->AddText(ImVec2(x0 + 3.0F * scale, y), text_on(colour), label);
    };
    if (mode_ == Mode::Slice) {
        for (const core::SampleSlotModel& s : t.instrument->samples) {
            if (s.audio_path != zone.audio_path || s.zone.key_low != s.zone.key_high) {
                continue;
            }
            const core::ZonePoints p = core::resolve_zone_points(s.zone, frames);
            if (s.slot == zone.slot) {
                dl->AddRectFilled(ImVec2(x_of_frame(static_cast<double>(p.start)), at.y),
                                  ImVec2(x_of_frame(static_cast<double>(p.end)), end_corner.y), kLoopFill());
            }
            const std::string name = core::note_name(s.zone.key_low);
            upright(p.start, s.slot == zone.slot ? kStart() : tokens().accent, name.c_str(), false);
        }
    } else {
        const float xs = x_of_frame(static_cast<double>(points.start));
        const float xe = x_of_frame(static_cast<double>(points.end));
        if (xs > at.x) {
            dl->AddRectFilled(at, ImVec2(xs, end_corner.y), kOutside());
        }
        if (xe < end_corner.x) {
            dl->AddRectFilled(ImVec2(std::max(xe, at.x), at.y), end_corner, kOutside());
        }
        if (looped) {
            const float ls = x_of_frame(static_cast<double>(points.loop_start));
            const float le = x_of_frame(static_cast<double>(points.loop_end));
            dl->AddRectFilled(ImVec2(ls, at.y), ImVec2(le, end_corner.y), kLoopFill());
            const double xf = std::min<double>(
                {zone.zone.crossfade_ms * 0.001 * zone.buffer->sample_rate,
                 static_cast<double>(points.loop_start - points.start),
                 static_cast<double>(points.loop_end - points.loop_start)});
            if (xf >= 1.0) { // the blend at the end of the loop
                // A shaded ramp: how the lead-in to the loop start fades in over the loop's end.
                const float xx = x_of_frame(static_cast<double>(points.loop_end) - xf);
                dl->AddTriangleFilled(ImVec2(xx, end_corner.y), ImVec2(le, at.y), ImVec2(le, end_corner.y),
                                      with_alpha(tokens().info, 60.0F / 255.0F));
                dl->AddLine(ImVec2(xx, end_corner.y), ImVec2(le, at.y), kLoop(), 1.5F * scale);
            }
            upright(points.loop_start, kLoop(), "Loop", true);
            upright(points.loop_end, kLoop(), "Loop end", true);
        }
        upright(points.start, kStart(), zone.zone.reverse ? "End (reversed)" : "Start", false);
        upright(points.end, kEnd(), zone.zone.reverse ? "Start" : "End", false);
    }
    if (const audio::AudioDevice* dev = device()) {
        std::uint32_t playing = 0;
        double frame = 0.0;
        if (dev->sample_playhead(playing, frame)) {
            const core::SampleSlotModel* s = t.instrument->find_sample(playing);
            if (s != nullptr && s->audio_path == zone.audio_path) {
                const float x = x_of_frame(frame);
                dl->AddLine(ImVec2(x, at.y), ImVec2(x, end_corner.y), kPlayhead(), 1.0F);
            }
        }
    }
    dl->PopClipRect();

    if (ImGui::BeginPopup("##wave_menu")) {
        const auto here = static_cast<std::uint64_t>(std::clamp(context_frame_, 0.0, static_cast<double>(frames)));
        const auto apply = [&](auto&& change) {
            core::SampleSlotModel next = zone;
            change(next.zone, core::resolve_zone_points(next.zone, frames));
            edit_zone(next);
        };
        ImGui::BeginDisabled(t.frozen);
        if (ImGui::MenuItem("Set start here")) {
            apply([&](core::SampleZone& z, const core::ZonePoints& p) { z.start = std::min(here, p.end - 1); });
        }
        if (ImGui::MenuItem("Set end here")) {
            apply([&](core::SampleZone& z, const core::ZonePoints& p) {
                const std::uint64_t e = std::max(here, p.start + 1);
                z.end = e >= frames ? 0 : e;
            });
        }
        if (ImGui::MenuItem("Set loop start here", nullptr, false, looped)) {
            apply([&](core::SampleZone& z, const core::ZonePoints& p) {
                z.loop_start = std::clamp<std::uint64_t>(here, p.start, p.loop_end - 1);
            });
        }
        if (ImGui::MenuItem("Set loop end here", nullptr, false, looped)) {
            apply([&](core::SampleZone& z, const core::ZonePoints& p) {
                z.loop_end = std::clamp<std::uint64_t>(here, p.loop_start + 1, p.end);
            });
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Whole sample")) {
            apply([](core::SampleZone& z, const core::ZonePoints&) {
                z.start = z.end = z.loop_start = z.loop_end = 0;
            });
        }
        ImGui::EndDisabled();
        ImGui::Separator();
        ImGui::MenuItem("Snap points to zero crossings", nullptr, &snap_zero_);
        if (ImGui::MenuItem("Zoom to the region")) {
            view_spp_ = static_cast<double>(points.end - points.start) / std::max(1.0F, size.x) * 1.04;
            view_first_ = static_cast<double>(points.start) - 0.02 * view_spp_ * size.x;
        }
        if (ImGui::MenuItem("Show the whole sample")) {
            view_spp_ = 0.0;
        }
        ImGui::TextDisabled("Wheel zooms, Shift+wheel or middle drag scrolls");
        ImGui::EndPopup();
    }
}

void SamplerView::draw_zone_controls(const core::TrackModel& t, const core::SampleSlotModel& zone) {
    const float scale = ui_scale();
    core::SampleSlotModel next = zone;
    core::SampleZone& z = next.zone;
    bool changed = false;
    bool continuous = false; // a drag or slider: its steps become one undo step
    bool released = false;
    const std::uint32_t widget_zone = zone.slot;
    ImGui::PushID(static_cast<int>(widget_zone));
    ImGui::BeginDisabled(t.frozen);

    // Rows of a caption and two controls side by side.
    const float column = 66.0F * scale;
    float half = 0.0F;
    const auto row = [&](const char* caption) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", caption);
        ImGui::SameLine(column);
        half = std::clamp((ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5F,
                          56.0F * scale, 170.0F * scale);
        ImGui::SetNextItemWidth(half);
    };
    const auto second = [&] {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(half);
    };
    const auto after_drag = [&](bool moved, const char* help) {
        if (moved) {
            changed = continuous = true;
        }
        released |= ImGui::IsItemDeactivated();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", help);
        }
    };
    const auto note_drag = [&](const char* id, const char* prefix, std::uint8_t& value, const char* help) {
        int v = value;
        const std::string shown = std::string(prefix) + core::note_name(v);
        after_drag(ImGui::DragInt(id, &v, 0.25F, 0, 127, shown.c_str()), help);
        value = static_cast<std::uint8_t>(std::clamp(v, 0, 127));
    };
    const auto byte_drag = [&](const char* id, std::uint8_t& value, int low, int high, const char* format,
                               const char* help) {
        int v = value;
        after_drag(ImGui::DragInt(id, &v, 0.25F, low, high, format, ImGuiSliderFlags_AlwaysClamp), help);
        value = static_cast<std::uint8_t>(std::clamp(v, low, high));
    };
    constexpr ImGuiSliderFlags kClamp = ImGuiSliderFlags_AlwaysClamp;

    row("Pitch");
    note_drag("##root", "root ", z.root_key, "The key that plays the sample at its own pitch");
    second();
    after_drag(ImGui::DragFloat("##tune", &z.tune_cents, 1.0F, -core::kZoneMaxTuneCents, core::kZoneMaxTuneCents,
                                "tune %+.0f ct", kClamp),
               "Fine tuning of this sample");
    row("Level");
    after_drag(ImGui::DragFloat("##gain", &z.gain_db, 0.1F, core::kZoneMinGainDb, core::kZoneMaxGainDb,
                                "%+.1f dB", kClamp),
               "Level of this zone");
    second();
    after_drag(ImGui::DragFloat("##pan", &z.pan, 0.01F, -1.0F, 1.0F, "pan %+.2f", kClamp), "Left to right");

    row("Loop");
    const char* loops[] = {"Off", "Forward", "Until release"};
    int loop = static_cast<int>(z.loop);
    if (ImGui::Combo("##loop", &loop, loops, 3)) {
        z.loop = static_cast<core::ZoneLoop>(loop);
        changed = true;
    }
    second();
    ImGui::BeginDisabled(z.loop == core::ZoneLoop::Off);
    after_drag(ImGui::DragFloat("##xfade", &z.crossfade_ms, 0.5F, 0.0F, core::kZoneMaxCrossfadeMs,
                                "fade %.0f ms", kClamp),
               "Crossfade at the loop point");
    ImGui::EndDisabled();

    row("Keys");
    note_drag("##klo", "from ", z.key_low, "Lowest key of the zone");
    second();
    note_drag("##khi", "to ", z.key_high, "Highest key of the zone");
    row("Velocity");
    byte_drag("##vlo", z.velocity_low, 1, 127, "from %d", "Softest velocity that plays the zone");
    second();
    byte_drag("##vhi", z.velocity_high, 1, 127, "to %d", "Hardest velocity that plays the zone");
    row("Groups");
    byte_drag("##choke", z.choke_group, 0, 32, z.choke_group == 0 ? "no choke" : "choke %d",
              "A new note of a choke group cuts the notes of that group");
    second();
    byte_drag("##rr", z.rr_group, 0, 32, z.rr_group == 0 ? "no turns" : "turns %d",
              "Round robin: zones of a group that match a note take turns");

    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Play");
    ImGui::SameLine(column);
    changed |= ImGui::Checkbox("One-shot", &z.one_shot);
    ImGui::SetItemTooltip("Plays to the end whatever the note length (no loop)");
    flow(100.0F * scale);
    changed |= ImGui::Checkbox("Reverse", &z.reverse);
    flow(110.0F * scale);
    changed |= ImGui::Checkbox("Key track", &z.key_track);
    ImGui::SetItemTooltip("Off: every key plays at the root pitch");

    // An end dragged past the other pushes it along.
    if (z.key_low > z.key_high) {
        if (z.key_low != zone.zone.key_low) {
            z.key_high = z.key_low;
        } else {
            z.key_low = z.key_high;
        }
    }
    if (z.velocity_low > z.velocity_high) {
        if (z.velocity_low != zone.zone.velocity_low) {
            z.velocity_high = z.velocity_low;
        } else {
            z.velocity_low = z.velocity_high;
        }
    }

    ImGui::Dummy(ImVec2(0.0F, 2.0F * scale));
    if (ImGui::Button("Edit audio...") && open_audio_editor_) {
        open_audio_editor_(t.track_id, zone.slot);
    }
    ImGui::SetItemTooltip("Open the sample in the Audio Editor: cut, fades, level, reverse...");
    flow(110.0F * scale);
    ImGui::BeginDisabled(zone.buffer == nullptr);
    if (ImGui::Button("Auto trim")) {
        core::SampleSlotModel trimmed = zone;
        if (core::auto_trim_zone(trimmed)) {
            edit_zone(trimmed);
        } else {
            say("The sample is silent: nothing to trim", true);
        }
    }
    ImGui::SetItemTooltip("Start and end at the sound (the file is not touched)");
    flow(110.0F * scale);
    if (ImGui::Button("Detect root")) {
        core::SampleSlotModel tuned = zone;
        if (core::apply_detected_root(tuned) || core::apply_root_from_file(tuned)) {
            edit_zone(tuned);
            say("Root " + core::note_name(tuned.zone.root_key), false);
        } else {
            say("No stable pitch in this sample", true);
        }
    }
    ImGui::SetItemTooltip("Set root key and tune from the pitch of the sample, or from what the file says");
    ImGui::EndDisabled();
    flow(120.0F * scale);
    if (ImGui::Button("Remove zone")) {
        (void)bus_.remove_sampler_zone(t.track_id, zone.slot);
    }
    ImGui::EndDisabled();
    ImGui::PopID();

    if (changed) {
        const std::uint64_t gesture = continuous ? kGestureTag | 0x800000ULL | (t.track_id << 10U) | widget_zone : 0U;
        edit_zone(next, gesture);
    }
    if (released) {
        bus_.break_coalescing();
    }
}

void SamplerView::draw_slice_controls(const core::TrackModel& t) {
    const float scale = ui_scale();
    const float narrow = 80.0F * scale;
    ImGui::BeginDisabled(t.frozen || t.instrument->samples.empty());
    ImGui::Dummy(ImVec2(0.0F, 0.0F));
    field("Cut at", 120.0F * scale);
    const char* methods[] = {"Transients", "Beats", "Equal parts"};
    int method = static_cast<int>(slice_.slicing.method);
    if (ImGui::Combo("##method", &method, methods, 3)) {
        slice_.slicing.method = static_cast<core::SliceMethod>(method);
    }
    if (slice_.slicing.method == core::SliceMethod::Transients) {
        field("Sensitivity", 120.0F * scale);
        auto s = static_cast<float>(slice_.slicing.sensitivity);
        if (ImGui::SliderFloat("##sens", &s, 0.0F, 1.0F, "%.2f")) {
            slice_.slicing.sensitivity = s;
        }
    } else if (slice_.slicing.method == core::SliceMethod::Beats) {
        field("Sample BPM", narrow);
        auto bpm = static_cast<float>(slice_.slicing.bpm);
        if (ImGui::DragFloat("##bpm", &bpm, 0.25F, 0.0F, 999.0F, bpm > 0.0F ? "%.1f" : "project",
                             ImGuiSliderFlags_AlwaysClamp)) {
            slice_.slicing.bpm = bpm >= 20.0F ? bpm : 0.0;
        }
        field("Slice every", 110.0F * scale);
        constexpr double kDivisions[] = {4.0, 2.0, 1.0, 0.5, 0.25, 0.125};
        const char* names[] = {"1 bar (4 beats)", "2 beats", "Beat", "1/8", "1/16", "1/32"};
        int division = 2;
        for (int i = 0; i < 6; ++i) {
            if (std::fabs(slice_.slicing.beats_per_slice - kDivisions[i]) < 1e-9) {
                division = i;
            }
        }
        if (ImGui::Combo("##division", &division, names, 6)) {
            slice_.slicing.beats_per_slice = kDivisions[division];
        }
    } else {
        field("Parts", narrow);
        ImGui::DragInt("##parts", &slice_.slicing.count, 0.25F, 2, 92, "%d", ImGuiSliderFlags_AlwaysClamp);
    }
    field("First key", narrow);
    {
        int key = slice_.zones.base_key;
        const std::string name = core::note_name(key);
        if (ImGui::DragInt("##basekey", &key, 0.25F, 0, 120, name.c_str(), ImGuiSliderFlags_AlwaysClamp)) {
            slice_.zones.base_key = key;
        }
    }
    flow(100.0F * scale);
    ImGui::Checkbox("One-shot", &slice_.zones.one_shot);
    flow(130.0F * scale);
    ImGui::Checkbox("Cut each other", &slice_.zones.cut_self);
    ImGui::SetItemTooltip("A new slice stops the one still sounding");
    flow(110.0F * scale);
    ImGui::Checkbox("Write MIDI", &slice_.write_midi);
    ImGui::SetItemTooltip("Also write a MIDI clip that plays the slices in order, at the loop start or the playhead");
    if (slice_.write_midi) {
        field("Clip tempo", narrow);
        auto bpm = static_cast<float>(slice_.source_bpm);
        if (ImGui::DragFloat("##sourcebpm", &bpm, 0.25F, 0.0F, 999.0F, bpm > 0.0F ? "%.1f" : "auto",
                             ImGuiSliderFlags_AlwaysClamp)) {
            slice_.source_bpm = bpm >= 20.0F ? bpm : 0.0;
        }
        ImGui::SetItemTooltip("The tempo of the sample: the clip then follows the project tempo. Auto: the notes "
                              "fall where the slices are at the project tempo");
    }
    flow(90.0F * scale);
    ImGui::PushStyleColor(ImGuiCol_Button, tokens().accent_lo);
    if (ImGui::Button("Slice")) {
        slice_now();
    }
    slice_rect_ = item_rect();
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    if (core::sampler_layout(*t.instrument) == core::SamplerLayout::Slices) {
        ImGui::SameLine();
        ImGui::TextDisabled("%zu slices", t.instrument->samples.size());
    }
}

void SamplerView::draw_zone_map(const core::TrackModel& t, ImVec2 size) {
    const float scale = ui_scale();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const ImVec2 corner(at.x + size.x, at.y + size.y);
    map_rect_ = {at.x, at.y, corner.x, corner.y};
    ImGui::InvisibleButton("##zone_map", size);
    if (map_drag_ == MapDrag::None && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_Stationary)) {
        ImGui::SetTooltip("Keys across, velocity up. Drag a zone or its edges.");
    }
    accept_drop();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const float key_w = size.x / 128.0F;
    const float vel_h = size.y / 127.0F;
    const auto rect_of = [&](const core::SampleZone& z) {
        return ImVec4(at.x + z.key_low * key_w, at.y + (127 - z.velocity_high) * vel_h,
                      at.x + (z.key_high + 1) * key_w, at.y + (128 - z.velocity_low) * vel_h);
    };
    const float grab = 5.0F * scale;

    if (ImGui::IsItemActivated()) {
        map_drag_ = MapDrag::None;
        const ImVec2 m = io.MousePos;
        const core::SampleSlotModel* hit = nullptr;
        // The selected zone first, so that overlapping zones can still be dragged once chosen.
        const auto contains = [&](const core::SampleSlotModel& s) {
            const ImVec4 r = rect_of(s.zone);
            return m.x >= r.x - grab && m.x <= r.z + grab && m.y >= r.y - grab && m.y <= r.w + grab;
        };
        if (const core::SampleSlotModel* chosen = t.instrument->find_sample(zone_id_);
            chosen != nullptr && contains(*chosen)) {
            hit = chosen;
        } else {
            for (const core::SampleSlotModel& s : t.instrument->samples) {
                const ImVec4 r = rect_of(s.zone);
                if (m.x >= r.x && m.x <= r.z && m.y >= r.y && m.y <= r.w) {
                    hit = &s;
                }
            }
        }
        if (hit != nullptr) {
            zone_id_ = hit->slot;
            const ImVec4 r = rect_of(hit->zone);
            const float margin_x = std::min(grab, 0.3F * (r.z - r.x));
            const float margin_y = std::min(grab, 0.3F * (r.w - r.y));
            map_drag_ = m.x <= r.x + margin_x   ? MapDrag::Low
                        : m.x >= r.z - margin_x ? MapDrag::High
                        : m.y <= r.y + margin_y ? MapDrag::Top
                        : m.y >= r.w - margin_y ? MapDrag::Bottom
                                                : MapDrag::Move;
            if (t.frozen) {
                map_drag_ = MapDrag::None;
            }
            map_origin_ = *hit;
            map_grab_ = m;
            gesture_ = kGestureTag | ++next_gesture_;
        }
        const int key = std::clamp(static_cast<int>((m.x - at.x) / key_w), 0, 127);
        const int vel = std::clamp(127 - static_cast<int>((m.y - at.y) / vel_h), 1, 127);
        audition(t.track_id, key, static_cast<float>(vel) / 127.0F); // hear what plays there
    }
    if (ImGui::IsItemActive() && map_drag_ != MapDrag::None && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2.0F)) {
        core::SampleSlotModel next = map_origin_;
        core::SampleZone& z = next.zone;
        const core::SampleZone& o = map_origin_.zone;
        const int dk = static_cast<int>(std::lround((io.MousePos.x - map_grab_.x) / key_w));
        const int dv = -static_cast<int>(std::lround((io.MousePos.y - map_grab_.y) / vel_h));
        const auto byte = [](int v, int low, int high) {
            return static_cast<std::uint8_t>(std::clamp(v, low, high));
        };
        switch (map_drag_) {
        case MapDrag::Low: z.key_low = byte(o.key_low + dk, 0, o.key_high); break;
        case MapDrag::High: z.key_high = byte(o.key_high + dk, o.key_low, 127); break;
        case MapDrag::Top: z.velocity_high = byte(o.velocity_high + dv, o.velocity_low, 127); break;
        case MapDrag::Bottom: z.velocity_low = byte(o.velocity_low + dv, 1, o.velocity_high); break;
        case MapDrag::Move: { // keys and root move together: the sample keeps its relation to them
            const int shift = std::clamp(dk, -static_cast<int>(o.key_low), 127 - static_cast<int>(o.key_high));
            z.key_low = byte(o.key_low + shift, 0, 127);
            z.key_high = byte(o.key_high + shift, 0, 127);
            z.root_key = byte(o.root_key + shift, 0, 127);
            break;
        }
        case MapDrag::None: break;
        }
        edit_zone(next, gesture_);
    }
    if (ImGui::IsItemDeactivated()) {
        if (map_drag_ != MapDrag::None) {
            bus_.break_coalescing();
        }
        map_drag_ = MapDrag::None;
        release_audition();
    }

    dl->AddRectFilled(at, corner, kLane());
    dl->PushClipRect(at, corner, true);
    for (int key = 0; key < 128; ++key) {
        if (black_key(key)) {
            dl->AddRectFilled(ImVec2(at.x + key * key_w, at.y), ImVec2(at.x + (key + 1) * key_w, corner.y),
                              tokens().shadow);
        }
        if (key % 12 == 0) {
            dl->AddLine(ImVec2(at.x + key * key_w, at.y), ImVec2(at.x + key * key_w, corner.y),
                        ink(30));
            const std::string name = core::note_name(key);
            dl->AddText(ImVec2(at.x + key * key_w + 2.0F, corner.y - ImGui::GetTextLineHeight()), kDimText(),
                        name.c_str());
        }
    }
    for (const core::SampleSlotModel& s : t.instrument->samples) {
        const ImVec4 r = rect_of(s.zone);
        const bool chosen = s.slot == zone_id_;
        const ImU32 fill = s.missing()  ? with_alpha(tokens().danger, 50.0F / 255.0F)
                           : chosen     ? with_alpha(tokens().accent, 110.0F / 255.0F)
                                        : with_alpha(tokens().accent, 45.0F / 255.0F);
        dl->AddRectFilled(ImVec2(r.x, r.y), ImVec2(r.z, r.w), fill);
        dl->AddRect(ImVec2(r.x, r.y), ImVec2(r.z, r.w), chosen ? tokens().accent : tokens().accent_lo, 0.0F,
                    chosen ? 2.0F * scale : 1.0F);
        if (r.z - r.x > 24.0F * scale && r.w - r.y > ImGui::GetTextLineHeight()) {
            dl->PushClipRect(ImVec2(r.x, r.y), ImVec2(r.z, r.w), true);
            dl->AddText(ImVec2(r.x + 3.0F * scale, r.y + 1.0F), kText(), s.name.c_str());
            dl->PopClipRect();
        }
        const float root_x = at.x + (s.zone.root_key + 0.5F) * key_w;
        if (chosen) {
            dl->AddLine(ImVec2(root_x, r.y), ImVec2(root_x, r.w), kStart(), 1.0F);
        }
    }
    dl->PopClipRect();
}

void SamplerView::draw_keyboard(const core::TrackModel& t, ImVec2 size) {
    const float scale = ui_scale();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    keys_.fill(ImVec4(0.0F, 0.0F, 0.0F, 0.0F));
    // As many octaves as fit, around the keys in use.
    const int octaves = std::clamp(static_cast<int>(size.x / (7.0F * 15.0F * scale)), 2, 10);
    const core::SampleSlotModel* chosen = t.instrument->find_sample(zone_id_);
    const int focus = mode_ == Mode::Slice ? slice_.zones.base_key + octaves * 6 - 6
                      : chosen != nullptr  ? chosen->zone.root_key
                                           : 60;
    first_octave_key_ = std::clamp((focus / 12 - octaves / 2) * 12, 0, 12 * std::max(0, 10 - octaves));
    const float white_w = size.x / static_cast<float>(octaves * 7);
    const auto mapped = [&](int note) {
        return std::ranges::any_of(t.instrument->samples, [note](const core::SampleSlotModel& s) {
            return note >= s.zone.key_low && note <= s.zone.key_high;
        });
    };
    int white = 0;
    for (int note = first_octave_key_; note < std::min(128, first_octave_key_ + octaves * 12); ++note) {
        if (black_key(note)) {
            const float x = at.x + static_cast<float>(white) * white_w - 0.3F * white_w;
            keys_[static_cast<std::size_t>(note)] = {x, at.y, x + 0.6F * white_w, at.y + 0.6F * size.y};
        } else {
            const float x = at.x + static_cast<float>(white) * white_w;
            keys_[static_cast<std::size_t>(note)] = {x, at.y, x + white_w, at.y + size.y};
            ++white;
        }
    }
    ImGui::InvisibleButton("##keys", size);
    if (ImGui::IsItemActive()) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        int under = -1;
        for (const bool black : {true, false}) { // black keys lie on top
            for (int note = 0; note < 128 && under < 0; ++note) {
                const ImVec4& r = keys_[static_cast<std::size_t>(note)];
                if (black_key(note) == black && r.z > r.x && m.x >= r.x && m.x < r.z && m.y >= r.y && m.y < r.w) {
                    under = note;
                }
            }
        }
        if (under >= 0) {
            const ImVec4& r = keys_[static_cast<std::size_t>(under)];
            const float velocity = std::clamp(0.2F + 0.8F * (m.y - r.y) / std::max(1.0F, r.w - r.y), 0.05F, 1.0F);
            audition(t.track_id, under, velocity);
            // Playing a key shows its zone.
            if (const core::SampleSlotModel* current = t.instrument->find_sample(zone_id_);
                current == nullptr || under < current->zone.key_low || under > current->zone.key_high) {
                for (const core::SampleSlotModel& s : t.instrument->samples) {
                    if (under >= s.zone.key_low && under <= s.zone.key_high) {
                        zone_id_ = s.slot;
                        break;
                    }
                }
            }
        }
    }
    if (ImGui::IsItemDeactivated()) {
        release_audition();
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (const bool black : {false, true}) {
        for (int note = 0; note < 128; ++note) {
            const ImVec4& r = keys_[static_cast<std::size_t>(note)];
            if (black_key(note) != black || r.z <= r.x) {
                continue;
            }
            ImU32 colour = black ? tokens().key_black : tokens().key_white;
            if (mapped(note)) {
                colour = black ? mix(tokens().key_black, tokens().accent, 0.45F) : mix(tokens().key_white, tokens().accent, 0.4F);
            }
            if (chosen != nullptr && note == chosen->zone.root_key) {
                colour = black ? mix(tokens().key_black, kStart(), 0.55F) : kStart();
            }
            if (auditioning_ == note) {
                colour = tokens().accent;
            }
            dl->AddRectFilled(ImVec2(r.x, r.y), ImVec2(r.z - 1.0F, r.w), colour, 2.0F);
            if (!black && note % 12 == 0) {
                const std::string name = core::note_name(note);
                dl->AddText(ImVec2(r.x + 2.0F, r.w - ImGui::GetTextLineHeight()), text_on(colour),
                            name.c_str());
            }
        }
    }
}

void SamplerView::draw() {
    watch_instrument(); // the instrument may have been swapped earlier in this frame
    if (switched_ != 0) {
        return; // before another sampler is taken up
    }
    const core::TrackModel* t = track();
    if (t == nullptr) { // the chosen track is gone: take the first sampler
        for (const core::TrackModel& other : bus_.model().tracks) {
            if (other.instrument.has_value() && core::is_sampler(*other.instrument)) {
                open_track(other.track_id);
                t = track();
                break;
            }
        }
    }
    if (t == nullptr) {
        keys_.fill(ImVec4(0.0F, 0.0F, 0.0F, 0.0F));
        ImGui::TextWrapped("Baccan Sampler turns any recording into an instrument.");
        if (ImGui::Button("New sampler track")) {
            new_sampler_track();
        }
        ImGui::SameLine();
        if (ImGui::Button("Load a sample...")) {
            open_file_dialog();
        }
        const ImVec2 room = ImGui::GetContentRegionAvail();
        const ImVec2 size(std::max(80.0F, room.x), std::max(60.0F, room.y - 4.0F));
        ImGui::InvisibleButton("##nothing", size);
        accept_drop();
        if (!message_.empty()) {
            ImGui::TextColored(message_is_error_ ? kError() : kGood(), "%s", message_.c_str());
        }
        return;
    }
    showing_ = t->track_id;
    // Copies: the widgets below replace the model while it is being drawn.
    const core::TrackModel snapshot = *t;
    const std::vector<core::SampleSlotModel>& zones = snapshot.instrument->samples;
    if (!mode_chosen_) {
        const core::SamplerLayout layout = core::sampler_layout(*snapshot.instrument);
        mode_ = layout == core::SamplerLayout::Zones    ? Mode::Zones
                : layout == core::SamplerLayout::Slices ? Mode::Slice
                                                        : Mode::Classic;
    }
    if (!zones.empty() && snapshot.instrument->find_sample(zone_id_) == nullptr) {
        zone_id_ = zones.front().slot;
    }
    draw_header(snapshot);
    draw_record_controls(snapshot);

    const float scale = ui_scale();
    const ImVec2 room = ImGui::GetContentRegionAvail();
    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    // The status line takes room only when there is something to say.
    const float line = message_.empty() ? 0.0F : ImGui::GetTextLineHeightWithSpacing();
    const bool low = room.y < 520.0F * scale; // docked in a corner: give the sections the room
    const float keyboard = std::clamp(room.y * 0.09F, 28.0F * scale, 64.0F * scale);
    const float wave = std::clamp(room.y * (low ? 0.27F : 0.38F), 68.0F * scale, 380.0F * scale);
    const float width = std::max(80.0F, room.x);
    const core::SampleSlotModel* zone = snapshot.instrument->find_sample(zone_id_);
    if (zone == nullptr) {
        draw_empty(snapshot, ImVec2(width, wave));
        ImGui::Dummy(ImVec2(0.0F, 0.0F));
    } else {
        const core::SampleSlotModel chosen = *zone;
        draw_waveform(snapshot, chosen, ImVec2(width, wave));
        draw_sample_line(chosen);
    }

    // Wide: the zone beside the sound sections. Narrow: one row of tabs for everything.
    // Never smaller than a usable section: in a tiny window the whole panel scrolls instead.
    const float below = std::max(190.0F * scale, ImGui::GetContentRegionAvail().y - keyboard - line - 2.0F * spacing);
    wide_ = width >= 900.0F * scale;
    if (wide_) {
        const float left = std::floor(width * 0.42F);
        if (ImGui::BeginChild("##zone_column", ImVec2(left, below), ImGuiChildFlags_Borders)) {
            if (const core::TrackModel* now = track()) {
                const core::TrackModel copy = *now;
                draw_zone_section(copy, ImGui::GetContentRegionAvail().y);
            }
        }
        ImGui::EndChild();
        ImGui::SameLine();
    }
    if (ImGui::BeginChild("##sound_column", ImVec2(0.0F, below), ImGuiChildFlags_Borders)) {
        draw_tabs(ImGui::GetContentRegionAvail().y);
    }
    ImGui::EndChild();

    if (const core::TrackModel* last = track()) {
        const core::TrackModel latest = *last;
        draw_keyboard(latest, ImVec2(width, keyboard));
    }
    if (!message_.empty()) {
        ImGui::TextColored(message_is_error_ ? kError() : kGood(), "%s", message_.c_str());
        ImGui::SetItemTooltip("%s", message_.c_str());
    }
}

void SamplerView::draw_sample_line(const core::SampleSlotModel& zone) {
    std::string text = zone.name;
    if (zone.buffer != nullptr) {
        text += "   " + seconds_text(zone.buffer->frame_count(), zone.buffer->sample_rate) + "   " +
                std::to_string(zone.buffer->sample_rate) + " Hz";
    }
    if (!zone.credit.author.empty()) {
        text += "   by " + zone.credit.author;
    }
    if (!zone.credit.licence.empty()) {
        text += "  (" + zone.credit.licence + ")";
    }
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy(ImVec2(width, ImGui::GetTextLineHeight()));
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s\n%s", zone.audio_path.c_str(),
                          zone.credit.source.empty() ? "No credit recorded: see About" : zone.credit.source.c_str());
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(at, ImVec2(at.x + width, at.y + ImGui::GetTextLineHeight()), true);
    dl->AddText(at, kDimText(), text.c_str());
    dl->PopClipRect();
}

void SamplerView::draw_zone_section(const core::TrackModel& t, float height) {
    const float scale = ui_scale();
    if (mode_ == Mode::Slice) {
        ImGui::SeparatorText("Slice");
        draw_slice_controls(t);
    }
    if (mode_ == Mode::Zones) {
        draw_zone_map(t, ImVec2(ImGui::GetContentRegionAvail().x,
                                std::clamp(height * 0.55F, 80.0F * scale, 240.0F * scale)));
        ImGui::BeginDisabled(t.frozen || t.instrument->samples.empty());
        if (ImGui::Button("Spread keys")) {
            std::vector<core::SampleSlotModel> spread = t.instrument->samples;
            core::spread_key_ranges(spread);
            (void)bus_.set_sampler_zones(t.track_id, std::move(spread), "Spread Key Ranges");
        }
        ImGui::SetItemTooltip("Give every zone the keys half way to the neighbouring root keys");
        ImGui::SameLine();
        if (ImGui::Button("Clear all")) {
            (void)bus_.set_sampler_zones(t.track_id, {}, "Clear Sampler");
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("%zu zones", t.instrument->samples.size());
    }
    if (const core::TrackModel* now = track()) { // the controls above may have changed it
        const core::TrackModel latest = *now;
        if (const core::SampleSlotModel* selected = latest.instrument->find_sample(zone_id_)) {
            ImGui::SeparatorText(mode_ == Mode::Classic ? "Sample" : "Selected zone");
            const core::SampleSlotModel copy = *selected;
            draw_zone_controls(latest, copy);
        } else {
            ImGui::TextDisabled("No sample yet.");
        }
    }
}

void SamplerView::draw_tabs(float height) {
    if (!ImGui::BeginTabBar("##sampler_tabs", ImGuiTabBarFlags_FittingPolicyScroll)) {
        return;
    }
    if (wide_ && wanted_tab_ == Tab::Zone) {
        wanted_tab_.reset();
    }
    const auto tab = [&](Tab which, const char* label, auto&& body) {
        const ImGuiTabItemFlags flags = wanted_tab_ == which ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        if (ImGui::BeginTabItem(label, nullptr, flags)) {
            if (wanted_tab_ == which) {
                wanted_tab_.reset();
            }
            tab_ = which;
            if (ImGui::BeginChild("##tab_body")) {
                if (const core::TrackModel* now = track()) {
                    const core::TrackModel copy = *now;
                    body(copy);
                }
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
    };
    if (!wide_) {
        tab(Tab::Zone, mode_ == Mode::Slice ? "Slice" : mode_ == Mode::Zones ? "Zones" : "Sample",
            [&](const core::TrackModel& t) { draw_zone_section(t, height); });
    }
    tab(Tab::Envelopes, "Envelopes", [&](const core::TrackModel& t) { draw_envelopes_tab(t); });
    tab(Tab::Filter, "Filter", [&](const core::TrackModel& t) { draw_filter_tab(t); });
    tab(Tab::Modulation, "Mod", [&](const core::TrackModel& t) { draw_modulation_tab(t); });
    tab(Tab::Effects, "Effects", [&](const core::TrackModel& t) { draw_effects_tab(t); });
    tab(Tab::About, "About", [&](const core::TrackModel& t) { draw_about_tab(t); });
    ImGui::EndTabBar();
}

} // namespace baccan::ui
