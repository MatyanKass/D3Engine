// Kinex (D3 Engine) — the running cell world of a CellWorld2D component (D3 Physics,
// the ReaBox core). The engine core knows only this interface; the implementation over
// D3 Physics (engine/cells/cell_sim_d3.cpp, built with KINEX_WITH_D3PHYSICS) registers
// itself as the factory. Cells: x right, y up, (0, 0) = the lower-left cell, whose
// lower-left corner is the entity's world position.
//
// Determinism: the cell world draws its random choices from a hash of (x, y, tick, seed),
// so the same component, the same edits and the same number of steps give the same
// hash() on every run.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/ids.h"
#include "core/vec.h"
#include "scene/components.h"

namespace d3 {

class IPhysics2D;

struct CellMaterialInfo {
  std::string name;
  std::string state;     // gas | liquid | powder | solid
  std::uint32_t color;   // 0xAARRGGBB as drawn (air is transparent)
};

struct CellProbe {
  bool inside = false;
  int material = -1;
  std::string name;
  float temperature_k = 0.0f;
  float pressure_atm = 0.0f;  // pressureAt: gas pressure, or the weight of liquid/powder above (atm)
  float humidity = 0.0f;      // 0..1 water soaked into the cell
  float radiation = 0.0f;     // radiation field (uranium, corium, decay), arbitrary units
  int direction = -1;         // directional cells (pumps, conveyors): 0 up, 1 right, 2 down, 3 left; -1 others
  std::string carried;        // what a carrier holds ("" none)
};

// A cell inside the focus rectangle changed its material (phase change, burning, a
// reaction, a machine): delivered to scripts as kinex.CellChanged(x, y, from, to).
struct CellStateEvent {
  int x = 0, y = 0;
  std::string from, to;  // material names
};
inline constexpr std::size_t kMaxCellEventsPerStep = 256;

// A ready-made scene (D3 Physics presets: "reactor", "small-reactor").
struct CellPresetInfo {
  std::string id, name_ru, name_en, about_ru, about_en;
  int width = 0, height = 0;
  float cell_size = 0.0f, heat_speed = 1.0f;
};

// Optimization modes of the cell tick (project setting "cells.optimization"):
// 0 off, 1 light (default: tile sleep, the same result bit for bit), 2 medium, 3 strong,
// 4 ultra (2..4 do some parts less often: faster, behaviour changes a little).
inline constexpr const char* kCellOptimizationNames[5] = {"off", "light", "medium", "strong", "ultra"};
int cell_optimization_from_name(const std::string& name);  // -1 = unknown

struct CellStats {
  long long ticks = 0;
  std::array<int, 4> by_state{};  // gas, liquid, powder, solid
  std::map<std::string, int> by_material;  // non-zero counts only
  double mass_kg_per_m = 0.0;   // per metre of depth
  double heat_j_per_m = 0.0;
  std::uint64_t hash = 0;
  int terrain_boxes = 0;        // static boxes the cells give the rigid world (0 without coupling)
};

// Inclusive cell rectangle.
struct CellRect {
  int x0 = 0, y0 = 0, x1 = -1, y1 = -1;
  bool empty() const { return x1 < x0 || y1 < y0; }
  void add(const CellRect& o);
};

class ICellSim {
 public:
  virtual ~ICellSim() = default;

  virtual EntityId entity() const = 0;
  virtual int width() const = 0;
  virtual int height() const = 0;
  virtual float cell_size() const = 0;
  virtual vec2 origin() const = 0;  // world position of the lower-left corner
  virtual void set_origin(vec2 o) = 0;

  // Settings that do not need a new world (phases, ticks per step, heat speed, coupling).
  virtual void apply_settings(const CellWorld2D& c) = 0;
  virtual const CellWorld2D& settings() const = 0;

  virtual std::vector<CellMaterialInfo> materials() const = 0;
  virtual int find_material(const std::string& name) const = 0;  // -1 = none

  // Disc brush of `radius` cells around (x, y); returns cells set. material 0 = air (erase).
  virtual int paint(int material, int x, int y, int radius) = 0;
  // Inclusive rectangle, clipped to the world; returns cells set.
  virtual int fill(int material, int x0, int y0, int x1, int y1) = 0;
  virtual CellProbe probe(int x, int y) const = 0;
  // Temperature of every cell in the rectangle (gas pressure follows T); returns cells set.
  virtual int set_temperature(int x0, int y0, int x1, int y1, float kelvin) = 0;
  virtual CellStats stats() const = 0;
  virtual std::uint64_t hash() const = 0;

  // Gas pressure (atm) of gas cells in the rectangle; returns cells set.
  virtual int set_pressure(int x0, int y0, int x1, int y1, float atm) = 0;
  // Humidity 0..1 of every cell in the rectangle; returns cells set.
  virtual int set_humidity(int x0, int y0, int x1, int y1, float humidity) = 0;
  // A brush dragged from (x0, y0) to (x1, y1): directional materials (pumps, conveyors)
  // face along the drag. Returns cells set.
  virtual int paint_stroke(int material, int x0, int y0, int x1, int y1, int radius) = 0;
  // Directional cells: 0 up, 1 right, 2 down, 3 left. False outside the world.
  virtual bool set_direction(int x, int y, int dir) = 0;
  // Carriers move every slow+1 ticks (0..15). False outside the world.
  virtual bool set_slowness(int x, int y, int slow) = 0;
  // Machine control channels 0..15 (control rods: 0 = out, 1 = fully in).
  virtual void set_control(int channel, float value) = 0;
  virtual float control(int channel) const = 0;
  virtual double energy_made() const = 0;  // J per metre of depth made by turbines
  virtual double power() const = 0;        // W per metre of depth, last tick
  // Presets: the list, and building one (the world takes the preset's size, cell size and
  // heat speed: settings() changes accordingly; bodies coupled to the old cells lose that
  // terrain through `physics`).
  virtual std::vector<CellPresetInfo> presets() const = 0;
  virtual bool build_preset(const std::string& id, IPhysics2D* physics, std::string& error) = 0;
  // Threads for gas pressure and heat (0 = all cores; same result for any value) and the
  // optimization mode (see kCellOptimizationNames).
  virtual void set_performance(int threads, int optimization) = 0;
  virtual int optimization() const = 0;
  // Takes the cell terrain out of the rigid world of `physics` and forgets the coupling;
  // nothing else in that world changes (no restart). Call before dropping the cell world
  // or turning couple_bodies off.
  virtual void detach_bodies(IPhysics2D* physics) = 0;
  // Cells whose changes become CellChanged events (inclusive; empty = none, the default).
  virtual void set_focus(int x0, int y0, int x1, int y1) = 0;
  // Moves the events gathered since the last call into `out` (at most kMaxCellEventsPerStep
  // are kept per call; the rest are counted in the return value as dropped).
  virtual std::size_t take_events(std::vector<CellStateEvent>& out) = 0;

  // `n` cell ticks now (also while paused).
  virtual void tick(int n) = 0;
  // One physics step: ticks_per_step cell ticks, then the coupling forces on bodies of
  // `physics` (D3 Physics only; other backends: cells run alone). Call before physics->step().
  virtual void step(IPhysics2D* physics) = 0;

  // Raw material ids, width * height, row y = 0 (the bottom) first.
  virtual const std::uint8_t* material_field() const = 0;

  // Drawing: an RGBA8 image of the materials, top row first (width x height), kept up to
  // date from the cell world's dirty rectangles. Each consumer (a renderer) gets the
  // union of the rectangles changed since its own last call (in image rows, top = 0);
  // a new consumer gets the whole image.
  virtual const std::vector<std::uint8_t>& rgba() = 0;
  virtual CellRect take_image_dirty(const void* consumer) = 0;
  virtual void forget_consumer(const void* consumer) = 0;

  // Cell under a world point (may be outside the world).
  void cell_at(vec2 world, int& x, int& y) const;
};

using CellSimFactory =
    std::function<std::unique_ptr<ICellSim>(EntityId id, const CellWorld2D& c, vec2 origin, double dt, std::string& error)>;

// Installed by the D3 Physics build (register_builtin_physics_backends). Without it
// make_cell_sim fails with a message: CellWorld2D needs D3 Physics.
void set_cell_sim_factory(CellSimFactory f);
std::unique_ptr<ICellSim> make_cell_sim(EntityId id, const CellWorld2D& c, vec2 origin, double dt, std::string& error);

// Does a component change need a new world (size, cell size, materials, seed)?
bool cell_world_needs_rebuild(const CellWorld2D& a, const CellWorld2D& b);
bool operator==(const CellWorld2D& a, const CellWorld2D& b);

}  // namespace d3
