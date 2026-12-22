// SDL3 window. See window_sdl.h.
#include "platform/window_sdl.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "core/log.h"

namespace d3 {

WindowSDL::~WindowSDL() { destroy(); }

bool WindowSDL::create(const std::string& title, int width, int height, std::string& error) {
  destroy();
  if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
    error = std::string("SDL video init failed: ") + SDL_GetError();
    return false;
  }
  sdl_inited_ = true;
  window_ = SDL_CreateWindow(title.c_str(), width, height, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
  if (!window_) {
    error = std::string("SDL_CreateWindow failed: ") + SDL_GetError();
    destroy();
    return false;
  }
  input_.keys.assign(SDL_SCANCODE_COUNT, false);
  return true;
}

void WindowSDL::destroy() {
  if (window_) SDL_DestroyWindow(window_);
  window_ = nullptr;
  for (void*& g : pad_handles_)
    if (g) SDL_CloseGamepad(static_cast<SDL_Gamepad*>(g)), g = nullptr;
  pads_.clear();
  if (sdl_inited_) SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
  sdl_inited_ = false;
}

WindowSDL::Events WindowSDL::poll() {
  Events ev;
  SDL_Event e;
  // Mouse/touch in drawable pixels (the renderer's and the UI's unit), not window points.
  const float density = window_ ? SDL_GetWindowPixelDensity(window_) : 1.0f;
  const float k = density > 0.0f ? density : 1.0f;
  int pw = 0, ph = 0;
  drawable_size(pw, ph);
  auto pad_slot = [&](SDL_JoystickID id) {
    for (const auto& [jid, slot] : pads_)
      if (jid == id) return slot;
    return -1;
  };
  while (SDL_PollEvent(&e)) {
    InputEvent ie;
    switch (e.type) {
      case SDL_EVENT_KEY_DOWN:
      case SDL_EVENT_KEY_UP:
        if (!e.key.repeat) {
          ie.type = InputEvent::Type::Key;
          ie.code = int(e.key.scancode);
          ie.down = e.type == SDL_EVENT_KEY_DOWN;
          events_.push_back(ie);
        }
        break;
      case SDL_EVENT_MOUSE_MOTION:
        ie.type = InputEvent::Type::MouseMove;
        ie.x = e.motion.x * k;
        ie.y = e.motion.y * k;
        events_.push_back(ie);
        break;
      case SDL_EVENT_MOUSE_BUTTON_DOWN:
      case SDL_EVENT_MOUSE_BUTTON_UP:
        ie.type = InputEvent::Type::MouseMove;
        ie.x = e.button.x * k;
        ie.y = e.button.y * k;
        events_.push_back(ie);
        ie.type = InputEvent::Type::MouseButton;
        ie.code = int(e.button.button);
        ie.down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        events_.push_back(ie);
        break;
      case SDL_EVENT_MOUSE_WHEEL:
        ie.type = InputEvent::Type::Wheel;
        ie.x = e.wheel.x;
        ie.y = e.wheel.y;
        events_.push_back(ie);
        break;
      case SDL_EVENT_FINGER_DOWN:
      case SDL_EVENT_FINGER_MOTION:
      case SDL_EVENT_FINGER_UP:
        ie.type = InputEvent::Type::Touch;
        ie.code = int(e.tfinger.fingerID & 0x7fffffff);
        ie.phase = e.type == SDL_EVENT_FINGER_DOWN   ? InputEvent::Phase::Began
                   : e.type == SDL_EVENT_FINGER_UP ? InputEvent::Phase::Ended
                                                   : InputEvent::Phase::Moved;
        ie.x = e.tfinger.x * float(pw);  // normalized 0..1 -> pixels
        ie.y = e.tfinger.y * float(ph);
        events_.push_back(ie);
        break;
      case SDL_EVENT_GAMEPAD_ADDED:
        for (int slot = 0; slot < 4; ++slot)
          if (!pad_handles_[slot]) {
            if (SDL_Gamepad* g = SDL_OpenGamepad(e.gdevice.which)) {
              pad_handles_[slot] = g;
              pads_.push_back({unsigned(e.gdevice.which), slot});
            }
            break;
          }
        break;
      case SDL_EVENT_GAMEPAD_REMOVED: {
        const int slot = pad_slot(e.gdevice.which);
        if (slot >= 0) {
          SDL_CloseGamepad(static_cast<SDL_Gamepad*>(pad_handles_[slot]));
          pad_handles_[slot] = nullptr;
          std::erase_if(pads_, [&](const auto& p) { return p.second == slot; });
        }
        break;
      }
      case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
      case SDL_EVENT_GAMEPAD_BUTTON_UP:
        ie.pad = pad_slot(e.gbutton.which);
        if (ie.pad < 0) break;
        ie.type = InputEvent::Type::PadButton;
        ie.code = int(e.gbutton.button);
        ie.down = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        events_.push_back(ie);
        break;
      case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        ie.pad = pad_slot(e.gaxis.which);
        if (ie.pad < 0) break;
        ie.type = InputEvent::Type::PadAxis;
        ie.code = int(e.gaxis.axis);
        ie.x = float(e.gaxis.value) / 32767.0f;
        events_.push_back(ie);
        break;
      default: break;
    }
    if (events_.size() > 4096) events_.erase(events_.begin(), events_.begin() + 1024);  // nobody is reading
    switch (e.type) {
      case SDL_EVENT_QUIT:
      case SDL_EVENT_WINDOW_CLOSE_REQUESTED: ev.quit = true; break;
      case SDL_EVENT_WINDOW_RESIZED:
      case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
      case SDL_EVENT_WINDOW_MINIMIZED:
      case SDL_EVENT_WINDOW_RESTORED:
      case SDL_EVENT_WINDOW_MAXIMIZED: ev.resized = true; break;
      case SDL_EVENT_KEY_DOWN:
      case SDL_EVENT_KEY_UP:
        if (e.key.scancode < input_.keys.size()) input_.keys[e.key.scancode] = e.type == SDL_EVENT_KEY_DOWN;
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE) ev.quit = true;
        break;
      case SDL_EVENT_MOUSE_MOTION: input_.mouse = {e.motion.x, e.motion.y}; break;
      case SDL_EVENT_MOUSE_BUTTON_DOWN:
      case SDL_EVENT_MOUSE_BUTTON_UP: {
        const bool down = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        if (e.button.button == SDL_BUTTON_LEFT) input_.mouse_left = down;
        if (e.button.button == SDL_BUTTON_RIGHT) input_.mouse_right = down;
        break;
      }
      default: break;
    }
  }
  return ev;
}

double WindowSDL::refresh_hz() const {
  if (!window_) return 0.0;
  const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_));
  return m && m->refresh_rate > 0.0f ? double(m->refresh_rate) : 0.0;
}

bool WindowSDL::minimized() const { return window_ && (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0; }

void WindowSDL::drawable_size(int& width, int& height) const {
  width = height = 0;
  if (!window_ || minimized()) return;
  if (!SDL_GetWindowSizeInPixels(window_, &width, &height)) width = height = 0;
  if (width < 0) width = 0;
  if (height < 0) height = 0;
}

void WindowSDL::minimize() {
  if (window_) SDL_MinimizeWindow(window_);
}
void WindowSDL::restore() {
  if (window_) SDL_RestoreWindow(window_);
}

std::vector<const char*> WindowSDL::vulkan_instance_extensions() const {
  Uint32 n = 0;
  const char* const* names = SDL_Vulkan_GetInstanceExtensions(&n);
  std::vector<const char*> out;
  for (Uint32 i = 0; names && i < n; ++i) out.push_back(names[i]);
  return out;
}

VkSurfaceKHR WindowSDL::create_surface(VkInstance instance) const {
  VkSurfaceKHR s = VK_NULL_HANDLE;
  if (!window_ || !SDL_Vulkan_CreateSurface(window_, instance, nullptr, &s)) {
    Log::error("SDL_Vulkan_CreateSurface failed: {}", SDL_GetError());
    return VK_NULL_HANDLE;
  }
  return s;
}

}  // namespace d3
