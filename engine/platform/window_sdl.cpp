// SDL3 window. See window_sdl.h.
#include "platform/window_sdl.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "core/log.h"

namespace d3 {

WindowSDL::~WindowSDL() { destroy(); }

bool WindowSDL::create(const std::string& title, int width, int height, std::string& error) {
  destroy();
  if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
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
  if (sdl_inited_) SDL_QuitSubSystem(SDL_INIT_VIDEO);
  sdl_inited_ = false;
}

WindowSDL::Events WindowSDL::poll() {
  Events ev;
  SDL_Event e;
  while (SDL_PollEvent(&e)) {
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
