// D3Graphics 2D light (d3graphics2d) as an ILight2DBackend: the scene's lights
// and surfaces go to the GPU light transport on the renderer's own Vulkan
// device, and its image is drawn additively over the sprites as one full-view
// quad. Real time: the light pass is recorded into the renderer's frame and the
// quad samples the light image in place (no readback); the scene is re-uploaded
// only when lights/surfaces change, and that upload is recorded into the same
// frame (changed bytes only, no waiting). Screenshots (offline) render at higher
// quality and read the image back. Camera rotation is not supported by
// d3graphics2d yet (the light image is axis-aligned). Solids are diffuse (a soft
// glow where light hits them; see g2d_bridge.cpp), mirrors and glass reflect/refract.
#include "core/log.h"
#include "render2d/g2d_bridge.h"
#include "render2d/light2d.h"

namespace d3 {

namespace {

constexpr const char* kTextureKey = "light:g2d";

class G2DLight final : public ILight2DBackend {
 public:
  const char* name() const override { return "d3graphics2d"; }

  ~G2DLight() override {
    if (renderer_) renderer_->set_pre_pass(kTextureKey, nullptr);  // never run a pass of a dead backend
  }

  bool init_gpu(Renderer2D& renderer) override {
    if (!renderer.ready()) return false;
    bridge_ = kinex_g2d::Bridge::create(renderer.context());
    if (!bridge_) Log::warn("light2d: d3graphics2d renderer failed to start");
    renderer_ = bridge_ ? &renderer : nullptr;
    return bridge_ != nullptr;
  }

  void set_scene(const Light2DScene& ls) override {
    if (!bridge_) return;
    std::vector<kinex_g2d::Shape> shapes;
    for (const LightShape2& sh : ls.shapes) {
      kinex_g2d::Shape s;
      s.kind = sh.kind == LightSurface2::Mirror ? 1 : sh.kind == LightSurface2::Glass ? 2 : 0;
      for (vec2 p : sh.pts) {
        s.xy.push_back(p.x);
        s.xy.push_back(p.y);
      }
      s.closed = sh.closed;
      s.ior = sh.ior;
      s.abbe = sh.abbe;
      s.roughness = sh.roughness;
      s.bevel = sh.bevel;
      s.height = sh.height;
      s.r = sh.tint.x;
      s.g = sh.tint.y;
      s.b = sh.tint.z;
      shapes.push_back(std::move(s));
    }
    std::vector<kinex_g2d::Light> lights;
    for (const LightSource2& l : ls.lights) {
      kinex_g2d::Light g;
      g.kind = l.kind == LightSource2::Beam ? 1 : l.kind == LightSource2::Spot ? 2 : 0;
      g.px = l.pos.x;
      g.py = l.pos.y;
      g.dx = l.dir.x;
      g.dy = l.dir.y;
      g.width = l.width;
      g.spread = l.spread;
      g.power = l.power;
      g.temperature_k = l.temperature_k;
      g.spectral = l.spectral;
      g.softness = l.softness;
      lights.push_back(g);
    }
    if (have_scene_ && shapes == last_shapes_ && lights == last_lights_) return;  // nothing to re-upload
    bridge_->set_scene(shapes, lights);
    last_shapes_ = std::move(shapes);
    last_lights_ = std::move(lights);
    have_scene_ = true;
    log_error();
  }

  std::string last_error() const override { return bridge_ ? bridge_->last_error() : std::string(); }
  double gpu_ms() override { return bridge_ ? bridge_->last_gpu_ms() : 0.0; }
  std::vector<std::pair<std::string, double>> gpu_passes() override {
    std::vector<std::pair<std::string, double>> out;
    if (bridge_)
      for (const auto& [n, ms] : bridge_->gpu_passes()) out.push_back({n ? n : "?", ms});
    return out;
  }

  void render(LightFrame& f) override {
    log_error();  // also what the previous frame's recorded pass refused
    if (!bridge_ || !f.renderer || !f.overlay || f.width <= 0 || f.height <= 0 || !bridge_->has_lights()) return;
    if (f.offline) {
      int w = 0, h = 0;
      if (!bridge_->render(f.view.center.x, f.view.center.y, f.view.view_height, f.width, f.height, true, rgba_, w,
                           h)) {
        log_error();
        return;
      }
      if (!f.renderer->set_texture_rgba(kTextureKey, w, h, rgba_)) return;
    } else {
      // Recorded into the renderer's next frame; the quad below samples the light image there.
      Renderer2D* r = f.renderer;
      kinex_g2d::Bridge* b = bridge_.get();
      const float cx = f.view.center.x, cy = f.view.center.y, vh = f.view.view_height;
      const int w = f.width, h = f.height;
      r->set_pre_pass(kTextureKey, [r, b, cx, cy, vh, w, h](VkCommandBuffer cmd) {
        VkImageView view = VK_NULL_HANDLE;
        if (b->record(cx, cy, vh, w, h, cmd, view) && r->set_texture_view(kTextureKey, view, VK_IMAGE_LAYOUT_GENERAL))
          return;
        static const std::vector<std::uint8_t> kNone{0, 0, 0, 0};  // additive black: no light, no white flash
        r->set_texture_rgba(kTextureKey, 1, 1, kNone);
      });
    }
    SpriteDraw s;
    s.pos = f.view.center;
    s.size = {f.view.view_height * float(f.width) / float(f.height), f.view.view_height};
    s.image = kTextureKey;
    s.blend = Blend2D::Add;
    s.layer = f.layer;
    f.overlay->push_back(s);
  }

 private:
  // Library refusals become engine errors in the log, once per distinct message.
  void log_error() {
    if (!bridge_) return;
    const std::string& e = bridge_->last_error();
    if (e == logged_) return;
    logged_ = e;
    if (!e.empty()) Log::error("light2d: {}", e);
  }

  std::unique_ptr<kinex_g2d::Bridge> bridge_;
  std::string logged_;
  Renderer2D* renderer_ = nullptr;
  std::vector<std::uint8_t> rgba_;
  std::vector<kinex_g2d::Shape> last_shapes_;
  std::vector<kinex_g2d::Light> last_lights_;
  bool have_scene_ = false;
};

}  // namespace

std::unique_ptr<ILight2DBackend> make_light2d_g2d() { return std::make_unique<G2DLight>(); }

}  // namespace d3
