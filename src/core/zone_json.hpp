#pragma once

#include "core/project_model.hpp"

#include <nlohmann/json.hpp>

/// The JSON form of a sample zone, shared by projects and sound packs.
namespace baccan::core {

[[nodiscard]] nlohmann::json zone_to_json(const SampleZone& zone);
/// Reads a zone, keeping the default of every missing or ill-typed field; the caller sanitizes it.
[[nodiscard]] SampleZone zone_from_json(const nlohmann::json& j);

} // namespace baccan::core
