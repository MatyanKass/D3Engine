// Physics + scripts over a session's scene. See sim.h.
#include "runtime/sim.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <fstream>
#include <sstream>
#include <utility>

#include "audio/engine.h"
#include "core/hash.h"
#include "core/log.h"
#include "core/paths.h"
#include "physics2d/backends.h"
#include "physics2d/builtin_backends.h"
#include "physics3d/backends.h"
#include "physics3d/builtin_backends.h"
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
  if (physics_) physics_->set_contact_sound_sink(nullptr);
  audio_.reset();
  physics_.reset();
  physics3_.reset();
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
  register_builtin_physics3d_backends();
  std::unique_ptr<IPhysics3D> physics3;
  if (!physics3d_backends().empty() || !ctx.project->physics3d_backend.empty()) {
    physics3 = make_physics3d(ctx.project->physics3d_backend, error);
    if (!physics3 || !physics3->build(*ctx.scene, error)) return false;
  } else {
    for (const auto& [id, e] : ctx.scene->entities())
      if (e.body3 || e.collider3) {
        Log::warn("sim: the scene has 3D bodies, but this build has no 3D physics (KINEX_WITH_D3PHYSICS): they stand still");
        break;
      }
  }
  physics_ = std::move(physics);
  physics3_ = std::move(physics3);
  ctx_ = &ctx;
  ctx.physics = physics_.get();
  ctx.physics3d = physics3_.get();
  cells_.reset();
  cells_error_.clear();
  sync_cells();  // before the scripts: their top level may paint cells
  ctx.input = input_.get();
  load_input_bindings(ctx);
  audio_ = std::make_unique<audio::AudioEngine>(64);
  audio_->set_root(ctx.project->dir);
  ctx.audio = audio_.get();
  physics_->set_contact_sound_sink(audio_.get());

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
    if (ctx_->cells == cells_.get()) ctx_->cells = nullptr;
    cells_->detach_bodies(physics_.get());  // its terrain leaves the body world; nothing else changes
    cells_.reset();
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
    if (cells_->settings().couple_bodies && !c.couple_bodies) cells_->detach_bodies(physics_.get());
    cells_->apply_settings(c);
  }
  // Moved: the terrain follows at the next update (D3 Physics CellBodies::setOrigin).
  if (cells_->origin().x != origin.x || cells_->origin().y != origin.y) cells_->set_origin(origin);
  if (ctx_->project) cells_->set_performance(ctx_->project->cells_threads, ctx_->project->cells_optimization);
  ctx_->cells = cells_.get();
}

void Sim::detach() {
  if (ctx_ && ctx_->cells == cells_.get()) ctx_->cells = nullptr;
  if (ctx_ && ctx_->physics == physics_.get()) ctx_->physics = nullptr;
  if (ctx_ && ctx_->physics3d == physics3_.get()) ctx_->physics3d = nullptr;
  if (ctx_ && ctx_->input == input_.get()) ctx_->input = nullptr;
  if (ctx_ && audio_ && ctx_->audio == audio_.get()) ctx_->audio = nullptr;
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

namespace {

// The entity carrying the RigidBody2D of a collider (itself or the nearest ancestor).
const Entity* body_owner(const Scene& scene, EntityId id) {
  for (std::size_t guard = 0; guard < kMaxHierarchyDepth && id != kNoEntity; ++guard) {
    const Entity* e = scene.find(id);
    if (!e) return nullptr;
    if (e->body) return e;
    id = e->parent;
  }
  return nullptr;
}

float collider_size(const Scene& scene, EntityId id) {
  const Entity* e = scene.find(id);
  if (!e || !e->collider) return 0.5f;
  const Transform2D w = scene.world_transform(id);
  const float s = std::max(std::fabs(w.scale.x), std::fabs(w.scale.y));
  const float size = e->collider->shape == ColliderShape::Circle ? 2 * e->collider->radius
                                                                  : 2 * std::max(e->collider->half.x, e->collider->half.y);
  return std::max(0.01f, size * s);
}

}  // namespace

// Backends without sound events (Box2D): impacts from begin contacts, with the approach
// speed from the velocities before the step and the effective mass of the pair.
void Sim::approximate_contact_sounds(const std::vector<Contact2>& contacts,
                                     const std::map<EntityId, vec2>& before) {
  const Scene& scene = *ctx_->scene;
  for (const Contact2& c : contacts) {
    if (c.sensor) continue;
    const Entity* oa = body_owner(scene, c.a);
    const Entity* ob = body_owner(scene, c.b);
    auto mass = [](const Entity* e) {
      return e && e->body->type == BodyType::Dynamic ? (e->body->mass > 0 ? e->body->mass : 1.0f) : 0.0f;
    };
    auto vel = [&](const Entity* e) {
      if (!e) return vec2{};
      auto it = before.find(e->id);
      return it == before.end() ? vec2{} : it->second;
    };
    const float ma = mass(oa), mb = mass(ob);
    if (ma <= 0 && mb <= 0) continue;
    const float m_eff = ma > 0 && mb > 0 ? ma * mb / (ma + mb) : std::max(ma, mb);
    const vec2 va = vel(oa), vb = vel(ob);
    const float dvx = va.x - vb.x, dvy = va.y - vb.y;
    const float speed = std::sqrt(dvx * dvx + dvy * dvy);
    ContactSound s;
    s.kind = ContactSound::Impact;
    s.a = c.a;
    s.b = c.b;
    s.speed = speed;
    s.impulse = m_eff * speed;
    const vec2 pa = scene.world_transform(c.a).pos, pb = scene.world_transform(c.b).pos;
    s.pos = ma > 0 && mb <= 0 ? pa : mb > 0 && ma <= 0 ? pb : vec2{(pa.x + pb.x) * 0.5f, (pa.y + pb.y) * 0.5f};
    s.size_a = collider_size(scene, c.a);
    s.size_b = collider_size(scene, c.b);
    audio_->on_contact_sound(s);
  }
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
  const bool approximate = audio_ && audio_->wants_contact_sounds() && !physics_->emits_contact_sounds();
  std::map<EntityId, vec2> before;
  if (approximate)
    for (const auto& [id, e] : ctx_->scene->entities()) {
      vec2 v{};
      float w = 0;
      if (e.body && e.body->type == BodyType::Dynamic && physics_->motion(id, v, w)) before[id] = v;
    }
  physics_->step(dt);
  physics_->write_back(*ctx_->scene);
  std::vector<Contact2> contacts = physics_->take_contacts();
  if (!suppress_.empty()) {
    std::erase_if(contacts, [&](const Contact2& c) { return suppress_.count(std::minmax(c.a, c.b)) > 0; });
    suppress_.clear();
  }
  if (approximate) approximate_contact_sounds(contacts, before);
  const auto t3 = clk::now();
  if (physics3_) {
    physics3_->step(dt);
    physics3_->write_back(*ctx_->scene);
    for (const Contact3& c : physics3_->take_contacts()) contacts.push_back(c);
  }
  const auto t1 = clk::now();
  if (cells_) {  // cell changes inside the focus rectangle (cells.set_focus), before Touched
    cell_events_.clear();
    cells_->take_events(cell_events_);
    for (const CellStateEvent& e : cell_events_)
      vm_->emit(ScriptEvent{"CellChanged", kNoEntity, nlohmann::json::array({e.x, e.y, e.from, e.to})});
  }
  for (const Contact2& c : contacts) vm_->touched(c.a, c.b, c.sensor);
  vm_->heartbeat(dt);
  const auto t2 = clk::now();
  timing_.physics_ms = std::chrono::duration<double, std::milli>(t1 - t0b).count();
  timing_.physics3d_ms = std::chrono::duration<double, std::milli>(t1 - t3).count();
  timing_.cells_ms = std::chrono::duration<double, std::milli>(tc - t0b).count();
  timing_.script_ms = std::chrono::duration<double, std::milli>((t2 - t1) + (t0b - t0)).count();
  if (audio_) {  // after the scripts: sounds they started get this step's positions
    audio_->update(*ctx_->scene);
    if (!audio_->device_open()) audio_->advance(dt);
    for (const SoundEnded& e : audio_->take_ended())
      vm_->emit(ScriptEvent{"SoundEnded", kNoEntity, nlohmann::json::array({e.voice, e.entity, e.reason})});
  }
  ++steps_;
  return contacts;
}

}  // namespace d3
