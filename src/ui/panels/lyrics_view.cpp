#include "ui/panels/lyrics_view.hpp"

#include "core/lyrics.hpp"
#include "ui/fonts.hpp"
#include "ui/icons.hpp"
#include "ui/kit.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace baccan::ui {

namespace {

constexpr float kMinTextSize = 18.0F;
constexpr float kMaxTextSize = 120.0F;

int resize_string(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* str = static_cast<std::string*>(data->UserData);
        str->resize(static_cast<std::size_t>(data->BufTextLen));
        data->Buf = str->data();
    }
    return 0;
}

bool input_multiline(const char* label, std::string& text, ImVec2 size) {
    return ImGui::InputTextMultiline(label, text.data(), text.capacity() + 1, size,
                                     ImGuiInputTextFlags_CallbackResize, resize_string, &text);
}

/// Draws `text` word-wrapped and centred in [x0, x1] from `y` at the current font; returns the
/// height used.
float draw_centered(ImDrawList* dl, const std::string& text, float x0, float x1, float y, ImU32 color) {
    const float line_h = ImGui::GetTextLineHeight();
    float used = 0.0F;
    for (const std::string& line : wrap_words(text, x1 - x0)) {
        const float w = ImGui::CalcTextSize(line.c_str()).x;
        dl->AddText(ImVec2(x0 + std::max(0.0F, (x1 - x0 - w) * 0.5F), y + used), color, line.c_str());
        used += line_h;
    }
    return used;
}

float centered_height(const std::string& text, float width) {
    return static_cast<float>(wrap_words(text, width).size()) * ImGui::GetTextLineHeight();
}

std::string bar_beat_label(const core::TempoMap& map, double beat) {
    const core::TempoMap::BarPosition pos = map.bar_at(beat);
    char buf[32]{};
    std::snprintf(buf, sizeof buf, "%d.%d", pos.bar, static_cast<int>(std::floor(pos.beat_in_bar + 1e-6)) + 1);
    return buf;
}

} // namespace

std::vector<std::string> wrap_words(const std::string& text, float max_width) {
    std::vector<std::string> out;
    std::string line;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = text.find(' ', pos);
        if (end == std::string::npos) {
            end = text.size();
        }
        const std::string word = text.substr(pos, end - pos);
        pos = end + 1;
        if (word.empty()) {
            continue;
        }
        const std::string candidate = line.empty() ? word : line + " " + word;
        if (!line.empty() && ImGui::CalcTextSize(candidate.c_str()).x > max_width) {
            out.push_back(line);
            line = word;
        } else {
            line = candidate;
        }
    }
    if (!line.empty()) {
        out.push_back(line);
    }
    return out;
}

LyricsView::LyricsView(audio::AudioEngine& engine, core::CommandBus& bus) : engine_(engine), bus_(bus) {}

double LyricsView::playhead() const { return std::max(0.0, engine_.transport().beat_position()); }

double LyricsView::new_line_beats(double beat) const {
    const core::TempoMap map = bus_.model().transport.tempo_map();
    return std::max(1, bars_per_line_) * map.bar_at(beat).beats_per_bar;
}

void LyricsView::begin_sync() {
    const auto& lines = bus_.model().lyrics;
    sync_ids_.clear();
    for (const core::LyricLineModel& l : lines) {
        sync_ids_.push_back(l.line_id);
    }
    // Start with the line on screen (or the next one): playing from the top syncs the whole song,
    // playing from the second verse keeps the first.
    const double beat = playhead();
    int first = core::lyric_line_at(lines, beat);
    if (first < 0) {
        first = core::next_lyric_line(lines, beat);
    }
    sync_next_ = first < 0 ? 0 : static_cast<std::size_t>(first);
    sync_open_ = 0;
    syncing_ = !sync_ids_.empty();
}

void LyricsView::end_sync() noexcept {
    syncing_ = false;
    sync_open_ = 0;
}

void LyricsView::tap() {
    if (!syncing_) {
        return;
    }
    if (sync_next_ >= sync_ids_.size()) {
        tap_gap(); // every line is placed: the last tap ends the last line
        end_sync();
        return;
    }
    const std::uint32_t id = sync_ids_[sync_next_++];
    if (bus_.tap_lyric_line(id, playhead(), sync_open_)) {
        sync_open_ = id;
    }
}

void LyricsView::tap_gap() {
    if (!syncing_ || sync_open_ == 0U) {
        return;
    }
    if (const core::LyricLineModel* l = bus_.model().find_lyric_line(sync_open_); l != nullptr) {
        const double beat = playhead();
        if (beat > l->start_beat) {
            (void)bus_.update_lyric_line(l->line_id, l->start_beat, beat - l->start_beat, {});
        }
    }
    sync_open_ = 0;
}

void LyricsView::handle_keys() {
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) || ImGui::GetIO().WantTextInput) {
        return;
    }
    if (syncing_ && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))) {
        tap();
    }
    if (syncing_ && ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) {
        tap_gap();
    }
    if (syncing_ && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        end_sync();
    }
}

void LyricsView::draw_toolbar() {
    static constexpr std::array<kit::Choice, 2> kModes{{
        {"Prompt", icons::kMic, "Read the lyrics in big type while the song plays"},
        {"Edit", icons::kPencil, "Paste and edit the song text"},
    }};
    int mode = mode_ == Mode::Prompt ? 0 : 1;
    if (kit::segmented("##lyrics_mode", &mode, kModes, kit::button_width("Prompt") + kit::button_width("Edit") +
                                                           ImGui::GetFrameHeight() * 2.0F)) {
        mode_ = mode == 0 ? Mode::Prompt : Mode::Edit;
    }
    ImGui::SameLine();
    if (kit::icon_button("##lyrics_sync", icons::kTimer,
                         syncing_ ? "Stop tap sync (Esc)"
                                  : "Tap sync: play the song and press Enter as each line begins",
                         syncing_)) {
        if (syncing_) {
            end_sync();
        } else {
            begin_sync();
        }
    }
    if (mode_ == Mode::Prompt) {
        kit::same_line_or_wrap(kit::zoom_buttons_width());
        (void)kit::zoom_buttons("##lyrics_size", &text_size_, kMinTextSize, kMaxTextSize, "text size");
    }
}

void LyricsView::draw_sync_bar() {
    std::string next = "every line is placed";
    if (sync_next_ < sync_ids_.size()) {
        if (const core::LyricLineModel* l = bus_.model().find_lyric_line(sync_ids_[sync_next_]); l != nullptr) {
            next = l->text;
        }
    }
    char head[64]{};
    std::snprintf(head, sizeof head, "Tap sync  %zu/%zu", std::min(sync_next_, sync_ids_.size()), sync_ids_.size());
    kit::pill(head, tokens().accent);
    ImGui::SameLine();
    if (kit::button("Tap (Enter)")) {
        tap();
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(sync_open_ == 0U);
    if (kit::button("End line (Backspace)")) {
        tap_gap();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (kit::button("Stop (Esc)")) {
        end_sync();
    }
    kit::text_fit("Next: " + next, 0.0F, ImGui::GetColorU32(ImGuiCol_TextDisabled));
}

void LyricsView::draw() {
    // A line deleted or an undo while syncing: drop ids that are gone.
    if (syncing_) {
        std::erase_if(sync_ids_, [this](std::uint32_t id) { return bus_.model().find_lyric_line(id) == nullptr; });
        if (bus_.model().find_lyric_line(sync_open_) == nullptr) {
            sync_open_ = 0;
        }
        sync_next_ = std::min(sync_next_, sync_ids_.size());
        if (sync_ids_.empty()) {
            end_sync();
        }
    }
    handle_keys();
    if (syncing_) {
        draw_sync_bar();
        ImGui::Separator();
    }
    if (mode_ == Mode::Edit || bus_.model().lyrics.empty()) {
        draw_editor();
    } else {
        draw_prompt();
    }
}

void LyricsView::draw_prompt() {
    const auto& lines = bus_.model().lyrics;
    const core::TempoMap map = bus_.model().transport.tempo_map();
    const double beat = playhead();
    const int cur = core::lyric_line_at(lines, beat);
    const int next = cur >= 0 ? (static_cast<std::size_t>(cur) + 1 < lines.size() ? cur + 1 : -1)
                              : core::next_lyric_line(lines, beat);
    const int prev = cur >= 0 ? cur - 1 : (next >= 0 ? next - 1 : static_cast<int>(lines.size()) - 1);

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    if (avail.x < 8.0F || avail.y < 8.0F) {
        return;
    }
    ImGui::InvisibleButton("##prompt", avail);
    if (ImGui::IsItemHovered() && ImGui::GetIO().KeyCtrl && ImGui::GetIO().MouseWheel != 0.0F) {
        text_size_ = std::clamp(text_size_ + ImGui::GetIO().MouseWheel * 4.0F, kMinTextSize, kMaxTextSize);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, ImVec2(origin.x + avail.x, origin.y + avail.y), IM_COL32(0, 0, 0, 255));
    const float pad = 16.0F * kit::scale();
    const float x0 = origin.x + pad;
    const float x1 = origin.x + avail.x - pad;
    const ImU32 white = IM_COL32(255, 255, 255, 255);

    // The main line: the one being sung, or the next one (dim) with a count-in during a gap.
    const int main = cur >= 0 ? cur : next;
    const float big = text_size_;
    const float small = std::max(kMinTextSize * 0.8F, big * 0.5F);
    float main_h = 0.0F;
    if (main >= 0) {
        const fonts::Scoped f(fonts::strong(), big);
        main_h = centered_height(lines[static_cast<std::size_t>(main)].text, x1 - x0);
    }
    float next_h = 0.0F;
    const int after = cur >= 0 ? next : (next >= 0 && static_cast<std::size_t>(next) + 1 < lines.size() ? next + 1 : -1);
    if (after >= 0) {
        const fonts::Scoped f(fonts::regular(), small);
        next_h = centered_height(lines[static_cast<std::size_t>(after)].text, x1 - x0);
    }
    const float gap = pad;
    float prev_h = 0.0F;
    if (prev >= 0) {
        const fonts::Scoped f(fonts::regular(), small);
        prev_h = ImGui::GetTextLineHeight();
    }
    // The main line sits a little above the middle; the previous line above it, the next below.
    float y = origin.y + std::max(pad, (avail.y - main_h) * 0.42F);
    if (prev >= 0 && y - gap - prev_h > origin.y) {
        const fonts::Scoped f(fonts::regular(), small);
        const auto lines_prev = wrap_words(lines[static_cast<std::size_t>(prev)].text, x1 - x0);
        if (!lines_prev.empty()) {
            const std::string& last = lines_prev.back(); // its end, which is what was just sung
            const float w = ImGui::CalcTextSize(last.c_str()).x;
            dl->AddText(ImVec2(x0 + std::max(0.0F, (x1 - x0 - w) * 0.5F), y - gap - prev_h), IM_COL32(255, 255, 255, 70),
                        last.c_str());
        }
    }
    if (main >= 0) {
        const core::LyricLineModel& l = lines[static_cast<std::size_t>(main)];
        {
            const fonts::Scoped f(fonts::strong(), big);
            draw_centered(dl, l.text, x0, x1, y, cur >= 0 ? white : IM_COL32(255, 255, 255, 110));
        }
        y += main_h + gap * 0.5F;
        const float bar_h = std::max(3.0F, 4.0F * kit::scale());
        if (cur >= 0) {
            // How far into the line the song is.
            const auto t = static_cast<float>(std::clamp((beat - l.start_beat) / std::max(1e-6, l.length_beats), 0.0, 1.0));
            dl->AddRectFilled(ImVec2(x0, y), ImVec2(x1, y + bar_h), IM_COL32(255, 255, 255, 30), bar_h);
            dl->AddRectFilled(ImVec2(x0, y), ImVec2(x0 + (x1 - x0) * t, y + bar_h), tokens().accent, bar_h);
        } else {
            // Count-in: the beats left before the line, from 4 down.
            const double left = l.start_beat - beat;
            const fonts::Scoped f(fonts::strong(), small);
            char count[48]{};
            if (left <= 4.0) {
                std::snprintf(count, sizeof count, "%d", static_cast<int>(std::ceil(left - 1e-6)));
            } else {
                const double secs = map.seconds_at(l.start_beat) - map.seconds_at(beat);
                std::snprintf(count, sizeof count, "in %.0f s  (bar %s)", std::ceil(secs),
                              bar_beat_label(map, l.start_beat).c_str());
            }
            const float w = ImGui::CalcTextSize(count).x;
            dl->AddText(ImVec2(x0 + (x1 - x0 - w) * 0.5F, y), left <= 4.0 ? tokens().accent : IM_COL32(255, 255, 255, 120),
                        count);
            y += ImGui::GetTextLineHeight() - bar_h;
        }
        y += bar_h + gap;
    } else {
        const fonts::Scoped f(fonts::regular(), small);
        draw_centered(dl, "End of the lyrics", x0, x1, y, IM_COL32(255, 255, 255, 90));
    }
    if (after >= 0 && y + next_h <= origin.y + avail.y) {
        const fonts::Scoped f(fonts::regular(), small);
        draw_centered(dl, lines[static_cast<std::size_t>(after)].text, x0, x1, y, IM_COL32(255, 255, 255, 150));
    }
}

void LyricsView::draw_editor() {
    const core::ProjectModel& proj = bus_.model();
    const core::TempoMap map = proj.transport.tempo_map();
    const std::string project_text = core::lyrics_text(proj.lyrics);
    if (project_text != synced_text_ && !box_active_) {
        text_ = project_text; // an undo, the Timeline or MCP changed the lines
        synced_text_ = project_text;
    }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float row_h = ImGui::GetFrameHeightWithSpacing();
    const bool have_lines = !proj.lyrics.empty();
    const float list_h = have_lines ? std::max(row_h * 3.0F, (avail.y - row_h * 2.0F) * 0.45F) : 0.0F;
    const float box_h = std::max(row_h * 3.0F, avail.y - list_h - row_h * 2.2F);
    if (!have_lines) {
        ImGui::TextWrapped("Paste the song's text below, one line per line (blank lines are skipped), then place it "
                           "on the Timeline. Then drag the lines in the Timeline's Lyrics lane, or use tap sync.");
    }
    (void)input_multiline("##lyrics_text", text_, ImVec2(-1.0F, box_h - (have_lines ? 0.0F : row_h * 1.5F)));
    box_active_ = ImGui::IsItemActive();

    const bool changed = core::split_lyrics_text(text_) != core::split_lyrics_text(project_text);
    ImGui::BeginDisabled(!changed);
    const double at = std::floor(playhead() + 1e-6);
    if (kit::button(have_lines ? "Apply changes" : "Place on the Timeline")) {
        (void)bus_.set_lyrics_text(text_, at, new_line_beats(at));
        synced_text_.clear(); // reload what the project made of it
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (have_lines) {
            ImGui::SetTooltip("Lines you kept keep their place; new lines go after the line before them.");
        } else {
            ImGui::SetTooltip("The first line starts at the playhead (bar %s), the others one after the other.",
                              bar_beat_label(map, at).c_str());
        }
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.0F * kit::scale());
    if (ImGui::InputInt("bars per new line", &bars_per_line_)) {
        bars_per_line_ = std::clamp(bars_per_line_, 1, 16);
    }
    if (have_lines) {
        kit::same_line_or_wrap(kit::button_width("Remove all"));
        if (kit::button("Remove all")) {
            end_sync();
            (void)bus_.clear_lyrics();
        }
    }
    if (!have_lines) {
        return;
    }

    // The placed lines: click to jump there, right-click to move or delete.
    kit::caption("Lines (click: go there, right-click: more)");
    if (ImGui::BeginChild("##lyrics_lines", ImVec2(-1.0F, 0.0F), ImGuiChildFlags_Borders)) {
        const int cur = core::lyric_line_at(proj.lyrics, playhead());
        std::uint32_t remove = 0;
        std::uint32_t to_playhead = 0;
        for (std::size_t i = 0; i < proj.lyrics.size(); ++i) {
            const core::LyricLineModel& l = proj.lyrics[i];
            ImGui::PushID(static_cast<int>(l.line_id));
            if (ImGui::Selectable("##line", static_cast<int>(i) == cur)) {
                engine_.seek_to_beat(l.start_beat);
            }
            if (ImGui::BeginPopupContextItem("##line_menu")) {
                if (ImGui::MenuItem("Start at the playhead")) {
                    to_playhead = l.line_id;
                }
                if (ImGui::MenuItem("Delete line")) {
                    remove = l.line_id;
                }
                ImGui::EndPopup();
            }
            ImGui::SameLine(ImGui::GetStyle().ItemSpacing.x);
            ImGui::TextDisabled("%s", bar_beat_label(map, l.start_beat).c_str());
            ImGui::SameLine(70.0F * kit::scale());
            ImGui::TextUnformatted(l.text.c_str());
            ImGui::PopID();
        }
        if (to_playhead != 0U) {
            if (const core::LyricLineModel* l = proj.find_lyric_line(to_playhead); l != nullptr) {
                (void)bus_.update_lyric_line(l->line_id, playhead(), l->length_beats, {});
            }
        }
        if (remove != 0U) {
            (void)bus_.delete_lyric_line(remove);
        }
    }
    ImGui::EndChild();
}

} // namespace baccan::ui
