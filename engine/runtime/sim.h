// Kinex (D3 Engine) — the simulation half of a running world: physics + Luau
// scripts over the scene of an existing command session (Context). World owns
// one for `kinex run/shot`; the MCP runtime attaches one to the MCP session.
//
// One fixed step: physics step -> write poses back to the scene -> Touched
// events (begin contacts, deterministic order) -> Heartbeat(dt) in every script.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "commands/registry.h"
#include "physics2d/physics2d.h"
#include "script/luau_vm.h"

namespace d3 {

class Sim {
 public:
  Sim();
  ~Sim();  // never touches the Context (it may be gone already); call detach() while it lives
  Sim(const Sim&) = delete;
  Sim& operator=(const Sim&) = delete;

  // Builds physics from *ctx.scene, points ctx.physics at it, binds a script VM
  // to ctx (scripts confined to ctx.project->dir) and runs the top level of every
  // Script component in entity id order. ctx must outlive the attachment.
  bool attach(Context& ctx, std::string& error);
  // Clears ctx.physics if it still points at this simulation.
  void detach();

  // One fixed step of dt seconds; returns the begin contacts of this step.
  std::vector<Contact2> step(double dt);

  // Wall time of the last step() (ms): physics = step + write-back, scripts = Touched + Heartbeat.
  struct StepTiming {
    double physics_ms = 0, script_ms = 0;
  };
  const StepTiming& last_timing() const { return timing_; }

  bool attached() const { return ctx_ != nullptr; }
  std::uint64_t steps() const { return steps_; }
  IPhysics2D& physics() { return *physics_; }
  const IPhysics2D& physics() const { return *physics_; }
  LuauVM& scripts() { return *vm_; }

 private:
  Context* ctx_ = nullptr;
  std::unique_ptr<IPhysics2D> physics_;
  std::unique_ptr<LuauVM> vm_;
  std::uint64_t steps_ = 0;
  StepTiming timing_;
};

}  // namespace d3
