// Kinex (D3 Engine) — 2D physics interface. Backends: Box2D v3 (default for
// now, physics_box2d.h); D3 Physics later. Created by name through
// physics2d/backends.h, never directly. Fixed step (60 Hz by default),
// deterministic: the same scene and inputs give the same state_hash() on every
// platform. Units: meters, seconds, kilograms, radians.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "audio/contact_sound.h"
#include "core/ids.h"
#include "core/vec.h"

namespace d3 {

class Scene;

struct RayHit2 {
  bool hit = false;
  EntityId entity = kNoEntity;
  vec2 point{};
  vec2 normal{};
  float fraction = 0.0f;  // 0..1 along from -> to
};

// Two entities started touching during the last step(s). Sensor overlaps are
// reported too (sensor = true).
struct Contact2 {
  EntityId a = kNoEntity, b = kNoEntity;
  bool sensor = false;
};

// A capability a backend has beyond the common interface (D3 Physics: "d3.cloth",
// "d3.env.heat", "d3.explain", ...; see the D3 Physics plan, section 10.2). The
// engine lists them through `physics.info`; their properties and commands are
// added under `physics.ext.<name>.*` when the first extension lands.
struct PhysicsExtension {
  std::string name;     // "d3.cloth"
  std::string version;  // "0.1"
  std::string doc;      // one line
  nlohmann::json properties = nlohmann::json::object();  // JSON Schema of its settable properties
};

// Contract for implementers: docs/physics-backend.md. Every backend must pass
// tests/test_physics_conformance.cpp, which runs against every registered backend.
class IPhysics2D {
 public:
  virtual ~IPhysics2D() = default;
  virtual const char* backend_name() const = 0;
  // Backend-specific capabilities; none by default (Box2D).
  virtual std::vector<PhysicsExtension> extensions() const { return {}; }

  // (Re)creates the world from the scene: every entity with a RigidBody2D or a
  // Collider2D (collider without body = static). Uses world transforms.
  // Gravity is kept across rebuilds.
  virtual bool build(const Scene& scene, std::string& error) = 0;
  // Makes the bodies of `ids` (and their descendants, whose world transforms
  // follow) match the scene while the world runs: a missing entity or one
  // without RigidBody2D/Collider2D loses its body, a new one gets a body, a
  // changed transform teleports the body (velocity kept), changed body/collider
  // data recreates the body (live velocity kept unless RigidBody2D.velocity
  // itself changed). Unchanged entities are left alone. Called after every
  // successful command/undo/redo that touched entities.
  virtual void sync(const Scene& scene, const std::vector<EntityId>& ids) = 0;
  // One fixed step of dt seconds.
  virtual void step(double dt) = 0;
  // Writes the poses of dynamic/kinematic bodies back to their Transform2D
  // (converted into the parent's space), parents before children whatever their
  // ids. Static bodies below a moving body (a collider-only child) are then moved
  // to their new world pose, so colliders do not stay behind their sprites.
  virtual void write_back(Scene& scene) const = 0;

  virtual vec2 gravity() const = 0;
  virtual void set_gravity(vec2 g) = 0;
  // Impulse in N*s at a world point (nullptr = center of mass). False if the
  // entity has no dynamic body.
  virtual bool apply_impulse(EntityId id, vec2 impulse, const vec2* world_point) = 0;
  // Closest hit along the segment from -> to (sensors are ignored).
  virtual RayHit2 raycast(vec2 from, vec2 to) const = 0;
  // Begin-touch events since the last call, in a deterministic order.
  virtual std::vector<Contact2> take_contacts() = 0;
  // Pairs that are touching right now (sensor overlaps included), each once, in a
  // deterministic order. Lets the engine rebuild a world without replaying their
  // begin-touch events. A backend without it returns nothing (events may repeat).
  virtual std::vector<Contact2> touching() const { return {}; }
  // An independent world in exactly the same state, solver internals included: stepping
  // the copy and the original gives the same bits, and the original is not disturbed.
  // This is what `predict` wants. nullptr = the backend cannot copy itself (Box2D);
  // the engine then rebuilds the live world and the copy from the scene instead, which
  // makes them agree but resets the live solver's warm start.
  virtual std::unique_ptr<IPhysics2D> clone() const { return nullptr; }
  // Backend-specific verbs behind the `physics.*` commands that only some backends have
  // (D3 Physics: "explain", "joint_add", "joint_remove", "rope_add", "rope_detach", "soft_add", "extras_clear",
  // "wind_set", "extras"). params are already schema-validated by the command. A backend
  // without the verb answers ok = false, code "Unsupported".
  struct ExtraResult {
    bool ok = false;
    nlohmann::json value = nlohmann::json::object();
    std::string code, text;
  };
  virtual ExtraResult extra(const std::string& verb, const nlohmann::json& params) {
    (void)params;
    return {false, nlohmann::json::object(), "Unsupported",
            std::string("physics backend '") + backend_name() + "' has no '" + verb +
                "' (switch with project.set_physics_backend {\"backend\":\"d3physics\"})"};
  }
  // World-space segments of things that are not entities (ropes, soft bodies) for drawing.
  virtual void extra_lines(std::vector<std::pair<vec2, vec2>>& out) const { (void)out; }

  // Sound hook (audio/contact_sound.h): a backend that knows real impulses and
  // materials (D3 Physics: emitSoundEvents) reports impacts/slides to `sink` during
  // step() and returns true from emits_contact_sounds(). Others are approximated by
  // Sim from begin contacts. sink may be null (no sound).
  virtual void set_contact_sound_sink(IContactSoundSink* sink) { (void)sink; }
  virtual bool emits_contact_sounds() const { return false; }
  // Pose and velocity of a body; false if the entity has no body.
  virtual bool body_state(EntityId id, vec2& pos, float& rot, vec2& vel) const = 0;
  // Live linear (m/s) and angular (rad/s) velocity; set_motion overrides them
  // (used to copy a running world). False if the entity has no body.
  virtual bool motion(EntityId id, vec2& velocity, float& angular) const = 0;
  virtual bool set_motion(EntityId id, vec2 velocity, float angular) = 0;
  virtual std::size_t body_count() const = 0;
  // Hash of every body's position, rotation and velocities (entity id order).
  virtual std::uint64_t state_hash() const = 0;
};

}  // namespace d3
