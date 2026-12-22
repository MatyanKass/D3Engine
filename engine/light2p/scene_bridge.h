// Kinex (D3 Engine) — turns a scene into a 2D+ layer stack for engine/light2p
// (spec 4.15): entities are grouped by Transform2D.layer, every sprite is painted
// into its layer's rasters together with its light map (LightMap2D), every Light2D
// becomes a light with a depth. View only; never used by the simulation.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/ids.h"
#include "core/vec.h"
#include "light2p/light2p.h"

namespace d3 {

class Scene;

// Loads a project image as RGBA8 (project-relative name as in Sprite.image). Optional:
// without it sprites are painted as plain rectangles in their tint.
using ImageLoader = std::function<bool(const std::string& image, int& w, int& h, std::vector<std::uint8_t>& rgba)>;

struct StackView {
  int width = 640, height = 360;
  EntityId camera = kNoEntity;  // entity with Camera2D; kNoEntity = the first camera, else the bounds of the scene
  bool use_region = false;      // frame this world rectangle instead
  vec2 region_min{}, region_max{};
};

struct StackMap {
  std::vector<int> layer_index;       // stack layer -> scene layer index (Transform2D.layer)
  std::vector<EntityId> light_entity; // stack light -> entity
  int stack_of(int scene_layer) const;  // -1 if that layer has nothing in the frame
};

bool build_layer_stack(const Scene& scene, const StackView& view, const ImageLoader* images,
                       light2p::LayerStack& out, StackMap& map, std::string& error);

// "Why is it dark here": every light's contribution at a point of a layer and the layers that block it.
struct ProbeLight {
  EntityId entity = kNoEntity;
  light2p::Rgb unshadowed{};  // irradiance if nothing were in the way
  light2p::Rgb transmit{};    // fraction that actually arrives
  std::vector<int> blocked_by;  // scene layer indices that take light away on the path
};
std::vector<ProbeLight> probe_point(const light2p::LayerStack& stack, const StackMap& map, int stack_layer, float x,
                                    float y);

}  // namespace d3
