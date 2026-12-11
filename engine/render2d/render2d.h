// Kinex (D3 Engine) — Vulkan 2D renderer: batched sprite quads with a 2D camera
// and draw layers; the same frame renders offscreen (headless screenshots, no
// window, no swapchain) or to a window swapchain. Vulkan instance/device/memory
// come from D3Graphics (external/D3Graphics, d3::gfx::Context).
//
// Every frame is drawn into an offscreen RGBA8 target; the window path blits it
// to the swapchain image. A minimized window (0x0 drawable) skips the frame.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

#include "core/vec.h"

namespace d3::gfx {
class Context;
}

namespace d3 {

enum class Blend2D { Alpha, Add };

// One textured, rotated quad. Units: meters, radians.
struct SpriteDraw {
  vec2 pos{};
  float rot = 0.0f;
  vec2 size{1.0f, 1.0f};
  vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
  int layer = 0;      // draw order; equal layers keep submission order
  std::string image;  // project-relative path; "" = white; "builtin:glow|beam|circle"; fonts: "builtin:font", "font:<file>"
  Blend2D blend = Blend2D::Alpha;
  vec4 uv{0.0f, 0.0f, 1.0f, 1.0f};  // u0, v0, u1, v1 of the image (top-left origin); glyphs use a part of the atlas
  bool sdf = false;                  // the image's alpha is a signed distance field (text): sharp edge at 0.5
  // SDF only, in field units (1 = the atlas' whole +-4 px spread): sdf_bold moves the edge outwards
  // (emboldens; ~0.1 = regular -> bold), sdf_soft widens it (a blur, up to ~0.4).
  float sdf_bold = 0.0f;
  float sdf_soft = 0.0f;
};

struct View2D {
  vec2 center{};
  float rot = 0.0f;
  float view_height = 10.0f;  // m visible vertically (aspect from the target)
};

struct Frame2D {
  vec4 clear{0.04f, 0.045f, 0.06f, 1.0f};
  View2D view;
  std::vector<SpriteDraw> sprites;
  // Screen-space layer drawn over everything (UI): pos/size in pixels, origin top-left,
  // Y down; drawn in list order (no layer sort). Consecutive quads with one texture are one draw.
  std::vector<SpriteDraw> ui;
};

class Renderer2D {
 public:
  enum class PresentResult { Ok, Skipped, Recreated, Error };

  Renderer2D();
  ~Renderer2D();
  Renderer2D(const Renderer2D&) = delete;
  Renderer2D& operator=(const Renderer2D&) = delete;

  // Headless: no surface, no swapchain extension, no window system at all.
  bool init_headless(bool validation, std::string& error);
  // Window: instance extensions from the platform and a callback creating the surface.
  bool init_window(const std::vector<const char*>& instance_extensions,
                   const std::function<VkSurfaceKHR(VkInstance)>& make_surface, bool validation, std::string& error);
  void shutdown();

  // Root for sprite images (relative paths are resolved inside it).
  void set_asset_root(std::filesystem::path root) { asset_root_ = std::move(root); }
  const std::filesystem::path& asset_root() const { return asset_root_; }

  // Renders the frame offscreen and reads it back (RGBA8, top row first).
  bool render_offscreen(const Frame2D& frame, int width, int height, std::vector<std::uint8_t>& rgba);
  // For tests: the next frame fails in the middle of being recorded, the way a failed
  // Vulkan call inside D3 Graphics does (it throws). The frame must be dropped and the
  // renderer must keep working.
  void debug_fail_next_frame();
  // For tests: from now on every frame fails as after VK_ERROR_DEVICE_LOST, until the
  // renderer is shut down and initialized again.
  void debug_lose_device();
  // The device is gone (VK_ERROR_DEVICE_LOST) or several frames in a row failed: this
  // renderer will not draw again. The owner should shutdown(), init again and recreate
  // what it built on the old device (light backends, textures set by hand).
  // SceneShooter and `kinex run` do that.
  bool needs_restart() const { return lost_ || failures_ >= 3; }
  // Only the window surface is gone (Android: the app went to the background), not the device.
  bool surface_lost() const { return surface_lost_; }
  // Renders and presents. drawable 0x0 (minimized) -> Skipped, nothing touched.
  PresentResult present(const Frame2D& frame, int drawable_width, int drawable_height);

  // Creates or replaces a texture usable as SpriteDraw::image = key (RGBA8, top row first).
  bool set_texture_rgba(const std::string& key, int width, int height, const std::vector<std::uint8_t>& rgba);
  // Rewrites the rectangle (x, y, w, h) of a texture made by set_texture_rgba (top row first,
  // w*h*4 bytes); the rest of the image is kept. Keys starting with "pixel:" are sampled
  // nearest (cell worlds), others linear. False: no such texture or the rectangle is outside.
  bool update_texture_region(const std::string& key, int x, int y, int w, int h, const std::uint8_t* rgba);
  // GPU memory of the textures this renderer owns (sprite images, set_texture_rgba)
  // is capped: a texture that would exceed the budget is not created (sprites using
  // it draw white) and last_texture_error() says why. External views are not counted.
  static constexpr std::uint64_t kDefaultTextureBudget = std::uint64_t(512) << 20;
  void set_texture_budget(std::uint64_t bytes);
  std::uint64_t texture_budget() const;
  std::uint64_t texture_bytes() const;
  const std::string& last_texture_error() const;

  // A sprite texture that is someone else's image, sampled in place (no copy) in `layout`.
  // The owner keeps the image alive; call again whenever the view changes.
  bool set_texture_view(const std::string& key, VkImageView view, VkImageLayout layout);

  // GPU work recorded into the next frame's command buffer before the sprite pass
  // (e.g. a compute light pass whose output a sprite samples). Runs once, after the
  // previous frame has finished; a compute/transfer -> fragment barrier follows.
  // One slot per key: setting it again replaces a pass not yet run; nullptr clears it.
  void set_pre_pass(const std::string& key, std::function<void(VkCommandBuffer)> record);

  // Window path: false asks for a non-blocking present mode (IMMEDIATE, else MAILBOX,
  // else FIFO) for benchmarks; takes effect at the next swapchain (re)creation.
  void set_vsync(bool on);
  const char* present_mode_name() const;

  // Timing of the last presented frame (window path; GPU times from timestamps of the
  // previous completed frame, 0 until available) or of the last offscreen frame
  // (render_offscreen waits, so its GPU times are of that frame).
  struct FrameStats {
    double cpu_wait_ms = 0;    // waiting for the previous frame's fence + acquire
    double cpu_pre_ms = 0;     // recording the pre-passes (light)
    double cpu_record_ms = 0;  // sorting + recording the sprite pass, blit, submit, present
    double gpu_ms = 0;         // whole frame command buffer
    double gpu_pre_ms = 0;     // pre-passes (light) part of it
    std::uint32_t draws = 0;   // sprite + UI draw calls of the last frame
  };
  const FrameStats& frame_stats() const;

  gfx::Context& context();
  bool ready() const { return ready_; }
  // Validation-layer errors/warnings seen in this process (0 if validation is off).
  static std::uint32_t validation_errors();
  static std::uint32_t validation_warnings();

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
  std::filesystem::path asset_root_;
  bool ready_ = false;
  bool lost_ = false;
  bool surface_lost_ = false;
  int failures_ = 0;  // failed frames in a row
};

}  // namespace d3
