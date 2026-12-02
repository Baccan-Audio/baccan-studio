#include "ui/panels/drum_pad_view.hpp"
#include "ui/icons.hpp"
#include "ui/kit.hpp"

#include "core/sample_processing.hpp"
#include "ui/theme.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

namespace baccan::ui::panels {
namespace {

constexpr float kAuditionVelocity = 0.85F;

/// `text` cut with an ellipsis so that it is at most `width` pixels wide.
std::string elide(const std::string& text, float width) {
    if (ImGui::CalcTextSize(text.c_str()).x <= width) {
        return text;
    }
    std::string out = text;
    while (!out.empty()) {
        // drop one whole UTF-8 sequence
        while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0U) == 0x80U) {
            out.pop_back();
        }
        if (!out.empty()) {
            out.pop_back();
        }
        const std::string candidate = out + "...";
        if (ImGui::CalcTextSize(candidate.c_str()).x <= width) {
            return candidate;
        }
    }
    return "...";
}

} // namespace

DrumPadView::DrumPadView(audio::AudioEngine& engine, core::CommandBus& command_bus)
    : engine_(engine)
    , bus_(command_bus) {
}

void DrumPadView::open_file_dialog(std::uint32_t track_id, std::uint32_t pad) {
    const core::TrackModel* track = bus_.model().find_track(track_id);
    if (track == nullptr || !track->instrument.has_value()) {
        return;
    }
    struct Request {
        std::shared_ptr<DialogMailbox> mailbox;
        DialogMailbox::Answer answer;
    };
    // SDL calls the callback exactly once (also on cancel); it owns the request from then on. The
    // mailbox is shared, so a late answer is harmless even if this view is gone.
    auto* request = new Request{mailbox_, {track_id, track->instrument->instance_id, pad, {}}};
    static const SDL_DialogFileFilter kFilters[] = {
        {"Audio files", "wav;flac;mp3;ogg;oga;aif;aiff;m4a;opus"},
        {"All files", "*"},
    };
    SDL_ShowOpenFileDialog(
        [](void* userdata, const char* const* files, int) {
            const std::unique_ptr<Request> owned(static_cast<Request*>(userdata));
            if (files != nullptr && files[0] != nullptr) {
                const std::scoped_lock lock(owned->mailbox->mutex);
                owned->answer.file = std::filesystem::path(files[0]);
                owned->mailbox->answer = owned->answer;
            }
        },
        request, SDL_GetKeyboardFocus(), kFilters, 2, nullptr, false);
}

void DrumPadView::poll() {
    std::optional<DialogMailbox::Answer> answer;
    {
        const std::scoped_lock lock(mailbox_->mutex);
        answer.swap(mailbox_->answer);
    }
    if (!answer.has_value()) {
        return;
    }
    const core::TrackModel* track = bus_.model().find_track(answer->track_id);
    if (track == nullptr || !track->instrument.has_value() ||
        track->instrument->instance_id != answer->instance_id) {
        return; // the drum machine the dialog was opened for is gone
    }
    load_file(answer->track_id, answer->pad, answer->file);
}

void DrumPadView::load_file(std::uint32_t track_id, std::uint32_t pad,
                            const std::filesystem::path& file) {
    error_.clear();
    error_track_ = track_id;
    core::SampleSlotModel sample = core::make_sample_slot(pad, file, new_sample_processing_);
    if (sample.missing()) {
        error_ = "Cannot read audio from " + file.filename().string();
        return;
    }
    if (!bus_.set_sample_slot(track_id, std::move(sample))) {
        error_ = "The sample could not be loaded (is the track frozen?)";
        return;
    }
    selected_pad_ = pad;
}

void DrumPadView::reprocess(std::uint32_t track_id, const core::SampleSlotModel& sample,
                            const core::SampleProcessing& processing) {
    core::SampleSlotModel next = sample;
    next.processing = processing;
    next.buffer = core::process_sample(next.source, processing);
    error_.clear();
    error_track_ = track_id;
    if (!bus_.set_sample_slot(track_id, std::move(next))) {
        error_ = "The sample could not be changed (is the track frozen?)";
    }
}

void DrumPadView::audition_button(std::uint32_t track_id, std::uint8_t key) {
    // Called right after the button: the pad sounds when pressed, through the track's own chain.
    if (ImGui::IsItemActivated()) {
        engine_.submit_command(audio::EngineCommand::make_note_on(track_id, key, kAuditionVelocity));
    }
    if (ImGui::IsItemDeactivated()) {
        engine_.submit_command(audio::EngineCommand::make_note_off(track_id, key));
    }
}

void DrumPadView::draw_credit(std::uint32_t track_id, const core::SampleSlotModel& sample, bool frozen) {
    const core::SampleCredit& credit = sample.credit;
    ImGui::BeginDisabled(frozen);
    if (ImGui::SmallButton("Credit...")) {
        std::snprintf(credit_author_.data(), credit_author_.size(), "%s", credit.author.c_str());
        std::snprintf(credit_source_.data(), credit_source_.size(), "%s", credit.source.c_str());
        std::snprintf(credit_licence_.data(), credit_licence_.size(), "%s", credit.licence.c_str());
        ImGui::OpenPopup("##pad_credit");
    }
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("##pad_credit")) {
        ImGui::TextDisabled("About this sound");
        const float width = 260.0F * ImGui::GetStyle().FontScaleDpi;
        ImGui::SetNextItemWidth(width);
        ImGui::InputTextWithHint("Author", "Who made the sound", credit_author_.data(), credit_author_.size());
        ImGui::SetNextItemWidth(width);
        ImGui::InputTextWithHint("Source", "Web address or collection", credit_source_.data(),
                                 credit_source_.size());
        ImGui::SetNextItemWidth(width);
        ImGui::InputTextWithHint("Licence", "For example CC0 1.0", credit_licence_.data(), credit_licence_.size());
        if (ImGui::Button("Save")) {
            (void)bus_.set_sample_credits(track_id, {sample.slot},
                                          {credit_author_.data(), credit_source_.data(), credit_licence_.data()});
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (credit.empty()) {
        ImGui::TextDisabled("no credit recorded");
    } else {
        ImGui::TextDisabled("by %s%s%s", credit.author.empty() ? "unknown author" : credit.author.c_str(),
                            credit.licence.empty() ? "" : ", ", credit.licence.c_str());
        if (ImGui::IsItemHovered() && !credit.source.empty()) {
            ImGui::SetTooltip("%s", credit.source.c_str());
        }
    }
}

void DrumPadView::draw(std::uint32_t track_id, audio::AudioDevice& device,
                       const std::function<void(const audio::ParamInfo&)>& draw_knob) {
    poll();
    const core::TrackModel* track = bus_.model().find_track(track_id);
    if (track == nullptr || !track->instrument.has_value() ||
        !core::has_drum_sample_slots(*track->instrument)) {
        return;
    }
    // Copies: loading or clearing below replaces the model.
    const core::DeviceInstanceModel model = *track->instrument;
    const bool frozen = track->frozen;
    const std::uint32_t pads = std::min(device.sample_slot_count(), core::kDrumSampleSlots);
    if (pads == 0) {
        return;
    }
    selected_pad_ = std::min(selected_pad_, pads - 1);

    const float scale = ImGui::GetStyle().FontScaleDpi;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float gap = 4.0F * scale; // between pads: tight, the default dock is small
    const float avail = ImGui::GetContentRegionAvail().x;
    const float editor_min = 270.0F * scale;
    constexpr std::uint32_t kColumns = 4;
    const bool beside = avail >= 4.0F * 58.0F * scale + 3.0F * gap + 2.0F * spacing + editor_min;
    const float grid_room = beside ? avail - editor_min - 2.0F * spacing : avail;
    const float cell_w = std::clamp((grid_room - 3.0F * gap) / 4.0F, 44.0F * scale, 104.0F * scale);
    const float line = ImGui::GetTextLineHeight();
    // Three lines: the pad's whole name on up to two (it wraps at a space), then its sound.
    const ImVec2 cell(cell_w, 3.0F * line + 7.0F * scale);

    std::optional<std::uint32_t> load_request;
    std::optional<std::uint32_t> clear_request;
    std::optional<std::pair<std::uint32_t, std::filesystem::path>> drop_request;

    // ---- 4 x 4 grid, first pad bottom left (as on hardware pad controllers) -----------------
    ImGui::BeginGroup();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, gap));
    const std::uint32_t rows = (pads + kColumns - 1) / kColumns;
    for (std::uint32_t r = 0; r < rows; ++r) {
        for (std::uint32_t c = 0; c < kColumns; ++c) {
            const std::uint32_t pad = (rows - 1 - r) * kColumns + c;
            if (c > 0) {
                ImGui::SameLine();
            }
            if (pad >= pads) {
                ImGui::Dummy(cell);
                continue;
            }
            const core::SampleSlotModel* sample = model.find_sample(pad);
            const std::uint8_t key = device.sample_slot_key(pad);
            ImGui::PushID(static_cast<int>(pad));
            if (sample != nullptr) {
                ImGui::PushStyleColor(ImGuiCol_Button, mix(tokens().raised, tokens().accent, 0.22F));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, mix(tokens().raised_hi, tokens().accent, 0.3F));
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, tokens().raised);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, tokens().raised_hi);
            }
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, tokens().accent_lo);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            ImGui::Button("##pad", cell);
            ImGui::PopStyleColor(3);
            if (ImGui::IsItemActivated()) {
                selected_pad_ = pad;
            }
            audition_button(track_id, key);
            if (!frozen && ImGui::BeginDragDropTarget()) {
                if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("BACCAN_WAV_PATH")) {
                    const auto* path = static_cast<const char*>(payload->Data);
                    if (path != nullptr && payload->DataSize > 1) {
                        drop_request.emplace(pad, std::filesystem::path(path));
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (ImGui::BeginPopupContextItem("##pad_menu")) {
                selected_pad_ = pad;
                if (ImGui::MenuItem("Load file...", nullptr, false, !frozen)) {
                    load_request = pad;
                }
                if (ImGui::MenuItem("Clear sample", nullptr, false, !frozen && sample != nullptr)) {
                    clear_request = pad;
                }
                ImGui::EndPopup();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && !ImGui::IsPopupOpen("##pad_menu")) {
                ImGui::SetTooltip("%s (MIDI note %u)\n%s", device.sample_slot_name(pad),
                                  static_cast<unsigned>(key),
                                  sample != nullptr ? sample->audio_path.c_str()
                                                    : "Synth voice. Drop a sample from the Browser here.");
            }

            ImDrawList* draw = ImGui::GetWindowDrawList();
            const float text_w = cell.x - 8.0F * scale;
            // the name on two lines when it is too long for one: split at the last space that fits
            const std::string full = device.sample_slot_name(pad);
            std::string title = full;
            std::string title2;
            if (ImGui::CalcTextSize(full.c_str()).x > text_w) {
                std::size_t cut = std::string::npos;
                for (std::size_t sp = full.find(' '); sp != std::string::npos; sp = full.find(' ', sp + 1)) {
                    if (ImGui::CalcTextSize(full.substr(0, sp).c_str()).x <= text_w) {
                        cut = sp;
                    }
                }
                if (cut != std::string::npos) {
                    title = full.substr(0, cut);
                    title2 = elide(full.substr(cut + 1), text_w);
                } else {
                    title = elide(full, text_w);
                }
            }
            const std::string sub = sample == nullptr      ? std::string("synth")
                                    : sample->missing()    ? std::string("missing")
                                                           : elide(sample->name, text_w);
            const ImU32 sub_color = sample == nullptr   ? ImGui::GetColorU32(ImGuiCol_TextDisabled)
                                    : sample->missing() ? tokens().danger
                                                        : tokens().accent;
            draw->AddText(ImVec2(at.x + 4.0F * scale, at.y + 2.0F * scale),
                          ImGui::GetColorU32(ImGuiCol_Text), title.c_str());
            if (!title2.empty()) {
                draw->AddText(ImVec2(at.x + 4.0F * scale, at.y + 2.0F * scale + line),
                              ImGui::GetColorU32(ImGuiCol_Text), title2.c_str());
            }
            draw->AddText(ImVec2(at.x + 4.0F * scale, at.y + 4.0F * scale + 2.0F * line), sub_color,
                          sub.c_str());
            if (pad == selected_pad_) {
                draw->AddRect(at, ImVec2(at.x + cell.x, at.y + cell.y), tokens().accent,
                              ImGui::GetStyle().FrameRounding, 2.0F * scale);
            }
            ImGui::PopID();
        }
    }
    ImGui::PopStyleVar();
    ImGui::EndGroup();

    // ---- Selected pad ----------------------------------------------------------------------
    if (beside) {
        ImGui::SameLine(0.0F, spacing * 2.0F);
    }
    ImGui::BeginGroup();
    const std::uint32_t pad = selected_pad_;
    const core::SampleSlotModel* sample = model.find_sample(pad);
    const std::uint8_t key = device.sample_slot_key(pad);
    ImGui::PushID("selected_pad");
    ImGui::Text("%s", device.sample_slot_name(pad));
    ImGui::SameLine();
    ImGui::TextDisabled("MIDI note %u", static_cast<unsigned>(key));
    const float text_w = std::max(120.0F * scale, ImGui::GetContentRegionAvail().x);
    if (sample == nullptr) {
        ImGui::TextDisabled("Synth voice (no sample loaded)");
    } else if (sample->missing()) {
        ImGui::PushStyleColor(ImGuiCol_Text, tokens().danger);
        ImGui::TextUnformatted(elide("Missing: " + sample->name, text_w).c_str());
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s\nThe synth voice plays until the file is back or replaced.",
                              sample->audio_path.c_str());
        }
    } else {
        char length[48]{};
        std::snprintf(length, sizeof length, "  %.2f s, %u Hz",
                      static_cast<double>(sample->buffer->frame_count()) /
                          std::max(1.0, static_cast<double>(sample->buffer->sample_rate)),
                      sample->buffer->sample_rate);
        const float name_room = text_w - ImGui::CalcTextSize(length).x;
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().accent), "%s",
                           elide(sample->name, name_room).c_str());
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", sample->audio_path.c_str());
        }
        ImGui::SameLine(0.0F, 0.0F);
        ImGui::TextDisabled("%s", length);
    }

    ImGui::BeginDisabled(frozen);
    if (kit::icon_button("load", icons::kFolderOpen, "Load a sample into this pad...")) {
        load_request = pad;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(sample == nullptr);
    if (kit::icon_button("clear", icons::kTrash2, "Clear the sample (the synth voice plays again)")) {
        clear_request = pad;
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::SameLine();
    (void)kit::icon_button("audition", icons::kPlay, "Audition: hold to hear the pad");
    audition_button(track_id, key);
    if (frozen) {
        ImGui::SameLine();
        ImGui::TextDisabled("(track frozen)");
    }

    // Playback knobs of this pad; they only act on a sample.
    const bool editable = sample != nullptr && !sample->missing();
    ImGui::BeginDisabled(!editable);
    bool first_knob = true;
    for (std::uint32_t i = 0; i < device.param_count(); ++i) {
        const audio::ParamInfo info = device.param_info(i);
        if (info.sample_slot != static_cast<int>(pad)) {
            continue;
        }
        if (!first_knob) {
            kit::same_line_or_wrap(70.0F * scale, 18.0F * scale); // four knobs wrap in a narrow Inspector
        }
        first_knob = false;
        // The pad name is already in the header: "Kick Sample Gain" reads "Gain" here.
        const std::string_view full(info.name);
        const std::size_t cut = full.rfind(' ');
        audio::ParamInfo shown = info;
        shown.name = cut == std::string_view::npos ? info.name : info.name + cut + 1;
        draw_knob(shown);
    }
    ImGui::EndDisabled();

    // Clean-up: edits the loaded sample, or sets what the next loaded file gets.
    core::SampleProcessing processing = editable ? sample->processing : new_sample_processing_;
    bool changed = false;
    ImGui::BeginDisabled(frozen);
    changed |= ImGui::Checkbox("Trim silence", &processing.trim_silence);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
        ImGui::SetTooltip("Clean-up of the loaded sample (or of the next file you load). The file "
                          "itself is not changed.\nSamples then play through the pad group's Level, "
                          "Drive, Master Tone and Master Gain.");
    }
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Normalize", &processing.normalize);
    changed |= ImGui::Checkbox("Remove DC", &processing.remove_dc);
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Fade edges", &processing.fade);
    ImGui::EndDisabled();
    if (changed && !editable) {
        new_sample_processing_ = processing;
    }
    if (sample != nullptr) { // who made the sound (every instrument of ours says so)
        draw_credit(track_id, *sample, frozen);
    }

    if (!error_.empty() && error_track_ == track_id) {
        ImGui::PushStyleColor(ImGuiCol_Text, tokens().danger);
        ImGui::TextUnformatted(error_.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopID();
    ImGui::EndGroup();

    // ---- Apply what was asked for ------------------------------------------------------------
    if (changed && editable) {
        reprocess(track_id, *sample, processing);
    }
    if (drop_request.has_value()) {
        load_file(track_id, drop_request->first, drop_request->second);
    }
    if (clear_request.has_value()) {
        error_.clear();
        (void)bus_.clear_sample_slot(track_id, *clear_request);
    }
    if (load_request.has_value()) {
        open_file_dialog(track_id, *load_request);
    }
}

} // namespace baccan::ui::panels
