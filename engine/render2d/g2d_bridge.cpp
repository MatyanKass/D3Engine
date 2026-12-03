// The only engine unit that includes d3graphics2d. See g2d_bridge.h.
#include "render2d/g2d_bridge.h"

#include "d3/g2d/renderer2d.h"

namespace kinex_g2d {

namespace {

using namespace d3::g2d;

class Impl final : public Bridge {
 public:
  bool init(d3::gfx::Context& ctx) { return gpu_.init(ctx); }
  ~Impl() override { gpu_.shutdown(); }

  void set_scene(const std::vector<Shape>& shapes, const std::vector<Light>& lights) override {
    scene_.clear();
    for (const Shape& sh : shapes) {
      if (sh.xy.size() < 4) continue;
      Material2 m;
      m.albedo = {sh.r, sh.g, sh.b};
      m.roughness = sh.roughness;
      m.kind = sh.kind == 1 ? Surf::Mirror : sh.kind == 2 ? Surf::Glass : Surf::Diffuse;
      m.ior_d = sh.ior;
      m.abbe = sh.abbe;
      const int mat = scene_.add_material(m);
      const size_t n = sh.xy.size() / 2;
      if (sh.closed && n >= 3) {
        Polygon2 poly;
        for (size_t i = 0; i < n; ++i) poly.pts.push_back({sh.xy[2 * i], sh.xy[2 * i + 1]});
        scene_.add_polygon({poly}, mat, sh.bevel, sh.height);
      } else {
        for (size_t i = 1; i < n; ++i)
          scene_.add_segment({sh.xy[2 * i - 2], sh.xy[2 * i - 1]}, {sh.xy[2 * i], sh.xy[2 * i + 1]}, mat, 0.04f);
      }
    }
    for (const Light& l : lights) {
      Light2 g;
      g.kind = l.kind == 1 ? Light2::Beam : l.kind == 2 ? Light2::Spot : Light2::Point;
      g.pos = {l.px, l.py};
      g.dir = {l.dx, l.dy};
      g.width = l.width;
      g.spread = l.spread;
      g.power = l.power;
      g.temperature_k = l.temperature_k;
      g.spectral = l.spectral;
      scene_.add_light(g);
    }
    scene_.build();
    dirty_ = true;
  }

  bool has_lights() const override { return !scene_.lights.empty(); }

  static Camera2 camera(float cx, float cy, float view_height) {
    Camera2 cam;
    cam.center = {cx, cy};
    cam.height_m = view_height;
    return cam;
  }

  static RenderSettings2 settings(int width, int height, bool offline) {
    RenderSettings2 rs;
    rs.width = width;
    rs.height = height;
    rs.quality = offline ? Quality::Offline : Quality::Realtime;
    rs.rays_per_frame = offline ? (1 << 21) : (1 << 18);
    rs.max_bounces = 12;
    rs.accumulate = false;
    rs.ambient = 0.0f;  // the sprites are the scene; this layer is light only
    rs.seed = 1;
    rs.haze = 0.6f;
    rs.exposure_ev = -0.5f;
    return rs;
  }

  bool render(float cx, float cy, float view_height, int width, int height, bool offline,
              std::vector<std::uint8_t>& rgba, int& out_w, int& out_h) override {
    if (dirty_) {
      gpu_.upload(scene_);
      dirty_ = false;
    }
    if (!gpu_.render_to_rgba8(camera(cx, cy, view_height), settings(width, height, offline), rgba)) return false;
    out_w = gpu_.width();
    out_h = gpu_.height();
    return true;
  }

  bool record(float cx, float cy, float view_height, int width, int height, VkCommandBuffer cmd,
              VkImageView& view) override {
    if (dirty_) {
      gpu_.upload(scene_);
      dirty_ = false;
    }
    gpu_.render(camera(cx, cy, view_height), settings(width, height, false), cmd);
    view = gpu_.output().view;
    return view != VK_NULL_HANDLE;
  }

 private:
  Renderer2D gpu_;
  Scene2 scene_;
  bool dirty_ = true;
};

}  // namespace

std::unique_ptr<Bridge> Bridge::create(d3::gfx::Context& ctx) {
  auto b = std::make_unique<Impl>();
  if (!b->init(ctx)) return nullptr;
  return b;
}

}  // namespace kinex_g2d
