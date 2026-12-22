// The class behind make_physics3d_d3(). physics_d3.cpp: bodies and the common interface;
// physics_d3_extra.cpp: what the physics3d.* commands add (joints, cloth, vehicles, water, ...).
//
// What was added is a record of what was asked for plus the live D3 Physics object. The records
// outlive the bodies: after build() or an edit that recreates a body, refresh_extras() makes the
// live half again. Records are keyed by entity id or handle and walked in that order.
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
  void surfaces(std::vector<Surface3>& out) const override;
  std::vector<PhysicsExtension> extensions() const override;
  ExtraResult extra(const std::string& verb, const nlohmann::json& params) override;

 private:
  using json = nlohmann::json;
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
    int hidden = -1;           // a shape that is only there for its mass
    mutable Transform3D pose;  // world pose the scene had when last created/synced/written back
  };
  struct Motion {
    vec3 velocity{}, angular{};
  };
  // ---- what extra() makes
  struct Joint {
    std::string kind;
    EntityId a = kNoEntity, b = kNoEntity;  // b = kNoEntity: the world
    vec3 at_a{}, at_b{};                    // anchors in the frames of a and b
    vec3 axis{0, 1, 0};                     // in the frame of b
    vec3 rel_pos{};                         // pose of a in the frame of b as mounted: the zero of angle and way
    vec4 rel_rot{0, 0, 0, 1};
    float length = -1.0f;
    bool limits = false, motor = false;
    float lower = 0, upper = 0, motor_speed = 0, motor_force = 0, break_force = 1e30f;
    int live = -1;
    std::uint64_t serial_a = 0, serial_b = 0;
  };
  struct Pin {
    int vertex = 0;
    EntityId entity = kNoEntity;
    std::uint64_t serial = 0;
  };
  struct Soft {
    std::string kind;  // "rope", "cloth", "soft"
    json params;
    int object = -1;
    std::vector<Pin> pins;
    bool free_first = false, free_last = false;  // rope: ends let go by rope_detach
  };
  struct Car {
    std::string preset;
    float ground = 0;
    p3::VehicleDef def;
    p3::Vehicle car;
    std::uint64_t serial = 0;
  };
  struct Walker {
    p3::CharacterDef def;
    p3::Character who;
    vec3 push{};                  // m/s from impulses since the last step
    bool here = false;            // its entity is there and has no body of its own
    mutable vec3 pos{};           // the scene's idea of where the feet are
  };
  struct Breakable {
    int material = 0;
    std::optional<vec3> brick;
  };
  struct Burnable {
    std::uint8_t material = 0;
    float temperature = 293.15f;
    std::uint64_t serial = 0;
  };
  struct Burner {
    p3::EnvSource source;
    int live = -1;
  };
  struct Pilot {
    vec3 at{};
    float radius = 0.3f;
    double seconds = 0;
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
    bool statics_changed = false;                     // the bed of the water and the walls of the air are out of date

    int next_handle = 1;  // joints, soft things and burners share the numbers
    std::map<int, Joint> joints;
    std::map<int, Soft> softs;
    std::map<EntityId, Car> cars;
    std::map<EntityId, Walker> walkers;
    std::map<EntityId, Breakable> breakables;
    std::map<EntityId, Burnable> burnables;
    std::map<int, Burner> burners;
    std::vector<Pilot> pilots;
    std::optional<json> water;  // params of water_set
    vec3 wind{};
    float gust = 0;
    std::vector<std::pair<std::string, double>> values;  // property_set, in order
  };

  p3::World& world() { return sim_->world; }
  const p3::World& world() const { return sim_->world; }
  void make_sim();
  bool create_body(const Scene& scene, EntityId id, const Entity& e, const Motion* carry, std::string& error);
  bool make_body(EntityId id, const std::string& name, const Signature& sig, std::vector<Part> parts,
                 const Transform3D& pose, const Motion* carry, std::string& error);
  bool remake_body(EntityId id, std::string& error);  // the same data at the present pose; a broken thing is whole again
  void drop_body(std::map<EntityId, Body>::iterator it);
  std::vector<Part> parts_of(const Scene& scene, EntityId owner, const Transform3D& ow) const;
  void collect_events();
  // The body that carries `id`: its own, or its owner's for a collider-only part. -1 = none.
  int body_of(EntityId id, std::uint64_t* serial = nullptr) const;
  EntityId entity_of(int shape) const;

  // ---- physics_d3_extra.cpp
  bool idle() const;                   // nothing here that a step could change
  void rebuild_extras();               // after make_sim(): everything the records ask for
  void refresh_extras();               // after bodies came or went
  void sync_walkers(const Scene& scene, const std::vector<EntityId>* ids);  // null: all
  void drop_debris(EntityId id);
  static vec3 velocity_of(const Walker& w) {
    const vec3 v = from_p3(w.who.velocity());
    return {v.x + w.push.x, v.y + w.push.y, v.z + w.push.z};
  }
  void before_step(float dt);
  void mark_rubble(int body);
  bool air_can_follow() const;
  void after_step();
  bool mount(Joint& j);
  bool make_soft(int handle, Soft& s, std::string& error);
  void make_water();
  void read_bed();
  void reread_bed();
  p3::Environment& air();
  void apply_air_and_gravity();
  void apply_values(const std::string& prefix);
  int brick_wall(EntityId id, const Signature& sig, const p3::BodyDef& def, vec3 brick);
  bool make_breakable(EntityId id, int body);
  void registry(PropertyRegistry& reg) const;
  json report() const;
  json vehicle_report(const Car& c) const;
  json character_report(const Walker& w) const;
  ExtraResult extra_joint(const json& p);
  ExtraResult extra_soft(const std::string& verb, const json& p);
  ExtraResult extra_vehicle(const std::string& verb, const json& p);
  ExtraResult extra_character(const std::string& verb, const json& p);
  ExtraResult extra_matter(const std::string& verb, const json& p);
  ExtraResult extra_tuning(const std::string& verb, const json& p);
  ExtraResult extra_remove(const json& p);

  std::unique_ptr<p3::Simulation> sim_;
  State s_;
};

}  // namespace d3
