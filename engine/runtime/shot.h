// Kinex (D3 Engine) — headless screenshot of a project: open the world, run N
// fixed steps, render offscreen (no window, no swapchain, no SDL). Used by
// `kinex shot` and meant for the MCP `screenshot` tool.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace d3 {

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
};

bool render_shot(const std::filesystem::path& project_dir, const ShotOptions& options, ShotResult& out,
                 std::string& error);

}  // namespace d3
