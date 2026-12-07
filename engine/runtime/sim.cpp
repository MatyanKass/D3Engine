// Physics + scripts over a session's scene. See sim.h.
#include "runtime/sim.h"

#include <chrono>
#include <utility>

#include "core/log.h"
#include "physics2d/backends.h"
#include "physics2d/builtin_backends.h"
#include "scene/project.h"
#include "scene/scene.h"

namespace d3 {

Sim::Sim() = default;

Sim::~Sim() {
  vm_.reset();  // scripts may reference the physics through the context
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

  vm_ = std::make_unique<LuauVM>();
  vm_->bind(&ctx, ctx.project->dir);
  vm_->seed_random(ctx.project->seed);  // math.random replays with the world
  std::string policy_warning;
  vm_->set_allowed_effects(load_script_effects(ctx.project->dir, policy_warning));
  if (!policy_warning.empty()) Log::warn("sim: {}", policy_warning);
  std::vector<std::pair<EntityId, std::pair<std::string, std::string>>> scripts;
  for (const auto& [id, e] : ctx.scene->entities())
    if (e.script && !e.script->file.empty()) scripts.push_back({id, {e.name, e.script->file}});
  for (const auto& [id, nf] : scripts) vm_->load_script(id, nf.first, nf.second);
  Log::info("sim: '{}' {} entities, {} bodies ({}), {} scripts", ctx.project->name, ctx.scene->size(),
            physics_->body_count(), physics_->backend_name(), vm_->script_count());
  return true;
}

void Sim::detach() {
  if (ctx_ && ctx_->physics == physics_.get()) ctx_->physics = nullptr;
  ctx_ = nullptr;
}

std::vector<Contact2> Sim::step(double dt) {
  if (!physics_ || !ctx_) return {};
  using clk = std::chrono::steady_clock;
  const auto t0 = clk::now();
  physics_->step(dt);
  physics_->write_back(*ctx_->scene);
  std::vector<Contact2> contacts = physics_->take_contacts();
  const auto t1 = clk::now();
  for (const Contact2& c : contacts) vm_->touched(c.a, c.b, c.sensor);
  vm_->heartbeat(dt);
  const auto t2 = clk::now();
  timing_.physics_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  timing_.script_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
  ++steps_;
  return contacts;
}

}  // namespace d3
