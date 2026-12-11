// physics.* commands that only some backends have (D3 Physics: explain, joints, ropes,
// soft bodies, wind). They are always registered, so the manifest, MCP tools and the Luau
// API are the same in every build; a backend without the verb answers "Unsupported".
// The work is done by IPhysics2D::extra(verb, params).
#include <string>

#include "commands/builtin.h"
#include "commands/registry.h"
#include "physics2d/physics2d.h"

namespace d3 {

using nlohmann::json;

namespace {

json vec2_schema(const char* doc, const char* units) {
  return json{{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2},
              {"description", doc}, {"x-units", units}};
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

json object(json props, std::vector<std::string> required = {}) {
  json s{{"type", "object"}, {"properties", std::move(props)}, {"additionalProperties", false}};
  if (!required.empty()) s["required"] = required;
  return s;
}

const json& any_result() {
  static const json r = json::parse(R"({"type":"object"})");
  return r;
}

void add_extra(Registry& reg, const char* name, const char* verb, const char* doc, json params, bool writes) {
  const std::string v = verb;
  reg.add(CommandDesc{
      name, "physics",
      std::string(doc) + " D3 Physics backend only (other backends answer Unsupported). Not undoable (changes the "
                         "running simulation).",
      std::move(params), any_result(), writes ? std::vector<std::string>{"physics.write"} : std::vector<std::string>{},
      false,
      [v](Context& ctx, const json& p) {
        if (!ctx.physics)
          return Result::failure("NoPhysics",
                                 "no running world in this session (start one with kinex run / shot / playtest)");
        IPhysics2D::ExtraResult r = ctx.physics->extra(v, p);
        if (!r.ok) return Result::failure(r.code.empty() ? "Failed" : r.code, r.text);
        for (const char* k : {"a", "b"})
          if (p.contains(k)) ctx.touch(p[k].get<EntityId>());
        return Result::success(std::move(r.value));
      },
      nullptr});
}

}  // namespace

void register_physics_extra_commands(Registry& reg) {
  add_extra(reg, "physics.explain", "explain",
            "Explain in words how two bodies touch (normal, gap, impulses, holding or sliding) or why they do not "
            "collide (filter, too far, both static).",
            object({{"a", entity("first entity with a body")}, {"b", entity("second entity with a body")}}, {"a", "b"}),
            false);
  add_extra(reg, "physics.joint_add", "joint_add",
            "Join two bodies: revolute (hinge; optional motor and angle limits), weld, distance (keeps the length) "
            "or rope (at most the length). The joint follows the entities: when a body is recreated by an edit it "
            "is joined again at the same local anchors.",
            object({{"kind", json{{"type", "string"}, {"enum", {"revolute", "weld", "distance", "rope"}},
                                  {"description", "joint kind"}}},
                    {"a", entity("first entity with a body")},
                    {"b", entity("second entity with a body")},
                    {"anchor", vec2_schema("world anchor on a (revolute/weld: the pivot); default: a's position", "m")},
                    {"anchor_b", vec2_schema("world anchor on b (distance/rope); default: b's position", "m")},
                    {"length", num("distance/rope length; absent = the current distance", 0.0, 1e6, "m")},
                    {"motor_speed", num("revolute motor speed", -1e4, 1e4, "rad/s")},
                    {"max_torque", num("revolute motor torque limit", 0.0, 1e9, "N*m")},
                    {"limits", json{{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2},
                                    {"maxItems", 2}, {"description", "revolute angle limits [lower, upper]"},
                                    {"x-units", "rad"}}}},
                   {"kind", "a", "b"}),
            true);
  add_extra(reg, "physics.joint_remove", "joint_remove", "Remove a joint made by physics.joint_add.",
            object({{"joint", integer("joint handle from physics.joint_add", 1, 1LL << 31)}}, {"joint"}), true);
  add_extra(reg, "physics.rope_add", "rope_add",
            "Add a rope of particles (XPBD) from one point to another. It hangs from pinned ends, collides with "
            "bodies and pushes them with its weight; wind blows it.",
            object({{"from", vec2_schema("first end", "m")},
                    {"to", vec2_schema("last end", "m")},
                    {"segments", integer("number of links", 2, 400)},
                    {"mass", num("total mass", 0.001, 1e5, "kg")},
                    {"compliance", num("0 = inextensible; larger = stretchier (1/stiffness)", 0.0, 1.0, "m/N")},
                    {"pin_first", boolean("hold the first end in place (default true unless attach_first)")},
                    {"pin_last", boolean("hold the last end in place (default false)")},
                    {"attach_first", entity("glue the first end to this entity's body (it follows the body and pulls on "
                                            "it); excludes pin_first")},
                    {"attach_last", entity("glue the last end to this entity's body; excludes pin_last")}},
                   {"from", "to"}),
            true);
  add_extra(reg, "physics.rope_detach", "rope_detach",
            "Unglue the ends of a rope from the bodies they were attached to (physics.rope_add attach_first / "
            "attach_last): they hang free. Pinned ends stay pinned.",
            object({{"rope", integer("rope handle from physics.rope_add", 1, 1LL << 31)},
                    {"end", json{{"type", "string"}, {"enum", {"first", "last", "both"}},
                                 {"description", "which end (default both)"}}}},
                   {"rope"}),
            true);
  add_extra(reg, "physics.soft_add", "soft_add",
            "Add a soft body of particles: a ball that keeps its area (pressure) or a jelly sheet. It collides with "
            "bodies; wind blows it.",
            object({{"shape", json{{"type", "string"}, {"enum", {"ball", "sheet"}}, {"description", "default ball"}}},
                    {"at", vec2_schema("ball: center; sheet: top-left corner", "m")},
                    {"radius", num("ball radius", 0.01, 100.0, "m")},
                    {"points", integer("ball: particles on the ring", 6, 256)},
                    {"pressure", num("ball: rest area multiplier (1 = as made)", 0.1, 10.0)},
                    {"width", num("sheet width", 0.01, 100.0, "m")},
                    {"height", num("sheet height", 0.01, 100.0, "m")},
                    {"nx", integer("sheet: particles across", 2, 64)},
                    {"ny", integer("sheet: particles down", 2, 64)},
                    {"mass", num("total mass", 0.001, 1e5, "kg")},
                    {"compliance", num("0 = stiff; larger = softer", 0.0, 1.0, "m/N")}},
                   {"at"}),
            true);
  add_extra(reg, "physics.extras_clear", "extras_clear", "Remove every rope and soft body.", object(json::object()),
            true);
  add_extra(reg, "physics.wind_set", "wind_set",
            "Set the wind: a steady flow plus gusts along it. Air drag F = 1/2 rho Cd A |v| v acts on dynamic "
            "bodies, ropes and soft bodies. Zero velocity and gust = no wind. Unset fields keep their value.",
            object({{"velocity", vec2_schema("steady air velocity", "m/s")},
                    {"gust", num("gust amplitude along the flow", 0.0, 1000.0, "m/s")},
                    {"gust_length", num("gust size", 0.01, 1e5, "m")},
                    {"gust_period", num("gust period", 0.01, 1e5, "s")},
                    {"air_density", num("air density", 0.0, 100.0, "kg/m^3")},
                    {"drag", num("drag coefficient Cd (1 blunt body, 0.47 sphere)", 0.0, 10.0)}}),
            true);
  add_extra(reg, "physics.extras", "extras",
            "What the backend runs beyond bodies: joints, ropes, soft bodies, particles and the wind.",
            object(json::object()), false);
}

}  // namespace d3
