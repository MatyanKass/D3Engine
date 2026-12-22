// Kinex (D3 Engine) — unit quaternions for 3D poses. A quaternion is a vec4 {x, y, z, w};
// (0, 0, 0, 1) is "not turned". Only + - * / sqrt in double, so the same bits everywhere.
#pragma once

#include <cmath>

#include "core/vec.h"

namespace d3 {

// Length 1; a zero quaternion becomes "not turned". Non-finite input stays non-finite.
inline vec4 quat_normalize(vec4 q) {
  const double x = q.x, y = q.y, z = q.z, w = q.w;
  const double l = std::sqrt(x * x + y * y + z * z + w * w);
  if (l == 0.0) return {0.0f, 0.0f, 0.0f, 1.0f};
  return {static_cast<float>(x / l), static_cast<float>(y / l), static_cast<float>(z / l), static_cast<float>(w / l)};
}

// First b, then a.
inline vec4 quat_mul(vec4 a, vec4 b) {
  const double ax = a.x, ay = a.y, az = a.z, aw = a.w, bx = b.x, by = b.y, bz = b.z, bw = b.w;
  return {static_cast<float>(aw * bx + ax * bw + ay * bz - az * by),
          static_cast<float>(aw * by - ax * bz + ay * bw + az * bx),
          static_cast<float>(aw * bz + ax * by - ay * bx + az * bw),
          static_cast<float>(aw * bw - ax * bx - ay * by - az * bz)};
}

inline vec4 quat_conj(vec4 q) { return {-q.x, -q.y, -q.z, q.w}; }

inline vec3 quat_rotate(vec4 q, vec3 v) {
  const double x = q.x, y = q.y, z = q.z, w = q.w;
  const double tx = 2.0 * (y * v.z - z * v.y), ty = 2.0 * (z * v.x - x * v.z), tz = 2.0 * (x * v.y - y * v.x);
  return {static_cast<float>(v.x + w * tx + (y * tz - z * ty)), static_cast<float>(v.y + w * ty + (z * tx - x * tz)),
          static_cast<float>(v.z + w * tz + (x * ty - y * tx))};
}

inline bool finite3(vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
inline bool finite4(vec4 v) { return finite3({v.x, v.y, v.z}) && std::isfinite(v.w); }

}  // namespace d3
