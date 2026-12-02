#include "ui/layouts.hpp"

#include "ui/kit.hpp"
#include "ui/panel_host.hpp"
#include "ui/theme.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>
#include <utility>
#include <vector>

namespace baccan::ui {

namespace {

std::string in_quotes(std::string_view name) {
    return "“" + std::string(name) + "”";
}

std::string saved_when(std::int64_t unix_seconds) {
    if (unix_seconds <= 0) {
        return {};
    }
    const auto t = static_cast<std::time_t>(unix_seconds);
    std::tm local{};
    if (localtime_r(&t, &local) == nullptr) {
        return {};
    }
    char text[32];
    std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &local);
    return text;
}

/// The lines of `text`, without their line ends.
std::vector<std::string_view> lines_of(std::string_view text) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        const std::size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        out.push_back(line);
        if (end == std::string_view::npos) {
            break;
        }
        text.remove_prefix(end + 1);
    }
    return out;
}

bool is_section_header(std::string_view line) {
    return line.size() >= 2 && line.front() == '[' && line.back() == ']';
}

/// Wrapped text in a quiet colour (or `color`): explanations and the validation messages.
void dim_text(const std::string& text, ImU32 color = 0) {
    ImGui::PushStyleColor(ImGuiCol_Text, color != 0 ? color : tokens().text_dim);
    ImGui::PushTextWrapPos(0.0F);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

/// A dialog's width: `design` font sizes, never wider than the main window allows.
float dialog_width(float design) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    return std::min(ImGui::GetFontSize() * design, std::max(ImGui::GetFontSize() * 10.0F, vp->WorkSize.x - 32.0F));
}

} // namespace

std::string layout_ini_sections(std::string_view ini) {
    std::string out;
    bool keep = false;
    for (const std::string_view line : lines_of(ini)) {
        if (is_section_header(line)) {
            keep = line.starts_with("[Window][") || line == "[Docking][Data]";
            if (keep && !out.empty()) {
                out += '\n';
            }
        }
        if (keep && !line.empty()) {
            out.append(line);
            out += '\n';
        }
    }
    return out;
}

std::string scale_dock_sizes(std::string_view ini, float sx, float sy) {
    std::string out;
    bool docking = false;
    const auto scaled = [](int value, float factor) {
        return std::max(1, static_cast<int>(std::lround(static_cast<float>(value) * factor)));
    };
    for (const std::string_view line : lines_of(ini)) {
        if (is_section_header(line)) {
            docking = line == "[Docking][Data]";
        }
        const std::size_t at = docking ? line.find(" SizeRef=") : std::string_view::npos;
        if (at == std::string_view::npos) {
            out.append(line);
            out += '\n';
            continue;
        }
        const std::size_t start = at + 9;
        const std::size_t end = std::min(line.find(' ', start), line.size());
        const std::string_view pair = line.substr(start, end - start);
        const std::size_t comma = pair.find(',');
        int w = 0;
        int h = 0;
        const bool parsed =
            comma != std::string_view::npos &&
            std::from_chars(pair.data(), pair.data() + comma, w).ec == std::errc{} &&
            std::from_chars(pair.data() + comma + 1, pair.data() + pair.size(), h).ec == std::errc{};
        out.append(line.substr(0, start));
        if (parsed) {
            out += std::to_string(scaled(w, sx)) + "," + std::to_string(scaled(h, sy));
        } else {
            out.append(pair);
        }
        out.append(line.substr(end));
        out += '\n';
    }
    return out;
}

Layouts::Layouts(std::filesystem::path dir, core::AppSettings& settings, PanelHost& panels)
    : store_(std::move(dir))
    , settings_(settings)
    , panels_(panels) {
}

void Layouts::notify(const std::string& message) const {
    if (notify_) {
        notify_(message);
    }
}

void Layouts::refresh() {
    listing_ = store_.list();
}

bool Layouts::save_current(std::string_view name, bool replace, std::string* why, core::SavedLayout* saved) {
    if (ImGui::GetCurrentContext() == nullptr) {
        if (why != nullptr) {
            *why = "saving a layout needs the application window";
        }
        return false;
    }
    core::SavedLayout layout;
    layout.name = std::string(name);
    layout.imgui_ini = layout_ini_sections(ImGui::SaveIniSettingsToMemory());
    ImGui::MarkIniSettingsDirty(); // reading the settings cancels a pending write of imgui.ini: ask again
    layout.panels = settings_.panels;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    layout.work_width = vp->WorkSize.x;
    layout.work_height = vp->WorkSize.y;
    if (window_size_) {
        const auto [w, h] = window_size_();
        layout.window_width = w;
        layout.window_height = h;
    }
    core::SavedLayout written;
    if (!store_.save(layout, replace, why, &written)) {
        return false;
    }
    current_ = written.name;
    if (saved != nullptr) {
        *saved = std::move(written);
    }
    return true;
}

bool Layouts::load(std::string_view name, std::string* why, core::SavedLayout* loaded) {
    std::optional<core::SavedLayout> layout = store_.find(name, why);
    if (!layout) {
        return false;
    }
    if (loaded != nullptr) {
        *loaded = *layout;
    }
    pending_ = std::move(layout);
    return true;
}

bool Layouts::rename(std::string_view from, std::string_view to, std::string* why, core::SavedLayout* renamed) {
    core::SavedLayout out;
    if (!store_.rename(from, to, why, &out)) {
        return false;
    }
    if (core::same_layout_name(current_, from)) {
        current_ = out.name;
    }
    if (renamed != nullptr) {
        *renamed = std::move(out);
    }
    return true;
}

bool Layouts::remove(std::string_view name, std::string* why) {
    if (!store_.remove(name, why)) {
        return false;
    }
    if (core::same_layout_name(current_, name)) {
        current_.clear();
    }
    return true;
}

void Layouts::reset() {
    pending_.reset();
    current_.clear();
    if (reset_) {
        reset_();
    }
}

void Layouts::apply_pending() {
    if (!pending_.has_value() || ImGui::GetCurrentContext() == nullptr) {
        return;
    }
    core::SavedLayout layout = std::move(*pending_);
    pending_.reset();
    // Dear ImGui keeps the dock nodes' sizes in pixels: scale them to the room there is now.
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    std::string ini = layout_ini_sections(layout.imgui_ini);
    if (layout.work_width > 0.0F && layout.work_height > 0.0F && vp->WorkSize.x > 0.0F && vp->WorkSize.y > 0.0F) {
        const float sx = std::clamp(vp->WorkSize.x / layout.work_width, 0.1F, 10.0F);
        const float sy = std::clamp(vp->WorkSize.y / layout.work_height, 0.1F, 10.0F);
        if (std::fabs(sx - 1.0F) > 0.01F || std::fabs(sy - 1.0F) > 0.01F) {
            ini = scale_dock_sizes(ini, sx, sy);
        }
    }
    // A panel in its own window placed where no display is now opens at its default place.
    const ImGuiPlatformIO& pio = ImGui::GetPlatformIO();
    for (auto& [id, state] : layout.panels) {
        if (!state.has_detached_geometry || pio.Monitors.empty()) {
            continue;
        }
        const bool seen = std::ranges::any_of(pio.Monitors, [&](const ImGuiPlatformMonitor& m) {
            return state.detached_x + 48.0F < m.MainPos.x + m.MainSize.x && state.detached_x + state.detached_w - 48.0F > m.MainPos.x &&
                   state.detached_y + 8.0F >= m.MainPos.y && state.detached_y + 8.0F < m.MainPos.y + m.MainSize.y;
        });
        if (!seen) {
            state.has_detached_geometry = false;
        }
    }
    // The focused panel would keep its tab in front of its dock node over the layout's choice: none is
    // focused after a load.
    ImGui::FocusWindow(nullptr);
    ImGui::LoadIniSettingsFromMemory(ini.c_str(), ini.size());
    panels_.apply_states(layout.panels);
    ImGui::MarkIniSettingsDirty(); // imgui.ini follows: the next start opens with it
    current_ = layout.name;
    notify("Layout " + in_quotes(layout.name) + " loaded");
}

// ---- Interface ---------------------------------------------------------------------------------

void Layouts::open_save_dialog() {
    want_save_ = true;
}

void Layouts::open_manage_dialog() {
    want_manage_ = true;
}

void Layouts::preview_manage_question(std::string_view which, std::string_view text) {
    want_manage_ = true;
    preview_confirm_ = which == "rename" ? Confirm::Rename : which == "delete" ? Confirm::Delete : Confirm::Update;
    preview_text_ = std::string(text);
}

void Layouts::draw_menu_items() {
    if (ImGui::IsWindowAppearing()) {
        refresh();
    }
    const float name_w = ImGui::GetFontSize() * 20.0F;
    if (listing_.layouts.empty()) {
        ImGui::TextDisabled("No saved layouts yet");
    }
    // A menu does not scroll: list as many as fit in about half the window, the rest are in Manage.
    const float line = ImGui::GetTextLineHeightWithSpacing();
    const auto room = static_cast<std::size_t>(std::max(
        3.0F, std::floor((ImGui::GetMainViewport()->WorkSize.y * 0.6F - line * 6.0F) / std::max(1.0F, line))));
    const std::size_t shown = listing_.layouts.size() > room ? room - 1 : listing_.layouts.size();
    for (std::size_t i = 0; i < shown; ++i) {
        const core::SavedLayout& layout = listing_.layouts[i];
        const std::string label = kit::elide(layout.name, name_w) + "##layout_" + layout.file;
        if (ImGui::MenuItem(label.c_str(), nullptr, core::same_layout_name(layout.name, current_))) {
            std::string why;
            if (!load(layout.name, &why)) {
                notify("Layout not loaded: " + why);
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
            std::string tip = layout.name;
            if (const std::string when = saved_when(layout.saved_at); !when.empty()) {
                tip += "\nSaved " + when;
            }
            if (layout.window_width > 0) {
                tip += " in a " + std::to_string(layout.window_width) + " x " + std::to_string(layout.window_height) +
                       " window";
            }
            ImGui::SetTooltip("%s", tip.c_str());
        }
    }
    if (shown < listing_.layouts.size()) {
        const std::string more = std::to_string(listing_.layouts.size() - shown) + " more...";
        if (ImGui::MenuItem(more.c_str())) {
            open_manage_dialog();
        }
        ImGui::SetItemTooltip("The others are in Manage layouts");
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Save current layout as...")) {
        open_save_dialog();
    }
    if (ImGui::MenuItem("Manage layouts...", nullptr, false, !listing_.layouts.empty() || !listing_.unreadable.empty())) {
        open_manage_dialog();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Reset to the default layout")) {
        reset();
    }
    if (!listing_.unreadable.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("%zu file(s) in the layouts folder could not be read", listing_.unreadable.size());
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
            std::string tip;
            for (const core::UnreadableLayout& u : listing_.unreadable) {
                tip += (tip.empty() ? "" : "\n") + u.reason;
            }
            ImGui::SetTooltip("%s", tip.c_str());
        }
    }
}

void Layouts::draw_dialogs() {
    draw_save_dialog();
    draw_manage_dialog();
}

void Layouts::draw_save_dialog() {
    if (want_save_) {
        want_save_ = false;
        refresh();
        name_buf_.fill('\0');
        save_error_.clear();
        focus_field_ = true;
        ImGui::OpenPopup("Save layout");
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float w = dialog_width(26.0F);
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
    ImGui::SetNextWindowSize(ImVec2(w, 0.0F), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0.0F), ImVec2(w, std::max(100.0F, vp->WorkSize.y - 32.0F)));
    if (!ImGui::BeginPopupModal("Save layout", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        return;
    }
    const Tokens& t = tokens();
    dim_text("Keeps the arrangement of the panels: where they are docked and how large, which are shown, and "
             "the ones in their own windows. View > Layouts loads it again.");
    ImGui::Spacing();
    kit::caption("Name");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (focus_field_) {
        ImGui::SetKeyboardFocusHere();
        focus_field_ = false;
    }
    const bool enter = ImGui::InputTextWithHint("##layout_name", "Mixing, Editing, Laptop...", name_buf_.data(),
                                                name_buf_.size(), ImGuiInputTextFlags_EnterReturnsTrue);
    std::string why;
    const std::string raw(name_buf_.data());
    const auto name = core::clean_layout_name(raw, &why);
    const auto existing = name ? std::ranges::find_if(listing_.layouts, [&](const core::SavedLayout& l) {
        return core::same_layout_name(l.name, *name);
    })
                               : listing_.layouts.end();
    const bool replaces = existing != listing_.layouts.end();
    const bool full = !replaces && listing_.layouts.size() >= core::kMaxLayouts;
    if (raw.empty()) {
        dim_text("Up to " + std::to_string(core::kMaxLayoutNameLength) + " characters. " +
                 std::to_string(listing_.layouts.size()) + " of " + std::to_string(core::kMaxLayouts) +
                 " layouts saved.");
    } else if (!name) {
        dim_text(why, t.danger);
    } else if (full) {
        dim_text(std::to_string(core::kMaxLayouts) + " layouts are saved, the most that are kept: delete one in "
                 "Manage layouts first.", t.danger);
    } else if (replaces) {
        dim_text("A layout named " + in_quotes(existing->name) + " exists. Replace overwrites it with the current "
                 "arrangement.", t.warning);
    } else {
        dim_text("A new layout. " + std::to_string(listing_.layouts.size()) + " of " +
                 std::to_string(core::kMaxLayouts) + " saved.");
    }
    if (!save_error_.empty()) {
        dim_text(save_error_, t.danger);
    }
    ImGui::Spacing();
    const bool can_save = name.has_value() && !full;
    ImGui::BeginDisabled(!can_save);
    // Enter saves a new layout; replacing one takes a click on Replace.
    const bool go = kit::button(replaces ? "Replace" : "Save") || (enter && can_save && !replaces);
    ImGui::EndDisabled();
    kit::same_line_or_wrap(kit::button_width("Cancel"));
    const bool cancel = kit::button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (go && can_save) {
        std::string error;
        core::SavedLayout saved;
        if (save_current(*name, replaces, &error, &saved)) {
            notify("Layout " + in_quotes(saved.name) + " saved");
            ImGui::CloseCurrentPopup();
        } else {
            save_error_ = error;
            refresh();
        }
    } else if (cancel) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void Layouts::draw_manage_dialog() {
    if (want_manage_) {
        want_manage_ = false;
        refresh();
        confirm_ = Confirm::None;
        manage_error_.clear();
        selected_ = !current_.empty() ? current_ : (listing_.layouts.empty() ? std::string{} : listing_.layouts.front().name);
        if (preview_confirm_ != Confirm::None) {
            confirm_ = std::exchange(preview_confirm_, Confirm::None);
            rename_buf_.fill('\0');
            const std::size_t n = std::min(preview_text_.size(), rename_buf_.size() - 1);
            std::copy_n(preview_text_.data(), n, rename_buf_.data());
        }
        ImGui::OpenPopup("Manage layouts");
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float fs = ImGui::GetFontSize();
    const float w = dialog_width(30.0F);
    const float h = std::min(fs * 26.0F, std::max(fs * 12.0F, vp->WorkSize.y - 32.0F));
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
    if (!ImGui::BeginPopupModal("Manage layouts", nullptr, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize)) {
        return;
    }
    const Tokens& t = tokens();
    const core::SavedLayout* selected = nullptr;
    for (const core::SavedLayout& l : listing_.layouts) {
        if (core::same_layout_name(l.name, selected_)) {
            selected = &l;
        }
    }
    const ImGuiStyle& style = ImGui::GetStyle();
    // Below the list: the selected layout's actions (up to a caption, a field, a message and a row
    // of buttons) and the dialog's own row.
    const float actions_h = ImGui::GetTextLineHeightWithSpacing() * 2.0F + ImGui::GetFrameHeightWithSpacing() * 2.0F +
                            style.ItemSpacing.y * 2.0F;
    const float footer_h = actions_h + ImGui::GetFrameHeightWithSpacing() + style.ItemSpacing.y * 2.0F +
                           (listing_.unreadable.empty() ? 0.0F : ImGui::GetTextLineHeightWithSpacing());
    if (listing_.layouts.empty()) {
        dim_text("No layouts are saved. Arrange the panels as you like them, then save the arrangement under a "
                 "name.");
        ImGui::Dummy(ImVec2(0.0F, std::max(0.0F, ImGui::GetContentRegionAvail().y - footer_h + actions_h)));
    } else {
        if (ImGui::BeginChild("##layout_list", ImVec2(0.0F, -footer_h), ImGuiChildFlags_Borders)) {
            const float date_w = ImGui::CalcTextSize("0000-00-00 00:00").x;
            for (const core::SavedLayout& l : listing_.layouts) {
                const float room = ImGui::GetContentRegionAvail().x;
                const bool show_date = room > date_w + fs * 8.0F;
                const float name_room = show_date ? room - date_w - style.ItemSpacing.x * 2.0F : room;
                ImGui::PushID(l.file.c_str());
                const bool is_selected = core::same_layout_name(l.name, selected_);
                if (ImGui::Selectable("##row", is_selected, ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap)) {
                    if (!is_selected) {
                        confirm_ = Confirm::None;
                        manage_error_.clear();
                    }
                    selected_ = l.name;
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                        std::string why;
                        if (load(l.name, &why)) {
                            ImGui::CloseCurrentPopup();
                        } else {
                            manage_error_ = why;
                        }
                    }
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && kit::elide(l.name, name_room) != l.name) {
                    ImGui::SetTooltip("%s", l.name.c_str());
                }
                ImGui::SameLine(0.0F, 0.0F);
                ImGui::SetCursorPosX(ImGui::GetCursorStartPos().x);
                kit::text_fit(l.name, name_room, core::same_layout_name(l.name, current_) ? t.accent : 0);
                if (show_date) {
                    ImGui::SameLine(ImGui::GetCursorStartPos().x + room - date_w);
                    ImGui::TextDisabled("%s", saved_when(l.saved_at).c_str());
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        if (selected != nullptr) {
            draw_manage_actions(*selected);
        } else {
            dim_text("Select a layout to load, update, rename or delete it.");
        }
    }
    // Keep the dialog's own row at the bottom.
    const float bottom = ImGui::GetWindowHeight() - style.WindowPadding.y - ImGui::GetFrameHeight() -
                         (listing_.unreadable.empty() ? 0.0F : ImGui::GetTextLineHeightWithSpacing());
    if (ImGui::GetCursorPosY() < bottom) {
        ImGui::SetCursorPosY(bottom);
    }
    if (!listing_.unreadable.empty()) {
        ImGui::TextDisabled("%zu file(s) could not be read", listing_.unreadable.size());
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
            std::string tip;
            for (const core::UnreadableLayout& u : listing_.unreadable) {
                tip += (tip.empty() ? "" : "\n") + u.reason;
            }
            ImGui::SetTooltip("%s", tip.c_str());
        }
    }
    if (kit::button("Save current as...")) {
        ImGui::CloseCurrentPopup();
        open_save_dialog();
    }
    // Close at the right end of the row, or under Save when the row is too narrow.
    const float close_w = kit::button_width("Close");
    const float content_right = ImGui::GetCurrentWindow()->ContentRegionRect.Max.x;
    if (content_right - close_w > ImGui::GetItemRectMax().x + style.ItemSpacing.x) {
        ImGui::SameLine(content_right - close_w - ImGui::GetWindowPos().x);
    }
    if (kit::button("Close") || (confirm_ == Confirm::None && ImGui::IsKeyPressed(ImGuiKey_Escape, false))) {
        ImGui::CloseCurrentPopup();
    } else if (confirm_ != Confirm::None && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        confirm_ = Confirm::None; // Escape steps back out of a question first
        manage_error_.clear();
    }
    ImGui::EndPopup();
}

void Layouts::draw_manage_actions(const core::SavedLayout& layout) {
    const Tokens& t = tokens();
    const float room = ImGui::GetContentRegionAvail().x;
    const std::string name = in_quotes(kit::elide(layout.name, room * 0.6F));
    const auto row_end = [](const char* next) { kit::same_line_or_wrap(kit::button_width(next)); };
    std::string why;
    switch (confirm_) {
    case Confirm::None: {
        if (const std::string when = saved_when(layout.saved_at); !when.empty()) {
            std::string info = "Saved " + when;
            if (layout.window_width > 0) {
                info += " in a " + std::to_string(layout.window_width) + " x " + std::to_string(layout.window_height) +
                        " window";
            }
            kit::text_fit(info, room, t.text_dim);
        } else {
            ImGui::NewLine();
        }
        if (kit::button("Load")) {
            if (load(layout.name, &why)) {
                ImGui::CloseCurrentPopup();
            } else {
                manage_error_ = why;
            }
        }
        ImGui::SetItemTooltip("Arrange the panels as this layout");
        row_end("Update...");
        if (kit::button("Update...")) {
            confirm_ = Confirm::Update;
            manage_error_.clear();
        }
        ImGui::SetItemTooltip("Replace it with the current arrangement");
        row_end("Rename...");
        if (kit::button("Rename...")) {
            confirm_ = Confirm::Rename;
            manage_error_.clear();
            rename_buf_.fill('\0');
            const std::size_t n = std::min(layout.name.size(), rename_buf_.size() - 1);
            std::copy_n(layout.name.data(), n, rename_buf_.data());
            focus_field_ = true;
        }
        row_end("Delete...");
        if (kit::button("Delete...")) {
            confirm_ = Confirm::Delete;
            manage_error_.clear();
        }
        break;
    }
    case Confirm::Update: {
        kit::text_fit("Replace " + name + " with the current arrangement?", room, t.warning);
        if (kit::button("Replace")) {
            if (save_current(layout.name, true, &why)) {
                notify("Layout " + in_quotes(layout.name) + " updated");
                confirm_ = Confirm::None;
                refresh();
            } else {
                manage_error_ = why;
            }
        }
        row_end("Cancel");
        if (kit::button("Cancel")) {
            confirm_ = Confirm::None;
        }
        break;
    }
    case Confirm::Delete: {
        kit::text_fit("Delete " + name + "?", room, t.danger);
        kit::text_fit("Its file is removed; this cannot be undone.", room, t.text_dim);
        if (kit::button("Delete")) {
            if (remove(layout.name, &why)) {
                notify("Layout " + in_quotes(layout.name) + " deleted");
                confirm_ = Confirm::None;
                refresh();
                selected_ = listing_.layouts.empty() ? std::string{} : listing_.layouts.front().name;
                return;
            }
            manage_error_ = why;
        }
        row_end("Cancel");
        if (kit::button("Cancel")) {
            confirm_ = Confirm::None;
        }
        break;
    }
    case Confirm::Rename: {
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (focus_field_) {
            ImGui::SetKeyboardFocusHere();
            focus_field_ = false;
        }
        const bool enter = ImGui::InputText("##rename", rename_buf_.data(), rename_buf_.size(),
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        const auto clean = core::clean_layout_name(rename_buf_.data(), &why);
        const bool taken = clean && std::ranges::any_of(listing_.layouts, [&](const core::SavedLayout& l) {
            return l.file != layout.file && core::same_layout_name(l.name, *clean);
        });
        if (!clean) {
            kit::text_fit(why, room, t.danger);
        } else if (taken) {
            kit::text_fit("A layout named " + in_quotes(*clean) + " exists: choose another name", room, t.danger);
        } else {
            ImGui::NewLine();
        }
        ImGui::BeginDisabled(!clean || taken);
        const bool go = kit::button("Rename") || (enter && clean && !taken);
        ImGui::EndDisabled();
        row_end("Cancel");
        const bool cancel = kit::button("Cancel");
        if (go && clean && !taken) {
            core::SavedLayout renamed;
            if (rename(layout.name, *clean, &why, &renamed)) {
                notify("Layout renamed to " + in_quotes(renamed.name));
                selected_ = renamed.name;
                confirm_ = Confirm::None;
                refresh();
            } else {
                manage_error_ = why;
            }
        } else if (cancel) {
            confirm_ = Confirm::None;
        }
        break;
    }
    }
    if (!manage_error_.empty()) {
        kit::text_fit(manage_error_, room, t.danger);
    }
}

} // namespace baccan::ui
