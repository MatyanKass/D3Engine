// Kinex (D3 Engine) — IMcpRuntime on top of the engine runtime: the MCP session's
// own scene gets a live simulation (physics + Luau scripts, runtime/sim.h) and an
// offscreen renderer (runtime/shot.h, the `kinex shot` path).
//
//   screenshot      offscreen render of the current scene -> PNG (+ a legend with labels)
//   playtest_step   n fixed steps (physics, Touched, Heartbeat) of the live world
//   predict         n steps of physics on a copy of the scene; the live world is untouched
//
// The simulation attaches lazily (before any tool call once a project is open)
// and restarts when the session loads another project (Context::scene_epoch).
// Scripts do not run in predict (their state cannot be copied); it is physics only.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "mcp/runtime.h"
#include "runtime/shot.h"
#include "runtime/sim.h"

namespace d3 {

class McpRuntime final : public mcp::IMcpRuntime {
 public:
  explicit McpRuntime(std::string light = "g2d") : light_(std::move(light)) {}
  // Lifetime: create it before the McpServer and destroy it after (the server's
  // Context points at the simulation's physics while the session runs).

  void before_call(Context& ctx) override;
  Result screenshot_png(Context& ctx, const nlohmann::json& args, std::vector<std::uint8_t>& png) override;
  Result step(Context& ctx, int n) override;
  Result predict(Context& ctx, int n) override;

  // The live simulation (nullptr until a project is open). For tests.
  Sim* sim() { return sim_.get(); }

 private:
  // Attaches (or re-attaches after a project switch) the simulation. Failure = no project / bad scene.
  Result ensure_sim(Context& ctx);

  std::string light_;
  std::unique_ptr<Sim> sim_;
  std::uint64_t epoch_ = 0;
  SceneShooter shooter_;
};

}  // namespace d3
