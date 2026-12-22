// Kinex (D3 Engine) — JavaScript (ES2023) scripting on QuickJS-ng. Same API
// surface as LuauVM (luau_vm.h); ScriptHost (script_host.h) picks the VM by the
// script's file extension (.js/.mjs/.cjs here, .luau/.lua there).
//
// One JS runtime per running world (one heap, capped at 256 MB by default), and
// one JS realm (context) per script instance: every script has its own globals,
// like a Luau script has its own environment. Scripts share nothing but the
// scene and the commands.
//
// Sandbox:
//   * no `std`/`os` modules (quickjs-libc is not even compiled in), no files,
//     no processes, no network, no timers;
//   * no code from strings: `eval` is removed and the Function / AsyncFunction /
//     GeneratorFunction / AsyncGeneratorFunction constructors throw EvalError;
//   * `require(path)` (CommonJS, .js) and `import` (ES modules, .mjs) load only
//     files inside the project folder: "./x" and "../x" relative to the importing
//     file, anything else relative to the project root; extension optional;
//   * no WeakRef / FinalizationRegistry (they expose GC timing);
//   * a time budget per call into JS (top level, one event handler, the promise
//     jobs it queued): a runaway script gets an uncatchable error, and the heap is
//     capped (set_memory_limit_bytes). Native recursion is capped (RangeError).
//     A script whose handler or promise jobs run past its own budget is stopped
//     (no more events) until it is reloaded. Generic Array.prototype methods
//     refuse lengths above 2^24: QuickJS loops over them natively without an
//     interrupt check (join, reverse, copyWithin, ...).
//
// Determinism (same seed + same inputs = same bits, spec 4.11):
//   * Math.sin/cos/tan/asin/acos/atan/atan2/exp/log/log2/log10/pow/sinh/cosh/tanh/
//     asinh/acosh/atanh/expm1/log1p/cbrt/hypot run on d3::detmath (same bits on
//     every platform); the `**` operator still uses the C library pow except for
//     small integer exponents: simulation code should call Math.pow;
//   * Math.random() is a PCG32 stream seeded from the project seed (seed_random),
//     shared by all JS scripts of the world;
//   * Date.now(), new Date() and performance.now() are simulation time (ms since
//     the world started: the sum of the Heartbeat dt so far), never the wall clock;
//     local-time Date methods behave as UTC (no machine time zone leaks in).
//
// API seen by a script (generated from the command registry and the event bus):
//   kinex.call("scene.set", {id: 3, components: {...}})  // any command; throws on error
//   kinex.scene.set({...}), kinex.physics.apply_impulse({...}) ...  // same, per command
//   kinex.commands()                                     // sorted list of command names
//   kinex.Heartbeat.connect(dt => {...})                 // returns {disconnect(), connected}
//   script.Id, script.Name, script.File, script.Touched.connect((otherId, isSensor) => {...})
//   console.log/info/warn/error, print(...)              // engine log, never stdout
// A failed command throws an Error whose message is "Code: text" and whose
// `code` property is the stable error code ("NotFound", "EffectDenied", ...).
//
// Errors read like Luau's: "scripts/box.js:7: boom (entity 4 'Box')"; an Error
// other than a plain `Error` keeps its name: "...: TypeError: x is not a function".
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "core/ids.h"
#include "script/script_common.h"

namespace d3 {

struct Context;

// True for the file names JsVM runs (.js, .mjs, .cjs); everything else is Luau.
bool is_js_script_file(const std::string& file);

class JsVM {
 public:
  JsVM();
  ~JsVM();
  JsVM(const JsVM&) = delete;
  JsVM& operator=(const JsVM&) = delete;

  // Context the scripts act through. Must outlive the VM. project_root confines
  // require/import; empty = both disabled.
  void bind(Context* ctx, std::filesystem::path project_root);

  // Loads <project_root>/<file> for an entity and runs its top level (.mjs = ES module).
  bool load_script(EntityId entity, const std::string& entity_name, const std::string& file);
  // Same from a string (tests). chunk_name is shown in errors; a ".mjs" name runs as a module.
  bool run_string(EntityId entity, const std::string& entity_name, const std::string& chunk_name,
                  const std::string& source);

  std::size_t unload_script(EntityId entity);
  bool has_script(EntityId entity) const;
  bool modules_changed() const;
  void clear_modules();

  // Heartbeat also advances the simulation clock (Date.now) by dt first.
  void heartbeat(double dt);
  void touched(EntityId a, EntityId b, bool sensor);
  void emit(const ScriptEvent& ev);
  void emit_for(EntityId entity, const ScriptEvent& ev);
  std::vector<EntityId> entities() const;

  static constexpr std::size_t kMaxErrors = ScriptErrorLog::kMaxErrors;
  const std::vector<ScriptError>& errors() const { return errlog_->errors(); }
  std::uint64_t errors_total() const { return errlog_->total(); }
  void clear_errors() { errlog_->clear(); }
  void share_error_log(ScriptErrorLog* log) { errlog_ = log ? log : &own_errors_; }

  void set_time_budget_ms(double ms) { budget_ms_ = ms; }
  void set_deadline_in_ms(double ms);
  std::uint64_t budget_trips() const;
  static constexpr std::size_t kDefaultMemoryLimit = kDefaultScriptMemoryLimit;
  void set_memory_limit_bytes(std::size_t bytes);
  std::size_t memory_used_bytes() const;
  // Native stack the JS interpreter may use below the entry point (RangeError past it).
  // One JS call takes about 5 KB of native stack in a release build (25 KB in debug),
  // so 4 MB allows ~800 nested calls. Executables that link d3script get an 8 MB main
  // thread stack on Windows (engine/CMakeLists.txt; Linux and macOS have 8 MB). On
  // Android the app's main thread is smaller: 512 KB there (~100 nested calls).
#if defined(__ANDROID__)
  static constexpr std::size_t kMaxStackBytes = std::size_t{512} << 10;
#else
  static constexpr std::size_t kMaxStackBytes = std::size_t{4} << 20;
#endif
  void set_allowed_effects(std::set<std::string> effects);
  void seed_random(std::uint64_t seed);
  // Simulation clock seen by Date.now() (seconds). heartbeat() advances it.
  void set_sim_time(double seconds);
  double sim_time() const;
  std::size_t script_count() const { return scripts_.size(); }

  struct Impl;
  struct Script;

 private:
  bool run_chunk(Script& s, const std::string& chunk_name, const std::string& source);
  void add_instance(std::unique_ptr<Script> s);
  void fire(Script& s, const ScriptEvent& ev);

  std::unique_ptr<Impl> impl_;
  std::vector<std::unique_ptr<Script>> scripts_;  // sorted by entity id
  ScriptErrorLog own_errors_;
  ScriptErrorLog* errlog_ = &own_errors_;
  double budget_ms_ = 1000.0;
};

}  // namespace d3
