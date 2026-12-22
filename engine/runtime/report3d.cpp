#include "runtime/report3d.h"

#include <cmath>
#include <cstdio>

#include "core/log.h"
#include "physics3d/backends.h"
#include "physics3d/builtin_backends.h"
#include "scene/scene.h"

namespace d3 {

using nlohmann::json;

namespace {

constexpr float kResting = 0.05f;  // m/s, as in 2D

float length(vec3 v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
json v3(vec3 v) {
  const auto r = [](float x) { return std::round(double(x) * 1000.0) / 1000.0; };
  return json::array({r(v.x), r(v.y), r(v.z)});
}
std::string words(vec3 v) {
  char buf[96];
  std::snprintf(buf, sizeof buf, "(%.2f, %.2f, %.2f)", double(v.x), double(v.y), double(v.z));
  return buf;
}

// Static bodies have no part in a report.
bool moves(const IPhysics3D& world, const Entity& e, BodyState3& state) {
  vec3 v{}, w{};
  if ((e.body3 && e.body3->type == BodyType::Static) || (!e.body3 && e.collider3)) return false;
  return world.motion(e.id, v, w) && world.body_state(e.id, state);
}

}  // namespace

Report3 report_moving3(const IPhysics3D& world, const Scene& scene, std::size_t limit) {
  Report3 out;
  std::size_t total = 0, moving = 0;
  std::string lines;
  for (const auto& [id, e] : scene.entities()) {
    BodyState3 s;
    if (!moves(world, e, s)) continue;
    ++total;
    const bool resting = length(s.velocity) < kResting;
    if (!resting) ++moving;
    if (out.bodies.size() >= limit) continue;
    out.bodies.push_back(json{{"id", id}, {"name", e.name}, {"pos", v3(s.pos)}, {"vel", v3(s.velocity)}, {"resting", resting}});
    lines += "  " + std::to_string(id) + " '" + e.name + "' at " + words(s.pos) + " m, v " + words(s.velocity) + " m/s" +
             (resting ? " (resting)" : "") + "\n";
  }
  if (total)
    out.text = "3D bodies: " + std::to_string(total) + " movable, " + std::to_string(moving) + " still moving" +
               (total > out.bodies.size() ? ", the first " + std::to_string(out.bodies.size()) + " shown" : "") + ".\n" + lines;
  return out;
}

Prediction3::Prediction3(const IPhysics3D* running, const Scene& scene, const std::string& name) {
  bool any = false;
  for (const auto& [id, e] : scene.entities()) any = any || e.body3 || e.collider3;
  if (running) {
    any = any || running->body_count() > 0;
    BodyState3 s;
    for (const auto& [id, e] : scene.entities()) any = any || moves(*running, e, s);
    if (any) world_ = running->clone();
  } else if (any) {
    register_builtin_physics3d_backends();
    if (physics3d_backends().empty()) return;
    std::string err;
    world_ = make_physics3d(name, err);
    if (world_ && !world_->build(scene, err)) world_.reset();
    if (!world_) Log::warn("predict: no 3D prediction: {}", err);
  }
  if (!world_) return;
  world_->take_contacts();
  for (const auto& [id, e] : scene.entities()) {
    BodyState3 s;
    if (moves(*world_, e, s)) path_[id] = {s.pos};
  }
}

std::vector<Contact3> Prediction3::step(double dt) {
  if (!world_) return {};
  world_->step(dt);
  return world_->take_contacts();
}

void Prediction3::mark() {
  for (auto& [id, p] : path_) {
    BodyState3 s;
    if (world_->body_state(id, s)) p.push_back(s.pos);
  }
}

Report3 Prediction3::result(const Scene& scene, std::size_t limit) const {
  Report3 out;
  if (!world_) return out;
  for (const auto& [id, p] : path_) {
    const Entity* e = scene.find(id);
    BodyState3 s;
    if (!e || !world_->body_state(id, s) || out.bodies.size() >= limit) continue;
    const vec3 from = p.front();
    const double moved = double(length({s.pos.x - from.x, s.pos.y - from.y, s.pos.z - from.z}));
    const bool rest = length(s.velocity) < kResting;
    json path = json::array();
    for (vec3 q : p) path.push_back(v3(q));
    out.bodies.push_back(json{{"id", id}, {"name", e->name}, {"start", v3(from)}, {"end", v3(s.pos)},
                              {"moved_m", std::round(moved * 1000.0) / 1000.0}, {"end_velocity", v3(s.velocity)},
                              {"at_rest", rest}, {"path", std::move(path)}});
    char far[32];
    std::snprintf(far, sizeof far, "%.2f m", moved);
    out.text += "  " + std::to_string(id) + " '" + e->name + "' (3D): " + words(from) + " -> " + words(s.pos) + " m, moved " +
                far + (rest ? ", at rest" : ", still moving") + "\n";
  }
  return out;
}

}  // namespace d3
