#pragma once

#include <nlohmann/json.hpp>

namespace baccan::ai {

/// Completes the input schemas of a tool list: an object for the properties, a description for every
/// argument and the choices of those that have a fixed set.
void complete_tool_schemas(nlohmann::json& tools);

} // namespace baccan::ai
