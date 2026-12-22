// physics3d.* commands: the 3D siblings of physics.* (builtin_physics.cpp) with the same names
// where they do the same, and the extensions of the 3D backend. They talk to
// Context::physics3d; without a running world they answer NoPhysics. Always registered, so the
// manifest, the MCP tools and the script API are the same in every build.
#include <cmath>
#include <string>

#include "commands/builtin.h"
#include "commands/registry.h"
#include "core/quat.h"
#include "physics3d/backends.h"
#include "scene/components.h"
#include "scene/project.h"
#include "scene/scene.h"

namespace d3 {

using nlohmann::json;

namespace {

json vec3_schema(const char* doc, const char* units, double limit = 1e7) {
  json s{{"type", "array"},
         {"items", {{"type", "number"}, {"minimum", -limit}, {"maximum", limit}}},
         {"minItems", 3},
         {"maxItems", 3},
         {"description", doc}};
  if (units) s["x-units"] = units;
  return s;
}
json num(const char* doc, double lo, double hi, const char* units = nullptr) {
  json j{{"type", "number"}, {"minimum", lo}, {"maximum", hi}, {"description", doc}};
  if (units) j["x-units"] = units;
  return j;
}
json integer(const char* doc, long long lo, long long hi) {
  return json{{"type", "integer"}, {"minimum", lo}, {"maximum", hi}, {"description", doc}};
}
json boolean(const char* doc) { return json{{"type", "boolean"}, {"description", doc}}; }
json entity(const char* doc) { return json{{"type", "integer"}, {"minimum", 1}, {"description", doc}}; }
json choice(const char* doc, std::vector<std::string> values) {
  return json{{"type", "string"}, {"enum", std::move(values)}, {"description", doc}};
}
json text(const char* doc, int longest) {
  return json{{"type", "string"}, {"maxLength", longest}, {"description", doc}};
}
json object(json props, std::vector<std::string> required = {}) {
  json s{{"type", "object"}, {"properties", std::move(props)}, {"additionalProperties", false}};
  if (!required.empty()) s["required"] = std::move(required);
  return s;
}
json handle(const char* doc) { return integer(doc, 1, 1LL << 31); }

vec3 to_vec3(const json& a) { return {a[0].get<float>(), a[1].get<float>(), a[2].get<float>()}; }
json from_vec3(vec3 v) { return json::array({float_json(v.x), float_json(v.y), float_json(v.z)}); }

Result no_physics() {
  return Result::failure("NoPhysics", "no running 3D world in this session (start one with kinex run / shot / playtest)");
}

// A command whose work is IPhysics3D::extra(verb, params).
void add_extra(Registry& reg, const char* verb, const char* doc, json params, bool writes = true) {
  const std::string v = verb;
  reg.add(CommandDesc{
      "physics3d." + v, "physics3d",
      std::string(doc) + (writes ? " Not undoable, not saved (changes the running simulation)." : ""),
      std::move(params), json{{"type", "object"}},
      writes ? std::vector<std::string>{"physics.write"} : std::vector<std::string>{}, false,
      [v](Context& ctx, const json& p) {
        if (!ctx.physics3d) return no_physics();
        if (v == "character_add") {  // the backend only sees the entity when the scene is synced after this
          const Entity* e = ctx.scene ? ctx.scene->find(p["id"].get<EntityId>()) : nullptr;
          if (!e || !e->transform3)
            return Result::failure("NotFound", "entity " + p["id"].dump() + " does not exist or has no Transform3D");
        }
        IPhysics3D::ExtraResult r = ctx.physics3d->extra(v, p);
        if (!r.ok) return Result::failure(r.code.empty() ? "Failed" : r.code, r.text);
        for (const char* k : {"a", "b", "id", "attach"})
          if (p.contains(k)) ctx.touch(p[k].get<EntityId>());
        return Result::success(std::move(r.value));
      },
      nullptr});
}

void register_common(Registry& reg) {
  reg.add(CommandDesc{
      "physics3d.info", "physics3d",
      "Which 3D physics backend runs this world, its extensions with their settable properties, and every 3D "
      "backend in this build. Works without a running world.",
      object(json::object()),
      json::parse(R"({"type":"object","properties":{"running":{"type":"boolean"},"backend":{"type":"string"},)"
                  R"("project_backend":{"type":"string"},"default":{"type":"string"},)"
                  R"("bodies":{"type":"integer"},"extensions":{"type":"array"},"available":{"type":"array"}}})"),
      {}, false,
      [](Context& ctx, const json&) {
        json available = json::array();
        for (const Physics3DBackendInfo& b : physics3d_backends())
          available.push_back(json{{"name", b.name}, {"description", b.description}});
        json out{{"running", ctx.physics3d != nullptr},
                 {"default", kDefaultPhysics3DBackend},
                 {"project_backend", ctx.project && !ctx.project->physics3d_backend.empty()
                                         ? ctx.project->physics3d_backend
                                         : std::string(kDefaultPhysics3DBackend)},
                 {"available", std::move(available)}};
        if (ctx.physics3d) {
          json ext = json::array();
          for (const PhysicsExtension& e : ctx.physics3d->extensions())
            ext.push_back(json{{"name", e.name}, {"version", e.version}, {"doc", e.doc}, {"properties", e.properties}});
          out["backend"] = ctx.physics3d->backend_name();
          out["bodies"] = ctx.physics3d->body_count();
          out["extensions"] = std::move(ext);
        }
        return Result::success(std::move(out));
      },
      nullptr});

  reg.add(CommandDesc{
      "physics3d.set_gravity", "physics3d", "Set the gravity of the 3D world (m/s^2). Default (0, -9.8, 0).",
      object({{"gravity", vec3_schema("gravity vector", "m/s^2", 1000)}}, {"gravity"}),
      json::parse(R"({"type":"object","properties":{"gravity":{"type":"array"},"previous":{"type":"array"}}})"),
      {"physics.write"}, true,
      [](Context& ctx, const json& p) {
        if (!ctx.physics3d) return no_physics();
        const vec3 g = to_vec3(p["gravity"]), old = ctx.physics3d->gravity();
        ctx.physics3d->set_gravity(g);
        ctx.undo_data = json{{"previous", from_vec3(old)}};
        return Result::success(json{{"gravity", from_vec3(g)}, {"previous", from_vec3(old)}});
      },
      [](Context& ctx, const json& u) {
        if (!ctx.physics3d) return no_physics();
        ctx.physics3d->set_gravity(to_vec3(u["previous"]));
        return Result::success();
      }});

  reg.add(CommandDesc{
      "physics3d.get_gravity", "physics3d", "Current gravity of the 3D world (m/s^2).", object(json::object()),
      json::parse(R"({"type":"object","properties":{"gravity":{"type":"array"}}})"), {}, false,
      [](Context& ctx, const json&) {
        if (!ctx.physics3d) return no_physics();
        return Result::success(json{{"gravity", from_vec3(ctx.physics3d->gravity())}});
      },
      nullptr});

  reg.add(CommandDesc{
      "physics3d.apply_impulse", "physics3d",
      "Apply a linear impulse (N*s) to a dynamic 3D body, at a world point or its center of mass. Not undoable "
      "(changes the running simulation).",
      object({{"id", entity("entity with a dynamic RigidBody3D (or a character)")},
              {"impulse", vec3_schema("impulse", "N*s", 1e9)},
              {"point", vec3_schema("world point; absent = center of mass", "m")}},
             {"id", "impulse"}),
      json::parse(R"({"type":"object","properties":{"velocity":{"type":"array"}}})"), {"physics.write"}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.physics3d) return no_physics();
        const EntityId id = p["id"].get<EntityId>();
        vec3 at{};
        if (p.contains("point")) at = to_vec3(p["point"]);
        if (!ctx.physics3d->apply_impulse(id, to_vec3(p["impulse"]), p.contains("point") ? &at : nullptr))
          return Result::failure("NotFound", "entity " + std::to_string(id) + " has no dynamic 3D body");
        ctx.touch(id);
        BodyState3 s;
        ctx.physics3d->body_state(id, s);
        return Result::success(json{{"velocity", from_vec3(s.velocity)}});
      },
      nullptr});

  reg.add(CommandDesc{
      "physics3d.raycast", "physics3d", "Closest 3D collider hit along the segment from -> to (sensors ignored).",
      object({{"from", vec3_schema("start point", "m")}, {"to", vec3_schema("end point", "m")}}, {"from", "to"}),
      json::parse(R"({"type":"object","properties":{"hit":{"type":"boolean"},"id":{"type":"integer"},)"
                  R"("point":{"type":"array"},"normal":{"type":"array"},"fraction":{"type":"number"}}})"),
      {}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.physics3d) return no_physics();
        const RayHit3 h = ctx.physics3d->raycast(to_vec3(p["from"]), to_vec3(p["to"]));
        if (!h.hit) return Result::success(json{{"hit", false}});
        return Result::success(json{{"hit", true},
                                    {"id", h.entity},
                                    {"point", from_vec3(h.point)},
                                    {"normal", from_vec3(h.normal)},
                                    {"fraction", float_json(h.fraction)}});
      },
      nullptr});
}

void register_things(Registry& reg) {
  add_extra(reg, "explain",
            "Explain in words how two 3D bodies touch (normal, gap, impulses, holding or sliding) or why they do not.",
            object({{"a", entity("first entity with a body")}, {"b", entity("second entity with a body")}}, {"a", "b"}),
            false);
  add_extra(reg, "joint_add",
            "Mount body a on body b (or on the world, without b): ball (shared point), hinge (door, wheel), weld, "
            "slider (lift, piston), distance (rod) or rope. Angle and way are those of a seen from b, zero as "
            "mounted. The joint follows the entities: a body recreated by an edit is joined again.",
            object({{"kind", choice("joint kind", {"ball", "hinge", "weld", "slider", "distance", "rope"})},
                    {"a", entity("entity with a body")},
                    {"b", entity("entity with a body; absent = the world")},
                    {"anchor", vec3_schema("world point on a; default: a's position", "m")},
                    {"anchor_b", vec3_schema("distance, rope: world point on b; default: b's position", "m")},
                    {"axis", vec3_schema("hinge, slider: world direction; default up", nullptr)},
                    {"length", num("distance, rope: absent = the current distance", 0.0, 1e6, "m")},
                    {"limits", json{{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2},
                                    {"description", "hinge: angle, slider: way [lower, upper]"}, {"x-units", "rad or m"}}},
                    {"motor_speed", num("hinge, slider motor", -1e4, 1e4, "rad/s or m/s")},
                    {"motor_force", num("the most the motor uses", 0.0, 1e12, "N*m or N")},
                    {"break_force", num("tears above this load; absent = never", 0.0, 1e12, "N")}},
                   {"kind", "a"}));
  add_extra(reg, "joint_remove", "Remove a joint made by physics3d.joint_add.",
            object({{"joint", handle("handle from physics3d.joint_add")}}, {"joint"}));
  add_extra(reg, "rope_add",
            "Add a rope from one point to another. It collides with bodies and pulls on what holds its ends.",
            object({{"from", vec3_schema("first end", "m")},
                    {"to", vec3_schema("last end", "m")},
                    {"segments", integer("pieces (default 20)", 2, 400)},
                    {"length", num("absent = the distance; longer hangs down", 0.0, 1e4, "m")},
                    {"radius", num("default 0.02", 0.001, 1.0, "m")},
                    {"density", num("default 1000", 1.0, 1e5, "kg/m^3")},
                    {"break_force", num("absent = never", 0.0, 1e12, "N")},
                    {"pin_first", boolean("hold the first end in place (default true unless attach_first)")},
                    {"pin_last", boolean("hold the last end in place (default false)")},
                    {"attach_first", entity("tie the first end to this entity's body; excludes pin_first")},
                    {"attach_last", entity("tie the last end to this entity's body; excludes pin_last")}},
                   {"from", "to"}));
  add_extra(reg, "rope_detach", "Let go of the ends of a rope (pinned or tied): they hang free.",
            object({{"rope", handle("handle from physics3d.rope_add")},
                    {"end", choice("which end (default both)", {"first", "last", "both"})}},
                   {"rope"}));
  add_extra(reg, "cloth_add",
            "Add a sheet of cloth: a flag, a curtain, a trampoline. It lies in its own XY plane around `at`, turned "
            "by `rot`; pinned parts are held in place, or by the body of `attach`.",
            object({{"at", vec3_schema("middle of the sheet", "m")},
                    {"rot", json{{"type", "array"}, {"items", {{"type", "number"}, {"minimum", -1}, {"maximum", 1}}},
                                 {"minItems", 4}, {"maxItems", 4}, {"description", "quaternion x, y, z, w"}}},
                    {"width", num("along X", 0.01, 1000.0, "m")},
                    {"height", num("along Y", 0.01, 1000.0, "m")},
                    {"nx", integer("points along X (default 17)", 2, 128)},
                    {"ny", integer("points along Y (default 17)", 2, 128)},
                    {"density", num("silk 0.05, cotton 0.2 (default), leather 1", 0.001, 1000.0, "kg/m^2")},
                    {"thickness", num("distance kept from surfaces (default 0.01)", 0.0001, 1.0, "m")},
                    {"tear_force", num("per meter of width; absent = never tears", 0.0, 1e9, "N/m")},
                    {"pin", choice("what is held (default top)", {"none", "corners", "top_corners", "top", "left", "border"})},
                    {"attach", entity("the pinned parts are held by this entity's body")}},
                   {"at", "width", "height"}));
  add_extra(reg, "soft_add", "Add a soft body (jelly, rubber): a box or a ball.",
            object({{"at", vec3_schema("center", "m")},
                    {"shape", choice("default box", {"box", "ball"})},
                    {"half", vec3_schema("box half extents (default 0.5)", "m", 100)},
                    {"radius", num("ball (default 0.5)", 0.01, 100.0, "m")},
                    {"cells", integer("along the longest side (default 5)", 1, 16)},
                    {"density", num("default 1000", 1.0, 1e5, "kg/m^3")},
                    {"stiffness", num("Young's modulus: jelly 1e4, default 5e4, rubber 1e6", 100.0, 1e8, "Pa")}},
                   {"at"}));
  add_extra(reg, "extras_clear", "Remove every rope, cloth and soft body.", object(json::object()));
  add_extra(reg, "wind_set",
            "Wind of the 3D world. Blows cloth, ropes and smoke; pushes bodies once there is air to simulate "
            "(physics3d.burner_add, ignite, burnable_set).",
            object({{"velocity", vec3_schema("10 m above the ground", "m/s", 200)},
                    {"gust", num("share of the wind speed (default 0)", 0.0, 2.0)}},
                   {"velocity"}));
  add_extra(reg, "extras",
            "What the 3D world runs beyond bodies: joints, ropes, cloth, soft bodies, vehicles, characters, "
            "breakables, burning things, water, wind, quality.",
            object(json::object()), false);
}

void register_machines(Registry& reg) {
  add_extra(reg, "vehicle_add",
            "Turn an entity with a dynamic RigidBody3D into a car, truck, tank or motorcycle. It looks along +Z, +X "
            "is its left side. Without a collider it gets the body of the preset and its origin is on the ground "
            "under the middle; with colliders of its own say how high the origin is above the ground (`ground`).",
            object({{"id", entity("entity with a dynamic RigidBody3D")},
                    {"preset", choice("default arcade", {"arcade", "drift", "rally", "truck", "realistic", "tank", "motorcycle"})},
                    {"ground", num("height of the entity's origin above the ground at rest (default 0)", 0.0, 100.0, "m")}},
                   {"id"}));
  add_extra(reg, "vehicle_drive",
            "Set the controls of a vehicle; unset ones stay as they are. Returns speed, gear, rpm and the wheels. "
            "Brake at standstill drives backwards.",
            object({{"id", entity("a vehicle")},
                    {"throttle", num("gas pedal", 0, 1)},
                    {"brake", num("brake pedal", 0, 1)},
                    {"steer", num("-1 left .. 1 right", -1, 1)},
                    {"handbrake", num("locks the rear wheels", 0, 1)},
                    {"nitro", num("arcade boost", 0, 1)},
                    {"pitch", num("in the air: 1 nose down", -1, 1)},
                    {"roll", num("in the air: 1 right side down", -1, 1)},
                    {"yaw", num("in the air: 1 nose right", -1, 1)}},
                   {"id"}));
  add_extra(reg, "character_add",
            "Turn an entity into a walking character: an upright capsule that climbs stairs, rides platforms and "
            "pushes things. The entity has a Transform3D (its origin is at the feet) and no body or collider.",
            object({{"id", entity("entity with a Transform3D")},
                    {"height", num("default 1.8", 0.1, 100.0, "m")},
                    {"radius", num("default 0.3", 0.02, 50.0, "m")},
                    {"mass", num("default 75", 0.1, 1e6, "kg")},
                    {"speed", num("default 4", 0.0, 100.0, "m/s")},
                    {"sprint_speed", num("default 6.5", 0.0, 100.0, "m/s")},
                    {"jump_height", num("default 1.1", 0.0, 100.0, "m")},
                    {"step_up", num("stairs it climbs (default 0.35)", 0.0, 10.0, "m")},
                    {"max_slope", num("steeper ground is a slide (default 0.87)", 0.0, 1.5, "rad")}},
                   {"id"}));
  add_extra(reg, "character_move",
            "Tell a character where to go; it keeps going until told otherwise, unset fields stay as they are. "
            "Returns what it does.",
            object({{"id", entity("a character")},
                    {"move", vec3_schema("world direction, length 0..1 of the full speed", nullptr, 1)},
                    {"jump", boolean("the button: it jumps when this goes from false to true")},
                    {"sprint", boolean("run")},
                    {"crouch", boolean("duck")}},
                   {"id"}));
}

void register_matter(Registry& reg) {
  add_extra(reg, "breakable_set",
            "Let an entity break when it is hit or overloaded (boxes, spheres, capsules, cylinders, hulls). A static "
            "one stands on the ground until it is undermined. The pieces are not entities: physics3d.extras counts "
            "them, contacts and rays name the entity they came from. Setting it again makes the thing whole.",
            object({{"id", entity("entity with a 3D body")},
                    {"material", choice("what it is made of (default concrete)",
                                        {"glass", "concrete", "reinforced", "stone", "brick", "wood", "ceramic", "metal", "ice"})},
                    {"brick", vec3_schema("a single box collider becomes a wall of bricks with about these half extents", "m", 100)}},
                   {"id"}));
  add_extra(reg, "explode", "Set off a charge: pushes, breaks, tears, blows. 4.6e6 J is 1 kg of TNT.",
            object({{"at", vec3_schema("center", "m")}, {"joules", num("energy", 1.0, 1e11, "J")}}, {"at", "joules"}));
  add_extra(reg, "water_set",
            "Fill a rectangle of the world with water (one per world; setting it again starts over). Bodies float in "
            "it by their density. The bottom is what static bodies lie below.",
            object({{"on", boolean("false = remove the water")},
                    {"center", vec3_schema("middle of the rectangle; y = zero of `level`", "m")},
                    {"size", json{{"type", "array"}, {"items", {{"type", "number"}, {"minimum", 1}, {"maximum", 10000}}},
                                  {"minItems", 2}, {"maxItems", 2}, {"description", "along x and z (default 32 x 32)"},
                                  {"x-units", "m"}}},
                    {"cell", num("grid (default 0.5); at most 512 x 512 cells", 0.05, 100.0, "m")},
                    {"level", num("height of the surface above center.y (default 0)", -1000.0, 1000.0, "m")},
                    {"bottom", num("height of the ground where no static body is, above center.y (default level - 2)", -1900.0, 1000.0, "m")},
                    {"edge", choice("wall: a pool (default); sea: goes on outside", {"wall", "sea"})}}));
  add_extra(reg, "water_sample", "Height, depth and current of the water at a place.",
            object({{"at", vec3_schema("y is ignored", "m")}}, {"at"}), false);
  add_extra(reg, "burnable_set", "Give an entity a material that has heat: it warms, melts, catches fire, burns out.",
            object({{"id", entity("entity with a 3D body")},
                    {"material", choice("default wood", {"stone", "steel", "glass", "wood", "ice", "copper", "iron"})},
                    {"temperature", num("at the start (default 293.15)", 1.0, 5000.0, "K")}},
                   {"id"}));
  add_extra(reg, "burner_add", "Add a burner, a gas leak or a heater. A gas burns once it is lit (physics3d.ignite).",
            object({{"at", vec3_schema("place", "m")},
                    {"radius", num("default 0.3", 0.01, 50.0, "m")},
                    {"gas", text("substance, e.g. CH4, H2, CO2; empty = none", 32)},
                    {"moles", num("of the gas", 0.0, 1e4, "mol/s")},
                    {"heat", num("added to the air", 0.0, 1e9, "W")}},
                   {"at"}));
  add_extra(reg, "ignite", "Hold a pilot flame to a place: what can burn there catches fire.",
            object({{"at", vec3_schema("place", "m")},
                    {"radius", num("default 0.3", 0.01, 50.0, "m")},
                    {"seconds", num("how long (default 1)", 0.0, 60.0, "s")}},
                   {"at"}));
  add_extra(reg, "air_sample", "Temperature, wind, pressure, oxygen and smoke of the air at a place.",
            object({{"at", vec3_schema("place", "m")}}, {"at"}), false);
  add_extra(reg, "extension_remove", "Take back what a physics3d.*_add or *_set command made.",
            object({{"kind", choice("what to take back", {"vehicle", "character", "breakable", "burnable", "burner", "rope", "cloth", "soft"})},
                    {"id", handle("vehicle, character, breakable, burnable: the entity; else the handle")}},
                   {"kind", "id"}));
}

void register_tuning(Registry& reg) {
  add_extra(reg, "quality_set",
            "Quality of debris, water, cloth and fire against speed; bodies, vehicles and characters are never "
            "touched. Adaptive: falls and rises by measured time, so two devices may differ. Fixed (default): the "
            "same result everywhere.",
            object({{"adaptive", boolean("follow the measured time")},
                    {"rung", integer("fixed quality: 0 everything (default) .. 9 a very weak phone", 0, 9)},
                    {"budget_ms", num("adaptive: time one step may take (default 8)", 1.0, 100.0, "ms")}}));
  add_extra(reg, "properties",
            "Settings and measurements of the 3D world and its parts by path: value, units, range, description. "
            "A part shows up once it is in use.",
            object({{"prefix", text("only paths that start with this, e.g. world/ or water/", 128)}}), false);
  reg.add(CommandDesc{
      "physics3d.property_set", "physics3d",
      "Change a setting of the 3D world listed by physics3d.properties. Kept until the world is closed, not saved.",
      object({{"path", text("path from physics3d.properties", 128)},
              {"value", json{{"type", "number"}, {"description", "within the range of the property; booleans: 0 or 1"}}}},
             {"path", "value"}),
      json::parse(R"({"type":"object","properties":{"path":{"type":"string"},"value":{"type":"number"},"previous":{"type":"number"}}})"),
      {"physics.write"}, true,
      [](Context& ctx, const json& p) {
        if (!ctx.physics3d) return no_physics();
        IPhysics3D::ExtraResult r = ctx.physics3d->extra("property_set", p);
        if (!r.ok) return Result::failure(r.code, r.text);
        ctx.undo_data = json{{"path", p["path"]}, {"value", r.value["previous"]}};
        return Result::success(std::move(r.value));
      },
      [](Context& ctx, const json& u) {
        if (!ctx.physics3d) return no_physics();
        const IPhysics3D::ExtraResult r = ctx.physics3d->extra("property_set", u);
        return r.ok ? Result::success() : Result::failure(r.code, r.text);
      }});
}

}  // namespace

void register_physics3d_commands(Registry& reg) {
  register_common(reg);
  register_things(reg);
  register_machines(reg);
  register_matter(reg);
  register_tuning(reg);
}

}  // namespace d3
