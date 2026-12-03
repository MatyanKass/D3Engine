// D3Graphics 2D light (d3graphics2d) as an ILight2DBackend: the scene's lights
// and surfaces go to the GPU light transport on the renderer's own Vulkan
// device, and its image is drawn additively over the sprites as one full-view
// quad. Camera rotation is not supported by d3graphics2d yet (the light image
// is axis-aligned).
#include "core/log.h"
#include "render2d/g2d_bridge.h"
#include "render2d/light2d.h"

namespace d3 {

namespace {

constexpr const char* kTextureKey = "light:g2d";

class G2DLight final : public ILight2DBackend {
 public:
  const char* name() const override { return "d3graphics2d"; }

  bool init_gpu(Renderer2D& renderer) override {
    if (!renderer.ready()) return false;
    bridge_ = kinex_g2d::Bridge::create(renderer.context());
    if (!bridge_) Log::warn("light2d: d3graphics2d renderer failed to start");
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
      lights.push_back(g);
    }
    bridge_->set_scene(shapes, lights);
  }

  void render(LightFrame& f) override {
    if (!bridge_ || !f.renderer || !f.overlay || f.width <= 0 || f.height <= 0 || !bridge_->has_lights()) return;
    int w = 0, h = 0;
    if (!bridge_->render(f.view.center.x, f.view.center.y, f.view.view_height, f.width, f.height, f.offline, rgba_, w,
                         h))
      return;
    if (!f.renderer->set_texture_rgba(kTextureKey, w, h, rgba_)) return;
    SpriteDraw s;
    s.pos = f.view.center;
    s.size = {f.view.view_height * float(f.width) / float(f.height), f.view.view_height};
    s.image = kTextureKey;
    s.blend = Blend2D::Add;
    s.layer = f.layer;
    f.overlay->push_back(s);
  }

 private:
  std::unique_ptr<kinex_g2d::Bridge> bridge_;
  std::vector<std::uint8_t> rgba_;
};

}  // namespace

std::unique_ptr<ILight2DBackend> make_light2d_g2d() { return std::make_unique<G2DLight>(); }

}  // namespace d3
