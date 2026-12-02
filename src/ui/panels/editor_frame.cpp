#include "ui/panels/editor_frame.hpp"

#include "audio/device_presets.hpp"
#include "core/user_presets.hpp"
#include "ui/fonts.hpp"
#include "ui/icons.hpp"
#include "ui/kit.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numbers>
#include <string_view>

namespace baccan::ui::panels {

namespace {

constexpr auto kPresetRefresh = std::chrono::seconds(2);

const char* kind_icon(const audio::AudioDevice& device) {
    const std::string_view id = device.id();
    if (id == "baccan.drums") {
        return icons::kDrum;
    }
    if (device.kind() == audio::DeviceKind::Instrument) {
        return icons::kPiano;
    }
    if (id == "baccan.compressor" || id == "baccan.limiter" || id == "baccan.meter") {
        return icons::kGauge;
    }
    if (id == "baccan.eq3" || id == "baccan.spectrum") {
        return icons::kSlidersHorizontal;
    }
    if (id == "baccan.voice") {
        return icons::kMic;
    }
    return icons::kAudioWaveform;
}

/// The pill used for A and B.
bool letter_pill(const char* letter, bool on, const char* tip) {
    const bool clicked = kit::toggle_pill(letter, on, 0, ImGui::GetFrameHeight());
    ImGui::SetItemTooltip("%s", tip);
    return clicked;
}

} // namespace

float EditorFrame::one_row_width() {
    const float icon = kit::icon_button_width();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    return ImGui::GetFontSize() * 9.0F /* name */ + 3.0F * icon /* prev, next, star */ +
           ImGui::GetFontSize() * 10.0F /* preset */ + 2.0F * ImGui::GetFrameHeight() /* A B */ +
           3.0F * icon /* randomise, bypass, menu */ + 12.0F * spacing;
}

std::string EditorFrame::plugin_id_of(std::uint32_t track_id, int slot_index) const {
    const core::DeviceInstanceModel* m = model_of(track_id, slot_index);
    return m != nullptr ? m->plugin_id : std::string{};
}

const core::DeviceInstanceModel* EditorFrame::model_of(std::uint32_t track_id, int slot_index) const {
    const core::ProjectModel& proj = bus_.model();
    const std::optional<core::DeviceInstanceModel>* slot = nullptr;
    if (track_id == 0) {
        if (slot_index >= 0 && std::cmp_less(slot_index, core::MasterModel::kMaxInserts)) {
            slot = &proj.master.inserts[static_cast<std::size_t>(slot_index)];
        }
    } else if (const core::TrackModel* t = proj.find_track(track_id); t != nullptr) {
        if (slot_index == -1) {
            slot = &t->instrument;
        } else if (slot_index >= 0 && std::cmp_less(slot_index, core::TrackModel::kMaxInserts)) {
            slot = &t->inserts[static_cast<std::size_t>(slot_index)];
        }
    }
    return slot != nullptr && slot->has_value() ? &**slot : nullptr;
}

const EditorFrame::PresetCache& EditorFrame::presets(audio::AudioDevice& device, const std::string& plugin_id) {
    const auto now = std::chrono::steady_clock::now();
    // The list is read again for another plugin, every two seconds (files saved elsewhere), and the
    // preset in use after every project change.
    if (cache_.plugin_id != plugin_id || now - cache_.read > kPresetRefresh) {
        cache_.plugin_id = plugin_id;
        cache_.choices = audio::preset_choices(device, plugin_id);
        cache_.read = now;
        cache_.revision = ~std::uint64_t{0};
    }
    if (cache_.revision != bus_.revision()) {
        cache_.revision = bus_.revision();
        cache_.current = audio::current_preset(device, plugin_id, cache_.choices);
    }
    return cache_;
}

void EditorFrame::preset_menu(std::uint32_t track_id, int slot_index, audio::AudioDevice& device,
                              const std::string& plugin_id) {
    const PresetCache& pc = presets(device, plugin_id);
    const auto entry = [&](std::size_t i) {
        const audio::PresetChoice& c = pc.choices[i];
        ImGui::PushID(static_cast<int>(i));
        const bool star = favorite(c.favorite_key(plugin_id));
        const std::string label = (star ? std::string(icons::kStar) + "  " : std::string("     ")) + c.name;
        if (ImGui::Selectable(label.c_str(), static_cast<int>(i) == pc.current)) {
            (void)audio::load_preset_choice(device, track_id, slot_index, plugin_id, c, bus_, engine_);
            cache_.revision = ~std::uint64_t{0};
        }
        if (c.user && ImGui::BeginPopupContextItem("##user_preset_ctx")) {
            if (ImGui::MenuItem("Delete preset")) {
                (void)core::delete_user_preset(c.path);
                cache_.plugin_id.clear();
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    };
    bool any_star = false;
    for (std::size_t i = 0; i < pc.choices.size(); ++i) {
        if (favorite(pc.choices[i].favorite_key(plugin_id))) {
            if (!any_star) {
                ImGui::SeparatorText("Favourites");
                any_star = true;
            }
            entry(i);
        }
    }
    bool factory_head = false;
    bool user_head = false;
    for (std::size_t i = 0; i < pc.choices.size(); ++i) {
        const bool user = pc.choices[i].user;
        if (!user && !factory_head) {
            ImGui::SeparatorText("Factory presets");
            factory_head = true;
        }
        if (user && !user_head) {
            ImGui::SeparatorText("My presets");
            user_head = true;
        }
        entry(i);
    }
    if (pc.choices.empty()) {
        ImGui::TextDisabled("No presets yet");
    }
    ImGui::Separator();
    if (ImGui::Selectable("Save current settings as preset...")) {
        preset_name_.fill('\0');
        open_save_popup_ = true;
    }
}

void EditorFrame::save_preset_popup(std::uint32_t track_id, int slot_index, audio::AudioDevice& device,
                                    const std::string& plugin_id) {
    if (open_save_popup_) {
        ImGui::OpenPopup("Save preset");
        open_save_popup_ = false;
    }
    if (ImGui::BeginPopupModal("Save preset", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextDisabled("Saves the settings of this device so you can load them in any project.");
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0F);
        if (ImGui::IsWindowAppearing()) {
            ImGui::SetKeyboardFocusHere();
        }
        const bool enter = ImGui::InputText("Name", preset_name_.data(), preset_name_.size(),
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        const bool can_save = preset_name_[0] != '\0';
        ImGui::BeginDisabled(!can_save);
        if (ImGui::Button("Save") || (enter && can_save)) {
            (void)core::save_user_preset(audio::capture_user_preset(device, plugin_id, std::string(preset_name_.data()),
                                                                    bus_.device_params(track_id, slot_index)));
            cache_.plugin_id.clear(); // read the list again
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

EditorFrame::Request EditorFrame::draw_header(std::uint32_t track_id, int slot_index, audio::AudioDevice& device,
                                              Place place, bool editor_window_open, bool has_editor) {
    Request req;
    const Tokens& t = tokens();
    const std::string plugin_id = plugin_id_of(track_id, slot_index);
    const core::DeviceInstanceModel* model = model_of(track_id, slot_index);
    if (model == nullptr) {
        return req;
    }
    const bool is_insert = slot_index >= 0;
    const bool bypassed = model->bypassed;
    const bool frozen = track_id != 0 && bus_.model().find_track(track_id) != nullptr &&
                        bus_.model().find_track(track_id)->frozen;
    ImGui::PushID("editor_frame");
    ImGui::PushID(static_cast<int>(track_id));
    ImGui::PushID(slot_index);

    // ---- identity: kind icon and name (the name gives way first) ----
    const float icon_w = kit::icon_button_width();
    const float room = ImGui::GetContentRegionAvail().x;
    const bool one_row = room >= one_row_width();
    {
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, bypassed ? t.text_faint : t.accent);
        ImGui::TextUnformatted(kind_icon(device));
        ImGui::PopStyleColor();
        ImGui::SameLine();
        const float name_w = one_row ? std::max(ImGui::GetFontSize() * 6.0F, room - one_row_width() +
                                                                                 ImGui::GetFontSize() * 9.0F)
                                     : std::max(0.0F, ImGui::GetContentRegionAvail().x - icon_w * 3.0F -
                                                          2.0F * ImGui::GetFrameHeight() -
                                                          ImGui::GetStyle().ItemSpacing.x * 6.0F);
        {
            const fonts::Scoped font(fonts::strong(), fonts::kTitle);
            ImGui::AlignTextToFramePadding();
            kit::text_fit(device.name(), std::min(name_w, ImGui::CalcTextSize(device.name()).x + 1.0F),
                          bypassed ? t.text_dim : t.text);
        }
        if (bypassed) {
            ImGui::SameLine();
            kit::pill("Bypassed", t.warning);
        }
    }

    // ---- the right-hand icons: randomise, bypass, menu (on the name's row when it has to wrap) ----
    const auto right_icons = [&]() {
        ImGui::BeginDisabled(frozen);
        if (kit::icon_button("randomise", icons::kSparkles,
                             "Randomise: move every parameter a little, at random (one undo step; the amount is in "
                             "the menu)")) {
            const float amount = host_.randomize_amount ? host_.randomize_amount() : 0.35F;
            const auto seed = static_cast<std::uint32_t>(
                std::chrono::steady_clock::now().time_since_epoch().count() & 0xFFFFFFFFU);
            (void)audio::randomize_device(device, track_id, slot_index, amount, seed, bus_, engine_);
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(!is_insert);
        if (kit::icon_button("bypass", icons::kPower,
                             !is_insert ? "An instrument cannot be bypassed: mute its track instead"
                             : bypassed ? "Bypassed: the audio passes through untouched. Click to turn the effect on"
                                        : "On. Click to bypass the effect (its settings stay)",
                             is_insert && !bypassed)) {
            (void)bus_.set_device_bypass(track_id, slot_index, !bypassed);
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (kit::icon_button("menu", icons::kEllipsis, "More: presets, A/B, randomise amount, window")) {
            ImGui::OpenPopup("##frame_menu");
        }
    };
    const auto ab_pills = [&]() {
        const char cur = model->compare_slot;
        ImGui::BeginDisabled(frozen);
        if (letter_pill("A", cur == 'A',
                        cur == 'A' ? "Setting A is in use. Click B to compare (B starts as a copy of A)"
                                   : "Back to setting A (B keeps what you changed)") &&
            cur != 'A') {
            (void)audio::compare_switch(device, track_id, slot_index, bus_, engine_);
        }
        ImGui::SameLine(0.0F, 2.0F);
        if (letter_pill("B", cur == 'B',
                        cur == 'B' ? "Setting B is in use. Click A to compare"
                                   : "Compare with setting B (the first time, a copy of A)") &&
            cur != 'B') {
            (void)audio::compare_switch(device, track_id, slot_index, bus_, engine_);
        }
        ImGui::EndDisabled();
    };
    if (!one_row) {
        // narrow: A / B and the icons share the name's row, the presets get the whole second row
        const float group = icon_w * 3.0F + 2.0F * ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x * 4.0F;
        kit::same_line_or_wrap(group);
        const float x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - group;
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), x));
        ab_pills();
        ImGui::SameLine();
        right_icons();
    }

    // ---- presets: previous, name, next, favourite ----
    const PresetCache& pc = presets(device, plugin_id);
    const bool have_presets = !pc.choices.empty();
    const auto step = [&](int dir) {
        const int next = audio::stepped_preset(pc.current, dir, pc.choices.size());
        if (next >= 0) {
            (void)audio::load_preset_choice(device, track_id, slot_index, plugin_id,
                                            pc.choices[static_cast<std::size_t>(next)], bus_, engine_);
            cache_.revision = ~std::uint64_t{0};
        }
    };
    const float preset_w_wanted = ImGui::GetFontSize() * 10.0F;
    const float preset_group_w = icon_w * 3.0F + preset_w_wanted + ImGui::GetStyle().ItemSpacing.x * 3.0F;
    if (one_row) {
        ImGui::SameLine();
    } else {
        // (the narrow layout: the presets take the second row on their own)
    }
    ImGui::BeginDisabled(frozen || !have_presets);
    if (kit::icon_button("prev", icons::kChevronLeft, "Previous preset")) {
        step(-1);
    }
    ImGui::SameLine();
    ImGui::EndDisabled();
    {
        const std::string current = pc.current >= 0 ? pc.choices[static_cast<std::size_t>(pc.current)].name
                                    : have_presets ? std::string("Custom")
                                                   : std::string("No presets");
        const float avail = ImGui::GetContentRegionAvail().x;
        const float after = icon_w * 2.0F + ImGui::GetStyle().ItemSpacing.x * 2.0F +
                            (one_row ? 2.0F * ImGui::GetFrameHeight() + icon_w * 3.0F + 6.0F * ImGui::GetStyle().ItemSpacing.x
                                     : 0.0F);
        const float w = std::clamp(avail - after, ImGui::GetFontSize() * 4.0F, one_row ? preset_w_wanted * 1.6F : 1e6F);
        ImGui::SetNextItemWidth(w);
        const std::string preview = kit::elide(current, w - ImGui::GetFrameHeight() - ImGui::GetStyle().FramePadding.x * 2.0F);
        ImGui::BeginDisabled(frozen);
        if (ImGui::BeginCombo("##preset", preview.c_str(), ImGuiComboFlags_HeightLarge)) {
            preset_menu(track_id, slot_index, device, plugin_id);
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("%s%s", current.c_str(),
                              pc.current < 0 && have_presets ? " (the settings match no saved preset)" : "");
    }
    (void)preset_group_w;
    ImGui::SameLine();
    ImGui::BeginDisabled(frozen || !have_presets);
    if (kit::icon_button("next", icons::kChevronRight, "Next preset")) {
        step(1);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    {
        const bool can_star = pc.current >= 0;
        const std::string key =
            can_star ? pc.choices[static_cast<std::size_t>(pc.current)].favorite_key(plugin_id) : std::string{};
        const bool starred = can_star && favorite(key);
        ImGui::BeginDisabled(!can_star || !host_.set_favorite);
        if (kit::icon_button("star", icons::kStar,
                             !can_star ? "Load a preset to mark it as a favourite"
                             : starred ? "Favourite: listed first. Click to unmark"
                                       : "Mark this preset as a favourite (listed first)",
                             starred)) {
            host_.set_favorite(key, !starred);
        }
        ImGui::EndDisabled();
    }

    if (one_row) {
        ImGui::SameLine();
        ab_pills();
    }
    if (one_row) {
        ImGui::SameLine();
        // right-align the three icons
        const float x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - icon_w * 3.0F -
                        ImGui::GetStyle().ItemSpacing.x * 2.0F;
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), x));
        right_icons();
    }

    // ---- the ⋯ menu ----
    if (ImGui::BeginPopup("##frame_menu")) {
        ImGui::BeginDisabled(frozen);
        if (ImGui::MenuItem("Save preset...")) {
            preset_name_.fill('\0');
            open_save_popup_ = true;
        }
        if (pc.current >= 0 && pc.choices[static_cast<std::size_t>(pc.current)].user &&
            ImGui::MenuItem("Delete this preset")) {
            (void)core::delete_user_preset(pc.choices[static_cast<std::size_t>(pc.current)].path);
            cache_.plugin_id.clear();
        }
        ImGui::Separator();
        const char other = model->compare_slot == 'A' ? 'B' : 'A';
        char copy_label[48];
        std::snprintf(copy_label, sizeof copy_label, "Copy %c to %c", model->compare_slot, other);
        if (ImGui::MenuItem(copy_label)) {
            (void)audio::compare_copy(device, track_id, slot_index, bus_);
        }
        ImGui::EndDisabled();
        if (host_.randomize_amount && host_.set_randomize_amount) {
            float pct = host_.randomize_amount() * 100.0F;
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0F);
            if (ImGui::SliderFloat("Randomise amount", &pct, 5.0F, 100.0F, "%.0f %%")) {
                host_.set_randomize_amount(pct / 100.0F);
            }
        }
        if (has_editor) {
            ImGui::Separator();
            if (place == Place::Inspector) {
                if (ImGui::MenuItem(editor_window_open ? "Close its own window" : "Open in its own window")) {
                    (editor_window_open ? req.dock : req.pop_out) = true;
                }
            } else if (ImGui::MenuItem("Back to the Inspector")) {
                req.dock = true;
            }
        }
        ImGui::EndPopup();
    }
    save_preset_popup(track_id, slot_index, device, plugin_id);
    ImGui::PopID();
    ImGui::PopID();
    ImGui::PopID();
    return req;
}

// ---- Pictures ---------------------------------------------------------------------------------

namespace {

/// The number a formatted value starts with, in base units: "1.2 kHz" -> 1200, "35 ms" -> 0.035
/// (seconds), "0.50 s" -> 0.5. `fallback` when there is no number.
float formatted_value(const audio::AudioDevice& device, std::uint32_t id, float fallback) {
    char buf[48]{};
    device.format_param(id, device.get_param_normalized(id), buf, sizeof buf);
    char* end = nullptr;
    const float v = std::strtof(buf, &end);
    if (end == buf) {
        return fallback;
    }
    const std::string_view unit(end);
    if (unit.find("kHz") != std::string_view::npos) {
        return v * 1000.0F;
    }
    if (unit.find("ms") != std::string_view::npos) {
        return v * 0.001F;
    }
    return v;
}

std::string formatted_text(const audio::AudioDevice& device, std::uint32_t id) {
    char buf[48]{};
    device.format_param(id, device.get_param_normalized(id), buf, sizeof buf);
    return buf;
}

/// The parameter of `group` whose name contains `part` (case-sensitive), or -1.
int find_param(const audio::AudioDevice& device, std::string_view group, std::string_view part) {
    for (std::uint32_t i = 0; i < device.param_count(); ++i) {
        const audio::ParamInfo info = device.param_info(i);
        if ((group.empty() || (info.group != nullptr && group == info.group)) && info.name != nullptr &&
            std::string_view(info.name).find(part) != std::string_view::npos) {
            return static_cast<int>(info.id);
        }
    }
    return -1;
}

struct Canvas {
    ImDrawList* dl;
    ImVec2 a;
    ImVec2 b;
    [[nodiscard]] float w() const { return b.x - a.x; }
    [[nodiscard]] float h() const { return b.y - a.y; }
};

Canvas begin_canvas(ImVec2 size) {
    Canvas c{ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), {}};
    c.b = ImVec2(c.a.x + size.x, c.a.y + size.y);
    c.dl->AddRectFilled(c.a, c.b, tokens().canvas, 4.0F * kit::scale());
    return c;
}

void end_canvas(const Canvas& c, const char* tip) {
    ImGui::Dummy(ImVec2(c.w(), c.h()));
    if (tip != nullptr) {
        ImGui::SetItemTooltip("%s", tip);
    }
}

void draw_wave(const Canvas& c, std::string_view wave, ImU32 col) {
    constexpr int kN = 96;
    std::array<ImVec2, kN + 1> pts{};
    const float mid = (c.a.y + c.b.y) * 0.5F;
    const float amp = c.h() * 0.36F;
    for (int i = 0; i <= kN; ++i) {
        const float ph = 2.0F * static_cast<float>(i) / kN; // two cycles
        const float f = ph - std::floor(ph);
        float y = 0.0F;
        if (wave.starts_with("Saw")) {
            y = 1.0F - 2.0F * f;
        } else if (wave.starts_with("Square")) {
            y = f < 0.5F ? 1.0F : -1.0F;
        } else if (wave.starts_with("Tri")) {
            y = f < 0.5F ? 4.0F * f - 1.0F : 3.0F - 4.0F * f;
        } else {
            y = std::sin(2.0F * std::numbers::pi_v<float> * f);
        }
        pts[static_cast<std::size_t>(i)] = ImVec2(c.a.x + c.w() * static_cast<float>(i) / kN, mid - y * amp);
    }
    c.dl->AddLine(ImVec2(c.a.x, mid), ImVec2(c.b.x, mid), ink(30));
    c.dl->AddPolyline(pts.data(), kN + 1, col, 2.0F * kit::scale(), ImDrawFlags_None);
}

} // namespace

bool draw_group_picture(const audio::AudioDevice& device, const char* group_c, ImVec2 size) {
    const std::string_view id = device.id();
    const std::string_view group = group_c != nullptr ? group_c : "";
    const Tokens& t = tokens();
    const float s = kit::scale();
    if (group == "OSC 1" || group == "OSC 2") {
        const int wave = find_param(device, group, "Wave");
        if (wave < 0) {
            return false;
        }
        const Canvas c = begin_canvas(size);
        draw_wave(c, formatted_text(device, static_cast<std::uint32_t>(wave)), t.accent);
        end_canvas(c, "The oscillator's waveform");
        return true;
    }
    if (group == "FILTER" && device.kind() == audio::DeviceKind::Instrument) {
        const int cutoff = find_param(device, group, "Cutoff");
        const int res = find_param(device, group, "Resonance");
        const int mode = find_param(device, group, "Mode");
        if (cutoff < 0) {
            return false;
        }
        const float fc = formatted_value(device, static_cast<std::uint32_t>(cutoff), 1000.0F);
        const float q = 0.7F + 8.0F * (res >= 0 ? device.get_param_normalized(static_cast<std::uint32_t>(res)) : 0.2F);
        const std::string m = mode >= 0 ? formatted_text(device, static_cast<std::uint32_t>(mode)) : "Low-Pass";
        const Canvas c = begin_canvas(size);
        constexpr int kN = 96;
        std::array<ImVec2, kN + 1> pts{};
        for (int i = 0; i <= kN; ++i) {
            const float f = 20.0F * std::pow(1000.0F, static_cast<float>(i) / kN); // 20 Hz .. 20 kHz
            const float x = f / std::max(fc, 1.0F);
            const float re = 1.0F - x * x;
            const float im = x / q;
            const float den = std::sqrt(re * re + im * im);
            float mag = 1.0F / den; // low-pass
            if (m.starts_with("High")) {
                mag = x * x / den;
            } else if (m.starts_with("Band")) {
                mag = (x / q) / den;
            } else if (m.starts_with("Notch")) {
                mag = std::fabs(re) / den;
            }
            const float db = std::clamp(20.0F * std::log10(std::max(mag, 1e-4F)), -36.0F, 18.0F);
            pts[static_cast<std::size_t>(i)] =
                ImVec2(c.a.x + c.w() * static_cast<float>(i) / kN, c.a.y + c.h() * (18.0F - db) / 54.0F);
        }
        const float zero = c.a.y + c.h() * 18.0F / 54.0F;
        c.dl->AddLine(ImVec2(c.a.x, zero), ImVec2(c.b.x, zero), ink(30));
        c.dl->AddPolyline(pts.data(), kN + 1, t.accent, 2.0F * s, ImDrawFlags_None);
        end_canvas(c, "The filter's response: frequency across, level up");
        return true;
    }
    if (group == "AMP ENV" || group == "ENVELOPE") {
        const int at = find_param(device, group, "Attack");
        const int de = find_param(device, group, "Decay");
        const int su = find_param(device, group, "Sustain");
        const int re = find_param(device, group, "Release");
        if (at < 0 || de < 0 || su < 0 || re < 0) {
            return false;
        }
        const float a = formatted_value(device, static_cast<std::uint32_t>(at), 0.01F);
        const float d = formatted_value(device, static_cast<std::uint32_t>(de), 0.2F);
        const float sus = device.get_param_normalized(static_cast<std::uint32_t>(su));
        const float r = formatted_value(device, static_cast<std::uint32_t>(re), 0.3F);
        const float hold = std::max(0.25F, (a + d + r) * 0.35F);
        const float total = a + d + hold + r;
        const Canvas c = begin_canvas(size);
        const auto px = [&](float sec) { return c.a.x + 4.0F * s + (c.w() - 8.0F * s) * sec / total; };
        const auto py = [&](float lvl) { return c.b.y - 4.0F * s - (c.h() - 8.0F * s) * lvl; };
        const std::array<ImVec2, 5> pts{{ImVec2(px(0.0F), py(0.0F)), ImVec2(px(a), py(1.0F)),
                                         ImVec2(px(a + d), py(sus)), ImVec2(px(a + d + hold), py(sus)),
                                         ImVec2(px(total), py(0.0F))}};
        c.dl->AddPolyline(pts.data(), 5, t.accent, 2.0F * s, ImDrawFlags_None);
        for (const ImVec2& p : pts) {
            c.dl->AddCircleFilled(p, 2.5F * s, t.accent_hi);
        }
        end_canvas(c, "The envelope: attack, decay, sustain (held while the key is down) and release");
        return true;
    }
    if ((id == "baccan.reverb" || id == "builtin.reverb") && group == "TANK") {
        const int size_p = find_param(device, group, "Size");
        const int damp = find_param(device, group, "Damping");
        const int pre = find_param(device, "", "Pre-Delay");
        if (size_p < 0) {
            return false;
        }
        const float room = device.get_param_normalized(static_cast<std::uint32_t>(size_p));
        const float damping = damp >= 0 ? device.get_param_normalized(static_cast<std::uint32_t>(damp)) : 0.4F;
        const float pd = pre >= 0 ? formatted_value(device, static_cast<std::uint32_t>(pre), 0.02F) : 0.02F;
        const Canvas c = begin_canvas(size);
        const float span = 3.0F; // seconds shown
        const float decay = 0.3F + 2.7F * room;
        const float x0 = c.a.x + c.w() * std::clamp(pd / span, 0.0F, 0.3F);
        c.dl->AddLine(ImVec2(c.a.x + 2.0F * s, c.b.y - 3.0F * s), ImVec2(c.a.x + 2.0F * s, c.a.y + 3.0F * s), t.text, 2.0F * s);
        std::uint32_t seed = 12345U;
        for (float x = x0; x < c.b.x; x += 2.0F * s) {
            seed = seed * 1664525U + 1013904223U;
            const float tsec = (x - x0) / c.w() * span;
            const float env = std::exp(-tsec * 6.9F / decay);
            const float jitter = 0.55F + 0.45F * static_cast<float>(seed >> 9U) / 8388608.0F;
            const float h = (c.h() - 6.0F * s) * env * jitter;
            c.dl->AddLine(ImVec2(x, c.b.y - 3.0F * s), ImVec2(x, c.b.y - 3.0F * s - h),
                          with_alpha(t.accent, 0.35F + 0.5F * (1.0F - damping) * env));
        }
        end_canvas(c, "The reverb's tail: the direct sound, the pre-delay, then reflections fading away (longer with "
                      "a bigger room, darker with more damping)");
        return true;
    }
    if ((id == "baccan.delay" || id == "builtin.delay") && group == "DELAY") {
        const int time = find_param(device, group, "Time");
        const int fb = find_param(device, group, "Feedback");
        const int pp = find_param(device, group, "Ping");
        if (time < 0 || fb < 0) {
            return false;
        }
        const float sec = std::max(0.02F, formatted_value(device, static_cast<std::uint32_t>(time), 0.3F));
        const float feedback = device.get_param_normalized(static_cast<std::uint32_t>(fb)) * 0.95F;
        const bool ping = pp >= 0 && device.get_param_normalized(static_cast<std::uint32_t>(pp)) > 0.01F;
        const Canvas c = begin_canvas(size);
        const float span = std::max(1.0F, sec * 6.0F);
        const float mid = (c.a.y + c.b.y) * 0.5F;
        float level = 1.0F;
        for (int k = 0; k < 24 && level > 0.02F; ++k) {
            const float x = c.a.x + 4.0F * s + (c.w() - 8.0F * s) * (static_cast<float>(k) * sec) / span;
            if (x > c.b.x - 2.0F) {
                break;
            }
            const float h = (c.h() * 0.45F - 3.0F * s) * level;
            const bool up = !ping || k % 2 == 0;
            c.dl->AddRectFilled(ImVec2(x - 1.5F * s, up ? mid - h : mid), ImVec2(x + 1.5F * s, up ? mid : mid + h),
                                k == 0 ? t.text : t.accent);
            level *= k == 0 ? 0.9F : std::max(feedback, 0.0F);
            if (k == 0) {
                level = 0.85F;
            }
        }
        c.dl->AddLine(ImVec2(c.a.x, mid), ImVec2(c.b.x, mid), ink(30));
        end_canvas(c, ping ? "Echoes alternating left (up) and right (down), each quieter by the feedback"
                           : "The dry sound, then its echoes one delay time apart, each quieter by the feedback");
        return true;
    }
    if (id == "baccan.chorus" && group == "CHORUS") {
        const int rate = find_param(device, group, "Rate");
        const int depth = find_param(device, group, "Depth");
        if (rate < 0 || depth < 0) {
            return false;
        }
        const float hz = formatted_value(device, static_cast<std::uint32_t>(rate), 0.8F);
        const float dep = device.get_param_normalized(static_cast<std::uint32_t>(depth));
        const Canvas c = begin_canvas(size);
        constexpr int kN = 96;
        const float span = 2.0F; // seconds
        for (int voice = 0; voice < 2; ++voice) {
            std::array<ImVec2, kN + 1> pts{};
            for (int i = 0; i <= kN; ++i) {
                const float tsec = span * static_cast<float>(i) / kN;
                const float y = std::sin(2.0F * std::numbers::pi_v<float> * (hz * tsec + 0.5F * static_cast<float>(voice)));
                pts[static_cast<std::size_t>(i)] =
                    ImVec2(c.a.x + c.w() * static_cast<float>(i) / kN, (c.a.y + c.b.y) * 0.5F - y * dep * c.h() * 0.4F);
            }
            c.dl->AddPolyline(pts.data(), kN + 1, voice == 0 ? t.accent : with_alpha(t.info, 0.9F), 2.0F * s,
                              ImDrawFlags_None);
        }
        end_canvas(c, "Two delayed copies whose delay sweeps up and down (rate across, depth up): the movement "
                      "that thickens the sound");
        return true;
    }
    return false;
}

} // namespace baccan::ui::panels
