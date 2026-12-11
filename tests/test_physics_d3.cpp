// D3 Physics backend: what is specific to it (the common contract is in
// test_physics_conformance.cpp). Recorded state hash, exact clone, a pile that comes to rest.
#include <doctest/doctest.h>

#include <chrono>
#include <cstdio>

#include "physics2d/backends.h"
#include "physics2d/builtin_backends.h"
#include "physics2d/physics_d3.h"
#include "scene/scene.h"

using namespace d3;

namespace {

// Floor + a pile of boxes and balls (fixed layout, no randomness) — the same scene as in test_physics.cpp.
Scene pile_scene(int count) {
  Scene s;
  const EntityId floor = s.create("Floor");
  s.find(floor)->transform = Transform2D{{0.0f, -0.5f}, 0.0f, {1, 1}, 0};
  Collider2D fc;
  fc.half = {20.0f, 0.5f};
  s.find(floor)->collider = fc;
  for (int i = 0; i < count; ++i) {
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

std::uint64_t run(IPhysics2D& p, const Scene& s, int steps) {
  std::string err;
  REQUIRE(p.build(s, err));
  for (int i = 0; i < steps; ++i) p.step(1.0 / 60.0);
  return p.state_hash();
}

}  // namespace

TEST_CASE("d3physics_pile_has_the_recorded_hash") {
  const Scene s = pile_scene(24);
  auto a = make_physics_d3();
  auto b = make_physics_d3();
  const std::uint64_t ha = run(*a, s, 300), hb = run(*b, s, 300);
  CHECK(ha == hb);
  std::printf("d3physics pile hash: 0x%016llx\n", static_cast<unsigned long long>(ha));
  // Recorded on Linux x64 (GCC); the same value on Windows x64 MSVC (debug, release, ASan; 2026-12-11).
  // D3 Physics is bit-exact across its own CI platforms (Linux GCC/Clang, Windows MSVC, arm64);
  // a different value here means the solver or the adapter changed.
  CHECK(ha == 0xbabf0cafdbf56fd6ull);
}

TEST_CASE("d3physics_pile_comes_to_rest_above_the_floor") {
  const Scene s = pile_scene(24);
  auto p = make_physics_d3();
  run(*p, s, 900);  // 15 s
  for (const auto& [id, e] : s.entities()) {
    if (!e.body) continue;
    vec2 pos{}, vel{};
    float rot = 0.0f;
    REQUIRE(p->body_state(id, pos, rot, vel));
    CHECK(pos.y > 0.2f);  // nothing sank into the floor
    CHECK(vel.x * vel.x + vel.y * vel.y < 0.05f * 0.05f);
  }
}

TEST_CASE("d3physics_clone_keeps_step_for_step_with_the_original") {
  const Scene s = pile_scene(24);
  auto p = make_physics_d3();
  run(*p, s, 40);  // mid-fall, contacts and warm start alive
  auto c = p->clone();
  REQUIRE(c);
  for (int i = 0; i < 200; ++i) {
    p->step(1.0 / 60.0);
    c->step(1.0 / 60.0);
    REQUIRE(p->state_hash() == c->state_hash());
  }
  c->set_gravity({0.0f, 9.8f});  // the copy is independent
  for (int i = 0; i < 30; ++i) c->step(1.0 / 60.0);
  const std::uint64_t before = p->state_hash();
  CHECK(c->state_hash() != before);
  CHECK(p->gravity().y == doctest::Approx(-9.8f));
}

TEST_CASE("d3physics_speed_next_to_other_backends") {
  // Not a pass/fail limit: prints the numbers the switch criterion (docs/physics-backend.md) asks for.
  const Scene s = pile_scene(400);
  register_builtin_physics_backends();
  for (const PhysicsBackendInfo& info : physics_backends()) {
    std::string err;
    auto p = make_physics(info.name, err);
    REQUIRE(p);
    REQUIRE(p->build(s, err));
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 300; ++i) p->step(1.0 / 60.0);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%-10s 400 bodies, 300 steps: %.3f ms per step\n", info.name.c_str(), ms / 300.0);
  }
}
