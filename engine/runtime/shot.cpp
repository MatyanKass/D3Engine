// Headless screenshot. See shot.h.
#include "runtime/shot.h"

#include "render2d/light2d.h"
#include "render2d/render2d.h"
#include "runtime/world.h"

namespace d3 {

bool render_shot(const std::filesystem::path& project_dir, const ShotOptions& opt, ShotResult& out,
                 std::string& error) {
  if (opt.width <= 0 || opt.height <= 0 || opt.width > 8192 || opt.height > 8192) {
    error = "size must be 1..8192 pixels";
    return false;
  }
  if (opt.steps < 0 || opt.steps > 1000000) {
    error = "steps must be 0..1000000";
    return false;
  }
  World world;
  if (!world.open(project_dir, error)) return false;
  for (int i = 0; i < opt.steps; ++i) world.step();
  for (const ScriptError& e : world.scripts().errors()) out.script_errors.push_back(e.text());

  const std::uint32_t errors_before = Renderer2D::validation_errors();
  Renderer2D renderer;
  if (!renderer.init_headless(opt.validation, error)) return false;
  renderer.set_asset_root(world.project().dir);
  auto light = make_light2d(opt.light, renderer);
  out.light_backend = light->name();
  Frame2D frame;
  world.build_frame(frame, *light, opt.width, opt.height, &renderer, true);
  const bool ok = renderer.render_offscreen(frame, opt.width, opt.height, out.rgba);
  light.reset();  // GPU light resources live on the renderer's device
  renderer.shutdown();
  if (!ok) {
    error = "offscreen render failed";
    return false;
  }
  out.width = opt.width;
  out.height = opt.height;
  out.validation_errors = Renderer2D::validation_errors() - errors_before;
  return true;
}

}  // namespace d3
