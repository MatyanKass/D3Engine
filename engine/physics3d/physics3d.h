// Kinex (D3 Engine) — 3D physics interface, the sibling of physics2d/physics2d.h with the same
// contract and the same names. Backends are made by name through physics3d/backends.h.
// Fixed step, deterministic: the same scene and inputs give the same state_hash() on every
// platform. X right, Y up, right-handed. Units: meters, seconds, kilograms, radians.
//
// The 3D world is separate from the 2D one: it holds the entities with a RigidBody3D or a
// Collider3D and nothing else. There is no 3D renderer yet; shapes(), shape_mesh() and
// surfaces() give one everything it needs.
//
// Guide and rules for implementers: docs/physics3d.md. Every backend must pass
// tests/test_physics3d_conformance.cpp.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/ids.h"
#include "core/vec.h"
#include "physics2d/physics2d.h"  // PhysicsExtension, Contact2 (the event is the same)

namespace d3 {

class Scene;

struct RayHit3 {
  bool hit = false;
  EntityId entity = kNoEntity;  // kNoEntity with hit = true: something that is no entity
  vec3 point{};
  vec3 normal{};
  float fraction = 0.0f;  // 0..1 along from -> to
};

// Two entities started touching. One per pair of entities, however many shapes touch.
using Contact3 = Contact2;

struct BodyState3 {
  vec3 pos{};
  vec4 rot{0.0f, 0.0f, 0.0f, 1.0f};
  vec3 velocity{};  // m/s, of the point `pos`
};

// One shape as it is now, for drawing. Pose = world pose of the shape itself.
struct Shape3 {
  enum Kind { Box, Sphere, Capsule, Cylinder, Hull, Mesh, HeightField };
  Kind kind = Box;            // colliders of the kind cylinder are hulls; Cylinder = a wheel of a vehicle
  int handle = -1;            // for shape_mesh(); -1 = the kind and the sizes say everything
  EntityId entity = kNoEntity;
  vec3 pos{};
  vec4 rot{0.0f, 0.0f, 0.0f, 1.0f};
  vec3 half{};                // Box
  float radius = 0.0f;        // Sphere, Capsule, Cylinder
  float half_height = 0.0f;   // Capsule (straight part), Cylinder; along the shape's Y
  bool sensor = false;
  bool piece = false;         // a piece of a broken thing: it moves on its own, not with its entity
};

// Triangles in the frame of the shape, counter-clockwise from outside.
struct Mesh3 {
  std::vector<vec3> points;
  std::vector<std::uint32_t> triangles;  // 3 per triangle
};

// Something that bends or flows, in world space: triangles (cloth, soft, water) or segments (rope).
struct Surface3 {
  std::string kind;  // "cloth", "soft", "rope", "water"
  int handle = 0;    // as returned by the command that made it
  std::vector<vec3> points;
  std::vector<std::uint32_t> indices;  // 3 per triangle; rope: 2 per segment
};

class IPhysics3D {
 public:
  virtual ~IPhysics3D() = default;
  virtual const char* backend_name() const = 0;
  virtual std::vector<PhysicsExtension> extensions() const { return {}; }

  // (Re)creates the world from the scene: every entity with a RigidBody3D or a Collider3D
  // (a lone collider is static; a collider below a RigidBody3D is a part of that body).
  // An entity that cannot have a body (non-finite pose, bad geometry, dynamic mesh) is left
  // out with a warning in the log; the rest is built. Gravity and what extra() made is kept.
  virtual bool build(const Scene& scene, std::string& error) = 0;
  // Brings the bodies of `ids` and their descendants in line with the scene while the world
  // runs. Same rules as IPhysics2D::sync: a changed transform teleports (velocity kept),
  // changed data recreates the body (live velocity kept unless the component's velocity was edited).
  virtual void sync(const Scene& scene, const std::vector<EntityId>& ids) = 0;
  virtual void step(double dt) = 0;
  // Poses of moving bodies -> Transform3D, in the parent's space, parents first.
  virtual void write_back(Scene& scene) const = 0;

  virtual vec3 gravity() const = 0;
  virtual void set_gravity(vec3 g) = 0;
  // N*s at a world point (nullptr = center of mass). False without a dynamic body.
  virtual bool apply_impulse(EntityId id, vec3 impulse, const vec3* world_point) = 0;
  // Closest hit along from -> to, sensors ignored.
  virtual RayHit3 raycast(vec3 from, vec3 to) const = 0;
  virtual std::vector<Contact3> take_contacts() = 0;
  virtual std::vector<Contact3> touching() const { return {}; }
  // An independent world in exactly the same state; nullptr = not possible.
  virtual std::unique_ptr<IPhysics3D> clone() const { return nullptr; }

  // Verbs behind the physics3d.* commands that go beyond this interface (joints, vehicles,
  // water, ...). params are schema-validated by the command.
  using ExtraResult = IPhysics2D::ExtraResult;
  virtual ExtraResult extra(const std::string& verb, const nlohmann::json& params) {
    (void)params;
    return {false, nlohmann::json::object(), "Unsupported",
            std::string("3D physics backend '") + backend_name() + "' has no '" + verb + "'"};
  }

  virtual bool body_state(EntityId id, BodyState3& out) const = 0;
  // Velocity of the center of mass (m/s) and angular velocity (rad/s, world axes).
  virtual bool motion(EntityId id, vec3& velocity, vec3& angular) const = 0;
  virtual bool set_motion(EntityId id, vec3 velocity, vec3 angular) = 0;
  virtual std::size_t body_count() const = 0;  // of entities
  virtual std::uint64_t state_hash() const = 0;

  // ---- for a renderer (all in a fixed order)
  virtual std::vector<Shape3> shapes() const { return {}; }
  virtual bool shape_mesh(int handle, Mesh3& out) const {
    (void)handle, (void)out;
    return false;
  }
  virtual void surfaces(std::vector<Surface3>& out) const { (void)out; }
};

}  // namespace d3
