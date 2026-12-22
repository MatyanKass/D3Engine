// layer.* and light2p.* commands: 2D+ layers of the scene and the 2D+ light
// CPU reference (spec 4.15, docs/2dplus-layers.md).
#include <algorithm>
#include <filesystem>
#include <string>
#include <thread>

#include "commands/builtin.h"
#include "commands/registry.h"
#include "core/paths.h"
#include "light2p/light2p.h"
#include "light2p/scene_bridge.h"
#include "scene/components.h"
#include "scene/layers.h"
#include "scene/scene.h"

namespace d3 {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

Result need_scene(Context& ctx) {
  if (!ctx.scene) return Result::failure("NoProject", "this session has no scene");
  return Result::success();
}

json index_schema(const char* doc) {
  return json{{"type", "integer"}, {"minimum", -100000}, {"maximum", 100000}, {"description", doc}};
}

json vec_json(vec3 v) { return json::array({float_json(v.x), float_json(v.y), float_json(v.z)}); }

json rgb_json(light2p::Rgb c) { return json::array({float_json(c.r), float_json(c.g), float_json(c.b)}); }

// Stores / restores one layer definition for undo: {"index", "had", "def"}.
json snapshot(const Scene& s, int index) {
  const auto it = s.layers.defs.find(index);
  json j{{"index", index}, {"had", it != s.layers.defs.end()}};
  if (it != s.layers.defs.end()) j["def"] = layer_to_json(index, it->second);
  return j;
}

void restore(Scene& s, const json& snap) {
  const int index = snap["index"].get<int>();
  if (!snap["had"].get<bool>()) {
    s.layers.defs.erase(index);
    return;
  }
  LayerDef d;
  layer_apply_json(d, snap["def"]);
  s.layers.defs[index] = d;
}

bool view_from_params(const json& p, StackView& view, std::string& error) {
  view.width = p.value("width", 640);
  view.height = p.value("height", 360);
  if (static_cast<long long>(view.width) * view.height > 2'100'000) {
    error = "width * height must be at most 2.1 megapixels (the CPU reference is slow)";
    return false;
  }
  if (p.contains("camera")) view.camera = p["camera"].get<EntityId>();
  if (p.contains("region")) {
    const json& r = p["region"];
    view.use_region = true;
    view.region_min = {r[0].get<float>(), r[1].get<float>()};
    view.region_max = {r[2].get<float>(), r[3].get<float>()};
  }
  return true;
}

const json& view_properties() {
  static const json s = json::parse(R"({
    "width": {"type": "integer", "minimum": 16, "maximum": 4096, "description": "pixels; default 640"},
    "height": {"type": "integer", "minimum": 16, "maximum": 4096, "description": "pixels; default 360"},
    "camera": {"type": "integer", "minimum": 1, "description": "entity with Camera2D; default: the first camera"},
    "region": {"type": "array", "items": {"type": "number", "minimum": -1000000000, "maximum": 1000000000},
               "minItems": 4, "maxItems": 4, "x-units": "m",
               "description": "world rectangle [min_x, min_y, max_x, max_y] to frame instead of the camera"}
  })");
  return s;
}

}  // namespace

void register_layer_commands(Registry& reg) {
  {
    json props = layer_fields_schema();
    props["index"] = index_schema("layer index = Transform2D.layer of its entities");
    reg.add(CommandDesc{
        "layer.set", "layer",
        "Create or change a 2D+ layer: its depth z, thickness and the light/shadows sublayers. Only the given "
        "fields change. shadows: cast_receive (default) | cast | receive | none (light passes through). "
        "See guide topic 'layers'.",
        json{{"type", "object"}, {"properties", props}, {"required", {"index"}}, {"additionalProperties", false}},
        json::parse(R"({"type":"object","properties":{"layer":{"type":"object"},"created":{"type":"boolean"}}})"),
        {"scene.write"}, true,
        [](Context& ctx, const json& p) {
          if (Result r = need_scene(ctx); !r.ok) return r;
          const int index = p["index"].get<int>();
          if (p.contains("proxy") && !p["proxy"].is_null() && p["proxy"].get<int>() == index)
            return Result::failure("InvalidParams", "params.proxy: a layer cannot be its own proxy");
          ctx.undo_data = snapshot(*ctx.scene, index);
          const bool created = !ctx.scene->layers.defs.count(index);
          LayerDef d = ctx.scene->layers.get(index);
          layer_apply_json(d, p);
          ctx.scene->layers.defs[index] = d;
          return Result::success(json{{"layer", layer_to_json(index, d)}, {"created", created}});
        },
        [](Context& ctx, const json& u) {
          if (Result r = need_scene(ctx); !r.ok) return r;
          restore(*ctx.scene, u);
          return Result::success();
        }});
  }

  reg.add(CommandDesc{
      "layer.delete", "layer",
      "Remove a layer's definition; its entities stay and fall back to the default layer settings.",
      json{{"type", "object"},
           {"properties", {{"index", index_schema("layer index")}}},
           {"required", {"index"}},
           {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"deleted":{"type":"boolean"}}})"), {"scene.write"}, true,
      [](Context& ctx, const json& p) {
        if (Result r = need_scene(ctx); !r.ok) return r;
        const int index = p["index"].get<int>();
        if (!ctx.scene->layers.defs.count(index))
          return Result::failure("NotFound", "layer " + std::to_string(index) + " has no definition");
        ctx.undo_data = snapshot(*ctx.scene, index);
        ctx.scene->layers.defs.erase(index);
        return Result::success(json{{"deleted", true}});
      },
      [](Context& ctx, const json& u) {
        if (Result r = need_scene(ctx); !r.ok) return r;
        restore(*ctx.scene, u);
        return Result::success();
      }});

  reg.add(CommandDesc{
      "layer.list", "layer",
      "Every layer of the scene, far to near: defined ones and layer indices used by entities, with their "
      "settings, entity and light counts, and the scene's light switch.",
      json{{"type", "object"}, {"additionalProperties", false}},
      json::parse(R"({"type":"object","properties":{"lighting":{"type":"boolean"},"ambient":{"type":"array"},)"
                  R"("layers":{"type":"array"}}})"),
      {}, false,
      [](Context& ctx, const json&) {
        if (Result r = need_scene(ctx); !r.ok) return r;
        struct Count {
          int entities = 0, lights = 0;
        };
        std::map<int, Count> used;
        for (const auto& [id, e] : ctx.scene->entities()) {
          if (!e.transform) continue;
          Count& c = used[e.transform->layer];
          ++c.entities;
          if (e.light) ++c.lights;
        }
        for (const auto& [index, d] : ctx.scene->layers.defs) used[index];
        std::vector<json> rows;
        for (const auto& [index, c] : used) {
          json j = layer_to_json(index, ctx.scene->layers.get(index));
          j["defined"] = ctx.scene->layers.defs.count(index) > 0;
          j["entities"] = c.entities;
          j["lights"] = c.lights;
          rows.push_back(std::move(j));
        }
        std::stable_sort(rows.begin(), rows.end(),
                         [](const json& a, const json& b) { return a["z"].get<double>() > b["z"].get<double>(); });
        return Result::success(json{{"lighting", ctx.scene->layers.lighting},
                                    {"ambient", vec_json(ctx.scene->layers.ambient)},
                                    {"layers", rows}});
      },
      nullptr});

  reg.add(CommandDesc{
      "scene.set_lighting", "scene",
      "The scene's light switch and ambient light. enabled=false: light is not processed at all, everything is "
      "drawn with its own colors.",
      json::parse(R"J({"type":"object","properties":{
        "enabled":{"type":"boolean","description":"process light at all"},
        "ambient":{"type":"array","items":{"type":"number","minimum":0,"maximum":1000},"minItems":3,"maxItems":3,
                   "description":"light every lit layer gets regardless of sources (linear RGB)"}},
        "additionalProperties":false})J"),
      json::parse(R"({"type":"object","properties":{"lighting":{"type":"boolean"},"ambient":{"type":"array"}}})"),
      {"scene.write"}, true,
      [](Context& ctx, const json& p) {
        if (Result r = need_scene(ctx); !r.ok) return r;
        SceneLayers& l = ctx.scene->layers;
        ctx.undo_data = json{{"lighting", l.lighting}, {"ambient", vec_json(l.ambient)}};
        if (p.contains("enabled")) l.lighting = p["enabled"].get<bool>();
        if (p.contains("ambient"))
          l.ambient = {p["ambient"][0].get<float>(), p["ambient"][1].get<float>(), p["ambient"][2].get<float>()};
        return Result::success(json{{"lighting", l.lighting}, {"ambient", vec_json(l.ambient)}});
      },
      [](Context& ctx, const json& u) {
        if (Result r = need_scene(ctx); !r.ok) return r;
        SceneLayers& l = ctx.scene->layers;
        l.lighting = u["lighting"].get<bool>();
        l.ambient = {u["ambient"][0].get<float>(), u["ambient"][1].get<float>(), u["ambient"][2].get<float>()};
        return Result::success();
      }});

  {
    json props = view_properties();
    props["path"] = json{{"type", "string"}, {"minLength", 1}, {"maxLength", 1024},
                         {"description", "PNG file to write, inside the project folder"}};
    props["quality"] = json{{"enum", {"fast", "default", "offline"}},
                            {"description", "fast = hard shadows, default = 4 samples per light, offline = 16"}};
    reg.add(CommandDesc{
        "light2p.render", "light2p",
        "Render the scene with the 2D+ light (layers with depth, light maps, shadows between layers) on the CPU "
        "and write a PNG. The exact reference: slow, meant for screenshots and for checking a scene. Returns "
        "timings and what each layer is.",
        json{{"type", "object"}, {"properties", props}, {"required", {"path"}}, {"additionalProperties", false}},
        json::parse(R"({"type":"object","properties":{"path":{"type":"string"},"width":{"type":"integer"},)"
                    R"("height":{"type":"integer"},"ms":{"type":"number"},"rays":{"type":"integer"},)"
                    R"("steps":{"type":"integer"},"frame":{"type":"array"},"layers":{"type":"array"},)"
                    R"("lights":{"type":"integer"}}})"),
        {"fs.write"}, false,
        [](Context& ctx, const json& p) {
          if (Result r = need_scene(ctx); !r.ok) return r;
          fs::path file;
          std::string err;
          if (!resolve_inside(ctx.fs_root, p["path"].get<std::string>(), file, err))
            return Result::failure("PathOutsideProject", err);
          if (file.extension() != ".png") return Result::failure("InvalidParams", "params.path: must end in .png");
          StackView view;
          if (!view_from_params(p, view, err)) return Result::failure("InvalidParams", err);
          light2p::LayerStack stack;
          StackMap map;
          if (!build_layer_stack(*ctx.scene, view, ctx.image_loader ? &ctx.image_loader : nullptr, stack, map, err))
            return Result::failure("InvalidScene", err);
          const std::string qn = p.value("quality", std::string("default"));
          light2p::Quality q = qn == "fast" ? light2p::quality_fast()
                               : qn == "offline" ? light2p::quality_offline() : light2p::quality_default();
          q.threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
          light2p::Stats st;
          const auto img = light2p::render(stack, q, &st);
          std::error_code ec;
          fs::create_directories(file.parent_path(), ec);
          const std::u8string u8 = file.u8string();
          if (!light2p::write_png(std::string(u8.begin(), u8.end()), img, stack.width, stack.height, err))
            return Result::failure("IoError", err);
          json layers = json::array();
          for (std::size_t i = 0; i < stack.layers.size(); ++i)
            layers.push_back(json{{"index", map.layer_index[i]},
                                  {"name", stack.layers[i].name},
                                  {"z", float_json(stack.layers[i].z)},
                                  {"shadows", light2p::shadow_mode_name(stack.layers[i].shadows)}});
          return Result::success(json{{"path", p["path"]},
                                      {"width", stack.width},
                                      {"height", stack.height},
                                      {"ms", st.ms},
                                      {"rays", st.rays},
                                      {"steps", st.steps},
                                      {"frame", json::array({float_json(stack.x0), float_json(stack.y0),
                                                             float_json(stack.x1), float_json(stack.y1)})},
                                      {"layers", layers},
                                      {"lights", stack.lights.size()}});
        },
        nullptr});
  }

  {
    json props = view_properties();
    props["point"] = json{{"type", "array"}, {"items", {{"type", "number"}, {"minimum", -1e9}, {"maximum", 1e9}}},
                          {"minItems", 2}, {"maxItems", 2}, {"x-units", "m"}, {"description", "world point [x, y]"}};
    props["layer"] = index_schema("layer the point belongs to");
    reg.add(CommandDesc{
        "light2p.probe", "light2p",
        "Why is it bright or dark here: for a point of a layer, every light's contribution without shadows, the "
        "share of it that arrives, and the layers that block it.",
        json{{"type", "object"}, {"properties", props}, {"required", {"point", "layer"}}, {"additionalProperties", false}},
        json::parse(R"({"type":"object","properties":{"lighting":{"type":"boolean"},"lit":{"type":"boolean"},)"
                    R"("total":{"type":"array"},"lights":{"type":"array"}}})"),
        {}, false,
        [](Context& ctx, const json& p) {
          if (Result r = need_scene(ctx); !r.ok) return r;
          StackView view;
          std::string err;
          if (!view_from_params(p, view, err)) return Result::failure("InvalidParams", err);
          light2p::LayerStack stack;
          StackMap map;
          if (!build_layer_stack(*ctx.scene, view, ctx.image_loader ? &ctx.image_loader : nullptr, stack, map, err))
            return Result::failure("InvalidScene", err);
          const int index = p["layer"].get<int>();
          const int si = map.stack_of(index);
          if (si < 0) return Result::failure("NotFound", "layer " + std::to_string(index) + " has nothing in this scene");
          const float x = p["point"][0].get<float>(), y = p["point"][1].get<float>();
          const light2p::Layer& layer = stack.layers[static_cast<std::size_t>(si)];
          const bool shadowed = layer.shadows == light2p::ShadowMode::CastReceive || layer.shadows == light2p::ShadowMode::Receive;
          json lights = json::array();
          light2p::Rgb total = stack.ambient;
          for (const ProbeLight& pl : probe_point(stack, map, si, x, y)) {
            const light2p::Rgb t = shadowed ? pl.transmit : light2p::Rgb{1, 1, 1};
            total.r += pl.unshadowed.r * t.r;
            total.g += pl.unshadowed.g * t.g;
            total.b += pl.unshadowed.b * t.b;
            const Entity* e = ctx.scene->find(pl.entity);
            lights.push_back(json{{"entity", pl.entity},
                                  {"name", e ? e->name : std::string()},
                                  {"unshadowed", rgb_json(pl.unshadowed)},
                                  {"arrives", rgb_json(t)},
                                  {"blocked_by", shadowed ? json(pl.blocked_by) : json::array()}});
          }
          return Result::success(json{{"lighting", stack.lighting},
                                      {"lit", layer.lit},
                                      {"shadows", light2p::shadow_mode_name(layer.shadows)},
                                      {"total", rgb_json(total)},
                                      {"lights", lights}});
        },
        nullptr});
  }
}

}  // namespace d3
