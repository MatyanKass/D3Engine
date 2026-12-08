// Kinex (D3 Engine) — 2D+ light, CPU reference (spec 4.15, plan 2026-12-08, stage C1).
//
// The picture is 2D, the light is 3D: every layer is a slab at depth z with a
// thickness, every pixel of a layer carries a "light map" (how much light it lets
// through and where inside the slab it sits), and lights have a depth of their
// own. A ray from a light to a point of a receiving layer is marched through
// every slab it crosses; walls stop it, openings let it pass, glass tints it.
//
// This is the exact-but-slow reference the GPU path will be compared against,
// and the baseline for CPU timings. It depends on nothing but the engine core:
// no scene, no renderer, no GPU. View only: results never feed the simulation.
//
// Conventions: meters; X right, Y up; Z = depth, larger = farther from the camera.
// Rasters: row 0 is the top (max Y). Colors are linear RGB.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace d3::light2p {

struct Rgb {
  float r = 0.0f, g = 0.0f, b = 0.0f;
};

// How a layer takes part in the scene's global shadows (layer property `shadows`).
enum class ShadowMode {
  CastReceive,  // blocks light and shows shadows of others (default)
  Cast,         // blocks light, shows no shadows itself
  Receive,      // shows shadows, lets light pass
  None,         // light passes through completely, no shadows on it
};
const char* shadow_mode_name(ShadowMode m);
bool parse_shadow_mode(const std::string& s, ShadowMode& out);

// One layer of a 2D+ scene, rasterized. All layers of a stack share the world
// rectangle and the resolution.
struct Layer {
  std::string name;
  float z = 0.0f;          // m, depth of the layer's middle plane
  float thickness = 0.0f;  // m, the slab is [z - thickness/2, z + thickness/2]

  // Sublayer `light`.
  bool lit = true;      // false: drawn with its own colors, light ignored
  float facing = 0.5f;  // 0 = brightness ignores the angle of light, 1 = full Lambert against the layer plane

  // Sublayer `shadows`.
  ShadowMode shadows = ShadowMode::CastReceive;
  float shadow_opacity = 1.0f;   // 0..1, how strongly this layer blocks
  Rgb shadow_tint{};             // color the blocked light turns into (black = plain shadow)
  float shadow_softness = 1.0f;  // multiplies the light size when this layer receives
  float skin = 0.3f;             // m, how deep in-layer light enters this layer's own solid pixels
  std::vector<int> casts_onto;   // receiver layer indices; empty = every layer
  int proxy = -1;                // layer index that casts shadows instead of this one; -1 = itself

  // Rasters, width*height each (see LayerStack).
  std::vector<float> albedo;    // RGBA, 4 per pixel; alpha 0 = nothing drawn there
  std::vector<float> transmit;  // RGB, 3 per pixel: light let through. 1 = empty, 0 = solid, colored = glass
  std::vector<float> depth;     // 2 per pixel: near, far in 0..1 across the slab; empty = whole slab (0..1)
};

enum class LightKind { Point, Spot, Directional };

struct Light {
  LightKind kind = LightKind::Point;
  float x = 0.0f, y = 0.0f, z = 0.0f;  // m; ignored for Directional
  // Direction the light travels (Spot, Directional); need not be normalized.
  float dx = 0.0f, dy = -1.0f, dz = 0.0f;
  Rgb color{1.0f, 1.0f, 1.0f};
  float power = 10.0f;        // Point/Spot: irradiance at 1 m; Directional: irradiance
  float radius = 0.05f;       // m, size of the source: bigger = softer shadows. Directional: tangent of the angular radius
  float cone = 0.6f;          // rad, Spot half-angle
  float cone_soft = 0.15f;    // rad, Spot edge falloff
  bool casts_shadows = true;
  std::vector<int> layers;    // layers this light affects; empty = all
};

struct LayerStack {
  int width = 0, height = 0;                   // pixels
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;        // world rectangle, x0 < x1, y0 < y1
  std::vector<Layer> layers;                   // any order; index = layer id for casts_onto/proxy/Light::layers
  std::vector<Light> lights;
  bool lighting = true;                        // scene.lighting: false = light is not processed at all
  Rgb ambient{0.03f, 0.03f, 0.04f};

  // Allocates the rasters of a new empty layer (transparent, light passes) and returns its index.
  int add_layer(const std::string& name, float z, float thickness);
  float pixel_size() const { return (x1 - x0) / static_cast<float>(width); }
  // "" if the stack can be rendered, otherwise what is wrong (sizes, NaN, bad indices, proxy cycles).
  std::string validate() const;
};

// Painting helpers (world coordinates). `transmit` = light let through by the painted pixels.
void fill_rect(LayerStack& s, int layer, float ax, float ay, float bx, float by, Rgb albedo, Rgb transmit = {},
               float alpha = 1.0f, float depth_near = 0.0f, float depth_far = 1.0f);
void fill_circle(LayerStack& s, int layer, float cx, float cy, float radius, Rgb albedo, Rgb transmit = {},
                 float alpha = 1.0f);
// Makes an opening: pixels become empty for light (transmit 1) and, if `erase`, invisible too.
void cut_rect(LayerStack& s, int layer, float ax, float ay, float bx, float by, bool erase = true);

struct Quality {
  int light_samples = 4;   // points on the source per pixel: 1 = hard shadows, 4, 16 = softer
  int max_steps = 256;     // cap of marching steps inside one slab
  int threads = 1;         // rows are split between threads; the result does not depend on it
  float step_px = 1.0f;    // marching step in pixels of the layer
};
Quality quality_fast();     // 1 sample
Quality quality_default();  // 4 samples
Quality quality_offline();  // 16 samples, half-pixel steps

struct Stats {
  double ms = 0.0;               // wall time of the call
  std::uint64_t pixels = 0;      // lit pixels computed
  std::uint64_t rays = 0;        // light-to-pixel rays marched
  std::uint64_t steps = 0;       // texture lookups inside slabs
};

// Light let through from light `li` (sample point lx,ly,lz) to the point (px,py,pz)
// seen as a point of layer `receiver`. The building block of everything else.
Rgb transmittance(const LayerStack& s, int receiver, float px, float py, float pz, float lx, float ly, float lz,
                  const Quality& q, std::uint64_t* steps = nullptr);

// Irradiance (RGB, 3 floats per pixel) falling on layer `receiver`; zero where the layer draws nothing.
std::vector<float> light_layer(const LayerStack& s, int receiver, const Quality& q, Stats* stats = nullptr);

// The final picture: every layer lit and drawn far to near. RGBA8, sRGB, width*height*4.
std::vector<std::uint8_t> render(const LayerStack& s, const Quality& q, Stats* stats = nullptr);

// FNV-1a of a byte buffer (for determinism checks of renders).
std::uint64_t hash_bytes(const std::vector<std::uint8_t>& bytes);

// Minimal PNG writer (RGBA8, no compression, no dependencies).
bool write_png(const std::string& path, const std::vector<std::uint8_t>& rgba, int width, int height,
               std::string& error);

// The reference scene from the owner's example: a building in cross-section made of
// three layers (back wall / cut walls with a window / foreground), a lamp inside,
// a backdrop outside and a low sun. `scale` multiplies the 16x9 m frame's 160x90 pixels.
LayerStack demo_building(int scale = 8);

}  // namespace d3::light2p
