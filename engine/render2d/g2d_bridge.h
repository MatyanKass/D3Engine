// Plain-data bridge to d3graphics2d. D3Graphics' d3core declares its own
// d3::vec2/vec3, which clash with the engine's core/vec.h, so the code that
// includes d3graphics2d (g2d_bridge.cpp) sees only this header.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace d3::gfx {
class Context;
}

namespace kinex_g2d {

struct Shape {
  int kind = 0;           // 0 solid (diffuse), 1 mirror, 2 glass
  std::vector<float> xy;  // x0, y0, x1, y1, ... (world, m); closed = CCW polygon
  bool closed = true;
  float ior = 1.5f, abbe = 50.0f, roughness = 0.0f, bevel = 0.0f, height = 0.0f;
  float r = 1.0f, g = 1.0f, b = 1.0f;
};

struct Light {
  int kind = 0;  // 0 point, 1 beam, 2 spot
  float px = 0, py = 0, dx = 1, dy = 0, width = 0, spread = 0, power = 1, temperature_k = 6504;
  bool spectral = false;
};

class Bridge {
 public:
  // nullptr if the GPU renderer cannot start on this context.
  static std::unique_ptr<Bridge> create(d3::gfx::Context& ctx);
  virtual ~Bridge() = default;
  virtual void set_scene(const std::vector<Shape>& shapes, const std::vector<Light>& lights) = 0;
  virtual bool has_lights() const = 0;
  // Renders the light image (RGBA8, top row first).
  virtual bool render(float cx, float cy, float view_height, int width, int height, bool offline,
                      std::vector<std::uint8_t>& rgba, int& out_w, int& out_h) = 0;
};

}  // namespace kinex_g2d
