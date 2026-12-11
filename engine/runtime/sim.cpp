// Physics + scripts over a session's scene. See sim.h.
#include "runtime/sim.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <fstream>
#include <sstream>
#include <utility>

#include "core/hash.h"
#include "core/log.h"
#include "core/paths.h"
#include "physics2d/backends.h"
#include "physics2d/builtin_backends.h"
#include "scene/project.h"
#include "scene/scene.h"
#include "scene/serialize_json.h"
#include "ui/ui.h"

namespace d3 {

Sim::Sim() = default;

namespace {
// The project's default action bindings: <project>/input.json {"actions": {"jump": ["key:Space"]}}.
void load_input_bindings_file(Context& ctx, InputSystem& input) {
  if (!ctx.project || ctx.project->dir.empty()) return;
  std::filesystem::path file;
  std::string err;
  std::error_code ec;
  if (!resolve_inside(ctx.project->dir, "input.json", file, err) || !std::filesystem::exists(file, ec)) return;
  nlohmann::json j;
  if (!read_json_file(file, j, err) || !input.load_bindings_json(j, err))
    Log::warn("sim: input.json ignored: {}", err);
}
}  // namespace

void Sim::load_input_bindings(Context& ctx) { load_input_bindings_file(ctx, *input_); }

Sim::~Sim() {
  vm_.reset();  // scripts may reference the physics through the context
  cells_.reset();  // its coupling refers to the physics world
  physics_.reset();
}

bool Sim::attach(Context& ctx, std::string& error) {
  if (!ctx.scene || !ctx.project) {
    error = "this session has no scene/project";
    return false;
  }
  register_builtin_physics_backends();
  auto physics = make_physics(ctx.project->physics_backend, error);
  if (!physics) return false;
  if (!physics->build(*ctx.scene, error)) return false;
  physics_ = std::move(physics);
  ctx_ = &ctx;
  ctx.physics = physics_.get();
  cells_.reset();
  cells_error_.clear();
  sync_cells();  // before the scripts: their top level may paint cells
  ctx.input = input_.get();
  load_input_bindings(ctx);

  vm_ = std::make_unique<ScriptHost>();
  if (script_budget_ms_ >= 0.0) vm_->set_time_budget_ms(script_budget_ms_);
  vm_->bind(&ctx, ctx.project->dir);
  vm_->seed_random(ctx.project->seed);  // math.random replays with the world
  std::string policy_warning;
  vm_->set_allowed_effects(load_script_effects(ctx.project->dir, policy_warning));
  if (!policy_warning.empty()) Log::warn("sim: {}", policy_warning);
  loaded_.clear();
  sync_scripts();
  Log::info("sim: '{}' {} entities, {} bodies ({}), {} scripts", ctx.project->name, ctx.scene->size(),
            physics_->body_count(), physics_->backend_name(), vm_->script_count());
  return true;
}

void Sim::set_script_budget_ms(double ms) {
  script_budget_ms_ = ms;
  if (vm_ && ms >= 0.0) vm_->set_time_budget_ms(ms);
}

namespace {

// Content hash of a project file; false when it cannot be read.
bool file_hash(const std::filesystem::path& root, const std::string& file, std::uint64_t& hash) {
  std::filesystem::path full;
  std::string err;
  if (root.empty() || !resolve_inside(root, file, full, err)) return false;
  std::ifstream f(full, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  hash = hash64(ss.str());
  return true;
}

}  // namespace

Sim::ScriptSync Sim::sync_scripts() {
  ScriptSync out;
  if (!ctx_ || !vm_ || !ctx_->scene || !ctx_->project) return out;
  const std::filesystem::path& root = ctx_->project->dir;

  struct Wanted {
    std::string name;
    LoadedScript script;
  };
  std::map<EntityId, Wanted> wanted;  // a copy: loading a script may edit the scene
  for (const auto& [id, e] : ctx_->scene->entities()) {
    if (!e.script || e.script->file.empty()) continue;
    Wanted w;
    w.name = e.name;
    w.script.file = e.script->file;
    w.script.readable = file_hash(root, e.script->file, w.script.hash);
    wanted[id] = std::move(w);
  }

  // A changed module: every script may hold the old copy, so all of them start over.
  const bool modules = vm_->modules_changed();
  if (modules) vm_->clear_modules();

  std::map<EntityId, bool> reload;  // entity -> it had a script before
  for (auto it = loaded_.begin(); it != loaded_.end();) {
    const auto w = wanted.find(it->first);
    const bool gone = w == wanted.end();
    const bool same = !gone && !modules && w->second.script.file == it->second.file &&
                      w->second.script.readable == it->second.readable && w->second.script.hash == it->second.hash;
    if (same) {
      ++it;
      continue;
    }
    vm_->unload_script(it->first);
    if (gone) ++out.unloaded;
    else reload[it->first] = true;
    it = loaded_.erase(it);
  }
  for (const auto& [id, w] : wanted) {
    if (loaded_.count(id)) continue;
    vm_->load_script(id, w.name, w.script.file);
    loaded_[id] = w.script;
    if (reload.count(id)) ++out.reloaded;
    else ++out.loaded;
  }
  return out;
}

void Sim::sync_cells() {
  if (!ctx_ || !ctx_->scene || !physics_) return;
  const Entity* found = nullptr;
  for (const auto& [id, e] : ctx_->scene->entities())
    if (e.cells) {
      found = &e;
      break;
    }
  const auto drop = [&] {
    if (!cells_) return;
    const bool coupled = cells_->settings().couple_bodies;
    if (ctx_->cells == cells_.get()) ctx_->cells = nullptr;
    cells_.reset();
    std::string err;  // the old cell terrain lives in the physics world: start that world over
    if (coupled && !cold_restart(err)) Log::warn("sim: {}", err);
  };
  if (!found) {
    drop();
    return;
  }
  const CellWorld2D& c = *found->cells;
  const vec2 origin = ctx_->scene->world_transform(found->id).pos;
  if (cells_ && (cells_->entity() != found->id || cell_world_needs_rebuild(cells_->settings(), c))) drop();
  if (!cells_) {
    std::string err;
    const double hz = ctx_->project && ctx_->project->physics_hz > 0 ? ctx_->project->physics_hz : 60.0;
    cells_ = make_cell_sim(found->id, c, origin, 1.0 / hz, err);
    if (!cells_) {
      if (err != cells_error_) Log::warn("sim: entity {} '{}': {}", found->id, found->name, err);
      cells_error_ = err;
      return;
    }
    cells_error_.clear();
    Log::info("sim: cell world {}x{} cells of {} m on entity {}", c.width, c.height, c.cell_size, found->id);
  } else if (!(cells_->settings() == c)) {
    const bool uncouple = cells_->settings().couple_bodies && !c.couple_bodies;
    cells_->apply_settings(c);
    std::string err;
    if (uncouple && !cold_restart(err)) Log::warn("sim: {}", err);  // removes the cell terrain
  }
  if (cells_->origin().x != origin.x || cells_->origin().y != origin.y) {
    cells_->set_origin(origin);
    std::string err;  // the terrain sits at the old place in the physics world
    if (cells_->settings().couple_bodies && !cold_restart(err)) Log::warn("sim: {}", err);
  }
  ctx_->cells = cells_.get();
}

void Sim::detach() {
  if (ctx_ && ctx_->cells == cells_.get()) ctx_->cells = nullptr;
  if (ctx_ && ctx_->physics == physics_.get()) ctx_->physics = nullptr;
  if (ctx_ && ctx_->input == input_.get()) ctx_->input = nullptr;
  ctx_ = nullptr;
}

bool Sim::cold_restart(std::string& error) {
  if (!physics_ || !ctx_) return true;
  struct Motion {
    vec2 v{};
    float w = 0.0f;
  };
  std::map<EntityId, Motion> motion;
  for (const auto& [id, e] : ctx_->scene->entities()) {
    Motion m;
    if (physics_->motion(id, m.v, m.w)) motion[id] = m;
  }
  suppress_.clear();
  for (const Contact2& c : physics_->touching()) suppress_.insert(std::minmax(c.a, c.b));
  if (!physics_->build(*ctx_->scene, error)) return false;
  for (const auto& [id, m] : motion) physics_->set_motion(id, m.v, m.w);
  physics_->take_contacts();
  return true;
}

std::vector<Contact2> Sim::step(double dt) {
  if (!physics_ || !ctx_) return {};
  using clk = std::chrono::steady_clock;
  const auto t0 = clk::now();
  // Input first: scripts react to this step's keys/clicks before the world moves.
  input_events_.clear();
  input_->begin_step(steps_ + 1, &input_events_);
  update_ui(*ctx_->scene, *input_, ui_capture_, input_events_);  // buttons: hover, press, UiClick
  for (const ScriptInputEvent& e : input_events_) vm_->emit(ScriptEvent{e.name, kNoEntity, e.args});
  const auto t0b = clk::now();
  sync_cells();
  if (cells_) cells_->step(physics_.get());  // cell ticks, then their forces on the bodies
  const auto tc = clk::now();
  physics_->step(dt);
  physics_->write_back(*ctx_->scene);
  std::vector<Contact2> contacts = physics_->take_contacts();
  if (!suppress_.empty()) {
    std::erase_if(contacts, [&](const Contact2& c) { return suppress_.count(std::minmax(c.a, c.b)) > 0; });
    suppress_.clear();
  }
  const auto t1 = clk::now();
  for (const Contact2& c : contacts) vm_->touched(c.a, c.b, c.sensor);
  vm_->heartbeat(dt);
  const auto t2 = clk::now();
  timing_.physics_ms = std::chrono::duration<double, std::milli>(t1 - t0b).count();
  timing_.cells_ms = std::chrono::duration<double, std::milli>(tc - t0b).count();
  timing_.script_ms = std::chrono::duration<double, std::milli>((t2 - t1) + (t0b - t0)).count();
  ++steps_;
  return contacts;
}

}  // namespace d3
