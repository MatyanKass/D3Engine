// `kinex run` (window) and `kinex shot` (headless PNG). Logs go to stderr.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "core/log.h"
#include "audio/audio_runtime.h"
#include "platform/window_sdl.h"
#include "render2d/image_io.h"
#include "render2d/light2d.h"
#include "render2d/render2d.h"
#include "runtime/shot.h"
#include "runtime/sim_pacer.h"
#include "runtime/world.h"
#include "scene/project.h"
#include "splash/splash.h"
#include "splash/splash_draw.h"
#include "ui/ui_draw.h"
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

// Frame timing for `kinex run --report`: mean, p50, p95, max in milliseconds.
struct Timing {
  std::vector<double> ms;
  void add(double v) { ms.push_back(v); }
  std::string line(const char* name) const {
    if (ms.empty()) return std::string(name) + ": no samples";
    std::vector<double> s = ms;
    std::sort(s.begin(), s.end());
    double sum = 0.0;
    for (double v : s) sum += v;
    const auto pct = [&](double p) { return s[std::min(s.size() - 1, static_cast<std::size_t>(p * double(s.size())))]; };
    char buf[200];
    std::snprintf(buf, sizeof buf, "%-8s mean %7.3f ms  p50 %7.3f  p95 %7.3f  max %7.3f  (%zu frames)", name,
                  sum / double(s.size()), pct(0.50), pct(0.95), s.back(), s.size());
    return buf;
  }
};

// The project's splash settings (defaults when absent or invalid).
d3::splash::Settings project_splash(const d3::Project& p) {
  d3::splash::Settings s;
  std::string err;
  if (p.splash.is_object() && !d3::splash::apply_json(p.splash, s, err))
    std::fprintf(stderr, "kinex: splash settings: %s (using the defaults)\n", err.c_str());
  return s;
}

// Busy-waits `ms` milliseconds: the artificial per-step cost of `kinex run --sim-cost-ms` (testing).
void burn_ms(double ms) {
  if (!(ms > 0.0)) return;
  const auto until = std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                                            std::chrono::duration<double, std::milli>(ms));
  while (std::chrono::steady_clock::now() < until) {
  }
}

bool parse_seconds(const char* s, double& out) {
  char* end = nullptr;
  const double v = std::strtod(s, &end);
  if (!end || *end != '\0' || !(v >= 0.0) || v > 60.0) return false;
  out = v;
  return true;
}

// `kinex shot [dir] --splash <style> --time <s>`: one splash frame (project settings if dir is given).
int shot_splash(const std::string& dir, const std::string& style, double t, const std::string& palette, bool demo,
                bool trail, const d3::ShotOptions& opt, const std::string& out) {
  d3::splash::Settings s;
  std::filesystem::path root;
  std::string err;
  if (!dir.empty()) {
    d3::Project p;
    if (!d3::load_project_file(dir, p, err)) return std::fprintf(stderr, "kinex shot: %s\n", err.c_str()), 1;
    s = project_splash(p);
    root = p.dir;
  }
  if (!d3::splash::is_style(style))
    return std::fprintf(stderr, "kinex shot: unknown splash style '%s'\n", style.c_str()), 2;
  s.style = style;
  if (!palette.empty()) {
    if (!d3::splash::find_palette(palette))
      return std::fprintf(stderr, "kinex shot: unknown palette '%s'\n", palette.c_str()), 2;
    s.palette = palette;
  }
  if (demo) s.demo_game = true;
  if (trail) s.trail = true;
  d3::ShotResult r;
  d3::splash::FrameInfo info;
  if (!d3::splash::render_shot(s, t, root, opt, r, err, &info) || !d3::write_png(out, r.rgba, r.width, r.height, err)) {
    std::fprintf(stderr, "kinex shot: %s\n", err.c_str());
    return 1;
  }
  std::fprintf(stderr,
               "kinex shot: splash '%s' at %.3f s, %dx%d -> %s (light: %s, %s, quads: %zu, validation errors: %u)\n",
               style.c_str(), t, r.width, r.height, out.c_str(), r.light_backend.c_str(),
               info.light ? "real light" : "no light / stand-in", info.quads, r.validation_errors);
  if (!info.light_error.empty()) std::fprintf(stderr, "kinex shot: light error: %s\n", info.light_error.c_str());
  return 0;
}

}  // namespace

int cmd_shot(int argc, char** argv) {
  std::string dir, out, splash_style, splash_palette;
  double splash_time = 1.6;
  bool splash_demo = false, splash_trail = false;
  d3::ShotOptions opt;
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    const bool has_value = i + 1 < argc;
    if (a == "--out" && has_value) out = argv[++i];
    else if (a == "--splash" && has_value) splash_style = argv[++i];
    else if (a == "--time" && has_value) {
      if (!parse_seconds(argv[++i], splash_time)) return std::fprintf(stderr, "kinex shot: bad --time (0..60 s)\n"), 2;
    } else if (a == "--palette" && has_value) splash_palette = argv[++i];
    else if (a == "--demo-game") splash_demo = true;
    else if (a == "--trail") splash_trail = true;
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
  if (!splash_style.empty() && !out.empty())
    return shot_splash(dir, splash_style, splash_time, splash_palette, splash_demo, splash_trail, opt, out);
  if (dir.empty() || out.empty()) {
    std::fprintf(stderr,
                 "usage: kinex shot <project_dir> --out x.png [--steps N] [--width W] [--height H] [--light g2d|raypath] "
                 "[--validation]\n"
                 "       kinex shot [project_dir] --splash rise|oled|assemble|prism --time S --out x.png [--palette ID] "
                 "[--demo-game] [--trail] [--width W --height H] [--validation]\n");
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
  if (!r.light_error.empty()) std::fprintf(stderr, "kinex shot: light error: %s\n", r.light_error.c_str());
  return 0;
}

int cmd_run(int argc, char** argv) {
  std::string dir;
  bool validation = false;
  std::string light_name = "g2d";
  int max_frames = 0;  // 0 = until closed
  bool report = false;
  bool vsync = true;
  bool audio = true;
  int win_w = 1280, win_h = 720;
  bool no_splash = false;
  int fps_cap = 0;  // 0 = as fast as present allows (vsync)
  double sim_cost_ms = 0.0;  // testing: artificial wall time added to every fixed step
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--validation") validation = true;
    else if (a == "--no-splash") no_splash = true;
    else if (a == "--fps" && i + 1 < argc) {
      if (!parse_int(argv[++i], fps_cap) || (fps_cap != 0 && (fps_cap < 10 || fps_cap > 1000)))
        return std::fprintf(stderr, "kinex run: bad --fps (30, 60, 120, ... or 0)\n"), 2;
    }
    else if (a == "--report") report = true;
    else if (a == "--sim-cost-ms" && i + 1 < argc) {
      char* end = nullptr;
      sim_cost_ms = std::strtod(argv[++i], &end);
      if (!end || *end != '\0' || !(sim_cost_ms >= 0.0) || sim_cost_ms > 1000.0)
        return std::fprintf(stderr, "kinex run: bad --sim-cost-ms (0..1000)\n"), 2;
    }
    else if (a == "--no-vsync") vsync = false;
    else if (a == "--no-audio") audio = false;
    else if (a == "--width" && i + 1 < argc) {
      if (!parse_int(argv[++i], win_w) || win_w < 64 || win_w > 8192)
        return std::fprintf(stderr, "kinex run: bad --width\n"), 2;
    } else if (a == "--height" && i + 1 < argc) {
      if (!parse_int(argv[++i], win_h) || win_h < 64 || win_h > 8192)
        return std::fprintf(stderr, "kinex run: bad --height\n"), 2;
    }
    else if (a == "--light" && i + 1 < argc) light_name = argv[++i];
    else if (a == "--frames" && i + 1 < argc) {
      if (!parse_int(argv[++i], max_frames)) return std::fprintf(stderr, "kinex run: bad --frames\n"), 2;
    } else if (dir.empty() && !a.starts_with("--")) dir = argv[i];
    else return std::fprintf(stderr, "kinex run: unexpected argument '%s'\n", argv[i]), 2;
  }
  if (dir.empty()) {
    std::fprintf(stderr,
                 "usage: kinex run <project_dir> [--light g2d|raypath] [--validation] [--frames N] [--report] "
                 "[--no-vsync] [--width W] [--height H] [--no-splash] [--fps 30|60|120] [--sim-cost-ms MS]\n");

    return 2;
  }
  d3::World world;
  std::string err;
  if (!world.open(dir, err)) {
    std::fprintf(stderr, "kinex run: %s\n", err.c_str());
    return 1;
  }
  d3::WindowSDL window;
  if (!window.create("Kinex - " + world.project().name, win_w, win_h, err)) {
    std::fprintf(stderr, "kinex run: %s\n", err.c_str());
    return 1;
  }
  if (audio && !world.audio().open_device(err)) d3::Log::warn("kinex run: no sound ({})", err);
  int restarts = 0;
  d3::Renderer2D renderer;
  if (!renderer.init_window(
          window.vulkan_instance_extensions(), [&](VkInstance inst) { return window.create_surface(inst); },
          validation, err)) {
    std::fprintf(stderr, "kinex run: %s\n", err.c_str());
    return 1;
  }
  renderer.set_asset_root(world.project().dir);
  renderer.set_vsync(vsync);
  auto light = d3::make_light2d(light_name, renderer);
  // Fixed steps get a wall-time budget per frame (a share of the frame interval of the --fps target,
  // else the display's refresh rate); what does not fit is dropped: the simulation slows down, the
  // frames stay smooth (runtime/sim_pacer.h, docs/physics.md).
  const double refresh = window.refresh_hz();
  const double target_fps = fps_cap > 0 ? double(fps_cap) : refresh > 0.0 ? refresh : 60.0;
  d3::SimPacer pacer(world.project().physics_hz, d3::sim_step_budget_s(target_fps));
  d3::Log::info("simulation: {:g} Hz, step budget {:.1f} ms per frame ({:.0f} FPS target){}", world.project().physics_hz,
                pacer.budget_s() * 1000.0, target_fps,
                sim_cost_ms > 0 ? std::format(", --sim-cost-ms {:g} (testing)", sim_cost_ms) : std::string());
  double slowed_since = 0.0;  // game time (since the splash) when the current slowdown began
  auto last = std::chrono::steady_clock::now();
  d3::Frame2D frame;
  Timing t_frame, t_build, t_script, t_physics, t_wait, t_pre, t_record, t_cpu, t_gpu, t_gpu_light, t_gpu_g2d;
  constexpr int kWarmup = 10;  // first frames create pipelines/targets; not counted
  using clk = std::chrono::steady_clock;
  const auto ms_since = [](clk::time_point a) {
    return std::chrono::duration<double, std::milli>(clk::now() - a).count();
  };
  int last_w = 0, last_h = 0;
  std::vector<std::pair<std::string, Timing>> t_passes;  // light library passes (GPU ms)
  // "Made with Kinex" plays first (the world is already loaded and waits); player input
  // during it only skips it. Then the game fades in from the splash background.
  const d3::splash::Settings splash_settings = project_splash(world.project());
  std::optional<d3::splash::Player> splash;
  if (!no_splash && splash_settings.enabled) {
    splash.emplace(splash_settings, world.project().dir);
    d3::Log::info("splash: '{}' ({:.2f} s, skippable after {:.1f} s)", splash_settings.style,
                  d3::splash::duration(splash_settings), d3::splash::kSkipAfter);
  } else {
    d3::Log::info("splash: off ({})", no_splash ? "--no-splash" : "\"enabled\": false");
  }
  double since_splash = splash ? 0.0 : 1e9;
  d3::Frame2D splash_frame;
  const auto period = fps_cap > 0 ? std::chrono::duration_cast<clk::duration>(std::chrono::duration<double>(1.0 / fps_cap))
                                  : clk::duration::zero();
  auto next_frame = clk::now();
  for (int n = 0; max_frames == 0 || n < max_frames; ++n) {
    const auto t0 = clk::now();
    if (window.poll().quit) break;
    if (splash) {
      for (const d3::InputEvent& ie : window.take_input_events()) splash->on_input(ie);
    } else {  // Player input -> the world's input queue (applied at the next fixed step).
      int vw = 0, vh = 0;
      window.drawable_size(vw, vh);
      if (vw > 0 && vh > 0 && (vw != world.input().viewport_width() || vh != world.input().viewport_height())) {
        d3::InputEvent ve;
        ve.type = d3::InputEvent::Type::Viewport;
        ve.x = float(vw);
        ve.y = float(vh);
        world.input().push_live(ve);
      }
      for (const d3::InputEvent& ie : window.take_input_events()) world.input().push_live(ie);
    }
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::chrono::duration<double>(now - last).count();
    last = now;
    double script_ms = 0, physics_ms = 0;
    if (splash) {
      splash->advance(dt);
      if (splash->done()) {
        d3::Log::info("splash: {} at {:.2f} s, the game starts", splash->skipping() ? "skipped" : "ended",
                      splash->time());
        splash.reset();
        since_splash = 0.0;
      }
    } else {
      since_splash += dt;
    }
    if (!splash) {  // fixed steps within the frame's budget (runtime/sim_pacer.h)
      const bool was_slowed = pacer.slowed();
      pacer.begin_frame(dt);
      const auto ts = clk::now();
      int ran = 0;
      while (pacer.may_step(ran, ms_since(ts) / 1000.0)) {
        world.step();
        burn_ms(sim_cost_ms);
        script_ms += world.step_timing().script_ms;
        physics_ms += world.step_timing().physics_ms;
        ++ran;
      }
      if (pacer.end_frame(ran)) {
        slowed_since = since_splash;
        d3::Log::info("simulation slowed down: {:.0f}% of real time over the last {:.1f} s (step budget {:.1f} ms "
                      "per frame); the frames stay smooth, the notice is shown",
                      pacer.window_ratio() * 100.0, d3::SimPacer::kWindowS, pacer.budget_s() * 1000.0);
      } else if (was_slowed && !pacer.slowed()) {
        d3::Log::info("simulation back at full speed after {:.1f} s", since_splash - slowed_since);
      }
    }
    int w = 0, h = 0;
    window.drawable_size(w, h);
    const auto tb = clk::now();
    d3::Frame2D* shown = &frame;
    if (splash) {
      splash_frame.sprites.clear();
      splash_frame.ui.clear();
      if (w > 0 && h > 0) splash->build(splash_frame, light.get(), &renderer, w, h);
      shown = &splash_frame;
    } else if (w > 0 && h > 0) {
      world.build_frame(frame, *light, w, h, &renderer, false);
      d3::splash::append_game_fade_in(splash_settings, since_splash, w, h, frame);
      if (pacer.slowed()) d3::append_sim_slowed_overlay(frame, w, h);  // top-right, over the game
    }
    const double build_ms = ms_since(tb);
    const auto r = renderer.present(*shown, w, h);
    if (period > clk::duration::zero()) {  // --fps: pace frames (30/60/120); animations are time-based
      next_frame += period;
      const auto now2 = clk::now();
      if (next_frame < now2 - period) next_frame = now2;  // fell behind: do not try to catch up
      std::this_thread::sleep_until(next_frame);
    }

    if (report && n >= kWarmup && r == d3::Renderer2D::PresentResult::Ok) {
      const double frame_ms = ms_since(t0);
      const d3::Renderer2D::FrameStats& fs = renderer.frame_stats();
      t_build.add(build_ms);
      t_frame.add(frame_ms);
      t_script.add(script_ms);
      t_physics.add(physics_ms);
      t_wait.add(fs.cpu_wait_ms);
      t_pre.add(fs.cpu_pre_ms);
      t_record.add(fs.cpu_record_ms);
      t_cpu.add(frame_ms - fs.cpu_wait_ms);  // everything but waiting for the GPU / swapchain image
      if (fs.gpu_ms > 0) {
        t_gpu.add(fs.gpu_ms);
        t_gpu_light.add(fs.gpu_pre_ms);
      }
      if (const double g = light->gpu_ms(); g > 0) {
        t_gpu_g2d.add(g);
        for (const auto& [name, ms] : light->gpu_passes()) {
          auto it = std::find_if(t_passes.begin(), t_passes.end(), [&](const auto& p) { return p.first == name; });
          if (it == t_passes.end()) it = t_passes.insert(t_passes.end(), {name, Timing{}});
          it->second.add(ms);
        }
      }
      last_w = w;
      last_h = h;
    }
    if (r == d3::Renderer2D::PresentResult::Skipped) std::this_thread::sleep_for(std::chrono::milliseconds(16));  // minimized
    if (r == d3::Renderer2D::PresentResult::Error) {
      if (!renderer.needs_restart()) continue;  // one dropped frame
      // Only the window surface is gone (Android: the app went to the background): rebuild the
      // renderer on the new surface once the window is visible again; this is not a failure.
      const bool surface_only = renderer.surface_lost();
      if (surface_only) {
        if (window.poll().quit) break;
        if (window.minimized()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(16));
          continue;
        }
      }
      // The device is gone (driver update, GPU reset, laptop switching GPUs): build the
      // renderer and everything on it again and go on. Give up after a few tries.
      if (!surface_only && ++restarts > 3) {
        std::fprintf(stderr, "kinex run: the graphics device keeps failing\n");
        return 1;
      }
      std::fprintf(stderr, "kinex run: %s, restarting the renderer (%d)\n",
                   surface_only ? "window surface lost" : "graphics device lost", restarts);
      light.reset();
      renderer.shutdown();
      if (!renderer.init_window(
              window.vulkan_instance_extensions(), [&](VkInstance inst) { return window.create_surface(inst); },
              validation, err)) {
        std::fprintf(stderr, "kinex run: %s\n", err.c_str());
        return 1;
      }
      renderer.set_asset_root(world.project().dir);
      renderer.set_vsync(vsync);
      light = d3::make_light2d(light_name, renderer);
    }
  }
  if (report) {
    // build = scene -> sprites + light (the light backend's CPU/GPU work happens here or in present).
    std::fprintf(stderr, "kinex run --report: light %s, %dx%d, present mode %s, first %d frames skipped\n",
                 light->name(), last_w, last_h, renderer.present_mode_name(), kWarmup);
    std::fprintf(stderr, "  %s\n  CPU per frame (cpu = frame - wait):\n", t_frame.line("frame").c_str());
    const std::pair<const Timing*, const char*> cpu_rows[] = {{&t_cpu, "cpu"},     {&t_script, "script"},
                                                              {&t_physics, "physics"}, {&t_build, "build"},
                                                              {&t_pre, "light"},   {&t_record, "record"},
                                                              {&t_wait, "wait"}};
    for (const auto& [t, name] : cpu_rows) std::fprintf(stderr, "    %s\n", t->line(name).c_str());
    std::fprintf(stderr, "  GPU (timestamps):\n    %s\n    %s\n    %s\n", t_gpu.line("frame").c_str(),
                 t_gpu_light.line("light").c_str(), t_gpu_g2d.line("g2d").c_str());
    for (const auto& [name, t] : t_passes) std::fprintf(stderr, "      %s\n", t.line(name.c_str()).c_str());
    std::fprintf(stderr,
                 "  build = scene -> sprites + light scene; light = recording the light pass; record = sprite pass,"
                 " blit, submit, present; wait = previous frame's fence + acquire\n");
    const d3::SimPacer::Totals& st = pacer.totals();
    const std::string cost = sim_cost_ms > 0 ? std::format(", --sim-cost-ms {:g}", sim_cost_ms) : std::string();
    std::fprintf(stderr,
                 "  simulation: slowed in %.1f%% of game frames, effective speed %.1f%% of real time (%llu steps in "
                 "%.2f s, %.2f s dropped; step budget %.1f ms per frame at %.0f FPS%s)\n",
                 st.slowed_share() * 100.0, st.speed() * 100.0, static_cast<unsigned long long>(st.steps), st.real_s,
                 st.dropped_s, pacer.budget_s() * 1000.0, target_fps, cost.c_str());
    if (const std::string le = light->last_error(); !le.empty())
      std::fprintf(stderr, "  light error: %s\n", le.c_str());
  }
  light.reset();  // before the device goes away
  renderer.shutdown();
  return 0;
}

}  // namespace kinex_cli
