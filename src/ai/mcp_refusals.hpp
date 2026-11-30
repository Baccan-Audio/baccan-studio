// Why a tool changed nothing. Most CommandBus calls answer only true or false; a client needs the
// reason to do better the next time, so a failed reply without one gets it from here.
#pragma once

#include "core/command_bus.hpp"

#include <nlohmann/json.hpp>

#include <string>

namespace baccan::ai {

/// The most likely reason `tool` refused `args`, read from the project as it is: a missing track,
/// clip, note or marker (with the ones there are), a frozen track, the wrong kind of target, or what
/// the tool needs. Never empty. Not real-time safe.
[[nodiscard]] std::string explain_refusal(const std::string& tool, const nlohmann::json& args,
                                          const core::CommandBus& bus);

/// True when a setter changed nothing only because the project already is as asked: that is not a
/// refusal.
[[nodiscard]] bool already_as_asked(const std::string& tool, const nlohmann::json& args, const core::CommandBus& bus);

} // namespace baccan::ai
