// Kinex (D3 Engine) — drawing and playing the "Made with Kinex" splash.
//
// Every style is a pure function of time: build_frame(settings, t) gives the same quads for
// the same t on every run and at any frame rate (30/60/120 FPS only change how often it is
// sampled). Everything is screen-space UI quads (SDF text, rects, particles) in
// Frame2D::ui; the "prism" style adds the d3graphics2d light (real time) as one
// additive quad. The OLED trail replays the timeline a few milliseconds late in the
// accent colour behind the text, like the prototype's ghost layers.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "input/input.h"
#include "render2d/light2d.h"
#include "render2d/render2d.h"
#include "runtime/shot.h"
#include "splash/splash.h"

namespace d3::splash {

struct FrameInfo {
  std::size_t quads = 0;       // UI quads appended
  bool light = false;          // the d3graphics2d light was drawn (prism)
  std::string light_error;     // what the light backend refused ("" = nothing)
  bool demo_line = false;      // the demo-game line is visible in this frame
};

// Appends the splash at time `t` (s) to `frame`: sets frame.clear to the background and
// adds UI quads. light/renderer: for the prism style's real light (nullptr = a drawn
// stand-in); offline = screenshot quality. master 0..1 fades everything to the background
// (skip). project_root resolves a project font (settings.font).
FrameInfo build_frame(const Settings& s, double t, int width, int height, Frame2D& frame,
                      ILight2DBackend* light = nullptr, Renderer2D* renderer = nullptr, bool offline = false,
                      const std::filesystem::path& project_root = {}, float master = 1.0f);

// Headless PNG of the splash at time t (kinex shot --splash, MCP screenshot, tests) with a
// shooter that is reused across calls (one Vulkan device).
bool shoot(SceneShooter& shooter, const Settings& s, double t, const std::filesystem::path& project_root,
           const ShotOptions& opt, ShotResult& out, std::string& error, FrameInfo* info = nullptr);
// Same with a fresh shooter (validation errors include the device start-up).
bool render_shot(const Settings& s, double t, const std::filesystem::path& project_root, const ShotOptions& opt,
                 ShotResult& out, std::string& error, FrameInfo* info = nullptr);

// The game's first frames after the splash: a background-coloured veil over `frame`
// fading out over kGameFadeIn seconds (no hard cut). since_end: seconds since the splash ended.
void append_game_fade_in(const Settings& s, double since_end, int width, int height, Frame2D& frame);

// Plays the splash in real time: time, skip by input after kSkipAfter (any key, mouse
// button, touch or gamepad button), a smooth fade on skip, done.
class Player {
 public:
  explicit Player(Settings s, std::filesystem::path project_root = {});
  // Advances by dt seconds of real time. Long stalls (window drag, first-frame pipeline
  // creation) advance at most kMaxStep, so the animation never jumps.
  static constexpr double kMaxStep = 1.0 / 20.0;
  void advance(double dt);
  // True if this event started the skip.
  bool on_input(const InputEvent& e);
  void skip();  // as if the player pressed a key (ignored before kSkipAfter)

  double time() const { return t_; }
  bool skipping() const { return skip_at_ >= 0.0; }
  bool done() const;
  float master() const;  // 1, or the skip fade
  const Settings& settings() const { return s_; }

  FrameInfo build(Frame2D& frame, ILight2DBackend* light, Renderer2D* renderer, int width, int height,
                  bool offline = false) const;

 private:
  Settings s_;
  std::filesystem::path root_;
  double t_ = 0.0;
  double skip_at_ = -1.0;
};

// Is this input a "skip" press (key/mouse/touch/pad button going down)?
bool is_skip_input(const InputEvent& e);

}  // namespace d3::splash
