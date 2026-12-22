// Kinex (D3 Engine) — the command registry: every engine action is a command
// described once (name, doc, params/result schema, effects, undo). MCP tools,
// the Luau API, editor buttons and help are generated from it (spec 4.1).
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/ids.h"

namespace d3 {

class Registry;
class Journal;
class Scene;
struct Project;
class IPhysics2D;
class IPhysics3D;
class ICellSim;
class InputSystem;  // engine/input
class IAudio;
namespace mcp {
class IMcpRuntime;
}

// Who issued a command. File = an external edit of a project file turned into commands.
enum class Author { Human, Agent, Script, File };
const char* author_name(Author a);  // "human" | "agent" | "script" | "file"
bool parse_author(std::string_view s, Author& out);

struct Result {
  bool ok = false;
  nlohmann::json value;    // result payload when ok
  std::string error_code;  // stable machine code, e.g. "UnknownCommand", "InvalidParams", "NotFound"
  std::string error_text;  // human/agent readable explanation

  static Result success(nlohmann::json value = nlohmann::json::object());
  static Result failure(std::string code, std::string text);
};

// Everything a command can reach. One Context per session (editor, MCP, script VM).
struct Context {
  Registry* registry = nullptr;
  Journal* journal = nullptr;
  Scene* scene = nullptr;
  Project* project = nullptr;
  // Runtime subsystems; null in sessions without a running world (physics.* fail with NoPhysics).
  IPhysics2D* physics = nullptr;
  // The running 3D world (Transform3D, RigidBody3D, Collider3D); physics3d.* fail with NoPhysics without it.
  IPhysics3D* physics3d = nullptr;
  // The running cell world (CellWorld2D, D3 Physics); null without one (cells.* fail with NoCellWorld).
  ICellSim* cells = nullptr;
  // Sound engine of the running world (audio/audio_api.h); audio.* fail with NoAudio without it.
  IAudio* audio = nullptr;
  // The running game behind this session (playtest, predict, screenshots); null when the
  // session has none. playtest.* / render.* commands answer NotAvailable then.
  mcp::IMcpRuntime* runtime = nullptr;
  // Input of the running world (keys, mouse, touch, gamepad, actions); null without one.
  InputSystem* input = nullptr;
  // Bumped whenever the whole scene object is replaced (project.open/create), so
  // runtimes holding per-scene state (scripts, simulation) know to rebuild.
  std::uint64_t scene_epoch = 0;
  // File commands may only touch paths inside this folder. Empty = no file
  // access at all: commands with fs.* effects fail with NoProjectRoot.
  std::filesystem::path fs_root;
  // Folder with one sub-folder per project template (templates/2d-empty); project.create
  // copies it. Empty = the built-in minimal scene (one camera). See default_templates_root().
  std::filesystem::path templates_root;
  std::string session = "local";
  // Loads a project image as RGBA8 by its project-relative name (set by runtimes that
  // have an image decoder). Empty: commands that paint sprites use their plain tint.
  std::function<bool(const std::string& image, int& w, int& h, std::vector<std::uint8_t>& rgba)> image_loader;

  // Set by Registry::call / Journal for the duration of one call.
  Author author = Author::Human;
  // run(): store whatever undo() needs here; the journal keeps it.
  nlohmann::json undo_data;
  // Non-null while run() is replaying a redo: the undo_data of the original run
  // (e.g. to recreate an entity with the same id).
  const nlohmann::json* redo_data = nullptr;
  // run()/undo(): entities affected (feeds Journal::why).
  std::vector<EntityId> touched;
  void touch(EntityId id);
};

// After a successful command/undo/redo: bring live subsystems (physics) in line
// with the scene for the given entities. No-op without a running world.
void sync_runtime(Context& ctx, const std::vector<EntityId>& touched);

// run handler receives the validated params. undo handler receives the
// undo_data that run() stored in Context::undo_data.
using Handler = std::function<Result(Context&, const nlohmann::json& params)>;

struct CommandDesc {
  std::string name, group, doc;  // name "group.action", e.g. "scene.create_entity"
  nlohmann::json params_schema, result_schema;
  std::vector<std::string> effects;  // "scene.write", "fs.write", "fs.read", ... ; empty = read-only
  bool undoable = false;
  Handler run;
  Handler undo;
};

class Registry {
 public:
  // False (and logged) on empty/duplicate name, missing run, or undoable without undo.
  bool add(CommandDesc desc);
  const CommandDesc* find(std::string_view name) const;

  // Validates params against the schema, runs, journals (commands with effects,
  // except the "journal" group), never throws. null params are treated as {}.
  Result call(Context& ctx, std::string_view name, const nlohmann::json& params, Author author);

  // Sorted by name.
  std::vector<const CommandDesc*> list() const;
  // {"engine":"Kinex","version":..., "commands":[{name, group, doc, params, result, effects, undoable}...]}
  // Sorted, deterministic: the checked-in manifest.json diff shows API changes.
  nlohmann::json manifest() const;

  // Up to 3 command names close to `name` (for "did you mean").
  std::vector<std::string> suggest(std::string_view name) const;

 private:
  std::map<std::string, CommandDesc, std::less<>> commands_;
};

inline constexpr const char* kKinexVersion = "0.0.1";

}  // namespace d3
