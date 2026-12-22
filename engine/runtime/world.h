// Kinex (D3 Engine) — a running world: project + scene + command session +
// simulation (physics + scripts, runtime/sim.h), stepped at a fixed rate. Used by
// `kinex run` and `kinex shot`; the MCP runtime attaches a Sim to the MCP session
// instead. Frame building (camera, sprites, outlines, light) is shared by all.
#pragma once

#include <filesystem>
#include <memory>
#include <string>

#include "commands/journal.h"
#include "commands/registry.h"
#include "physics2d/physics2d.h"
#include "render2d/light2d.h"
#include "render2d/render2d.h"
#include "runtime/sim.h"
#include "scene/project.h"
#include "scene/scene.h"
#include "script/script_host.h"

namespace d3 {

// What a frame shows besides the scene itself (MCP screenshot options).
struct FrameOptions {
  EntityId camera = kNoEntity;  // entity with Camera2D; kNoEntity = the first camera
  bool use_region = false;      // frame this world-space box instead of the camera view
  vec2 region_min{}, region_max{};
  bool grid = false;    // 1 m coordinate grid (axes brighter)
  bool labels = false;  // a marker at every named entity origin
  // Running simulation parts that are not entities: ropes and soft bodies of the physics
  // backend (IPhysics2D::extra_lines) and the cell world (drawn as a nearest-sampled
  // texture "pixel:cells/<id>", uploaded by dirty rectangles; needs the renderer).
  const IPhysics2D* physics = nullptr;
  ICellSim* cells = nullptr;
};

// Light-relevant content of a scene in world space.
Light2DScene light_scene_of(const Scene& scene);
// Camera, sprites, mirror/glass outlines and the light of `scene`.
// renderer: lets a GPU light backend hand over its image; offline = screenshot quality.
void build_scene_frame(const Scene& scene, Frame2D& frame, ILight2DBackend& light, int width, int height,
                       Renderer2D* renderer = nullptr, bool offline = false, const FrameOptions* options = nullptr);

class World {
 public:
  World();
  ~World();

  // Loads <dir>/kinex.project.json and its main scene, builds physics, runs the
  // top level of every Script component (entity id order).
  bool open(const std::filesystem::path& project_dir, std::string& error);

  void step();  // one fixed step of 1/physics_hz seconds
  double dt() const { return 1.0 / project_.physics_hz; }
  std::uint64_t steps() const { return sim_.steps(); }
  const Sim::StepTiming& step_timing() const { return sim_.last_timing(); }

  // Camera (first entity with Camera2D), sprites, mirror/glass outlines and the light.
  // renderer: lets a GPU light backend upload its image; offline = screenshot quality.
  void build_frame(Frame2D& frame, ILight2DBackend& light, int width, int height, Renderer2D* renderer = nullptr,
                   bool offline = false) {
    FrameOptions fo;
    fo.physics = sim_.attached() ? &sim_.physics() : nullptr;
    fo.cells = sim_.cells();
    build_scene_frame(scene_, frame, light, width, height, renderer, offline, &fo);
  }
  // Light-relevant content of the scene in world space.
  Light2DScene light_scene() const { return light_scene_of(scene_); }

  Registry& registry() { return registry_; }
  Context& context() { return ctx_; }
  Scene& scene() { return scene_; }
  const Project& project() const { return project_; }
  IPhysics2D& physics() { return sim_.physics(); }
  ScriptHost& scripts() { return sim_.scripts(); }
  ICellSim* sim_cells() { return sim_.cells(); }
  InputSystem& input() { return sim_.input(); }
  audio::IAudioRuntime& audio() { return sim_.audio(); }  // open_device() for real output

 private:
  Registry registry_;
  Journal journal_;
  Scene scene_;
  Project project_;
  Context ctx_;
  Sim sim_;
};

}  // namespace d3
