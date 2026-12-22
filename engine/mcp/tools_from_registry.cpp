#include "mcp/tools_from_registry.h"

#include <algorithm>
#include <map>
#include <set>

#include "core/log.h"
#include "input/input_commands.h"
#include "splash/splash.h"

namespace d3::mcp {

using nlohmann::json;

namespace {

const std::map<std::string, std::string, std::less<>>& aliases() {
  static const std::map<std::string, std::string, std::less<>> m{{"scene.describe", "describe"},
                                                                 {"scene.query", "query"},
                                                                 {"journal.why", "why"},
                                                                 {"journal.undo", "undo"},
                                                                 {"journal.redo", "redo"}};
  return m;
}

json schema_or_empty(const json& s) {
  if (s.is_object() && s.value("type", std::string()) == "object") return s;
  json out = s.is_object() ? s : json::object();
  out["type"] = "object";
  if (!out.contains("properties")) out["properties"] = json::object();
  return out;
}

std::string action_of(const CommandDesc& d) {
  const auto dot = d.name.find('.');
  return dot == std::string::npos ? d.name : d.name.substr(dot + 1);
}

std::string effects_text(const CommandDesc& d) {
  if (d.effects.empty()) return "read-only";
  std::string s = "effects: ";
  for (std::size_t i = 0; i < d.effects.size(); ++i) s += (i ? ", " : "") + d.effects[i];
  if (d.undoable) s += "; undoable";
  return s;
}

ToolDef command_tool(const CommandDesc& d, std::string name) {
  ToolDef t;
  t.kind = ToolKind::Command;
  t.name = std::move(name);
  t.command = d.name;
  t.description = d.doc + " [command " + d.name + "; " + effects_text(d) + "]";
  t.input_schema = schema_or_empty(d.params_schema);
  t.annotations = json{{"title", d.name}, {"readOnlyHint", d.effects.empty()}, {"openWorldHint", false}};
  return t;
}

ToolDef meta_tool(std::string name, std::string description, json schema, bool read_only) {
  ToolDef t;
  t.kind = ToolKind::Meta;
  t.name = std::move(name);
  t.description = std::move(description);
  t.input_schema = std::move(schema);
  t.annotations = json{{"title", t.name}, {"readOnlyHint", read_only}, {"openWorldHint", false}};
  return t;
}

}  // namespace

bool protocol_at_least(std::string_view negotiated, std::string_view since) { return negotiated >= since; }

bool command_needs_simulation(const CommandDesc& d) {
  return d.group == "physics" || d.group == "physics3d" || d.group == "cells" || d.group == "input" || d.group == "audio" || std::find(d.effects.begin(), d.effects.end(), "physics.write") != d.effects.end();
}

json ToolDef::to_mcp(std::string_view protocol) const {
  json j{{"name", name}, {"description", description}, {"inputSchema", input_schema}};
  if (!annotations.is_null() && protocol_at_least(protocol, "2025-03-26")) {
    if (protocol_at_least(protocol, "2025-06-18")) j["title"] = annotations.value("title", name);
    j["annotations"] = annotations;
  }
  if (!command.empty()) j["_meta"] = json{{"kinex/command", command}};
  if (kind == ToolKind::Group) {
    json cmds = json::array();
    for (const auto& a : actions) cmds.push_back(group + "." + a);
    j["_meta"] = json{{"kinex/group", group}, {"kinex/commands", cmds}};
  }
  return j;
}

const ToolDef* ToolTable::find(std::string_view name) const {
  for (const auto& t : tools)
    if (t.name == name) return &t;
  return nullptr;
}

std::string tool_name_for_command(std::string_view command) {
  std::string out;
  for (char c : command) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    out.push_back(ok ? c : '_');
  }
  if (out.size() > 64) out.resize(64);
  return out;
}

bool valid_tool_name(std::string_view name) {
  if (name.empty() || name.size() > 64) return false;
  return std::all_of(name.begin(), name.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
  });
}

std::string alias_for_command(std::string_view command) {
  auto it = aliases().find(command);
  return it == aliases().end() ? std::string() : it->second;
}

bool effects_allowed(const CommandDesc& d, const std::set<std::string>& allowed) {
  return std::all_of(d.effects.begin(), d.effects.end(), [&](const std::string& e) { return allowed.count(e) > 0; });
}

json guide_schema(const std::vector<std::string>& topics) {
  return json{{"type", "object"},
              {"properties",
               {{"topic", json{{"type", "string"}, {"enum", topics}, {"description", "guide topic; omit for the index"}}},
                {"search", json{{"type", "string"},
                                {"minLength", 1},
                                {"maxLength", 200},
                                {"description", "case-insensitive text search across all topics"}}}}},
              {"additionalProperties", false}};
}

json screenshot_schema() {
  json s = json::parse(R"J({"type":"object","properties":{
    "width":{"type":"integer","minimum":16,"maximum":4096,"description":"pixels; default 960"},
    "height":{"type":"integer","minimum":16,"maximum":4096,"description":"pixels; default 540"},
    "camera":{"type":"integer","minimum":1,"description":"entity with Camera2D; default: the first camera"},
    "region":{"type":"object","description":"world-space box to frame instead of the camera view (meters)",
      "properties":{"min":{"type":"array","items":{"type":"number","minimum":-1e9,"maximum":1e9},"minItems":2,"maxItems":2},
                    "max":{"type":"array","items":{"type":"number","minimum":-1e9,"maximum":1e9},"minItems":2,"maxItems":2}},
      "required":["min","max"],"additionalProperties":false},
    "grid":{"type":"boolean","description":"overlay a 1 m coordinate grid"},
    "labels":{"type":"boolean","description":"overlay entity names and ids"}},
    "additionalProperties":false})J");
  // A frame of the "Made with Kinex" splash instead of the scene: the project's splash
  // settings with these fields over them (splash.set names), at `time` seconds.
  json sp = splash::settings_schema();
  sp["description"] = "render the Made with Kinex splash at `time` s instead of the scene (project settings + "
                      "these overrides, e.g. {\"time\":1.6,\"style\":\"prism\",\"demo_game\":true})";
  sp["properties"]["time"] = json{{"type", "number"}, {"minimum", 0}, {"maximum", 60}, {"description", "seconds"}};
  sp["required"] = json::array({"time"});
  s["properties"]["splash"] = sp;
  return s;
}


json steps_schema(int default_steps) {
  return json{{"type", "object"},
              {"properties",
               {{"steps", json{{"type", "integer"},
                               {"minimum", 1},
                               {"maximum", 36000},
                               {"description", "fixed 60 Hz steps; default " + std::to_string(default_steps)}}}}},
              {"additionalProperties", false}};
}

json logs_read_schema() {
  return json::parse(R"J({"type":"object","properties":{
    "limit":{"type":"integer","minimum":1,"maximum":2000,"description":"newest lines kept; default 100"},
    "level":{"enum":["info","warn","error"],"description":"minimum level; default info"}},
    "additionalProperties":false})J");
}

ToolTable tools_from_registry(const Registry& reg, const std::set<std::string>& allowed_effects,
                              const std::vector<std::string>& guide_topics, std::size_t group_threshold) {
  ToolTable table;
  std::vector<const CommandDesc*> exposed;
  for (const CommandDesc* d : reg.list()) {
    if (!effects_allowed(*d, allowed_effects)) {
      Log::info("mcp: command '{}' not exposed (effects not allowed in this session)", d->name);
      continue;
    }
    exposed.push_back(d);
  }
  table.grouped = exposed.size() > group_threshold;

  // Meta tools first: they are the entry points agents should reach for.
  table.tools.push_back(meta_tool(
      "guide",
      "Kinex manual and agent skills shipped with this engine version: units, axes, commands, how to build "
      "worlds (no generator scripts!), playtesting. Call with no arguments for the index.",
      guide_schema(guide_topics), true));

  // Commands whose MCP face is a meta tool below (same action, richer output: an image
  // instead of a file, plain log text): no second tool for them.
  static const std::map<std::string, std::string, std::less<>> by_meta{{"playtest.step", "playtest_step"},
                                                                         {"playtest.predict", "predict"},
                                                                         {"logs.read", "logs_read"},
                                                                         {"render.screenshot", "screenshot"}};
  std::set<std::string> meta_commands;
  std::map<std::string, std::vector<const CommandDesc*>> groups;
  for (const CommandDesc* d : exposed) {
    if (by_meta.count(d->name)) {
      meta_commands.insert(d->name);
      continue;
    }
    if (const std::string alias = alias_for_command(d->name); !alias.empty()) {
      table.tools.push_back(command_tool(*d, alias));
      continue;
    }
    if (table.grouped) groups[d->group.empty() ? d->name : d->group].push_back(d);
    else table.tools.push_back(command_tool(*d, tool_name_for_command(d->name)));
  }

  table.tools.push_back(meta_tool(
      "screenshot",
      "Render the scene to a PNG image (returned as image content). Check your work with it after every "
      "world-building step. `splash: {time, ...}` renders a frame of the Made with Kinex splash instead.",
      screenshot_schema(), true));
  table.tools.push_back(meta_tool(
      "playtest_step",
      "Advance the playtest simulation by N fixed 60 Hz steps. The first call starts the simulation and runs the "
      "project's scripts; every call first picks up added, removed and edited scripts. A call that takes more than "
      "about 10 s of real time stops early and reports how many steps ran. `input`: player input to play during "
      "these steps, e.g. [{\"type\":\"tap\",\"key\":\"Space\"}, {\"type\":\"click\",\"x\":640,\"y\":360,\"at\":5}] "
      "(see input_inject).",
      playtest_step_schema(), false));
  table.tools.push_back(meta_tool(
      "predict",
      "Simulate N steps ahead on a copy of the world (the scene is not changed): what falls, what touches. "
      "Physics only, scripts do not run; stops early after about 10 s of real time.",
      steps_schema(60), true));
  table.tools.push_back(meta_tool("logs_read", "Read recent engine log lines (errors, warnings, script output).",
                                  logs_read_schema(), true));

  for (ToolDef& t : table.tools)
    if (t.kind == ToolKind::Meta)
      for (const auto& [command, meta] : by_meta)
        if (t.name == meta && meta_commands.count(command)) t.command = command;

  for (auto& [group, cmds] : groups) {
    ToolDef t;
    t.kind = ToolKind::Group;
    t.group = group;
    t.name = tool_name_for_command(group);
    if (table.find(t.name)) t.name = tool_name_for_command(group + "_cmds");
    std::string desc = "Kinex '" + group + "' commands. Set `action` and put its parameters in `params`.\nActions:\n";
    json action_enum = json::array();
    bool read_only = true;
    for (const CommandDesc* d : cmds) {
      const std::string a = action_of(*d);
      t.actions.push_back(a);
      action_enum.push_back(a);
      read_only = read_only && d->effects.empty();
      std::string ps = schema_or_empty(d->params_schema).dump();
      if (ps.size() > 1500) ps = ps.substr(0, 1500) + "...(see guide topic 'commands')";
      desc += "- " + a + ": " + d->doc + " [" + effects_text(*d) + "] params: " + ps + "\n";
    }
    t.description = std::move(desc);
    t.input_schema = json{{"type", "object"},
                          {"properties",
                           {{"action", json{{"type", "string"}, {"enum", action_enum}}},
                            {"params", json{{"type", "object"}, {"description", "parameters of the chosen action"}}}}},
                          {"required", {"action"}},
                          {"additionalProperties", false}};
    t.annotations = json{{"title", group}, {"readOnlyHint", read_only}, {"openWorldHint", false}};
    table.tools.push_back(std::move(t));
  }

  // Drop anything with an invalid or duplicate name (logged; should not happen with sane command names).
  std::vector<ToolDef> clean;
  std::set<std::string> seen;
  for (auto& t : table.tools) {
    if (!valid_tool_name(t.name) || !seen.insert(t.name).second) {
      Log::error("mcp: tool name '{}' invalid or duplicate; skipped", t.name);
      continue;
    }
    clean.push_back(std::move(t));
  }
  table.tools = std::move(clean);
  return table;
}

}  // namespace d3::mcp
