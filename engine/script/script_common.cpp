// Shared by the Luau and JavaScript VMs. See script_common.h.
#include "script/script_common.h"

#include <algorithm>
#include <cctype>

#include "commands/registry.h"
#include "commands/schema.h"
#include "core/log.h"
#include "core/paths.h"
#include "scene/serialize_json.h"

namespace d3 {

namespace fs = std::filesystem;
using nlohmann::json;

std::string ScriptError::text() const {
  std::string s = file;
  if (line > 0) s += ":" + std::to_string(line);
  s += ": " + message;
  if (entity != kNoEntity) s += " (entity " + std::to_string(entity) + " '" + entity_name + "')";
  return s;
}

void ScriptErrorLog::add(ScriptError e) {
  if (e.message.size() > kMaxErrorBytes) {
    e.message.resize(kMaxErrorBytes);
    e.message += " ...[truncated]";
  }
  if (e.file.size() > 512) e.file.resize(512);
  Log::error("script error: {}", e.text());
  ++total_;
  // A script that fails every step must not grow the process: keep the newest.
  if (errors_.size() >= kMaxErrors) errors_.erase(errors_.begin(), errors_.begin() + (errors_.size() - kMaxErrors + 1));
  errors_.push_back(std::move(e));
}

bool split_file_line(const std::string& raw, std::string& file, int& line, std::string& message) {
  // "^(.+?):(\d+): (.*)$" without std::regex (it recurses per character).
  for (std::size_t i = 1; i < raw.size(); ++i) {
    if (raw[i] != ':') continue;
    std::size_t j = i + 1;
    while (j < raw.size() && j - i <= 9 && std::isdigit(static_cast<unsigned char>(raw[j]))) ++j;
    if (j == i + 1 || j - i > 9) continue;
    if (raw.compare(j, 2, ": ") != 0) continue;
    file = raw.substr(0, i);
    line = std::stoi(raw.substr(i + 1, j - i - 1));
    message = raw.substr(j + 2);
    return true;
  }
  return false;
}

// ---- effects ------------------------------------------------------------------

const std::set<std::string>& default_script_effects() {
  static const std::set<std::string> s{"audio.write", "input.write", "physics.write", "scene.write"};
  return s;
}

const std::set<std::string>& script_effects_ceiling() {
  static const std::set<std::string> s{"audio.write", "input.write", "journal.write", "physics.write", "scene.write"};
  return s;
}

std::set<std::string> load_script_effects(const fs::path& project_root, std::string& warning) {
  warning.clear();
  fs::path file;
  std::string err;
  std::error_code ec;
  if (project_root.empty() || !resolve_inside(project_root, ".d3/policy.json", file, err) || !fs::exists(file, ec))
    return default_script_effects();
  static const json schema = json::parse(R"({"type":"object","properties":{
      "script_effects":{"type":"array","items":{"type":"string","maxLength":64},"maxItems":32}},
      "additionalProperties":false})");
  json j;
  if (!read_json_file(file, j, err) || !validate_schema(schema, j, err, "policy")) {
    warning = ".d3/policy.json: " + err + "; scripts get read-only access";
    return {};
  }
  if (!j.contains("script_effects")) return default_script_effects();
  std::set<std::string> out;
  for (const auto& e : j["script_effects"]) {
    const std::string name = e.get<std::string>();
    if (script_effects_ceiling().count(name)) {
      out.insert(name);
    } else {
      warning += (warning.empty() ? ".d3/policy.json: ignored effects scripts can never have: " : ", ") + name;
    }
  }
  return out;
}

std::string script_call_denied(const Context& ctx, const std::string& name, const std::set<std::string>& allowed) {
  if (name.rfind("project.", 0) == 0) return "NotAllowedFromScript: " + name + " cannot be called from a script";
  if (!ctx.registry) return "";
  if (const CommandDesc* d = ctx.registry->find(name)) {
    for (const std::string& e : d->effects) {
      if (allowed.count(e)) continue;
      return "EffectDenied: " + name + " needs effect '" + e +
             "', which scripts of this project may not use (.d3/policy.json script_effects)";
    }
  }
  return "";
}

Result script_call(Context& ctx, const std::string& name, const json& params, const std::set<std::string>& allowed) {
  if (!ctx.registry) return Result::failure("NoSession", "scripts are not bound to an engine session");
  const std::string denied = script_call_denied(ctx, name, allowed);
  if (!denied.empty()) {
    const auto colon = denied.find(": ");
    return Result::failure(denied.substr(0, colon), denied.substr(colon + 2));
  }
  const Author saved = ctx.author;
  Result r = ctx.registry->call(ctx, name, params, Author::Script);
  ctx.author = saved;
  return r;
}

// ---- events -------------------------------------------------------------------

namespace {

std::vector<ScriptEventDesc>& event_list() {
  static std::vector<ScriptEventDesc> v = [] {
    std::vector<ScriptEventDesc> out;
    ScriptEventDesc hb;
    hb.name = "Heartbeat";
    hb.scope = ScriptEventDesc::Scope::Global;
    hb.doc = "Every fixed simulation step (60 Hz), after physics and Touched events, in entity id order.";
    hb.args = {{"dt", "number", "s", "length of the step (1/60 s)"}};
    out.push_back(hb);
    ScriptEventDesc t;
    t.name = "Touched";
    t.scope = ScriptEventDesc::Scope::Entity;
    t.doc = "This entity's collider began touching another one (once per contact, after the physics step).";
    t.args = {{"otherId", "integer", "", "id of the other entity"},
              {"isSensor", "boolean", "", "true when either collider is a sensor (no collision response)"}};
    out.push_back(t);
    return out;
  }();
  return v;
}

bool pascal_case(const std::string& s) {
  if (s.empty() || s.size() > 64 || !std::isupper(static_cast<unsigned char>(s[0]))) return false;
  return std::all_of(s.begin(), s.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; });
}

}  // namespace

const std::vector<ScriptEventDesc>& script_events() { return event_list(); }

const ScriptEventDesc* find_script_event(const std::string& name) {
  for (const ScriptEventDesc& d : event_list())
    if (d.name == name) return &d;
  return nullptr;
}

bool add_script_event(ScriptEventDesc desc) {
  if (!pascal_case(desc.name) || find_script_event(desc.name)) {
    Log::error("script events: cannot add '{}' (empty, not PascalCase or already registered)", desc.name);
    return false;
  }
  auto& v = event_list();
  const auto at = std::lower_bound(v.begin(), v.end(), desc.name,
                                   [](const ScriptEventDesc& d, const std::string& n) { return d.name < n; });
  v.insert(at, std::move(desc));
  return true;
}

}  // namespace d3
