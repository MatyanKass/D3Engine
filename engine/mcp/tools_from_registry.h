// Kinex (D3 Engine) — MCP tool table generated from the command registry.
//
// Naming (see docs/mcp.md):
//  * While the number of exposed commands is <= group_threshold (default 128),
//    every command is its own tool, named "<group>_<action>" ("scene.create_entity"
//    -> "scene_create_entity"; '.' is not allowed in tool names by some clients),
//    with the command's own parameter schema. Exact schemas = fewer agent mistakes.
//  * Above the threshold, commands are folded into one tool per group ("scene")
//    with {"action": enum, "params": object}; the description lists each action's
//    parameters and the server validates them against the command schema.
//  * A few commands are exposed under short meta names in both modes:
//    scene.describe -> describe, scene.query -> query, journal.why -> why,
//    journal.undo -> undo, journal.redo -> redo.
//  * Meta tools not backed by a command: guide, screenshot, playtest_step,
//    predict, logs_read.
//  * Commands whose effects are not all in the allowed set (e.g. process.run,
//    net) are not exposed at all.
// Every command-backed tool carries _meta {"kinex/command": "<name>"}.
#pragma once

#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "commands/registry.h"

namespace d3::mcp {

enum class ToolKind { Command, Group, Meta };

struct ToolDef {
  ToolKind kind = ToolKind::Command;
  std::string name;
  std::string description;
  nlohmann::json input_schema;
  nlohmann::json annotations;  // MCP ToolAnnotations (title, readOnlyHint, ...)
  std::string command;          // Command: the registry command
  std::string group;            // Group: the registry group; actions in `actions`
  std::vector<std::string> actions;

  // The object for tools/list, with only the fields the negotiated protocol
  // version defines: `annotations` since 2025-03-26, top-level `title` since 2025-06-18.
  nlohmann::json to_mcp(std::string_view protocol = "2025-06-18") const;
};

struct ToolTable {
  std::vector<ToolDef> tools;
  bool grouped = false;
  const ToolDef* find(std::string_view name) const;
};

inline constexpr std::size_t kDefaultGroupThreshold = 128;  // 60 until 0.1: input, UI, cells, splash, audio and JS pushed the engine past it

// "scene.create_entity" -> "scene_create_entity"; anything outside [A-Za-z0-9_-] -> '_', max 64 chars.
std::string tool_name_for_command(std::string_view command);
bool valid_tool_name(std::string_view name);

// The meta alias of a command ("describe" for "scene.describe"), or empty.
std::string alias_for_command(std::string_view command);

// MCP protocol versions are dates ("2025-06-18"): true when `negotiated` is `since` or newer.
bool protocol_at_least(std::string_view negotiated, std::string_view since);

// True for commands that act on the live simulation (groups "physics", "cells", "input", "audio", or the
// effect physics.write): the server asks the runtime to start it before them.
bool command_needs_simulation(const CommandDesc& d);

// True when every effect of the command is in `allowed`.
bool effects_allowed(const CommandDesc& d, const std::set<std::string>& allowed);

// Fixed schemas of the meta tools that are not commands.
nlohmann::json guide_schema(const std::vector<std::string>& topics);
nlohmann::json screenshot_schema();
nlohmann::json steps_schema(int default_steps);
nlohmann::json logs_read_schema();

ToolTable tools_from_registry(const Registry& reg, const std::set<std::string>& allowed_effects,
                              const std::vector<std::string>& guide_topics,
                              std::size_t group_threshold = kDefaultGroupThreshold);

}  // namespace d3::mcp
