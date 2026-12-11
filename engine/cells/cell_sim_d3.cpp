// ICellSim over D3 Physics: d3::phys::cells::CellWorld (+ CellBodies for the coupling
// with the rigid bodies of a "d3physics" backend). Built into d3physics2d when
// KINEX_WITH_D3PHYSICS is on; installed as the cell factory by
// register_builtin_physics_backends().
//
// It uses the C++ classes rather than the C interface (d3p_cells_*) of D3 Physics: the
// C interface has no seed and no coupling with the rigid world (CellBodies), both of
// which the engine needs. Every call here has its d3p_cells_* twin with the same
// meaning (paint, probe, stats, step, set_phases, materials, take_dirty, palette).
#include "cells/cell_sim_d3.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <utility>

#include "cells/cell_sim.h"
#include "core/log.h"
#include "d3/physics/cells/cell_bodies.h"
#include "d3/physics/cells/cell_world.h"
#include "d3/physics/d2/world.h"
#include "physics2d/physics_d3.h"

namespace d3 {

namespace {

namespace pc = ::d3::phys::cells;

const char* state_name(pc::State s) {
  switch (s) {
    case pc::State::Gas: return "gas";
    case pc::State::Liquid: return "liquid";
    case pc::State::Powder: return "powder";
    case pc::State::Solid: return "solid";
  }
  return "gas";
}

std::uint32_t phases_of(const CellWorld2D& c) {
  std::uint32_t f = 0;
  if (c.movement) f |= pc::CellWorld::Move;
  if (c.levels) f |= pc::CellWorld::Level;
  if (c.pressure) f |= pc::CellWorld::Pressure;
  if (c.heat) f |= pc::CellWorld::Heat;
  if (c.electricity) f |= pc::CellWorld::Electric;
  if (c.reactions) f |= pc::CellWorld::Matter;
  return f;
}

class CellSimD3 final : public ICellSim {
 public:
  CellSimD3(EntityId id, const CellWorld2D& c, vec2 origin, double dt)
      : id_(id), settings_(c), origin_(origin), world_(c.width, c.height) {
    world_.params.cellSize = c.cell_size;
    world_.params.dt = static_cast<float>(dt);
    world_.params.seed = static_cast<std::uint32_t>(c.seed);
    world_.params.ambient = c.ambient_k;
    world_.addStandardMaterials();  // the only set so far (CellWorld2D::Standard)
    for (int y = 0; y < c.height; ++y)
      for (int x = 0; x < c.width; ++x) world_.setTemperature(x, y, c.ambient_k);
    apply_settings(c);
    // Palette: material color; air invisible so the scene behind shows, other gases see-through.
    for (int m = 0; m < world_.materialCount(); ++m) {
      const pc::CellMaterial& mat = world_.material(m);
      std::uint32_t argb = mat.color;
      if (m == 0) argb = 0;
      else if (mat.state == pc::State::Gas && !mat.igniter) argb = (argb & 0x00FFFFFFu) | 0xA0000000u;
      palette_.push_back(argb);
    }
    rgba_.assign(std::size_t(c.width) * std::size_t(c.height) * 4, 0);
    redraw({0, 0, c.width - 1, c.height - 1});
    int x0, y0, x1, y1;
    world_.takeDirty(x0, y0, x1, y1);  // what the constructor did is in the image already
  }

  EntityId entity() const override { return id_; }
  int width() const override { return world_.width(); }
  int height() const override { return world_.height(); }
  float cell_size() const override { return world_.params.cellSize; }
  vec2 origin() const override { return origin_; }
  void set_origin(vec2 o) override {
    if (o.x == origin_.x && o.y == origin_.y) return;
    origin_ = o;
    bodies_.reset();  // the terrain is placed at the origin: make it again (next step)
  }

  void apply_settings(const CellWorld2D& c) override {
    const bool couple_was = settings_.couple_bodies;
    settings_ = c;
    world_.phases = phases_of(c);
    world_.params.heatSpeed = c.heat_speed;
    if (couple_was && !c.couple_bodies) bodies_.reset();
  }
  const CellWorld2D& settings() const override { return settings_; }

  std::vector<CellMaterialInfo> materials() const override {
    std::vector<CellMaterialInfo> out;
    for (int m = 0; m < world_.materialCount(); ++m)
      out.push_back({world_.material(m).name, state_name(world_.material(m).state), palette_[std::size_t(m)]});
    return out;
  }
  int find_material(const std::string& name) const override { return world_.findMaterial(name); }

  int paint(int material, int x, int y, int radius) override {
    if (material < 0 || material >= world_.materialCount()) return 0;
    if (x < -radius || y < -radius || x > world_.width() + radius || y > world_.height() + radius) return 0;
    return world_.paint(x, y, radius, material);
  }

  int fill(int material, int x0, int y0, int x1, int y1) override {
    if (material < 0 || material >= world_.materialCount()) return 0;
    if (!clip(x0, y0, x1, y1)) return 0;
    world_.fill(x0, y0, x1, y1, material);
    return (x1 - x0 + 1) * (y1 - y0 + 1);
  }

  CellProbe probe(int x, int y) const override {
    CellProbe p;
    if (!world_.inside(x, y)) return p;
    p.inside = true;
    p.material = world_.get(x, y);
    p.name = world_.material(p.material).name;
    p.temperature_k = world_.temperature(x, y);
    p.pressure_atm = world_.pressure(x, y);
    return p;
  }

  int set_temperature(int x0, int y0, int x1, int y1, float kelvin) override {
    if (!clip(x0, y0, x1, y1)) return 0;
    for (int y = y0; y <= y1; ++y)
      for (int x = x0; x <= x1; ++x) world_.setTemperature(x, y, kelvin);
    return (x1 - x0 + 1) * (y1 - y0 + 1);
  }

  CellStats stats() const override {
    CellStats s;
    s.ticks = world_.ticks();
    std::vector<int> counts(std::size_t(world_.materialCount()), 0);
    const std::uint8_t* m = world_.materials();
    const std::size_t n = std::size_t(world_.width()) * std::size_t(world_.height());
    for (std::size_t i = 0; i < n; ++i) ++counts[m[i]];
    for (int k = 0; k < world_.materialCount(); ++k) {
      if (!counts[std::size_t(k)]) continue;
      s.by_material[world_.material(k).name] = counts[std::size_t(k)];
      s.by_state[std::size_t(world_.material(k).state)] += counts[std::size_t(k)];
    }
    s.mass_kg_per_m = world_.mass();
    s.heat_j_per_m = world_.heatEnergy();
    s.hash = world_.stateHash();
    s.terrain_boxes = bodies_ ? bodies_->terrainBoxes() : 0;
    return s;
  }
  std::uint64_t hash() const override { return world_.stateHash(); }

  void tick(int n) override {
    for (int i = 0; i < n; ++i) world_.tick();
  }

  void step(IPhysics2D* physics) override {
    tick(settings_.ticks_per_step);
    if (!settings_.couple_bodies) return;
    std::uint64_t gen = 0;
    phys::d2::World* w = d3_world_of(physics, &gen);
    if (!w) {
      bodies_.reset();
      return;
    }
    if (!bodies_ || w != coupled_ || gen != generation_) {
      bodies_ = std::make_unique<pc::CellBodies>(*w, world_, phys::d2::Vec2{origin_.x, origin_.y});
      coupled_ = w;
      generation_ = gen;
    }
    bodies_->update();
  }

  const std::uint8_t* material_field() const override { return world_.materials(); }

  const std::vector<std::uint8_t>& rgba() override {
    fold();
    return rgba_;
  }

  CellRect take_image_dirty(const void* consumer) override {
    fold();
    auto it = consumers_.find(consumer);
    if (it == consumers_.end()) {
      consumers_[consumer] = CellRect{};
      return CellRect{0, 0, world_.width() - 1, world_.height() - 1};
    }
    return std::exchange(it->second, CellRect{});
  }
  void forget_consumer(const void* consumer) override { consumers_.erase(consumer); }

 private:
  bool clip(int& x0, int& y0, int& x1, int& y1) const {
    if (x0 > x1) std::swap(x0, x1);
    if (y0 > y1) std::swap(y0, y1);
    x0 = std::max(x0, 0);
    y0 = std::max(y0, 0);
    x1 = std::min(x1, world_.width() - 1);
    y1 = std::min(y1, world_.height() - 1);
    return x0 <= x1 && y0 <= y1;
  }

  // Cell rectangle -> image (top row first) pixels.
  void redraw(const CellRect& r) {
    const int w = world_.width(), h = world_.height();
    const std::uint8_t* m = world_.materials();
    for (int y = r.y0; y <= r.y1; ++y) {
      std::uint8_t* row = rgba_.data() + (std::size_t(h - 1 - y) * std::size_t(w) + std::size_t(r.x0)) * 4;
      const std::uint8_t* src = m + std::size_t(y) * std::size_t(w) + std::size_t(r.x0);
      for (int x = r.x0; x <= r.x1; ++x, row += 4, ++src) {
        const std::uint32_t c = palette_[*src];
        row[0] = std::uint8_t(c >> 16);
        row[1] = std::uint8_t(c >> 8);
        row[2] = std::uint8_t(c);
        row[3] = std::uint8_t(c >> 24);
      }
    }
  }

  // Takes the cell world's dirty rectangle: redraws it and hands it to every consumer.
  void fold() {
    int x0, y0, x1, y1;
    if (!world_.takeDirty(x0, y0, x1, y1)) return;
    CellRect cells{x0, y0, x1, y1};
    if (!clip(cells.x0, cells.y0, cells.x1, cells.y1)) return;
    redraw(cells);
    const CellRect image{cells.x0, world_.height() - 1 - cells.y1, cells.x1, world_.height() - 1 - cells.y0};
    for (auto& [c, r] : consumers_) r.add(image);
  }

  EntityId id_;
  CellWorld2D settings_;
  vec2 origin_;
  pc::CellWorld world_;
  std::unique_ptr<pc::CellBodies> bodies_;
  phys::d2::World* coupled_ = nullptr;
  std::uint64_t generation_ = 0;
  std::vector<std::uint32_t> palette_;  // material -> 0xAARRGGBB as drawn
  std::vector<std::uint8_t> rgba_;
  std::map<const void*, CellRect> consumers_;
};

}  // namespace

void register_cell_sim_d3() {
  set_cell_sim_factory([](EntityId id, const CellWorld2D& c, vec2 origin, double dt,
                          std::string& error) -> std::unique_ptr<ICellSim> {
    // At most 2^20 cells (1024 x 1024 or 2048 x 512): about 50 MB and tens of ms per tick.
    if (c.width < 1 || c.height < 1 || c.width > 2048 || c.height > 2048 ||
        std::int64_t(c.width) * std::int64_t(c.height) > (std::int64_t(1) << 20) || !(c.cell_size > 0.0f) ||
        !std::isfinite(origin.x) || !std::isfinite(origin.y)) {
      error = "CellWorld2D: size must be 1..2048 cells a side and at most 1048576 cells, cell_size > 0 and the "
              "position finite";
      return nullptr;
    }
    return std::make_unique<CellSimD3>(id, c, origin, dt);
  });
}

}  // namespace d3
