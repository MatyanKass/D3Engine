// Headless screenshots. See shot.h.
#include "core/log.h"
#include "runtime/shot.h"

#include "scene/scene.h"

namespace d3 {

namespace {

bool check_size(int width, int height, std::string& error) {
  if (width <= 0 || height <= 0 || width > 8192 || height > 8192) {
    error = "size must be 1..8192 pixels";
    return false;
  }
  return true;
}

}  // namespace

SceneShooter::~SceneShooter() {
  light_.reset();  // GPU light resources live on the renderer's device
  renderer_.shutdown();
}

bool SceneShooter::shoot(const Scene& scene, const std::filesystem::path& asset_root, const ShotOptions& opt,
                         const FrameOptions& frame_options, ShotResult& out, std::string& error) {
  return shoot_frame(
      asset_root, opt,
      [&](Frame2D& frame, ILight2DBackend& light, Renderer2D& renderer) {
        build_scene_frame(scene, frame, light, opt.width, opt.height, &renderer, true, &frame_options);
      },
      out, error);
}

bool SceneShooter::shoot_frame(const std::filesystem::path& asset_root, const ShotOptions& opt, const BuildFn& build,
                               ShotResult& out, std::string& error) {
  if (!check_size(opt.width, opt.height, error)) return false;
  // A new project folder or other device options: start over (textures are cached per asset root).
  if (ready_ && (asset_root != asset_root_ || opt.light != light_name_ || opt.validation != validation_)) {
    light_.reset();
    renderer_.shutdown();
    ready_ = false;
  }
  const std::uint32_t errors_before = Renderer2D::validation_errors();
  // Two attempts: if the device was lost (or the renderer keeps failing), everything
  // built on it is thrown away and created again, then the shot is taken once more.
  for (int attempt = 0;; ++attempt) {
    if (!ready_) {
      if (!renderer_.init_headless(opt.validation, error)) return false;
      renderer_.set_asset_root(asset_root);
      light_ = make_light2d(opt.light, renderer_);
      light_name_ = opt.light;
      asset_root_ = asset_root;
      validation_ = opt.validation;
      ready_ = true;
    }
    out.light_backend = light_->name();
    Frame2D frame;
    build(frame, *light_, renderer_);
    out.light_error = light_->last_error();
    if (renderer_.render_offscreen(frame, opt.width, opt.height, out.rgba)) break;
    const bool restart = renderer_.needs_restart() && attempt == 0;
    if (renderer_.needs_restart()) {  // never keep a dead device around for the next call
      light_.reset();
      renderer_.shutdown();
      ready_ = false;
    }
    if (!restart) {
      error = "offscreen render failed";
      return false;
    }
    Log::warn("shot: the graphics device was lost; starting the renderer again");
  }
  out.width = opt.width;
  out.height = opt.height;
  out.validation_errors = Renderer2D::validation_errors() - errors_before;
  return true;
}

bool render_shot(const std::filesystem::path& project_dir, const ShotOptions& opt, ShotResult& out,
                 std::string& error) {
  if (!check_size(opt.width, opt.height, error)) return false;
  if (opt.steps < 0 || opt.steps > 1000000) {
    error = "steps must be 0..1000000";
    return false;
  }
  World world;
  if (!world.open(project_dir, error)) return false;
  for (int i = 0; i < opt.steps; ++i) world.step();
  for (const ScriptError& e : world.scripts().errors()) out.script_errors.push_back(e.text());

  const std::uint32_t errors_before = Renderer2D::validation_errors();
  SceneShooter shooter;
  FrameOptions fo;
  fo.physics = &world.physics();
  fo.cells = world.sim_cells();
  if (!shooter.shoot(world.scene(), world.project().dir, opt, fo, out, error)) return false;
  out.validation_errors = Renderer2D::validation_errors() - errors_before;  // include device start-up
  return true;
}

}  // namespace d3
