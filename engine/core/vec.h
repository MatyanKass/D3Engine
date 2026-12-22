// Kinex (D3 Engine) — plain vector types for components and the public API.
// (Math-heavy code may convert to its own types; these are data carriers.)
#pragma once

namespace d3 {

struct vec2 {
  float x = 0.0f, y = 0.0f;
  bool operator==(const vec2&) const = default;
};
struct vec3 {
  float x = 0.0f, y = 0.0f, z = 0.0f;
  bool operator==(const vec3&) const = default;
};
struct vec4 {
  float x = 0.0f, y = 0.0f, z = 0.0f, w = 0.0f;
  bool operator==(const vec4&) const = default;
};

}  // namespace d3
