// Kinex (D3 Engine) — input.* commands (registered with the built-ins).
#pragma once

#include <nlohmann/json.hpp>

#include "commands/registry.h"

namespace d3 {

// input.keys/key/mouse/touches/gamepad/state/action/bind/bindings/inject/record
void register_input_commands(Registry& reg);

// playtest_step's `input` list: starts the simulation through ctx.runtime if needed and
// schedules the events (input.inject). Success with nothing to do when `events` is null.
Result inject_playtest_input(Context& ctx, const nlohmann::json& events);
// steps_schema + "input": [event...] (input.inject events, `at` relative to the first new step).
nlohmann::json playtest_step_schema();

}  // namespace d3
