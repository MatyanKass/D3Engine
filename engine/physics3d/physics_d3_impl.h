// The class behind make_physics3d_d3(). physics_d3.cpp: bodies and the common interface.
#pragma once

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "physics3d/d3_headers.h"

#include "core/quat.h"
#include "physics3d/physics3d.h"
#include "scene/scene.h"

namespace d3 {

namespace p3 = ::d3::phys::dim3;

inline p3::Vec3 to_p3(vec3 v) { return {v.x, v.y, v.z}; }
inline p3::Quat to_p3(vec4 q) { return {q.x, q.y, q.z, q.w}; }
inline p3::DVec3 to_p3d(vec3 v) { return {double(v.x), double(v.y), double(v.z)}; }
inline vec3 from_p3(p3::Vec3 v) { return {v.x, v.y, v.z}; }
inline vec3 from_p3(const p3::DVec3& v) { return {float(v.x), float(v.y), float(v.z)}; }
inline vec4 from_p3(p3::Quat q) { return {q.x, q.y, q.z, q.w}; }

class Physics3D_D3 final : public IPhysics3D {
 public:
  Physics3D_D3();
  ~Physics3D_D3() override;

  const char* backend_name() const override { return "d3physics"; }
  bool build(const Scene& scene, std::string& error) override;
  void sync(const Scene& scene, const std::vector<EntityId>& ids) override;
  void step(double dt) override;
  void write_back(Scene& scene) const override;
  vec3 gravity() const override { return s_.gravity; }
  void set_gravity(vec3 g) override;
  bool apply_impulse(EntityId id, vec3 impulse, const vec3* world_point) override;
  RayHit3 raycast(vec3 from, vec3 to) const override;
  std::vector<Contact3> take_contacts() override { return std::exchange(s_.contacts, {}); }
  std::vector<Contact3> touching() const override;
  std::unique_ptr<IPhysics3D> clone() const override;
  bool body_state(EntityId id, BodyState3& out) const override;
  bool motion(EntityId id, vec3& velocity, vec3& angular) const override;
  bool set_motion(EntityId id, vec3 velocity, vec3 angular) override;
  std::size_t body_count() const override { return s_.bodies.size(); }
  std::uint64_t state_hash() const override;
  std::vector<Shape3> shapes() const override;
  bool shape_mesh(int handle, Mesh3& out) const override;

 private:
  // Everything about an entity that shapes its body, except the pose.
  struct Signature {
    std::optional<RigidBody3D> body;
    std::optional<Collider3D> collider;
    vec3 scale{1, 1, 1};
    bool operator==(const Signature&) const = default;
  };
  // A collider-only descendant whose shape lives on this body.
  struct Part {
    EntityId id = kNoEntity;
    Collider3D collider;
    vec3 scale{1, 1, 1};
    vec3 pos{};  // in the frame of the body
    vec4 rot{0, 0, 0, 1};
    bool operator==(const Part&) const = default;
  };
  struct Body {
    int id = -1;               // in the world; may be dead when the thing was broken
    std::uint64_t serial = 0;  // unique per world body: what hangs on a body dies with it
    BodyType type = BodyType::Static;
    Signature sig;
    std::vector<Part> parts;
    mutable Transform3D pose;  // world pose the scene had when last created/synced/written back
  };
  struct Motion {
    vec3 velocity{}, angular{};
  };
  struct Pair {  // two entities whose shapes touch
    EntityId a = kNoEntity, b = kNoEntity;
    bool sensor = false;
    auto operator<=>(const Pair&) const = default;
  };

  // All that a clone copies as it is; the D3 Physics objects are in sim_.
  struct State {
    vec3 gravity{0.0f, -9.8f, 0.0f};
    std::uint64_t serial = 0;
    std::map<EntityId, Body> bodies;
    std::map<EntityId, EntityId> parts;  // collider-only descendant -> the entity whose body carries it
    std::vector<Contact3> contacts;
    std::map<std::pair<int, int>, Pair> shape_pairs;  // touching shapes -> their entities
    std::map<Pair, int> pairs;                        // entities -> how many of their shapes touch
    bool bodies_went = false;                         // some shape may have died since the last step
  };

  p3::World& world() { return sim_->world; }
  const p3::World& world() const { return sim_->world; }
  void make_sim();
  bool create_body(const Scene& scene, EntityId id, const Entity& e, const Motion* carry, std::string& error);
  void drop_body(std::map<EntityId, Body>::iterator it);
  std::vector<Part> parts_of(const Scene& scene, EntityId owner, const Transform3D& ow) const;
  void collect_events();
  // The body that carries `id`: its own, or its owner's for a collider-only part. -1 = none.
  int body_of(EntityId id, std::uint64_t* serial = nullptr) const;
  EntityId entity_of(int shape) const;

  std::unique_ptr<p3::Simulation> sim_;
  State s_;
};

}  // namespace d3
