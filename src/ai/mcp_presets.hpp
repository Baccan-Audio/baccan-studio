#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "plugins/instrument_catalog.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>

/// The preset library and the instrument catalogue over MCP (docs/AI_LAYER.md,
/// docs/INSTRUMENT_DEFINITIONS.md): `preset_*` and `instrument_*` tools, `baccan://presets/library` and
/// `baccan://instruments/catalog`. Saving a preset of a slot stays `plugin_save_preset`.
namespace baccan::ai {

inline constexpr std::string_view kPresetLibraryUri = "baccan://presets/library";
inline constexpr std::string_view kInstrumentCatalogUri = "baccan://instruments/catalog";

struct PresetsContext {
    core::CommandBus& bus;
    audio::AudioEngine& engine;
    plugins::catalog::Service& catalog;
    /// Opens the plugin's own window (empty without a UI).
    std::function<bool(std::uint32_t track_id, int slot_index, bool open)> open_editor;
    /// Plugin state size when `instrument_load` left a slot for the person to fill: (track, slot) -> bytes.
    std::map<std::pair<std::uint32_t, int>, std::size_t>& pending_captures;
};

struct PresetsToolResult {
    nlohmann::json content;
    bool is_error = false;
};

void append_presets_tools(nlohmann::json& tools);
[[nodiscard]] bool is_presets_tool(std::string_view name) noexcept;
[[nodiscard]] PresetsToolResult call_presets_tool(const std::string& name, const nlohmann::json& args,
                                                  PresetsContext& ctx);

[[nodiscard]] nlohmann::json build_resource_preset_library();
[[nodiscard]] nlohmann::json build_resource_instrument_catalog(plugins::catalog::Service& catalog);

/// `info` of `plugin_save_preset`: validated metadata, or the reason it is refused.
[[nodiscard]] bool parse_preset_info(const nlohmann::json& args, core::PresetMeta& meta, std::string& error);

} // namespace baccan::ai
