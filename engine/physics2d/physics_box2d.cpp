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

EntityId shape_entity(b2ShapeId s) {
  if (!b2Shape_IsValid(s)) return kNoEntity;
  return ptr_to_id(b2Body_GetUserData(b2Shape_GetBody(s)));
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
      if (!e.body && !e.collider) continue;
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
    for (EntityId id : todo) {
      const Entity* e = scene.find(id);
      auto it = bodies_.find(id);
      if (!e || (!e->body && !e->collider)) {
        if (it != bodies_.end()) {
          b2DestroyBody(it->second.id);
          bodies_.erase(it);
        }
        continue;
      }
      const Transform2D w = scene.world_transform(id);
      const Signature sig = signature(*e, w);
      if (it != bodies_.end() && it->second.sig == sig) {
        const Transform2D& last = it->second.pose;
        if (!sane_pose(w)) {
          Log::warn("physics: entity {} '{}': world pose is not finite or beyond 1e9; body removed", id, e->name);
          b2DestroyBody(it->second.id);
          bodies_.erase(it);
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
        b2DestroyBody(it->second.id);
        bodies_.erase(it);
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
    // Static bodies (e.g. a collider-only child) under a moving body: the scene
    // carries them along with the parent, so teleport the body after it. Id order.
    // Approximation: the collider trails the parent by one step and moves as a
    // teleported static body (no velocity for the solver).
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
    if (it == bodies_.end() || it->second.type != BodyType::Dynamic) return false;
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
          if (other != kNoEntity) pairs.insert({std::minmax(id, other), true});
        }
      }
    }
    std::vector<Contact2> out;
    for (const auto& [pair, sensor] : pairs) out.push_back({pair.first, pair.second, sensor});
    return out;
  }

  bool body_state(EntityId id, vec2& pos, float& rot, vec2& vel) const override {
    auto it = bodies_.find(id);
    if (it == bodies_.end()) return false;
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

  struct Body {
    b2BodyId id;
    BodyType type;
    Signature sig;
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
    bodies_.emplace(id, Body{body, type, signature(e, w), w});

    if (e.collider) {
      const Collider2D& c = *e.collider;
      const float sx = std::fabs(w.scale.x), sy = std::fabs(w.scale.y);
      b2ShapeDef sd = b2DefaultShapeDef();
      sd.material.friction = c.friction;
      sd.material.restitution = c.restitution;
      sd.isSensor = c.sensor;
      sd.enableSensorEvents = true;
      sd.enableContactEvents = true;
      if (c.shape == ColliderShape::Circle) {
        const float r = c.radius * std::max(sx, sy);
        sd.density = density_for(e, c, 3.14159265f * r * r);
        b2Circle circle{{0.0f, 0.0f}, r};
        b2CreateCircleShape(body, &sd, &circle);
      } else {
        const float hx = c.half.x * sx, hy = c.half.y * sy;
        sd.density = density_for(e, c, 4.0f * hx * hy);
        const b2Polygon box = b2MakeBox(hx, hy);
        b2CreatePolygonShape(body, &sd, &box);
      }
    }
    return true;
  }

  static float density_for(const Entity& e, const Collider2D& c, float area) {
    // RigidBody2D.mass (> 0) wins for dynamic bodies: density = mass / area.
    if (e.body && e.body->type == BodyType::Dynamic && e.body->mass > 0.0f && area > 0.0f) return e.body->mass / area;
    return c.density;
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
    contacts_.clear();
  }

  b2WorldId world_ = b2_nullWorldId;
  std::map<EntityId, Body> bodies_;
  std::vector<Contact2> contacts_;
  vec2 gravity_{0.0f, -9.8f};
};

}  // namespace

std::unique_ptr<IPhysics2D> make_physics_box2d() { return std::make_unique<PhysicsBox2D>(); }

}  // namespace d3
