// IPhysics3D on D3 Physics: bodies, contacts, queries. Which entity gets a body, compound
// bodies and the rules of sync() are those of physics2d/physics_d3.cpp on purpose.
// Bodies are created in entity id order, so the world and its events repeat on every run.
#include "physics3d/physics_d3.h"

#include <set>

#include "core/hash.h"
#include "core/log.h"
#include "physics3d/physics_d3_impl.h"

namespace d3 {

namespace {

constexpr std::uint64_t kNobody = ~std::uint64_t{0};  // userData of a shape that is no entity's (ballast)
constexpr float kMaxSize = 1.0e6f;                    // m, D3 Physics refuses larger things

// The entity whose body carries `id`'s collider when `id` has no RigidBody3D of its own.
EntityId owner_of(const Scene& scene, EntityId id) {
  const Entity* e = scene.find(id);
  std::size_t guard = 0;
  for (const Entity* a = e ? scene.find(e->parent) : nullptr; a && guard <= kMaxHierarchyDepth;
       a = scene.find(a->parent), ++guard)
    if (a->body3) return a->id;
  return kNoEntity;
}

bool has_own_body(const Scene& scene, const Entity& e) {
  return e.body3 || (e.collider3 && owner_of(scene, e.id) == kNoEntity);
}

// Non-finite or absurd poses never reach the solver.
bool sane_pose(const Transform3D& w) {
  constexpr float kMaxCoord = 1.0e9f;
  return finite3(w.pos) && finite4(w.rot) && finite3(w.scale) && std::fabs(w.pos.x) <= kMaxCoord &&
         std::fabs(w.pos.y) <= kMaxCoord && std::fabs(w.pos.z) <= kMaxCoord;
}

bool same_pose(const Transform3D& a, const Transform3D& b) { return a.pos == b.pos && a.rot == b.rot; }

std::string label(const Entity& e) { return "entity " + std::to_string(e.id) + " '" + e.name + "'"; }

// A collider with its scale applied, ready for the world.
struct Cooked {
  p3::ShapeType type = p3::ShapeType::Box;
  p3::Vec3 half;
  float radius = 0, half_height = 0;
  std::shared_ptr<const p3::Hull> hull;
  std::shared_ptr<const p3::TriMesh> mesh;
  std::shared_ptr<const p3::HeightField> field;
};

// False with the reason if there is no such shape.
bool cook(const Collider3D& c, vec3 scale, bool moves, Cooked& out, std::string& why) {
  const vec3 s{std::fabs(scale.x), std::fabs(scale.y), std::fabs(scale.z)};
  const auto fits = [](float v) { return v > 1.0e-6f && v <= kMaxSize; };
  const auto too_big_or_flat = [&why](const char* what) {
    why = std::string(what) + " has a size of zero or beyond 1e6 m after scaling";
    return false;
  };
  if ((c.shape == ColliderShape3::Mesh || c.shape == ColliderShape3::HeightField) && moves) {
    why = "a mesh or heightfield needs a static or kinematic body (use hull or several colliders for moving things)";
    return false;
  }
  std::vector<p3::Vec3> points;
  if (c.shape == ColliderShape3::Hull || c.shape == ColliderShape3::Mesh) {
    points.reserve(c.points.size());
    for (const vec3& p : c.points) points.push_back({p.x * scale.x, p.y * scale.y, p.z * scale.z});
  }
  switch (c.shape) {
    case ColliderShape3::Box:
      out.type = p3::ShapeType::Box;
      out.half = {c.half.x * s.x, c.half.y * s.y, c.half.z * s.z};
      return (fits(out.half.x) && fits(out.half.y) && fits(out.half.z)) || too_big_or_flat("box");
    case ColliderShape3::Sphere:
      out.type = p3::ShapeType::Sphere;
      out.radius = c.radius * std::max({s.x, s.y, s.z});
      return fits(out.radius) || too_big_or_flat("sphere");
    case ColliderShape3::Capsule:
      out.type = p3::ShapeType::Capsule;
      out.radius = c.radius * std::max(s.x, s.z);
      out.half_height = c.half_height * s.y;
      return (fits(out.radius) && out.half_height >= 0.0f && out.half_height <= kMaxSize) || too_big_or_flat("capsule");
    case ColliderShape3::Cylinder:
      out.type = p3::ShapeType::Hull;
      out.radius = c.radius * std::max(s.x, s.z);
      out.half_height = c.half_height * s.y;
      if (!fits(out.radius) || !fits(out.half_height)) return too_big_or_flat("cylinder");
      out.hull = p3::makeCylinderHull(out.radius, out.half_height);
      break;
    case ColliderShape3::Hull:
      out.type = p3::ShapeType::Hull;
      out.hull = p3::buildHull(points.data(), int(points.size()));
      if (!out.hull) {
        why = "hull needs at least 4 points that do not lie in one plane";
        return false;
      }
      break;
    case ColliderShape3::Mesh: {
      if (c.indices.empty() || c.indices.size() % 3 != 0) {
        why = "mesh needs 3 indices per triangle";
        return false;
      }
      std::vector<std::uint32_t> tris;
      tris.reserve(c.indices.size());
      for (int i : c.indices) {
        if (i < 0 || std::size_t(i) >= points.size()) {
          why = "mesh index " + std::to_string(i) + " is not a point (there are " + std::to_string(points.size()) + ")";
          return false;
        }
        tris.push_back(std::uint32_t(i));
      }
      if (scale.x * scale.y * scale.z < 0.0f)  // mirrored: the outside must stay outside
        for (std::size_t i = 0; i < tris.size(); i += 3) std::swap(tris[i + 1], tris[i + 2]);
      out.type = p3::ShapeType::Mesh;
      out.mesh = p3::buildMesh(points.data(), int(points.size()), tris.data(), int(tris.size() / 3));
      if (!out.mesh || out.mesh->triangleCount() == 0) {
        why = "mesh has no triangle with an area";
        return false;
      }
      break;
    }
    case ColliderShape3::HeightField: {
      if (c.columns < 2 || c.rows < 2 || std::size_t(c.columns) * std::size_t(c.rows) != c.heights.size()) {
        why = "heightfield needs columns * rows heights (at least 2 x 2), got " + std::to_string(c.columns) + " x " +
              std::to_string(c.rows) + " and " + std::to_string(c.heights.size()) + " heights";
        return false;
      }
      if (scale.x != scale.z || !(scale.x > 0.0f)) {
        why = "heightfield needs the same positive scale along x and z";
        return false;
      }
      if (!fits(c.cell * scale.x) || !fits(c.cell * scale.x * float(std::max(c.columns, c.rows))))
        return too_big_or_flat("heightfield");
      std::vector<float> h = c.heights;
      for (float& v : h) v *= scale.y;
      out.type = p3::ShapeType::HeightField;
      out.field = p3::makeHeightField(c.columns, c.rows, c.cell * scale.x, std::move(h));
      if (!out.field) {
        why = "D3 Physics refused the heightfield";
        return false;
      }
      break;
    }
  }
  return true;
}

int attach(p3::World& w, int body, const p3::ShapeDef& d, const Cooked& c) {
  switch (c.type) {
    case p3::ShapeType::Box: return w.attachBox(body, d, c.half);
    case p3::ShapeType::Sphere: return w.attachSphere(body, d, c.radius);
    case p3::ShapeType::Capsule: return w.attachCapsule(body, d, c.half_height, c.radius);
    case p3::ShapeType::Hull: return w.attachHull(body, d, c.hull);
    case p3::ShapeType::Mesh: return w.attachMesh(body, d, c.mesh);
    case p3::ShapeType::HeightField: return w.attachHeightField(body, d, c.field);
    case p3::ShapeType::Voxels:
    case p3::ShapeType::Plane: break;
  }
  return -1;
}

}  // namespace

Physics3D_D3::Physics3D_D3() { make_sim(); }
Physics3D_D3::~Physics3D_D3() = default;

void Physics3D_D3::make_sim() {
  p3::Governor quality;
  quality.params.fixed = 0;  // full quality, nothing measured: the same bits everywhere
  if (sim_) quality.params = sim_->governor.params;
  sim_ = std::make_unique<p3::Simulation>();  // one thread
  sim_->governor.params = quality.params;
  set_gravity(s_.gravity);
}

void Physics3D_D3::set_gravity(vec3 g) {
  s_.gravity = g;
  world().params.gravity = to_p3(g);
  apply_air_and_gravity();
}

bool Physics3D_D3::build(const Scene& scene, std::string& error) {
  (void)error;  // what cannot be built is left out with a warning
  s_.bodies.clear();
  s_.parts.clear();
  s_.contacts.clear();
  s_.shape_pairs.clear();
  s_.pairs.clear();
  s_.bodies_went = false;
  make_sim();
  for (const auto& [id, e] : scene.entities()) {  // std::map: id order
    if (!has_own_body(scene, e)) continue;
    std::string why;
    if (!create_body(scene, id, e, nullptr, why)) Log::warn("physics3d: {}", why);
  }
  sync_walkers(scene, nullptr);
  rebuild_extras();
  return true;
}

bool Physics3D_D3::create_body(const Scene& scene, EntityId id, const Entity& e, const Motion* carry,
                               std::string& error) {
  const Transform3D w = scene.world_transform3(id);
  if (!sane_pose(w)) {
    error = label(e) + ": world position/rotation/scale is not finite or beyond 1e9 (check the parents); no 3D body";
    return false;
  }
  return make_body(id, label(e), Signature{e.body3, e.collider3, w.scale}, parts_of(scene, id, w), w, carry, error);
}

bool Physics3D_D3::make_body(EntityId id, const std::string& name, const Signature& sig, std::vector<Part> parts,
                             const Transform3D& w, const Motion* carry, std::string& error) {
  const BodyType type = sig.body ? sig.body->type : BodyType::Static;
  const bool dynamic = type == BodyType::Dynamic;
  std::string why;
  Cooked own;
  if (sig.collider && !cook(*sig.collider, sig.scale, dynamic, own, why)) {
    error = name + ": " + why + "; no 3D body";
    return false;
  }

  p3::BodyDef bd;
  bd.type = dynamic ? p3::BodyType::Dynamic
                    : type == BodyType::Kinematic ? p3::BodyType::Kinematic : p3::BodyType::Static;
  bd.position = to_p3d(w.pos);
  bd.rotation = to_p3(w.rot);
  bd.userData = id;
  if (sig.body) {
    const RigidBody3D& rb = *sig.body;
    bd.gravityScale = rb.gravity_scale;
    bd.linearDamping = rb.linear_damping;
    bd.angularDamping = rb.angular_damping;
    bd.lockAngular = rb.fixed_rotation ? 7 : 0;
    bd.bullet = rb.bullet;
  }
  const auto car = s_.cars.find(id);
  const auto brittle = s_.breakables.find(id);
  const bool bricks = brittle != s_.breakables.end() && brittle->second.brick && sig.collider &&
                      sig.collider->shape == ColliderShape3::Box && !sig.collider->sensor && parts.empty();
  int body = -1, hidden = -1;
  bool shaped = false, solid = false;
  if (bricks) {
    body = brick_wall(id, sig, bd, *brittle->second.brick);
    shaped = solid = body >= 0;
  } else if (dynamic && car != s_.cars.end() && !sig.collider && parts.empty()) {
    // The body of the preset, with its centre of mass where a car has it.
    body = p3::makeChassis(world(), car->second.def.chassis, bd);
    shaped = solid = body >= 0;
    if (shaped) hidden = world().shapes(body).back();  // its ballast is attached last
  }
  if (body < 0) body = world().createBody(bd);
  if (body < 0) {
    error = name + ": D3 Physics refused the body";
    return false;
  }

  const auto add = [&](EntityId who, const Collider3D& c, const Cooked& shape, vec3 pos, vec4 rot) {
    p3::ShapeDef sd;
    sd.position = to_p3(pos);
    sd.rotation = to_p3(rot);
    sd.density = c.density;
    sd.friction = c.friction;
    sd.restitution = c.restitution;
    sd.sensor = c.sensor;
    // A trigger also sees characters: their proxy asks for this bit (character.h, proxyFilter).
    if (c.sensor) sd.filter.category |= 0x80000000u;
    sd.userData = who;
    if (attach(world(), body, sd, shape) < 0) return false;
    solid = solid || !c.sensor;
    return true;
  };
  if (!shaped && sig.collider && !add(id, *sig.collider, own, {}, {0, 0, 0, 1})) {
    world().destroyBody(body);
    error = name + ": D3 Physics refused the collider; no 3D body";
    return false;
  }
  for (const Part& p : parts) {
    Cooked shape;
    why = "D3 Physics refused the collider";
    if (cook(p.collider, p.scale, dynamic, shape, why) && add(p.id, p.collider, shape, p.pos, p.rot))
      s_.parts[p.id] = id;
    else
      Log::warn("physics3d: entity {} (a part of {}): {}; left out", p.id, name, why);
  }
  if (dynamic) {
    const float mass = sig.body->mass;
    if (!solid) {
      // Nothing solid gives it a mass, and D3 Physics does not move a body without one: a small
      // ball that touches nothing and that no ray sees.
      constexpr float kRadius = 0.05f;
      p3::ShapeDef sd;
      sd.density = (mass > 0.0f ? mass : 1.0f) / (4.18879f * kRadius * kRadius * kRadius);
      sd.filter = {0, 0, 0};
      sd.userData = kNobody;
      hidden = world().attachSphere(body, sd, kRadius);
    }
    if (mass > 0.0f) world().setMass(body, mass);
  }
  if (sig.body && type != BodyType::Static) {  // after the shapes: the velocity is that of the center of mass
    world().setLinearVelocity(body, to_p3(carry ? carry->velocity : sig.body->velocity));
    world().setAngularVelocity(body, to_p3(carry ? carry->angular : sig.body->angular_velocity));
  }
  if (brittle != s_.breakables.end() && !bricks && !make_breakable(id, body))
    Log::warn("physics3d: {}: nothing in it can break (boxes, spheres, capsules, cylinders and hulls can)", name);
  if (type == BodyType::Static) s_.statics_changed = true;
  s_.bodies[id] = Body{body, ++s_.serial, type, sig, std::move(parts), hidden, w};
  return true;
}

bool Physics3D_D3::remake_body(EntityId id, std::string& error) {
  auto it = s_.bodies.find(id);
  if (it == s_.bodies.end()) {
    error = "entity " + std::to_string(id) + " has no 3D body";
    return false;
  }
  const Signature sig = it->second.sig;
  const std::vector<Part> parts = it->second.parts;
  const Transform3D seen = it->second.pose;
  Transform3D now = seen;
  Motion keep;
  const bool moving = motion(id, keep.velocity, keep.angular);
  if (moving) {  // still there: where it is now, not where the scene last saw it
    now.pos = from_p3(world().worldPosition(it->second.id));
    now.rot = from_p3(world().rotation(it->second.id));
  }
  drop_body(it);
  if (!make_body(id, "entity " + std::to_string(id), sig, parts, now, moving ? &keep : nullptr, error)) return false;
  s_.bodies.at(id).pose = seen;
  return true;
}

// The collider-only descendants carried by `owner`'s body in id order, each with its place in
// the body's frame.
std::vector<Physics3D_D3::Part> Physics3D_D3::parts_of(const Scene& scene, EntityId owner, const Transform3D& ow) const {
  std::vector<Part> out;
  const Entity* oe = scene.find(owner);
  if (!oe || !oe->body3) return out;  // a lone static collider carries nobody
  const vec4 back = quat_conj(ow.rot);
  for (EntityId id : scene.subtree(owner)) {
    if (id == owner) continue;
    const Entity* e = scene.find(id);
    if (!e || e->body3 || !e->collider3 || owner_of(scene, id) != owner) continue;
    const Transform3D w = scene.world_transform3(id);
    if (!sane_pose(w)) continue;
    out.push_back({id, *e->collider3, w.scale,
                   quat_rotate(back, {w.pos.x - ow.pos.x, w.pos.y - ow.pos.y, w.pos.z - ow.pos.z}),
                   quat_normalize(quat_mul(back, w.rot))});
  }
  std::sort(out.begin(), out.end(), [](const Part& a, const Part& b) { return a.id < b.id; });
  return out;
}

void Physics3D_D3::drop_body(std::map<EntityId, Body>::iterator it) {
  for (const Part& p : it->second.parts) s_.parts.erase(p.id);
  if (it->second.type == BodyType::Static) s_.statics_changed = true;
  const EntityId id = it->first;
  world().destroyBody(it->second.id);
  s_.bodies.erase(it);
  drop_debris(id);
  s_.bodies_went = true;
}

void Physics3D_D3::sync(const Scene& scene, const std::vector<EntityId>& ids) {
  std::set<EntityId> todo;
  for (EntityId id : ids) {
    if (scene.find(id)) {
      for (EntityId d : scene.subtree(id)) todo.insert(d);
    } else {
      todo.insert(id);
    }
  }
  // Bodies to look at: the entity's own, and the body that carries (or carried) its collider.
  std::set<EntityId> owners;
  for (EntityId id : todo) {
    if (auto p = s_.parts.find(id); p != s_.parts.end()) owners.insert(p->second);
    const Entity* e = scene.find(id);
    if (!e) continue;
    if (e->body3) owners.insert(id);
    else if (e->collider3) {
      const EntityId o = owner_of(scene, id);
      owners.insert(o != kNoEntity ? o : id);
    }
  }
  for (EntityId id : todo) {  // no longer a body of its own (gone, stripped, or became a part)
    auto it = s_.bodies.find(id);
    if (it == s_.bodies.end()) continue;
    const Entity* e = scene.find(id);
    if (!e || !has_own_body(scene, *e)) drop_body(it);
  }
  for (EntityId id : owners) {
    const Entity* e = scene.find(id);
    auto it = s_.bodies.find(id);
    if (!e || !has_own_body(scene, *e)) {
      if (it != s_.bodies.end()) drop_body(it);
      continue;
    }
    const Transform3D w = scene.world_transform3(id);
    if (!sane_pose(w)) {
      if (it != s_.bodies.end()) {
        Log::warn("physics3d: {}: world pose is not finite or beyond 1e9; body removed", label(*e));
        drop_body(it);
      }
      continue;
    }
    if (it != s_.bodies.end()) {
      Body& b = it->second;
      const bool same = b.sig == Signature{e->body3, e->collider3, w.scale} && b.parts == parts_of(scene, id, w);
      if (same && same_pose(b.pose, w)) continue;
      if (same && world().alive(b.id)) {
        world().setTransform(b.id, to_p3d(w.pos), to_p3(w.rot));
        world().wake(b.id);
        b.pose = w;
        s_.statics_changed = s_.statics_changed || b.type == BodyType::Static;
        continue;
      }
    }
    // (Re)create; a broken thing becomes whole. Keep the live motion unless the initial
    // velocity itself was edited.
    Motion keep;
    const Motion* carry = nullptr;
    if (it != s_.bodies.end()) {
      const auto& old = it->second.sig.body;
      const bool velocity_edited = !old || !e->body3 || !(old->velocity == e->body3->velocity) ||
                                   !(old->angular_velocity == e->body3->angular_velocity);
      if (!velocity_edited && motion(id, keep.velocity, keep.angular)) carry = &keep;
      drop_body(it);
    }
    std::string err;
    if (!create_body(scene, id, *e, carry, err)) Log::warn("physics3d: {}", err);
  }
  const std::vector<EntityId> all(todo.begin(), todo.end());
  sync_walkers(scene, &all);
  refresh_extras();
}

void Physics3D_D3::step(double dt) {
  if (s_.bodies.empty() && idle()) return;  // a 2D project: nothing here, nothing to pay
  before_step(static_cast<float>(dt));
  const bool still_air = sim_->has(p3::Part::Air) && sim_->air().params.bodiesDragAir && !air_can_follow();
  if (still_air) sim_->air().params.bodiesDragAir = false;  // for this step
  sim_->step(static_cast<float>(dt));
  if (still_air) sim_->air().params.bodiesDragAir = true;
  after_step();
  collect_events();
}

EntityId Physics3D_D3::entity_of(int shape) const {
  p3::ShapeView v;
  if (shape < 0 || !world().shape(shape, v) || v.userData == kNobody) return kNoEntity;
  return EntityId(v.userData ? v.userData : world().userData(v.body));  // shapes D3 Physics made for us have none
}

void Physics3D_D3::collect_events() {
  const auto who = [this](int shape, int body) {
    if (const EntityId id = entity_of(shape); id != kNoEntity) return id;
    if (body < 0 || world().shapeBody(shape) >= 0) return kNoEntity;
    for (const auto& [id, b] : s_.bodies)  // broken to pieces by this very touch
      if (b.id == body) return id;
    return kNoEntity;
  };
  const auto began = [&](int shape_a, int body_a, int shape_b, int body_b, bool sensor) {
    const EntityId a = who(shape_a, body_a), b = who(shape_b, body_b);
    if (a == kNoEntity || b == kNoEntity || a == b) return;
    const Pair pair{std::min(a, b), std::max(a, b), sensor};
    if (!s_.shape_pairs.emplace(std::minmax(shape_a, shape_b), pair).second) return;
    if (++s_.pairs[pair] == 1) s_.contacts.push_back({pair.a, pair.b, sensor});
  };
  const auto forget = [&](std::map<std::pair<int, int>, Pair>::iterator it) {
    if (auto n = s_.pairs.find(it->second); n != s_.pairs.end() && --n->second <= 0) s_.pairs.erase(n);
    return s_.shape_pairs.erase(it);
  };
  const auto ended = [&](int shape_a, int shape_b) {
    if (auto it = s_.shape_pairs.find(std::minmax(shape_a, shape_b)); it != s_.shape_pairs.end()) forget(it);
  };
  // Begins before ends: a pair that goes on with other shapes does not begin again.
  for (const p3::TouchEvent& t : world().touchBegins()) began(t.shapeA, t.bodyA, t.shapeB, t.bodyB, false);
  for (const p3::SensorEvent& t : world().sensorEvents())
    if (t.entered) began(t.sensorShape, t.sensorBody, t.shape, t.body, true);
  for (const p3::TouchEvent& t : world().touchEnds()) ended(t.shapeA, t.shapeB);
  for (const p3::SensorEvent& t : world().sensorEvents())
    if (!t.entered) ended(t.sensorShape, t.shape);
  if (s_.bodies_went) {
    for (auto it = s_.shape_pairs.begin(); it != s_.shape_pairs.end();)
      it = world().shapeBody(it->first.first) < 0 || world().shapeBody(it->first.second) < 0 ? forget(it) : std::next(it);
    s_.bodies_went = false;
  }
}

std::vector<Contact3> Physics3D_D3::touching() const {
  const auto there = [this](EntityId id) { return s_.bodies.count(id) || s_.parts.count(id) || s_.walkers.count(id); };
  std::vector<Contact3> out;
  for (const auto& [p, n] : s_.pairs)
    if (there(p.a) && there(p.b)) out.push_back({p.a, p.b, p.sensor});
  return out;
}

void Physics3D_D3::write_back(Scene& scene) const {
  // Parents before children (depth, then id), whatever the ids are.
  std::vector<std::pair<std::size_t, EntityId>> order;
  bool any_static = false;
  for (const auto& [id, b] : s_.bodies) {
    if (b.type == BodyType::Static) {
      any_static = true;
      continue;
    }
    if (!world().alive(b.id)) continue;
    std::size_t depth = 0;
    for (const Entity* e = scene.find(id); e && e->parent != kNoEntity && depth <= kMaxHierarchyDepth;
         e = scene.find(e->parent))
      ++depth;
    order.emplace_back(depth, id);
  }
  std::sort(order.begin(), order.end());
  const auto place = [&scene](EntityId id, Entity* e, vec3 p, const vec4* turn) {
    Transform3D t = e->transform3.value_or(Transform3D{});
    const vec4 rot = turn ? *turn : scene.world_transform3(id).rot;
    if (e->parent == kNoEntity) {
      t.pos = p;
      t.rot = rot;
    } else {  // the inverse of the parent's world transform
      const Transform3D pw = scene.world_transform3(e->parent);
      const vec4 back = quat_conj(pw.rot);
      const vec3 l = quat_rotate(back, {p.x - pw.pos.x, p.y - pw.pos.y, p.z - pw.pos.z});
      t.pos = {pw.scale.x != 0.0f ? l.x / pw.scale.x : l.x, pw.scale.y != 0.0f ? l.y / pw.scale.y : l.y,
               pw.scale.z != 0.0f ? l.z / pw.scale.z : l.z};
      t.rot = quat_normalize(quat_mul(back, rot));
    }
    if (!turn && e->transform3) t.rot = e->transform3->rot;  // untouched to the last bit
    e->transform3 = t;
  };
  for (const auto& [depth, id] : order) {
    const Body& b = s_.bodies.at(id);
    Entity* e = scene.find(id);
    if (!e) continue;
    const vec4 rot = from_p3(world().rotation(b.id));
    place(id, e, from_p3(world().worldPosition(b.id)), &rot);
    b.pose = scene.world_transform3(id);  // what the scene now says; sync() compares against it
  }
  for (const auto& [id, w] : s_.walkers) {  // the feet; where it looks is up to the game
    Entity* e = w.here ? scene.find(id) : nullptr;
    if (!e) continue;
    place(id, e, from_p3(w.who.position()), nullptr);
    w.pos = scene.world_transform3(id).pos;
  }
  if (!any_static || order.empty()) return;
  // A child with its own *static* body under a moving one: the scene carries it along.
  p3::World& w3 = sim_->world;
  for (const auto& [id, b] : s_.bodies) {
    if (b.type != BodyType::Static) continue;
    const Entity* e = scene.find(id);
    if (!e) continue;
    bool carried = false;
    std::size_t guard = 0;
    for (const Entity* a = scene.find(e->parent); a && !carried && guard <= kMaxHierarchyDepth;
         a = scene.find(a->parent), ++guard) {
      const auto ab = s_.bodies.find(a->id);
      carried = ab != s_.bodies.end() && ab->second.type != BodyType::Static;
    }
    if (!carried) continue;
    const Transform3D w = scene.world_transform3(id);
    if (!sane_pose(w) || same_pose(w, b.pose)) continue;
    w3.setTransform(b.id, to_p3d(w.pos), to_p3(w.rot));
    b.pose = w;
  }
}

int Physics3D_D3::body_of(EntityId id, std::uint64_t* serial) const {
  auto it = s_.bodies.find(id);
  if (it == s_.bodies.end()) {
    const auto part = s_.parts.find(id);
    if (part == s_.parts.end()) return -1;
    it = s_.bodies.find(part->second);
    if (it == s_.bodies.end()) return -1;
  }
  if (!world().alive(it->second.id)) return -1;
  if (serial) *serial = it->second.serial;
  return it->second.id;
}

bool Physics3D_D3::apply_impulse(EntityId id, vec3 impulse, const vec3* pt) {
  if (auto w = s_.walkers.find(id); w != s_.walkers.end() && w->second.here) {
    const float m = w->second.who.def.mass;  // several in one step add up; before_step() hands them over
    vec3& push = w->second.push;
    push = {push.x + impulse.x / m, push.y + impulse.y / m, push.z + impulse.z / m};
    return true;
  }
  const int body = body_of(id);
  if (body < 0 || world().bodyType(body) != p3::BodyType::Dynamic) return false;
  p3::DVec3 at = world().centerOfMass(body);
  if (pt) {
    at = to_p3d(*pt);
  } else if (!s_.bodies.count(id)) {  // a part of a compound body: at the part
    BodyState3 s;
    if (!body_state(id, s)) return false;
    at = to_p3d(s.pos);
  }
  world().wake(body);
  world().applyImpulse(body, to_p3(impulse), at);
  return true;
}

RayHit3 Physics3D_D3::raycast(vec3 from, vec3 to) const {
  RayHit3 out;
  const p3::RayHit h = world().raycast(to_p3d(from), {to.x - from.x, to.y - from.y, to.z - from.z});
  if (!h.hit) return out;
  out.hit = true;
  out.entity = entity_of(h.shape);
  out.point = from_p3(h.point);
  out.normal = from_p3(h.normal);
  out.fraction = h.fraction;
  return out;
}

bool Physics3D_D3::body_state(EntityId id, BodyState3& out) const {
  if (auto w = s_.walkers.find(id); w != s_.walkers.end() && w->second.here) {
    out = {from_p3(w->second.who.position()), {0, 0, 0, 1}, velocity_of(w->second)};
    return true;
  }
  const int body = body_of(id);
  if (body < 0) return false;
  p3::DVec3 at = world().worldPosition(body);
  p3::Quat rot = world().rotation(body);
  if (!s_.bodies.count(id)) {  // a part: where its collider is, moving with the body
    const Body& owner = s_.bodies.at(s_.parts.at(id));
    for (const Part& p : owner.parts) {
      if (p.id != id) continue;
      at = p3::moved(at, p3::rotate(rot, to_p3(p.pos)));
      rot = p3::normalize(rot * to_p3(p.rot));
      break;
    }
  }
  out.pos = from_p3(at);
  out.rot = from_p3(rot);
  out.velocity = from_p3(world().velocityAt(body, at));
  return true;
}

bool Physics3D_D3::motion(EntityId id, vec3& velocity, vec3& angular) const {
  if (auto w = s_.walkers.find(id); w != s_.walkers.end() && w->second.here) {
    velocity = velocity_of(w->second);
    angular = {};
    return true;
  }
  if (!s_.bodies.count(id)) return false;
  const int body = body_of(id);
  if (body < 0) return false;
  velocity = from_p3(world().linearVelocity(body));
  angular = from_p3(world().angularVelocity(body));
  return true;
}

bool Physics3D_D3::set_motion(EntityId id, vec3 velocity, vec3 angular) {
  if (auto w = s_.walkers.find(id); w != s_.walkers.end() && w->second.here) {
    const vec3 v = from_p3(w->second.who.velocity());
    w->second.push = {velocity.x - v.x, velocity.y - v.y, velocity.z - v.z};
    return true;
  }
  if (!s_.bodies.count(id)) return false;
  const int body = body_of(id);
  if (body < 0) return false;
  if (world().bodyType(body) == p3::BodyType::Static) return true;
  world().setLinearVelocity(body, to_p3(velocity));
  world().setAngularVelocity(body, to_p3(angular));
  world().wake(body);
  return true;
}

std::unique_ptr<IPhysics3D> Physics3D_D3::clone() const {
  auto copy = std::make_unique<Physics3D_D3>();
  copy->sim_ = sim_->clone();
  copy->s_ = s_;
  return copy;
}

std::uint64_t Physics3D_D3::state_hash() const {
  std::uint64_t h = hash64("kinex.physics3d", 15);
  for (const auto& [id, b] : s_.bodies) h = hash64_append(h, &id, sizeof id);
  const auto add = [&h](EntityId id, std::uint64_t state) {
    h = hash64_append(h, &id, sizeof id);
    h = hash64_append(h, &state, sizeof state);
  };
  for (const auto& [id, c] : s_.cars) add(id, c.car.stateHash());
  for (const auto& [id, w] : s_.walkers)
    if (w.here) add(id, w.who.stateHash());
  const std::uint64_t all = sim_->stateHash();
  return hash64_append(h, &all, sizeof all);
}

std::vector<Shape3> Physics3D_D3::shapes() const {
  std::vector<Shape3> out;
  std::set<int> hidden;
  for (const auto& [id, b] : s_.bodies)
    if (b.hidden >= 0) hidden.insert(b.hidden);
  for (int body : world().bodies()) {
    const p3::DVec3 at = world().worldPosition(body);
    const p3::Quat rot = world().rotation(body);
    for (int shape : world().shapes(body)) {
      p3::ShapeView v;
      if (hidden.count(shape) || !world().shape(shape, v)) continue;
      Shape3 s;
      switch (v.type) {
        case p3::ShapeType::Box: s.kind = Shape3::Box; break;
        case p3::ShapeType::Sphere: s.kind = Shape3::Sphere; break;
        case p3::ShapeType::Capsule: s.kind = Shape3::Capsule; break;
        case p3::ShapeType::Hull: s.kind = Shape3::Hull; break;
        case p3::ShapeType::Mesh: s.kind = Shape3::Mesh; break;
        case p3::ShapeType::HeightField: s.kind = Shape3::HeightField; break;
        case p3::ShapeType::Voxels:
        case p3::ShapeType::Plane: continue;  // never made here
      }
      if (v.hull || v.mesh || v.field) s.handle = shape;
      s.entity = entity_of(shape);
      s.pos = from_p3(p3::moved(at, p3::rotate(rot, v.position)));
      s.rot = from_p3(p3::normalize(rot * v.rotation));
      if (s.kind == Shape3::Box) s.half = from_p3(v.half);
      if (s.kind == Shape3::Capsule) s.half_height = v.half.y;
      s.radius = v.radius;
      s.sensor = v.sensor;
      const auto part = s_.parts.find(s.entity);
      const auto own = s_.bodies.find(part == s_.parts.end() ? s.entity : part->second);
      s.piece = !s_.walkers.count(s.entity) && (own == s_.bodies.end() || own->second.id != body);
      out.push_back(s);
    }
  }
  for (const auto& [id, c] : s_.cars) {  // the wheels are no bodies
    if (body_of(id) < 0) continue;
    for (int i = 0; i < c.car.wheelCount(); ++i) {
      p3::DVec3 at;
      p3::Quat rot;
      c.car.wheelPose(world(), i, at, rot);
      const p3::WheelDef& w = c.car.def.wheels[std::size_t(i)];
      Shape3 s;
      s.kind = Shape3::Cylinder;
      s.entity = id;
      s.pos = from_p3(at);
      s.rot = from_p3(p3::normalize(rot * p3::Quat{0, 0, -0.70710678f, 0.70710678f}));  // Y of the cylinder = the axle
      s.radius = w.radius;
      s.half_height = 0.5f * w.width;
      out.push_back(s);
    }
  }
  return out;
}

bool Physics3D_D3::shape_mesh(int handle, Mesh3& out) const {
  out = {};
  p3::ShapeView v;
  if (!world().shape(handle, v)) return false;
  const auto add = [&out](const p3::Triangle& t) {
    for (const p3::Vec3& p : t.v) {
      out.triangles.push_back(std::uint32_t(out.points.size()));
      out.points.push_back(from_p3(p));
    }
  };
  if (v.hull) {
    for (const p3::Vec3& p : v.hull->verts) out.points.push_back(from_p3(p));
    for (int f = 0; f < v.hull->faceCount(); ++f) {
      const std::size_t first = v.hull->faceStart[std::size_t(f)], last = v.hull->faceStart[std::size_t(f) + 1];
      for (std::size_t k = first + 2; k < last; ++k)
        for (std::size_t c : {first, k - 1, k}) out.triangles.push_back(v.hull->faceVerts[c]);
    }
  } else if (v.mesh) {
    for (int i = 0; i < v.mesh->triangleCount(); ++i) add(v.mesh->triangle(i));
  } else if (v.field) {
    constexpr float kAll = 1.0e30f;
    p3::forTriangles(*v.field, p3::Aabb{{-kAll, -kAll, -kAll}, {kAll, kAll, kAll}}, add);
  } else {
    return false;
  }
  return true;
}

std::unique_ptr<IPhysics3D> make_physics3d_d3() { return std::make_unique<Physics3D_D3>(); }

}  // namespace d3
