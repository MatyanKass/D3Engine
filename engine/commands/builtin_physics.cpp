// physics.* commands. They talk to Context::physics (IPhysics2D), so they work
// in any session that runs a world (kinex run/shot, playtest) and fail with
// NoPhysics in edit-only sessions.
#include <string>

#include "commands/builtin.h"
#include "commands/registry.h"
#include "physics2d/backends.h"
#include "physics2d/physics2d.h"
#include "scene/project.h"
#include "scene/components.h"

namespace d3 {

using nlohmann::json;

namespace {

json vec2_schema(const char* doc, const char* units) {
  return json{{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 2}, {"maxItems", 2},
              {"description", doc}, {"x-units", units}};
}

vec2 to_vec2(const json& a) { return {a[0].get<float>(), a[1].get<float>()}; }
json from_vec2(vec2 v) { return json::array({float_json(v.x), float_json(v.y)}); }

Result no_physics() {
  return Result::failure("NoPhysics", "no running world in this session (start one with kinex run / shot / playtest)");
}

bool finite2(vec2 v) { return v.x == v.x && v.y == v.y && v.x - v.x == 0.0f && v.y - v.y == 0.0f; }

}  // namespace

void register_physics_commands(Registry& reg) {
  reg.add(CommandDesc{
      "physics.info", "physics",
      "Which 2D physics backend runs this world, its extensions (capabilities beyond the common interface) "
      "and every backend available in this build. Works without a running world.",
      json{{"type", "object"}, {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"running":{"type":"boolean"},"backend":{"type":"string"},)"
                  R"("project_backend":{"type":"string"},"default":{"type":"string"},)"
                  R"("bodies":{"type":"integer"},"extensions":{"type":"array"},"available":{"type":"array"}}})"),
      {}, false,
      [](Context& ctx, const json&) {
        json available = json::array();
        for (const PhysicsBackendInfo& b : physics_backends())
          available.push_back(json{{"name", b.name}, {"description", b.description}});
        json out{{"running", ctx.physics != nullptr},
                 {"default", default_physics_backend()},
                 {"project_backend", ctx.project && !ctx.project->physics_backend.empty()
                                         ? ctx.project->physics_backend
                                         : default_physics_backend()},
                 {"available", std::move(available)}};
        if (ctx.physics) {
          json ext = json::array();
          for (const PhysicsExtension& e : ctx.physics->extensions())
            ext.push_back(json{{"name", e.name}, {"version", e.version}, {"doc", e.doc}, {"properties", e.properties}});
          out["backend"] = ctx.physics->backend_name();
          out["bodies"] = ctx.physics->body_count();
          out["extensions"] = std::move(ext);
        }
        return Result::success(std::move(out));
      },
      nullptr});

  reg.add(CommandDesc{
      "physics.set_gravity", "physics", "Set world gravity (m/s^2). Default (0, -9.8).",
      json{{"type", "object"},
           {"properties", {{"gravity", vec2_schema("gravity vector", "m/s^2")}}},
           {"required", {"gravity"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"gravity":{"type":"array"},"previous":{"type":"array"}}})"),
      {"physics.write"}, true,
      [](Context& ctx, const json& p) {
        if (!ctx.physics) return no_physics();
        const vec2 g = to_vec2(p["gravity"]);
        if (!finite2(g) || g.x < -1000 || g.x > 1000 || g.y < -1000 || g.y > 1000)
          return Result::failure("InvalidParams", "params.gravity: components must be finite and within +-1000");
        const vec2 old = ctx.physics->gravity();
        ctx.physics->set_gravity(g);
        ctx.undo_data = json{{"previous", from_vec2(old)}};
        return Result::success(json{{"gravity", from_vec2(g)}, {"previous", from_vec2(old)}});
      },
      [](Context& ctx, const json& u) {
        if (!ctx.physics) return no_physics();
        ctx.physics->set_gravity(to_vec2(u["previous"]));
        return Result::success();
      }});

  reg.add(CommandDesc{
      "physics.get_gravity", "physics", "Current world gravity (m/s^2).",
      json{{"type", "object"}, {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"gravity":{"type":"array"}}})"), {}, false,
      [](Context& ctx, const json&) {
        if (!ctx.physics) return no_physics();
        return Result::success(json{{"gravity", from_vec2(ctx.physics->gravity())}});
      },
      nullptr});

  reg.add(CommandDesc{
      "physics.apply_impulse", "physics",
      "Apply a linear impulse (N*s) to a dynamic body, at a world point or its center of mass. Not undoable "
      "(changes the running simulation).",
      json{{"type", "object"},
           {"properties",
            {{"id", json{{"type", "integer"}, {"minimum", 1}, {"description", "entity with a dynamic RigidBody2D"}}},
             {"impulse", vec2_schema("impulse", "N*s")},
             {"point", vec2_schema("world point; absent = center of mass", "m")}}},
           {"required", {"id", "impulse"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"velocity":{"type":"array"}}})"), {"physics.write"}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.physics) return no_physics();
        const EntityId id = p["id"].get<EntityId>();
        const vec2 imp = to_vec2(p["impulse"]);
        if (!finite2(imp)) return Result::failure("InvalidParams", "params.impulse: must be finite");
        vec2 pt{};
        const vec2* ppt = nullptr;
        if (p.contains("point")) {
          pt = to_vec2(p["point"]);
          if (!finite2(pt)) return Result::failure("InvalidParams", "params.point: must be finite");
          ppt = &pt;
        }
        if (!ctx.physics->apply_impulse(id, imp, ppt))
          return Result::failure("NotFound", "entity " + std::to_string(id) + " has no dynamic body");
        ctx.touch(id);
        vec2 pos{}, vel{};
        float rot = 0;
        ctx.physics->body_state(id, pos, rot, vel);
        return Result::success(json{{"velocity", from_vec2(vel)}});
      },
      nullptr});

  reg.add(CommandDesc{
      "physics.raycast", "physics", "Closest collider hit along the segment from -> to (sensors ignored).",
      json{{"type", "object"},
           {"properties", {{"from", vec2_schema("start point", "m")}, {"to", vec2_schema("end point", "m")}}},
           {"required", {"from", "to"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"hit":{"type":"boolean"},"id":{"type":"integer"},)"
                  R"("point":{"type":"array"},"normal":{"type":"array"},"fraction":{"type":"number"}}})"),
      {}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.physics) return no_physics();
        const vec2 a = to_vec2(p["from"]), b = to_vec2(p["to"]);
        if (!finite2(a) || !finite2(b)) return Result::failure("InvalidParams", "params: points must be finite");
        const RayHit2 h = ctx.physics->raycast(a, b);
        if (!h.hit) return Result::success(json{{"hit", false}});
        return Result::success(json{{"hit", true},
                                    {"id", h.entity},
                                    {"point", from_vec2(h.point)},
                                    {"normal", from_vec2(h.normal)},
                                    {"fraction", float_json(h.fraction)}});
      },
      nullptr});
  register_physics_extra_commands(reg);
}

}  // namespace d3
