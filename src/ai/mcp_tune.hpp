#pragma once

#include "audio/tune_render.hpp"
#include "audio/tune_service.hpp"
#include "core/command_bus.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// Baccan Tune over MCP: the `tune_*` tools and the `baccan://tune/{track_id}/{clip_id}` resource.
/// Nothing here blocks (the analysis runs in `audio::TuneService`), and every change goes through
/// the CommandBus as one undo step.
namespace baccan::ai {

using TuneEditorOpener =
    std::function<void(std::uint32_t track_id, std::uint32_t clip_id, const std::vector<std::uint32_t>& note_ids)>;

struct TuneContext {
    core::CommandBus& bus;
    audio::TuneService& service;
    /// Opens the pitch editor on a clip, selecting notes; empty without a UI.
    TuneEditorOpener open_editor;
    /// The engine's live renderer (null: edits are rendered while the engine synchronises).
    const audio::TuneRenderService* renderer = nullptr;
};

struct TuneReply {
    nlohmann::json payload;
    bool error = false;
};

void append_tune_tools(nlohmann::json& tools);
[[nodiscard]] nlohmann::json tune_resource_entry(); ///< for `resources/list`
[[nodiscard]] bool is_tune_tool(std::string_view name) noexcept;
[[nodiscard]] TuneReply call_tune_tool(const std::string& name, const nlohmann::json& args, TuneContext& ctx);
/// `baccan://tune/{track_id}/{clip_id}` (read only: never starts an analysis); nullopt for a
/// malformed URI or an unknown / non-audio clip.
[[nodiscard]] std::optional<nlohmann::json> read_tune_resource(std::string_view uri, TuneContext& ctx);

} // namespace baccan::ai
