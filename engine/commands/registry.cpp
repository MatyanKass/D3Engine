#include "commands/registry.h"

#include <algorithm>
#include <exception>

#include "commands/journal.h"
#include "commands/schema.h"
#include "core/log.h"
#include "physics2d/physics2d.h"
#include "physics3d/physics3d.h"

namespace d3 {

using nlohmann::json;

const char* author_name(Author a) {
  switch (a) {
    case Author::Human: return "human";
    case Author::Agent: return "agent";
    case Author::Script: return "script";
    case Author::File: return "file";
  }
  return "?";
}

bool parse_author(std::string_view s, Author& out) {
  if (s == "human") out = Author::Human;
  else if (s == "agent") out = Author::Agent;
  else if (s == "script") out = Author::Script;
  else if (s == "file") out = Author::File;
  else return false;
  return true;
}

Result Result::success(json value) {
  Result r;
  r.ok = true;
  r.value = std::move(value);
  return r;
}

Result Result::failure(std::string code, std::string text) {
  Result r;
  r.ok = false;
  r.error_code = std::move(code);
  r.error_text = std::move(text);
  return r;
}

void Context::touch(EntityId id) {
  if (id == kNoEntity) return;
  if (std::find(touched.begin(), touched.end(), id) == touched.end()) touched.push_back(id);
}

bool Registry::add(CommandDesc desc) {
  if (desc.name.empty() || !desc.run) {
    Log::error("registry: command '{}' rejected (empty name or no run handler)", desc.name);
    return false;
  }
  if (std::string err; !schema_supported(desc.params_schema, err, "params") ||
                       !schema_supported(desc.result_schema, err, "result")) {
    Log::error("registry: command '{}' rejected: {}", desc.name, err);
    return false;
  }
  if (desc.undoable && !desc.undo) {
    Log::error("registry: command '{}' is undoable but has no undo handler", desc.name);
    return false;
  }
  if (commands_.count(desc.name)) {
    Log::error("registry: duplicate command '{}'", desc.name);
    return false;
  }
  std::sort(desc.effects.begin(), desc.effects.end());
  std::string key = desc.name;
  commands_.emplace(std::move(key), std::move(desc));
  return true;
}

const CommandDesc* Registry::find(std::string_view name) const {
  auto it = commands_.find(name);
  return it == commands_.end() ? nullptr : &it->second;
}

namespace {

std::size_t edit_distance(std::string_view a, std::string_view b) {
  std::vector<std::size_t> prev(b.size() + 1), cur(b.size() + 1);
  for (std::size_t j = 0; j <= b.size(); ++j) prev[j] = j;
  for (std::size_t i = 1; i <= a.size(); ++i) {
    cur[0] = i;
    for (std::size_t j = 1; j <= b.size(); ++j) {
      const std::size_t sub = prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1);
      cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, sub});
    }
    std::swap(prev, cur);
  }
  return prev[b.size()];
}

bool is_journaled(const CommandDesc& d) { return !d.effects.empty() && d.group != "journal"; }

bool touches_files(const CommandDesc& d) {
  return std::any_of(d.effects.begin(), d.effects.end(), [](const std::string& e) { return e.starts_with("fs."); });
}

}  // namespace

std::vector<std::string> Registry::suggest(std::string_view name) const {
  std::vector<std::pair<std::size_t, std::string>> scored;
  for (const auto& [n, d] : commands_) {
    const std::size_t dist = edit_distance(name, n);
    const bool same_action = n.size() >= name.size() && n.find(name) != std::string::npos;
    if (dist <= 3 || same_action) scored.emplace_back(dist, n);
  }
  std::sort(scored.begin(), scored.end());
  std::vector<std::string> out;
  for (std::size_t i = 0; i < scored.size() && i < 3; ++i) out.push_back(scored[i].second);
  return out;
}

void sync_runtime(Context& ctx, const std::vector<EntityId>& touched) {
  if (!ctx.scene || touched.empty()) return;
  try {
    if (ctx.physics) ctx.physics->sync(*ctx.scene, touched);
  } catch (const std::exception& e) {
    Log::error("physics sync failed: {}", e.what());
  }
  try {
    if (ctx.physics3d) ctx.physics3d->sync(*ctx.scene, touched);
  } catch (const std::exception& e) {
    Log::error("physics3d sync failed: {}", e.what());
  }
}

Result Registry::call(Context& ctx, std::string_view name, const json& params_in, Author author) {
  const CommandDesc* desc = find(name);
  if (!desc) {
    constexpr std::size_t kMaxShown = 128;  // names are not bounded by a schema
    std::string text = "unknown command '" + std::string(name.substr(0, kMaxShown)) +
                       (name.size() > kMaxShown ? "...'" : "'");
    const auto near = name.size() <= kMaxShown ? suggest(name) : std::vector<std::string>{};
    if (!near.empty()) {
      text += "; did you mean ";
      for (std::size_t i = 0; i < near.size(); ++i) text += (i ? ", '" : "'") + near[i] + "'";
      text += "?";
    }
    text += " (the manifest lists all commands)";
    return Result::failure("UnknownCommand", text);
  }

  const json params = params_in.is_null() ? json::object() : params_in;
  ctx.author = author;
  ctx.undo_data = nullptr;
  ctx.redo_data = nullptr;
  ctx.touched.clear();

  Result r;
  std::string err;
  if (touches_files(*desc) && ctx.fs_root.empty()) {
    r = Result::failure("NoProjectRoot", desc->name + ": this session has no project folder (Context::fs_root is "
                                         "empty), so file commands are refused");
  } else if (!validate_schema(desc->params_schema, params, err)) {
    r = Result::failure("InvalidParams", desc->name + ": " + err);
  } else {
    try {
      r = desc->run(ctx, params);
    } catch (const std::exception& e) {
      r = Result::failure("InternalError", desc->name + ": " + e.what());
    } catch (...) {
      r = Result::failure("InternalError", desc->name + ": unknown exception");
    }
  }

  if (r.ok) sync_runtime(ctx, ctx.touched);

  if (ctx.journal && is_journaled(*desc)) {
    JournalEntry e;
    e.action = "call";
    e.command = desc->name;
    e.author = author;
    e.session = ctx.session;
    e.params = params;
    e.ok = r.ok;
    e.result = r.ok ? r.value : json{{"error_code", r.error_code}, {"error_text", r.error_text}};
    e.undo_data = ctx.undo_data;
    e.touched = ctx.touched;
    e.undoable = r.ok && desc->undoable;
    ctx.journal->record(std::move(e));
  }
  return r;
}

std::vector<const CommandDesc*> Registry::list() const {
  std::vector<const CommandDesc*> out;
  out.reserve(commands_.size());
  for (const auto& [n, d] : commands_) out.push_back(&d);
  return out;
}

json Registry::manifest() const {
  json cmds = json::array();
  for (const auto& [n, d] : commands_) {
    cmds.push_back(json{{"name", d.name},
                        {"group", d.group},
                        {"doc", d.doc},
                        {"params", d.params_schema.is_null() ? json::object() : d.params_schema},
                        {"result", d.result_schema.is_null() ? json::object() : d.result_schema},
                        {"effects", d.effects},
                        {"undoable", d.undoable}});
  }
  return json{{"engine", "Kinex"}, {"version", kKinexVersion}, {"commands", std::move(cmds)}};
}

}  // namespace d3
