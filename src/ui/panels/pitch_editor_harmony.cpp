#include "ui/panels/pitch_editor_harmony.hpp"

#include "ui/theme.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>

namespace baccan::ui {

namespace tune = baccan::tune;

namespace {

constexpr const char* kPopup = "##harmony_voices";
constexpr ImVec4 kWarning{1.0F, 0.74F, 0.38F, 1.0F};
constexpr ImVec4 kError{1.0F, 0.55F, 0.46F, 1.0F};

/// The diatonic intervals offered in the list, highest first.
constexpr std::array<int, 17> kIntervalChoices{14, 9, 7, 5, 4, 3, 2, 1, 0, -1, -2, -3, -4, -5, -7, -9, -14};

std::string scale_text(const tune::Scale& s) {
    std::string type = tune::scale_type_name(s.type);
    std::transform(type.begin(), type.end(), type.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    return std::string(tune::pitch_class_name(s.key)) + " " + type;
}

} // namespace

std::vector<std::pair<std::uint32_t, std::uint32_t>> HarmonyDialog::existing(const core::CommandBus& bus) const {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    for (const Created& made : created_) {
        const core::ClipModel* clip = bus.model().find_clip(made.track_id, made.clip_id);
        if (clip != nullptr && clip->audio_buffer != nullptr && clip->audio_buffer == made.audio.lock()) {
            out.emplace_back(made.track_id, made.clip_id);
        }
    }
    return out;
}

std::string HarmonyDialog::progress_text(const core::CommandBus& bus,
                                         const audio::TuneRenderService* renderer) const {
    if (renderer == nullptr || created_.empty()) {
        return {};
    }
    const ai::HarmonyRenderProgress p = ai::harmony_render_progress(*renderer, existing(bus));
    if (!p.pending()) {
        return {};
    }
    char text[96];
    std::snprintf(text, sizeof text, "%zu of %zu voices ready, %d %%", p.ready, p.total,
                  static_cast<int>(std::lround(static_cast<double>(p.progress) * 100.0)));
    return text;
}

void HarmonyDialog::refresh(const core::CommandBus& bus, const Target& target) {
    const bool other_clip = target.track_id != track_id_ || target.clip_id != clip_id_;
    if (other_clip) {
        track_id_ = target.track_id;
        clip_id_ = target.clip_id;
        key_chosen_ = false;
        message_.clear();
        suggested_ = false;
    }
    if (suggested_ && revision_ == bus.revision() && edit_ == target.edit) {
        return;
    }
    suggested_ = true;
    revision_ = bus.revision();
    edit_ = target.edit;
    suggestion_ = ai::suggest_harmony(bus.model(), track_id_, clip_id_, edit_.get());
    // Follows the suggestion until the user chooses.
    if (!key_chosen_) {
        key_ = suggestion_.suggested() != nullptr ? suggestion_.suggested()->scale
                                                  : tune::Scale{0, tune::ScaleType::Major};
    }
}

void HarmonyDialog::draw_key(float label_w) {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Key");
    ImGui::SameLine(label_w);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 3.8F);
    if (ImGui::BeginCombo("##harmony_key", tune::pitch_class_name(key_.key))) {
        for (int k = 0; k < 12; ++k) {
            if (ImGui::Selectable(tune::pitch_class_name(k), key_.key == k)) {
                key_.key = static_cast<std::uint8_t>(k);
                key_chosen_ = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine(0.0F, 3.0F * scale);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0F);
    if (ImGui::BeginCombo("##harmony_scale", tune::scale_type_name(key_.type), ImGuiComboFlags_HeightLargest)) {
        for (int i = 0; i < tune::kScaleTypeCount; ++i) {
            const auto type = static_cast<tune::ScaleType>(i);
            if (tune::is_seven_note(type) && ImGui::Selectable(tune::scale_type_name(type), key_.type == type)) {
                key_.type = type;
                key_chosen_ = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("The voices that move by steps of the key land on its notes");

    // Where the key comes from, and the other candidates one click away.
    ImGui::SetCursorPosX(label_w);
    const ai::HarmonyKey* best = suggestion_.suggested();
    if (best == nullptr) {
        ImGui::TextColored(kWarning, key_chosen_ ? "Your choice (no key could be suggested)"
                                                 : "No key can be suggested: choose one");
        return;
    }
    if (!key_chosen_) {
        if (best->source == ai::HarmonyKeySource::ClipScale) {
            ImGui::TextDisabled("Suggested: %s", ai::harmony_key_source_text(best->source));
        } else {
            ImGui::TextDisabled("Suggested %s (%.0f %% sure)", ai::harmony_key_source_text(best->source),
                                best->confidence * 100.0);
        }
    } else {
        ImGui::TextDisabled("Your choice");
    }
    for (std::size_t i = 0; i < suggestion_.keys.size(); ++i) {
        const ai::HarmonyKey& k = suggestion_.keys[i];
        if (k.scale == key_) {
            continue;
        }
        const std::string label =
            "Use " + scale_text(k.scale) + " (" + ai::harmony_key_source_text(k.source) + ")";
        ImGui::SetCursorPosX(label_w);
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::SmallButton(label.c_str())) {
            key_ = k.scale;
            key_chosen_ = i != 0;
        }
        ImGui::PopID();
    }
}

void HarmonyDialog::draw_chords(float label_w) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Chords");
    ImGui::SameLine(label_w);
    if (suggestion_.chords.empty()) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("none found in the project's MIDI under this clip");
        return;
    }
    ImGui::Checkbox("Follow the chords", &follow_chords_);
    ImGui::SetItemTooltip("Where the melody sings a note of the chord, a voice that would clash\n"
                          "moves to the nearest chord note (at most two semitones).");
    std::string chords = suggestion_.progression();
    if (chords.size() > 60) {
        chords = chords.substr(0, 57) + "...";
    }
    ImGui::SetCursorPosX(label_w);
    ImGui::TextDisabled("%s", chords.c_str());
}

void HarmonyDialog::draw_voices() {
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const std::vector<ai::HarmonyPreset>& presets = ai::harmony_presets();
    ImGui::SeparatorText("Voices");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 15.0F);
    const char* current = preset_ >= 0 ? presets[static_cast<std::size_t>(preset_)].name : "Custom";
    if (ImGui::BeginCombo("Preset", current, ImGuiComboFlags_HeightLargest)) {
        for (std::size_t i = 0; i < presets.size(); ++i) {
            if (ImGui::Selectable(presets[i].name, preset_ == static_cast<int>(i))) {
                preset_ = static_cast<int>(i);
                voices_ = presets[i].voices;
            }
        }
        ImGui::EndCombo();
    }
    int remove = -1;
    if (ImGui::BeginTable("##voices", 5, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Interval", ImGuiTableColumnFlags_WidthStretch, 1.6F);
        ImGui::TableSetupColumn("Level", ImGuiTableColumnFlags_WidthStretch, 1.0F);
        ImGui::TableSetupColumn("Pan", ImGuiTableColumnFlags_WidthStretch, 1.0F);
        ImGui::TableSetupColumn("Formant", ImGuiTableColumnFlags_WidthStretch, 1.0F);
        ImGui::TableSetupColumn("##remove", ImGuiTableColumnFlags_WidthFixed, 26.0F * scale);
        ImGui::TableHeadersRow();
        for (std::size_t i = 0; i < voices_.size(); ++i) {
            ai::HarmonyVoice& v = voices_[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            const bool semitones = v.interval.kind == tune::IntervalKind::Semitones;
            ImGui::SetNextItemWidth(semitones ? ImGui::GetContentRegionAvail().x * 0.55F : -FLT_MIN);
            const std::string shown = semitones ? std::string("Semitones") : tune::interval_name(v.interval);
            if (ImGui::BeginCombo("##interval", shown.c_str(), ImGuiComboFlags_HeightLargest)) {
                for (const int amount : kIntervalChoices) {
                    const tune::HarmonyInterval choice{tune::IntervalKind::Diatonic, amount};
                    if (ImGui::Selectable(tune::interval_name(choice).c_str(), v.interval == choice)) {
                        v.interval = choice;
                        v.name.clear();
                        preset_ = -1;
                    }
                }
                ImGui::Separator();
                if (ImGui::Selectable("Fixed semitones", semitones)) {
                    v.interval = {tune::IntervalKind::Semitones, 4};
                    v.name.clear();
                    preset_ = -1;
                }
                ImGui::EndCombo();
            }
            if (semitones) {
                ImGui::SameLine(0.0F, 3.0F * scale);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::DragInt("##semitones", &v.interval.amount, 0.1F, -tune::kMaxSemitoneInterval,
                                   tune::kMaxSemitoneInterval, "%+d", ImGuiSliderFlags_AlwaysClamp)) {
                    preset_ = -1;
                }
            }
            const auto slider = [&](const char* id, float& value, float lo, float hi, const char* format,
                                    const char* tip) {
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::SliderFloat(id, &value, lo, hi, format, ImGuiSliderFlags_AlwaysClamp)) {
                    preset_ = -1;
                }
                ImGui::SetItemTooltip("%s", tip);
            };
            slider("##level", v.gain_db, -24.0F, 6.0F, "%+.1f dB", "Fader of the new track, relative to this track's");
            slider("##pan", v.pan, -1.0F, 1.0F, "%+.2f", "Pan of the new track (-1 left, +1 right)");
            float formant = v.formant_cents / 100.0F;
            slider("##formant", formant, -6.0F, 6.0F, "%+.1f st", "Formant shift: a different voice character");
            v.formant_cents = formant * 100.0F;
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(voices_.size() <= 1);
            if (ImGui::Button("x", ImVec2(-FLT_MIN, 0.0F))) {
                remove = static_cast<int>(i);
            }
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("Remove this voice");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (remove >= 0) {
        voices_.erase(voices_.begin() + remove);
        preset_ = -1;
    }
    ImGui::BeginDisabled(voices_.size() >= ai::kMaxHarmonyVoices);
    if (ImGui::Button("Add voice")) {
        ai::HarmonyVoice v;
        v.interval = {tune::IntervalKind::Diatonic, voices_.size() % 2 == 0 ? 2 : -2};
        v.pan = voices_.size() % 2 == 0 ? 0.3F : -0.3F;
        voices_.push_back(v);
        preset_ = -1;
    }
    ImGui::EndDisabled();
}

void HarmonyDialog::draw(core::CommandBus& bus, const audio::TuneRenderService* renderer, const Target& target) {
    create_rect_ = ImVec4(0.0F, 0.0F, 0.0F, 0.0F);
    if (open_requested_) {
        open_requested_ = false;
        message_.clear();
        suggested_ = false;
        ImGui::OpenPopup(kPopup);
    }
    const float scale = ImGui::GetStyle().FontScaleDpi;
    const ImGuiViewport* viewport = ImGui::GetWindowViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5F,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.5F),
                            ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
    ImGui::SetNextWindowSizeConstraints(ImVec2(560.0F * scale, 0.0F),
                                        ImVec2(560.0F * scale, viewport->WorkSize.y * 0.95F));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0F * scale, 12.0F * scale));
    open_ = ImGui::BeginPopup(kPopup);
    ImGui::PopStyleVar();
    if (!open_) {
        return;
    }
    if (voices_.empty()) {
        voices_ = ai::harmony_presets().front().voices;
        preset_ = 0;
    }
    refresh(bus, target);

    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.35F);
    ImGui::TextUnformatted("Harmony voices");
    ImGui::PopFont();
    ImGui::TextDisabled("Each voice becomes a new audio track with its own editable copy of this clip.");
    ImGui::Spacing();
    const float label_w = ImGui::GetStyle().WindowPadding.x + ImGui::CalcTextSize("Chords").x + 18.0F * scale;
    draw_key(label_w);
    draw_chords(label_w);
    draw_voices();

    ImGui::SeparatorText("Natural variation");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 15.0F);
    ImGui::SliderFloat("Timing", &timing_ms_, 0.0F, 50.0F, "up to %.0f ms", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("Each voice starts and ends its notes a little early or late");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 15.0F);
    ImGui::SliderFloat("Tuning", &pitch_cents_, 0.0F, 30.0F, "up to %.0f cents", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("Each note of a voice is detuned a little");
    ImGui::Checkbox("Group the voices on one fader", &group_);
    ImGui::SetItemTooltip("Route the new tracks into a new Group track");
    ImGui::Spacing();

    const bool needs_choice = suggestion_.suggested() == nullptr && !key_chosen_ &&
                              std::any_of(voices_.begin(), voices_.end(),
                                          [](const ai::HarmonyVoice& v) { return !v.interval.is_parallel(); });
    const bool ready = target.edit != nullptr && !needs_choice;
    ImGui::BeginDisabled(!ready);
    ImGui::PushStyleColor(ImGuiCol_Button, palette::kAccent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(240, 180, 70, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, palette::kAccentDim);
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(22, 18, 10, 255));
    const bool create =
        ImGui::Button("Create harmony track###create_harmony", ImVec2(-FLT_MIN, ImGui::GetFrameHeight() * 1.35F));
    ImGui::PopStyleColor(4);
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    create_rect_ = ImVec4(a.x, a.y, b.x, b.y);
    ImGui::EndDisabled();
    if (target.edit == nullptr) {
        ImGui::TextColored(kWarning, "Waiting for the notes of the clip (analysis).");
    } else if (needs_choice) {
        ImGui::TextColored(kWarning, "Choose the key first.");
    } else {
        ImGui::TextDisabled("%zu voice%s: %zu new audio track%s, one undo step", voices_.size(),
                            voices_.size() == 1 ? "" : "s", voices_.size(), voices_.size() == 1 ? "" : "s");
    }

    if (create && ready) {
        ai::HarmonyRequest request;
        request.voices = voices_;
        if (key_chosen_ || suggestion_.suggested() != nullptr) {
            request.key = key_;
        }
        request.follow_chords = follow_chords_;
        request.timing_ms = timing_ms_;
        request.pitch_cents = pitch_cents_;
        request.group = group_;
        const ai::HarmonyResult result =
            ai::create_harmony(bus, target.track_id, target.clip_id, target.seed, request);
        message_is_error_ = !result.ok();
        if (result.ok()) {
            created_.clear();
            std::size_t fitted = 0;
            for (const ai::HarmonyVoiceResult& v : result.voices) {
                const core::ClipModel* made = bus.model().find_clip(v.track_id, v.clip_id);
                created_.push_back({v.track_id, v.clip_id,
                                    made != nullptr ? made->audio_buffer : nullptr});
                fitted += v.chord_adjusted;
            }
            message_ = "Created " + std::to_string(result.voices.size()) + " harmony track" +
                       (result.voices.size() == 1 ? "" : "s");
            if (request.key.has_value()) {
                message_ += " in " + scale_text(*request.key);
            }
            if (fitted > 0) {
                message_ += ", " + std::to_string(fitted) + (fitted == 1 ? " note" : " notes") + " fitted to chords";
            }
            message_ += ".";
        } else {
            message_ = result.error;
        }
    }
    if (!message_.empty()) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(0.0F);
        if (message_is_error_) {
            ImGui::TextColored(kError, "%s", message_.c_str());
        } else {
            ImGui::TextUnformatted(message_.c_str());
        }
        ImGui::PopTextWrapPos();
    }
    if (renderer != nullptr && !created_.empty() && !message_is_error_ && !message_.empty()) {
        const ai::HarmonyRenderProgress p = ai::harmony_render_progress(*renderer, existing(bus));
        if (p.total == 0) {
            ImGui::TextDisabled("The voices were removed again.");
        } else if (p.pending()) {
            const std::string text = progress_text(bus, renderer);
            ImGui::ProgressBar(p.progress, ImVec2(-FLT_MIN, 0.0F), text.c_str());
            ImGui::TextDisabled("Voices are rendered one after the other; until then they play the melody unchanged.");
        } else if (p.failed > 0) {
            ImGui::TextColored(kError, "%zu of %zu voices could not be rendered.", p.failed, p.total);
        } else {
            ImGui::TextDisabled("All voices are rendered.");
        }
    }
    ImGui::EndPopup();
}

} // namespace baccan::ui
