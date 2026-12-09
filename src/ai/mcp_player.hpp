#pragma once

#include "audio/player_service.hpp"
#include "core/command_bus.hpp"
#include "core/sound_setup.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

/// The preset player over MCP (docs/PLAYER.md): the `player_*` tools and `baccan://player/credits`.
/// Its macro parameters use the ordinary `plugin_*` tools; these tools list the instruments of the
/// sound folders, load one (one undo step) and apply an instrument's own presets.
namespace baccan::ai {

inline constexpr std::string_view kPlayerCreditsUri = "baccan://player/credits";

/// Opens the player window on a track (empty without a UI). `view`: "", "sound", "map" or "about".
using PlayerEditorOpener = std::function<void(std::uint32_t track_id, const std::string& view)>;
/// The folders that hold sound packs and SFZ libraries.
using SoundFolders = std::function<std::vector<std::filesystem::path>()>;

struct PlayerContext {
    core::CommandBus& bus;
    audio::player::PlayerService& service;
    SoundFolders folders;
    core::SoundSetup& setup; ///< optional verified sound libraries (player_sound_*)
    PlayerEditorOpener open_editor;
};

struct PlayerToolResult {
    nlohmann::json content;
    bool is_error = false;
};

void append_player_tools(nlohmann::json& tools);
[[nodiscard]] bool is_player_tool(std::string_view name) noexcept;
[[nodiscard]] PlayerToolResult call_player_tool(const std::string& name, const nlohmann::json& args, PlayerContext& ctx);

/// Every player in the project: its sound, and the author, source and licence of every sample in use.
[[nodiscard]] nlohmann::json build_resource_player_credits(const core::ProjectModel& project);
/// `baccan://player/map`: which keys and velocities each zone of every player covers.
[[nodiscard]] nlohmann::json build_resource_player_map(const core::ProjectModel& project);

} // namespace baccan::ai
