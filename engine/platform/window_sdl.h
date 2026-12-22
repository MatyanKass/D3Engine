// Kinex (D3 Engine) — SDL3 window + input for the Vulkan renderer.
// A minimized window reports a 0x0 drawable size; the renderer skips frames then.
#pragma once

#include <string>
#include <utility>
#include <vector>

#include <vulkan/vulkan.h>

#include "core/vec.h"
#include "input/input.h"

struct SDL_Window;

namespace d3 {

struct InputState {
  std::vector<bool> keys;  // by SDL scancode
  vec2 mouse{};            // pixels, top-left origin
  bool mouse_left = false, mouse_right = false;
  bool key(int scancode) const { return scancode >= 0 && scancode < int(keys.size()) && keys[size_t(scancode)]; }
};

class WindowSDL {
 public:
  WindowSDL() = default;
  ~WindowSDL();
  WindowSDL(const WindowSDL&) = delete;
  WindowSDL& operator=(const WindowSDL&) = delete;

  // Initializes SDL video and opens a resizable Vulkan-capable window.
  bool create(const std::string& title, int width, int height, std::string& error);
  void destroy();

  struct Events {
    bool quit = false;     // window closed or Escape
    bool resized = false;  // size / minimize / restore changed
  };
  Events poll();

  // Pixel size of the drawable area; 0x0 while minimized.
  void drawable_size(int& width, int& height) const;
  bool minimized() const;
  // Refresh rate (Hz) of the display the window is on; 0 when unknown.
  double refresh_hz() const;
  void minimize();
  void restore();

  std::vector<const char*> vulkan_instance_extensions() const;
  VkSurfaceKHR create_surface(VkInstance instance) const;

  const InputState& input() const { return input_; }
  // Engine input events collected by poll() since the last call (keys, mouse in drawable
  // pixels, wheel, touch, gamepads). Feed them to InputSystem::push_live.
  std::vector<InputEvent> take_input_events() { return std::exchange(events_, {}); }
  SDL_Window* handle() const { return window_; }

 private:
  SDL_Window* window_ = nullptr;
  bool sdl_inited_ = false;
  InputState input_;
  std::vector<InputEvent> events_;
  std::vector<std::pair<unsigned, int>> pads_;  // SDL joystick id -> slot
  void* pad_handles_[4] = {};
};

}  // namespace d3
