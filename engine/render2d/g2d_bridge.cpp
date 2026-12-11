// The only engine unit that includes d3graphics2d. See g2d_bridge.h.
#include "render2d/g2d_bridge.h"

#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

#include "d3/g2d/renderer2d.h"

namespace kinex_g2d {

namespace {

using namespace d3::g2d;

class Impl final : public Bridge {
 public:
  bool init(d3::gfx::Context& ctx) {
    // Diagnostic: KINEX_G2D_SOLID=absorber (solids swallow light, the workaround before the
    // library's bounce glow), =beams (diffuse solids with the old fan of bounce beams).
    if (const char* e = std::getenv("KINEX_G2D_SOLID")) {
      if (std::strcmp(e, "absorber") == 0) solid_kind_ = Surf::Absorber;
      if (std::strcmp(e, "beams") == 0) bounce_ = Bounce::Beams;
    }
    return gpu_.init(ctx);
  }
  ~Impl() override { gpu_.shutdown(); }

  bool set_scene(const std::vector<Shape>& shapes, const std::vector<Light>& lights) override {
    scene_error_.clear();
    int refused = 0;
    const auto refuse = [&](const char* what, size_t index, const std::string& why) {
      if (refused++ == 0) scene_error_ = std::string(what) + " " + std::to_string(index) + ": " + why;
    };
    try {
      scene_.clear();
      for (size_t si = 0; si < shapes.size(); ++si) {
        const Shape& sh = shapes[si];
        if (sh.xy.size() < 4) continue;
        Material2 m;
        m.albedo = {sh.r, sh.g, sh.b};
        m.roughness = sh.roughness;
        // Solids are diffuse: the library turns a beam hitting them into a soft pool of light
        // (Bounce::Glow, ~0.15 ms at 1080p) instead of a fan of beams over the whole view
        // (docs/perf/2026-12-03.md). KINEX_G2D_SOLID=absorber / =beams for comparisons.
        m.kind = sh.kind == 1 ? Surf::Mirror : sh.kind == 2 ? Surf::Glass : solid_kind_;
        m.ior_d = sh.ior;
        m.abbe = sh.abbe;
        const int mat = scene_.add_material(m);
        if (mat < 0) {
          refuse("light shape", si, scene_.error);
          continue;
        }
        const size_t n = sh.xy.size() / 2;
        if (sh.closed && n >= 3) {
          Polygon2 poly;
          poly.pts.reserve(n);
          for (size_t i = 0; i < n; ++i) poly.pts.push_back({sh.xy[2 * i], sh.xy[2 * i + 1]});
          if (scene_.add_polygon({poly}, mat, sh.bevel, sh.height) < 0) refuse("light shape", si, scene_.error);
        } else {
          for (size_t i = 1; i < n; ++i)
            if (scene_.add_segment({sh.xy[2 * i - 2], sh.xy[2 * i - 1]}, {sh.xy[2 * i], sh.xy[2 * i + 1]}, mat,
                                   0.04f) < 0) {
              refuse("light shape", si, scene_.error);
              break;
            }
        }
      }
      for (size_t li = 0; li < lights.size(); ++li) {
        const Light& l = lights[li];
        Light2 g;
        g.kind = l.kind == 1 ? Light2::Beam : l.kind == 2 ? Light2::Spot : Light2::Point;
        g.pos = {l.px, l.py};
        g.dir = {l.dx, l.dy};
        g.width = l.width;
        g.spread = l.spread;
        g.power = l.power;
        g.temperature_k = l.temperature_k;
        g.spectral = l.spectral;
        g.softness = l.softness;
        if (!scene_.add_light(g)) refuse("light", li, scene_.error);
      }
      // No BVH build here: upload() builds it, or refits the last one when only positions
      // changed (moving bodies).
    } catch (const std::exception& e) {  // e.g. out of memory: no light rather than a crash
      scene_.clear();
      refuse("light scene", 0, e.what());
    }
    if (refused > 1) scene_error_ += " (and " + std::to_string(refused - 1) + " more refused)";
    dirty_ = true;
    update_error();
    return refused == 0;
  }

  bool has_lights() const override { return !scene_.lights.empty(); }

  static Camera2 camera(float cx, float cy, float view_height) {
    Camera2 cam;
    cam.center = {cx, cy};
    cam.height_m = view_height;
    return cam;
  }

  RenderSettings2 settings(int width, int height, bool offline) const {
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
    rs.method = Method::Wedge;  // beam tracing: noise free, a few ms at 1080p
    rs.bounce = bounce_;
    // Diagnostic for comparisons: KINEX_G2D_METHOD=rays (the old per-ray method).
    if (const char* m = std::getenv("KINEX_G2D_METHOD"); m && std::strcmp(m, "rays") == 0) rs.method = Method::Rays;
    return rs;
  }

  // Uploads a changed scene. The library refuses an invalid one (and draws nothing).
  void upload_if_dirty() {
    if (!dirty_) return;
    dirty_ = false;
    upload_error_.clear();
    if (!gpu_.upload(scene_)) upload_error_ = gpu_.last_error().empty() ? "light scene refused" : gpu_.last_error();
    update_error();
  }

  // Validates what render() would refuse, so a refused frame is never sampled.
  bool check_frame(const Camera2& cam, const RenderSettings2& rs) {
    std::string why;
    frame_error_.clear();
    if (!validate_settings(rs, cam, &why)) frame_error_ = "light frame refused: " + why;
    update_error();
    return frame_error_.empty();
  }

  void update_error() {
    error_ = scene_error_;
    for (const std::string* e : {&upload_error_, &frame_error_})
      if (!e->empty()) error_ += (error_.empty() ? "" : "; ") + *e;
  }

  bool render(float cx, float cy, float view_height, int width, int height, bool offline,
              std::vector<std::uint8_t>& rgba, int& out_w, int& out_h) override {
    upload_if_dirty();
    const Camera2 cam = camera(cx, cy, view_height);
    const RenderSettings2 rs = settings(width, height, offline);
    if (!check_frame(cam, rs)) return false;
    if (!gpu_.render_to_rgba8(cam, rs, rgba)) {
      frame_error_ = gpu_.last_error().empty() ? "light render failed" : gpu_.last_error();
      update_error();
      return false;
    }
    out_w = gpu_.width();
    out_h = gpu_.height();
    return true;
  }

  bool record(float cx, float cy, float view_height, int width, int height, VkCommandBuffer cmd,
              VkImageView& view) override {
    upload_if_dirty();
    const Camera2 cam = camera(cx, cy, view_height);
    const RenderSettings2 rs = settings(width, height, false);
    if (!check_frame(cam, rs)) return false;
    gpu_.render(cam, rs, cmd);
    view = gpu_.output().view;
    return view != VK_NULL_HANDLE;
  }

  const std::string& last_error() const override { return error_; }

  double last_gpu_ms() override {
    gpu_.poll_timestamps();
    return gpu_.last_gpu_ms();
  }

  std::vector<std::pair<const char*, double>> gpu_passes() override {
    std::vector<std::pair<const char*, double>> out;
    for (const auto& p : gpu_.pass_times()) out.push_back({p.name, p.ms});
    return out;
  }

 private:
  Renderer2D gpu_;
  Scene2 scene_;
  bool dirty_ = true;
  Surf solid_kind_ = Surf::Diffuse;
  Bounce bounce_ = Bounce::Glow;
  std::string scene_error_, upload_error_, frame_error_, error_;
};

}  // namespace

std::unique_ptr<Bridge> Bridge::create(d3::gfx::Context& ctx) {
  auto b = std::make_unique<Impl>();
  if (!b->init(ctx)) return nullptr;
  return b;
}

}  // namespace kinex_g2d
