// The common IPhysics2D contract (docs/physics-backend.md), run against EVERY
// backend registered in this build. A new backend (D3 Physics) is ready to be
// selectable when this file passes for it unchanged. Backend-specific facts
// (a recorded state hash, Box2D's own quirks) belong in that backend's own test.
#include <doctest/doctest.h>

#include <cmath>
#include <limits>
#include <set>
#include <string>
#include <utility>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "physics2d/backends.h"
#include "physics2d/builtin_backends.h"
#include "scene/project.h"
#include "scene/scene.h"

using namespace d3;
using nlohmann::json;

namespace {

constexpr double kDt = 1.0 / 60.0;

std::vector<PhysicsBackendInfo> backends() {
  register_builtin_physics_backends();
  return physics_backends();
}

std::unique_ptr<IPhysics2D> make(const std::string& name) {
  std::string err;
  auto p = make_physics(name, err);
  REQUIRE_MESSAGE(p, err);
  CHECK(std::string(p->backend_name()) == name);
  return p;
}

// Static floor: top surface at y = 0, 40 m wide.
EntityId add_floor(Scene& s) {
  const EntityId id = s.create("Floor");
  Entity& e = *s.find(id);
  e.transform = Transform2D{{0.0f, -0.5f}, 0.0f, {1, 1}, 0};
  Collider2D c;
  c.half = {20.0f, 0.5f};
  e.collider = c;
  return id;
}

EntityId add_body(Scene& s, const char* name, vec2 pos, ColliderShape shape, float size, float mass = 1.0f,
                  EntityId parent = kNoEntity) {
  const EntityId id = s.create(name, parent);
  Entity& e = *s.find(id);
  e.transform = Transform2D{pos, 0.0f, {1, 1}, 0};
  RigidBody2D rb;
  rb.mass = mass;
  e.body = rb;
  Collider2D c;
  c.shape = shape;
  c.radius = size;
  c.half = {size, size};
  e.collider = c;
  return id;
}

vec2 pos_of(const IPhysics2D& p, EntityId id) {
  vec2 pos{}, vel{};
  float rot = 0.0f;
  REQUIRE(p.body_state(id, pos, rot, vel));
  return pos;
}

vec2 vel_of(const IPhysics2D& p, EntityId id) {
  vec2 pos{}, vel{};
  float rot = 0.0f;
  REQUIRE(p.body_state(id, pos, rot, vel));
  return vel;
}

void steps(IPhysics2D& p, int n) {
  for (int i = 0; i < n; ++i) p.step(kDt);
}

Scene pile() {
  Scene s;
  add_floor(s);
  for (int i = 0; i < 16; ++i)
    add_body(s, "B", {-2.0f + 0.3f * float(i % 6), 1.0f + 1.05f * float(i / 6)},
             i % 2 ? ColliderShape::Box : ColliderShape::Circle, 0.35f, 1.0f + 0.5f * float(i % 3));
  return s;
}

}  // namespace

TEST_CASE("conformance_has_a_default_backend") {
  const auto list = backends();
  REQUIRE_MESSAGE(!list.empty(), "this build has no physics backend");
  bool has_default = false;
  for (const auto& b : list) has_default = has_default || b.name == default_physics_backend();
  CHECK_MESSAGE(has_default, "default_physics_backend() is not built in");

  std::string err;
  CHECK(make_physics("no-such-backend", err) == nullptr);
  CHECK(err.find("no-such-backend") != std::string::npos);
  CHECK(err.find(list.front().name) != std::string::npos);  // lists what is available
  CHECK(!register_physics_backend(PhysicsBackendInfo{"Bad Name", "", [] { return make(default_physics_backend()); }}));
  CHECK(!register_physics_backend(PhysicsBackendInfo{list.front().name, "duplicate", list.front().create}));
}

TEST_CASE("conformance_free_fall_and_gravity") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId ball = add_body(s, "Ball", {0.0f, 100.0f}, ColliderShape::Circle, 0.5f);
    auto p = make(b.name);
    std::string err;
    REQUIRE(p->build(s, err));
    CHECK(p->gravity().y == doctest::Approx(-9.8f));
    steps(*p, 60);  // 1 s: y = 100 - g/2, v = -g (integrator error allowed: 3 %)
    CHECK(pos_of(*p, ball).y == doctest::Approx(100.0 - 4.9).epsilon(0.03));
    CHECK(vel_of(*p, ball).y == doctest::Approx(-9.8).epsilon(0.03));
    CHECK(std::fabs(pos_of(*p, ball).x) < 1e-6f);

    // Gravity is kept across a rebuild, and zero gravity means no motion.
    p->set_gravity({0.0f, 0.0f});
    REQUIRE(p->build(s, err));
    CHECK(p->gravity().y == 0.0f);
    steps(*p, 60);
    CHECK(pos_of(*p, ball).y == doctest::Approx(100.0f));
  }
}

TEST_CASE("conformance_bodies_rest_on_a_static_collider") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId floor = add_floor(s);
    const EntityId box = add_body(s, "Box", {0.0f, 2.0f}, ColliderShape::Box, 0.5f);
    const EntityId ball = add_body(s, "Ball", {3.0f, 2.0f}, ColliderShape::Circle, 0.25f);
    auto p = make(b.name);
    std::string err;
    REQUIRE(p->build(s, err));
    CHECK(p->body_count() == 3);  // a collider without RigidBody2D is a static body
    steps(*p, 300);
    CHECK(pos_of(*p, box).y == doctest::Approx(0.5).epsilon(0.02));  // half height above y = 0
    CHECK(pos_of(*p, ball).y == doctest::Approx(0.25).epsilon(0.02));
    CHECK(std::fabs(vel_of(*p, box).y) < 0.05f);
    CHECK(pos_of(*p, floor).y == doctest::Approx(-0.5f));  // static does not move
  }
}

TEST_CASE("conformance_impulse_uses_the_set_mass") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId floor = add_floor(s);
    const EntityId body = add_body(s, "Heavy", {0.0f, 10.0f}, ColliderShape::Box, 0.5f, 2.0f);
    auto p = make(b.name);
    p->set_gravity({0.0f, 0.0f});
    std::string err;
    REQUIRE(p->build(s, err));
    REQUIRE(p->apply_impulse(body, {4.0f, 0.0f}, nullptr));  // dv = J / m = 2 m/s
    CHECK(vel_of(*p, body).x == doctest::Approx(2.0).epsilon(0.01));
    CHECK_FALSE(p->apply_impulse(floor, {4.0f, 0.0f}, nullptr));  // static: refused
    CHECK_FALSE(p->apply_impulse(9999, {4.0f, 0.0f}, nullptr));   // no such body
  }
}

TEST_CASE("conformance_raycast") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId floor = add_floor(s);
    const EntityId sensor = s.create("Sensor");
    s.find(sensor)->transform = Transform2D{{0.0f, 2.0f}, 0.0f, {1, 1}, 0};
    Collider2D sc;
    sc.sensor = true;
    s.find(sensor)->collider = sc;
    auto p = make(b.name);
    std::string err;
    REQUIRE(p->build(s, err));
    const RayHit2 h = p->raycast({0.0f, 5.0f}, {0.0f, -5.0f});
    REQUIRE(h.hit);
    CHECK(h.entity == floor);  // the sensor on the way is ignored
    CHECK(h.point.y == doctest::Approx(0.0).epsilon(0.001));
    CHECK(h.normal.y == doctest::Approx(1.0).epsilon(0.001));
    CHECK(h.fraction == doctest::Approx(0.5).epsilon(0.001));
    CHECK_FALSE(p->raycast({0.0f, 5.0f}, {0.0f, 3.0f}).hit);  // ends above everything solid
  }
}

TEST_CASE("conformance_begin_contacts_once_and_sensors") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId floor = add_floor(s);
    const EntityId ball = add_body(s, "Ball", {0.0f, 1.0f}, ColliderShape::Circle, 0.25f);
    const EntityId zone = s.create("Zone");
    s.find(zone)->transform = Transform2D{{5.0f, 0.5f}, 0.0f, {1, 1}, 0};
    Collider2D zc;
    zc.sensor = true;
    zc.half = {1.0f, 1.0f};
    s.find(zone)->collider = zc;
    const EntityId visitor = add_body(s, "Visitor", {5.0f, 4.0f}, ColliderShape::Circle, 0.25f);

    auto p = make(b.name);
    std::string err;
    REQUIRE(p->build(s, err));
    int ball_floor = 0, visitor_zone = 0;
    for (int i = 0; i < 180; ++i) {
      p->step(kDt);
      for (const Contact2& c : p->take_contacts()) {
        const std::set<EntityId> pair{c.a, c.b};
        if (pair == std::set<EntityId>{ball, floor}) {
          ++ball_floor;
          CHECK_FALSE(c.sensor);
        }
        if (pair == std::set<EntityId>{visitor, zone}) {
          ++visitor_zone;
          CHECK(c.sensor);
        }
      }
    }
    CHECK(ball_floor == 1);    // begin-touch, not every step of resting contact
    CHECK(visitor_zone == 1);  // sensor overlap reported once, flagged as sensor
    CHECK(p->take_contacts().empty());  // taking empties the queue
  }
}

TEST_CASE("conformance_same_input_same_hash") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    auto run = [&](int n) {
      Scene s = pile();
      auto p = make(b.name);
      std::string err;
      REQUIRE(p->build(s, err));
      steps(*p, n);
      return p->state_hash();
    };
    const std::uint64_t a = run(300), c = run(300);
    CHECK(a == c);         // D0: same build, same input -> same bits
    CHECK(a != run(299));  // the hash covers the motion
  }
}

TEST_CASE("conformance_sync_follows_scene_edits") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    add_floor(s);
    const EntityId box = add_body(s, "Box", {0.0f, 5.0f}, ColliderShape::Box, 0.5f);
    auto p = make(b.name);
    std::string err;
    REQUIRE(p->build(s, err));
    CHECK(p->body_count() == 2);
    steps(*p, 10);
    const float falling = vel_of(*p, box).y;
    REQUIRE(falling < -0.5f);

    // Teleport by transform: the body moves there and keeps its velocity.
    s.find(box)->transform->pos = {4.0f, 8.0f};
    p->sync(s, {box});
    CHECK(pos_of(*p, box).x == doctest::Approx(4.0f));
    CHECK(pos_of(*p, box).y == doctest::Approx(8.0f));
    CHECK(vel_of(*p, box).y == doctest::Approx(falling).epsilon(0.001));

    // New entity -> new body; component removed -> body gone; entity deleted -> body gone.
    const EntityId ball = add_body(s, "Ball", {-4.0f, 5.0f}, ColliderShape::Circle, 0.3f);
    p->sync(s, {ball});
    CHECK(p->body_count() == 3);
    s.find(ball)->body.reset();
    s.find(ball)->collider.reset();
    p->sync(s, {ball});
    CHECK(p->body_count() == 2);
    s.destroy(box);
    p->sync(s, {box});
    CHECK(p->body_count() == 1);
  }
}

TEST_CASE("conformance_motion_roundtrip_and_kinematic") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId body = add_body(s, "Body", {0.0f, 0.0f}, ColliderShape::Circle, 0.5f);
    const EntityId kin = add_body(s, "Lift", {10.0f, 0.0f}, ColliderShape::Box, 0.5f);
    s.find(kin)->body->type = BodyType::Kinematic;
    s.find(kin)->body->velocity = {0.0f, 1.0f};
    auto p = make(b.name);
    std::string err;
    REQUIRE(p->build(s, err));

    REQUIRE(p->set_motion(body, {1.5f, -2.0f}, 0.25f));
    vec2 v{};
    float w = 0.0f;
    REQUIRE(p->motion(body, v, w));
    CHECK(v.x == 1.5f);
    CHECK(v.y == -2.0f);
    CHECK(w == 0.25f);
    CHECK_FALSE(p->motion(9999, v, w));

    steps(*p, 60);  // kinematic: constant velocity, no gravity
    CHECK(pos_of(*p, kin).y == doctest::Approx(1.0).epsilon(0.001));
    CHECK(pos_of(*p, kin).x == doctest::Approx(10.0f));
  }
}

TEST_CASE("conformance_write_back_into_parent_space") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId holder = s.create("Holder");
    s.find(holder)->transform = Transform2D{{10.0f, 0.0f}, 0.0f, {1, 1}, 0};
    const EntityId child = add_body(s, "Child", {0.0f, 5.0f}, ColliderShape::Circle, 0.5f, 1.0f, holder);
    auto p = make(b.name);
    std::string err;
    REQUIRE(p->build(s, err));
    CHECK(pos_of(*p, child).x == doctest::Approx(10.0f));  // bodies live in world space
    steps(*p, 30);
    p->write_back(s);
    const Transform2D& local = *s.find(child)->transform;
    CHECK(local.pos.x == doctest::Approx(0.0f).epsilon(1e-4));  // written back relative to the parent
    CHECK(local.pos.y < 5.0f);
    CHECK(s.world_transform(child).pos.x == doctest::Approx(10.0f));
    CHECK(s.find(holder)->transform->pos.x == 10.0f);  // non-bodies untouched
  }
}

TEST_CASE("conformance_hostile_input_does_not_crash") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    add_floor(s);
    const EntityId nan_body = add_body(s, "NaN", {0.0f, 1.0f}, ColliderShape::Box, 0.5f);
    s.find(nan_body)->transform->pos.x = std::numeric_limits<float>::quiet_NaN();
    const EntityId far_body = add_body(s, "Far", {2e9f, 0.0f}, ColliderShape::Box, 0.5f);
    auto p = make(b.name);
    std::string err;
    p->build(s, err);  // may succeed (skipping them) or fail with a message, but must not crash
    vec2 pos{}, vel{};
    float rot = 0.0f;
    CHECK_FALSE(p->body_state(nan_body, pos, rot, vel));  // no body with a non-finite pose
    CHECK_FALSE(p->body_state(far_body, pos, rot, vel));  // nor beyond +-1e9 m
    steps(*p, 10);
    CHECK_FALSE(p->apply_impulse(nan_body, {1.0f, 0.0f}, nullptr));
  }
}

TEST_CASE("commands_physics_info_and_set_backend") {
  register_builtin_physics_backends();
  Registry reg;
  register_builtin_commands(reg);
  Journal journal{reg};
  Scene scene;
  Project project;
  project.dir = "/virtual/project";  // set_physics_backend only needs an open project, no disk
  Context ctx;
  ctx.registry = &reg;
  ctx.journal = &journal;
  ctx.scene = &scene;
  ctx.project = &project;
  journal.bind(ctx);

  // Without a running world: the list and the project's choice, no backend/extensions.
  Result r = reg.call(ctx, "physics.info", json::object(), Author::Agent);
  REQUIRE(r.ok);
  CHECK(r.value["running"] == false);
  CHECK(r.value["project_backend"] == default_physics_backend());
  CHECK(r.value["available"].size() == physics_backends().size());
  CHECK_FALSE(r.value.contains("backend"));

  // With a world: its name, body count and extensions.
  auto world = make(default_physics_backend());
  add_floor(scene);
  std::string err;
  REQUIRE(world->build(scene, err));
  ctx.physics = world.get();
  r = reg.call(ctx, "physics.info", json::object(), Author::Agent);
  REQUIRE(r.ok);
  CHECK(r.value["backend"] == default_physics_backend());
  CHECK(r.value["bodies"] == 1);
  CHECK(r.value["extensions"].is_array());

  // Switching: unknown names are refused; a known one bumps the epoch (runtimes restart) and undoes.
  const std::uint64_t epoch = ctx.scene_epoch;
  r = reg.call(ctx, "project.set_physics_backend", json{{"backend", "no-such"}}, Author::Agent);
  CHECK(r.error_code == "NotFound");
  CHECK(ctx.scene_epoch == epoch);
  r = reg.call(ctx, "project.set_physics_backend", json{{"backend", default_physics_backend()}}, Author::Agent);
  REQUIRE(r.ok);
  CHECK(project.physics_backend == default_physics_backend());
  CHECK(ctx.scene_epoch == epoch + 1);
  REQUIRE(journal.undo().ok);
  CHECK(project.physics_backend.empty());  // back to "follow the engine default"
  CHECK(ctx.scene_epoch == epoch + 2);
}

TEST_CASE("conformance_children_follow_moving_parents") {
  for (const auto& info : backends()) {
    CAPTURE(info.name);
    Scene s;
    // Children get the SMALLER ids: created first, parented afterwards.
    const EntityId shield = s.create("Shield");  // collider only -> static body
    const EntityId rider = s.create("Rider");    // dynamic child
    const EntityId ship = s.create("Ship");      // kinematic parent, no collider
    {
      Entity& e = *s.find(ship);
      e.transform = Transform2D{{0.0f, 0.0f}, 0.0f, {1, 1}, 0};
      RigidBody2D rb;
      rb.type = BodyType::Kinematic;
      rb.velocity = {2.0f, 0.0f};
      e.body = rb;
    }
    {
      Entity& e = *s.find(shield);
      e.transform = Transform2D{{0.0f, 1.0f}, 0.0f, {1, 1}, 0};
      Collider2D c;
      c.half = {0.25f, 0.25f};
      e.collider = c;
    }
    {
      Entity& e = *s.find(rider);
      e.transform = Transform2D{{0.0f, 5.0f}, 0.0f, {1, 1}, 0};
      RigidBody2D rb;
      rb.velocity = {0.0f, 1.0f};
      e.body = rb;
      Collider2D c;
      c.shape = ColliderShape::Circle;
      c.radius = 0.2f;
      e.collider = c;
    }
    REQUIRE(s.set_parent(shield, ship));
    REQUIRE(s.set_parent(rider, ship));
    REQUIRE(shield < ship);

    auto p = make(info.name);
    p->set_gravity({0.0f, 0.0f});
    std::string err;
    REQUIRE_MESSAGE(p->build(s, err), err);
    for (int i = 0; i < 60; ++i) {
      p->step(kDt);
      p->write_back(s);
      // The dynamic child's scene pose is its body's pose in the same step,
      // although its id is smaller than its parent's.
      const Transform2D w = s.world_transform(rider);
      const vec2 body = pos_of(*p, rider);
      REQUIRE(w.pos.x == doctest::Approx(body.x).epsilon(1e-4));
      REQUIRE(w.pos.y == doctest::Approx(body.y).epsilon(1e-4));
    }
    const float ship_x = s.world_transform(ship).pos.x;
    CHECK(ship_x == doctest::Approx(2.0f).epsilon(0.01));
    CHECK(pos_of(*p, rider).x == doctest::Approx(0.0f).epsilon(0.01));  // its own body, not carried

    // The collider-only child went with the ship: its collider is where the scene shows it.
    const Transform2D sw = s.world_transform(shield);
    CHECK(sw.pos.x == doctest::Approx(ship_x));
    CHECK(pos_of(*p, shield).x == doctest::Approx(sw.pos.x).epsilon(1e-4));
    CHECK(pos_of(*p, shield).y == doctest::Approx(1.0f).epsilon(1e-4));
    const RayHit2 at_new = p->raycast({sw.pos.x, 3.0f}, {sw.pos.x, -3.0f});
    CHECK(at_new.hit);
    CHECK(at_new.entity == shield);
    CHECK_FALSE(p->raycast({0.0f, 3.0f}, {0.0f, -3.0f}).hit);  // nothing left behind at the start
  }
}

TEST_CASE("conformance_touching_lists_current_pairs") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId floor = add_floor(s);
    const EntityId box = add_body(s, "Box", {0.0f, 0.6f}, ColliderShape::Box, 0.5f);
    const EntityId far = add_body(s, "Far", {8.0f, 30.0f}, ColliderShape::Box, 0.5f);
    auto p = make(b.name);
    std::string err;
    REQUIRE(p->build(s, err));
    steps(*p, 90);
    const auto pairs = p->touching();
    if (pairs.empty()) {
      MESSAGE("backend has no touching(): begin-touch events may repeat after a rebuild");
      continue;
    }
    bool box_floor = false, far_any = false;
    for (const Contact2& c : pairs) {
      box_floor = box_floor || std::set<EntityId>{c.a, c.b} == std::set<EntityId>{box, floor};
      far_any = far_any || c.a == far || c.b == far;
    }
    CHECK(box_floor);        // resting on the floor
    CHECK_FALSE(far_any);    // still in the air
  }
}

TEST_CASE("conformance_collider_only_children_are_parts_of_the_parent_body") {
  for (const auto& info : backends()) {
    CAPTURE(info.name);
    Scene s;
    const EntityId floor = add_floor(s);
    // A small dynamic hull with a wide "foot" below it: a child with a collider and no RigidBody2D.
    const EntityId hull = add_body(s, "Hull", {0.0f, 3.0f}, ColliderShape::Box, 0.25f, 2.0f);
    const EntityId foot = s.create("Foot", hull);
    s.find(foot)->transform = Transform2D{{0.0f, -1.0f}, 0.0f, {1, 1}, 0};
    Collider2D fc;
    fc.half = {1.0f, 0.1f};
    s.find(foot)->collider = fc;

    auto p = make(info.name);
    std::string err;
    REQUIRE_MESSAGE(p->build(s, err), err);
    CHECK(p->body_count() == 2);  // floor + one compound body; the foot is not a body of its own

    // RigidBody2D.mass is the mass of the whole body, whatever shapes it carries.
    p->set_gravity({0.0f, 0.0f});
    REQUIRE(p->apply_impulse(hull, {4.0f, 0.0f}, nullptr));
    CHECK(vel_of(*p, hull).x == doctest::Approx(2.0).epsilon(0.01));  // 4 N*s / 2 kg
    REQUIRE(p->set_motion(hull, {0.0f, 0.0f}, 0.0f));
    p->set_gravity({0.0f, -9.8f});

    bool foot_touched_floor = false, hull_touched_floor = false;
    for (int i = 0; i < 300; ++i) {
      p->step(kDt);
      p->write_back(s);
      for (const Contact2& c : p->take_contacts()) {
        const std::set<EntityId> pair{c.a, c.b};
        foot_touched_floor = foot_touched_floor || pair == std::set<EntityId>{foot, floor};
        hull_touched_floor = hull_touched_floor || pair == std::set<EntityId>{hull, floor};
      }
      // The part is exactly where the scene shows the child, every step: no lag.
      const Transform2D fw = s.world_transform(foot);
      const vec2 fp = pos_of(*p, foot);
      REQUIRE(fp.x == doctest::Approx(fw.pos.x).epsilon(1e-4));
      REQUIRE(fp.y == doctest::Approx(fw.pos.y).epsilon(1e-4));
    }
    CHECK(foot_touched_floor);        // contacts name the child whose collider touched
    CHECK_FALSE(hull_touched_floor);  // the hull itself stays above, standing on its foot
    CHECK(pos_of(*p, hull).y == doctest::Approx(1.1).epsilon(0.02));  // foot half height 0.1 + 1.0 offset
    const RayHit2 hit = p->raycast({0.8f, 3.0f}, {0.8f, -3.0f});
    REQUIRE(hit.hit);
    CHECK(hit.entity == foot);

    // Editing the child follows through sync: taking its collider away drops the hull onto the floor.
    s.find(foot)->collider.reset();
    p->sync(s, {foot});
    CHECK(p->body_count() == 2);
    vec2 pos{}, vel{};
    float rot = 0.0f;
    CHECK_FALSE(p->body_state(foot, pos, rot, vel));
    for (int i = 0; i < 200; ++i) p->step(kDt);
    CHECK(pos_of(*p, hull).y == doctest::Approx(0.25).epsilon(0.03));

    // A child that gets its own RigidBody2D becomes a body of its own.
    s.find(foot)->collider = fc;
    s.find(foot)->body = RigidBody2D{};
    p->write_back(s);
    p->sync(s, {foot});
    CHECK(p->body_count() == 3);
  }
}

TEST_CASE("conformance_clone_is_an_exact_independent_copy") {
  for (const auto& info : backends()) {
    CAPTURE(info.name);
    Scene s = pile();
    auto p = make(info.name);
    std::string err;
    REQUIRE(p->build(s, err));
    steps(*p, 40);  // mid-collision: the hard case
    auto copy = p->clone();
    if (!copy) {
      MESSAGE("backend cannot clone itself; predict rebuilds the live world instead");
      continue;
    }
    const std::uint64_t before = p->state_hash();
    CHECK(copy->state_hash() == before);
    steps(*copy, 100);
    CHECK(p->state_hash() == before);  // the original was not disturbed
    steps(*p, 100);
    CHECK(p->state_hash() == copy->state_hash());  // same bits, solver state included
  }
}
