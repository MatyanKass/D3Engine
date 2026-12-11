// D3 Physics backend (MatyanKass/D3Physics, d3::phys::d2::World). Bodies and shapes are
// created in entity id order, so the world and its contact order repeat on every run.
// The scene side (which entity gets a body, compound bodies, sync rules) is the same as
// in physics_box2d.cpp on purpose: both must pass tests/test_physics_conformance.cpp.
#include "physics2d/physics_d3.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "d3/core/material.h"
#include "d3/physics/d2/particles.h"
#include "d3/physics/d2/wind.h"
#include "d3/physics/d2/world.h"
#include "d3/physics/sound.h"

#include "audio/d3physics_sound_bridge.h"
#include "core/detmath.h"
#include "core/hash.h"
#include "core/log.h"
#include "scene/scene.h"

namespace d3 {

namespace {

namespace p2 = ::d3::phys::d2;

std::uint64_t next_generation() {
  static std::atomic<std::uint64_t> n{0};
  return ++n;
}

p2::Vec2 to_p2(vec2 v) { return {v.x, v.y}; }
vec2 from_p2(p2::Vec2 v) { return {v.x, v.y}; }

// The entity whose body carries `id`'s collider when `id` has no RigidBody2D of its
// own: the nearest ancestor with a RigidBody2D. kNoEntity = none (a lone collider is
// a static body of its own).
EntityId owner_of(const Scene& scene, EntityId id) {
  const Entity* e = scene.find(id);
  std::size_t guard = 0;
  for (const Entity* a = e ? scene.find(e->parent) : nullptr; a && guard <= kMaxHierarchyDepth;
       a = scene.find(a->parent), ++guard)
    if (a->body) return a->id;
  return kNoEntity;
}

bool has_own_body(const Scene& scene, const Entity& e) {
  return e.body || (e.collider && owner_of(scene, e.id) == kNoEntity);
}

class PhysicsD3 final : public IPhysics2D {
 public:
  const char* backend_name() const override { return "d3physics"; }

  std::vector<PhysicsExtension> extensions() const override {
    return {{"d3.explain", "0.1", "why two bodies do or do not collide: physics.explain", nlohmann::json::object()},
            {"d3.snapshot", "0.1", "exact copy of the world with the solver state (clone)", nlohmann::json::object()},
            {"d3.joints", "0.1", "revolute (motor, limits), weld, distance, rope joints: physics.joint_add/joint_remove",
             nlohmann::json::object()},
            {"d3.ropes", "0.1", "XPBD ropes (glued to bodies or pinned; physics.rope_detach) and soft bodies (ball, sheet) that collide "
             "with bodies: physics.rope_add/soft_add",
             nlohmann::json::object()},
            {"d3.wind", "0.1", "steady wind with gusts and quadratic air drag on bodies and ropes: physics.wind_set",
             nlohmann::json::object()},
            {"d3.cells", "0.1", "cell world (powders, liquids, gases, heat, fire) coupled to bodies: CellWorld2D, cells.*",
             nlohmann::json::object()}};
  }

  std::unique_ptr<IPhysics2D> clone() const override {
    auto copy = std::make_unique<PhysicsD3>(*this);
    copy->sound_sink_ = nullptr;  // a prediction (predict) must not make sound
    return copy;
  }

  // Exact impact/slide events from D3 Physics (emitSoundEvents), see emit_sounds().
  void set_contact_sound_sink(IContactSoundSink* sink) override { sound_sink_ = sink; }
  bool emits_contact_sounds() const override { return true; }

  bool build(const Scene& scene, std::string& error) override {
    destroy();
    generation_ = next_generation();  // unique across all worlds: a new world never looks like an old one
    world_.params.gravity = to_p2(gravity_);

    for (const auto& [id, e] : scene.entities()) {  // std::map: id order
      if (!has_own_body(scene, e)) continue;  // nothing, or a part of an ancestor's body
      if (!create_body(scene, id, e, nullptr, error)) {
        destroy();
        return false;
      }
    }
    refresh_joints();
    refresh_ropes();
    return true;
  }

  void sync(const Scene& scene, const std::vector<EntityId>& ids) override {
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
      if (auto p = parts_.find(id); p != parts_.end()) owners.insert(p->second);
      const Entity* e = scene.find(id);
      if (!e) continue;
      if (e->body) owners.insert(id);
      else if (e->collider) {
        const EntityId o = owner_of(scene, id);
        owners.insert(o != kNoEntity ? o : id);
      }
    }
    for (EntityId id : todo) {  // no longer a body of its own (gone, stripped, or became a part)
      auto it = bodies_.find(id);
      if (it == bodies_.end()) continue;
      const Entity* e = scene.find(id);
      if (!e || !has_own_body(scene, *e)) drop_body(it);
    }
    for (EntityId id : owners) {
      const Entity* e = scene.find(id);
      auto it = bodies_.find(id);
      if (!e || !has_own_body(scene, *e)) {
        if (it != bodies_.end()) drop_body(it);
        continue;
      }
      const Transform2D w = scene.world_transform(id);
      const Signature sig = signature(*e, w);
      if (it != bodies_.end() && it->second.sig == sig && it->second.parts == part_signatures(scene, id, w)) {
        const Transform2D& last = it->second.pose;
        if (!sane_pose(w)) {
          Log::warn("physics: entity {} '{}': world pose is not finite or beyond 1e9; body removed", id, e->name);
          drop_body(it);
          continue;
        }
        if (last.pos.x != w.pos.x || last.pos.y != w.pos.y || last.rot != w.rot) {
          world_.setTransform(it->second.id, to_p2(w.pos), w.rot);
          world_.wake(it->second.id);
          it->second.pose = w;
        }
        continue;
      }
      // (Re)create. Keep the live motion unless the initial velocity itself was edited.
      Motion keep;
      const Motion* carry = nullptr;
      if (it != bodies_.end()) {
        const bool velocity_edited = std::memcmp(it->second.sig.velocity, sig.velocity, sizeof sig.velocity) != 0;
        if (!velocity_edited) {
          keep = Motion{from_p2(world_.linearVelocity(it->second.id)), world_.angularVelocity(it->second.id)};
          carry = &keep;
        }
        drop_body(it);
      }
      std::string err;
      if (!create_body(scene, id, *e, carry, err)) Log::warn("physics: {}", err);
    }
    refresh_joints();
    refresh_ropes();
  }

  void step(double dt) override {
    const float h = static_cast<float>(dt);
    if (wind_on_) wind_.apply(world_, world_.time());
    world_.step(h);
    if (particles_.count() > 0) {
      particles_.params.gravity = to_p2(gravity_);
      if (wind_on_) wind_.apply(particles_, world_.time(), h);
      particles_.step(h, &world_);
    }
    collect_events();
    emit_sounds();
  }

  void write_back(Scene& scene) const override {
    // Parents before children (depth, then id): a child's local pose must be
    // taken against its parent's pose of this same step, whatever the ids are.
    std::vector<std::pair<std::size_t, EntityId>> order;
    bool any_static = false;
    for (const auto& [id, b] : bodies_) {
      if (b.type == BodyType::Static) {
        any_static = true;
        continue;
      }
      std::size_t depth = 0;
      for (const Entity* e = scene.find(id); e && e->parent != kNoEntity && depth <= kMaxHierarchyDepth;
           e = scene.find(e->parent))
        ++depth;
      order.emplace_back(depth, id);
    }
    std::sort(order.begin(), order.end());
    for (const auto& [depth, id] : order) {
      const Body& b = bodies_.at(id);
      Entity* e = scene.find(id);
      if (!e) continue;
      const p2::Vec2 p = world_.position(b.id);
      const float rot = world_.angle(b.id);
      Transform2D t = e->transform.value_or(Transform2D{});
      // Into the parent's space (inverse of the parent's world transform).
      const Transform2D pw = e->parent != kNoEntity ? scene.world_transform(e->parent) : Transform2D{};
      const double dx = static_cast<double>(p.x) - pw.pos.x, dy = static_cast<double>(p.y) - pw.pos.y;
      const double c = detmath::cos(pw.rot), s = detmath::sin(pw.rot);
      const double lx = c * dx + s * dy, ly = -s * dx + c * dy;
      t.pos.x = static_cast<float>(pw.scale.x != 0.0f ? lx / pw.scale.x : lx);
      t.pos.y = static_cast<float>(pw.scale.y != 0.0f ? ly / pw.scale.y : ly);
      t.rot = rot - pw.rot;
      e->transform = t;
      b.pose = scene.world_transform(id);  // what the scene now says; sync() compares against it
    }
    if (!any_static || order.empty()) return;
    // A child with its own *static* RigidBody2D under a moving body: the scene carries
    // it along with the parent, so teleport its body after it. Id order. (A child with a
    // collider and no RigidBody2D is not here: its shape is part of the ancestor's body
    // and moves with it exactly.)
    for (const auto& [id, b] : bodies_) {
      if (b.type != BodyType::Static) continue;
      const Entity* e = scene.find(id);
      if (!e) continue;
      bool carried = false;
      std::size_t guard = 0;
      for (const Entity* a = scene.find(e->parent); a && !carried && guard <= kMaxHierarchyDepth;
           a = scene.find(a->parent), ++guard) {
        const auto ab = bodies_.find(a->id);
        carried = ab != bodies_.end() && ab->second.type != BodyType::Static;
      }
      if (!carried) continue;
      const Transform2D w = scene.world_transform(id);
      if (!sane_pose(w) || (w.pos.x == b.pose.pos.x && w.pos.y == b.pose.pos.y && w.rot == b.pose.rot)) continue;
      world_.setTransform(b.id, to_p2(w.pos), w.rot);
      b.pose = w;
    }
  }

  vec2 gravity() const override { return gravity_; }
  void set_gravity(vec2 g) override {
    gravity_ = g;
    world_.params.gravity = to_p2(g);
  }

  bool apply_impulse(EntityId id, vec2 impulse, const vec2* pt) override {
    auto it = bodies_.find(id);
    if (it == bodies_.end()) {
      // A part of a compound body: push the body that carries it, at the part.
      const auto part = parts_.find(id);
      const auto owner = part == parts_.end() ? bodies_.end() : bodies_.find(part->second);
      if (owner == bodies_.end() || owner->second.type != BodyType::Dynamic) return false;
      vec2 at{}, vel{};
      float rot = 0.0f;
      if (!pt && !body_state(id, at, rot, vel)) return false;
      const vec2 where = pt ? *pt : at;
      world_.applyImpulse(owner->second.id, to_p2(impulse), to_p2(where));
      return true;
    }
    if (it->second.type != BodyType::Dynamic) return false;
    world_.applyImpulse(it->second.id, to_p2(impulse), pt ? to_p2(*pt) : world_.centerOfMass(it->second.id));
    return true;
  }

  RayHit2 raycast(vec2 from, vec2 to) const override {
    RayHit2 out;
    const p2::RayHit h = world_.raycast(to_p2(from), {to.x - from.x, to.y - from.y});  // sensors are skipped inside
    if (!h.hit) return out;
    out.hit = true;
    out.entity = shape_entity(h.shape);
    out.point = from_p2(h.point);
    out.normal = from_p2(h.normal);
    out.fraction = h.fraction;
    return out;
  }

  std::vector<Contact2> take_contacts() override { return std::exchange(contacts_, {}); }

  std::vector<Contact2> touching() const override {
    std::set<std::pair<std::pair<EntityId, EntityId>, bool>> pairs;  // sorted: deterministic
    for (const p2::TouchingPair& t : world_.touchingPairs()) {
      const EntityId a = shape_entity(t.shapeA), c = shape_entity(t.shapeB);
      if (a != kNoEntity && c != kNoEntity && a != c) pairs.insert({std::minmax(a, c), t.sensor});
    }
    std::vector<Contact2> out;
    for (const auto& [pair, sensor] : pairs) out.push_back({pair.first, pair.second, sensor});
    return out;
  }

  bool body_state(EntityId id, vec2& pos, float& rot, vec2& vel) const override {
    auto it = bodies_.find(id);
    if (it == bodies_.end()) {
      // A part of a compound body: where its collider is, moving with the body.
      const auto part = parts_.find(id);
      const auto owner = part == parts_.end() ? bodies_.end() : bodies_.find(part->second);
      if (owner == bodies_.end()) return false;
      for (const PartSig& ps : owner->second.parts) {
        if (ps.id != id) continue;
        const p2::Vec2 p = world_.worldPoint(owner->second.id, {ps.local[0], ps.local[1]});
        pos = from_p2(p);
        vel = from_p2(world_.pointVelocity(owner->second.id, p));
        rot = world_.angle(owner->second.id) + ps.local[2];
        return true;
      }
      return false;
    }
    pos = from_p2(world_.position(it->second.id));
    vel = from_p2(world_.linearVelocity(it->second.id));
    rot = world_.angle(it->second.id);
    return true;
  }

  bool motion(EntityId id, vec2& velocity, float& angular) const override {
    auto it = bodies_.find(id);
    if (it == bodies_.end()) return false;
    velocity = from_p2(world_.linearVelocity(it->second.id));
    angular = world_.angularVelocity(it->second.id);
    return true;
  }

  bool set_motion(EntityId id, vec2 velocity, float angular) override {
    auto it = bodies_.find(id);
    if (it == bodies_.end()) return false;
    if (it->second.type == BodyType::Static) return true;
    world_.setLinearVelocity(it->second.id, to_p2(velocity));
    world_.setAngularVelocity(it->second.id, angular);
    world_.wake(it->second.id);
    return true;
  }

  std::size_t body_count() const override { return bodies_.size(); }

  std::uint64_t state_hash() const override {
    std::uint64_t h = hash64("kinex.physics2d", 15);
    for (const auto& [id, b] : bodies_) {
      const p2::Vec2 p = world_.position(b.id), v = world_.linearVelocity(b.id);
      const float vals[6] = {p.x, p.y, world_.angle(b.id), v.x, v.y, world_.angularVelocity(b.id)};
      h = hash64_append(h, &id, sizeof id);
      h = hash64_append(h, vals, sizeof vals);
    }
    if (particles_.count() > 0) {  // ropes and soft bodies (absent: the hash is the same as before them)
      const std::uint64_t ph = particles_.stateHash();
      h = hash64_append(h, &ph, sizeof ph);
    }
    return h;
  }

  ExtraResult extra(const std::string& verb, const nlohmann::json& p) override;

  void extra_lines(std::vector<std::pair<vec2, vec2>>& out) const override {
    for (int k = 0; k < particles_.distanceCount(); ++k) {
      int a = 0, b = 0;
      particles_.distanceEnds(k, a, b);
      out.push_back({from_p2(particles_.position(a)), from_p2(particles_.position(b))});
    }
  }

  p2::World& d3_world() { return world_; }
  std::uint64_t generation() const { return generation_; }

 private:
  // Everything about an entity that shapes its body, except the pose.
  struct Signature {
    bool has_body = false, has_collider = false;
    int type = 0, shape = 0;
    bool fixed_rotation = false, bullet = false, sensor = false;
    float body[4]{};      // mass, gravity_scale, linear/angular damping
    float velocity[3]{};  // initial linear x, y, angular
    float collider[6]{};  // half x/y, radius, friction, restitution, density
    float scale[2]{};     // |world scale|
    bool operator==(const Signature& o) const {
      return has_body == o.has_body && has_collider == o.has_collider && type == o.type && shape == o.shape &&
             fixed_rotation == o.fixed_rotation && bullet == o.bullet && sensor == o.sensor &&
             std::memcmp(body, o.body, sizeof body) == 0 && std::memcmp(velocity, o.velocity, sizeof velocity) == 0 &&
             std::memcmp(collider, o.collider, sizeof collider) == 0 && std::memcmp(scale, o.scale, sizeof scale) == 0;
    }
  };

  struct Motion {
    vec2 velocity{};
    float angular = 0.0f;
  };

  // A collider-only descendant whose shape lives on this body.
  struct PartSig {
    EntityId id = kNoEntity;
    Signature sig;
    float local[3]{};  // offset x, y and rotation in the body's frame
    bool operator==(const PartSig& o) const {
      return id == o.id && sig == o.sig && std::memcmp(local, o.local, sizeof local) == 0;
    }
  };

  struct Body {
    int id = -1;
    std::uint64_t serial = 0;  // unique per created world body: joints die with the body they hang on
    BodyType type = BodyType::Static;
    Signature sig;
    std::vector<PartSig> parts;
    mutable Transform2D pose;  // world pose the scene had when last created/synced/written back
  };

  static Signature signature(const Entity& e, const Transform2D& w) {
    Signature g;
    if (e.body) {
      const RigidBody2D& rb = *e.body;
      g.has_body = true;
      g.type = static_cast<int>(rb.type);
      g.fixed_rotation = rb.fixed_rotation;
      g.bullet = rb.bullet;
      const float b[4] = {rb.mass, rb.gravity_scale, rb.linear_damping, rb.angular_damping};
      std::memcpy(g.body, b, sizeof b);
      const float v[3] = {rb.velocity.x, rb.velocity.y, rb.angular_velocity};
      std::memcpy(g.velocity, v, sizeof v);
    }
    if (e.collider) {
      const Collider2D& c = *e.collider;
      g.has_collider = true;
      g.shape = static_cast<int>(c.shape);
      g.sensor = c.sensor;
      const float cv[6] = {c.half.x, c.half.y, c.radius, c.friction, c.restitution, c.density};
      std::memcpy(g.collider, cv, sizeof cv);
    }
    g.scale[0] = std::fabs(w.scale.x);
    g.scale[1] = std::fabs(w.scale.y);
    return g;
  }

  // Non-finite or absurd poses never reach the solver; huge scales along a parent
  // chain overflow to inf.
  static bool sane_pose(const Transform2D& w) {
    constexpr float kMaxCoord = 1.0e9f;
    return std::isfinite(w.pos.x) && std::isfinite(w.pos.y) && std::isfinite(w.rot) && std::isfinite(w.scale.x) &&
           std::isfinite(w.scale.y) && std::fabs(w.pos.x) <= kMaxCoord && std::fabs(w.pos.y) <= kMaxCoord &&
           std::fabs(w.rot) <= 1.0e6f;
  }

  bool create_body(const Scene& scene, EntityId id, const Entity& e, const Motion* carry, std::string& error) {
    const Transform2D w = scene.world_transform(id);
    if (!sane_pose(w)) {
      error = "entity " + std::to_string(id) + " '" + e.name +
              "': world position/rotation/scale is not finite or beyond 1e9 (check the parents' scale); no body";
      return false;
    }
    if (e.collider) {
      const float s = std::max(std::fabs(w.scale.x), std::fabs(w.scale.y));
      const float ext = std::max({e.collider->half.x * s, e.collider->half.y * s, e.collider->radius * s});
      if (!std::isfinite(ext) || ext > 1.0e7f) {
        error = "entity " + std::to_string(id) + " '" + e.name + "': collider larger than 1e7 m after scaling; no body";
        return false;
      }
    }
    if (e.collider && e.collider->shape == ColliderShape::Box) {
      const float hx = e.collider->half.x * std::fabs(w.scale.x), hy = e.collider->half.y * std::fabs(w.scale.y);
      if (!(hx > 0.0f && hy > 0.0f)) {
        error = "entity " + std::to_string(id) + " '" + e.name + "': box collider has zero size";
        return false;
      }
    }
    p2::BodyDef bd;
    const BodyType type = e.body ? e.body->type : BodyType::Static;
    bd.type = type == BodyType::Dynamic ? p2::BodyType::Dynamic
              : type == BodyType::Kinematic ? p2::BodyType::Kinematic : p2::BodyType::Static;
    bd.position = to_p2(w.pos);
    bd.angle = w.rot;
    if (e.body) {
      const RigidBody2D& rb = *e.body;
      bd.gravityScale = rb.gravity_scale;
      bd.linearDamping = rb.linear_damping;
      bd.angularDamping = rb.angular_damping;
      bd.fixedRotation = rb.fixed_rotation;
      bd.bullet = rb.bullet;
      bd.linearVelocity = to_p2(rb.velocity);
      bd.angularVelocity = rb.angular_velocity;
      if (carry) {
        bd.linearVelocity = to_p2(carry->velocity);
        bd.angularVelocity = carry->angular;
      }
    }
    const int body = world_.createBody(bd);
    std::vector<PartSig> parts = part_signatures(scene, id, w);

    // RigidBody2D.mass (> 0) is the mass of the whole dynamic body: it is spread over
    // the area of every solid shape on it. Otherwise each collider keeps its own density.
    struct Piece {
      const Entity* e;
      float local[3];
      float sx, sy;
    };
    std::vector<Piece> pieces;
    if (e.collider) pieces.push_back({&e, {0.0f, 0.0f, 0.0f}, std::fabs(w.scale.x), std::fabs(w.scale.y)});
    for (const PartSig& ps : parts) {
      const Entity* child = scene.find(ps.id);
      pieces.push_back({child, {ps.local[0], ps.local[1], ps.local[2]}, ps.sig.scale[0], ps.sig.scale[1]});
    }
    const auto area_of = [](const Piece& pc) {
      const Collider2D& c = *pc.e->collider;
      if (c.shape == ColliderShape::Circle) {
        const float r = c.radius * std::max(pc.sx, pc.sy);
        return 3.14159265f * r * r;
      }
      return 4.0f * c.half.x * pc.sx * c.half.y * pc.sy;
    };
    float solid_area = 0.0f;
    for (const Piece& pc : pieces)
      if (!pc.e->collider->sensor) solid_area += area_of(pc);
    const bool mass_given = e.body && e.body->type == BodyType::Dynamic && e.body->mass > 0.0f && solid_area > 0.0f;

    for (const Piece& pc : pieces) {
      const Collider2D& c = *pc.e->collider;
      p2::ShapeDef sd;
      sd.friction = c.friction;
      sd.restitution = c.restitution;
      sd.sensor = c.sensor;
      sd.density = mass_given ? e.body->mass / solid_area : c.density;
      const int shape = c.shape == ColliderShape::Circle
                            ? world_.addCircle(body, {pc.local[0], pc.local[1]}, c.radius * std::max(pc.sx, pc.sy), sd)
                            : world_.addBox(body, c.half.x * pc.sx, c.half.y * pc.sy, sd, {pc.local[0], pc.local[1]}, pc.local[2]);
      if (shape < 0) continue;
      if (shape_entity_.size() <= static_cast<std::size_t>(shape))
        shape_entity_.resize(static_cast<std::size_t>(shape) + 1, {kNoEntity, -1});
      shape_entity_[static_cast<std::size_t>(shape)] = {pc.e->id, body};
    }
    for (const PartSig& ps : parts) parts_[ps.id] = id;
    bodies_.emplace(id, Body{body, ++serial_, type, signature(e, w), std::move(parts), w});
    return true;
  }

  // The collider-only descendants carried by `owner`'s body (id order), each with its
  // place in the body's frame. Children with unusable poses or sizes are left out.
  std::vector<PartSig> part_signatures(const Scene& scene, EntityId owner, const Transform2D& ow) const {
    std::vector<PartSig> out;
    const Entity* oe = scene.find(owner);
    if (!oe || !oe->body) return out;  // a lone static collider carries nobody
    const double c = detmath::cos(ow.rot), sn = detmath::sin(ow.rot);
    for (EntityId id : scene.subtree(owner)) {
      if (id == owner) continue;
      const Entity* e = scene.find(id);
      if (!e || e->body || !e->collider || owner_of(scene, id) != owner) continue;
      const Transform2D w = scene.world_transform(id);
      const float sx = std::fabs(w.scale.x), sy = std::fabs(w.scale.y);
      const float ext = std::max({e->collider->half.x * sx, e->collider->half.y * sy, e->collider->radius * std::max(sx, sy)});
      if (!sane_pose(w) || !std::isfinite(ext) || ext > 1.0e7f) continue;
      if (e->collider->shape == ColliderShape::Box && !(e->collider->half.x * sx > 0.0f && e->collider->half.y * sy > 0.0f))
        continue;
      if (e->collider->shape == ColliderShape::Circle && !(e->collider->radius * std::max(sx, sy) > 0.0f)) continue;
      PartSig ps;
      ps.id = id;
      ps.sig = signature(*e, w);
      const double dx = static_cast<double>(w.pos.x) - ow.pos.x, dy = static_cast<double>(w.pos.y) - ow.pos.y;
      ps.local[0] = static_cast<float>(c * dx + sn * dy);
      ps.local[1] = static_cast<float>(-sn * dx + c * dy);
      ps.local[2] = w.rot - ow.rot;
      out.push_back(ps);
    }
    std::sort(out.begin(), out.end(), [](const PartSig& a, const PartSig& b) { return a.id < b.id; });
    return out;
  }

  void drop_body(std::map<EntityId, struct Body>::iterator it) {
    for (const PartSig& ps : it->second.parts) parts_.erase(ps.id);
    world_.destroyBody(it->second.id);
    bodies_.erase(it);
  }

  void collect_events() {
    for (const p2::ContactEvent& ev : world_.contactEvents()) {  // sorted by shape pair inside the world
      if (!ev.began) continue;
      const EntityId a = shape_entity(ev.shapeA), b = shape_entity(ev.shapeB);
      if (a != kNoEntity && b != kNoEntity && a != b) contacts_.push_back({a, b, ev.sensor});
    }
  }

  // Exact contact sounds: D3 Physics' own emitSoundEvents over this step's contact events,
  // converted by D3PhysicsSoundBridge. Read-only on the world, so the state hash is the
  // same with or without a listener. Only when somebody listens; never in a clone().
  void emit_sounds() const {
    if (!sound_sink_ || !sound_sink_->wants_contact_sounds()) return;
    // emitSoundEvents walks world_.contactEvents() in order; the relay finds the event each
    // sound came from, so the entities are those of the touching *shapes* (a collider-only
    // child of a compound body, like Contact2), sensors are skipped, and shapes that are no
    // entity's (the cell terrain) give kNoEntity.
    struct Relay final : ISoundSink {
      const PhysicsD3& self;
      const std::vector<p2::ContactEvent>& events;
      D3PhysicsSoundBridge bridge;
      std::size_t next = 0;
      const p2::ContactEvent* cur = nullptr;
      Relay(const PhysicsD3& s, const std::vector<p2::ContactEvent>& ev) : self(s), events(ev) {}
      void onSoundEvent(const SoundEvent& e) override {
        cur = nullptr;
        for (std::size_t k = next; k < events.size(); ++k) {
          const p2::ContactEvent& c = events[k];
          if (c.bodyA == e.bodyA && c.bodyB == e.bodyB && c.point.x == e.x && c.point.y == e.y) {
            cur = &c;
            next = k + 1;
            break;
          }
        }
        if (cur && cur->sensor) return;
        bridge.onSoundEvent(e);
      }
      EntityId entity_of(int body) const {
        if (cur && body == cur->bodyA) return self.shape_entity(cur->shapeA);
        if (cur && body == cur->bodyB) return self.shape_entity(cur->shapeB);
        return self.body_entity(body);
      }
    };
    Relay relay(*this, world_.contactEvents());
    relay.bridge.target = sound_sink_;
    relay.bridge.entity_of = [&relay](int body) { return relay.entity_of(body); };
    phys::emitSoundEvents(world_, builtinMaterials(), kBuiltinMaterialCount, relay);
  }

  // The entity whose own body is world body `body`; kNoEntity for bodies that are no
  // entity's (cell terrain) or not alive.
  EntityId body_entity(int body) const {
    if (body < 0 || !world_.isAlive(body)) return kNoEntity;
    for (const auto& [id, b] : bodies_)
      if (b.id == body) return id;
    return kNoEntity;
  }

  // World point -> the frame of world body `body` (origin + angle), as Particles::attach wants.
  p2::Vec2 to_local(int body, vec2 w) const {
    const p2::Vec2 o = world_.position(body);
    const double c = detmath::cos(world_.angle(body)), s = detmath::sin(world_.angle(body));
    const double dx = double(w.x) - o.x, dy = double(w.y) - o.y;
    return p2::Vec2{float(c * dx + s * dy), float(-s * dx + c * dy)};
  }

  // Shape slots are reused by the world, also for bodies that are no entity's (cell
  // terrain): the entry counts only while the shape still belongs to the recorded body.
  EntityId shape_entity(int shape) const {
    if (shape < 0 || static_cast<std::size_t>(shape) >= shape_entity_.size() || !world_.shapeAlive(shape)) return kNoEntity;
    const auto& [entity, body] = shape_entity_[static_cast<std::size_t>(shape)];
    return world_.shapeBody(shape) == body ? entity : kNoEntity;
  }

  // The world body that carries `id` (its own, or its owner's for a collider-only part); -1 = none.
  int body_of(EntityId id, std::uint64_t* serial = nullptr) const {
    auto it = bodies_.find(id);
    if (it == bodies_.end()) {
      const auto part = parts_.find(id);
      it = part == parts_.end() ? bodies_.end() : bodies_.find(part->second);
    }
    if (it == bodies_.end()) return -1;
    if (serial) *serial = it->second.serial;
    return it->second.id;
  }

  // A joint between two entities, kept as a description: when either body is recreated
  // (scene edit, rebuild) the joint is made again at the same local anchors.
  struct JointSpec {
    std::string kind;  // revolute | weld | distance | rope
    EntityId a = kNoEntity, b = kNoEntity;
    p2::Vec2 local_a{}, local_b{};  // anchors in the frames of the two bodies
    float length = -1.0f;
    bool motor = false, limits = false;
    float motor_speed = 0, max_torque = 0, lower = 0, upper = 0;
    int live = -1;  // world joint id, -1 = not made (a body is missing)
    std::uint64_t serial_a = 0, serial_b = 0;
  };

  void make_joint(JointSpec& j) {
    std::uint64_t sa = 0, sb = 0;
    const int ba = body_of(j.a, &sa), bb = body_of(j.b, &sb);
    j.live = -1;
    if (ba < 0 || bb < 0 || ba == bb) return;
    const p2::Vec2 wa = world_.worldPoint(ba, j.local_a), wb = world_.worldPoint(bb, j.local_b);
    if (j.kind == "revolute") j.live = world_.createRevoluteJoint(ba, bb, wa);
    else if (j.kind == "weld") j.live = world_.createWeldJoint(ba, bb, wa);
    else j.live = world_.createDistanceJoint(ba, bb, wa, wb, j.length, j.kind == "rope");
    if (j.live < 0) return;
    if (j.kind == "revolute") {
      if (j.limits) world_.setJointLimits(j.live, true, j.lower, j.upper);
      if (j.motor) world_.setJointMotor(j.live, true, j.motor_speed, j.max_torque);
    }
    j.serial_a = sa;
    j.serial_b = sb;
  }

  // After build/sync: a joint whose body was recreated died with it; make it again.
  void refresh_joints() {
    for (auto& [handle, j] : joints_) {
      std::uint64_t sa = 0, sb = 0;
      const int ba = body_of(j.a, &sa), bb = body_of(j.b, &sb);
      if (j.live >= 0 && ba >= 0 && bb >= 0 && sa == j.serial_a && sb == j.serial_b) continue;  // still there
      make_joint(j);
    }
  }

  // A rope end glued to an entity's body (physics.rope_add attach_first/attach_last).
  struct RopeEnd {
    int particle = -1;
    EntityId entity = kNoEntity;  // kNoEntity = not glued (free or pinned)
    p2::Vec2 local{};             // in the body's frame
    std::uint64_t serial = 0;     // the body it is glued to; a recreated body gets it again
  };
  struct RopeSpec {
    RopeEnd end[2];  // first, last
  };

  // After build/sync: an end whose body was recreated is glued to the new body at the same
  // local point; an end whose body is gone hangs free (body indices are reused by the world).
  void refresh_ropes() {
    for (RopeSpec& r : ropes_)
      for (RopeEnd& e : r.end) {
        if (e.entity == kNoEntity) continue;
        std::uint64_t serial = 0;
        const int body = body_of(e.entity, &serial);
        if (body >= 0 && serial == e.serial) continue;
        if (body < 0) {
          particles_.detach(e.particle);  // no world: a glued end never carries a world joint here
          e.entity = kNoEntity;
          continue;
        }
        particles_.attach(e.particle, body, e.local);
        e.serial = serial;
      }
  }

  void destroy() {
    world_ = p2::World{};
    particles_ = p2::Particles{};
    ropes_.clear();
    soft_count_ = rope_count_ = 0;
    for (auto& [handle, j] : joints_) j.live = -1;
    shape_entity_.clear();
    bodies_.clear();
    parts_.clear();
    contacts_.clear();
  }

  mutable p2::World world_;  // mutable: write_back() (const) teleports carried static bodies
  std::vector<std::pair<EntityId, int>> shape_entity_;  // world shape index -> (entity, world body) of its collider
  p2::Particles particles_;  // ropes and soft bodies (physics.rope_add / soft_add)
  int rope_count_ = 0, soft_count_ = 0;
  p2::Wind wind_;
  bool wind_on_ = false;
  std::map<int, JointSpec> joints_;  // handle -> joint
  int next_joint_ = 1;
  std::uint64_t serial_ = 0, generation_ = 0;
  std::map<EntityId, Body> bodies_;
  std::map<EntityId, EntityId> parts_;  // collider-only descendant -> the entity whose body carries it
  std::vector<Contact2> contacts_;
  vec2 gravity_{0.0f, -9.8f};
  std::vector<RopeSpec> ropes_;          // rope handle - 1 -> its glued ends
  IContactSoundSink* sound_sink_ = nullptr;  // not owned; null in clones
};

constexpr int kMaxParticles = 20000;

vec2 jvec(const nlohmann::json& p, const char* key, vec2 fallback) {
  if (!p.contains(key)) return fallback;
  return {p[key][0].get<float>(), p[key][1].get<float>()};
}
nlohmann::json jout(vec2 v) { return nlohmann::json::array({v.x, v.y}); }
bool finite(vec2 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::fabs(v.x) < 1e7f && std::fabs(v.y) < 1e7f; }

IPhysics2D::ExtraResult fail(const char* code, std::string text) {
  return {false, nlohmann::json::object(), code, std::move(text)};
}
IPhysics2D::ExtraResult done(nlohmann::json v) { return {true, std::move(v), {}, {}}; }

IPhysics2D::ExtraResult PhysicsD3::extra(const std::string& verb, const nlohmann::json& p) {
  using nlohmann::json;
  const auto no_body = [](EntityId id) { return fail("NotFound", "entity " + std::to_string(id) + " has no body"); };

  if (verb == "explain") {
    const EntityId a = p.at("a").get<EntityId>(), b = p.at("b").get<EntityId>();
    const int ba = body_of(a), bb = body_of(b);
    if (ba < 0) return no_body(a);
    if (bb < 0) return no_body(b);
    bool touching = false;
    for (const Contact2& c : this->touching())
      touching = touching || (c.a == std::min(a, b) && c.b == std::max(a, b));
    std::string text = world_.explainContact(ba, bb);
    const std::string why = world_.whyNotColliding(ba, bb);
    if (!why.empty() && why != text) text += (text.empty() ? "" : "\n") + why;
    return done(json{{"touching", touching}, {"text", text}});
  }

  if (verb == "joint_add") {
    JointSpec j;
    j.kind = p.at("kind").get<std::string>();
    j.a = p.at("a").get<EntityId>();
    j.b = p.at("b").get<EntityId>();
    const int ba = body_of(j.a), bb = body_of(j.b);
    if (ba < 0) return no_body(j.a);
    if (bb < 0) return no_body(j.b);
    if (ba == bb) return fail("InvalidParams", "a and b are the same body");
    const vec2 wa = jvec(p, "anchor", from_p2(world_.position(ba)));
    const vec2 wb = jvec(p, "anchor_b", from_p2(world_.position(bb)));
    if (!finite(wa) || !finite(wb)) return fail("InvalidParams", "anchors must be finite and within 1e7 m");
    // World anchor -> the bodies' own frames (the joint is remade from these after edits).
    const auto to_local = [&](int body, vec2 w) {
      const p2::Vec2 o = world_.position(body);
      const double c = detmath::cos(world_.angle(body)), s = detmath::sin(world_.angle(body));
      const double dx = double(w.x) - o.x, dy = double(w.y) - o.y;
      return p2::Vec2{float(c * dx + s * dy), float(-s * dx + c * dy)};
    };
    j.local_a = to_local(ba, wa);
    j.local_b = to_local(bb, j.kind == "revolute" || j.kind == "weld" ? wa : wb);
    j.length = p.value("length", -1.0f);
    if (p.contains("motor_speed") || p.contains("max_torque")) {
      j.motor = true;
      j.motor_speed = p.value("motor_speed", 0.0f);
      j.max_torque = p.value("max_torque", 0.0f);
    }
    if (p.contains("limits")) {
      j.limits = true;
      j.lower = p["limits"][0].get<float>();
      j.upper = p["limits"][1].get<float>();
      if (j.lower > j.upper) return fail("InvalidParams", "limits: lower must be <= upper");
    }
    if ((j.motor || j.limits) && j.kind != "revolute")
      return fail("InvalidParams", "motor and limits are for revolute joints only");
    if (joints_.size() >= 10000) return fail("LimitReached", "at most 10000 joints");
    make_joint(j);
    if (j.live < 0) return fail("InvalidParams", "D3 Physics refused the joint (check the bodies)");
    const int handle = next_joint_++;
    joints_.emplace(handle, j);
    return done(json{{"joint", handle}});
  }

  if (verb == "joint_remove") {
    const int handle = p.at("joint").get<int>();
    auto it = joints_.find(handle);
    if (it == joints_.end()) return fail("NotFound", "no joint " + std::to_string(handle));
    std::uint64_t sa = 0, sb = 0;
    const int ba = body_of(it->second.a, &sa), bb = body_of(it->second.b, &sb);
    if (it->second.live >= 0 && ba >= 0 && bb >= 0 && sa == it->second.serial_a && sb == it->second.serial_b)
      world_.destroyJoint(it->second.live);
    joints_.erase(it);
    return done(json{{"removed", handle}});
  }

  if (verb == "rope_add") {
    const vec2 from = jvec(p, "from", {}), to = jvec(p, "to", {});
    const int segments = p.value("segments", 20);
    const float mass = p.value("mass", 0.5f), compliance = p.value("compliance", 0.0f);
    if (!finite(from) || !finite(to)) return fail("InvalidParams", "from/to must be finite and within 1e7 m");
    if (particles_.count() + segments + 1 > kMaxParticles) return fail("LimitReached", "at most 20000 rope/soft particles");
    // Ends glued to bodies: the end follows the body and the rope pulls on it.
    RopeSpec spec;
    const char* attach_key[2] = {"attach_first", "attach_last"};
    const char* pin_key[2] = {"pin_first", "pin_last"};
    const vec2 end_at[2] = {from, to};
    int glue_body[2] = {-1, -1};
    for (int k = 0; k < 2; ++k) {
      if (!p.contains(attach_key[k])) continue;
      const EntityId id = p[attach_key[k]].get<EntityId>();
      glue_body[k] = body_of(id, &spec.end[k].serial);
      if (glue_body[k] < 0) return no_body(id);
      if (p.value(pin_key[k], false))
        return fail("InvalidParams", std::string(pin_key[k]) + " and " + attach_key[k] + " exclude each other");
      spec.end[k].entity = id;
      spec.end[k].local = to_local(glue_body[k], end_at[k]);
    }
    const bool pin_first = glue_body[0] < 0 && p.value("pin_first", true);
    const int first = particles_.makeRope(to_p2(from), to_p2(to), segments, mass, compliance, pin_first);
    if (glue_body[1] < 0 && p.value("pin_last", false)) particles_.pin(first + segments);
    spec.end[0].particle = first;
    spec.end[1].particle = first + segments;
    for (int k = 0; k < 2; ++k)
      if (glue_body[k] >= 0) particles_.attach(spec.end[k].particle, glue_body[k], spec.end[k].local);
    ropes_.push_back(spec);
    ++rope_count_;
    return done(json{{"rope", rope_count_}, {"first_particle", first}, {"particles", segments + 1}});
  }

  if (verb == "rope_detach") {
    // Unglue rope ends from their bodies (D3 Physics Particles::detach): they hang free.
    const int handle = p.at("rope").get<int>();
    if (handle < 1 || handle > static_cast<int>(ropes_.size())) return fail("NotFound", "no rope " + std::to_string(handle));
    RopeSpec& r = ropes_[static_cast<std::size_t>(handle - 1)];
    const std::string which = p.value("end", std::string("both"));
    json detached = json::array();
    for (int k = 0; k < 2; ++k) {
      const char* name = k == 0 ? "first" : "last";
      if (which != "both" && which != name) continue;
      RopeEnd& e = r.end[k];
      if (e.entity == kNoEntity) continue;
      particles_.detach(e.particle, &world_);  // also drops a tether's rope joint, if it has one
      detached.push_back(json{{"end", name}, {"entity", e.entity}});
      e.entity = kNoEntity;
    }
    if (detached.empty())
      return fail("InvalidParams", "rope " + std::to_string(handle) + ": no " + (which == "both" ? "end" : which + " end") +
                                       " is glued to a body (pinned ends stay pinned: D3 Physics has no unpin)");
    return done(json{{"rope", handle}, {"detached", std::move(detached)}});
  }

  if (verb == "soft_add") {
    const std::string shape = p.value("shape", std::string("ball"));
    const float mass = p.value("mass", 1.0f), compliance = p.value("compliance", 0.0f);
    const vec2 at = jvec(p, "at", {});
    if (!finite(at)) return fail("InvalidParams", "at must be finite and within 1e7 m");
    int first = 0, n = 0;
    if (shape == "ball") {
      n = p.value("points", 24);
      if (particles_.count() + n > kMaxParticles) return fail("LimitReached", "at most 20000 rope/soft particles");
      first = particles_.makeBall(to_p2(at), p.value("radius", 0.5f), n, mass, p.value("pressure", 1.0f), compliance);
    } else {
      const int nx = p.value("nx", 8), ny = p.value("ny", 4);
      n = nx * ny;
      if (particles_.count() + n > kMaxParticles) return fail("LimitReached", "at most 20000 rope/soft particles");
      first = particles_.makeSheet(to_p2(at), p.value("width", 1.0f), p.value("height", 0.5f), nx, ny, mass, compliance);
    }
    ++soft_count_;
    return done(json{{"soft_body", soft_count_}, {"first_particle", first}, {"particles", n}});
  }

  if (verb == "extras_clear") {
    const int had = particles_.count();
    particles_ = p2::Particles{};
    ropes_.clear();
    rope_count_ = soft_count_ = 0;
    return done(json{{"removed_particles", had}});
  }

  if (verb == "wind_set") {
    const vec2 v = jvec(p, "velocity", from_p2(wind_.velocity));
    if (!finite(v)) return fail("InvalidParams", "velocity must be finite");
    wind_.velocity = to_p2(v);
    wind_.gust = p.value("gust", wind_.gust);
    wind_.gustLength = p.value("gust_length", wind_.gustLength);
    wind_.gustPeriod = p.value("gust_period", wind_.gustPeriod);
    wind_.airDensity = p.value("air_density", wind_.airDensity);
    wind_.dragCoefficient = p.value("drag", wind_.dragCoefficient);
    wind_on_ = v.x != 0.0f || v.y != 0.0f || wind_.gust != 0.0f;
  }

  if (verb == "wind_set" || verb == "extras") {
    json joints = json::array();
    for (const auto& [handle, j] : joints_)
      joints.push_back(json{{"joint", handle}, {"kind", j.kind}, {"a", j.a}, {"b", j.b}, {"active", j.live >= 0}});
    return done(json{{"wind",
                      {{"velocity", jout(from_p2(wind_.velocity))},
                       {"gust", wind_.gust},
                       {"gust_length", wind_.gustLength},
                       {"gust_period", wind_.gustPeriod},
                       {"air_density", wind_.airDensity},
                       {"drag", wind_.dragCoefficient},
                       {"on", wind_on_}}},
                     {"joints", std::move(joints)},
                     {"ropes", rope_count_},
                     {"soft_bodies", soft_count_},
                     {"particles", particles_.count()}});
  }
  return IPhysics2D::extra(verb, p);
}

}  // namespace

std::unique_ptr<IPhysics2D> make_physics_d3() { return std::make_unique<PhysicsD3>(); }

phys::d2::World* d3_world_of(IPhysics2D* physics, std::uint64_t* generation) {
  auto* d3 = dynamic_cast<PhysicsD3*>(physics);
  if (!d3) return nullptr;
  if (generation) *generation = d3->generation();
  return &d3->d3_world();
}

}  // namespace d3
