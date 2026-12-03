// CPU ray-path stand-in for the D3Graphics 2D light (see light2d.h).
#include <algorithm>
#include <cmath>

#include "core/log.h"
#include "render2d/light2d.h"

namespace d3 {

namespace {

constexpr float kEps = 1e-4f;

vec2 add(vec2 a, vec2 b) { return {a.x + b.x, a.y + b.y}; }
vec2 sub(vec2 a, vec2 b) { return {a.x - b.x, a.y - b.y}; }
vec2 mul(vec2 a, float s) { return {a.x * s, a.y * s}; }
float dot(vec2 a, vec2 b) { return a.x * b.x + a.y * b.y; }
float cross(vec2 a, vec2 b) { return a.x * b.y - a.y * b.x; }
vec2 norm(vec2 a) {
  const float l = std::sqrt(dot(a, a));
  return l > 0.0f ? mul(a, 1.0f / l) : vec2{1.0f, 0.0f};
}

// Ray o + t*d against segment a-b; t > kEps, u in [0,1].
bool hit_segment(vec2 o, vec2 d, vec2 a, vec2 b, float& t) {
  const vec2 e = sub(b, a);
  const float den = cross(d, e);
  if (std::fabs(den) < 1e-9f) return false;  // parallel (grazing): no hit, no NaN
  const vec2 ao = sub(a, o);
  const float tt = cross(ao, e) / den;
  const float u = cross(ao, d) / den;
  if (tt <= kEps || u < 0.0f || u > 1.0f) return false;
  t = tt;
  return true;
}

void add_segment(std::vector<SpriteDraw>& out, vec2 a, vec2 b, float width, vec3 c, float alpha, int layer) {
  const vec2 d = sub(b, a);
  const float len = std::sqrt(dot(d, d));
  if (len < 1e-5f) return;
  SpriteDraw s;
  s.pos = mul(add(a, b), 0.5f);
  s.rot = std::atan2(d.y, d.x);
  s.size = {len, width};
  s.color = {c.x, c.y, c.z, alpha};
  s.layer = layer;
  s.image = "builtin:beam";
  s.blend = Blend2D::Add;
  out.push_back(s);
}

void add_glow(std::vector<SpriteDraw>& out, vec2 p, float size, vec3 c, float alpha, int layer) {
  SpriteDraw s;
  s.pos = p;
  s.size = {size, size};
  s.color = {c.x, c.y, c.z, alpha};
  s.layer = layer;
  s.image = "builtin:glow";
  s.blend = Blend2D::Add;
  out.push_back(s);
}

class RayPathLight final : public ILight2DBackend {
 public:
  const char* name() const override { return "raypath (stand-in for d3graphics2d)"; }
  void set_scene(const Light2DScene& scene) override { scene_ = scene; }

  void render(LightFrame& f) override {
    if (!f.overlay) return;
    auto& out = *f.overlay;
    for (const LightSource2& l : scene_.lights) {
      const vec3 c = blackbody_rgb(l.temperature_k);
      const float k = std::clamp(l.power, 0.0f, 4.0f);
      switch (l.kind) {
        case LightSource2::Point:
          add_glow(out, l.pos, 2.0f + 2.0f * k, c, 0.6f * std::min(k, 1.0f), f.layer);
          add_glow(out, l.pos, 0.4f, c, 1.0f, f.layer);
          break;
        case LightSource2::Beam:
          draw_ray(out, l.pos, l.dir, std::max(l.width, 0.03f), c, k, f.layer);
          add_glow(out, l.pos, 0.5f + l.width * 2.0f, c, 0.8f, f.layer);
          break;
        case LightSource2::Spot: {
          const int n = 7;
          for (int i = 0; i < n; ++i) {
            const float a = std::atan2(l.dir.y, l.dir.x) + l.spread * (2.0f * i / (n - 1) - 1.0f);
            draw_ray(out, l.pos, {std::cos(a), std::sin(a)}, 0.05f, c, k * 0.4f, f.layer);
          }
          add_glow(out, l.pos, 0.8f, c, 0.9f, f.layer);
          break;
        }
      }
    }
  }

 private:
  void draw_ray(std::vector<SpriteDraw>& out, vec2 o, vec2 d, float width, vec3 c, float k, int layer) {
    const auto path = trace_light_path(scene_, o, d);
    float energy = 1.0f;
    for (std::size_t i = 1; i < path.size(); ++i) {
      const float a = std::min(1.0f, 0.9f * k * energy);
      add_segment(out, path[i - 1].p, path[i].p, width * 5.0f, c, a * 0.18f, layer);  // haze halo
      add_segment(out, path[i - 1].p, path[i].p, width, c, a, layer);                 // core
      if (path[i].inside_glass) energy *= 0.92f;
    }
    if (path.size() > 1) add_glow(out, path.back().p, width * 8.0f, c, 0.7f * std::min(k, 1.0f) * energy, layer);
  }

  Light2DScene scene_;
};

}  // namespace

vec3 blackbody_rgb(float t_k) {
  // Tanner Helland's fit, normalized to max 1.
  const float t = std::clamp(t_k, 1000.0f, 40000.0f) / 100.0f;
  float r, g, b;
  if (t <= 66.0f) {
    r = 255.0f;
    g = 99.4708025861f * std::log(t) - 161.1195681661f;
    b = t <= 19.0f ? 0.0f : 138.5177312231f * std::log(t - 10.0f) - 305.0447927307f;
  } else {
    r = 329.698727446f * std::pow(t - 60.0f, -0.1332047592f);
    g = 288.1221695283f * std::pow(t - 60.0f, -0.0755148492f);
    b = 255.0f;
  }
  r = std::clamp(r, 0.0f, 255.0f);
  g = std::clamp(g, 0.0f, 255.0f);
  b = std::clamp(b, 0.0f, 255.0f);
  const float m = std::max({r, g, b, 1.0f});
  return {r / m, g / m, b / m};
}

std::vector<LightPathPoint> trace_light_path(const Light2DScene& scene, vec2 o, vec2 d, int max_bounces,
                                             float max_distance) {
  std::vector<LightPathPoint> path;
  path.push_back({o, false});
  d = norm(d);
  float travelled = 0.0f;
  bool inside = false;
  for (int bounce = 0; bounce <= max_bounces; ++bounce) {
    float best = max_distance - travelled;
    const LightSurface2* hit = nullptr;
    for (const LightSurface2& s : scene.surfaces) {
      float t;
      if (hit_segment(o, d, s.a, s.b, t) && t < best) {
        best = t;
        hit = &s;
      }
    }
    const vec2 p = add(o, mul(d, best));
    path.push_back({p, inside});
    travelled += best;
    if (!hit || travelled >= max_distance) break;
    if (hit->kind == LightSurface2::Solid) break;
    vec2 n = norm(hit->normal);
    if (hit->kind == LightSurface2::Mirror) {
      d = norm(sub(d, mul(n, 2.0f * dot(d, n))));
    } else {  // glass
      const bool entering = dot(d, n) < 0.0f;
      const float ior = std::max(hit->ior, 1.0f);
      const float eta = entering ? 1.0f / ior : ior;
      const vec2 nn = entering ? n : mul(n, -1.0f);  // against the ray
      const float cosi = -dot(d, nn);
      const float k = 1.0f - eta * eta * (1.0f - cosi * cosi);
      if (k < 0.0f) {
        d = norm(sub(d, mul(nn, -2.0f * cosi)));  // total internal reflection
      } else {
        d = norm(add(mul(d, eta), mul(nn, eta * cosi - std::sqrt(k))));
        inside = entering;
      }
    }
    o = add(p, mul(d, kEps * 10.0f));
  }
  return path;
}

std::unique_ptr<ILight2DBackend> make_light2d_raypath() { return std::make_unique<RayPathLight>(); }

}  // namespace d3

namespace d3 {

#ifndef KINEX_HAS_G2D
std::unique_ptr<ILight2DBackend> make_light2d_g2d() { return nullptr; }
#endif

std::unique_ptr<ILight2DBackend> make_light2d(const std::string& name, Renderer2D& renderer) {
  if (name == "g2d") {
    if (auto g = make_light2d_g2d(); g && g->init_gpu(renderer)) return g;
    Log::warn("light2d: d3graphics2d unavailable, using the ray-path stand-in");
  }
  auto r = make_light2d_raypath();
  r->init_gpu(renderer);
  return r;
}

}  // namespace d3
