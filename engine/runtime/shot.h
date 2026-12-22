// Kinex (D3 Engine) — headless screenshots: render a scene offscreen (no window,
// no swapchain, no SDL). `kinex shot` opens a world, runs N fixed steps and
// shoots once; the MCP `screenshot` tool keeps one SceneShooter (one Vulkan
// device) alive and shoots the live MCP scene through the same code.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "render2d/light2d.h"
#include "render2d/render2d.h"
#include "runtime/world.h"

namespace d3 {

class Scene;

struct ShotOptions {
  int steps = 0;
  int width = 1280;
  int height = 720;
  bool validation = false;  // Vulkan validation layers (if installed)
  std::string light = "g2d";  // "g2d" (D3Graphics 2D light, falls back) or "raypath"
};

struct ShotResult {
  int width = 0, height = 0;
  std::vector<std::uint8_t> rgba;       // top row first
  std::uint32_t validation_errors = 0;  // seen during this shot
  std::vector<std::string> script_errors;
  std::string light_backend;  // what actually rendered the light
  std::string light_error;    // input the light backend refused ("" = none); that light is not drawn
};

// Offscreen renderer + light backend, created on the first shot and reused.
class SceneShooter {
 public:
  SceneShooter() = default;
  ~SceneShooter();
  SceneShooter(const SceneShooter&) = delete;
  SceneShooter& operator=(const SceneShooter&) = delete;

  // Renders `scene` at screenshot quality. asset_root: folder sprite images are
  // resolved in (the project). opt.steps is ignored here.
  bool shoot(const Scene& scene, const std::filesystem::path& asset_root, const ShotOptions& opt,
             const FrameOptions& frame_options, ShotResult& out, std::string& error);
  // Renders a frame made by `build` (offscreen, screenshot quality) with this shooter's
  // renderer and light backend, e.g. a splash frame. Same device handling as shoot().
  using BuildFn = std::function<void(Frame2D& frame, ILight2DBackend& light, Renderer2D& renderer)>;
  bool shoot_frame(const std::filesystem::path& asset_root, const ShotOptions& opt, const BuildFn& build,
                   ShotResult& out, std::string& error);
  Renderer2D& renderer() { return renderer_; }  // for tests

 private:
  Renderer2D renderer_;
  std::unique_ptr<ILight2DBackend> light_;
  std::string light_name_;
  std::filesystem::path asset_root_;
  bool validation_ = false;
  bool ready_ = false;
};

bool render_shot(const std::filesystem::path& project_dir, const ShotOptions& options, ShotResult& out,
                 std::string& error);

}  // namespace d3
