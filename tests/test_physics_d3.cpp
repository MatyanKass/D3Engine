// D3 Physics backend: what is specific to it (the common contract is in
// test_physics_conformance.cpp). Recorded state hash, exact clone, a pile that comes to rest.
#include <doctest/doctest.h>

#include <chrono>
#include <cstdio>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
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

  // Exact contact sounds (emitSoundEvents) only read the world: same hash with a listener.
  struct Ears final : IContactSoundSink {
    int heard = 0;
    void on_contact_sound(const ContactSound&) override { ++heard; }
    bool wants_contact_sounds() const override { return true; }
  } ears;
  auto c = make_physics_d3();
  c->set_contact_sound_sink(&ears);
  CHECK(run(*c, s, 300) == 0xbabf0cafdbf56fd6ull);
  CHECK(ears.heard > 0);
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

TEST_CASE("d3physics_rope_glued_to_a_body_and_detached") {
  using nlohmann::json;
  register_builtin_physics_backends();
  Scene s;
  const EntityId hook = s.create("Hook");  // static (collider only)
  s.find(hook)->transform = Transform2D{{0.0f, 5.0f}, 0.0f, {1, 1}, 0};
  s.find(hook)->collider = Collider2D{};
  s.find(hook)->collider->half = {0.1f, 0.1f};
  const EntityId weight = s.create("Weight");
  s.find(weight)->transform = Transform2D{{0.0f, 3.0f}, 0.0f, {1, 1}, 0};
  s.find(weight)->body = RigidBody2D{};
  s.find(weight)->collider = Collider2D{};
  s.find(weight)->collider->half = {0.2f, 0.2f};

  Registry reg;
  register_builtin_commands(reg);
  Journal journal{reg};
  auto p = make_physics_d3();
  std::string err;
  REQUIRE(p->build(s, err));
  Context ctx;
  ctx.registry = &reg;
  ctx.journal = &journal;
  ctx.scene = &s;
  ctx.physics = p.get();
  journal.bind(ctx);
  const auto call = [&](const char* n, json j) { return reg.call(ctx, n, j, Author::Agent); };

  CHECK(call("physics.rope_add", json{{"from", {0, 4.9}}, {"to", {0, 3.2}}, {"attach_first", hook}, {"pin_first", true}})
            .error_code == "InvalidParams");
  Result r = call("physics.rope_add",
                  json{{"from", {0, 4.9}}, {"to", {0, 3.2}}, {"segments", 10}, {"attach_first", hook}, {"attach_last", weight}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  const int rope = r.value["rope"].get<int>();
  vec2 pos{}, vel{};
  float rot = 0;
  for (int i = 0; i < 120; ++i) p->step(1.0 / 60.0);
  REQUIRE(p->body_state(weight, pos, rot, vel));
  CHECK(pos.y > 1.0f);  // held by the rope (free fall would be at -16.6 m)
  // An edit that recreates the body keeps the end glued to it.
  s.find(weight)->collider->friction = 0.3f;
  p->sync(s, {weight});
  for (int i = 0; i < 60; ++i) p->step(1.0 / 60.0);
  REQUIRE(p->body_state(weight, pos, rot, vel));
  const float held = pos.y;
  CHECK(held > 1.0f);

  r = call("physics.rope_detach", json{{"rope", rope}, {"end", "last"}});
  REQUIRE_MESSAGE(r.ok, r.error_text);
  REQUIRE(r.value["detached"].size() == 1);
  CHECK(r.value["detached"][0]["entity"] == weight);
  for (int i = 0; i < 60; ++i) p->step(1.0 / 60.0);
  REQUIRE(p->body_state(weight, pos, rot, vel));
  CHECK(pos.y < held - 2.0f);  // falls once the rope lets go
  // The first end is still glued; the last is not any more.
  CHECK(call("physics.rope_detach", json{{"rope", rope}, {"end", "last"}}).error_code == "InvalidParams");
  r = call("physics.rope_detach", json{{"rope", rope}});
  REQUIRE(r.ok);
  CHECK(r.value["detached"][0]["end"] == "first");
  CHECK(call("physics.rope_detach", json{{"rope", 99}}).error_code == "NotFound");
  CHECK(call("physics.rope_detach", json{{"rope", rope}, {"end", "middle"}}).error_code == "InvalidParams");
  // A pinned rope has nothing to unglue.
  r = call("physics.rope_add", json{{"from", {3, 4}}, {"to", {5, 4}}});
  REQUIRE(r.ok);
  CHECK(call("physics.rope_detach", json{{"rope", r.value["rope"]}}).error_code == "InvalidParams");

  // Backends without it answer Unsupported.
  std::string unused;
  for (const PhysicsBackendInfo& b : physics_backends()) {
    if (b.name == "d3physics") continue;
    auto other = make_physics(b.name, unused);
    REQUIRE(other);
    REQUIRE(other->build(s, err));
    ctx.physics = other.get();
    CHECK(call("physics.rope_detach", json{{"rope", 1}}).error_code == "Unsupported");
  }
}
