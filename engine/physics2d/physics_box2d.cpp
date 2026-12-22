// Box2D v3 backend. Body user data = entity id. Shapes are created in entity id
// order so the world (and its contact order) is the same on every run.
#include "physics2d/physics_box2d.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include <box2d/box2d.h>

#include "core/detmath.h"
#include "core/hash.h"
#include "core/log.h"
#include "scene/scene.h"

namespace d3 {

namespace {

constexpr int kSubSteps = 4;

void* id_to_ptr(EntityId id) { return reinterpret_cast<void*>(static_cast<std::uintptr_t>(id)); }
EntityId ptr_to_id(void* p) { return static_cast<EntityId>(reinterpret_cast<std::uintptr_t>(p)); }

// Every shape carries the entity it belongs to: a body may hold the colliders of
// several entities (its own and those of its collider-only children).
EntityId shape_entity(b2ShapeId s) {
  if (!b2Shape_IsValid(s)) return kNoEntity;
  return ptr_to_id(b2Shape_GetUserData(s));
}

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

class PhysicsBox2D final : public IPhysics2D {
 public:
  ~PhysicsBox2D() override { destroy(); }

  const char* backend_name() const override { return "box2d"; }

  bool build(const Scene& scene, std::string& error) override {
    destroy();
    b2WorldDef wd = b2DefaultWorldDef();
    wd.gravity = {gravity_.x, gravity_.y};
    wd.workerCount = 1;
    world_ = b2CreateWorld(&wd);

    for (const auto& [id, e] : scene.entities()) {  // std::map: id order
      if (!has_own_body(scene, e)) continue;  // nothing, or a part of an ancestor's body
      if (!create_body(scene, id, e, nullptr, error)) {
        destroy();
        return false;
      }
    }
    return true;
  }

  void sync(const Scene& scene, const std::vector<EntityId>& ids) override {
    if (!b2World_IsValid(world_)) return;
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
          b2Body_SetTransform(it->second.id, {w.pos.x, w.pos.y}, b2MakeRot(w.rot));
          b2Body_SetAwake(it->second.id, true);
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
          const b2Vec2 v = b2Body_GetLinearVelocity(it->second.id);
          keep = Motion{{v.x, v.y}, b2Body_GetAngularVelocity(it->second.id)};
          carry = &keep;
        }
        drop_body(it);
      }
      std::string err;
      if (!create_body(scene, id, *e, carry, err)) Log::warn("physics: {}", err);
    }
  }

  void step(double dt) override {
    if (!b2World_IsValid(world_)) return;
    b2World_Step(world_, static_cast<float>(dt), kSubSteps);
    collect_events();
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
      const b2Vec2 p = b2Body_GetPosition(b.id);
      const float rot = b2Rot_GetAngle(b2Body_GetRotation(b.id));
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
      b2Body_SetTransform(b.id, {w.pos.x, w.pos.y}, b2MakeRot(w.rot));
      b.pose = w;
    }
  }

  vec2 gravity() const override { return gravity_; }
  void set_gravity(vec2 g) override {
    gravity_ = g;
    if (b2World_IsValid(world_)) b2World_SetGravity(world_, {g.x, g.y});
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
      b2Body_ApplyLinearImpulse(owner->second.id, {impulse.x, impulse.y}, {where.x, where.y}, true);
      return true;
    }
    if (it->second.type != BodyType::Dynamic) return false;
    if (pt) b2Body_ApplyLinearImpulse(it->second.id, {impulse.x, impulse.y}, {pt->x, pt->y}, true);
    else b2Body_ApplyLinearImpulseToCenter(it->second.id, {impulse.x, impulse.y}, true);
    return true;
  }

  RayHit2 raycast(vec2 from, vec2 to) const override {
    RayHit2 out;
    if (!b2World_IsValid(world_)) return out;
    // b2World_CastRayClosest also reports sensor shapes; the contract (and agents
    // asking "what is below me") wants solid colliders only, so filter in the callback.
    struct Closest {
      bool hit = false;
      b2ShapeId shape = b2_nullShapeId;
      b2Vec2 point{}, normal{};
      float fraction = 1.0f;
    } c;
    const auto fcn = [](b2ShapeId s, b2Vec2 p, b2Vec2 n, float fraction, void* ctx) -> float {
      if (b2Shape_IsSensor(s)) return -1.0f;  // ignore, keep the current clip
      auto* best = static_cast<Closest*>(ctx);
      if (!best->hit || fraction < best->fraction) *best = Closest{true, s, p, n, fraction};
      return fraction;  // clip the ray here: only closer shapes are reported after this
    };
    b2World_CastRay(world_, {from.x, from.y}, {to.x - from.x, to.y - from.y}, b2DefaultQueryFilter(), fcn, &c);
    if (!c.hit) return out;
    out.hit = true;
    out.entity = shape_entity(c.shape);
    out.point = {c.point.x, c.point.y};
    out.normal = {c.normal.x, c.normal.y};
    out.fraction = c.fraction;
    return out;
  }

  std::vector<Contact2> take_contacts() override { return std::exchange(contacts_, {}); }

  std::vector<Contact2> touching() const override {
    std::set<std::pair<std::pair<EntityId, EntityId>, bool>> pairs;  // sorted: deterministic
    std::vector<b2ContactData> data;
    std::vector<b2ShapeId> shapes, overlaps;
    for (const auto& [id, b] : bodies_) {
      data.resize(static_cast<std::size_t>(std::max(0, b2Body_GetContactCapacity(b.id))));
      const int n = data.empty() ? 0 : b2Body_GetContactData(b.id, data.data(), static_cast<int>(data.size()));
      for (int i = 0; i < n; ++i) {
        if (data[static_cast<std::size_t>(i)].manifold.pointCount <= 0) continue;
        const EntityId a = shape_entity(data[static_cast<std::size_t>(i)].shapeIdA),
                       c = shape_entity(data[static_cast<std::size_t>(i)].shapeIdB);
        if (a != kNoEntity && c != kNoEntity) pairs.insert({std::minmax(a, c), false});
      }
      shapes.resize(static_cast<std::size_t>(std::max(0, b2Body_GetShapeCount(b.id))));
      const int ns = shapes.empty() ? 0 : b2Body_GetShapes(b.id, shapes.data(), static_cast<int>(shapes.size()));
      for (int s = 0; s < ns; ++s) {
        const b2ShapeId sh = shapes[static_cast<std::size_t>(s)];
        if (!b2Shape_IsSensor(sh)) continue;
        overlaps.resize(static_cast<std::size_t>(std::max(0, b2Shape_GetSensorCapacity(sh))));
        const int no = overlaps.empty() ? 0 : b2Shape_GetSensorOverlaps(sh, overlaps.data(), static_cast<int>(overlaps.size()));
        for (int k = 0; k < no; ++k) {
          const EntityId other = shape_entity(overlaps[static_cast<std::size_t>(k)]);
          const EntityId self = shape_entity(sh);
          if (other != kNoEntity && self != kNoEntity) pairs.insert({std::minmax(self, other), true});
        }
      }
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
        const b2Vec2 p = b2Body_GetWorldPoint(owner->second.id, {ps.local[0], ps.local[1]});
        const b2Vec2 v = b2Body_GetWorldPointVelocity(owner->second.id, p);
        pos = {p.x, p.y};
        vel = {v.x, v.y};
        rot = b2Rot_GetAngle(b2Body_GetRotation(owner->second.id)) + ps.local[2];
        return true;
      }
      return false;
    }
    const b2Vec2 p = b2Body_GetPosition(it->second.id);
    const b2Vec2 v = b2Body_GetLinearVelocity(it->second.id);
    pos = {p.x, p.y};
    vel = {v.x, v.y};
    rot = b2Rot_GetAngle(b2Body_GetRotation(it->second.id));
    return true;
  }

  bool motion(EntityId id, vec2& velocity, float& angular) const override {
    auto it = bodies_.find(id);
    if (it == bodies_.end()) return false;
    const b2Vec2 v = b2Body_GetLinearVelocity(it->second.id);
    velocity = {v.x, v.y};
    angular = b2Body_GetAngularVelocity(it->second.id);
    return true;
  }

  bool set_motion(EntityId id, vec2 velocity, float angular) override {
    auto it = bodies_.find(id);
    if (it == bodies_.end()) return false;
    if (it->second.type == BodyType::Static) return true;
    b2Body_SetLinearVelocity(it->second.id, {velocity.x, velocity.y});
    b2Body_SetAngularVelocity(it->second.id, angular);
    return true;
  }

  std::size_t body_count() const override { return bodies_.size(); }

  std::uint64_t state_hash() const override {
    std::uint64_t h = hash64("kinex.physics2d", 15);
    for (const auto& [id, b] : bodies_) {
      const b2Vec2 p = b2Body_GetPosition(b.id);
      const b2Rot q = b2Body_GetRotation(b.id);
      const b2Vec2 v = b2Body_GetLinearVelocity(b.id);
      const float w = b2Body_GetAngularVelocity(b.id);
      const float vals[7] = {p.x, p.y, q.c, q.s, v.x, v.y, w};
      h = hash64_append(h, &id, sizeof id);
      h = hash64_append(h, vals, sizeof vals);
    }
    return h;
  }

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
    b2BodyId id;
    BodyType type;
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

  // Box2D asserts (debug) or corrupts its broadphase (release) on non-finite or
  // absurd poses; huge scales along a parent chain overflow to inf.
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
    b2BodyDef bd = b2DefaultBodyDef();
    BodyType type = e.body ? e.body->type : BodyType::Static;
    bd.type = type == BodyType::Dynamic ? b2_dynamicBody : type == BodyType::Kinematic ? b2_kinematicBody : b2_staticBody;
    bd.position = {w.pos.x, w.pos.y};
    bd.rotation = b2MakeRot(w.rot);
    bd.userData = id_to_ptr(id);
    if (e.body) {
      const RigidBody2D& rb = *e.body;
      bd.gravityScale = rb.gravity_scale;
      bd.linearDamping = rb.linear_damping;
      bd.angularDamping = rb.angular_damping;
      bd.fixedRotation = rb.fixed_rotation;
      bd.isBullet = rb.bullet;
      bd.linearVelocity = {rb.velocity.x, rb.velocity.y};
      bd.angularVelocity = rb.angular_velocity;
      if (carry) {
        bd.linearVelocity = {carry->velocity.x, carry->velocity.y};
        bd.angularVelocity = carry->angular;
      }
    }
    const b2BodyId body = b2CreateBody(world_, &bd);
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
      b2ShapeDef sd = b2DefaultShapeDef();
      sd.material.friction = c.friction;
      sd.material.restitution = c.restitution;
      sd.isSensor = c.sensor;
      sd.enableSensorEvents = true;
      sd.enableContactEvents = true;
      sd.userData = id_to_ptr(pc.e->id);
      sd.density = mass_given ? e.body->mass / solid_area : c.density;
      if (c.shape == ColliderShape::Circle) {
        const b2Circle circle{{pc.local[0], pc.local[1]}, c.radius * std::max(pc.sx, pc.sy)};
        b2CreateCircleShape(body, &sd, &circle);
      } else {
        const b2Polygon box =
            b2MakeOffsetBox(c.half.x * pc.sx, c.half.y * pc.sy, {pc.local[0], pc.local[1]}, b2MakeRot(pc.local[2]));
        b2CreatePolygonShape(body, &sd, &box);
      }
    }
    for (const PartSig& ps : parts) parts_[ps.id] = id;
    bodies_.emplace(id, Body{body, type, signature(e, w), std::move(parts), w});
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
    b2DestroyBody(it->second.id);
    bodies_.erase(it);
  }

  void collect_events() {
    const b2ContactEvents ce = b2World_GetContactEvents(world_);
    for (int i = 0; i < ce.beginCount; ++i) {
      const EntityId a = shape_entity(ce.beginEvents[i].shapeIdA), b = shape_entity(ce.beginEvents[i].shapeIdB);
      if (a != kNoEntity && b != kNoEntity) contacts_.push_back({a, b, false});
    }
    const b2SensorEvents se = b2World_GetSensorEvents(world_);
    for (int i = 0; i < se.beginCount; ++i) {
      const EntityId a = shape_entity(se.beginEvents[i].sensorShapeId),
                     b = shape_entity(se.beginEvents[i].visitorShapeId);
      if (a != kNoEntity && b != kNoEntity) contacts_.push_back({a, b, true});
    }
  }

  void destroy() {
    if (b2World_IsValid(world_)) b2DestroyWorld(world_);
    world_ = b2_nullWorldId;
    bodies_.clear();
    parts_.clear();
    contacts_.clear();
  }

  b2WorldId world_ = b2_nullWorldId;
  std::map<EntityId, Body> bodies_;
  std::map<EntityId, EntityId> parts_;  // collider-only descendant -> the entity whose body carries it
  std::vector<Contact2> contacts_;
  vec2 gravity_{0.0f, -9.8f};
};

}  // namespace

std::unique_ptr<IPhysics2D> make_physics_box2d() { return std::make_unique<PhysicsBox2D>(); }

}  // namespace d3
