// Luau + JavaScript behind one interface. See script_host.h.
#include "script/script_host.h"

#include <algorithm>

namespace d3 {

using nlohmann::json;

ScriptHost::ScriptHost() {
  luau_.share_error_log(&errors_);
  js_.share_error_log(&errors_);
}

void ScriptHost::bind(Context* ctx, std::filesystem::path project_root) {
  luau_.bind(ctx, project_root);
  js_.bind(ctx, std::move(project_root));
}

bool ScriptHost::load_script(EntityId entity, const std::string& entity_name, const std::string& file) {
  return is_js_script_file(file) ? js_.load_script(entity, entity_name, file)
                                 : luau_.load_script(entity, entity_name, file);
}

bool ScriptHost::run_string(EntityId entity, const std::string& entity_name, const std::string& chunk_name,
                            const std::string& source) {
  return is_js_script_file(chunk_name) ? js_.run_string(entity, entity_name, chunk_name, source)
                                       : luau_.run_string(entity, entity_name, chunk_name, source);
}

std::size_t ScriptHost::unload_script(EntityId entity) { return luau_.unload_script(entity) + js_.unload_script(entity); }
bool ScriptHost::has_script(EntityId entity) const { return luau_.has_script(entity) || js_.has_script(entity); }
bool ScriptHost::modules_changed() const { return luau_.modules_changed() || js_.modules_changed(); }
void ScriptHost::clear_modules() {
  luau_.clear_modules();
  js_.clear_modules();
}

void ScriptHost::emit_ordered(const ScriptEvent& ev) {
  const ScriptEventDesc* d = find_script_event(ev.name);
  if (!d) return;
  if (d->scope == ScriptEventDesc::Scope::Entity) {
    luau_.emit_for(ev.target, ev);
    js_.emit_for(ev.target, ev);
    return;
  }
  std::vector<EntityId> ids = luau_.entities();
  const std::vector<EntityId> js_ids = js_.entities();
  if (js_ids.empty()) {
    luau_.emit(ev);
    return;
  }
  if (ids.empty()) {
    js_.emit(ev);
    return;
  }
  std::vector<EntityId> all;
  std::set_union(ids.begin(), ids.end(), js_ids.begin(), js_ids.end(), std::back_inserter(all));
  for (EntityId id : all) {
    luau_.emit_for(id, ev);
    js_.emit_for(id, ev);
  }
}

void ScriptHost::emit(const ScriptEvent& ev) { emit_ordered(ev); }

void ScriptHost::heartbeat(double dt) {
  js_.set_sim_time(js_.sim_time() + dt);  // Date.now() in JS
  emit_ordered(ScriptEvent{"Heartbeat", kNoEntity, json::array({dt})});
}

void ScriptHost::touched(EntityId a, EntityId b, bool sensor) {
  const ScriptEvent ea{"Touched", a, json::array({static_cast<std::int64_t>(b), sensor})};
  const ScriptEvent eb{"Touched", b, json::array({static_cast<std::int64_t>(a), sensor})};
  if (a <= b) {
    emit_ordered(ea);
    if (a != b) emit_ordered(eb);
  } else {
    emit_ordered(eb);
    emit_ordered(ea);
  }
}

void ScriptHost::set_time_budget_ms(double ms) {
  luau_.set_time_budget_ms(ms);
  js_.set_time_budget_ms(ms);
}
void ScriptHost::set_deadline_in_ms(double ms) {
  luau_.set_deadline_in_ms(ms);
  js_.set_deadline_in_ms(ms);
}
std::uint64_t ScriptHost::budget_trips() const { return luau_.budget_trips() + js_.budget_trips(); }
void ScriptHost::set_memory_limit_bytes(std::size_t bytes) {
  luau_.set_memory_limit_bytes(bytes);
  js_.set_memory_limit_bytes(bytes);
}
std::size_t ScriptHost::memory_used_bytes() const { return luau_.memory_used_bytes() + js_.memory_used_bytes(); }
void ScriptHost::set_allowed_effects(const std::set<std::string>& effects) {
  luau_.set_allowed_effects(effects);
  js_.set_allowed_effects(effects);
}
void ScriptHost::seed_random(std::uint64_t seed) {
  luau_.seed_random(seed);
  js_.seed_random(seed);
}

}  // namespace d3
