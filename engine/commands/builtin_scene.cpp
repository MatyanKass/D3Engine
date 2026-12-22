// scene.* commands: create/delete/set/get/query/describe entities.
#include <algorithm>
#include <cctype>
#include <optional>
#include <string>

#include "commands/builtin.h"
#include "commands/registry.h"
#include "scene/components.h"
#include "scene/describe.h"
#include "scene/scene.h"
#include "scene/serialize_json.h"

namespace d3 {

using nlohmann::json;

namespace {

json id_schema(const char* doc) { return json{{"type", "integer"}, {"minimum", 1}, {"description", doc}}; }

json vec2_schema(const char* doc) {
  return json{{"type", "array"},  {"items", {{"type", "number"}}}, {"minItems", 2},
              {"maxItems", 2},    {"description", doc},            {"x-units", "m"}};
}

json region_schema() {
  return json{{"type", "object"},
              {"description", "world-space axis-aligned box"},
              {"properties", {{"min", vec2_schema("lower-left corner")}, {"max", vec2_schema("upper-right corner")}}},
              {"required", {"min", "max"}},
              {"additionalProperties", false}};
}

json tags_schema() {
  return json{{"type", "array"},
              {"items", {{"type", "string"}, {"minLength", 1}, {"maxLength", 128}}},
              {"maxItems", 64},
              {"description", "free-form tags"}};
}

json name_schema() {
  return json{{"type", "string"}, {"minLength", 1}, {"maxLength", 256}, {"description", "display name"}};
}

Region2 region_from(const json& r) {
  Region2 g;
  g.min = {r["min"][0].get<float>(), r["min"][1].get<float>()};
  g.max = {r["max"][0].get<float>(), r["max"][1].get<float>()};
  if (g.min.x > g.max.x) std::swap(g.min.x, g.max.x);
  if (g.min.y > g.max.y) std::swap(g.min.y, g.max.y);
  return g;
}

json entity_view(const Scene& s, const Entity& e) {
  json j = entity_to_json(e);
  j["children"] = e.children;
  const Transform2D w = s.world_transform(e.id);
  j["world"] = json{{"pos", json::array({float_json(w.pos.x), float_json(w.pos.y)})}, {"rot", float_json(w.rot)}};
  if (e.transform3) {
    const Transform3D w3 = s.world_transform3(e.id);
    j["world3d"] = json{{"pos", json::array({float_json(w3.pos.x), float_json(w3.pos.y), float_json(w3.pos.z)})},
                        {"rot", json::array({float_json(w3.rot.x), float_json(w3.rot.y), float_json(w3.rot.z), float_json(w3.rot.w)})}};
  }
  return j;
}

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

Result no_scene() { return Result::failure("NoScene", "no scene is open"); }

}  // namespace

void register_scene_commands(Registry& reg) {
  reg.add(CommandDesc{
      "scene.create_entity", "scene",
      "Create an entity (optionally under a parent, with components). Positions are meters, angles radians.",
      json{{"type", "object"},
           {"properties",
            {{"name", name_schema()},
             {"parent", json{{"type", "integer"}, {"minimum", 0}, {"description", "parent id; 0 or absent = root"}}},
             {"tags", tags_schema()},
             {"id", json{{"type", "integer"}, {"minimum", 1},
                         {"description", "ask for this id (must be free); normally omitted"}}},
             {"components", components_schema()}}},
           {"required", {"name"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"id":{"type":"integer"},"entity":{"type":"object"}}})"),
      {"scene.write"}, true,
      [](Context& ctx, const json& p) {
        if (!ctx.scene) return no_scene();
        Scene& s = *ctx.scene;
        Entity e;
        e.name = p["name"].get<std::string>();
        e.parent = p.value("parent", kNoEntity);
        if (p.contains("tags")) e.tags = p["tags"].get<std::vector<std::string>>();
        std::string err;
        if (p.contains("components") && !apply_components_json(e, p["components"], err))
          return Result::failure("InvalidParams", err);
        if (e.parent != kNoEntity && !s.find(e.parent))
          return Result::failure("ParentNotFound", "parent " + std::to_string(e.parent) + " not found");
        e.id = (ctx.redo_data && ctx.redo_data->contains("id")) ? (*ctx.redo_data)["id"].get<EntityId>()
               : p.contains("id") ? p["id"].get<EntityId>() : s.next_id();
        if (s.find(e.id)) return Result::failure("AlreadyExists", "entity id " + std::to_string(e.id) + " is taken");
        const EntityId id = e.id;
        if (!s.insert(std::move(e), &err)) return Result::failure("CreateFailed", err);
        ctx.undo_data = json{{"id", id}};
        ctx.touch(id);
        return Result::success(json{{"id", id}, {"entity", entity_view(s, *s.find(id))}});
      },
      [](Context& ctx, const json& u) {
        if (!ctx.scene) return no_scene();
        const EntityId id = u["id"].get<EntityId>();
        // The command created one entity. Children it has now were added by later commands
        // (undone before this one in a plain undo) or outside the journal; deleting them
        // here could not be redone, so refuse instead of losing them.
        if (const Entity* e = ctx.scene->find(id); e && !e->children.empty())
          return Result::failure("Conflict", "entity " + std::to_string(id) + " '" + e->name + "' has " +
                                                 std::to_string(e->children.size()) +
                                                 " child entities now; undo or delete them first");
        ctx.touch(id);
        ctx.scene->destroy(id);
        return Result::success();
      }});

  reg.add(CommandDesc{
      "scene.delete_entity", "scene", "Delete an entity and all its children.",
      json{{"type", "object"},
           {"properties", {{"id", id_schema("entity to delete")}}},
           {"required", {"id"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"deleted":{"type":"array","items":{"type":"integer"}}}})"),
      {"scene.write"}, true,
      [](Context& ctx, const json& p) {
        if (!ctx.scene) return no_scene();
        Scene& s = *ctx.scene;
        const EntityId id = p["id"].get<EntityId>();
        if (!s.find(id)) return Result::failure("NotFound", "entity " + std::to_string(id) + " not found");
        json snaps = json::array();
        for (EntityId sub : s.subtree(id)) snaps.push_back(entity_to_json(*s.find(sub)));
        const auto removed = s.destroy(id);
        for (EntityId r : removed) ctx.touch(r);
        ctx.undo_data = json{{"entities", std::move(snaps)}};
        return Result::success(json{{"deleted", removed}});
      },
      [](Context& ctx, const json& u) {
        if (!ctx.scene) return no_scene();
        for (const auto& snap : u["entities"]) {  // parents first
          Entity e;
          std::string err;
          if (!entity_from_json(snap, e, err) || !ctx.scene->insert(e, &err))
            return Result::failure("UndoFailed", err);
          ctx.touch(e.id);
        }
        return Result::success();
      }});

  reg.add(CommandDesc{
      "scene.set", "scene",
      "Change an entity: name, parent, tags, components. Component fields merge; a component set to null is "
      "removed.",
      json{{"type", "object"},
           {"properties",
            {{"id", id_schema("entity to change")},
             {"name", name_schema()},
             {"parent", json{{"type", "integer"}, {"minimum", 0}, {"description", "new parent id; 0 = root"}}},
             {"tags", tags_schema()},
             {"components", components_schema()}}},
           {"required", {"id"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"entity":{"type":"object"}}})"), {"scene.write"}, true,
      [](Context& ctx, const json& p) {
        if (!ctx.scene) return no_scene();
        Scene& s = *ctx.scene;
        const EntityId id = p["id"].get<EntityId>();
        const Entity* cur = s.find(id);
        if (!cur) return Result::failure("NotFound", "entity " + std::to_string(id) + " not found");
        Entity next = *cur;
        std::string err, code;
        if (p.contains("name")) next.name = p["name"].get<std::string>();
        if (p.contains("tags")) next.tags = p["tags"].get<std::vector<std::string>>();
        if (p.contains("components") && !apply_components_json(next, p["components"], err))
          return Result::failure("InvalidParams", err);
        if (p.contains("parent")) {
          next.parent = p["parent"].get<EntityId>();
          if (next.parent == id) return Result::failure("ParentCycle", "an entity cannot be its own parent");
          if (!s.check_parent(id, next.parent, &err, &code)) return Result::failure(code, err);
        }
        // Undo restores only what this call changed (per named field), not a whole
        // entity snapshot: other state may have moved on since (physics write_back
        // moves bodies without the journal) and must stay as it is at undo time.
        json undo{{"id", id}};
        if (p.contains("name")) undo["name"] = cur->name;
        if (p.contains("tags")) undo["tags"] = cur->tags;
        if (p.contains("parent")) undo["parent"] = cur->parent;
        if (p.contains("components")) {
          const json before = components_to_json(*cur);
          json comps = json::object();
          for (auto it = p["components"].begin(); it != p["components"].end(); ++it) {
            const auto old = before.find(it.key());
            if (old == before.end()) {
              if (!it->is_null()) comps[it.key()] = nullptr;  // added by this call
            } else if (it->is_null()) {
              comps[it.key()] = *old;  // removed by this call: bring all of it back
            } else {
              json fields = json::object();
              for (auto f = it->begin(); f != it->end(); ++f)
                if (old->contains(f.key())) fields[f.key()] = (*old)[f.key()];
              comps[it.key()] = std::move(fields);
            }
          }
          undo["components"] = std::move(comps);
        }
        ctx.undo_data = std::move(undo);
        if (!s.replace(next, &err)) return Result::failure("SetFailed", err);
        ctx.touch(id);
        return Result::success(json{{"entity", entity_view(s, *s.find(id))}});
      },
      [](Context& ctx, const json& u) {
        if (!ctx.scene) return no_scene();
        Scene& s = *ctx.scene;
        const EntityId id = u["id"].get<EntityId>();
        const Entity* cur = s.find(id);
        if (!cur) return Result::failure("UndoFailed", "entity " + std::to_string(id) + " no longer exists");
        Entity prev = *cur;
        std::string err, code;
        if (u.contains("name")) prev.name = u["name"].get<std::string>();
        if (u.contains("tags")) prev.tags = u["tags"].get<std::vector<std::string>>();
        if (u.contains("components") && !apply_components_json(prev, u["components"], err))
          return Result::failure("UndoFailed", err);
        if (u.contains("parent")) {
          prev.parent = u["parent"].get<EntityId>();
          if (!s.check_parent(id, prev.parent, &err, &code)) return Result::failure("UndoFailed", err);
        }
        if (!s.replace(prev, &err)) return Result::failure("UndoFailed", err);
        ctx.touch(id);
        return Result::success();
      }});

  reg.add(CommandDesc{
      "scene.get", "scene", "Get one entity: components, children, world position.",
      json{{"type", "object"},
           {"properties", {{"id", id_schema("entity id")}}},
           {"required", {"id"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"entity":{"type":"object"}}})"), {}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.scene) return no_scene();
        const EntityId id = p["id"].get<EntityId>();
        const Entity* e = ctx.scene->find(id);
        if (!e) return Result::failure("NotFound", "entity " + std::to_string(id) + " not found");
        return Result::success(json{{"entity", entity_view(*ctx.scene, *e)}});
      },
      nullptr});

  reg.add(CommandDesc{
      "scene.query", "scene",
      "Find entities by name (case-insensitive substring), tag, component, parent or world region.",
      json{{"type", "object"},
           {"properties",
            {{"name", json{{"type", "string"}, {"maxLength", 256}}},
             {"tag", json{{"type", "string"}, {"maxLength", 128}}},
             {"component", json{{"enum", component_names()}}},
             {"parent", json{{"type", "integer"}, {"minimum", 0}, {"description", "direct children of; 0 = roots"}}},
             {"region", region_schema()},
             {"limit", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 10000}, {"description", "default 1000"}}}}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"count":{"type":"integer"},"entities":{"type":"array"}}})"), {},
      false,
      [](Context& ctx, const json& p) {
        if (!ctx.scene) return no_scene();
        const Scene& s = *ctx.scene;
        const std::string name = lower(p.value("name", std::string()));
        const std::string tag = p.value("tag", std::string());
        const std::string comp = p.value("component", std::string());
        const std::optional<EntityId> parent =
            p.contains("parent") ? std::optional<EntityId>(p["parent"].get<EntityId>()) : std::nullopt;
        const std::optional<Region2> region =
            p.contains("region") ? std::optional<Region2>(region_from(p["region"])) : std::nullopt;
        const std::size_t limit = p.value("limit", std::size_t{1000});
        json list = json::array();
        std::size_t count = 0;
        for (const auto& [id, e] : s.entities()) {
          if (!name.empty() && lower(e.name).find(name) == std::string::npos) continue;
          if (!tag.empty() && !e.has_tag(tag)) continue;
          if (!comp.empty() && !has_component(e, comp)) continue;
          if (parent && e.parent != *parent) continue;
          if (region) {
            const Aabb2 b = entity_bounds(s, id);
            if (b.max.x < region->min.x || b.min.x > region->max.x || b.max.y < region->min.y ||
                b.min.y > region->max.y)
              continue;
          }
          ++count;
          if (list.size() < limit) {
            const Transform2D w = s.world_transform(id);
            list.push_back(json{{"id", id},
                                {"name", e.name},
                                {"parent", e.parent},
                                {"pos", json::array({float_json(w.pos.x), float_json(w.pos.y)})}});
          }
        }
        return Result::success(json{{"count", count}, {"entities", std::move(list)}});
      },
      nullptr});

  reg.add(CommandDesc{
      "scene.describe", "scene",
      "Describe the world in text: what is where (meters), sizes, colliders, bodies, who touches whom. "
      "Optionally one entity or a region.",
      json{{"type", "object"},
           {"properties", {{"id", id_schema("describe only this entity")}, {"region", region_schema()}}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"text":{"type":"string"}}})"), {}, false,
      [](Context& ctx, const json& p) {
        if (!ctx.scene) return no_scene();
        std::optional<EntityId> only;
        if (p.contains("id")) {
          only = p["id"].get<EntityId>();
          if (!ctx.scene->find(*only)) return Result::failure("NotFound", "entity " + std::to_string(*only) + " not found");
        }
        std::optional<Region2> region;
        if (p.contains("region")) region = region_from(p["region"]);
        return Result::success(json{{"text", describe_scene(*ctx.scene, only, region)}});
      },
      nullptr});
}

}  // namespace d3
