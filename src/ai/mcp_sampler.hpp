#pragma once

#include "audio/sampler_service.hpp"
#include "core/command_bus.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

/// Baccan Sampler over MCP (docs/SAMPLER.md): the `sampler_*` tools and `baccan://sampler/zones`.
/// The instrument's sound parameters use the ordinary `plugin_*` tools; these tools handle the zones
/// (the samples and their mapping), loading, slicing and recording. Every change goes through the
/// CommandBus as one undo step.
namespace baccan::ai {

inline constexpr std::string_view kSamplerZonesUri = "baccan://sampler/zones";

/// Opens the sampler window on a track (empty without a UI). `view`: "" (leave it), a mode
/// ("classic", "slice", "zones") or a section ("sample", "envelopes", "filter", "modulation",
/// "effects", "about").
using SamplerEditorOpener = std::function<void(std::uint32_t track_id, const std::string& view)>;

struct SamplerContext {
    core::CommandBus& bus;
    audio::sampler::Recorder& recorder;
    /// Where recordings, resamples and sent clips are written.
    std::function<std::filesystem::path()> directory;
    std::uint32_t sample_rate = 48000; ///< of offline renders
    SamplerEditorOpener open_editor;
};

struct SamplerToolResult {
    nlohmann::json content;
    bool is_error = false;
};

void append_sampler_tools(nlohmann::json& tools);
[[nodiscard]] bool is_sampler_tool(std::string_view name) noexcept;
[[nodiscard]] SamplerToolResult call_sampler_tool(const std::string& name, const nlohmann::json& args,
                                                  SamplerContext& ctx);

/// Every sampler in the project with its zones.
[[nodiscard]] nlohmann::json build_resource_sampler_zones(const core::ProjectModel& project);

} // namespace baccan::ai
