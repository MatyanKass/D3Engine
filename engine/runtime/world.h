// Kinex (D3 Engine) — a running world: project + scene + command session +
// physics + scripts, stepped at a fixed rate. Shared by `kinex run`, `kinex
// shot` and (later) MCP playtest/screenshot.
//
// One fixed step: physics step -> write poses back to the scene -> Touched
// events (begin contacts, deterministic order) -> Heartbeat(dt) in every script.
#pragma once

#include <filesystem>
#include <memory>
#include <string>

#include "commands/journal.h"
#include "commands/registry.h"
#include "physics2d/physics2d.h"
#include "render2d/light2d.h"
#include "render2d/render2d.h"
#include "scene/project.h"
#include "scene/scene.h"
#include "script/luau_vm.h"

namespace d3 {

class World {
 public:
  World();
  ~World();

  // Loads <dir>/kinex.project.json and its main scene, builds physics, runs the
  // top level of every Script component (entity id order).
  bool open(const std::filesystem::path& project_dir, std::string& error);

  void step();  // one fixed step of 1/physics_hz seconds
  double dt() const { return 1.0 / project_.physics_hz; }
  std::uint64_t steps() const { return steps_; }

  // Camera (first entity with Camera2D), sprites, mirror/glass outlines and the light.
  // renderer: lets a GPU light backend upload its image; offline = screenshot quality.
  void build_frame(Frame2D& frame, ILight2DBackend& light, int width, int height, Renderer2D* renderer = nullptr,
                   bool offline = false) const;
  // Light-relevant content of the scene in world space.
  Light2DScene light_scene() const;

  Registry& registry() { return registry_; }
  Context& context() { return ctx_; }
  Scene& scene() { return scene_; }
  const Project& project() const { return project_; }
  IPhysics2D& physics() { return *physics_; }
  LuauVM& scripts() { return *vm_; }

 private:
  Registry registry_;
  Journal journal_;
  Scene scene_;
  Project project_;
  Context ctx_;
  std::unique_ptr<IPhysics2D> physics_;
  std::unique_ptr<LuauVM> vm_;
  std::uint64_t steps_ = 0;
};

}  // namespace d3
