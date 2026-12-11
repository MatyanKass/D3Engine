// Kinex (D3 Engine) — what every script VM shares (Luau and JavaScript):
//   * ScriptError and the error log (newest kMaxErrors kept, total counted),
//   * the script effect policy (.d3/policy.json) and the one gate every
//     kinex.call from a script goes through (script_call),
//   * the script event bus: the list of events scripts can connect to
//     (Heartbeat, Touched, ... and whatever other modules register) and the
//     event value a VM delivers.
//
// Adding an event (e.g. input): register it once with add_script_event() at
// startup, then deliver it with ScriptHost::emit(). Both VMs expose it
// automatically (Luau: kinex.Name:Connect / script.Name:Connect; JS:
// kinex.Name.connect / script.Name.connect), and the generated kinex.d.ts and
// docs/api/events.md list it.
#pragma once

#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/ids.h"

namespace d3 {

struct Context;
struct Result;

// ---- errors ------------------------------------------------------------------

struct ScriptError {
  std::string file;  // project-relative script path
  int line = 0;      // 0 = unknown
  EntityId entity = kNoEntity;
  std::string entity_name;
  std::string message;
  std::string text() const;  // "file:line: message (entity N 'Name')"
};

// The errors of one VM, or of several VMs that share it (ScriptHost).
class ScriptErrorLog {
 public:
  static constexpr std::size_t kMaxErrors = 256;
  static constexpr std::size_t kMaxErrorBytes = 2048;  // one message
  // Truncates, logs (Log::error) and keeps the newest kMaxErrors.
  void add(ScriptError e);
  const std::vector<ScriptError>& errors() const { return errors_; }
  std::uint64_t total() const { return total_; }
  void clear() { errors_.clear(); }

 private:
  std::vector<ScriptError> errors_;
  std::uint64_t total_ = 0;
};

// ---- effects -------------------------------------------------------------------

// Effects scripts may use when the project has no policy: scene.write and
// physics.write (plus read-only commands, which have no effects).
const std::set<std::string>& default_script_effects();
// Everything a project policy may grant scripts; anything else (fs.*, process.*,
// net.*, sim.control) is never available to scripts.
const std::set<std::string>& script_effects_ceiling();
// Reads <project_root>/.d3/policy.json {"script_effects": [...]}: no file =
// defaults; listed effects are clamped to the ceiling; a broken file = read-only.
// `warning` explains what was ignored or why the file was rejected.
std::set<std::string> load_script_effects(const std::filesystem::path& project_root, std::string& warning);

// Why a script may not call `name` with these allowed effects ("" = it may):
// "NotAllowedFromScript: ..." for project.*, "EffectDenied: ..." for an effect
// outside `allowed`. Unknown commands pass (the registry reports them).
std::string script_call_denied(const Context& ctx, const std::string& name, const std::set<std::string>& allowed);
// The one way scripts run commands: the gate above, then Registry::call with
// author Script (journaled, not undoable as a step of its own). The caller's
// author is restored.
Result script_call(Context& ctx, const std::string& name, const nlohmann::json& params,
                   const std::set<std::string>& allowed);

// What one value passed from a script to a command may weigh once copied out of
// the VM heap (the copy lives in the process heap, outside the VM's memory cap).
inline constexpr std::size_t kMaxScriptJsonNodes = 65536;
inline constexpr std::size_t kMaxScriptJsonBytes = std::size_t{4} << 20;
inline constexpr std::size_t kMaxPrintBytes = 4096;  // one print() line
inline constexpr std::size_t kDefaultScriptMemoryLimit = std::size_t{256} << 20;

// ---- events ------------------------------------------------------------------

struct ScriptEventArg {
  std::string name;   // camelCase, as handlers see it: "dt", "otherId"
  std::string type;   // "number" | "integer" | "boolean" | "string" | "object"
  std::string units;  // "s", "m", "" ...
  std::string doc;
};

struct ScriptEventDesc {
  // Global: kinex.<name> in every script. Entity: script.<name>, delivered only to
  // the scripts of the target entity.
  enum class Scope { Global, Entity };
  std::string name;  // PascalCase: "Heartbeat"
  Scope scope = Scope::Global;
  std::string doc;
  std::vector<ScriptEventArg> args;
};

// The event list, sorted by name. Heartbeat and Touched are always there.
const std::vector<ScriptEventDesc>& script_events();
const ScriptEventDesc* find_script_event(const std::string& name);
// Registers an event (call at startup, before a VM is created: VMs build their
// signals from this list when a script loads). False on an empty/duplicate name
// or a name that is not PascalCase.
bool add_script_event(ScriptEventDesc desc);

// One delivery. args are positional (as listed in the event's desc).
struct ScriptEvent {
  std::string name;
  EntityId target = kNoEntity;  // Entity scope: whose scripts get it
  nlohmann::json args = nlohmann::json::array();
};

// Splits "file:line: message" (Luau's and our JS formatter's shape).
bool split_file_line(const std::string& raw, std::string& file, int& line, std::string& message);

}  // namespace d3
