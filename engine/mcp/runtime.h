// Kinex (D3 Engine) — what the MCP server needs from a running game: pictures
// and simulation. Implemented by the runtime (window/render2d/physics, task E4);
// builds without it use NullMcpRuntime, whose tools answer with a clear error.
#pragma once

#include <cstdint>
#include <vector>

#include <nlohmann/json.hpp>

#include "commands/registry.h"

namespace d3::mcp {

class IMcpRuntime {
 public:
  virtual ~IMcpRuntime() = default;

  // Called before every tools/call: a runtime can (re)attach its simulation to the
  // session here (e.g. after project_open), so physics.* commands find a world.
  virtual void before_call(Context& ctx) { (void)ctx; }

  // Render the current scene and encode it as PNG into `png`.
  // `args`: the screenshot tool arguments (width, height, region, grid, labels), already validated.
  // A "text" field in the value is sent as a second (text) content item.
  virtual Result screenshot_png(Context& ctx, const nlohmann::json& args, std::vector<std::uint8_t>& png) = 0;
  // Advance the playtest simulation by n fixed steps (n >= 1). Value: anything; a "text" field is shown as is.
  virtual Result step(Context& ctx, int n) = 0;
  // Simulate n steps ahead on a copy of the world without changing it; report what happens
  // (falls, contacts, rest positions).
  virtual Result predict(Context& ctx, int n) = 0;
};

// Used when no runtime is linked: every call fails with code "NotAvailable".
class NullMcpRuntime final : public IMcpRuntime {
 public:
  Result screenshot_png(Context&, const nlohmann::json&, std::vector<std::uint8_t>&) override { return na("screenshot"); }
  Result step(Context&, int) override { return na("playtest_step"); }
  Result predict(Context&, int) override { return na("predict"); }

 private:
  static Result na(const char* what) {
    return Result::failure("NotAvailable", std::string(what) +
                                               " is not available in this build (no render/physics runtime is "
                                               "linked into this kinex); use describe and query to inspect the scene");
  }
};

}  // namespace d3::mcp
