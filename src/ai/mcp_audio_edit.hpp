#pragma once

#include "audio/audio_edit_service.hpp"
#include "core/command_bus.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

/// The Audio Editor over MCP: `audio_clip_info`, `audio_clip_edit`, `audio_edit_status` and
/// `audio_editor_open`. Edits run in `audio::AudioEditService` (a long one is reported as running
/// and applied when it is ready), and every change goes through the CommandBus as one undo step.
namespace baccan::ai {

using AudioEditorOpener = std::function<void(std::uint32_t track_id, std::uint32_t clip_id,
                                             std::optional<core::FrameRange> selection, bool zoom_to_selection)>;

/// The same for the sample of a sampler zone.
using AudioZoneEditorOpener = std::function<void(std::uint32_t track_id, std::uint32_t zone_id,
                                                 std::optional<core::FrameRange> selection, bool zoom_to_selection)>;

struct AudioEditContext {
    core::CommandBus& bus;
    audio::AudioEditService& service;
    /// Opens the Audio Editor on a clip; empty without a UI.
    AudioEditorOpener open_editor;
    AudioZoneEditorOpener open_zone_editor{};
};

struct AudioEditReply {
    nlohmann::json payload;
    bool error = false;
};

void append_audio_edit_tools(nlohmann::json& tools);
[[nodiscard]] bool is_audio_edit_tool(std::string_view name) noexcept;
[[nodiscard]] AudioEditReply call_audio_edit_tool(const std::string& name, const nlohmann::json& args,
                                                  AudioEditContext& ctx);

} // namespace baccan::ai
