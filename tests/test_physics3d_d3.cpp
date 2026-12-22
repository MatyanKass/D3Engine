// What the D3 Physics backend adds to the common 3D contract, through the physics3d.* commands:
// joints, ropes, cloth, soft bodies, vehicles, characters, breakable and burning things, water,
// quality, properties. Checked against formulas where there is one.
#include <doctest/doctest.h>

#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>

#include "commands/builtin.h"
#include "commands/journal.h"
#include "commands/registry.h"
#include "core/quat.h"
#include "physics3d/physics_d3.h"
#include "scene/project.h"
#include "scene/scene.h"

using namespace d3;
using nlohmann::json;

namespace {

constexpr double kDt = 1.0 / 60.0;
constexpr float kG = 9.8f;

struct World3 {
  Registry reg;
  Journal journal{reg};
  Scene scene;
  Project project;
  Context ctx;
  std::unique_ptr<IPhysics3D> p = make_physics3d_d3();
  std::vector<Contact3> contacts;

  World3() {
    register_builtin_commands(reg);
    ctx.registry = &reg;
    ctx.journal = &journal;
    ctx.scene = &scene;
    ctx.project = &project;
    ctx.physics3d = p.get();
    journal.bind(ctx);
  }
  Result call(const std::string& name, json params = json::object()) { return reg.call(ctx, name, params, Author::Agent); }
  json ok(const std::string& name, json params = json::object()) {
    const Result r = call(name, params);
    REQUIRE_MESSAGE(r.ok, name << ": " << r.error_code << ": " << r.error_text);
    return r.value;
  }
  std::string refused(const std::string& name, json params) {
    const Result r = call(name, params);
    CHECK_MESSAGE(!r.ok, name << " accepted " << params.dump());
    return r.error_code;
  }
  EntityId add(const char* name, vec3 pos, json collider, const char* type = nullptr, double mass = 0, json more = json::object()) {
    json c{{"Transform3D", {{"pos", {pos.x, pos.y, pos.z}}}}};
    if (!collider.is_null()) c["Collider3D"] = collider;
    if (type) {
      c["RigidBody3D"] = more;
      c["RigidBody3D"]["type"] = type;
      if (mass > 0) c["RigidBody3D"]["mass"] = mass;
    }
    return ok("scene.create_entity", {{"name", name}, {"components", c}})["id"].get<EntityId>();
  }
  EntityId floor(float half = 100) { return add("Floor", {0, -0.5f, 0}, {{"shape", "box"}, {"half", {half, 0.5, half}}}); }
  void run(int n) {
    for (int i = 0; i < n; ++i) {
      p->step(kDt);
      p->write_back(scene);
      for (const Contact3& c : p->take_contacts()) contacts.push_back(c);
    }
  }
  vec3 at(EntityId id) const { return scene.world_transform3(id).pos; }
  vec3 vel(EntityId id) const {
    vec3 v{}, w{};
    REQUIRE(p->motion(id, v, w));
    return v;
  }
};

const json kCube = {{"shape", "box"}, {"half", {0.5, 0.5, 0.5}}};
float len(vec3 v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

int count(const std::vector<Shape3>& all, EntityId id, bool piece) {
  int n = 0;
  for (const Shape3& s : all) n += s.entity == id && s.piece == piece;
  return n;
}

}  // namespace

TEST_CASE("d3_3d_joints_hold_and_follow_edits") {
  World3 w;
  // a pendulum on a 2 m rod: period 2 pi sqrt(L / g), one part in 1600 more for this swing
  const EntityId bob = w.add("Bob", {0.4f, 8, 0}, {{"shape", "sphere"}, {"radius", 0.05}}, "dynamic", 1);
  const float length = std::sqrt(0.16f + 4.0f);
  w.ok("physics3d.joint_add", {{"kind", "distance"}, {"a", bob}, {"anchor_b", {0, 10, 0}}});
  int crossings = 0, first = 0, last = 0;
  float before = w.at(bob).x;
  for (int i = 0; i < 600; ++i) {
    w.run(1);
    const float x = w.at(bob).x;
    if ((x < 0) != (before < 0)) {
      if (!crossings++) first = i;
      last = i;
    }
    before = x;
  }
  REQUIRE(crossings > 4);
  const double period = 2.0 * (last - first) * kDt / (crossings - 1);
  CHECK(period == doctest::Approx(2 * 3.14159265 * std::sqrt(double(length) / kG)).epsilon(0.01));
  CHECK(len({w.at(bob).x, w.at(bob).y - 10, w.at(bob).z}) == doctest::Approx(length).epsilon(0.005));

  // a door between limits, driven by a motor; b is turned, so the frames matter
  const EntityId post = w.ok("scene.create_entity", {{"name", "Post"}, {"components", {{"Transform3D", {{"pos", {10, 1, 0}}, {"rot", {0, 0.70710678, 0, 0.70710678}}}}, {"Collider3D", {{"shape", "box"}, {"half", {0.1, 1, 0.1}}}}}}})["id"].get<EntityId>();
  const EntityId door = w.add("Door", {11, 1, 0}, {{"shape", "box"}, {"half", {0.8, 0.9, 0.05}}}, "dynamic", 20);
  const int hinge = w.ok("physics3d.joint_add", {{"kind", "hinge"}, {"a", door}, {"b", post}, {"anchor", {10.15, 1, 0}}, {"axis", {0, 1, 0}},
                                                 {"limits", {-0.2, 1.0}}, {"motor_speed", 2.0}, {"motor_force", 200.0}})["joint"].get<int>();
  const auto joint = [&](int handle) {
    const json all = w.ok("physics3d.extras")["joints"];
    for (const json& j : all)
      if (j["joint"] == handle) return j;
    return json();
  };
  const auto angle = [&] { return joint(hinge)["position"].get<double>(); };
  w.run(120);
  CHECK(angle() == doctest::Approx(1.0).epsilon(0.03));
  const vec3 open = w.at(door);  // 0.85 m from the hinge, turned by 1 rad about +Y: x forward, z to the back
  CHECK(open.x == doctest::Approx(10.15 + 0.85 * std::cos(1.0)).epsilon(0.005));
  CHECK(open.z == doctest::Approx(-0.85 * std::sin(1.0)).epsilon(0.05));

  // an edit makes the body anew: the joint, its zero and its limits stay
  w.ok("scene.set", {{"id", door}, {"components", {{"RigidBody3D", {{"mass", 30}}}}}});
  CHECK(joint(hinge)["active"] == true);
  w.run(120);
  CHECK(angle() == doctest::Approx(1.0).epsilon(0.03));
  CHECK(len({w.at(door).x - open.x, w.at(door).y - open.y, w.at(door).z - open.z}) < 0.05f);

  // deleting a side and bringing it back brings the joint back
  w.ok("scene.delete_entity", {{"id", post}});
  CHECK(joint(hinge)["active"] == false);
  w.ok("journal.undo");
  CHECK(joint(hinge)["active"] == true);
  w.run(60);
  CHECK(angle() == doctest::Approx(1.0).epsilon(0.03));

  // a joint tears above its load and is gone; one that may carry more holds
  const EntityId heavy = w.add("Heavy", {20, 5, 0}, kCube, "dynamic", 100);
  const EntityId light = w.add("Light", {25, 5, 0}, kCube, "dynamic", 100);
  const int weak = w.ok("physics3d.joint_add", {{"kind", "weld"}, {"a", heavy}, {"break_force", 500.0}})["joint"].get<int>();
  const int strong = w.ok("physics3d.joint_add", {{"kind", "weld"}, {"a", light}, {"break_force", 2000.0}})["joint"].get<int>();
  w.run(30);
  CHECK(w.at(heavy).y < 4.5f);
  CHECK(w.at(light).y == doctest::Approx(5.0).epsilon(0.001));
  w.ok("scene.set", {{"id", heavy}, {"name", "Fallen"}});
  CHECK(joint(weak).is_null());
  w.ok("physics3d.joint_remove", {{"joint", strong}});
  w.run(30);
  CHECK(w.at(light).y < 4.5f);

  CHECK(w.refused("physics3d.joint_add", {{"kind", "ball"}, {"a", 999}}) == "NotFound");
  CHECK(w.refused("physics3d.joint_add", {{"kind", "ball"}, {"a", bob}, {"b", bob}}) == "InvalidParams");
  CHECK(w.refused("physics3d.joint_add", {{"kind", "ball"}, {"a", bob}, {"limits", {0, 1}}}) == "InvalidParams");
  CHECK(w.refused("physics3d.joint_add", {{"kind", "hinge"}, {"a", bob}, {"axis", {0, 0, 0}}}) == "InvalidParams");
  CHECK(w.refused("physics3d.joint_add", {{"kind", "hinge"}, {"a", bob}, {"limits", {1, 0}}}) == "InvalidParams");
  CHECK(w.refused("physics3d.joint_remove", {{"joint", 77}}) == "NotFound");
}

TEST_CASE("d3_3d_ropes_cloth_and_soft_bodies") {
  World3 w;
  w.floor();
  // a rope carries a box: the box hangs one length below the end
  const EntityId box = w.add("Box", {0, 7.5f, 0}, kCube, "dynamic", 10);
  const int rope = w.ok("physics3d.rope_add", {{"from", {0, 10, 0}}, {"to", {0, 8, 0}}, {"attach_last", box}})["rope"].get<int>();
  w.run(180);
  CHECK(w.at(box).y == doctest::Approx(7.5).epsilon(0.01));
  // the box is made anew by an edit and still hangs
  w.ok("scene.set", {{"id", box}, {"components", {{"RigidBody3D", {{"mass", 20}}}}}});
  w.run(120);
  CHECK(w.at(box).y == doctest::Approx(7.5).epsilon(0.02));
  w.ok("physics3d.rope_detach", {{"rope", rope}, {"end", "last"}});
  w.run(120);
  CHECK(w.at(box).y == doctest::Approx(0.5).epsilon(0.02));
  CHECK(w.refused("physics3d.rope_detach", {{"rope", rope}, {"end", "last"}}) == "InvalidParams");

  // a sheet held at its border catches a ball
  const double flat = 0.70710678;
  w.ok("physics3d.cloth_add", {{"at", {10, 3, 0}}, {"rot", {-flat, 0, 0, flat}}, {"width", 3}, {"height", 3}, {"pin", "border"}});
  const EntityId ball = w.add("Ball", {10, 4, 0}, {{"shape", "sphere"}, {"radius", 0.3}}, "dynamic", 1);
  w.run(300);
  CHECK(w.at(ball).y > 2.0f);
  CHECK(w.at(ball).y < 3.5f);

  // jelly on the floor: about as high as it was made, and it carries its weight
  w.ok("physics3d.soft_add", {{"at", {20, 0.6, 0}}, {"half", {0.5, 0.5, 0.5}}, {"density", 100}});
  w.ok("physics3d.soft_add", {{"at", {25, 1, 0}}, {"shape", "ball"}, {"radius", 0.5}, {"density", 100}});
  w.run(180);
  std::vector<Surface3> soft;
  w.p->surfaces(soft);
  REQUIRE(soft.size() == 4);
  CHECK(soft[0].kind == "rope");
  CHECK(soft[0].handle == rope);
  CHECK(soft[0].indices.size() == 2 * (soft[0].points.size() - 1));
  CHECK(soft[1].kind == "cloth");
  CHECK(soft[1].points.size() == 17 * 17);
  for (int k : {2, 3}) {
    CAPTURE(k);
    CHECK(soft[k].kind == "soft");
    CHECK(soft[k].indices.size() % 3 == 0);
    float lo = 1e9f, hi = -1e9f;
    for (const vec3& q : soft[k].points) lo = std::min(lo, q.y), hi = std::max(hi, q.y);
    CHECK(lo > -0.02f);
    CHECK(lo < 0.1f);
    CHECK(hi - lo == doctest::Approx(1.0).epsilon(0.1));
  }
  for (const Surface3& s : soft)
    for (std::uint32_t i : s.indices) REQUIRE(i < s.points.size());
  CHECK(w.ok("physics3d.extras_clear")["removed"] == 4);
  w.p->surfaces(soft);
  CHECK(soft.empty());
  w.run(120);
  CHECK(w.at(ball).y == doctest::Approx(0.3).epsilon(0.05));  // nothing holds it any more
  CHECK(w.refused("physics3d.rope_add", {{"from", {0, 5, 0}}, {"to", {1, 5, 0}}, {"attach_last", 999}}) == "NotFound");
  CHECK(w.refused("physics3d.cloth_add", {{"at", {0, 5, 0}}, {"width", 1}, {"height", 1}, {"nx", 128}, {"ny", 128}, {"attach", 999}}) == "NotFound");
  for (int i = 0; i < 1; ++i) w.ok("physics3d.cloth_add", {{"at", {0, 5, 0}}, {"width", 1}, {"height", 1}, {"nx", 128}, {"ny", 128}});
  CHECK(w.refused("physics3d.cloth_add", {{"at", {0, 5, 0}}, {"width", 1}, {"height", 1}, {"nx", 128}, {"ny", 128}}) == "LimitReached");
}

TEST_CASE("d3_3d_vehicle_drives_steers_and_survives_edits") {
  World3 w;
  w.floor(500);
  const EntityId car = w.add("Car", {0, 0, 0}, nullptr, "dynamic");
  const json made = w.ok("physics3d.vehicle_add", {{"id", car}, {"preset", "arcade"}});
  const double mass = made["mass"].get<double>();
  CHECK(mass > 500);
  w.run(120);
  // it stands where it was put, and the wheels carry exactly its weight
  CHECK(std::fabs(w.at(car).y) < 0.05f);
  double load = 0;
  const json stands = w.ok("physics3d.vehicle_drive", {{"id", car}});
  for (const json& wheel : stands["wheels"]) load += wheel["load"].get<double>();
  CHECK(load == doctest::Approx(mass * kG).epsilon(0.02));
  // a renderer gets the boxes of the body and the wheels, not the ballast
  int boxes = 0, wheels = 0;
  for (const Shape3& s : w.p->shapes()) {
    if (s.entity != car) continue;
    CHECK_FALSE(s.piece);
    boxes += s.kind == Shape3::Box;
    if (s.kind != Shape3::Cylinder) continue;
    ++wheels;
    CHECK(s.pos.y == doctest::Approx(s.radius).epsilon(0.1));  // stands on the floor
    CHECK(std::fabs(std::fabs(quat_rotate(s.rot, {0, 1, 0}).x) - 1.0f) < 0.01f);  // the axle is across
  }
  CHECK(boxes == 2);
  CHECK(wheels == 4);

  w.ok("physics3d.vehicle_drive", {{"id", car}, {"throttle", 1}});
  w.run(180);
  const json fast = w.ok("physics3d.vehicle_drive", {{"id", car}});
  CHECK(fast["speed"].get<double>() > 8);
  CHECK(w.vel(car).z == doctest::Approx(fast["speed"].get<double>()).epsilon(0.05));  // +Z is forward
  CHECK(std::fabs(w.at(car).x) < 0.1f);
  // steer to the right (-X): it stays on the throttle it had
  w.ok("physics3d.vehicle_drive", {{"id", car}, {"steer", 0.5}});
  w.run(60);
  CHECK(w.at(car).x < -0.5f);

  // an edit of the body keeps the vehicle, its controls and its speed
  const float speed = len(w.vel(car));
  w.ok("scene.set", {{"id", car}, {"components", {{"RigidBody3D", {{"mass", 900}}}}}});
  CHECK(len(w.vel(car)) == doctest::Approx(speed).epsilon(0.01));
  w.run(30);
  CHECK(len(w.vel(car)) > 0.9f * speed);
  w.ok("physics3d.vehicle_drive", {{"id", car}, {"throttle", 0}, {"brake", 1}, {"steer", 0}});
  w.run(20);
  CHECK(len(w.vel(car)) < 0.8f * speed);

  // on a body of its own, with the origin in the middle of the box, 0.6 m above the ground
  const EntityId own = w.add("Own", {30, 0.6f, 0}, {{"shape", "box"}, {"half", {0.9, 0.3, 2}}}, "dynamic", 1000);
  w.ok("physics3d.vehicle_add", {{"id", own}, {"preset", "truck"}, {"ground", 0.6}});
  w.run(120);
  CHECK(w.at(own).y == doctest::Approx(0.6).epsilon(0.1));

  w.ok("physics3d.extension_remove", {{"kind", "vehicle"}, {"id", own}});
  CHECK(w.refused("physics3d.vehicle_drive", {{"id", own}}) == "NotFound");
  w.run(120);
  CHECK(w.at(own).y == doctest::Approx(0.3).epsilon(0.05));  // the box lies on the floor
  CHECK(w.refused("physics3d.vehicle_add", {{"id", 1}}) == "NotFound");  // the floor
}

TEST_CASE("d3_3d_character_walks_jumps_and_meets_triggers") {
  World3 w;
  w.floor();
  const EntityId who = w.add("Player", {0, 0, 0}, nullptr);
  const EntityId zone = w.add("Zone", {0, 1, 8}, {{"shape", "box"}, {"half", {1, 1, 1}}, {"sensor", true}});
  w.add("Step", {0, 0.1f, 14}, {{"shape", "box"}, {"half", {2, 0.1, 2}}});
  w.ok("physics3d.character_add", {{"id", who}, {"speed", 4}, {"jump_height", 1.1}});
  w.run(30);
  json s = w.ok("physics3d.character_move", {{"id", who}, {"move", {0, 0, 1}}});
  CHECK(s["mode"] == "ground");
  CHECK(std::fabs(w.at(who).y) < 0.02f);
  w.run(30);  // up to speed
  const float z0 = w.at(who).z;
  w.run(60);
  CHECK(w.at(who).z - z0 == doctest::Approx(4.0).epsilon(0.02));
  w.run(100);  // on through the zone and up the step
  CHECK(w.at(who).y == doctest::Approx(0.2).epsilon(0.1));
  int entered = 0;
  for (const Contact3& c : w.contacts) entered += c.sensor && c.a == std::min(who, zone) && c.b == std::max(who, zone);
  CHECK(entered == 1);
  const RayHit3 seen = w.p->raycast({w.at(who).x + 5, 1.2f, w.at(who).z}, {w.at(who).x - 5, 1.2f, w.at(who).z});
  CHECK(seen.entity == who);
  int capsules = 0;
  for (const Shape3& q : w.p->shapes())
    if (q.entity == who) {
      ++capsules;
      CHECK(q.kind == Shape3::Capsule);
      CHECK_FALSE(q.piece);
    }
  CHECK(capsules == 1);

  // a jump of 1.1 m
  w.ok("physics3d.character_move", {{"id", who}, {"move", {0, 0, 0}}});
  w.ok("scene.set", {{"id", who}, {"components", {{"Transform3D", {{"pos", {20, 0, 0}}}}}}});  // teleport
  w.run(30);
  CHECK(w.at(who).x == doctest::Approx(20.0).epsilon(0.001));
  w.ok("physics3d.character_move", {{"id", who}, {"jump", true}});
  float top = 0;
  for (int i = 0; i < 90; ++i) {
    w.run(1);
    top = std::max(top, w.at(who).y);
  }
  CHECK(top == doctest::Approx(1.1).epsilon(0.05));
  CHECK(std::fabs(w.at(who).y) < 0.02f);

  // the scene may turn it; the world leaves that alone
  w.ok("scene.set", {{"id", who}, {"components", {{"Transform3D", {{"rot", {0, 0.70710678, 0, 0.70710678}}}}}}});
  w.run(5);
  CHECK(w.scene.find(who)->transform3->rot.y == doctest::Approx(0.70710678));

  w.ok("physics3d.apply_impulse", {{"id", who}, {"impulse", {0, 75 * 5, 0}}});  // 75 kg: 5 m/s up
  CHECK(w.vel(who).y == doctest::Approx(5.0).epsilon(0.05));
  // deleted and undone: the character is back
  w.ok("scene.delete_entity", {{"id", who}});
  CHECK(w.refused("physics3d.character_move", {{"id", who}}) == "NotFound");
  w.ok("journal.undo");
  w.run(60);
  CHECK(w.ok("physics3d.character_move", {{"id", who}})["mode"] == "ground");
  CHECK(w.refused("physics3d.character_add", {{"id", zone}}) == "InvalidParams");
  CHECK(w.refused("physics3d.character_add", {{"id", 999}}) == "NotFound");
  CHECK(w.refused("physics3d.character_add", {{"id", who}, {"height", 0.5}, {"radius", 1}}) == "InvalidParams");
}

TEST_CASE("d3_3d_things_break_and_become_whole_again") {
  World3 w;
  w.floor();
  const EntityId pane = w.add("Pane", {0, 1, 0}, {{"shape", "box"}, {"half", {1, 1, 0.02}}, {"density", 2500}});
  CHECK(w.ok("physics3d.breakable_set", {{"id", pane}, {"material", "glass"}})["pieces"] == 1);
  w.run(60);
  CHECK(count(w.p->shapes(), pane, true) == 0);  // it stands
  const EntityId ball = w.add("Ball", {0, 1, 3}, {{"shape", "sphere"}, {"radius", 0.15}}, "dynamic", 10, {{"velocity", {0, 0, -20}}, {"gravity_scale", 0}});
  w.run(60);
  CHECK(w.at(ball).z < -0.5f);  // it went through
  const int loose = count(w.p->shapes(), pane, true);
  CHECK(loose > 3);
  json b = w.ok("physics3d.extras")["breakables"][0];
  CHECK(b["whole"] == false);
  CHECK(b["loose_pieces"].get<int>() > 3);
  int touched = 0;
  for (const Contact3& c : w.contacts) touched += (c.a == pane && c.b == ball) || (c.a == ball && c.b == pane);
  CHECK(touched >= 1);  // the pane, and once more when it meets a piece after it
  CHECK(touched <= 2);
  // set again: whole, and the pieces are gone
  w.ok("physics3d.breakable_set", {{"id", pane}, {"material", "glass"}});
  CHECK(count(w.p->shapes(), pane, true) == 0);
  CHECK(count(w.p->shapes(), pane, false) == 1);

  // a wall of bricks fills the same box, stands, and a charge brings it down
  const EntityId wall = w.add("Wall", {10, 1, 0}, {{"shape", "box"}, {"half", {2, 1, 0.12}}, {"density", 1800}});
  CHECK(w.ok("physics3d.breakable_set", {{"id", wall}, {"brick", {0.25, 0.125, 0.12}}})["pieces"].get<int>() == 4 * 8 + 4 * 9);
  float lo = 1e9f, hi = -1e9f, left = 1e9f, right = -1e9f, volume = 0;
  for (const Shape3& s : w.p->shapes()) {
    if (s.entity != wall) continue;
    lo = std::min(lo, s.pos.y - s.half.y), hi = std::max(hi, s.pos.y + s.half.y);
    left = std::min(left, s.pos.x - s.half.x), right = std::max(right, s.pos.x + s.half.x);
    volume += 8 * s.half.x * s.half.y * s.half.z;
  }
  CHECK(std::fabs(lo) < 1e-4f);
  CHECK(hi == doctest::Approx(2.0));
  CHECK(left == doctest::Approx(8.0));
  CHECK(right == doctest::Approx(12.0));
  CHECK(volume == doctest::Approx(8 * 2 * 1 * 0.12).epsilon(0.001));
  w.run(120);
  CHECK(count(w.p->shapes(), wall, true) == 0);
  w.ok("physics3d.explode", {{"at", {10, 1, 1}}, {"joules", 5e6}});
  w.run(120);
  CHECK(count(w.p->shapes(), wall, true) > 10);
  // deleting the entity takes the rubble along; undo brings a whole wall
  w.ok("scene.delete_entity", {{"id", wall}});
  CHECK(count(w.p->shapes(), wall, true) + count(w.p->shapes(), wall, false) == 0);
  w.ok("journal.undo");
  CHECK(count(w.p->shapes(), wall, false) == 4 * 8 + 4 * 9);
  CHECK(w.p->raycast({10, 1, 5}, {10, 1, -5}).entity == wall);
  w.ok("physics3d.extension_remove", {{"kind", "breakable"}, {"id", wall}});
  CHECK(count(w.p->shapes(), wall, false) == 1);

  const EntityId ground = w.add("Ground", {50, 0, 0}, {{"shape", "heightfield"}, {"columns", 2}, {"rows", 2}, {"cell", 1}, {"heights", {0, 0, 0, 0}}});
  CHECK(w.refused("physics3d.breakable_set", {{"id", ground}}) == "InvalidParams");
  CHECK(w.refused("physics3d.breakable_set", {{"id", ball}, {"brick", {0.1, 0.1, 0.1}}}) == "InvalidParams");
  CHECK(w.p->motion(ball, *std::make_unique<vec3>(), *std::make_unique<vec3>()));  // the refusal left it as it was
}

TEST_CASE("d3_3d_water_carries_by_density") {
  World3 w;
  // a pool 8 x 8 m, 2 m deep, its bottom at -2
  w.add("Bottom", {0, -2.5f, 0}, {{"shape", "box"}, {"half", {4, 0.5, 4}}});
  const json pool = w.ok("physics3d.water_set", {{"center", {0, 0, 0}}, {"size", {8, 8}}, {"cell", 0.25}, {"level", 0}});
  const double area = pool["size"][0].get<double>() * pool["size"][1].get<double>();
  CHECK(pool["volume"].get<double>() == doctest::Approx(area * 2).epsilon(0.001));
  const json s = w.ok("physics3d.water_sample", {{"at", {1, 0, 1}}});
  CHECK(s["wet"] == true);
  CHECK(s["depth"].get<double>() == doctest::Approx(2.0).epsilon(0.001));
  const EntityId raft = w.add("Raft", {0, 0.2f, 0}, {{"shape", "box"}, {"half", {0.5, 0.2, 0.5}}, {"density", 400}}, "dynamic");
  const EntityId stone = w.add("Stone", {2, 0.2f, 0}, {{"shape", "sphere"}, {"radius", 0.2}, {"density", 2500}}, "dynamic");
  w.run(900);
  // Archimedes: 40 % of the raft is under water; the water it displaces lifts the level a little
  const double level = w.ok("physics3d.water_sample", {{"at", {-3, 0, -3}}})["surface"].get<double>();
  CHECK(w.at(raft).y - level == doctest::Approx(0.2 - 0.4 * 0.4).epsilon(0.35));
  CHECK(std::fabs(w.at(raft).y - level - 0.04) < 0.015);
  CHECK(w.at(stone).y == doctest::Approx(-1.8).epsilon(0.01));
  std::vector<Surface3> all;
  w.p->surfaces(all);
  REQUIRE(all.size() == 1);
  CHECK(all[0].kind == "water");
  REQUIRE_FALSE(all[0].indices.empty());
  for (std::uint32_t i : all[0].indices) REQUIRE(i < all[0].points.size());
  {  // up is outside
    const vec3 a = all[0].points[all[0].indices[0]], b = all[0].points[all[0].indices[1]], c = all[0].points[all[0].indices[2]];
    CHECK((b.z - a.z) * (c.x - a.x) - (b.x - a.x) * (c.z - a.z) > 0);
  }
  // a character swims in it
  const EntityId who = w.add("Swimmer", {-2, 0, 2}, nullptr);
  w.ok("physics3d.character_add", {{"id", who}});
  w.run(120);
  CHECK(w.ok("physics3d.character_move", {{"id", who}})["mode"] == "swim");

  w.ok("physics3d.water_set", {{"on", false}});
  w.run(120);
  CHECK(w.at(raft).y == doctest::Approx(-1.8).epsilon(0.02));
  CHECK(w.refused("physics3d.water_sample", {{"at", {0, 0, 0}}}) == "NotFound");
  CHECK(w.refused("physics3d.water_set", {{"size", {1000, 1000}}, {"cell", 0.05}}) == "InvalidParams");
}

TEST_CASE("d3_3d_wood_burns_and_stone_does_not") {
  // a board of 1 cm half a metre above a methane burner of 160 kW
  for (const char* material : {"wood", "stone"}) {
    CAPTURE(material);
    World3 w;
    const EntityId board = w.add("Board", {0, 0.5f, 0}, {{"shape", "box"}, {"half", {0.3, 0.005, 0.3}}, {"density", 500}}, "dynamic", 0,
                                 {{"gravity_scale", 0}});  // it stays in the flame
    w.ok("physics3d.burnable_set", {{"id", board}, {"material", material}});
    w.ok("physics3d.property_set", {{"path", "air/bodies/push"}, {"value", 0}});
    CHECK(w.refused("physics3d.burner_add", {{"at", {0, 0, 0}}, {"gas", "Xx9"}, {"moles", 1}}) == "NotFound");
    CHECK(w.refused("physics3d.burner_add", {{"at", {0, 0, 0}}}) == "InvalidParams");
    CHECK(w.refused("physics3d.burner_add", {{"at", {9e6, 0, 0}}, {"heat", 1}}) == "InvalidParams");
    w.ok("physics3d.burner_add", {{"at", {0, 0, 0}}, {"gas", "CH4"}, {"moles", 0.2}});
    w.ok("physics3d.ignite", {{"at", {0, 0.3, 0}}, {"radius", 0.4}, {"seconds", 1}});
    json now;
    int caught = -1;
    for (int second = 1; second <= 60 && caught < 0; ++second) {
      w.run(60);
      now = w.ok("physics3d.extras")["burnables"][0];
      if (now["burning"].get<bool>()) caught = second;
      if (caught < 0 && second == 20 && std::string(material) == "stone") break;
    }
    std::printf("%s: burning after %d s, %.0f K\n", material, caught, now["temperature"].get<double>());
    CHECK((caught > 0) == (std::string(material) == "wood"));
    CHECK(now["temperature"].get<double>() > 320);
    CHECK(w.ok("physics3d.air_sample", {{"at", {0, 0.3, 0}}})["temperature"].get<double>() > 350);
  }
}

TEST_CASE("d3_3d_quality_and_properties") {
  World3 w;
  w.floor();
  CHECK(w.ok("physics3d.extras")["quality"]["adaptive"] == false);
  CHECK(w.ok("physics3d.quality_set", {{"rung", 4}})["rung"] == 4);
  CHECK(w.ok("physics3d.quality_set", {{"adaptive", true}, {"budget_ms", 5}})["adaptive"] == true);
  CHECK(w.refused("physics3d.quality_set", {{"adaptive", true}, {"rung", 1}}) == "InvalidParams");
  CHECK(w.ok("physics3d.quality_set", {{"rung", 0}})["adaptive"] == false);

  const auto value = [&](const std::string& path) {
    const json all = w.ok("physics3d.properties", {{"prefix", path}})["properties"];
    REQUIRE(all.size() >= 1);
    return all[0]["value"].get<double>();
  };
  const json set = w.ok("physics3d.property_set", {{"path", "world/groundFriction"}, {"value", 0.25}});
  const double old = set["previous"].get<double>();
  CHECK(value("world/groundFriction") == doctest::Approx(0.25));
  w.ok("journal.undo");
  CHECK(value("world/groundFriction") == doctest::Approx(old));
  w.ok("journal.redo");
  CHECK(value("world/groundFriction") == doctest::Approx(0.25));
  // of a part that comes later, and through a rebuild
  CHECK(w.refused("physics3d.property_set", {{"path", "water/density"}, {"value", 900}}) == "NotFound");
  w.ok("physics3d.water_set", {{"size", {8, 8}}});
  w.ok("physics3d.property_set", {{"path", "water/density"}, {"value", 900}});
  std::string err;
  REQUIRE(w.p->build(w.scene, err));
  CHECK(value("water/density") == doctest::Approx(900));
  CHECK(value("world/groundFriction") == doctest::Approx(0.25));
  // there is one gravity
  w.ok("physics3d.property_set", {{"path", "world/gravity/y"}, {"value", -1.6}});
  CHECK(w.ok("physics3d.get_gravity")["gravity"][1].get<double>() == doctest::Approx(-1.6));
  CHECK(value("water/gravity") == doctest::Approx(1.6));

  CHECK(w.refused("physics3d.property_set", {{"path", "world/groundFriction"}, {"value", -5}}) == "InvalidParams");
  CHECK(w.refused("physics3d.property_set", {{"path", "world/stats/bodies"}, {"value", 1}}) == "ReadOnly");
  CHECK(w.refused("physics3d.property_set", {{"path", "nothing"}, {"value", 1}}) == "NotFound");

  // every extension says what it is; a property in its schema can really be set
  std::set<std::string> names;
  const json info = w.ok("physics3d.info");
  for (const json& e : info["extensions"]) {
    CHECK_FALSE(e["doc"].get<std::string>().empty());
    names.insert(e["name"].get<std::string>());
    if (e["name"] == "d3.water") {
      CHECK(e["properties"]["properties"].contains("water/density"));
      CHECK(e["properties"]["properties"]["water/density"]["default"].get<double>() == doctest::Approx(1000));
    }
  }
  for (const char* n : {"d3.vehicle", "d3.character", "d3.breakable", "d3.water", "d3.soft", "d3.fire", "d3.quality"}) CHECK(names.count(n) == 1);
}

namespace {

// Everything at once.
void furnish(World3& w) {
  w.add("Floor", {0, -0.5f, 0}, {{"shape", "box"}, {"half", {60, 0.5, 60}}});
  const EntityId car = w.add("Car", {0, 0, -20}, nullptr, "dynamic");
  w.ok("physics3d.vehicle_add", {{"id", car}});
  w.ok("physics3d.vehicle_drive", {{"id", car}, {"throttle", 1}});
  const EntityId wall = w.add("Wall", {0, 1, 0}, {{"shape", "box"}, {"half", {2, 1, 0.12}}, {"density", 1800}});
  w.ok("physics3d.breakable_set", {{"id", wall}, {"brick", {0.25, 0.125, 0.12}}});
  const EntityId who = w.add("Player", {5, 0, 0}, nullptr);
  w.ok("physics3d.character_add", {{"id", who}});
  w.ok("physics3d.character_move", {{"id", who}, {"move", {0.5, 0, 0.5}}});
  const EntityId lamp = w.add("Lamp", {10, 3, 0}, kCube, "dynamic", 5);
  w.ok("physics3d.joint_add", {{"kind", "ball"}, {"a", lamp}, {"anchor", {11, 4, 0}}});
  w.ok("physics3d.rope_add", {{"from", {10, 6, 5}}, {"to", {13, 6, 5}}});
  w.ok("physics3d.cloth_add", {{"at", {-10, 3, 0}}, {"width", 2}, {"height", 1.5}});
  w.ok("physics3d.wind_set", {{"velocity", {3, 0, 1}}, {"gust", 0.2}});
  w.ok("physics3d.water_set", {{"center", {30, 0, 0}}, {"size", {8, 8}}, {"level", 1}, {"bottom", 0}});
  const EntityId raft = w.add("Raft", {30, 1.5f, 0}, {{"shape", "box"}, {"half", {0.5, 0.2, 0.5}}, {"density", 400}}, "dynamic");
  w.ok("physics3d.burnable_set", {{"id", raft}});
}

}  // namespace

TEST_CASE("d3_3d_everything_repeats_clones_and_rebuilds") {
  World3 a, b;
  furnish(a);
  furnish(b);
  a.run(150);
  b.run(150);
  CHECK(a.p->state_hash() == b.p->state_hash());
  auto copy = a.p->clone();
  REQUIRE(copy);
  CHECK(copy->state_hash() == a.p->state_hash());
  a.run(120);
  CHECK(copy->state_hash() == b.p->state_hash());  // the original went on, the copy did not
  for (int i = 0; i < 120; ++i) copy->step(kDt);
  CHECK(copy->state_hash() == a.p->state_hash());
  CHECK(count(a.p->shapes(), 2, false) >= 0);
  const json was = a.ok("physics3d.extras");
  CHECK(was["vehicles"].size() == 1);
  CHECK(was["breakables"][0]["whole"] == false);  // the car went through

  // rebuilt from the scene as it is now: everything asked for is there again, and it runs
  std::string err;
  REQUIRE(a.p->build(a.scene, err));
  const json now = a.ok("physics3d.extras");
  for (const char* part : {"joints", "soft", "vehicles", "characters", "breakables", "burnables"}) CHECK(now[part].size() == was[part].size());
  for (const char* part : {"joints", "vehicles", "characters", "burnables"})
    for (const json& x : now[part]) CHECK(x["active"] == true);
  CHECK(now["breakables"][0]["whole"] == true);
  CHECK(now["water"]["volume"].get<double>() == doctest::Approx(64.0).epsilon(0.05));
  a.run(60);
  auto again = a.p->clone();
  CHECK(again->state_hash() == a.p->state_hash());
}

// D3 Physics alone (9ecae02) crashes here: the air next to a body that spins like this gets an
// infinite speed (physics_d3_extra.cpp, air_can_follow).
TEST_CASE("d3_3d_a_wild_spin_does_not_break_the_air") {
  for (double impulse : {1e5, 1e9, 1e16}) {
    CAPTURE(impulse);
    World3 w;
    w.ok("physics3d.set_gravity", {{"gravity", {0, 0, 0}}});
    const EntityId top = w.add("Top", {0, 0, 0}, {{"shape", "box"}}, "dynamic");
    w.ok("physics3d.burnable_set", {{"id", top}, {"material", "iron"}, {"temperature", 1500}});
    w.run(30);
    w.p->apply_impulse(top, {float(impulse), -float(impulse), 0}, nullptr);
    const vec3 rim{1, 2, 3};
    w.p->apply_impulse(top, {float(impulse), -float(impulse), 0}, &rim);
    w.run(60);
    const json air = w.ok("physics3d.air_sample", {{"at", {0.6, 0, 0}}});
    CHECK(air["temperature"].is_number());
    w.p->set_motion(top, {}, {});
    w.run(1);
    CAPTURE(w.ok("physics3d.properties", {{"prefix", "air/bodies/dragAir"}}).dump());
    CHECK(w.ok("physics3d.properties", {{"prefix", "air/bodies/dragAir"}})["properties"][0]["value"] == 1);  // given back
  }
}

TEST_CASE("d3_3d_extreme_parameters_do_no_harm") {
  // The lowest and highest value that the schema of every command allows, one after another.
  World3 w;
  w.floor();
  const EntityId box = w.add("Box", {0, 1, 0}, kCube, "dynamic", 1);
  const EntityId other = w.add("Other", {3, 1, 0}, kCube, "dynamic", 1);
  int calls = 0, accepted = 0;
  std::string names;
  for (const CommandDesc* d : w.reg.list()) {
    if (d->group != "physics3d" || d->name == "physics3d.property_set") continue;
    const json props = d->params_schema.value("properties", json::object());
    for (int variant = 0; variant < 3; ++variant) {
      json p = json::object();
      for (const auto& [key, s] : props.items()) {
        if (key == "id" || key == "a" || key == "attach" || key == "attach_first") p[key] = box;
        else if (key == "b" || key == "attach_last") p[key] = other;
        else if (s.contains("enum")) p[key] = variant == 0 ? s["enum"].front() : s["enum"].back();
        else if (s["type"] == "boolean") p[key] = variant == 1;
        else if (s["type"] == "string") p[key] = variant == 0 ? "" : "CH4";
        else if (s["type"] == "array") {
          const json& item = s["items"];
          json v = json::array();
          const int n = s["minItems"].get<int>();
          for (int i = 0; i < n; ++i) v.push_back(variant == 0 ? item.value("minimum", json(-1e30)) : variant == 1 ? item.value("maximum", json(1e30)) : json(1));
          p[key] = v;
        } else if (variant == 2 && !(d->params_schema.contains("required") && std::find(d->params_schema["required"].begin(), d->params_schema["required"].end(), key) != d->params_schema["required"].end())) {
          continue;  // the default
        } else {
          p[key] = variant == 0 ? s.value("minimum", json(0)) : variant == 1 ? s.value("maximum", json(1)) : s.value("minimum", json(0));
        }
      }
      if (d->name == "physics3d.water_set") p["on"] = true;
      if (d->name == "physics3d.water_set" && variant == 1) p["size"] = {128, 128};
      if (d->name == "physics3d.quality_set") p.erase(variant == 0 ? "adaptive" : "rung");
      const Result r = w.call(d->name, p);
      ++calls;
      accepted += r.ok;
      CHECK_MESSAGE(r.error_code != "InternalError", d->name << ": " << r.error_text);
      w.run(2);
    }
  }
  std::printf("%d calls, %d accepted\n", calls, accepted);
  CHECK(calls > 80);
  CHECK(accepted > 40);
  // and the world still answers with numbers
  w.ok("physics3d.set_gravity", {{"gravity", {0, -9.8, 0}}});
  w.ok("physics3d.quality_set", {{"rung", 0}});
  w.ok("physics3d.wind_set", {{"velocity", {0, 0, 0}}});
  w.ok("physics3d.water_set", {{"on", false}});
  w.ok("physics3d.extras_clear");
  const EntityId last = w.add("Last", {0, 50, 40}, kCube, "dynamic", 1);
  w.run(30);
  CHECK(w.at(last).y == doctest::Approx(50 - 0.5 * 9.8 * 0.25).epsilon(0.01));
  // an unknown verb is an answer, not a crash
  CHECK(w.p->extra("no_such_verb", json::object()).code == "Unsupported");
}
