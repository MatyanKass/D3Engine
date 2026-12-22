// What the physics3d.* commands add to the 3D world on D3 Physics: joints, ropes, cloth, soft
// bodies, wind, vehicles, characters, breakable and burning things, water, quality, properties.
// See physics_d3_impl.h for how records and live objects belong together.
#include <algorithm>
#include <cmath>
#include <set>

#include "core/log.h"
#include "physics3d/physics_d3_impl.h"

namespace d3 {

using nlohmann::json;
using Module = p3::Part;

namespace {

constexpr std::size_t kMaxJoints = 10000, kMaxSofts = 1000, kMaxBurners = 256, kMaxPilots = 256;
constexpr int kMaxSoftPoints = 20000;  // of all ropes, cloth and soft bodies together
constexpr int kMaxWaterCells = 512;    // per side

IPhysics3D::ExtraResult fail(std::string code, std::string text) {
  return {false, json::object(), std::move(code), std::move(text)};
}
IPhysics3D::ExtraResult done(json value) { return {true, std::move(value), {}, {}}; }

vec3 jvec(const json& p, const char* key, vec3 otherwise) {
  if (!p.contains(key)) return otherwise;
  const json& a = p[key];
  return {a[0].get<float>(), a[1].get<float>(), a[2].get<float>()};
}
json jout(float v) { return std::isfinite(v) ? float_json(v) : json(nullptr); }
json jout(vec3 v) { return json::array({jout(v.x), jout(v.y), jout(v.z)}); }
vec3 add(vec3 a, vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
vec3 sub(vec3 a, vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }

struct Pose {
  vec3 pos{};
  vec4 rot{0, 0, 0, 1};
};
Pose pose_of(const p3::World& w, int body) {
  return body < 0 ? Pose{} : Pose{from_p3(w.worldPosition(body)), from_p3(w.rotation(body))};
}
vec3 into(const Pose& f, vec3 world) { return quat_rotate(quat_conj(f.rot), sub(world, f.pos)); }
vec3 out_of(const Pose& f, vec3 local) { return add(f.pos, quat_rotate(f.rot, local)); }

struct Named {
  const char* name;
  int value;
};
constexpr Named kBrittle[] = {
    {"glass", p3::kFractureGlass}, {"concrete", p3::kFractureConcrete}, {"reinforced", p3::kFractureReinforced},
    {"stone", p3::kFractureStone}, {"brick", p3::kFractureBrick},       {"wood", p3::kFractureWood},
    {"ceramic", p3::kFractureCeramic}, {"metal", p3::kFractureMetal},   {"ice", p3::kFractureIce}};
constexpr Named kHeated[] = {{"stone", p3::kEnvStone}, {"steel", p3::kEnvSteel}, {"glass", p3::kEnvGlass},
                             {"wood", p3::kEnvWood},   {"ice", p3::kEnvIce},     {"copper", p3::kEnvCopper},
                             {"iron", p3::kEnvIron}};
constexpr Named kPresets[] = {{"arcade", int(p3::VehiclePreset::Arcade)},   {"drift", int(p3::VehiclePreset::Drift)},
                              {"rally", int(p3::VehiclePreset::Rally)},     {"truck", int(p3::VehiclePreset::Truck)},
                              {"realistic", int(p3::VehiclePreset::Realistic)}, {"tank", int(p3::VehiclePreset::Tank)},
                              {"motorcycle", int(p3::VehiclePreset::Motorcycle)}};

template <std::size_t N>
int number_of(const Named (&list)[N], const std::string& name) {
  for (const Named& n : list)
    if (name == n.name) return n.value;
  return -1;
}
template <std::size_t N>
std::string name_of(const Named (&list)[N], int value) {
  for (const Named& n : list)
    if (value == n.value) return n.name;
  return "?";
}

// A wheel gives what it stands on the opposite of its load. D3 Physics gives it in full to a chip of
// 400 g, too, which leaves with hundreds of m/s: wheels do not see light pieces, the chassis does.
constexpr std::uint32_t kRubble = 0x40000000u;  // category of their shapes; nobody's mask leaves it out but a wheel's
constexpr float kRubbleMass = 60.0f;            // kg

p3::VehicleDef vehicle_def(const std::string& preset, float ground) {
  p3::VehicleDef d = p3::vehiclePreset(p3::VehiclePreset(std::max(0, number_of(kPresets, preset))));
  // Presets have their origin on the ground; the entity's is `ground` above it.
  for (p3::WheelDef& w : d.wheels) w.position.y -= ground;
  d.chassis.offset.y -= ground;
  d.chassis.cabinOffset.y -= ground;
  d.chassis.centerOfMass.y -= ground;
  d.probe.mask &= ~kRubble;
  return d;
}

const char* mode_name(p3::CharacterMode m) {
  switch (m) {
    case p3::CharacterMode::Ground: return "ground";
    case p3::CharacterMode::Air: return "air";
    case p3::CharacterMode::Slide: return "slide";
    case p3::CharacterMode::Swim: return "swim";
    case p3::CharacterMode::Climb: return "climb";
  }
  return "?";
}

const char* type_name(PropType t) {
  return t == PropType::Float ? "float" : t == PropType::Int ? "int" : "bool";
}

// JSON Schema of the writable properties under one prefix, with the defaults of a fresh world.
json schema_of(const PropertyRegistry& reg, const std::string& prefix) {
  json props = json::object();
  for (const Property* p : reg.list(prefix)) {
    if (p->access != PropAccess::Live || !p->set) continue;
    json j{{"description", p->description}, {"default", p->def}};
    if (p->type == PropType::Bool) {
      j["type"] = "boolean";
      j["default"] = p->def != 0;
    } else {
      j["type"] = p->type == PropType::Int ? "integer" : "number";
      j["minimum"] = p->min;
      j["maximum"] = p->max;
    }
    if (!p->units.empty() && p->units != "1") j["x-units"] = p->units;
    props[p->path] = std::move(j);
  }
  return json{{"type", "object"}, {"properties", std::move(props)}};
}

}  // namespace

// ---------------------------------------------------------------- life of the records

bool Physics3D_D3::idle() const {
  for (const auto& [id, w] : s_.walkers)
    if (w.here) return false;
  return s_.softs.empty() && !s_.water && !sim_->has(Module::Air);
}

p3::Environment& Physics3D_D3::air() {
  const bool fresh = !sim_->has(Module::Air);
  p3::Environment& a = sim_->air();
  if (fresh) {
    apply_air_and_gravity();
    apply_values("air/");
  }
  return a;
}

// Gravity and wind of the parts that are there.
void Physics3D_D3::apply_air_and_gravity() {
  if (sim_->has(Module::Air)) {
    p3::EnvParams& a = sim_->air().params;
    a.gravity = to_p3(s_.gravity);
    a.wind = to_p3(s_.wind);
    a.gust = s_.gust;
  }
  if (sim_->has(Module::Water)) sim_->water().params.gravity = std::clamp(-s_.gravity.y, 0.0f, 100.0f);  // it knows only down
  if (sim_->has(Module::Soft)) sim_->soft().params.wind = to_p3(s_.wind);
}

void Physics3D_D3::rebuild_extras() {
  for (auto& [h, j] : s_.joints) j.live = -1, j.serial_a = j.serial_b = 0;
  for (auto& [h, b] : s_.burners) b.live = air().addSource(b.source);
  if (s_.water) make_water();
  for (auto it = s_.softs.begin(); it != s_.softs.end();) {
    std::string why;
    if (make_soft(it->first, it->second, why)) {
      ++it;
    } else {
      Log::warn("physics3d: {} {} is gone after the rebuild: {}", it->second.kind, it->first, why);
      it = s_.softs.erase(it);
    }
  }
  refresh_extras();
  apply_values("");
}

void Physics3D_D3::refresh_extras() {
  for (auto it = s_.joints.begin(); it != s_.joints.end();) {
    Joint& j = it->second;
    std::uint64_t sa = 0, sb = 0;
    const int a = body_of(j.a, &sa), b = j.b == kNoEntity ? -1 : body_of(j.b, &sb);
    if (a < 0 || (b < 0 && j.b != kNoEntity)) {  // waits for the body to come back (undo)
      j.live = -1;
      ++it;
      continue;
    }
    if (j.live >= 0 && j.serial_a == sa && j.serial_b == sb) {
      it = world().jointAlive(j.live) ? std::next(it) : s_.joints.erase(it);  // torn: gone for good
      continue;
    }
    if (!mount(j)) Log::warn("physics3d: joint {} could not be remade", it->first);
    ++it;
  }
  for (auto& [handle, s] : s_.softs)
    for (Pin& p : s.pins) {
      std::uint64_t serial = 0;
      const int body = body_of(p.entity, &serial);
      if (body < 0 || serial == p.serial) continue;
      sim_->soft().pin(s.object, p.vertex, body);  // held where it is now
      p.serial = serial;
    }
  for (auto& [id, c] : s_.cars) {
    std::uint64_t serial = 0;
    const int body = body_of(id, &serial);
    if (body < 0 || serial == c.serial) continue;
    const p3::VehicleInput input = c.car.input;
    c.car = p3::Vehicle(world(), c.def, body);
    c.car.input = input;
    c.serial = serial;
    apply_values("vehicle/" + std::to_string(id) + "/");
  }
  for (auto& [id, b] : s_.burnables) {
    std::uint64_t serial = 0;
    const int body = body_of(id, &serial);
    if (body < 0 || serial == b.serial) continue;
    p3::EnvBody heat;
    heat.material = b.material;
    heat.temperature = b.temperature;
    air().bindBody(body, heat);
    b.serial = serial;
  }
}

void Physics3D_D3::sync_walkers(const Scene& scene, const std::vector<EntityId>* ids) {
  for (auto& [id, w] : s_.walkers) {
    if (ids && !std::binary_search(ids->begin(), ids->end(), id)) continue;
    const Entity* e = scene.find(id);
    const Transform3D at = e ? scene.world_transform3(id) : Transform3D{};
    const bool here = e && e->transform3 && finite3(at.pos) && !s_.bodies.count(id) && !s_.parts.count(id);
    const bool fresh = !ids;  // the world is new: no character of the old one lives in it
    if (w.here && !here) w.who.destroy(world());
    if (w.here && here && !fresh) {
      if (!(at.pos == w.pos)) {
        w.who.teleport(world(), to_p3d(at.pos));
        w.pos = at.pos;
      }
    } else if (here) {
      const p3::CharacterInput input = w.who.input;
      w.who = p3::Character(world(), w.def, to_p3d(at.pos));
      w.who.input = input;
      w.who.input.jump = false;  // a button held down is no new jump
      w.push = {};
      world().setUserData(w.who.proxy(), id);
      w.pos = at.pos;
      apply_values("character/" + std::to_string(id) + "/");
    }
    w.here = here;
    if (!here) s_.bodies_went = true;
  }
}

void Physics3D_D3::drop_debris(EntityId id) {
  if (!sim_->has(Module::Debris)) return;
  for (int b : world().bodies())
    if (world().userData(b) == id) world().destroyBody(b);
}

void Physics3D_D3::before_step(float dt) {
  if (s_.statics_changed) {
    if (sim_->has(Module::Water)) reread_bed();
    constexpr double kAll = 1.0e9;
    if (sim_->has(Module::Air)) sim_->air().refreshSolids({-kAll, -kAll, -kAll}, {kAll, kAll, kAll});
    s_.statics_changed = false;
  }
  for (Pilot& p : s_.pilots) {
    air().ignite(to_p3d(p.at), p.radius);
    p.seconds -= double(dt);
  }
  std::erase_if(s_.pilots, [](const Pilot& p) { return p.seconds <= 0; });

  for (auto& [id, c] : s_.cars)
    if (body_of(id) >= 0) c.car.prepare(world(), dt);
  for (auto& [id, c] : s_.cars)
    if (body_of(id) >= 0) c.car.apply(world());
  for (auto& [id, w] : s_.walkers) {
    if (!w.here) continue;
    if (!(w.push == vec3{})) w.who.setVelocity(to_p3(velocity_of(w)));
    w.push = {};
    w.who.input.water = -1e30;
    w.who.input.waterFlow = {};
    if (sim_->has(Module::Water)) {
      const p3::DVec3 at = w.who.position();
      const p3::WaterSample s = sim_->water().sample(at.x, at.z);
      if (s.wet) {
        w.who.input.water = s.surface;
        w.who.input.waterFlow = s.velocity;
      }
    }
    w.who.prepare(world(), dt);
  }
  for (auto& [id, w] : s_.walkers)
    if (w.here) w.who.apply(world());
}

void Physics3D_D3::mark_rubble(int body) {
  if (!world().alive(body) || !(world().mass(body) > 0.0f) || world().mass(body) >= kRubbleMass) return;
  for (int shape : world().shapes(body)) {
    p3::Filter f;
    f.category = kRubble;
    world().setFilter(shape, f);
  }
}

// D3 Physics carries the air along with a body at the speed of its surface, whatever that is; from
// some hundred m/s on (a spin nobody can see) the flow becomes infinite, then the program crashes.
bool Physics3D_D3::air_can_follow() const {
  constexpr float kFastest = 150.0f;  // m/s
  for (int body : world().bodies()) {
    const float spin = p3::length(world().angularVelocity(body));
    if (spin < 1.0f) continue;
    const p3::Aabb box = world().bounds(body);
    if (!(spin * 0.5f * p3::length(box.hi - box.lo) < kFastest)) return false;
  }
  return true;
}

void Physics3D_D3::after_step() {
  if (!sim_->has(Module::Debris)) return;
  const p3::Fracture& f = sim_->fracture();
  if (!f.cracks().empty() || !f.gone().empty() || !f.splits().empty()) s_.bodies_went = true;
  for (const p3::SplitEvent& split : f.splits()) {
    if (!world().alive(split.parent) || world().bodyType(split.parent) == p3::BodyType::Static) s_.statics_changed = true;
    mark_rubble(split.parent);
    mark_rubble(split.body);
    if (!world().alive(split.body)) continue;
    const auto b = s_.burnables.find(EntityId(world().userData(split.body)));
    if (b == s_.burnables.end()) continue;
    p3::EnvBody heat;  // a piece of something hot is hot
    heat.material = b->second.material;
    const p3::EnvBodyState was = air().bodyState(split.parent);
    heat.temperature = was.bound ? was.temperature : b->second.temperature;
    air().bindBody(split.body, heat);
  }
}

// ---------------------------------------------------------------- joints

bool Physics3D_D3::mount(Joint& j) {
  p3::World& w = world();
  const int a = body_of(j.a, &j.serial_a), b = j.b == kNoEntity ? -1 : body_of(j.b, &j.serial_b);
  j.live = -1;
  if (a < 0) return false;
  const Pose pb = pose_of(w, b), now = pose_of(w, a);
  const bool line = j.kind == "distance" || j.kind == "rope";
  // Angle and way count from how the two were mounted, so they are mounted that way for a moment.
  const Pose mounted{out_of(pb, j.rel_pos), quat_normalize(quat_mul(pb.rot, j.rel_rot))};
  const vec3 off = sub(mounted.pos, now.pos);
  const float turned = std::fabs(mounted.rot.x * now.rot.x + mounted.rot.y * now.rot.y + mounted.rot.z * now.rot.z +
                                 mounted.rot.w * now.rot.w);
  const bool moved = !line && (std::fabs(off.x) + std::fabs(off.y) + std::fabs(off.z) > 1e-4f || turned < 0.999999f);
  if (moved) w.setTransform(a, to_p3d(mounted.pos), to_p3(mounted.rot));
  p3::JointDef d;
  d.type = j.kind == "ball"     ? p3::JointType::Ball
           : j.kind == "hinge"  ? p3::JointType::Hinge
           : j.kind == "weld"   ? p3::JointType::Weld
           : j.kind == "slider" ? p3::JointType::Slider
                                : p3::JointType::Distance;
  d.bodyA = a;
  d.bodyB = b;
  d.anchorA = to_p3d(out_of(moved ? mounted : now, j.at_a));
  d.anchorB = line ? to_p3d(out_of(pb, j.at_b)) : d.anchorA;
  d.axis = to_p3(quat_rotate(pb.rot, j.axis));
  d.limit = j.limits;
  d.lower = j.lower;
  d.upper = j.upper;
  d.motor = j.motor;
  d.motorSpeed = j.motor_speed;
  d.motorForce = j.motor_force;
  d.length = j.length;
  d.rope = j.kind == "rope";
  d.breakForce = j.break_force;
  j.live = w.createJoint(d);
  if (moved) w.setTransform(a, to_p3d(now.pos), to_p3(now.rot));
  w.wake(a);
  if (b >= 0) w.wake(b);
  return j.live >= 0;
}

IPhysics3D::ExtraResult Physics3D_D3::extra_joint(const json& p) {
  Joint j;
  j.kind = p.at("kind").get<std::string>();
  j.a = p.at("a").get<EntityId>();
  j.b = p.value("b", EntityId{kNoEntity});
  const int a = body_of(j.a), b = j.b == kNoEntity ? -1 : body_of(j.b);
  if (a < 0) return fail("NotFound", "entity " + std::to_string(j.a) + " has no 3D body");
  if (b < 0 && j.b != kNoEntity) return fail("NotFound", "entity " + std::to_string(j.b) + " has no 3D body");
  if (a == b) return fail("InvalidParams", "a and b are the same body");
  const bool line = j.kind == "distance" || j.kind == "rope", turns = j.kind == "hinge" || j.kind == "slider";
  if (line && b < 0 && !p.contains("anchor_b"))
    return fail("InvalidParams", "a " + j.kind + " to the world needs anchor_b, the point it is tied to");
  if (!line && (p.contains("anchor_b") || p.contains("length")))
    return fail("InvalidParams", "anchor_b and length are for distance and rope");
  if (!turns && (p.contains("limits") || p.contains("motor_speed") || p.contains("motor_force") || p.contains("axis")))
    return fail("InvalidParams", "axis, limits and motor are for hinge and slider");
  if (s_.joints.size() >= kMaxJoints) return fail("LimitReached", "at most " + std::to_string(kMaxJoints) + " joints");
  const Pose pa = pose_of(world(), a), pb = pose_of(world(), b);
  j.at_a = into(pa, jvec(p, "anchor", pa.pos));
  j.at_b = into(pb, jvec(p, "anchor_b", pb.pos));
  vec3 axis = jvec(p, "axis", {0, 1, 0});
  const float n = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
  if (!(n > 1e-6f)) return fail("InvalidParams", "axis must not be zero");
  j.axis = quat_rotate(quat_conj(pb.rot), {axis.x / n, axis.y / n, axis.z / n});
  j.rel_pos = into(pb, pa.pos);
  j.rel_rot = quat_normalize(quat_mul(quat_conj(pb.rot), pa.rot));
  if (line) {
    const vec3 d = sub(out_of(pa, j.at_a), out_of(pb, j.at_b));
    j.length = p.value("length", std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z));
  }
  if (p.contains("limits")) {
    j.limits = true;
    j.lower = p["limits"][0].get<float>();
    j.upper = p["limits"][1].get<float>();
    if (!(j.lower <= j.upper)) return fail("InvalidParams", "limits: lower must be <= upper");
  }
  if (p.contains("motor_speed") || p.contains("motor_force")) {
    j.motor = true;
    j.motor_speed = p.value("motor_speed", 0.0f);
    j.motor_force = p.value("motor_force", 1.0e6f);
  }
  j.break_force = p.value("break_force", 1.0e30f);
  if (!mount(j)) return fail("InvalidParams", "D3 Physics refused the joint (at least one body must be dynamic)");
  const int handle = s_.next_handle++;
  s_.joints.emplace(handle, std::move(j));
  return done(json{{"joint", handle}});
}

// ---------------------------------------------------------------- ropes, cloth, soft bodies

bool Physics3D_D3::make_soft(int handle, Soft& s, std::string& error) {
  const json& p = s.params;
  const bool fresh = !sim_->has(Module::Soft);
  p3::SoftWorld& soft = sim_->soft();
  if (fresh) {
    apply_air_and_gravity();
    apply_values("soft/");
  }
  s.pins.clear();
  s.object = -1;
  const p3::DVec3 at = to_p3d(jvec(p, "at", {}));
  const auto hold = [&](int vertex, const char* key) {  // by the body of the entity under `key`, else by the world
    if (!p.contains(key)) {
      soft.pin(s.object, vertex);
      return;
    }
    Pin pin{vertex, p[key].get<EntityId>(), 0};
    const int body = body_of(pin.entity, &pin.serial);
    if (body >= 0) soft.pin(s.object, vertex, body);
    s.pins.push_back(pin);  // without a body yet: refresh_extras() holds it once there is one
  };
  if (s.kind == "rope") {
    p3::RopeDef d;
    d.userData = std::uint64_t(handle);
    d.thickness = p.value("radius", d.thickness);
    d.density = p.value("density", d.density);
    d.breakForce = p.value("break_force", d.breakForce);
    s.object = soft.addRope(d, to_p3d(jvec(p, "from", {})), to_p3d(jvec(p, "to", {})), p.value("segments", 20),
                            p.value("length", -1.0f));
    if (s.object >= 0) {
      if (!s.free_first && (p.contains("attach_first") || p.value("pin_first", true))) hold(0, "attach_first");
      if (!s.free_last && (p.contains("attach_last") || p.value("pin_last", false)))
        hold(soft.ropeEnd(s.object), "attach_last");
    }
  } else if (s.kind == "cloth") {
    p3::ClothDef d;
    d.userData = std::uint64_t(handle);
    d.density = p.value("density", d.density);
    d.thickness = p.value("thickness", d.thickness);
    d.tearForce = p.value("tear_force", d.tearForce);
    vec4 rot{0, 0, 0, 1};
    if (p.contains("rot")) rot = {p["rot"][0].get<float>(), p["rot"][1].get<float>(), p["rot"][2].get<float>(), p["rot"][3].get<float>()};
    const int nx = p.value("nx", 17), ny = p.value("ny", 17);
    s.object = soft.addCloth(d, at, to_p3(quat_normalize(rot)), nx, ny, p.at("width").get<float>(), p.at("height").get<float>());
    const std::string held = p.value("pin", std::string("top"));
    if (s.object >= 0 && held != "none")
      for (int j = 0; j < ny; ++j)
        for (int i = 0; i < nx; ++i) {
          const bool side = i == 0 || i == nx - 1, top = j == 0, end = top || j == ny - 1;
          if (held == "top" ? top : held == "left" ? i == 0 : held == "top_corners" ? top && side
              : held == "corners" ? end && side : end || side)
            hold(j * nx + i, "attach");
        }
  } else {
    p3::SoftBodyDef d;
    d.userData = std::uint64_t(handle);
    d.density = p.value("density", d.density);
    d.young = p.value("stiffness", d.young);
    const int cells = p.value("cells", 5);
    if (p.value("shape", std::string("box")) == "ball") {
      const float r = p.value("radius", 0.5f);
      std::vector<p3::Vec3> points;  // the skin of a 5 x 5 x 5 grid, blown up to a ball
      for (int x = -2; x <= 2; ++x)
        for (int y = -2; y <= 2; ++y)
          for (int z = -2; z <= 2; ++z) {
            if (std::max({std::abs(x), std::abs(y), std::abs(z)}) != 2) continue;
            const float l = r / std::sqrt(float(x * x + y * y + z * z));
            points.push_back({float(x) * l, float(y) * l, float(z) * l});
          }
      if (const auto hull = p3::buildHull(points.data(), int(points.size()), 128))
        s.object = soft.addSoftHull(d, at, {}, *hull, 2 * r / float(cells));
    } else {
      const vec3 h = jvec(p, "half", {0.5f, 0.5f, 0.5f});
      const float longest = std::max({h.x, h.y, h.z});
      const auto n = [&](float v) { return std::max(1, int(float(cells) * v / longest + 0.5f)); };
      if (h.x > 1e-3f && h.y > 1e-3f && h.z > 1e-3f) s.object = soft.addSoftBox(d, at, {}, to_p3(h), n(h.x), n(h.y), n(h.z));
    }
  }
  if (s.object < 0) error = "D3 Physics refused it (check the sizes)";
  return s.object >= 0;
}

IPhysics3D::ExtraResult Physics3D_D3::extra_soft(const std::string& verb, const json& p) {
  Soft s;
  s.kind = verb.substr(0, verb.find('_'));
  s.params = p;
  if (s_.softs.size() >= kMaxSofts) return fail("LimitReached", "at most " + std::to_string(kMaxSofts) + " ropes, cloths and soft bodies");
  int points = 0;
  for (const auto& [h, o] : s_.softs) points += sim_->soft().view(o.object).vertices;
  const int cells = p.value("cells", 5) + 1;
  points += s.kind == "rope" ? p.value("segments", 20) + 1 : s.kind == "cloth" ? p.value("nx", 17) * p.value("ny", 17) : cells * cells * cells;
  if (points > kMaxSoftPoints) return fail("LimitReached", "at most " + std::to_string(kMaxSoftPoints) + " points in all ropes, cloth and soft bodies");
  for (const char* key : {"attach", "attach_first", "attach_last"})
    if (p.contains(key) && body_of(p[key].get<EntityId>()) < 0)
      return fail("NotFound", "entity " + p[key].dump() + " has no 3D body");
  for (const char* end : {"first", "last"})
    if (p.contains(std::string("attach_") + end) && p.value(std::string("pin_") + end, false))
      return fail("InvalidParams", std::string("pin_") + end + " and attach_" + end + " exclude each other");
  std::string why;
  const int handle = s_.next_handle;
  if (!make_soft(handle, s, why)) return fail("InvalidParams", why);
  ++s_.next_handle;
  json out{{s.kind, handle}, {"points", sim_->soft().view(s.object).vertices}, {"mass", jout(sim_->soft().mass(s.object))}};
  s_.softs.emplace(handle, std::move(s));
  return done(std::move(out));
}

// ---------------------------------------------------------------- vehicles and characters

json Physics3D_D3::vehicle_report(const Car& c) const {
  const p3::VehicleState& s = c.car.state();
  json wheels = json::array();
  for (int i = 0; i < c.car.wheelCount(); ++i) {
    const p3::WheelState& w = c.car.wheel(i);
    wheels.push_back(json{{"grounded", w.grounded}, {"load", jout(w.load)}, {"skid", jout(w.skid)}, {"spin", jout(w.spin)}, {"steer", jout(w.steer)}});
  }
  return json{{"preset", c.preset}, {"speed", jout(s.speed)}, {"rpm", jout(s.rpm)}, {"gear", s.gear},
              {"wheels_on_ground", s.wheelsOnGround}, {"drift_angle", jout(s.driftAngle)}, {"nitro", jout(s.nitro)},
              {"wheels", std::move(wheels)}};
}

json Physics3D_D3::character_report(const Walker& w) const {
  const p3::CharacterState& s = w.who.state();
  json out{{"mode", mode_name(s.mode)},
           {"position", jout(from_p3(w.who.position()))},
           {"velocity", jout(velocity_of(w))},
           {"ground_normal", jout(from_p3(s.groundNormal))},
           {"height", jout(s.height)},
           {"eye_height", jout(s.eyeHeight)},
           {"pushing", s.pushing},
           {"crushed", s.crushed}};
  if (s.groundBody >= 0 && world().alive(s.groundBody)) out["ground"] = world().userData(s.groundBody);
  return out;
}

IPhysics3D::ExtraResult Physics3D_D3::extra_vehicle(const std::string& verb, const json& p) {
  const EntityId id = p.at("id").get<EntityId>();
  const auto found = s_.cars.find(id);
  if (verb == "vehicle_add") {
    const auto body = s_.bodies.find(id);
    if (body == s_.bodies.end() || body->second.type != BodyType::Dynamic)
      return fail("NotFound", "entity " + std::to_string(id) + " has no dynamic RigidBody3D");
    const auto before = found == s_.cars.end() ? std::optional<Car>{} : std::optional<Car>{found->second};
    Car c;
    c.preset = p.value("preset", std::string("arcade"));
    c.ground = p.value("ground", 0.0f);
    c.def = vehicle_def(c.preset, c.ground);
    s_.cars[id] = std::move(c);
    std::string why;
    if (!remake_body(id, why)) {
      if (before) s_.cars[id] = *before;
      else s_.cars.erase(id);
      return fail("InvalidParams", why);
    }
    refresh_extras();
    json out = vehicle_report(s_.cars.at(id));
    out["mass"] = jout(world().mass(body_of(id)));
    return done(std::move(out));
  }
  if (found == s_.cars.end() || body_of(id) < 0) return fail("NotFound", "entity " + std::to_string(id) + " is no vehicle (physics3d.vehicle_add)");
  p3::VehicleInput& in = found->second.car.input;
  in.throttle = p.value("throttle", in.throttle);
  in.brake = p.value("brake", in.brake);
  in.steer = p.value("steer", in.steer);
  in.handbrake = p.value("handbrake", in.handbrake);
  in.nitro = p.value("nitro", in.nitro);
  in.pitch = p.value("pitch", in.pitch);
  in.roll = p.value("roll", in.roll);
  in.yaw = p.value("yaw", in.yaw);
  return done(vehicle_report(found->second));
}

IPhysics3D::ExtraResult Physics3D_D3::extra_character(const std::string& verb, const json& p) {
  const EntityId id = p.at("id").get<EntityId>();
  const auto found = s_.walkers.find(id);
  if (verb == "character_add") {
    if (s_.bodies.count(id) || s_.parts.count(id))
      return fail("InvalidParams", "entity " + std::to_string(id) + " has a 3D body or collider; a character brings its own shape");
    Walker w;
    if (found != s_.walkers.end()) w = found->second;
    p3::CharacterDef d;
    d.height = p.value("height", d.height);
    d.radius = p.value("radius", d.radius);
    if (d.height < 2 * d.radius) return fail("InvalidParams", "height must be at least twice the radius");
    d.crouchHeight = std::max(2 * d.radius, d.crouchHeight * d.height / 1.8f);
    d.eyeBelowTop *= d.height / 1.8f;
    d.mass = p.value("mass", d.mass);
    d.speed = p.value("speed", d.speed);
    d.sprintSpeed = p.value("sprint_speed", d.sprintSpeed);
    d.jumpHeight = p.value("jump_height", d.jumpHeight);
    d.stepUp = d.stepDown = p.value("step_up", d.stepUp);
    d.maxSlope = p.value("max_slope", d.maxSlope);
    w.def = d;
    // The scene is not at hand here: the command touches the entity, and the sync() that follows
    // puts the character where the entity is.
    if (w.here) w.who.destroy(world());
    w.here = false;
    s_.walkers[id] = std::move(w);
    return done(json{{"id", id}, {"height", jout(d.height)}, {"radius", jout(d.radius)}, {"mass", jout(d.mass)}});
  }
  if (found == s_.walkers.end() || !found->second.here)
    return fail("NotFound", "entity " + std::to_string(id) + " is no character (physics3d.character_add)");
  p3::CharacterInput& in = found->second.who.input;
  in.move = to_p3(jvec(p, "move", from_p3(in.move)));
  in.jump = p.value("jump", in.jump);
  in.sprint = p.value("sprint", in.sprint);
  in.crouch = p.value("crouch", in.crouch);
  return done(character_report(found->second));
}

// ---------------------------------------------------------------- things that break, water, heat

// The box of `sig` as a wall of bricks in running bond, around the same origin.
int Physics3D_D3::brick_wall(EntityId id, const Signature& sig, const p3::BodyDef& def, vec3 brick) {
  const Collider3D& c = *sig.collider;
  const vec3 half{std::fabs(c.half.x * sig.scale.x), std::fabs(c.half.y * sig.scale.y), std::fabs(c.half.z * sig.scale.z)};
  const auto count = [](float a, float b) { return std::clamp(int(std::min(a / b, 1000.0f) + 0.5f), 1, 1000); };
  // The wall runs along the longer of x and z; bricks are as deep as the wall.
  const bool along_x = half.x >= half.z;
  const float length = along_x ? half.x : half.z, depth = along_x ? half.z : half.x;
  const int across = count(length, brick.x), rows = count(half.y, brick.y);
  if (across * rows > 4000) return -1;
  const float bx = length / float(across), by = half.y / float(rows);
  std::vector<p3::PieceDef> pieces;
  const auto put = [&](float x, int row, float hx) {
    p3::PieceDef d;
    const float y = by * float(2 * row + 1) - half.y;
    d.position = along_x ? p3::Vec3{x, y, 0} : p3::Vec3{0, y, x};
    d.half = along_x ? p3::Vec3{hx, by, depth} : p3::Vec3{depth, by, hx};
    pieces.push_back(d);
  };
  for (int r = 0; r < rows; ++r) {
    if (r % 2 == 0 || across == 1) {
      for (int i = 0; i < across; ++i) put(bx * float(2 * i + 1) - length, r, bx);
    } else {  // half a brick at each end
      put(0.5f * bx - length, r, 0.5f * bx);
      for (int i = 1; i < across; ++i) put(bx * float(2 * i) - length, r, bx);
      put(length - 0.5f * bx, r, 0.5f * bx);
    }
  }
  p3::BodyDef d = def;
  d.density = c.density;
  d.friction = c.friction;
  d.restitution = c.restitution;
  d.userData = id;
  p3::BreakableDef how = sim_->fracture().brickWork();
  how.material = s_.breakables.at(id).material;
  return sim_->fracture().addStructure(d, pieces, how);
}

bool Physics3D_D3::make_breakable(EntityId id, int body) {
  return sim_->fracture().makeBreakable(body, s_.breakables.at(id).material);
}

void Physics3D_D3::read_bed() {
  const json& p = *s_.water;
  const double zero = double(jvec(p, "center", {}).y), level = p.value("level", 0.0);
  // From high above; a roof over the water counts as its bed. Nothing below: the given bottom.
  sim_->water().setGroundFrom(world(), zero + level + 1000.0, zero - 1900.0, zero + p.value("bottom", level - 2.0));
}

// The same rays for a pool that is in motion, but only the cells whose bed is another one now are
// told: setGroundFrom() also takes the waves of the moment for the calm level, everywhere, and done
// step after step while a wall falls apart that lets them grow to the height of the pool.
void Physics3D_D3::reread_bed() {
  const json& p = *s_.water;
  p3::WaterSurface& w = sim_->water();
  const double zero = double(jvec(p, "center", {}).y), level = p.value("level", 0.0);
  const p3::DVec3 middle = to_p3d(jvec(p, "center", {}));
  const double cell = double(w.cell()), left = middle.x - 0.5 * w.nx() * cell, back = middle.z - 0.5 * w.nz() * cell;
  const double top = zero + level + 1000.0, bottom = zero - 1900.0;
  for (int j = 0; j < w.nz(); ++j)
    for (int i = 0; i < w.nx(); ++i) {
      double y = zero + p.value("bottom", level - 2.0), from = top;
      p3::QueryFilter filter;
      for (int tries = 0; tries < 8; ++tries) {  // bodies that move are looked through
        const p3::RayHit hit = world().raycast({left + (i + 0.5) * cell, from, back + (j + 0.5) * cell}, {0, float(bottom - from), 0}, filter);
        if (!hit.hit) break;
        if (hit.body == -1 || world().bodyType(hit.body) == p3::BodyType::Static) {
          y = double(hit.point.y);
          break;
        }
        filter.ignoreBody = hit.body;
        from = double(hit.point.y);
      }
      if (std::fabs(y - w.ground(i, j)) > 1e-4) w.setGround(i, j, y);
    }
}

void Physics3D_D3::make_water() {
  const json& p = *s_.water;
  sim_->remove(Module::Water);
  p3::WaterDesc d;
  d.origin = to_p3d(jvec(p, "center", {}));
  d.cell = p.value("cell", 0.5f);
  const json size = p.value("size", json::array({32.0, 32.0}));
  d.nx = std::max(1, int(std::ceil(size[0].get<double>() / double(d.cell) - 1e-3)));
  d.nz = std::max(1, int(std::ceil(size[1].get<double>() / double(d.cell) - 1e-3)));
  d.edge = p.value("edge", std::string("wall")) == "sea" ? p3::WaterDesc::Sea : p3::WaterDesc::Wall;
  d.seaLevel = p.value("level", 0.0f);
  p3::WaterSurface& w = sim_->water(d);
  read_bed();
  w.clear();
  w.fill(d.origin.y + p.value("level", 0.0));
  apply_air_and_gravity();
  apply_values("water/");
}

IPhysics3D::ExtraResult Physics3D_D3::extra_matter(const std::string& verb, const json& p) {
  const auto no_body = [](EntityId id) { return fail("NotFound", "entity " + std::to_string(id) + " has no 3D body"); };
  const vec3 at = jvec(p, "at", {});

  if (verb == "breakable_set") {
    const EntityId id = p.at("id").get<EntityId>();
    const auto body = s_.bodies.find(id);
    if (body == s_.bodies.end()) return no_body(id);
    Breakable b;
    b.material = number_of(kBrittle, p.value("material", std::string(p.contains("brick") ? "brick" : "concrete")));
    if (p.contains("brick")) {
      const Signature& sig = body->second.sig;
      b.brick = jvec(p, "brick", {});
      if (!(b.brick->x > 0.005f && b.brick->y > 0.005f && b.brick->z > 0.0f))
        return fail("InvalidParams", "brick half extents must be positive (at least 5 mm)");
      if (!sig.collider || sig.collider->shape != ColliderShape3::Box || sig.collider->sensor || !body->second.parts.empty())
        return fail("InvalidParams", "bricks need an entity with exactly one solid box collider");
    }
    const auto old = s_.breakables.find(id);
    const auto before = old == s_.breakables.end() ? std::optional<Breakable>{} : std::optional<Breakable>{old->second};
    s_.breakables[id] = b;
    const auto undo = [&] {
      if (before) s_.breakables[id] = *before;
      else s_.breakables.erase(id);
    };
    const bool fresh = !sim_->has(Module::Debris);
    std::string why;
    if (!remake_body(id, why)) {
      undo();
      return fail("InvalidParams", why);
    }
    const int now = body_of(id);
    if (!sim_->fracture().isBreakable(now)) {
      undo();
      return fail("InvalidParams", "nothing in it can break (boxes, spheres, capsules, cylinders and hulls can)");
    }
    if (fresh) apply_values("fracture/");
    refresh_extras();
    return done(json{{"id", id}, {"material", name_of(kBrittle, b.material)}, {"pieces", world().shapes(now).size()}, {"mass", jout(world().mass(now))}});
  }
  if (verb == "explode") {
    if (!finite3(at)) return fail("InvalidParams", "at must be finite");
    sim_->explode(to_p3d(at), p.at("joules").get<double>());
    return done(json{{"at", jout(at)}, {"joules", p["joules"]}});
  }
  if (verb == "water_set") {
    if (!p.value("on", true)) {
      s_.water.reset();
      sim_->remove(Module::Water);
      return done(json{{"on", false}});
    }
    const double cell = p.value("cell", 0.5);
    const json size = p.value("size", json::array({32.0, 32.0}));
    if (size[0].get<double>() > cell * kMaxWaterCells || size[1].get<double>() > cell * kMaxWaterCells)
      return fail("InvalidParams", "more than 512 cells along one side: use a larger cell or a smaller size");
    if (p.value("bottom", -1e9) > p.value("level", 0.0) && p.value("edge", std::string("wall")) == "sea")
      return fail("InvalidParams", "bottom is above level");
    s_.water = p;
    make_water();
    const p3::WaterSurface& w = sim_->water();
    return done(json{{"on", true},
                     {"size", json::array({jout(float(w.nx()) * w.cell()), jout(float(w.nz()) * w.cell())})},
                     {"cells", json::array({w.nx(), w.nz()})},
                     {"volume", w.volume()}});
  }
  if (verb == "water_sample") {
    if (!s_.water) return fail("NotFound", "there is no water (physics3d.water_set)");
    const p3::WaterSample s = sim_->water().sample(double(at.x), double(at.z));
    return done(json{{"wet", s.wet}, {"surface", s.surface}, {"depth", jout(s.depth)}, {"normal", jout(from_p3(s.normal))}, {"velocity", jout(from_p3(s.velocity))}});
  }
  if (verb == "burnable_set") {
    const EntityId id = p.at("id").get<EntityId>();
    const int body = body_of(id);
    if (body < 0) return no_body(id);
    if (!s_.bodies.count(id)) return fail("InvalidParams", "entity " + std::to_string(id) + " is a part of another body; heat belongs to the whole body");
    Burnable b;
    b.material = std::uint8_t(number_of(kHeated, p.value("material", std::string("wood"))));
    b.temperature = p.value("temperature", b.temperature);
    s_.burnables[id] = b;  // serial 0: bound below
    refresh_extras();
    if (!air().bodyState(body).bound) {
      s_.burnables.erase(id);
      return fail("InvalidParams", "D3 Physics did not take the body");
    }
    return done(json{{"id", id}, {"material", name_of(kHeated, b.material)}, {"temperature", jout(b.temperature)}});
  }
  if (verb == "burner_add" || verb == "ignite") {
    // Beyond its grid nothing at all would happen.
    const double reach = 8.0e6 * double(air().params.cellSize), far = double(std::max({std::fabs(at.x), std::fabs(at.y), std::fabs(at.z)}));
    if (!(far < reach)) return fail("InvalidParams", "at is outside the air D3 Physics can simulate (" + std::to_string(int(reach / 1000)) + " km)");
  }
  if (verb == "burner_add") {
    if (s_.burners.size() >= kMaxBurners) return fail("LimitReached", "at most " + std::to_string(kMaxBurners) + " burners");
    Burner b;
    b.source.position = to_p3d(at);
    b.source.radius = p.value("radius", b.source.radius);
    b.source.gas = p.value("gas", std::string());
    b.source.moles = b.source.gas.empty() ? 0.0f : p.value("moles", 0.0f);
    b.source.heat = p.value("heat", 0.0f);
    if (!(b.source.moles > 0) && !(b.source.heat > 0)) return fail("InvalidParams", "a burner needs gas with moles, or heat");
    if (!b.source.gas.empty()) {  // a source of an unknown gas would silently give nothing: ask elsewhere first
      p3::EnvParams small;
      small.maxBricks = 8;
      p3::Environment probe(small);
      if (!probe.addGas({}, 0.3f, b.source.gas, 1e-3)) return fail("NotFound", "'" + b.source.gas + "' is no gas D3 Physics knows");
    }
    b.live = air().addSource(b.source);
    const int handle = s_.next_handle++;
    s_.burners.emplace(handle, std::move(b));
    return done(json{{"burner", handle}});
  }
  if (verb == "ignite") {
    if (s_.pilots.size() >= kMaxPilots) return fail("LimitReached", "at most " + std::to_string(kMaxPilots) + " pilot flames at once");
    air();
    s_.pilots.push_back({at, p.value("radius", 0.3f), p.value("seconds", 1.0)});
    return done(json{{"at", jout(at)}});
  }
  if (!sim_->has(Module::Air))  // air_sample
    return fail("NotFound", "no air is simulated yet (physics3d.burner_add, burnable_set or ignite start it)");
  const p3::AirSample s = sim_->air().at(to_p3d(at));
  return done(json{{"temperature", jout(s.temperature)}, {"velocity", jout(from_p3(s.velocity))}, {"overpressure", jout(s.overpressure)},
                   {"density", jout(s.density)}, {"oxygen", jout(s.oxygen)}, {"smoke", jout(s.extinction)}, {"flame", jout(s.flame)}, {"solid", s.solid}});
}

IPhysics3D::ExtraResult Physics3D_D3::extra_remove(const json& p) {
  const std::string kind = p.at("kind").get<std::string>();
  const std::uint64_t id = p.at("id").get<std::uint64_t>();
  const auto none = [&] { return fail("NotFound", "no " + kind + " " + std::to_string(id)); };
  const auto whole_again = [&](bool chassis) {
    std::string why;
    if (chassis && s_.bodies.count(id) && !remake_body(id, why)) Log::warn("physics3d: {}", why);
    refresh_extras();
  };
  if (kind == "vehicle") {
    if (!s_.cars.erase(id)) return none();
    whole_again(true);
  } else if (kind == "breakable") {
    if (!s_.breakables.erase(id)) return none();
    whole_again(true);
  } else if (kind == "character") {
    const auto w = s_.walkers.find(id);
    if (w == s_.walkers.end()) return none();
    if (w->second.here) w->second.who.destroy(world());
    s_.walkers.erase(w);
    s_.bodies_went = true;
  } else if (kind == "burnable") {
    if (!s_.burnables.erase(id)) return none();
    for (int b : world().bodies())
      if (world().userData(b) == id) air().unbindBody(b);
  } else if (kind == "burner") {
    const auto b = s_.burners.find(int(id));
    if (b == s_.burners.end()) return none();
    air().removeSource(b->second.live);
    s_.burners.erase(b);
  } else {
    const auto s = s_.softs.find(int(id));
    if (s == s_.softs.end() || s->second.kind != kind) return none();
    sim_->soft().destroy(s->second.object);
    s_.softs.erase(s);
  }
  return done(json{{"removed", id}, {"kind", kind}});
}

// ---------------------------------------------------------------- quality, properties, report

// Everything that can be set, in a fixed order. Built anew each time: parts come and go.
void Physics3D_D3::registry(PropertyRegistry& reg) const {
  sim_->registerProperties(reg, "");
  // The registry wants to write; what it points at belongs to this object.
  auto& s = const_cast<State&>(s_);
  for (auto& [id, c] : s.cars) c.car.registerProperties(reg, "vehicle/" + std::to_string(id) + "/");
  for (auto& [id, w] : s.walkers)
    if (w.here) w.who.registerProperties(reg, "character/" + std::to_string(id) + "/");
}

void Physics3D_D3::apply_values(const std::string& prefix) {
  bool any = false;
  for (const auto& [path, v] : s_.values) any = any || path.starts_with(prefix);
  if (!any) return;
  PropertyRegistry reg;
  registry(reg);
  for (const auto& [path, v] : s_.values)
    if (path.starts_with(prefix)) reg.set(path, v);  // of a part that is not there (yet): nothing
}

IPhysics3D::ExtraResult Physics3D_D3::extra_tuning(const std::string& verb, const json& p) {
  if (verb == "quality_set") {
    p3::Governor& g = sim_->governor;
    const bool adaptive = p.value("adaptive", p.contains("rung") ? false : g.params.fixed < 0);
    if (adaptive && p.contains("rung")) return fail("InvalidParams", "rung is for a fixed quality; adaptive finds its own");
    g.params.budgetMs = p.value("budget_ms", g.params.budgetMs);
    g.params.fixed = adaptive ? -1 : p.value("rung", std::max(0, g.params.fixed));
    return done(json{{"adaptive", adaptive}, {"rung", g.rung()}, {"budget_ms", jout(g.params.budgetMs)}});
  }
  PropertyRegistry reg;
  registry(reg);
  if (verb == "properties") {
    json out = json::array();
    for (const Property* q : reg.list(p.value("prefix", std::string()))) {
      const double v = q->get();
      json j{{"path", q->path}, {"type", type_name(q->type)}, {"value", std::isfinite(v) ? json(v) : json(nullptr)},
             {"writable", q->access == PropAccess::Live && bool(q->set)}, {"description", q->description}};
      if (!q->units.empty() && q->units != "1") j["units"] = q->units;
      if (q->access == PropAccess::Live && q->set) {
        j["min"] = q->min;
        j["max"] = q->max;
      }
      out.push_back(std::move(j));
    }
    return done(json{{"properties", std::move(out)}});
  }
  const std::string path = p.at("path").get<std::string>();  // property_set
  const double value = p.at("value").get<double>();
  const Property* q = reg.find(path);
  if (!q) return fail("NotFound", "no property '" + path + "' (physics3d.properties lists them; a part shows up once it is in use)");
  if (q->access != PropAccess::Live || !q->set) return fail("ReadOnly", "'" + path + "' cannot be changed while the world runs");
  const double before = q->get();
  if (reg.set(path, value) != PropResult::Ok) {
    char text[128];
    std::snprintf(text, sizeof text, "%g is outside %g .. %g", value, q->min, q->max);
    return fail("InvalidParams", "'" + path + "': " + text);
  }
  if (path.starts_with("world/gravity/")) {
    set_gravity(from_p3(world().params.gravity));  // one gravity for everything
  } else {
    std::erase_if(s_.values, [&](const auto& kept) { return kept.first == path; });
    s_.values.emplace_back(path, value);
  }
  return done(json{{"path", path}, {"value", q->get()}, {"previous", before}});
}

json Physics3D_D3::report() const {
  json joints = json::array(), softs = json::array(), cars = json::array(), walkers = json::array(), brittle = json::array(),
       hot = json::array(), burners = json::array();
  for (const auto& [h, j] : s_.joints) {
    const bool live = j.live >= 0 && world().jointAlive(j.live);
    json e{{"joint", h}, {"kind", j.kind}, {"a", j.a}, {"active", live}};
    if (j.b != kNoEntity) e["b"] = j.b;
    if (live) {
      e["position"] = jout(world().jointPosition(j.live));
      e["force"] = jout(world().jointForce(j.live));
    }
    joints.push_back(std::move(e));
  }
  for (const auto& [h, s] : s_.softs) {
    const p3::SoftWorld& w = sim_->soft();
    softs.push_back(json{{"handle", h}, {"kind", s.kind}, {"points", w.view(s.object).vertices}, {"center", jout(from_p3(w.centerOfMass(s.object)))}});
  }
  for (const auto& [id, c] : s_.cars) {
    json e = vehicle_report(c);
    e["id"] = id;
    e["active"] = body_of(id) >= 0;
    e.erase("wheels");
    cars.push_back(std::move(e));
  }
  for (const auto& [id, w] : s_.walkers) {
    json e = character_report(w);
    e["id"] = id;
    e["active"] = w.here;
    walkers.push_back(std::move(e));
  }
  for (const auto& [id, b] : s_.breakables) {
    int pieces = 0;
    const int own = body_of(id);
    for (int body : world().bodies())
      if (body != own && world().userData(body) == id) ++pieces;
    brittle.push_back(json{{"id", id}, {"material", name_of(kBrittle, b.material)}, {"whole", own >= 0 && pieces == 0}, {"loose_pieces", pieces}});
  }
  for (const auto& [id, b] : s_.burnables) {
    json e{{"id", id}, {"material", name_of(kHeated, b.material)}, {"active", false}};
    if (const int body = body_of(id); body >= 0 && sim_->has(Module::Air)) {
      const p3::EnvBodyState s = sim_->air().bodyState(body);
      e["active"] = s.bound;
      e["temperature"] = jout(s.temperature);
      e["burning"] = s.burning;
      e["melted"] = jout(s.melted);
      e["fuel"] = jout(s.fuel);
    }
    hot.push_back(std::move(e));
  }
  for (const auto& [h, b] : s_.burners) burners.push_back(json{{"burner", h}, {"at", jout(from_p3(b.source.position))}, {"gas", b.source.gas}});
  json water{{"on", s_.water.has_value()}};
  if (s_.water) water["volume"] = sim_->water().volume();
  return json{{"joints", std::move(joints)},     {"soft", std::move(softs)},       {"vehicles", std::move(cars)},
              {"characters", std::move(walkers)}, {"breakables", std::move(brittle)}, {"burnables", std::move(hot)},
              {"burners", std::move(burners)},   {"water", std::move(water)},
              {"wind", {{"velocity", jout(s_.wind)}, {"gust", jout(s_.gust)}}},
              {"quality", {{"adaptive", sim_->governor.params.fixed < 0}, {"rung", sim_->governor.rung()}}}};
}

IPhysics3D::ExtraResult Physics3D_D3::extra(const std::string& verb, const json& p) {
  if (verb == "explain") {
    const EntityId a = p.at("a").get<EntityId>(), b = p.at("b").get<EntityId>();
    const int ba = body_of(a), bb = body_of(b);
    if (ba < 0) return fail("NotFound", "entity " + std::to_string(a) + " has no 3D body");
    if (bb < 0) return fail("NotFound", "entity " + std::to_string(b) + " has no 3D body");
    bool touch = false;
    for (const Contact3& c : touching()) touch = touch || (c.a == std::min(a, b) && c.b == std::max(a, b));
    std::string text = world().explainContact(ba, bb);
    const std::string why = world().whyNotColliding(ba, bb);
    if (!why.empty() && why != text) text += (text.empty() ? "" : "\n") + why;
    return done(json{{"touching", touch}, {"text", text}});
  }
  if (verb == "joint_add") return extra_joint(p);
  if (verb == "joint_remove") {
    const auto it = s_.joints.find(p.at("joint").get<int>());
    if (it == s_.joints.end()) return fail("NotFound", "no joint " + p["joint"].dump());
    if (it->second.live >= 0) world().destroyJoint(it->second.live);  // an old number is harmless
    if (const int a = body_of(it->second.a); a >= 0) world().wake(a);
    if (const int b = body_of(it->second.b); b >= 0) world().wake(b);
    s_.joints.erase(it);
    return done(json{{"removed", p["joint"]}});
  }
  if (verb == "rope_add" || verb == "cloth_add" || verb == "soft_add") return extra_soft(verb, p);
  if (verb == "rope_detach") {
    const auto it = s_.softs.find(p.at("rope").get<int>());
    if (it == s_.softs.end() || it->second.kind != "rope") return fail("NotFound", "no rope " + p["rope"].dump());
    Soft& s = it->second;
    p3::SoftWorld& soft = sim_->soft();
    const std::string end = p.value("end", std::string("both"));
    json out = json::array();
    const auto let_go = [&](const char* name, int vertex, bool& free) {
      if (end != "both" && end != name) return;
      if (soft.pinned(s.object, vertex)) out.push_back(name);
      soft.unpin(s.object, vertex);
      std::erase_if(s.pins, [&](const Pin& q) { return q.vertex == vertex; });
      free = true;
    };
    let_go("first", 0, s.free_first);
    let_go("last", soft.ropeEnd(s.object), s.free_last);
    if (out.empty()) return fail("InvalidParams", "nothing holds that end");
    soft.wake(s.object);
    return done(json{{"rope", p["rope"]}, {"detached", std::move(out)}});
  }
  if (verb == "extras_clear") {
    const std::size_t had = s_.softs.size();
    s_.softs.clear();
    sim_->remove(Module::Soft);
    return done(json{{"removed", had}});
  }
  if (verb == "wind_set") {
    s_.wind = jvec(p, "velocity", {});
    s_.gust = p.value("gust", 0.0f);
    apply_air_and_gravity();
    return done(json{{"velocity", jout(s_.wind)}, {"gust", jout(s_.gust)}});
  }
  if (verb == "extras") return done(report());
  if (verb == "vehicle_add" || verb == "vehicle_drive") return extra_vehicle(verb, p);
  if (verb == "character_add" || verb == "character_move") return extra_character(verb, p);
  if (verb == "breakable_set" || verb == "explode" || verb == "water_set" || verb == "water_sample" || verb == "burnable_set" ||
      verb == "burner_add" || verb == "ignite" || verb == "air_sample")
    return extra_matter(verb, p);
  if (verb == "extension_remove") return extra_remove(p);
  if (verb == "quality_set" || verb == "properties" || verb == "property_set") return extra_tuning(verb, p);
  return IPhysics3D::extra(verb, p);
}

std::vector<PhysicsExtension> Physics3D_D3::extensions() const {
  static const std::vector<PhysicsExtension> list = [] {
    // A small world with every part: its properties are the ones, its values are the defaults.
    p3::Simulation sim;
    p3::WaterDesc pond;
    pond.nx = pond.nz = 16;
    sim.water(pond);
    sim.soft();
    sim.fracture();
    sim.air();
    PropertyRegistry reg;
    sim.registerProperties(reg, "");
    p3::Vehicle car(sim.world, p3::vehiclePreset(p3::VehiclePreset::Arcade), p3::DVec3{});
    car.registerProperties(reg, "vehicle/<id>/");
    p3::Character walker(sim.world, {}, p3::DVec3{10, 0, 0});
    walker.registerProperties(reg, "character/<id>/");
    const json none = json::object();
    return std::vector<PhysicsExtension>{
        {"d3.world", "0.1", "the solver: sleeping, friction of the ground plane, sub-steps", schema_of(reg, "world/")},
        {"d3.explain", "0.1", "why two bodies do or do not collide: physics3d.explain", none},
        {"d3.snapshot", "0.1", "exact copy of the world with everything in it (clone)", none},
        {"d3.joints", "0.1", "ball, hinge, weld, slider, distance, rope: physics3d.joint_add", none},
        {"d3.soft", "0.1", "ropes, cloth, soft bodies: physics3d.rope_add, cloth_add, soft_add", schema_of(reg, "soft/")},
        {"d3.vehicle", "0.1", "cars, trucks, tanks, motorcycles: physics3d.vehicle_add, vehicle_drive", schema_of(reg, "vehicle/<id>/")},
        {"d3.character", "0.1", "walking characters: physics3d.character_add, character_move", schema_of(reg, "character/<id>/")},
        {"d3.breakable", "0.1", "things that break, brick walls, explosions: physics3d.breakable_set, explode", schema_of(reg, "fracture/")},
        {"d3.water", "0.1", "water with waves and floating bodies: physics3d.water_set", schema_of(reg, "water/")},
        {"d3.fire", "0.1", "air, heat, fire, smoke: physics3d.burnable_set, burner_add, ignite", schema_of(reg, "air/")},
        {"d3.quality", "0.1", "fixed or adaptive quality: physics3d.quality_set", schema_of(reg, "governor/")}};
  }();
  return list;
}

void Physics3D_D3::surfaces(std::vector<Surface3>& out) const {
  out.clear();
  for (const auto& [h, s] : s_.softs) {
    const p3::SoftView v = sim_->soft().view(s.object);
    Surface3 f;
    f.kind = s.kind;
    f.handle = h;
    f.points.reserve(std::size_t(v.vertices));
    for (int i = 0; i < v.vertices; ++i) f.points.push_back(from_p3(p3::moved(v.origin, v.at(i))));
    f.indices.assign(v.indices, v.indices + v.indexCount);
    out.push_back(std::move(f));
  }
  if (!s_.water) return;
  // Water: a point in the middle of every cell, triangles where there is any.
  const p3::WaterSurface& w = sim_->water();
  std::vector<float> height;
  w.copyHeights(height);
  const p3::DVec3 mid = w.centre();
  const double cell = double(w.cell()), left = mid.x - 0.5 * cell * (w.nx() - 1), back = mid.z - 0.5 * cell * (w.nz() - 1);
  Surface3 f;
  f.kind = "water";
  f.points.reserve(height.size());
  for (int j = 0; j < w.nz(); ++j)
    for (int i = 0; i < w.nx(); ++i)
      f.points.push_back({float(left + cell * i), float(mid.y + double(height[std::size_t(j * w.nx() + i)])), float(back + cell * j)});
  for (int j = 0; j + 1 < w.nz(); ++j)
    for (int i = 0; i + 1 < w.nx(); ++i) {
      if (!(w.depth(i, j) > 0 || w.depth(i + 1, j) > 0 || w.depth(i, j + 1) > 0 || w.depth(i + 1, j + 1) > 0)) continue;
      const std::uint32_t a = std::uint32_t(j * w.nx() + i), b = a + 1, c = a + std::uint32_t(w.nx()), d = c + 1;
      f.indices.insert(f.indices.end(), {a, c, b, b, c, d});  // up is outside
    }
  out.push_back(std::move(f));
}

}  // namespace d3
