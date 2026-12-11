// Kinex (D3 Engine) — Luau scripting (spec 4.5). One VM per running world.
//
// Sandbox: no io/os/debug/loadstring/dofile/getfenv/setfenv; globals are
// read-only (luaL_sandbox) and every script runs in its own environment.
// print() goes to the engine log (stdout is reserved for MCP). require(path)
// only loads .luau files inside the project folder. A runaway script is
// stopped after the time budget. math.sin/cos/tan/asin/acos/atan/atan2/exp/log/
// log10/pow/sqrt/sinh/cosh/tanh are d3::detmath (same bits on every platform);
// the `^` operator still uses the system pow except for ^2, ^3 and ^0.5 -
// simulation code should call math.pow.
//
// API seen by a script (generated from the command registry):
//   kinex.call("scene.set", {id = 3, components = {...}})  -- any command; raises on error
//   kinex.scene.set({...}), kinex.physics.apply_impulse({...}) ...  -- same, per command
//   kinex.commands()                    -- sorted list of command names
//   kinex.Heartbeat:Connect(function(dt) end)   -- every fixed step, dt in seconds
//   kinex.SoundEnded:Connect(function(voiceId, entityId, reason) end)  -- a voice finished (audio.*)
//   script.Id, script.Name, script.Touched:Connect(function(otherId, isSensor) end)
//   ... and every other event of the shared bus (script_common.h): Global events
//   are kinex.<Name>, Entity events script.<Name>.
// Commands from scripts are journaled with author "script". project.* is not
// callable from scripts (it would replace the running world), and commands
// whose effects are not in the script allowlist fail with EffectDenied (see
// load_script_effects). The Luau heap is capped (set_memory_limit_bytes).
//
// Errors carry file:line and the entity: "scripts/box.luau:7: boom (entity 4 'Box')".
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/ids.h"
#include "script/script_common.h"

struct lua_State;

namespace d3 {

struct Context;

class LuauVM {
 public:
  LuauVM();
  ~LuauVM();
  LuauVM(const LuauVM&) = delete;
  LuauVM& operator=(const LuauVM&) = delete;

  // Context the scripts act through (registry, scene, physics...). Must outlive the VM.
  // project_root confines require(); empty = require disabled.
  void bind(Context* ctx, std::filesystem::path project_root);

  // Loads <project_root>/<file> for an entity and runs its top level.
  bool load_script(EntityId entity, const std::string& entity_name, const std::string& file);
  // Same from a string (tests, REPL). chunk_name is shown in errors.
  bool run_string(EntityId entity, const std::string& entity_name, const std::string& chunk_name,
                  const std::string& source);

  // Forgets every script of the entity (its handlers stop firing). Returns how many.
  std::size_t unload_script(EntityId entity);
  bool has_script(EntityId entity) const;
  // True when a file loaded through require() no longer has the content it was
  // loaded with (or is gone). clear_modules() empties the require cache; scripts
  // that already hold a module keep their copy until they are reloaded.
  bool modules_changed() const;
  void clear_modules();

  // Fires kinex.Heartbeat in every script (entity id order).
  void heartbeat(double dt);
  // Fires script.Touched of a (with b) and of b (with a).
  void touched(EntityId a, EntityId b, bool sensor);
  // Delivers an event of the shared event bus (script_events()): a Global event
  // to every script, an Entity event to the scripts of ev.target. Unknown names
  // are ignored.
  void emit(const ScriptEvent& ev);
  // Same, restricted to the scripts of one entity (ScriptHost interleaves VMs by entity id).
  void emit_for(EntityId entity, const ScriptEvent& ev);
  // Entities that have at least one script, ascending.
  std::vector<EntityId> entities() const;

  // The newest kMaxErrors errors, oldest first. errors_total() counts every error
  // since the VM started (it only grows), so "errors since X" survives the cap.
  static constexpr std::size_t kMaxErrors = ScriptErrorLog::kMaxErrors;
  const std::vector<ScriptError>& errors() const { return errlog_->errors(); }
  std::uint64_t errors_total() const { return errlog_->total(); }
  void clear_errors() { errlog_->clear(); }
  // Report into a log shared with other VMs (ScriptHost); null = the VM's own. Must outlive the VM.
  void share_error_log(ScriptErrorLog* log) { errlog_ = log ? log : &own_errors_; }
  // Per call into Luau (top level or one event handler). Default 1000 ms.
  void set_time_budget_ms(double ms) { budget_ms_ = ms; }
  // An outer wall-clock limit for a batch of calls (one MCP playtest_step): no
  // handler runs past it, whatever its own budget. Negative = no limit.
  void set_deadline_in_ms(double ms);
  // How many times a script was cut off by a time limit. A cut depends on the
  // machine's speed: after one, the run is no longer reproducible.
  std::uint64_t budget_trips() const;
  // Cap on the Luau heap (default 256 MB); growing past it raises "not enough memory".
  static constexpr std::size_t kDefaultMemoryLimit = kDefaultScriptMemoryLimit;
  void set_memory_limit_bytes(std::size_t bytes);
  std::size_t memory_used_bytes() const;
  // Effects a script's kinex.call may use (default_script_effects()).
  void set_allowed_effects(std::set<std::string> effects);
  // Seeds math.random. Luau seeds it from time and addresses; the VM starts from seed 1
  // and Sim uses the project seed, so scripted worlds replay bit for bit.
  void seed_random(std::uint64_t seed);
  std::size_t script_count() const { return scripts_.size(); }

  // Internal (used by the C callbacks).
  struct Impl;

 private:
  struct ScriptInst {
    EntityId entity = kNoEntity;
    std::string name, file;
    int env_ref = 0;  // lua_ref handle
    std::vector<std::pair<std::string, int>> signals;  // event name -> lua_ref of its Signal
  };
  bool run_chunk(ScriptInst& inst, const std::string& chunk_name, const std::string& source);
  void add_instance(ScriptInst inst);
  // Calls every handler of the instance's signal for ev.
  void fire(const ScriptInst& inst, const ScriptEvent& ev);
  void report(const ScriptInst* inst, const std::string& raw);

  lua_State* L_ = nullptr;
  std::unique_ptr<Impl> impl_;
  std::vector<ScriptInst> scripts_;  // sorted by entity id
  ScriptErrorLog own_errors_;
  ScriptErrorLog* errlog_ = &own_errors_;
  double budget_ms_ = 1000.0;

};

}  // namespace d3
