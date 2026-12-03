#include <doctest/doctest.h>

#include <cstdio>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "physics2d/physics_box2d.h"
#include "scene/scene.h"

using nlohmann::json;
using namespace d3;

namespace {

// Floor + a pile of boxes and balls (fixed layout, no randomness).
Scene pile_scene() {
  Scene s;
  const EntityId floor = s.create("Floor");
  s.find(floor)->transform = Transform2D{{0.0f, -0.5f}, 0.0f, {1, 1}, 0};
  Collider2D fc;
  fc.half = {20.0f, 0.5f};
  s.find(floor)->collider = fc;
  for (int i = 0; i < 24; ++i) {
    const EntityId id = s.create("Body " + std::to_string(i));
    Entity& e = *s.find(id);
    e.transform = Transform2D{{-3.0f + 0.27f * float(i % 8), 1.0f + 1.1f * float(i / 8) + 0.05f * float(i % 3)},
                              0.1f * float(i % 5), {1, 1}, 0};
    RigidBody2D rb;
    rb.mass = 1.0f + 0.25f * float(i % 4);
    e.body = rb;
    Collider2D c;
    if (i % 3 == 0) {
      c.shape = ColliderShape::Circle;
      c.radius = 0.4f;
      c.restitution = 0.3f;
    } else {
      c.half = {0.45f, 0.35f};
    }
    e.collider = c;
  }
  return s;
}

std::uint64_t run_steps(int steps) {
  Scene s = pile_scene();
  auto p = make_physics_box2d();
  std::string err;
  REQUIRE(p->build(s, err));
  for (int i = 0; i < steps; ++i) p->step(1.0 / 60.0);
  return p->state_hash();
}

struct Session {
  Registry reg;
  Journal journal{reg};
  Scene scene = pile_scene();
  std::unique_ptr<IPhysics2D> physics = make_physics_box2d();
  Context ctx;
  Session() {
    register_builtin_commands(reg);
    std::string err;
    REQUIRE(physics->build(scene, err));
    ctx.registry = &reg;
    ctx.journal = &journal;
    ctx.scene = &scene;
    ctx.physics = physics.get();
    journal.bind(ctx);
  }
};

}  // namespace

TEST_CASE("physics_determinism_hash") {
  // Recorded on Windows x64 / MSVC (Box2D v3.1.1, 1000 steps of 1/60 s).
  // The same value is expected on every platform (spec 4.11): if this fails
  // after a dependency or compiler change, the simulation is no longer bit-exact.
  constexpr std::uint64_t kExpected = 0xaa15af20ea10bb34ull;
  const std::uint64_t a = run_steps(1000);
  const std::uint64_t b = run_steps(1000);
  CHECK(a == b);
  std::fprintf(stderr, "physics_determinism_hash = 0x%016llx\n", static_cast<unsigned long long>(a));
  CHECK(a == kExpected);
}

TEST_CASE("physics_bodies_fall_and_rest_on_floor") {
  Scene s = pile_scene();
  auto p = make_physics_box2d();
  std::string err;
  REQUIRE(p->build(s, err));
  CHECK(p->body_count() == 25);
  for (int i = 0; i < 600; ++i) p->step(1.0 / 60.0);
  p->write_back(s);
  for (const auto& [id, e] : s.entities()) {
    if (!e.body) continue;
    CHECK(e.transform->pos.y > -0.1f);  // nothing fell through the floor
    CHECK(e.transform->pos.y < 6.0f);   // everything came down
  }
  CHECK(!p->take_contacts().empty());
}

TEST_CASE("physics_commands_gravity_undo_impulse_raycast") {
  Session s;
  Result r = s.reg.call(s.ctx, "physics.set_gravity", json{{"gravity", {0, -3}}}, Author::Agent);
  REQUIRE(r.ok);
  CHECK(s.physics->gravity().y == doctest::Approx(-3.0f));
  REQUIRE(s.journal.undo().ok);
  CHECK(s.physics->gravity().y == doctest::Approx(-9.8f));

  // Impulse on a dynamic body changes its velocity; a static one is rejected.
  r = s.reg.call(s.ctx, "physics.apply_impulse", json{{"id", 2}, {"impulse", {0, 10}}}, Author::Agent);
  REQUIRE(r.ok);
  CHECK(r.value["velocity"][1].get<double>() > 1.0);
  r = s.reg.call(s.ctx, "physics.apply_impulse", json{{"id", 1}, {"impulse", {0, 10}}}, Author::Agent);
  CHECK(r.error_code == "NotFound");

  // Ray straight down onto the floor.
  r = s.reg.call(s.ctx, "physics.raycast", json{{"from", {15, 5}}, {"to", {15, -5}}}, Author::Agent);
  REQUIRE(r.ok);
  CHECK(r.value["hit"] == true);
  CHECK(r.value["id"] == 1);
  CHECK(r.value["point"][1].get<double>() == doctest::Approx(0.0).epsilon(1e-3));
  r = s.reg.call(s.ctx, "physics.raycast", json{{"from", {15, 5}}, {"to", {15, 4}}}, Author::Agent);
  CHECK(r.value["hit"] == false);

  // Bad input is an error, not a crash.
  r = s.reg.call(s.ctx, "physics.set_gravity", json{{"gravity", {0, 1e9}}}, Author::Agent);
  CHECK(r.error_code == "InvalidParams");
}

TEST_CASE("physics_commands_without_world_fail_cleanly") {
  Registry reg;
  register_builtin_commands(reg);
  Context ctx;
  ctx.registry = &reg;
  const Result r = reg.call(ctx, "physics.get_gravity", json::object(), Author::Agent);
  CHECK(!r.ok);
  CHECK(r.error_code == "NoPhysics");
}

TEST_CASE("physics_syncs_scene_edits_while_running") {
  Session s;
  for (int i = 0; i < 30; ++i) {
    s.physics->step(1.0 / 60.0);
    s.physics->write_back(s.scene);
  }
  const std::size_t bodies = s.physics->body_count();
  vec2 pos{}, vel{};
  float rot = 0.0f;

  // set: teleport a dynamic body; the live body follows.
  Result r = s.reg.call(s.ctx, "scene.set", json{{"id", 2}, {"components", {{"Transform2D", {{"pos", {10, 7}}}}}}},
                        Author::Agent);
  REQUIRE_MESSAGE(r.ok, r.error_text);
  REQUIRE(s.physics->body_state(2, pos, rot, vel));
  CHECK(pos.x == doctest::Approx(10.0f));
  CHECK(pos.y == doctest::Approx(7.0f));

  // A change that does not touch physics keeps the live velocity.
  REQUIRE(s.physics->apply_impulse(3, {0.0f, 5.0f}, nullptr));
  vec2 v_before{};
  REQUIRE(s.physics->body_state(3, pos, rot, v_before));
  REQUIRE(s.reg.call(s.ctx, "scene.set", json{{"id", 3}, {"name", "Renamed"}}, Author::Agent).ok);
  REQUIRE(s.physics->body_state(3, pos, rot, vel));
  CHECK(vel.y == doctest::Approx(v_before.y));

  // Changing the collider rebuilds that body (bigger circle, moved clear of the pile) and keeps velocity.
  REQUIRE(s.reg.call(s.ctx, "scene.set",
                     json{{"id", 3},
                          {"components",
                           {{"Collider2D", {{"shape", "circle"}, {"radius", 1.5}}}, {"Transform2D", {{"pos", {-15, 10}}}}}}},
                     Author::Agent)
              .ok);
  REQUIRE(s.physics->body_state(3, pos, rot, vel));
  CHECK(vel.y == doctest::Approx(v_before.y));
  const RayHit2 hit = s.physics->raycast({pos.x + 3.0f, pos.y}, {pos.x - 3.0f, pos.y});
  CHECK(hit.entity == 3);
  CHECK(hit.point.x == doctest::Approx(pos.x + 1.5f).epsilon(1e-3));

  // create: a new body exists at once and falls.
  r = s.reg.call(s.ctx, "scene.create_entity",
                 json{{"name", "New"},
                      {"components",
                       {{"Transform2D", {{"pos", {12, 20}}}},
                        {"RigidBody2D", json::object()},
                        {"Collider2D", {{"shape", "box"}, {"half", {0.5, 0.5}}}}}}},
                 Author::Agent);
  REQUIRE_MESSAGE(r.ok, r.error_text);
  const EntityId nid = r.value.at("id").get<EntityId>();
  CHECK(s.physics->body_count() == bodies + 1);
  for (int i = 0; i < 20; ++i) s.physics->step(1.0 / 60.0);
  REQUIRE(s.physics->body_state(nid, pos, rot, vel));
  CHECK(pos.y < 20.0f);

  // delete: the body is gone; undo brings it back.
  REQUIRE(s.reg.call(s.ctx, "scene.delete_entity", json{{"id", nid}}, Author::Agent).ok);
  CHECK(s.physics->body_count() == bodies);
  CHECK_FALSE(s.physics->body_state(nid, pos, rot, vel));
  REQUIRE(s.journal.undo().ok);
  CHECK(s.physics->body_count() == bodies + 1);
  CHECK(s.physics->body_state(nid, pos, rot, vel));

  // Removing the RigidBody2D of a body leaves a static collider; removing the collider too drops it.
  REQUIRE(s.reg.call(s.ctx, "scene.set", json{{"id", nid}, {"components", {{"RigidBody2D", nullptr}}}}, Author::Agent)
              .ok);
  REQUIRE(s.physics->body_state(nid, pos, rot, vel));
  const vec2 rest = pos;
  for (int i = 0; i < 10; ++i) s.physics->step(1.0 / 60.0);
  REQUIRE(s.physics->body_state(nid, pos, rot, vel));
  CHECK(pos.y == doctest::Approx(rest.y));
  REQUIRE(s.reg.call(s.ctx, "scene.set", json{{"id", nid}, {"components", {{"Collider2D", nullptr}}}}, Author::Agent)
              .ok);
  CHECK_FALSE(s.physics->body_state(nid, pos, rot, vel));
}
