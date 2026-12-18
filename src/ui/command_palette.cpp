#include "ui/command_palette.hpp"

#include "ui/theme.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace baccan::ui {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

ImGuiKey key_named(std::string_view raw) {
    const std::string name = lower(raw);
    if (name.size() == 1) {
        const char c = name[0];
        if (c >= 'a' && c <= 'z') {
            return static_cast<ImGuiKey>(ImGuiKey_A + (c - 'a'));
        }
        if (c >= '0' && c <= '9') {
            return static_cast<ImGuiKey>(ImGuiKey_0 + (c - '0'));
        }
        switch (c) {
        case ',': return ImGuiKey_Comma;
        case '.': return ImGuiKey_Period;
        case '/': return ImGuiKey_Slash;
        case '-': return ImGuiKey_Minus;
        case '=': return ImGuiKey_Equal;
        case '[': return ImGuiKey_LeftBracket;
        case ']': return ImGuiKey_RightBracket;
        case ';': return ImGuiKey_Semicolon;
        default: return ImGuiKey_None;
        }
    }
    if (name.size() >= 2 && name.size() <= 3 && name[0] == 'f' && std::isdigit(static_cast<unsigned char>(name[1])) != 0) {
        const int n = std::atoi(name.c_str() + 1);
        if (n >= 1 && n <= 12) {
            return static_cast<ImGuiKey>(ImGuiKey_F1 + (n - 1));
        }
        return ImGuiKey_None;
    }
    struct Named {
        const char* name;
        ImGuiKey key;
    };
    static constexpr std::array<Named, 15> kNamed{{
        {"space", ImGuiKey_Space},       {"enter", ImGuiKey_Enter},          {"escape", ImGuiKey_Escape},
        {"esc", ImGuiKey_Escape},        {"tab", ImGuiKey_Tab},              {"delete", ImGuiKey_Delete},
        {"backspace", ImGuiKey_Backspace}, {"left", ImGuiKey_LeftArrow},     {"right", ImGuiKey_RightArrow},
        {"up", ImGuiKey_UpArrow},        {"down", ImGuiKey_DownArrow},       {"home", ImGuiKey_Home},
        {"end", ImGuiKey_End},           {"pageup", ImGuiKey_PageUp},        {"pagedown", ImGuiKey_PageDown},
    }};
    for (const Named& n : kNamed) {
        if (name == n.name) {
            return n.key;
        }
    }
    return ImGuiKey_None;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && s.front() == ' ') {
        s.remove_prefix(1);
    }
    while (!s.empty() && s.back() == ' ') {
        s.remove_suffix(1);
    }
    return s;
}

ImVec4 color(ImU32 c) {
    return ImGui::ColorConvertU32ToFloat4(c);
}

} // namespace

ImGuiKeyChord parse_key_chord(std::string_view text) {
    text = trim(text);
    if (text.empty()) {
        return 0;
    }
    ImGuiKeyChord mods = 0;
    // The key is after the last '+', unless the key itself is '+' ("Ctrl++" is not used).
    while (true) {
        const std::size_t plus = text.find('+');
        if (plus == std::string_view::npos || plus + 1 >= text.size()) {
            break;
        }
        const std::string mod = lower(trim(text.substr(0, plus)));
        if (mod == "ctrl") {
            mods |= ImGuiMod_Ctrl;
        } else if (mod == "shift") {
            mods |= ImGuiMod_Shift;
        } else if (mod == "alt") {
            mods |= ImGuiMod_Alt;
        } else if (mod == "super" || mod == "cmd") {
            mods |= ImGuiMod_Super;
        } else {
            return 0;
        }
        text = text.substr(plus + 1);
    }
    const ImGuiKey key = key_named(text);
    return key == ImGuiKey_None ? 0 : (mods | key);
}

std::vector<ImGuiKeyChord> parse_shortcut(std::string_view text) {
    std::vector<ImGuiKeyChord> out;
    std::size_t from = 0;
    while (from <= text.size()) {
        const std::size_t sep = text.find(" / ", from);
        const std::string_view part = text.substr(from, sep == std::string_view::npos ? std::string_view::npos : sep - from);
        if (const ImGuiKeyChord chord = parse_key_chord(part); chord != 0) {
            out.push_back(chord);
        }
        if (sep == std::string_view::npos) {
            break;
        }
        from = sep + 3;
    }
    return out;
}

bool command_menu_item(const core::CommandRegistry& commands, std::string_view id, const char* label) {
    const core::CommandRegistry::Entry* e = commands.find(id);
    if (e == nullptr) {
        return false;
    }
    const char* shown = label != nullptr ? label : e->info.title.c_str();
    const char* keys = e->info.shortcut.empty() ? nullptr : e->info.shortcut.c_str();
    if (ImGui::MenuItem(shown, keys, false, commands.can_run(id))) {
        (void)commands.run(id);
        return true;
    }
    return false;
}

std::string dispatch_global_shortcuts(const core::CommandRegistry& commands,
                                      const std::function<bool(const core::CommandInfo&)>& allow) {
    // Collected first: a command may change the registry (an extension reloads).
    std::string fired;
    for (const core::CommandRegistry::Entry& e : commands.entries()) {
        if (e.info.scope != core::ShortcutScope::Global || !e.run || !fired.empty()) {
            continue;
        }
        if (allow && !allow(e.info)) {
            continue;
        }
        for (const ImGuiKeyChord chord : parse_shortcut(e.info.shortcut)) {
            if (ImGui::Shortcut(chord, ImGuiInputFlags_RouteGlobal)) {
                fired = e.info.id;
                break;
            }
        }
    }
    if (!fired.empty()) {
        (void)commands.run(fired);
    }
    return fired;
}

std::string where_message(const core::CommandInfo& info) {
    std::string msg = info.title + ": ";
    if (!info.shortcut.empty()) {
        msg += info.shortcut;
        if (info.scope == core::ShortcutScope::Panel) {
            msg += " in the " + info.where.substr(0, info.where.find(':'));
        }
        msg += " - ";
    }
    msg += info.where;
    return msg;
}

void activate_command(const core::CommandRegistry& commands, const core::CommandRegistry::Entry& entry,
                      const PaletteHost& host) {
    if (commands.run(entry.info.id)) {
        return;
    }
    if (!entry.info.panel.empty() && host.show_panel) {
        host.show_panel(entry.info.panel);
    }
    if (host.notify) {
        host.notify(where_message(entry.info));
    }
}

void CommandPalette::open(std::string query) {
    query_ = std::move(query);
    open_requested_ = true;
    focus_input_ = true;
    selected_ = 0;
    scroll_to_selected_ = true;
}

void CommandPalette::draw(const core::CommandRegistry& commands, const PaletteHost& host) {
    constexpr const char* kPopup = "Search commands##command_palette";
    if (open_requested_) {
        ImGui::OpenPopup(kPopup);
        open_requested_ = false;
        open_ = true;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float fs = ImGui::GetFontSize();
    const float width = std::min(fs * 46.0F, vp->WorkSize.x - fs * 2.0F);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + (vp->WorkSize.x - width) * 0.5F, vp->WorkPos.y + fs * 3.0F),
                            ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(width, 0.0F), ImGuiCond_Always);
    if (!ImGui::BeginPopup(kPopup, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
        open_ = false;
        return;
    }

    std::array<char, 256> buf{};
    std::snprintf(buf.data(), buf.size(), "%s", query_.c_str());
    if (focus_input_) {
        ImGui::SetKeyboardFocusHere();
        focus_input_ = false;
    }
    ImGui::SetNextItemWidth(-1.0F);
    if (ImGui::InputTextWithHint("##palette_query", "What do you want to do? (save, split, export mp3, mixer...)",
                                 buf.data(), buf.size())) {
        query_ = buf.data();
        selected_ = 0;
        scroll_to_selected_ = true;
    }
    if (!ImGui::IsItemActive() && !ImGui::IsAnyItemActive()) {
        ImGui::SetKeyboardFocusHere(-1); // keep typing into the field after a click on a row
    }

    const std::vector<const core::CommandRegistry::Entry*> found = commands.search(query_);
    const int count = static_cast<int>(found.size());
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true) && count > 0) {
        selected_ = (selected_ + 1) % count;
        scroll_to_selected_ = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true) && count > 0) {
        selected_ = (selected_ + count - 1) % count;
        scroll_to_selected_ = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_PageDown) && count > 0) {
        selected_ = std::min(count - 1, selected_ + 8);
        scroll_to_selected_ = true;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_PageUp) && count > 0) {
        selected_ = std::max(0, selected_ - 8);
        scroll_to_selected_ = true;
    }
    selected_ = count == 0 ? 0 : std::clamp(selected_, 0, count - 1);

    const core::CommandRegistry::Entry* chosen = nullptr;
    bool close = ImGui::IsKeyPressed(ImGuiKey_Escape);
    if ((ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) && count > 0) {
        chosen = found[static_cast<std::size_t>(selected_)];
    }

    const float row_h = ImGui::GetTextLineHeight() * 2.0F + ImGui::GetStyle().ItemSpacing.y;
    const float list_h = std::min(static_cast<float>(std::max(count, 1)), 10.0F) * (row_h + ImGui::GetStyle().ItemSpacing.y);
    const Tokens& tk = tokens();
    if (ImGui::BeginChild("##palette_results", ImVec2(0.0F, list_h), ImGuiChildFlags_None)) {
        if (count == 0) {
            ImGui::TextColored(color(tk.text_dim), "Nothing matches \"%s\". Try other words, or Help > User Guide.",
                               query_.c_str());
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (int i = 0; i < count; ++i) {
            const core::CommandRegistry::Entry& e = *found[static_cast<std::size_t>(i)];
            ImGui::PushID(i);
            const bool is_selected = i == selected_;
            if (ImGui::Selectable("##row", is_selected, ImGuiSelectableFlags_None, ImVec2(0.0F, row_h))) {
                chosen = &e;
            }
            if (ImGui::IsItemHovered() && ImGui::GetIO().MouseDelta.x * ImGui::GetIO().MouseDelta.x +
                                                  ImGui::GetIO().MouseDelta.y * ImGui::GetIO().MouseDelta.y > 0.0F) {
                selected_ = i;
            }
            if (is_selected && scroll_to_selected_) {
                ImGui::SetScrollHereY();
                scroll_to_selected_ = false;
            }
            const ImVec2 min = ImGui::GetItemRectMin();
            const ImVec2 max = ImGui::GetItemRectMax();
            const float pad = ImGui::GetStyle().FramePadding.x;
            const bool runnable = commands.can_run(e.info.id);
            dl->AddText(ImVec2(min.x + pad, min.y + 1.0F), runnable || !e.info.panel.empty() ? tk.text : tk.text_dim,
                        e.info.title.c_str());
            const std::string sub = e.info.category + "  >  " + e.info.where;
            dl->AddText(ImVec2(min.x + pad, min.y + ImGui::GetTextLineHeight() + 2.0F), tk.text_dim, sub.c_str());
            if (!e.info.shortcut.empty()) {
                const ImVec2 ks = ImGui::CalcTextSize(e.info.shortcut.c_str());
                dl->AddText(ImVec2(max.x - pad - ks.x, min.y + 1.0F), tk.accent, e.info.shortcut.c_str());
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();

    // The selected command, in full.
    ImGui::Separator();
    if (count > 0) {
        const core::CommandRegistry::Entry& e = *found[static_cast<std::size_t>(selected_)];
        ImGui::PushTextWrapPos(0.0F);
        ImGui::TextUnformatted(e.info.description.c_str());
        ImGui::TextColored(color(tk.text_dim), "Where: %s", e.info.where.c_str());
        if (!e.info.shortcut.empty()) {
            ImGui::TextColored(color(tk.text_dim), "Shortcut: %s%s", e.info.shortcut.c_str(),
                               e.info.scope == core::ShortcutScope::Panel ? " (click in that panel first)" : "");
        }
        ImGui::PopTextWrapPos();
        const bool runnable = commands.can_run(e.info.id);
        const char* action = runnable ? "Run (Enter)" : (!e.info.panel.empty() ? "Show me (Enter)" : "Tell me where (Enter)");
        if (ImGui::Button(action)) {
            chosen = &e;
        }
        if (!e.info.guide.empty() && host.open_guide) {
            ImGui::SameLine();
            if (ImGui::Button("Read in the guide")) {
                host.open_guide(e.info.guide);
                close = true;
            }
        }
        ImGui::SameLine();
        ImGui::TextColored(color(tk.text_faint), "Up/Down to choose, Esc to close");
    }

    if (chosen != nullptr || close) {
        ImGui::CloseCurrentPopup();
        open_ = false;
    }
    ImGui::EndPopup();
    if (chosen != nullptr) {
        activate_command(commands, *chosen, host); // after the popup: a command may open another one
    }
}

bool CommandPalette::draw_menu_search(const core::CommandRegistry& commands, const PaletteHost& host) {
    std::array<char, 128> buf{};
    std::snprintf(buf.data(), buf.size(), "%s", menu_query_.c_str());
    if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0F);
    const bool enter = ImGui::InputTextWithHint("##help_search", "Search commands...", buf.data(), buf.size(),
                                                ImGuiInputTextFlags_EnterReturnsTrue);
    menu_query_ = buf.data();
    if (menu_query_.empty()) {
        return false;
    }
    const std::vector<const core::CommandRegistry::Entry*> found = commands.search(menu_query_, 8);
    const core::CommandRegistry::Entry* chosen = enter && !found.empty() ? found.front() : nullptr;
    if (found.empty()) {
        ImGui::TextDisabled("No command matches.");
    }
    for (const core::CommandRegistry::Entry* e : found) {
        const std::string label = e->info.title + "##search_" + e->info.id;
        if (ImGui::MenuItem(label.c_str(), e->info.shortcut.empty() ? nullptr : e->info.shortcut.c_str())) {
            chosen = e;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s\nWhere: %s", e->info.description.c_str(), e->info.where.c_str());
        }
    }
    if (ImGui::MenuItem("More results...")) {
        CommandPalette::open(menu_query_);
        menu_query_.clear();
        return true;
    }
    ImGui::Separator();
    if (chosen != nullptr) {
        menu_query_.clear();
        ImGui::CloseCurrentPopup();
        activate_command(commands, *chosen, host);
        return true;
    }
    return false;
}

} // namespace baccan::ui
