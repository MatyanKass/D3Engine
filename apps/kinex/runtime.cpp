// `kinex run` (window) and `kinex shot` (headless PNG). Logs go to stderr.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <thread>

#include "core/clock.h"
#include "core/log.h"
#include "platform/window_sdl.h"
#include "render2d/image_io.h"
#include "render2d/light2d.h"
#include "render2d/render2d.h"
#include "runtime/shot.h"
#include "runtime/world.h"
#include "subcommands.h"

namespace kinex_cli {

namespace {

bool parse_int(const char* s, int& out) {
  char* end = nullptr;
  const long v = std::strtol(s, &end, 10);
  if (!end || *end != '\0' || v < 0 || v > 100000000) return false;
  out = static_cast<int>(v);
  return true;
}

}  // namespace

int cmd_shot(int argc, char** argv) {
  std::string dir, out;
  d3::ShotOptions opt;
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    const bool has_value = i + 1 < argc;
    if (a == "--out" && has_value) out = argv[++i];
    else if (a == "--steps" && has_value) {
      if (!parse_int(argv[++i], opt.steps)) return std::fprintf(stderr, "kinex shot: bad --steps\n"), 2;
    } else if (a == "--width" && has_value) {
      if (!parse_int(argv[++i], opt.width)) return std::fprintf(stderr, "kinex shot: bad --width\n"), 2;
    } else if (a == "--height" && has_value) {
      if (!parse_int(argv[++i], opt.height)) return std::fprintf(stderr, "kinex shot: bad --height\n"), 2;
    } else if (a == "--light" && has_value) {
      opt.light = argv[++i];
    } else if (a == "--validation") opt.validation = true;
    else if (dir.empty() && !a.starts_with("--")) dir = argv[i];
    else return std::fprintf(stderr, "kinex shot: unexpected argument '%s'\n", argv[i]), 2;
  }
  if (dir.empty() || out.empty()) {
    std::fprintf(stderr, "usage: kinex shot <project_dir> --out x.png [--steps N] [--width W] [--height H] [--light g2d|raypath] [--validation]\n");
    return 2;
  }
  d3::ShotResult r;
  std::string err;
  if (!d3::render_shot(dir, opt, r, err)) {
    std::fprintf(stderr, "kinex shot: %s\n", err.c_str());
    return 1;
  }
  if (!d3::write_png(out, r.rgba, r.width, r.height, err)) {
    std::fprintf(stderr, "kinex shot: %s\n", err.c_str());
    return 1;
  }
  std::fprintf(stderr, "kinex shot: %dx%d after %d steps -> %s (light: %s, script errors: %zu, validation errors: %u)\n",
               r.width, r.height, opt.steps, out.c_str(), r.light_backend.c_str(), r.script_errors.size(),
               r.validation_errors);
  return 0;
}

int cmd_run(int argc, char** argv) {
  std::string dir;
  bool validation = false;
  std::string light_name = "g2d";
  int max_frames = 0;  // 0 = until closed
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--validation") validation = true;
    else if (a == "--light" && i + 1 < argc) light_name = argv[++i];
    else if (a == "--frames" && i + 1 < argc) {
      if (!parse_int(argv[++i], max_frames)) return std::fprintf(stderr, "kinex run: bad --frames\n"), 2;
    } else if (dir.empty() && !a.starts_with("--")) dir = argv[i];
    else return std::fprintf(stderr, "kinex run: unexpected argument '%s'\n", argv[i]), 2;
  }
  if (dir.empty()) {
    std::fprintf(stderr, "usage: kinex run <project_dir> [--validation] [--frames N]\n");
    return 2;
  }
  d3::World world;
  std::string err;
  if (!world.open(dir, err)) {
    std::fprintf(stderr, "kinex run: %s\n", err.c_str());
    return 1;
  }
  d3::WindowSDL window;
  if (!window.create("Kinex - " + world.project().name, 1280, 720, err)) {
    std::fprintf(stderr, "kinex run: %s\n", err.c_str());
    return 1;
  }
  d3::Renderer2D renderer;
  if (!renderer.init_window(
          window.vulkan_instance_extensions(), [&](VkInstance inst) { return window.create_surface(inst); },
          validation, err)) {
    std::fprintf(stderr, "kinex run: %s\n", err.c_str());
    return 1;
  }
  renderer.set_asset_root(world.project().dir);
  auto light = d3::make_light2d(light_name, renderer);
  d3::FixedClock clock(world.project().physics_hz);
  auto last = std::chrono::steady_clock::now();
  d3::Frame2D frame;
  for (int n = 0; max_frames == 0 || n < max_frames; ++n) {
    if (window.poll().quit) break;
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::chrono::duration<double>(now - last).count();
    last = now;
    for (int s = clock.steps_for(dt); s > 0; --s) world.step();
    int w = 0, h = 0;
    window.drawable_size(w, h);
    if (w > 0 && h > 0) world.build_frame(frame, *light, w, h, &renderer, false);
    const auto r = renderer.present(frame, w, h);
    if (r == d3::Renderer2D::PresentResult::Skipped) std::this_thread::sleep_for(std::chrono::milliseconds(16));  // minimized
    if (r == d3::Renderer2D::PresentResult::Error) {
      std::fprintf(stderr, "kinex run: presentation failed\n");
      return 1;
    }
  }
  light.reset();  // before the device goes away
  renderer.shutdown();
  return 0;
}

}  // namespace kinex_cli
