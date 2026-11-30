#include "ui/panels/browser_panel.hpp"

#include "core/wav_io.hpp"
#include "plugins/plugin_scanner.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace baccan::ui {

namespace {

constexpr std::array<std::string_view, 14> kFirstPartyPresetPlugins{
    "baccan.synth",
    "baccan.drums",
    "baccan.sampler",
    "baccan.player",
    "baccan.reverb",
    "baccan.delay",
    "baccan.chorus",
    "baccan.eq3",
    "baccan.voice",
    "baccan.compressor",
    "baccan.spectrum",
    "baccan.scope",
    "baccan.vectorscope",
    "baccan.meter",
};

[[nodiscard]] char ascii_lower(char ch) noexcept {
    if (ch >= 'A' && ch <= 'Z') {
        return static_cast<char>(ch - 'A' + 'a');
    }
    return ch;
}

[[nodiscard]] bool contains_case_insensitive(std::string_view haystack,
                                             std::string_view needle) noexcept {
    if (needle.empty()) {
        return true;
    }
    if (haystack.size() < needle.size()) {
        return false;
    }
    const auto found = std::ranges::search(
        haystack, needle, [](char a, char b) noexcept {
            return ascii_lower(a) == ascii_lower(b);
        });
    return !found.empty();
}

[[nodiscard]] bool should_skip_dir(std::string_view name) noexcept {
    if (name.empty()) {
        return false;
    }
    if (name.front() == '.') {
        return true;
    }
    return name == "build" || name.starts_with("build-") || name.starts_with("cmake-build") ||
           name == "_deps" || name == "node_modules" || name == "out" || name == "target";
}

[[nodiscard]] bool has_wav_extension(const std::filesystem::path& path) {
    return core::is_supported_audio_file(path); // M16: WAV, MP3, FLAC, Ogg Vorbis
}

[[nodiscard]] const char* plugin_badge(const plugins::PluginDescriptor& pd) noexcept {
    if (pd.format == plugins::PluginFormat::Clap) {
        return pd.is_yabridge ? "[CLAP/yabridge]" : "[CLAP]";
    }
    if (pd.format == plugins::PluginFormat::Vst3) {
        return pd.is_yabridge ? "[VST3/yabridge]" : "[VST3]";
    }
    return "[Built-in]";
}

template <std::size_t N>
[[nodiscard]] int find_first_empty_insert_slot(
    const std::array<std::optional<core::DeviceInstanceModel>, N>& inserts) noexcept {
    for (std::size_t i = 0; i < N; ++i) {
        if (!inserts[i].has_value()) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

template <std::size_t N>
[[nodiscard]] std::pair<int, bool> find_or_alloc_insert_slot(
    const std::array<std::optional<core::DeviceInstanceModel>, N>& inserts,
    std::string_view plugin_id) noexcept {
    int empty_slot = -1;
    for (std::size_t i = 0; i < N; ++i) {
        const auto& ins = inserts[i];
        if (!ins.has_value()) {
            if (empty_slot < 0) {
                empty_slot = static_cast<int>(i);
            }
            continue;
        }
        if (ins->plugin_id == plugin_id) {
            return {static_cast<int>(i), true};
        }
    }
    return {(empty_slot >= 0) ? empty_slot : 0, false};
}

} // namespace

BrowserPanel::BrowserPanel(audio::AudioEngine& engine, core::CommandBus& command_bus)
    : engine_(engine)
    , bus_(command_bus) {
}

void BrowserPanel::draw_toolbar() {
    const float button_reserve = ImGui::GetFontSize() * 8.5F;
    const float search_w = std::max(80.0F, ImGui::GetContentRegionAvail().x - button_reserve);
    ImGui::SetNextItemWidth(search_w);
    ImGui::InputTextWithHint("##browser_search", "Search...", search_buf_.data(),
                             search_buf_.size());

    ImGui::SameLine();
    if (ImGui::SmallButton("Refresh")) {
        scan_samples();
    }

    ImGui::SameLine();
    const bool auditioning = engine_.is_auditioning();
    ImGui::BeginDisabled(!auditioning);
    if (auditioning) {
        ImGui::PushStyleColor(ImGuiCol_Button, palette::kMaster);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, palette::kMaster);
    }
    if (ImGui::SmallButton("Stop")) {
        engine_.stop_audition();
    }
    if (auditioning) {
        ImGui::PopStyleColor(2);
    }
    ImGui::EndDisabled();
}

void BrowserPanel::draw() {
    if (!samples_scanned_) {
        scan_samples();
    }

    if (ImGui::BeginTabBar("##browser_tabs")) {
        if (ImGui::BeginTabItem("Samples")) {
            draw_samples_tab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Plugins")) {
            draw_plugins_tab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Presets")) {
            draw_presets_tab();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

void BrowserPanel::scan_samples() {
    samples_scanned_ = true;
    selected_sample_idx_.reset();
    samples_.clear();

    std::vector<std::filesystem::path> roots = custom_roots_;
    if (roots.empty()) {
        roots.emplace_back("assets");
        if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
            roots.emplace_back(std::filesystem::path(home) / "Music");
        }
        std::error_code cwd_ec;
        if (const auto cwd = std::filesystem::current_path(cwd_ec); !cwd_ec && !cwd.empty()) {
            roots.push_back(cwd);
        }
    }

    if (!save_root_.empty()) {
        roots.insert(roots.begin(), save_root_); // first, so the sample limit never hides it
    }

    std::unordered_set<std::string> seen_paths;
    for (const auto& root : roots) {
        if (samples_.size() >= kMaxSamples) {
            break;
        }
        std::error_code ec;
        if (!std::filesystem::exists(root, ec) || !std::filesystem::is_directory(root, ec)) {
            continue;
        }

        std::filesystem::recursive_directory_iterator it(
            root, std::filesystem::directory_options::skip_permission_denied, ec);
        if (ec) {
            continue;
        }
        const std::filesystem::recursive_directory_iterator end;
        while (it != end && samples_.size() < kMaxSamples) {
            const auto& dir_entry = *it;
            std::error_code entry_ec;
            if (dir_entry.is_directory(entry_ec)) {
                const std::string dir_name = dir_entry.path().filename().string();
                if (should_skip_dir(dir_name)) {
                    it.disable_recursion_pending();
                }
            } else if (dir_entry.is_regular_file(entry_ec) &&
                       has_wav_extension(dir_entry.path())) {
                std::error_code path_ec;
                std::filesystem::path full_path =
                    std::filesystem::weakly_canonical(dir_entry.path(), path_ec);
                if (path_ec) {
                    full_path = std::filesystem::absolute(dir_entry.path(), path_ec);
                }
                if (!path_ec) {
                    std::string full_str = full_path.string();
                    if (seen_paths.insert(full_str).second) {
                        std::string folder_hint = full_path.parent_path().filename().string();
                        std::string filename = full_path.filename().string();
                        samples_.push_back(SampleEntry{
                            std::move(full_path),
                            std::move(filename),
                            std::move(full_str),
                            std::move(folder_hint),
                        });
                    }
                }
            }

            it.increment(ec);
            if (ec) {
                break;
            }
        }
    }

    std::ranges::sort(samples_, [](const SampleEntry& a, const SampleEntry& b) {
        if (a.filename != b.filename) {
            return a.filename < b.filename;
        }
        return a.path_str < b.path_str;
    });
}

void BrowserPanel::cache_presets() {
    presets_cached_ = true;
    selected_preset_idx_.reset();
    presets_.clear();

    const auto& scanner = plugins::PluginScanner::global();
    for (const std::string_view plugin_id : kFirstPartyPresetPlugins) {
        const auto dev = scanner.create_device(plugin_id, false);
        if (dev == nullptr) {
            continue;
        }
        const bool is_inst = (dev->kind() == audio::DeviceKind::Instrument);
        const char* raw_name = dev->name();
        const std::string plugin_name = (raw_name != nullptr) ? raw_name : std::string(plugin_id);
        const std::uint32_t count = dev->preset_count();
        for (std::uint32_t idx = 0; idx < count; ++idx) {
            const char* raw_preset = dev->preset_name(idx);
            const std::string pname = (raw_preset != nullptr && *raw_preset != '\0')
                                          ? std::string(raw_preset)
                                          : ("Preset " + std::to_string(idx + 1U));
            presets_.push_back(PresetEntry{
                std::string(plugin_id),
                plugin_name,
                is_inst,
                idx,
                pname,
            });
        }
    }
}

void BrowserPanel::draw_samples_tab() {
    const std::string_view filter(search_buf_.data());

    if (open_libraries_) {
        if (ImGui::SmallButton("Libraries...")) {
            open_libraries_();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Add sample libraries and choose where new samples are saved");
        }
    }
    ImGui::BeginChild("##browser_samples_list", ImVec2(0.0F, 0.0F), ImGuiChildFlags_Borders);
    std::size_t shown = 0;
    for (std::size_t i = 0; i < samples_.size(); ++i) {
        const SampleEntry& entry = samples_[i];
        if (!contains_case_insensitive(entry.filename, filter) &&
            !contains_case_insensitive(entry.folder_hint, filter)) {
            continue;
        }
        ++shown;
        ImGui::PushID(static_cast<int>(i));
        const bool is_selected = (selected_sample_idx_.has_value() && *selected_sample_idx_ == i);
        if (ImGui::Selectable(entry.filename.c_str(), is_selected,
                              ImGuiSelectableFlags_AllowDoubleClick)) {
            selected_sample_idx_ = i;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                add_sample_as_clip(entry);
            } else if (auto buf = core::load_audio_file(entry.path)) {
                engine_.start_audition(std::move(buf), 0.85F);
            }
        }
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload("BACCAN_WAV_PATH", entry.path_str.c_str(),
                                      entry.path_str.size() + 1U);
            ImGui::TextUnformatted(entry.filename.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s\nClick: Audition | Double-click: Add Audio Clip\n"
                              "Drag: to the Timeline (audio clip) or onto a drum pad",
                              entry.path_str.c_str());
        }
        ImGui::PopID();
    }

    if (shown == 0) {
        ImGui::TextDisabled(samples_.empty() ? "No .wav samples found."
                                             : "No samples match filter.");
    }
    ImGui::EndChild();
}

void BrowserPanel::draw_plugins_tab() {
    const std::string_view filter(search_buf_.data());
    const auto descriptors = plugins::PluginScanner::global().listed_descriptors();

    ImGui::BeginChild("##browser_plugins_list", ImVec2(0.0F, 0.0F), ImGuiChildFlags_Borders);
    std::size_t shown = 0;
    for (std::size_t i = 0; i < descriptors.size(); ++i) {
        const plugins::PluginDescriptor& pd = descriptors[i];
        if (pd.status != plugins::ScanStatus::Ok) {
            continue;
        }
        const char* badge = plugin_badge(pd);
        if (!contains_case_insensitive(pd.name, filter) &&
            !contains_case_insensitive(pd.id, filter) &&
            !contains_case_insensitive(pd.vendor, filter) &&
            !contains_case_insensitive(badge, filter)) {
            continue;
        }
        ++shown;
        const std::string label = std::string(badge) + " " + pd.name;
        ImGui::PushID(static_cast<int>(i));
        const bool is_selected = (selected_plugin_idx_.has_value() && *selected_plugin_idx_ == i);
        if (ImGui::Selectable(label.c_str(), is_selected,
                              ImGuiSelectableFlags_AllowDoubleClick)) {
            selected_plugin_idx_ = i;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                load_plugin_on_target_track(pd.id, pd.is_instrument, pd.is_effect, pd.name);
            }
        }
        if (ImGui::BeginDragDropSource()) {
            ImGui::SetDragDropPayload("BACCAN_PLUGIN_ID", pd.id.c_str(), pd.id.size() + 1U);
            ImGui::TextUnformatted(label.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s (%s)\nVendor: %s\nDouble-click / Drag: Load onto Track",
                              pd.name.c_str(), pd.id.c_str(),
                              pd.vendor.empty() ? "Unknown" : pd.vendor.c_str());
        }
        ImGui::PopID();
    }

    if (shown == 0) {
        ImGui::TextDisabled("No plugins match filter.");
    }
    ImGui::EndChild();
}

void BrowserPanel::draw_presets_tab() {
    if (!presets_cached_) {
        cache_presets();
    }

    const std::string_view filter(search_buf_.data());

    ImGui::BeginChild("##browser_presets_list", ImVec2(0.0F, 0.0F), ImGuiChildFlags_Borders);
    std::size_t shown = 0;
    for (std::size_t i = 0; i < presets_.size(); ++i) {
        const PresetEntry& entry = presets_[i];
        if (!contains_case_insensitive(entry.preset_name, filter) &&
            !contains_case_insensitive(entry.plugin_name, filter) &&
            !contains_case_insensitive(entry.plugin_id, filter)) {
            continue;
        }
        ++shown;
        const std::string label = entry.plugin_name + " :: " + entry.preset_name;
        ImGui::PushID(static_cast<int>(i));
        const bool is_selected = (selected_preset_idx_.has_value() && *selected_preset_idx_ == i);
        if (ImGui::Selectable(label.c_str(), is_selected,
                              ImGuiSelectableFlags_AllowDoubleClick)) {
            selected_preset_idx_ = i;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                apply_preset(entry);
            }
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s\nPlugin: %s (%s)\nDouble-click: Load & Apply Preset",
                              entry.preset_name.c_str(), entry.plugin_name.c_str(),
                              entry.plugin_id.c_str());
        }
        ImGui::PopID();
    }

    if (shown == 0) {
        ImGui::TextDisabled(presets_.empty() ? "No presets available."
                                             : "No presets match filter.");
    }
    ImGui::EndChild();
}

void BrowserPanel::add_sample_as_clip(const SampleEntry& entry) const {
    auto buf = core::load_audio_file(entry.path);
    if (buf == nullptr || buf->frame_count() == 0U) {
        return;
    }

    const core::ProjectModel& proj = bus_.model();
    std::uint32_t target_tid = 0U;
    double start_beat = 0.0;
    for (const core::TrackModel& trk : proj.tracks) {
        if (trk.kind == core::TrackCategory::Audio) {
            target_tid = trk.track_id;
            for (const core::ClipModel& clip : trk.clips) {
                start_beat = std::max(start_beat, clip.start_beat + clip.length_beats);
            }
            break;
        }
    }

    if (target_tid == 0U) {
        target_tid = bus_.create_track(core::TrackCategory::Audio, entry.path.stem().string(),
                                       0x56B870FF, "");
    }
    if (target_tid == 0U) {
        return;
    }

    const double dur_sec =
        static_cast<double>(buf->frame_count()) /
        std::max(1.0, static_cast<double>(buf->sample_rate));
    const auto tempo = proj.transport.tempo_map();
    const double dur_beats = std::max(
        0.25, tempo.beat_at_seconds(tempo.seconds_at(start_beat) + dur_sec) - start_beat);
    (void)bus_.create_audio_clip(target_tid, entry.path.stem().string(), start_beat, dur_beats,
                                 entry.path_str, std::move(buf));
}

void BrowserPanel::load_plugin_on_target_track(const std::string& plugin_id, bool is_instrument,
                                               bool is_effect,
                                               const std::string& plugin_name) const {
    const core::ProjectModel& proj = bus_.model();
    const std::uint32_t active_tid = engine_.active_midi_track_id();
    const core::TrackModel* active_trk = proj.find_track(active_tid);

    if (is_instrument) {
        std::uint32_t target_tid = 0U;
        if (active_trk != nullptr && active_trk->kind == core::TrackCategory::Instrument) {
            target_tid = active_trk->track_id;
        } else {
            for (const core::TrackModel& trk : proj.tracks) {
                if (trk.kind == core::TrackCategory::Instrument) {
                    target_tid = trk.track_id;
                    break;
                }
            }
        }
        if (target_tid != 0U) {
            (void)bus_.load_device(target_tid, -1, plugin_id);
            engine_.set_active_midi_track_id(target_tid);
        } else {
            const std::uint32_t created_tid = bus_.create_track(
                core::TrackCategory::Instrument, plugin_name, 0xE0A030FF, plugin_id);
            if (created_tid != 0U) {
                engine_.set_active_midi_track_id(created_tid);
            }
        }
        return;
    }

    if (!is_effect) {
        return;
    }

    const core::TrackModel* target_trk = active_trk;
    if (target_trk == nullptr && !proj.tracks.empty()) {
        target_trk = &proj.tracks.front();
    }

    if (target_trk != nullptr) {
        const int slot = find_first_empty_insert_slot(target_trk->inserts);
        (void)bus_.load_device(target_trk->track_id, slot, plugin_id);
    } else {
        const int slot = find_first_empty_insert_slot(proj.master.inserts);
        (void)bus_.load_device(0U, slot, plugin_id);
    }
}

void BrowserPanel::apply_preset(const PresetEntry& entry) const {
    const core::ProjectModel& proj = bus_.model();
    const core::TrackModel* active_trk = proj.find_track(engine_.active_midi_track_id());

    std::uint32_t target_tid = 0U;
    int slot_index = -1;

    if (entry.is_instrument) {
        if (active_trk != nullptr && active_trk->kind == core::TrackCategory::Instrument) {
            target_tid = active_trk->track_id;
        } else if (const auto* trk1 = proj.find_track(1U);
                   trk1 != nullptr && trk1->kind == core::TrackCategory::Instrument) {
            target_tid = trk1->track_id;
        } else {
            for (const core::TrackModel& trk : proj.tracks) {
                if (trk.kind == core::TrackCategory::Instrument) {
                    target_tid = trk.track_id;
                    break;
                }
            }
        }

        if (target_tid == 0U) {
            target_tid = bus_.create_track(core::TrackCategory::Instrument, entry.plugin_name,
                                           0xE0A030FF, entry.plugin_id);
            if (target_tid == 0U) {
                return;
            }
        } else {
            const core::TrackModel* trk = bus_.model().find_track(target_tid);
            if (trk == nullptr) {
                return;
            }
            if (!trk->instrument.has_value() || trk->instrument->plugin_id != entry.plugin_id) {
                if (!bus_.load_device(target_tid, -1, entry.plugin_id)) {
                    return;
                }
            }
        }
        engine_.set_active_midi_track_id(target_tid);
        slot_index = -1;
    } else {
        const core::TrackModel* target_trk = active_trk;
        if (target_trk == nullptr) {
            target_trk = proj.find_track(1U);
        }
        if (target_trk == nullptr && !proj.tracks.empty()) {
            target_trk = &proj.tracks.front();
        }

        target_tid = (target_trk != nullptr) ? target_trk->track_id : 0U;
        const auto [slot, already_loaded] =
            (target_trk != nullptr)
                ? find_or_alloc_insert_slot(target_trk->inserts, entry.plugin_id)
                : find_or_alloc_insert_slot(proj.master.inserts, entry.plugin_id);
        slot_index = slot;
        if (!already_loaded && !bus_.load_device(target_tid, slot_index, entry.plugin_id)) {
            return;
        }
    }

    const core::TrackModel* final_trk =
        (target_tid != 0U) ? bus_.model().find_track(target_tid) : nullptr;
    const bool is_aux = (final_trk != nullptr && final_trk->kind == core::TrackCategory::Aux);

    auto proto = plugins::PluginScanner::global().create_device(entry.plugin_id, is_aux);
    if (proto == nullptr || !proto->load_preset(entry.preset_index)) {
        return;
    }

    std::vector<std::pair<std::uint32_t, float>> batch;
    const std::uint32_t param_count = proto->param_count();
    batch.reserve(param_count);
    for (std::uint32_t i = 0; i < param_count; ++i) {
        const audio::ParamInfo info = proto->param_info(i);
        if (info.sample_slot >= 0) {
            continue; // a factory preset leaves the pad sample settings alone
        }
        batch.emplace_back(info.id, proto->get_param_normalized(info.id));
    }

    if (bus_.set_device_params_batch(target_tid, slot_index, batch,
                                     "Load Preset: " + entry.preset_name)) {
        for (const auto& [param_id, norm_val] : batch) {
            engine_.submit_command(audio::EngineCommand::make_device_param(
                target_tid, static_cast<std::int8_t>(slot_index), param_id, norm_val));
        }
    }
}

} // namespace baccan::ui
