// Kinex (D3 Engine) — the simulation half of a running world: physics + Luau
// scripts over the scene of an existing command session (Context). World owns
// one for `kinex run/shot`; the MCP runtime attaches one to the MCP session.
//
// Entities with 3D components live in a second, separate world (physics3d/physics3d.h) that is
// stepped after the 2D one; its contacts raise the same Touched events. A project without
// them pays nothing for it.
//
// One fixed step: input events (KeyDown, ..., Action) -> physics step -> write poses back to the scene -> Touched
// events (begin contacts, deterministic order) -> Heartbeat(dt) in every script.
//
// Scripts follow the scene: sync_scripts() (attach calls it; the MCP runtime
// calls it at the start of every playtest_step call) loads the script of an
// entity that got a Script component, unloads the script of an entity that lost
// it or was deleted, and reloads a script whose file (or a module it requires)
// changed on disk. A reload runs the top level again: the script's own state
// starts over.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "cells/cell_sim.h"
#include "commands/registry.h"
#include "input/input.h"
#include "physics2d/physics2d.h"
#include "physics3d/physics3d.h"
#include "script/script_host.h"

namespace d3 {

namespace audio {
class AudioEngine;
}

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

  // Brings the loaded scripts in line with the scene's Script components and the
  // files on disk (see the top of this file). Entity id order.
  struct ScriptSync {
    int loaded = 0, reloaded = 0, unloaded = 0;
    bool changed() const { return loaded || reloaded || unloaded; }
  };
  ScriptSync sync_scripts();
  // Time budget of one call into a script (top level or one handler); applies to
  // the current VMs and to the ones attach() creates. Default: 1000 ms.
  void set_script_budget_ms(double ms);

  // One fixed step of dt seconds; returns the begin contacts of this step, 2D before 3D.
  std::vector<Contact2> step(double dt);
  // Rebuilds the physics world from the scene as it is now, keeping every body's
  // velocity. A world built this way and a copy built the same way then evolve
  // identically, which is what makes `predict` agree with the playtest. Pairs that
  // are already touching do not get a second begin-touch event. The 3D world is left alone: a
  // 3D backend that can be predicted copies itself exactly (clone()).
  bool cold_restart(std::string& error);

  // Wall time of the last step() (ms): physics = step + write-back, scripts = Touched + Heartbeat.
  struct StepTiming {
    double physics_ms = 0, script_ms = 0;
    double physics3d_ms = 0;  // the 3D world (part of physics_ms)
    double cells_ms = 0;  // cell world ticks + coupling forces (part of physics_ms)
  };
  const StepTiming& last_timing() const { return timing_; }

  bool attached() const { return ctx_ != nullptr; }
  std::uint64_t steps() const { return steps_; }
  IPhysics2D& physics() { return *physics_; }
  const IPhysics2D& physics() const { return *physics_; }
  // The 3D world; null in a build without a 3D backend.
  IPhysics3D* physics3d() { return physics3_.get(); }
  const IPhysics3D* physics3d() const { return physics3_.get(); }
  ScriptHost& scripts() { return *vm_; }
  // The running cell world (first entity with CellWorld2D, id order); null without one.
  ICellSim* cells() { return cells_.get(); }
  // Brings the cell world in line with the CellWorld2D component (attach and every step
  // call it): created, rebuilt after a size/seed change, settings applied, moved, dropped.
  void sync_cells();
  // Input of this world (ctx.input points here while attached). Events scheduled for a
  // step are applied at the start of that step, before physics and scripts.
  InputSystem& input() { return *input_; }
  // Sound of this world (ctx.audio while attached). Headless by default: step()
  // renders and drops the audio so voices progress; kinex run opens the device.
  audio::AudioEngine& audio() { return *audio_; }

 private:
  Context* ctx_ = nullptr;
  std::unique_ptr<IPhysics2D> physics_;
  std::unique_ptr<IPhysics3D> physics3_;
  std::unique_ptr<ScriptHost> vm_;  // Luau + JavaScript
  std::unique_ptr<ICellSim> cells_;
  std::vector<CellStateEvent> cell_events_;  // reused every step
  std::string cells_error_;  // last creation error (logged once)
  std::unique_ptr<InputSystem> input_ = std::make_unique<InputSystem>();
  std::unique_ptr<audio::AudioEngine> audio_;
  void approximate_contact_sounds(const std::vector<Contact2>& contacts, const std::map<EntityId, vec2>& before);
  std::uint64_t steps_ = 0;
  double script_budget_ms_ = -1.0;  // < 0: keep the VM default
  struct LoadedScript {
    std::string file;
    bool readable = false;
    std::uint64_t hash = 0;  // of the file content when it was loaded
  };
  std::map<EntityId, LoadedScript> loaded_;
  std::vector<ScriptInputEvent> input_events_;  // reused every step
  EntityId ui_capture_ = kNoEntity;              // UI button being held (engine/ui)
  void load_input_bindings(Context& ctx);
  StepTiming timing_;
  // Begin-touch events to drop on the next step: pairs that were touching before a cold restart.
  std::set<std::pair<EntityId, EntityId>> suppress_;
};

}  // namespace d3
