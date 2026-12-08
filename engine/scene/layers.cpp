#include "scene/layers.h"

#include "commands/schema.h"
#include "scene/components.h"

namespace d3 {

using nlohmann::json;

LayerDef SceneLayers::get(int index) const {
  if (auto it = defs.find(index); it != defs.end()) return it->second;
  LayerDef d;
  d.z = default_layer_z(index);
  return d;
}

bool SceneLayers::is_default() const { return *this == SceneLayers{}; }

const json& layer_fields_schema() {
  static const json s = json::parse(R"J({
    "name": {"type": "string", "maxLength": 128, "description": "name of the layer"},
    "z": {"type": "number", "minimum": -1000000, "maximum": 1000000, "x-units": "m",
          "description": "depth; larger = farther from the camera"},
    "thickness": {"type": "number", "minimum": 0, "maximum": 1000, "x-units": "m",
                  "description": "extent along the depth axis"},
    "lit": {"type": "boolean", "description": "false: drawn with its own colors, light ignored"},
    "facing": {"type": "number", "minimum": 0, "maximum": 1,
               "description": "0 = brightness ignores the light's angle, 1 = full Lambert"},
    "shadows": {"enum": ["cast_receive", "cast", "receive", "none"],
                "description": "how the layer takes part in the scene's shadows; none = light passes through"},
    "shadow_opacity": {"type": "number", "minimum": 0, "maximum": 1, "description": "strength of its shadow"},
    "shadow_tint": {"type": "array", "items": {"type": "number", "minimum": 0, "maximum": 1},
                    "minItems": 3, "maxItems": 3, "description": "color of its shadow (linear RGB)"},
    "shadow_softness": {"type": "number", "minimum": 0, "maximum": 100,
                        "description": "multiplies the light size for shadows falling on this layer"},
    "skin": {"type": "number", "minimum": 0, "maximum": 1000, "x-units": "m",
             "description": "how deep in-layer light enters the layer's own solid things"},
    "casts_onto": {"type": "array", "items": {"type": "integer", "minimum": -100000, "maximum": 100000},
                   "maxItems": 256, "description": "layers that receive its shadows; empty = all"},
    "proxy": {"type": ["integer", "null"], "minimum": -100000, "maximum": 100000,
              "description": "layer that casts shadows instead of this one; null = itself"}
  })J");
  return s;
}

json layer_to_json(int index, const LayerDef& d) {
  json j{{"index", index},
         {"name", d.name},
         {"z", float_json(d.z)},
         {"thickness", float_json(d.thickness)},
         {"lit", d.lit},
         {"facing", float_json(d.facing)},
         {"shadows", d.shadows},
         {"shadow_opacity", float_json(d.shadow_opacity)},
         {"shadow_tint", json::array({float_json(d.shadow_tint.x), float_json(d.shadow_tint.y), float_json(d.shadow_tint.z)})},
         {"shadow_softness", float_json(d.shadow_softness)},
         {"skin", float_json(d.skin)},
         {"casts_onto", d.casts_onto},
         {"proxy", d.has_proxy ? json(d.proxy) : json(nullptr)}};
  return j;
}

void layer_apply_json(LayerDef& d, const json& f) {
  if (f.contains("name")) d.name = f["name"].get<std::string>();
  if (f.contains("z")) d.z = f["z"].get<float>();
  if (f.contains("thickness")) d.thickness = f["thickness"].get<float>();
  if (f.contains("lit")) d.lit = f["lit"].get<bool>();
  if (f.contains("facing")) d.facing = f["facing"].get<float>();
  if (f.contains("shadows")) d.shadows = f["shadows"].get<std::string>();
  if (f.contains("shadow_opacity")) d.shadow_opacity = f["shadow_opacity"].get<float>();
  if (f.contains("shadow_tint"))
    d.shadow_tint = {f["shadow_tint"][0].get<float>(), f["shadow_tint"][1].get<float>(), f["shadow_tint"][2].get<float>()};
  if (f.contains("shadow_softness")) d.shadow_softness = f["shadow_softness"].get<float>();
  if (f.contains("skin")) d.skin = f["skin"].get<float>();
  if (f.contains("casts_onto")) d.casts_onto = f["casts_onto"].get<std::vector<int>>();
  if (f.contains("proxy")) {
    d.has_proxy = !f["proxy"].is_null();
    d.proxy = d.has_proxy ? f["proxy"].get<int>() : 0;
  }
}

json layers_to_json(const SceneLayers& l) {
  json arr = json::array();
  for (const auto& [index, d] : l.defs) arr.push_back(layer_to_json(index, d));
  return json{{"format", "kinex.layers"},
              {"version", 1},
              {"lighting", l.lighting},
              {"ambient", json::array({float_json(l.ambient.x), float_json(l.ambient.y), float_json(l.ambient.z)})},
              {"layers", std::move(arr)}};
}

bool layers_from_json(const json& j, SceneLayers& out, std::string& error) {
  static const json file_schema = [] {
    json layer{{"type", "object"}, {"properties", layer_fields_schema()}, {"required", {"index"}},
               {"additionalProperties", false}};
    layer["properties"]["index"] = json{{"type", "integer"}, {"minimum", -100000}, {"maximum", 100000}};
    return json{{"type", "object"},
                {"properties",
                 {{"format", {{"enum", {"kinex.layers"}}}},
                  {"version", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1}}},
                  {"lighting", {{"type", "boolean"}}},
                  {"ambient", {{"type", "array"}, {"items", {{"type", "number"}, {"minimum", 0}, {"maximum", 1000}}},
                               {"minItems", 3}, {"maxItems", 3}}},
                  {"layers", {{"type", "array"}, {"items", layer}, {"maxItems", 4096}}}}},
                {"required", {"format", "version"}},
                {"additionalProperties", false}};
  }();
  if (!validate_schema(file_schema, j, error, "layers")) return false;
  SceneLayers l;
  l.lighting = j.value("lighting", true);
  if (j.contains("ambient")) l.ambient = {j["ambient"][0].get<float>(), j["ambient"][1].get<float>(), j["ambient"][2].get<float>()};
  if (j.contains("layers"))
    for (const json& item : j["layers"]) {
      const int index = item["index"].get<int>();
      if (l.defs.count(index)) {
        error = "layers: layer " + std::to_string(index) + " is listed twice";
        return false;
      }
      LayerDef d;
      d.z = default_layer_z(index);
      layer_apply_json(d, item);
      l.defs.emplace(index, std::move(d));
    }
  out = std::move(l);
  return true;
}

}  // namespace d3
