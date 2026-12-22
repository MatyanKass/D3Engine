// The common IPhysics3D contract (docs/physics3d.md), run against EVERY 3D backend registered
// in this build. The 3D sibling of test_physics_conformance.cpp: same questions, checked
// against formulas. What only one backend has belongs in its own test (test_physics3d_d3.cpp).
#include <doctest/doctest.h>

#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "core/quat.h"
#include "physics3d/backends.h"
#include "physics3d/builtin_backends.h"
#include "scene/project.h"
#include "scene/scene.h"

using namespace d3;

namespace {

constexpr double kDt = 1.0 / 60.0;

std::vector<Physics3DBackendInfo> backends() {
  register_builtin_physics3d_backends();
  return physics3d_backends();
}

std::unique_ptr<IPhysics3D> make(const std::string& name) {
  std::string err;
  auto p = make_physics3d(name, err);
  REQUIRE_MESSAGE(p, err);
  CHECK(std::string(p->backend_name()) == name);
  return p;
}

std::unique_ptr<IPhysics3D> build(const std::string& name, const Scene& s) {
  auto p = make(name);
  std::string err;
  REQUIRE_MESSAGE(p->build(s, err), err);
  return p;
}

EntityId add_collider(Scene& s, const char* name, vec3 pos, vec3 half, EntityId parent = kNoEntity) {
  const EntityId id = s.create(name, parent);
  s.find(id)->transform3 = Transform3D{pos, {0, 0, 0, 1}, {1, 1, 1}};
  Collider3D c;
  c.half = half;
  s.find(id)->collider3 = c;
  return id;
}

// Static floor: top surface at y = 0, 40 x 40 m.
EntityId add_floor(Scene& s) { return add_collider(s, "Floor", {0, -0.5f, 0}, {20, 0.5f, 20}); }

EntityId add_body(Scene& s, const char* name, vec3 pos, ColliderShape3 shape, float size, float mass = 1.0f,
                  EntityId parent = kNoEntity) {
  const EntityId id = add_collider(s, name, pos, {size, size, size}, parent);
  Entity& e = *s.find(id);
  e.collider3->shape = shape;
  e.collider3->radius = size;
  e.collider3->half_height = size;
  e.body3 = RigidBody3D{};
  e.body3->mass = mass;
  return id;
}

vec3 pos_of(const IPhysics3D& p, EntityId id) {
  BodyState3 s;
  REQUIRE(p.body_state(id, s));
  return s.pos;
}

vec3 vel_of(const IPhysics3D& p, EntityId id) {
  vec3 v{}, w{};
  REQUIRE(p.motion(id, v, w));
  return v;
}

void steps(IPhysics3D& p, int n) {
  for (int i = 0; i < n; ++i) p.step(kDt);
}

vec4 about_y(double angle) { return {0, float(std::sin(angle / 2)), 0, float(std::cos(angle / 2))}; }

Scene pile() {
  Scene s;
  add_floor(s);
  constexpr ColliderShape3 kinds[] = {ColliderShape3::Box, ColliderShape3::Sphere, ColliderShape3::Capsule,
                                      ColliderShape3::Cylinder};
  for (int i = 0; i < 24; ++i)
    add_body(s, "B", {-0.6f + 0.45f * float(i % 4), 0.6f + 0.9f * float(i / 4), 0.1f * float(i % 3)}, kinds[i % 4],
             0.2f, 1.0f + 0.5f * float(i % 3));
  return s;
}

}  // namespace

TEST_CASE("conformance3d_has_the_default_backend") {
  const auto list = backends();
  REQUIRE_MESSAGE(!list.empty(), "this build has no 3D physics backend");
  std::string err;
  CHECK(make_physics3d("", err));  // the default is built in
  CHECK(make_physics3d("no-such-backend", err) == nullptr);
  CHECK(err.find("no-such-backend") != std::string::npos);
  CHECK(err.find(list.front().name) != std::string::npos);  // lists what is available
  CHECK_FALSE(register_physics3d_backend(Physics3DBackendInfo{"Bad Name", "", list.front().create}));
  CHECK_FALSE(register_physics3d_backend(Physics3DBackendInfo{list.front().name, "duplicate", list.front().create}));
  CHECK_FALSE(register_physics3d_backend(Physics3DBackendInfo{"no-factory", "", nullptr}));
}

TEST_CASE("conformance3d_free_fall_and_gravity") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId ball = add_body(s, "Ball", {0, 100, 0}, ColliderShape3::Sphere, 0.5f);
    const EntityId bare = s.create("NoCollider");  // a body without a collider falls just the same
    s.find(bare)->transform3 = Transform3D{{5, 100, 0}, {0, 0, 0, 1}, {1, 1, 1}};
    s.find(bare)->body3 = RigidBody3D{};
    const EntityId thrown = add_body(s, "Thrown", {-5, 100, 0}, ColliderShape3::Box, 0.5f);
    s.find(thrown)->body3->velocity = {0, 4.9f, 3};
    auto p = build(b.name, s);
    CHECK(p->gravity().y == doctest::Approx(-9.8f));
    steps(*p, 60);  // 1 s: y = 100 - g/2, v = -g (integrator error allowed: 1 %)
    for (EntityId id : {ball, bare}) {
      CAPTURE(id);
      CHECK(std::fabs(pos_of(*p, id).y - (100.0 - 4.9)) < 0.05);
      CHECK(vel_of(*p, id).y == doctest::Approx(-9.8).epsilon(0.01));
    }
    CHECK(std::fabs(pos_of(*p, ball).x) < 1e-6f);
    CHECK(std::fabs(pos_of(*p, thrown).y - 100.0) < 0.05);  // up and back in 2 * 4.9 / 9.8 s
    CHECK(pos_of(*p, thrown).z == doctest::Approx(3.0).epsilon(0.001));

    // Gravity is kept across a rebuild, and zero gravity means no motion.
    p->set_gravity({0, 0, 0});
    std::string err;
    REQUIRE(p->build(s, err));
    CHECK(p->gravity().y == 0.0f);
    steps(*p, 60);
    CHECK(pos_of(*p, ball).y == 100.0f);
  }
}

TEST_CASE("conformance3d_every_shape_rests_on_every_floor") {
  // Sizes are such that each thing rests with its center at a known height, on a box, a
  // triangle mesh and a height field alike.
  for (const auto& b : backends()) {
    for (int kind = 0; kind < 3; ++kind) {
      CAPTURE(b.name);
      CAPTURE(kind);
      Scene s;
      const EntityId floor = add_floor(s);
      Collider3D& f = *s.find(floor)->collider3;
      if (kind == 1) {
        f.shape = ColliderShape3::Mesh;
        f.points = {{-20, 0.5f, -20}, {20, 0.5f, -20}, {20, 0.5f, 20}, {-20, 0.5f, 20}};
        f.indices = {0, 2, 1, 0, 3, 2};
      } else if (kind == 2) {
        f.shape = ColliderShape3::HeightField;
        f.columns = f.rows = 21;
        f.cell = 2.0f;
        f.heights.assign(21 * 21, 0.5f);
      }
      const EntityId box = add_body(s, "Box", {0.1f, 1, 0.2f}, ColliderShape3::Box, 0.5f);
      const EntityId ball = add_body(s, "Ball", {3, 1, 0}, ColliderShape3::Sphere, 0.25f);
      const EntityId pill = add_body(s, "Pill", {-3, 1, 0}, ColliderShape3::Capsule, 0.25f);
      s.find(pill)->transform3->rot = {0, 0, 0.70710678f, 0.70710678f};  // lying
      const EntityId can = add_body(s, "Can", {0, 1.2f, 3}, ColliderShape3::Cylinder, 0.25f);
      const EntityId rock = add_body(s, "Rock", {0, 1, -3}, ColliderShape3::Hull, 0.0f);
      s.find(rock)->collider3->points = {{-0.5f, -0.3f, -0.5f}, {0.5f, -0.3f, -0.5f}, {0.5f, -0.3f, 0.5f},
                                         {-0.5f, -0.3f, 0.5f},  {0, 0.6f, 0}};
      auto p = build(b.name, s);
      CHECK(p->body_count() == 6);  // a collider without RigidBody3D is a static body
      steps(*p, 300);
      const std::pair<EntityId, double> want[] = {{box, 0.5}, {ball, 0.25}, {pill, 0.25}, {can, 0.25}, {rock, 0.3}};
      for (const auto& [id, y] : want) {
        CAPTURE(id);
        CHECK(std::fabs(pos_of(*p, id).y - y) < 0.01);
        CHECK(std::fabs(vel_of(*p, id).y) < 0.05f);
      }
      CHECK(pos_of(*p, floor).y == -0.5f);  // static does not move
      const RayHit3 h = p->raycast({6, 5, 6}, {6, -5, 6});
      CHECK(h.entity == floor);
      CHECK(std::fabs(h.point.y) < 1e-4f);
    }
  }
}

TEST_CASE("conformance3d_impulse_uses_the_mass") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId floor = add_floor(s);
    const EntityId body = add_body(s, "Heavy", {0, 10, 0}, ColliderShape3::Box, 0.5f, 2.0f);
    // mass 0: from the density. A box of 1 m^3 at 500 kg/m^3.
    const EntityId wood = add_body(s, "Wood", {5, 10, 0}, ColliderShape3::Box, 0.5f, 0.0f);
    s.find(wood)->collider3->density = 500.0f;
    // No collider: RigidBody3D.mass counts all the same.
    const EntityId bare = s.create("Bare");
    s.find(bare)->transform3 = Transform3D{{-5, 10, 0}, {0, 0, 0, 1}, {1, 1, 1}};
    s.find(bare)->body3 = RigidBody3D{};
    s.find(bare)->body3->mass = 4.0f;
    auto p = build(b.name, s);
    p->set_gravity({0, 0, 0});
    REQUIRE(p->apply_impulse(body, {4, 0, 0}, nullptr));  // dv = J / m = 2 m/s
    CHECK(vel_of(*p, body).x == doctest::Approx(2.0).epsilon(0.001));
    REQUIRE(p->apply_impulse(wood, {0, 0, 1000}, nullptr));
    CHECK(vel_of(*p, wood).z == doctest::Approx(2.0).epsilon(0.001));
    REQUIRE(p->apply_impulse(bare, {4, 0, 0}, nullptr));
    CHECK(vel_of(*p, bare).x == doctest::Approx(1.0).epsilon(0.001));
    CHECK_FALSE(p->apply_impulse(floor, {4, 0, 0}, nullptr));  // static: refused
    CHECK_FALSE(p->apply_impulse(9999, {4, 0, 0}, nullptr));   // no such body

    // Off center: L = r x J, w = L / I with I = m (2 h)^2 / 6 for a cube.
    const vec3 corner{0, 10, 0.5f};
    REQUIRE(p->set_motion(body, {0, 0, 0}, {0, 0, 0}));
    REQUIRE(p->apply_impulse(body, {1, 0, 0}, &corner));
    vec3 v{}, w{};
    REQUIRE(p->motion(body, v, w));
    CHECK(v.x == doctest::Approx(0.5).epsilon(0.001));
    CHECK(w.y == doctest::Approx(0.5 / (2.0 / 6.0)).epsilon(0.001));
  }
}

TEST_CASE("conformance3d_raycast") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId floor = add_floor(s);
    const EntityId sensor = add_collider(s, "Sensor", {0, 2, 0}, {0.5f, 0.5f, 0.5f});
    s.find(sensor)->collider3->sensor = true;
    // Turned by 45 degrees: its edge points at the ray.
    const EntityId turned = add_collider(s, "Turned", {10, 1, 0}, {1, 1, 1});
    s.find(turned)->transform3->rot = about_y(0.78539816);
    auto p = build(b.name, s);
    RayHit3 h = p->raycast({0, 5, 0}, {0, -5, 0});
    REQUIRE(h.hit);
    CHECK(h.entity == floor);  // the sensor on the way is ignored
    CHECK(std::fabs(h.point.y) < 1e-4f);
    CHECK(h.normal.y == doctest::Approx(1.0).epsilon(0.001));
    CHECK(h.fraction == doctest::Approx(0.5).epsilon(0.001));
    CHECK_FALSE(p->raycast({0, 5, 0}, {0, 3, 0}).hit);  // ends above everything solid
    h = p->raycast({10.1f, 1, 9}, {10.1f, 1, -9});
    REQUIRE(h.entity == turned);
    CHECK(h.point.z == doctest::Approx(std::sqrt(2.0) - 0.1).epsilon(0.001));
    CHECK(h.normal.x == doctest::Approx(std::sqrt(0.5)).epsilon(0.001));
    CHECK(h.normal.z == doctest::Approx(std::sqrt(0.5)).epsilon(0.001));
  }
}

TEST_CASE("conformance3d_begin_contacts_once_and_sensors") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId floor = add_floor(s);
    const EntityId ball = add_body(s, "Ball", {0, 1, 0}, ColliderShape3::Sphere, 0.25f);
    const EntityId zone = add_collider(s, "Zone", {5, 1.5f, 0}, {1, 1, 1});
    s.find(zone)->collider3->sensor = true;
    const EntityId visitor = add_body(s, "Visitor", {5, 4, 0}, ColliderShape3::Sphere, 0.25f);
    // A table on four legs: four shapes of one entity's body touch the floor.
    const EntityId table = s.create("Table");
    s.find(table)->transform3 = Transform3D{{-5, 1.5f, 0}, {0, 0, 0, 1}, {1, 1, 1}};
    s.find(table)->body3 = RigidBody3D{};
    add_collider(s, "Top", {0, 0, 0}, {1, 0.1f, 1}, table);
    std::set<EntityId> legs;
    for (int i = 0; i < 4; ++i)
      legs.insert(add_collider(s, "Leg", {i % 2 ? 0.9f : -0.9f, -0.5f, i / 2 ? 0.9f : -0.9f}, {0.05f, 0.5f, 0.05f}, table));

    auto p = build(b.name, s);
    int ball_floor = 0, visitor_zone = 0;
    std::map<EntityId, int> leg_floor;
    for (int i = 0; i < 180; ++i) {
      p->step(kDt);
      for (const Contact3& c : p->take_contacts()) {
        const std::set<EntityId> pair{c.a, c.b};
        if (pair == std::set<EntityId>{ball, floor}) {
          ++ball_floor;
          CHECK_FALSE(c.sensor);
        }
        if (pair == std::set<EntityId>{visitor, zone}) {
          ++visitor_zone;
          CHECK(c.sensor);
        }
        if (c.a == floor && legs.count(c.b)) ++leg_floor[c.b];
      }
    }
    CHECK(ball_floor == 1);    // begin-touch, not every step of resting contact
    CHECK(visitor_zone == 1);  // sensor overlap reported once, flagged as sensor
    CHECK(leg_floor.size() == 4);  // contacts name the part whose collider touched
    CHECK(p->take_contacts().empty());  // taking empties the queue

    // touching(): what is on now. The visitor has fallen through the zone to the floor and is still in it.
    std::set<std::pair<EntityId, EntityId>> now;
    for (const Contact3& c : p->touching()) CHECK(now.insert(std::minmax(c.a, c.b)).second);  // each once
    CHECK(now.count(std::minmax(ball, floor)));
    CHECK_FALSE(now.count(std::minmax(ball, zone)));
  }
}

TEST_CASE("conformance3d_leaving_a_zone_and_coming_back_is_a_new_event") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId zone = add_collider(s, "Zone", {0, 0, 0}, {1, 1, 1});
    s.find(zone)->collider3->sensor = true;
    const EntityId ball = add_body(s, "Ball", {-3, 0, 0}, ColliderShape3::Sphere, 0.25f);
    auto p = build(b.name, s);
    p->set_gravity({0, 0, 0});
    int events = 0;
    for (float speed : {6.0f, -6.0f}) {
      REQUIRE(p->set_motion(ball, {speed, 0, 0}, {0, 0, 0}));
      steps(*p, 60);  // 6 m: through the zone and out
      events += int(p->take_contacts().size());
      CHECK(p->touching().empty());
    }
    CHECK(events == 2);
  }
}

TEST_CASE("conformance3d_same_input_same_hash") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    auto run = [&](int n) {
      auto p = build(b.name, pile());
      steps(*p, n);
      return p->state_hash();
    };
    const std::uint64_t a = run(240), c = run(240);
    CHECK(a == c);         // D0: same build, same input -> same bits
    CHECK(a != run(239));  // the hash covers the motion
  }
}

TEST_CASE("conformance3d_sync_follows_scene_edits") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    add_floor(s);
    const EntityId box = add_body(s, "Box", {0, 5, 0}, ColliderShape3::Box, 0.5f);
    auto p = build(b.name, s);
    CHECK(p->body_count() == 2);
    steps(*p, 10);
    const float falling = vel_of(*p, box).y;
    REQUIRE(falling < -0.5f);

    // Teleport by transform: the body moves there and keeps its velocity.
    s.find(box)->transform3->pos = {4, 8, -2};
    s.find(box)->transform3->rot = about_y(1.0);
    p->sync(s, {box});
    BodyState3 st;
    REQUIRE(p->body_state(box, st));
    CHECK(st.pos == vec3{4, 8, -2});
    CHECK(st.rot.y == doctest::Approx(std::sin(0.5)).epsilon(1e-4));
    CHECK(vel_of(*p, box).y == doctest::Approx(falling).epsilon(0.001));

    // Nothing changed: nothing happens, to the bit.
    p->write_back(s);
    const std::uint64_t before = p->state_hash();
    p->sync(s, {box});
    CHECK(p->state_hash() == before);

    // Edited data: a new body with the live velocity; an edited velocity counts itself.
    s.find(box)->collider3->half = {1, 1, 1};
    p->sync(s, {box});
    CHECK(vel_of(*p, box).y == doctest::Approx(falling).epsilon(0.001));
    CHECK(p->raycast({4, 20, -2}, {4, 0, -2}).point.y == doctest::Approx(9.0).epsilon(0.001));
    s.find(box)->body3->velocity = {0, 1, 0};
    p->sync(s, {box});
    CHECK(vel_of(*p, box).y == 1.0f);

    // New entity -> new body; component removed -> body gone; entity deleted -> body gone.
    const EntityId ball = add_body(s, "Ball", {-4, 5, 0}, ColliderShape3::Sphere, 0.3f);
    p->sync(s, {ball});
    CHECK(p->body_count() == 3);
    s.find(ball)->body3.reset();
    s.find(ball)->collider3.reset();
    p->sync(s, {ball});
    CHECK(p->body_count() == 2);
    s.destroy(box);
    p->sync(s, {box});
    CHECK(p->body_count() == 1);
    steps(*p, 5);
    for (const Contact3& c : p->touching()) CHECK((c.a != box && c.b != box));
  }
}

TEST_CASE("conformance3d_motion_roundtrip_and_kinematic") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId body = add_body(s, "Body", {0, 0, 0}, ColliderShape3::Sphere, 0.5f);
    const EntityId kin = add_body(s, "Lift", {10, 0, 0}, ColliderShape3::Box, 0.5f);
    s.find(kin)->body3->type = BodyType::Kinematic;
    s.find(kin)->body3->velocity = {0, 1, 0};
    s.find(kin)->body3->angular_velocity = {0, 1.5f, 0};
    auto p = build(b.name, s);

    REQUIRE(p->set_motion(body, {1.5f, -2, 0.5f}, {0.25f, 0, -0.5f}));
    vec3 v{}, w{};
    REQUIRE(p->motion(body, v, w));
    CHECK(v == vec3{1.5f, -2, 0.5f});
    CHECK(w == vec3{0.25f, 0, -0.5f});
    CHECK_FALSE(p->motion(9999, v, w));

    steps(*p, 60);  // kinematic: constant velocity, no gravity
    BodyState3 st;
    REQUIRE(p->body_state(kin, st));
    CHECK(st.pos.y == doctest::Approx(1.0).epsilon(0.001));
    CHECK(st.pos.x == 10.0f);
    CHECK(st.rot.y == doctest::Approx(std::sin(0.75)).epsilon(0.001));  // 1.5 rad about Y
  }
}

TEST_CASE("conformance3d_write_back_into_parent_space") {
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId holder = s.create("Holder");
    s.find(holder)->transform3 = Transform3D{{10, 0, 0}, about_y(1.57079633), {2, 2, 2}};
    const EntityId child = add_body(s, "Child", {0, 5, 1}, ColliderShape3::Sphere, 0.5f, 1.0f, holder);
    auto p = build(b.name, s);
    CHECK(pos_of(*p, child).x == doctest::Approx(12.0f));  // world space: Z of the holder points along X
    CHECK(pos_of(*p, child).y == doctest::Approx(10.0f));
    REQUIRE(p->set_motion(child, {0, 0, 0}, {0.5f, 1, 0}));
    steps(*p, 30);
    p->write_back(s);
    const Transform3D& local = *s.find(child)->transform3;
    CHECK(std::fabs(local.pos.x) < 1e-4f);  // written back relative to the parent
    CHECK(local.pos.z == doctest::Approx(1.0f).epsilon(1e-4));
    CHECK(local.pos.y < 5.0f);
    CHECK(local.scale == vec3{1, 1, 1});
    BodyState3 st;
    REQUIRE(p->body_state(child, st));
    const Transform3D w = s.world_transform3(child);
    CHECK(w.pos.x == doctest::Approx(st.pos.x).epsilon(1e-5));
    CHECK(w.pos.y == doctest::Approx(st.pos.y).epsilon(1e-5));
    const vec3 nose = quat_rotate(w.rot, {0, 0, 1}), body_nose = quat_rotate(st.rot, {0, 0, 1});
    CHECK(std::fabs(nose.x - body_nose.x) < 1e-5f);
    CHECK(std::fabs(nose.y - body_nose.y) < 1e-5f);
    CHECK(std::fabs(nose.z - body_nose.z) < 1e-5f);
    CHECK(s.find(holder)->transform3->pos.x == 10.0f);  // non-bodies untouched
  }
}

TEST_CASE("conformance3d_hostile_input_does_not_crash") {
  constexpr float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Scene s;
    const EntityId floor = add_floor(s);
    std::vector<EntityId> bad;
    const auto broken = [&](const char* name, const std::function<void(Entity&)>& edit) {
      const EntityId id = add_body(s, name, {0, 1, 0}, ColliderShape3::Box, 0.5f);
      edit(*s.find(id));
      bad.push_back(id);
    };
    broken("NaN", [&](Entity& e) { e.transform3->pos.x = nan; });
    broken("NaN turn", [&](Entity& e) { e.transform3->rot.w = nan; });
    broken("Far", [&](Entity& e) { e.transform3->pos.x = 2e9f; });
    broken("Huge", [&](Entity& e) { e.transform3->scale = {1e30f, 1e30f, 1e30f}; });
    broken("Infinite", [&](Entity& e) { e.collider3->half.y = inf; });
    broken("Flat box", [&](Entity& e) { e.collider3->half.y = 0; });
    broken("Point", [&](Entity& e) {
      e.collider3->shape = ColliderShape3::Sphere;
      e.collider3->radius = 0;
    });
    broken("No hull", [&](Entity& e) { e.collider3->shape = ColliderShape3::Hull; });
    broken("Flat hull", [&](Entity& e) {
      e.collider3->shape = ColliderShape3::Hull;
      e.collider3->points = {{0, 0, 0}, {1, 0, 0}, {0, 0, 1}, {1, 0, 1}};
    });
    const auto mesh = [](Entity& e, std::vector<int> indices) {
      e.collider3->shape = ColliderShape3::Mesh;
      e.collider3->points = {{0, 0, 0}, {0, 0, 1}, {1, 0, 0}};
      e.collider3->indices = std::move(indices);
    };
    broken("Dynamic mesh", [&](Entity& e) { mesh(e, {0, 1, 2}); });
    broken("Bad index", [&](Entity& e) { mesh(e, {0, 1, 3}), e.body3.reset(); });
    broken("Negative index", [&](Entity& e) { mesh(e, {0, 1, -1}), e.body3.reset(); });
    broken("Two indices", [&](Entity& e) { mesh(e, {0, 1}), e.body3.reset(); });
    broken("Line mesh", [&](Entity& e) { mesh(e, {0, 1, 1}), e.body3.reset(); });
    broken("NaN mesh", [&](Entity& e) {
      mesh(e, {0, 1, 2});
      e.collider3->points[1].y = nan;
      e.body3.reset();
    });
    const auto field = [](Entity& e, int columns, int rows, std::size_t n) {
      e.collider3->shape = ColliderShape3::HeightField;
      e.collider3->columns = columns;
      e.collider3->rows = rows;
      e.collider3->heights.assign(n, 0.0f);
      e.body3.reset();
    };
    broken("Short field", [&](Entity& e) { field(e, 3, 3, 8); });
    broken("Negative field", [&](Entity& e) { field(e, -2, -2, 4); });
    broken("Zero cell", [&](Entity& e) { field(e, 2, 2, 4), e.collider3->cell = 0; });
    broken("Uneven field", [&](Entity& e) { field(e, 2, 2, 4), e.transform3->scale = {1, 1, 2}; });
    broken("NaN field", [&](Entity& e) { field(e, 2, 2, 4), e.collider3->heights[2] = nan; });

    const EntityId good = add_body(s, "Good", {8, 2, 0}, ColliderShape3::Box, 0.5f);
    auto p = build(b.name, s);  // leaves the bad ones out
    CHECK(p->body_count() == 2);
    BodyState3 st;
    for (EntityId id : bad) {
      CAPTURE(s.find(id)->name);
      CHECK_FALSE(p->body_state(id, st));
      CHECK_FALSE(p->apply_impulse(id, {1, 0, 0}, nullptr));
    }
    std::vector<EntityId> all = bad;
    all.push_back(12345);
    all.push_back(kNoEntity);
    p->sync(s, all);
    CHECK(p->body_count() == 2);

    // Nonsense at run time leaves the world sound.
    p->raycast({nan, 0, 0}, {0, 0, 0});
    p->raycast({0, 0, 0}, {inf, 0, 0});
    CHECK_FALSE(p->raycast({8, 5, 0}, {8, 5, 0}).hit);
    p->apply_impulse(good, {nan, 0, 0}, nullptr);
    p->set_motion(good, {0, inf, 0}, {nan, 0, 0});
    p->step(nan);
    p->step(-1);
    p->step(0);
    steps(*p, 120);
    REQUIRE(p->body_state(good, st));
    CHECK(std::fabs(st.pos.y - 0.5f) < 0.02f);
    Mesh3 m;
    CHECK_FALSE(p->shape_mesh(-1, m));
    CHECK_FALSE(p->shape_mesh(1 << 30, m));

    // A good one that goes bad loses its body and gets it back.
    s.find(good)->transform3->pos.y = nan;
    p->sync(s, {good});
    CHECK_FALSE(p->body_state(good, st));
    s.find(good)->transform3->pos = {8, 2, 0};
    p->sync(s, {good});
    CHECK(p->body_state(good, st));
    CHECK(p->body_state(floor, st));
  }
}

TEST_CASE("conformance3d_children_follow_moving_parents") {
  for (const auto& info : backends()) {
    CAPTURE(info.name);
    Scene s;
    // Children get the SMALLER ids: created first, parented afterwards.
    const EntityId shield = add_collider(s, "Shield", {0, 1, 0}, {0.25f, 0.25f, 0.25f});  // collider only: a part
    const EntityId rider = add_body(s, "Rider", {0, 5, 0}, ColliderShape3::Sphere, 0.2f);
    s.find(rider)->body3->velocity = {0, 1, 0};
    const EntityId flag = add_collider(s, "Flag", {0, 2, 0}, {0.1f, 0.1f, 0.1f});  // a static body of its own
    s.find(flag)->body3 = RigidBody3D{};
    s.find(flag)->body3->type = BodyType::Static;
    const EntityId ship = s.create("Ship");  // kinematic parent without a collider
    s.find(ship)->transform3 = Transform3D{};
    s.find(ship)->body3 = RigidBody3D{};
    s.find(ship)->body3->type = BodyType::Kinematic;
    s.find(ship)->body3->velocity = {2, 0, 0};
    for (EntityId id : {shield, rider, flag}) REQUIRE(s.set_parent(id, ship));
    REQUIRE(shield < ship);

    auto p = build(info.name, s);
    CHECK(p->body_count() == 3);
    p->set_gravity({0, 0, 0});
    for (int i = 0; i < 60; ++i) {
      p->step(kDt);
      p->write_back(s);
      const Transform3D w = s.world_transform3(rider);
      const vec3 body = pos_of(*p, rider);  // same step, although its id is smaller than its parent's
      REQUIRE(std::fabs(w.pos.x - body.x) < 1e-4f);
      REQUIRE(std::fabs(w.pos.y - body.y) < 1e-4f);
    }
    const float ship_x = s.world_transform3(ship).pos.x;
    CHECK(ship_x == doctest::Approx(2.0f).epsilon(0.001));
    CHECK(std::fabs(pos_of(*p, rider).x) < 1e-3f);  // its own body, not carried
    for (const auto& [id, y] : {std::pair{shield, 1.0f}, std::pair{flag, 2.0f}}) {
      CAPTURE(id);
      CHECK(pos_of(*p, id).x == doctest::Approx(ship_x).epsilon(1e-4));
      const RayHit3 at_new = p->raycast({ship_x, y, 3}, {ship_x, y, -3});
      CHECK(at_new.entity == id);
      CHECK_FALSE(p->raycast({0, y, 3}, {0, y, -3}).hit);  // nothing left behind at the start
    }
  }
}

TEST_CASE("conformance3d_collider_only_children_are_parts_of_the_parent_body") {
  for (const auto& info : backends()) {
    CAPTURE(info.name);
    Scene s;
    const EntityId floor = add_floor(s);
    const EntityId hull = add_body(s, "Hull", {0, 3, 0}, ColliderShape3::Box, 0.25f, 2.0f);
    const EntityId foot = add_collider(s, "Foot", {0, -1, 0}, {1, 0.1f, 1}, hull);
    const Collider3D foot_collider = *s.find(foot)->collider3;
    auto p = build(info.name, s);
    CHECK(p->body_count() == 2);  // floor + one compound body

    // RigidBody3D.mass is the mass of the whole body, whatever shapes it carries.
    p->set_gravity({0, 0, 0});
    REQUIRE(p->apply_impulse(hull, {4, 0, 0}, nullptr));
    CHECK(vel_of(*p, hull).x == doctest::Approx(2.0).epsilon(0.001));  // 4 N*s / 2 kg
    REQUIRE(p->set_motion(hull, {0, 0, 0}, {0, 0, 0}));
    p->set_gravity({0, -9.8f, 0});

    bool foot_touched = false, hull_touched = false;
    for (int i = 0; i < 300; ++i) {
      p->step(kDt);
      p->write_back(s);
      for (const Contact3& c : p->take_contacts()) {
        const std::set<EntityId> pair{c.a, c.b};
        foot_touched = foot_touched || pair == std::set<EntityId>{foot, floor};
        hull_touched = hull_touched || pair == std::set<EntityId>{hull, floor};
      }
      const vec3 shown = s.world_transform3(foot).pos, real = pos_of(*p, foot);
      REQUIRE(std::fabs(shown.x - real.x) < 1e-4f);
      REQUIRE(std::fabs(shown.y - real.y) < 1e-4f);
    }
    CHECK(foot_touched);        // contacts name the child whose collider touched
    CHECK_FALSE(hull_touched);  // the hull stands on its foot
    CHECK(pos_of(*p, hull).y == doctest::Approx(1.1).epsilon(0.01));  // foot half height 0.1 + 1.0 offset
    CHECK(p->raycast({0.8f, 3, 0}, {0.8f, -3, 0}).entity == foot);

    // Taking the child's collider away drops the hull onto the floor.
    s.find(foot)->collider3.reset();
    p->sync(s, {foot});
    CHECK(p->body_count() == 2);
    BodyState3 st;
    CHECK_FALSE(p->body_state(foot, st));
    steps(*p, 200);
    CHECK(pos_of(*p, hull).y == doctest::Approx(0.25).epsilon(0.03));

    // A child that gets its own RigidBody3D becomes a body of its own.
    s.find(foot)->collider3 = foot_collider;
    s.find(foot)->body3 = RigidBody3D{};
    p->write_back(s);
    p->sync(s, {foot});
    CHECK(p->body_count() == 3);
  }
}

TEST_CASE("conformance3d_clone_is_an_exact_independent_copy") {
  for (const auto& info : backends()) {
    CAPTURE(info.name);
    Scene s = pile();
    auto p = build(info.name, s);
    steps(*p, 40);  // mid-collision: the hard case
    auto copy = p->clone();
    if (!copy) {
      MESSAGE("backend cannot clone itself");
      continue;
    }
    p->take_contacts();
    copy->take_contacts();
    const std::uint64_t before = p->state_hash();
    CHECK(copy->state_hash() == before);
    steps(*copy, 100);
    CHECK(p->state_hash() == before);  // the original was not disturbed
    steps(*p, 100);
    CHECK(p->state_hash() == copy->state_hash());  // same bits, solver state included
    const auto a = p->take_contacts(), c = copy->take_contacts();
    REQUIRE(a.size() == c.size());
    CHECK_FALSE(a.empty());
    for (std::size_t i = 0; i < a.size(); ++i) CHECK((a[i].a == c[i].a && a[i].b == c[i].b));
  }
}

TEST_CASE("conformance3d_shapes_are_enough_to_draw_the_world") {
  // Volume by the divergence theorem: right only if the triangles are closed and face outwards.
  const auto volume = [](const Mesh3& m) {
    double v = 0;
    for (std::size_t i = 0; i + 2 < m.triangles.size(); i += 3) {
      const vec3 a = m.points[m.triangles[i]], b = m.points[m.triangles[i + 1]], c = m.points[m.triangles[i + 2]];
      v += (double(a.x) * (double(b.y) * c.z - double(b.z) * c.y) + double(a.y) * (double(b.z) * c.x - double(b.x) * c.z) +
            double(a.z) * (double(b.x) * c.y - double(b.y) * c.x)) / 6;
    }
    return v;
  };
  for (const auto& info : backends()) {
    CAPTURE(info.name);
    Scene s;
    const EntityId box = add_body(s, "Box", {1, 2, 3}, ColliderShape3::Box, 0.5f);
    s.find(box)->transform3->scale = {1, 2, 4};
    const EntityId pill = add_body(s, "Pill", {5, 0, 0}, ColliderShape3::Capsule, 0.25f);
    const EntityId can = add_body(s, "Can", {8, 0, 0}, ColliderShape3::Cylinder, 0.5f);
    // A closed tetrahedron as a mesh, mirrored by its scale: it must not turn inside out.
    const EntityId mesh = add_collider(s, "Mesh", {-5, 0, 0}, {});
    s.find(mesh)->collider3->shape = ColliderShape3::Mesh;
    s.find(mesh)->collider3->points = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    s.find(mesh)->collider3->indices = {0, 2, 1, 0, 1, 3, 0, 3, 2, 1, 2, 3};
    s.find(mesh)->transform3->scale = {-2, 1, 1};
    const EntityId field = add_collider(s, "Field", {0, -5, 0}, {});
    s.find(field)->collider3->shape = ColliderShape3::HeightField;
    s.find(field)->collider3->columns = 4;
    s.find(field)->collider3->rows = 3;
    s.find(field)->collider3->heights.assign(12, 0.25f);
    auto p = build(info.name, s);

    std::map<EntityId, Shape3> by_id;
    for (const Shape3& sh : p->shapes()) {
      CHECK_FALSE(sh.piece);
      CHECK(by_id.emplace(sh.entity, sh).second);
    }
    REQUIRE(by_id.size() == 5);
    CHECK(by_id[box].kind == Shape3::Box);
    CHECK(by_id[box].half == vec3{0.5f, 1, 2});
    CHECK(by_id[box].pos == vec3{1, 2, 3});
    CHECK(by_id[pill].kind == Shape3::Capsule);
    CHECK(by_id[pill].half_height == 0.25f);
    CHECK(by_id[pill].radius == 0.25f);
    Mesh3 m;
    REQUIRE(p->shape_mesh(by_id[can].handle, m));
    CHECK(volume(m) == doctest::Approx(3.14159265 * 0.25).epsilon(0.03));  // pi r^2 h, a prism of 20 sides or so
    REQUIRE(p->shape_mesh(by_id[mesh].handle, m));
    CHECK(volume(m) == doctest::Approx(2.0 / 6.0).epsilon(1e-4));
    REQUIRE(p->shape_mesh(by_id[field].handle, m));
    CHECK(m.triangles.size() == 3 * 2 * 3 * 2);
    for (const vec3& v : m.points) CHECK(v.y == 0.25f);
  }
}

TEST_CASE("conformance3d_commands_undo_and_redo_keep_the_world_in_step") {
  // Every edit through the registry must leave the world as if it had been built from the scene.
  for (const auto& b : backends()) {
    CAPTURE(b.name);
    Registry reg;
    register_builtin_commands(reg);
    Journal journal(reg);
    Scene s;
    Project project;
    add_floor(s);
    const EntityId old = add_body(s, "Old", {3, 5, 0}, ColliderShape3::Box, 0.5f);
    auto p = build(b.name, s);
    Context ctx;
    ctx.registry = &reg;
    ctx.journal = &journal;
    ctx.scene = &s;
    ctx.project = &project;
    ctx.physics3d = p.get();
    journal.bind(ctx);
    const auto call = [&](const char* name, nlohmann::json params) {
      Result r = reg.call(ctx, name, params, Author::Agent);
      REQUIRE_MESSAGE(r.ok, r.error_text);
      return r.value;
    };
    const auto matches = [&] {
      auto fresh = build(b.name, s);
      CHECK(p->body_count() == fresh->body_count());
      for (const auto& [id, e] : s.entities()) {
        CAPTURE(id);
        BodyState3 x, y;
        const bool has = fresh->body_state(id, y);
        CHECK(p->body_state(id, x) == has);
        if (has) {
          CHECK(std::fabs(x.pos.x - y.pos.x) + std::fabs(x.pos.y - y.pos.y) + std::fabs(x.pos.z - y.pos.z) < 1e-5f);
          CHECK(std::fabs(x.rot.x * y.rot.x + x.rot.y * y.rot.y + x.rot.z * y.rot.z + x.rot.w * y.rot.w) > 0.99999f);
        }
      }
    };

    const EntityId id = call("scene.create_entity",
                             {{"name", "Box"},
                              {"components", {{"Transform3D", {{"pos", {0, 5, 0}}}},
                                              {"RigidBody3D", {{"type", "dynamic"}, {"mass", 2}}},
                                              {"Collider3D", {{"shape", "box"}, {"half", {0.5, 0.5, 0.5}}}}}}})["id"]
                            .get<EntityId>();
    CHECK(p->body_count() == 3);
    matches();
    call("scene.set", {{"id", id}, {"components", {{"Transform3D", {{"pos", {1, 7, 2}}}}}}});
    CHECK(pos_of(*p, id).y == doctest::Approx(7.0f));
    call("journal.undo", nlohmann::json::object());
    CHECK(pos_of(*p, id).y == doctest::Approx(5.0f));
    call("journal.redo", nlohmann::json::object());
    CHECK(pos_of(*p, id).y == doctest::Approx(7.0f));
    matches();

    // a deleted entity comes back as the same body, and goes again
    call("scene.delete_entity", {{"id", old}});
    CHECK(p->body_count() == 2);
    call("journal.undo", nlohmann::json::object());
    CHECK(p->body_count() == 3);
    matches();
    call("journal.redo", nlohmann::json::object());
    CHECK(p->body_count() == 2);
    call("journal.undo", nlohmann::json::object());

    // mass through the scene: the impulse shows it, before and after undo
    call("scene.set", {{"id", id}, {"components", {{"RigidBody3D", {{"mass", 4}}}}}});
    CHECK(call("physics3d.apply_impulse", {{"id", id}, {"impulse", {4, 0, 0}}})["velocity"][0].get<double>() == doctest::Approx(1.0));
    call("journal.undo", nlohmann::json::object());
    CHECK(call("physics3d.apply_impulse", {{"id", id}, {"impulse", {4, 0, 0}}})["velocity"][0].get<double>() == doctest::Approx(3.0));

    // undo while everything moves
    for (int i = 0; i < 90; ++i) {
      p->step(kDt);
      p->write_back(s);
      if (i == 30) call("scene.set", {{"id", id}, {"components", {{"Collider3D", nullptr}}}});
      if (i == 45) call("journal.undo", nlohmann::json::object());
      if (i == 60) call("scene.delete_entity", {{"id", id}});
      if (i == 70) call("journal.undo", nlohmann::json::object());
    }
    matches();

    CHECK(call("physics3d.set_gravity", {{"gravity", {0, -1.6, 0}}})["previous"][1].get<double>() == doctest::Approx(-9.8));
    call("journal.undo", nlohmann::json::object());
    CHECK(call("physics3d.get_gravity", nlohmann::json::object())["gravity"][1].get<double>() == doctest::Approx(-9.8));
    CHECK(call("physics3d.info", nlohmann::json::object())["backend"] == b.name);
    CHECK(call("physics3d.raycast", {{"from", {3, 9, 0}}, {"to", {3, -9, 0}}})["id"].get<EntityId>() == old);
    CHECK(reg.call(ctx, "physics3d.apply_impulse", {{"id", 9999}, {"impulse", {1, 0, 0}}}, Author::Agent).error_code == "NotFound");
    ctx.physics3d = nullptr;
    CHECK(reg.call(ctx, "physics3d.get_gravity", nlohmann::json::object(), Author::Agent).error_code == "NoPhysics");
    CHECK(call("physics3d.info", nlohmann::json::object())["running"] == false);
  }
}
