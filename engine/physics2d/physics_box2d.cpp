// Box2D v3 backend. Body user data = entity id. Shapes are created in entity id
// order so the world (and its contact order) is the same on every run.
#include "physics2d/physics_box2d.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <utility>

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
      const Transform2D w = scene.world_transform(id);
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
      }
      const b2BodyId body = b2CreateBody(world_, &bd);
      bodies_.emplace(id, Body{body, type});

      if (e.collider) {
        const Collider2D& c = *e.collider;
        const float sx = std::fabs(w.scale.x), sy = std::fabs(w.scale.y);
        b2ShapeDef sd = b2DefaultShapeDef();
        sd.material.friction = c.friction;
        sd.material.restitution = c.restitution;
        sd.isSensor = c.sensor;
        sd.enableSensorEvents = true;
        sd.enableContactEvents = true;
        float area = 0.0f;
        if (c.shape == ColliderShape::Circle) {
          const float r = c.radius * std::max(sx, sy);
          area = 3.14159265f * r * r;
          sd.density = density_for(e, c, area);
          b2Circle circle{{0.0f, 0.0f}, r};
          b2CreateCircleShape(body, &sd, &circle);
        } else {
          const float hx = c.half.x * sx, hy = c.half.y * sy;
          if (!(hx > 0.0f && hy > 0.0f)) {
            error = "entity " + std::to_string(id) + " '" + e.name + "': box collider has zero size";
            destroy();
            return false;
          }
          area = 4.0f * hx * hy;
          sd.density = density_for(e, c, area);
          const b2Polygon box = b2MakeBox(hx, hy);
          b2CreatePolygonShape(body, &sd, &box);
        }
      }
    }
    return true;
  }

  void step(double dt) override {
    if (!b2World_IsValid(world_)) return;
    b2World_Step(world_, static_cast<float>(dt), kSubSteps);
    collect_events();
  }

  void write_back(Scene& scene) const override {
    for (const auto& [id, b] : bodies_) {
      if (b.type == BodyType::Static) continue;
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
    b2QueryFilter f = b2DefaultQueryFilter();
    const b2RayResult r = b2World_CastRayClosest(world_, {from.x, from.y}, {to.x - from.x, to.y - from.y}, f);
    if (!r.hit) return out;
    out.hit = true;
    out.entity = shape_entity(r.shapeId);
    out.point = {r.point.x, r.point.y};
    out.normal = {r.normal.x, r.normal.y};
    out.fraction = r.fraction;
    return out;
  }

  std::vector<Contact2> take_contacts() override { return std::exchange(contacts_, {}); }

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
  struct Body {
    b2BodyId id;
    BodyType type;
  };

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
