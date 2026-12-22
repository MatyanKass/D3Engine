// Kinex (D3 Engine) — the scripts of one running world: a Luau VM and a
// JavaScript VM behind one interface. The Script component's file extension
// picks the VM (.js/.mjs/.cjs -> JavaScript, anything else -> Luau); both see
// the same command API, the same events (script_common.h) in the same order
// (entity id order across both VMs) and report into one error log.
//
// Limits apply per VM: each has its own heap cap (default 256 MB) and the same
// per-call time budget.
#pragma once

#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "script/js_vm.h"
#include "script/luau_vm.h"
#include "script/script_common.h"

namespace d3 {

class ScriptHost {
 public:
  ScriptHost();
  ScriptHost(const ScriptHost&) = delete;
  ScriptHost& operator=(const ScriptHost&) = delete;

  void bind(Context* ctx, std::filesystem::path project_root);

  bool load_script(EntityId entity, const std::string& entity_name, const std::string& file);
  // The chunk name's extension picks the VM, as for files.
  bool run_string(EntityId entity, const std::string& entity_name, const std::string& chunk_name,
                  const std::string& source);
  std::size_t unload_script(EntityId entity);
  bool has_script(EntityId entity) const;
  bool modules_changed() const;
  void clear_modules();

  // Events (entity id order across both VMs; for one entity Luau scripts first).
  void heartbeat(double dt);
  void touched(EntityId a, EntityId b, bool sensor);
  // Any event of the shared bus (add_script_event): Global -> every script,
  // Entity -> the scripts of ev.target.
  void emit(const ScriptEvent& ev);

  static constexpr std::size_t kMaxErrors = ScriptErrorLog::kMaxErrors;
  const std::vector<ScriptError>& errors() const { return errors_.errors(); }
  std::uint64_t errors_total() const { return errors_.total(); }
  void clear_errors() { errors_.clear(); }

  void set_time_budget_ms(double ms);
  void set_deadline_in_ms(double ms);
  std::uint64_t budget_trips() const;
  void set_memory_limit_bytes(std::size_t bytes);  // per VM
  std::size_t memory_used_bytes() const;           // both VMs
  void set_allowed_effects(const std::set<std::string>& effects);
  void seed_random(std::uint64_t seed);
  std::size_t script_count() const { return luau_.script_count() + js_.script_count(); }

  LuauVM& luau() { return luau_; }
  JsVM& js() { return js_; }

 private:
  void emit_ordered(const ScriptEvent& ev);

  ScriptErrorLog errors_;  // declared first: the VMs report into it
  LuauVM luau_;
  JsVM js_;
};

}  // namespace d3
