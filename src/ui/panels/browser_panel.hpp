#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace baccan::ui {

/// Integrated Browser Panel for Samples (WAV), Plugins (Built-in/CLAP/VST3), and
/// First-Party Presets (M7).
class BrowserPanel final : public Panel {
public:
    static constexpr std::size_t kMaxSamples = 256;

    BrowserPanel(audio::AudioEngine& engine, core::CommandBus& command_bus);
    ~BrowserPanel() override = default;

    [[nodiscard]] const char* id() const override { return "browser"; }
    [[nodiscard]] const char* title() const override { return "Browser"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {320.0F, 560.0F}; }

    void draw_toolbar() override;
    void draw() override;

    /// Sample folders from Settings → Library (empty = defaults). Triggers a rescan.
    /// The sample save folder, always scanned in addition to the library roots.
    void set_save_root(std::filesystem::path root) {
        save_root_ = std::move(root);
        samples_scanned_ = false;
    }
    /// Scan again on the next frame (after a sample was saved).
    void rescan_samples() noexcept { samples_scanned_ = false; }
    /// "Libraries..." button: opens the Library settings page.
    void set_open_libraries_handler(std::function<void()> handler) { open_libraries_ = std::move(handler); }
    void set_sample_roots(std::vector<std::filesystem::path> roots) {
        custom_roots_ = std::move(roots);
        samples_scanned_ = false;
    }
    /// Runs an MCP tool in-process and returns its structured reply. The "My Presets" and
    /// "Instruments" tabs use it, so that a person and an AI client go through the same code.
    using ToolRunner = std::function<nlohmann::json(const std::string& tool, const nlohmann::json& args)>;
    void set_tool_runner(ToolRunner run) { run_tool_ = std::move(run); }

private:
    struct SampleEntry {
        std::filesystem::path path;
        std::string filename;
        std::string path_str;
        std::string folder_hint;
    };

    struct PresetEntry {
        std::string plugin_id;
        std::string plugin_name;
        bool is_instrument = false;
        std::uint32_t preset_index = 0;
        std::string preset_name;
    };

    void scan_samples();
    void cache_presets();

    void draw_samples_tab();
    void draw_plugins_tab();
    void draw_presets_tab();
    void draw_library_tab();
    void draw_instruments_tab();
    nlohmann::json run(const std::string& tool, const nlohmann::json& args);

    void add_sample_as_clip(const SampleEntry& entry) const;
    void load_plugin_on_target_track(const std::string& plugin_id, bool is_instrument,
                                     bool is_effect, const std::string& plugin_name) const;
    void apply_preset(const PresetEntry& entry) const;

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;

    std::array<char, 128> search_buf_{};
    int tab_ = 0; ///< Samples, Plugins, Presets, My Presets, Instruments (kit::adaptive_tabs)
    bool samples_scanned_ = false;
    bool presets_cached_ = false;
    std::optional<std::size_t> selected_sample_idx_;
    std::optional<std::size_t> selected_plugin_idx_;
    std::optional<std::size_t> selected_preset_idx_;

    std::vector<SampleEntry> samples_;
    std::vector<PresetEntry> presets_;
    std::vector<std::filesystem::path> custom_roots_;
    std::filesystem::path save_root_;
    std::function<void()> open_libraries_;

    // "My Presets" and "Instruments" (docs/AI_LAYER.md, docs/INSTRUMENT_DEFINITIONS.md)
    ToolRunner run_tool_;
    nlohmann::json library_;     ///< preset_library reply
    nlohmann::json instruments_; ///< instrument_catalog reply
    std::string library_query_ = "\x01"; ///< the search text the lists were read with
    std::string instruments_query_ = "\x01";
    std::string selected_preset_id_;
    std::string selected_entry_id_;
    std::string status_;          ///< the last action's result, shown under the lists
    nlohmann::json pending_load_; ///< instrument_load reply waiting for a capture
    bool confirm_delete_ = false;
    std::array<char, 256> info_description_{};
    std::array<char, 64> info_category_{};
    std::array<char, 128> info_tags_{};
};

} // namespace baccan::ui
