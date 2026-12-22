// Kinex (D3 Engine) — 2D light behind an interface.
//   make_light2d_g2d():     GPU light transport of D3Graphics (`d3graphics2d`,
//                           d3::g2d::Renderer2D: spectral rays, mirrors, glass,
//                           TIR, haze), composited additively over the sprites.
//   make_light2d_raypath(): CPU fallback/stand-in: one ray path per beam
//                           (mirror reflection, glass refraction/TIR, stops on
//                           solids) drawn as glowing additive quads.
#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/ids.h"
#include "core/vec.h"
#include "render2d/render2d.h"

namespace d3 {

// World-space light source (mirrors scene Light2D after the entity transform).
struct LightSource2 {
  enum Kind { Point, Beam, Spot };
  Kind kind = Point;
  vec2 pos{};
  vec2 dir{1.0f, 0.0f};  // unit
  float width = 0.0f;    // m (beam)
  float spread = 0.0f;   // rad, cone half-angle (spot)
  float power = 1.0f;
  float temperature_k = 6500.0f;
  bool spectral = false;
  float softness = 0.0f;  // beam/spot edge: 0 = hard, 1 = soft (triangular profile)
  EntityId entity = kNoEntity;
};

// Surfaces as world-space segments. Glass/solid outlines are closed CCW
// polygons; `normal` points out of the shape (for mirrors: either side).
struct LightSurface2 {
  enum Kind { Mirror, Glass, Solid };
  Kind kind = Solid;
  vec2 a{}, b{};
  vec2 normal{};
  float ior = 1.5f;
  vec3 tint{1.0f, 1.0f, 1.0f};
  EntityId entity = kNoEntity;
};

// The same surfaces as whole shapes (what d3graphics2d wants).
struct LightShape2 {
  LightSurface2::Kind kind = LightSurface2::Solid;
  std::vector<vec2> pts;  // closed CCW polygon; mirrors without a polygon: open polyline
  bool closed = true;
  float ior = 1.5f, abbe = 50.0f, roughness = 0.0f, bevel = 0.0f, height = 0.0f;
  vec3 tint{1.0f, 1.0f, 1.0f};
  EntityId entity = kNoEntity;
};

struct Light2DScene {
  std::vector<LightSource2> lights;
  std::vector<LightSurface2> surfaces;
  std::vector<LightShape2> shapes;
};

struct LightFrame {
  View2D view;
  int width = 0, height = 0;
  // Backends without GPU access add their light as additive sprites here.
  std::vector<SpriteDraw>* overlay = nullptr;
  int layer = 1000;  // draw order for overlay sprites (on top of the scene)
  // GPU backends hand their image to the sprite renderer as a texture.
  Renderer2D* renderer = nullptr;
  bool offline = false;  // screenshot quality (more rays) instead of real time
};

class ILight2DBackend {
 public:
  virtual ~ILight2DBackend() = default;
  virtual const char* name() const = 0;
  // GPU backends create their resources on the renderer's device. False = unusable.
  virtual bool init_gpu(Renderer2D& renderer) {
    (void)renderer;
    return true;
  }
  virtual void set_scene(const Light2DScene& scene) = 0;
  virtual void render(LightFrame& frame) = 0;
  // Why the backend refused (part of) the current scene or frame, e.g. values beyond
  // the light library's limits; "" = everything accepted. Refused input draws no light.
  virtual std::string last_error() const { return {}; }
  // GPU time (ms) of the last completed light pass, 0 if unknown.
  virtual double gpu_ms() { return 0.0; }
  // GPU ms per pass of the last completed light pass (diagnostics; may be empty).
  virtual std::vector<std::pair<std::string, double>> gpu_passes() { return {}; }
};

// CPU ray-path stand-in (see the header comment).
std::unique_ptr<ILight2DBackend> make_light2d_raypath();
// D3Graphics 2D light; nullptr when built without it.
std::unique_ptr<ILight2DBackend> make_light2d_g2d();
// "g2d" (falls back to raypath if the GPU backend cannot start) or "raypath".
std::unique_ptr<ILight2DBackend> make_light2d(const std::string& name, Renderer2D& renderer);

// Approximate color of a black body at temperature_k, max component 1.
vec3 blackbody_rgb(float temperature_k);

// Path of one ray through the surfaces (for tests and the ray-path backend).
struct LightPathPoint {
  vec2 p{};
  bool inside_glass = false;  // segment ending here ran inside glass
};
std::vector<LightPathPoint> trace_light_path(const Light2DScene& scene, vec2 origin, vec2 dir, int max_bounces = 16,
                                             float max_distance = 200.0f);

}  // namespace d3
