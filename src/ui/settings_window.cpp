#include "ui/settings_window.hpp"

#include "ui/icons.hpp"
#include "ui/kit.hpp"

#include "core/asset_cache.hpp"
#include "core/job_registry.hpp"
#include "core/sample_library.hpp"
#include "core/user_presets.hpp"

#include "audio/port_labels.hpp"

#include "audio/alsa_backend.hpp"
#include "plugins/plugin_scanner.hpp"
#include "ui/renderer.hpp"
#include "ui/theme.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <vector>
#include <string_view>
#include <utility>

namespace baccan::ui {

namespace {

namespace fs = std::filesystem;

constexpr std::array<std::uint32_t, 7> kBufferSizes{64, 128, 256, 512, 1024, 2048, 4096};
constexpr std::array<std::uint32_t, 6> kSampleRates{44100, 48000, 88200, 96000, 176400, 192000};

fs::path home_dir() {
    const char* h = std::getenv("HOME");
    return h != nullptr ? fs::path(h) : fs::path{};
}

const char* port_label(const audio::AudioEngine::PortInfo& p) {
    return p.alias.empty() ? p.name.c_str() : p.alias.c_str();
}

void help_marker(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0F);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

std::string ports_pair(const std::vector<std::string>& v, std::size_t i) {
    return i < v.size() ? v[i] : std::string{};
}

void set_pair(std::vector<std::string>& v, const std::string& l, const std::string& r) {
    v.clear();
    if (!l.empty() || !r.empty()) {
        v.push_back(l.empty() ? r : l);
        v.push_back(r.empty() ? l : r);
    }
}

} // namespace

SettingsWindow::SettingsWindow(SettingsHost host) : host_(std::move(host)) {}

SettingsWindow::~SettingsWindow() {
    scan_cancel_.store(true);
    if (scan_thread_.joinable()) {
        scan_thread_.join();
    }
    if (yabridge_thread_.joinable()) {
        yabridge_thread_.join();
    }
    if (wine_thread_.joinable()) {
        wine_thread_.join();
    }
}

void SettingsWindow::open_section(std::string_view name) {
    open_ = true;
    static constexpr std::array<std::pair<std::string_view, Section>, 6> kMap{{
        {"audio", Section::Audio},
        {"midi", Section::Midi},
        {"plugins", Section::Plugins},
        {"mcp", Section::Mcp},
        {"interface", Section::Interface},
        {"library", Section::Library},
    }};
    for (const auto& [key, sec] : kMap) {
        if (key == name) {
            section_ = sec;
        }
    }
}

// ---- Folder dialog ------------------------------------------------------------------------------

void SDLCALL SettingsWindow::on_folder_chosen(void* userdata, const char* const* files,
                                              int /*filter*/) {
    auto* self = static_cast<SettingsWindow*>(userdata);
    const std::scoped_lock lock(self->folder_mutex_);
    if (files != nullptr && files[0] != nullptr) {
        self->folder_result_ = files[0];
    } else {
        self->folder_target_ = FolderTarget::None;
    }
}

void SettingsWindow::request_folder(FolderTarget target) {
    {
        const std::scoped_lock lock(folder_mutex_);
        folder_target_ = target;
        folder_result_.clear();
    }
    SDL_ShowOpenFolderDialog(&SettingsWindow::on_folder_chosen, this, host_.window, nullptr,
                             false);
}

void SettingsWindow::poll_folder_result() {
    FolderTarget target = FolderTarget::None;
    std::string path;
    {
        const std::scoped_lock lock(folder_mutex_);
        if (folder_result_.empty()) {
            return;
        }
        target = folder_target_;
        path.swap(folder_result_);
        folder_target_ = FolderTarget::None;
    }
    auto& s = host_.settings;
    const auto add = [&path](std::vector<std::string>& v) {
        if (std::ranges::find(v, path) == v.end()) {
            v.push_back(path);
            return true;
        }
        return false;
    };
    switch (target) {
    case FolderTarget::PluginPath:
        if (add(s.plugins.extra_paths)) {
            host_.mark_dirty();
        }
        break;
    case FolderTarget::WinePrefix:
        if (add(s.plugins.extra_wine_prefixes)) {
            host_.mark_dirty();
            refresh_wine();
        }
        break;
    case FolderTarget::BrowserDir:
        if (add(s.browser_dirs)) {
            host_.mark_dirty();
            host_.library_changed();
        }
        break;
    case FolderTarget::FlpSampleDir:
        if (add(s.flp_sample_dirs)) {
            host_.mark_dirty();
        }
        break;
    case FolderTarget::SampleSave:
        set_folder(target, path);
        break;
    case FolderTarget::None:
        break;
    }
}

void SettingsWindow::set_folder(FolderTarget target, const std::string& path) {
    if (target == FolderTarget::SampleSave) {
        host_.settings.sample_save_dir = path;
        host_.mark_dirty();
        host_.library_changed();
    }
}

void SettingsWindow::draw_folder_row(const char* label, const std::string& value,
                                     const std::filesystem::path& effective,
                                     const char* default_text, FolderTarget target) {
    namespace fs = std::filesystem;
    ImGui::PushID(label);
    ImGui::TextUnformatted(label);
    if (value.empty()) {
        ImGui::TextDisabled("Default: %s", default_text);
    } else {
        ImGui::TextWrapped("%s", value.c_str());
    }
    // Free space of the disk that would receive the files (nearest existing parent folder).
    std::error_code ec;
    fs::path probe = value.empty() ? effective : fs::path(value);
    while (!probe.empty() && !fs::exists(probe, ec) && probe != probe.parent_path()) {
        probe = probe.parent_path();
    }
    if (const fs::space_info info = fs::space(probe, ec); !ec) {
        ImGui::TextDisabled("%.1f GB free on that disk",
                            static_cast<double>(info.available) / (1024.0 * 1024.0 * 1024.0));
    }
    if (ImGui::Button("Choose...")) {
        request_folder(target);
    }
    if (!value.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Use default")) {
            set_folder(target, {});
        }
    }
    ImGui::PopID();
    ImGui::Spacing();
}

bool SettingsWindow::draw_path_list(const char* id, std::vector<std::string>& paths,
                                    FolderTarget target, const char* add_label) {
    bool changed = false;
    ImGui::PushID(id);
    if (paths.empty()) {
        ImGui::TextDisabled("(none)");
    }
    for (std::size_t i = 0; i < paths.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        std::error_code ec;
        const bool exists = fs::is_directory(paths[i], ec);
        if (ImGui::SmallButton("Remove")) {
            paths.erase(paths.begin() + static_cast<std::ptrdiff_t>(i));
            changed = true;
            ImGui::PopID();
            break;
        }
        ImGui::SameLine();
        if (exists) {
            ImGui::TextUnformatted(paths[i].c_str());
        } else {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().danger), "%s  (missing)",
                               paths[i].c_str());
        }
        ImGui::PopID();
    }
    if (ImGui::Button(add_label)) {
        request_folder(target);
    }
    ImGui::PopID();
    if (changed) {
        host_.mark_dirty();
    }
    return changed;
}

// ---- Main window ---------------------------------------------------------------------------------

void SettingsWindow::draw() {
    join_finished_jobs();
    poll_folder_result();
    if (!open_) {
        return;
    }
    const float fs = ImGui::GetFontSize();
    ImGui::SetNextWindowSize(ImVec2(fs * 58.0F, fs * 36.0F), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Settings###baccan_settings", &open_, ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }

    static constexpr std::array<const char*, static_cast<int>(Section::Count)> kNames{
        "Audio", "MIDI", "Plugins", "MCP", "Interface", "Library"};
    ImGui::BeginChild("##settings_nav", ImVec2(fs * 9.0F, 0.0F), ImGuiChildFlags_Borders);
    for (int i = 0; i < static_cast<int>(Section::Count); ++i) {
        if (ImGui::Selectable(kNames[static_cast<std::size_t>(i)],
                              section_ == static_cast<Section>(i))) {
            section_ = static_cast<Section>(i);
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("##settings_body", ImVec2(0.0F, 0.0F));
    switch (section_) {
    case Section::Audio:
        draw_audio();
        break;
    case Section::Midi:
        draw_midi();
        break;
    case Section::Plugins:
        draw_plugins();
        break;
    case Section::Mcp:
        draw_mcp();
        break;
    case Section::Interface:
        draw_interface();
        break;
    case Section::Library:
        draw_library();
        break;
    case Section::Count:
        break;
    }
    ImGui::EndChild();
    ImGui::End();
}

void SettingsWindow::refresh_ports() {
    playback_ports_ = host_.engine.list_ports(audio::AudioEngine::PortKind::AudioPlayback);
    capture_ports_ = host_.engine.list_ports(audio::AudioEngine::PortKind::AudioCapture);
    midi_ports_ = host_.engine.list_ports(audio::AudioEngine::PortKind::MidiSource);
    std::vector<audio::AlsaChoice> raw_play;
    for (const auto& d : audio::AlsaBackend::list_pcm_devices(false)) {
        raw_play.push_back(audio::describe_alsa_pcm(d.name, d.description));
    }
    alsa_play_ = audio::simplify_alsa_list(raw_play, true);

    std::vector<audio::AlsaChoice> raw_cap;
    for (const auto& d : audio::AlsaBackend::list_pcm_devices(true)) {
        raw_cap.push_back(audio::describe_alsa_pcm(d.name, d.description));
    }
    alsa_cap_ = audio::simplify_alsa_list(raw_cap, true);
    ports_loaded_ = true;
}

// ---- Audio ---------------------------------------------------------------------------------------

void SettingsWindow::draw_audio() {
    const auto& tel = host_.engine.telemetry();
    if (!audio_edit_init_) {
        audio_edit_ = host_.settings.audio;
        audio_edit_init_ = true;
    }
    if (!ports_loaded_) {
        refresh_ports();
    }

    ImGui::SeparatorText("Engine status");
    const bool live = tel.jack_connected.load() || host_.engine.is_alsa();
    ImGui::Text("Backend: %s", host_.engine.backend_name().c_str());
    if (live) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().success), "Running");
    } else {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().danger),
                           "No audio server: Baccan runs on a simulated clock (no sound).");
        ImGui::PushTextWrapPos(0.0F);
        ImGui::TextDisabled(
            "Start JACK, or on PipeWire install the JACK bridge (Debian/Ubuntu: "
            "'sudo apt install pipewire-jack', then run Baccan with 'pw-jack baccan-studio' or "
            "enable the system-wide libjack replacement), then press Restart.");
        ImGui::PopTextWrapPos();
    }
    const std::uint32_t sr = tel.sample_rate.load();
    const std::uint32_t buf = tel.buffer_size.load();
    ImGui::Text("Sample rate: %u Hz   Buffer: %u frames   Latency: %.1f ms", sr, buf,
                sr > 0U ? 1000.0 * buf / sr : 0.0);
    ImGui::Text("CPU load: %.1f %%   Xruns: %u", static_cast<double>(tel.cpu_load_percent.load()),
                tel.xrun_count.load());

    ImGui::SeparatorText("Backend");
    {
        static constexpr std::array<const char*, 3> kKeys{"auto", "jack", "alsa"};
        static constexpr std::array<const char*, 3> kNames{
            "Automatic (JACK / PipeWire, fallback ALSA)", "JACK / PipeWire", "Direct ALSA"};
        int cur = 0;
        for (int i = 0; i < 3; ++i) {
            if (audio_edit_.backend == kKeys[static_cast<std::size_t>(i)]) {
                cur = i;
            }
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18.0F);
        if (ImGui::Combo("Audio backend", &cur, kNames.data(), static_cast<int>(kNames.size()))) {
            audio_edit_.backend = kKeys[static_cast<std::size_t>(cur)];
        }
        if (audio_edit_.backend != "jack") {
            const bool show_adv = alsa_show_advanced_;
            const auto alsa_combo = [show_adv](const char* lbl, std::string& val, bool allow_none,
                                               const std::vector<audio::AlsaChoice>& list) {
                ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 8.0F);
                std::string prev = val.empty() ? (allow_none ? "None" : "System default") : val;
                for (const auto& c : list) { // the readable name of the current choice
                    if (c.name == val) {
                        prev = c.label;
                    }
                }
                if (ImGui::BeginCombo(lbl, prev.c_str(), ImGuiComboFlags_HeightLarge)) {
                    if (allow_none && ImGui::Selectable("None", val.empty())) {
                        val.clear();
                    }
                    const auto section = [&](audio::AlsaKind kind, const char* title) {
                        bool any = false;
                        for (const auto& c : list) {
                            if (c.kind != kind) {
                                continue;
                            }
                            if (!any) {
                                ImGui::SeparatorText(title);
                                any = true;
                            }
                            if (ImGui::Selectable(c.label.c_str(), val == c.name)) {
                                val = c.name;
                            }
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip("%s", c.name.c_str());
                            }
                        }
                    };
                    section(audio::AlsaKind::SystemDefault, "System");
                    section(audio::AlsaKind::Card, "Sound cards and audio interfaces");
                    if (show_adv) {
                        section(audio::AlsaKind::Advanced, "Advanced");
                    }
                    ImGui::EndCombo();
                }
            };
            alsa_combo("ALSA output", audio_edit_.alsa_playback, false, alsa_play_);
            alsa_combo("ALSA input", audio_edit_.alsa_capture, true, alsa_cap_);
            ImGui::Checkbox("Show advanced ALSA devices", &alsa_show_advanced_);
            help_marker("The sound cards are listed once each (\"plughw\" works with any format). Advanced adds "
                        "the raw ALSA plugins (front, surround, dsnoop, ...), which are rarely what you want.");
            int periods = static_cast<int>(audio_edit_.alsa_periods);
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0F);
            if (ImGui::SliderInt("ALSA periods", &periods, 2, 4)) {
                audio_edit_.alsa_periods = static_cast<std::uint32_t>(periods);
            }
        }
    }

    ImGui::SeparatorText("Requested format");
    {
        char preview[48];
        if (audio_edit_.requested_buffer_size == 0U) {
            std::snprintf(preview, sizeof(preview), "Server default");
        } else {
            std::snprintf(preview, sizeof(preview), "%u frames", audio_edit_.requested_buffer_size);
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0F);
        if (ImGui::BeginCombo("Buffer size", preview)) {
            if (ImGui::Selectable("Server default", audio_edit_.requested_buffer_size == 0U)) {
                audio_edit_.requested_buffer_size = 0;
            }
            for (std::size_t i = 0; i < kBufferSizes.size(); ++i) {
                char item[32];
                std::snprintf(item, sizeof(item), "%u frames", kBufferSizes[i]);
                if (ImGui::Selectable(item, audio_edit_.requested_buffer_size == kBufferSizes[i])) {
                    audio_edit_.requested_buffer_size = kBufferSizes[i];
                }
            }
            ImGui::EndCombo();
        }
        help_marker("On PipeWire the request is sent as PIPEWIRE_LATENCY (per-application, the "
                    "graph uses the smallest request). On plain JACK the server buffer is changed "
                    "with jack_set_buffer_size().");

        if (audio_edit_.requested_sample_rate == 0U) {
            std::snprintf(preview, sizeof(preview), "Server default");
        } else {
            std::snprintf(preview, sizeof(preview), "%u Hz", audio_edit_.requested_sample_rate);
        }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0F);
        if (ImGui::BeginCombo("Sample rate", preview)) {
            if (ImGui::Selectable("Server default", audio_edit_.requested_sample_rate == 0U)) {
                audio_edit_.requested_sample_rate = 0;
            }
            for (const std::uint32_t r : kSampleRates) {
                char item[32];
                std::snprintf(item, sizeof(item), "%u Hz", r);
                if (ImGui::Selectable(item, audio_edit_.requested_sample_rate == r)) {
                    audio_edit_.requested_sample_rate = r;
                }
            }
            ImGui::EndCombo();
        }
        help_marker("PipeWire switches rate only if it is listed in default.clock.allowed-rates "
                    "and no other stream is running; plain JACK uses the server rate.");
    }

    ImGui::SeparatorText("Connections");
    if (ImGui::SmallButton("Refresh ports")) {
        refresh_ports();
    }
    std::string out_l = ports_pair(audio_edit_.output_ports, 0);
    std::string out_r = ports_pair(audio_edit_.output_ports, 1);
    ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 8.0F);
    bool out_changed = port_picker_combo("Master out L", out_l, playback_ports_, playback_pick_, PickerDirection::Playback);
    ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 8.0F);
    out_changed |= port_picker_combo("Master out R", out_r, playback_ports_, playback_pick_, PickerDirection::Playback);
    if (out_changed) {
        set_pair(audio_edit_.output_ports, out_l, out_r);
    }
    ImGui::Checkbox("Connect recording inputs", &audio_edit_.auto_connect_inputs);
    help_marker("Baccan has 8 mono inputs (in_1..in_8). Tracks record from one input or a "
                "stereo pair (Mixer > input selector). Automatic = physical capture ports in order.");
    if (audio_edit_.auto_connect_inputs) {
        bool in_changed = false;
        std::array<std::string, audio::AudioEngine::kMaxInputs> ins{};
        for (std::size_t i = 0; i < ins.size(); ++i) {
            ins[i] = i < audio_edit_.input_ports.size() ? audio_edit_.input_ports[i] : std::string{};
        }
        for (std::size_t i = 0; i < ins.size(); ++i) {
            char lbl[32];
            std::snprintf(lbl, sizeof(lbl), "Input %zu", i + 1);
            ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 8.0F);
            in_changed |= port_picker_combo(lbl, ins[i], capture_ports_, capture_pick_, PickerDirection::Capture);
        }
        if (in_changed) {
            audio_edit_.input_ports.clear();
            std::size_t last = 0;
            for (std::size_t i = 0; i < ins.size(); ++i) {
                if (!ins[i].empty()) {
                    last = i + 1;
                }
            }
            // Keep explicit entries up to the last one set (empty = not connected).
            audio_edit_.input_ports.assign(ins.begin(), ins.begin() + static_cast<std::ptrdiff_t>(last));
        }
    }

    ImGui::Spacing();
    const bool pending = !(audio_edit_ == host_.settings.audio);
    if (pending) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().warning), "Unapplied changes");
    }
    if (ImGui::Button(pending ? "Apply && restart audio engine" : "Restart audio engine")) {
        host_.settings.audio = audio_edit_;
        host_.mark_dirty();
        host_.restart_audio();
        ports_loaded_ = false;
    }
    if (pending) {
        ImGui::SameLine();
        if (ImGui::Button("Revert")) {
            audio_edit_ = host_.settings.audio;
        }
    }
}

// ---- MIDI ----------------------------------------------------------------------------------------

void SettingsWindow::draw_midi() {
    auto& m = host_.settings.midi;
    if (!ports_loaded_) {
        refresh_ports();
    }
    ImGui::SeparatorText("MIDI inputs");
    if (!host_.engine.telemetry().jack_connected.load()) {
        ImGui::TextDisabled("MIDI devices are available when the audio server is running.");
    }
    if (ImGui::Checkbox("Connect all MIDI devices automatically", &m.connect_all_inputs)) {
        host_.mark_dirty();
        host_.apply_midi();
        refresh_ports();
    }
    help_marker("New devices are connected when plugged in (hot-plug). Disable to choose the "
                "devices below.");
    ImGui::SameLine();
    if (ImGui::SmallButton("Refresh")) {
        refresh_ports();
    }

    if (ImGui::BeginTable("##midi_ports", 3,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                              ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Use", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Device");
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();
        for (const auto& p : midi_ports_) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID(p.name.c_str());
            bool enabled = m.connect_all_inputs
                               ? p.physical
                               : std::ranges::find(m.enabled_inputs, p.name) !=
                                     m.enabled_inputs.end();
            ImGui::BeginDisabled(m.connect_all_inputs);
            if (ImGui::Checkbox("##use", &enabled)) {
                if (enabled) {
                    m.enabled_inputs.push_back(p.name);
                } else {
                    std::erase(m.enabled_inputs, p.name);
                }
                host_.mark_dirty();
                host_.apply_midi();
                refresh_ports();
            }
            ImGui::EndDisabled();
            ImGui::PopID();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(port_label(p));
            if (!p.alias.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", p.name.c_str());
            }
            ImGui::TableNextColumn();
            if (p.connected) {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().success), "connected");
            } else {
                ImGui::TextDisabled(p.physical ? "idle" : "software");
            }
        }
        ImGui::EndTable();
    }
    if (midi_ports_.empty()) {
        ImGui::TextDisabled("No MIDI sources found.");
    }
    ImGui::Spacing();
    ImGui::TextDisabled("Live MIDI plays the selected instrument track (click a track name in the "
                        "Mixer).");
}

// ---- Plugins -------------------------------------------------------------------------------------

void SettingsWindow::start_plugin_scan() {
    if (scan_running_.load()) {
        return;
    }
    if (scan_thread_.joinable()) {
        scan_thread_.join();
    }
    std::vector<fs::path> extra;
    for (const std::string& p : host_.settings.plugins.extra_paths) {
        extra.emplace_back(p);
    }
    for (const fs::path& p : plugins::wine::yabridge_output_dirs(home_dir())) {
        extra.push_back(p);
    }
    const bool oop = host_.settings.plugins.scan_out_of_process;
    const fs::path cache = host_.config_dir / "plugins_cache.json";
    scan_cancel_.store(false);
    scan_done_.store(0);
    scan_total_.store(0);
    scan_running_.store(true);
    // The activity indicator and baccan://activity (docs/ACTIVITY.md); Cancel stops after the
    // plugin being scanned.
    auto activity = std::make_shared<core::JobRegistry::Job>(core::JobRegistry::global().start(
        "plugin_scan", "Scanning plugins", {}, [this]() { scan_cancel_.store(true); }));
    activity->set_progress_source([this]() {
        const std::size_t total = scan_total_.load();
        return total == 0 ? -1.0F : static_cast<float>(scan_done_.load()) / static_cast<float>(total);
    });
    scan_thread_ = std::thread([this, extra = std::move(extra), oop, cache, activity]() {
        auto& scanner = plugins::PluginScanner::global();
        const std::size_t n = scanner.scan_directories(
            plugins::PluginScanner::search_paths(extra), oop,
            [this, &activity](std::size_t done, std::size_t total, const fs::path& current) {
                scan_done_.store(done);
                scan_total_.store(total);
                activity->set_detail(current.filename().string());
                const std::scoped_lock lock(scan_mutex_);
                scan_current_ = current.filename().string();
                return !scan_cancel_.load();
            });
        (void)scanner.save_cache(cache);
        {
            const std::scoped_lock lock(scan_mutex_);
            scan_summary_ = std::to_string(n) + " plugin(s) found" +
                            (scan_cancel_.load() ? " (cancelled)" : "");
            scan_current_.clear();
        }
        if (scan_cancel_.load()) {
            activity->cancelled(std::to_string(n) + " plugin(s) found before it stopped");
        } else {
            activity->finish(std::to_string(n) + " plugin(s) found");
        }
        scan_running_.store(false);
    });
}

void SettingsWindow::join_finished_jobs() {
    if (!scan_running_.load() && scan_thread_.joinable()) {
        scan_thread_.join();
    }
    if (yabridge_finished_.exchange(false)) {
        if (yabridge_thread_.joinable()) {
            yabridge_thread_.join();
        }
        refresh_wine();
        start_plugin_scan(); // pick up the freshly bridged plugins
    }
    if (wine_ready_.exchange(false)) {
        if (wine_thread_.joinable()) {
            wine_thread_.join();
        }
        {
            const std::scoped_lock lock(wine_mutex_);
            yabridge_ = std::move(wine_found_.yabridge);
            wine_prefixes_ = std::move(wine_found_.prefixes);
            wine_dirs_ = std::move(wine_found_.dirs);
        }
        wine_loaded_ = true;
        if (wine_again_) {
            wine_again_ = false;
            refresh_wine();
        }
    }
}

void SettingsWindow::draw_plugins() {
    auto& p = host_.settings.plugins;
    ImGui::SeparatorText("Search paths");
    ImGui::TextDisabled("Default:");
    for (const fs::path& dp : plugins::PluginScanner::default_search_paths()) {
        std::error_code ec;
        const bool exists = fs::is_directory(dp, ec);
        ImGui::BulletText("%s%s", dp.c_str(), exists ? "" : "  (not present)");
    }
    ImGui::TextDisabled("Custom (CLAP / VST3 folders):");
    draw_path_list("plugin_paths", p.extra_paths, FolderTarget::PluginPath, "Add folder...");

    ImGui::SeparatorText("Scan");
    if (ImGui::Checkbox("Scan each plugin in a separate process (crash-safe)",
                        &p.scan_out_of_process)) {
        host_.mark_dirty();
    }
    if (scan_running_.load()) {
        const std::size_t total = scan_total_.load();
        const float frac = total > 0U ? static_cast<float>(scan_done_.load()) /
                                            static_cast<float>(total)
                                      : 0.0F;
        std::string current;
        {
            const std::scoped_lock lock(scan_mutex_);
            current = scan_current_;
        }
        ImGui::ProgressBar(frac, ImVec2(-ImGui::GetFontSize() * 6.0F, 0.0F), current.c_str());
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            scan_cancel_.store(true);
        }
    } else if (ImGui::Button("Rescan plugins")) {
        start_plugin_scan();
    }
    {
        const std::scoped_lock lock(scan_mutex_);
        if (!scan_summary_.empty() && !scan_running_.load()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", scan_summary_.c_str());
        }
    }

    const auto descs = plugins::PluginScanner::global().descriptors();
    std::size_t clap = 0;
    std::size_t vst3 = 0;
    std::size_t bridged = 0;
    std::vector<const plugins::PluginDescriptor*> bad;
    for (const auto& d : descs) {
        if (d.format == plugins::PluginFormat::Builtin) {
            continue;
        }
        if (d.status != plugins::ScanStatus::Ok) {
            bad.push_back(&d);
            continue;
        }
        (d.format == plugins::PluginFormat::Clap ? clap : vst3)++;
        bridged += d.is_yabridge ? 1U : 0U;
    }
    ImGui::Text("Installed: %zu CLAP, %zu VST3 (%zu via yabridge)", clap, vst3, bridged);
    ImGui::TextDisabled("Cache: %s", (host_.config_dir / "plugins_cache.json").c_str());
    if (!bad.empty() && ImGui::TreeNode("##bad", "%zu plugin(s) crashed or failed to load",
                                        bad.size())) {
        for (const auto* d : bad) {
            ImGui::BulletText("[%s] %s", d->status == plugins::ScanStatus::Crashed ? "crash" : "fail",
                              d->binary_path.c_str());
        }
        ImGui::TreePop();
    }

    draw_wine();
}

void SettingsWindow::refresh_wine() {
    wine_loaded_ = true; // a search is on its way: the draw does not ask again
    if (wine_running_.load()) {
        wine_again_ = true; // the folders changed meanwhile: look once more when it ends
        return;
    }
    if (wine_thread_.joinable()) {
        wine_thread_.join();
    }
    std::vector<fs::path> extra;
    for (const std::string& s : host_.settings.plugins.extra_wine_prefixes) {
        extra.emplace_back(s);
    }
    wine_running_.store(true);
    auto activity = std::make_shared<core::JobRegistry::Job>(
        core::JobRegistry::global().start("wine_plugins", "Looking for Windows plugins in Wine prefixes"));
    activity->set_quiet();
    wine_thread_ = std::thread([this, extra = std::move(extra), home = home_dir(), activity]() mutable {
        WineFindings found;
        found.yabridge = plugins::wine::detect_yabridge(home);
        // Prefixes already used by yabridge (any name/location) are always shown.
        for (const fs::path& dir : found.yabridge.plugin_dirs) {
            if (fs::path prefix = plugins::wine::prefix_of(dir); !prefix.empty()) {
                extra.push_back(std::move(prefix));
            }
        }
        found.prefixes = plugins::wine::detect_wine_prefixes(home, extra);
        found.dirs = plugins::wine::find_wine_plugin_dirs(found.prefixes, found.yabridge);
        {
            const std::scoped_lock lock(wine_mutex_);
            wine_found_ = std::move(found);
        }
        activity->finish();
        wine_running_.store(false);
        wine_ready_.store(true);
    });
}

void SettingsWindow::draw_wine() {
    auto& p = host_.settings.plugins;
    ImGui::SeparatorText("Windows plugins (Wine + yabridge)");
    if (ImGui::Checkbox("Detect plugins installed in Wine prefixes", &p.scan_wine_prefixes)) {
        host_.mark_dirty();
        wine_loaded_ = false;
    }
    if (!p.scan_wine_prefixes) {
        return;
    }
    if (!wine_loaded_) {
        refresh_wine();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Refresh##wine")) {
        refresh_wine();
    }

    if (yabridge_.installed()) {
        ImGui::Text("yabridge: %s", yabridge_.yabridgectl.c_str());
    } else {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().danger), "yabridge not found.");
        ImGui::PushTextWrapPos(0.0F);
        ImGui::TextDisabled("Windows plugins need yabridge (https://github.com/robbert-vdh/yabridge)"
                            " to run on Linux. Install it, then press Refresh.");
        ImGui::PopTextWrapPos();
    }

    if (wine_running_.load()) {
        ImGui::TextDisabled("Looking for Windows plugins in the Wine prefixes...");
    }
    ImGui::Text("Wine prefixes: %zu", wine_prefixes_.size());
    for (const fs::path& prefix : wine_prefixes_) {
        ImGui::BulletText("%s", prefix.c_str());
    }
    ImGui::TextDisabled("Extra prefixes:");
    if (draw_path_list("wine_prefixes", p.extra_wine_prefixes, FolderTarget::WinePrefix,
                       "Add Wine prefix...")) {
        refresh_wine();
    }

    if (wine_dirs_.empty()) {
        ImGui::TextDisabled("No Windows VST3 / CLAP / VST2 plugins found in these prefixes.");
        return;
    }
    std::vector<fs::path> to_bridge;
    if (ImGui::BeginTable("##wine_dirs", 4,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                              ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Format", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Folder");
        ImGui::TableSetupColumn("Plugins", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();
        for (const auto& d : wine_dirs_) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(plugins::wine::wine_format_label(d.format));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(d.dir.c_str());
            if (!d.plugin_names.empty() && ImGui::BeginItemTooltip()) {
                for (const std::string& n : d.plugin_names) {
                    ImGui::BulletText("%s", n.c_str());
                }
                ImGui::EndTooltip();
            }
            ImGui::TableNextColumn();
            ImGui::Text("%zu", d.plugin_count);
            ImGui::TableNextColumn();
            if (!d.supported) {
                ImGui::TextDisabled("VST2: not supported");
            } else if (d.bridged) {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().success), "bridged");
            } else {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().warning), "not bridged");
                to_bridge.push_back(d.dir);
            }
        }
        ImGui::EndTable();
    }

    if (!to_bridge.empty() && yabridge_.installed()) {
        ImGui::BeginDisabled(yabridge_running_.load());
        if (ImGui::Button("Add to yabridge && sync")) {
            if (yabridge_thread_.joinable()) {
                yabridge_thread_.join();
            }
            yabridge_running_.store(true);
            auto activity = std::make_shared<core::JobRegistry::Job>(core::JobRegistry::global().start(
                "yabridge_sync", "Bridging Windows plugins (yabridgectl)",
                std::to_string(to_bridge.size()) + " folder(s)"));
            yabridge_thread_ = std::thread([this, info = yabridge_, dirs = to_bridge, activity]() {
                const auto res = plugins::wine::yabridge_add_and_sync(info, dirs);
                {
                    const std::scoped_lock lock(yabridge_mutex_);
                    yabridge_log_ = res.output + (res.exit_code == 0 ? "\nDone." : "\nFailed.");
                }
                if (res.exit_code == 0) {
                    activity->finish();
                } else {
                    activity->fail("yabridgectl failed (Settings > Plugins shows its output)");
                }
                yabridge_running_.store(false);
                yabridge_finished_.store(true);
            });
        }
        ImGui::EndDisabled();
        help_marker("Runs 'yabridgectl add <folder>' for every unbridged folder and then "
                    "'yabridgectl sync'. The bridged plugins appear in ~/.vst3/yabridge and "
                    "~/.clap/yabridge and are scanned automatically.");
    }
    if (yabridge_running_.load()) {
        ImGui::SameLine();
        ImGui::TextDisabled("Running yabridgectl...");
    }
    {
        const std::scoped_lock lock(yabridge_mutex_);
        if (!yabridge_log_.empty() && ImGui::TreeNode("yabridgectl output")) {
            ImGui::TextUnformatted(yabridge_log_.c_str());
            ImGui::TreePop();
        }
    }
    if (ImGui::TreeNode("Mouse clicks in the wrong place? (Wine 10 + yabridge 5.1.1)")) {
        ImGui::TextWrapped(
            "With Wine 9.22 or newer and yabridge 5.1.1, Windows plugin editors can register the "
            "mouse at the wrong position on XWayland. The fix is in yabridge's main branch but "
            "not in a release yet. The helper below builds a pinned yabridge commit from source "
            "(it asks before replacing anything and keeps a backup, never uses sudo). Run it in a "
            "terminal, then restart Baccan Studio.");
        const std::string cmd = yabridge_installer_command();
        ImGui::TextDisabled("%s", cmd.c_str());
        if (ImGui::SmallButton("Copy command")) {
            ImGui::SetClipboardText(cmd.c_str());
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Details: docs/PLUGIN_HOSTING.md");
        ImGui::TreePop();
    }
}

std::string SettingsWindow::yabridge_installer_command() {
    namespace fs = std::filesystem;
    std::vector<fs::path> candidates;
    if (const char* base = SDL_GetBasePath(); base != nullptr) {
        const fs::path b(base);
        candidates.push_back(b / "../share/baccan-studio/yabridge/install_yabridge.sh");
        candidates.push_back(b / "../../packaging/yabridge/install_yabridge.sh");
        candidates.push_back(b / "../../../packaging/yabridge/install_yabridge.sh");
    }
    for (const fs::path& c : candidates) {
        std::error_code ec;
        if (fs::exists(c, ec)) {
            return "bash \"" + fs::weakly_canonical(c, ec).string() + "\"";
        }
    }
    return "bash packaging/yabridge/install_yabridge.sh   (from the Baccan Studio source tree)";
}

// ---- MCP -----------------------------------------------------------------------------------------

void SettingsWindow::draw_mcp() {
    auto& m = host_.settings.mcp;
    if (!mcp_edit_init_) {
        socket_edit_ = m.socket_path;
        http_port_edit_ = m.http_port;
        mcp_edit_init_ = true;
    }
    ImGui::SeparatorText("Model Context Protocol server");
    if (ImGui::Checkbox("Enable MCP server", &m.enabled)) {
        host_.mark_dirty();
        host_.apply_mcp();
    }
    help_marker("Lets AI agents (Claude, Codex, custom scripts, tools/baccan_ctl.py) read and edit "
                "the project. Every change is undoable.");

    ImGui::BeginDisabled(!m.enabled);
    ImGui::SeparatorText("Unix socket");
    const std::string effective = host_.effective_socket_path().string();
    if (host_.mcp.is_running()) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().success), "Listening on %s",
                           host_.mcp.socket_path().c_str());
    } else {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().danger), "Not listening (%s)",
                           effective.c_str());
    }
    std::array<char, 512> buf{};
    std::snprintf(buf.data(), buf.size(), "%s", socket_edit_.c_str());
    ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 9.0F);
    if (ImGui::InputTextWithHint("Socket path", effective.c_str(), buf.data(), buf.size())) {
        socket_edit_ = buf.data();
    }
    if (socket_edit_ != m.socket_path) {
        ImGui::SameLine();
        if (ImGui::Button("Apply##sock")) {
            m.socket_path = socket_edit_;
            host_.mark_dirty();
            host_.apply_mcp();
        }
    }

    ImGui::SeparatorText("HTTP (loopback)");
    if (ImGui::Checkbox("Enable HTTP transport on 127.0.0.1", &m.http_enabled)) {
        host_.mark_dirty();
        host_.apply_mcp();
    }
    help_marker("HTTP requires BACCAN_MCP_HTTP_TOKEN in the application's environment. "
                "Clients must send it as an Authorization: Bearer header. Only loopback is accepted.");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0F);
    if (ImGui::InputInt("Port", &http_port_edit_, 0)) {
        http_port_edit_ = std::clamp(http_port_edit_, 1024, 65535);
    }
    if (http_port_edit_ != m.http_port) {
        ImGui::SameLine();
        if (ImGui::Button("Apply##port")) {
            m.http_port = static_cast<std::uint16_t>(http_port_edit_);
            host_.mark_dirty();
            host_.apply_mcp();
        }
    }
    if (host_.mcp.is_http_running()) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().success),
                           "Listening on http://127.0.0.1:%u/mcp  (SSE: /sse)",
                           static_cast<unsigned>(host_.mcp.http_port()));
        char snippet[256];
        std::snprintf(snippet, sizeof(snippet),
                      "{ \"mcpServers\": { \"baccan\": { \"url\": \"http://127.0.0.1:%u/mcp\", "
                      "\"headers\": { \"Authorization\": \"Bearer <your token>\" } } } }",
                      static_cast<unsigned>(host_.mcp.http_port()));
        ImGui::TextDisabled("Client config:");
        ImGui::TextUnformatted(snippet);
        ImGui::SameLine();
        if (ImGui::SmallButton("Copy")) {
            ImGui::SetClipboardText(snippet);
        }
    } else if (m.http_enabled) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().danger), "Not listening");
        ImGui::TextWrapped("Check BACCAN_MCP_HTTP_TOKEN (32–256 URL-safe characters) and port %u.",
                           static_cast<unsigned>(m.http_port));
    }
    ImGui::EndDisabled();
}

// ---- Interface -----------------------------------------------------------------------------------

void SettingsWindow::draw_interface() {
    auto& s = host_.settings;
    ImGui::SeparatorText("Video");
    static constexpr std::array<const char*, 3> kDrivers{"X11 / XWayland (recommended)",
                                                         "Automatic", "Native Wayland"};
    int driver = static_cast<int>(s.video_driver);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0F);
    if (ImGui::Combo("Video driver", &driver, kDrivers.data(), static_cast<int>(kDrivers.size()))) {
        s.video_driver = static_cast<core::VideoDriverPreference>(driver);
        host_.mark_dirty();
    }
    help_marker("Applied at the next start. XWayland stays the default on Wayland sessions. On native "
                "Wayland, detached panels float inside the main window and plugin editors open "
                "on XWayland.");
    ImGui::SeparatorText("Renderer");
    if (host_.renderer_description) {
        ImGui::Text("Active: %s", host_.renderer_description().c_str());
    }
    static constexpr std::array<const char*, 3> kRendererKeys{"auto", "vulkan", "opengl"};
    static constexpr std::array<const char*, 3> kRendererNames{
        "Automatic (Vulkan, fallback OpenGL)", "Vulkan", "OpenGL"};
    int renderer = 0;
    for (int i = 0; i < 3; ++i) {
        if (s.renderer == kRendererKeys[static_cast<std::size_t>(i)]) {
            renderer = i;
        }
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0F);
    if (ImGui::Combo("Renderer", &renderer, kRendererNames.data(),
                     static_cast<int>(kRendererNames.size()))) {
        s.renderer = kRendererKeys[static_cast<std::size_t>(renderer)];
        host_.mark_dirty();
    }
    help_marker("Applied at the next start. BACCAN_RENDERER / --renderer override it.");
    if (s.renderer != "opengl") {
        if (!gpus_loaded_) {
            for (const auto& g : list_vulkan_gpus()) {
                gpus_.emplace_back(g.name, g.type);
            }
            gpus_loaded_ = true;
        }
        const std::string preview = s.vulkan_gpu.empty() ? "Automatic (integrated first)"
                                                         : s.vulkan_gpu;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0F);
        if (ImGui::BeginCombo("Vulkan GPU", preview.c_str())) {
            if (ImGui::Selectable("Automatic (integrated first)", s.vulkan_gpu.empty())) {
                s.vulkan_gpu.clear();
                host_.mark_dirty();
            }
            for (const auto& [name, type] : gpus_) {
                const std::string item = name + "  (" + type + ")";
                if (ImGui::Selectable(item.c_str(), s.vulkan_gpu == name)) {
                    s.vulkan_gpu = name;
                    host_.mark_dirty();
                }
            }
            ImGui::EndCombo();
        }
        help_marker("The integrated GPU usually drives the display and saves power; the UI "
                    "does not need a dedicated GPU. Applied at the next start.");
        if (gpus_.empty()) {
            ImGui::TextDisabled("No Vulkan devices found: OpenGL will be used.");
        }
    }
    if (ImGui::Checkbox("VSync", &s.vsync)) {
        host_.mark_dirty();
        host_.apply_interface();
    }
    if (ImGui::Checkbox("Power saving when idle", &s.idle_power_saving)) {
        host_.mark_dirty();
    }
    help_marker("When nothing moves on screen (stopped, silent, no input) the window is not redrawn "
                "at all; otherwise it redraws at 30 fps (10 fps in the background) instead of the "
                "monitor refresh rate. Input, playback and plugin loading restore full speed "
                "immediately.");

    ImGui::SeparatorText("Theme");
    {
        static constexpr std::array<kit::Choice, 2> kThemes = {{
            {"Graphite", icons::kMoon, "Dark, with a warm accent"},
            {"Daylight", icons::kSun, "Light"},
        }};
        int theme = s.theme == "daylight" ? 1 : 0;
        if (kit::segmented("##theme", &theme, kThemes, ImGui::GetFontSize() * 14.0F)) {
            s.theme = theme == 1 ? "daylight" : "graphite";
            host_.mark_dirty();
            host_.apply_interface();
        }
    }

    ImGui::SeparatorText("Scale");
    bool auto_scale = s.ui_scale == 0.0F;
    if (ImGui::Checkbox("Follow display scale", &auto_scale)) {
        s.ui_scale = auto_scale ? 0.0F : 1.0F;
        host_.mark_dirty();
        host_.apply_interface();
    }
    if (!auto_scale) {
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0F);
        if (ImGui::SliderFloat("UI scale", &s.ui_scale, 0.75F, 2.5F, "%.2fx")) {
            host_.mark_dirty();
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            host_.apply_interface();
        }
    }

    ImGui::SeparatorText("Layout");
    if (ImGui::Button("Reset panel layout")) {
        host_.reset_layout();
    }
    // Named layouts live in View > Layouts; these open the same dialogs.
    if (host_.save_layout) {
        kit::same_line_or_wrap(kit::button_width("Save layout as..."));
        if (ImGui::Button("Save layout as...")) {
            host_.save_layout();
        }
    }
    if (host_.manage_layouts) {
        kit::same_line_or_wrap(kit::button_width("Manage layouts..."));
        if (ImGui::Button("Manage layouts...")) {
            host_.manage_layouts();
        }
    }
    help_marker("The window opens at the size and place it had, with the last arrangement of the panels. "
                "Arrangements you like can be kept under a name: View > Layouts.");

    ImGui::SeparatorText("Autosave");
    if (ImGui::Checkbox("Crash-recovery autosave", &s.autosave_enabled)) {
        host_.mark_dirty();
    }
    help_marker("While the project has unsaved changes, a copy is written to "
                "<config folder>/autosave (not while playing or recording). After a crash the "
                "next start offers to recover it; a clean exit removes it.");
    ImGui::BeginDisabled(!s.autosave_enabled);
    int interval = static_cast<int>(s.autosave_interval_s);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0F);
    if (ImGui::SliderInt("Interval (seconds)", &interval, 15, 600)) {
        s.autosave_interval_s = static_cast<std::uint32_t>(interval);
        host_.mark_dirty();
    }
    ImGui::EndDisabled();
}

// ---- Library -------------------------------------------------------------------------------------

void SettingsWindow::draw_library() {
    auto& s = host_.settings;
    ImGui::SeparatorText("Sample libraries");
    ImGui::TextDisabled("Folders whose audio files are listed in the Browser; add as many as you like.");
    ImGui::TextDisabled("With none added, the Browser shows the demo assets, ~/Music and the current folder.");
    if (draw_path_list("browser_dirs", s.browser_dirs, FolderTarget::BrowserDir,
                       "Add library folder...##browser")) {
        host_.library_changed();
    }
    ImGui::SeparatorText("Save new samples to");
    const std::filesystem::path save_default = core::default_sample_dir();
    const std::string save_default_text = save_default.string();
    draw_folder_row("Sample save folder", s.sample_save_dir, save_default, save_default_text.c_str(),
                    FolderTarget::SampleSave);
    ImGui::TextDisabled("Used by \"Save as sample\".");
    ImGui::TextDisabled("Always listed in the Browser. A saved project still embeds its own copy.");
    ImGui::SeparatorText("FL Studio import sample folders");
    ImGui::TextDisabled("Searched (recursively, by file name) when importing .flp projects.");
    (void)draw_path_list("flp_dirs", s.flp_sample_dirs, FolderTarget::FlpSampleDir,
                         "Add folder...##flp");
}

} // namespace baccan::ui
