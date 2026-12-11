// Plain-data bridge to d3graphics2d. D3Graphics' d3core declares its own
// d3::vec2/vec3, which clash with the engine's core/vec.h, so the code that
// includes d3graphics2d (g2d_bridge.cpp) sees only this header.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <vulkan/vulkan.h>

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
  bool operator==(const Shape&) const = default;
};

struct Light {
  int kind = 0;  // 0 point, 1 beam, 2 spot
  float px = 0, py = 0, dx = 1, dy = 0, width = 0, spread = 0, power = 1, temperature_k = 6504;
  bool spectral = false;
  float softness = 0;  // beam/spot edge: 0 hard, 1 soft
  bool operator==(const Light&) const = default;
};

class Bridge {
 public:
  // nullptr if the GPU renderer cannot start on this context.
  static std::unique_ptr<Bridge> create(d3::gfx::Context& ctx);
  virtual ~Bridge() = default;
  // Builds the light scene. Input the library refuses (not finite, beyond its limits,
  // bad indices) is left out and reported: false, last_error() says what. Never throws.
  virtual bool set_scene(const std::vector<Shape>& shapes, const std::vector<Light>& lights) = 0;
  virtual bool has_lights() const = 0;
  // Renders the light image and reads it back (RGBA8, top row first). Screenshots.
  virtual bool render(float cx, float cy, float view_height, int width, int height, bool offline,
                      std::vector<std::uint8_t>& rgba, int& out_w, int& out_h) = 0;
  // Real time: records the light pass into `cmd`; the image stays on the GPU.
  // view: RGBA8 image (VK_IMAGE_LAYOUT_GENERAL) holding the light once cmd has run,
  // valid until the next record/render. Call only when no earlier frame is in flight.
  virtual bool record(float cx, float cy, float view_height, int width, int height, VkCommandBuffer cmd,
                      VkImageView& view) = 0;
  // Why the last set_scene/render/record refused its input ("" = all accepted).
  virtual const std::string& last_error() const = 0;
  // GPU time (ms) of the last completed light pass (timestamps; 0 if unknown).
  virtual double last_gpu_ms() = 0;
  // GPU ms per pass of the last completed light pass (name, ms); empty if unknown.
  virtual std::vector<std::pair<const char*, double>> gpu_passes() = 0;
};

}  // namespace kinex_g2d
