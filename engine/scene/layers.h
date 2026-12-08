// Kinex (D3 Engine) — 2D+ layers of a scene (spec 4.15, docs/2dplus-layers.md).
//
// A layer is identified by the integer every entity already carries in
// Transform2D.layer (its draw order). A LayerDef adds what the 2D+ light needs:
// the depth of the layer, its thickness and the `light` / `shadows` sublayers.
// Entities on a layer index without a LayerDef get the defaults below.
// Stored in <scene>/layers.json, written only when something differs from the defaults.
#pragma once

#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/vec.h"

namespace d3 {

struct LayerDef {
  std::string name;        // for people and `describe`; may be empty
  float z = 0.0f;          // m, depth; larger = farther from the camera
  float thickness = 0.0f;  // m, extent along the depth axis (a wall you cut through is thick)

  // Sublayer `light`.
  bool lit = true;      // false: drawn with its own colors, light ignored
  float facing = 0.5f;  // 0 = brightness ignores the light's angle, 1 = full Lambert against the layer plane

  // Sublayer `shadows`.
  std::string shadows = "cast_receive";  // cast_receive | cast | receive | none
  float shadow_opacity = 1.0f;
  vec3 shadow_tint{};
  float shadow_softness = 1.0f;
  float skin = 0.3f;            // m, how deep in-layer light enters the layer's own solid things
  std::vector<int> casts_onto;  // layer indices that receive this layer's shadows; empty = all
  bool has_proxy = false;       // true: layer `proxy` casts shadows instead of this one
  int proxy = 0;

  bool operator==(const LayerDef&) const = default;
};

// Depth of a layer index that has no LayerDef: draw order N sits N meters nearer
// to the camera than layer 0 (higher layers are drawn on top = closer).
inline float default_layer_z(int index) { return -static_cast<float>(index); }

struct SceneLayers {
  std::map<int, LayerDef> defs;  // by layer index (Transform2D.layer)
  bool lighting = true;          // scene.lighting: false = the light is not processed at all
  vec3 ambient{0.03f, 0.03f, 0.04f};

  // The definition of a layer index, defaults (z = default_layer_z) if it has none.
  LayerDef get(int index) const;
  bool is_default() const;
  bool operator==(const SceneLayers&) const = default;
};

// JSON Schema of the settable fields of one layer (used by `layer.set` and the file).
const nlohmann::json& layer_fields_schema();
nlohmann::json layer_to_json(int index, const LayerDef& d);
// Merges the given fields into `d` (already schema-validated input).
void layer_apply_json(LayerDef& d, const nlohmann::json& fields);

nlohmann::json layers_to_json(const SceneLayers& l);
bool layers_from_json(const nlohmann::json& j, SceneLayers& out, std::string& error);

}  // namespace d3
