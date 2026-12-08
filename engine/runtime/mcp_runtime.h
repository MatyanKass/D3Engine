// Kinex (D3 Engine) — IMcpRuntime on top of the engine runtime: the MCP session's
// own scene gets a live simulation (physics + Luau scripts, runtime/sim.h) and an
// offscreen renderer (runtime/shot.h, the `kinex shot` path).
//
//   screenshot      offscreen render of the current scene -> PNG (+ a legend with labels)
//   playtest_step   n fixed steps (physics, Touched, Heartbeat) of the live world
//   predict         n steps of physics on a copy of the scene; the live world is untouched
//
// The simulation starts lazily, and only for tools that need it: playtest_step
// and the physics_* commands. Starting it runs the top level of every project
// script, so opening a project, guide, describe, query, scene edits, screenshot
// and predict never start it (predict uses the live motion when the simulation
// already runs, the saved scene otherwise). It is dropped when the session loads
// another project (Context::scene_epoch) and starts again on the next need.
// Scripts do not run in predict (their state cannot be copied); it is physics only.
//
// Time limits (one server thread serves the whole session): a script gets
// script_budget_ms per call (default 250 ms; `kinex run` keeps 1000 ms) and one
// playtest_step / predict call gets call_budget_ms of wall time (default 10 s),
// after which it stops early and says how many steps ran. A script cut off by a
// limit makes the run machine-dependent: the result then says deterministic=false.
#pragma once

#include <cstdint>
#include <limits>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "mcp/runtime.h"
#include "runtime/shot.h"
#include "runtime/sim.h"
#include "scene/scene.h"

namespace d3 {

class McpRuntime final : public mcp::IMcpRuntime {
 public:
  explicit McpRuntime(std::string light = "g2d") : light_(std::move(light)) {}
  // Lifetime: create it before the McpServer and destroy it after (the server's
  // Context points at the simulation's physics while the session runs).

  void before_call(Context& ctx) override;
  Result ensure_simulation(Context& ctx) override;
  Result screenshot_png(Context& ctx, const nlohmann::json& args, std::vector<std::uint8_t>& png) override;
  Result step(Context& ctx, int n) override;
  Result predict(Context& ctx, int n) override;
  Result reset(Context& ctx) override;

  // The live simulation (nullptr until a tool needed it). For tests.
  Sim* sim() { return sim_.get(); }

  static constexpr double kDefaultCallBudgetMs = 10000.0;
  static constexpr double kDefaultScriptBudgetMs = 250.0;
  void set_call_budget_ms(double ms) { call_budget_ms_ = ms; }
  void set_script_budget_ms(double ms) {
    script_budget_ms_ = ms;
    if (sim_) sim_->set_script_budget_ms(ms);
  }

 private:
  // Attaches (or re-attaches after a project switch) the simulation. Failure = no project / bad scene.
  Result ensure_sim(Context& ctx);
  // The scene as it was when the playtest started, and the journal position then. See reset().
  // Scene files as last seen (name -> size and time), to notice edits made outside the engine.
  std::map<std::string, std::pair<std::uintmax_t, long long>> files_seen_;
  std::filesystem::path files_dir_;
  void sync_edited_files(Context& ctx);
  Scene start_scene_;
  std::uint64_t start_seq_ = 0;

  std::string light_;
  std::unique_ptr<Sim> sim_;
  double call_budget_ms_ = kDefaultCallBudgetMs;
  double script_budget_ms_ = kDefaultScriptBudgetMs;
  std::uint64_t epoch_ = 0;
  SceneShooter shooter_;
};

}  // namespace d3
